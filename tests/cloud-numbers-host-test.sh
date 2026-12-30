#!/bin/sh
# Builds and runs tests/cloud-numbers-host-test.c against
# userland/desktop/cloudsync/numbers.c, once with the address sanitizer and
# once with the thread sanitizer.
#
#   sh tests/cloud-numbers-host-test.sh OUTDIR
#
# The last line is "cloud-numbers: PASS" or "cloud-numbers: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

FLAGS="-std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$OUT/shim"

failures=0
for sanitizer in address thread; do
	# shellcheck disable=SC2086
	"$CC" $FLAGS -fsanitize="$sanitizer" -pthread \
		"$ROOT/tests/cloud-numbers-host-test.c" \
		"$ROOT/userland/desktop/cloudsync/numbers.c" \
		-o "$OUT/cloud-numbers-$sanitizer"
	RUN=$(mktemp -d "$OUT/r.XXXXXX")
	if ! timeout 300 "$OUT/cloud-numbers-$sanitizer" "$RUN" > "$OUT/$sanitizer.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$OUT/$sanitizer.log"
done

if [ "$failures" -ne 0 ]; then
	echo "cloud-numbers: FAIL ($failures)"
	exit 1
fi
echo "cloud-numbers: PASS"
