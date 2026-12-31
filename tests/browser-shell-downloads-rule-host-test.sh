#!/bin/sh
# Builds tests/browser-shell-downloads-rule-host-test.c with the browser
# shell's downloads-rule.c alone (it needs nothing of the window), with ASan
# and UBSan, and runs it, from the top of the tree.
# Last line: browser-shell-downloads-rule-host-test: PASS or FAIL.
#   sh tests/browser-shell-downloads-rule-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-shell-downloads-rule-host-test
out=${1:-build/tmp/browser-shell-downloads-rule}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/browser tests/browser-shell-downloads-rule-host-test.c userland/desktop/browser/shell/downloads-rule.c \
    -o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
