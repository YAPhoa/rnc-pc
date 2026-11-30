/* rnc: the runner's two pages in the game's own Options menu: VIDEO OPTIONS (the runner's display
 * settings and the game's own brightness) and GRAPHICS OPTIONS (the game's own graphics options,
 * texture filtering, shadows), and its rows on the game's CONTROL (camera speed) and GAME OPTIONS
 * (language) pages; the same hook answers the main menu's exit entry
 * (runtime_exit_game.c) and the hint movies' button prompt set (runtime_prompts.c). The rows are gpu/shim/rnc_display_page.cpp's (what settings.ini
 * says, each change written to it at once); scripts/rnc_options_page.py builds the pages into the
 * Options movie (pause\options.gfx, the title's and the pause menu's), and the movie asks this
 * file for the rows and tells it the changes through Scaleform's ExternalInterface.
 *
 * Every ExternalInterface.call of the game's movies reaches the game's GFx::ExternalInterface
 * handler, Callback(this, movie, method, args, argc) (1.00 0x1888820, 1.09 0x17dbe40; the slot
 * +0x10 of its vtable). It splits "screen:method" at the colon and passes the method's djb2 hash to
 * that screen (vtable +0x38), or to the UI manager when there is no colon. Its vtable slot here
 * points at display_callback, which answers the page's own methods and passes every other call on:
 *   rncDisplayRows()        int: the runner's rows on every page (0: no pages)
 *   rncDisplayRow(i)        String "kind\tid\tlabel\tselected\tchoices\tcategory\ttitle" (rnc_display_row)
 *   rncDisplayInfo(id)      String: the description of option `id` (htmlText)
 *   rncDisplayAlert()       String "title\tmessage" once restart-only rows changed, else "" (the
 *                           title of the page last changed); asked on leaving any page
 *   <screen>:option_pressed(id, index) with id 200 and up: the page's rows (the game's own ids are
 *                           0-22 and 100-103; brightness is its own id 8). The call still goes on
 *                           to the game: for an id above 0x15 its handler only sends the options
 *                           again (SetOptionsInfo), which redraws the rows with their new values.
 *   rncExitText(n), rncExitGame()  the main menu's exit entry (runtime_exit_game.c)
 *   rncPromptSet()          int: the button prompt set to show (rnc_prompts_set, BUTTON_ICONS_*),
 *                           asked by the hint movies' glyphs (scripts/rnc_prompt_movies.py) at most
 *                           every 100 ms per movie while one shows
 * Values go back with Movie::SetExternalInterfaceRetVal (1.00 0x2371c60: the movie's impl +0x18,
 * vtable +0x150). GFx::Value is 0x30 bytes: 16 bytes of 0xff, the ObjectInterface (+0x10; 0 for
 * plain values), the type (+0x18; with 0x8f: 2 Boolean, 3 int, 4 uint, 5 Number, 6 String; 0x40
 * managed: +0x20 then points at the value) and the value (+0x20). The game's own texts for its keys
 * (UI_OPTIONS_ON ...) come from its localization lookup (1.00 0x184a340 on the table 0x4ba2318),
 * the one Localize uses. Every place is a site (runtime_sites.c); one missing leaves the movie
 * without rows, so the VIDEO OPTIONS category stays hidden as the game ships it and GRAPHICS
 * OPTIONS is not added; the main menu then gets no label and adds no exit entry, and the hint movies
 * show the game's own (PlayStation) prompts. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    uint64_t aux[2];
    void *object;
    uint32_t type, pad;
    union { double number; int32_t integer; uint32_t uinteger; const char *string; void *pointer; uint8_t boolean; } value;
    uint64_t extra;
} GfxValue;
_Static_assert(sizeof(GfxValue)==0x30,"GFx::Value is 0x30 bytes");
enum { GFX_BOOL=2, GFX_INT=3, GFX_UINT=4, GFX_NUMBER=5, GFX_STRING=6, GFX_MANAGED=0x40 };

typedef void (ABI *CallbackFn)(void *self, void *movie, const char *method, const GfxValue *args, unsigned argc);
typedef void (ABI *RetValFn)(void *movie, const GfxValue *value);
typedef const char *(ABI *LocalizeFn)(void *table, const char *key);

static CallbackFn original;
static RetValFn set_retval;
static LocalizeFn localize;
static void *loc_table;
static const char *loc_missing;   /* what the lookup gives for a key it lacks */
static char *text;                /* the strings handed back (below 1 TiB, the guest sees them) */
enum { TEXT_SIZE=4096 };
static int changed;               /* the option id last saved since the last alert, 0 none */

/* --- arguments ----------------------------------------------------------------------------------- */

static int arg_int(const GfxValue *args, unsigned argc, unsigned i, int *out) {
    if (i>=argc) return 0;
    switch (args[i].type&0x8f) {
    case GFX_INT: *out=args[i].value.integer; return 1;
    case GFX_UINT: *out=(int)args[i].value.uinteger; return 1;
    case GFX_NUMBER: *out=(int)args[i].value.number; return 1;
    case GFX_BOOL: *out=args[i].value.boolean ? 1 : 0; return 1;
    default: return 0;
    }
}

/* The game's text for its key `key`, or NULL when it has none (before the hook's install: none). */
static const char *game_text(const char *key, void *ctx) {
    (void)ctx;
    if (!localize || !loc_table) return NULL;
    if (!loc_missing) loc_missing=localize(loc_table,"RNC_NO_SUCH_KEY");
    const char *s=localize(loc_table,key);
    return !s || s==loc_missing || !*s ? NULL : s;
}

/* Answers one of the page's calls: 1 when `method` is the page's (*ret then holds the value to give
 * back, type 0 for none), 0 for every other call. */
static int dispatch(const char *method, const GfxValue *args, unsigned argc, GfxValue *ret, char *out, size_t size) {
    memset(ret,0,sizeof(*ret));
    memset(ret->aux,0xff,sizeof(ret->aux));
    int n=0;
    if (!strcmp(method,"rncPromptSet")) {
        ret->type=GFX_INT; ret->value.integer=rnc_prompts_set();
        return 1;
    }
    if (!strcmp(method,"rncDisplayRows")) {
        ret->type=GFX_INT; ret->value.integer=rnc_display_rows();
        return 1;
    }
    if (!strcmp(method,"rncDisplayRow") || !strcmp(method,"rncDisplayInfo")) {
        out[0]=0;
        if (arg_int(args,argc,0,&n)) {
            if (method[10]=='R') rnc_display_row(n,out,size,game_text,NULL);
            else rnc_display_info(n,out,size,game_text,NULL);
        }
        ret->type=GFX_STRING; ret->value.string=out;
        return 1;
    }
    if (!strcmp(method,"rncDisplayAlert")) {
        out[0]=0;
        if (changed && rnc_display_pending_restart()>0) {
            char title[256], message[512];
            if (!rnc_display_title(changed,title,sizeof(title),game_text,NULL)) snprintf(title,sizeof(title),"OPTIONS");
            rnc_display_alert(message,sizeof(message));
            snprintf(out,size,"%s\t%s",title,message);
        }
        changed=0;
        ret->type=GFX_STRING; ret->value.string=out;
        return 1;
    }
    if (!strncmp(method,"rncExit",7)) {
        if (!arg_int(args,argc,0,&n)) n=-1;
        if (!rnc_exit_game_call(method,n,game_text,NULL,out,size)) return 0;
        ret->type=GFX_STRING; ret->value.string=out;
        return 1;
    }
    const char *colon=strchr(method,':');
    int id=0, index=0;
    if (colon && !strcmp(colon,":option_pressed") && arg_int(args,argc,0,&id) && id>=200) {
        if (arg_int(args,argc,1,&index)) {
            const int r=rnc_display_choose(id,index);
            if (r>0) changed=id;
            if (r<0) printf("Display page: option %d choice %d not taken\n",id,index);
        }
        return 0; /* the game's handler then redraws the page (ids above its own 0x15: SetOptionsInfo) */
    }
    return 0;
}

/* The game's ExternalInterface handler, through its vtable slot. */
static void ABI display_callback(void *self, void *movie, const char *method, const GfxValue *args, unsigned argc) {
    GfxValue ret;
    if (method && dispatch(method,args,argc,&ret,text,TEXT_SIZE)) {
        if (ret.type && movie) set_retval(movie,&ret);
        return;
    }
    original(self,movie,method,args,argc);
}

/* Points the game's ExternalInterface vtable slot at display_callback (image relocated, still
 * writable); 0 when installed, -1 on code it was not made for (the page then has no rows). */
int rnc_display_page_install(unsigned char *image, uint64_t size) {
    RncSiteMatch callback, retval, loc;
    if (rnc_site(image,size,RNC_SITE_UI_CALLBACK,&callback,"Display page") ||
        rnc_site(image,size,RNC_SITE_UI_RETVAL,&retval,"Display page") ||
        rnc_site(image,size,RNC_SITE_UI_LOCALIZE,&loc,"Display page")) {
        puts("Display page: off (the Options menu keeps its own pages)");
        return -1;
    }
    /* The one relocated pointer to the handler: its vtable slot. */
    const uint64_t want=(uint64_t)(uintptr_t)image+callback.at;
    uint64_t *slot=NULL;
    int count=0;
    for (uint64_t at=0;at+8<=size;at+=8) {
        uint64_t v;
        memcpy(&v,image+at,8);
        if (v==want) { slot=(uint64_t *)(void *)(image+at); ++count; }
    }
    if (count!=1) {
        printf("Display page: off (%d pointers to the ExternalInterface handler)\n",count);
        return -1;
    }
    if (!text && !(text=runtime_low_alloc(TEXT_SIZE))) return -1;
    original=(CallbackFn)(uintptr_t)want;
    set_retval=(RetValFn)(uintptr_t)(image+retval.at);
    localize=(LocalizeFn)(uintptr_t)(image+loc.ref[1]);
    loc_table=image+loc.ref[0];
    const uint64_t ours=(uint64_t)(uintptr_t)display_callback;
    memcpy(slot,&ours,8);
    printf("Display page: on (VIDEO and GRAPHICS OPTIONS in the Options menu, the main menu's exit entry; ExternalInterface slot 0x%llx)\n",
           (unsigned long long)((unsigned char *)slot-image));
    return 0;
}
