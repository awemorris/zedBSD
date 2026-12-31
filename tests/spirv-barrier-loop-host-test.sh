#!/bin/sh
# Workgroup barriers in loops through the SPIR-V parser, on the host: compiles the compute shaders of
# tests/spirv-barrier-loop/ with glslc, then tests/spirv-barrier-loop-host-test.c with ASan and UBSan, which
# runs each accepted one split into threads of every width and checks the refusal of the others.
# Last line: spirv-barrier-loop-host-test: PASS or FAIL.
#   sh tests/spirv-barrier-loop-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/spirv-barrier-loop}
mkdir -p "$out" || exit 1
modules=
for source in tests/spirv-barrier-loop/*.comp; do
	name=$(basename "$source" .comp)
	glslc --target-env=vulkan1.0 -fshader-stage=compute -o "$out/$name.spv" "$source" ||
		{ echo "spirv-barrier-loop-host-test: FAIL (glslc $name)"; exit 1; }
	modules="$modules $out/$name.spv"
done
${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Isrc -Iinclude -I. \
    tests/spirv-barrier-loop-host-test.c -o "$out/test" ||
	{ echo "spirv-barrier-loop-host-test: FAIL (build)"; exit 1; }
if ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" $modules; then
	echo "spirv-barrier-loop-host-test: PASS"
else
	echo "spirv-barrier-loop-host-test: FAIL"
	exit 1
fi
