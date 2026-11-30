/* C interface of the GPU library (gpu/): shadPS4's Liverpool/Vulkan video core,
 * GnmDriver, VideoOut and kernel event queues, adapted to the native loader. */
#ifndef RNC_GPU_H
#define RNC_GPU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache (with build 1: <serial>-01.09) */
    const char *user_dir;       /* pipeline cache/logs directory */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
    const char *splash;         /* start-up picture (the dump's sce_sys/pic1.png), NULL: none */
    const char *game_dir;       /* the dump (app0): the shader prebuild reads its shaders, NULL: none */
    int32_t output_supported;   /* rnc: the eboot takes display sizes above 1080p (rnc_output_supported) */
    const char *update_dir;     /* rnc: the game update over game_dir (the merged /app0), NULL: none */
    int32_t build;              /* rnc: whose handling the game gets: RNC_BUILD_100 0, RNC_BUILD_109 1 */
} RncGpuConfig;
/* Registers kernel event queues (needed with or without graphics). */
void rnc_gpu_register_kernel(void);
/* Creates window, Vulkan device, presenter and GPU command processor. */
int rnc_gpu_init(const RncGpuConfig *config);
/* Function for an imported NID ("NID#lib#mod"), or 0 when the GPU library does not provide it. */
uintptr_t rnc_gpu_resolve(const char *scoped_nid);
/* Called first by the loader's SIGSEGV handler: 1 when a GPU page-tracking fault was handled. */
int rnc_gpu_handle_fault(void *ucontext, void *address);
/* Windows guest red-zone protection (shadps4/core/redzone_patches.cpp): one executable segment,
 * its functions' start offsets (sorted, from .eh_frame_hdr) and the starts of functions to leave
 * alone. Offsets are relative to the image. */
typedef struct {
    uint64_t address, size;
    const uint64_t *function_starts; uint64_t function_count;
    const uint64_t *skip_starts; uint64_t skip_count;
} RncRedZoneSegment;
typedef struct {
    uint64_t function_count, skipped_function_count, instruction_count, red_zone_function_count,
        indirect_red_zone_function_count, memory_instruction_count, patched_memory_instruction_count,
        short_memory_instruction_count, stack_dependent_memory_instruction_count,
        control_flow_memory_instruction_count, unrelocatable_memory_instruction_count,
        trampoline_bytes, trampoline_exhausted;
} RncRedZoneResult;
/* Moves each guest memory access made while red-zone data is live to a trampoline (in
 * `trampolines`, within rel32 reach of the image) that runs it with rsp 128 bytes lower. The image
 * must still be writable. 0 on success. */
int rnc_redzone_patch(unsigned char *image, unsigned long long image_size, unsigned char *trampolines,
                              unsigned long long trampolines_size, const RncRedZoneSegment *segments,
                              unsigned long long segment_count, RncRedZoneResult *result);
/* The trampoline copy of a guest instruction the last rnc_redzone_patch moved, or NULL. */
unsigned char *rnc_redzone_copy(const unsigned char *instruction);
/* RNC_WRITE_LOG=1: prints the logged GPU-side writes to guest memory near the fault. */
void rnc_gpu_dump_guest_writes(void *ucontext);
/* Keyboard text entry through the game window (IME dialog). begin returns 0 when
 * no window exists; poll returns 0 typing, 1 confirmed, 2 cancelled (UTF-8 text). */
int rnc_gpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int rnc_gpu_text_input_poll(char *out_utf8, uint64_t size);
/* A list for the player to choose from, drawn over the game (save list). images: a PNG path per
 * item drawn beside it (NULL array or entry: none). begin: 0 when no window exists.
 * poll: -1 while open, -2 cancelled, else the chosen index. */
int rnc_gpu_choice_begin(const char *title, const char *const *items, const char *const *images, int count, int focus);
int rnc_gpu_choice_poll(void);
/* Confirmation with a separate preview of the new save; PNG data is decoded before returning. */
int rnc_gpu_choice_confirm(const char *title, const char *const *items, int count, int focus,
                                 const unsigned char *png, uint64_t size, const char *caption, const char *unavailable);
/* 1 while a dialog (save list, text entry) is shown: the game's pad input is held neutral. */
int rnc_gpu_overlay_captures_input(void);
/* Ends the game as closing its window does (any thread). */
void rnc_gpu_request_quit(void);
/* Controller vibration strength (settings.ini vibration), 0 (off) to 100 (the game's own); default 50. */
int rnc_gpu_vibration_percent(void);
/* Mouse look (settings.ini mouse_look): the mouse motion since the last call, in pixels, into
 * dx/dy, and 1 while the window holds the mouse for it (0: no mouse look now, both 0). */
int rnc_mouse_take(float *dx, float *dy);
/* settings.ini mouse_sensitivity in percent (100: the default speed). */
int rnc_mouse_sensitivity(void);
/* Whole scroll wheel notches since the last call while the window holds the mouse: + up, - down. */
int rnc_mouse_scroll_take(void);
/* settings.ini mouse_weapon_wheel: 1 (default) while the mouse may point in the weapon wheel. */
int rnc_mouse_weapon_wheel(void);
/* Debug mode (RNC_DEBUG=1; run.py --debug): diagnostics such as F12 screenshots. Off in normal play. */
int rnc_debug_mode(void);
/* Debug mode only: saves the next `frames` presented frames as PNG (F12: 1, Shift+F12: a burst). */
void rnc_screenshot_request(int frames);
/* rnc: a bug report, as F8 asks for one (gpu/shim/rnc_report.h). */
void rnc_report_request(void);
/* Button remapping (settings.ini pad_map, or key_map when keyboard is 1; RNC_PAD_MAP and
 * RNC_KEY_MAP override them): "" when unset. */
const char *rnc_pad_map(int keyboard);
/* Dialog confirm button: 0 Cross confirms, Circle cancels; 1 Circle confirms, Cross cancels. */
int rnc_gpu_menu_confirm_swap(void);
/* Button icon set (settings.ini button_icons, RNC_BUTTON_ICONS): "auto" (the device last
 * used), "ps4" (the game's own), "xbox" or "keyboard". Valid once rnc_gpu_init returned. */
const char *rnc_button_icons(void);
/* 1 when settings.ini render_resolution (RNC_RENDER_RESOLUTION) is 4k: the game runs in PS4
 * Pro mode with a 3840x2160 video out. Valid once rnc_gpu_init returned. */
int rnc_render_4k(void);
/* rnc: the PS4 language id the game is told (settings.ini language, RNC_LANGUAGE). */
int rnc_system_language(void);
/* rnc: the game's text languages (bit = the game's language id) this copy has
 * (gpu/shim/rnc_languages.cpp; the North American five until rnc_gpu_init found them), and the
 * loader's limit on them when the game's language code is not the one it checked (the voices are
 * then the game's own pairing). */
unsigned rnc_languages(void);
void rnc_languages_limit(unsigned game_languages);
/* rnc: the game's voice id to play instead of its own pairing (settings.ini voice_language), 0 for
 * that pairing. */
int rnc_voice_language(void);
/* 1 when settings.ini skip_opening (RNC_SKIP_OPENING) is on: the game starts at the main menu
 * without the opening (src/runtime_skip_opening.c). Valid once rnc_gpu_init returned. */
int rnc_skip_opening(void);
/* rnc: settings.ini frame_rate (RNC_FRAME_RATE): the frame rate the game is held to, 30 (its own
 * cap) to 240 (src/runtime_frame_rate.c). Valid once rnc_gpu_init returned. */
int rnc_frame_rate(void);
/* rnc: the game's own graphics options (settings.ini motion_blur ... shadow_quality; RNC_* env
 * variables of the same names). The GPU library
 * holds the values (gpu/shim/rnc_settings.cpp), the loader writes them into the game
 * (src/runtime_graphics.c). rnc_graphics_setting: the value now, 1 on / 0 off for the effects,
 * RncSettings::Contrast (0 standard = each level's own curve, 1 high, 2 low), the field of view in
 * percent of the game's (100 its own), the largest shadow map in pixels (1792 the game's own). */
enum { RNC_GFX_MOTION_BLUR, RNC_GFX_DEPTH_OF_FIELD, RNC_GFX_FILM_GRAIN, RNC_GFX_VIGNETTE, RNC_GFX_BLOOM,
       RNC_GFX_AMBIENT_OCCLUSION, RNC_GFX_CONTRAST, RNC_GFX_FIELD_OF_VIEW, RNC_GFX_SHADOW_QUALITY, RNC_GFX_OPTIONS };
int rnc_graphics_setting(int option);
/* Implemented by the loader (src/runtime_graphics.c), for the Display page:
 * rnc_graphics_apply: writes every live option's current value into the game (any thread); call it
 * once a live row changed the settings (RncSettings::Parse into Get()); it shows from the next frame.
 * rnc_graphics_available: 1 when the game build's code is the one the option was made for (its
 * sites matched), 0 (hide the row) when not or before the game started.
 * rnc_graphics_live: 1 when a change shows at once, 0 at the next start (shadow_quality when this
 * build's atlas reset could not be hooked). */
void rnc_graphics_apply(void);
int rnc_graphics_available(int option);
int rnc_graphics_live(int option);
/* rnc: camera sensitivity (settings.ini camera_sensitivity, the camera's turn speed in percent of the
 * game's; camera_sensitivity_vertical, the up/down speed in percent of that; RNC_* env variables of
 * the same names). The GPU library holds the values (rnc_settings.cpp), the
 * loader scales the game's turn rates with them (src/runtime_controls.c). rnc_controls_apply:
 * writes the current values into the game (any thread), shown from the next frame;
 * rnc_controls_available: 1 when this game build's code is the one the option was made for. */
enum { RNC_CTL_CAMERA, RNC_CTL_CAMERA_VERTICAL, RNC_CTL_OPTIONS };
int rnc_controls_setting(int option);
void rnc_controls_apply(void);
int rnc_controls_available(int option);
/* Debug mode only (RNC_PAD_FILE token set:key=value): `key` set to `value` for this run, as a
 * live row of the Display page sets it, without writing settings.ini; 1 when set, 0 outside debug
 * mode. */
int rnc_settings_set_live(const char *key, const char *value);
/* rnc: `hook` runs at each frame the game submits for display (VideoOutDriver::SubmitFlip, on the
 * thread that flips); NULL: none. The loader keeps the graphics options in the game with it. */
void rnc_gpu_set_flip_hook(void (*hook)(void));
/* sceCommonDialogInitialize ran (runtime_services.c): the upstream dialog libraries check it. */
void rnc_gpu_common_dialog_initialized(void);
/* Master volume of the game's audio (settings.ini master_volume), 0 to 200 percent (100: the
 * game's own mix; more is boosted behind a soft limiter). Read for every audio buffer. */
int rnc_gpu_audio_volume_percent(void);
/* Speaker layout for the game's 7.1 audio (settings.ini audio_channels): 0 automatic (the
 * device's), 1 stereo, 2 5.1, 3 7.1. Read when an audio port is opened. */
int rnc_gpu_audio_channels(void);
/* Number of symbols registered by the vendored libraries (diagnostics). */
unsigned rnc_gpu_symbol_count(void);
/* Yields of threads waiting for guest memory copies (CPU report). */
unsigned long long rnc_gpu_copy_yields(void);
/* Frames handed to the presenter since start (hang dump). */
unsigned long long rnc_gpu_flips(void);
/* rnc: the game started loading level `level` (LevelEnum 1-18; src/runtime_levels.c): its section
 * of the shipped pipeline list builds on worker threads, then its pipelines load in the background
 * (video_core/renderer_vulkan/rnc_prebuild.cpp). Any thread. 1 when something is built for it, 0
 * when nothing is left to do (built this session, the cache has it, no section, prebuild off). */
int rnc_gpu_level_load(int level);
/* 1 once nothing of the level's section is left to build or load, 0 meanwhile. Any thread. */
int rnc_gpu_level_ready(int level);
/* A notice in the corner for `milliseconds` (any thread; the runtime's messages to the player). */
void rnc_gpu_notice(const char *text, int milliseconds);
/* Trophy unlocked (any thread): its name as a notice in the corner. The other arguments are kept
 * for the runtime's call: id, description and PNG icon. */
void rnc_gpu_toast_trophy(int id, const char *title, const char *detail, const unsigned char *png,
                                 uint64_t png_size);
/* rnc: the VIDEO and GRAPHICS pages of the game's Options menu (gpu/shim/rnc_display_page.h; the
 * game side is src/runtime_display_page.c). rows: how many both pages show. row: the `row`th of them
 * (VIDEO's first) as "kind\tid\tlabel\tselected\tchoices\tcategory\ttitle" (kind e a list with its
 * choices separated by '|', s the game's brightness slider; category the movie's category key,
 * "video" or "graphics", and title its title; texts ready for htmlText), with localize(key, ctx)
 * giving the game's own text for its keys (NULL or "": none); the length written, 0 for no such row.
 * info: the description of option `id`. choose: option `id` set to choice `index`: 1 saved to
 * settings.ini, 0 already so, -1 refused. pending_restart: rows changed that apply at the next start.
 * title: the title of the page option `id` is on (htmlText), "" for an option of the game's. */
int rnc_display_rows(void);
int rnc_display_row(int row, char *out, size_t size, const char *(*localize)(const char *key, void *ctx), void *ctx);
int rnc_display_info(int id, char *out, size_t size, const char *(*localize)(const char *key, void *ctx), void *ctx);
int rnc_display_choose(int id, int index);
int rnc_display_pending_restart(void);
int rnc_display_title(int id, char *out, size_t size, const char *(*localize)(const char *key, void *ctx), void *ctx);
/* The restart alert's message in the page's language (htmlText); its length. */
int rnc_display_alert(char *out, size_t size);
#ifdef __cplusplus
}
#endif
#endif
