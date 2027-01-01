#!/bin/sh
# Builds and runs tests/wayland-keymap-file-host-test.c (the file the
# compositor hands its keymap in) with the compositor's keymap.c, from the top
# of the tree.
# Last line: wayland-keymap-file-host-test: PASS or FAIL.
#   sh tests/wayland-keymap-file-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=wayland-keymap-file-host-test
work=${1:-build/tmp/wayland-keymap-file}
mkdir -p "$work"
work=$(cd "$work" && pwd) || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. "tests/$name.c" "${KEYMAP_C:-userland/desktop/wayland/keymap.c}" -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$work/test" "$work/kept" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
