/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Camera sensitivity (src/runtime_controls.c) on synthetic images of both known builds (1.00 and
 * 1.09), from its site's pattern: at 100 % the game's bytes stay; other values jump to the stub,
 * which scales the yaw rate by camera_sensitivity and the pitch rate by both percentages (run
 * here: the end of the game's TurnRates with a prologue of the same frame); back at 100 % the game's
 * bytes return; another build's code, or the site across a cache line, makes the option unavailable
 * and changes nothing. Mouse look on the hero camera (test_mouse): the game's turn and takeover code
 * from their sites' patterns, run here through the stubs: the mouse's angle in the game's directions,
 * invert options and limits, the game's own turn after it, nothing written without motion, the
 * takeover's call passed through with the resting stick pushed the mouse's way only while it moves. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_controls.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#if defined(__x86_64__) && !defined(_WIN32)
#define RUN_STUBS 1 /* the turn rates are run here (SysV x86-64) */
#endif

/* The settings the GPU library would hold (gpu/shim/rnc_settings.cpp). */
static int setting[RNC_CTL_OPTIONS]={100,100};
int rnc_controls_setting(int option) { return setting[option]; }

/* TurnRates' frame before the site (push rbp; mov rbp,rsp; push r14; push rbx; sub rsp,0x10;
 * mov r14,rdx; mov rbx,rsi), the two signs stored where the game keeps them: (unused, &yaw, &pitch,
 * sign x, sign y). */
static const unsigned char prologue[]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x83,0xec,0x10,0x49,0x89,0xd6,
                                       0x48,0x89,0xf3,0xc5,0xfa,0x11,0x45,0xe8,0xc5,0xfa,0x11,0x4d,0xec};

/* Where the patched instruction is in the site of build `b`. */
static uint64_t turn_site_mark(int b) {
    Pattern p;
    assert(parse(turn_site.at[b].pattern,&p) && p.marks==1);
    return p.mark[0];
}

static unsigned char *image, *original;
static uint64_t size, map_size, entry;

/* Executable, writable memory: the image, then the stub's page and the data page. */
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

/* A fresh image of build `b` with the site at `at` (its address when 0) after the prologue, its
 * call aimed at a `ret`; the one before is freed. */
static uint64_t make_image(int b, uint64_t at) {
    Pattern p;
    const RncSiteAt *v=&turn_site.at[b];
    assert(parse(v->pattern,&p));
    if (!at) at=v->at;
    if (image) unmap_code(image,map_size);
    size=(at+p.length+64+4095)&~(uint64_t)4095;
    map_size=size+2*4096;
    image=map_code(map_size);
    for (size_t i=0;i<p.length;++i) image[at+i]=p.mask[i] ? p.bytes[i] : 0;
    const uint64_t ret=at+p.length+16;
    image[ret]=0xc3;
    const int32_t rel=(int32_t)(ret-(at+p.ref[0].at+4));
    memcpy(image+at+p.ref[0].at,&rel,4);
    entry=at-sizeof(prologue);
    memcpy(image+entry,prologue,sizeof(prologue));
    free(original);
    original=malloc(size);
    assert(original);
    memcpy(original,image,size);
    return at;
}
static int install(void) { return rnc_controls_install(image,size,image+size,image+size+4096,4096); }

#ifdef RUN_STUBS
/* The rates TurnRates stores for these speeds and stick signs. */
static void run(float yaw_speed, float pitch_speed, float sign_x, float sign_y, float *yaw, float *pitch) {
    void (*turn)(void *, float *, float *, float, float);
    void *code=image+entry;
    memcpy(&turn,&code,sizeof(code));
    *yaw=yaw_speed;
    *pitch=pitch_speed;
    turn(NULL,yaw,pitch,sign_x,sign_y);
}
#endif

static void test_build(int b) {
    /* At 100 %: available, the game's bytes. */
    const uint64_t at=make_image(b,0);
    use_build(b,1);
    setting[0]=setting[1]=100;
    assert(install()==0);
    assert(rnc_controls_available(RNC_CTL_CAMERA) && rnc_controls_available(RNC_CTL_CAMERA_VERTICAL));
    assert(!rnc_controls_available(RNC_CTL_OPTIONS) && !memcmp(image,original,size));
    rnc_controls_apply();
    assert(!memcmp(image,original,size));
#ifdef RUN_STUBS
    float yaw, pitch;
    run(210.0f,70.0f,1.0f,-1.0f,&yaw,&pitch);
    assert(yaw==210.0f && pitch==-70.0f);
#endif
    /* 200 % with the vertical at 150 % of it: a jump at the pitch's load, the rest the game's. */
    setting[RNC_CTL_CAMERA]=200;
    setting[RNC_CTL_CAMERA_VERTICAL]=150;
    rnc_controls_apply();
    const uint64_t site_at=at+turn_site_mark(b);
    assert(image[site_at]==0xe9 && !memcmp(image,original,site_at) &&
           !memcmp(image+site_at+5,original+site_at+5,size-site_at-5));
#ifdef RUN_STUBS
    run(210.0f,70.0f,-1.0f,1.0f,&yaw,&pitch);
    assert(yaw==-420.0f && pitch==210.0f);
    setting[RNC_CTL_CAMERA]=50; /* live: the factors only */
    setting[RNC_CTL_CAMERA_VERTICAL]=100;
    rnc_controls_apply();
    run(210.0f,70.0f,1.0f,1.0f,&yaw,&pitch);
    assert(yaw==105.0f && pitch==35.0f);
#endif
    /* Back at 100 %: the game's bytes. */
    setting[RNC_CTL_CAMERA]=100;
    setting[RNC_CTL_CAMERA_VERTICAL]=100;
    rnc_controls_apply();
    assert(!memcmp(image,original,size));

    /* Set before the start: the jump is there from the first frame. */
    make_image(b,0);
    setting[RNC_CTL_CAMERA_VERTICAL]=75;
    assert(install()==0 && image[site_at]==0xe9);
    setting[RNC_CTL_CAMERA_VERTICAL]=100;

    /* The other build's code: unavailable, nothing changes, the settings are ignored. */
    make_image(b,0);
    use_build(!b,1);
    setting[RNC_CTL_CAMERA]=200;
    assert(install()==-1 && !rnc_controls_available(RNC_CTL_CAMERA) && !rnc_controls_available(RNC_CTL_CAMERA_VERTICAL));
    rnc_controls_apply();
    assert(!memcmp(image,original,size));

    /* Not an exact build: found elsewhere; the patched instruction across a cache line refused. */
    use_build(b,0);
    make_image(b,0x40000+64-turn_site_mark(b)+16);
    assert(install()==0 && image[0x40000+64+16]==0xe9);
    make_image(b,0x40000+64-turn_site_mark(b)-4);
    assert(install()==-1 && !rnc_controls_available(RNC_CTL_CAMERA));
    rnc_controls_apply();
    assert(!memcmp(image,original,size));
    setting[RNC_CTL_CAMERA]=100;
}

/* --- mouse look on the hero camera ------------------------------------------------------------- */

/* The game's code at both hero camera sites, run here. The turn: its pattern with its rip-relative
 * constants (1/2pi, 0.5, -2pi) aimed at copies of the game's and its branches at an epilogue. The
 * takeover: its pattern inside the frame of the camera's update (rbx the camera, r14 its owner, dt
 * at [rbp-0x2c], the turn rates at [rbp-0x24] / [rbp-0x28]), its TurnRates call aimed at a stand-in
 * that stores 10 and 5 degrees a second, the degree constant aimed at the game's value, its branch
 * at the epilogue (which returns the takeover's al). The player options' getter points at
 * `options` (+0x10 user 0). */
enum { TURN_AT=0x1000, UPDATE_AT=0x2000, TAKEOVER_AT=0x2020, RATES_AT=0x2f00, OPTIONS_AT=0x3000,
       OPTIONS=0x3800, CONSTANTS=0x3f00, MOUSE_IMAGE=0x4000 };
static uint64_t site_length(int index, int b) {
    Pattern p;
    assert(parse(sites[index].at[b].pattern,&p));
    return p.length;
}
/* The holes (4 unmasked bytes) of site `index` at `at`, in order, as rel32s to `targets`. */
static void aim_holes(int index, int b, uint64_t at, const uint64_t *targets, int count) {
    Pattern p;
    assert(parse(sites[index].at[b].pattern,&p));
    int n=0;
    for (size_t i=0;i+4<=p.length;++i) {
        if (p.mask[i] || p.mask[i+1] || p.mask[i+2] || p.mask[i+3]) continue;
        assert(n<count);
        const int32_t rel=(int32_t)((int64_t)targets[n++]-(int64_t)(at+i+4));
        memcpy(image+at+i,&rel,4);
        i+=3;
    }
    assert(n==count);
}
static unsigned char *options;
static void make_mouse_image(int b) {
    if (image) unmap_code(image,map_size);
    size=MOUSE_IMAGE;
    map_size=size+2*4096;
    image=map_code(map_size);
    const float constants[]={0.15915494f,0.5f,-6.2831855f,0.017453292f};
    memcpy(image+CONSTANTS,constants,sizeof(constants));
    const uint64_t c[]={CONSTANTS,CONSTANTS+4,CONSTANTS+8,CONSTANTS+12};
    /* The turn: its jb and jbe land at the pattern's end and 0x93 past it. */
    static const unsigned char turn_epilogue[]={0x48,0x83,0xc4,0x08,0x5b,0x5d,0xc3}; /* add rsp,8; pop rbx; pop rbp */
    place_site_at(image,RNC_SITE_HERO_CAMERA_TURN,b,TURN_AT,NULL);
    aim_holes(RNC_SITE_HERO_CAMERA_TURN,b,TURN_AT,c,3);
    const uint64_t turn_end=TURN_AT+site_length(RNC_SITE_HERO_CAMERA_TURN,b);
    memcpy(image+turn_end,turn_epilogue,sizeof(turn_epilogue));
    memcpy(image+turn_end+0x93,turn_epilogue,sizeof(turn_epilogue));
    /* The update around the takeover: push rbp; mov rbp,rsp; push r15; push r14; push rbx;
     * sub rsp,0x18; mov rbx,rdi; mov r14,rsi; vmovss [rbp-0x2c],xmm0; lea rsi,[rbp-0x24];
     * lea rdx,[rbp-0x28]; then the site; then add rsp,0x18; pop rbx; pop r14; pop r15; pop rbp. */
    static const unsigned char frame[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x18,0x48,0x89,
                                        0xfb,0x49,0x89,0xf6,0xc5,0xfa,0x11,0x45,0xd4,0x48,0x8d,0x75,0xdc,0x48,0x8d,
                                        0x55,0xd8};
    static const unsigned char epilogue[]={0x48,0x83,0xc4,0x18,0x5b,0x41,0x5e,0x41,0x5f,0x5d,0xc3};
    assert(UPDATE_AT+sizeof(frame)==TAKEOVER_AT);
    memcpy(image+UPDATE_AT,frame,sizeof(frame));
    place_site_at(image,RNC_SITE_HERO_CAMERA_TAKEOVER,b,TAKEOVER_AT,NULL);
    const uint64_t takeover_end=TAKEOVER_AT+site_length(RNC_SITE_HERO_CAMERA_TAKEOVER,b);
    aim_holes(RNC_SITE_HERO_CAMERA_TAKEOVER,b,TAKEOVER_AT,(uint64_t[]){RATES_AT,c[3],takeover_end},3);
    memcpy(image+takeover_end,epilogue,sizeof(epilogue));
    static const unsigned char rates[]={0xc7,0x06,0x00,0x00,0x20,0x41,  /* mov dword [rsi],10.0f */
                                        0xc7,0x02,0x00,0x00,0xa0,0x40,  /* mov dword [rdx],5.0f */
                                        0xc3};
    memcpy(image+RATES_AT,rates,sizeof(rates));
    place_site_at(image,RNC_SITE_PLAYER_OPTIONS,b,OPTIONS_AT,(uint64_t[]){OPTIONS-0x10});
    options=image+OPTIONS;
    free(original);
    original=malloc(size);
    assert(original);
    memcpy(original,image,size);
}

#ifdef RUN_STUBS
static float get(const unsigned char *c, unsigned o) { float v; memcpy(&v,c+o,4); return v; }
static void put(unsigned char *c, unsigned o, float v) { memcpy(c+o,&v,4); }
static int near(float a, float b) { return fabsf(a-b)<1e-5f; }
typedef void (*TurnFn)(unsigned char *camera, float dt);
typedef unsigned char (*UpdateFn)(unsigned char *camera, void *owner, float dt);
static void turn(unsigned char *camera, float dt) {
    TurnFn f;
    void *code=image+TURN_AT;
    memcpy(&f,&code,sizeof(code));
    f(camera,dt);
}
/* The camera's takeover in its vtable (+0xc0): what it was called with, and its answer. */
static struct { unsigned char *camera; void *owner; float stick_x, stick_y, yaw_rate, pitch_rate, dt; int calls;
                unsigned char answer; } seen;
static unsigned char ABI fake_takeover(unsigned char *camera, void *owner, float yaw_rate, float pitch_rate, float dt) {
    seen.camera=camera; seen.owner=owner; seen.yaw_rate=yaw_rate; seen.pitch_rate=pitch_rate; seen.dt=dt;
    seen.stick_x=get(camera,0x25c); seen.stick_y=get(camera,0x260);
    ++seen.calls;
    return seen.answer;
}
static unsigned char update(unsigned char *camera, float dt) {
    UpdateFn f;
    void *code=image+UPDATE_AT;
    memcpy(&f,&code,sizeof(code));
    return f(camera,camera+0x100,dt);
}
#endif

static void test_mouse(int b) {
    make_mouse_image(b);
    use_build(b,0);
    install();
    /* Both sites jump to their stubs (the takeover's sixth byte a nop); nothing else changed. */
    Pattern p;
    assert(parse(sites[RNC_SITE_HERO_CAMERA_TAKEOVER].at[b].pattern,&p));
    const uint64_t call=TAKEOVER_AT+p.mark[0];
    assert(image[TURN_AT]==0xe9 && image[call]==0xe9 && image[call+5]==0x90);
    assert(!memcmp(image,original,TURN_AT) && !memcmp(image+TURN_AT+5,original+TURN_AT+5,call-TURN_AT-5) &&
           !memcmp(image+call+6,original+call+6,size-call-6));
#ifdef RUN_STUBS
    const float deg=0.017453292f;
    unsigned char camera[0x300], before[0x300];
    void *vtable[0x100/8]={0};
    vtable[0xc0/8]=(void *)fake_takeover;
    memset(camera,0,sizeof(camera));
    void *vp=vtable;
    memcpy(camera,&vp,8);
    put(camera,0x29c,0.5f); put(camera,0x2a4,1.0f); put(camera,0x2b4,-10.0f); put(camera,0x2b8,10.0f);
    put(camera,0x2a0,0.1f); put(camera,0x2ac,-0.5f); put(camera,0x2b0,0.5f);
    rnc_controls_mouse_drop();
    /* The turn without motion: only the game's dt x speed (dt survives the call); counted. */
    unsigned turns=rnc_controls_mouse_turns();
    turn(camera,0.25f);
    assert(rnc_controls_mouse_turns()==turns+1 && near(get(camera,0x29c),0.75f) && get(camera,0x2a0)==0.1f);
    /* With motion: right lowers the yaw, down raises the pitch, then the game's turn. */
    rnc_controls_mouse_move(10.0f,5.0f);
    turn(camera,0.25f);
    assert(near(get(camera,0x29c),1.0f-10*deg) && near(get(camera,0x2a0),0.1f+5*deg));
    rnc_controls_mouse_move(-100.0f,100.0f); /* the pitch stops at its upper limit */
    turn(camera,0.0f);
    assert(near(get(camera,0x29c),1.0f+90*deg) && get(camera,0x2a0)==0.5f);
    put(camera,0x2a0,0.7f); /* outside: the mouse never takes it further out, only back */
    rnc_controls_mouse_move(0,10.0f);
    turn(camera,0.0f);
    assert(get(camera,0x2a0)==0.7f);
    rnc_controls_mouse_move(0,-10.0f);
    turn(camera,0.0f);
    assert(near(get(camera,0x2a0),0.7f-10*deg));
    put(camera,0x2b4,-0.2f); put(camera,0x2b8,0.2f); put(camera,0x29c,0.1f); /* a held yaw too */
    rnc_controls_mouse_move(-50.0f,0);
    turn(camera,0.0f);
    assert(get(camera,0x29c)==0.2f);
    put(camera,0x2b4,-10.0f); put(camera,0x2b8,10.0f);
    options[8]=options[9]=1; /* INVERT CAMERA HORIZONTAL and VERTICAL */
    put(camera,0x29c,0.0f); put(camera,0x2a0,0.0f);
    rnc_controls_mouse_move(10.0f,5.0f);
    turn(camera,0.0f);
    assert(near(get(camera,0x29c),10*deg) && near(get(camera,0x2a0),-5*deg));
    options[8]=options[9]=0;
    /* Motion dropped is not turned. */
    rnc_controls_mouse_move(50.0f,50.0f);
    rnc_controls_mouse_drop();
    memcpy(before,camera,sizeof(camera));
    turn(camera,0.0f);
    assert(!memcmp(before,camera,sizeof(camera)));

    /* The takeover without the mouse: the game's call as it was (the camera, its owner, the rates in
     * radians, dt, the answer in al), counted, the stick untouched. */
    turns=rnc_controls_mouse_turns();
    memcpy(before,camera,sizeof(camera));
    memset(&seen,0,sizeof(seen));
    seen.answer=1;
    assert(update(camera,0.03125f)==1);
    assert(seen.calls==1 && seen.camera==camera && seen.owner==camera+0x100 && seen.dt==0.03125f);
    assert(near(seen.yaw_rate,10*deg) && near(seen.pitch_rate,5*deg) && seen.stick_x==0 && seen.stick_y==0);
    assert(rnc_controls_mouse_turns()==turns+1 && !memcmp(before,camera,sizeof(camera)));
    seen.answer=0;
    assert(update(camera,0.03125f)==0);
    /* While the mouse moves the resting stick reads pushed its way for the call, then rests again. */
    rnc_controls_mouse_move(-3.0f,4.0f);
    assert(update(camera,0.03125f)==0 && near(seen.stick_x,-0.6f) && near(seen.stick_y,0.8f));
    assert(!memcmp(before,camera,sizeof(camera)));
    turn(camera,0.0f); /* the turn takes the motion; the mouse still counts as moving a while */
    seen.stick_x=seen.stick_y=0;
    update(camera,0.03125f);
    assert(near(seen.stick_x,-0.6f) && near(seen.stick_y,0.8f));
    /* A stick the player pushes is left as it is. */
    put(camera,0x25c,0.5f);
    update(camera,0.03125f);
    assert(seen.stick_x==0.5f && seen.stick_y==0 && get(camera,0x25c)==0.5f);
    put(camera,0x25c,0);
    /* MOUSE_HOLD_US after the last motion, or once dropped, the stick rests. */
    rnc_controls_mouse_drop();
    update(camera,0.03125f);
    assert(seen.stick_x==0 && seen.stick_y==0);
#endif
    /* Another build's code: no jump, nothing changes. */
    make_mouse_image(b);
    use_build(!b,0);
    install();
    assert(!memcmp(image,original,size));
}

int main(void) {
    for (int b=0;b<RNC_BUILDS;++b) test_build(b);
    for (int b=0;b<RNC_BUILDS;++b) test_mouse(b);
    unmap_code(image,map_size);
    free(original);
    puts("controls: ok");
    return 0;
}
