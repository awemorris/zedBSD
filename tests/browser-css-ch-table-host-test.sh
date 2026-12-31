#!/bin/sh
# Links tests/browser-css-ch-table-host-test.c against the Linux host libbrowser
# objects and checks that the engine keeps the widths the ch unit asks for when a
# page passes through many font sizes.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
library="$build/lib/libbrowser.so"
out="${1:-$root/build/tmp/browser-css-ch-table}"
mkdir -p "$out"

if [ ! -f "$library" ]; then
	printf 'browser-css-ch-table-host-test: missing %s\n' "$library" >&2
	exit 1
fi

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
	echo "browser-css-ch-table-host-test: FAIL (no link command)" >&2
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

san_flags=
if [ -n "${MIKUSCAPE_LINUX_SANITIZE:-}" ]; then
	san_flags="-fsanitize=$MIKUSCAPE_LINUX_SANITIZE -shared-libsan"
fi

. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build")

# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	$san_flags -Wl,--wrap=layout_zero_width \
	tests/browser-css-ch-table-host-test.c $objects $libraries -o "$out/test"

"$out/test" "$font"
