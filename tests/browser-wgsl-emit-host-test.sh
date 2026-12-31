#!/bin/sh
# Builds the host test of the SPIR-V translation with AddressSanitizer and UndefinedBehaviorSanitizer and runs it,
# from the top of the tree: every module goes to spirv-val, to the GPU drivers' front ends
# (tests/browser-wgsl-emit-front.c) and, where the host has lavapipe, is run there with the Khronos validation
# layer's messages counted (tests/browser-wgsl-emit-device.c).  glslc makes the modules the tools' own cases use.
# Each run writes its modules into a new directory, and none is removed.
# Last line: browser-wgsl-emit-host-test: PASS, PASS (not run on a device) or FAIL.
#   sh tests/browser-wgsl-emit-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=browser-wgsl-emit-host-test
out=${1:-build/tmp/$name}
glsl=userland/desktop/libglesv2/glsl
powervr=src/drivers/gpu/powervr/compiler
shaders=$out/shaders
mkdir -p "$out/objects" "$shaders" || exit 1
fail() {
	echo "$name: FAIL ($1)"
	exit 1
}
command -v spirv-val > /dev/null || fail "no spirv-val"
command -v glslc > /dev/null || fail "no glslc"

# The modules the tools are tried with.
cat > "$shaders/compute.comp" <<'EOF'
#version 450
layout(local_size_x = 4) in;
layout(set = 0, binding = 0) readonly buffer In { uint values[]; };
layout(set = 0, binding = 1) buffer Out { uint results[]; };
void main() { uint i = gl_GlobalInvocationID.x; results[i] = values[i] * 3u + 1u; }
EOF
cat > "$shaders/other-binding.comp" <<'EOF'
#version 450
layout(local_size_x = 4) in;
layout(set = 0, binding = 2) readonly buffer In { uint values[]; };
layout(set = 0, binding = 1) buffer Out { uint results[]; };
void main() { uint i = gl_GlobalInvocationID.x; results[i] = values[i]; }
EOF
cat > "$shaders/picture.comp" <<'EOF'
#version 450
layout(local_size_x = 4, local_size_y = 4) in;
layout(set = 0, binding = 0) uniform usampler2D picture;
layout(set = 0, binding = 1, r32ui) uniform writeonly uimage2D written;
layout(set = 1, binding = 0) buffer Out { uint results[]; };
void main()
{
	ivec2 at = ivec2(gl_GlobalInvocationID.xy);
	uint value = texelFetch(picture, at, 0).x;
	imageStore(written, at, uvec4(value + 1u));
	results[at.y * 4 + at.x] = value + 2u;
}
EOF
cat > "$shaders/nested-barrier.comp" <<'EOF'
#version 450
layout(local_size_x = 4) in;
layout(set = 0, binding = 1) buffer Out { uint results[]; };
shared uint held[4];
void main()
{
	for (uint i = 0u; i < 1u; i++) {
		for (uint j = 0u; j < 2u; j++) {
			held[gl_LocalInvocationIndex] = j;
			barrier();
		}
	}
	results[gl_LocalInvocationIndex] = held[0];
}
EOF
cat > "$shaders/draw.vert" <<'EOF'
#version 450
layout(location = 0) in vec2 position;
void main()
{
	gl_Position = vec4(position, 0.0, 1.0);
	gl_PointSize = 1.0;
}
EOF
cat > "$shaders/draw.frag" <<'EOF'
#version 450
layout(set = 0, binding = 0) uniform Colour { vec4 colour; };
layout(location = 0) out vec4 result;
void main() { result = colour; }
EOF
for shader in compute.comp other-binding.comp picture.comp nested-barrier.comp draw.vert draw.frag; do
	case $shader in
	draw.vert) module=draw-vertex ;;
	draw.frag) module=draw-fragment ;;
	*) module=${shader%.comp} ;;
	esac
	glslc --target-env=vulkan1.0 -o "$shaders/$module.spv" "$shaders/$shader" || fail "glslc $shader"
done

sanitize="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The drivers' front ends; their warnings are not this test's.
${CC:-cc} -std=c11 -D_GNU_SOURCE $sanitize -Isrc -Iinclude -I. -c -o "$out/objects/front.o" \
	tests/browser-wgsl-emit-front.c > "$out/front-build.log" 2>&1 || { cat "$out/front-build.log"; fail "build"; }
for source in $powervr/*.c; do
	object=$out/objects/$(basename "$source" .c).o
	${CC:-cc} -std=c11 -D_GNU_SOURCE $sanitize -Isrc -Iinclude -c -o "$object" "$source" \
		>> "$out/front-build.log" 2>&1 || { cat "$out/front-build.log"; fail "build"; }
done

# The test: warnings are errors.  A bundle adds its case file to this list.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE $sanitize -Wall -Wextra -Werror -I. -o "$out/test" \
	tests/$name.c \
	tests/browser-wgsl-emit-tools-cases.c \
	tests/browser-wgsl-emit-device.c \
	$glsl/module.c $glsl/arena.c \
	"$out"/objects/*.o -lvulkan -lm -pthread > "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }

# The run, on lavapipe.
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
VK_ICD_FILENAMES=$VK_DRIVER_FILES
export VK_DRIVER_FILES VK_ICD_FILENAMES
directory=$(mktemp -d "$out/modules.XXXXXX") || exit 1
ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" "$directory" "$shaders" > "$out/test.log" 2>&1
status=$?
cat "$out/test.log"
grep -qE 'ERROR: (Address|Leak)Sanitizer|runtime error:' "$out/test.log" && status=1

# Every module is valid SPIR-V for Vulkan 1.0.
modules=0
for module in "$directory"/*.spv; do
	[ -f "$module" ] || continue
	spirv-val --target-env vulkan1.0 "$module" || { echo "FAIL spirv-val $module"; status=1; }
	modules=$((modules + 1))
done
echo "$modules modules checked by spirv-val"

case $status in
0) [ "$modules" -gt 0 ] || fail "no module"; echo "$name: PASS" ;;
3) echo "$name: PASS (not run on a device)" ;;
*) fail "exit $status" ;;
esac
