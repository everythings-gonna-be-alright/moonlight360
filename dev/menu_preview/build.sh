#!/bin/sh
# Draws the app's menus into build/preview/*.png on a PC (see preview.c).
set -e
cd "$(dirname "$0")/../.."
mkdir -p build/preview
cc -std=c11 -O2 -Wall -Wno-unused-function -D_DEFAULT_SOURCE \
   -Idev/menu_preview/stubs -Iapp/src -Ithird_party/stb \
   dev/menu_preview/preview.c app/src/ui/gfx.c app/src/ui/image.c app/src/ui/theme.c app/src/ui/menu.c app/src/ui/icons.c app/src/ui/moon.c app/src/ui/ui.c app/src/ui/overlay.c app/src/ui/nowplaying.c app/src/core/config.c app/src/core/lang.c \
   -lz -lm -lpthread -o build/preview/menu_preview
build/preview/menu_preview build/preview "$@"
