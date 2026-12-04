# Building from source

Everything builds on Windows 10/11 x64 with MSYS2's CLANG64 toolchain. The same steps run in CI
(`.github/workflows/build.yml`), so a green run there is a working recipe.

## 1. Toolchain

Install [MSYS2](https://www.msys2.org) to `C:\msys64` (`winget install MSYS2.MSYS2`; another place
works with `MSYS2_ROOT` set to it), open the **MSYS2 CLANG64** shell and install the toolchain and
libraries:

```bash
pacman -S --needed git patch \
  mingw-w64-clang-x86_64-{toolchain,cmake,ninja,pkgconf,python} \
  mingw-w64-clang-x86_64-{vulkan-headers,vulkan-loader,vulkan-memory-allocator,glslang} \
  mingw-w64-clang-x86_64-{sdl3,fmt,boost,robin-map,xxhash,ffmpeg,zydis} \
  mingw-w64-clang-x86_64-{spirv-tools,spirv-headers,spirv-cross}
```

You also need Python 3.10 or newer on Windows itself (python.org) for `run.py`, the tests and the
packaging, and [Git for Windows](https://git-scm.com) for Git Bash.

## 2. Source

```bash
git clone --recurse-submodules https://github.com/YAPhoa/rnc-pc.git rnc-pc
```

imgui, magic_enum, miniz, xbyak and LibAtrac9 are submodules; `build.sh` fetches them if the clone
was made without `--recurse-submodules`.

## 3. Build

From Git Bash (or the MSYS2 shell) at the repository root:

```bash
bash build.sh
```

It writes `out/rnc-pc.exe` (loader, runtime and GPU library in one exe) and
`out/rnc-pc-setup.exe`. Both are RelWithDebInfo builds: they carry their debug info (about
120 MB of the game exe) for debuggers and `llvm-addr2line`. A failed build prints its last lines;
the full log is `out/gpu-build.log`.

Tests:

```bash
bash build.sh --test
```

```bash
cd tests && python -m unittest discover -p "test_*.py"
```

Tests that need the game dump or `iced-x86` skip themselves when those are missing.

### Linux (not released yet)

On Linux x86-64 the same commands build `out/rnc-pc` (linked without PIE: host pointers
handed to the game must stay below 1 TiB) and `out/rnc-pc-setup`, and run the same tests.
On Ubuntu 24.04 (also in WSL), `packaging/linux/ci-deps.sh` installs the dependencies as root,
building Vulkan-Headers, VMA and SDL3, which 24.04 lacks or ships too old. Then:

```bash
CC=clang-18 CXX=clang++-18 bash build.sh --test
```

`python3 tools/package.py --zip` writes `out/<release>-linux-x64.tar.gz` (also `-symbols`, and
`-debug` with `--debug`): the game, the setup, the libraries they need in `lib/` less the host's
(glibc, libstdc++, Vulkan, X11/Wayland, audio) and `prepare/`. The setup runs the system's python3.

`packaging/linux/smoke-test.sh <unpacked release>` checks it as root on a fresh distro (libraries,
the setup on non-dumps, the start from `paths.ini`); the `linux-smoke` CI job runs it on Ubuntu
24.04, Debian 13, Fedora 42 and Arch.
In WSL the game runs on Mesa's software Vulkan (llvmpipe): slow, but enough for a boot check.

### Upscalers

**`build.sh` downloads nothing, so a fresh build has no upscaler that runs**: the start logs
`runs on this PC: fsr3 no, fsr4 no, ...`, and every `upscaler=` setting falls back to the game's
own anti-aliasing. `build.sh` names what is missing at the end. Fetch the files once into `out/`
(pinned, SHA-256 checked, never in the repository; `python3` on Linux):

```bash
python tools/fetch_fsr3_dll.py      # Windows only: FSR 3.1, the fallback of every other upscaler
python tools/fetch_fsr4_models.py   # both systems: FSR 4's model files
```

`tools/package.py` runs both itself, so a release always has FSR 3.1 and FSR 4, and CI fails a
release that lacks one.
- `upscaler=fsr3`: Linux builds the library (`third_party/fidelityfx`); Windows uses AMD's signed
  `amd_fidelityfx_vk.dll` (FidelityFX SDK v1.1.4) from `tools/fetch_fsr3_dll.py`.
- `upscaler=fsr4`: the add-on (`gpu/fsr4_addon`) builds into `out/fsr4/` on both systems; its model
  files come from `tools/fetch_fsr4_models.py`.
- `upscaler=amdfsr4` (AMD GPUs): AMD's FSR SDK 2.4.0 DLLs come from `tools/fetch_amd_fsr.py`, and
  `tools/package.py` fetches them into the release's `amd_fsr/`. On Linux, ffx-vk-linux
  (`third_party/ffx-vk-linux`) runs them; it builds into `out/gpu/amd_fsr/` when libdrm with
  libdrm_amdgpu, OpenSSL, SPIRV-Tools, SPIRV-Headers and `vk.xml` are found (Fedora:
  `libdrm-devel spirv-headers-devel`). SPIRV-Tools must be v2025.3 (Vulkan SDK 1.4.321) or newer
  for RX 9000 GPUs (FSR 4's FP8 shaders); CMake warns about an older one, and on Ubuntu 24.04
  `packaging/linux/ci-deps.sh` builds a newer one.
- `upscaler=dlss` (NVIDIA RTX): `DLSS_SDK_ROOT=<NVIDIA DLSS SDK> bash build.sh` also builds the MIT
  bridge `gpu/dlss_bridge` and copies it into `out/` with NVIDIA's runtime from the SDK
  (`nvngx_dlss.dll`, `libnvidia-ngx-dlss.so.*`). The SDK needs only `include/`, `LICENSE.txt` and
  `lib/Windows_x86_64/x64/nvsdk_ngx_s.lib` with `lib/Windows_x86_64/rel/nvngx_dlss.dll` (Linux:
  `lib/Linux_x86_64/libnvsdk_ngx.a` and `rel/libnvidia-ngx-dlss.so.*`) from github.com/NVIDIA/DLSS.
  On Windows, `gpu/dlss_bridge/rnc_msvc_crt.cpp` supplies the few MSVC runtime symbols NVIDIA's
  static library needs under MinGW. Nothing from the SDK is in the repository or a release; the
  README's "Adding DLSS" tells players how to build the bridge on its own and add it to a release.

## 4. Run from the source tree

Point `run.py` at your decrypted dump (PS4, version 1.00: `eboot.bin`, `sce_module`, `sce_sys`,
`asset_archive`) with `--game DIR` or `RNC_GAME_DIR`:

```bash
python run.py --game <dump> --timeout 20
```

For game 1.09, the decrypted update stays a folder of its own: next to the dump, named like it plus
`-patch` or `-UPDATE` (`CUSA01047-patch`), where `run.py` finds it, or named with `--update DIR` /
`RNC_UPDATE_DIR`. `--update none` plays the dump alone (1.00) although there is one.

`run.py` prepares `out/game/<APP_VER>/` (`out/game/01.00/`, `out/game/01.09/`: one image per
version) from the dump and update when needed and starts the game with the MSYS2 DLLs on `PATH`. [development.md](development.md) covers its other commands.

## 5. Package

There are two kinds of package. Both hold what a player needs without this repo or MSYS2: the game
and setup exes, the DLLs they load (found by walking their imports in `C:\msys64\clang64\bin`),
`prepare/` for the setup, a README and the license. Neither ever contains game files.

| | Release (for players) | Debug (for chasing a bug on someone's PC) |
|---|---|---|
| Command | `python tools/package.py --python <embed.zip> --zip` | `python tools/package.py --python <embed.zip> --zip --debug --out dist-debug` |
| Exes | debug info stripped (game exe ~7 MB) | as built, with debug info (~126 MB) |
| `diagnose/` | not included | glitch kit from `packaging/windows/diagnose` |
| Zip | `out/<release>-windows-x64.zip` | `out/<release>-windows-x64-debug.zip` |

`<embed.zip>` is the python.org "Windows embeddable package (64-bit)", e.g.
`https://www.python.org/ftp/python/3.15.1/python-3.15.1-embed-amd64.zip`; check its SHA-256
against the python.org release page. It becomes `prepare/python`, so players need no Python of
their own. Without `--python` the setup uses the player's Python 3.10+.

The folder (`dist/` by default, `--out DIR` otherwise) is also a working install: run its
`rnc-pc-setup.exe` once and it plays. Re-packaging into it keeps what the setup and the
diagnose kit wrote there (`game/`, `paths.ini`, `settings.ini`, captures, logs).

### Symbols for release crashes

A release `--zip` also writes `out/<release>-windows-x64-symbols.zip` (`-linux-x64-symbols.tar.gz` on
Linux) with the unstripped exes of that build.
It is not for players. A crash in a player's `rnc-pc.log` reads like
`rnc-pc.exe+0x1234ab`; resolve it with the symbols of the same release (the name is in the
player's `release.txt`), adding the image base 0x140000000:

```bash
llvm-addr2line -fCe rnc-pc.exe 0x1401234ab
```

### The debug kit

`diagnose/start.bat` starts the game with the frame capture, the renderer optimization toggles and
the cache reload armed (they stay idle until used) and logs to `diagnose/rnc-pc.log`. While a
glitch is on screen the player runs `1-capture.bat`, `2-optimizations-off.bat` and `3-reload.bat`,
then sends the `diagnose` folder. The debug README.txt tells them so.

## 6. CI and releases

Every push and pull request runs `.github/workflows/build.yml` on `windows-latest`: build, both test
suites, then both packages (the game's with the pinned embeddable Python). The `linux` and `linux-smoke` jobs do
the same for Linux on `ubuntu-24.04`. The release, debug and symbols archives
are the run's artifacts (Actions tab, kept 90 days). Pushing an annotated tag `v*` also publishes
the Windows zip and the Linux tarball as a GitHub release, named after the tag:

```bash
git tag -a v1.0.2 -m "v1.0.2"
```

```bash
git push origin v1.0.2
```

The archives' names end in the system and architecture (`-windows-x64.zip`, `-linux-x64.tar.gz`).
Launchers that install from GitHub releases pick a computer's file by its name: Quiver Launcher
(quiverlauncher.com) reads `windows`/`linux` and `x64` from it. Keep those words in any new name, and don't replace a file of a published release: Quiver pins each file's SHA-256 when
it first sees it and refuses a changed one (publish a new tag instead).
