#!/bin/sh
# Checks late software video decoding in libmedia's engine and Video Player's
# deblocking filter follower under ASan and UBSan.
# Last line: media-engine-late-host-test: PASS or FAIL.
#   sh tests/media-engine-late-host-test.sh [OUT]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
if [ $# -ge 1 ]; then
	case "$1" in
	/*) OUT=$1 ;;
	*) OUT=$PWD/$1 ;;
	esac
else
	OUT=$ROOT/build/tests
fi
CC=${CC:-cc}
mkdir -p "$OUT" "$ROOT/build/tmp" || exit 1
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR

# Extract Video Player's deblock timing constants, media_deblock_follow, and media_deblock_choose.
awk '
	/^#define[[:space:]]+MEDIA_(LATE|CALM|CALM_MAX|RELAPSE)_SECONDS[[:space:]]/ { print; next }
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++) {
			if (index(lines[i], "media_deblock_follow(") == 1 ||
			    index(lines[i], "media_deblock_choose(") == 1) {
				for (j = i - 1; j <= NR; j++) {
					print lines[j]
					if (lines[j] == "}")
						break
				}
				print ""
			}
		}
	}' "$ROOT/userland/desktop/videoplayer/media.c" >"$OUT/vp-deblock.inc"

if ! grep -q "MEDIA_LATE_SECONDS" "$OUT/vp-deblock.inc" ||
    ! grep -q "media_deblock_follow(" "$OUT/vp-deblock.inc" ||
    ! grep -q "media_deblock_choose(" "$OUT/vp-deblock.inc"; then
	echo "media-engine-late-host-test: FAIL (extract)"
	exit 1
fi

# Build the test harness directly against engine.c and media-os-posix.c with ASan and UBSan.
if ! "$CC" -std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -Wall -Wextra -Werror \
    -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$OUT" \
    "$ROOT/tests/media-engine-late-host-test.c" \
    "$ROOT/userland/desktop/libmedia/engine.c" \
    "$ROOT/userland/desktop/libmedia/media-os-posix.c" \
    -lpthread -ldl -lm \
    -o "$OUT/media-engine-late-host-test"; then
	echo "media-engine-late-host-test: FAIL (build)"
	exit 1
fi

UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
export UBSAN_OPTIONS
MEDIA_AV_TRACE=1
export MEDIA_AV_TRACE

status=0

# Batch 1: run the four 6-second real-time engine cases in parallel (at most 4 threads/processes).
for name in A B C D; do
	timeout 15 "$OUT/media-engine-late-host-test" "$name" "$OUT/case-$name.err" \
	    >"$OUT/case-$name.out" 2>"$OUT/case-$name.err" &
	eval "pid_$name=$!"
done
for name in A B C D; do
	eval "pid=\$pid_$name"
	wait "$pid" || status=1
done

# Batch 2: run the timestamp jump/clamp cases and Video Player unit check in parallel.
for name in E E2 vp; do
	timeout 15 "$OUT/media-engine-late-host-test" "$name" "$OUT/case-$name.err" \
	    >"$OUT/case-$name.out" 2>"$OUT/case-$name.err" &
	eval "pid_$name=$!"
done
for name in E E2 vp; do
	eval "pid=\$pid_$name"
	wait "$pid" || status=1
done

# Print every case's summary line in deterministic order and surface any non-trace stderr errors.
for name in A B C D E E2 vp; do
	cat "$OUT/case-$name.out"
	if grep -v '^MEDIA ' "$OUT/case-$name.err" | grep -q .; then
		echo "--- $name stderr ---"
		grep -v '^MEDIA ' "$OUT/case-$name.err"
		status=1
	fi
done

if [ "$status" -ne 0 ]; then
	echo "media-engine-late-host-test: FAIL"
	exit 1
fi
echo "media-engine-late-host-test: PASS"
exit 0
