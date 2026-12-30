#!/bin/sh
# How many storage buffers, uniform blocks and sampled images the i915 and xe shader compilers take, on the host.
#
# Compiles the compute shaders of tests/gpu-shader-tables/ with glslc, then with tests/gpu-shader-tables-host-test.c
# for each generation of the driver, and checks each kernel against the table below; Mesa's brw_disasm and brw_asm
# (BRW_TOOLS: a Mesa 25.0.7 build's src/intel/compiler) read each kernel back into the same bytes, and on the i915's
# Gen12 the registers three kernels read their buffers' addresses from are compared with the ones their blocks give.
# Last line: gpu-shader-tables-host-test: PASS or FAIL.
#   sh tests/gpu-shader-tables-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/gpu-shader-tables}
mkdir -p "$out" || exit 1
tools=${BRW_TOOLS:-build/mesa-tools/build-asm/src/intel/compiler}
status=0

# The rows of the xe driver are run when its compiler takes the same tables.
with_xe=0

# Name, blocks, sampled images, and what the i915 and the xe do with it (pass or refuse).
table='
buffers-4 4 0 pass pass
buffers-5 5 0 pass pass
buffers-8 8 0 pass pass
buffers-16 16 0 pass pass
full-4 25 0 pass pass
full-8 29 0 pass pass
full-16 37 0 pass pass
full-17 0 0 refuse refuse
range-atomic 5 0 pass pass
odd-storage 4 0 pass pass
odd-uniform 2 0 pass pass
array 1 1 refuse pass
branch 1 1 refuse pass
cube 1 1 refuse pass
cube-array 1 1 refuse pass
fetch 1 1 refuse pass
gather 1 1 refuse pass
gather-compare 1 1 refuse pass
gather-offset 1 1 refuse pass
grad 1 1 refuse pass
integer 1 1 refuse pass
lod 1 1 refuse pass
lod-offset 1 1 refuse pass
loop 1 1 refuse pass
sampler-array 1 4 refuse pass
samples 1 1 refuse pass
shadow 1 1 refuse pass
shadow-array 1 1 refuse pass
shadow-cube 1 1 refuse pass
size 1 1 refuse pass
store-mix 3 1 refuse pass
texel-buffer 1 1 refuse pass
textures-16 1 16 refuse pass
textures-17 0 0 refuse refuse
volume 1 1 refuse pass
volume-grad 1 1 refuse refuse
'

# The registers the i915's Gen12 kernel reads with the scalar region: each
# buffer's address and range, by the blocks' order, and g0.1 of the thread's payload.
registers='
range-atomic g0.1 g1.2 g1.4 g1.5 g1.6 g2 g2.1 g2.2 g2.4 g2.5 g3 g3.1
odd-storage g0.1 g1 g1.1 g1.4 g1.5 g2 g2.1 g2.4 g2.5
odd-uniform g0.1 g1 g1.1 g1.4 g1.5 g1.6
'

# Mesa's tools must be there for the round trip: without them it is reported as not run.
roundtrip=1
if [ ! -x "$tools/brw_disasm" ] || [ ! -x "$tools/brw_asm" ]; then
	roundtrip=0
	echo "NOTE: no brw_disasm/brw_asm under $tools: the disassembly round trip and the register check are NOT RUN"
fi

# The programs: one for each driver.
${CC:-cc} -std=gnu99 -O0 -g -Wall -Wextra -Werror -Wno-unused-function -I include -I . -DHAL_ARCH_AMD64 \
	tests/gpu-shader-tables-host-test.c -lm -o "$out/i915" ||
	{ echo "gpu-shader-tables-host-test: FAIL (build i915)"; exit 1; }
if [ $with_xe -eq 1 ]; then
	${CC:-cc} -std=gnu99 -O0 -g -Wall -Wextra -Werror -Wno-unused-function -I include -I . -DHAL_ARCH_AMD64 -DTEST_XE \
		tests/gpu-shader-tables-host-test.c -lm -o "$out/xe" ||
		{ echo "gpu-shader-tables-host-test: FAIL (build xe)"; exit 1; }
fi

# The disassembler's name of a generation.
mesa_generation() {
	case $1 in
	9) echo skl ;;
	11) echo icl ;;
	12) echo adl ;;
	125) echo mtl ;;
	200) echo lnl ;;
	esac
}

# Reads the kernel back with Mesa's tools into the same bytes.
round_trip() {
	mesa=$(mesa_generation "$2")
	"$tools/brw_disasm" --gen="$mesa" --input-path="$1.bin" > "$1.asm" 2>&1
	if grep -q 'ERROR\|illegal' "$1.asm"; then
		echo "$1: FAIL the disassembler rejects an instruction"
		status=1
		return
	fi
	"$tools/brw_asm" --gen="$mesa" -o "$1.re" "$1.asm" > /dev/null 2>&1
	cmp -s "$1.bin" "$1.re" || { echo "$1: FAIL re-assembled bytes differ"; status=1; }
}

# The registers read with the scalar region, against the ones the blocks give.
check_registers() {
	expected=$(echo "$registers" | sed -n "s/^$1 //p" | tr ' ' '\n' | LC_ALL=C sort -u | tr '\n' ' ')
	[ -n "$expected" ] || return 0
	found=$(grep -o 'g[0-9][0-9]*\(\.[0-9][0-9]*\)*<0,1,0>UD' "$2.asm" | sed 's/<.*//' | LC_ALL=C sort -u | tr '\n' ' ')
	if [ "$found" != "$expected" ]; then
		echo "$1: FAIL registers read: $found"
		echo "$1: expected: $expected"
		status=1
	fi
}

# One module on one generation.
run_one() {
	program=$1
	generation=$2
	name=$3
	blocks=$4
	samplers=$5
	want=$6
	work=$out/$name.$generation
	if [ "$want" = refuse ]; then
		"$out/$program" "$generation" -refuse "$out/$name.spv" > "$work.log" 2>&1 ||
			{ cat "$work.log"; echo "$name ($generation): FAIL"; status=1; }
		return
	fi
	if ! "$out/$program" "$generation" "$out/$name.spv" "$blocks" "$samplers" "$work.bin" > "$work.log" 2>&1; then
		grep -v ': block ' "$work.log"
		echo "$name ($generation): FAIL"
		status=1
		return
	fi
	[ $roundtrip -eq 1 ] || return 0
	round_trip "$work" "$generation"
	if [ "$generation" = 12 ]; then
		check_registers "$name" "$work"
	fi
}

# Every module of the table, on every generation.
count=0
while read -r name blocks samplers i915 xe; do
	[ -n "$name" ] || continue
	count=$((count + 1))
	if ! glslc --target-env=vulkan1.0 -fshader-stage=compute -o "$out/$name.spv" "tests/gpu-shader-tables/$name.comp"; then
		echo "$name: FAIL glslc"
		status=1
		continue
	fi
	for generation in 9 11 12; do
		run_one i915 $generation "$name" "$blocks" "$samplers" "$i915"
	done
	if [ $with_xe -eq 1 ]; then
		for generation in 125 200; do
			run_one xe $generation "$name" "$blocks" "$samplers" "$xe"
		done
	fi
done <<TABLE
$table
TABLE

# Every module of the directory has a row.
files=$(ls tests/gpu-shader-tables/*.comp | wc -l)
[ "$files" -eq "$count" ] || { echo "FAIL $files shaders, $count rows"; status=1; }

if [ $status -ne 0 ]; then
	echo "gpu-shader-tables-host-test: FAIL"
else
	echo "gpu-shader-tables-host-test: PASS"
fi
exit $status
