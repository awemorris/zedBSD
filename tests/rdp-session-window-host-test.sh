#!/bin/sh
#
# Builds and runs the host test of one Remote Desktop connection window (its
# keys, menu and full screen), with the compositor's side, the cards and the
# session stood in for.
#
#   sh tests/rdp-session-window-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-session-window-host-test.sh OUTDIR}
mkdir -p "$out/include/truetype" "$out/include/keiland"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
cp "$root/include/libc/truetype/truetype.h" "$out/include/truetype/"
cp "$root"/include/libc/keiland/keiland*.h "$out/include/keiland/"
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

desktop=$root/userland/desktop
"$cc" -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -I"$desktop/libtruetype" \
	-o "$out/rdp-session-window-host-test" \
	"$root/tests/rdp-session-window-host-test.c" "$desktop/rdp/input.c"

status=0
timeout 60 "$out/rdp-session-window-host-test" || status=$?

if [ $status -ne 0 ] && [ $status -ne 1 ]; then
	echo "rdp-session-window: FAIL (1): status $status"
	exit 1
fi
exit $status
