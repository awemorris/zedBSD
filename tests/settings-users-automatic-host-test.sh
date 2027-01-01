#!/bin/sh
# Builds and runs tests/settings-users-automatic-host-test.c under ASan and
# UBSan from the top of the tree.
#   sh tests/settings-users-automatic-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-users-automatic}
mkdir -p "$out"

SANITIZE=address,undefined sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "FAIL (build of Settings)"; exit 1; }
cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-users-automatic-host-test.c -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
# The card's drawing calls go to the test, which keeps what was shown.
wrap=-Wl,--wrap=se_card_begin,--wrap=se_row_value,--wrap=se_button_draw,--wrap=kl_text_draw_fit
$cc -fsanitize=address,undefined "$wrap" -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "FAIL (link)"; exit 1; }
timeout 300 "$out/test"
