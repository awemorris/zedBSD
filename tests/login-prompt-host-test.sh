#!/bin/sh
# Builds tests/login-prompt-host-test.c, which takes in login's main.c
# unchanged, and runs it.
#
#   sh tests/login-prompt-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp.  The last line is "login-prompt-host-test: PASS (...)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/login-prompt.XXXXXX")}
mkdir -p "$WORK"

"$CC" -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" "$ROOT/tests/login-prompt-host-test.c" -o "$WORK/login-prompt-host-test"
timeout 60 "$WORK/login-prompt-host-test" 2>&1 >"$WORK/screen.txt"
