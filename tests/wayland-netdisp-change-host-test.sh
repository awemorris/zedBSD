#!/bin/sh
#
# Builds and runs the host test of which pictures an extended display sends.
#
#   sh tests/wayland-netdisp-change-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: wayland-netdisp-change-host-test.sh OUTDIR}
mkdir -p "$out/include/truetype" "$out/include/keiland"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/"
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/"
for name in crypto ssl vulkan; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"

# The parts the test does not reach are dropped, or left without a body.
desktop=$root/userland/desktop
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -U_FORTIFY_SOURCE -no-pie \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	-I"$out/include" -I"$root" -I"$desktop/wayland" -I"$desktop/libtruetype" \
	-o "$out/wayland-netdisp-change-host-test" \
	"$root/tests/wayland-netdisp-change-host-test.c" \
	"$desktop/wayland/remote-encoder.c" "$desktop/wayland/netdisp-send.c" \
	"$desktop/wayland/rdp-headless-proto.c" -lpthread
timeout 60 "$out/wayland-netdisp-change-host-test"
