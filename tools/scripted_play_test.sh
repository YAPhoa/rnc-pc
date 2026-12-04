#!/bin/bash
# Scripted play tests for the upscaler choice and image creation: each scenario boots the game
# from out/ with a fresh user folder, taps Cross into gameplay (RNC_PAD_FILE) and checks the log.
#
#   RNC_GAME_DIR=<dump> bash tools/scripted_play_test.sh [scenario...]
#
# Scenarios (default: all): fsr4 amdfsr4 switch unavail crashguard
#   fsr4        FSR 4 add-on from settings; images the driver refuses flags for are made without them
#   amdfsr4     AMD FSR 4.1 from settings upscales, no fallback
#   switch      switching FSR 4 -> AMD FSR 4.1 live in gameplay (debug mode's set: token)
#   unavail     amdfsr4 named in settings with out/amd_fsr/ gone (or never there, as on Windows
#               or a GPU other than AMD's): listed as not running, falls back
#   crashguard  a probe that crashes (an AMD runtime from before SPV_EXT_float8 support, given as
#               RNC_TEST_OLD_FFX=<libffx_vk_linux.so>) leaves its marker; the next start skips amdfsr4
# Env: RNC_TEST_SAVE=<save folder> copies its savedata/ and settings.ini (else settings.example.ini
# and a new game), TIMEOUT=<s> per boot (75), RNC_TEST_WORK=<dir> for runs (out/scripted-play).
# AMD FSR 4.1 scenarios need an AMD GPU with out/amd_fsr/ complete (AMD's DLLs: tools/fetch_amd_fsr.py).
# Linux, or Windows from Git Bash or an MSYS2 shell.
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
: "${RNC_GAME_DIR:?set RNC_GAME_DIR to the decrypted dump}"
export RNC_GAME_DIR RNC_GPU_LOG=${RNC_GPU_LOG:-"Render.Vulkan:info"}
WORK=${RNC_TEST_WORK:-$REPO/out/scripted-play}
# A run stopped inside [unavail] leaves out/amd_fsr.hidden: put it back (a rebuild's partial
# out/amd_fsr, without AMD's DLLs, makes way for it).
if [ -d "$REPO/out/amd_fsr.hidden" ]; then
    rm -rf "$REPO/out/amd_fsr" && mv "$REPO/out/amd_fsr.hidden" "$REPO/out/amd_fsr"
    echo "out/amd_fsr restored from an interrupted run"
fi
TIMEOUT=${TIMEOUT:-75}
# Windows' Python is python.exe (python3 is missing or the Store's stub there).
PYTHON=python3; python3 -c '' 2>/dev/null || PYTHON=python
# The shader cache folder run.py uses (shared_cache_dir).
case $(uname -s) in
MINGW*|MSYS*) CACHE=${RNC_GPU_USER_DIR:-${LOCALAPPDATA:-$HOME/AppData/Local}/rnc-pc} ;;
*) CACHE=${RNC_GPU_USER_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/rnc-pc} ;;
esac
mkdir -p "$WORK"
PASS=0; FAIL=0; FAILED=(); LOG=

setup_user() { # $1 dir, $2 upscaler
    rm -rf "$1"; mkdir -p "$1"
    local ini=$REPO/settings.example.ini
    if [ -n "${RNC_TEST_SAVE:-}" ]; then
        cp -r "$RNC_TEST_SAVE/savedata" "$1/" 2>/dev/null
        [ -f "$RNC_TEST_SAVE/settings.ini" ] && ini=$RNC_TEST_SAVE/settings.ini
    fi
    sed -e "s/^upscaler=.*/upscaler=$2/" -e 's/^skip_opening=.*/skip_opening=1/' "$ini" > "$1/settings.ini"
}
tap_cross() { # $1 pad file, $2 seconds
    local end=$((SECONDS+$2))
    while [ $SECONDS -lt $end ]; do echo cross > "$1"; sleep 0.3; : > "$1"; sleep 1.7; done
}
boot() { # $1 name, $2 user dir, $3 pad tokens once in gameplay ("" = none), $4 run.py args
    local pad=$WORK/$1.pad out=$WORK/$1.out
    : > "$pad"; rm -f "$WORK/$1.log"
    ( cd "$REPO" && RNC_PAD_FILE=$pad timeout $((TIMEOUT+60)) \
        "$PYTHON" run.py --user "$2" --timeout "$TIMEOUT" $4 > "$out" 2>&1 ) &
    local pid=$!
    tap_cross "$pad" 40
    if [ -n "$3" ]; then echo "$3" > "$pad"; sleep 1; : > "$pad"; fi
    wait $pid; echo $? > "$WORK/$1.exit"
    cat "$out" "$2"/log/rnc-pc.log > "$WORK/$1.log" 2>/dev/null
    LOG=$WORK/$1.log
}
check() { # $1 scenario, $2 description, $3 command (status 0 = pass)
    if eval "$3" >/dev/null 2>&1; then echo "  PASS  $2"; PASS=$((PASS+1))
    else echo "  FAIL  $2"; FAIL=$((FAIL+1)); FAILED+=("$1: $2"); fi
}
has()  { grep -qE "$1" "$LOG"; }
hasnt(){ ! grep -qE "$1" "$LOG"; }
played() { # $1 scenario: the start ran into gameplay cleanly
    check "$1" "no fault"                    "hasnt '^Fault:|Assertion failed'"
    check "$1" "reached gameplay"            "has 'Levels: .* shown after'"
    check "$1" "shader prebuild: none failed" "has 'Shader prebuild:.* (0 failed|cache complete)' && hasnt 'Shader prebuild:.* [1-9][0-9]* failed'"
    check "$1" "pipeline cache: none rejected" "hasnt 'Pipeline binary cache:.* [1-9][0-9]* rejected'"
    check "$1" "no refused image left unfixed" "hasnt 'image.cpp.*is not supported'"
    check "$1" "no AMD FSR shader failures"  "hasnt 'shader normalization failed'"
}
clear_marker() { find "$CACHE" -name amdfsr4-probe -delete 2>/dev/null; }

t_fsr4() {
    echo "[fsr4] FSR 4 add-on from settings"
    setup_user "$WORK/fsr4.user" fsr4; boot fsr4 "$WORK/fsr4.user" "" ""
    played fsr4
    check fsr4 "FSR 4 add-on upscales" "has 'FSR 4 add-on .*ready' && has 'upscaling the picture'"
    has 'driver refuses flags' && echo "  note  $(grep -m1 -oE 'image format .*created without them' "$LOG")"
}
t_amdfsr4() {
    echo "[amdfsr4] AMD FSR 4.1 from settings"
    setup_user "$WORK/amdfsr4.user" amdfsr4; boot amdfsr4 "$WORK/amdfsr4.user" "" ""
    played amdfsr4
    check amdfsr4 "listed as running"      "has 'runs on this PC:.*amdfsr4 yes'"
    check amdfsr4 "AMD FSR 4.1 started"    "has 'AMD FSR 4.1.*ready \\(upscaler=amdfsr4\\)'"
    check amdfsr4 "no fallback"            "hasnt 'falling back'"
    check amdfsr4 "upscales"               "has 'upscaling the picture'"
}
t_switch() {
    echo "[switch] FSR 4 -> AMD FSR 4.1 live in gameplay"
    setup_user "$WORK/switch.user" fsr4; boot switch "$WORK/switch.user" "set:upscaler=amdfsr4" "--debug"
    played switch
    check switch "switched to AMD FSR 4.1" "has 'switched from .* to AMD FSR 4.1'"
    check switch "keeps running after"     "awk '/switched from .* to AMD FSR 4.1/{s=1} s&&/upscaling the picture|Disk shaders|audio levels/{f=1} END{exit !f}' \"\$LOG\""
}
t_unavail() {
    echo "[unavail] amdfsr4 in settings, out/amd_fsr/ gone"
    local d=$REPO/out/amd_fsr
    if [ -d "$d" ]; then
        mv "$d" "$d.hidden"; trap 'mv "$d.hidden" "$d" 2>/dev/null' RETURN
        trap 'mv "$d.hidden" "$d" 2>/dev/null; exit 130' INT TERM
    else echo "  note  no $d to hide: amdfsr4 is unavailable here already"; fi
    setup_user "$WORK/unavail.user" amdfsr4; boot unavail "$WORK/unavail.user" "" ""
    played unavail
    check unavail "listed as not running"  "has 'runs on this PC:.*amdfsr4 no'"
    check unavail "falls back and upscales" "has '(FSR 4 add-on|FSR 3.1).*ready \\(upscaler=amdfsr4\\)' && has 'upscaling the picture'"
}
t_crashguard() {
    echo "[crashguard] a crashing probe is skipped at the next start"
    local lib=$REPO/out/amd_fsr/libffx_vk_linux.so
    [ -n "${RNC_TEST_OLD_FFX:-}" ] && [ -f "$lib" ] || { echo "  SKIP  set RNC_TEST_OLD_FFX"; return; }
    clear_marker; cp "$lib" "$lib.keep"; cp "$RNC_TEST_OLD_FFX" "$lib"
    trap 'mv "$lib.keep" "$lib" 2>/dev/null; clear_marker' RETURN
    setup_user "$WORK/crashguard.user" fsr4; boot crashguard1 "$WORK/crashguard.user" "" ""
    check crashguard "old runtime: the probe crashes (setup check)" "has '^Fault:'"
    check crashguard "its marker is left"   "find '$CACHE' -name amdfsr4-probe | grep -q ."
    mv "$lib.keep" "$lib"
    setup_user "$WORK/crashguard.user" fsr4; boot crashguard2 "$WORK/crashguard.user" "" ""
    played crashguard
    check crashguard "next start skips the probe" "has 'its check crashed the last start with this driver'"
    check crashguard "listed as not running"     "has 'runs on this PC:.*amdfsr4 no'"
    check crashguard "upscales on FSR 4"         "has 'FSR 4 add-on .*ready' && has 'upscaling the picture'"
}

for s in "${@:-fsr4 amdfsr4 switch unavail crashguard}"; do for t in $s; do "t_$t"; done; done
echo; echo "== $PASS passed, $FAIL failed"
for l in "${FAILED[@]}"; do echo "   FAIL $l"; done
[ $FAIL -eq 0 ]
