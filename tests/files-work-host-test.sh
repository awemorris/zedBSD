#!/bin/sh
# Builds and runs tests/files-work-host-test.c against Files' pool of threads,
# once under ASan and UBSan and once under TSan.
#
#   sh tests/files-work-host-test.sh [OUTDIR]
#
# The last line is `files-work: PASS` or `FAIL (N)`; exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-work-host-test}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2
cd "$ROOT" || exit 2
F=userland/desktop/files

# Builds one version of the test: the output's name, then the sanitizer's flags.
build() {
	name=$1
	shift
	timeout 120 "$CC" -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -pthread \
		"$@" \
		-I"$F" -Wl,--wrap=pthread_create,--wrap=calloc,--wrap=strdup \
		tests/files-work-host-test.c "$F/work.c" -o "$OUT/$name"
}

build asan -fsanitize=address,undefined -fno-sanitize-recover=all || exit 2
build tsan -fsanitize=thread || exit 2
timeout 120 "$OUT/asan" || exit 1
TSAN_OPTIONS="halt_on_error=1 ${TSAN_OPTIONS:-}" timeout 120 "$OUT/tsan"
