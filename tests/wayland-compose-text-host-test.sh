#!/bin/sh
# Builds and runs the host checks of the composed text the compositor draws
# itself (userland/desktop/wayland/compose-text.c) and of what its title bar
# field and Home's search take from the input method, and of the window Home
# finds of an application that runs, under AddressSanitizer and
# UndefinedBehaviorSanitizer.  Last line: wayland-compose: PASS or FAIL.
#
#   sh tests/wayland-compose-text-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
WORK=${1:-$ROOT/build/tmp/wayland-compose-text}
mkdir -p "$WORK"
cd "$ROOT" || exit 1

FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

status=0
for name in text home
do
	$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
	    tests/wayland-compose-$name-host-test.c userland/desktop/wayland/compose-text.c \
	    userland/desktop/wayland/icons.c -lm -o "$WORK/$name" ||
		{ echo "build ($name): FAIL"; status=1; continue; }
	timeout 120 "$WORK/$name" > "$WORK/$name.log" 2>&1 || status=1
	grep -E "^FAIL|checks|PASS|ERROR" "$WORK/$name.log"
done

if [ "$status" -ne 0 ]; then
	echo "wayland-compose: FAIL"
	exit 1
fi
echo "wayland-compose: PASS"
