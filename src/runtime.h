#ifndef RNC_RUNTIME_H
#define RNC_RUNTIME_H
#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
#include "compat_win.h"
/* No signals on Windows: the exception handler resumes the thread in rnc_longjmp
 * (gpu/shim/rnc_toggles.h uses the same buffer type). */
typedef rnc_jmp_buf sigjmp_buf;
#define sigsetjmp(buffer, save) rnc_setjmp(buffer)
#else
#include <setjmp.h>
#endif
/* Recovery point for speculative guest memory reads on this thread (probe.c fault handler). */
extern __thread sigjmp_buf *runtime_fault_recover;
/* Restarts the game (in-game settings menu, render resolution change). */
void runtime_restart(void);
/* RNC_SLOW_WAITS=<ms>: log guest blocking calls (locks, waits, reads) longer than that.
 * runtime_wait_begin() returns 0 when it is off; runtime_wait_end() then does nothing. */
uint64_t runtime_wait_begin(void);
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg);
/* The calling thread's guest name, "host" for host threads (runtime_thread.c). */
const char *runtime_thread_name(void);
/* The floating-point state a PS4 gives its threads (runtime_thread.c). */
void runtime_orbis_fpu(void);
/* Run by runtime_orbis_fpu on each guest thread before its first code (Windows; NULL: none). */
extern void (*runtime_thread_start_hook)(void);
#define ABI __attribute__((sysv_abi))
typedef void (ABI *GuestCallback)(void);
/* Calls guest entry(arg0, arg1) with rbp 0, so unwinding and frame walks end there (runtime_thread.c). */
ABI void *runtime_enter_guest(void *entry, void *arg0, void *arg1);
/* Host code (the runner, its DLLs, the OS) at this address: no guest frame data there. */
int runtime_host_code(uint64_t address);
/* libc.prx's thread-local destructor runner (_sceKernelSetThreadDtors); NULL until it registers. */
extern GuestCallback runtime_guest_thread_dtors, runtime_guest_thread_atexit_count, runtime_guest_thread_atexit_report;
void runtime_start(uint64_t capabilities);
uintptr_t runtime_resolve(const char *name, int is_data);
void runtime_report(void);
/* Called at the end of runtime_report (the loader adds its own counters). */
void runtime_set_report_hook(void (*hook)(void));
void runtime_finalize(void *dso);
uintptr_t runtime_mutex_resolve(const char *name);
void runtime_mutex_report(void);
uintptr_t runtime_memory_resolve(const char *name);
void runtime_memory_report(void);
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
/* Host access to guest memory past page protection, through the backing view: write_backing
 * returns 0 when part of the range is unmapped, and skips GPU tracking (runtime_memory_invalidate). */
int runtime_memory_write_backing(uintptr_t address, const void *data, uint64_t size);
void runtime_memory_read_backing(uintptr_t address, void *data, uint64_t size);
void runtime_memory_visit_mapped(void (*visit)(uintptr_t address, const unsigned char *bytes, uint64_t size,
                                               void *context), void *context);
void runtime_memory_invalidate(uintptr_t address, uint64_t size);
/* Ratchet & Clank's button prompt glyphs (runtime_prompts.c): `folder` holds scripts/prompts.py's
 * sets, `mode` is settings.ini button_icons (ps4, xbox, keyboard or auto: ps4 until the player
 * presses another device's control, then the device last pressed); rnc_prompts_input: the player used a device whose prompts are `set`
 * (BUTTON_ICONS_*; the pad code reports it). */
enum { BUTTON_ICONS_PS4, BUTTON_ICONS_XBOX, BUTTON_ICONS_KEYBOARD, BUTTON_ICONS_SETS };
void rnc_prompts_configure(const char *folder, const char *mode);
void rnc_prompts_input(int set);
/* rnc_prompts_set: the set prompts show now (ps4 unless button_icons is xbox, keyboard or auto). */
int rnc_prompts_set(void);
/* rnc_prompts_install: after rnc_prompts_configure (a set other than ps4), the text icon width site
 * (RNC_SITE_ICON_WIDTH) jumps to a stub in `code` (a page within rel32 reach of the image, still
 * writable) that gives [BTN_START] the shown set's slot width, an int kept in `data` (stays writable).
 * 0 when patched, -1 (nothing changed) otherwise. */
int rnc_prompts_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data, size_t page_size);
/* rnc: the game's build and the eboot places the patches use (runtime_sites.c).
 * runtime_game_identify logs "Game: ..." (param.sfo TITLE_ID and APP_VER, the eboot's SHA-256 from
 * analysis.json beside the image) and picks the build's handling: an exact known build, else 1.00
 * before APP_VER 01.09 and 1.09 from it on. runtime_game_version is "TITLE_ID APP_VER". */
void runtime_game_identify(const char *title_id, const char *app_version, const char *app0, const char *image_path);
const char *runtime_game_version(void);
enum { RNC_BUILD_100, RNC_BUILD_109, RNC_BUILDS };
enum { RNC_SITE_RENDER_PARAMS, RNC_SITE_PACER, RNC_SITE_CLOCK_FLOOR, RNC_SITE_FRAME_TIME, RNC_SITE_UI_TICK,
       RNC_SITE_GFX_CLOCK, RNC_SITE_MODE_NAMES, RNC_SITE_MODE_NAME, RNC_SITE_STATE_PUSH, RNC_SITE_PAUSE_PUSH,
       RNC_SITE_RENDER_SIZE, RNC_SITE_DISPLAY, RNC_SITE_DISPLAY_RESOLUTION, RNC_SITE_HEAP_BUDGET, RNC_SITE_GLOW_SIZE,
       RNC_SITE_UI_CALLBACK, RNC_SITE_UI_RETVAL, RNC_SITE_UI_LOCALIZE, RNC_SITE_POST_SWITCHES, RNC_SITE_TONE_CURVE,
       RNC_SITE_SSAO_PASS, RNC_SITE_SET_FOV, RNC_SITE_SHADOW_SIZE, RNC_SITE_SHADOW_ATLAS,
       RNC_SITE_SHADOW_FRAME, RNC_SITE_BOT_AIM_BLEND,
       RNC_SITE_BOT_SWEEP_RETURN, RNC_SITE_HOVER_LEAN, RNC_SITE_HELI_AIM_BLEND, RNC_SITE_TRANSPORT_AIM_BLEND,
       RNC_SITE_TURRET_AIM_BLEND, RNC_SITE_MELEE_FLYING_AIM_BLEND, RNC_SITE_BOT_AIM_PARAMS,
       RNC_SITE_BOT_AIM_PARAMS_ALT, RNC_SITE_BOT_SWEEP_PARAMS, RNC_SITE_AIM_ANGLE_TYPE, RNC_SITE_AIM_ANGLE_LOOKUP,
       RNC_SITE_AIM_ANGLE_UPDATE, RNC_SITE_AIM_ANGLE_GATE, RNC_SITE_AIM_ANGLE_TARGET, RNC_SITE_AIM_ANGLE_HASHES,
       RNC_SITE_RANGED_AIM_PARAMS, RNC_SITE_HELI_AIM_PARAMS, RNC_SITE_TRANSPORT_AIM_PARAMS,
       RNC_SITE_TURRET_AIM_PARAMS, RNC_SITE_SNAGGLEBEAST_AIM_PARAMS, RNC_SITE_MELEE_FLYING_AIM_PARAMS,
       RNC_SITE_ICON_WIDTH, RNC_SITE_SHAKE_PHASE, RNC_SITE_SHAKE_KICK, RNC_SITE_SHAKE_RESET, RNC_SITE_ASPECT_MODE,
       RNC_SITE_ASPECT_FIT, RNC_SITE_PERSPECTIVE, RNC_SITE_PERSPECTIVE_COPY, RNC_SITE_MOVIE_SCALE,
       RNC_SITE_HERO_CAMERA_TAKEOVER, RNC_SITE_HERO_CAMERA_TURN, RNC_SITE_PLAYER_OPTIONS,
       RNC_SITE_LEVEL_SET, RNC_SITE_LEVEL_STORE, RNC_SITE_MODE_SWITCH, RNC_SITES };
/* A site: its name, then per build the eboot offset and the pattern (hex, ?? any byte, | a mark,
 * rN[+K] a rel32 whose target is ref N; no pattern: the build has no such code). */
typedef struct { uint64_t at; const char *pattern; } RncSiteAt;
typedef struct { const char *name; RncSiteAt at[RNC_BUILDS]; } RncSite;
/* Where a site is: its offset, the offsets of its marks from there, the targets of its rel32s. */
typedef struct { uint64_t at; unsigned marks, mark[4]; uint64_t ref[4]; int build; } RncSiteMatch;
/* The handling for a build (RNC_BUILD_*); *exact 1 when `sha256` is a known eboot. */
int rnc_build_choose(const char *app_version, const char *sha256, int *exact);
int rnc_build(void);
int rnc_build_exact(void);
const char *rnc_build_name(int build);
/* Site `index` in the eboot (image offset 0, `size` bytes) for this game's build: 0, or -1 after
 * logging "<who>: <site> not found in game ...". */
int rnc_site(const unsigned char *image, uint64_t size, int index, RncSiteMatch *m, const char *who);
/* The same for a given build (exact: checked at its address only; else found by a search); -1 with `why`. */
int rnc_site_match(const unsigned char *image, uint64_t size, int build, int exact, const RncSite *site,
                   RncSiteMatch *m, const char **why);
const RncSite *rnc_site_table(void);
/* Prints every site of the image; returns how many are missing (rnc-pc --check-sites). */
int rnc_sites_report(const unsigned char *image, uint64_t size);
/* rnc: settings.ini frame_rate other than 30 (runtime_frame_rate.c): rewrites the eboot's frame pacer,
 * step floor and nominal frame time for `fps`, and the UI tick (snapshot every frame, the movie
 * clock on real time: stubs in `stub`, `stub_size` bytes within rel32 reach of the image, still
 * writable); 0 when patched, -1 (nothing changed) on other code. */
int rnc_frame_rate_install(unsigned char *image, uint64_t size, int fps, unsigned char *stub, size_t stub_size);
/* rnc: frame_rate 30: only the enemies' aim param race fix (stub in `stub`); 0 when patched. */
int rnc_frame_rate_shipped(unsigned char *image, uint64_t size, unsigned char *stub, size_t stub_size);
/* rnc: serves the UI movies of `dir`/index.txt (scripts/rnc_ui_movies.py) whose group is one of the
 * space-separated `groups` and whose archive in `app0` holds the original; returns how many
 * (runtime_ui_movies.c). Call before the game opens its archives. */
int rnc_ui_movies_configure(const char *dir, const char *app0, const char *groups);
/* rnc: serves the movies of alternative groups (groups[i], at most 4; NULL or "" for none): `choose`
 * returns the index of the one to serve (or -1: the game's own) when the game reads a movie. */
int rnc_ui_movies_choose(const char *dir, const char *app0, const char *const *groups, int count, int (*choose)(void));
/* A cutscene video plane was copied: hold 30 FPS while videos play (runtime_frame_rate.c). */
void rnc_frame_rate_video(void);
/* rnc: output and render sizes (runtime_render_size.c). 1 when the eboot's display descriptor,
 * GPU heap and RenderBuffers sites are the ones the patch was made for. */
int rnc_output_supported(const unsigned char *image, uint64_t size);
/* Bytes the GPU heap grows by over 1.00's at 1080p, once rnc_output_install ran: above 1080p, or
 * 1.09 in Pro mode (the direct memory pool grows as much). */
uint64_t rnc_output_heap_growth(void);
/* Rewrites the display descriptor (1920x1080 at 0x1907be0) to `width` x `height`, the GPU heap's
 * budget call (0x1908724, through 18 bytes of `stub` within rel32 reach) when that is above 1080p,
 * and the RenderBuffers default (0x177ca90) to the render size, and then sizes the glow as at 1080p
 * (RNC_SITE_GLOW_SIZE; 1.00 also uses `stub`); 0 when patched or nothing changes, -1 (nothing
 * changed) on other code or sizes. */
int rnc_output_install(unsigned char *image, uint64_t size, int width, int height,
                       int render_width, int render_height, unsigned char *stub, size_t stub_size);
/* rnc: a display that is not 16:9 (runtime_aspect.c, from rnc_output_install): the game's aspect mode
 * becomes the display's own ratio, its perspective Hor+ when the display is wider, and 1.09's movie
 * draw fits videos into a centred 16:9 box (stubs: RNC_ASPECT_STUB_BYTES at `stub`, within rel32
 * reach). *movie_fit is then 1.00's movie draw stub for runtime_render_size.c to call (its display
 * state aimed with rnc_aspect_movie_display), else NULL. 0 when patched or the display is 16:9, -1
 * (the game's 16:9 picture) when a site differs or nothing is within reach. */
enum { RNC_ASPECT_STUB_BYTES=0x158 };
int rnc_aspect_install(unsigned char *image, uint64_t size, int width, int height, unsigned char *stub,
                       size_t stub_size, unsigned char **movie_fit);
int rnc_aspect_movie_display(unsigned char *movie_fit, const unsigned char *display);
/* The render size a running upscaler wants (gpu rnc_upscaler.cpp); 0 when none. */
int rnc_upscale_render_size(int *width, int *height);
/* The game's display size, output_resolution resolved (gpu rnc_settings.cpp): 1920x1080 unless
 * the setting asks for more and the game's code takes it. */
void rnc_output_size(int *width, int *height);
/* rnc: finds the game's mode and state stack in the relocated eboot, so key_map's menu_select
 * sources (Mouse Left) press Cross while a menu has the input (runtime_pad.c); 0 when found, -1
 * (they stay as they are in play) on other code. */
int rnc_pad_menu_install(const unsigned char *image, uint64_t size);
/* rnc: the Display page of the game's Options menu (runtime_display_page.c): takes the game's
 * ExternalInterface handler's vtable slot in the relocated, still writable image. 0 when on, -1
 * (the movie then has no rows and the Options menu keeps its own pages) on other code. */
int rnc_display_page_install(unsigned char *image, uint64_t size);
/* rnc: widens the game's language choice by the languages this copy runs (rnc_languages,
 * runtime_language.c); 0 when done, -1 (the runner keeps to the shipped five) on other code. */
int rnc_language_install(unsigned char *image, uint64_t size);
/* rnc: 1.09's SSE4a INSERTQs (AMD only; an Intel CPU stops at them) become SSE4.1/AVX instructions of
 * the same length on every CPU (runtime_sse4a.c); before the red-zone pass copies the code. The count. */
int rnc_sse4a_install(unsigned char *image, uint64_t size);
/* rnc: the main menu's exit entry (runtime_exit_game.c, scripts/rnc_main_menu.py), through the
 * Display page's ExternalInterface hook: answers the movie's call `method` (`n` its int argument, -1
 * for none) with the String in `out`; 1 for the entry's calls (rncExitText, rncExitGame), 0 for any
 * other. `localize` gives the game's text for its key, NULL when it has none. */
int rnc_exit_game_call(const char *method, int n, const char *(*localize)(const char *key, void *ctx), void *ctx,
                       char *out, size_t size);
/* rnc: the game's own graphics options (runtime_graphics.c, gpu/rnc_gpu.h rnc_graphics_*): finds
 * their sites in the relocated, still writable image, makes the start-only and code patches the
 * settings ask for (the field of view's scale and the shadow size in `page`, `page_size` writable
 * bytes within rel32 reach of the image) and installs the flip hook that puts the live ones into the game from its first
 * frame on. 0 when any option is available, -1 when none is (the game's own look). */
int rnc_graphics_install(unsigned char *image, uint64_t size, unsigned char *page, size_t page_size);
/* rnc: camera sensitivity (runtime_controls.c, gpu/rnc_gpu.h rnc_controls_*): finds the game's turn
 * rate site in the relocated, still writable image, writes its stub to `code` (a page within rel32
 * reach, protected executable after the call) and keeps its factors in `data` (a page that stays
 * writable), then applies the settings. 0 when available, -1 (the game's own speed) when not. */
int rnc_controls_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data,
                         size_t page_size);
/* rnc: mouse look on the camera itself (runtime_controls.c; installed by rnc_controls_install in the
 * same pages). The hero camera (play, L2 strafe/aim) calls the loader at its turn and at its
 * takeover, every frame it updates: rnc_controls_mouse_turns counts these calls (it rises while that
 * camera is in use), and the turn moves the camera by the mouse motion given since with
 * rnc_controls_mouse_move (degrees right and down, as the mouse moved: the game's invert options
 * are applied there); rnc_controls_mouse_drop forgets motion no camera took (the pad's host thread
 * calls it when the camera stops updating). */
void rnc_controls_mouse_move(float right, float down);
void rnc_controls_mouse_drop(void);
unsigned rnc_controls_mouse_turns(void);
/* rnc: a level's shaders on its loading screen (runtime_levels.c): finds the game's level load and
 * mode switch in the relocated, still writable image, writes the loading screen's hold stub to
 * `code` (a page within rel32 reach, protected executable after the call) with its flag in `data`
 * (stays writable). 0 when found, -1 (shaders build on first use) when not. */
int rnc_levels_install(unsigned char *image, uint64_t size, unsigned char *code, unsigned char *data, size_t page_size);
/* rnc: starts following the game's loads on a thread (gpu/rnc_gpu.h rnc_gpu_level_*) once
 * rnc_levels_install found them. Call it after the image has its segments' final protections: the
 * thread reads the game's data, which the loader makes inaccessible while it protects the image. */
void rnc_levels_start(void);
/* The hold stub for the mode switch site `m` (RNC_SITE_MODE_SWITCH), jumped to from its mark 0;
 * the bytes written to `code` (at most `room`), 0 when it does not fit or reach. */
size_t rnc_levels_hold_stub(unsigned char *image, const RncSiteMatch *m, unsigned char *code, size_t room,
                            unsigned char *data);
/* rnc: settings.ini skip_opening (runtime_skip_opening.c): serves /app0/commandline.txt without the
 * game's -legal switch, so the front end opens at the main menu without the autosave notice, the
 * Sony and Insomniac logos and "Press any button". Call before the game starts; 0 when on, -1 (the
 * opening plays) when the file has no -legal. rnc_skip_opening_find: offsets of the whole-word
 * -legals in a command line. */
int rnc_skip_opening_install(void);
int rnc_skip_opening_find(const char *text, size_t size, size_t *found, int max);
const char *runtime_import_name(const char *name);
uintptr_t runtime_rwlock_resolve(const char *name);
void runtime_rwlock_report(void);
void runtime_set_libc_tls(const void *data, uint64_t filesz, uint64_t memsz);
/* TLS module ids 2..RUNTIME_TLS_MODULES-1 (link_modules.py numbers every module with TLS). */
#define RUNTIME_TLS_MODULES 32
/* A module of the linked image (TFPROBE6, link_modules.py). Addresses are image offsets. Deferred
 * modules are mapped and relocated at boot but start only when the game loads them. */
#define RUNTIME_MODULE_DEFERRED 1
typedef struct { char nid[16]; uint64_t address, kind; } RuntimeModuleExport;
typedef struct {
    uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module, flags, procparam;
    char name[64];
    uint64_t export_count;
    RuntimeModuleExport *exports;
    int started;
    /* sceKernelGetModuleInfoForUnwind, image offsets (TFPROBE7): .eh_frame_hdr (0: none),
     * .eh_frame and its size, first segment and its size. */
    uint64_t eh_frame_hdr, eh_frame, eh_frame_size, seg0, seg0_size;
} RuntimeModule;
/* The probe hands over its module table once the image is mapped (runtime_module.c), and the
 * eboot's record (base 0, size up to the first module, name and unwind fields). */
void runtime_module_register(unsigned char *image, RuntimeModule *modules, uint64_t count);
void runtime_module_set_main(const RuntimeModule *main);
/* Candidate guest return addresses on this thread's stack as "Module.prx+0xoffset" (traces). */
void runtime_guest_backtrace(char *out, size_t size, int max);
/* RNC_THROW_TRACE=1: log guest C++ throws (after runtime_module_set_main). */
void runtime_throw_trace_install(void);
/* RNC_VERBOSE=1: log routine events too (runtime.c). */
int runtime_verbose(void);
uintptr_t runtime_module_resolve(const char *name);
void runtime_module_report(void);
/* Starts a linked module by file name ("libSceNpToolkit2.prx") unless it already runs: its
 * handle (>0) and, for a new start, the start routine's result; or a negative SCE error. */
int32_t runtime_module_start(const char *file, uint64_t args, const void *argp, int32_t *result);
void runtime_set_module_tls(uint64_t module, const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_procparam(void *param);
void **runtime_application_heap_api(void);
uintptr_t runtime_thread_resolve(const char *name);
void runtime_thread_report(void);
/* Counts a guest sched_yield (zero_sleep 0) or a zero-length sleep (1) for the report. */
void runtime_thread_count_yield(int zero_sleep);
void runtime_set_main_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_thread_attach_main(void);
/* The stack the calling thread runs guest code on, when it is not the one the host gave it (Linux:
 * the guest main stack below 1 TiB): scePthreadAttrGet reports it, and the IL2CPP collector scans it. */
void runtime_thread_set_stack(void *low, uint64_t size);
int32_t *runtime_errno(void);
uintptr_t runtime_sema_resolve(const char *name);
void runtime_sema_report(void);
uintptr_t runtime_eventflag_resolve(const char *name);
void runtime_eventflag_report(void);
unsigned runtime_sema_waiters(uint32_t id);
uintptr_t runtime_time_resolve(const char *name);
void runtime_content_configure(const uint32_t values[5]);
/* An extra folder of add-ons next to <user>/addcont/ (its <title_id>/ subfolder when it has one). */
void runtime_content_extra_dir(const char *folder,const char *title_id,const char *game);
uintptr_t runtime_content_resolve(const char *name);
void runtime_content_report(void);
typedef struct { const char *name; void *function; } RuntimeExport;
#define RUNTIME_LOOKUP(table, nid) runtime_lookup(table, sizeof(table)/sizeof(*(table)), nid)
const char *runtime_symbol(const char *nid);
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid);
uintptr_t runtime_kernel_resolve(const char *name);
/* param.sfo ATTRIBUTE of the title (sceKernelGetCpumode). */
void runtime_kernel_set_psf_attributes(uint32_t attributes);
void runtime_kernel_set_neo_mode(int enabled);
int runtime_kernel_neo_mode(void);
uintptr_t runtime_file_resolve(const char *name);
uintptr_t runtime_services_resolve(const char *name);
/* Offline networking (POSIX sockets, libSceHttp extras), PSN libraries and their dialogs, and
 * devices the PC lacks (camera, Audio3d, social screen): runtime_net.c, runtime_np.c, runtime_devices.c. */
uintptr_t runtime_net_resolve(const char *name);
uintptr_t runtime_np_resolve(const char *name);
uintptr_t runtime_devices_resolve(const char *name);
void runtime_file_report(void);
void runtime_file_configure(const char *app0, const char *user);
/* rnc: a game update over the dump: /app0 is the merged view, the update's files first. */
void runtime_file_configure_update(const char *update);
int runtime_file_mount(const char *guest, const char *host);
void runtime_file_unmount(const char *guest);
int runtime_file_translate(const char *guest, char *out, size_t size);
int runtime_file_overlay(const char *suffix, int64_t offset, const void *data, uint64_t size);
/* rnc: `count` replacements of one range (NULL: the file's own bytes); `choose` picks one (or -1) at
 * each read of the range's first byte, later reads of the range keep the pick. */
int runtime_file_overlay_choice(const char *suffix, int64_t offset, uint64_t size, const void *const *data, int count,
                                int (*choose)(const char *suffix, int64_t offset));
int64_t runtime_file_open(const char *path, int flags, int mode);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *buffer, uint64_t size);
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset);
int64_t runtime_file_write(int fd, const void *buffer, uint64_t size);
int64_t runtime_file_lseek(int fd, int64_t offset, int whence);
int64_t runtime_file_stat(const char *path, void *guest_stat);
int64_t runtime_file_fstat(int fd, void *guest_stat);
int64_t runtime_file_getdents(int fd, char *buffer, uint64_t size, int64_t *base);
void runtime_thread_keys_cleanup(void);
/* Guest-visible errno values are FreeBSD's. */
int32_t runtime_guest_errno(int host_errno);
void *runtime_low_map(size_t size, int prot);
/* Zeroed, 64-byte aligned host records the guest sees by address, below 1 TiB (RNC_LOW_HANDLES). */
void *runtime_low_alloc(size_t size);
void runtime_low_free(void *pointer);
/* Windows: reserves the PS4 user address range as a placeholder (no-op elsewhere). */
void runtime_memory_reserve(void);
/* rnc: the direct memory size is at least `mb` MiB; before the guest's first memory call only
 * (-1 later). */
int runtime_memory_raise_pool(uint64_t mb);
/* Linux: runs fn(arg) with the free address space below the PS4 user range's end held, so a host
 * library's own low reservations (NVIDIA's driver under NGX) land in [0xfc00000000, 1 TiB). */
void runtime_memory_hold_low(void (*fn)(void *), void *arg);
uintptr_t runtime_ajm_resolve(const char *name);
void runtime_ajm_report(void);
/* AjmDecMp3ParseFrame (guest layout). */
typedef struct {
    uint64_t frame_size;
    uint32_t num_channels, samples_per_channel, bitrate, sample_rate, encoder_delay, num_frames, total_samples, ofl_type;
} Mp3Frame;
typedef struct Mp3Decoder Mp3Decoder;
int runtime_mp3_parse(const unsigned char *data, uint32_t size, int parse_ofl, int layer3_only, Mp3Frame *frame);
Mp3Decoder *runtime_mp3_open(void);
void runtime_mp3_close(Mp3Decoder *decoder);
void runtime_mp3_reset(Mp3Decoder *decoder);
int runtime_mp3_decode(Mp3Decoder *decoder, const unsigned char *data, int size, float *pcm, int max_samples, int *channels);
uintptr_t runtime_audio_resolve(const char *name);
void runtime_audio_report(void);
uintptr_t runtime_pad_resolve(const char *name);
void runtime_pad_report(void);
/* probe --gamepad: prints one "Gamepad:" line for the first pad found (returns 1) or none (0). */
int runtime_pad_describe(void);
uintptr_t runtime_rtc_resolve(const char *name);
const char *runtime_file_user_dir(void);
void runtime_savedata_configure(const char *title);
uintptr_t runtime_savedata_resolve(const char *name);
void runtime_savedata_report(void);
/* OrbisSaveDataParam (1328 bytes) of a save directory of the current title. */
#define RUNTIME_SAVE_PARAM_SIZE 1328
int runtime_savedata_param(int32_t user, const char *dir, void *param);
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
int64_t runtime_savedata_mtime(int32_t user, const char *dir);
void runtime_savedata_preview_path(const char *path);
void runtime_thread_attach_host(const char *name);
#endif
