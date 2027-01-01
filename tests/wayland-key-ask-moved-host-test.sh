#!/bin/sh
# Builds and runs tests/wayland-key-ask-moved-host-test.c (the security key's
# dialog waits again after its parts moved) with the compositor's
# key-ask-view.c, from the top of the tree.
# Last line: wayland-key-ask-moved-host-test: PASS or FAIL.
#   sh tests/wayland-key-ask-moved-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=wayland-key-ask-moved-host-test
work=${1:-build/tmp/wayland-key-ask-moved}
mkdir -p "$work"
# (Symbols of the compositor that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
	"tests/$name.c" -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
