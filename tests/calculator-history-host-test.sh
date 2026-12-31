#!/bin/sh
#
# Builds and runs the host test of the calculator's history and its file.  The
# test makes new folders under OUTDIR and leaves them there.
#
#   sh tests/calculator-history-host-test.sh [OUTDIR]
#
set -u

root=$(cd "$(dirname "$0")/.." && pwd) || exit 2
out=${1:-$root/build/tmp/calculator-history-host-test}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
cc=${HOST_CC:-cc}

calc=$root/userland/desktop/calculator
if ! "$cc" -std=c89 -pedantic -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I"$root" \
	-o "$out/calculator-history-host-test" "$root/tests/calculator-history-host-test.c" \
	"$calc/history.c" "$calc/number.c" "$calc/expression.c"; then
	echo "calculator-history-host-test: build failed"
	exit 2
fi

status=0
timeout 300 "$out/calculator-history-host-test" "$out" || status=$?
if [ $status -gt 1 ]; then
	echo "calculator-history-host-test: FAIL (1): status $status"
	exit 1
fi
exit $status
