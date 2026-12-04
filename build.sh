#!/usr/bin/env bash
# Builds out/rnc-pc and out/rnc-pc-setup (.exe on Windows): MSYS2 CLANG64 there,
# clang and the system libraries on Linux (packages in docs/building.md). The GPU library is static
# and CMake links the probe as well. --test also runs the runtime tests.
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    exe=.exe
    # The Windows counterparts of the POSIX calls (src/compat_win.h).
    compat=(src/compat_win.c -lbcrypt) net=(-lws2_32) memory=(-lonecore) cflags=() ;;
Linux)
    exe=''
    # -std=c11 hides POSIX from glibc's headers.
    compat=() net=() memory=() cflags=(-D_DEFAULT_SOURCE) ;;
*) echo 'Windows (Git Bash or an MSYS2 shell) or Linux only.' >&2; exit 1 ;;
esac
targets=(rnc-pc rnc-pc-setup)
# The FSR 3.1 upscaler library (third_party/fidelityfx), loaded at run time from out/; Windows uses
# AMD's signed DLL until a MinGW build of it is checked (gpu/CMakeLists.txt RNC_BUILD_FSR3).
lib_targets=() libs=()
# The FSR 4 add-on (gpu/fsr4_addon) goes to out/fsr4/; its model files come from
# tools/fetch_fsr4_models.py (not fetched here: no network in a build).
# Windows' FSR 3.1 is AMD's signed DLL (tools/fetch_fsr3_dll.py), not built here.
if [[ -z $exe ]]; then lib_targets=(amd_fidelityfx_vk rnc_fsr4) libs=(libamd_fidelityfx_vk.so fsr4/rnc_fsr4.so)
else lib_targets=(rnc_fsr4) libs=(fsr4/rnc_fsr4.dll); fi
cc=${CC:-clang} cxx=${CXX:-clang++}
for tool in "$cc" "$cxx" cmake ninja pkg-config; do
    command -v "$tool" >/dev/null || { echo "Need $tool (docs/building.md)." >&2; exit 1; }
done
if [[ ! -f gpu/third_party/imgui/imgui.h || ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
    git submodule update --init --recursive
fi
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" >/dev/null
# ffx-vk-linux (upscaler=amdfsr4, out/amd_fsr/) when CMake found its dependencies (libdrm); AMD's
# DLLs beside it come from tools/fetch_amd_fsr.py.
if [[ -z $exe ]] && ninja -C out/gpu -t targets all 2>/dev/null | grep -q '^ffx_vk_linux:'; then
    lib_targets+=(ffx_vk_linux) libs+=(amd_fsr/libffx_vk_linux.so)
fi
if ! ninja -C out/gpu "${targets[@]}" "${lib_targets[@]}" > out/gpu-build.log 2>&1; then
    sed '/^[[]/d' out/gpu-build.log | tail -40 >&2
    echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
for target in "${targets[@]}"; do cp "out/gpu/$target$exe" out/; done
for lib in "${libs[@]}"; do mkdir -p "out/$(dirname "$lib")"; cp "out/gpu/$lib" "out/$lib"; done
# The window icon on Linux (gpu/shim/window.cpp): the .ico's 256px PNG frame, as the release ships it.
if [[ -z $exe && ( ! -f out/rnc-pc.png || packaging/windows/rnc-pc.ico -nt out/rnc-pc.png ) ]]; then
    python3 - packaging/windows/rnc-pc.ico out/rnc-pc.png <<'PY' || echo 'No out/rnc-pc.png (window icon)' >&2
import struct, sys
data = open(sys.argv[1], 'rb').read()
for i in range(struct.unpack_from('<H', data, 4)[0]):
    width, _, _, _, _, _, length, offset = struct.unpack_from('<BBBBHHII', data, 6 + 16 * i)
    if (width or 256) == 256 and data[offset:offset + 8] == b'\x89PNG\r\n\x1a\n':
        open(sys.argv[2], 'wb').write(data[offset:offset + length])
        break
else:
    sys.exit(1)
PY
fi
if [[ -f out/fsr4/rnc_fsr4.so || -f out/fsr4/rnc_fsr4.dll ]]; then cp third_party/fsr-vulkan-fsr4/LICENSE.txt out/fsr4/LICENSE-FSR-Vulkan.txt; fi
if [[ -f out/amd_fsr/libffx_vk_linux.so ]]; then cp third_party/ffx-vk-linux/LICENSE out/amd_fsr/LICENSE-ffx-vk-linux.txt; fi
# The DLSS bridge (gpu/dlss_bridge, MIT) only when DLSS_SDK_ROOT names the NVIDIA DLSS SDK: it goes
# next to rnc-pc with NVIDIA's runtime from the SDK, in out/ only (never in the repository).
if [[ -n ${DLSS_SDK_ROOT:-} ]]; then
    cmake -S gpu/dlss_bridge -B out/dlss -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER="$cxx" \
        -DDLSS_SDK_ROOT="$DLSS_SDK_ROOT" >/dev/null
    if ! ninja -C out/dlss > out/dlss-build.log 2>&1; then
        sed '/^[[]/d' out/dlss-build.log | tail -40 >&2
        echo 'DLSS bridge build failed (full log: out/dlss-build.log)' >&2; exit 1
    fi
    if [[ -n $exe ]]; then
        cp out/dlss/rnc_dlss.dll "$DLSS_SDK_ROOT"/lib/Windows_x86_64/rel/nvngx_dlss.dll out/
    else
        cp out/dlss/rnc_dlss.so "$DLSS_SDK_ROOT"/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.* out/
    fi
fi
echo "Built ${targets[*]/%/$exe} in $PWD/out"
# The upscalers' downloads (no network here; docs/building.md "Upscalers"): on Windows, without
# FSR 3.1's DLL no upscaler runs from out/ (it is every upscaler's fallback); FSR 4 needs its models.
fetch=()
if [[ -n $exe && ! -f out/amd_fidelityfx_vk.dll ]]; then fetch+=(tools/fetch_fsr3_dll.py); fi
if [[ ! -f out/fsr4/fsr4_model_v07_i8_quality_initializers.bin ]]; then fetch+=(tools/fetch_fsr4_models.py); fi
if (( ${#fetch[@]} )); then
    echo 'Upscaler files missing from out/ (docs/building.md, Upscalers). Fetch them once:' >&2
    py=python3; [[ -n $exe ]] && py=python
    for script in "${fetch[@]}"; do echo "    $py $script" >&2; done
fi
if [[ ${1:-} == --test ]]; then
    # run_test <name> <source> [extra flags...]: builds out/<name>-test and runs it.
    run_test() {
        local name=$1 source=$2; shift 2
        "$cc" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${cflags[@]}" -I. -Isrc "$source" "$@" -o "out/$name-test$exe"
        "out/$name-test$exe"
    }
    run_test services tests/test_services.c "${compat[@]}"
    run_test savedata tests/test_savedata.c "${compat[@]}"
    run_test content tests/test_content.c "${compat[@]}"
    run_test eventflag tests/test_eventflag.c
    run_test cond tests/test_cond.c
    run_test threadcalls tests/test_threadcalls.c "${compat[@]}"
    run_test posixsem tests/test_posixsem.c
    run_test net tests/test_net.c "${compat[@]}" "${net[@]}"
    run_test kernel-files tests/test_kernel_files.c "${compat[@]}"
    run_test file-overlay tests/test_file_overlay.c "${compat[@]}"
    run_test app0-update tests/test_app0_update.c "${compat[@]}"
    run_test skip-opening tests/test_skip_opening.c "${compat[@]}" # rnc: settings.ini skip_opening
    run_test ui-movies tests/test_ui_movies.c "${compat[@]}"
    run_test prompts tests/test_prompts.c
    run_test sites tests/test_sites.c
    run_test frame-rate tests/test_frame_rate.c -lm
    run_test render-size tests/test_render_size.c
    run_test graphics tests/test_graphics.c # rnc: the game's own graphics options
    run_test controls tests/test_controls.c -lm # rnc: camera sensitivity and mouse look
    run_test levels tests/test_levels.c # rnc: the loading screen waits for a level's shaders
    run_test language tests/test_language.c # rnc: the game's choice takes the languages this copy runs
    run_test sse4a tests/test_sse4a.c # rnc: 1.09's AMD-only INSERTQs, rewritten
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -pthread -Igpu/shim tests/test_settings.cpp gpu/shim/rnc_settings.cpp \
        -o "out/settings-test$exe"
    "out/settings-test$exe"
    run_test display-page tests/test_display_page.c # rnc: the Options menu's Display page
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -pthread -Igpu/shim tests/test_display_page_model.cpp \
        gpu/shim/rnc_display_page.cpp gpu/shim/rnc_settings.cpp -o "out/display-page-model-test$exe"
    "out/display-page-model-test$exe"
    # miniz (the toc's zlib): the system's, else the copy CMake built for the GPU library.
    if pkg-config --exists miniz; then read -ra miniz <<< "$(pkg-config --cflags --libs miniz)"
    else miniz=(-Igpu/third_party/miniz -Iout/gpu/third_party/miniz out/gpu/third_party/miniz/libminiz.a); fi
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -pthread -Igpu/shim tests/test_dump_shaders.cpp "${miniz[@]}" \
        -o "out/dump-shaders-test$exe"
    "out/dump-shaders-test$exe"
    # rnc: the languages this copy runs, from its toc and archives (the dump too when RNC_GAME_DIR is set)
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -pthread -Igpu/shim tests/test_languages.cpp gpu/shim/rnc_languages.cpp \
        gpu/shim/rnc_settings.cpp "${miniz[@]}" -o "out/languages-test$exe"
    "out/languages-test$exe"
    # rnc: F8 bug reports (the zip's contents, the home folder redacted)
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -pthread -Igpu/shim tests/test_report.cpp gpu/shim/rnc_report.cpp \
        "${miniz[@]}" -o "out/report-test$exe"
    "out/report-test$exe"
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -Igpu/shim tests/test_upscaler.cpp -o "out/upscaler-test$exe"
    "out/upscaler-test$exe"
    "$cxx" -std=c++20 -O2 -g -Wall -Wextra -Werror -Igpu/shim tests/test_occlusion.cpp -o "out/occlusion-test$exe"
    "out/occlusion-test$exe" # rnc: guest occlusion queries
    run_test memory tests/test_memory.c "${compat[@]}" "${memory[@]}"
    run_test memory-read-backing tests/test_memory_read_backing.c "${compat[@]}" "${memory[@]}"
    ninja -C out/gpu pad-test >/dev/null
    "out/gpu/pad-test$exe"
    if [[ -n $exe ]]; then
        ninja -C out/gpu redzone-test >/dev/null
        out/gpu/redzone-test.exe
    fi
fi
