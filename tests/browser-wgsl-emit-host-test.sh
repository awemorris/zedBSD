#!/bin/sh
# Builds the host test of the SPIR-V translation with AddressSanitizer and UndefinedBehaviorSanitizer and runs it,
# from the top of the tree: every module goes to spirv-val, to the GPU drivers' front ends
# (tests/browser-wgsl-emit-front.c) and, where the host has lavapipe, is run there with the Khronos validation
# layer's messages counted (tests/browser-wgsl-emit-device.c).  glslc makes the modules the tools' own cases use.
# Each translation's allocations are failed one by one.  Each run writes its modules into a new directory, and none
# is removed.  --fuzz SECONDS runs libFuzzer for that long instead, translating every entry point of the sources it
# makes and checking each module with SPIRV-Tools.
# Last line: browser-wgsl-emit-host-test: PASS, PASS (not run on a device) or FAIL.
#   sh tests/browser-wgsl-emit-host-test.sh [--fuzz SECONDS] [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=browser-wgsl-emit-host-test
fuzz=
if [ "${1:-}" = --fuzz ]; then
	fuzz=$2
	shift 2
fi
out=${1:-build/tmp/$name}
glsl=userland/desktop/libglesv2/glsl
powervr=src/drivers/gpu/powervr/compiler
shaders=$out/shaders
mkdir -p "$out/objects" "$shaders" || exit 1
fail() {
	echo "$name: FAIL ($1)"
	exit 1
}

# The translation and what it needs: the reader, the check, the validation and the SPIR-V module builder.  The
# translation, the builder, the entry points' inputs and outputs and the array they grow are compiled with the test's
# allocator, so that each of a translation's allocations can be made to fail.
directory=userland/desktop/libbrowser
wrapped="wgsl/emit.c wgsl/emit-type.c wgsl/emit-stage.c wgsl/emit-expression.c wgsl/emit-statement.c wgsl/emit-path.c wgsl/emit-memory.c wgsl/emit-resource.c wgsl/emit-sync.c wgsl/emit-sample.c wgsl/emit-texel.c wgsl/emit-binding.c wgsl/emit-operator.c wgsl/emit-convert.c wgsl/emit-builtin.c wgsl/emit-pack.c wgsl/emit-call.c wgsl/emit-flow.c wgsl/override.c wgsl/entry.c base/vector.c"
plain="wgsl/lexer.c wgsl/number.c wgsl/template.c wgsl/tree.c wgsl/parse.c wgsl/parse-expression.c wgsl/parse-statement.c wgsl/names.c wgsl/symbols.c wgsl/predeclared.c wgsl/type.c wgsl/layout.c wgsl/declare.c wgsl/type-name.c wgsl/constant.c wgsl/expression.c wgsl/operator.c wgsl/call.c wgsl/construct.c wgsl/access.c wgsl/statement.c wgsl/value.c wgsl/scalar.c wgsl/half.c wgsl/builtin.c wgsl/builtin-texture.c wgsl/evaluate.c wgsl/evaluate-math.c wgsl/evaluate-pack.c wgsl/validate.c wgsl/flow.c wgsl/attribute.c wgsl/attribute-io.c wgsl/uses.c wgsl/shader-stage.c wgsl/memory.c wgsl/handles.c wgsl/uniform.c wgsl/uniform-expression.c wgsl/uniform-statement.c wgsl/uniform-join.c base/buffer.c base/utf.c vm/number.c js/unicode-props-table.c"
# The effects' marking, which the test compiles under another name so that its cases can mark nodes of their own.
effects=wgsl/emit-effect.c
language="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -I. -I$directory"

# The libFuzzer run: everything compiled for coverage, from a few shaders and a dictionary.
if [ -n "$fuzz" ]; then
	sources="$glsl/module.c $glsl/arena.c"
	for source in $wrapped $effects $plain; do
		sources="$sources $directory/$source"
	done
	tools=/usr/lib/x86_64-linux-gnu/libSPIRV-Tools.a
	[ -f "$tools" ] || fail "no SPIRV-Tools library"
	mkdir -p "$out/corpus" || fail "mkdir"
	printf '@compute @workgroup_size(1) fn main() { let a = true; let n = 7i; let m = mat2x2f(1.0, 2.0, 3.0, 4.0); let v = vec2f(f32(n), 2.0); _ = (a && !a) || (bool(n / (n - 7i)) && v.x %% 0.5 > 0.0); _ = m * v; _ = v * m; _ = m * m - m; _ = vec2i(v) << vec2u(u32(n)); _ = vec2<bool>(v); }' > "$out/corpus/f"
	printf '@vertex fn v(@location(0) p: vec4f, @builtin(vertex_index) i: u32) -> @builtin(position) @invariant vec4f { let k = p.xy * 2.0; return vec4f(k, p.z, p.w); }' > "$out/corpus/a"
	printf 'struct V { @builtin(position) p: vec4f, @location(0) @interpolate(linear, centroid) a: vec3f, @location(1) @interpolate(flat) b: u32 } @vertex fn v() -> V { return V(vec4f(), vec3f(1.0), 4u); } @fragment fn f(v: V) -> @location(0) vec4f { _ = v.b; return vec4f(v.a, 1.0); }' > "$out/corpus/b"
	printf 'struct S { c: vec2f, d: u32 } struct T { a: i32, b: S } @compute @workgroup_size(2) fn m(@builtin(global_invocation_id) g: vec3u) { let t = T(5, S(vec2f(0.0, 1.0), g.x)); let a = array<i32, 3>(1, 2, -1); let m = mat2x2f(1.0, 2.0, 3.0, 4.0); _ = -t.a * 2 + a[1]; _ = t.b.c.yx; }' > "$out/corpus/c"
	printf '@fragment fn f(@builtin(position) p: vec4f, @builtin(sample_mask) m: u32, @builtin(front_facing) r: bool) -> @builtin(frag_depth) f32 { const k = 2.0; { let q = p.wzyx / k - 1.0; return q[2]; } }' > "$out/corpus/d"
	printf 'struct U { k: f32, v: vec3f, m: mat3x3f, a: array<vec4f, 3> } struct S { x: u32, a: array<mat3x3f, 2>, t: array<vec3f> } @group(0) @binding(0) var<uniform> u: U; @group(0) @binding(1) var<storage, read_write> s: S; @group(0) @binding(2) var<storage> i: array<i32>; const L = array<u32, 3>(1u, 2u, 3u); @compute @workgroup_size(1) fn main(@builtin(global_invocation_id) g: vec3u) { let p = &s.a[i[0]]; (*p)[i[1]][g.x] = u.k; s.t[i[2]] = u.m[i[3]] * u.a[g.x].xyz; s.x = L[i[4]]; let q = &u.v; _ = q.xy; _ = &s.t[1000]; }' > "$out/corpus/e"
	printf '@group(0) @binding(0) var<storage, read_write> s: array<f32>; @group(0) @binding(1) var<storage, read_write> t: array<vec4i>; @compute @workgroup_size(1) fn main() { let v = vec3f(s[0], s[1], s[2]); let w = vec3i(t[0].xyz); let m = mat3x3f(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 10.0) * s[3]; s[4] = dot(normalize(v), reflect(v, cross(v, v))) + distance(v, v) + length(s[5]) + determinant(transpose(m)); s[6] = smoothstep(s[7], s[8], clamp(sin(s[9]), s[10], fma(s[11], mix(s[12], s[13], s[14]), pow(s[15], 2.0)))); t[1] = vec4i(clamp(w, abs(w), sign(w)), dot(w, max(w, min(w, w)))); t[2] = select(t[3], t[4], all(vec3<bool>(w)) || any(vec2<bool>(w.xy))); }' > "$out/corpus/g"
	printf '@group(0) @binding(0) var<storage, read_write> s: array<u32>; @fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f { let n = vec2i(i32(s[0]), i32(s[1])); _ = countLeadingZeros(n) + countTrailingZeros(n) + firstLeadingBit(n) + firstTrailingBit(n) + reverseBits(countOneBits(n)); _ = insertBits(extractBits(n, s[2], s[3]), n, s[4], s[5]); _ = dot4U8Packed(s[6], s[7]) + u32(dot4I8Packed(s[6], s[7])); _ = pack4x8snorm(p) + pack4x8unorm(p) + pack2x16snorm(p.xy) + pack2x16unorm(p.xy) + pack2x16float(p.xy); _ = pack4xI8(vec4i(n, n)) + pack4xU8Clamp(vec4u(vec4i(n, n))) + pack4xI8Clamp(vec4i(n, n)) + pack4xU8(vec4u(1u)); _ = unpack4xI8(s[8]).x + i32(unpack4xU8(s[8]).y); _ = unpack4x8snorm(s[9]) + unpack4x8unorm(s[9]) + vec4f(unpack2x16snorm(s[9]), unpack2x16unorm(s[9])) + vec4f(unpack2x16float(s[9]), quantizeToF16(p.zw)); let f = frexp(p.xyz); let m = modf(p.x); return vec4f(ldexp(f.fract, f.exp), m.fract + m.whole + dpdx(p.x) + dpdyFine(p.y) + fwidthCoarse(p.z)); }' > "$out/corpus/h"
	printf '@group(0) @binding(0) var<storage, read_write> s: array<u32>; fn g(a: u32) -> u32 { var k = 0u; loop { switch a + k { case 1u, default: { if k > 3u { return k; } } case 2u: { continue; } case 3u: { break; } } continuing { k++; break if k > 5u; } } return k; } @compute @workgroup_size(1) fn main() { for (var i = 0u; i < s[0]; i++) { while s[1] > i { s[2] += g(i); if s[2] > 9u { break; } } } }' > "$out/corpus/j"
	printf '@group(0) @binding(0) var<storage, read_write> s: array<u32>; fn d(x: f32) { if x > 1.0 { discard; } } @fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f { for (var i = 0i; i < 3i; i++) { d(p.x); } switch i32(p.y) { case -1, 4: { discard; } default: { } } s[0] = 1u; return vec4f(dpdx(p.x)); }' > "$out/corpus/k"
	printf 'var<private> g: u32 = 3u; struct S { a: u32, b: array<u32, 2> } fn h(p: ptr<function, u32>, k: u32) -> u32 { if k > 1u { return *p; } else if k == 1u { *p += k; } return g; } @compute @workgroup_size(1) fn main() { var x = 1u; var s: S; s.b[h(&x, 2u)] += h(&s.a, x); x++; g -= x; if x > 0u { var y = vec3f(); y.x += 2.0; } h(&x, 0u); }' > "$out/corpus/i"
	printf 'struct I { m: mat3x2f, k: u32 } struct U { a: mat2x2f, b: array<mat4x2f, 2>, c: I } struct W { a: mat2x3f, b: array<array<i32, 2>, 3>, c: I } @group(0) @binding(0) var<uniform> u: U; @group(0) @binding(1) var<storage, read_write> w: W; @group(0) @binding(2) var<storage, read_write> t: U; fn f(k: i32) -> array<vec2f, 3> { return array(vec2f(f32(k)), vec2f(1.0), vec2f()); } @compute @workgroup_size(1) fn main() { var v = w; v.a = mat2x3f(vec3f(f32(v.c.k)), vec3f()); w = v; let c = u.c; t.c = c; t.a = u.a; t.b = u.b; let i = i32(w.b[0][0]); w.c.m = mat3x2f(u.a[i], u.b[i][i], vec2f(u.b[1][i].y, u.a[1][1])); w.c.k = bitcast<u32>(f(i)[i].x); _ = bitcast<vec2i>(u.a[0]) ; _ = I(mat3x2f(1.0, 2.0, 3.0, 4.0, 5.0, 6.0), u32(i)).m[i]; _ = array<array<f32, 2>, 2>()[i][i]; }' > "$out/corpus/j"
	printf 'struct S { a: atomic<i32>, v: vec3<bool> } var<workgroup> w: array<atomic<u32>, 4>; var<workgroup> b: array<bool, 5>; var<workgroup> s: S; @group(0) @binding(0) var<storage, read_write> t: array<atomic<u32>>; @compute @workgroup_size(2) fn main(@builtin(local_invocation_index) i: u32) { atomicAdd(&w[i], 1u); workgroupBarrier(); storageBarrier(); let r = atomicCompareExchangeWeak(&t[i], 0u, atomicLoad(&w[0])); atomicStore(&s.a, i32(r.old_value)); b[i] = r.exchanged; s.v = vec3<bool>(b[1]); let n = workgroupUniformLoad(&s.a); for (var k = 0i; k < n; k++) { workgroupBarrier(); } atomicMax(&t[arrayLength(&t) - 1u], 2u); _ = atomicExchange(&t[0], 1u) + atomicSub(&t[1], 1u) + atomicMin(&t[1], 1u) + atomicAnd(&t[1], 1u) + atomicOr(&t[1], 1u) + atomicXor(&t[1], 1u); }' > "$out/corpus/l"
	printf '@group(0) @binding(0) var<storage, read_write> s: atomic<i32>; @fragment fn fs(@builtin(position) p: vec4f) { if p.x > 1.0 { discard; } _ = atomicAdd(&s, 1); var r = atomicCompareExchangeWeak(&s, 0, 1); _ = r.exchanged; }' > "$out/corpus/m"
	printf '@group(0) @binding(0) var t: texture_2d_array<f32>; @group(0) @binding(1) var d: texture_depth_cube; @group(0) @binding(2) var s: sampler; @group(0) @binding(3) var c: sampler_comparison; fn f(t: texture_2d_array<f32>, q: sampler, p: vec4f) -> vec4f { return textureSample(t, q, p.xy, 1i, vec2i(1)) + textureSampleBias(t, q, p.xy, 2u, p.z) + textureSampleLevel(t, q, p.xy, 0, p.w) + textureSampleGrad(t, q, p.xy, 1, p.xy, p.zw) + textureGather(1, t, q, p.xy, 0); } @fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f { let a = textureSampleCompare(d, c, p.xyz, p.w) + textureSampleCompareLevel(d, c, p.xyz, 0.5); return f(t, s, p) + textureGatherCompare(d, c, p.xyz, a) + textureSample(d, s, p.xyz); }' > "$out/corpus/n"
	printf '@group(0) @binding(0) var t: texture_2d_array<i32>; @group(0) @binding(1) var m: texture_depth_multisampled_2d; @group(0) @binding(2) var e: texture_external; @group(0) @binding(3) var w: texture_storage_3d<rg32uint, write>; @group(0) @binding(4) var r: texture_storage_1d<r32float, read_write>; @compute @workgroup_size(1) fn main(@builtin(global_invocation_id) g: vec3u) { _ = textureLoad(t, g.xy, -1i, 0); _ = textureLoad(m, vec2i(1), g.z); _ = textureLoad(e, g.xy); _ = textureDimensions(t, 1) + textureDimensions(e); _ = textureNumLayers(t) + textureNumLevels(t) + textureNumSamples(m); textureStore(w, g, vec4u(1u)); textureStore(r, 2, textureLoad(r, i32(g.x))); _ = t; }' > "$out/corpus/p"
	printf 'override n: u32 = 4u; override m: i32; override k = 2.0; override b = true; @id(3) override s: u32 = n * 2u; var<workgroup> w: array<u32, n>; var<workgroup> v: array<f32, s + 1u>; var<private> p: array<vec2f, 3>; @group(0) @binding(0) var<storage, read_write> o: array<u32>; fn g(a: i32) -> i32 { var t = a; t /= m + 1i; t = t %% (i32(n) - 2i) + (t << (n - 1u)); return t; } @compute @workgroup_size(s, 2) fn main(@builtin(local_invocation_index) i: u32) { w[i] = o[1] / (n - 1u); w[n - 1u] = 1u; v[s] = clamp(f32(o[0]), k, 8.0) + p[m].x + p[i].y; if b || (i > 0u && m / m > 0i) { o[2] = u32(g(i32(i)) + m); } o[3] = select(1u, n, b) + extractBits(o[4], n, s) + array<u32, 2>(n, s)[i] + vec3u(n, s, 1u)[n - 3u]; }' > "$out/corpus/o"
	: > "$out/dict"
	for word in '@vertex' '@fragment' '@compute' '@workgroup_size(1)' '@location(0)' '@location(1)' '@builtin(position)' \
		'@builtin(vertex_index)' '@builtin(instance_index)' '@builtin(front_facing)' '@builtin(frag_depth)' \
		'@builtin(sample_index)' '@builtin(sample_mask)' '@builtin(local_invocation_index)' '@builtin(num_workgroups)' \
		'@interpolate(flat)' '@interpolate(linear, sample)' '@invariant' 'fn f(' '-> ' 'struct S {' 'let x = ' 'const c = ' \
		'return ' '_ = ' 'vec4f(' 'vec3u(' 'vec2i(' 'array<f32, 2>(' 'mat2x2f(' '.xyz' '.a' '[1]' 'f32' 'i32' 'u32' 'bool' 'true' \
		'1.0' '4u' '-1' '0x1p-149f' ' + ' ' - ' ' * ' ' / ' '{' '}' '(' ')' ';' ':' ',' '=' \
		'&&' '||' '!' '~' '<<' '>>' '%' '==' '!=' '<=' 'bool(' 'i32(' 'u32(' 'vec2<bool>(' '@group(0)' '@binding(0)' '@binding(1)' 'var<uniform> u: ' 'var<storage> r: ' 'var<storage, read_write> w: ' 'array<f32>' \
		'abs(' 'acos(' 'all(' 'any(' 'select(' 'clamp(' 'smoothstep(' 'mix(' 'fma(' 'dot(' 'cross(' 'length(' 'distance(' 'normalize(' 'reflect(' 'refract(' 'faceForward(' 'determinant(' 'transpose(' 'sign(' 'min(' 'max(' 'round(' 'step(' 'atan2(' 'pow(' 'saturate(' 'inverseSqrt(' \
		'array<vec3f>' 'mat3x3f' 'let p = &' '(*p)' '[i]' '.xy' '&' '*' \
		'countOneBits(' 'reverseBits(' 'countLeadingZeros(' 'firstLeadingBit(' 'extractBits(' 'insertBits(' 'dot4I8Packed(' 'pack4x8snorm(' 'pack4xI8Clamp(' 'unpack4xI8(' 'quantizeToF16(' 'frexp(' 'modf(' 'ldexp(' 'dpdx(' 'fwidthFine(' '.fract' '.exp' '.whole' \
		'mat3x2f(' 'mat2x3f(' 'mat4x4f(' 'array(' 'array<array<i32, 2>, 3>' 'bitcast<u32>(' 'bitcast<vec2f>(' 'f(i)[i]' 'u.a[i]' 'u.b' \
		'var x = ' 'var<private> g: ' 'if ' ' else ' 'fn g(a: u32) -> u32 ' 'g(x)' '+= ' '++' '--' 'ptr<function, u32>' \
		'loop {' 'while ' 'for (' 'continuing {' 'break;' 'continue;' 'break if ' 'switch ' 'case ' 'default' 'discard;' ': {' 'return;' \
		'override ' 'override n: u32 = 4u;' 'override b = true;' '@id(1) ' '@workgroup_size(n)' 'array<u32, n>' \
		'texture_2d<f32>' 'texture_2d_array<i32>' 'texture_3d<f32>' 'texture_cube_array<f32>' 'texture_1d<u32>' 'texture_depth_2d' 'sampler_comparison' \
		'textureSample(' 'textureSampleBias(' 'textureSampleLevel(' 'textureSampleGrad(' 'textureSampleCompare(' 'textureSampleCompareLevel(' \
		'textureGather(' 'textureGatherCompare(' 'textureSampleBaseClampToEdge(' 't, s, ' \
		'textureLoad(' 'textureStore(' 'textureDimensions(' 'textureNumLayers(' 'textureNumLevels(' 'textureNumSamples(' \
		'texture_storage_2d<r32float, read_write>' 'texture_storage_1d<rg32sint, write>' 'texture_external' 'texture_multisampled_2d<f32>' \
		'var<workgroup> w: ' 'atomic<u32>' 'atomic<i32>' 'atomicLoad(&' 'atomicStore(&' 'atomicAdd(&' 'atomicExchange(&' 'atomicCompareExchangeWeak(&' '.old_value' '.exchanged' \
		'workgroupBarrier();' 'storageBarrier();' 'workgroupUniformLoad(&' 'arrayLength(&' '@builtin(workgroup_id)'; do
		printf '"%s"\n' "$word" >> "$out/dict"
	done
	# The drivers' front ends, to find faults in what they read.
	mkdir -p "$out/fuzz-objects" || fail "mkdir"
	covered="-O1 -g -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all"
	${CC:-clang} -std=c11 -D_GNU_SOURCE $covered -Isrc -Iinclude -I. -c -o "$out/fuzz-objects/front.o" \
		tests/browser-wgsl-emit-front.c > "$out/fuzz-build.log" 2>&1 || { cat "$out/fuzz-build.log"; fail "build"; }
	for source in $powervr/*.c; do
		object=$out/fuzz-objects/$(basename "$source" .c).o
		${CC:-clang} -std=c11 -D_GNU_SOURCE $covered -Isrc -Iinclude -c -o "$object" "$source" \
			>> "$out/fuzz-build.log" 2>&1 || { cat "$out/fuzz-build.log"; fail "build"; }
	done
	${CC:-clang} $language -O1 -g -Wall -Wextra -Werror -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
		tests/browser-wgsl-emit-fuzz.c tests/browser-wgsl-emit-chain.c $sources "$out"/fuzz-objects/*.o "$tools" -lstdc++ -lm -o "$out/fuzz" >> "$out/fuzz-build.log" 2>&1 ||
		{ cat "$out/fuzz-build.log"; fail "libFuzzer does not link here"; }
	ASAN_OPTIONS=detect_leaks=1 timeout $((fuzz + 120)) "$out/fuzz" -max_total_time="$fuzz" -max_len=4096 -dict="$out/dict" \
		-artifact_prefix="$out/" "$out/corpus" > "$out/fuzz.log" 2>&1
	status=$?
	tail -3 "$out/fuzz.log"
	[ $status -eq 0 ] || fail "fuzzer, $out/fuzz.log"
	echo "$name: PASS"
	exit 0
fi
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
		for (uint j = 0u; j < results[0]; j++) {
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

# The translation, its sources wrapped with the test's allocator or compiled as they are.
mkdir -p "$out/translation" || fail "mkdir"
cat > "$out/alloc-wrap.h" <<'EOF'
#include <stddef.h>
#include <stdlib.h>
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);
#define malloc(sz) wgsl_test_malloc(sz)
#define calloc(n, sz) wgsl_test_calloc((n), (sz))
#define realloc(p, sz) wgsl_test_realloc((p), (sz))
EOF
: > "$out/test-build.log"
objects=
compile() {
	source=$1
	shift
	object=$out/translation/$(echo "${source%.c}" | tr / -).o
	${CC:-cc} $language $sanitize -Wall -Wextra -Werror "$@" -c "$source" -o "$object" >> "$out/test-build.log" 2>&1 ||
		{ cat "$out/test-build.log"; fail "build"; }
	objects="$objects $object"
}
for source in $wrapped; do
	compile "$directory/$source" -include "$out/alloc-wrap.h"
done
for source in $glsl/module.c $glsl/arena.c; do
	compile "$source" -include "$out/alloc-wrap.h"
done
for source in $plain; do
	compile "$directory/$source"
done
compile "$directory/$effects" -Dwgsl_emit_effects=wgsl_emit_effects_real

# The test: warnings are errors.  A bundle adds its case file to this list.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -DVM_HEAP_NEW=1 $sanitize -Wall -Wextra -Werror -I. -I$directory -o "$out/test" \
	tests/$name.c \
	tests/browser-wgsl-emit-tools-cases.c \
	tests/browser-wgsl-emit-core-cases.c \
	tests/browser-wgsl-emit-memory-cases.c \
	tests/browser-wgsl-emit-operator-cases.c \
	tests/browser-wgsl-emit-number-cases.c \
	tests/browser-wgsl-emit-pack-cases.c \
	tests/browser-wgsl-emit-call-cases.c \
	tests/browser-wgsl-emit-value-cases.c \
	tests/browser-wgsl-emit-flow-cases.c \
	tests/browser-wgsl-emit-sync-cases.c \
	tests/browser-wgsl-emit-sample-cases.c \
	tests/browser-wgsl-emit-texel-cases.c \
	tests/browser-wgsl-emit-override-cases.c \
	tests/browser-wgsl-emit-whole-cases.c \
	tests/browser-wgsl-emit-chain.c \
	tests/browser-wgsl-emit-device.c \
	$objects "$out"/objects/*.o -lvulkan -lm -pthread >> "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }

# Every correct module of the tests of the check and the validation: those tests, linked with a reader that keeps each
# source, run once (their own checks are not this test's, and fail where the allocator is not theirs).
mkdir -p "$out/collect" || fail "mkdir"
collect="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O1 -I. -I$directory -Itests -pthread"
kept=
for source in $plain $wrapped; do
	case $source in
	wgsl/emit*|wgsl/override.c|wgsl/entry.c) continue ;;
	esac
	object=$out/collect/$(echo "${source%.c}" | tr / -).o
	${CC:-cc} $collect -c "$directory/$source" -o "$object" >> "$out/test-build.log" 2>&1 ||
		{ cat "$out/test-build.log"; fail "build"; }
	kept="$kept $object"
done
${CC:-cc} $collect -c "$directory/wgsl/entry.c" -o "$out/collect/wgsl-entry.o" >> "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }
kept="$kept $out/collect/wgsl-entry.o tests/browser-wgsl-emit-whole-collect.c -Wl,--wrap=wgsl_module_read -lm"
for program in declare expression; do
	${CC:-cc} $collect tests/browser-wgsl-$program-host-test.c tests/browser-wgsl-$program-fuzz.c $kept \
		-o "$out/collect/$program" >> "$out/test-build.log" 2>&1 || { cat "$out/test-build.log"; fail "build"; }
done
cases=
for case in flow attribute uses entry alias uniform uniform-flow; do
	cases="$cases tests/browser-wgsl-validate-$case-cases.c"
done
${CC:-cc} $collect tests/browser-wgsl-validate-host-test.c tests/browser-wgsl-validate-fuzz.c $cases \
	tests/browser-wgsl-validate-uniform-run.c $kept -o "$out/collect/validate" >> "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }
sources=$(mktemp -d "$out/sources.XXXXXX") || exit 1
for program in declare expression validate; do
	WGSL_COLLECT_DIR=$sources timeout 600 "$out/collect/$program" > "$out/collect/$program.log" 2>&1
done
export WGSL_COLLECT_DIR=$sources

# The time and memory of large modules, without the sanitizers.
mkdir -p "$out/time" || fail "mkdir"
timed="-std=c11 -D_DEFAULT_SOURCE -DVM_HEAP_NEW=1 -O2 -I. -I$directory"
${CC:-cc} $timed -Wall -Wextra -Werror -c tests/browser-wgsl-emit-time.c -o "$out/time/main.o" >> "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }
timed_sources="$glsl/module.c $glsl/arena.c"
for source in $plain $wrapped $effects; do
	timed_sources="$timed_sources $directory/$source"
done
${CC:-cc} $timed -w "$out/time/main.o" $timed_sources -o "$out/time/time" -lm >> "$out/test-build.log" 2>&1 ||
	{ cat "$out/test-build.log"; fail "build"; }

# The run, on lavapipe.
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
VK_ICD_FILENAMES=$VK_DRIVER_FILES
export VK_DRIVER_FILES VK_ICD_FILENAMES
directory=$(mktemp -d "$out/modules.XXXXXX") || exit 1
ASAN_OPTIONS=detect_leaks=1 timeout 600 "$out/test" "$directory" "$shaders" > "$out/test.log" 2>&1
status=$?
cat "$out/test.log"
timeout 600 "$out/time/time" "$directory" || { echo "FAIL the large modules"; status=1; }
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
