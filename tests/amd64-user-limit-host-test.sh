#!/bin/sh
# Checks the end of user space of the amd64 hardware layer.
#
#   sh tests/amd64-user-limit-host-test.sh [ROOT [BUILD_DIR]]
#
# Reads AMD64_USER_LIMIT out of ROOT/src/hal/x86_64/space.c (default ROOT:
# this tree), runs tests/amd64-user-limit-host-test.c with that value, and
# checks in the source that the build guards the value (a static assertion),
# that the value is defined once, and that hal_space_get_user_range() and the
# map check use the macro instead of a number of their own.  The last line
# is PASS or FAIL; exits 1 on failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")/.." && pwd)
ROOT=${1:-$HERE}
OUT=${2:-$HERE/build/tmp/amd64-user-limit}
S=$ROOT/src/hal/x86_64/space.c
fail=0
mkdir -p "$OUT"

ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# The value, defined exactly once.
n=$(grep -cE '^#define AMD64_USER_LIMIT[[:space:]]' "$S")
if [ "$n" -eq 1 ]; then ok "AMD64_USER_LIMIT is defined once"; else bad "AMD64_USER_LIMIT is defined $n times"; fi
value=$(sed -n 's/^#define AMD64_USER_LIMIT[[:space:]]\{1,\}\(0x[0-9a-fA-F]*\)ULL[[:space:]]*$/\1ULL/p' "$S")
if [ -z "$value" ]; then
	bad "AMD64_USER_LIMIT is a hexadecimal constant"
	echo FAIL
	exit 1
fi

# The value itself.
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -DUSER_LIMIT_VALUE="$value" \
    "$HERE/tests/amd64-user-limit-host-test.c" -o "$OUT/test" ||
	{ echo "FAIL (build)"; exit 1; }
if timeout 60 "$OUT/test"; then ok "limit value"; else bad "limit value"; fi

# The build guards the value.
if grep -qE 'AMD64_USER_LIMIT <= 0x0000800000000000ULL - PAGE_SIZE' "$S"; then
	ok "static assertion keeps a page below the hole"
else
	bad "static assertion keeps a page below the hole"
fi

# The range published and the range enforced come from the macro.
if awk '/^hal_space_get_user_range\(/ { inside = 1 } inside && /\*limit = AMD64_USER_LIMIT;/ { found = 1 } inside && /^}/ { exit } END { exit !found }' "$S"; then
	ok "hal_space_get_user_range() publishes the macro"
else
	bad "hal_space_get_user_range() publishes the macro"
fi
if [ "$(grep -c 'address >= AMD64_USER_LIMIT' "$S")" -ge 1 ] &&
    [ "$(grep -c 'size > AMD64_USER_LIMIT - address' "$S")" -ge 1 ]; then
	ok "the map check uses the macro"
else
	bad "the map check uses the macro"
fi

if [ $fail -eq 0 ]; then echo PASS; else echo FAIL; fi
exit $fail
