#!/bin/sh
# Builds and runs the host check of the suspended state's configures, with
# the compositor's suspended.c, suspended-rules.c, protocol.c, toplevel.c,
# shell.c, display.c and client-units.c, with ASan and UBSan.  The rest of
# the compositor is made here: a function that reports 0 for each name still
# undefined.
#
#   sh tests/wayland-suspended-configure-host-test.sh [WORKDIR]
#
# PROTOCOL_C names another protocol.c to check.
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-suspended-configure}
CC=${CC:-cc}
NAME=wayland-suspended-configure-host-test
DESKTOP=userland/desktop/wayland
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$DESKTOP -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The objects of the test and of the compositor's files it checks.
objects=
for source in "tests/$NAME.c" "$DESKTOP/suspended.c" "$DESKTOP/suspended-rules.c" "${PROTOCOL_C:-$DESKTOP/protocol.c}" \
    "$DESKTOP/toplevel.c" "$DESKTOP/shell.c" "$DESKTOP/display.c" "$DESKTOP/client-units.c"; do
	object=$WORK/$(basename "$source" .c).o
	$CC $FLAGS -c "$source" -o "$object"
	objects="$objects $object"
done

# The compositor's other functions, each reporting 0.
nm -g --defined-only $objects | awk 'NF == 3 { print $3 }' | LC_ALL=C sort -u > "$WORK/defined"
nm -u $objects | awk '$1 == "U" && $2 ~ /^(k(wl|l)|glass)_/ { print $2 }' | LC_ALL=C sort -u > "$WORK/wanted"
LC_ALL=C comm -23 "$WORK/wanted" "$WORK/defined" |
	awk '{ printf "long %s(void);\nlong\n%s(void)\n{\n\treturn 0;\n}\n", $1, $1 }' > "$WORK/others.c"
$CC -O1 -c "$WORK/others.c" -o "$WORK/others.o"

# Vulkan and the other libraries of the paths not reached stay unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all $objects "$WORK/others.o" -pthread -lm -o "$WORK/test"
timeout 60 "$WORK/test"
