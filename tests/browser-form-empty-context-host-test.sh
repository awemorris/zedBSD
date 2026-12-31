#!/bin/sh
# Links tests/browser-form-empty-context-host-test.c against the Linux host
# libbrowser objects, page/form.c built again with clang's pointer overflow
# check, and checks the text an input method is told for an empty field.
# Last line: browser-form-empty-context-host-test: PASS or FAIL.
#   sh tests/browser-form-empty-context-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
library="$build/lib/libbrowser.so"
out="${1:-$root/build/tmp/browser-form-empty-context}"
mkdir -p "$out"

cd "$root"
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "browser-form-empty-context-host-test: FAIL (engine build, see $out/make.log)"; exit 1; }

font=$(find /usr/share/fonts -name 'DejaVuSans.ttf' 2>/dev/null | head -n 1)
if [ -z "$font" ]; then
	font=$(find /usr/share/fonts -name '*.ttf' 2>/dev/null | head -n 1)
fi
if [ -z "$font" ]; then
	echo "SKIP: no system TTF font"
	exit 0
fi

cd "$root"
rel_build="${build#$root/}"
link=$(make -s -f apps/browser/linux/Makefile -n \
	CC="${CC:-cc}" \
	MIKUSCAPE_LINUX_BUILD="$rel_build" \
	MIKUSCAPE_LINUX_SANITIZE="${MIKUSCAPE_LINUX_SANITIZE:-}" \
	-W "$rel_build/obj/userland/desktop/libbrowser/page/fonts.o" "$rel_build/lib/libbrowser.so" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
if [ -z "$link" ]; then
	echo "browser-form-empty-context-host-test: FAIL (no link command)" >&2
	exit 1
fi

objects=
libraries=
for word in $link; do
	case "$word" in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*|-Wl,--enable-new-dtags) libraries="$libraries $word" ;;
	esac
done

# page/form.c again, with the check, in place of the one the engine was built with.
command=$(make -s -f apps/browser/linux/Makefile -n CC=clang MIKUSCAPE_LINUX_BUILD="$rel_build" \
	-W userland/desktop/libbrowser/page/form.c "$rel_build/obj/userland/desktop/libbrowser/page/form.o" 2>/dev/null |
	grep -- ' -c userland/desktop/libbrowser/page/form.c ' | sed 's/ -M[A-Z]* *[^ ]*\.o//g; s/ -MMD -MP//; s/ -Werror//; s| -o [^ ]*form\.o$||')
if [ -z "$command" ]; then
	echo "browser-form-empty-context-host-test: FAIL (no compile command)" >&2
	exit 1
fi
eval "$command -fsanitize=pointer-overflow -fno-sanitize-recover=all -o \"$out/form.o\""
kept=
for word in $objects; do
	case "$word" in
	*/page/form.o) kept="$kept $out/form.o" ;;
	*) kept="$kept $word" ;;
	esac
done

# The heap the engine was built with.
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "browser-form-empty-context-host-test: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086
clang -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	-fsanitize=pointer-overflow -fno-sanitize-recover=all \
	tests/browser-form-empty-context-host-test.c $kept $libraries -o "$out/test"

if ! "$out/test" "$font"; then
	echo "browser-form-empty-context-host-test: FAIL"
	exit 1
fi
