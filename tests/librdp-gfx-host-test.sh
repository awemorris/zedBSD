#!/bin/sh
#
# Builds and runs the host test of the RDP graphics pipeline (ZGFX
# decompressor, surfaces, bitmap cache, codec dispatch, frame compositing,
# resource limits, and corrupted-input fuzzing).
#
#   sh tests/librdp-gfx-host-test.sh [OUTDIR]
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/build/tmp/librdp-gfx-host-test"}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$root" \
	-o "$out/librdp-gfx-host-test" \
	"$root/tests/librdp-gfx-host-test.c" \
	"$root/userland/desktop/librdp/zgfx.c" \
	"$root/userland/desktop/librdp/gfx-surface.c"

status=0
timeout 60 "$out/librdp-gfx-host-test" > "$out/gfx.log" 2>&1 || status=$?
cat "$out/gfx.log"
if [ "$status" -ne 0 ]; then
	echo "librdp-gfx: FAIL (1): status $status"
	exit 1
fi
echo "librdp-gfx: PASS"
