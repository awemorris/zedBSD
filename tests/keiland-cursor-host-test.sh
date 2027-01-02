#!/bin/sh
# Builds and runs tests/keiland-cursor-host-test.c with the real libkeiland
# window.c and libwayland client library against a fake Wayland compositor
# over a socketpair, under ASan+UBSan and under TSan.
#
#   sh tests/keiland-cursor-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$PWD
name=keiland-cursor-host-test
out=${1:-build/tmp/keiland-cursor}
mkdir -p "$out/inc"

ln -sfn "$root/include/libc/wayland" "$out/inc/wayland"
ln -sfn "$root/include/libc/keiland" "$out/inc/keiland"
ln -sfn "$root/include/libc/vulkan" "$out/inc/vulkan"
for hdr in wayland-client.h wayland-client-core.h wayland-client-protocol.h wayland-util.h xdg-shell-client-protocol.h; do
	ln -sfn "$root/include/libc/wayland/$hdr" "$out/inc/$hdr"
done

wayland_sources="
	userland/desktop/libwayland/client.c
	userland/desktop/libwayland/proxy.c
	userland/desktop/libwayland/wire.c
	userland/desktop/libwayland/event.c
	userland/desktop/libwayland/protocol.c
	userland/desktop/libwayland/utility.c
	userland/desktop/libwayland/menu-protocol.c
	userland/desktop/libwayland/titlebar-protocol.c
	userland/desktop/libwayland/glass-protocol.c
	userland/desktop/libwayland/subsurface-protocol.c
	userland/desktop/libwayland/data-device-protocol.c
	userland/desktop/libwayland/primary-selection-protocol.c
	userland/desktop/libwayland/tablet-protocol.c
	userland/desktop/libwayland/touch-protocol.c
	userland/desktop/libwayland/text-input-protocol.c
	userland/desktop/libwayland/input-method-protocol.c
	userland/desktop/libwayland/virtual-keyboard-protocol.c
	userland/desktop/libwayland/ime-status-protocol.c
	userland/desktop/libwayland/keyboard-inset-protocol.c
	userland/desktop/libwayland/input-mode-protocol.c
	userland/desktop/libwayland/edit-protocol.c
	userland/desktop/libwayland/activation-protocol.c
	userland/desktop/libwayland/content-type-protocol.c
	userland/desktop/libwayland/cursor-shape-protocol.c
	userland/desktop/libwayland/theme-protocol.c
	userland/desktop/libwayland/game-protocol.c
	userland/desktop/libwayland/fractional-scale-protocol.c
	userland/desktop/libwayland/viewporter-protocol.c
"

common_flags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -I. -I$out/inc -Iuserland/desktop/libkeiland/ui"

${CC:-cc} $common_flags -fsanitize=address,undefined -fno-sanitize-recover=all \
	"tests/$name.c" userland/desktop/libkeiland/ui/window.c userland/desktop/libkeiland/ui/chrome-none.c $wayland_sources \
	-lm -ldl -o "$out/test-asan" > "$out/build-asan.log" 2>&1 || {
	cat "$out/build-asan.log"
	echo "$name: FAIL (asan build)"
	exit 1
}

timeout 60 "$out/test-asan" > "$out/run-asan.log" 2>&1 || {
	cat "$out/run-asan.log"
	echo "$name: FAIL (asan run)"
	exit 1
}

${CC:-cc} $common_flags -fsanitize=thread -fno-sanitize-recover=all \
	"tests/$name.c" userland/desktop/libkeiland/ui/window.c userland/desktop/libkeiland/ui/chrome-none.c $wayland_sources \
	-lm -ldl -o "$out/test-tsan" > "$out/build-tsan.log" 2>&1 || {
	cat "$out/build-tsan.log"
	echo "$name: FAIL (tsan build)"
	exit 1
}

timeout 60 "$out/test-tsan" > "$out/run-tsan.log" 2>&1 || {
	cat "$out/run-tsan.log"
	echo "$name: FAIL (tsan run)"
	exit 1
}

cat "$out/run-asan.log"
echo "$name: PASS"
