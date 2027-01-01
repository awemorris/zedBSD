#!/bin/sh
# Checks how long Video Player's loop waits (vp_wait cut out of main.c) while
# its window is seen and while it is not, under ASan and UBSan.
# Last line: videoplayer-suspended-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-suspended-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videoplayer-suspended}
PLAYER=${PLAYER:-$ROOT/userland/desktop/videoplayer}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 1

# Cut the wait constants and vp_wait() out of main.c.
awk '
	/^#define[[:space:]]+VP_IDLE_MS[[:space:]]/ { print; next }
	/^#define[[:space:]]+VP_BAR_US[[:space:]]/ { print; next }
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++) {
			if (index(lines[i], "vp_wait(") == 1) {
				for (j = i - 1; j <= NR; j++) {
					print lines[j]
					if (lines[j] == "}")
						break
				}
				exit
			}
		}
	}' "$PLAYER/main.c" >"$WORK/vp-wait.inc"

if ! grep -q "VP_IDLE_MS" "$WORK/vp-wait.inc" ||
    ! grep -q "VP_BAR_US" "$WORK/vp-wait.inc" ||
    ! grep -q "vp_wait(" "$WORK/vp-wait.inc"; then
	echo "videoplayer-suspended-host-test: FAIL (extract)"
	exit 1
fi

if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" "$ROOT/tests/videoplayer-suspended-host-test.c" \
    -o "$WORK/test"; then
	echo "videoplayer-suspended-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
