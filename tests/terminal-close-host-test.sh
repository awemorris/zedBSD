#!/bin/sh
# Builds and runs tests/terminal-close-host-test.c (the Terminal's run with a
# mock window system and shells) under ASan and UBSan.
#
#   sh tests/terminal-close-host-test.sh [OUTDIR]
#
# The last line is `terminal-close-host-test: PASS (N scenarios)` or FAIL;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/terminal-close-host-test}
mkdir -p "$OUT" || exit 2
cd "$ROOT" || exit 2
T=userland/desktop/terminal
timeout 300 "${CC:-cc}" -std=gnu11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iapps/keiland/include -I"$T" tests/terminal-close-host-test.c \
	"$T/run.c" "$T/window.c" "$T/screen.c" "$T/search.c" "$T/tabs.c" "$T/clipboard.c" "$T/primary.c" \
	"$T/menu.c" "$T/keys.c" "$T/width.c" "$T/marks.c" userland/desktop/libkeiland/translate.c -o "$OUT/terminal-close-host-test" || exit 2
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$OUT/terminal-close-host-test" >"$OUT/run.log" 2>&1
status=$?
grep -E "FAIL|saw:|PASS" "$OUT/run.log" || tail -5 "$OUT/run.log"
exit "$status"
