#!/bin/sh
# Run the achordion behavior tests on ZMK's native_posix_64 test board.
#
# Needs a west workspace for config/west.yml (zmk/, zephyr/, modules/), e.g. one made by a
# local firmware build. Easiest through the ZMK build image:
#
#   docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp \
#     -v <west workspace>:/ws -v "$PWD":/repo zmkfirmware/zmk-build-arm:stable \
#     /repo/tests/achordion/run.sh /ws [case ...]
#
# Each case directory holds native_posix_64.keymap (mock key events with timings) and
# keycode_events.snapshot (expected key reports). ACCEPT=1 overwrites the snapshots.
set -u

ws=$(realpath "${1:?usage: run.sh <west workspace> [case ...]}")
shift
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
build=${BUILD_DIR:-/tmp/achordion-tests}

cd "$ws" && west zephyr-export >/dev/null 2>&1

if [ $# -eq 0 ]; then
    set -- $(cd "$here" && ls -d [0-9]*/ | tr -d /)
fi

# A module with just the behavior: loading the whole repo would also bring the mona2 shield,
# whose nRF-only Kconfig symbols are errors on the native test board.
module="$build/module"
mkdir -p "$module/zephyr"
ln -sfn "$repo/dts" "$module/dts"
printf 'name: achordion-test\nbuild:\n  cmake: .\n  kconfig: Kconfig\n  settings:\n    dts_root: .\n' \
    >"$module/zephyr/module.yml"
printf 'source "%s/Kconfig"\n' "$repo" >"$module/Kconfig"
printf 'if(CONFIG_ZMK_BEHAVIOR_ACHORDION)\n  target_sources(app PRIVATE %s/src/behaviors/behavior_achordion.c)\nendif()\n' \
    "$repo" >"$module/CMakeLists.txt"

run_case() {
    case_name=$1
    out="$build/$case_name"
    if ! west build -s "$ws/zmk/app" -d "$out" -b native_posix_64 -p -- \
        -DCONFIG_ASSERT=y -DZMK_CONFIG="$here/$case_name" -DZMK_EXTRA_MODULES="$module" \
        -DEXTRA_CONF_FILE="$here/test.conf" >"$out.build.log" 2>&1; then
        echo "FAIL $case_name (build, see $out.build.log)"
        return 1
    fi
    "$out/zephyr/zmk.exe" >"$out.full.log" 2>&1
    sed -e 's/.*> //' "$out.full.log" | sed -n -f "$here/events.patterns" |
        sed -f "$here/keynames.sed" >"$out.events"
    if [ -n "${ACCEPT:-}" ]; then
        cp "$out.events" "$here/$case_name/keycode_events.snapshot"
    fi
    if diff -u "$here/$case_name/keycode_events.snapshot" "$out.events" >"$out.diff"; then
        echo "PASS $case_name"
    else
        echo "FAIL $case_name"
        cat "$out.diff"
        return 1
    fi
}

mkdir -p "$build"
failed=0
for c in "$@"; do
    run_case "$c" || failed=$((failed + 1))
done
echo "$failed failed of $#"
[ "$failed" -eq 0 ]
