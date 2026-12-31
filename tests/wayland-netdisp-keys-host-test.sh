#!/bin/sh
#
# Builds and runs the host test of the keyboard of an extended display.
#
#   sh tests/wayland-netdisp-keys-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: wayland-netdisp-keys-host-test.sh OUTDIR}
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
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -no-pie \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	-I"$out/include" -I"$root" -I"$desktop/wayland" -I"$desktop/libtruetype" \
	-o "$out/wayland-netdisp-keys-host-test" \
	"$root/tests/wayland-netdisp-keys-host-test.c" \
	"$desktop/wayland/input.c" "$desktop/wayland/rdp-headless-proto.c" -lpthread
timeout 60 "$out/wayland-netdisp-keys-host-test"
