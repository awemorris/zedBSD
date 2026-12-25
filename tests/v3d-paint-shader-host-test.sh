#!/bin/sh
# Compiles the browser's GPU shaders with the Raspberry Pi's shader compiler,
# V3D 4.2 (Pi 4) and 7.1 (Pi 5), from the checked-in headers
# (tests/v3d-paint-shader-host-test.c).  Neither Mesa nor a shader compiler is
# needed.
#
#   sh tests/v3d-paint-shader-host-test.sh [WORKDIR]
#
# Nothing is removed: the modules and the programs stay in WORKDIR (default
# build/tmp/v3d-paint-shader).  The last line is
# `v3d-paint-shader-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/v3d-paint-shader}
CC=${CC:-clang}
PAINT=$ROOT/userland/desktop/libbrowser/paint
COMPILER=$ROOT/src/drivers/gpu/videocore/compiler

# The generated headers whose shaders are compiled, one path each (a header of other shaders is added here).
HEADERS="$PAINT/shaders.h $PAINT/video-shaders.h"
mkdir -p "$WORK/spv"

# The modules of the headers, and each fragment shader's vertex shaders.
# shellcheck disable=SC2086
if ! timeout 300 /usr/bin/python3 -I "$PAINT/shaders/regenerate.py" --extract="$WORK/spv" $HEADERS; then
	echo "v3d-paint-shader-host-test: FAIL"
	exit 1
fi

# Builds one program with a version of the compiler and its own back end: build NAME MASK SOURCE...
build() {
	name=$1
	mask=$2
	shift 2
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -DV3D_VERSION="$mask" \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
	    "$ROOT/tests/v3d-paint-shader-host-test.c" \
	    "$ROOT/src/drivers/gpu/compiler/spirv.c" "$ROOT/src/drivers/gpu/compiler/optimize.c" \
	    "$COMPILER/shader.c" "$COMPILER/shader-analyze.c" "$@" -lm -o "$WORK/$name"
}

status=0
if ! build v3d42 1U "$COMPILER/shader-lower.c" "$COMPILER/shader-output.c" "$COMPILER/shader-schedule.c" "$COMPILER/qpu.c" ||
    ! build v3d71 2U "$COMPILER/shader71-lower.c" "$COMPILER/shader71-output.c" "$COMPILER/shader71-schedule.c" "$COMPILER/qpu71.c"; then
	echo "the test DID NOT BUILD"
	echo "v3d-paint-shader-host-test: FAIL"
	exit 1
fi

# Each version's verdict.
for program in v3d42 v3d71; do
	echo "== $program"
	timeout 600 "$WORK/$program" "$WORK/spv" "$WORK/spv/pairs" || status=1
done

# The test's own verdict.
if [ $status -eq 0 ]; then
	echo "v3d-paint-shader-host-test: PASS"
else
	echo "v3d-paint-shader-host-test: FAIL"
fi
exit $status
