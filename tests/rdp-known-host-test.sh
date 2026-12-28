#!/bin/sh
#
# Builds and runs the host test of the remembered RDP certificate text.
#
#   sh tests/rdp-known-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-known-host-test.sh OUTDIR}
mkdir -p "$out"
"${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$root" \
	-o "$out/rdp-known-host-test" "$root/tests/rdp-known-host-test.c" \
	"$root/userland/desktop/librdp/rdp-known.c"
timeout 60 "$out/rdp-known-host-test"
