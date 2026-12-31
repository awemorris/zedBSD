#!/bin/sh
#
# Builds and runs the host test of rdpd's part of the clipboard, under ASan
# and UBSan.
#
#   sh tests/rdpd-clip-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdpd-clip-host-test.sh OUTDIR}
mkdir -p "$out/include"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto ssl; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

# The parts the test does not reach are dropped, or left without a body.
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -D_GNU_SOURCE -U_FORTIFY_SOURCE -no-pie \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	-I"$out/include" -I"$root" \
	-o "$out/rdpd-clip-host-test" \
	"$root/tests/rdpd-clip-host-test.c" \
	"$root/userland/desktop/rdpd/session.c" \
	"$root/userland/desktop/wayland/rdp-headless-proto.c"
timeout 60 "$out/rdpd-clip-host-test"
