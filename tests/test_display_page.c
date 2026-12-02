/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The VIDEO and GRAPHICS pages' ExternalInterface hook (src/runtime_display_page.c), with no game
 * dump: the install finds the handler's one vtable slot in each build's code (site_image.h), and the
 * hook answers the pages' calls, saves option ids 200 and up and passes them and every other call to
 * the game's handler; the restart alert is titled with the page last changed. The rows come from
 * stubs here (gpu/shim/rnc_display_page.cpp has its own test). The same hook answers the main
 * menu's exit entry (src/runtime_exit_game.c): the game's words where it has them, the runner's per
 * language otherwise, and the quit; and the hint movies' rncPromptSet (the runner's set, an int). */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_display_page.c"
#include "../src/runtime_exit_game.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* Zeroed memory below 1 TiB, as the runtime's: malloc's can be above it (a PIE's heap, Windows). */
void *runtime_low_alloc(size_t size) {
    for (uintptr_t at=0x40000000;at<(1ull<<40);at+=0x10000000) {
#ifdef _WIN32
        void *p=VirtualAlloc((void *)at,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        if (p) return p;
#else
        void *p=mmap((void *)at,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (p==MAP_FAILED) return NULL;
        if ((uintptr_t)p+size<=(1ull<<40)) return p;
        munmap(p,size); /* the hint was taken: try the next */
#endif
    }
    return NULL;
}

static void low_free(void *p, size_t size) {
#ifdef _WIN32
    (void)size;
    if (p) VirtualFree(p,0,MEM_RELEASE);
#else
    if (p) munmap(p,size);
#endif
}

/* The page model's side: nine rows, choices saved when they change; ids from 211 are on GRAPHICS. */
static int chosen_id=-1, chosen_index=-1, pending;
int rnc_display_rows(void) { return 9; }
int rnc_display_row(int row, char *out, size_t size, const char *(*loc)(const char *, void *), void *ctx) {
    const char *on=loc("UI_OPTIONS_ON",ctx), *none=loc("RNC_TEST_NONE",ctx);
    return snprintf(out,size,"e\t%d\t%s\t0\t%s|b",200+row,none ? none : "-",on ? on : "ON");
}
int rnc_display_info(int id, char *out, size_t size, const char *(*loc)(const char *, void *), void *ctx) {
    (void)loc; (void)ctx;
    return snprintf(out,size,"info %d",id);
}
int rnc_display_choose(int id, int index) {
    chosen_id=id; chosen_index=index;
    return index==1 ? 1 : index==0 ? 0 : -1;
}
int rnc_display_pending_restart(void) { return pending; }
int rnc_display_title(int id, char *out, size_t size, const char *(*loc)(const char *, void *), void *ctx) {
    const char *video=loc("UI_TITLE_SETTINGS_VIDEO",ctx);
    return id<200 && id!=8 ? (int)snprintf(out,size,"%s","") : snprintf(out,size,"%s",id>=211 ? "OPTIONS GRAPHIQUES" : video);
}
int rnc_display_alert(char *out, size_t size) { return snprintf(out,size,"restart"); }

/* The runner's prompt set. */
static int prompt_set;
int rnc_prompts_set(void) { return prompt_set; }

/* The runner's side of the exit entry. */
static int system_language=1, quits;
int rnc_system_language(void) { return system_language; }
void rnc_gpu_request_quit(void) { ++quits; }

/* The game's side. */
static int original_calls;
static const char *original_method;
static void ABI fake_original(void *self, void *movie, const char *method, const GfxValue *args, unsigned argc) {
    (void)self; (void)movie; (void)args; (void)argc;
    ++original_calls;
    original_method=method;
}
static int retval_calls;
static GfxValue retval;
static void ABI fake_retval(void *movie, const GfxValue *value) {
    assert(movie==(void *)0x1234);
    ++retval_calls;
    retval=*value;
}
static const char missing[]="[MISSING_LOC]";
static int game_words; /* whether the game's localization has the exit entry's words */
static const char *ABI fake_localize(void *table, const char *key) {
    assert(table==loc_table);
    if (!strcmp(key,"UI_OPTIONS_ON")) return "MARCHE";
    if (!strcmp(key,"UI_TITLE_SETTINGS_VIDEO")) return "OPTIONS VIDEO";
    if (!strcmp(key,"HUD_PAUSE_MENU_FRONTEND") && game_words) return "QUITTER LE JEU";
    if (!strcmp(key,"UI_CONFIRM_QUIT_TITLE") && game_words) return "ABANDONNER\u00a0?";
    return missing;
}

static GfxValue number(double v) { GfxValue g; memset(&g,0,sizeof(g)); g.type=GFX_NUMBER; g.value.number=v; return g; }
static GfxValue integer(int v) { GfxValue g; memset(&g,0,sizeof(g)); g.type=GFX_INT; g.value.integer=v; return g; }

/* Calls the hook through the slot the install wrote. */
static void call(uint64_t *slot, const char *method, const GfxValue *args, unsigned argc) {
    CallbackFn fn;
    memcpy(&fn,slot,sizeof(fn));
    retval_calls=0;
    memset(&retval,0,sizeof(retval));
    fn((void *)0x99,(void *)0x1234,method,args,argc);
}

static void test_build(int b) {
    const uint64_t size=(site_image_size(b)+0x20000)&~7ull;
    unsigned char *image=calloc(1,size);
    assert(image);
    use_build(b,1);
    const uint64_t table=size-0x10000, fn=size-0x8000;
    place_site(image,RNC_SITE_UI_CALLBACK,b,NULL);
    place_site(image,RNC_SITE_UI_RETVAL,b,NULL);
    /* No vtable slot yet: the page stays off. */
    assert(rnc_display_page_install(image,size)==-1);
    place_site(image,RNC_SITE_UI_LOCALIZE,b,(const uint64_t[]){table,fn});
    assert(rnc_display_page_install(image,size)==-1);
    const uint64_t handler=(uint64_t)(uintptr_t)image+sites[RNC_SITE_UI_CALLBACK].at[b].at;
    uint64_t *slot=(uint64_t *)(void *)(image+size-0x100);
    memcpy(slot,&handler,8);
    memcpy(image+size-0x200,&handler,8); /* two pointers: not the one vtable slot */
    assert(rnc_display_page_install(image,size)==-1);
    memset(image+size-0x200,0,8);
    /* The other build's code is not this one's. */
    use_build(!b,1);
    assert(rnc_display_page_install(image,size)==-1);
    use_build(b,1);
    assert(rnc_display_page_install(image,size)==0);
    assert((uint64_t)(uintptr_t)original==handler);
    assert((unsigned char *)(uintptr_t)set_retval==image+sites[RNC_SITE_UI_RETVAL].at[b].at);
    assert((unsigned char *)(uintptr_t)localize==image+fn && loc_table==image+table);
    assert(*slot==(uint64_t)(uintptr_t)display_callback);
    original=fake_original; set_retval=fake_retval; localize=fake_localize; loc_missing=NULL;

    original_calls=0;
    call(slot,"rncDisplayRows",NULL,0);
    assert(retval_calls==1 && (retval.type&0x8f)==GFX_INT && retval.value.integer==9 && retval.aux[0]==~0ull);
    /* A row: the game's own text for its keys, none for a key it lacks. */
    GfxValue args[2]={integer(2)};
    call(slot,"rncDisplayRow",args,1);
    assert(retval_calls==1 && retval.type==GFX_STRING && !strcmp(retval.value.string,"e\t202\t-\t0\tMARCHE|b"));
    assert((uint64_t)(uintptr_t)retval.value.string<(1ull<<40));
    args[0]=number(203);
    call(slot,"rncDisplayInfo",args,1);
    assert(retval.type==GFX_STRING && !strcmp(retval.value.string,"info 203"));
    call(slot,"rncDisplayInfo",NULL,0); /* no argument: an empty text */
    assert(retval.type==GFX_STRING && !retval.value.string[0]);
    assert(original_calls==0);
    /* The page's options: saved, then on to the game, which sends the options again (the redraw);
     * the game's own (brightness 8) only go on to it. */
    args[0]=integer(203); args[1]=integer(1);
    call(slot,"options:option_pressed",args,2);
    assert(chosen_id==203 && chosen_index==1 && original_calls==1 && retval_calls==0);
    args[0]=integer(8); args[1]=number(0.6);
    call(slot,"options:option_pressed",args,2);
    assert(original_calls==2 && !strcmp(original_method,"options:option_pressed") && chosen_id==203);
    call(slot,"options:saveChanges",NULL,0);
    call(slot,"playSound",NULL,0);
    assert(original_calls==4 && !strcmp(original_method,"playSound"));
    /* The alert: once after a saved change, when rows wait for the next start. */
    pending=1;
    call(slot,"rncDisplayAlert",NULL,0);
    assert(retval.type==GFX_STRING && !strcmp(retval.value.string,"OPTIONS VIDEO\trestart"));
    call(slot,"rncDisplayAlert",NULL,0);
    assert(retval.type==GFX_STRING && !retval.value.string[0]);
    args[0]=integer(204); args[1]=integer(0); /* already so: no alert */
    call(slot,"options:option_pressed",args,2);
    call(slot,"rncDisplayAlert",NULL,0);
    assert(!retval.value.string[0]);
    args[1]=integer(1);
    call(slot,"options:option_pressed",args,2);
    pending=0; /* changed back: nothing waits */
    call(slot,"rncDisplayAlert",NULL,0);
    assert(!retval.value.string[0]);
    /* A GRAPHICS row: the alert has that page's title. */
    pending=1;
    args[0]=integer(212); args[1]=integer(1);
    call(slot,"options:option_pressed",args,2);
    assert(chosen_id==212 && original_calls==7);
    call(slot,"rncDisplayAlert",NULL,0);
    assert(retval.type==GFX_STRING && !strcmp(retval.value.string,"OPTIONS GRAPHIQUES\trestart"));
    pending=0;
    /* The exit entry: the game's words for the label and the title, the runner's message. */
    game_words=1; system_language=2; quits=0;
    for (int n=0;n<3;++n) {
        args[0]=integer(n);
        call(slot,"rncExitText",args,1);
        assert(retval_calls==1 && retval.type==GFX_STRING);
        assert(!strcmp(retval.value.string,n==0 ? "QUITTER LE JEU" : n==1 ? "ABANDONNER\u00a0?" :
                       "Voulez-vous vraiment quitter le jeu\u00a0?"));
    }
    /* Without them, the runner's in each language; English for one this edition lacks. */
    game_words=0;
    static const struct { int id; const char *label, *title; } langs[]={
        {1,"EXIT GAME","QUIT?"}, {22,"QUITTER LE JEU","QUITTER\u00a0?"}, {7,"SAIR DO JOGO","SAIR?"},
        {17,"SAIR DO JOGO","SAIR?"}, {20,"SALIR DEL JUEGO","\u00bfDESEAS SALIR?"}, {0,"EXIT GAME","QUIT?"}};
    for (size_t l=0;l<sizeof(langs)/sizeof(langs[0]);++l) {
        system_language=langs[l].id;
        args[0]=integer(0);
        call(slot,"rncExitText",args,1);
        assert(!strcmp(retval.value.string,langs[l].label));
        args[0]=number(1);
        call(slot,"rncExitText",args,1);
        assert(!strcmp(retval.value.string,langs[l].title));
        args[0]=integer(2);
        call(slot,"rncExitText",args,1);
        assert(retval.value.string[0] && strlen(retval.value.string)<100);
    }
    /* No or another text: an empty one. */
    call(slot,"rncExitText",NULL,0);
    assert(retval.type==GFX_STRING && !retval.value.string[0]);
    args[0]=integer(3);
    call(slot,"rncExitText",args,1);
    assert(retval.type==GFX_STRING && !retval.value.string[0]);
    assert(quits==0 && original_calls==7);
    /* OK in the alert: the runner ends; nothing goes to the game. */
    call(slot,"rncExitGame",NULL,0);
    assert(quits==1 && original_calls==7);
    call(slot,"rncExitOther",NULL,0); /* not the entry's: the game's */
    assert(quits==1 && original_calls==8);
    /* The hint movies' prompt set: the runner's, as an int; nothing goes to the game. */
    for (prompt_set=0;prompt_set<3;++prompt_set) {
        call(slot,"rncPromptSet",NULL,0);
        assert(retval_calls==1 && retval.type==GFX_INT && retval.value.integer==prompt_set && retval.aux[0]==~0ull);
    }
    call(slot,"hud:rncPromptSet",NULL,0); /* a screen's method: the game's */
    assert(retval_calls==0 && original_calls==9);
    low_free(text,TEXT_SIZE);
    text=NULL;
    free(image);
}

int main(void) {
    for (int b=0;b<RNC_BUILDS;++b) test_build(b);
    puts("display page tests passed");
    return 0;
}
