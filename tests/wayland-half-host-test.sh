#!/bin/sh
#
# Builds and runs the host test of the window keys' rules.
#
#   sh tests/wayland-half-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: wayland-half-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

desktop=$root/userland/desktop
"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-I"$root" -I"$desktop/wayland" \
	-o "$out/wayland-half-host-test" \
	"$root/tests/wayland-half-host-test.c" \
	"$desktop/wayland/half.c" "$desktop/wayland/arrange.c" "$desktop/wayland/plane.c"
timeout 60 "$out/wayland-half-host-test"
