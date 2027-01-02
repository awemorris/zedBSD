#!/bin/sh
# Checks Video Player's frame-due rule (vp_frame_due cut out of main.c) in
# virtual time, and how often and how much of the bar a frame of the window
# draws and copies (vp_draw_gpu cut out of main.c, over present.c with a
# Vulkan that only records), under ASan and UBSan.
# Last line: videoplayer-bar-frames-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-bar-frames-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videoplayer-bar-frames}
PLAYER=${PLAYER:-$ROOT/userland/desktop/videoplayer}
CC=${CC:-cc}
mkdir -p "$WORK/include" || exit 1

# The desktop's and Vulkan's headers without the rest of the target's C library.
for part in keiland vulkan vk_video; do
	[ ! -d "$ROOT/include/libc/$part" ] || [ -e "$WORK/include/$part" ] || ln -s "$ROOT/include/libc/$part" "$WORK/include/$part"
done

# The bar's constants, the player's record, the frame-due rule, and the
# frame's drawing with the bar's rules, cut out of main.c.
awk '
	/^#define[[:space:]]+VP_(BAR_HEIGHT|BAR_US|BAR_STEP_US|BAR_DOCK_STEP_US|RETIRED|MESSAGE_MAX)[[:space:]]/ { print; next }
	/^struct vp_player \{$/ { record = 1 }
	record { print }
	record && /^\};$/ { record = 0 }
	/^vp_(frame_due|draw_gpu|bar_docked|bar_step|bar_top|bar_visible)\($/ { print previous; body = 1 }
	body { print }
	body && /^}$/ { body = 0 }
	{ previous = $0 }
' "$PLAYER/main.c" >"$WORK/vp-frame-due.inc"

for name in vp_frame_due vp_draw_gpu vp_bar_docked vp_bar_step vp_bar_top vp_bar_visible; do
	if ! grep -q "^$name($" "$WORK/vp-frame-due.inc"; then
		echo "videoplayer-bar-frames-host-test: FAIL (extract $name)"
		exit 1
	fi
done

if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$WORK/include" -I"$ROOT" "$ROOT/tests/videoplayer-bar-frames-host-test.c" \
    "$PLAYER/present.c" -o "$WORK/test"; then
	echo "videoplayer-bar-frames-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
