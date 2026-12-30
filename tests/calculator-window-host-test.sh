#!/bin/sh
#
# Builds and runs the host test of the calculator's window itself (its events,
# frames, menus, clipboard and settings), with libkeiland's drawing, text and
# widgets and libtruetype, and the compositor's side stood in for.  What the
# window writes to the standard error must have no digits in it.
#
#   sh tests/calculator-window-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-window-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}

mkdir -p "$out/include/truetype" "$out/include/keiland" "$out/obj" || exit 2
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/" || exit 2
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name" || exit 2
done

cd "$root" || exit 2

desktop=userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland
calc=$desktop/calculator
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
strict="-std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$out/include -I."
loose="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$out/include -I. -I$ui -I$desktop/libtruetype"
objects=""

compile() {
	flags=$1
	shift
	for source in "$@"; do
		object="$out/obj/$(echo "$source" | tr '/' '-' | sed 's/\.c$/.o/')"
		# shellcheck disable=SC2086
		timeout 120 "$cc" $flags $sanitize -c "$source" -o "$object" || {
			echo "calculator-window-host-test: build failed"
			exit 2
		}
		objects="$objects $object"
	done
}

# The window's source is part of the test's own file.  It and the menus take
# all of keiland.h, which has long long.
compile "$strict -Wno-long-long" tests/calculator-window-host-test.c $calc/menu.c
compile "$strict -Wno-long-long" $calc/view.c $calc/view-keys.c $calc/history-view.c $calc/history.c \
	$calc/view-text.c $calc/view-lines.c \
	$calc/number.c $calc/number-root.c $calc/function.c $calc/angle.c $calc/hyperbolic.c \
	$calc/expression.c $calc/evaluate.c $calc/format.c $calc/paste.c $calc/engine.c $calc/names.c \
	$calc/layout.c $calc/keypad.c $calc/input.c
compile "$loose" $ui/canvas.c $ui/drop-look.c $ui/text.c $ui/icons.c $ui/icons-line.c $ui/theme.c \
	$ui/input.c $ui/scroll.c $ui/scroll-bar.c $ui/text-touch.c $ui/text-bar.c $ui/text-select.c \
	$ui/ui.c $ui/widgets.c $ui/field.c $ui/text-area.c $ui/list.c $ui/cards.c \
	$keiland/gesture.c $keiland/motion.c $keiland/scroll.c $keiland/scroll-pad.c $keiland/translate.c \
	$desktop/panes/panes.c $desktop/panes/panes-keep.c $desktop/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c $desktop/libpng/read.c
compile "-std=c11 -D_GNU_SOURCE -O1 -g -w -I$out/include -I. -I$desktop/libtruetype" $desktop/libtruetype/*.c

# shellcheck disable=SC2086
timeout 120 "$cc" $sanitize -o "$out/calculator-window-host-test" $objects -lpthread -lm || {
	echo "calculator-window-host-test: build failed"
	exit 2
}

# A new directory for the history each time, in UTC.
data=$(mktemp -d "$out/data.XXXXXX") || exit 2
TZ=UTC0
export TZ

fonts=$desktop/fonts
status=0
timeout 300 "$out/calculator-window-host-test" "$fonts/mahora/Mahora-Regular.ttf" \
	"$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" "$data" 2> "$out/stderr.log" || status=$?

if grep -q '[0-9]' "$out/stderr.log"; then
	cat "$out/stderr.log"
	echo "calculator-window-host-test: FAIL (1): digits on the standard error"
	exit 1
fi
if [ $status -gt 1 ]; then
	cat "$out/stderr.log"
	echo "calculator-window-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
