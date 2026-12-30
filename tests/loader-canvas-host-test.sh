#!/bin/sh
#
# Makes the loader menu's font tables again and compares them with the ones in
# the tree, then builds and runs the host test of the loader's drawing.  The
# pictures of the sample screens are left in OUTDIR/pictures as PPM files,
# and as PNG files when python3 has PIL.
#
#   sh tests/loader-canvas-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/loader-canvas-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}

mkdir -p "$out/include/truetype" "$out/tool" "$out/pictures" || exit 2
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/" || exit 2

cd "$root" || exit 2

# Builds the maker of the tables: the library with its own warnings off, the tool with them on.
desktop=userland/desktop
for source in $desktop/libtruetype/*.c; do
	object="$out/tool/$(basename "$source" .c).o"
	timeout 120 "$cc" -std=c11 -D_GNU_SOURCE -O1 -ffp-contract=off -w \
		-I"$out/include" -I. -I$desktop/libtruetype -c "$source" -o "$object" || {
		echo "loader-canvas-host-test: FAIL: the font library does not build"
		exit 1
	}
done
timeout 120 "$cc" -std=c11 -D_GNU_SOURCE -O1 -ffp-contract=off -Wall -Wextra -Werror \
	-I"$out/include" mk/tools/loader-font.c "$out"/tool/*.o -o "$out/loader-font" -lm || {
	echo "loader-canvas-host-test: FAIL: the table maker does not build"
	exit 1
}

# Makes the tables again and compares them with the tree's.
fonts=$desktop/fonts/mahora
timeout 120 "$out/loader-font" $fonts/Mahora-Regular.ttf $fonts/Mahora-Bold.ttf \
	$fonts/Mahora-Mono.ttf "$out/menu-font-data.c" || {
	echo "loader-canvas-host-test: FAIL: the tables cannot be made"
	exit 1
}
cmp "$out/menu-font-data.c" bootloader/common/menu-font-data.c || {
	echo "loader-canvas-host-test: FAIL: the tree's tables differ from $out/menu-font-data.c"
	exit 1
}
echo "loader-canvas-host-test: the tree's tables are the ones the tool makes"

# Builds and runs the test of the drawing.
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
# shellcheck disable=SC2086
timeout 300 "$cc" -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize -I. \
	tests/loader-canvas-host-test.c bootloader/common/menu-font.c bootloader/common/canvas.c \
	bootloader/common/menu-font-data.c -o "$out/loader-canvas-host-test" || {
	echo "loader-canvas-host-test: FAIL: the test does not build"
	exit 1
}
status=0
timeout 300 "$out/loader-canvas-host-test" "$out/pictures" || status=$?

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

if [ $status -ne 0 ]; then
	echo "loader-canvas-host-test: FAIL (status $status)"
	exit 1
fi
echo "loader-canvas-host-test: PASS"
exit 0
