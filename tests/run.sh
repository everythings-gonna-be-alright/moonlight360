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
quiet() {   # runs a test leaving out the app's own [I] and [E] log lines, keeping its result
    "$@" > build/tests/output.txt 2>&1
    result=$?
    grep -v '^\[[IEW]\]' build/tests/output.txt
    return $result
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
# The translations: every text the code marks has all three, each keeps its printf conversions (dev/lang/gen.py).
check "translations (app/lang/strings.json)" python3 dev/lang/gen.py --check
build test_lang tests/test_lang.c app/src/core/lang.c && check "language (the lookup)" build/tests/test_lang
# The updater over HTTPS, against tests/update_server.py on this machine in GitHub's place: needs libcurl (with
# OpenSSL), openssl and python3. Built with -DUPDATE_TESTING, which the console's build never has.
CURL_CONFIG=${CURL_CONFIG:-$(command -v curl-config || true)}
[ -x /opt/homebrew/opt/curl/bin/curl-config ] && CURL_CONFIG=${CURL_CONFIG_BREW:-/opt/homebrew/opt/curl/bin/curl-config}
M=third_party/mbedtls-xenon
if [ -n "$CURL_CONFIG" ] && command -v openssl >/dev/null && command -v python3 >/dev/null; then
    # shellcheck disable=SC2046
    if build test_update -DUPDATE_TESTING -Itests/stubs -I$M/include -I$M/tf-psa-crypto/include \
        -I$M/tf-psa-crypto/drivers/builtin/include $("$CURL_CONFIG" --cflags) tests/test_update.c app/src/core/update.c \
        app/src/core/release.c $M/library/sha256.c $M/library/platform_util.c $("$CURL_CONFIG" --libs) -lpthread; then
        server=build/tests/update_server
        rm -rf "${server:?}"
        python3 tests/update_server.py "$server" &
        server_pid=$!
        for _ in $(seq 1 100); do [ -f "$server/port" ] && break; sleep 0.1; done
        check "update (download, checks and install, against a local GitHub)" quiet build/tests/test_update "$server"
        kill $server_pid 2>/dev/null; wait $server_pid 2>/dev/null
    fi
else
    echo "update: SKIPPED (needs curl-config, openssl and python3)"
fi
# The menus, on the menu preview's stand-ins for the console.
if build test_menu -w -I$STUBS -Ithird_party/stb tests/test_menu.c app/src/ui/gfx.c app/src/ui/image.c \
    app/src/ui/theme.c app/src/ui/menu.c app/src/ui/icons.c app/src/ui/moon.c app/src/ui/ui.c app/src/ui/overlay.c app/src/ui/nowplaying.c app/src/core/config.c app/src/core/lang.c -lz -lm -lpthread; then
    for scenario in settings_sections all_apps whats_new_turn_on whats_new_not_now whats_new_choose_not_now offer_only_once seen_already \
        update_ready_restart update_ready_later notices_off switch_pc exit; do
        check "menu: $scenario" build/tests/test_menu $scenario
    done
fi
if [ $failed = 0 ]; then echo "all tests passed"; else echo "$failed FAILED"; exit 1; fi
