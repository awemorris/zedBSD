#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-vertical-caret-host-test.c against it, from the top of the
# tree, and then the pages of tests/browser-vertical-caret/ in that browser: the
# rectangles of collapsed ranges (range.html) and whether the caret is brought
# into view (scroll.html).  The .want files are what Chromium draws and prints.
# Last line: browser-vertical-caret-host-test: PASS or FAIL.
#   sh tests/browser-vertical-caret-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-vertical-caret-host-test
out=${1:-build/tmp/browser-vertical-caret}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
cp tests/browser-vertical-caret/page.html "$out/page.html"
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/web.ttf"
cp userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf "$out/kana.ttf"
status=0
timeout 300 "$out/test" "$out" tests/browser-vertical-caret/page.want || status=1

# The pages' lines against Chromium's, each with the steps that drive it.
browser=$PWD/build/browser-linux/bin/browser
for page in range scroll; do
	case $page in
	range) steps= ;;
	scroll) steps='key:1;key:x;key:2;key:x' ;;
	esac
	cp "tests/browser-vertical-caret/$page.html" "$out/"
	HOME=$out XDG_DATA_HOME=$out timeout 60 "$browser" --run --settle-ms=300 ${steps:+"--steps=$steps"} "$out/$page.html" 2>&1 |
		sed -n 's/^.*TT /TT /p' > "$out/$page.got"
	if diff "tests/browser-vertical-caret/$page.want" "$out/$page.got" > "$out/$page.diff"; then
		echo "PASS $page"
	else
		head -n 12 "$out/$page.diff"
		echo "FAIL $page"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
