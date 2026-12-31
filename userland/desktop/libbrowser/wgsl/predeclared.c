/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names the WGSL language declares before a source begins, and the names
 * of its extensions.
 *
 * The table holds one row for each enum wgsl_predeclared, in that order.  A
 * directive may ask for an extension: no enable-extension is available yet,
 * and four language features are.
 */

#include "wgsl/names.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* One extension or language feature a directive may name, and whether it is given. */
struct predeclared_extension {
	const char *name;
	int available;
};

/*
 * The predeclared objects by number; the row of WGSL_NAME_NONE has no name.
 * The table is constant, so any thread may read it.
 */
static const struct wgsl_predeclared_name predeclared_names[WGSL_PREDECLARED_COUNT] = {
	{ NULL, WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },

	/* The types (6.10). */
	{ "bool", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "f32", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "i32", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "u32", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "sampler", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "sampler_comparison", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_external", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_depth_2d", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_depth_2d_array", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_depth_cube", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_depth_cube_array", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "texture_depth_multisampled_2d", WGSL_PREDECLARED_TYPE, WGSL_NEED_NONE },
	{ "f16", WGSL_PREDECLARED_TYPE, WGSL_NEED_F16 },

	/* The type generators (6.10), and buffer (6.3). */
	{ "array", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "atomic", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "ptr", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "vec2", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "vec3", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "vec4", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat2x2", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat2x3", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat2x4", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat3x2", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat3x3", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat3x4", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat4x2", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat4x3", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "mat4x4", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_1d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_2d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_2d_array", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_3d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_cube", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_cube_array", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_multisampled_2d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_storage_1d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_storage_2d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_storage_2d_array", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "texture_storage_3d", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_NONE },
	{ "buffer", WGSL_PREDECLARED_GENERATOR, WGSL_NEED_BUFFER_VIEW },

	/* The aliases of vector and matrix types (6.2.6, 6.2.7). */
	{ "vec2i", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec3i", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec4i", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec2u", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec3u", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec4u", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec2f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec3f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec4f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat2x2f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat2x3f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat2x4f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat3x2f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat3x3f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat3x4f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat4x2f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat4x3f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "mat4x4f", WGSL_PREDECLARED_ALIAS, WGSL_NEED_NONE },
	{ "vec2h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "vec3h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "vec4h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat2x2h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat2x3h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat2x4h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat3x2h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat3x3h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat3x4h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat4x2h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat4x3h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },
	{ "mat4x4h", WGSL_PREDECLARED_ALIAS, WGSL_NEED_F16 },

	/* The address spaces (6.4.1). */
	{ "function", WGSL_PREDECLARED_SPACE, WGSL_NEED_NONE },
	{ "private", WGSL_PREDECLARED_SPACE, WGSL_NEED_NONE },
	{ "workgroup", WGSL_PREDECLARED_SPACE, WGSL_NEED_NONE },
	{ "uniform", WGSL_PREDECLARED_SPACE, WGSL_NEED_NONE },
	{ "storage", WGSL_PREDECLARED_SPACE, WGSL_NEED_NONE },
	{ "immediate", WGSL_PREDECLARED_SPACE, WGSL_NEED_IMMEDIATE_ADDRESS_SPACE },

	/* The access modes (6.4.1). */
	{ "read", WGSL_PREDECLARED_ACCESS, WGSL_NEED_NONE },
	{ "write", WGSL_PREDECLARED_ACCESS, WGSL_NEED_NONE },
	{ "read_write", WGSL_PREDECLARED_ACCESS, WGSL_NEED_NONE },

	/* The texel formats (6.4.1). */
	{ "rgba8unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba8snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba8uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba8sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba16uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba16sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba16float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "r32uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "r32sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "r32float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rg32uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rg32sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rg32float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba32uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba32sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba32float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "bgra8unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_NONE },
	{ "rgba16unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rgba16snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg8unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg8snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg8uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg8sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r8unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r8snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r8uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r8sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg16unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg16snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg16uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg16sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg16float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r16unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r16snorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r16uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r16sint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "r16float", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rgb10a2unorm", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rgb10a2uint", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },
	{ "rg11b10ufloat", WGSL_PREDECLARED_FORMAT, WGSL_NEED_TEXTURE_FORMATS_TIER1 },

	/* The built-in functions (17): bit reinterpretation, logic and arrays. */
	{ "bitcast", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "all", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "any", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "select", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "arrayLength", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Numbers (17.5). */
	{ "abs", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "acos", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "acosh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "asin", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "asinh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atan", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atanh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atan2", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "ceil", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "clamp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "cos", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "cosh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "countLeadingZeros", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "countOneBits", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "countTrailingZeros", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "cross", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "degrees", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "determinant", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "distance", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dot", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dot4U8Packed", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dot4I8Packed", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "exp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "exp2", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "extractBits", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "faceForward", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "firstLeadingBit", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "firstTrailingBit", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "floor", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "fma", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "fract", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "frexp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "insertBits", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "inverseSqrt", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "ldexp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "length", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "log", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "log2", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "max", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "min", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "mix", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "modf", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "normalize", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pow", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "quantizeToF16", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "radians", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "reflect", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "refract", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "reverseBits", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "round", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "saturate", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "sign", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "sin", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "sinh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "smoothstep", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "sqrt", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "step", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "tan", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "tanh", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "transpose", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "trunc", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Derivatives (17.6). */
	{ "dpdx", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dpdxCoarse", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dpdxFine", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dpdy", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dpdyCoarse", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "dpdyFine", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "fwidth", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "fwidthCoarse", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "fwidthFine", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Textures (17.7). */
	{ "textureDimensions", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureGather", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureGatherCompare", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureLoad", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureNumLayers", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureNumLevels", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureNumSamples", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSample", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleBias", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleCompare", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleCompareLevel", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleGrad", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleLevel", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureSampleBaseClampToEdge", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureStore", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Atomics (17.8). */
	{ "atomicLoad", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicStore", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicAdd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicSub", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicMax", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicMin", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicAnd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicOr", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicXor", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicExchange", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "atomicCompareExchangeWeak", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Packing and unpacking (17.9, 17.10). */
	{ "pack4x8snorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack4x8unorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack4xI8", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack4xU8", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack4xI8Clamp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack4xU8Clamp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack2x16snorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack2x16unorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "pack2x16float", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack4x8snorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack4x8unorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack4xI8", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack4xU8", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack2x16snorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack2x16unorm", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "unpack2x16float", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Synchronization (17.11). */
	{ "storageBarrier", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "textureBarrier", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "workgroupBarrier", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },
	{ "workgroupUniformLoad", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_NONE },

	/* Subgroups and quads (17.12, 17.13). */
	{ "subgroupAdd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupAll", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupAnd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupAny", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupBallot", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupBroadcast", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupBroadcastFirst", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupElect", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupExclusiveAdd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupExclusiveMul", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupInclusiveAdd", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupInclusiveMul", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupMax", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupMin", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupMul", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupOr", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupShuffle", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupShuffleDown", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupShuffleUp", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupShuffleXor", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "subgroupXor", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "quadBroadcast", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "quadSwapDiagonal", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "quadSwapX", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },
	{ "quadSwapY", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_SUBGROUPS },

	/* Atomic minimum and maximum of two words (17.8.6). */
	{ "atomicStoreMin", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_ATOMIC_VEC2U_MIN_MAX },
	{ "atomicStoreMax", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_ATOMIC_VEC2U_MIN_MAX },

	/* Buffer views (17.14). */
	{ "bufferView", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_BUFFER_VIEW },
	{ "bufferArrayView", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_BUFFER_VIEW },
	{ "bufferLength", WGSL_PREDECLARED_FUNCTION, WGSL_NEED_BUFFER_VIEW },
};

/*
 * The enable-extensions of the language.  None is available: the device does
 * not give any yet.
 */
static const struct predeclared_extension predeclared_enables[] = {
	{ "f16", 0 },
	{ "clip_distances", 0 },
	{ "dual_source_blending", 0 },
	{ "subgroups", 0 },
	{ "primitive_index", 0 },
	{ "subgroup_size_control", 0 },
	{ "atomic_vec2u_min_max", 0 }
};

/* The language features of the language, the four the compiler gives first. */
static const struct predeclared_extension predeclared_features[] = {
	{ "readonly_and_readwrite_storage_textures", 1 },
	{ "packed_4x8_integer_dot_product", 1 },
	{ "unrestricted_pointer_parameters", 1 },
	{ "pointer_composite_access", 1 },
	{ "uniform_buffer_standard_layout", 0 },
	{ "subgroup_id", 0 },
	{ "subgroup_uniformity", 0 },
	{ "texture_and_sampler_let", 0 },
	{ "texture_formats_tier1", 0 },
	{ "linear_indexing", 0 },
	{ "immediate_address_space", 0 },
	{ "fragment_depth", 0 },
	{ "buffer_view", 0 },
	{ "swizzle_assignment", 0 },
	{ "atomic_vec2u_min_max", 0 }
};

static int predeclared_directive(const struct wgsl_module *module, uint32_t directive, struct wgsl_error *error);
static const struct predeclared_extension *predeclared_find(const struct predeclared_extension *table, size_t count, const char *name, size_t length);
static void predeclared_refuse(const struct wgsl_module *module, uint32_t token, const char *text, struct wgsl_error *error);

/*
 * Finds the predeclared object of a number.
 *
 * Gives NULL for WGSL_NAME_NONE and for a number there is not.
 */
const struct wgsl_predeclared_name *
wgsl_predeclared_at(
	uint32_t number)
{
	/* The first row stands for nothing. */
	if (number == WGSL_NAME_NONE || number >= WGSL_PREDECLARED_COUNT)
		return NULL;

	/* Succeeded: the row of that number. */
	return &predeclared_names[number];
}

/*
 * Checks the enable and requires directives of a module, in the order they
 * stand.
 *
 * Gives 0, or EINVAL with the error at the first name that is not available.
 */
int
wgsl_directives_check(
	const struct wgsl_module *module,
	struct wgsl_error *error)
{
	const struct wgsl_node *nodes;
	uint32_t directive;
	int status;

	/* The directives are the first list of the module. */
	nodes = module->nodes;
	for (directive = nodes[module->root].a; directive != 0; directive = nodes[directive].next) {
		status = predeclared_directive(module, directive, error);
		if (status != 0)
			return status;
	}

	/* Succeeded: every extension named is given. */
	return 0;
}

/*
 * Says why a predeclared object that needs an extension or a language feature
 * cannot be named.
 */
const char *
wgsl_need_text(
	uint8_t need)
{
	const char *text;

	/* Each need has a text of its own, naming what it is. */
	text = "";
	switch (need) {
	case WGSL_NEED_F16:
		text = "the name needs the extension f16, which is not available";
		break;
	case WGSL_NEED_SUBGROUPS:
		text = "the name needs the extension subgroups, which is not available";
		break;
	case WGSL_NEED_ATOMIC_VEC2U_MIN_MAX:
		text = "the name needs the extension atomic_vec2u_min_max, which is not available";
		break;
	case WGSL_NEED_BUFFER_VIEW:
		text = "the name needs the language feature buffer_view, which is not available";
		break;
	case WGSL_NEED_IMMEDIATE_ADDRESS_SPACE:
		text = "the name needs the language feature immediate_address_space, which is not available";
		break;
	case WGSL_NEED_TEXTURE_FORMATS_TIER1:
		text = "the name needs the language feature texture_formats_tier1, which is not available";
		break;
	default:
		break;
	}

	/* Succeeded: the text of the need. */
	return text;
}

/* Checks the names of one directive; a diagnostic directive asks for nothing. */
static int
predeclared_directive(
	const struct wgsl_module *module,
	uint32_t directive,
	struct wgsl_error *error)
{
	const struct wgsl_node *nodes;
	const struct predeclared_extension *found;
	const char *name;
	size_t length;
	uint32_t word;
	uint16_t kind;

	/* Only enable and requires name extensions. */
	nodes = module->nodes;
	kind = nodes[directive].kind;
	if (kind != WGSL_NODE_ENABLE && kind != WGSL_NODE_REQUIRES)
		return 0;

	/* Takes each name of the list in turn. */
	for (word = nodes[directive].a; word != 0; word = nodes[word].next) {
		name = wgsl_module_text(module, nodes[word].token, &length);

		/* An enable-extension must be known and given. */
		if (kind == WGSL_NODE_ENABLE) {
			found = predeclared_find(predeclared_enables, sizeof(predeclared_enables) / sizeof(predeclared_enables[0]), name, length);
			if (found == NULL) {
				predeclared_refuse(module, nodes[word].token, "unknown extension", error);
				return EINVAL;
			}
			if (found->available == 0) {
				predeclared_refuse(module, nodes[word].token, "the extension is not available", error);
				return EINVAL;
			}
			continue;
		}

		/* A language feature of a requires directive likewise. */
		found = predeclared_find(predeclared_features, sizeof(predeclared_features) / sizeof(predeclared_features[0]), name, length);
		if (found == NULL) {
			predeclared_refuse(module, nodes[word].token, "unknown language feature", error);
			return EINVAL;
		}
		if (found->available == 0) {
			predeclared_refuse(module, nodes[word].token, "the language feature is not available", error);
			return EINVAL;
		}
	}

	/* Succeeded: every name of the directive is given. */
	return 0;
}

/* The row of a table of extensions that has a name, or NULL. */
static const struct predeclared_extension *
predeclared_find(
	const struct predeclared_extension *table,
	size_t count,
	const char *name,
	size_t length)
{
	size_t index;
	size_t size;
	int order;

	/* Compares the name with each row in turn. */
	for (index = 0; index < count; index++) {
		size = strlen(table[index].name);
		if (size != length)
			continue;
		order = memcmp(table[index].name, name, length);
		if (order == 0)
			return &table[index];
	}

	/* No row has this name. */
	return NULL;
}

/* Records an error about one token. */
static void
predeclared_refuse(
	const struct wgsl_module *module,
	uint32_t token,
	const char *text,
	struct wgsl_error *error)
{
	const struct wgsl_token *found;

	/* The error covers the token. */
	found = &module->tokens[token];
	wgsl_error_set(error, found->offset, found->length, text);
}
