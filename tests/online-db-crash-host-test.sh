#!/bin/sh
# Builds and runs tests/online-db-crash-host-test.c against
# userland/desktop/libonline/db.c with ASan+UBSan and the crash/power-loss
# test hooks.
#
#   sh tests/online-db-crash-host-test.sh OUTDIR
#
# The last line is "online-db-crash: PASS" or "online-db-crash: FAIL (number)".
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

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -DOL_DB_TEST_HOOKS -DOL_DB_TEST_OPEN_HOOK"

# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" \
	"$ROOT/tests/online-db-crash-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-crash" -pthread

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

run_case() {
	name=$1
	mkdir -p "$RUN/$name"
	if ! timeout 60 "$OUT/online-db-crash" "$name" "$RUN/$name"; then
		echo "$name: failed"
		failed=$((failed + 1))
	fi
}

run_case p1_create
run_case p1_commit
run_case p1_compact
run_case p2_repair_kill
run_case p2_repair_faults
run_case p2_damage_done

if [ "$failed" -ne 0 ]; then
	echo "online-db-crash: FAIL ($failed)"
	exit 1
fi
echo "online-db-crash: PASS"
