#!/bin/sh
#
# Builds and runs the host test of the RDP host list's text form.
#
#   sh tests/rdp-hosts-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-hosts-host-test.sh OUTDIR}
mkdir -p "$out"
"${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$root" \
	-o "$out/rdp-hosts-host-test" "$root/tests/rdp-hosts-host-test.c" \
	"$root/apps/terminal/common/rdp-hosts.c"
"$out/rdp-hosts-host-test"
