/* SPDX-License-Identifier: GPL-2.0-or-later */
/* R&C's frame rate (src/runtime_frame_rate.c): another build's bytes are left alone; frame_rate=60
 * patches the pacer's n, the nominal frame time and (above 60 only) the clock floor, and lets the
 * UI tick capture the UI when no movie frame is due; videos hold 30 FPS until they end, once the
 * game has set up its pacer; the enemy blends made for one 30 FPS frame (flamethrower bots' aim and
 * sweep return, hover lean) read constants for the rate from the stub page and keep the shared ones;
 * the aim param sets of the flamethrower bots, ranged attacks, Snagglebeast flames and flying melee
 * leave a param to the actor's TargetingAimAngle when it writes it this frame, each family patched
 * whole or not at all (the stub is run against fake game functions); the camera shake's phase step
 * gives new targets at 30 FPS's rhythm at any rate (its stub run as the game's advance and kick would)
 * and keeps the shipped step for a Frequency not above 0. Both known builds (1.00 and 1.09), from the
 * site table's patterns. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_frame_rate.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdlib.h>
#if defined(__x86_64__) && !defined(_WIN32)
#include <sys/mman.h>
#define RUN_STUBS 1 /* the stubs are executed here (SysV x86-64) */
#endif

static float read_float(const unsigned char *image, size_t at) { float v; memcpy(&v,image+at,4); return v; }
static void write_float(unsigned char *image, size_t at, float v) { memcpy(image+at,&v,4); }
static void pause_ms(long ms) { struct timespec t={ms/1000,(ms%1000)*1000000}; nanosleep(&t,NULL); }
/* Waits up to a second for the pacer's n to become `n`. */
static int pacer_becomes(const volatile float *field, float n) {
    for (int i=0;i<100;++i) {
        if (*field==n) return 1;
        pause_ms(10);
    }
    return 0;
}

#ifdef RUN_STUBS
static int64_t nearest(float v) { return (int64_t)(v<0 ? v-0.5f : v+0.5f); }
/* The tick's stub as the tick calls it: rbp the tick's frame, rdi the movie, xmm0 deltaT; it ends
 * in the movie's Advance (vtable +0xc8), here a ret. */
static void run_tick_stub(const unsigned char *stub, void *movie, unsigned char *frame, float delta) {
    __asm__ volatile("sub $128,%%rsp\n\tpush %%rbp\n\tmov %1,%%rbp\n\tmov %0,%%rdi\n\tmovss %2,%%xmm0\n\t"
                     "call *%3\n\tpop %%rbp\n\tadd $128,%%rsp"
                     :: "r"(movie), "r"(frame), "x"(delta), "r"(stub)
                     : "rax","rcx","rdi","xmm0","xmm1","memory","cc");
}
/* Advance's clock add as Advance reaches it: r13 the movie, xmm2 deltaT; it returns through the ret
 * put where Advance goes on. */
static void run_clock_add(const unsigned char *at, void *movie, float delta) {
    __asm__ volatile("sub $128,%%rsp\n\tmov %0,%%r13\n\tmovss %1,%%xmm2\n\tcall *%2\n\tadd $128,%%rsp"
                     :: "r"(movie), "x"(delta), "r"(at)
                     : "rax","rbx","rcx","r13","xmm0","xmm1","xmm2","xmm3","memory","cc");
}
#endif

/* Where each build keeps the data the sites name: the pacer object and its
 * init, the 1/60 s clock floor, the nominal and scaled frame times, the UI carry, GFx's 1e6. */
typedef struct { uint64_t pacer, init, floor, nominal, scaled, carry, us; } BuildData;
static const BuildData data_of[RNC_BUILDS]={
    {0x4a49a60,0x17b7620,0x2ee24b0,0x3b07020,0x3b0701c,0x4d502c0,0x2f726e4},
    {0x475bc08,0x17233e0,0x2a5fe50,0x3a875b8,0x3a875b4,0x4a5f8e0,0x2c41d08},
};
/* The enemy blends: per build the constant each load reads (in mark order) and its value. */
static const float shipped_lean=57.2957763671875f; /* (float)(180/pi) */
typedef struct { int site; unsigned loads; uint64_t ref[RNC_BUILDS][3]; float value[RNC_BUILDS][3]; } BlendData;
static const BlendData blends_of[]={
    {RNC_SITE_BOT_AIM_BLEND,3,{{0x2d9de28,0x2d9de24,0x2d9de24},{0x2838684,0x2838680,0x2838680}},
     {{0.05f,0.1f,0.1f},{0.05f,0.1f,0.1f}}},
    {RNC_SITE_BOT_SWEEP_RETURN,2,{{0x2d9de60,0x2d9de64},{0x28386c4,0x28386c8}},{{0.9f,0.1f},{0.9f,0.1f}}},
    {RNC_SITE_HOVER_LEAN,1,{{0x2da1118},{0x28422c4}},{{shipped_lean},{shipped_lean}}},
    {RNC_SITE_HELI_AIM_BLEND,2,{{0x2d9e574,0x2d9e578},{0x2839694,0x2839690}},{{0.9f,0.1f},{0.1f,0.9f}}},
    {RNC_SITE_TRANSPORT_AIM_BLEND,2,{{0x2d9e75c,0x2d9e760},{0x283a0ac,0x283a0a8}},{{0.9f,0.1f},{0.1f,0.9f}}},
    {RNC_SITE_TURRET_AIM_BLEND,2,{{0x2d9e874,0x2d9e878},{0x283a584,0x283a580}},{{0.9f,0.1f},{0.1f,0.9f}}},
    {RNC_SITE_MELEE_FLYING_AIM_BLEND,2,{{0x2da25c0,0x2da25c4},{0x2846a50,0x2846a4c}},{{0.9f,0.1f},{0.1f,0.9f}}},
};
enum { BLEND_SITES=sizeof(blends_of)/sizeof(*blends_of) };
static int near(float a, double b) { return a>b-1e-6*(1+(b<0 ? -b : b)) && a<b+1e-6*(1+(b<0 ? -b : b)); }
/* What a shipped factor becomes at 60 FPS. */
static double at_60(float v) {
    if (v==0.9f) return sqrt(0.9f);                     /* x = 0.9 x + ...: keep 0.9^(1/2) */
    if (v==0.05f) return 1.0-sqrt(1.0-0.05f);           /* += k (target - x): 1 - (1 - k)^(1/2) */
    if (v==0.1f) return 1.0-sqrt(1.0-0.1f);             /* both forms: 0.1 (1 - keep) / 0.1 */
    return v*2.0;                                        /* the lean's one-frame yaw */
}
/* The constant the load at mark `i` of a patched site reads. */
static float load_value(const unsigned char *image, const RncSiteMatch *m, unsigned i) {
    int32_t rel; memcpy(&rel,image+m->at+m->mark[i],4);
    return read_float(image+m->at+m->mark[i]+4+rel,0);
}
/* The site's bytes equal `original`'s but for its marked rel32s. */
static int same_but_loads(const unsigned char *image, const unsigned char *original, const RncSiteMatch *m, size_t length) {
    for (size_t i=0;i<length;++i) {
        int in_load=0;
        for (unsigned k=0;k<m->marks;++k) in_load|=i>=m->mark[k] && i<m->mark[k]+4;
        if (!in_load && image[m->at+i]!=original[m->at+i]) return 0;
    }
    return 1;
}
static size_t site_length(int index, int b) { Pattern p; assert(parse(sites[index].at[b].pattern,&p)); return p.length; }
/* Places the blend sites and their shipped constants. */
static void place_blends(unsigned char *image, int b) {
    for (int i=0;i<BLEND_SITES;++i) {
        const BlendData *e=&blends_of[i];
        place_site(image,e->site,b,e->ref[b]);
        for (unsigned k=0;k<e->loads;++k) write_float(image,e->ref[b][k],e->value[b][k]);
    }
}

static void test_build(int b) {
    const BuildData *d=&data_of[b];
    uint64_t size=site_image_size(b);
    if (d->carry+8>size) size=d->carry+8;
    if (d->pacer+0x40>size) size=d->pacer+0x40;
    const uint64_t stub_size=4096;
#ifdef RUN_STUBS
    unsigned char *image=mmap(NULL,size+stub_size,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(image!=MAP_FAILED);
#else
    unsigned char *image=calloc(1,size+stub_size);
    assert(image);
#endif
    unsigned char *stub=image+size;
    use_build(b,1);
    pacer_n=NULL;
    const float us=1e6f, thirtieth=1.0f/30.0f;
    const double sixtieth=1.0/60.0;
    const uint64_t to_pacer[]={d->pacer,d->init}, to_floor[]={d->floor}, to_times[]={d->nominal,d->scaled},
                   to_carry[]={d->carry}, to_us[]={d->us};
    const uint64_t params=place_site(image,RNC_SITE_RENDER_PARAMS,b,NULL);
    place_site(image,RNC_SITE_PACER,b,to_pacer);
    place_site(image,RNC_SITE_CLOCK_FLOOR,b,to_floor);
    place_site(image,RNC_SITE_FRAME_TIME,b,to_times);
    const uint64_t tick_at=place_site(image,RNC_SITE_UI_TICK,b,to_carry);
    const uint64_t clock_at=place_site(image,RNC_SITE_GFX_CLOCK,b,to_us);
    place_blends(image,b);
    memcpy(image+d->us,&us,4);
    memcpy(image+d->floor,&sixtieth,8);
    write_float(image,d->nominal,thirtieth);
    write_float(image,d->scaled,thirtieth);
    RncSiteMatch tick, clock;
    assert(!rnc_site(image,size,RNC_SITE_UI_TICK,&tick,"test") && tick.at==tick_at && tick.marks==(b==RNC_BUILD_100 ? 4u : 3u));
    assert(!rnc_site(image,size,RNC_SITE_GFX_CLOCK,&clock,"test") && clock.at==clock_at && clock.marks==2);
    unsigned char *const skip=image+tick.at+tick.mark[0], *const patch=image+clock.at+clock.mark[0],
                  *const done=image+clock.at+clock.mark[1];
    const unsigned char skip_was=*skip;
    unsigned char *original=malloc(size);
    assert(original);
    memcpy(original,image,size);

    /* The other build's code: nothing changes, the UI tick neither. */
    use_build(!b,1);
    assert(rnc_frame_rate_install(image,size,60,stub,stub_size)==-1 && !pacer_n);
    assert(!memcmp(image,original,size));
    use_build(b,1);
    /* A pacer n that is not 2.0, or a frame time that is not 1/30: nothing changes. */
    write_float(image,params+3,1.5f);
    assert(rnc_frame_rate_install(image,size,60,stub,stub_size)==-1 && !pacer_n);
    write_float(image,params+3,2.0f);
    write_float(image,d->scaled,0.05f);
    assert(rnc_frame_rate_install(image,size,60,stub,stub_size)==-1 && !pacer_n);
    write_float(image,d->scaled,thirtieth);
    assert(!memcmp(image,original,size));

    /* A UI clock whose 1e6 differs, or with no stub, is left alone. */
    write_float(image,d->us,1e5f);
    assert(ui_clock_install(image,size,stub,stub_size,&tick,&clock)==-1);
    write_float(image,d->us,us);
    assert(ui_clock_install(image,size,NULL,0,&tick,&clock)==-1);
    assert(!memcmp(image,original,size));

    assert(rnc_frame_rate_install(image,size,60,stub,stub_size)==0 && pacer_n==(float *)(image+d->pacer+0x1c));
    /* The tick's Advance call(s) go through the stub (call rel32; nop), Advance's clock add jumps to
     * the other one; the rest of the add is int3 up to where Advance goes on. */
    for (unsigned site=2;site<tick.marks;++site) {
        const unsigned char *call=image+tick.at+tick.mark[site];
        int32_t rel; memcpy(&rel,call+1,4);
        assert(call[0]==0xe8 && call[5]==0x90 && call+5+rel==stub);
    }
    int32_t rel; memcpy(&rel,patch+1,4);
    assert(patch[0]==0xe9 && patch+5+rel==stub+64);
    assert(!memcmp(image+clock.at,original+clock.at,clock.mark[0]));
    for (unsigned char *i=patch+5;i<done;++i) assert(*i==0xcc);
#ifdef RUN_STUBS
    {
        /* The root movie: the tick records it with its real frame time t - carry, and Advance
         * adds that to its clock (not deltaT); then another movie's Advance adds its deltaT. */
        static uint64_t root[0x60], other_movie[0x60], vtable[0x20];
        unsigned char frame[256];
        const unsigned char saved=*done;
        *done=0xc3;
        stub[200]=0xc3;
        vtable[0xc8/8]=(uint64_t)(uintptr_t)(stub+200);
        memset(root,0,sizeof(root)); memset(other_movie,0,sizeof(other_movie));
        root[0]=other_movie[0]=(uint64_t)(uintptr_t)vtable;
        const float t=0.025f, carry=0.0083f, delta=1.0f/30.0f; /* 25 ms incl. the carry: one movie frame */
        write_float(image,d->carry,carry);
        const int8_t slot=(int8_t)image[tick.at+tick.mark[1]];
        memcpy(frame+128+slot,&t,4);
        run_tick_stub(stub,root,frame+128,delta);
        assert(ui_clock.movie==(uint64_t)(uintptr_t)root && ui_clock.us==nearest((t-carry)*1e6f));
        run_clock_add(patch,root,delta);
        assert(root[0x258/8]==(uint64_t)nearest((t-carry)*1e6f) && !ui_clock.movie);
        run_clock_add(patch,other_movie,delta);
        assert(other_movie[0x258/8]==(uint64_t)(delta*1e6f));
        run_clock_add(patch,root,0.0f); /* not after a tick: its own (0) */
        assert(root[0x258/8]==(uint64_t)nearest((t-carry)*1e6f));
        *done=saved;
    }
#endif
    /* The UI tick's jbe (skip when no movie frame is due) became jb (skip a negative or NaN advance
     * only); the rounding and the rest of the tick are untouched. */
    assert(*skip==(skip_was==0x86 ? 0x82 : 0x72));
    assert(!memcmp(image+tick.at,original+tick.at,tick.mark[0]));
    assert(read_float(image,params+3)==1.0f); /* n */
    assert(read_float(image,d->nominal)==VBLANK_PERIOD && read_float(image,d->scaled)==VBLANK_PERIOD);
    assert(!memcmp(image+d->floor,&sixtieth,8)); /* 60 keeps the 1/60 floor */

    /* The enemy blends read their 60 FPS constants from the stub page; the shared ones stay. */
    for (int i=0;i<BLEND_SITES;++i) {
        const BlendData *e=&blends_of[i];
        RncSiteMatch m;
        assert(!rnc_site(image,size,e->site,&m,"test") && m.marks==e->loads);
        for (unsigned k=0;k<e->loads;++k) {
            assert(near(load_value(image,&m,k),at_60(e->value[b][k])));
            assert(read_float(image,e->ref[b][k])==e->value[b][k]);
        }
        assert(same_but_loads(image,original,&m,site_length(e->site,b)));
    }
    {
        /* Two frames at 60 move as far as one at 30: the k blends, and the sweep return (fixed
         * point 0.5). */
        RncSiteMatch aim, sweep;
        assert(!rnc_site(image,size,RNC_SITE_BOT_AIM_BLEND,&aim,"test") && !rnc_site(image,size,RNC_SITE_BOT_SWEEP_RETURN,&sweep,"test"));
        for (unsigned i=0;i<2;++i) {
            const double k=i ? 0.1f : 0.05f, k60=load_value(image,&aim,i), x60=k60+(1-k60)*k60;
            assert(x60>k-1e-6 && x60<k+1e-6);
        }
        const double keep=load_value(image,&sweep,0), add=load_value(image,&sweep,1), p=0.2,
                     p30=0.9f*p+0.1f*0.5, p60=keep*(keep*p+add*0.5)+add*0.5;
        assert(p60>p30-1e-6 && p60<p30+1e-6);
    }

    /* Before the game sets up its pacer (n 0), a video leaves it alone, and so does its end. */
    rnc_frame_rate_video();
    pause_ms(400);
    assert(read_float(image,d->pacer+0x1c)==0.0f);
    /* The pacer runs at 60; a video holds 30 FPS; once it ends 60 returns. */
    write_float(image,d->pacer+0x1c,1.0f);
    rnc_frame_rate_video();
    assert(read_float(image,d->pacer+0x1c)==2.0f);
    pause_ms(120); /* still playing: no copy for less than a quarter second */
    rnc_frame_rate_video();
    assert(read_float(image,d->pacer+0x1c)==2.0f);
    assert(pacer_becomes((volatile float *)(image+d->pacer+0x1c),1.0f));
    assert(read_float(image,d->nominal)==VBLANK_PERIOD); /* the nominal frame time stays at 60 */
    pause_ms(100);
    pacer_n=NULL; /* the watcher thread stays; it finds no pacer from here on */

    /* The blends alone: none at 30 or without a stub; a constant that differs keeps its site. */
    {
        unsigned char *copy=calloc(1,size+stub_size);
        assert(copy);
        memcpy(copy,original,size);
        assert(blends_install(copy,size,30,copy+size,stub_size)==0 && !memcmp(copy,original,size));
        assert(blends_install(copy,size,60,NULL,0)==0 && !memcmp(copy,original,size));
        const uint64_t lean_at=blends_of[2].ref[b][0];
        write_float(copy,lean_at,57.0f);
        assert(blends_install(copy,size,60,copy+size,stub_size)==BLEND_SITES-1);
        RncSiteMatch lean;
        assert(!rnc_site(copy,size,RNC_SITE_HOVER_LEAN,&lean,"test"));
        assert(!memcmp(copy+lean.at,original+lean.at,site_length(RNC_SITE_HOVER_LEAN,b)));
        assert(read_float(copy,lean_at)==57.0f);
        free(copy);
    }
    free(original);

    /* 120 FPS also lowers the clock floor; an unknown build (APP_VER only) finds the sites by a
     * search when they moved. */
    unsigned char *moved=calloc(1,size);
    assert(moved);
    use_build(b,0);
    place_site(moved,RNC_SITE_RENDER_PARAMS,b,NULL);
    place_site(moved,RNC_SITE_PACER,b,to_pacer);
    const uint64_t floor_at=place_site_at(moved,RNC_SITE_CLOCK_FLOOR,b,sites[RNC_SITE_CLOCK_FLOOR].at[b].at+0x40,to_floor);
    place_site(moved,RNC_SITE_FRAME_TIME,b,to_times);
    memcpy(moved+d->floor,&sixtieth,8);
    write_float(moved,d->nominal,thirtieth);
    write_float(moved,d->scaled,thirtieth);
    RncSiteMatch m;
    assert(!rnc_site(moved,size,RNC_SITE_CLOCK_FLOOR,&m,"test") && m.at==floor_at && m.ref[0]==d->floor);
    assert(rnc_frame_rate_install(moved,size,120,NULL,0)==0); /* no UI tick: the UI keeps 30 Hz */
    double floor; memcpy(&floor,moved+d->floor,8);
    assert(floor==1.0/(120*1.001) && read_float(moved,params+3)==0.5f);
    use_build(b,1); /* exact: only at its address */
    assert(rnc_site(moved,size,RNC_SITE_CLOCK_FLOOR,&m,"test")==-1);
    pacer_n=NULL;
    free(moved);
#ifdef RUN_STUBS
    munmap(image,size+stub_size);
#else
    free(image);
#endif
}

/* The aim param race: per build, the TargetingAimAngle writer (the gate, controller and params sites
 * lie in it). */
static const uint64_t aim_writer_of[RNC_BUILDS]={0xf083b0,0xedca80};
/* Every site whose calls may go to the stub, by family (the first three are the flamethrower's). */
static const int aim_call_sites[]={RNC_SITE_BOT_AIM_PARAMS,RNC_SITE_BOT_AIM_PARAMS_ALT,RNC_SITE_BOT_SWEEP_PARAMS,
                                   RNC_SITE_RANGED_AIM_PARAMS,RNC_SITE_HELI_AIM_PARAMS,
                                   RNC_SITE_TRANSPORT_AIM_PARAMS,RNC_SITE_TURRET_AIM_PARAMS,
                                   RNC_SITE_SNAGGLEBEAST_AIM_PARAMS,RNC_SITE_MELEE_FLYING_AIM_PARAMS};
enum { AIM_CALL_SITES=sizeof(aim_call_sites)/sizeof(aim_call_sites[0]) };
/* How many of site `index`'s calls go to `to`. */
static unsigned aim_calls_to(const unsigned char *image, uint64_t size, int index, const unsigned char *to) {
    RncSiteMatch m;
    assert(!rnc_site(image,size,index,&m,"test"));
    unsigned n=0;
    for (unsigned j=0;j<m.marks;++j) {
        int32_t r; memcpy(&r,image+m.at+m.mark[j],4);
        n+=image+m.at+m.mark[j]+4+r==to;
    }
    return n;
}
#ifdef RUN_STUBS /* the game's calls the stubs make, and the thunks to them */
static struct { int sets, lookups80, lookups58; void *ctrl; uint32_t hash; float value; } aim_calls;
static void *aim_angle, *aim_actor, *aim_type;
static void fake_set(void *ctrl, uint32_t hash, float value) {
    ++aim_calls.sets; aim_calls.ctrl=ctrl; aim_calls.hash=hash; aim_calls.value=value;
}
static void *fake_lookup80(unsigned char *at, void *type) {
    ++aim_calls.lookups80;
    return at==(unsigned char *)aim_actor+0x80 && type==aim_type ? aim_angle : NULL;
}
static void *fake_lookup58(unsigned char *at, void *type) {
    ++aim_calls.lookups58;
    return at==(unsigned char *)aim_actor+0x58 && type==aim_type ? aim_angle : NULL;
}
static void *aim_handle_target;
static void *fake_handle(const uint32_t *handle) { return *handle==7 ? aim_handle_target : NULL; }
/* movabs rax,function; jmp rax */
static void put_thunk(unsigned char *at, void *function) {
    const uint64_t f=(uint64_t)(uintptr_t)function;
    at[0]=0x48; at[1]=0xb8; memcpy(at+2,&f,8); at[10]=0xff; at[11]=0xe0;
}
#endif
static void test_aim_race(int b) {
    const uint64_t end=(site_image_size(b)+0xfff)&~(uint64_t)0xfff, size=end+0x1000, stub_size=4096;
    const uint64_t set=end+0x100, look80=end+0x200, look58=end+0x300, handle=end+0x400, name=end+0x500,
                   type=end+0x600, writer=aim_writer_of[b];
#ifdef RUN_STUBS
    unsigned char *image=mmap(NULL,size+stub_size,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(image!=MAP_FAILED);
#else
    unsigned char *image=calloc(1,size+stub_size);
    assert(image);
#endif
    unsigned char *const stub=image+size;
    use_build(b,1);
    const uint64_t to_set[]={set,set,set,set}, to_type[]={name,type}, to_lookup[]={type,look80,type,look58},
                   to_writer[]={writer}, to_handle[]={handle};
    for (int i=0;i<AIM_CALL_SITES;++i) place_site(image,aim_call_sites[i],b,to_set);
    place_site(image,RNC_SITE_AIM_ANGLE_TYPE,b,to_type);
    place_site(image,RNC_SITE_AIM_ANGLE_LOOKUP,b,to_lookup);
    place_site(image,RNC_SITE_AIM_ANGLE_UPDATE,b,to_writer);
    place_site(image,RNC_SITE_AIM_ANGLE_GATE,b,NULL);
    place_site(image,RNC_SITE_AIM_ANGLE_TARGET,b,to_handle);
    place_site(image,RNC_SITE_AIM_ANGLE_HASHES,b,to_set);
    memcpy(image+name,"TargetingAimAngle",18);
    unsigned char *original=malloc(size);
    assert(original);
    memcpy(original,image,size);
    const unsigned char *const code=stub+AIM_STUB, *const to=image+set;
    /* Another type's name, or no stub: nothing changes. */
    image[name]='X';
    assert(aim_race_install(image,size,60,stub,stub_size)==-1);
    image[name]='T';
    assert(!memcmp(image,original,size));
    assert(aim_race_install(image,size,60,NULL,0)==-1 && !memcmp(image,original,size));
    /* Patched: every call of every family goes to the stub (24), nothing else changes. */
    assert(aim_race_install(image,size,60,stub,stub_size)==0);
    unsigned changed=0;
    for (int i=0;i<AIM_CALL_SITES;++i) {
        RncSiteMatch m;
        assert(!rnc_site(image,size,aim_call_sites[i],&m,"test"));
        assert(aim_calls_to(image,size,aim_call_sites[i],code)==m.marks);
        changed+=m.marks;
    }
    assert(changed==24);
    memcpy(image,original,size);
    /* At 30 the same patch goes in through rnc_frame_rate_shipped. */
    assert(rnc_frame_rate_shipped(image,size,stub,stub_size)==0);
    for (int i=0;i<AIM_CALL_SITES;++i) assert(aim_calls_to(image,size,aim_call_sites[i],to)==0);
    memcpy(image,original,size);
    /* A family whose call goes elsewhere keeps all its calls; the others go in: the heli (its 3rd
     * call), then the flamethrower (its sweep's 2nd call, in its 3rd site). */
    static const struct { int site; unsigned mark; int first, count; } broken[]={
        {RNC_SITE_HELI_AIM_PARAMS,2,4,1},{RNC_SITE_BOT_SWEEP_PARAMS,1,0,3}};
    for (int k=0;k<2;++k) {
        RncSiteMatch m;
        assert(!rnc_site(image,size,broken[k].site,&m,"test") && m.marks>broken[k].mark);
        int32_t rel; memcpy(&rel,image+m.at+m.mark[broken[k].mark],4);
        const int32_t other=rel+0x10;
        memcpy(image+m.at+m.mark[broken[k].mark],&other,4);
        assert(aim_race_install(image,size,60,stub,stub_size)==0);
        for (int i=0;i<AIM_CALL_SITES;++i) {
            RncSiteMatch c;
            assert(!rnc_site(image,size,aim_call_sites[i],&c,"test"));
            const int skipped=i>=broken[k].first && i<broken[k].first+broken[k].count;
            assert(aim_calls_to(image,size,aim_call_sites[i],code)==(skipped ? 0 : c.marks));
        }
        memcpy(image,original,size);
    }
    /* Every family broken: nothing is patched. */
    for (int i=0;i<AIM_CALL_SITES;++i) {
        RncSiteMatch m;
        assert(!rnc_site(image,size,aim_call_sites[i],&m,"test"));
        int32_t rel; memcpy(&rel,image+m.at+m.mark[0],4);
        rel+=0x10;
        memcpy(image+m.at+m.mark[0],&rel,4);
    }
    memcpy(original,image,size);
    assert(aim_race_install(image,size,60,stub,stub_size)==-1 && !memcmp(image,original,size));
    for (int i=0;i<AIM_CALL_SITES;++i) {
        RncSiteMatch m;
        assert(!rnc_site(image,size,aim_call_sites[i],&m,"test"));
        int32_t rel; memcpy(&rel,image+m.at+m.mark[0],4);
        rel-=0x10;
        memcpy(image+m.at+m.mark[0],&rel,4);
    }
    memcpy(original,image,size);
    assert(rnc_frame_rate_shipped(image,size,stub,stub_size)==0);
#ifdef RUN_STUBS
    put_thunk(image+set,(void *)fake_set);
    put_thunk(image+look80,(void *)fake_lookup80);
    put_thunk(image+look58,(void *)fake_lookup58);
    put_thunk(image+handle,(void *)fake_handle);
    unsigned char ctrl[0x100]={0}, actor[0x100]={0}, angle[0x200]={0}, elsewhere[0x10];
    aim_actor=actor; aim_angle=angle; aim_type=image+type; aim_handle_target=ctrl;
    void *const actor_ptr=actor;
    memcpy(ctrl+8,&actor_ptr,8);
    const uint32_t yaw=0x9de5bef1, pitch=0xb9381d66, seven=7;
    const float one=1.0f, half=0.5f, zero=0.0f;
    angle[0x19]=1; angle[0xe8]=1; memcpy(angle+0xd4,&one,4);
    memcpy(angle+0x7c,&yaw,4); memcpy(angle+0x8c,&pitch,4); memcpy(angle+0xc8,&seven,4);
    void (*const go)(void *, uint32_t, float)=(void (*)(void *, uint32_t, float))(uintptr_t)(stub+AIM_STUB);
#define SETS(h,v) (memset(&aim_calls,0,sizeof(aim_calls)),go(ctrl,(h),(v)),aim_calls.sets)
    /* TargetingAimAngle writes both its params: the flamethrower's sets are dropped. */
    assert(SETS(yaw,0.25f)==0 && aim_calls.lookups58==1 && aim_calls.lookups80==0);
    assert(SETS(pitch,0.25f)==0);
    /* Others go on to the set with their arguments. */
    assert(SETS(0x18f48f09,12.5f)==1 && aim_calls.ctrl==ctrl && aim_calls.hash==0x18f48f09 && aim_calls.value==12.5f);
    /* The word at +0x88 picks the other lookup. */
    actor[0x89]=1;
    assert(SETS(yaw,0.25f)==0 && aim_calls.lookups80==1 && aim_calls.lookups58==0);
    actor[0x89]=0;
    /* Not written this frame: inactive, gated off, faded out; the set goes on. */
    angle[0x19]=2;
    assert(SETS(yaw,0.25f)==1 && aim_calls.value==0.25f && aim_calls.hash==yaw);
    angle[0x19]=0x41;
    assert(SETS(yaw,0.25f)==0);
    angle[0xe9]=1;
    assert(SETS(yaw,0.25f)==1);
    angle[0xe9]=0; angle[0xe8]=0;
    assert(SETS(pitch,0.75f)==0); /* still fading out (weight 1) */
    memcpy(angle+0xd4,&zero,4);
    assert(SETS(pitch,0.75f)==1 && aim_calls.value==0.75f);
    memcpy(angle+0xd4,&half,4);
    assert(SETS(pitch,0.75f)==0);
    angle[0xe8]=1;
    /* Another controller, no TargetingAimAngle, no actor: the set goes on. */
    aim_handle_target=elsewhere;
    assert(SETS(yaw,0.25f)==1);
    aim_handle_target=ctrl;
    aim_angle=NULL;
    assert(SETS(yaw,0.25f)==1);
    aim_angle=angle;
    memset(ctrl+8,0,8);
    assert(SETS(yaw,0.25f)==1 && aim_calls.lookups58==0);
#undef SETS
#endif
    free(original);
#ifdef RUN_STUBS
    munmap(image,size+stub_size);
#else
    free(image);
#endif
}

/* The camera shake: per build the kick (its phase reset lies in it). */
static const uint64_t shake_kick_of[RNC_BUILDS]={0x18ee8a0,0x1836ad0};
#ifdef RUN_STUBS
/* The frames from one kick to the next for Frequency `f` at a game dt `dt`, `step` giving the phase
 * step (the stub, or the shipped dt x f when NULL): the advance adds the step, the next apply kicks at
 * phase >= 1 and sets the phase to 0. Asserts every interval over `frames` frames is the same. */
static int kick_interval(float (*step)(void *, float), float f, float dt, int frames, int *kicks) {
    float shake[0x80]={0};
    shake[0x20/4]=f;
    float phase=0.0f;
    int last=0, interval=0;
    *kicks=0;
    for (int frame=1;frame<=frames;++frame) {
        phase+=step ? step(shake,dt) : dt*f;
        if (phase>=1.0f) {
            assert(!interval || frame-last==interval);
            interval=frame-last; last=frame; phase=0.0f; ++*kicks;
        }
    }
    return interval;
}
/* Calls the stub as the advance does (rdi the shake, xmm0 dt) with ymm1, ymm2 and CF set; 1 when
 * they come back as they were (*step: xmm0 after). */
static int shake_stub_keeps(const unsigned char *code, void *shake, float dt, float *step) {
    unsigned char in[64], out[64];
    for (int i=0;i<64;++i) in[i]=(unsigned char)(i*7+3);
    uint32_t bits, result;
    memcpy(&bits,&dt,4);
    unsigned char cf;
    __asm__ volatile("sub $128,%%rsp\n\tvmovups (%[in]),%%ymm1\n\tvmovups 32(%[in]),%%ymm2\n\t"
                     "mov %[shake],%%rdi\n\tmovd %[dt],%%xmm0\n\tstc\n\tcall *%[code]\n\tsetc %[cf]\n\t"
                     "vmovups %%ymm1,(%[out])\n\tvmovups %%ymm2,32(%[out])\n\tmovd %%xmm0,%[res]\n\t"
                     "vzeroupper\n\tadd $128,%%rsp"
                     : [cf]"=&q"(cf), [res]"=&r"(result)
                     : [in]"r"(in), [out]"r"(out), [shake]"r"(shake), [dt]"r"(bits), [code]"r"(code)
                     : "rdi","xmm0","xmm1","xmm2","memory","cc");
    memcpy(step,&result,4);
    return cf==1 && !memcmp(in,out,64);
}
#endif
static void test_shake(int b) {
    const uint64_t end=(site_image_size(b)+0xfff)&~(uint64_t)0xfff, size=end+0x1000, stub_size=4096, one_at=end+0x100;
#ifdef RUN_STUBS
    unsigned char *image=mmap(NULL,size+stub_size,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(image!=MAP_FAILED);
#else
    unsigned char *image=calloc(1,size+stub_size);
    assert(image);
#endif
    unsigned char *const stub=image+size;
    use_build(b,1);
    uint64_t to_kick[]={one_at,shake_kick_of[b]};
    const uint64_t phase_at=place_site(image,RNC_SITE_SHAKE_PHASE,b,NULL);
    place_site(image,RNC_SITE_SHAKE_KICK,b,to_kick);
    const uint64_t reset_at=place_site(image,RNC_SITE_SHAKE_RESET,b,NULL);
    write_float(image,one_at,1.0f);
    RncSiteMatch phase;
    assert(!rnc_site(image,size,RNC_SITE_SHAKE_PHASE,&phase,"test") && phase.at==phase_at && phase.marks==1);
    unsigned char *const vmulss=image+phase.at+phase.mark[0];
    assert(!memcmp(vmulss,"\xc5\xfa\x59\x47\x20",5)); /* vmulss xmm0,xmm0,[rdi+0x20] */
    unsigned char *original=malloc(size);
    assert(original);
    memcpy(original,image,size);
    /* At 30, without a stub, in the other build, a kick test against another constant, a reset
     * outside the kick, another phase step: nothing changes. */
    assert(shake_install(image,size,30,stub,stub_size)==-1 && !memcmp(image,original,size));
    assert(shake_install(image,size,60,NULL,0)==-1 && !memcmp(image,original,size));
    use_build(!b,1);
    assert(shake_install(image,size,60,stub,stub_size)==-1 && !memcmp(image,original,size));
    use_build(b,1);
    write_float(image,one_at,0.5f);
    assert(shake_install(image,size,60,stub,stub_size)==-1);
    write_float(image,one_at,1.0f);
    assert(!memcmp(image,original,size));
    to_kick[1]=reset_at+0x10; /* the reset would lie before the kick */
    place_site(image,RNC_SITE_SHAKE_KICK,b,to_kick);
    assert(shake_install(image,size,60,stub,stub_size)==-1);
    to_kick[1]=shake_kick_of[b];
    place_site(image,RNC_SITE_SHAKE_KICK,b,to_kick);
    assert(!memcmp(image,original,size));
    vmulss[4]=0x24; /* another field */
    assert(shake_install(image,size,60,stub,stub_size)==-1);
    vmulss[4]=0x20;
    assert(!memcmp(image,original,size));
    /* Patched: the vmulss calls the stub; the rest of the site is as shipped. */
    assert(shake_install(image,size,60,stub,stub_size)==0);
    int32_t rel; memcpy(&rel,vmulss+1,4);
    assert(vmulss[0]==0xe8 && vmulss+5+rel==stub+SHAKE_STUB);
    assert(!memcmp(image,original,phase.at+phase.mark[0]) &&
           !memcmp(image+phase.at+phase.mark[0]+5,original+phase.at+phase.mark[0]+5,size-phase.at-phase.mark[0]-5));
#ifdef RUN_STUBS
    if (__builtin_cpu_supports("avx")) {
        float (*const step)(void *, float)=(float (*)(void *, float))(uintptr_t)(stub+SHAKE_STUB);
        /* At 30 a target lasts n = ceil(30 / f) frames (the shipped step, the PS4's frame). */
        static const float freqs[]={5,12,15,20,30,60};
        static const int rates[]={30,60,120,144};
        for (int i=0;i<6;++i) {
            const int n=(int)ceil(30.0/freqs[i]);
            int kicks;
            assert(kick_interval(NULL,freqs[i],2*VBLANK_PERIOD,300,&kicks)==n);
            for (int r=0;r<4;++r) {
                const int fps=rates[r];
                /* The game's dt at F: the nominal frame, and the clock floor above 60. */
                const float nominal=(60.0f/(float)fps)*VBLANK_PERIOD, floor=fps>60 ? (float)(1.0/(fps*1.001)) : nominal;
                const int expect=(int)ceil(n*fps/30.0-1e-3); /* n 30 FPS frames, to the next frame at F */
                for (int k=0;k<2;++k) {
                    assert(kick_interval(step,freqs[i],k ? floor : nominal,fps*10,&kicks)==expect);
                    if (fps%30==0) assert(kicks==10*30/n); /* 30 / ceil(30 / f) a second */
                }
            }
        }
        /* Unpatched at 60 the same data gave targets more often: f 20 every 3 frames (20 a second), f 60
         * every frame (60). */
        int kicks;
        assert(kick_interval(NULL,20,VBLANK_PERIOD,600,&kicks)==3 && kick_interval(NULL,60,VBLANK_PERIOD,600,&kicks)==1);
        /* A Frequency not above 0: the shipped dt x f. */
        float shake[0x80]={0}, out;
        assert(step(shake,0.0167f)==0.0f);
        shake[0x20/4]=-2.0f;
        assert(step(shake,0.0167f)==0.0167f*-2.0f);
        /* Every other register and the flags come back as they were. */
        shake[0x20/4]=20.0f;
        assert(shake_stub_keeps(stub+SHAKE_STUB,shake,VBLANK_PERIOD,&out));
        assert(out==VBLANK_PERIOD*(1.0f+1.0f/128.0f)/(2.0f*(2.0f*VBLANK_PERIOD)));
        shake[0x20/4]=0.0f;
        assert(shake_stub_keeps(stub+SHAKE_STUB,shake,VBLANK_PERIOD,&out) && out==0.0f);
    } else {
        puts("frame rate: no AVX here, the shake stub is not run");
    }
#endif
    free(original);
#ifdef RUN_STUBS
    munmap(image,size+stub_size);
#else
    free(image);
#endif
}

int main(void) {
    test_build(RNC_BUILD_100);
    test_build(RNC_BUILD_109);
    test_aim_race(RNC_BUILD_100);
    test_aim_race(RNC_BUILD_109);
    test_shake(RNC_BUILD_100);
    test_shake(RNC_BUILD_109);
    puts("frame rate: ok");
    return 0;
}
