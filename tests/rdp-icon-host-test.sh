#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop's picture on App Home
# (icons.c alone), and leaves the tiles at three sizes in OUTDIR/tiles.ppm
# and, where the host's Python has PIL, OUTDIR/tiles.png.
#
#   sh tests/rdp-icon-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-icon-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root" -o "$out/rdp-icon-host-test" \
	"$root/tests/rdp-icon-host-test.c" "$root/userland/desktop/wayland/icons.c" -lm

status=0
timeout 60 "$out/rdp-icon-host-test" "$out/tiles.ppm" || status=$?
/usr/bin/python3 -I -c 'import sys
try:
    from PIL import Image
except ImportError:
    sys.exit(0)
Image.open(sys.argv[1]).save(sys.argv[2])' "$out/tiles.ppm" "$out/tiles.png"
exit $status
