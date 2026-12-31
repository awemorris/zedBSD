#!/bin/sh
#
# Builds and runs the host test for the librdp RemoteFX decoder.
#
#   sh tests/librdp-codec-rfx-host-test.sh [OUTDIR]
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/tmp/librdp-codec-rfx-host-test}
mkdir -p "$out"
out=$(cd "$out" && pwd)

# The test includes codec-rfx.c to reach its static entropy decoder.
"${HOST_CC:-cc}" -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root" \
	-o "$out/librdp-codec-rfx-host-test" \
	"$root/tests/librdp-codec-rfx-host-test.c"

timeout 60 "$out/librdp-codec-rfx-host-test"
