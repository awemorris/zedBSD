#!/bin/sh
# Builds and runs tests/settings-users-words-host-test.c under ASan and UBSan
# from the top of the tree.
#   sh tests/settings-users-words-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-users-words}
mkdir -p "$out"

SANITIZE=address,undefined sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "FAIL (build of Settings)"; exit 1; }
cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-users-words-host-test.c -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
# The PIN card's drawing calls go to the test, which keeps what was shown.
wrap=-Wl,--wrap=se_card_begin,--wrap=kl_text_draw_fit,--wrap=kl_text_draw,--wrap=se_button_width,--wrap=se_button_draw
wrap=$wrap,--wrap=se_dot_draw,--wrap=kl_canvas_line
$cc -fsanitize=address,undefined "$wrap" -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "FAIL (link)"; exit 1; }
timeout 300 "$out/test"
