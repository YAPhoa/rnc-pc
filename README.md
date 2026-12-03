<p align="center">
  <img src="assets/logo/rnc-pc-logo.png" alt="Ratchet &amp; Clank on PC" width="360">
</p>

<h1 align="center">Ratchet &amp; Clank on PC</h1>

<p align="center">
  An unofficial native PC runner for the PS4 version of <b>Ratchet &amp; Clank</b> (2016).<br>
  <a href="https://ko-fi.com/yohialfredo">Support me on Ko-fi</a>
</p>

Runs the game's original code natively on Windows and Linux with a Vulkan renderer, keyboard/mouse
and gamepad controls, and PC display and graphics settings. **No game files are included.** You need
a decrypted dump of your own PS4 copy (version 1.00), and optionally its decrypted 1.09 update.

> [!NOTE]
> **Supported versions:** **1.00** and **1.09** (1.00 with its 1.09 update) are the only tested
> versions. Other versions still launch using the closest supported version's handling, with
> version-specific features turned off: see [Game versions](#game-versions).
>
> **Other regions:** Built and tested with the North American edition (`CUSA01047`). *In theory*,
> other regions should work too; as far as is known, the game code is the same. They haven't been
> tested yet, so if yours doesn't work, please open an issue.

## Features

- **PC display settings:** Windowed, borderless, or fullscreen at 1080p, 1440p, 4K, or custom
  resolutions.
- **Ultrawide:** 21:9 and 32:9 fill the screen with wider horizontal view; cutscene movies stay 16:9
  centered.
- **60+ FPS (experimental):** 30 FPS like the PS4, or up to 240 FPS.
- **Upscalers (experimental):** FSR 3.1, FSR 4, and DLSS/DLAA in place of the game's built-in
  anti-aliasing and upscaling.
- **Shader precompilation:** First launch builds shaders for the menus, Ratchet, weapons, and
  gadgets from your dump. Each planet's shaders compile during its loading screen the first time you
  visit (it may stay up a few seconds longer) so areas don't stutter or flicker while playing
  (`prebuild_shaders`).
- **Graphics options:** Added to the in-game Options menu: motion blur, depth of field, film grain,
  vignette, bloom, ambient occlusion, contrast, field of view, shadow quality, and texture
  filtering.
- **Keyboard, mouse, and controller:** PC controls with mouse look, Xbox-style controller mapping,
  DualSense support, and redrawn keyboard and Xbox button prompts.
- **Unlocked languages:** Use any subtitle or voice language your copy includes, and mix them
  freely.
- **Simple setup:** Point the installer at your dump and optionally add a desktop shortcut (Windows)
  or application menu entry (Linux).

## Download

There is no published release yet; build it from source ([Building from source](#building-from-source)).
Releases are packaged as:

- **Windows:** `rnc-pc-<version>-windows-x64.zip`
- **Linux:** `rnc-pc-<version>-linux-x64.tar.gz`

## Requirements

- **Windows:** Windows 10 or 11, 64-bit. Python and other required tools come bundled, so you don't
  need to install anything else.
- **Linux:** x86-64 with glibc 2.39 or newer (SteamOS 3.7, Ubuntu 24.04, Debian 13, Fedora 40+,
  Arch) and Python 3.10 or newer (`python3`, included on most distros) for setup.
- A CPU with AVX.
- A GPU with Vulkan 1.3 and an up-to-date driver (Mesa or NVIDIA on Linux).
- A decrypted dump of your own copy of the game (the folder with `eboot.bin`, `sce_module`,
  `sce_sys`, and `asset_archive`), and optionally its decrypted 1.09 update.

### Game versions

Two versions are supported and tested: **1.00** (base dump) and **1.09** (base dump with its 1.09
update). Every feature works on both.

Other versions still launch, but aren't tested: 1.01 to 1.08 use 1.00 handling, and anything newer
than 1.09 uses 1.09 handling. Features whose code differs in that version are turned off, and
version-specific errors aren't handled. Setup and the log print a one-line notice when this happens,
for example:
`Game 01.04: not 1.00 or 1.09; using 1.00 handling (features whose code differs are off; errors in this version are not handled)`

To play 1.09, leave the base dump untouched and place the decrypted update next to it with `-patch`
or `-UPDATE` appended to the folder name (for example `CUSA01047` and `CUSA01047-patch`). Setup
finds it automatically, or you can pick it manually as the **update folder**. The game loads update
files over the base dump just like a PS4, and you can still switch back to 1.00. A merged dump
(update copied over the base game) also works as the game folder alone, though it plays 1.09 only.

### Tested on

So far tested on two Linux desktops. That's well above what the game needs: it was made for a PS4,
so any reasonably recent AVX CPU and Vulkan 1.3 GPU should run it fine.

- **NVIDIA RTX GPU:** the main test machine.
- **AMD Radeon RX 9070 XT** (RDNA4, Mesa RADV 26.3, CachyOS, 4K display): **partially tested**,
  game version 1.00 only. Veldin plays at 30 and 60 FPS with FSR 3.1, FSR 4 and AMD FSR 4.1
  (including switching upscalers in-game). Other planets' shaders build without errors, but only
  Veldin has been played.

The Windows build, Intel GPUs, other AMD GPUs, lower-end machines, and the Steam Deck haven't been
tried yet. If you test on one, please report how it goes in an issue.

## Install and play

### Windows

1. Unzip the release anywhere, for example `C:\Games\rnc-pc`.
2. Run `rnc-pc-setup.exe`.
3. Select your **game folder** (the dump), your **update folder** if you play 1.09 (leave it blank
   to auto-find `<dump>-patch` next to the dump, or type `none` for 1.00), and a **save folder**
   (defaults to `save` inside the release folder).
4. Click **Install**. Setup prepares the game in a few seconds without modifying your dump, and
   offers a desktop shortcut.
5. Click **Play Game**. Next time, start `rnc-pc.exe` or use the shortcut.

### Linux

1. Extract the release anywhere writable, for example `~/Games/rnc-pc`:
   `tar -xzf rnc-pc-<version>-linux-x64.tar.gz -C ~/Games`
2. Run `rnc-pc-setup` (from your file manager or `./rnc-pc-setup`). It opens the same window as on
   Windows. With no display (e.g. over SSH) it prompts in the terminal instead, and it also accepts
   `--game <dump> [--update <folder>|--no-update] [--save <folder>]` on the command line.
3. Select your **game folder** and **save folder**, then click **Install**. Leave the update box
   blank to use `<dump>-patch` next to the dump (1.09), or type `none` for 1.00. Setup prepares the
   game in a few seconds and offers an entry in your application menu.
4. Click **Play Game**, or later launch it from your application menu or `./rnc-pc`.

On Steam Deck, run setup in Desktop Mode; the menu entry will then appear under *Add a Non-Steam
Game* in Steam.

### Setup notes

- **Skip intro:** Tick **Skip intro logos and opening movie** to boot straight to the main menu
  (skips the autosave notice and the Sony/Insomniac logos). To bring them back, untick it and run
  **Install** again, or set `skip_opening=0` in `settings.ini`.
- **Changing folders:** Re-run setup any time to change the game, update, or save folder. If you
  move your save folder, setup offers to copy your existing saves over.
- **Existing DLC folders:** If you already keep decrypted DLC elsewhere (for example in shadPS4's
  `addcont` folder, with the title folder like `CUSA01047` inside), pick it as the **extra DLC
  folder** in setup (or `--dlc <folder>` on the CLI) instead of copying it. The game only reads
  from it.
- **Shader caches:** Stored in `%LOCALAPPDATA%\rnc-pc` on Windows and `~/.cache/rnc-pc` on Linux.

### Updating

Extract the new release over your old folder, then run setup once more (the game will remind you).
Your folders, saves, and settings are kept.

Setup also remembers your folders in `%APPDATA%\rnc-pc\paths.ini` (Linux:
`~/.config/rnc-pc/paths.ini`), so extracting a new release into a fresh folder pre-fills them and
only needs **Install**. To override the save folder without running setup, set `RNC_SAVE_DIR`.

## Adding DLC

PS4 add-ons work from a decrypted dump of DLC you own. Put each add-on in its own folder under
`addcont` inside your save folder:

```
<save folder>/
  addcont/
    <label>/
      dlcparam.json
      ...
```

1. Close the game.
2. Create an `addcont` folder inside your save folder (by default `save` inside the release folder).
3. Copy each add-on into `addcont` as its own folder, with `dlcparam.json` directly inside. Name
   the folder after the add-on's label (the part of its content ID after the last `-`, up to 16
   characters).
4. Start the game; it picks up add-ons at boot.

To remove an add-on, delete its folder. Ratchet & Clank's add-ons haven't been tested with the
runner yet.

## Controls

The game sees one DualShock 4. Any gamepad works, mapped by button position: on an Xbox controller,
A B X Y map to Cross, Circle, Square, Triangle; LB/RB are L1/R1; LT/RT are L2/R2; Menu is Options;
and View clicks the touchpad. Keyboard and mouse work alongside a gamepad:

| Keys | PS4 | In-game |
|---|---|---|
| W A S D | left stick | move |
| mouse | right stick | camera |
| Space, Enter | Cross | jump |
| F | Square | wrench |
| E, middle mouse button | Triangle | weapon wheel |
| Q, Backspace | Circle | swingshot, back |
| left mouse button | R2 | fire |
| right mouse button | L2 | strafe, aim |
| Left Shift | L1 | jetpack |
| C | R1 | |
| V, mouse button 5 | R3 | |
| Z | L3 | |
| 1 2 3 4, arrow keys | d-pad | quick select, menus |
| Tab, M | touchpad click | map |
| Escape, P | Options | pause |

With `mouse_look=1` (default), click inside the window to capture the mouse and press Alt+Tab to
free it. During gameplay, strafing, and aiming, the mouse turns the camera directly like a PC game:
the same distance always gives the same turn regardless of speed or frame rate, with no stick
acceleration or turn-speed cap (`mouse_sensitivity=100` is 0.1 degrees per pixel; `200` doubles
it). The in-game INVERT CAMERA options still apply. In menus, vehicles, and other special cameras
where direct input isn't supported, the mouse tilts the right stick instead.

The game's built-in LOOK SENSITIVITY setting is unused, so the runner adds two sliders under
**Pause > Options > CONTROL** alongside invert and AUTO AIM (changes apply immediately):

| Setting | Values | What it does |
| --- | --- | --- |
| `camera_sensitivity` | `100` (default), `25` to `300` | Right-stick camera speed as a percentage of default (mouse uses `mouse_sensitivity`). Dead zones, response curve, and acceleration stay unchanged. |
| `camera_sensitivity_vertical` | `100` (default), `25` to `300` | Vertical speed as a percentage of `camera_sensitivity` (`100` keeps the default ratio). |

The game's built-in **AUTO AIM** (CONTROL page, on by default) toggles aim assist.

**QUIT GAME** at the bottom of the main menu asks for confirmation before closing. Alt+F4 closes
immediately. **F8** saves a bug report ([Issues and suggestions](#issues-and-suggestions)).

Keys use physical scan codes, so layouts match on AZERTY and QWERTZ keyboards. Remap bindings with
`key_map` and `pad_map` in `settings.ini`, e.g. `key_map=cross=G,cross=Mouse Left`: the first entry
for a button replaces its defaults, later entries add extras, and `=None` unbinds it. Camera
movement has no default keys since the mouse handles it; to add keys (e.g. I J K L), use
`key_map=rstick_up=I,rstick_down=K,rstick_left=J,rstick_right=L`.

On-screen button prompts automatically switch to the last device used: PlayStation prompts for
DualShock/DualSense, Xbox prompts for other gamepads, and key caps for keyboard. Set `button_icons`
in `settings.ini` to `ps4`, `xbox`, or `keyboard` to lock one set.

## Settings

Settings live in `settings.ini` inside your save folder, so they travel with your saves. Setup
writes a default `settings.ini` next to the game, and the game copies it into the save folder on
first launch if one isn't there yet. After that, the game only reads the copy in your save folder at
startup, so edit that file while the game is closed. Every option is documented in
[settings.example.ini](settings.example.ini).

Common settings are also available in-game under **Pause > Options**: **VIDEO OPTIONS** (window
mode, resolution, frame rate, upscaler, anti-aliasing, sharpness), **GRAPHICS OPTIONS** (effects,
shadows, texture filtering), camera sensitivity under **CONTROL OPTIONS**, and languages under
**GAME OPTIONS**. Changes made in-game are written straight to `settings.ini`.

**Output resolution** (`output_resolution`) defaults to `1080p`, matching the PS4. `1440p` and `4k`
render both the game and HUD at that resolution; `auto` picks the highest resolution that fits your
monitor, matching its aspect ratio on ultrawide displays. Custom sizes such as `3440x1440` also work
(from `1920x1080` up to 4K total pixels, max 5120 wide). Above 1080p uses roughly 900 MB more VRAM.
Changes apply on next launch. With an upscaler enabled, the game renders lower and upscales to this
size.

**Ultrawide:** Resolutions wider than 16:9 (21:9 like `2560x1080` or `3440x1440`, 32:9 like
`5120x1440`) fill the screen and expand the horizontal view while keeping the same vertical view as
16:9. Cutscene movies stay 16:9 centered with bars (black on the title screen, dark grey in-game),
and the HUD stays centered in 16:9. 16:10 resolutions like `2560x1600` also fill the screen with
extra vertical view, though menus are slightly cropped at the sides.

### Upscalers

`upscaler` replaces the game's anti-aliasing and upscaling with a temporal upscaler. It is
experimental, off by default, and switches immediately from **VIDEO OPTIONS** in-game.

| Value | What it runs |
| --- | --- |
| `fsr3` | AMD FSR 3.1 (bundled): works on any GPU. |
| `fsr4` | FSR 4 (`fsr4/` in the release). Needs int8, fp16, and integer dot product shader support. |
| `amdfsr4` | AMD FSR 4.1 via AMD's runtime (`amd_fsr/` in the release). AMD GPUs AMD's runtime offers FSR 4 on (RX 9000 with its FP8 network, RX 7000, RX 6000); checked with a test upscale at start. Tested on an RX 9070 XT only. |
| `dlss` | NVIDIA DLSS, or DLAA at native resolution (NVIDIA RTX). Not bundled: see [Adding DLSS](#adding-dlss). |
| `auto` | Uses DLSS if available, otherwise FSR 4, otherwise FSR 3.1. |

**VIDEO OPTIONS** lists only the upscalers that run on this PC (checked once at start). If an upscaler
in `settings.ini` doesn't run here, fails to start, or fails while running, the game falls back to
FSR 3.1 (`amdfsr4` to `fsr4` first, then FSR 3.1) and the menu shows the one in use. `auto` picks
only from those that run. `RNC_AMD_FSR_INT8=1` makes `amdfsr4` use AMD's INT8 network on an RX 9000.

`upscale_quality` sets the internal render scale: `quality` (1.5x), `balanced` (1.7x), `performance` (2x), `ultra_performance` (3x), or
`native` (anti-aliasing only: DLAA or FSR Native AA). Changes to `upscale_quality` apply on next
launch. `sharpness` (`0` = off, up to `10`) applies AMD RCAS sharpening without affecting the HUD.

On version 1.00, if you launch with the upscaler off, turning one on takes effect on next launch;
turning it off always applies immediately.

#### Adding DLSS

NVIDIA's DLSS binaries can't be redistributed in the release, so you need to add them yourself using
NVIDIA's DLSS SDK and a small bridge library built from this repo.

1. Download the **NVIDIA DLSS SDK** from [github.com/NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)
   and accept its license.
2. Check out this repo at the exact commit of your release (listed in `release.txt`), since the
   bridge must match the runner build.
3. Build `gpu/dlss_bridge` with CMake and Ninja (on Linux you'll also need a C++ compiler and Vulkan
   headers; on Windows use the MSYS2 CLANG64 toolchain from [docs/building.md](docs/building.md)):

   ```bash
   cmake -S gpu/dlss_bridge -B build-dlss -G Ninja -DCMAKE_BUILD_TYPE=Release -DDLSS_SDK_ROOT=<the SDK folder>
   ninja -C build-dlss
   ```
4. Copy two files next to `rnc-pc` (`rnc-pc.exe`):
   - **Linux:** `build-dlss/rnc_dlss.so` and the SDK's `lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.*`
   - **Windows:** `build-dlss/rnc_dlss.dll` and the SDK's `lib/Windows_x86_64/rel/nvngx_dlss.dll`
5. Pick DLSS in **VIDEO OPTIONS** (or set `upscaler=dlss`). If it fails to start, the game falls
   back to FSR 3.1 and logs the reason on the `DLSS:` lines in `rnc-pc.log`.

### Graphics options

Controls for the game's effects under **GRAPHICS OPTIONS** (works on both 1.00 and 1.09). Defaults
match the PS4 look, and changes apply immediately except where noted.

| Setting | Values | What it does |
| --- | --- | --- |
| `motion_blur`, `depth_of_field`, `film_grain`, `vignette`, `bloom`, `ambient_occlusion` | `1` (default), `0` | Disables the effect. Turning off bloom also removes lens flares; turning off ambient occlusion saves GPU work too. |
| `contrast` | `standard` (default), `high`, `low` | Tone curves (`standard` keeps each level's default). |
| `field_of_view` | `100` (default), `80` to `140` | Percentage of the default FOV, including cutscenes. |
| `shadow_quality` | `ps4` (default), `low`, `high` | Sharper or softer shadows. |
| `anisotropy` | `0` (default), `2` to `16` | Anisotropic texture filtering. Applies on next launch. |

### Advanced settings

Defaults aim for stability: 30 FPS like the PS4, VSync on, no tearing. Set these in `settings.ini`
(`frame_rate` is also in **VIDEO OPTIONS**).

| Setting | Values | What it does |
| --- | --- | --- |
| `frame_rate` | `30` (default) to `240` | Target frame rate. Above 30 is experimental: cutscene videos stay at 30, and some physics may still run fast ([Notes](#notes)). Above 60 also requires raising `fps_limit`. |
| `vsync` | `1` (default), `0` | Off shows the newest finished frame on each refresh: lower input lag, still no tearing. Some drivers (NVIDIA) cap this to 2x refresh rate. |
| `tearing` | `0` (default), `1` | With `vsync=0`, presents each frame immediately (Vulkan Immediate). Lowest latency, but can tear. |
| `fps_limit` | `0` (default), `30` to `240`, `unlimited` | `0` matches your display refresh rate. A number caps FPS (with `vsync=0`). |
| `frames_queued` | `1` (default), `2`, `0` | Frames the CPU can queue ahead of the GPU: `1` gives the lowest latency, higher values can smooth out a slow GPU (`0` = unbounded). |

## Languages

The runner unlocks all text and voice languages present in your copy, not just the subset the PS4
menu exposes for its region, and lets you set text and voices separately so you can mix them. By
default, text follows your OS language and voices follow the text language (falling back to
English).

**Where to change them:** In-game under **Pause > Options > GAME OPTIONS** (**TEXT LANGUAGE** and
**VOICE LANGUAGE**), or in `settings.ini` (in your save folder, while the game is closed) via
`language` and `voice_language` using codes like `fr`, `pt-br`, or `ja` (full list in
[settings.example.ini](settings.example.ini)). Changes apply on next launch.

**Available languages depend on your copy.** The game ships with text in the languages below, and
dubs in several of them (plus Arabic). The menus only list what your copy actually contains:

- English (US and UK), French
- Spanish (Spain and Latin America), Portuguese (Portugal and Brazil)
- German, Italian, Dutch
- Danish, Finnish, Norwegian, Swedish
- Polish, Russian, Turkish
- Japanese, Korean, Chinese (Simplified and Traditional)

For example, the North American edition (`CUSA01047`) includes text for all of these even though
its original menu only shows five. Some shipped translations have gaps (Korean and Simplified
Chinese are missing around 350 lines of character banter; Polish and Russian are missing 150 to
265), so those lines play without subtitles.

**Voice dubs:** Each region includes its own set of dubs (the North American edition has English,
French, Portuguese, Brazilian Portuguese, and Latin American Spanish). However, a PS4 usually only
downloads the dub matching the console's language; the other languages sit in the dump as silent
placeholder files. **VOICE LANGUAGE** only lists dubs with real audio. If `voice_language` is set to
a dub your copy doesn't have, it falls back to the text language's dub, then English, then any dub
available. If characters talk in cutscenes but stay silent during gameplay, that dub is missing from
your dump.

## Notes

- **Physics are tied to frame rate.** The game was built for 30 FPS and steps much of its physics
  and animation once per frame. The 60+ FPS mode fixes the cases found so far (such as enemy aim and
  camera shake), but some may still be left. If something moves too fast, too slow, or behaves
  strangely above 30 FPS, check whether it happens at 30 FPS too and open an issue.

## Issues and suggestions

Found a bug? **Press F8 right when it happens**, then open an issue and attach the zip.

F8 saves `reports/report-<date>-<time>.zip` in your save folder ("Bug report saved" pops up in the
corner). It includes what's needed to reproduce the issue:

- a screenshot;
- your saves (the game only saves at checkpoints and can't rewind a level, so hit F8 before reaching
  the next checkpoint);
- the current log, recent crash logs, and `settings.ini`.

It also records which shaders were compiled (no game code), which helps reduce first-visit stutter
in later releases. Your home directory name is replaced with `~` in logs, and the zip stays well
under GitHub's 25 MB upload limit so you can attach it directly. Feature suggestions are welcome in
issues too.

If the game crashes, it shows a message and saves the log as `log/crash-<date>-<time>.log` inside
your save folder. Start the game again and press F8 on the main menu to bundle that crash log with
your saves. If the screen freezes, wait about 30 seconds (after 20 seconds without a new frame, the
log dumps what every thread is doing), then press F8; the report will be written without a
screenshot, but with that log.

## Building from source

See [docs/building.md](docs/building.md) for the toolchain, building, tests, and packaging, and
[docs/development.md](docs/development.md) for how the runner works and how to contribute. Every
push is built and tested by GitHub Actions, and tagging a version publishes a release.

## Credits and license

GPL-2.0-or-later, see [LICENSE](LICENSE). The loader, runtime, and GPU shim are derived from SpartanPort by Felipe Prado and contributors (GPL-2.0). The
video core and parts of the runtime follow [shadPS4](https://github.com/shadps4-emu/shadPS4). FSR
3.1 is AMD's FidelityFX SDK (MIT). Ratchet & Clank is a trademark of Sony Interactive Entertainment
LLC; the game was developed by Insomniac Games. This project is not affiliated with or endorsed by
Sony Interactive Entertainment or Insomniac Games.
