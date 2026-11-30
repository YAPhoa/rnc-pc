/* rnc: the game's own graphics options (settings.ini motion_blur, depth_of_field, film_grain,
 * vignette, bloom, ambient_occlusion, contrast, field_of_view, shadow_quality; gpu/rnc_gpu.h).
 * Every default is the PS4
 * game's look and changes nothing the game does.
 *
 * Post effects. Each frame, for each view, the renderer builds the view's post settings from the
 * level's atmosphere (1.00 0x17c92c0, 1.09 0x1734580) and at the end zeroes a setting when a byte of
 * its debug render struct is set (1.00 0x4a3d660, 1.09 0x474f4a0; every byte 0 in the retail game,
 * only -no_bloom on the command line sets +0xde): +0xde bloom (and the lens flare, which needs it),
 * +0xe2 vignette, +0xe3 depth of field (also the DOF pass's own gate), +0xe4 film grain, +0xd2
 * ambient occlusion and +0xd3 the ambient (contact) shadow. Motion blur is RenderSettings'
 * MotionBlurEnable (+1; 1.00 0x4ee6cb8, 1.09 0x4bfcd10; its constructor sets it to 1 when the game's
 * static objects are made, after the runner loaded the image): 0 zeroes the blur's exposure. The
 * tone map's curve is the struct's dword +0xec: 0 the atmosphere's, else curve +0xec - 1 (1 Provia,
 * the standard curve, 2 Velvia, high contrast, 3 Astia, low). The struct and RenderSettings are found
 * through the code that reads them (runtime_sites.c), which also proves the offsets.
 *
 * An option set off writes its byte (keeping the game's value to put back when it is on again);
 * an option at its default writes nothing. Nothing in the game writes these bytes later (watched
 * through a level load and the pause menu on both builds), but the flip hook re-checks them each
 * frame (a compare per byte), so a value set before the game made RenderSettings, or one the game
 * would rewrite, holds from the next frame. Each on/off mix picks another tone-map shader variant:
 * the first switch to a mix compiles its pipeline (with async shaders the tone map can be skipped a
 * few frames then).
 *
 * Ambient occlusion off also skips the SSAO pass itself (1.00 0x184d820, 1.09 0x17a7ac0, called
 * through the renderer's pass table): its first byte (push rbp) becomes ret, so the GPU time goes
 * too; the zeroed strength keeps an AO target the pass no longer writes out of the picture.
 *
 * Field of view: every camera calls SetFOV(projection, radians) each frame (1.00 0x18f38b0, 1.09
 * 0x183ad00), which clamps with vmaxss xmm0,[0.001] before it stores the angle. Another value than
 * 100 % turns that clamp (8 bytes) into vmulss xmm0,[scale], the scale a float in the runner's page
 * after the image (within rel32 reach); the NaN, infinity and <= 1e-4 checks before it stay. The
 * renderer derives its view, culling and LOD from that projection, so they follow. 100 % puts the
 * game's bytes back. A live change writes the scale, or the 8 bytes in one store (they sit within
 * one cache line, so a CPU running SetFOV sees the old instruction or the new one, never a mix).
 *
 * Shadow quality: the renderer's init parameters hold the largest shadow map the one 8192x4096
 * shadow atlas hands out, 1792 (1.00 0x1788520, 1.09 0x16f8dd5), which the atlas's init keeps in its
 * dword +0 (1.00 0x4ba6260, 1.09 0x48b6140): the immediate is rewritten before the game starts
 * (1024 or 2048; 4096 runs the atlas out and crashes). The allocator reads that dword at each
 * request, and the atlas holds one frame only: each frame's view set-up resets it, then the sun's
 * partitions (at most 6, each the largest size) and the lights (sized by screen coverage, at most the
 * largest; when they do not fit the game repacks them smaller, 0.75x per try) take their rects
 * again. So live, the set-up's call to the reset goes through a stub in the padding after the reset
 * that first stores the size the settings ask for (a dword in `page`) as the largest: a change
 * applies from the next frame's reset, the whole frame packs with one size, and every frame starts
 * from an empty atlas, as the first frame of a start at that size would. The padding stub (10 bytes,
 * in place of alignment NOPs nothing runs) is made at every start, so the default is live too; the
 * size it stores is the game's own then.
 *
 * Each option needs its sites in this build's bytes; one whose bytes differ stays the game's own
 * (rnc_site logs one line) and rnc_graphics_available reports it off, so the page hides its row. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

/* A byte (or dword) of the game's that an option forces while it is not at its default. */
typedef struct {
    unsigned char *at;
    unsigned size, forced;
    uint32_t saved; /* the game's value, while forced */
} Slot;
enum { SLOT_MOTION_BLUR, SLOT_DEPTH_OF_FIELD, SLOT_FILM_GRAIN, SLOT_VIGNETTE, SLOT_BLOOM, SLOT_AO, SLOT_AMBIENT_SHADOW,
       SLOT_CONTRAST, SLOTS };

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static Slot slots[SLOTS];
static int available[RNC_GFX_OPTIONS];
static int started;          /* the game flipped a frame: its static objects exist */
static int image_writable=1; /* until rnc_graphics_install returns (the loader then protects the code) */
static unsigned char *ssao_entry, ssao_first;               /* the SSAO pass's first byte, the game's */
static unsigned char *fov_clamp, fov_game[8], fov_scaled[8]; /* SetFOV's clamp: the game's, the scale's */
static float *fov_scale;
static int fov_patched, ssao_skipped;
enum { SHADOW_WANTED_AT=8 }; /* the shadow size's dword in `page`, after the field of view's scale */
static uint32_t *shadow_wanted; /* the size the atlas takes at each frame's reset; NULL: next start only */
static unsigned frames;         /* frames the flip hook saw, for the log */
static int last[RNC_GFX_OPTIONS];
static unsigned char *base; /* the image, for the log's guest offsets */
static const char *const names[RNC_GFX_OPTIONS]={"motion_blur","depth_of_field","film_grain","vignette","bloom",
                                                "ambient_occlusion","contrast","field_of_view","shadow_quality"};
static const int defaults[RNC_GFX_OPTIONS]={1,1,1,1,1,1,0,100,1792};

/* Replaces `n` bytes (1, or 8 within one cache line) of guest code at `at`, `from` until now, with
 * `to` while the game may run it: the page is made writable as well for one store, then executable
 * and read-only again. Before the loader protects the image a plain copy. 0, or -1 when the code is
 * not `from` (something else patched it) or the protection cannot be changed. */
static int code_swap(unsigned char *at, const void *from, const void *to, size_t n) {
    if (memcmp(at,from,n)) {
        printf("Graphics: the game's code at 0x%llx is not what the option expects; left as it is\n",
               (unsigned long long)(at-base));
        return -1;
    }
    if (image_writable) { memcpy(at,to,n); return 0; }
    uint64_t v=0;
    memcpy(&v,to,n);
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(at,n,PAGE_EXECUTE_READWRITE,&old)) return -1;
#else
    const uintptr_t page=(uintptr_t)sysconf(_SC_PAGESIZE), start=(uintptr_t)at&~(page-1);
    const size_t length=(uintptr_t)at+n-start;
    if (mprotect((void *)start,length,PROT_READ|PROT_WRITE|PROT_EXEC)) return -1;
#endif
    if (n==1) __atomic_store_n(at,(unsigned char)v,__ATOMIC_RELEASE);
    else __atomic_store_n((uint64_t *)(void *)at,v,__ATOMIC_RELEASE); /* x86: one store within the line */
#ifdef _WIN32
    VirtualProtect(at,n,old,&old);
    FlushInstructionCache(GetCurrentProcess(),at,n);
#else
    mprotect((void *)start,length,PROT_READ|PROT_EXEC);
#endif
    return 0;
}

/* Slot `s` forced to `value` (keeping the game's) or, with force 0, given the game's value back. */
static void slot_set(Slot *s, int force, uint32_t value) {
    if (!s->at) return;
    uint32_t now=0;
    memcpy(&now,s->at,s->size);
    if (force) {
        if (!s->forced) { s->saved=now; s->forced=1; }
        if (now!=value) memcpy(s->at,&value,s->size);
    } else if (s->forced) {
        memcpy(s->at,&s->saved,s->size);
        s->forced=0;
    }
}

/* The tone curve override for a contrast setting (RncSettings::Contrast): standard, the level's own. */
static uint32_t curve_of(int contrast) { return contrast==1 ? 2u : contrast==2 ? 3u : 0u; }

/* Field of view `percent`: the clamp is the game's at 100, else the scale's (the scale written
 * first). A clamp that cannot be swapped stays as it is, and the option is off from then on. */
static void fov_apply(int percent) {
    if (!fov_clamp) return;
    int failed=0;
    if (percent!=100) {
        const float scale=(float)percent/100.0f;
        uint32_t bits;
        memcpy(&bits,&scale,4);
        __atomic_store_n((uint32_t *)(void *)fov_scale,bits,__ATOMIC_RELEASE);
        if (!fov_patched) { failed=code_swap(fov_clamp,fov_game,fov_scaled,8); fov_patched=!failed; }
    } else if (fov_patched) {
        failed=code_swap(fov_clamp,fov_scaled,fov_game,8);
        fov_patched=failed;
    }
    if (failed) { fov_clamp=NULL; available[RNC_GFX_FIELD_OF_VIEW]=0; }
}

/* Ambient occlusion `on`: the SSAO pass runs (the game's first byte) or returns at once. An entry
 * that cannot be swapped stays as it is (the AO bytes still work). */
static void ssao_apply(int on) {
    if (!ssao_entry || ssao_skipped==!on) return;
    const unsigned char ret=0xc3;
    if (!code_swap(ssao_entry,on ? &ret : &ssao_first,on ? &ssao_first : &ret,1)) ssao_skipped=!on;
    else ssao_entry=NULL;
}

/* Shadow size `pixels` from the next frame's atlas reset on (the stub reads it there). */
static void shadow_apply(int pixels, int log) {
    if (!shadow_wanted || pixels<256 || pixels>2048 || (uint32_t)pixels==__atomic_load_n(shadow_wanted,__ATOMIC_ACQUIRE))
        return;
    __atomic_store_n(shadow_wanted,(uint32_t)pixels,__ATOMIC_RELEASE);
    if (log) printf("Graphics: shadow maps up to %dx%d from frame %u\n",pixels,pixels,frames+1);
}

/* Every option's current value into the game (lock held). The bytes only once the game runs. */
static void apply_locked(int log) {
    int v[RNC_GFX_OPTIONS];
    for (int i=0;i<RNC_GFX_OPTIONS;++i) v[i]=available[i] ? rnc_graphics_setting(i) : last[i];
    if (started) {
        static const struct { int slot, option; uint32_t off; } switches[]={
            {SLOT_MOTION_BLUR,RNC_GFX_MOTION_BLUR,0}, {SLOT_DEPTH_OF_FIELD,RNC_GFX_DEPTH_OF_FIELD,1},
            {SLOT_FILM_GRAIN,RNC_GFX_FILM_GRAIN,1}, {SLOT_VIGNETTE,RNC_GFX_VIGNETTE,1}, {SLOT_BLOOM,RNC_GFX_BLOOM,1},
            {SLOT_AO,RNC_GFX_AMBIENT_OCCLUSION,1}, {SLOT_AMBIENT_SHADOW,RNC_GFX_AMBIENT_OCCLUSION,1}};
        for (size_t i=0;i<sizeof(switches)/sizeof(*switches);++i)
            if (available[switches[i].option]) slot_set(&slots[switches[i].slot],!v[switches[i].option],switches[i].off);
        if (available[RNC_GFX_CONTRAST])
            slot_set(&slots[SLOT_CONTRAST],v[RNC_GFX_CONTRAST]!=0,curve_of(v[RNC_GFX_CONTRAST]));
    }
    if (available[RNC_GFX_AMBIENT_OCCLUSION]) ssao_apply(v[RNC_GFX_AMBIENT_OCCLUSION]);
    if (available[RNC_GFX_FIELD_OF_VIEW]) fov_apply(v[RNC_GFX_FIELD_OF_VIEW]);
    if (available[RNC_GFX_SHADOW_QUALITY]) shadow_apply(v[RNC_GFX_SHADOW_QUALITY],log);
    for (int i=0;i<RNC_GFX_SHADOW_QUALITY;++i) {
        if (log && available[i] && v[i]!=last[i]) printf("Graphics: %s=%d from the next frame\n",names[i],v[i]);
        last[i]=v[i];
    }
}

/* The flip hook: the game runs, so the bytes can go in; then each frame they are checked again. */
static void frame_hook(void) {
    if (pthread_mutex_trylock(&lock)) return; /* a change is being applied: next frame */
    ++frames;
    if (!started) { started=1; apply_locked(0); }
    else apply_locked(1);
    pthread_mutex_unlock(&lock);
}

void rnc_graphics_apply(void) {
    pthread_mutex_lock(&lock);
    apply_locked(1);
    pthread_mutex_unlock(&lock);
}

int rnc_graphics_available(int option) {
    return option>=0 && option<RNC_GFX_OPTIONS ? available[option] : 0;
}

int rnc_graphics_live(int option) {
    return option>=0 && (option<RNC_GFX_SHADOW_QUALITY || (option==RNC_GFX_SHADOW_QUALITY && shadow_wanted));
}

/* The field of view patch's bytes and scale (page: `page_size` bytes after the image, writable,
 * within rel32 reach); 0 when it can be made. */
static int fov_install(unsigned char *image, uint64_t size, unsigned char *page, size_t page_size) {
    RncSiteMatch m;
    const float floor=0.001f;
    if (!page || page_size<4 || rnc_site(image,size,RNC_SITE_SET_FOV,&m,"Graphics")) return -1;
    if (m.ref[0]>size-4 || memcmp(image+m.ref[0],&floor,4)) {
        puts("Graphics: SetFOV's clamp is not the 0.001 it was made for; field_of_view stays the game's");
        return -1;
    }
    unsigned char *clamp=image+m.at+m.mark[0];
    const int64_t d=(int64_t)((uintptr_t)page-(uintptr_t)(clamp+8));
    if (((uintptr_t)clamp&63)>56 || d<INT32_MIN || d>INT32_MAX) {
        puts("Graphics: the field of view patch cannot be placed; field_of_view stays the game's");
        return -1;
    }
    const int32_t rel=(int32_t)d;
    memcpy(fov_game,clamp,8);
    memcpy(fov_scaled,clamp,8);
    fov_scaled[2]=0x59; /* vmaxss -> vmulss, same operands */
    memcpy(fov_scaled+4,&rel,4);
    fov_scale=(float *)(void *)page;
    *fov_scale=1.0f;
    fov_clamp=clamp;
    return 0;
}

/* Shadow quality live (RNC_SITE_SHADOW_ATLAS, RNC_SITE_SHADOW_FRAME): the frame's call to the atlas
 * reset goes to a stub in the reset's padding, mov eax,[wanted]; mov [rdi],eax (rdi the atlas, its
 * largest size); jmp reset, `wanted` a dword in `page` holding `pixels`. The atlas's retry reset
 * (lights that did not fit) still calls the reset itself: the size changes between frames only. 0
 * when made (shadow_wanted set), -1 when a site differs or nothing is within reach (next start only). */
static int shadow_install(unsigned char *image, uint64_t size, unsigned char *page, size_t page_size, uint32_t pixels) {
    RncSiteMatch atlas, frame;
    if (!page || page_size<SHADOW_WANTED_AT+4 || rnc_site(image,size,RNC_SITE_SHADOW_ATLAS,&atlas,"Graphics") ||
        rnc_site(image,size,RNC_SITE_SHADOW_FRAME,&frame,"Graphics"))
        return -1;
    if (frame.ref[1]!=atlas.at+atlas.mark[0]) {
        puts("Graphics: the frame calls another shadow atlas reset; shadow_quality applies at the next start");
        return -1;
    }
    unsigned char *stub=image+atlas.at+atlas.mark[1], *call=image+frame.at+frame.mark[0];
    uint32_t *wanted=(uint32_t *)(void *)(page+SHADOW_WANTED_AT);
    const int64_t to_wanted=(int64_t)((uintptr_t)wanted-(uintptr_t)(stub+6)), to_stub=(int64_t)((uintptr_t)stub-(uintptr_t)(call+4));
    if (to_wanted<INT32_MIN || to_wanted>INT32_MAX || to_stub<INT32_MIN || to_stub>INT32_MAX) {
        puts("Graphics: the shadow size cannot be placed within reach; shadow_quality applies at the next start");
        return -1;
    }
    *wanted=pixels;
    /* mov eax,[rip+wanted]; mov [rdi],eax; jmp short reset (from stub+10 back to the mark) */
    unsigned char code[10]={0x8b,0x05,0,0,0,0, 0x89,0x07, 0xeb,0};
    const int32_t rel=(int32_t)to_wanted, call_rel=(int32_t)to_stub;
    memcpy(code+2,&rel,4);
    code[9]=(unsigned char)(int8_t)((int64_t)atlas.mark[0]-(int64_t)(atlas.mark[1]+10));
    memcpy(stub,code,sizeof(code));
    memcpy(call,&call_rel,4);
    shadow_wanted=wanted;
    return 0;
}

int rnc_graphics_install(unsigned char *image, uint64_t size, unsigned char *page, size_t page_size) {
    pthread_mutex_lock(&lock);
    base=image;
    image_writable=1;
    memset(slots,0,sizeof(slots));
    memset(available,0,sizeof(available));
    started=fov_patched=ssao_skipped=0;
    frames=0;
    ssao_entry=fov_clamp=NULL;
    shadow_wanted=NULL;
    RncSiteMatch post, tone, ssao, shadow;
    if (!rnc_site(image,size,RNC_SITE_POST_SWITCHES,&post,"Graphics") && post.ref[0]<=size-0x100 &&
        post.ref[1]<=size-2) {
        unsigned char *dbg=image+post.ref[0], *render=image+post.ref[1];
        const struct { int slot; unsigned char *at; unsigned size; } at[]={
            {SLOT_MOTION_BLUR,render+1,1}, {SLOT_DEPTH_OF_FIELD,dbg+0xe3,1}, {SLOT_FILM_GRAIN,dbg+0xe4,1},
            {SLOT_VIGNETTE,dbg+0xe2,1}, {SLOT_BLOOM,dbg+0xde,1}, {SLOT_AO,dbg+0xd2,1}, {SLOT_AMBIENT_SHADOW,dbg+0xd3,1}};
        for (size_t i=0;i<sizeof(at)/sizeof(*at);++i) { slots[at[i].slot].at=at[i].at; slots[at[i].slot].size=at[i].size; }
        for (int i=RNC_GFX_MOTION_BLUR;i<=RNC_GFX_AMBIENT_OCCLUSION;++i) available[i]=1;
        if (!rnc_site(image,size,RNC_SITE_TONE_CURVE,&tone,"Graphics")) {
            if (tone.ref[0]==post.ref[0]) {
                slots[SLOT_CONTRAST].at=dbg+0xec; slots[SLOT_CONTRAST].size=4;
                available[RNC_GFX_CONTRAST]=1;
            } else {
                puts("Graphics: the tone curve reads another struct; contrast stays the game's");
            }
        }
        if (!rnc_site(image,size,RNC_SITE_SSAO_PASS,&ssao,"Graphics")) {
            ssao_entry=image+ssao.at+ssao.mark[0];
            ssao_first=*ssao_entry;
        }
    }
    if (!fov_install(image,size,page,page_size)) available[RNC_GFX_FIELD_OF_VIEW]=1;
    const uint32_t ps4_shadow=1792;
    if (!rnc_site(image,size,RNC_SITE_SHADOW_SIZE,&shadow,"Graphics") && !memcmp(image+shadow.at+shadow.mark[0],&ps4_shadow,4)) {
        available[RNC_GFX_SHADOW_QUALITY]=1;
        uint32_t pixels=(uint32_t)rnc_graphics_setting(RNC_GFX_SHADOW_QUALITY);
        if (pixels<256 || pixels>2048) pixels=ps4_shadow;
        if (pixels!=ps4_shadow) {
            memcpy(image+shadow.at+shadow.mark[0],&pixels,4);
            printf("Graphics: shadow maps up to %ux%u (the game's: 1792)\n",pixels,pixels);
        }
        shadow_install(image,size,page,page_size,pixels);
    }
    for (int i=0;i<RNC_GFX_OPTIONS;++i) last[i]=available[i] ? rnc_graphics_setting(i) : defaults[i];
    apply_locked(0); /* the code patches now; the bytes from the first frame */
    int count=0;
    char text[512]="", *end=text;
    for (int i=0;i<RNC_GFX_OPTIONS;++i) {
        count+=available[i];
        if (available[i] && last[i]!=defaults[i] && end<text+sizeof(text)-48)
            end+=sprintf(end," %s=%d",names[i],last[i]);
    }
    printf("Graphics: %d of %d options available; not the game's own:%s\n",count,RNC_GFX_OPTIONS,text[0] ? text : " none");
    if (available[RNC_GFX_AMBIENT_OCCLUSION] && !ssao_entry) puts("Graphics: ambient_occlusion=0 keeps the SSAO pass running");
    image_writable=0;
    pthread_mutex_unlock(&lock);
    rnc_gpu_set_flip_hook(count ? frame_hook : NULL);
    return count ? 0 : -1;
}
