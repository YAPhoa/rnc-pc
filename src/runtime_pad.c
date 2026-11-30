/* libScePad on SDL3 gamepads, with a keyboard (and mouse buttons) as a second source. SDL events
 * are pumped by the window thread (gpu/shim/window.cpp); here state is only sampled, on the pad's
 * own host thread (host_thread).
 *
 * Gamepads map by position: the bottom face button is Cross, right Circle, left Square, top
 * Triangle (an Xbox pad's A B X Y). View/Back clicks the touchpad; a DualSense's own touchpad works.
 *
 * Default keyboard layout for Ratchet & Clank, by key position (key_map changes it, see
 * apply_button_map):
 *   WASD move (left stick), the mouse the camera (no camera keys: key_map's rstick_* adds them),
 *   Space/Enter Cross (jump), F Square (wrench), E/Mouse Middle Triangle (weapon wheel),
 *   Q/Backspace Circle (swingshot, back), Mouse Left R2 (fire), Mouse Right L2 (strafe/aim),
 *   C R1, Left Shift L1 (jetpack), V/Mouse X2 R3 (target/zoom), Z L3,
 *   1-4 d-pad Up/Right/Down/Left (quick select) and arrow keys, Tab/M touchpad click (map),
 *   Escape/P Options (pause). In the game's menus Mouse Left is Cross instead (menu_select); in the
 *   weapon wheel the mouse points and its scroll wheel turns the page (wheel_mouse). */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <SDL3/SDL.h>
#include <sys/stat.h>

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define PAD_HANDLE 1

enum {
    BTN_L3=0x2, BTN_R3=0x4, BTN_OPTIONS=0x8, BTN_UP=0x10, BTN_RIGHT=0x20, BTN_DOWN=0x40, BTN_LEFT=0x80,
    BTN_L2=0x100, BTN_R2=0x200, BTN_L1=0x400, BTN_R1=0x800, BTN_TRIANGLE=0x1000, BTN_CIRCLE=0x2000,
    BTN_CROSS=0x4000, BTN_SQUARE=0x8000, BTN_TOUCHPAD=0x100000,
    /* Host-only sources, never shown to the game: a touchpad click from a button or key without a
     * touch surface (play_click turns it into a touch and a click), and the keyboard's sticks. */
    CLICK=0x80000000,
    LSTICK_UP=0x00010000, LSTICK_DOWN=0x00020000, LSTICK_LEFT=0x00040000, LSTICK_RIGHT=0x00080000,
    RSTICK_UP=0x00200000, RSTICK_DOWN=0x00400000, RSTICK_LEFT=0x00800000, RSTICK_RIGHT=0x01000000,
    STICK_DIRECTIONS=LSTICK_UP|LSTICK_DOWN|LSTICK_LEFT|LSTICK_RIGHT|RSTICK_UP|RSTICK_DOWN|RSTICK_LEFT|RSTICK_RIGHT,
    /* A keyboard source that is Cross while a menu has the input (sample_keyboard). */
    MENU_SELECT=0x02000000,
};
/* Keyboard map sources past the scancodes are mouse buttons: MOUSE_SOURCE + SDL_BUTTON_LEFT... */
enum { MOUSE_SOURCE=SDL_SCANCODE_COUNT };
typedef struct { uint16_t x, y; uint8_t id, reserve[3]; } PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2, analog_padding[2];
    float orientation[4], acceleration[3], angular_velocity[3];
    uint8_t touch_count, touch_reserve[3];
    uint32_t touch_held_time;
    PadTouch touches[2];
    uint8_t connected, pad0[3];
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count, reserve[2], unique_length, unique[12];
} PadData;
typedef struct {
    float pixel_density; uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
_Static_assert(sizeof(PadData)==120,"OrbisPadData layout");
_Static_assert(sizeof(PadTouch)==8,"OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData,touches)==60,"OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData,timestamp)==80,"OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo)==28,"OrbisPadControllerInformation layout");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized, opened, sdl_ready;
static size_t reads, vibrations;
/* The host side runs on its own thread (host_thread): opening, closing and even reading an SDL
 * gamepad can block for hundreds of ms while a Bluetooth pad connects or drops (SDL holds its
 * joystick lock meanwhile), and on the game's thread that froze the frame. The thread samples every
 * millisecond and a read copies the latest sample, so the game's threads make no gamepad calls. */
static pthread_mutex_t host_lock=PTHREAD_MUTEX_INITIALIZER;
static PadData host_sample;           /* under host_lock */
static char gamepad_name[64]="none";  /* under host_lock */
static struct { uint8_t large, small; uint32_t serial; } rumble; /* under host_lock */
static int reconnect_wanted;          /* atomic: the pad file's reconnect token */

static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
/* Pad calls run on the game's own threads, so a slow one is a late frame: calls over 2 ms are
 * counted per kind (read, vibration, info, and the host thread's sample) and the first 20 printed.
 * One thread notes each kind; the shared count and start time are atomic. */
enum { SLOW_READ, SLOW_VIBRATION, SLOW_INFO, SLOW_HOST, SLOW_KINDS };
static size_t slow_calls[SLOW_KINDS], slow_shown;
static uint64_t slow_max_us[SLOW_KINDS], slow_epoch;
static void note_call(int kind, uint64_t start) {
    static const char *const names[SLOW_KINDS]={"read","vibration","info","host sample"};
    const uint64_t us=now_us()-start;
    uint64_t unset=0;
    __atomic_compare_exchange_n(&slow_epoch,&unset,start,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
    if (us<2000) return;
    ++slow_calls[kind];
    if (us>slow_max_us[kind]) slow_max_us[kind]=us;
    if (__atomic_fetch_add(&slow_shown,1,__ATOMIC_RELAXED)<20)
        printf("Runtime: slow pad %s %.1f ms at %.3f s\n",names[kind],us/1e3,(start-__atomic_load_n(&slow_epoch,__ATOMIC_RELAXED))/1e6);
}
static uint8_t axis(int16_t v) { int x=(v+32768)>>8; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }
static uint8_t trigger(int16_t v) { int x=v>>7; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }
static uint16_t touch_axis(float v, int max) {
    return (uint16_t)(v<=0.0f ? 0 : v>=1.0f ? max : (int)(v*max+0.5f));
}

/* A click without a touch surface (Back/View, the T key, the pad file) is played like a finger in
 * the middle of the touchpad: the touch is reported CLICK_LEAD_US before the button, the button
 * stays at least CLICK_HOLD_US, and the touch lingers CLICK_TAIL_US after the release, as a real
 * finger would. */
enum { CLICK_LEAD_US=50000, CLICK_HOLD_US=50000, CLICK_TAIL_US=100000 };
static struct { bool active; uint64_t pressed, released; } click;
static void play_click(PadData *d) {
    const uint64_t now=d->timestamp;
    bool source=(d->buttons & CLICK)!=0;
    d->buttons&=~CLICK;
    if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) { /* a replay, or a pad without fingers */
        d->buttons&=~BTN_TOUCHPAD;
        source=true;
    }
    if (source && (!click.active || click.released)) { click.active=true; click.pressed=now; click.released=0; }
    else if (!source && click.active && !click.released) click.released=now;
    if (!click.active) return;
    const uint64_t down=click.pressed+CLICK_LEAD_US;
    uint64_t up=down+CLICK_HOLD_US;
    if (!click.released) up=UINT64_MAX;
    else if (click.released>up) up=click.released;
    if (now>=up && now-up>=CLICK_TAIL_US) { click.active=false; return; }
    if (d->touch_count<2) {
        d->touches[d->touch_count]=(PadTouch){.x=960,.y=471,.id=d->touch_count};
        ++d->touch_count;
    }
    if (now>=down && now<up) d->buttons|=BTN_TOUCHPAD;
}

static int pad_icons(SDL_Gamepad *g);
/* Host thread: the open gamepad, closing it when it is gone or the pad file asked for a reconnect,
 * and looking for one every 100 ms while there is none. A pad connected before any input sets the
 * prompts' first guess (runtime_prompts.c). */
static SDL_Gamepad *host_gamepad(SDL_Gamepad *g, uint64_t now, uint64_t *next_scan, uint8_t *connected_count) {
    if (g && (__atomic_exchange_n(&reconnect_wanted,0,__ATOMIC_ACQ_REL) || !SDL_GamepadConnected(g))) {
        SDL_CloseGamepad(g); g=NULL;
        pthread_mutex_lock(&host_lock); strcpy(gamepad_name,"none"); pthread_mutex_unlock(&host_lock);
        puts("Runtime: gamepad closed");
    }
    if (g || now<*next_scan) return g;
    *next_scan=now+100000;
    __atomic_store_n(&reconnect_wanted,0,__ATOMIC_RELEASE);
    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count);
    if (ids && count>0 && (g=SDL_OpenGamepad(ids[0]))) {
        ++*connected_count;
        const char *name=SDL_GetGamepadName(g);
        pthread_mutex_lock(&host_lock);
        snprintf(gamepad_name,sizeof(gamepad_name),"%s",name ? name : "gamepad");
        pthread_mutex_unlock(&host_lock);
        printf("Runtime: gamepad connected: %s\n",name ? name : "gamepad");
    }
    SDL_free(ids);
    return g;
}
/* Button sources: a host button or key and the PS4 button it presses. The defaults below can be
 * changed per PS4 button with pad_map (gamepad) and key_map (keyboard and mouse) in settings.ini,
 * or RNC_PAD_MAP / RNC_KEY_MAP, e.g. key_map=cross=G,cross=Mouse Left,square=Left Shift
 * or pad_map=cross=b,circle=a: comma-separated <ps4 button>=<SDL key, mouse or gamepad button name>.
 * A mapped PS4 button loses its default sources, and naming it again adds a source; <ps4 button>=None
 * leaves it without any. touchpad is the touchpad click; the keyboard's stick directions (lstick_up
 * ... rstick_right) are mapped too; gamepad axes and the real touchpad are unchanged. menu_select
 * (keyboard only, Mouse Left by default) is a source that presses Cross, and nothing else, while
 * one of the game's menus has the input (sample_keyboard). */
static const struct { const char *name; uint32_t ps; } ps_names[]={
    {"cross",BTN_CROSS}, {"circle",BTN_CIRCLE}, {"square",BTN_SQUARE}, {"triangle",BTN_TRIANGLE},
    {"l1",BTN_L1}, {"r1",BTN_R1}, {"l2",BTN_L2}, {"r2",BTN_R2}, {"l3",BTN_L3}, {"r3",BTN_R3},
    {"options",BTN_OPTIONS}, {"touchpad",CLICK},
    {"up",BTN_UP}, {"down",BTN_DOWN}, {"left",BTN_LEFT}, {"right",BTN_RIGHT},
    {"lstick_up",LSTICK_UP}, {"lstick_down",LSTICK_DOWN}, {"lstick_left",LSTICK_LEFT}, {"lstick_right",LSTICK_RIGHT},
    {"rstick_up",RSTICK_UP}, {"rstick_down",RSTICK_DOWN}, {"rstick_left",RSTICK_LEFT}, {"rstick_right",RSTICK_RIGHT},
    {"menu_select",MENU_SELECT},
};
static const struct { const char *name; int button; } mouse_names[]={
    {"Mouse Left",SDL_BUTTON_LEFT}, {"Mouse Middle",SDL_BUTTON_MIDDLE}, {"Mouse Right",SDL_BUTTON_RIGHT},
    {"Mouse X1",SDL_BUTTON_X1}, {"Mouse X2",SDL_BUTTON_X2},
};
typedef struct { int source; uint32_t ps; } ButtonSource;
typedef struct { ButtonSource entries[64]; size_t count; } ButtonMap;
static ButtonMap pad_map={{
    {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE},
    {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE}, {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,BTN_L1}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,BTN_R1},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK,BTN_L3}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK,BTN_R3},
    {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS}, {SDL_GAMEPAD_BUTTON_BACK,CLICK},
    {SDL_GAMEPAD_BUTTON_TOUCHPAD,BTN_TOUCHPAD},
    {SDL_GAMEPAD_BUTTON_DPAD_UP,BTN_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,BTN_DOWN},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT,BTN_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,BTN_RIGHT},
},15};
static ButtonMap key_map={{
    {SDL_SCANCODE_W,LSTICK_UP}, {SDL_SCANCODE_S,LSTICK_DOWN}, {SDL_SCANCODE_A,LSTICK_LEFT}, {SDL_SCANCODE_D,LSTICK_RIGHT},
    {SDL_SCANCODE_UP,BTN_UP}, {SDL_SCANCODE_DOWN,BTN_DOWN}, {SDL_SCANCODE_LEFT,BTN_LEFT}, {SDL_SCANCODE_RIGHT,BTN_RIGHT},
    {SDL_SCANCODE_1,BTN_UP}, {SDL_SCANCODE_2,BTN_RIGHT}, {SDL_SCANCODE_3,BTN_DOWN}, {SDL_SCANCODE_4,BTN_LEFT},
    {SDL_SCANCODE_SPACE,BTN_CROSS}, {SDL_SCANCODE_RETURN,BTN_CROSS}, {SDL_SCANCODE_KP_ENTER,BTN_CROSS}, {SDL_SCANCODE_Q,BTN_CIRCLE},
    {SDL_SCANCODE_BACKSPACE,BTN_CIRCLE}, {SDL_SCANCODE_F,BTN_SQUARE}, {SDL_SCANCODE_E,BTN_TRIANGLE}, {SDL_SCANCODE_LSHIFT,BTN_L1},
    {SDL_SCANCODE_C,BTN_R1}, {SDL_SCANCODE_Z,BTN_L3}, {SDL_SCANCODE_V,BTN_R3}, {SDL_SCANCODE_TAB,CLICK},
    {SDL_SCANCODE_M,CLICK}, {SDL_SCANCODE_ESCAPE,BTN_OPTIONS}, {SDL_SCANCODE_P,BTN_OPTIONS}, {MOUSE_SOURCE+SDL_BUTTON_LEFT,BTN_R2},
    {MOUSE_SOURCE+SDL_BUTTON_RIGHT,BTN_L2}, {MOUSE_SOURCE+SDL_BUTTON_MIDDLE,BTN_TRIANGLE}, {MOUSE_SOURCE+SDL_BUTTON_X2,BTN_R3},
    {MOUSE_SOURCE+SDL_BUTTON_LEFT,MENU_SELECT},
},32};

static char *trim(char *text) {
    while (*text==' ' || *text=='\t') ++text;
    char *end=text+strlen(text);
    while (end>text && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r' || end[-1]=='\n')) *--end=0;
    return text;
}

/* Source of a key_map name: a mouse button, or a scancode by SDL's key names, plus Comma and Equals
 * for the two keys whose own names (',' and '=') are separators of the map. */
static int key_source(const char *name) {
    for (size_t i=0;i<sizeof(mouse_names)/sizeof(*mouse_names);++i)
        if (!SDL_strcasecmp(name,mouse_names[i].name)) return MOUSE_SOURCE+mouse_names[i].button;
    if (!SDL_strcasecmp(name,"Comma")) return SDL_SCANCODE_COMMA;
    if (!SDL_strcasecmp(name,"Equals")) return SDL_SCANCODE_EQUALS;
    return (int)SDL_GetScancodeFromName(name);
}

static void drop_sources(ButtonMap *map, uint32_t ps) {
    size_t kept=0;
    for (size_t i=0;i<map->count;++i) if (map->entries[i].ps!=ps) map->entries[kept++]=map->entries[i];
    map->count=kept;
}

/* Applies a pad_map/key_map value; returns how many entries were used. Bad entries are logged and
 * skipped, so their PS4 button keeps its default unless another entry names it. */
static int apply_button_map(ButtonMap *map, const char *spec, bool keyboard) {
    if (!spec || !*spec) return 0;
    char copy[1024];
    snprintf(copy,sizeof(copy),"%s",spec);
    int used=0;
    uint32_t named=0; /* PS4 buttons this spec already took the defaults from */
    char *entry=copy;
    while (entry) {
        char *next=strchr(entry,',');
        if (next) *next++=0;
        char *eq=strchr(entry,'=');
        if (!eq) {
            if (*trim(entry)) printf("Runtime: pad map: ignored '%s' (expected button=name)\n",trim(entry));
            entry=next;
            continue;
        }
        *eq=0;
        const char *button=trim(entry), *name=trim(eq+1);
        entry=next;
        uint32_t ps=0;
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i) if (!SDL_strcasecmp(button,ps_names[i].name)) ps=ps_names[i].ps;
        if (!keyboard && (ps & (STICK_DIRECTIONS|MENU_SELECT))) ps=0;
        if (ps && !SDL_strcasecmp(name,"None")) { /* the button gets no source at all */
            drop_sources(map,ps);
            named|=ps;
            ++used;
            continue;
        }
        const int source=!*name ? -1 : keyboard ? key_source(name) : (int)SDL_GetGamepadButtonFromString(name);
        if (!ps || source<=(keyboard ? (int)SDL_SCANCODE_UNKNOWN : (int)SDL_GAMEPAD_BUTTON_INVALID)) {
            printf("Runtime: pad map: ignored '%s=%s'\n",button,name);
            continue;
        }
        if (!(named & ps)) { drop_sources(map,ps); named|=ps; }
        if (map->count<sizeof(map->entries)/sizeof(*map->entries)) map->entries[map->count++]=(ButtonSource){source,ps};
        ++used;
    }
    return used;
}

static void load_button_maps(void) {
    static bool loaded;
    if (loaded) return;
    loaded=true;
    const int pad=apply_button_map(&pad_map,rnc_pad_map(0),false);
    const int keys=apply_button_map(&key_map,rnc_pad_map(1),true);
    if (pad || keys) printf("Runtime: pad map: %d gamepad and %d keyboard entries applied\n",pad,keys);
}

/* A stick from its four keys, as a pad's stick in its round gate: one key is full tilt on its axis,
 * two neighbours (W+A) are full tilt at 45 degrees (127/sqrt(2) on both axes, not the square's
 * corner), opposite keys cancel. An axis with no key held keeps what the gamepad reported. */
static void key_stick(uint8_t *x, uint8_t *y, bool left, bool right, bool up, bool down) {
    const int dx=(right ? 1 : 0)-(left ? 1 : 0), dy=(down ? 1 : 0)-(up ? 1 : 0);
    const bool diagonal=dx && dy;
    const uint8_t low=diagonal ? 128-90 : 0, high=diagonal ? 128+90 : 255;
    if (left || right) *x=dx<0 ? low : dx>0 ? high : 128;
    if (up || down) *y=dy<0 ? low : dy>0 ? high : 128;
}

/* Whether one of the game's menus has the input, read from the game (rnc_pad_menu_install):
 * - The game mode: the engine names the mode it switches to (1.00 0x338d70: the name table
 *   0x39dc710, indexed by mode + 1) in the pointer 0x3b654d8 (1.09: 0x31c150, 0x35342d0, 0x3758488). "Lobby" is the front end: the title screen, the
 *   main menu and its dialogs.
 * - In play, the game state stack at 0x3e87248 (1.09: 0x3b8dd48; count +0x10, states +0x14, state 0
 *   kNone at the bottom, at most 7 above it): push 0x28530 (1.09: 0x268d0) moves a state to the
 *   top, pop 0x28740 (1.09: 0x26ae0) takes it out.
 *   The top one is the input's owner: kGameplay 1 while playing; the pause menu (0x2f7d40) pushes
 *   kPauseSP 2, kPauseCredits 3 or kPauseCinematic 4, the race and Trespasser popups kPopupStart 5,
 *   the vendor kVendor 7, the galactic map kGalacticMap 12. Quick select (10), movies (11),
 *   loading (8) and system dialogs (9) are not menus. */
enum { STATE_PAUSE_SP=2, STATE_POPUP_END=6, STATE_VENDOR=7, STATE_QUICK_SELECT=10, STATE_GALACTIC_MAP=12,
       STATE_DEPTH=7 };
static const uint64_t *menu_mode;    /* the game's mode name pointer */
static uint64_t menu_lobby;          /* its value in the front end */
static const int32_t *menu_states;   /* the state stack's count, then its states */
static bool menu_focus(void) {
    static int shown=-1; /* the last state logged (host thread) */
    if (!menu_states) return false;
    const bool lobby=__atomic_load_n(menu_mode,__ATOMIC_RELAXED)==menu_lobby;
    const int32_t count=__atomic_load_n(menu_states,__ATOMIC_RELAXED);
    const int32_t top=count<0 || count>STATE_DEPTH ? -1 : __atomic_load_n(menu_states+1+count,__ATOMIC_RELAXED);
    const bool menu=lobby || (top>=STATE_PAUSE_SP && top<=STATE_VENDOR && top!=STATE_POPUP_END) || top==STATE_GALACTIC_MAP;
    if (shown!=(lobby ? -2 : top)) { /* a line per change, for the log */
        shown=lobby ? -2 : top;
        printf("Pad: game state %d%s: menu_select keys %s\n",top,lobby ? " in the front end" : "",menu ? "are Cross" : "are off");
    }
    return menu;
}
/* Once per run, true on the first sample where play has the input (state kGameplay 1 on top, out of
 * the front end): RNC_PAD_SYNC=gameplay starts a recording and a replay there, so both line up with
 * the same moment of the game whatever the loading took. */
static bool gameplay_started(void) {
    static int done;
    if (done || !menu_states) return false;
    const int32_t count=__atomic_load_n(menu_states,__ATOMIC_RELAXED);
    if (count<1 || count>STATE_DEPTH || __atomic_load_n(menu_mode,__ATOMIC_RELAXED)==menu_lobby ||
        __atomic_load_n(menu_states+1+count,__ATOMIC_RELAXED)!=1) return false;
    done=1;
    return true;
}
/* True while the weapon wheel (kQuickSelect 10) has the input in play. */
static bool weapon_wheel_open(void) {
    if (!menu_states || __atomic_load_n(menu_mode,__ATOMIC_RELAXED)==menu_lobby) return false;
    const int32_t count=__atomic_load_n(menu_states,__ATOMIC_RELAXED);
    return count>=1 && count<=STATE_DEPTH && __atomic_load_n(menu_states+1+count,__ATOMIC_RELAXED)==STATE_QUICK_SELECT;
}
static bool pad_sync_gameplay(void) {
    static int on=-1;
    if (on<0) { const char *e=getenv("RNC_PAD_SYNC"); on=e && !strcmp(e,"gameplay"); }
    return on;
}
/* The sites (runtime_sites.c, 1.00 and 1.09): the mode switch's name table and its store of the
 * name pointer, the state stack's push (states[count] at +0x14 + 4 x count in both builds) and the
 * pause menu's push, which names the state stack. */
enum { MODE_LOBBY=2 };
/* Finds the game's mode and state stack in the relocated eboot (image offset 0, `size` bytes) for
 * menu_focus; 0 when found, -1 when the code is not the one this was made for (Mouse Left then stays
 * R2 in menus too). */
int rnc_pad_menu_install(const unsigned char *image, uint64_t size) {
    RncSiteMatch names, name, push, pause;
    uint64_t lobby=0;
    if (!rnc_site(image,size,RNC_SITE_MODE_NAMES,&names,"Pad") && !rnc_site(image,size,RNC_SITE_MODE_NAME,&name,"Pad") &&
        !rnc_site(image,size,RNC_SITE_STATE_PUSH,&push,"Pad") && !rnc_site(image,size,RNC_SITE_PAUSE_PUSH,&pause,"Pad") &&
        names.ref[0]<=size-8*(MODE_LOBBY+2) && name.ref[0]<=size-8 && pause.ref[0]<=size-0x14-4*(STATE_DEPTH+1) &&
        push.at>pause.ref[1] && push.at-pause.ref[1]<0x400) /* the push the pause menu calls holds the push site */
        memcpy(&lobby,image+names.ref[0]+8*(MODE_LOBBY+1),8);
    const uint64_t base=(uint64_t)(uintptr_t)image;
    if (!lobby || lobby<base || lobby-base>size-6 || memcmp((const void *)(uintptr_t)lobby,"Lobby",6)) {
        puts("Pad: the game's code is not the one the menu click was made for; Mouse Left stays R2 in menus");
        return -1;
    }
    menu_lobby=lobby;
    menu_mode=(const uint64_t *)(image+name.ref[0]);
    menu_states=(const int32_t *)(image+pause.ref[0]+0x10);
    puts("Pad: the game's menu state is found: menu_select keys are Cross in menus");
    return 0;
}

static bool source_down(int source, const bool *keys, uint32_t mouse) {
    return source>=MOUSE_SOURCE ? (mouse & SDL_BUTTON_MASK(source-MOUSE_SOURCE))!=0 : keys && source>0 && keys[source];
}
/* A menu_select source (Mouse Left by default) presses Cross, and none of its other buttons, while a
 * menu has the input: a click selects there and fires in play. A press keeps the meaning it started
 * with: held across a menu opening or closing, the source presses nothing until released, so the
 * click that closed a menu is no jump or shot, and a shot held into a menu selects nothing. */
enum { SELECT_UP, SELECT_MENU, SELECT_PLAY, SELECT_HIDDEN };
static uint8_t select_state[MOUSE_SOURCE+8];

/* keys: SDL keyboard state (NULL without a window); mouse: SDL_MouseButtonFlags. Returns the mapped
 * sources held (0: the keyboard and mouse are idle). */
static uint32_t sample_keyboard(PadData *d, const bool *keys, uint32_t mouse) {
    uint32_t pressed=0;
    const bool menu=menu_focus();
    for (size_t i=0;i<key_map.count;++i) {
        const int source=key_map.entries[i].source;
        if (key_map.entries[i].ps!=MENU_SELECT || source<0 || source>=(int)sizeof(select_state)) continue;
        uint8_t *state=&select_state[source];
        if (!source_down(source,keys,mouse)) *state=SELECT_UP;
        else if (*state==SELECT_UP) *state=menu ? SELECT_MENU : SELECT_PLAY;
        else if ((*state==SELECT_MENU)!=menu) *state=SELECT_HIDDEN;
        if (*state==SELECT_MENU) pressed|=BTN_CROSS|MENU_SELECT;
    }
    for (size_t i=0;i<key_map.count;++i) {
        const int source=key_map.entries[i].source;
        if (key_map.entries[i].ps==MENU_SELECT) continue;
        if (source>=0 && source<(int)sizeof(select_state) && (select_state[source]==SELECT_MENU ||
            select_state[source]==SELECT_HIDDEN)) continue;
        if (source_down(source,keys,mouse)) pressed|=key_map.entries[i].ps;
    }
    d->buttons|=pressed & ~(STICK_DIRECTIONS|MENU_SELECT);
    if (d->buttons & BTN_L2) d->l2=255;
    if (d->buttons & BTN_R2) d->r2=255;
    key_stick(&d->left_x,&d->left_y,pressed & LSTICK_LEFT,pressed & LSTICK_RIGHT,pressed & LSTICK_UP,pressed & LSTICK_DOWN);
    key_stick(&d->right_x,&d->right_y,pressed & RSTICK_LEFT,pressed & RSTICK_RIGHT,pressed & RSTICK_UP,pressed & RSTICK_DOWN);
    return pressed;
}

/* The first mapped key (not mouse button) held, 0 for none. */
static int key_held(const bool *keys) {
    for (size_t i=0;i<key_map.count;++i) {
        const int source=key_map.entries[i].source;
        if (source>0 && source<MOUSE_SOURCE && keys[source]) return source;
    }
    return 0;
}

/* Prompt icons for a pad: PlayStation ones when its bottom face button is Cross, else Xbox. */
static int pad_icons(SDL_Gamepad *g) {
    return SDL_GetGamepadButtonLabel(g,SDL_GAMEPAD_BUTTON_SOUTH)==SDL_GAMEPAD_BUTTON_LABEL_CROSS ?
           BUTTON_ICONS_PS4 : BUTTON_ICONS_XBOX;
}
/* A stick past half way: a resting stick's drift never gets there. */
static bool stick_pushed(const PadData *d) {
    const uint8_t axes[4]={d->left_x,d->left_y,d->right_x,d->right_y};
    for (int i=0;i<4;++i) if (axes[i]<64 || axes[i]>192) return true;
    return false;
}

/* Debug mode's scripted mouse (RNC_PAD_FILE token mouse=DX,DY[,SECONDS]): DX, DY pixels spread
 * evenly over SECONDS (at once without), as if the window held the mouse. */
static pthread_mutex_t mouse_script_lock=PTHREAD_MUTEX_INITIALIZER;
static struct { float dx, dy, seconds, done; uint64_t start; int active; } mouse_script;
static int scripted_mouse(uint64_t now, float *dx, float *dy) {
    pthread_mutex_lock(&mouse_script_lock);
    const int active=mouse_script.active;
    if (active) {
        if (!mouse_script.start) mouse_script.start=now;
        const float t=(float)(now-mouse_script.start)*1e-6f;
        const float f=mouse_script.seconds>0 && t<mouse_script.seconds ? t/mouse_script.seconds : 1.0f;
        *dx+=mouse_script.dx*(f-mouse_script.done);
        *dy+=mouse_script.dy*(f-mouse_script.done);
        mouse_script.done=f;
        if (f>=1.0f) mouse_script.active=0;
    }
    pthread_mutex_unlock(&mouse_script_lock);
    return active;
}

/* Host thread: the gamepad, keyboard and mouse as one PadData (no timestamp). */
/* Mouse look (settings.ini mouse_look). Where the game's camera takes it (runtime_controls.c: the
 * hero camera of play and L2 strafe/aim calls the loader every frame it updates), the mouse turns the
 * camera itself: MOUSE_DEGREES a pixel (scaled by mouse_sensitivity) right and down, added to its
 * yaw and pitch at its next turn, so the same distance gives the same turn at any speed and frame
 * rate, at once, without the stick's acceleration or speed cap. Where no camera has turned for
 * MOUSE_CAMERA_US (menus, vehicles, other cameras) the mouse's speed, smoothed over ~20 ms, tilts
 * the right stick in its direction instead, starting just past the game's own dead zone (R&C sets
 * 0.30 at scePadOpen) so slow moves still turn the camera, and reaching full tilt at
 * MOUSE_FULL_SPEED pixels a second (scaled by mouse_sensitivity); it only drives the stick while
 * the gamepad and keys leave it centred. Runs on the host thread, about every millisecond. */
#define MOUSE_DEGREES 0.1f
#define MOUSE_CAMERA_US 250000u
#define MOUSE_DEAD_ZONE 0.32f
#define MOUSE_FULL_SPEED 2500.0f
#define MOUSE_SMOOTH_S 0.020f
static void mouse_look(PadData *d) {
    static float vx, vy;
    static uint64_t last, turned_at;
    static unsigned turns_seen;
    float dx, dy;
    const uint64_t now=now_us();
    const float dt=last ? (float)(now-last)*1e-6f : 0.001f;
    last=now;
    int captured=rnc_mouse_take(&dx,&dy);
    if (scripted_mouse(now,&dx,&dy)) captured=1;
    const unsigned turns=rnc_controls_mouse_turns();
    if (turns!=turns_seen) { turns_seen=turns; turned_at=now; }
    if (turned_at && now-turned_at<MOUSE_CAMERA_US) { /* a camera takes the mouse */
        const float degrees=MOUSE_DEGREES*(float)rnc_mouse_sensitivity()/100.0f;
        if (captured && (dx!=0.0f || dy!=0.0f)) rnc_controls_mouse_move(dx*degrees,dy*degrees);
        vx=vy=0;
        return;
    }
    rnc_controls_mouse_drop(); /* no camera took it: none turns later by it */
    if (!captured || dt<=0 || dt>0.25f) { vx=vy=0; return; }
    const float keep=expf(-dt/MOUSE_SMOOTH_S);
    vx=vx*keep+(dx/dt)*(1-keep);
    vy=vy*keep+(dy/dt)*(1-keep);
    const float speed=sqrtf(vx*vx+vy*vy);
    if (speed<5.0f) return; /* the mouse is still */
    if (abs((int)d->right_x-128)>16 || abs((int)d->right_y-128)>16) return; /* a stick or keys move it */
    const float full=MOUSE_FULL_SPEED*100.0f/(float)rnc_mouse_sensitivity();
    const float tilt=MOUSE_DEAD_ZONE+(1-MOUSE_DEAD_ZONE)*fminf(1.0f,speed/full);
    const float x=vx/speed*tilt, y=vy/speed*tilt;
    d->right_x=(uint8_t)lrintf(fminf(255.0f,fmaxf(0.0f,128.0f+x*127.5f)));
    d->right_y=(uint8_t)lrintf(fminf(255.0f,fmaxf(0.0f,128.0f+y*127.5f)));
}

/* The mouse in the weapon wheel (settings.ini mouse_weapon_wheel, on by default). While the wheel
 * has the input, the held mouse moves a pointer from its centre, kept within WHEEL_REACH pixels
 * (scaled by mouse_sensitivity) so a turn the other way answers at once. Past WHEEL_PICK of the
 * reach the left stick is held fully the pointer's way and the game lights the slot there as for a
 * stick; nearer the centre the stick rests. A stick the gamepad or keys push wins. The pointer
 * starts at the centre each time the wheel opens; releasing the wheel's button equips, as with a
 * pad. Each scroll notch presses L1 (up) or R1 (down) for WHEEL_PRESS_US, then leaves it released as
 * long, to turn the wheel's page. Returns true while the wheel has the mouse: the camera gets none. */
#define WHEEL_REACH 120.0f
#define WHEEL_PICK 0.35f
#define WHEEL_PRESS_US 60000u
enum { WHEEL_PAGES_QUEUED=3 };
static struct { float x, y; int pages; uint32_t page_button; uint64_t page_at; bool open; } wheel;
static bool wheel_mouse(PadData *d) {
    const int scroll=rnc_mouse_scroll_take();
    if (!rnc_mouse_weapon_wheel() || !weapon_wheel_open()) {
        memset(&wheel,0,sizeof(wheel)); /* a page press stops with the wheel: L1 is the jetpack */
        return false;
    }
    const uint64_t now=now_us();
    if (!wheel.open) { memset(&wheel,0,sizeof(wheel)); wheel.open=true; }
    float dx, dy;
    int captured=rnc_mouse_take(&dx,&dy);
    if (scripted_mouse(now,&dx,&dy)) captured=1;
    rnc_controls_mouse_drop();
    if (captured) {
        const float reach=WHEEL_REACH*100.0f/(float)rnc_mouse_sensitivity();
        wheel.x+=dx; wheel.y+=dy;
        float r=hypotf(wheel.x,wheel.y);
        if (r>reach) { wheel.x*=reach/r; wheel.y*=reach/r; r=reach; }
        if (r>=WHEEL_PICK*reach && abs((int)d->left_x-128)<=16 && abs((int)d->left_y-128)<=16) {
            d->left_x=(uint8_t)lrintf(fminf(255.0f,fmaxf(0.0f,128.0f+wheel.x/r*127.5f)));
            d->left_y=(uint8_t)lrintf(fminf(255.0f,fmaxf(0.0f,128.0f+wheel.y/r*127.5f)));
        }
    }
    wheel.pages-=scroll; /* + R1 (down), - L1 (up) */
    if (wheel.pages>WHEEL_PAGES_QUEUED) wheel.pages=WHEEL_PAGES_QUEUED;
    if (wheel.pages<-WHEEL_PAGES_QUEUED) wheel.pages=-WHEEL_PAGES_QUEUED;
    if (wheel.page_button && now-wheel.page_at>=2*WHEEL_PRESS_US) wheel.page_button=0;
    if (!wheel.page_button && wheel.pages) {
        wheel.page_button=wheel.pages>0 ? BTN_R1 : BTN_L1;
        wheel.pages+=wheel.pages>0 ? -1 : 1;
        wheel.page_at=now;
    }
    if (wheel.page_button && now-wheel.page_at<WHEEL_PRESS_US) d->buttons|=wheel.page_button;
    return true;
}

static void host_read(PadData *d, SDL_Gamepad *g, uint8_t connected_count) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    d->connected=1; d->connected_count=connected_count ? connected_count : 1;
    if (rnc_gpu_overlay_captures_input()) return; /* a dialog is open: neutral input */
    const bool *k=SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    load_button_maps();
    if (g) {
        for (size_t i=0;i<pad_map.count;++i)
            if (SDL_GetGamepadButton(g,(SDL_GamepadButton)pad_map.entries[i].source)) d->buttons|=pad_map.entries[i].ps;
        const uint32_t mapped=d->buttons;
        d->left_x=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTX)); d->left_y=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY));
        d->right_x=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTX)); d->right_y=axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTY));
        d->l2=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER)); d->r2=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        if (d->l2>30) d->buttons|=BTN_L2;
        if (d->r2>30) d->buttons|=BTN_R2;
        if (mapped & BTN_L2) d->l2=255;
        if (mapped & BTN_R2) d->r2=255;
        if (SDL_GetNumGamepadTouchpads(g)>0) {
            const int fingers=SDL_GetNumGamepadTouchpadFingers(g,0);
            for (int finger=0;finger<fingers && d->touch_count<2;++finger) {
                bool down=false;
                float x=0, y=0;
                if (SDL_GetGamepadTouchpadFinger(g,0,finger,&down,&x,&y,NULL) && down) {
                    d->touches[d->touch_count++]=(PadTouch){.x=touch_axis(x,1919),
                        .y=touch_axis(y,942),.id=(uint8_t)finger};
                }
            }
        }
        /* The prompts follow the device the player last pressed (runtime_prompts.c); moving the
         * mouse alone does not count, a window under the cursor would switch them. */
        if (d->buttons || d->touch_count || stick_pushed(d)) rnc_prompts_input(pad_icons(g));
    }
    /* The keyboard and mouse work with or without a gamepad: their buttons add to the pad's, and a
     * stick follows the keys only while one of them is held. Only a mapped key switches the prompts
     * to the keyboard's: a mouse button alone does not, as the click that focuses the window or a
     * screenshot tool's would switch them away from a pad (like moving the mouse). */
    if (k) {
        sample_keyboard(d,k,SDL_GetMouseState(NULL,NULL));
        const int key=key_held(k);
        if (key) {
            if (rnc_prompts_set()!=BUTTON_ICONS_KEYBOARD) printf("Button prompts: key %s pressed\n",SDL_GetScancodeName((SDL_Scancode)key));
            rnc_prompts_input(BUTTON_ICONS_KEYBOARD);
        }
    }
    if (!wheel_mouse(d)) mouse_look(d);
}

/* Host thread: samples every millisecond (SDL_DelayNS waits on a high resolution timer) and
 * passes the game's vibration on: when it changes, and every 500 ms while the motors run, as each
 * rumble is sent for 1000 ms. */
static void *host_thread(void *arg) {
    (void)arg;
    SDL_Gamepad *g=NULL;
    uint64_t next_scan=0, rumble_sent=0;
    uint32_t rumble_serial=0;
    uint8_t connected_count=0;
    for (;;) {
        const uint64_t start=now_us();
        if (!sdl_ready) sdl_ready = SDL_WasInit(SDL_INIT_GAMEPAD) ? 1 : SDL_InitSubSystem(SDL_INIT_GAMEPAD) ? 1 : -1;
        if (sdl_ready>0) g=host_gamepad(g,start,&next_scan,&connected_count);
        PadData d;
        host_read(&d,g,connected_count);
        pthread_mutex_lock(&host_lock);
        host_sample=d;
        const uint8_t large=rumble.large, small=rumble.small;
        const uint32_t serial=rumble.serial;
        pthread_mutex_unlock(&host_lock);
        if (g && (serial!=rumble_serial || ((large || small) && start-rumble_sent>=500000))) {
            /* settings.ini vibration scales the game's motors (0: off). */
            const unsigned percent=(unsigned)rnc_gpu_vibration_percent();
            SDL_RumbleGamepad(g,(uint16_t)(large*257u*percent/100u),(uint16_t)(small*257u*percent/100u),1000);
            rumble_serial=serial; rumble_sent=start;
        }
        note_call(SLOW_HOST,start);
        SDL_DelayNS(1000000);
    }
    return NULL;
}

/* RNC_PAD_FILE=<file>: scripted input for automated runs. The file holds whitespace-separated
 * tokens, re-read when it changes: button names (cross circle square triangle l1 r1 l2 r2 l3 r3
 * options touchpad up down left right) are held while listed; lx= ly= rx= ry= (0..255) override
 * the sticks; device=ps4, device=xbox or device=keyboard reports that device as the one in use (the
 * prompt icons follow it); reconnect closes the gamepad once per edit and the host thread opens
 * it again, as after a real reconnect; screenshots=N asks for a burst of N screenshots once per edit
 * (debug mode only, as Shift+F12); set:key=value sets a live setting for this run as the Display
 * page would (debug mode only: rnc_settings_set_live, then rnc_graphics_apply and rnc_controls_apply);
 * mouse=DX,DY[,SECONDS] moves the mouse DX, DY pixels (spread over SECONDS) once per edit, as if the
 * window held it (debug mode only, scripted_mouse). An empty file releases everything. */
static struct { uint32_t buttons; int stick[4], device; } injected={0,{-1,-1,-1,-1},-1};
static int replay_armed;      /* 1 while a RNC_PAD_REPLAY recording plays, 2 once it ended */
static uint64_t replay_start; /* 0: (re)start at the next sample */
static void read_inject(void) {
    static const char *path; static int checked; static uint64_t last_check; static struct timespec mtime;
    if (!checked) { path=getenv("RNC_PAD_FILE"); checked=1; }
    if (!path || !*path) return;
    uint64_t now=now_us();
    if (now-last_check<20000) return;
    last_check=now;
    struct stat st;
    if (stat(path,&st)!=0) return;
#ifdef _WIN32
    /* Whole-second mtimes: the size tells two edits within a second apart. */
    if (st.st_mtime==mtime.tv_sec && st.st_size==mtime.tv_nsec) return;
    mtime=(struct timespec){st.st_mtime,(long)st.st_size};
#else
    if (st.st_mtim.tv_sec==mtime.tv_sec && st.st_mtim.tv_nsec==mtime.tv_nsec) return;
    mtime=st.st_mtim;
#endif
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    static const char *devices[BUTTON_ICONS_SETS]={"device=ps4","device=xbox","device=keyboard"};
    injected.buttons=0;
    injected.device=-1;
    for (int i=0;i<4;++i) injected.stick[i]=-1;
    char token[64];
    int reconnect=0;
    while (fscanf(f,"%63s",token)==1) {
        if (!strcmp(token,"replay") && replay_armed!=1) { replay_armed=1; replay_start=0; } /* RNC_PAD_REPLAY */
        if (!strcmp(token,"reconnect")) reconnect=1;
        if (!strncmp(token,"screenshots=",12)) rnc_screenshot_request(atoi(token+12));
        if (!strcmp(token,"report")) rnc_report_request(); /* as F8 */
        float mx, my, ms=0;
        if (!strncmp(token,"mouse=",6) && sscanf(token+6,"%f,%f,%f",&mx,&my,&ms)>=2 && rnc_debug_mode()) {
            pthread_mutex_lock(&mouse_script_lock);
            mouse_script.dx=mx; mouse_script.dy=my; mouse_script.seconds=ms;
            mouse_script.done=0; mouse_script.start=0; mouse_script.active=1;
            pthread_mutex_unlock(&mouse_script_lock);
        }
        char *eq=!strncmp(token,"set:",4) ? strchr(token+4,'=') : NULL;
        if (eq) { *eq=0; if (rnc_settings_set_live(token+4,eq+1)) { rnc_graphics_apply(); rnc_controls_apply(); } }
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i)
            if (!strcmp(token,ps_names[i].name)) injected.buttons|=ps_names[i].ps & ~MENU_SELECT;
        for (int i=0;i<4;++i) if (!strncmp(token,sticks[i],3)) { int v=atoi(token+3); injected.stick[i]=v<0 ? 0 : v>255 ? 255 : v; }
        for (int i=0;i<BUTTON_ICONS_SETS;++i) if (!strcmp(token,devices[i])) injected.device=i;
    }
    fclose(f);
    if (reconnect) __atomic_store_n(&reconnect_wanted,1,__ATOMIC_RELEASE); /* host_gamepad closes it */
    printf("Runtime: pad file: buttons 0x%x sticks %d %d %d %d device %d\n",injected.buttons,
           injected.stick[0],injected.stick[1],injected.stick[2],injected.stick[3],injected.device);
}
/* RNC_PAD_RECORD=<file>: F9 starts and stops recording the pad state (gamepad or keyboard) with
 * the time since F9; RNC_PAD_REPLAY=<file> plays such a recording back, started by the token
 * "replay" in RNC_PAD_FILE (scripted tests repeat a route the player ran once). With
 * RNC_PAD_SYNC=gameplay both start by themselves when play first has the input (gameplay_started),
 * so a replay begins at the moment of the game its recording did. Lines: ms buttons lx ly rx ry
 * l2 r2, written when the state changes. */
typedef struct { uint32_t ms, buttons; uint8_t axes[4], l2, r2; } PadSample;
static FILE *record_file;
static uint64_t record_start;
static PadSample record_last;
static void record_sample(const PadData *d) {
    static const char *path; static int checked, f9_was_down;
    if (!checked) { path=getenv("RNC_PAD_RECORD"); checked=1; }
    if (!path || !*path || !sdl_ready) return;
    const bool *k=SDL_GetKeyboardState(NULL);
    const int f9=k && k[SDL_SCANCODE_F9];
    const bool sync=pad_sync_gameplay() && !record_file && gameplay_started();
    if (sync || (f9 && !f9_was_down)) {
        if (record_file) {
            fclose(record_file); record_file=NULL;
            printf("Runtime: pad recording stopped (%s)\n",path);
        } else if ((record_file=fopen(path,"w"))) {
            record_start=now_us();
            memset(&record_last,0xff,sizeof(record_last));
            printf("Runtime: pad recording started (%s, F9 stops)\n",path);
        }
    }
    f9_was_down=f9;
    if (!record_file) return;
    PadSample s={(uint32_t)((now_us()-record_start)/1000),d->buttons,
                 {d->left_x,d->left_y,d->right_x,d->right_y},d->l2,d->r2};
    if (s.buttons==record_last.buttons && !memcmp(s.axes,record_last.axes,4) &&
        s.l2==record_last.l2 && s.r2==record_last.r2) return;
    record_last=s;
    fprintf(record_file,"%u %u %u %u %u %u %u %u\n",s.ms,s.buttons,s.axes[0],s.axes[1],s.axes[2],
            s.axes[3],s.l2,s.r2);
    fflush(record_file);
}
static PadSample *replay; static size_t replay_count, replay_next;
static void replay_sample(PadData *d) {
    if (!replay_armed && getenv("RNC_PAD_REPLAY") && pad_sync_gameplay() && gameplay_started()) {
        replay_armed=1; replay_start=0;
    }
    if (!replay_armed) return;
    if (!replay_start) {
        static int loaded;
        if (!loaded) {
            loaded=1;
            const char *path=getenv("RNC_PAD_REPLAY");
            FILE *f=path ? fopen(path,"r") : NULL;
            PadSample s; unsigned v[8]; size_t cap=0;
            while (f && fscanf(f,"%u %u %u %u %u %u %u %u",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7])==8) {
                s=(PadSample){v[0],v[1],{(uint8_t)v[2],(uint8_t)v[3],(uint8_t)v[4],(uint8_t)v[5]},(uint8_t)v[6],(uint8_t)v[7]};
                if (replay_count==cap && !(replay=realloc(replay,(cap=cap ? cap*2 : 1024)*sizeof(*replay)))) break;
                replay[replay_count++]=s;
            }
            if (f) fclose(f);
            printf("Runtime: pad replay of %zu samples from %s\n",replay_count,path ? path : "(unset)");
        }
        replay_start=now_us();
        replay_next=0;
    }
    const uint32_t ms=(uint32_t)((now_us()-replay_start)/1000);
    while (replay_next<replay_count && replay[replay_next].ms<=ms) ++replay_next;
    if (!replay_next) return;
    if (replay_next==replay_count && ms>replay[replay_count-1].ms+500) {
        if (replay_armed==1) { puts("Runtime: pad replay finished"); replay_armed=2; }
        return;
    }
    const PadSample *s=&replay[replay_next-1];
    d->buttons=s->buttons;
    d->left_x=s->axes[0]; d->left_y=s->axes[1]; d->right_x=s->axes[2]; d->right_y=s->axes[3];
    d->l2=s->l2; d->r2=s->r2;
}

/* After a dialog closes, buttons still held (the Cross that accepted a name) stay hidden until
 * released: the game would take them as a new press. L2/R2 go with their analog bytes, which are
 * all R&C reads of them, or a held trigger would pass. */
static int hold_after_capture;
static void sample(PadData *d) {
    pthread_mutex_lock(&host_lock);
    *d=host_sample;
    pthread_mutex_unlock(&host_lock);
    if (!d->connected) { /* before the host thread's first sample */
        d->left_x=d->left_y=d->right_x=d->right_y=128;
        d->orientation[3]=1.0f;
        d->connected=d->connected_count=1;
    }
    d->timestamp=now_us();
    if (rnc_gpu_overlay_captures_input()) { hold_after_capture=1; click.active=false; return; }
    record_sample(d); /* the click sources as they are: a replay plays them again */
    read_inject();
    if (injected.device>=0) rnc_prompts_input(injected.device);
    replay_sample(d);
    d->buttons|=injected.buttons;
    if (injected.buttons & BTN_L2) d->l2=255;
    if (injected.buttons & BTN_R2) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
    play_click(d);
    if (hold_after_capture) {
        if (d->buttons) { d->buttons=0; d->l2=d->r2=0; }
        else hold_after_capture=0;
    }
}

static void start_host_thread(void) {
    pthread_t thread;
    if (pthread_create(&thread,NULL,host_thread,NULL)==0) pthread_detach(thread);
    else puts("Runtime: pad host thread failed to start; the pad reads neutral");
}
static ABI int32_t pad_init(void) { pthread_mutex_lock(&lock); initialized=1; pthread_mutex_unlock(&lock); return 0; }
static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user!=1) return ERR_INVALID_ARG;
    if (type!=0 && type!=2) return ERR_INVALID_ARG; /* standard / special port */
    if (index) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    int already=opened; opened=1;
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    static pthread_once_t host_started=PTHREAD_ONCE_INIT;
    pthread_once(&host_started,start_host_thread);
    puts("Runtime: pad opened for user 1 (SDL gamepad or keyboard)");
    return PAD_HANDLE;
}
static ABI int32_t pad_close(int32_t handle) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    opened=0; return 0;
}
static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    if (!data) return ERR_INVALID_ARG;
    const uint64_t start=now_us();
    pthread_mutex_lock(&lock);
    sample(data); ++reads;
    note_call(SLOW_READ,start);
    pthread_mutex_unlock(&lock);
    return 0;
}
/* Buffered read: the port samples once per call, so one entry is returned. */
static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    if (!data || count<1 || count>64) return ERR_INVALID_ARG;
    pad_read_state(handle,data);
    return 1;
}
static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    info->pixel_density=44.86f; info->resolution_x=1920; info->resolution_y=943;
    info->dead_zone_left=info->dead_zone_right=2;
    info->connection_type=0; info->connected=1; info->device_class=0;
    const uint64_t start=now_us();
    pthread_mutex_lock(&host_lock);
    info->connected_count=host_sample.connected_count ? host_sample.connected_count : 1;
    pthread_mutex_unlock(&host_lock);
    note_call(SLOW_INFO,start);
    return 0;
}
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    const uint64_t start=now_us();
    pthread_mutex_lock(&host_lock); /* host_thread sends it */
    if (rumble.large!=param[0] || rumble.small!=param[1]) { rumble.large=param[0]; rumble.small=param[1]; ++rumble.serial; }
    pthread_mutex_unlock(&host_lock);
    note_call(SLOW_VIBRATION,start);
    __atomic_add_fetch(&vibrations,1,__ATOMIC_RELAXED);
    return 0;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return handle==PAD_HANDLE && opened ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }

/* scePadDeviceClassGetExtendedInformation(handle, info): a standard controller, class 0 and no
 * class data (20 bytes zeroed). scePadDeviceClassParseData has nothing to parse for it and leaves
 * the output alone, as shadPS4 does. */
static ABI int32_t pad_class_info(int32_t handle, uint8_t *info) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    if (info) memset(info,0,20);
    return 0;
}
static ABI int32_t pad_class_parse(int32_t handle, const PadData *data, void *out) {
    (void)data; (void)out; return pad_ok_handle(handle);
}
static ABI int32_t pad_light_bar(int32_t handle, const uint8_t *rgb) {
    if (handle!=PAD_HANDLE || !opened) return ERR_INVALID_HANDLE;
    (void)rgb; return 0;
}
static const RuntimeExport exports[]={
    {"scePadSetLightBar",pad_light_bar}, {"scePadResetLightBar",pad_ok_handle},
    {"scePadInit",pad_init}, {"scePadOpen",pad_open}, {"scePadClose",pad_close},
    {"scePadReadState",pad_read_state}, {"scePadRead",pad_read},
    {"scePadGetControllerInformation",pad_info}, {"scePadSetVibration",pad_vibration},
    {"scePadResetOrientation",pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState",pad_ok_handle_flag}, {"scePadSetTiltCorrectionState",pad_ok_handle_flag},
    {"scePadSetMotionSensorState",pad_ok_handle_flag},
    {"scePadDeviceClassGetExtendedInformation",pad_class_info}, {"scePadDeviceClassParseData",pad_class_parse},
};
uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_pad_report(void) {
    char name[sizeof(gamepad_name)];
    pthread_mutex_lock(&host_lock); memcpy(name,gamepad_name,sizeof(name)); pthread_mutex_unlock(&host_lock);
    printf("Runtime: pad reads=%zu, vibrations=%zu, gamepad=%s; over 2 ms: reads %zu (max %.1f ms), "
           "vibrations %zu (max %.1f ms), info %zu (max %.1f ms), host samples %zu (max %.1f ms)\n",reads,vibrations,name,
           slow_calls[SLOW_READ],slow_max_us[SLOW_READ]/1e3,slow_calls[SLOW_VIBRATION],slow_max_us[SLOW_VIBRATION]/1e3,
           slow_calls[SLOW_INFO],slow_max_us[SLOW_INFO]/1e3,slow_calls[SLOW_HOST],slow_max_us[SLOW_HOST]/1e3);
}

/* probe --gamepad: runs before any game state exists, so it uses its own SDL gamepad and leaves
 * the lock and statics above alone. */
static const char *label_name(SDL_GamepadButtonLabel label) {
    switch (label) {
    case SDL_GAMEPAD_BUTTON_LABEL_A: return "a";
    case SDL_GAMEPAD_BUTTON_LABEL_B: return "b";
    case SDL_GAMEPAD_BUTTON_LABEL_X: return "x";
    case SDL_GAMEPAD_BUTTON_LABEL_Y: return "y";
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "cross";
    case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "circle";
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "square";
    case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "triangle";
    default: return "unknown";
    }
}
int runtime_pad_describe(void) {
    SDL_Gamepad *g=NULL;
    const bool ready=SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    /* No event loop yet, so pads show up only after a pump: poll for about 300 ms. */
    for (int waited=0; ready && !g && waited<30; ++waited) {
        SDL_PumpEvents();
        int count=0;
        SDL_JoystickID *ids=SDL_GetGamepads(&count);
        if (ids && count>0) g=SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
        if (!g) SDL_Delay(10);
    }
    if (!g) puts("Gamepad: none");
    else {
        const char *type=SDL_GetGamepadStringForType(SDL_GetGamepadType(g));
        const char *name=SDL_GetGamepadName(g);
        printf("Gamepad: type=%s south=%s east=%s west=%s north=%s name=%s\n",
               type ? type : "unknown",
               label_name(SDL_GetGamepadButtonLabel(g,SDL_GAMEPAD_BUTTON_SOUTH)),
               label_name(SDL_GetGamepadButtonLabel(g,SDL_GAMEPAD_BUTTON_EAST)),
               label_name(SDL_GetGamepadButtonLabel(g,SDL_GAMEPAD_BUTTON_WEST)),
               label_name(SDL_GetGamepadButtonLabel(g,SDL_GAMEPAD_BUTTON_NORTH)),
               name ? name : "unknown");
        SDL_CloseGamepad(g);
    }
    if (ready) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return g!=NULL;
}
