#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop session's sound
# (rdp-audio.c) against stand-in playback streams of libkeiland.
#
#   sh tests/rdp-audio-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-audio-host-test.sh OUTDIR}
mkdir -p "$out/include"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
ln -sfn "$root/include/libc/keiland" "$out/include/keiland"
ln -sfn "$root/include/uapi" "$out/include/uapi"

# Built and run with the address and undefined checkers.
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined \
	-fno-sanitize-recover=all -I"$out/include" -I"$root" \
	-o "$out/rdp-audio-host-test" \
	"$root/userland/desktop/rdp/rdp-audio.c" "$root/tests/rdp-audio-host-test.c"
timeout 60 "$out/rdp-audio-host-test"
