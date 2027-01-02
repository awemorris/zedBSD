#!/bin/sh
# Builds and runs tests/keymap-read-host-test.c (the keymap reader that turns
# the compositor's keymap into characters) with the compositor's keymap.c,
# under AddressSanitizer and UndefinedBehaviorSanitizer, from the top of the
# tree.  The comparison with libxkbcommon is skipped where the host has none.
# Last line: keymap-read-host-test: PASS or FAIL.
#   sh tests/keymap-read-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=keymap-read-host-test
work=${1:-build/tmp/keymap-read}
mkdir -p "$work"
work=$(cd "$work" && pwd) || exit 1
TMPDIR=$work
export TMPDIR
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. "tests/$name.c" userland/desktop/keymap/keymap-read.c \
	userland/desktop/wayland/keymap.c -Wl,--wrap=mkstemp -ldl -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 120 "$work/test" "$work" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
