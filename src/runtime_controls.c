/* rnc: camera sensitivity (settings.ini camera_sensitivity and camera_sensitivity_vertical, in
 * percent; gpu/rnc_gpu.h). 100 is the game's own speed.
 *
 * The game's LOOK SENSITIVITY option (its profile's float +0, option 10) is never read in play, and
 * its menu has no row for it, so the turn speed is scaled where the game makes it. Every camera that
 * turns with the right stick asks its CameraStickConfig (MaxHorizontalSpeed, MaxVerticalSpeed and
 * their accelerated speeds, curves and dead zones) for the turn rates of this frame's stick:
 * TurnRates(config, x, y, &yaw, &pitch) (1.00 0xf8e780, 1.09 0xf5cd60) calls the config's own
 * function, then gives each rate the sign of its stick axis and stores it:
 *
 *     vmovss xmm0,[rbp-0x18]; vmulss xmm0,xmm0,[rbx]; vmovss [rbx],xmm0      yaw   *= sign x
 *     vmovss xmm0,[rbp-0x14]; vmulss xmm0,xmm0,[r14]; vmovss [r14],xmm0      pitch *= sign y
 *
 * The second load (5 bytes) becomes a jump to a stub after the image, which scales the stored yaw
 * by the horizontal factor, does the pitch's three instructions with the vertical factor, and jumps
 * back after them. The dead zones, the response curves and the acceleration ramp stay the game's:
 * only the rate they give is scaled, as a higher MaxHorizontalSpeed would. The factors are two
 * floats in a writable page next to the stub, so a change shows from the next frame; at 100 % the
 * game's bytes are put back. The jump replaces one whole instruction within one cache line, so a
 * CPU running the function sees the game's instruction or the jump, never a mix.
 *
 * The site needs this build's bytes (byte-checked per build, as runtime_sites.c does); on other
 * code the option is off (rnc_controls_available 0) and the page hides its rows.
 *
 * Mouse look turns the camera itself (settings.ini mouse_look; the pad's host thread hands the
 * motion over, runtime_pad.c). A stick only sets a turn speed, which the camera reaches through its
 * own acceleration and holds under its speed cap, so a mouse driving the stick turns late, along a
 * curve, and never faster than the cap. Instead the mouse's angle goes straight into the yaw and
 * pitch of the hero camera (the camera of play, of the L2 strafe/aim and of the hero's other stick
 * configs), once per frame, just before the game adds its own dt x speed:
 * - its turn (1.00 0x1be600, 1.09 0x1bd4b0; (camera, dt)): yaw +0x29c and pitch +0x2a0 (radians)
 *   move by the mouse within their limits ([+0x2b4, +0x2b8], [+0x2ac, +0x2b0]), never further out;
 *   the game then wraps, limits and turns them by its own speed (0 with the stick at rest);
 * - its takeover (the update's call of vtable +0xc0; 1.00 0x1bde9d, 1.09 0x1bcdad): while the hero
 *   moves and the right stick rests, a camera behaviour (the follow) drives the camera and the turn
 *   is skipped. For that call only the camera's stick (+0x25c, +0x260) reads pushed the mouse's way
 *   while the mouse moves and MOUSE_HOLD_US after, as when a stick turns the camera; then it is put
 *   back. TurnRates has read the stick before, so the stick's own turn stays 0.
 * The turn's first 5 bytes and the takeover's call (6) become jumps to stubs in the turn rates'
 * code page (from MOUSE_STUBS), which call mouse_turn / mouse_takeover (SysV; the takeover calls
 * the game's function itself) and jump back. Both count (rnc_controls_mouse_turns: while it rises
 * the hero camera takes the mouse; in menus, vehicles and other cameras it stops and the pad tilts
 * the stick again). mouse_turn adds the motion given since: right turns to a lower yaw and down to
 * a higher pitch, as the stick does, reversed by the game's INVERT CAMERA HORIZONTAL / VERTICAL
 * (user 0's player options +8 / +9, RNC_SITE_PLAYER_OPTIONS). Without mouse motion both leave the
 * camera alone, so a gamepad's camera stays the game's. The sites are byte-checked like the others;
 * without them the mouse tilts the stick. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

/* TurnRates' end: the call to the config's function, the yaw's sign (3 instructions), | the pitch's
 * (3 instructions, the first one the patch's), the epilogue. ref0 the config's function. */
static const RncSite turn_site={"camera turn rate",{
    {0xf8e7d9,"e8 r0 c5 fa 10 45 e8 c5 fa 59 03 c5 fa 11 03 | c5 fa 10 45 ec c4 c1 7a 59 06 c4 c1 7a 11 06 "
              "48 83 c4 10 5b 41 5e 5d c3"},
    {0xf5cdb9,"e8 r0 c5 fa 10 45 e8 c5 fa 59 03 c5 fa 11 03 | c5 fa 10 45 ec c4 c1 7a 59 06 c4 c1 7a 11 06 "
              "48 83 c4 10 5b 41 5e 5d c3"}}};
enum { PITCH_BYTES=15 }; /* the pitch's three instructions, from the mark */
enum { MOUSE_STUBS=0x100, MOUSE_STUB_SIZE=0x80 }; /* the mouse turns' stubs in the code page */

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int available[RNC_CTL_OPTIONS];
static int image_writable=1;          /* until rnc_controls_install returns */
static unsigned char *base;           /* the image, for the log's guest offsets */
static unsigned char *site;           /* the pitch's first instruction */
static unsigned char game_bytes[8], jump_bytes[8];
static float *scale;                  /* [0] horizontal, [1] vertical */
static int patched;
static int last[RNC_CTL_OPTIONS];
static const char *const names[RNC_CTL_OPTIONS]={"camera_sensitivity","camera_sensitivity_vertical"};

/* Replaces the 8 bytes at `at` (one cache line), `from` until now, with `to` while the game may run
 * them: writable for one store, then executable and read-only again; a plain copy before the loader
 * protects the image. 0, or -1 when the code is not `from` or the protection cannot change. */
static int code_swap(unsigned char *at, const unsigned char *from, const unsigned char *to) {
    if (memcmp(at,from,8)) {
        printf("Controls: the game's code at 0x%llx is not what the option expects; left as it is\n",
               (unsigned long long)(at-base));
        return -1;
    }
    if (image_writable) { memcpy(at,to,8); return 0; }
    uint64_t v;
    memcpy(&v,to,8);
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(at,8,PAGE_EXECUTE_READWRITE,&old)) return -1;
    __atomic_store_n((uint64_t *)(void *)at,v,__ATOMIC_RELEASE);
    VirtualProtect(at,8,old,&old);
    FlushInstructionCache(GetCurrentProcess(),at,8);
#else
    const uintptr_t page=(uintptr_t)sysconf(_SC_PAGESIZE), start=(uintptr_t)at&~(page-1);
    const size_t length=(uintptr_t)at+8-start;
    if (mprotect((void *)start,length,PROT_READ|PROT_WRITE|PROT_EXEC)) return -1;
    __atomic_store_n((uint64_t *)(void *)at,v,__ATOMIC_RELEASE); /* x86: one store within the line */
    mprotect((void *)start,length,PROT_READ|PROT_EXEC);
#endif
    return 0;
}

/* A percent as the stub's factor. */
static float factor(int percent) { return (float)percent/100.0f; }

/* The settings into the factors and the jump (lock held): the jump only while a factor is not 1. */
static void apply_locked(int log) {
    int v[RNC_CTL_OPTIONS];
    for (int i=0;i<RNC_CTL_OPTIONS;++i) v[i]=available[i] ? rnc_controls_setting(i) : last[i];
    if (!site) return;
    const float h=factor(v[RNC_CTL_CAMERA]), vert=factor(v[RNC_CTL_CAMERA])*factor(v[RNC_CTL_CAMERA_VERTICAL]);
    uint32_t bits[2];
    memcpy(&bits[0],&h,4);
    memcpy(&bits[1],&vert,4);
    __atomic_store_n((uint32_t *)(void *)&scale[0],bits[0],__ATOMIC_RELEASE);
    __atomic_store_n((uint32_t *)(void *)&scale[1],bits[1],__ATOMIC_RELEASE);
    const int want=h!=1.0f || vert!=1.0f;
    if (want!=patched) {
        if (!code_swap(site,want ? game_bytes : jump_bytes,want ? jump_bytes : game_bytes)) patched=want;
        else { site=NULL; memset(available,0,sizeof(available)); return; }
    }
    for (int i=0;i<RNC_CTL_OPTIONS;++i) {
        if (log && v[i]!=last[i]) printf("Controls: %s=%d from the next frame\n",names[i],v[i]);
        last[i]=v[i];
    }
}

void rnc_controls_apply(void) {
    pthread_mutex_lock(&lock);
    apply_locked(1);
    pthread_mutex_unlock(&lock);
}

int rnc_controls_available(int option) {
    return option>=0 && option<RNC_CTL_OPTIONS ? available[option] : 0;
}

/* --- mouse look -------------------------------------------------------------------------------- */

enum { MOUSE_HOLD_US=250000 }; /* the mouse counts as camera input this long after it moved */
static pthread_mutex_t mouse_lock=PTHREAD_MUTEX_INITIALIZER;
static float mouse_right, mouse_down;          /* degrees given and not yet turned */
static float mouse_dir_x, mouse_dir_y;         /* the last motion's direction (unit) */
static uint64_t mouse_moved_us;                /* when motion was last given */
static unsigned mouse_turns;                   /* hero camera updates that called the loader */
static const unsigned char *player_options;    /* user 0's options (invert x +8, y +9) */
#define DEGREE 0.017453292f

static uint64_t mouse_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u;
}

void rnc_controls_mouse_move(float right, float down) {
    const float length=sqrtf(right*right+down*down);
    pthread_mutex_lock(&mouse_lock);
    mouse_right+=right; mouse_down+=down;
    if (length>0) { mouse_dir_x=right/length; mouse_dir_y=down/length; mouse_moved_us=mouse_now_us(); }
    pthread_mutex_unlock(&mouse_lock);
}
void rnc_controls_mouse_drop(void) {
    pthread_mutex_lock(&mouse_lock);
    mouse_right=mouse_down=0;
    mouse_moved_us=0;
    pthread_mutex_unlock(&mouse_lock);
}
unsigned rnc_controls_mouse_turns(void) { return __atomic_load_n(&mouse_turns,__ATOMIC_ACQUIRE); }

static float field(const unsigned char *camera, unsigned offset) { float v; memcpy(&v,camera+offset,4); return v; }
static void set_field(unsigned char *camera, unsigned offset, float v) { memcpy(camera+offset,&v,4); }

/* An angle moved by `delta` within [low, high] (radians), never further out than it was. A range
 * of a whole turn or more is not held: the game wraps such an angle. Holding it here matters: the
 * game wraps before it limits, so a big move past a limit would come out at the other one. */
static float turned(float angle, float delta, float low, float high) {
    const float to=angle+delta;
    if (high-low>=6.28f) return to;
    if (delta>0 && to>high) return angle>high ? angle : high;
    if (delta<0 && to<low) return angle<low ? angle : low;
    return to;
}

/* The hero camera's turn, before the game's (camera, dt): takes the motion given since and moves
 * yaw +0x29c and pitch +0x2a0 by it, as radians in the game's directions (a stick right lowers the
 * yaw, down raises the pitch) after its invert options, within their limits. Nothing is written
 * without motion. */
static void ABI mouse_turn(unsigned char *camera) {
    __atomic_add_fetch(&mouse_turns,1,__ATOMIC_RELEASE);
    pthread_mutex_lock(&mouse_lock);
    const float right=mouse_right, down=mouse_down;
    mouse_right=mouse_down=0;
    pthread_mutex_unlock(&mouse_lock);
    if (right==0.0f && down==0.0f) return;
    const int invert_x=player_options && player_options[8], invert_y=player_options && player_options[9];
    const float yaw=(invert_x ? right : -right)*DEGREE, pitch=(invert_y ? -down : down)*DEGREE;
    set_field(camera,0x29c,turned(field(camera,0x29c),yaw,field(camera,0x2b4),field(camera,0x2b8)));
    set_field(camera,0x2a0,turned(field(camera,0x2a0),pitch,field(camera,0x2ac),field(camera,0x2b0)));
}

/* The hero camera's takeover (vtable +0xc0: camera, its owner, the stick's turn rates, dt; 1 when
 * a behaviour drives the camera this frame), called for the game: while the mouse moves (motion
 * not yet turned, or given within MOUSE_HOLD_US) and the camera's stick (+0x25c, +0x260) rests,
 * the stick reads pushed the mouse's way for this call only, so a behaviour lets the player turn
 * the camera, as it does for a pushed stick. */
typedef unsigned char (ABI *CameraTakeover)(unsigned char *camera, void *owner, float yaw_rate, float pitch_rate,
                                            float dt);
static unsigned char ABI mouse_takeover(unsigned char *camera, void *owner, CameraTakeover takeover,
                                        float yaw_rate, float pitch_rate, float dt) {
    __atomic_add_fetch(&mouse_turns,1,__ATOMIC_RELEASE);
    pthread_mutex_lock(&mouse_lock);
    const int moving=mouse_right!=0.0f || mouse_down!=0.0f ||
                     (mouse_moved_us && mouse_now_us()-mouse_moved_us<MOUSE_HOLD_US);
    const float x=mouse_dir_x, y=mouse_dir_y;
    pthread_mutex_unlock(&mouse_lock);
    const float stick_x=field(camera,0x25c), stick_y=field(camera,0x260);
    const int push=moving && fabsf(stick_x)<0.01f && fabsf(stick_y)<0.01f;
    if (push) { set_field(camera,0x25c,x); set_field(camera,0x260,y); }
    const unsigned char taken=takeover(camera,owner,yaw_rate,pitch_rate,dt);
    if (push) { set_field(camera,0x25c,stick_x); set_field(camera,0x260,stick_y); }
    return taken;
}

/* Little-endian rel32 from the end of an instruction at `end` to `target`; 0 when out of reach. */
static int rel32(const unsigned char *end, const void *target, int32_t *out) {
    const int64_t d=(int64_t)((uintptr_t)target-(uintptr_t)end);
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    *out=(int32_t)d;
    return 1;
}

/* Mouse look's stub for the hero camera's site `index` at `stub`, then the jump to it. The turn
 * (its entry): aligns the stack, calls mouse_turn with the camera (rdi, kept with dt in xmm0),
 * runs the 5 bytes the jump replaces and goes on after them. The takeover (call [rax+0xc0], with
 * rax the camera's vtable): calls mouse_takeover with the game's function in rdx (its stack is the
 * call's) and goes on after the call with its result in al. A missing site, or one out of reach,
 * leaves the camera to the stick. */
static void mouse_install(unsigned char *image, uint64_t size, int index, unsigned char *stub, const void *fn) {
    RncSiteMatch m;
    if (rnc_site(image,size,index,&m,"Controls")) return;
    unsigned char *at=image+m.at+m.mark[0], *p=stub;
    const int turn=index==RNC_SITE_HERO_CAMERA_TURN;
    const size_t length=turn ? 5 : 6; /* the bytes the jump replaces */
    /* push rdi; push rbp; mov rbp,rsp; sub rsp,16; and rsp,-16; vmovss [rsp],xmm0 */
    static const unsigned char turn_enter[]={0x57,0x55,0x48,0x89,0xe5,0x48,0x83,0xec,0x10,0x48,0x83,0xe4,0xf0,
                                             0xc5,0xfa,0x11,0x04,0x24};
    /* vmovss xmm0,[rsp]; mov rsp,rbp; pop rbp; pop rdi */
    static const unsigned char turn_leave[]={0xc5,0xfa,0x10,0x04,0x24,0x48,0x89,0xec,0x5d,0x5f};
    static const unsigned char takeover_enter[]={0x48,0x8b,0x90,0xc0,0x00,0x00,0x00}; /* mov rdx,[rax+0xc0] */
    if (turn) { memcpy(p,turn_enter,sizeof(turn_enter)); p+=sizeof(turn_enter); }
    else { memcpy(p,takeover_enter,sizeof(takeover_enter)); p+=sizeof(takeover_enter); }
    const uint64_t target=(uint64_t)(uintptr_t)fn;
    *p++=0x48; *p++=0xb8; memcpy(p,&target,8); p+=8;     /* movabs rax,fn */
    *p++=0xff; *p++=0xd0;                                 /* call rax */
    if (turn) {
        memcpy(p,turn_leave,sizeof(turn_leave)); p+=sizeof(turn_leave);
        memcpy(p,at,5); p+=5;                             /* the game's 5 bytes */
    }
    int32_t back, there;
    if (!rel32(p+5,at+length,&back) || !rel32(at+5,stub,&there)) {
        printf("Controls: mouse look's stub is out of reach of the %s; the mouse tilts the stick\n",
               rnc_site_table()[index].name);
        return;
    }
    *p++=0xe9; memcpy(p,&back,4);                         /* jmp back */
    at[0]=0xe9; memcpy(at+1,&there,4);
    if (length>5) memset(at+5,0x90,length-5);
    printf("Controls: mouse look takes the %s at 0x%llx\n",rnc_site_table()[index].name,
           (unsigned long long)(m.at+m.mark[0]));
}

int rnc_controls_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data,
                         size_t page_size) {
    pthread_mutex_lock(&lock);
    base=image;
    image_writable=1;
    site=NULL;
    patched=0;
    memset(available,0,sizeof(available));
    for (int i=0;i<RNC_CTL_OPTIONS;++i) last[i]=100;
    RncSiteMatch m;
    const char *why="";
    int ok=0;
    if (!code || !data || page_size<64) why="no room for its stub";
    else if (rnc_site_match(image,size,rnc_build(),rnc_build_exact(),&turn_site,&m,&why)) {}
    else if (((uintptr_t)(image+m.at+m.mark[0])&63)>56) why="its instruction crosses a cache line";
    else {
        unsigned char *at=image+m.at+m.mark[0], *p=code;
        float *f=(float *)(void *)data;
        int32_t r[4];
        f[0]=f[1]=1.0f;
        /* yaw (stored at [rbx]) *= horizontal; then the pitch's three with *= vertical; back. */
        static const unsigned char yaw_load[]={0xc5,0xfa,0x10,0x03}, yaw_store[]={0xc5,0xfa,0x11,0x03},
                                   mul_rip[]={0xc5,0xfa,0x59,0x05};
        if (rel32(code+8+4+4+5+5+8,&f[1],&r[1]) && rel32(code+4+8,&f[0],&r[0]) &&
            rel32(code+4+8+4+5+5+8+5+5,at+PITCH_BYTES,&r[2]) && rel32(at+5,code,&r[3])) {
            memcpy(p,yaw_load,4); p+=4;
            memcpy(p,mul_rip,4); memcpy(p+4,&r[0],4); p+=8;
            memcpy(p,yaw_store,4); p+=4;
            memcpy(p,at,10); p+=10;                      /* vmovss xmm0,[rbp-0x14]; vmulss xmm0,xmm0,[r14] */
            memcpy(p,mul_rip,4); memcpy(p+4,&r[1],4); p+=8;
            memcpy(p,at+10,5); p+=5;                     /* vmovss [r14],xmm0 */
            *p++=0xe9; memcpy(p,&r[2],4); p+=4;
            memcpy(game_bytes,at,8);
            memcpy(jump_bytes,at,8);
            jump_bytes[0]=0xe9;
            memcpy(jump_bytes+1,&r[3],4);
            scale=f;
            site=at;
            ok=1;
        } else why="its stub is out of reach";
    }
    if (ok) {
        for (int i=0;i<RNC_CTL_OPTIONS;++i) available[i]=1;
        apply_locked(0);
        printf("Controls: camera sensitivity %d%%, vertical %d%% (the turn rates at 0x%llx)\n",
               last[RNC_CTL_CAMERA],last[RNC_CTL_CAMERA_VERTICAL],(unsigned long long)(site-image));
    } else {
        printf("Controls: camera sensitivity unavailable in this game build (%s)\n",why);
    }
    if (code && page_size>=MOUSE_STUBS+2*MOUSE_STUB_SIZE) { /* mouse look on the hero camera */
        RncSiteMatch om;
        player_options=!rnc_site(image,size,RNC_SITE_PLAYER_OPTIONS,&om,"Controls") ? image+om.ref[0]+0x10 : NULL;
        RncSiteMatch tm;
        if (!rnc_site(image,size,RNC_SITE_HERO_CAMERA_TURN,&tm,"Controls")) { /* the takeover only with it */
            mouse_install(image,size,RNC_SITE_HERO_CAMERA_TURN,code+MOUSE_STUBS,(const void *)mouse_turn);
            mouse_install(image,size,RNC_SITE_HERO_CAMERA_TAKEOVER,code+MOUSE_STUBS+MOUSE_STUB_SIZE,
                          (const void *)mouse_takeover);
        }
    }
    image_writable=0;
    pthread_mutex_unlock(&lock);
    return ok ? 0 : -1;
}
