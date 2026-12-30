#!/bin/sh
# Builds and runs the host check of userland/desktop/wayland/online-daemons.c
# under ASan+UBSan.
#
#   sh tests/wayland-online-daemons-host-test.sh OUTDIR
#
# The last line is "online-daemons: PASS" or "online-daemons: FAIL (number)".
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
export TMPDIR="$OUT"
cd "$ROOT"

WAYLAND=userland/desktop/wayland
# The default table's programs are looked for in OUTDIR, where the test puts them.
CFLAGS="-std=c11 -D_GNU_SOURCE -DKEILAND_LIBEXECDIR=\"$OUT\" -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=address,undefined -I. -I$WAYLAND -Iapps/keiland/include"
failures=0

# spawn.c as it is, its functions renamed so that the test's stand-ins can start the daemons.
$CC $CFLAGS -Dkwl_spawn=spawn_real -Dkwl_spawn_lent=spawn_real_lent -Dkwl_spawn_connected=spawn_real_connected \
	-c "$WAYLAND/spawn.c" -o "$OUT/spawn.o"

$CC $CFLAGS -Wl,--wrap=kill,--wrap=socketpair \
	tests/wayland-online-daemons-host-test.c \
	"$WAYLAND/online-daemons.c" "$OUT/spawn.o" \
	-o "$OUT/online-daemons-test"

if ! timeout 60 "$OUT/online-daemons-test" "$OUT" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"
if grep -q -E 'WARNING: AddressSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "a sanitizer reported (see $OUT/run.log)"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "online-daemons: FAIL ($failures)"
	exit 1
fi
echo "online-daemons: PASS"
