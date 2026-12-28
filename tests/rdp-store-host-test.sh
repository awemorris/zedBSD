#!/bin/sh
#
# Builds and runs the host test of the Remote Desktop program's files.  The
# test keeps its files in a new home under OUTDIR.
#
#   sh tests/rdp-store-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-store-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$root" \
	-o "$out/rdp-store-host-test" "$root/tests/rdp-store-host-test.c" \
	"$root/userland/desktop/rdp/store.c" "$root/userland/desktop/librdp/rdp-known.c" \
	"$root/apps/terminal/common/rdp-hosts.c"

status=0
timeout 60 "$out/rdp-store-host-test" "$out" > "$out/store.log" 2>&1 || status=$?
cat "$out/store.log"
if grep -q -a 'Pa55-Secret' "$out/store.log"; then
	echo "rdp-store: FAIL (1): the output holds the password"
	exit 1
fi
if [ $status -ne 0 ]; then
	echo "rdp-store: FAIL (1): status $status"
	exit 1
fi
echo "rdp-store: PASS"
