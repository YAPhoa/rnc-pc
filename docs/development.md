# Development

How the runner works and how to work on it. Building, tests and packaging are in
[building.md](building.md).

## How it works

The PS4 and the PC are both x86-64, so nothing is recompiled. The game's own machine code is
mapped into memory and run directly. What differs is everything that code calls:

| The game calls | Replaced by |
|---|---|
| PS4 system libraries (kernel, POSIX, threads, files, pad, audio, save data, ...) | C reimplementations in `src/runtime_*.c` |
| GNM GPU command buffers | shadPS4's video core in `gpu/`, GCN shaders translated to Vulkan |

The pipeline (`run.py`):

1. `scripts/prepare.py` strips the SELF wrapper from `eboot.bin` (the dump must be decrypted).
2. `scripts/link_modules.py` links the modules the eboot needs at boot into one image:
   `libc.prx` and `libSceFios2.prx` (from `sce_module`, the only modules Ratchet & Clank starts at
   boot; 1.09's `libSceNpToolkit.prx` is linked deferred). Symbols match by NID, never by name.
3. `scripts/content_profile.py`, `scripts/prompts.py` (button prompt glyphs) and
   `scripts/rnc_ui_movies.py` (rewritten UI movies) write the rest of the image folder.
4. `rnc-pc` maps the image, resolves every import against the C runtime (by symbol
   name, from `src/import_names.inc`) or the GPU core (by NID), runs each module's initializer
   and enters the game. An import with no implementation becomes a trap that prints
   `STOP: first unsupported PS4 import: <name>` and exits.

Guest code runs on host thread stacks, so the bottom of every guest stack is a host frame. A guest
can walk its whole stack with libc's unwinder (a game may do so for an exception's trace), and that unwinder follows rbp wherever it finds no frame data. So the game's `_start` and every guest thread are
entered with rbp 0 (`runtime_enter_guest`, `enter_on_stack`), and `sceKernelGetModuleInfoForUnwind`
reports host code as a module without frame data. The walk then ends at the host boundary instead
of reading host locals (such as the start-up picture's path in the runner's `main`) as frames.

Guest code follows the SysV ABI, whose leaf functions keep locals in the 128 bytes below rsp (the
red zone). Windows has no red zone: an exception's frame (CONTEXT plus the thread's live XSAVE
state) is written directly below the faulting rsp. The GPU's page tracker write-protects guest
memory, so when a guest leaf function's store or load takes a tracking fault, Windows overwrites
that function's locals. The game then reads a zeroed pointer a few instructions later (seen in
another game, where the pass was written; Ratchet & Clank has not been checked on Windows yet). How much is overwritten depends on the CPU: on
AVX2-only CPUs whenever the upper ymm halves are in use, on AVX-512 CPUs only when zmm16-31 are.
At load the runner therefore runs shadPS4's static red-zone pass
(`gpu/shadps4/core/redzone_patches.cpp`, called from `redzone_protect` in probe.c). It finds
functions from each module's `.eh_frame_hdr`, works out where red-zone data is live, and moves each
memory access made then to a trampoline after the image that runs it with rsp 128 bytes lower.
Code reached only through a `switch` jump table is found by reading the table: a `jmp reg` after
`movsxd reg, [table + index*4]` and `add reg, table`, with the index bounded by `cmp index, imm` and
`ja`/`jae`, or by `and r32, imm` and shifts right. On top of upstream's adjacent pattern the pass
skips unrelated instructions between the load and the add (eboot 0xd34790), follows copies of the
index (`mov`, `movzx`, a spill through a stack slot) and flag-keeping instructions between the
`cmp` and its branch, and a copy made before the `cmp` of its source, with neither written in
between (the CPU skinning's `mov ecx,r11d; cmp r11d,3; ja`: 1.00 0x1836f3a, 1.09 0x1793caa). The table register is its one reaching definition over the
function's edges, a `lea reg, [rip+d]` (eboot 0x16a9ff0 sets several in earlier blocks); upstream's
nearest `lea` by address must be that one too. With all edges known each table must come out the
same again (its register, no way into the path from the bounds check to the jump, as later tables
can add), or the function is decoded again with that jump left unresolved; a function with an
unresolved jump is decoded without reaching definitions, where only a path the edges cannot settle
falls back to upstream's choice. The table's targets are
the jump's successors in the liveness analysis (upstream gives it none, so data read again in a
case of a loop through the table counted as dead: 0xd34790's `[rsp-0x10]`, whose loss crashed at
0xd34962). A pointer jump (`jmp [reg]`, or `jmp reg` right after `mov reg, [reg+d]`, method
thunks) is a tail call, not a table, unless a known way in lands between the pointer load and
the jump. A function whose table the pass still cannot read
would keep those blocks unprotected; the log line counts these functions (`with an unresolved
jump table`) when the blocks it did decode use the red zone, but not when only the blocks behind
the table do: the pass never sees those. A linear sweep of every function with an unresolved jump
found no `[rsp-d]` operand in either build (1.09: 115 functions, 1.00: 231) once the skinning's
tables were read. Functions the loader's own hooks or the ISA rewrite changed are left alone, and so are calls (a
return address in a trampoline would have no unwind data). The log line
`Red zone: N of M memory accesses ... moved` gives the counts; `RNC_REDZONE=2` lists the
accesses it could not move and the jumps it could not follow, `=3` also every access it moved,
each table with its targets, the tail calls and the patched spans (to check against another
disassembler: no jump may land inside a span), and
`=0` turns the pass off. `RNC_REDZONE_PROBE=<offset>[,...]` (tests, up to 4) puts a hardware
execute breakpoint on guest instructions, on the trampoline copy of a moved one, and prints the
hits: its debug exception writes the exception frame there as a tracking fault would. With
`RNC_DIRTY_ZMM=1` each hit puts zmm31 back in use, so every exception writes the full frame;
it ends at rsp rounded down to 64 (rsp-0x10 is reached when rsp % 64 is 8). On a thread where
zmm31 was not in use yet, that first write into the frame is the probe's own, so list the
function's entry first: its hit puts zmm31 in use before any probed access runs. Never probe a
stack-relative access: those are not moved, so the probe clobbers their red zone in any build. Linux needs none of this: the kernel skips
the red zone when it delivers a signal. To test on an AVX-512 PC the way AVX2-only CPUs behave, set
`RNC_DIRTY_ZMM=1` (zmm31 stays in use on guest threads). `RNC_FAULT_SITES=1` prints
each guest instruction that takes a tracking fault. `tests/test_redzone.cpp` (`redzone-test`, run by
`build.sh --test` on Windows) patches small leaf functions that store into a write-protected page,
one per table shape above and a tail call, and checks that their red-zone locals survive the
fault; an unpatched copy shows the overwrite.

The game renders at its own size, 1920x1080 as on a PS4, and the picture is scaled to the window
(borderless by default, at the desktop resolution), filtered over each output pixel's footprint in
`post_process.frag`. `output_resolution` (1440p, 4k or auto) patches the game's display descriptor
and render size so that it renders and draws its HUD at that size, and grows its GPU heap to fit
(`src/runtime_render_size.c`). A size that is not 16:9 (`3440x1440`, or `auto` on an ultrawide
monitor) also goes through `src/runtime_aspect.c`: the renderer's start-up aspect mode 2 (16:9,
pillarboxed) becomes 0 (the display's ratio), each SetPerspective's call to tanf goes to a stub
that multiplies tan(fov/2) by max(1, aspect x 9/16) while the mode is 0 (Hor+: the 16:9 vertical
field of view kept; square shadow and cube map views unchanged), and the movie draw fits the Bink
videos' 1080p canvas into a centred 16:9 box (1.09's scale step, 1.00's size loads). The Scaleform
UI is the game's own layout for the display size: it fits the 16:9 stage to the height, so the HUD
stays in the middle 16:9 (the quick-select dimming too) and 16:10 cuts the menus' sides. During the
game's own movies the 3D pass still runs behind the video, so the bars beside it are the empty
scene's grey, not black. `upscaler` (off by default, experimental) lowers
the render size and replaces the game's SMAA and scale-up passes with FSR 3.1, the FSR 4 add-on,
AMD FSR 4.1 or DLSS/DLAA (`gpu/shadps4/video_core/renderer_vulkan/rnc_upscaler.cpp`).
`render_resolution=4k` reports a PS4 Pro (`sceKernelIsNeoMode` returns 1):
game 1.09 then renders 2560x1440 and outputs 3840x2160 with its own upsample; 1.00 predates the Pro
patch and ignores it. The only overlay is the PS4's system UI (save list, text entry, trophy
notices) and the shader-cache notes (`RNC_SHADER_NOTES=1`).

## Running from the source tree

Set `RNC_GAME_DIR` to your decrypted dump (or pass `--game DIR` each time); `run.py` stops
with a message when it has neither:

```bash
python run.py check
```

```bash
python run.py --timeout 20
```

- `check` lists the imports the runtime cannot resolve yet, grouped by library (full list in
  `out/game/<APP_VER>/missing-imports.txt`).
- Without a command, `run.py` starts the game. The first STOP or fault it prints is the next thing
  to implement or fix. `--timeout` ends a run after that many seconds.
- `run.py prepare` rebuilds the game image (`out/game/<APP_VER>/`, or `--out DIR`). Otherwise it
  is rebuilt only when the dump, the update or `scripts/` change, or when the image was made from
  another dump or update (`source.txt` in it names them).
- Game 1.09: `--update DIR` (or `RNC_UPDATE_DIR`, or a `<dump>-patch` / `<dump>-UPDATE` folder next
  to the dump) is the update over the dump; `--update none` turns it off. See "Game versions".
- Saves go to `user/` (`--user DIR`). Shader caches go to one folder per PC,
  `%LOCALAPPDATA%\rnc-pc`, which installed copies of the game share
  (`RNC_GPU_USER_DIR` moves it).
- Shader prebuild: for every shader permutation it builds, the cache also saves a `.rec` record of
  what translating it again needs (user data, resource descriptors, the parsed vertex fetch
  layout; no shader code). `python tools/rnc_pipeline_list.py` merges a cache's records and
  pipeline keys into `assets/pipelines/CUSA01047.bin` (game 1.09: its own cache and
  `CUSA01047-01.09.bin`, `--version 01.09`; its shaders all differ), which releases ship; play more of the game
  and run it again to grow the list. At the first start of a cache the game finds those shaders in
  the player's dump by hash, builds them behind a "Building shaders" bar and loads their pipelines
  on up to 6 threads (`RNC_PARALLEL_WARMUP=0`: one)
  (`prebuild_shaders` in `settings.ini`; `gpu/shadps4/video_core/renderer_vulkan/rnc_prebuild.cpp`).
  `RNC_PIPELINE_LIST` names another list.
- Level sections of the pipeline list: a list (version 2, zlib body) has section 0, built at the
  first start (menus, the hero, weapons and gadgets: what every planet draws), and one section per
  LevelEnum (4 Aridia, 6 Rilgar, ...). `--level N` merges a cache into section N; `--merge LIST`
  merges another list (version 1 too); `--report ZIP...` merges the caches F8 bug reports carry
  (`shaders/<serial>/` in each zip; section 0 unless `--level`); `--rebuild DIR` makes the shipped
  list again from its own section 0, `DIR/common.bin` (into section 0) and `DIR/L<n>.bin` (section
  n), then moves the keys more than half the levels share to section 0 (run it again as DIR grows:
  same input, same list; other files in DIR are not read).
  Each harvest numbers permutations by first use: the tool gives a clashing one a free index within
  its section, and the runner matches a record to the cache's permutation by what it translates to
  (the specialization), so sections built at different times share one numbering. A program the
  cache lacks is built whole, from every record of it in the list; one the cache has is never
  extended (the game numbers its new permutations). `src/runtime_levels.c` follows the game's
  loads (the mode "Loading" and RCPS4MacroSystem's current level, set at a load's start; Continue,
  ship travel and restarts alike) and calls `rnc_gpu_level_load`: the level's section builds on
  worker threads, its pipeline keys go to the background warm-up, and a stub in the game mode switch
  keeps the "Gameplay" request pending (the loading screen stays up) until they are built, at most
  5 s. A marker blob per section (`prebuild_level<N>.pbs`) skips a level the cache has; log lines
  start with `Levels:` and `Shader prebuild: level N`.
- Deduping a list before it ships: harvest runs record one translation many times over (each run
  its own V# addresses and user data; about 11 records per distinct shader after a full harvest),
  and the runner translates every one of them only to find they match. A run with
  `RNC_PIPELINE_LIST=FILE RNC_PREBUILD_CLASSES=CLASSES` translates every record of FILE from the
  dump as a first start would, writes CLASSES (each record's translation, each key's cache name)
  and leaves the cache alone; `python tools/rnc_pipeline_list.py --dedupe CLASSES --out FILE`
  then keeps one record per translation and one key per name in each section. The classes belong
  to that file: dedupe again after each `--rebuild` or `--merge`.
- Every `settings.ini` key has an environment variable that overrides it (named in
  `settings.example.ini`). The file is `RNC_CONFIG` (the launcher: `settings.ini` in the
  save folder; `run.py`: `user/settings.ini`), read from `RNC_CONFIG_DEFAULT` (the one next to
  the exe, or this checkout's) until it exists. The game reads it once at start and writes it to
  copy the default there when it is missing, and when a row of the in-game VIDEO or GRAPHICS
  OPTIONS page changes (that key's lines only).
- `RNC_VERBOSE=1` logs every routine event (threads, semaphores, memory maps, module
  loads and lookups). `run.py` and the debug package's `diagnose/start.bat` turn it on; an installed
  release leaves it off, so its log holds faults, stops, errors and the end-of-run summary.
- Occlusion queries (the glows, flares and light shafts the game tests against depth) are counted
  on the GPU and written back once it is done (`rnc_occlusion.cpp`).
  `RNC_OCCLUSION=2` writes the query's previous count at once instead (no wait, 1-3 frames late);
  `RNC_OCCLUSION=0` restores shadPS4's fake (every query visible). The start log names the mode.
- Hang dump: once a frame has been shown, a picture held for `RNC_HANG_DUMP` seconds
  (default 20, `0` turns it off) logs every thread's name, CPU time and frames (`Hang:` lines, guest
  offsets and host module offsets, innermost first), once until frames move again. The `--timeout`
  watchdog prints the same thread list before it ends a run. Each thread's stack is copied while
  it is suspended and walked on the copy (a running thread's live stack changes under the walk and
  once made the watchdog fault in ntdll); a read that faults anyway ends that thread's walk.


## Game versions

Two builds are supported: **1.00** (the dump) and **1.09** (the dump with its update over it, the
PS4's merged `/app0`). The update holds only what changed (eboot, `sce_sys`, `libc.prx`,
`libSceFios2.prx`, the new `libSceNpToolkit.prx`, archives `p000035`..`p000048` and a new
`asset_archive/toc`); `scripts/rnc_game.py` (`GameFiles`, `Assets`) gives the setup scripts the
merged view, and `src/runtime_file.c` gives it to the game (`--app0-update`: a path the update has
is opened there, directory listings merge, the update's names first). Assets are named by the
dump's `layout.csv` and located by the update's toc, so button prompts, UI movies and the shader
prebuild read the 1.09 archives. A dump with the update merged into its own folder (no separate
update) has that toc too: the shader prebuild follows it when it has moved the materialgraphs off
their `layout.csv` places (`RncDumpShaders::FindShaders`).

The runner identifies the build from the eboot's SHA-256 (in `analysis.json`) and `APP_VER`, and
logs both at start (`Game: CUSA01047 version 01.09, eboot sha256 ...`). Every place it patches is a
site in `src/runtime_sites.c`: per build an address and a byte pattern (wildcards, marks for where
the patch writes, rel32 operands whose targets the patch uses), checked before anything is
written. An exact build uses its own variant at its address; another build gets the nearest
handling (1.01-1.08: 1.00's, after 1.09: 1.09's) and each site is searched for (one match only),
and a site that does not match turns off only its feature, with a log line naming it. The 1.00 to
1.09 site map is `src/runtime_sites.c`. `rnc-pc <boot-linked.bin> --check-sites`
prints every site of an image; `tests/test_versions.py` prepares both versions and expects all of
them (it needs the dump and the update).

1.09's shaders are all new: the upscaler keys on a pass table per build
(`gpu/shim/rnc_upscaler_math.h`), and its pipeline cache and list are its own
(`<serial>-01.09`).

## Development loop

1. `python run.py --timeout 20` and read the STOP line (name, caller offset, module).
2. Implement that function in the matching `src/runtime_*.c` export table (`{"name",function}`),
   following the PS4 contract. Return "not available" for services a PC does not have.
3. `bash build.sh`, run again.

When an import shows up as a bare NID, add candidate names to `tools/ps4_names.txt` and run
`python tools/name_imports.py out/game/<APP_VER> --write`. It hashes every candidate (and every name the
runtime already implements) and appends the matches to `src/import_names.inc`.

## Release folder and setup

`rnc-pc-setup.exe` (`setup/`) runs `prepare/run.py prepare` into `game/` beside it, rewrites the
game's instructions for this CPU if needed, writes `settings.ini` from the template when there is
none, sets its `skip_opening` line from the window's checkbox (in the save folder's `settings.ini`
too, when there is one, since the game reads that one first), and writes `paths.ini` with the game
and save folders and, when one is chosen, `dlc=`: an extra folder of add-ons. The launcher passes it
as `--dlc` (`RNC_DLC_DIR` overrides it), and `src/runtime_content.c` lists the folders in
`<save>/addcont/` and then those in the extra folder (its `<TITLE_ID>/` subfolder when it has one, as
shadPS4's `addcont` does) whose label the save folder lacks. The game folder is never an add-on: when
it is the extra folder (DLC kept inside the dump), its own `sce_module` and `sce_sys` are
skipped. No release contains a save folder, so
unpacking a newer release over the folder keeps it. After that, the game asks for the setup once
more, because `game/` was prepared for another `release.txt`. The command line does the same as the
window: `rnc-pc-setup.exe --help`. Linux's `rnc-pc-setup` (`setup/main_linux.cpp`) shows the same
window, drawn with Dear ImGui on SDL3's renderer and the overlay's embedded font, and asks in the
terminal when no display opens.

Started with no arguments, `rnc-pc.exe` reads `paths.ini` and builds the command line
that `run.py` would pass (`src/launch.c`). Without a console its output goes to
`rnc-pc.log` in the save folder's `log/`. `--console` opens a console window instead.

Such a start also watches the game for a crash. The launcher starts the same command line again as
a child and waits for it: on Windows in a job that also takes in a restart's process
(`runtime_restart`) and ends the game if the launcher is killed, on Linux by `fork` (the child gets
`PR_SET_PDEATHSIG`). When the game ends with an exit code other than 0 (closing the window ends
with 0; Ctrl+C on Windows and SIGTERM or SIGINT on Linux are not reported), the launcher adds
`Launcher: the game ended with exit code ...` and what the code means to the log, copies the log to
`log/crash-<date>-<time>.log` (never deleted: players may delete them) and shows a message box
naming that file. This
also catches ends the runtime's fault handler never sees: fast fails (`0xc0000409`), `abort()`,
heap corruption, a driver ending the process. `RNC_CRASH_WATCH=0` turns the watch off; the
child runs with it set to 0.

F8 writes a bug report (`gpu/shim/rnc_report.cpp`): `reports/report-<date>-<time>.zip` in the save
folder, with the next game frame shown as `screenshot.jpg` (none when no frame comes within 3 s),
`savedata/`, `log/rnc-pc.log` and the three newest crash logs (a long log keeps its first eighth and
its end), `settings.ini`, and the shader cache's pipeline records as `shaders/<serial>/` (the
`.rec` and `.key` files of `cache/CUSA01047` or `cache/CUSA01047-01.09`; never the `.spv`, `.meta`
or other compiled shaders). The player's home folder in the text files becomes `~`, and the zip
stays under 24 MiB, below GitHub's 25 MB per attached file: over it, the zip is packed again with
shorter logs, then also without the records. A test boot asks for one with the pad file's `report`
token. To merge a report's records into a shipped pipeline list, unzip it and run
`python tools/rnc_pipeline_list.py --cache <unzipped>/shaders/CUSA01047-01.09 --version 01.09`
(game 1.00: `shaders/CUSA01047`, no `--version`).

Preparing the game needs Python 3.10 or newer, using only its standard library; releases bundle
python.org's embeddable Python in `prepare/python`. The CPU rewrite also needs `iced-x86`, which the
bundled Python lacks, but it only runs on CPUs that are missing an instruction set the game uses.
1.09's eboot also has five SSE4a `INSERTQ`s, which only AMD CPUs have (1.00 has none): four in
the CPU vertex skinning, one at 0x17f6455. The loader rewrites them on every CPU, before anything
else reads the code, into SSE4.1/AVX instructions of the same length that give the bits each site
goes on to use (`src/runtime_sse4a.c`, `tests/test_sse4a.c`), so an Intel CPU runs 1.09 and the
red-zone pass still decodes those functions.
The icon of both exes is `packaging/windows/rnc-pc.ico`. `tools/make_app_icon.py` builds it
from the logo without its plate, scaled to the icon's full width and made 1.35 times taller so the
wide letters fill more of the square:
`python tools/make_app_icon.py assets/logo/rnc-pc-logo.png --stretch 1.35 --preview sizes.png`
(the plate's margin and rim would only shrink the letters). On Linux the icon's 256-pixel frame is
`rnc-pc.png` beside the game (build.sh and the release write it): the window's icon, and the menu
entry's, which the desktop matches with the window through the app id `rnc-pc`.

## Controls and prompts, inside

Pad and keyboard mapping live in `src/runtime_pad.c`. `pad_map` / `key_map` (or
`RNC_PAD_MAP` / `RNC_KEY_MAP`) take SDL's key names, `Mouse Left/Right/Middle/X1/X2`
and SDL's gamepad button names (`a`, `b`, `x`, `y`, `back`, `leftshoulder`, ...); stick directions
are `lstick_up` ... `rstick_right` (keyboard only). `pad_map=touchpad=back,touchpad=misc1` adds Share
to the touchpad. `menu_select` (keyboard only, Mouse Left by default) is Cross while a menu has the
input: `rnc_pad_menu_install` finds the game's mode name and state stack (byte-checked; on other code
it prints one line and the click stays R2). `rnc-pc --gamepad` prints the connected pad and its face-button labels.

The game's in-text button glyphs are 21 small BC7 textures (`ui\textures\buttons\ps4\key_0..20`,
loaded at boot and kept resident). `run.py prepare` writes the Xbox and keyboard sets
(`assets/prompts/`, drawn by `tools/encode_prompts.py`) as they land in guest memory
(`scripts/prompts.py`), and `src/runtime_prompts.c` finds the loaded glyphs in resident guest pages
and rewrites them for the device in use (`button_icons`, or `RNC_BUTTON_ICONS`; `auto` by default).
Most menu and HUD hints are vector shapes in 14 of the game's Scaleform movies, not these textures:
`scripts/rnc_prompt_movies.py` redraws them for Xbox pads and the keyboard and puts every set in one
movie (group `prompts` of `rnc_ui_movies.py`). Each glyph becomes a sprite with one frame per set,
whose AS3 class shows the frame of the set `rnc_prompts_set()` names: the movie asks through
ExternalInterface (`rncPromptSet`, answered by the Display page's hook) at most every 100 ms while a
glyph is on the stage, so a hint switches while it shows.

`scripts/rnc_ui_movies.py` rewrites Scaleform movies from the asset archive at their exact size
(so far the pause menu's level map, which then pans and zooms on elapsed time at frame rates other
than 30), and `src/runtime_ui_movies.c` serves them over the archive's byte range once an FNV-1a
check shows the dump still holds the original.

Ratchet & Clank is locked to 30 FPS on a PS4. `frame_rate` (`src/runtime_frame_rate.c`) patches the
renderer's pacer, the engine clock's step floor, the nominal frame time and the UI tick (sites in
`src/runtime_sites.c`) for 60 or more, holds 30 while a Bink cutscene's planes are copied, and
lets the UI capture its movies every frame.

Ratchet & Clank's own patches are the sites in `src/runtime_sites.c` (see "Game versions").
`skip_opening` (the setup's checkbox) needs no patch: `src/runtime_skip_opening.c` serves
`/app0/commandline.txt` with the game's `-legal` switch blanked out (a same-size file overlay),
and without it the front end opens straight at the main menu, on both versions.

The main menu's last entry, QUIT GAME, is the runner's: `scripts/rnc_main_menu.py` rewrites
`ui\export\lobby\main.gfx` (class `lobby.menus::MainMenu`). The movie builds its list in AS3
(`ShowGameTypeSelection`: CONTINUE, NEW GAME, CHALLENGE MODE as `{label, available, enum}`, enum 0 to
2; its list has a fourth item slot the game never uses). The rewrite adds the entry with enum 200,
labelled by `rncExitText(0)`, just before `SetMainMenuListData`, so the difficulty and controls lists
of a new game never get it. `ButtonA` first asks `rncExitPressed`: with the entry selected it shows
the game's OK / Cancel alert, and the game's own switch never sees enum 200. On OK the callback calls
`rncExitGame`. These calls reach the Display page's ExternalInterface hook, which hands them to
`src/runtime_exit_game.c`. That file gives the texts (the game's `HUD_PAUSE_MENU_FRONTEND` and
`UI_CONFIRM_QUIT_TITLE` where its localization has them, the runner's own message in the five
languages) and ends the runner with `rnc_gpu_request_quit()`, the window-close path (exit code 0).
Without the hook the label call gives nothing, and the menu is the game's own. The main menu is also
a button-prompt movie: the prompt rewrite takes the entry in the same ABC
(`rewrite_prompts(..., abc_edit=...)`), so the one main menu movie has both, whatever `button_icons`
is.

The game's own graphics options (`motion_blur` ... `shadow_quality`; `src/runtime_graphics.c`) need
no shader work: the renderer's per-view post
settings builder zeroes an effect when a byte of the game's debug render struct is set (bloom,
vignette, depth of field, film grain, ambient occlusion), `RenderSettings.MotionBlurEnable` turns
motion blur off, and a dword of the same struct overrides the tone curve (contrast). Both are found
through the builder's own code (site `post effect switches`), and the runner writes those bytes
only for options set off, from the game's first flip on (`rnc_gpu_set_flip_hook`), checking them
again each frame. Ambient occlusion off also returns from the SSAO pass at its first byte; the field
of view turns SetFOV's 0.001 clamp into a multiply by a scale in the page after the image (100 % is
the game's bytes); shadow quality rewrites the renderer's largest shadow map size before the start
and, live, the frame's shadow atlas reset goes through a 10-byte stub in the reset's padding that
first stores the size the settings ask for (a dword in that page) as the atlas's largest, so the
next frame repacks the whole atlas at the new size. Code changes while the game runs are single stores (1 byte, or 8 within a cache line) with the page
writable for that moment. The GRAPHICS OPTIONS page applies a live row with `RncSettings::Parse`
into `Get()` and `rnc_graphics_apply()`, and hides a row whose `rnc_graphics_available()` is 0
(`gpu/rnc_gpu.h`). Each on/off mix of the post effects is another tone-map shader variant, built
the first time it is shown; the shipped pipeline lists have the mixes recorded at the Veldin start
(vignette forced on with gdb, since that atmosphere has none), so the prebuild builds them.

The VIDEO and GRAPHICS OPTIONS pages of the game's Options menu:
`scripts/rnc_options_page.py` rewrites the Options movie (group
`display_page`) to fill the game's empty VIDEO category and add a GRAPHICS one after it (the movie's
categories come from a Dictionary, so `rncOrder` puts GRAPHICS after VIDEO); the movie's
ExternalInterface calls reach `src/runtime_display_page.c`, which asks
`gpu/shim/rnc_display_page.cpp` for the rows. A row is a settings.ini key; the page writes changed
keys only (`RncSettings::SaveKeys`), applies live rows at once, and after a next-start row the game's
OK alert says so. The game's list has no header rows, so GRAPHICS' sections are only its order.
The same rows also go on the game's own pages: camera speed on CONTROL, TEXT LANGUAGE and VOICE
LANGUAGE on GAME OPTIONS (after the game's rows, which its code sets by index; DIFFICULTY's
description moves above the rows with theirs). They list the text and voice languages the copy has
(`gpu/shim/rnc_languages.cpp` reads the toc at start; `src/runtime_language.c` lets the text through
the game's region check, in both the North American and the European branch that `-sku` in
`commandline.txt` picks, and, for chosen voices, rewrites its voice table). A voice archive counts
only when it holds audio: a PS4 installs the dubs of its own language, and a dump has the others as
one 1 MiB block of filler repeated (`RncLanguages::Installed` compares the start with the data 1 MiB
on), which would play silent gameplay dialogue.

Mouse look turns the camera itself, not the stick (`src/runtime_controls.c`, fed by
`mouse_look` in `src/runtime_pad.c`): a stick only sets a turn speed, which R&C's camera reaches with
its own acceleration and caps, so a mouse turned into stick tilt never maps distance to angle. The
hero camera (the camera of play, of the L2 strafe/aim and the hero's other stick configs) is patched
at two sites, byte-checked per build: its turn (`(camera, dt)`, yaw `+0x29c` and pitch `+0x2a0` in
radians) gets the mouse's angle added (0.1 degree a pixel at `mouse_sensitivity` 100, the game's
invert options applied, the pitch held in the camera's limits) just before the game adds its own
`dt x speed`; and its takeover call (vtable `+0xc0`, where a behaviour such as the follow drives the
camera while the hero moves and the stick rests) sees the stick pushed the mouse's way while the
mouse moves, as the game does for a pushed stick. The stubs call into the runner (SysV, the stack
aligned) once per camera update; without mouse motion they write nothing, so a gamepad is
unchanged. While those calls keep coming, every pixel goes to the camera, at any speed and frame
rate; where they stop (menus, vehicles and other cameras) the pad thread turns the mouse's speed
into right-stick tilt as before.

In the weapon wheel (the game state kQuickSelect 10 on top) the mouse points instead
(`wheel_mouse` in `src/runtime_pad.c`): its motion moves a pointer from the wheel's centre, kept
within a reach of 120 pixels at `mouse_sensitivity` 100, and past a third of the reach the left
stick is held fully the pointer's way, so the game picks the slot as for a stick. Scroll notches
press L1 (up) and R1 (down) to turn the page. `mouse_weapon_wheel=0` in settings.ini
(`RNC_MOUSE_WEAPON_WHEEL`) turns it off; it is left out of the README's table on purpose.

Scripted input for automated runs: `RNC_PAD_FILE` (held buttons and stick values, re-read
when the file changes; in debug mode `set:key=value` sets a live setting as the VIDEO and GRAPHICS
pages would and `mouse=DX,DY[,SECONDS]` moves the mouse once per edit), `RNC_PAD_RECORD` (F9 records
the pad) and `RNC_PAD_REPLAY` (see `src/runtime_pad.c`).

## Layout

| Path | What it is |
|---|---|
| `src/` | Loader (`probe.c`), launcher (`launch.c`) and the HLE runtime (`runtime_*.c`) |
| `gpu/` | shadPS4 video core, the shim and overlay around it, CMake build |
| `scripts/` | Image preparation and linking (Python) |
| `setup/` | `rnc-pc-setup.exe`, which sets up a release folder from a player's dump |
| `packaging/windows/` | Manifest, resources and icon of the game exe; `diagnose/`, the debug package's glitch kit |
| `assets/prompts/` | Xbox and keyboard button prompt glyphs (`key_N.bc7` and preview PNGs, from `tools/encode_prompts.py`) |
| `assets/pipelines/` | Pipeline lists for the shader prebuild (`tools/rnc_pipeline_list.py`); other editions use CUSA01047's |
| `tools/` | `package.py` (the release), `name_imports.py` (names NIDs), `got_import.py` (names a GOT slot), `dis.py` / `xref.py` (disassembly and cross-references of the game image), `gdb/` and Frida tracing helpers |
| `tests/` | Python tests (`cd tests; python -m unittest`) and C/C++ test targets (`gpu/CMakeLists.txt`) |
| `docs/` | This guide and [building.md](building.md) |
