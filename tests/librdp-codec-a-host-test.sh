#!/bin/sh
#
# Builds and runs the host test for the librdp Planar and NSCodec decoders.
#
#   sh tests/librdp-codec-a-host-test.sh [OUTDIR]
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/tmp/librdp-codec-a-host-test}
mkdir -p "$out"
out=$(cd "$out" && pwd)

"${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root" \
	-o "$out/librdp-codec-a-host-test" \
	"$root/tests/librdp-codec-a-host-test.c" \
	"$root/userland/desktop/librdp/codec-planar.c" \
	"$root/userland/desktop/librdp/codec-nsc.c"

timeout 60 "$out/librdp-codec-a-host-test"
