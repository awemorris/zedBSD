#!/bin/sh
# Semantic host test for the V3D 7.1 shader compiler's indirect uniform block
# reads, fragment input register release and block-load sinking
# (tests/v3d-loop-shader-host-test.c).  glslc compiles the shaders of
# tests/v3d-loop-shader/; Mesa is not needed.
#
#   sh tests/v3d-loop-shader-host-test.sh [WORKDIR]
#
# Nothing is removed: the modules, binaries and mutation sources stay in
# WORKDIR (default build/tmp/v3d-loop-shader).  The last line is
# `v3d-loop-shader-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/v3d-loop-shader}
CC=${CC:-clang}
CFLAGS=${CFLAGS:-}
PAINT=$ROOT/userland/desktop/libbrowser/paint
COMPILER=$ROOT/src/drivers/gpu/videocore/compiler

mkdir -p "$WORK/spv" "$WORK/mut-loop" "$WORK/mut-clamp/drivers/gpu/videocore/compiler"

# Extracts the checked-in SPIR-V modules of the browser and of mview.
if ! timeout 120 /usr/bin/python3 -I "$PAINT/shaders/regenerate.py" --extract="$WORK/spv" "$PAINT/shaders.h" \
    "$ROOT/userland/tests/mview/shaders.h"; then
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

# The shaders of this test, which glslc leaves without a store at a declaration.
for source in "$ROOT"/tests/v3d-loop-shader/*.frag; do
	if ! glslc --target-env=vulkan1.0 -fshader-stage=fragment -o "$WORK/spv/$(basename "$source" .frag).spv" "$source"; then
		echo "v3d-loop-shader-host-test: FAIL"
		exit 1
	fi
done

# Compiles the shared compiler objects once so the normal and mutant builds link quickly.
compile_obj() {
	src=$1
	obj=$2
	# shellcheck disable=SC2086
	"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" -c "$src" -o "$obj"
}

if ! compile_obj "$ROOT/src/drivers/gpu/compiler/spirv.c" "$WORK/spirv.o" ||
    ! compile_obj "$ROOT/src/drivers/gpu/compiler/optimize.c" "$WORK/optimize.o" ||
    ! compile_obj "$COMPILER/shader-analyze.c" "$WORK/shader-analyze.o" ||
    ! compile_obj "$COMPILER/shader71-lower.c" "$WORK/shader71-lower.o" ||
    ! compile_obj "$COMPILER/shader71-output.c" "$WORK/shader71-output.o" ||
    ! compile_obj "$COMPILER/shader71-schedule.c" "$WORK/shader71-schedule.o" ||
    ! compile_obj "$COMPILER/qpu71.c" "$WORK/qpu71.o"; then
	echo "the shared objects DID NOT BUILD"
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

SHARED_OBJS="$WORK/spirv.o $WORK/optimize.o $WORK/shader71-lower.o $WORK/shader71-output.o $WORK/shader71-schedule.o $WORK/qpu71.o"

# Builds the normal V3D 7.1 semantic test binary.
# shellcheck disable=SC2086
if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/v3d-loop-shader-host-test.c" \
    "$WORK/shader-analyze.o" $SHARED_OBJS -lm -o "$WORK/v3d-loop-shader-host-test"; then
	echo "the test DID NOT BUILD"
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

status=0
echo "== semantic equivalence and unit tests"
timeout 60 "$WORK/v3d-loop-shader-host-test" "$WORK/spv" || status=1

# Generates two single-change mutants in WORKDIR to confirm the test catches regressions.
if ! /usr/bin/python3 -I - "$COMPILER" "$WORK" <<'PY'
import os
import sys

compiler_dir = sys.argv[1]
work_dir = sys.argv[2]

# Mutant 1: remove the fragment LOAD_INPUT loop-liveness rule from shader-analyze.c.
with open(os.path.join(compiler_dir, "shader-analyze.c"), "r", encoding="utf-8") as f:
    analyze_src = f.read()

target_loop = (
    "\t\t\tif (scalar->definition >= begin) {\n"
    "\t\t\t\tif (ir->stage != DRV_GPU_STAGE_FRAGMENT)\n"
    "\t\t\t\t\tcontinue;\n"
    "\t\t\t\tif (ir->instructions[scalar->definition].op != DRV_GPU_IR_LOAD_INPUT)\n"
    "\t\t\t\t\tcontinue;\n"
    "\t\t\t\tif (ir->instructions[scalar->definition].location >= 16U)\n"
    "\t\t\t\t\tcontinue;\n"
    "\t\t\t}"
)
if target_loop not in analyze_src:
    sys.stderr.write("mut-loop target block not found in shader-analyze.c\n")
    sys.exit(1)
mut_analyze = analyze_src.replace(target_loop, "\t\t\tif (scalar->definition >= begin)\n\t\t\t\tcontinue;", 1)
with open(os.path.join(work_dir, "mut-loop", "shader-analyze.c"), "w", encoding="utf-8") as f:
    f.write(mut_analyze)

# Mutant 2: remove the UNSIGNED_MINIMUM clamp in block_address() of shader-compute.inc.
mut_clamp_dir = os.path.join(work_dir, "mut-clamp", "drivers", "gpu", "videocore", "compiler")
for name in ("shader.c", "shader-image.inc"):
    with open(os.path.join(compiler_dir, name), "r", encoding="utf-8") as f:
        data = f.read()
    with open(os.path.join(mut_clamp_dir, name), "w", encoding="utf-8") as f:
        f.write(data)

with open(os.path.join(compiler_dir, "shader-compute.inc"), "r", encoding="utf-8") as f:
    compute_src = f.read()

marker = "\nblock_address(\n"
pos = compute_src.find(marker)
if pos < 0:
    sys.stderr.write("block_address definition not found in shader-compute.inc\n")
    sys.exit(1)
target_clamp = "error = emit(compiler, BCM2711_QPU_UNSIGNED_MINIMUM, address, bcm2711_shader_rf(limit), offset);"
cpos = compute_src.find(target_clamp, pos)
if cpos < 0:
    sys.stderr.write("mut-clamp target line not found in block_address\n")
    sys.exit(1)
replacement_clamp = "error = emit(compiler, BCM2711_QPU_MOVE, address, offset, bcm2711_shader_bits(0));"
mut_compute = compute_src[:cpos] + replacement_clamp + compute_src[cpos + len(target_clamp):]
with open(os.path.join(mut_clamp_dir, "shader-compute.inc"), "w", encoding="utf-8") as f:
    f.write(mut_compute)
PY
then
	echo "failed to generate mutation test sources"
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

# Builds and runs Mutant 1 (must FAIL).
# shellcheck disable=SC2086
if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/v3d-loop-shader-host-test.c" \
    "$WORK/mut-loop/shader-analyze.c" $SHARED_OBJS -lm -o "$WORK/mut-loop-test"; then
	echo "mut-loop DID NOT BUILD"
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

echo "== mutation check 1: loop input liveness removed (must fail)"
if timeout 60 "$WORK/mut-loop-test" "$WORK/spv" --mutate-loop; then
	echo "FAIL: mut-loop unexpectedly passed"
	status=1
else
	echo "PASS: mut-loop caught as expected"
fi

# Builds and runs Mutant 2 (must FAIL).
# shellcheck disable=SC2086
if ! "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter $CFLAGS \
    -I"$WORK/mut-clamp" -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/v3d-loop-shader-host-test.c" \
    "$WORK/shader-analyze.o" $SHARED_OBJS -lm -o "$WORK/mut-clamp-test"; then
	echo "mut-clamp DID NOT BUILD"
	echo "v3d-loop-shader-host-test: FAIL"
	exit 1
fi

echo "== mutation check 2: indirect block clamp removed (must fail)"
if timeout 60 "$WORK/mut-clamp-test" "$WORK/spv" --mutate-clamp; then
	echo "FAIL: mut-clamp unexpectedly passed"
	status=1
else
	echo "PASS: mut-clamp caught as expected"
fi

if [ $status -eq 0 ]; then
	echo "v3d-loop-shader-host-test: PASS"
else
	echo "v3d-loop-shader-host-test: FAIL"
fi
exit $status
