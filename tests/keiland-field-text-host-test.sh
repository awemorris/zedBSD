#!/bin/sh
# Builds tests/keiland-field-text-host-test.c with libkeiland's
# window-declare.c (included by the test) and the titlebars of the browser
# and the file manager, and runs it, from the top of the tree.  Only the
# functions the test reaches are linked.  Last line: PASS or FAIL.
#   sh tests/keiland-field-text-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/keiland-field-text}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined --param asan-globals=0 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=strdup \
    -Iapps/keiland/include -I. -Iuserland/desktop/browser tests/keiland-field-text-host-test.c \
    userland/desktop/browser/shell/titlebar.c userland/desktop/files/titlebar.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
