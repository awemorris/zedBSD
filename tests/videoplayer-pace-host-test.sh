#!/bin/sh
# Checks the pace of Video Player's pictures in virtual time (tests/videoplayer-pace-host-test.c).
# Last line: videoplayer-pace-host-test: PASS or FAIL.
#   [PLAYER=dir of the player's sources] sh tests/videoplayer-pace-host-test.sh [WORK_DIR] [DECODE_US PRESENT_US CHUNK_US]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-build/tmp/videoplayer-pace}
player=${PLAYER:-userland/desktop/videoplayer}
mkdir -p "$work/include" || exit 1

# The desktop's and Vulkan's headers without the rest of the target's C library.
for part in keiland vulkan vk_video; do
	[ ! -d "include/libc/$part" ] || [ -e "$work/include/$part" ] || ln -s "$PWD/include/libc/$part" "$work/include/$part"
done

# The constants of the bar and the two rules about its frames, cut out of main.c.
awk '
	/^#define[[:space:]]+VP_(BAR_US|BAR_STEP_US|RIDE_AHEAD|RIDE_US)[[:space:]]/ { print; next }
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++) {
			if (index(lines[i], "vp_frame_due(") != 1 && index(lines[i], "vp_frame_rides(") != 1)
				continue
			for (j = i - 1; j <= NR; j++) {
				print lines[j]
				if (lines[j] == "}")
					break
			}
		}
	}' "$player/main.c" >"$work/vp-frame.inc"
grep -q "^vp_frame_due(" "$work/vp-frame.inc" && grep -q "^vp_frame_rides(" "$work/vp-frame.inc" ||
	{ echo "videoplayer-pace-host-test: FAIL (extract)"; exit 1; }

# The player's own media.c and audio.c with the test.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -Dclock_gettime=pace_clock_gettime -O1 -g -Wall -Wextra -Werror -I"$work" -I"$work/include" -I. \
    tests/videoplayer-pace-host-test.c "$player/media.c" "$player/audio.c" -o "$work/test" ||
	{ echo "videoplayer-pace-host-test: FAIL (build)"; exit 1; }
[ $# -gt 0 ] && shift
timeout 60 "$work/test" "$@"
