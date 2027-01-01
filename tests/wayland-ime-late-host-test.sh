#!/bin/sh
# Builds and runs tests/wayland-ime-late-host-test.c (an input method's
# commit whose serial names a done from before the current text input's
# activation) with the compositor's text-input.c and input-method.c, under
# AddressSanitizer and UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: wayland-ime-late-host-test: PASS or FAIL.
#
#   sh tests/wayland-ime-late-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=wayland-ime-late-host-test
work=${1:-build/tmp/wayland-ime-late}
mkdir -p "$work"
# (Symbols of the compositor that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
	"tests/$name.c" userland/desktop/wayland/text-input.c userland/desktop/wayland/input-method.c \
	userland/desktop/wayland/client-units.c \
	-o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
