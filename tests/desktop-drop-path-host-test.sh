#!/bin/sh
# Builds and runs tests/desktop-drop-path-host-test.c (the file a dropped
# "text/uri-list" names, userland/desktop/drop-path) under AddressSanitizer
# and UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: desktop-drop-path: PASS or FAIL.
#
#   sh tests/desktop-drop-path-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/desktop-drop-path}
mkdir -p "$work" || exit 1
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
	tests/desktop-drop-path-host-test.c userland/desktop/drop-path/drop-path.c -o "$work/test" ||
	{ echo "desktop-drop-path: FAIL (build)"; exit 1; }
timeout 60 "$work/test" || { echo "desktop-drop-path: FAIL"; exit 1; }
