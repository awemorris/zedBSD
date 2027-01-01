#!/bin/sh
# Builds and runs tests/wayland-client-pressed-host-test.c (which input counts
# as the person's press in a client's windows) with the compositor's seat.c
# and key-ask.c, from the top of the tree.
# Last line: wayland-client-pressed-host-test: PASS or FAIL.
#   sh tests/wayland-client-pressed-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=wayland-client-pressed-host-test
work=${1:-build/tmp/wayland-client-pressed}
mkdir -p "$work"
# (Symbols of the compositor that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
	"tests/$name.c" userland/desktop/wayland/seat.c userland/desktop/wayland/key-ask.c userland/desktop/wayland/client-units.c \
	-o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
