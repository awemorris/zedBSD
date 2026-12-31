#!/bin/sh
#
# Builds and runs the host test of the calculator's trigonometric and
# hyperbolic functions.  The answers to compare with are made anew in OUTDIR.
#
#   sh tests/calculator-angle-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-angle-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}

if ! "$cc" -std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I"$root" \
	-o "$out/calculator-angle-host-test" "$root/tests/calculator-angle-host-test.c" \
	"$root/userland/desktop/calculator/number.c" \
	"$root/userland/desktop/calculator/number-root.c" \
	"$root/userland/desktop/calculator/function.c" \
	"$root/userland/desktop/calculator/angle.c" \
	"$root/userland/desktop/calculator/hyperbolic.c"; then
	echo "calculator-angle-host-test: build failed"
	exit 2
fi

if ! /usr/bin/python3 -I "$root/tests/calculator-angle-vectors.py" > "$out/vectors.txt"; then
	echo "calculator-angle-host-test: no vectors"
	exit 2
fi

status=0
timeout 300 "$out/calculator-angle-host-test" "$out/vectors.txt" || status=$?
if [ $status -gt 1 ]; then
	echo "calculator-angle-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
