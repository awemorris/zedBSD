#!/bin/sh
# The screen recorder's line of sound (userland/desktop/recorder/sound-line.c) on the host, under ASan and UBSan.
#
#   sh tests/recorder-sound-line-host-test.sh
#
# The last line is `recorder-sound-line-host-test: PASS (N checks, 0 failed)` or FAIL; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
name=recorder-sound-line-host-test
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp/$name" || exit 2
cd "$ROOT" || exit 2
"$CC" -std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I. \
	tests/$name.c userland/desktop/recorder/sound-line.c -o "build/tmp/$name/$name" ||
	{ echo "$name: FAIL (build)"; exit 2; }
timeout 300 "build/tmp/$name/$name"
