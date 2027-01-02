#!/bin/sh
# Checks where Video Player puts a picture and its bar (vp_fit,
# vp_stage_height and vp_double_click cut out of main.c, with libkeiland's
# canvas) under ASan and UBSan.
# Last line: videoplayer-fit-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-fit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videoplayer-fit}
PLAYER=${PLAYER:-$ROOT/userland/desktop/videoplayer}
CC=${CC:-cc}
mkdir -p "$WORK/include" || exit 1

# The desktop's and Vulkan's headers without the rest of the target's C library.
for part in keiland vulkan vk_video truetype; do
	[ ! -d "$ROOT/include/libc/$part" ] || [ -e "$WORK/include/$part" ] || ln -s "$ROOT/include/libc/$part" "$WORK/include/$part"
done

# The constants, the player's record, and the functions that place the
# picture and the bar, cut out of main.c.
awk '
	/^#define[[:space:]]+VP_(BAR_HEIGHT|BAR_US|DOUBLE_US|DOUBLE_NEAR|RETIRED|MESSAGE_MAX)[[:space:]]/ { print; next }
	/^struct vp_player \{$/ { record = 1 }
	record { print }
	record && /^\};$/ { record = 0 }
	/^vp_(units|logical_size|bar_docked|bar_top|stage_height|bar_visible|fit|double_click)\($/ { print previous; body = 1 }
	body { print }
	body && /^}$/ { body = 0 }
	{ previous = $0 }
' "$PLAYER/main.c" >"$WORK/vp-fit.inc"

for name in vp_units vp_logical_size vp_bar_docked vp_bar_top vp_stage_height vp_bar_visible vp_fit vp_double_click; do
	if ! grep -q "^$name($" "$WORK/vp-fit.inc"; then
		echo "videoplayer-fit-host-test: FAIL (extract $name)"
		exit 1
	fi
done

if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$WORK/include" -I"$ROOT" -I"$ROOT/userland/desktop/libkeiland/ui" \
    "$ROOT/tests/videoplayer-fit-host-test.c" "$ROOT/userland/desktop/libkeiland/ui/canvas.c" \
    -lm -o "$WORK/test"; then
	echo "videoplayer-fit-host-test: FAIL (build)"
	exit 1
fi

timeout 300 "$WORK/test"
