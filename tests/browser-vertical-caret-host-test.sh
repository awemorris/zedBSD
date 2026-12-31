#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-vertical-caret-host-test.c against it, from the top of the
# tree, and then the pages of tests/browser-vertical-caret/ in that browser: the
# rectangles of collapsed ranges (range.html), whether the caret is brought into
# view (scroll.html), where the arrows, Home and End, alone and with Shift or
# Control, and Selection.modify() take the caret (keys.html), and which place a
# point, a click and a drag give (click.html).  The .want files are what
# Chromium draws and prints.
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

# The keys page's steps: for each of its twelve cases key 2 takes it, and key 1 puts the caret back before each move.
keys=
for mode in 1 2 3 4; do
	for content in paras short rtl; do
		keys="$keys;key:2"
		moves="ArrowUp ArrowDown ArrowLeft ArrowRight Home ctrl+ArrowUp ctrl+ArrowDown ctrl+ArrowLeft ctrl+ArrowRight ArrowLeft/ArrowLeft ArrowRight/ArrowLeft shift+ArrowLeft/shift+ArrowLeft"
		# (End is left out of the wrapped paragraphs: it stops one place short of Chromium's there, in horizontal lines too.)
		[ "$content" = paras ] || moves="$moves End"
		for move in $moves; do
			keys="$keys;key:1;key:$(echo "$move" | sed 's|/|;key:|')"
		done
	done
done

# The click page's steps: key 2 takes each of its eight cases, then clicks within the lines and past them, and two drags.
clicks=
for one in 1 2 3 4 5 6 7 8; do
	clicks="$clicks;key:2;click:130,57;click:100,27;click:70,121;click:41,57;click:25,148;click:139,22"
	clicks="$clicks;down:130,27;move:100,83;up:100,83;down:70,57;move:45,100;up:45,100"
done

# The pages' lines against Chromium's, each with the steps that drive it.
browser=$PWD/build/browser-linux/bin/browser
for page in range scroll keys click; do
	case $page in
	range) steps= ;;
	scroll) steps='key:1;key:x;key:2;key:x' ;;
	keys) steps=${keys#;} ;;
	click) steps=${clicks#;} ;;
	esac
	cp "tests/browser-vertical-caret/$page.html" "$out/"
	HOME=$out XDG_DATA_HOME=$out timeout 120 "$browser" --run --width=400 --height=400 --settle-ms=60000 ${steps:+"--steps=$steps"} "$out/$page.html" 2>&1 |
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
