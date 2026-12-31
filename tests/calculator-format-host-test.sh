#!/bin/sh
#
# Builds and runs the host test of the calculator's text and paste.
#
#   sh tests/calculator-format-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-format-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}
dir=$root/userland/desktop/calculator

if ! "$cc" -std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I"$root" \
	-o "$out/calculator-format-host-test" "$root/tests/calculator-format-host-test.c" \
	"$dir/number.c" "$dir/expression.c" "$dir/format.c" "$dir/paste.c"; then
	echo "calculator-format-host-test: build failed"
	exit 2
fi

status=0
timeout 300 "$out/calculator-format-host-test" || status=$?
if [ $status -gt 1 ]; then
	echo "calculator-format-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
