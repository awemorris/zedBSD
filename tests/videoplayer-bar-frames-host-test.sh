#!/bin/sh
# Checks Video Player's frame-due rule (vp_frame_due cut out of main.c)
# in virtual time under ASan and UBSan.
# Last line: videoplayer-bar-frames-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-bar-frames-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videoplayer-bar-frames}
PLAYER=${PLAYER:-$ROOT/userland/desktop/videoplayer}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 1

# Cut the bar timing constants and vp_frame_due() out of main.c.
awk '
	/^#define[[:space:]]+VP_BAR_US[[:space:]]/ { print; next }
	/^#define[[:space:]]+VP_BAR_STEP_US[[:space:]]/ { print; next }
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++) {
			if (index(lines[i], "vp_frame_due(") == 1) {
				for (j = i - 1; j <= NR; j++) {
					print lines[j]
					if (lines[j] == "}")
						break
				}
				exit
			}
		}
	}' "$PLAYER/main.c" >"$WORK/vp-frame-due.inc"

if ! grep -q "VP_BAR_US" "$WORK/vp-frame-due.inc" ||
    ! grep -q "VP_BAR_STEP_US" "$WORK/vp-frame-due.inc" ||
    ! grep -q "vp_frame_due(" "$WORK/vp-frame-due.inc"; then
	echo "videoplayer-bar-frames-host-test: FAIL (extract)"
	exit 1
fi

if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" "$ROOT/tests/videoplayer-bar-frames-host-test.c" \
    -o "$WORK/test"; then
	echo "videoplayer-bar-frames-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
