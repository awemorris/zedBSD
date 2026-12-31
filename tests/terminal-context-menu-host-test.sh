#!/bin/sh
# Builds and runs tests/terminal-context-menu-host-test.c (the Terminal's
# context menu, with its run and touch screen, a mock window system and
# shells) under ASan and UBSan.
#
#   sh tests/terminal-context-menu-host-test.sh [OUTDIR]
#
# The last line is `terminal-context-menu-host-test: PASS (N scenarios)` or
# FAIL; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/terminal-context-menu-host-test}
mkdir -p "$OUT" || exit 2
cd "$ROOT" || exit 2
T=userland/desktop/terminal
L=userland/desktop/libkeiland
timeout 300 "${CC:-cc}" -std=gnu11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -Wl,--gc-sections \
	-I. -Iapps/keiland/include -I"$T" tests/terminal-context-menu-host-test.c \
	"$T/run.c" "$T/window.c" "$T/touch.c" "$T/screen.c" "$T/search.c" "$T/tabs.c" "$T/clipboard.c" "$T/primary.c" \
	"$T/menu.c" "$T/keys.c" "$T/width.c" "$T/marks.c" "$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/ui/scroll.c" \
	-lm -o "$OUT/terminal-context-menu-host-test" || exit 2
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$OUT/terminal-context-menu-host-test" >"$OUT/run.log" 2>&1
status=$?
grep -E "FAIL|scenario |PASS|ERROR: |runtime error" "$OUT/run.log" || tail -5 "$OUT/run.log"
exit "$status"
