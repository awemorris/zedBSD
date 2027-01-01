#!/bin/sh
# Builds tests/wayland-subsurface-release-host-test.c with the compositor's
# subsurface.c, objects.c, protocol.c, viewport.c, display.c and client-units.c, with ASan and
# UBSan, and runs it, from the top of the tree.  The rest of the compositor is
# made here: a function that reports 0 for each name still undefined.
# SUBSURFACE_C names another subsurface.c to check.
# Last line: wayland-subsurface-release-host-test: PASS or FAIL.
#   sh tests/wayland-subsurface-release-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=wayland-subsurface-release-host-test
out=${1:-build/tmp/wayland-subsurface-release}
desktop=userland/desktop/wayland
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$desktop"
mkdir -p "$out"

# The objects of the test and of the compositor's files it checks.
objects=
for source in "tests/$name.c" "${SUBSURFACE_C:-$desktop/subsurface.c}" "$desktop/objects.c" "$desktop/protocol.c" \
    "$desktop/viewport.c" "$desktop/display.c" "$desktop/client-units.c"; do
	object=$out/$(basename "$source" .c).o
	${CC:-cc} $flags -c "$source" -o "$object" || { echo "$name: FAIL (build)"; exit 1; }
	objects="$objects $object"
done

# The compositor's other functions, each reporting 0.
nm -g --defined-only $objects | awk 'NF == 3 { print $3 }' | LC_ALL=C sort -u > "$out/defined"
nm -u $objects | awk '$1 == "U" && $2 ~ /^(k(wl|l)|glass)_/ { print $2 }' | LC_ALL=C sort -u > "$out/wanted"
LC_ALL=C comm -23 "$out/wanted" "$out/defined" |
	awk '{ printf "long %s(void);\nlong\n%s(void)\n{\n\treturn 0;\n}\n", $1, $1 }' > "$out/others.c"
${CC:-cc} -O1 -c "$out/others.c" -o "$out/others.o" || { echo "$name: FAIL (build)"; exit 1; }

${CC:-cc} $flags $objects "$out/others.o" -pthread -lm -o "$out/test" || { echo "$name: FAIL (link)"; exit 1; }
timeout 60 "$out/test"
