#!/bin/sh
#
# Builds and runs the host test of the calculator's history as drawn, with
# libkeiland's drawing, text and widgets and libtruetype.  The pictures are
# left in OUTDIR as PPM files, and as PNG files when python3 has PIL.
#
#   sh tests/calculator-history-view-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-history-view-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}

mkdir -p "$out/include/truetype" "$out/include/keiland" "$out/obj" "$out/pictures" || exit 2
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/" || exit 2
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name" || exit 2
done

cd "$root" || exit 2

# The days are those of UTC, whatever the host's zone.
TZ=UTC0
export TZ

# The desktop's fonts, as installed, so that signs from other fonts are drawn.
mkdir -p "$out/share/fonts" || exit 2
grep -o '/usr/share/fonts/[^= ]*=[^ \\]*' userland/desktop/wayland/Makefile | while IFS='=' read -r installed source; do
	ln -sfn "$root/$source" "$out/share/fonts/${installed##*/}" || exit 2
done

desktop=userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland
calc=$desktop/calculator
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
strict="-std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$out/include -I."
loose="-std=c11 -D_GNU_SOURCE -DKEILAND_DATADIR=\"$out/share\" -O1 -g -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$out/include -I. -I$ui -I$desktop/libtruetype"
objects=""

compile() {
	flags=$1
	shift
	for source in "$@"; do
		object="$out/obj/$(echo "$source" | tr '/' '-' | sed 's/\.c$/.o/')"
		# shellcheck disable=SC2086
		timeout 120 "$cc" $flags $sanitize -c "$source" -o "$object" || {
			echo "calculator-history-view-host-test: build failed"
			exit 2
		}
		objects="$objects $object"
	done
}

compile "$strict -Wno-long-long" tests/calculator-history-view-host-test.c $calc/view.c $calc/view-keys.c $calc/history-view.c \
	$calc/view-text.c $calc/view-lines.c $calc/history.c \
	$calc/number.c $calc/number-root.c $calc/function.c $calc/angle.c $calc/hyperbolic.c \
	$calc/expression.c $calc/evaluate.c $calc/format.c $calc/paste.c $calc/engine.c $calc/names.c \
	$calc/layout.c $calc/keypad.c $calc/input.c
compile "$loose" $ui/canvas.c $ui/drop-look.c $ui/text.c $ui/icons.c $ui/icons-line.c $ui/theme.c \
	$ui/input.c $ui/scroll.c $ui/scroll-bar.c $ui/text-touch.c $ui/text-bar.c $ui/text-select.c \
	$ui/ui.c $ui/widgets.c $ui/field.c $ui/text-area.c $ui/list.c $ui/cards.c \
	$keiland/gesture.c $keiland/motion.c $keiland/scroll.c $keiland/scroll-pad.c $keiland/translate.c \
	$desktop/panes/panes.c $desktop/picture/color-glyph.c userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c \
	userland/base/libz/checksum.c $desktop/libpng/read.c
compile "-std=c11 -D_GNU_SOURCE -O1 -g -w -I$out/include -I. -I$desktop/libtruetype" $desktop/libtruetype/*.c

# shellcheck disable=SC2086
timeout 120 "$cc" $sanitize -o "$out/calculator-history-view-host-test" $objects \
	-Wl,--wrap=kl_text_draw -lpthread -lm || {
	echo "calculator-history-view-host-test: build failed"
	exit 2
}

fonts=$desktop/fonts
status=0
timeout 300 "$out/calculator-history-view-host-test" "$out/pictures" "$fonts/mahora/Mahora-Regular.ttf" \
	"$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" || status=$?

# PNG copies of the pictures, to look at.
/usr/bin/python3 -I - "$out/pictures" <<'PY' || true
import glob, os, sys
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
for name in glob.glob(os.path.join(sys.argv[1], '*.ppm')):
    Image.open(name).save(name[:-4] + '.png')
PY

if [ $status -gt 1 ]; then
	echo "calculator-history-view-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
