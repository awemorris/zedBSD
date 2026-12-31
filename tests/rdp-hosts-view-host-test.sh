#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop window of the saved
# connections with libkeiland's drawing, text and widgets, libtruetype and the
# program's files.  The pictures are left in OUTDIR as PPM files, and as PNG
# files when python3 has PIL.
#
#   sh tests/rdp-hosts-view-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-hosts-view-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

mkdir -p "$out/include/truetype" "$out/include/keiland"
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/"
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/"
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

# The tree's libcrypto, from its own source list, for OPENSSL_cleanse.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
mkdir -p "$out/obj-crypto"
objects=""
for file in $(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES) \
	$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES); do
	o=$out/obj-crypto/$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

desktop=$root/userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland
# shellcheck disable=SC2086
"$cc" -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -I"$ui" -I"$desktop/libtruetype" \
	-o "$out/rdp-hosts-view-host-test" \
	"$root/tests/rdp-hosts-view-host-test.c" "$desktop/rdp/hosts-view.c" "$desktop/rdp/view-text.c" \
	"$desktop/rdp/store.c" "$desktop/librdp/rdp-known.c" "$root/apps/terminal/common/rdp-hosts.c" \
	"$ui/canvas.c" "$ui/drop-look.c" "$ui/text.c" "$ui/icons.c" "$ui/icons-line.c" "$ui/theme.c" "$ui/input.c" \
	"$ui/scroll.c" "$ui/scroll-bar.c" "$ui/text-touch.c" "$ui/text-bar.c" "$ui/text-select.c" "$ui/ui.c" \
	"$ui/widgets.c" "$ui/field.c" "$ui/text-area.c" "$ui/list.c" "$ui/cards.c" \
	"$keiland/gesture.c" "$keiland/motion.c" "$keiland/scroll.c" "$keiland/scroll-pad.c" "$keiland/translate.c" \
	"$desktop"/libtruetype/*.c "$desktop/picture/color-glyph.c" \
	"$root/userland/base/libz/inflate.c" "$root/userland/base/libz/inflate-huffman.c" "$root/userland/base/libz/checksum.c" \
	"$desktop/libpng/read.c" $objects -lpthread -lm

fonts=$desktop/fonts
status=0
timeout 60 "$out/rdp-hosts-view-host-test" "$out" "$fonts/mahora/Mahora-Regular.ttf" \
	"$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" > "$out/view.log" 2>&1 || status=$?
grep -v '^note:' "$out/view.log" || true

# PNG copies of the pictures, to look at.
/usr/bin/python3 - "$out" <<'PY' || true
import glob, os, sys
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
for name in glob.glob(os.path.join(sys.argv[1], '*.ppm')):
    Image.open(name).save(name[:-4] + '.png')
PY

if [ $status -ne 0 ] && ! grep -q '^rdp-hosts-view: FAIL' "$out/view.log"; then
	echo "rdp-hosts-view: FAIL (1): status $status"
	exit 1
fi
exit $status
