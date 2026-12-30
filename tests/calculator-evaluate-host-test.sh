#!/bin/sh
#
# Builds and runs the host test of the calculator's evaluation.
#
#   sh tests/calculator-evaluate-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-evaluate-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}
dir=$root/userland/desktop/calculator

if ! "$cc" -std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I"$root" \
	-o "$out/calculator-evaluate-host-test" "$root/tests/calculator-evaluate-host-test.c" \
	"$dir/number.c" "$dir/number-root.c" "$dir/function.c" "$dir/angle.c" \
	"$dir/hyperbolic.c" "$dir/expression.c" "$dir/evaluate.c"; then
	echo "calculator-evaluate-host-test: build failed"
	exit 2
fi

status=0
timeout 300 "$out/calculator-evaluate-host-test" || status=$?
if [ $status -gt 1 ]; then
	echo "calculator-evaluate-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
