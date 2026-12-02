/* Ratchet & Clank button prompts for the device in use. The game draws every prompt from one of 21
 * small BC7 textures (ui\textures\buttons\ps4\key_0..20, loaded at boot and kept resident).
 * scripts/prompts.py writes each set's texture data as it lands in guest memory
 * to <game image>/prompts/<set>/key_N.bc7: ps4 (the game's), xbox and keyboard
 * (tools/encode_prompts.py; keys a set leaves alone hold the ps4 bytes).
 *
 * settings.ini button_icons picks the set: ps4 changes nothing, xbox or keyboard shows that set,
 * auto shows the game's own (ps4) until the player presses a control of another device, then
 * follows the device last pressed (runtime_pad.c reports it through rnc_prompts_input).
 * rnc_prompts_set tells which set that is: the menu and HUD hint movies ask it while their glyphs
 * show (rncPromptSet, runtime_display_page.c; scripts/rnc_prompt_movies.py) and switch at once. A worker thread finds the loaded glyphs in guest memory by their
 * known bytes, reading only pages already resident (a page never touched reads as a fresh one: a
 * scan of every mapping would commit gigabytes the game reserved and never used), writes the
 * wanted set over them through the backing view and tells the GPU the range changed, so each glyph
 * reloads on its next use. Before each write it checks that the bytes are still a glyph: the game
 * may have reused the memory.
 *
 * A glyph's texture fills the slot its tag has in the text, which IconMap gives (configs\uiconfig\
 * iconmap.config Width x Height; the HTML is built per text). BTN_START's
 * is 64 x 21, wide for the PlayStation OPTIONS pill; the Xbox Menu button is round and the Esc key cap
 * short, so with those sets the slot narrows (slot_width) and their key_14 is drawn stretched to fill
 * the 64 texels (tools/encode_prompts.py SLOT_WIDTH). rnc_prompts_install points the game's load of
 * the tag's Width at a stub that takes the width from a word the worker sets along with the texture:
 * a text built after a switch gets the new slot, one built before keeps its slot until the game
 * builds it again (the glyph inside it switches at once). */
#define _GNU_SOURCE
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define KEYS 21
#define GLYPH_MAX 4096     /* 64x64 BC7; key_14 (OPTIONS, 64x24) stores 64x32: 2048 */
#define GLYPH_ALIGN 256    /* GCN texture base addresses are in 256-byte units */
#define MAX_COPIES 4
#define CHUNK (64*1024)    /* the scan checks residency a chunk at a time */
static const char *const set_names[BUTTON_ICONS_SETS]={"ps4","xbox","keyboard"};

typedef struct {
    unsigned char data[BUTTON_ICONS_SETS][GLYPH_MAX];
    size_t bytes;
    uintptr_t copies[MAX_COPIES]; size_t copy_count; /* in guest memory (worker only) */
} Glyph;
static Glyph glyphs[KEYS];
static size_t probe_offset;    /* where 8 bytes tell most glyphs apart (below every glyph's size) */
static int automatic, configured; /* auto mode; any set but ps4 */
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake=PTHREAD_COND_INITIALIZER;
static int wanted=BUTTON_ICONS_PS4, shown=BUTTON_ICONS_PS4;
/* [BTN_START]'s slot width per set, in IconMap units (its Width 64 at Height 21); 0: the game's. */
static const int32_t slot_width[BUTTON_ICONS_SETS]={0,21,32};
static int32_t *slot_word;           /* the stub's width (lock) */
static int slot_set=BUTTON_ICONS_PS4; /* the set key_14 shows in memory (lock) */

/* The stub's width for the set key_14 shows (lock held). */
static void publish_locked(void) {
    if (slot_word) __atomic_store_n(slot_word,slot_width[slot_set],__ATOMIC_RELEASE);
}

static int load(const char *folder) {
    for (int set=0;set<BUTTON_ICONS_SETS;++set)
        for (int key=0;key<KEYS;++key) {
            char path[600];
            snprintf(path,sizeof(path),"%s/%s/key_%d.bc7",folder,set_names[set],key);
            FILE *f=fopen(path,"rb");
            size_t n=f ? fread(glyphs[key].data[set],1,GLYPH_MAX,f) : 0;
            if (f) fclose(f);
            if (!n || (set && n!=glyphs[key].bytes)) {
                printf("Button prompts: %s %s (python run.py prepare); PS4 prompts\n",path,f ? "has the wrong size" : "missing");
                return 0;
            }
            glyphs[key].bytes=n;
        }
    /* The offset whose 8 bytes differ across the most glyphs: one load per scanned position. */
    size_t best=0, best_distinct=0;
    for (size_t at=0;at+8<=2048;at+=8) {
        uint64_t seen[KEYS*BUTTON_ICONS_SETS]; size_t distinct=0;
        for (int key=0;key<KEYS;++key)
            for (int set=0;set<BUTTON_ICONS_SETS;++set) {
                uint64_t v; memcpy(&v,glyphs[key].data[set]+at,8);
                size_t i=0;
                while (i<distinct && seen[i]!=v) ++i;
                if (i==distinct) seen[distinct++]=v;
            }
        if (distinct>best_distinct) { best=at; best_distinct=distinct; }
    }
    probe_offset=best;
    return 1;
}

/* The set whose glyph `key` the bytes at p hold, or -1. */
static int set_of(int key, const unsigned char *p) {
    for (int set=0;set<BUTTON_ICONS_SETS;++set)
        if (!memcmp(p,glyphs[key].data[set],glyphs[key].bytes)) return set;
    return -1;
}

/* out[i]: 1 when page i of [p, p+size) is resident, so reading it commits nothing new. */
static void resident_pages(const unsigned char *p, size_t size, unsigned char *out, size_t pages, size_t page) {
#ifdef _WIN32
    (void)size;
    PSAPI_WORKING_SET_EX_INFORMATION info[CHUNK/4096+2];
    for (size_t i=0;i<pages;++i) info[i].VirtualAddress=(void *)(p+i*page);
    if (!K32QueryWorkingSetEx(GetCurrentProcess(),info,(DWORD)(pages*sizeof(*info)))) { memset(out,0,pages); return; }
    for (size_t i=0;i<pages;++i) out[i]=(unsigned char)info[i].VirtualAttributes.Valid;
#else
    (void)page;
    if (mincore((void *)p,size,out)) { memset(out,0,pages); return; }
    for (size_t i=0;i<pages;++i) out[i]&=1;
#endif
}

typedef struct { size_t found; } Scan;
static void scan_range(uintptr_t address, const unsigned char *bytes, uint64_t size, void *context) {
    Scan *s=context;
#ifdef _WIN32
    const size_t page=4096;
#else
    const size_t page=(size_t)sysconf(_SC_PAGESIZE);
#endif
    /* A chunk's residency covers one glyph past its end: glyphs may straddle two chunks. */
    unsigned char resident[CHUNK/4096+2];
    for (uint64_t chunk=0;chunk<size;chunk+=CHUNK) {
        const size_t len=size-chunk<CHUNK ? (size_t)(size-chunk) : CHUNK;
        const size_t span=size-chunk<CHUNK+GLYPH_MAX ? (size_t)(size-chunk) : CHUNK+GLYPH_MAX, pages=(span+page-1)/page;
        resident_pages(bytes+chunk,span,resident,pages,page);
        for (size_t off=0;off<len;off+=GLYPH_ALIGN) {
            if (off+probe_offset+8>span || !resident[off/page] || !resident[(off+probe_offset)/page]) continue;
            const unsigned char *p=bytes+chunk+off;
            uint64_t v; memcpy(&v,p+probe_offset,8);
            for (int key=0;key<KEYS;++key) {
                Glyph *g=&glyphs[key];
                if (g->copy_count>=MAX_COPIES || chunk+off+g->bytes>size) continue;
                int candidate=0;
                for (int set=0;set<BUTTON_ICONS_SETS && !candidate;++set) candidate=!memcmp(&v,g->data[set]+probe_offset,8);
                /* the rest of the glyph must be resident too before it is read */
                if (!candidate || (off+g->bytes-1)/page>=pages || !resident[(off+g->bytes-1)/page]) continue;
                if (set_of(key,p)<0) continue;
                g->copies[g->copy_count++]=address+chunk+off;
                ++s->found;
                break;
            }
        }
    }
}

/* Keeps the copies that still hold a glyph; searches memory when a key has none. Returns the number
 * of keys found. */
static int locate(void) {
    unsigned char current[GLYPH_MAX];
    int missing=0, found=0;
    for (int key=0;key<KEYS;++key) {
        Glyph *g=&glyphs[key];
        size_t kept=0;
        for (size_t i=0;i<g->copy_count;++i) {
            runtime_memory_read_backing(g->copies[i],current,g->bytes);
            if (set_of(key,current)>=0) g->copies[kept++]=g->copies[i];
        }
        g->copy_count=kept;
        missing|=!kept;
    }
    if (missing) {
        for (int key=0;key<KEYS;++key) glyphs[key].copy_count=0;
        Scan s={0};
        runtime_memory_visit_mapped(scan_range,&s);
    }
    for (int key=0;key<KEYS;++key) found+=glyphs[key].copy_count>0;
    return found;
}

/* Writes `set` over every loaded glyph that holds another set. */
static void show(int set) {
    unsigned char current[GLYPH_MAX];
    const int found=locate();
    size_t written=0;
    for (int key=0;key<KEYS;++key) {
        Glyph *g=&glyphs[key];
        for (size_t i=0;i<g->copy_count;++i) {
            runtime_memory_read_backing(g->copies[i],current,g->bytes);
            const int had=set_of(key,current);
            if (had<0 || !memcmp(current,g->data[set],g->bytes)) continue;
            if (runtime_memory_write_backing(g->copies[i],g->data[set],g->bytes)) {
                runtime_memory_invalidate(g->copies[i],g->bytes);
                ++written;
            }
        }
    }
    printf("Button prompts: %s (%d of %d glyphs loaded, %zu rewritten)\n",set_names[set],found,KEYS,written);
}

/* Waits for a change of device. Until the glyphs have been found (they load early in the boot) it
 * also looks again every few seconds, and stops once three looks in a row found no more: a glyph
 * the game never loads (key_13 and key_19 are rarely used) does not keep it scanning. */
static void *worker(void *unused) {
    (void)unused;
    int complete=0, last=0, same=0;
    pthread_mutex_lock(&lock);
    for (;;) {
        if (complete) {
            while (wanted==shown) pthread_cond_wait(&wake,&lock);
        } else if (wanted==shown) { /* a change reported before this wait is not missed */
            struct timespec until;
            clock_gettime(CLOCK_REALTIME,&until);
            until.tv_sec+=5;
            pthread_cond_timedwait(&wake,&lock,&until);
        }
        const int set=wanted;
        pthread_mutex_unlock(&lock);
        if (set!=BUTTON_ICONS_PS4 || shown!=BUTTON_ICONS_PS4) show(set);
        int found=0;
        for (int key=0;key<KEYS;++key) found+=glyphs[key].copy_count>0;
        same=found && found==last ? same+1 : 0;
        last=found;
        complete=found==KEYS || same>=3;
        /* key_14 not found: the game's own (or none) is in memory, so its slot stays the game's */
        const int texture_set=glyphs[14].copy_count ? set : BUTTON_ICONS_PS4;
        pthread_mutex_lock(&lock);
        __atomic_store_n(&shown,set,__ATOMIC_RELEASE);
        slot_set=texture_set;
        publish_locked();
    }
    return NULL;
}

void rnc_prompts_configure(const char *folder, const char *mode) {
    int fixed=-1;
    for (int set=0;set<BUTTON_ICONS_SETS;++set) if (!strcmp(mode,set_names[set])) fixed=set;
    if (fixed==BUTTON_ICONS_PS4 || (fixed<0 && strcmp(mode,"auto"))) return;
    if (fixed>0) wanted=fixed;
    __atomic_store_n(&automatic,fixed<0,__ATOMIC_RELEASE);
    __atomic_store_n(&configured,1,__ATOMIC_RELEASE); /* the hint movies follow from here on */
    printf("Button prompts: %s\n",fixed>0 ? set_names[fixed] : "auto (ps4 until another device is pressed)");
    if (!load(folder)) return;
    pthread_t thread;
    if (pthread_create(&thread,NULL,worker,NULL)) { puts("Button prompts: no worker thread; PS4 glyph textures"); return; }
    pthread_detach(thread);
}

/* Auto mode: show `set` (the worker follows; the hint movies take it when they next ask). */
static void report(int set) {
    if (!__atomic_load_n(&automatic,__ATOMIC_ACQUIRE) || set<0 || set>=BUTTON_ICONS_SETS) return;
    if (__atomic_load_n(&wanted,__ATOMIC_RELAXED)==set) return;
    pthread_mutex_lock(&lock);
    if (wanted!=set) { __atomic_store_n(&wanted,set,__ATOMIC_RELAXED); pthread_cond_signal(&wake); }
    pthread_mutex_unlock(&lock);
}

/* Auto mode: the player pressed a control of a device whose prompts are `set`; called for every
 * sample with input. A connected pad alone changes nothing: ps4 until a press says otherwise. */
void rnc_prompts_input(int set) {
    report(set);
}

/* The set prompts show now (BUTTON_ICONS_*): button_icons' fixed set, the device last used in auto
 * mode (ps4 until another device is pressed), ps4 when button_icons is ps4. The hint movies ask it
 * (rncPromptSet, runtime_display_page.c), an older image's when the game reads one
 * (runtime_ui_movies.c). */
int rnc_prompts_set(void) {
    return __atomic_load_n(&configured,__ATOMIC_ACQUIRE) ? __atomic_load_n(&wanted,__ATOMIC_ACQUIRE) : BUTTON_ICONS_PS4;
}

/* Little-endian rel32 from the end of an instruction at `end` to `target`; 0 when out of reach. */
static int rel32(const unsigned char *end, const void *target, int32_t *out) {
    const int64_t d=(int64_t)((uintptr_t)target-(uintptr_t)end);
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    *out=(int32_t)d;
    return 1;
}

/* The text icon width site (RNC_SITE_ICON_WIDTH; the image still writable, before the game runs): its
 * load of the entry's Width becomes a jump to this stub in `code`, which loads the int in `data`
 * instead when the entry's name is "[BTN_START]" and the int is not 0, else the game's Width:
 *
 *     movabs rax,"[BTN_STA"; cmp [rbx+r12+0xe0],rax; jne game
 *     cmp dword [rbx+r12+0xe8],"RT]\0"; jne game
 *     mov eax,[data]; test eax,eax; je game
 *     vcvtsi2ss xmm2,xmm0,eax; jmp back
 *     game: vcvtsi2ss xmm2,xmm0,[rbx+r12+0x360]; jmp back
 *
 * Only after rnc_prompts_configure with a set other than ps4: ps4 leaves the game's code. */
int rnc_prompts_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data, size_t page_size) {
    if (!__atomic_load_n(&configured,__ATOMIC_ACQUIRE)) return -1;
    RncSiteMatch m;
    if (!code || !data || page_size<128) { puts("Button prompts: no room for the slot stub; BTN_START keeps its slot"); return -1; }
    if (rnc_site(image,size,RNC_SITE_ICON_WIDTH,&m,"Button prompts")) return -1;
    unsigned char *at=image+m.at+m.mark[0], *p=code;
    static const unsigned char head[]={
        0x48,0xb8,'[','B','T','N','_','S','T','A',         /* movabs rax,"[BTN_STA" */
        0x4a,0x39,0x84,0x23,0xe0,0x00,0x00,0x00,0x75,0x21, /* cmp [rbx+r12+0xe0],rax; jne game */
        0x42,0x81,0xbc,0x23,0xe8,0x00,0x00,0x00,'R','T',']',0x00,0x75,0x13, /* cmp dword ..; jne game */
        0x8b,0x05};                                         /* mov eax,[rip+data] */
    static const unsigned char use[]={0x85,0xc0,0x74,0x09,0xc5,0xfa,0x2a,0xd0}; /* test; je game; vcvtsi2ss */
    int32_t back_use, back_game, data_rel, jump;
    if (!rel32(code+sizeof(head)+4,data,&data_rel) || !rel32(code+sizeof(head)+4+sizeof(use)+5,at+10,&back_use) ||
        !rel32(code+sizeof(head)+4+sizeof(use)+5+10+5,at+10,&back_game) || !rel32(at+5,code,&jump)) {
        puts("Button prompts: the slot stub is out of reach; BTN_START keeps its slot");
        return -1;
    }
    memcpy(p,head,sizeof(head)); p+=sizeof(head);
    memcpy(p,&data_rel,4); p+=4;
    memcpy(p,use,sizeof(use)); p+=sizeof(use);
    *p++=0xe9; memcpy(p,&back_use,4); p+=4;
    memcpy(p,at,10); p+=10;                    /* game: the Width load */
    *p++=0xe9; memcpy(p,&back_game,4);
    static const unsigned char nop5[]={0x0f,0x1f,0x44,0x00,0x00};
    at[0]=0xe9; memcpy(at+1,&jump,4); memcpy(at+5,nop5,5);
    pthread_mutex_lock(&lock);
    slot_word=(int32_t *)(void *)data;
    publish_locked();
    pthread_mutex_unlock(&lock);
    printf("Button prompts: BTN_START's slot follows the set (text icon width at 0x%llx)\n",(unsigned long long)m.at+m.mark[0]);
    return 0;
}
