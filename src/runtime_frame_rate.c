/* Ratchet & Clank's frame rate (settings.ini frame_rate, RNC_FRAME_RATE).
 *
 * The game holds itself to 30 FPS with its own pacer, not with sceVideoOutSetFlipRate (it asks for
 * rate 0, every vblank) or a flip interval: before each SubmitAndFlip (flip mode VSYNC) the render
 * thread's 0x17b78a0 spins on the TSC until the last flip's time (sceVideoOutGetFlipStatus) plus
 * (n - 0.5) vblanks, n = vblanks per frame (float, pacer +0x1c, copied from the renderer's init
 * parameters by 0x17b7620: 2.0), and never sooner than one frame (n x 1/59.94 s, the vblank period
 * hard-coded at 0x1907e31) after the previous target.
 *
 * The simulation runs on a variable step: the engine clock 0xe6c760 measures the TSC each frame and
 * clamps the step to [min, max], but engine init (0x171e710) sets min from the same n: never less
 * than n x 1/59.94 s and never less than 1/60 s (the double at 0x2ee24b0). At 2.0 a faster frame
 * would still advance 1/30 s, so the game would run fast. Velocities taken from one frame's
 * movement divide by a nominal frame time, 1/30 s (float 0x3b07020; 0x3b0701c is it times the
 * slow-motion scale, written each frame by 0x5ad0c0).
 *
 * A rate F other than 30 rewrites, in memory before the game starts: n in the renderer's init
 * parameters (n = 60 / F: 1.0 for 60 FPS, still locked to the vblank), the 1/60 s floor when F > 60,
 * and the nominal frame time. The sites are runtime_sites.c's, for 1.00 and 1.09 (the addresses
 * above are 1.00's), and every one's bytes are checked first: a build
 * whose code differs keeps its 30 FPS.
 *
 * Cutscene videos (Bink, 30 FPS) assume one video frame per game frame: the render thread copies
 * the frame buffer the main thread is not decoding into, picked by a toggle each game frame. At 60
 * FPS the toggle flips twice per video frame and every new frame is followed by the previous one
 * again (1, 0, 2, 1, 3, 2: the picture shakes). While a video plays (runtime.c reports each video
 * plane copy) the pacer's n goes back to 2.0, the shipped 30 FPS, and returns to 60 / F a quarter
 * second after the last copy. The clock floor and the physics step stay at F: a longer frame takes
 * more physics steps, so game speed is unchanged. A start at 30 changes only the aim param race
 * (below).
 *
 * The Scaleform UI (one GFx movie, UIManagerAS3.swf at 0x4d4fe30; the menus and HUD are AS3 Loader
 * children of it and share its 30 FPS) is ticked once per game frame by 0x1886a40: it adds the
 * real frame time to a carry (0x4d502c0), rounds it to whole movie frames, k = floor(t x fps + 0.5),
 * and only when k > 0 calls Movie::Advance(min(k, 4) / fps, 2, no capture) and Capture (vtable
 * +0xc8, +0xd0). At 60 FPS k is 1, 0, 1, 0: the UI's render snapshot is taken every other frame,
 * so what the game itself moves each frame (HUD prompts it places on screen, POIs) shows at 30 Hz.
 * Above 30 the tick also runs when k is 0: Advance(0) steps no movie frame (GFx advances the
 * timelines and ENTER_FRAME code only once a whole movie frame has passed) and the snapshot is
 * taken every game frame. Timelines and the AS3 frame code keep 30 Hz. (1.09's tick, 0x17da100,
 * captures every frame on its own but still skips Advance when k is 0: the same patch makes the
 * movie clock below move every frame there.)
 *
 * GFx's movie clock (MovieImpl +0x258, microseconds: AS3 intervals and timers fire against it) only
 * moves by what Advance is given, so with k = 0 it would stand still for a frame and then jump.
 * The UI clock stub makes it follow real time: both Advance calls of the tick go through a stub
 * that records the movie and the real frame time t - carry (t is at [rbp-0xc]), and Advance adds
 * that, not deltaT, to the clock of that movie (deltaT still feeds the frame accumulator +0x260, so
 * movie frames come exactly as before). The level map (scripts/rnc_ui_movies.py) runs its pan, zoom
 * and lerps from a 1 ms interval scaled by elapsed time, so they update every game frame at the
 * same speed; no other UI code uses intervals shorter than a movie frame.
 *
 * Some enemy code blends by a fixed factor once per game frame, made for 30 FPS: the flamethrower
 * bots' aim inputs (k 0.1 or 0.05: input += k (target - input)), their flame sweep's return to the
 * middle (p = 0.9 p + 0.1 x 0.5), the same aim inputs (0.9 x + 0.1 target) of the heli, transport
 * and turret ranged attacks and the flying melee attack, and the hover lean, whose target is the
 * yaw turned in one frame.
 * At F the blends use 1 - (1 - k)^(30/F) and 0.9^(30/F) (the same fixed point and the same speed per
 * second) and the lean's yaw is scaled by F/30. The factors are shared constants, so each load is
 * pointed at a copy for F in the stub page; a site or constant that differs keeps its 30 FPS one.
 *
 * Two components set the same anim params of the arena's test-dummy flamethrower bots every frame:
 * BehaviorFlamethrowerAttack on the main thread (the frame's 3rd component phase) and
 * TargetingAimAngle in a worker job of the 4th phase, which runs at the same time. Both set the aim
 * params 0x9de5bef1 and 0xb9381d66 (TargetingAimAngle's +0x7c, +0x8c), to different values, and
 * the next frame's anim job uses whichever came last. At 30 FPS TargetingAimAngle nearly always
 * wins (0.2% of frames do not); at 60 the order changes from frame to frame (about 30% of frames
 * on the user's PC), and the bot is posed from the other value for that frame (a one-frame jump that
 * motion blur smears). The flamethrower's param sets go through a stub that leaves a param to the
 * actor's TargetingAimAngle when that one writes it this frame (the same tests its writer makes):
 * the outcome 30 FPS nearly always had, every frame. The other phase-3 writers of these two params
 * (the ranged attacks: base, constructor flame, hover, heli, transport, turret; the Snagglebeast's
 * flames; the flying melee attack) race the same way and go through the same stub; the component
 * lookup also finds TargetingAimAngle's subclasses LookAtTarget and LookAtHero, which share its
 * writer. This one goes in at 30 too (its own log line): there it removes the shipped game's rare
 * flips.
 *
 * The camera shake (data-driven: ShakeData Frequency, magnitudes, fade in/out; the manager's shakes
 * advance on game dt) eases from one random target to the next over a phase that grows by dt x
 * Frequency; when it reaches 1 the next apply picks a new target and sets the phase back to 0, not
 * to phase - 1, so a target is held for whole frames: ceil(1 / (Frequency x frame)) of them. At 30
 * FPS that capped a shake at 15 targets a second for Frequency 15 to 30 and at 30 above; at 60 the
 * same data gives up to 30 and 60, and the slides' and grinds' fast shakes (Frequency x speed) look
 * harsher. At F the phase step is dt / (n x 1/29.97 s), n = ceil(1 / (Frequency x 1/29.97 s)) the
 * frames a target lasted at 30: targets come at 30 FPS's rhythm (exactly when F is a multiple of 30,
 * to the nearest frame otherwise) and the frames between ease as before. */
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <time.h>

#define VBLANK_PERIOD 0.016683f /* the game's (0x1907e31: 0x3c88ac0c) */

/* The movie the tick is advancing and its real frame time (us); main thread only (the stubs). */
static struct { uint64_t movie; int64_t us; } ui_clock;

static float *pacer_n, fast_n; /* the game's n (once the pacer is set up) and the one outside videos */
static int64_t last_video_ns=-1; /* __atomic builtins */
static int64_t now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (int64_t)t.tv_sec*1000000000+t.tv_nsec;
}
static void set_n(float n) {
    volatile float *field=pacer_n;
    const float current=*field;
    if (current!=0.0f && current!=n) *field=n; /* 0: the pacer is not set up yet */
}
/* A video plane copy (runtime.c, the render thread): the game runs at 30 FPS until videos stop. */
void rnc_frame_rate_video(void) {
    if (!pacer_n) return;
    if (__atomic_exchange_n(&last_video_ns,now_ns(),__ATOMIC_RELAXED)<0) puts("Frame rate: video playing, 30 FPS until it ends");
    set_n(2.0f);
}
/* Watcher thread: the set rate returns a quarter second after the last video plane copy. */
static void *video_watch(void *unused) {
    (void)unused;
    for (;;) {
        struct timespec pause={0,50000000};
        nanosleep(&pause,NULL);
        const int64_t last=__atomic_load_n(&last_video_ns,__ATOMIC_RELAXED);
        if (last>=0 && now_ns()-last>250000000) {
            __atomic_store_n(&last_video_ns,-1,__ATOMIC_RELAXED);
            set_n(fast_n);
            puts("Frame rate: video ended, back to the set rate");
        }
    }
    return NULL;
}

/* The UI tick's skip becomes jb (0f 82 / 72): it skips only a negative or NaN advance, so an
 * advance of 0 movie frames still runs (and in 1.00 captures the UI). */
static void ui_install(unsigned char *image, const RncSiteMatch *tick) {
    unsigned char *skip=image+tick->at+tick->mark[0];
    *skip=*skip==0x86 ? 0x82 : 0x72;
    puts("Frame rate: UI captured every frame (movie frames still at the movie's rate)");
}

typedef struct { unsigned char *at; } Emit;
static void emit(Emit *e, const void *bytes, size_t n) { memcpy(e->at,bytes,n); e->at+=n; }
static void emit_u64(Emit *e, uint64_t v) { emit(e,&v,8); }
/* The rel32 at `where` of an instruction ending at `end`, to `target`; 0 when out of reach. */
static int put_rel32(unsigned char *where, const unsigned char *end, const unsigned char *target) {
    const int64_t d=(int64_t)((uintptr_t)target-(uintptr_t)end);
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    const int32_t v=(int32_t)d;
    memcpy(where,&v,4);
    return 1;
}
static int emit_rel32(Emit *e, const unsigned char *target) {
    if (!put_rel32(e->at,e->at+4,target)) return 0;
    e->at+=4;
    return 1;
}
/* The UI clock stubs (above) in `stub` (`stub_size` bytes, within rel32 reach of the image), for the
 * tick and Advance's clock add of the sites found. 0 when patched, -1 on other code or an unreachable
 * stub (left alone). */
static int ui_clock_install(unsigned char *image, uint64_t size, unsigned char *stub, size_t stub_size,
                            const RncSiteMatch *tick, const RncSiteMatch *clock) {
    const float us=1e6f;
    const uint64_t microseconds=clock->ref[0], carry=tick->ref[0];
    if (!stub || stub_size<160 || tick->marks<3 || clock->marks<2 || microseconds>size-4 || carry>size-4 ||
        memcmp(image+microseconds,&us,4)) {
        puts("Frame rate: the UI clock is not the one this was made for; UI intervals keep 30 Hz");
        return -1;
    }
    unsigned char *const patch=image+clock->at+clock->mark[0], *const done=image+clock->at+clock->mark[1];
    const unsigned char t_slot=image[tick->at+tick->mark[1]]; /* [rbp+disp8] of t */
    const uint64_t address=(uint64_t)(uintptr_t)&ui_clock;
    unsigned char *code=stub, *advance=stub+64;
    /* tick: movss xmm1,[rbp+t]; subss xmm1,[carry]; mulss xmm1,[1e6]; cvtss2si rcx,xmm1;
     * movabs rax,&ui_clock; mov [rax],rdi; mov [rax+8],rcx; mov rax,[rdi]; jmp [rax+0xc8] */
    Emit e={code};
    int ok=1;
    emit(&e,"\xf3\x0f\x10\x4d",4); emit(&e,&t_slot,1); emit(&e,"\xf3\x0f\x5c\x0d",4); ok&=emit_rel32(&e,image+carry);
    emit(&e,"\xf3\x0f\x59\x0d",4); ok&=emit_rel32(&e,image+microseconds);
    emit(&e,"\xf3\x48\x0f\x2d\xc9\x48\xb8",7); emit_u64(&e,address);
    emit(&e,"\x48\x89\x38\x48\x89\x48\x08\x48\x8b\x07\xff\xa0\xc8\x00\x00\x00",16);
    /* advance: movabs rax,&ui_clock; cmp [rax],r13; jne own; mov qword [rax],0; mov rcx,[rax+8];
     * jmp add; own: movss xmm0,xmm2; mulss xmm0,[1e6]; cvttss2si rcx,xmm0 (the shipped value);
     * add: movabs rbx,1<<63 (as the shipped code leaves it); add [r13+0x258],rcx; jmp back */
    e.at=advance;
    emit(&e,"\x48\xb8",2); emit_u64(&e,address);
    emit(&e,"\x4c\x39\x28\x75\x0d\x48\xc7\x00\x00\x00\x00\x00\x48\x8b\x48\x08\xeb\x11",18);
    emit(&e,"\xf3\x0f\x10\xc2\xf3\x0f\x59\x05",8); ok&=emit_rel32(&e,image+microseconds);
    emit(&e,"\xf3\x48\x0f\x2c\xc8\x48\xbb\x00\x00\x00\x00\x00\x00\x00\x80\x49\x01\x8d\x58\x02\x00\x00\xe9",23);
    ok&=emit_rel32(&e,done);
    /* call tick; nop at each Advance call, jmp advance at the clock add (the rest int3) */
    unsigned char calls[2][5]={{0xe8},{0xe8}}, jump[5]={0xe9};
    const unsigned call_count=tick->marks-2;
    for (unsigned i=0;i<call_count;++i) ok&=put_rel32(calls[i]+1,image+tick->at+tick->mark[2+i]+5,code);
    ok&=put_rel32(jump+1,patch+5,advance);
    if (!ok) {
        puts("Frame rate: the UI clock stub is out of reach; UI intervals keep 30 Hz");
        return -1;
    }
    for (unsigned i=0;i<call_count;++i) {
        unsigned char *call=image+tick->at+tick->mark[2+i];
        memcpy(call,calls[i],5); call[5]=0x90;
    }
    memcpy(patch,jump,5);
    memset(patch+5,0xcc,(size_t)(done-patch-5));
    puts("Frame rate: UI clock follows real time (AS3 intervals every frame)");
    return 0;
}

/* The per-frame blends (above): the constant slots in the stub page, from BLEND_SLOTS on. */
#define BLEND_SLOTS 0x100
enum { BLEND_SLOT_COUNT=16 };
/* A shipped factor and the one for the set rate. */
typedef struct { float shipped, wanted; } Factor;
/* Each load of site `index` (a mark, its constant at the matching ref) whose constant is one of the
 * `count` shipped factors reads that factor's wanted value from the next of `*slots` instead. 0
 * when patched (*slots advanced), -1 (left alone) when the code, a constant or the reach differs. */
static int blend_install(unsigned char *image, uint64_t size, int index, unsigned loads, const Factor *factors,
                         unsigned count, float **slots, float *end, const char *what) {
    RncSiteMatch m;
    if (rnc_site(image,size,index,&m,"Frame rate")) return -1;
    unsigned char rel[4][4];
    float wanted[4];
    int ok=m.marks==loads && loads<=4 && *slots+loads<=end;
    for (unsigned i=0;ok && i<loads;++i) {
        unsigned char *const load=image+m.at+m.mark[i];
        unsigned j=0;
        while (j<count && (m.ref[i]>size-4 || memcmp(image+m.ref[i],&factors[j].shipped,4))) ++j;
        ok=j<count && put_rel32(rel[i],load+4,(unsigned char *)(*slots+i));
        if (ok) wanted[i]=factors[j].wanted;
    }
    if (!ok) {
        printf("Frame rate: the %s is not the one this was made for; it keeps 30 FPS\n",what);
        return -1;
    }
    for (unsigned i=0;i<loads;++i) {
        memcpy(*slots+i,&wanted[i],4);
        memcpy(image+m.at+m.mark[i],rel[i],4);
    }
    *slots+=loads;
    return 0;
}
/* The enemy blends at `fps` (constants in `stub` from BLEND_SLOTS); how many sites are patched (none
 * at 30). */
static int blends_install(unsigned char *image, uint64_t size, int fps, unsigned char *stub, size_t stub_size) {
    if (fps==30 || fps<=0) return 0; /* the shipped rate: nothing to do */
    if (!stub || stub_size<BLEND_SLOTS+BLEND_SLOT_COUNT*4) {
        puts("Frame rate: no room for the enemy blend constants; they keep 30 FPS");
        return 0;
    }
    float *slots=(float *)(stub+BLEND_SLOTS), *const end=slots+BLEND_SLOT_COUNT;
    const double per=30.0/fps; /* one 30 FPS frame, in frames at fps */
    /* input += k (target - input): 1 - (1 - k)^(30/F). x = 0.9 x + 0.1 y: keep 0.9^(30/F), and the
     * 0.1 scaled as 1 - keep is (the same fixed point). The lean's yaw of one frame x F/30. */
    const float keep=(float)pow(0.9f,per), lean=57.2957763671875f; /* (float)(180/pi) */
    const Factor aim[]={{0.05f,(float)(1.0-pow(1.0-0.05f,per))},{0.1f,(float)(1.0-pow(1.0-0.1f,per))}},
                 lerp[]={{0.9f,keep},{0.1f,(float)(0.1f*(1.0-keep)/(1.0-0.9f))}}, yaw[]={{lean,(float)(lean/per)}};
    static const struct { int site; unsigned loads; int kind; const char *what; } blends[]={
        {RNC_SITE_BOT_AIM_BLEND,3,0,"flamethrower bots' aim blend"},
        {RNC_SITE_BOT_SWEEP_RETURN,2,1,"flamethrower bots' sweep return"},
        {RNC_SITE_HOVER_LEAN,1,2,"hover lean"},
        {RNC_SITE_HELI_AIM_BLEND,2,1,"ranged attack (heli) aim blend"},
        {RNC_SITE_TRANSPORT_AIM_BLEND,2,1,"ranged attack (transport) aim blend"},
        {RNC_SITE_TURRET_AIM_BLEND,2,1,"ranged attack (turret) aim blend"},
        {RNC_SITE_MELEE_FLYING_AIM_BLEND,2,1,"flying melee aim blend"},
    };
    const Factor *const factors[]={aim,lerp,yaw};
    const unsigned counts[]={2,2,1};
    int patched=0;
    for (size_t i=0;i<sizeof(blends)/sizeof(*blends);++i)
        patched+=!blend_install(image,size,blends[i].site,blends[i].loads,factors[blends[i].kind],counts[blends[i].kind],
                                &slots,end,blends[i].what);
    printf("Frame rate: %d of %d enemy blends follow %d FPS (flamethrower aim and sweep, hover lean, ranged and "
           "flying melee aim)\n",patched,(int)(sizeof(blends)/sizeof(*blends)),fps);
    return patched;
}

/* The aim param race (above): the stub that BehaviorFlamethrowerAttack's param sets call instead
 * of the game's, at AIM_STUB in the stub page. In: rdi the anim controller, esi the param, xmm0 the
 * value (the param set's own arguments). When the controller's actor has a TargetingAimAngle that
 * writes this frame (+0x19 & 3 is 1, +0xe9 clear, +0xe8 set or weight +0xd4 > 0), names this param
 * (+0x7c, +0x8c) and writes this controller (handle +0xc8), it returns; else it goes on to the set. */
#define AIM_STUB 0x200
static const unsigned char aim_stub[]={
    0x53,0x41,0x54,0x48,0x83,0xec,0x18,             /* push rbx; push r12; sub rsp,0x18 */
    0xc5,0xfa,0x11,0x04,0x24,                       /* vmovss [rsp],xmm0 */
    0x48,0x89,0xfb,0x41,0x89,0xf4,                  /* mov rbx,rdi; mov r12d,esi */
    0x48,0x8b,0x7b,0x08,0x48,0x85,0xff,0x74,0x75,   /* mov rdi,[rbx+8] (actor); test; jz write */
    0x48,0x8d,0x35,0,0,0,0,                         /* lea rsi,[type] (27, rel32 at 30) */
    0x66,0x83,0xbf,0x88,0,0,0,0,0x74,0x0b,          /* cmp word [rdi+0x88],0; je +0x58 */
    0x48,0x83,0xef,0x80,0xe8,0,0,0,0,0xeb,0x09,     /* sub rdi,-0x80; call lookup (rel32 at 49); jmp got */
    0x48,0x83,0xc7,0x58,0xe8,0,0,0,0,               /* add rdi,0x58; call lookup (rel32 at 60) */
    0x48,0x85,0xc0,0x74,0x4b,                       /* got: test rax,rax; jz write */
    0x8a,0x48,0x19,0x80,0xe1,0x03,0x80,0xf9,0x01,0x75,0x40, /* mov cl,[rax+0x19]; and cl,3; cmp cl,1; jne write */
    0x80,0xb8,0xe9,0,0,0,0,0x75,0x37,               /* cmp byte [rax+0xe9],0; jne write */
    0x80,0xb8,0xe8,0,0,0,0,0x75,0x0e,               /* cmp byte [rax+0xe8],0; jne named */
    0xc5,0xf0,0x57,0xc9,0xc5,0xf8,0x2e,0x88,0xd4,0,0,0,0x73,0x20, /* vxorps xmm1; vucomiss xmm1,[rax+0xd4]; jae write */
    0x44,0x3b,0x60,0x7c,0x74,0x09,                  /* named: cmp r12d,[rax+0x7c]; je own */
    0x44,0x3b,0xa0,0x8c,0,0,0,0x75,0x11,            /* cmp r12d,[rax+0x8c]; jne write */
    0x48,0x8d,0xb8,0xc8,0,0,0,0xe8,0,0,0,0,         /* own: lea rdi,[rax+0xc8]; call handle (rel32 at 135) */
    0x48,0x39,0xd8,0x74,0x17,                       /* cmp rax,rbx; je skip */
    0x48,0x89,0xdf,0x44,0x89,0xe6,0xc5,0xfa,0x10,0x04,0x24, /* write: rdi, esi, xmm0 back */
    0x48,0x83,0xc4,0x18,0x41,0x5c,0x5b,0xe9,0,0,0,0, /* add rsp; pop r12; pop rbx; jmp param set (rel32 at 163) */
    0x48,0x83,0xc4,0x18,0x41,0x5c,0x5b,0xc3,        /* skip: add rsp; pop r12; pop rbx; ret */
};
enum { AIM_TYPE=30, AIM_LOOKUP_80=49, AIM_LOOKUP_58=60, AIM_HANDLE=135, AIM_SET=163 };
/* The callers of the param set that race TargetingAimAngle, by family: a family goes through the
 * stub with all its sites or not at all. */
static const struct { const char *name; int sites[3]; } aim_families[]={
    {"flamethrower bots",{RNC_SITE_BOT_AIM_PARAMS,RNC_SITE_BOT_AIM_PARAMS_ALT,RNC_SITE_BOT_SWEEP_PARAMS}},
    {"ranged attack",{RNC_SITE_RANGED_AIM_PARAMS,-1,-1}},
    {"heli",{RNC_SITE_HELI_AIM_PARAMS,-1,-1}},
    {"transport",{RNC_SITE_TRANSPORT_AIM_PARAMS,-1,-1}},
    {"turret",{RNC_SITE_TURRET_AIM_PARAMS,-1,-1}},
    {"Snagglebeast flames",{RNC_SITE_SNAGGLEBEAST_AIM_PARAMS,-1,-1}},
    {"flying melee",{RNC_SITE_MELEE_FLYING_AIM_PARAMS,-1,-1}},
};
enum { AIM_FAMILIES=sizeof(aim_families)/sizeof(aim_families[0]) };
/* Each aim param set of the families above goes through the stub (in `stub` at AIM_STUB), at `fps`
 * (30 too: the shipped game's rare flips). A family whose sites, targets or reach differ keeps its
 * calls. 0 when any family is patched, -1 (nothing changed) when none is or TargetingAimAngle's
 * own sites differ. */
static int aim_race_install(unsigned char *image, uint64_t size, int fps, unsigned char *stub, size_t stub_size) {
    static const int angle[]={RNC_SITE_AIM_ANGLE_TYPE,RNC_SITE_AIM_ANGLE_LOOKUP,RNC_SITE_AIM_ANGLE_UPDATE,
                              RNC_SITE_AIM_ANGLE_GATE,RNC_SITE_AIM_ANGLE_TARGET,RNC_SITE_AIM_ANGLE_HASHES};
    static const char name[]="TargetingAimAngle";
    RncSiteMatch a[6];
    int ok=stub && stub_size>=AIM_STUB+sizeof(aim_stub);
    for (int i=0;ok && i<6;++i) ok=!rnc_site(image,size,angle[i],&a[i],"Frame rate");
    const uint64_t set=ok ? a[5].ref[0] : 0, type=ok ? a[0].ref[1] : 0, writer=ok ? a[2].ref[0] : 0;
    ok=ok && a[0].ref[0]<=size-sizeof(name) && !memcmp(image+a[0].ref[0],name,sizeof(name)) &&
       a[1].ref[0]==type && a[1].ref[2]==type;
    for (int i=3;ok && i<6;++i) ok=a[i].at>writer && a[i].at-writer<0x600; /* in the writer */
    unsigned char *const code=stub+AIM_STUB;
    if (ok) {
        memcpy(code,aim_stub,sizeof(aim_stub));
        ok=put_rel32(code+AIM_TYPE,code+AIM_TYPE+4,image+type) &&
           put_rel32(code+AIM_LOOKUP_80,code+AIM_LOOKUP_80+4,image+a[1].ref[1]) &&
           put_rel32(code+AIM_LOOKUP_58,code+AIM_LOOKUP_58+4,image+a[1].ref[3]) &&
           put_rel32(code+AIM_HANDLE,code+AIM_HANDLE+4,image+a[4].ref[0]) &&
           put_rel32(code+AIM_SET,code+AIM_SET+4,image+set);
    }
    if (!ok) {
        puts("Frame rate: TargetingAimAngle is not the one the aim param fix was made for; enemy poses may "
             "still flip for a frame");
        return -1;
    }
    char done[160]="";
    int patched=0;
    for (int f=0;f<AIM_FAMILIES;++f) {
        RncSiteMatch m[3];
        unsigned char rel[3][4][4];
        int n=0, fine=1;
        for (;fine && n<3 && aim_families[f].sites[n]>=0;++n)
            fine=!rnc_site(image,size,aim_families[f].sites[n],&m[n],"Frame rate");
        for (int i=0;fine && i<n;++i)
            for (unsigned j=0;fine && j<m[i].marks;++j)
                fine=m[i].ref[j]==set && put_rel32(rel[i][j],image+m[i].at+m[i].mark[j]+4,code);
        if (!fine) continue;
        for (int i=0;i<n;++i)
            for (unsigned j=0;j<m[i].marks;++j) memcpy(image+m[i].at+m[i].mark[j],rel[i][j],4);
        snprintf(done+strlen(done),sizeof(done)-strlen(done),"%s%s",patched ? ", " : "",aim_families[f].name);
        ++patched;
    }
    if (!patched) {
        puts("Frame rate: no aim params are the ones this was made for; enemy poses may still flip for a frame");
        return -1;
    }
    if (fps==30) printf("Frame rate: 30 FPS changed in one place: aim params left to TargetingAimAngle for %d of %d "
                        "(%s; the shipped game's rare one-frame pose flips go)\n",patched,AIM_FAMILIES,done);
    else printf("Frame rate: aim params left to TargetingAimAngle for %d of %d (%s; no one-frame pose flips)\n",
                patched,AIM_FAMILIES,done);
    return 0;
}

/* The camera shake's phase step (above): the stub the advance calls instead of its vmulss xmm0,xmm0,
 * [rdi+0x20] (dt x Frequency), at SHAKE_STUB in the stub page. In: rdi the shake, xmm0 dt; out: xmm0
 * dt / (n x frame30) x slack, n = ceil(1 / (Frequency x frame30)), or dt x Frequency (the shipped step)
 * when Frequency is not above 0. Every other register (ymm1, ymm2 whole) and the flags are kept: the
 * advance's caller reads eax, set before the call in 1.09. */
#define SHAKE_STUB 0x300
static const unsigned char shake_stub[]={
    0x9c,0x48,0x83,0xec,0x40,                       /* pushfq; sub rsp,0x40 */
    0xc5,0xfc,0x11,0x0c,0x24,0xc5,0xfc,0x11,0x54,0x24,0x20, /* vmovups [rsp],ymm1; [rsp+0x20],ymm2 */
    0xc5,0xfa,0x10,0x4f,0x20,                       /* vmovss xmm1,[rdi+0x20] (Frequency) */
    0xc5,0xe8,0x57,0xd2,0xc5,0xf8,0x2e,0xca,0x76,0x30, /* vxorps xmm2; vucomiss xmm1,xmm2; jbe shipped */
    0xc5,0xf2,0x59,0x0d,0x3d,0,0,0,                 /* vmulss xmm1,xmm1,[frame30] */
    0xc5,0xfa,0x10,0x15,0x39,0,0,0,                 /* vmovss xmm2,[one] */
    0xc5,0xea,0x5e,0xd1,                            /* vdivss xmm2,xmm2,xmm1 */
    0xc4,0xe3,0x69,0x0a,0xd2,0x0a,                  /* vroundss xmm2,xmm2,xmm2,ceil (n) */
    0xc5,0xea,0x59,0x15,0x23,0,0,0,                 /* vmulss xmm2,xmm2,[frame30] */
    0xc5,0xfa,0x59,0x05,0x23,0,0,0,                 /* vmulss xmm0,xmm0,[slack] */
    0xc5,0xfa,0x5e,0xc2,0xeb,0x04,                  /* vdivss xmm0,xmm0,xmm2; jmp done */
    0xc5,0xfa,0x59,0xc1,                            /* shipped: vmulss xmm0,xmm0,xmm1 */
    0xc5,0xfc,0x10,0x0c,0x24,0xc5,0xfc,0x10,0x54,0x24,0x20, /* done: ymm1, ymm2 back */
    0x48,0x83,0xc4,0x40,0x9d,0xc3,                  /* add rsp,0x40; popfq; ret */
    0,0,0,0, 0,0,0x80,0x3f, 0,0,0,0,                /* frame30, 1.0, slack (filled in) */
};
enum { SHAKE_FRAME30=0x64, SHAKE_SLACK=0x6c };
/* The shake's step (in the stub at SHAKE_STUB) at `fps`; 0 when patched, -1 (left alone) at 30, without
 * a stub, or when the advance, the kick or its phase reset are not the ones this was made for. */
static int shake_install(unsigned char *image, uint64_t size, int fps, unsigned char *stub, size_t stub_size) {
    if (fps==30 || fps<=0) return -1; /* the shipped rate: nothing to do */
    /* One 30 FPS frame of the PS4 (two vblanks); a 1/128 margin so that a step a little short of
     * dt (the clock floor above 60 is 1/(F x 1.001)) never adds a frame. */
    const float frame30=2.0f*VBLANK_PERIOD, one=1.0f, slack=1.0f+1.0f/128.0f;
    RncSiteMatch phase, kick, reset;
    unsigned char call[5]={0xe8};
    unsigned char *const code=stub ? stub+SHAKE_STUB : NULL;
    int ok=stub && stub_size>=SHAKE_STUB+sizeof(shake_stub) && !rnc_site(image,size,RNC_SITE_SHAKE_PHASE,&phase,"Frame rate") &&
           !rnc_site(image,size,RNC_SITE_SHAKE_KICK,&kick,"Frame rate") &&
           !rnc_site(image,size,RNC_SITE_SHAKE_RESET,&reset,"Frame rate");
    ok=ok && kick.ref[0]<=size-4 && !memcmp(image+kick.ref[0],&one,4) && /* phase >= 1.0 */
       reset.at>kick.ref[1] && reset.at-kick.ref[1]<0x400 &&               /* the reset is in the kick */
       put_rel32(call+1,image+phase.at+phase.mark[0]+5,code);
    if (!ok) {
        puts("Frame rate: the camera shake is not the one this was made for; it keeps its faster rhythm");
        return -1;
    }
    memcpy(code,shake_stub,sizeof(shake_stub));
    memcpy(code+SHAKE_FRAME30,&frame30,4);
    memcpy(code+SHAKE_SLACK,&slack,4);
    memcpy(image+phase.at+phase.mark[0],call,5);
    printf("Frame rate: camera shake keeps 30 FPS's rhythm at %d FPS (new targets as often as at 30, eased "
           "between)\n",fps);
    return 0;
}

/* At the shipped 30 FPS only the aim param race fix goes in (the same race flips a pose on about 0.2%
 * of frames there); 0 when patched (the stub page is then to be made executable), -1 when not. */
int rnc_frame_rate_shipped(unsigned char *image, uint64_t size, unsigned char *stub, size_t stub_size) {
    return aim_race_install(image,size,30,stub,stub_size);
}

/* Rewrites the eboot (at image offset 0, `size` bytes) for `fps` frames per second, with the UI
 * clock stubs in `stub` (`stub_size` bytes after the image; NULL: none); 0 when patched, -1 when the
 * code is not the one this was made for (nothing is changed then). */
int rnc_frame_rate_install(unsigned char *image, uint64_t size, int fps, unsigned char *stub, size_t stub_size) {
    const float n=60.0f/(float)fps, frame=n*VBLANK_PERIOD, thirtieth=1.0f/30.0f, two=2.0f;
    const double sixtieth=1.0/60.0, floor=1.0/((double)fps*1.001);
    RncSiteMatch params, pacer, step, nominal, tick, clock;
    if (rnc_site(image,size,RNC_SITE_RENDER_PARAMS,&params,"Frame rate") ||
        rnc_site(image,size,RNC_SITE_PACER,&pacer,"Frame rate") ||
        rnc_site(image,size,RNC_SITE_CLOCK_FLOOR,&step,"Frame rate") ||
        rnc_site(image,size,RNC_SITE_FRAME_TIME,&nominal,"Frame rate") ||
        pacer.ref[0]>size-0x20 || step.ref[0]>size-8 || nominal.ref[0]>size-4 || nominal.ref[1]>size-4 ||
        memcmp(image+params.at+params.mark[0],&two,4) || memcmp(image+step.ref[0],&sixtieth,8) ||
        memcmp(image+nominal.ref[0],&thirtieth,4) || memcmp(image+nominal.ref[1],&thirtieth,4)) {
        printf("Frame rate: the game's code is not the one frame_rate=%d was made for; it stays at 30 FPS\n",fps);
        return -1;
    }
    memcpy(image+params.at+params.mark[0],&n,4);
    if (fps>60) memcpy(image+step.ref[0],&floor,8);
    memcpy(image+nominal.ref[0],&frame,4);
    memcpy(image+nominal.ref[1],&frame,4);
    if (!rnc_site(image,size,RNC_SITE_UI_TICK,&tick,"Frame rate")) {
        ui_install(image,&tick);
        if (rnc_site(image,size,RNC_SITE_GFX_CLOCK,&clock,"Frame rate") ||
            ui_clock_install(image,size,stub,stub_size,&tick,&clock))
            puts("Frame rate: UI intervals keep 30 Hz");
    } else {
        puts("Frame rate: the UI keeps 30 Hz");
    }
    blends_install(image,size,fps,stub,stub_size);
    aim_race_install(image,size,fps,stub,stub_size);
    shake_install(image,size,fps,stub,stub_size);
    fast_n=n;
    pacer_n=(float *)(image+pacer.ref[0]+0x1c);
    pthread_t thread;
    if (!pthread_create(&thread,NULL,video_watch,NULL)) pthread_detach(thread);
    else pacer_n=NULL;
    printf("Frame rate: %d FPS (%.3f vblanks per frame, nominal frame %.2f ms%s)\n",fps,(double)n,(double)frame*1e3,
           fps>60 ? "; the present limit must allow it: fps_limit, or a faster display" : "");
    return 0;
}
