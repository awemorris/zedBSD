# What the host tests of Remote Files' window build with, read with `.` by each
# test's script: libkeiland's drawing, text, widgets and translation,
# libtruetype, the picture and PNG readers, the panes, the fake client and the
# parts of Remote Files that read addresses, words and registrations.
#
# The script sets $root (the tree) and $out (the test's folder) first.  It then
# has $cc, $flags, $sources (the shared sources) and $fonts (the two font
# files), and remotefiles_pictures() to make PNG copies of the PPM pictures.

cc=${HOST_CC:-cc}

mkdir -p "$out/include/truetype" "$out/include/keiland"
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/"
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/"
for name in png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done

desktop=$root/userland/desktop
ui=$desktop/libkeiland/ui
keiland=$desktop/libkeiland

flags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
	-I$out/include -I$root -I$ui -I$desktop/libtruetype"

sources="$ui/canvas.c $ui/drop-look.c $ui/text.c $ui/icons.c $ui/icons-line.c $ui/theme.c $ui/input.c
	$ui/scroll.c $ui/scroll-bar.c $ui/text-touch.c $ui/text-bar.c $ui/text-select.c $ui/ui.c
	$ui/widgets.c $ui/field.c $ui/text-area.c $ui/list.c $ui/cards.c
	$keiland/gesture.c $keiland/motion.c $keiland/scroll.c $keiland/scroll-pad.c $keiland/translate.c
	$(ls "$desktop"/libtruetype/*.c) $desktop/picture/color-glyph.c
	$root/userland/base/libz/inflate.c $root/userland/base/libz/inflate-huffman.c $root/userland/base/libz/checksum.c
	$desktop/libpng/read.c
	$desktop/panes/panes.c $root/tests/remotefiles-client-fake.c
	$desktop/remotefiles/target.c $desktop/remotefiles/words.c $desktop/remotefiles/servers.c $desktop/remotefiles/names.c
	$desktop/mediastorage/json.c $desktop/libonline/json.c"

fonts="$desktop/fonts/mahora/Mahora-Regular.ttf $desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"

# PNG copies of the pictures, to look at.
remotefiles_pictures() {
	/usr/bin/python3 - "$1" <<'PY' || true
import glob, os, sys
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
for name in glob.glob(os.path.join(sys.argv[1], '*.ppm')):
    Image.open(name).save(name[:-4] + '.png')
PY
}
