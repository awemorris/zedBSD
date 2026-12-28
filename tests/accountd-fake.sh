#!/bin/sh
# Builds tests/accountd-fake.c, the stand-in for the account daemon, and shows
# one way to use it (the whole usage is at the head of the source).
#
#   sh tests/accountd-fake.sh OUTDIR
#
# Nothing is removed.  The last line is "accountd-fake: PASS" or a failure of
# the compiler.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=$1
CC=${CC:-cc}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)

"$CC" -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I"$ROOT" -I"$ROOT/apps/keiland/include" \
	"$ROOT/tests/accountd-fake.c" "$ROOT/userland/desktop/accountd/protocol.c" \
	-o "$OUT/accountd-fake"

cat <<EOF
built: $OUT/accountd-fake
example (the socket's path must be absolute and 100 bytes at most):
  printf '0123456789abcdef0123456789abcdef\t3\t7\t0\tuser@example.com\tUser\ttoken-a\t3600\n' > $OUT/accounts.txt
  $OUT/accountd-fake -s $OUT/fake.sock -f $OUT/accounts.txt &
  KL_ACCOUNTD_SOCKET=$OUT/fake.sock PROGRAM
  kill -HUP %1    # after editing accounts.txt
accountd-fake: PASS
EOF
