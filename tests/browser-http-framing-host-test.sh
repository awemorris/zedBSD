#!/bin/sh
# Links tests/browser-http-framing-host-test.c with the engine's objects of
# the Linux host's libbrowser.so (built first by
#   make -f apps/browser/linux/Makefile browser
# whose link command names them: the library itself shows only the browser_
# calls) and runs it, from the top of the tree.  With SANITIZE=1, the files
# that read the responses (net/http.c and base/buffer.c) are built again with
# AddressSanitizer and UndefinedBehaviorSanitizer and take the place of the
# library's objects.  Temporary files go under TMPDIR, or build/tmp.  Last
# line: PASS or FAIL.
#   sh tests/browser-http-framing-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-http-framing}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
mkdir -p "$out"
[ -f "$library" ] || { echo "FAIL (no $library: build the Linux browser first)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "FAIL (heap)"; exit 1; }

# The library's link command, as make would run it again, gives its objects and libraries.
link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "FAIL (no link command for $library)"; exit 1; }
flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra $heap_flags -I. -Iapps/keiland/include -I$build/include -Iuserland/desktop/libbrowser"
sanitize=
if [ "${SANITIZE:-0}" = 1 ]; then
	sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
fi
objects=
libraries=
for word in $link; do
	case $word in
	*.o)
		source=
		case $word in
		*/libbrowser/net/http.o) source=userland/desktop/libbrowser/net/http.c ;;
		*/libbrowser/base/buffer.o) source=userland/desktop/libbrowser/base/buffer.c ;;
		esac
		if [ -n "$sanitize" ] && [ -n "$source" ]; then
			word="$out/$(basename "$source" .c).o"
			# shellcheck disable=SC2086
			${CC:-cc} $flags $sanitize -Wno-format-truncation -c "$source" -o "$word" ||
				{ echo "FAIL (build $source)"; exit 1; }
		fi
		objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

# shellcheck disable=SC2086
${CC:-cc} $flags -Werror $sanitize tests/browser-http-framing-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test"
