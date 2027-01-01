#!/bin/sh
# How many storage buffers, uniform blocks and sampled images, and how large a constant table, the i915 and xe shader
# compilers take, on the host.
#
# Compiles the compute shaders of tests/gpu-shader-tables/ with glslc, then with tests/gpu-shader-tables-host-test.c
# for each generation of each driver, and checks each kernel against the table below; Mesa's brw_disasm and brw_asm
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
constant-256 1 0 pass pass
constant-257 0 0 refuse refuse
computed-257 0 0 refuse refuse
range-atomic 5 0 pass pass
odd-storage 4 0 pass pass
odd-uniform 2 0 pass pass
array 1 1 pass pass
branch 1 1 pass pass
cube 1 1 pass pass
cube-array 1 1 pass pass
fetch 1 1 pass pass
gather 1 1 pass pass
gather-compare 1 1 pass pass
gather-offset 1 1 pass pass
grad 1 1 pass pass
integer 1 1 pass pass
lod 1 1 pass pass
lod-offset 1 1 pass pass
loop 1 1 pass pass
sampler-array 1 4 pass pass
samples 1 1 pass pass
samples-array 1 1 pass pass
shadow 1 1 pass pass
shadow-array 1 1 pass pass
shadow-cube 1 1 pass pass
size 1 1 pass pass
store-mix 3 1 pass pass
texel-buffer 1 1 pass pass
textures-16 1 16 pass pass
textures-17 0 0 refuse refuse
volume 1 1 pass pass
volume-grad 1 1 pass refuse
'

# The registers the i915's Gen12 kernel reads with the scalar region: each
# buffer's address and range, by the blocks' order, and g0.1 of the thread's payload.
registers='
range-atomic g0.1 g1.2 g1.4 g1.5 g1.6 g2 g2.1 g2.2 g2.4 g2.5 g3 g3.1
odd-storage g0.1 g1 g1.1 g1.4 g1.5 g2 g2.1 g2.4 g2.5
odd-uniform g0.1 g1 g1.1 g1.4 g1.5 g1.6
'

# The descriptor of the i915's message that fetches one sample of a multisampled image: ld2dms_w (type 28) of five
# registers, the sample, two control words, u and v, and of six with an array's layer.
fetches='
samples 0a43c001
samples-array 0c43c001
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
${CC:-cc} -std=gnu99 -O0 -g -Wall -Wextra -Werror -Wno-unused-function -I include -I . -DHAL_ARCH_AMD64 -DTEST_XE \
	tests/gpu-shader-tables-host-test.c -lm -o "$out/xe" ||
	{ echo "gpu-shader-tables-host-test: FAIL (build xe)"; exit 1; }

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

# The descriptor of the fetch from a multisampled image: the last word of the message before Gen12; on Gen12 that word
# holds the descriptor's bits 19 to 11, the message type and the SIMD mode.
check_fetch() {
	expected=$(echo "$fetches" | sed -n "s/^$1 //p")
	[ -n "$expected" ] || return 0
	if [ "$2" = 12 ]; then
		expected=00f00000
	fi
	found=$(od -An -v -tx4 -w16 "$3.bin" | awk '$1 ~ /31$/ { print $4 }' | grep -c "^$expected\$")
	if [ "$found" != 1 ]; then
		echo "$1 ($2): FAIL $found messages with the word $expected, expected 1"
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
	if [ "$program" = i915 ]; then
		check_fetch "$name" "$generation" "$work"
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
	for generation in 125 200; do
		run_one xe $generation "$name" "$blocks" "$samplers" "$xe"
	done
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
