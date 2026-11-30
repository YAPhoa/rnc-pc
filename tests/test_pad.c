/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pad mapping: the default keyboard layout, key_map/pad_map parsing and the mouse sources. */
#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* host_read's SDL state calls go to the fakes below: the test holds keys and mouse buttons. */
#define SDL_WasInit rnc_test_was_init
#define SDL_GetKeyboardState rnc_test_keyboard_state
#define SDL_GetMouseState rnc_test_mouse_state
#include "../src/runtime_pad.c"
#include "../src/runtime_sites.c"
#include "site_image.h"

static bool keys[SDL_SCANCODE_COUNT];
static SDL_MouseButtonFlags fake_mouse;
SDL_InitFlags rnc_test_was_init(SDL_InitFlags flags) { return flags & SDL_INIT_VIDEO; }
const bool *rnc_test_keyboard_state(int *count) { if (count) *count=SDL_SCANCODE_COUNT; return keys; }
SDL_MouseButtonFlags rnc_test_mouse_state(float *x, float *y) {
    if (x) *x=0;
    if (y) *y=0;
    return fake_mouse;
}
static int overlay_open;
int rnc_gpu_overlay_captures_input(void) { return overlay_open; }
int rnc_gpu_vibration_percent(void) { return 100; }
void rnc_screenshot_request(int frames) { (void)frames; }
void rnc_report_request(void) {}
int rnc_settings_set_live(const char *key, const char *value) { (void)key; (void)value; return 0; }
void rnc_graphics_apply(void) {}
void rnc_controls_apply(void) {}
static float fake_dx, fake_dy;
static int fake_captured;
int rnc_mouse_take(float *dx, float *dy) { *dx=fake_dx; *dy=fake_dy; return fake_captured; }
static int fake_sensitivity=100;
int rnc_mouse_sensitivity(void) { return fake_sensitivity; }
static int fake_scroll, fake_weapon_wheel=1;
int rnc_mouse_scroll_take(void) { const int n=fake_scroll; fake_scroll=0; return n; }
int rnc_mouse_weapon_wheel(void) { return fake_weapon_wheel; }
int rnc_debug_mode(void) { return 1; }
/* The cameras' side (runtime_controls.c): turns counted, motion given, drops. */
static unsigned fake_turns;
static float moved_right, moved_down;
static int drops;
unsigned rnc_controls_mouse_turns(void) { return fake_turns; }
void rnc_controls_mouse_move(float right, float down) { moved_right+=right; moved_down+=down; }
void rnc_controls_mouse_drop(void) { ++drops; }
const char *rnc_pad_map(int keyboard) { (void)keyboard; return ""; }
static int prompts_reported=-1; /* the last set rnc_prompts_input was told */
void rnc_prompts_input(int set) { prompts_reported=set; }
int rnc_prompts_set(void) { return prompts_reported<0 ? BUTTON_ICONS_PS4 : prompts_reported; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

/* The keyboard's contribution to a neutral pad with the keys in `held` down. */
static PadData press(const SDL_Scancode *held, size_t count, uint32_t mouse) {
    memset(keys,0,sizeof(keys));
    for (size_t i=0;i<count;++i) keys[held[i]]=true;
    PadData d;
    memset(&d,0,sizeof(d));
    d.left_x=d.left_y=d.right_x=d.right_y=128;
    sample_keyboard(&d,keys,mouse);
    return d;
}
static PadData press1(SDL_Scancode key) { return press(&key,1,0); }

static size_t sources_of(const ButtonMap *map, uint32_t ps) {
    size_t n=0;
    for (size_t i=0;i<map->count;++i) n+=map->entries[i].ps==ps;
    return n;
}

static void test_default_keyboard(void) {
    /* Ratchet & Clank's layout (runtime_pad.c header). */
    assert(press1(SDL_SCANCODE_SPACE).buttons==BTN_CROSS);
    assert(press1(SDL_SCANCODE_RETURN).buttons==BTN_CROSS);
    assert(press1(SDL_SCANCODE_Q).buttons==BTN_CIRCLE && press1(SDL_SCANCODE_BACKSPACE).buttons==BTN_CIRCLE);
    assert(press1(SDL_SCANCODE_F).buttons==BTN_SQUARE);
    assert(press1(SDL_SCANCODE_E).buttons==BTN_TRIANGLE);
    assert(press1(SDL_SCANCODE_LSHIFT).buttons==BTN_L1 && press1(SDL_SCANCODE_C).buttons==BTN_R1);
    assert(press1(SDL_SCANCODE_UP).buttons==BTN_UP && press1(SDL_SCANCODE_RIGHT).buttons==BTN_RIGHT);
    assert(press1(SDL_SCANCODE_1).buttons==BTN_UP && press1(SDL_SCANCODE_4).buttons==BTN_LEFT);
    assert(press1(SDL_SCANCODE_ESCAPE).buttons==BTN_OPTIONS);
    assert(press1(SDL_SCANCODE_TAB).buttons==CLICK); /* play_click turns it into a touch */
    /* Fire and aim on the mouse: analog triggers at full pull. */
    PadData d=press(NULL,0,SDL_BUTTON_LMASK);
    assert(d.buttons==BTN_R2 && d.r2==255);
    d=press(NULL,0,SDL_BUTTON_RMASK);
    assert(d.buttons==BTN_L2 && d.l2==255);
    /* Sticks: no button bits, full tilt, both sticks at once. */
    /* The camera has no default keys (the mouse turns it): key_map's rstick_* add them. */
    assert(press1(SDL_SCANCODE_J).right_x==128 && press1(SDL_SCANCODE_I).right_y==128);
    const ButtonMap defaults=key_map;
    assert(apply_button_map(&key_map,"rstick_left=J",true)==1);
    const SDL_Scancode slide[]={SDL_SCANCODE_W,SDL_SCANCODE_D,SDL_SCANCODE_J};
    d=press(slide,3,0);
    assert(d.buttons==0);
    assert(d.left_y==38 && d.left_x==218 && d.right_x==0 && d.right_y==128); /* W+D: 45 degrees */
    key_map=defaults;
    /* Two neighbouring keys tilt the stick at 45 degrees on its round gate (about 1.0, not the
     * square's corner at 1.41); opposite keys cancel; one key is full tilt. */
    const SDL_Scancode up_left[]={SDL_SCANCODE_W,SDL_SCANCODE_A}, left_right[]={SDL_SCANCODE_A,SDL_SCANCODE_D},
                       three[]={SDL_SCANCODE_A,SDL_SCANCODE_D,SDL_SCANCODE_S};
    d=press(up_left,2,0);
    assert(d.left_x==38 && d.left_y==38);
    const float r=hypotf((d.left_x-128)/127.0f,(d.left_y-128)/127.0f);
    assert(r>0.99f && r<1.01f);
    d=press(left_right,2,0);
    assert(d.left_x==128 && d.left_y==128);
    d=press(three,3,0);
    assert(d.left_x==128 && d.left_y==255);
    assert(press1(SDL_SCANCODE_A).left_x==0 && press1(SDL_SCANCODE_A).left_y==128);
    const SDL_Scancode taps[]={SDL_SCANCODE_F,SDL_SCANCODE_E};
    assert(press(taps,2,0).buttons==(BTN_SQUARE|BTN_TRIANGLE));
}

static void test_key_map(void) {
    const ButtonMap saved=key_map;
    /* The first mention replaces the defaults, the next ones add; mouse buttons are sources. */
    assert(apply_button_map(&key_map,"cross=J, cross=Mouse Left ,square=Left Shift",true)==3);
    assert(sources_of(&key_map,BTN_CROSS)==2 && sources_of(&key_map,BTN_SQUARE)==1);
    assert(press1(SDL_SCANCODE_SPACE).buttons==0);
    assert(press1(SDL_SCANCODE_J).buttons==BTN_CROSS && press1(SDL_SCANCODE_J).right_x==128);
    assert(press(NULL,0,SDL_BUTTON_LMASK).buttons==(BTN_CROSS|BTN_R2)); /* added to its default */
    assert(press(NULL,0,SDL_BUTTON_RMASK).buttons==BTN_L2); /* the default's aim, untouched */
    assert(press1(SDL_SCANCODE_LSHIFT).buttons==(BTN_SQUARE|BTN_L1) && press1(SDL_SCANCODE_F).buttons==0);
    /* None empties a button; bad entries leave the defaults alone; stick directions map. */
    assert(apply_button_map(&key_map,"options=None,bogus=Q,circle=NotAKey,touchpad,rstick_up=Up",true)==2);
    assert(sources_of(&key_map,BTN_OPTIONS)==0 && sources_of(&key_map,BTN_CIRCLE)==2); /* Q, Backspace */
    assert(press1(SDL_SCANCODE_UP).right_y==0);
    assert(apply_button_map(&key_map,"l1=Comma,r1=Equals",true)==2);
    assert(press1(SDL_SCANCODE_COMMA).buttons==BTN_L1 && press1(SDL_SCANCODE_EQUALS).buttons==BTN_R1);
    key_map=saved;
}

static void test_pad_map(void) {
    const ButtonMap saved=pad_map;
    assert(apply_button_map(&pad_map,"cross=b,circle=a,lstick_up=dpup",false)==2);
    assert(sources_of(&pad_map,BTN_CROSS)==1 && sources_of(&pad_map,BTN_CIRCLE)==1);
    for (size_t i=0;i<pad_map.count;++i) {
        if (pad_map.entries[i].ps==BTN_CROSS) assert(pad_map.entries[i].source==SDL_GAMEPAD_BUTTON_EAST);
        if (pad_map.entries[i].ps==BTN_CIRCLE) assert(pad_map.entries[i].source==SDL_GAMEPAD_BUTTON_SOUTH);
    }
    assert(sources_of(&pad_map,CLICK)==1); /* Back/View: misc1 is a DualSense's mute button */
    pad_map=saved;
}

/* Mouse look: motion tilts the right stick past the game's 0.30 dead zone, in its direction, up
 * to full tilt; a stick something else moves is left alone; no capture, no change. */
static PadData look(float dx, float dy, uint8_t rx, int samples) {
    PadData d={0};
    for (int i=0;i<samples;++i) {
        d.left_x=d.left_y=d.right_y=128; d.right_x=rx;
        fake_dx=dx; fake_dy=dy;
        SDL_DelayNS(1000000);
        mouse_look(&d);
    }
    return d;
}
static void test_mouse_look(void) {
    fake_captured=1;
    PadData d=look(1.0f,0,128,40); /* ~1 px per ms: slow, but past the dead zone */
    assert(d.right_x>=128+(int)(0.30f*127) && d.right_x<200 && d.right_y==128);
    d=look(0,-200.0f,128,40); /* fast up: full tilt */
    assert(d.right_y<=2 && d.right_x==128);
    d=look(5.0f,0,255,40); /* the gamepad holds the stick right */
    assert(d.right_x==255);
    fake_captured=0;
    d=look(5.0f,0,128,10);
    assert(d.right_x==128 && d.right_y==128);
    fake_dx=fake_dy=0;
}

/* Mouse look where a camera turns (its turns keep counting): every pixel goes to the camera,
 * MOUSE_DEGREES each at mouse_sensitivity 100, whatever the speed; the stick stays the pad's. When
 * the turns stop (a menu) the stick takes the mouse again and the camera's motion is dropped. The
 * debug pad file's mouse=DX,DY,SECONDS spreads its pixels over the time. */
static PadData camera_look(float dx, float dy, int samples, int turning) {
    PadData d={0};
    for (int i=0;i<samples;++i) {
        d.left_x=d.left_y=d.right_x=d.right_y=128;
        fake_dx=dx; fake_dy=dy;
        if (turning) ++fake_turns;
        SDL_DelayNS(1000000);
        mouse_look(&d);
    }
    fake_dx=fake_dy=0;
    return d;
}
static void test_mouse_camera(void) {
    fake_captured=1;
    moved_right=moved_down=0;
    PadData d=camera_look(2.0f,-1.0f,20,1); /* slow: 40 px right, 20 up */
    assert(d.right_x==128 && d.right_y==128);
    assert(fabsf(moved_right-40*MOUSE_DEGREES)<1e-4f && fabsf(moved_down+20*MOUSE_DEGREES)<1e-4f);
    moved_right=moved_down=0;
    camera_look(400.0f,0,1,1); /* the same distance at once: the same turn */
    assert(fabsf(moved_right-40.0f)<1e-3f && moved_down==0);
    moved_right=0;
    fake_sensitivity=250; /* mouse_sensitivity scales the angle */
    camera_look(4.0f,0,1,1);
    assert(fabsf(moved_right-1.0f)<1e-5f);
    fake_sensitivity=100;
    moved_right=0;
    /* The camera stops turning (menus): within MOUSE_CAMERA_US the mouse still goes to it, then
     * the stick takes it and the camera's motion is dropped. */
    const int drops_turning=drops;
    camera_look(1.0f,0,5,0);
    assert(moved_right>0 && drops==drops_turning);
    SDL_DelayNS(MOUSE_CAMERA_US*1000ull);
    moved_right=0;
    d=camera_look(0,-200.0f,40,0);
    assert(drops>drops_turning && moved_right==0 && moved_down==0 && d.right_y<=2);
    /* Not captured: nothing moves either way. */
    fake_captured=0;
    d=camera_look(5.0f,5.0f,5,1);
    assert(d.right_x==128 && d.right_y==128 && moved_right==0 && moved_down==0);
    /* Scripted: 300 px right and 100 down over 50 ms, given in parts, all of it in the end. */
    mouse_script.dx=300; mouse_script.dy=100; mouse_script.seconds=0.05f;
    mouse_script.done=0; mouse_script.start=0; mouse_script.active=1;
    d=camera_look(0,0,10,1);
    assert(moved_right>0 && moved_right<30.0f && d.right_x==128);
    while (mouse_script.active) camera_look(0,0,1,1);
    assert(fabsf(moved_right-30.0f)<1e-3f && fabsf(moved_down-10.0f)<1e-3f);
    moved_right=moved_down=0;
}

/* The weapon wheel (kQuickSelect on top of the state stack): the mouse points from the wheel's
 * centre and holds the left stick fully its way once past WHEEL_PICK of the reach, never pushing a
 * stick the pad or keys hold; the camera gets none of it. The pointer starts at the centre at each
 * opening. Scroll notches press R1 (down) and L1 (up) one at a time, and stop with the wheel. Off
 * (mouse_weapon_wheel=0) or in play, the mouse is mouse look's. */
static int32_t wheel_states[2+STATE_DEPTH];
static PadData wheel_read(float dx, float dy, int scroll, uint8_t left_x, bool *had) {
    PadData d={0};
    d.left_x=left_x; d.left_y=d.right_x=d.right_y=128;
    fake_dx=dx; fake_dy=dy; fake_scroll=scroll;
    *had=wheel_mouse(&d);
    fake_dx=fake_dy=0;
    return d;
}
static void test_weapon_wheel(void) {
    const int32_t *states=menu_states;
    const uint64_t *mode=menu_mode;
    const uint64_t lobby=menu_lobby, playing=1;
    menu_states=wheel_states; menu_mode=&playing; menu_lobby=2;
    wheel_states[0]=1; wheel_states[2]=1; /* kGameplay */
    fake_captured=1;
    bool had;
    PadData d=wheel_read(100,0,-1,128,&had);
    assert(!had && d.left_x==128 && !(d.buttons & BTN_R1));
    wheel_states[2]=STATE_QUICK_SELECT;
    moved_right=0;
    const int drops_before=drops;
    d=wheel_read(30,0,0,128,&had); /* inside the centre: no pick */
    assert(had && d.left_x==128 && d.left_y==128 && drops>drops_before && moved_right==0);
    d=wheel_read(20,0,0,128,&had); /* 50 px right */
    assert(had && d.left_x==255 && d.left_y==128);
    d=wheel_read(0,-1000,0,128,&had); /* far up: the reach keeps it on the edge, pointing up */
    assert(d.left_y<=1 && d.left_x>=128 && d.left_x<=136);
    d=wheel_read(400,0,0,128,&had); /* back right answers at once */
    assert(d.left_x>=245 && d.left_y>80);
    d=wheel_read(0,0,0,0,&had); /* the keys hold the stick left */
    assert(d.left_x==0);
    wheel_states[2]=1;
    wheel_read(0,0,0,128,&had);
    wheel_states[2]=STATE_QUICK_SELECT;
    d=wheel_read(30,0,0,128,&had); /* reopened: from the centre again */
    assert(d.left_x==128);
    wheel_states[2]=1;
    wheel_read(0,0,0,128,&had);
    wheel_states[2]=STATE_QUICK_SELECT;
    fake_sensitivity=200; /* half the reach */
    d=wheel_read(-20,0,0,128,&had);
    assert(d.left_x==128);
    d=wheel_read(-50,0,0,128,&had);
    assert(d.left_x==0);
    fake_sensitivity=100;
    /* Two notches down: R1, released, R1 again, released; then one up: L1. Notches the other way
     * while some wait cancel them. */
    d=wheel_read(0,0,-2,128,&had);
    assert(d.buttons==BTN_R1);
    SDL_DelayNS(WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,0,128,&had);
    assert(d.buttons==0);
    SDL_DelayNS(WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,0,128,&had);
    assert(d.buttons==BTN_R1);
    SDL_DelayNS(2*WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,1,128,&had);
    assert(d.buttons==BTN_L1);
    SDL_DelayNS(2*WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,-1,128,&had);
    assert(d.buttons==BTN_R1);
    d=wheel_read(0,0,-1,128,&had);
    d=wheel_read(0,0,1,128,&had); /* the waiting one cancelled */
    SDL_DelayNS(2*WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,0,128,&had);
    assert(d.buttons==0);
    /* The wheel closing mid-press drops the press and the notches waiting. */
    d=wheel_read(0,0,-3,128,&had);
    assert(d.buttons==BTN_R1);
    wheel_states[2]=1;
    d=wheel_read(0,0,0,128,&had);
    assert(!had && d.buttons==0);
    wheel_states[2]=STATE_QUICK_SELECT;
    SDL_DelayNS(2*WHEEL_PRESS_US*1000ull);
    d=wheel_read(0,0,0,128,&had);
    assert(d.buttons==0);
    /* Off: the mouse stays mouse look's. */
    fake_weapon_wheel=0;
    d=wheel_read(200,0,-1,128,&had);
    assert(!had && d.left_x==128 && d.buttons==0);
    fake_weapon_wheel=1;
    fake_captured=0;
    menu_states=states; menu_mode=mode; menu_lobby=lobby;
}

/* What scePadReadState hands the game for the keys in `held` and the mouse buttons in `mouse`:
 * host_read (the host thread's sample, no gamepad) and then sample. */
static PadData game_read(const SDL_Scancode *held, size_t count, SDL_MouseButtonFlags mouse) {
    memset(keys,0,sizeof(keys));
    for (size_t i=0;i<count;++i) keys[held[i]]=true;
    fake_mouse=mouse;
    fake_captured=0;
    PadData d;
    host_read(&host_sample,NULL,1);
    sample(&d);
    return d;
}

/* R&C drops the L2/R2 bits and reads only the analog bytes (> 0.30 of 255), so
 * every L2/R2 source must set them: the mouse by default, keys through key_map, both at once. */
static void test_triggers(void) {
    PadData d=game_read(NULL,0,SDL_BUTTON_LMASK);
    assert(d.buttons==BTN_R2 && d.r2==255 && d.l2==0);
    d=game_read(NULL,0,SDL_BUTTON_RMASK);
    assert(d.buttons==BTN_L2 && d.l2==255 && d.r2==0);
    d=game_read(NULL,0,SDL_BUTTON_LMASK|SDL_BUTTON_RMASK);
    assert(d.buttons==(BTN_L2|BTN_R2) && d.l2==255 && d.r2==255);
    const SDL_Scancode move_fire[]={SDL_SCANCODE_W,SDL_SCANCODE_F};
    d=game_read(move_fire,2,SDL_BUTTON_LMASK); /* fire while running and swinging the wrench */
    assert(d.buttons==(BTN_R2|BTN_SQUARE) && d.r2==255 && d.left_y==0);
    d=game_read(NULL,0,0);
    assert(d.buttons==0 && d.l2==0 && d.r2==0);
    const ButtonMap saved=key_map;
    assert(apply_button_map(&key_map,"l2=G,r2=H",true)==2);
    const SDL_Scancode g=SDL_SCANCODE_G, h=SDL_SCANCODE_H;
    d=game_read(&g,1,0);
    assert(d.buttons==BTN_L2 && d.l2==255 && d.r2==0);
    d=game_read(&h,1,0);
    assert(d.buttons==BTN_R2 && d.r2==255 && d.l2==0);
    assert(game_read(NULL,0,SDL_BUTTON_LMASK).r2==0); /* the mouse lost r2 to H */
    key_map=saved;
    /* A trigger held when a dialog closes stays hidden with its analog byte until released. */
    overlay_open=1;
    d=game_read(NULL,0,SDL_BUTTON_RMASK);
    assert(d.buttons==0 && d.l2==0);
    overlay_open=0;
    d=game_read(NULL,0,SDL_BUTTON_RMASK);
    assert(d.buttons==0 && d.l2==0);
    d=game_read(NULL,0,0);
    d=game_read(NULL,0,SDL_BUTTON_RMASK);
    assert(d.buttons==BTN_L2 && d.l2==255);
    game_read(NULL,0,0);
    host_sample=(PadData){0};
}

/* Mouse Left is Cross while the game's front end or a menu state has the input, R2 in play; a click
 * held across the switch presses nothing until released. The image is zero but for the code and
 * data rnc_pad_menu_install checks. */
static uint64_t *game_mode;
static int32_t *game_states;
static void game_state(int lobby, int32_t top) {
    *game_mode=lobby ? menu_lobby : 0;
    game_states[0]=top ? 1 : 0; /* kNone, then the top state */
    game_states[1]=0;
    game_states[2]=top;
}
/* Where each build keeps the data the sites name: the mode name table, the "Lobby" string, the
 * mode name pointer, the state stack, the push. */
static const struct { uint64_t names, lobby, name, stack, push; } menu_data[RNC_BUILDS]={
    {0x39dc710,0x2dba70d,0x3b654d8,0x3e87248,0x28530},
    {0x35342d0,0x28995d8,0x3758488,0x3b8dd48,0x268d0},
};
static void test_menu_select(int build_index) {
    const uint64_t *data=&menu_data[build_index].names;
    const uint64_t names=data[0], lobby_name=data[1], mode_name=data[2], stack=data[3], push=data[4];
    const uint64_t size=stack+0x14+4*(STATE_DEPTH+1);
    unsigned char *image=calloc(1,size);
    assert(image);
    use_build(build_index,1);
    menu_states=NULL;
    const uint64_t to_names[]={names}, to_name[]={mode_name}, to_stack[]={stack,push};
    place_site(image,RNC_SITE_MODE_NAMES,build_index,to_names);
    place_site(image,RNC_SITE_MODE_NAME,build_index,to_name);
    place_site(image,RNC_SITE_STATE_PUSH,build_index,NULL);
    memcpy(image+lobby_name,"Lobby",6);
    const uint64_t lobby=(uint64_t)(uintptr_t)(image+lobby_name);
    memcpy(image+names+8*(MODE_LOBBY+1),&lobby,8);
    assert(rnc_pad_menu_install(image,size)==-1 && !menu_states); /* no pause menu push */
    place_site(image,RNC_SITE_PAUSE_PUSH,build_index,(const uint64_t[]){stack,push+0x1000}); /* another push */
    assert(rnc_pad_menu_install(image,size)==-1 && !menu_states);
    place_site(image,RNC_SITE_PAUSE_PUSH,build_index,to_stack);
    assert(rnc_pad_menu_install(image,size-4)==-1 && !menu_states);
    memcpy(image+lobby_name,"Lobbx",6);
    assert(rnc_pad_menu_install(image,size)==-1 && !menu_states);
    memcpy(image+lobby_name,"Lobby",6);
    /* The other build's code is not this one's. */
    use_build(!build_index,1);
    assert(rnc_pad_menu_install(image,size)==-1 && !menu_states);
    use_build(build_index,1);
    assert(rnc_pad_menu_install(image,size)==0 && menu_lobby==lobby);
    game_mode=(uint64_t *)(image+mode_name);
    game_states=(int32_t *)(image+stack+0x10);
    const SDL_MouseButtonFlags left=SDL_BUTTON_LMASK;
    const SDL_Scancode space=SDL_SCANCODE_SPACE;
    PadData d;
    game_state(0,1); /* kGameplay: fire, and Space jumps */
    d=game_read(NULL,0,left);
    assert(d.buttons==BTN_R2 && d.r2==255);
    assert(game_read(&space,1,left).buttons==(BTN_CROSS|BTN_R2));
    game_read(NULL,0,0);
    /* The title screen and main menu, the pause menus, popups, vendor and galactic map select. */
    const struct { int lobby; int32_t top; } menus[]={{1,0},{1,8},{0,2},{0,3},{0,4},{0,5},{0,7},{0,12}};
    for (size_t i=0;i<sizeof(menus)/sizeof(*menus);++i) {
        game_state(menus[i].lobby,menus[i].top);
        d=game_read(NULL,0,left);
        assert(d.buttons==BTN_CROSS && d.r2==0);
        assert(game_read(&space,1,0).buttons==BTN_CROSS);
        game_read(NULL,0,0);
    }
    /* Quick select, movies, loading, system dialogs and kNone outside the front end are play. */
    const int32_t play[]={0,1,6,8,9,10,11};
    for (size_t i=0;i<sizeof(play)/sizeof(*play);++i) {
        game_state(0,play[i]);
        assert(game_read(NULL,0,left).buttons==BTN_R2);
        game_read(NULL,0,0);
    }
    game_states[0]=STATE_DEPTH+1; /* a torn read: not a menu */
    assert(game_read(NULL,0,left).buttons==BTN_R2);
    game_read(NULL,0,0);
    /* The click that closes the pause menu is no jump or shot until released, and a shot held into
     * a menu selects nothing; the other buttons go on. */
    game_state(0,2);
    assert(game_read(NULL,0,left).buttons==BTN_CROSS);
    game_state(0,1);
    d=game_read(&space,1,left);
    assert(d.buttons==BTN_CROSS && d.r2==0);
    assert(game_read(NULL,0,left).buttons==0);
    game_read(NULL,0,0);
    assert(game_read(NULL,0,left).buttons==BTN_R2);
    game_state(0,7);
    d=game_read(NULL,0,left);
    assert(d.buttons==0 && d.r2==0);
    game_state(0,1);
    assert(game_read(NULL,0,left).buttons==0); /* back in play, still the same press */
    game_read(NULL,0,0);
    /* key_map: menu_select=None keeps R2 in menus; another source can select; not on a gamepad. */
    const ButtonMap saved=key_map, saved_pad=pad_map;
    game_state(0,2);
    assert(apply_button_map(&key_map,"menu_select=None",true)==1 && sources_of(&key_map,MENU_SELECT)==0);
    assert(game_read(NULL,0,left).buttons==BTN_R2);
    game_read(NULL,0,0);
    key_map=saved;
    assert(apply_button_map(&key_map,"menu_select=Mouse X1",true)==1);
    assert(game_read(NULL,0,left).buttons==BTN_R2 && game_read(NULL,0,SDL_BUTTON_X1MASK).buttons==BTN_CROSS);
    game_read(NULL,0,0);
    key_map=saved;
    assert(apply_button_map(&pad_map,"menu_select=a",false)==0 && sources_of(&pad_map,MENU_SELECT)==0);
    pad_map=saved_pad;
    menu_states=NULL; menu_mode=NULL; menu_lobby=0;
    free(image);
    host_sample=(PadData){0};
}

/* Only a mapped key switches the prompts to the keyboard's: a mouse button (the click that focuses
 * the window) and an unmapped key do not. */
static void test_prompts_keys(void) {
    prompts_reported=-1;
    game_read(NULL,0,SDL_BUTTON_LMASK);
    game_read(NULL,0,SDL_BUTTON_RMASK|SDL_BUTTON_MMASK);
    assert(prompts_reported==-1);
    const SDL_Scancode unmapped=SDL_SCANCODE_PRINTSCREEN, w=SDL_SCANCODE_W;
    game_read(&unmapped,1,0);
    assert(prompts_reported==-1);
    game_read(&w,1,0);
    assert(prompts_reported==BUTTON_ICONS_KEYBOARD);
    game_read(NULL,0,0);
    prompts_reported=-1;
}

int main(void) {
    test_mouse_look();
    test_mouse_camera();
    test_weapon_wheel();
    test_default_keyboard();
    test_key_map();
    test_pad_map();
    test_triggers();
    test_menu_select(RNC_BUILD_100);
    test_menu_select(RNC_BUILD_109);
    test_prompts_keys();
    puts("pad tests passed");
    return 0;
}
