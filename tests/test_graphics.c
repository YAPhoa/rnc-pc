/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's own graphics options (src/runtime_graphics.c) on synthetic images of both known builds
 * (1.00 and 1.09), from the site table's patterns: the defaults change nothing but the shadow hook
 * (which stores the game's own size); another build's code
 * makes no option available and changes nothing; options set off write their bytes from the first
 * frame (after the game's RenderSettings constructor) and give the game's values back when on again;
 * ambient occlusion off skips the SSAO pass; the field of view patch scales SetFOV's angle (run here)
 * and 100 % restores the game's bytes; shadow_quality rewrites the shadow size before the start and,
 * live, the size the stub in the atlas reset's padding stores at each frame's reset (run here). */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_graphics.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdlib.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#if defined(__x86_64__) && !defined(_WIN32)
#define RUN_STUBS 1 /* SetFOV is run here (SysV x86-64) */
#endif

/* The settings the GPU library would hold (gpu/shim/rnc_settings.cpp). */
static int setting[RNC_GFX_OPTIONS];
static void defaults_set(void) {
    for (int i=0;i<RNC_GFX_OPTIONS;++i) setting[i]=defaults[i];
}
int rnc_graphics_setting(int option) { return setting[option]; }
static void (*flip_hook)(void);
void rnc_gpu_set_flip_hook(void (*hook)(void)) { flip_hook=hook; }

/* Where each build keeps what the sites name: the debug render struct, RenderSettings, SetFOV's
 * 0.001 and 1e-4, the shadow atlas. */
typedef struct { uint64_t dbg, render, floor, threshold, atlas; } BuildData;
static const BuildData data_of[RNC_BUILDS]={
    {0x4a3d660,0x4ee6cb8,0x2ef23cc,0x2ef23c8,0x4ba6260},
    {0x474f4a0,0x4bfcd10,0x2b9e508,0x2b9e504,0x48b6140},
};

static unsigned char *image, *page, *original;
static uint64_t size, map_size;

/* Executable, writable memory for an image (the code patches change its protection). */
static unsigned char *map_code(uint64_t bytes) {
#ifdef _WIN32
    unsigned char *p=VirtualAlloc(NULL,bytes,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
    assert(p);
#else
    unsigned char *p=mmap(NULL,bytes,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(p!=MAP_FAILED);
#endif
    return p;
}
static void unmap_code(unsigned char *p, uint64_t bytes) {
#ifdef _WIN32
    (void)bytes;
    VirtualFree(p,0,MEM_RELEASE);
#else
    munmap(p,bytes);
#endif
}
/* The code patches leave pages read-only: writable again for the next case. */
static void unprotect(void) {
#ifdef _WIN32
    DWORD old;
    assert(VirtualProtect(image,map_size,PAGE_EXECUTE_READWRITE,&old));
#else
    assert(!mprotect(image,map_size,PROT_READ|PROT_WRITE|PROT_EXEC));
#endif
}

/* A fresh image of build `b`, every site placed, the code writable again; the one before is freed. */
static void make_image(int b) {
    const BuildData *d=&data_of[b];
    if (image) unmap_code(image,map_size);
    size=site_image_size(b);
    if (d->render+0x10>size) size=d->render+0x10;
    size=(size+4095)&~(uint64_t)4095;
    map_size=size+4096;
    image=map_code(map_size);
    page=image+size;
    use_build(b,1);
    const uint64_t to_post[]={d->dbg,d->render}, to_tone[]={d->dbg}, to_fov[]={d->floor,d->threshold};
    place_site(image,RNC_SITE_POST_SWITCHES,b,to_post);
    place_site(image,RNC_SITE_TONE_CURVE,b,to_tone);
    place_site(image,RNC_SITE_SSAO_PASS,b,NULL);
    place_site(image,RNC_SITE_SET_FOV,b,to_fov);
    place_site(image,RNC_SITE_SHADOW_SIZE,b,NULL);
    place_site(image,RNC_SITE_SHADOW_ATLAS,b,NULL);
    const uint64_t to_atlas[]={data_of[b].atlas,sites[RNC_SITE_SHADOW_ATLAS].at[b].at};
    place_site(image,RNC_SITE_SHADOW_FRAME,b,to_atlas);
    const float floor=0.001f, threshold=1e-4f;
    memcpy(image+d->floor,&floor,4);
    memcpy(image+d->threshold,&threshold,4);
    free(original);
    original=malloc(size);
    assert(original);
    memcpy(original,image,size);
}
/* The game's static objects: RenderSettings {RenderEnable 1, MotionBlurEnable 1}. */
static void construct(int b) { image[data_of[b].render]=1; image[data_of[b].render+1]=1; }
static uint32_t u32_at(uint64_t at) { uint32_t v; memcpy(&v,image+at,4); return v; }

/* The shadow hook in build `b`: where the stub goes (the reset's padding) and the call's rel32. */
static uint64_t shadow_reset(int b) { return sites[RNC_SITE_SHADOW_ATLAS].at[b].at; }
static uint64_t shadow_stub(int b) { return shadow_reset(b)+0x13; }
static uint64_t shadow_call(int b) {
    Pattern p;
    assert(parse(sites[RNC_SITE_SHADOW_FRAME].at[b].pattern,&p) && p.marks==1);
    return sites[RNC_SITE_SHADOW_FRAME].at[b].at+p.mark[0];
}
/* `expect` with the hook made: the frame's call to the stub, the stub reading the size in the page. */
static void shadow_hooked(int b, unsigned char *expect) {
    const int32_t to_stub=(int32_t)((int64_t)shadow_stub(b)-(int64_t)(shadow_call(b)+4));
    const int32_t to_wanted=(int32_t)((int64_t)(size+SHADOW_WANTED_AT)-(int64_t)(shadow_stub(b)+6));
    unsigned char code[10]={0x8b,0x05,0,0,0,0,0x89,0x07,0xeb,0xe3};
    memcpy(code+2,&to_wanted,4);
    memcpy(expect+shadow_stub(b),code,10);
    memcpy(expect+shadow_call(b),&to_stub,4);
}
static uint32_t wanted(void) { uint32_t v; memcpy(&v,page+SHADOW_WANTED_AT,4); return v; }

#ifdef RUN_STUBS
/* The frame's reset of an atlas whose largest size is `before`, as the call goes now (the stub, then
 * the reset: here its jmp, rel32 0 in the test image, falls to the padding and the stub after it
 * that returns 0); the largest size after it. */
static int32_t run_frame_reset(int b, int32_t before) {
    int32_t atlas[16]={before};
    int32_t rel;
    memcpy(&rel,image+shadow_call(b),4);
    void (*reset)(int32_t *);
    void *entry=image+shadow_call(b)+4+rel;
    memcpy(&reset,&entry,sizeof(entry));
    reset(atlas);
    return atlas[0];
}
/* SetFOV(projection, radians) as the game calls it; the angle it stores at +0x74. */
static float run_set_fov(int b, float radians) {
    float projection[64]={0};
    void (*set_fov)(float *, float);
    void *entry=image+sites[RNC_SITE_SET_FOV].at[b].at;
    memcpy(&set_fov,&entry,sizeof(entry));
    set_fov(projection,radians);
    return projection[0x74/4];
}
#endif

static void test_build(int b) {
    const BuildData *d=&data_of[b];
    const RncSite *s=sites;
    const uint64_t ssao=s[RNC_SITE_SSAO_PASS].at[b].at, shadow=s[RNC_SITE_SHADOW_SIZE].at[b].at+10;
    Pattern fov_pattern;
    assert(parse(s[RNC_SITE_SET_FOV].at[b].pattern,&fov_pattern));
    const uint64_t clamp=s[RNC_SITE_SET_FOV].at[b].at+fov_pattern.mark[0];

    /* Defaults: every option available, nothing changes, at start or in any frame. */
    make_image(b);
    defaults_set();
    assert(rnc_graphics_install(image,size,page,4096)==0 && flip_hook==frame_hook);
    for (int i=0;i<RNC_GFX_OPTIONS;++i) assert(rnc_graphics_available(i));
    assert(rnc_graphics_live(RNC_GFX_FIELD_OF_VIEW) && rnc_graphics_live(RNC_GFX_CONTRAST) &&
           rnc_graphics_live(RNC_GFX_SHADOW_QUALITY) && !rnc_graphics_live(RNC_GFX_OPTIONS) &&
           !rnc_graphics_available(RNC_GFX_OPTIONS));
    /* The shadow hook is made at the game's own size, so a live change has it: the rest unchanged. */
    shadow_hooked(b,original);
    assert(!memcmp(image,original,size) && wanted()==1792 && u32_at(shadow)==1792);
    construct(b);
    memcpy(original,image,size);
    for (int f=0;f<3;++f) flip_hook();
    rnc_graphics_apply();
    assert(!memcmp(image,original,size) && wanted()==1792);
#ifdef RUN_STUBS
    assert(run_set_fov(b,1.0f)==1.0f && run_set_fov(b,0.0005f)==0.001f && run_set_fov(b,0.00005f)==0.0f);
    assert(run_frame_reset(b,1792)==1792);
#endif

    /* The other build's code: nothing is available, nothing changes, no hook. */
    make_image(b);
    use_build(!b,1);
    setting[RNC_GFX_MOTION_BLUR]=0;
    setting[RNC_GFX_FIELD_OF_VIEW]=120;
    setting[RNC_GFX_SHADOW_QUALITY]=2048;
    assert(rnc_graphics_install(image,size,page,4096)==-1 && !flip_hook);
    for (int i=0;i<RNC_GFX_OPTIONS;++i) assert(!rnc_graphics_available(i));
    assert(!rnc_graphics_live(RNC_GFX_SHADOW_QUALITY));
    rnc_graphics_apply();
    assert(!memcmp(image,original,size));
    use_build(b,1);

    /* A tone curve that reads another struct, SetFOV without its 0.001, another shadow size: those
     * options only are off, and their code stays the game's. */
    make_image(b);
    const uint64_t other[]={d->dbg+0x1000};
    place_site(image,RNC_SITE_TONE_CURVE,b,other);
    const float not_floor=0.002f;
    memcpy(image+d->floor,&not_floor,4);
    const uint32_t not_shadow=2048;
    memcpy(image+shadow,&not_shadow,4);
    memcpy(original,image,size);
    defaults_set();
    setting[RNC_GFX_FIELD_OF_VIEW]=120;
    setting[RNC_GFX_SHADOW_QUALITY]=1024;
    setting[RNC_GFX_CONTRAST]=1;
    assert(rnc_graphics_install(image,size,page,4096)==0);
    assert(!rnc_graphics_available(RNC_GFX_CONTRAST) && !rnc_graphics_available(RNC_GFX_FIELD_OF_VIEW) &&
           !rnc_graphics_available(RNC_GFX_SHADOW_QUALITY) && rnc_graphics_available(RNC_GFX_BLOOM) &&
           !rnc_graphics_live(RNC_GFX_SHADOW_QUALITY));
    flip_hook();
    assert(!memcmp(image,original,size));
    /* No page for the scale: no field of view, and shadow quality at the next start only. */
    make_image(b);
    defaults_set();
    setting[RNC_GFX_FIELD_OF_VIEW]=120;
    setting[RNC_GFX_SHADOW_QUALITY]=1024;
    assert(rnc_graphics_install(image,size,NULL,0)==0 && !rnc_graphics_available(RNC_GFX_FIELD_OF_VIEW));
    assert(rnc_graphics_available(RNC_GFX_SHADOW_QUALITY) && !rnc_graphics_live(RNC_GFX_SHADOW_QUALITY));
    assert(u32_at(shadow)==1024);
    memcpy(original+shadow,image+shadow,4);
    assert(!memcmp(image,original,size));
    /* Something else in the reset's padding, or the frame calling another reset: no hook, start only. */
    for (int k=0;k<2;++k) {
        make_image(b);
        if (k) {
            const uint64_t elsewhere[]={data_of[b].atlas,shadow_reset(b)+0x30};
            place_site(image,RNC_SITE_SHADOW_FRAME,b,elsewhere);
        } else {
            image[shadow_stub(b)+3]=0xcc;
        }
        memcpy(original,image,size);
        defaults_set();
        assert(rnc_graphics_install(image,size,page,4096)==0 && rnc_graphics_available(RNC_GFX_SHADOW_QUALITY));
        assert(!rnc_graphics_live(RNC_GFX_SHADOW_QUALITY) && !memcmp(image,original,size));
    }

    /* Everything away from the PS4's at start: the code patches and the shadow size at once, the bytes
     * from the first frame, after the game made RenderSettings (which would undo an earlier write). */
    make_image(b);
    for (int i=0;i<=RNC_GFX_AMBIENT_OCCLUSION;++i) setting[i]=0;
    setting[RNC_GFX_CONTRAST]=1;
    setting[RNC_GFX_FIELD_OF_VIEW]=125;
    setting[RNC_GFX_SHADOW_QUALITY]=2048;
    image[d->dbg+0xde]=1; /* -no_bloom on the command line */
    assert(rnc_graphics_install(image,size,page,4096)==0);
    assert(u32_at(shadow)==2048 && wanted()==2048 && image[ssao]==0xc3 && image[clamp+2]==0x59);
    float scale;
    memcpy(&scale,page,4);
    assert(scale==1.25f);
    int32_t rel;
    memcpy(&rel,image+clamp+4,4);
    assert(image+clamp+8+rel==page && !memcmp(image+clamp,original+clamp,2) && !memcmp(image+clamp+3,original+clamp+3,1));
    assert(image[d->render+1]==0 && image[d->dbg+0xe3]==0 && image[d->dbg+0xec]==0); /* not before the game runs */
    construct(b);
    flip_hook();
    assert(image[d->render+1]==0 && image[d->render]==1);
    assert(image[d->dbg+0xe3]==1 && image[d->dbg+0xe4]==1 && image[d->dbg+0xe2]==1 && image[d->dbg+0xde]==1 &&
           image[d->dbg+0xd2]==1 && image[d->dbg+0xd3]==1 && u32_at(d->dbg+0xec)==2);
    assert(image[d->dbg+0xdc]==0 && image[d->dbg+0xdd]==0 && image[d->dbg+0xe0]==0 && image[d->dbg+0xe5]==0);
#ifdef RUN_STUBS
    assert(run_set_fov(b,1.0f)==1.25f && run_set_fov(b,0.8f)==1.0f && run_set_fov(b,0.00005f)==0.0f);
#endif
    /* Something rewrites a byte (as RenderSettings' constructor would): back the next frame. */
    image[d->render+1]=1;
    image[d->dbg+0xe4]=0;
    flip_hook();
    assert(image[d->render+1]==0 && image[d->dbg+0xe4]==1);

    /* Live: each change shows at once, and on again gives the game's own values back (bloom keeps
     * the -no_bloom it had); 100 % puts SetFOV's bytes back, AO on its SSAO pass. */
    setting[RNC_GFX_MOTION_BLUR]=1;
    setting[RNC_GFX_BLOOM]=1;
    setting[RNC_GFX_AMBIENT_OCCLUSION]=1;
    setting[RNC_GFX_CONTRAST]=2;
    setting[RNC_GFX_FIELD_OF_VIEW]=80;
    rnc_graphics_apply();
    assert(image[d->render+1]==1 && image[d->dbg+0xde]==1 && image[d->dbg+0xd2]==0 && image[d->dbg+0xd3]==0 &&
           image[ssao]==original[ssao] && u32_at(d->dbg+0xec)==3 && image[d->dbg+0xe3]==1);
    memcpy(&scale,page,4);
    assert(scale==0.8f && image[clamp+2]==0x59);
#ifdef RUN_STUBS
    assert(run_set_fov(b,1.0f)==0.8f);
#endif
    setting[RNC_GFX_FIELD_OF_VIEW]=100;
    setting[RNC_GFX_CONTRAST]=0;
    for (int i=0;i<=RNC_GFX_AMBIENT_OCCLUSION;++i) setting[i]=1;
    flip_hook(); /* the page parsed the settings: the next frame applies them as well */
    assert(!memcmp(image+clamp,original+clamp,8) && u32_at(d->dbg+0xec)==0 && image[d->dbg+0xe3]==0 &&
           image[d->dbg+0xe4]==0 && image[d->dbg+0xe2]==0);
#ifdef RUN_STUBS
    assert(run_set_fov(b,1.0f)==1.0f && run_frame_reset(b,1792)==2048);
#endif
    /* Shadow quality live: the size for the next frame's reset, the start's immediate kept; back and
     * forth; a size out of range is ignored. */
    const unsigned char *stub_before=image+shadow_stub(b);
    unsigned char stub_bytes[10];
    memcpy(stub_bytes,stub_before,10);
    const int sizes[]={1024,2048,1792,2048,1024,4096,0};
    const uint32_t expect[]={1024,2048,1792,2048,1024,1024,1024};
    for (int i=0;i<7;++i) {
        setting[RNC_GFX_SHADOW_QUALITY]=sizes[i];
        if (i&1) rnc_graphics_apply(); else flip_hook();
        assert(wanted()==expect[i] && u32_at(shadow)==2048 && !memcmp(image+shadow_stub(b),stub_bytes,10));
#ifdef RUN_STUBS
        assert(run_frame_reset(b,2048)==(int32_t)expect[i]);
#endif
    }
    setting[RNC_GFX_SHADOW_QUALITY]=2048;
    flip_hook();
    assert(wanted()==2048);
    /* AO off again live: the pass is skipped again; with something else in its first byte it stays. */
    setting[RNC_GFX_AMBIENT_OCCLUSION]=0;
    rnc_graphics_apply();
    assert(image[ssao]==0xc3);
    unprotect();
    image[ssao]=0x90;
    setting[RNC_GFX_AMBIENT_OCCLUSION]=1;
    rnc_graphics_apply();
    assert(image[ssao]==0x90 && image[d->dbg+0xd2]==0);
    /* SetFOV's clamp changed by someone else: the field of view is off and the bytes stay. */
    unprotect();
    setting[RNC_GFX_FIELD_OF_VIEW]=110;
    image[clamp]=0xcc;
    rnc_graphics_apply();
    assert(image[clamp]==0xcc && image[clamp+2]==0x5f && !rnc_graphics_available(RNC_GFX_FIELD_OF_VIEW));
    unprotect();
    flip_hook=NULL;
}

int main(void) {
    for (int b=0;b<RNC_BUILDS;++b) test_build(b);
    unmap_code(image,map_size);
    free(original);
    puts("graphics options: ok");
    return 0;
}
