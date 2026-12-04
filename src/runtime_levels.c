/* rnc: a level's shaders build while its loading screen is up.
 *
 * The shipped pipeline list (assets/pipelines, tools/rnc_pipeline_list.py) has a section per level
 * (LevelEnum). When the game starts loading a level, the GPU library builds that level's section
 * on worker threads (gpu rnc_prebuild.cpp, rnc_gpu_level_load), so its pipelines are ready when the
 * level appears instead of being compiled on first use (draws skipped for a few frames).
 *
 * A load enters the game mode "Loading" (the mode switch, 1.00 0x338d70: the mode name pointer it
 * stores, RNC_SITE_MODE_NAME) and, at its start, the level's asset id sets RCPS4MacroSystem's
 * current level (1.00 0x4d9c80 calls the setter 0x4ed610, which stores the LevelEnum at macro
 * +0x18; 1.09 0x4c0e50 and 0x4d5630). Continue from the main menu, travel by ship and a restart
 * all go that way. A thread reads both every 10 ms: a level the session has built, or whose section
 * the cache already has, costs nothing.
 *
 * When the level is loaded the game asks for the mode "Gameplay"; the switch applies it the next
 * time it runs. While the level's section is still building, a stub there (RNC_SITE_MODE_SWITCH)
 * leaves that request pending, as on a frame without one: the loading screen stays up, the request
 * is applied as soon as the stub lets it, at most HOLD_LIMIT seconds after the game made it. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { MODE_LOADING=3, MODE_GAMEPLAY=4, LEVELS=18, HOLD_LIMIT=5 };
static const char *const level_names[LEVELS+1]={"?","Veldin","Pre-Quartu","Novalis","Aridia","Kerwan",
    "Rilgar","Nebula G34","Gaspar","Batalia","Quartu","Pokitaru","Deplanetizer (exterior)","Phoenix",
    "Deplanetizer","Kalebo III","Deplanetizer (Umbris)","Deplanetizer (Nefarious)","Museum"};

static const uint64_t *mode_name;   /* the game's current mode name pointer */
static uint64_t loading_name, gameplay_name; /* the "Loading" and "Gameplay" ones */
static const uint32_t *level_now;   /* RCPS4MacroSystem's current level */
static unsigned char *hold;         /* stub data: [0] hold a pending Gameplay request, [4] u32 frames held */

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (double)t.tv_sec+(double)t.tv_nsec*1e-9;
}

static const char *level_name(uint32_t level) { return level<=LEVELS ? level_names[level] : "?"; }

static void set_hold(int on) { if (hold) __atomic_store_n(hold,(unsigned char)on,__ATOMIC_RELEASE); }
static uint32_t frames_held(void) { return hold ? __atomic_load_n((uint32_t *)(void *)(hold+4),__ATOMIC_ACQUIRE) : 0; }

/* Follows the game's loads: starts each level's build and holds its loading screen until done. */
static void *level_watch(void *unused) {
    (void)unused;
    int loading=0, holding=0;
    uint32_t level=0, announced=0;
    double load_start=0, hold_start=0;
    uint32_t held_before=0;
    for (;;) {
        const struct timespec pause={0,10*1000*1000};
        nanosleep(&pause,NULL);
        const int in_loading=__atomic_load_n(mode_name,__ATOMIC_ACQUIRE)==loading_name;
        const uint32_t current=__atomic_load_n(level_now,__ATOMIC_ACQUIRE);
        const double t=now_s();
        if (in_loading && !loading) { loading=1; level=0; load_start=t; }
        /* The level is set at the load's start; until then it is the last one (no new build). */
        if (in_loading && current>=1 && current<=LEVELS && current!=level) {
            level=current;
            const int building=rnc_gpu_level_load((int)level);
            /* A load back to the menu keeps the last level: not worth a line. */
            if (building || level!=announced)
                printf("Levels: %s (level %u) loading%s\n",level_name(level),level,
                       building ? ": building its shaders during the loading screen" : "");
            announced=level;
            if (building && hold) { holding=1; hold_start=0; held_before=frames_held(); set_hold(1); }
        }
        if (holding) {
            const uint32_t held=frames_held();
            if (held!=held_before && !hold_start) hold_start=t; /* the game asked for Gameplay */
            const int ready=rnc_gpu_level_ready((int)level);
            if (ready || !in_loading || (hold_start && t-hold_start>HOLD_LIMIT)) {
                set_hold(0);
                holding=0;
                if (hold_start)
                    printf("Levels: loading screen held %.2f s for %s's pipelines%s\n",t-hold_start,
                           level_name(level),ready ? "" : " (limit reached; the rest loads in the background)");
            }
        }
        if (!in_loading && loading) {
            loading=0;
            if (level && __atomic_load_n(mode_name,__ATOMIC_ACQUIRE)==gameplay_name)
                printf("Levels: %s shown after %.2f s of loading; its pipelines %s\n",level_name(level),
                       t-load_start,rnc_gpu_level_ready((int)level) ? "are ready" : "are still loading");
        }
    }
    return NULL;
}

/* Little-endian rel32 from the end of an instruction at `end` to `target`; 0 when out of reach. */
static int rel32(const unsigned char *end, const void *target, int32_t *out) {
    const int64_t d=(int64_t)((uintptr_t)target-(uintptr_t)end);
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    *out=(int32_t)d;
    return 1;
}

/* The hold: the mode switch's load of the request (mark 0, 7 bytes) jumps to `code`, which runs
 * the switch's own instructions up to its "nothing requested" jump (mark 1) and goes on there; when
 * the request is Gameplay, the current mode Loading and data[0] set, it counts the frame (data+4)
 * and takes that jump's way instead. Returns the bytes written to `code`, 0 when it does not fit. */
size_t rnc_levels_hold_stub(unsigned char *image, const RncSiteMatch *m, unsigned char *code, size_t room,
                            unsigned char *data) {
    unsigned char *load=image+m->at+m->mark[0], *jump=image+m->at+m->mark[1];
    const size_t n=(size_t)(jump-load);
    unsigned char *target;
    if (jump[0]==0x74) target=jump+2+(int8_t)jump[1];
    else if (jump[0]==0x0f && jump[1]==0x84) { int32_t d; memcpy(&d,jump+2,4); target=jump+6+d; }
    else return 0;
    if (n<7 || n>64 || room<2*n+64) return 0;
    unsigned char *p=code;
    int32_t r;
    static const unsigned char want_gameplay[]={0x83,0xbb,0x40,0x01,0x00,0x00,MODE_GAMEPLAY}, /* cmp dword [rbx+0x140],4 */
                               in_loading[]={0x83,0xbb,0x38,0x01,0x00,0x00,MODE_LOADING};     /* cmp dword [rbx+0x138],3 */
    unsigned char *jne[3];
    memcpy(p,want_gameplay,7); p+=7; jne[0]=p; *p++=0x75; *p++=0;
    memcpy(p,in_loading,7); p+=7; jne[1]=p; *p++=0x75; *p++=0;
    *p++=0x80; *p++=0x3d; if (!rel32(p+5,data,&r)) return 0; memcpy(p,&r,4); p+=4; *p++=0;  /* cmp byte [rip+hold],0 */
    jne[2]=p; *p++=0x74; *p++=0;                                                                 /* je normal */
    *p++=0xff; *p++=0x05; if (!rel32(p+4,data+4,&r)) return 0; memcpy(p,&r,4); p+=4;          /* inc dword [rip+held] */
    memcpy(p,load,n); p+=n;
    *p++=0xe9; if (!rel32(p+4,target,&r)) return 0; memcpy(p,&r,4); p+=4;                       /* as if none requested */
    for (int i=0;i<3;++i) jne[i][1]=(unsigned char)(p-(jne[i]+2));
    memcpy(p,load,n); p+=n;
    *p++=0xe9; if (!rel32(p+4,jump,&r)) return 0; memcpy(p,&r,4); p+=4;                         /* the switch's own jump */
    if (!rel32(load+5,code,&r)) return 0;
    load[0]=0xe9; memcpy(load+1,&r,4);
    memset(load+5,0x90,2);
    return (size_t)(p-code);
}

/* Finds the sites in the relocated eboot (image offset 0, `size` bytes, still writable) and writes
 * the hold stub to `code` (a page within rel32 reach, made executable by the caller) with its flag
 * in `data` (stays writable); rnc_levels_start starts the watch thread. 0 when level loads are
 * followed. */
int rnc_levels_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data, size_t page_size) {
    RncSiteMatch names, name, set, store, sw;
    if (rnc_site(image,size,RNC_SITE_MODE_NAMES,&names,"Levels") || rnc_site(image,size,RNC_SITE_MODE_NAME,&name,"Levels") ||
        rnc_site(image,size,RNC_SITE_LEVEL_SET,&set,"Levels") || rnc_site(image,size,RNC_SITE_LEVEL_STORE,&store,"Levels")) {
        puts("Levels: the game's level loads are not the ones this was made for; shaders build on first use");
        return -1;
    }
    /* The store must be in the setter the load start calls, and the macro object in the image. */
    uint64_t loading=0, gameplay=0;
    if (names.ref[0]<=size-8*(MODE_GAMEPLAY+2)) {
        memcpy(&loading,image+names.ref[0]+8*(MODE_LOADING+1),8);
        memcpy(&gameplay,image+names.ref[0]+8*(MODE_GAMEPLAY+1),8);
    }
    const uint64_t base=(uint64_t)(uintptr_t)image;
    if (store.at<set.ref[1] || store.at-set.ref[1]>0x40 || set.ref[0]>size-0x20 || name.ref[0]>size-8 ||
        loading<base || loading-base>size-8 || memcmp((const void *)(uintptr_t)loading,"Loading",8) ||
        gameplay<base || gameplay-base>size-9 || memcmp((const void *)(uintptr_t)gameplay,"Gameplay",9)) {
        puts("Levels: the game's level loads are not the ones this was made for; shaders build on first use");
        return -1;
    }
    mode_name=(const uint64_t *)(image+name.ref[0]);
    loading_name=loading;
    gameplay_name=gameplay;
    level_now=(const uint32_t *)(image+set.ref[0]+0x18);
    hold=NULL;
    if (code && data && page_size>=256 && !rnc_site(image,size,RNC_SITE_MODE_SWITCH,&sw,"Levels") && sw.marks==2) {
        memset(data,0,8);
        if (rnc_levels_hold_stub(image,&sw,code,page_size,data)) hold=data;
    }
    printf("Levels: level loads followed (macro 0x%llx); %s\n",(unsigned long long)(set.ref[0]+0x18),
           hold ? "the loading screen waits up to 5 s for a level's shaders" : "the loading screen is not held");
    return 0;
}

/* The watch thread reads the mode and level every 10 ms from the start: not before the loader has
 * given the image its segments' protections, while which the whole image is inaccessible (a read
 * then faulted at the start now and then). Without the sites (mode_name unset) there is no thread. */
void rnc_levels_start(void) {
    if (!mode_name) return;
    pthread_t thread;
    if (pthread_create(&thread,NULL,level_watch,NULL)) {
        if (hold) set_hold(0);
        puts("Levels: no watch thread; shaders build on first use");
        return;
    }
    pthread_detach(thread);
}
