#!/bin/sh
# Builds and runs the app's tests on this machine (no console, no Docker): sh tests/run.sh
# Needs a C compiler and zlib; third_party/stb for the menu tests (git submodule update --init third_party/stb).
# Each test is a small program that prints what failed and where; this stops at the end with 1 if any did.
set -u
cd "$(dirname "$0")/.."
mkdir -p build/tests
CC=${CC:-cc}
FLAGS="-std=c17 -O1 -Wall -Wextra -D_DEFAULT_SOURCE -Iapp/src -Itests"
STUBS=dev/menu_preview/stubs
failed=0
check() {   # name, then the command that runs it
    name=$1
    shift
    echo "$name"
    "$@" || { failed=$((failed + 1)); echo "  ^ $name FAILED"; }
}
build() {   # output, sources and flags
    out=$1
    shift
    # shellcheck disable=SC2086
    $CC $FLAGS "$@" -o "build/tests/$out" || { failed=$((failed + 1)); echo "$out: DID NOT BUILD"; return 1; }
}

build test_rumble tests/test_rumble.c app/src/stream/rumble.c && check "rumble" build/tests/test_rumble
build test_release tests/test_release.c app/src/core/release.c && check "release (the updater's reading of GitHub)" build/tests/test_release
build test_config -I$STUBS tests/test_config.c app/src/core/config.c && check "config (moonlight.ini)" build/tests/test_config
# The menus, on the menu preview's stand-ins for the console.
if build test_menu -w -I$STUBS -Ithird_party/stb tests/test_menu.c app/src/ui/gfx.c app/src/ui/image.c \
    app/src/ui/theme.c app/src/ui/menu.c app/src/ui/icons.c app/src/ui/moon.c app/src/ui/ui.c app/src/ui/overlay.c -lz -lm; then
    for scenario in all_apps whats_new_turn_on whats_new_not_now whats_new_choose_not_now offer_only_once seen_already \
        update_ready_restart update_ready_later notices_off exit; do
        check "menu: $scenario" build/tests/test_menu $scenario
    done
fi
if [ $failed = 0 ]; then echo "all tests passed"; else echo "$failed FAILED"; exit 1; fi
