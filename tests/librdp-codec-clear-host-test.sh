#!/bin/sh
#
# Builds and runs the host test for the librdp ClearCodec decoder.
#
#   sh tests/librdp-codec-clear-host-test.sh [OUTDIR]
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/tmp/librdp-codec-clear-host-test}
mkdir -p "$out"
out=$(cd "$out" && pwd)

"${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root" \
	-o "$out/librdp-codec-clear-host-test" \
	"$root/tests/librdp-codec-clear-host-test.c" \
	"$root/userland/desktop/librdp/codec-clear.c" \
	"$root/userland/desktop/librdp/codec-nsc.c"

timeout 60 "$out/librdp-codec-clear-host-test"
