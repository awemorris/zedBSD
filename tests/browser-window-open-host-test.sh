#!/bin/sh
# Links tests/browser-window-open-host-test.c against the Linux host libbrowser
# and checks the window a page's script is handed by window.open(), with the
# pages of tests/browser-window-open-pages/.
# Last line: browser-window-open-host-test: PASS or FAIL.
#   sh tests/browser-window-open-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
out="${1:-$root/build/tmp/browser-window-open}"
name=browser-window-open-host-test
mkdir -p "$out/home"

cd "$root"
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $out/make.log)"; exit 1; }

# shellcheck disable=SC2086
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iapps/keiland/include -I"$build/include" \
	tests/browser-window-open-host-test.c userland/tests/browser-threads/threads-posix.c \
	-L"$build/lib" -lbrowser -Wl,-rpath,"$build/lib" -Wl,-rpath-link,"$build/lib" -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# Nothing of the user's home is touched, and the pages come from the test's own server on the loopback.  The second run
# turns off the windows' reach of each other.
export HOME="$out/home" XDG_DATA_HOME="$out/home" XDG_CONFIG_HOME="$out/home" XDG_CACHE_HOME="$out/home" \
	XDG_RUNTIME_DIR="$out/home"
BROWSER_POPUP_OPENER=0 timeout 120 "$out/test" old >"$out/off.log" 2>&1 ||
	{ cat "$out/off.log"; echo "$name: FAIL (switch off)"; exit 1; }
unset BROWSER_POPUP_OPENER
timeout 600 "$out/test"
