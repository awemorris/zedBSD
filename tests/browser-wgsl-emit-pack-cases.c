/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's built-in functions of bits, packed words,
 * frexp, modf, ldexp and derivatives: the bit functions on edge values and
 * with offsets and widths past the word, the packing and unpacking at edges,
 * halves and out of range, and the derivatives of the fragment's position.
 *
 * What is expected is worked out here from the WGSL specification (17.5 to
 * 17.10), not from the translation.  Where PowerVR's front end has no such
 * instruction, its refusal of the module is allowed.
 */

#include "browser-wgsl-emit-host-test.h"

#include "browser-wgsl-emit-front.h"

#include <vulkan/vulkan.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The most characters of a source and the most words a case reads or writes. */
#define PACK_SOURCE		(32U * 1024U)
#define PACK_WORDS		256U

/* The edge values of the bit functions, and the offsets and widths of the fields. */
#define PACK_EDGES		16U
#define PACK_FIELDS		6U

/* The values of the normalized packing, four to a vector. */
#define PACK_NORMALS		16U

/* The bit functions of one argument. */
enum pack_unary {
	PACK_ONES,
	PACK_REVERSE,
	PACK_LEADING_ZEROS,
	PACK_TRAILING_ZEROS,
	PACK_FIRST_LEADING,
	PACK_FIRST_TRAILING,
	PACK_UNARY_COUNT
};

/* The WGSL names of the functions of enum pack_unary. */
static const char *const pack_names[PACK_UNARY_COUNT] = {
	"countOneBits", "reverseBits", "countLeadingZeros", "countTrailingZeros", "firstLeadingBit", "firstTrailingBit"
};

/* The edge values: the ends of both integer kinds, single bits and patterns. */
static const uint32_t pack_edges[PACK_EDGES] = {
	0x00000000U, 0x00000001U, 0x00000002U, 0x00000003U,
	0x7fffffffU, 0x80000000U, 0xffffffffU, 0xfffffffeU,
	0x80000001U, 0x00000080U, 0x00008000U, 0x00ff00ffU,
	0xaaaaaaaaU, 0x55555555U, 0x00010000U, 0x12345678U
};

/* The offsets and widths of the fields: none, one, all but one, all, past all. */
static const uint32_t pack_places[PACK_FIELDS] = { 0U, 1U, 31U, 32U, 33U, 0xffffffffU };

/* The sources and the buffers of the cases, kept here to keep the stack small. */
static char pack_text[PACK_SOURCE];
static size_t pack_length;
static uint32_t pack_input[PACK_WORDS];
static uint32_t pack_expected[PACK_WORDS];

static void pack_append(const char *format, ...);
static void pack_start(const char *element);
static void pack_refused_by_powervr(void);
static void pack_unary_case(enum pack_unary which, int is_signed);
static uint32_t pack_unary_value(enum pack_unary which, uint32_t value, int is_signed);
static void pack_unary_widths(void);
static void pack_field_cases(unsigned group, int is_signed);
static void pack_field_far(void);
static uint32_t pack_extract(uint32_t value, uint32_t offset, uint32_t count, int is_signed);
static uint32_t pack_insert(uint32_t value, uint32_t bits, uint32_t offset, uint32_t count);
static void pack_dots(void);
static void pack_normalized_cases(void);
static uint32_t pack_normalize(float value, float scale, float low);
static void pack_floats(void);
static void pack_unpacks(void);
static void pack_bytes(void);
static void pack_quantize(void);
static void pack_split(void);
static void pack_scale(void);
static void pack_derivatives(void);
static void pack_picture(const char *name, const char *source, const float *expected);

/*
 * Runs every case of this file.
 */
void
emit_pack_cases(void)
{
	unsigned which;

	/* The bit functions of one value, of both kinds and every width. */
	for (which = 0U; which < PACK_UNARY_COUNT; which++) {
		pack_unary_case((enum pack_unary)which, 0);
		pack_unary_case((enum pack_unary)which, 1);
	}
	pack_unary_widths();

	/* The fields of bits of the sixteen values, four at a time, and the dot products of bytes. */
	for (which = 0U; which < PACK_EDGES / 4U; which++) {
		pack_field_cases(which, 0);
		pack_field_cases(which, 1);
	}
	pack_field_far();
	pack_dots();

	/* Packing and unpacking. */
	pack_normalized_cases();
	pack_floats();
	pack_unpacks();
	pack_bytes();
	pack_quantize();

	/* Two parts, scaling and derivatives. */
	pack_split();
	pack_scale();
	pack_derivatives();
}

/* Adds text to the source. */
static void
pack_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(pack_text + pack_length, sizeof(pack_text) - pack_length, format, arguments);
	va_end(arguments);
	if (made > 0)
		pack_length += (size_t)made;
}

/* Starts a compute source: the input words as a, the output as r of this element type. */
static void
pack_start(
	const char *element)
{
	/* The two buffers and the opening of main. */
	pack_length = 0U;
	pack_append("@group(0) @binding(0) var<storage, read> a: array<u32>;\n");
	pack_append("@group(0) @binding(1) var<storage, read_write> r: array<%s>;\n", element);
	pack_append("@compute @workgroup_size(1) fn main() {\n");
}

/* PowerVR's front end has no bit counting, bit field or bit finding instructions, and no FrexpStruct. */
static void
pack_refused_by_powervr(void)
{
	/* For the next module alone. */
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
}

/* One bit function on the sixteen edge values, four to a vector. */
static void
pack_unary_case(
	enum pack_unary which,
	int is_signed)
{
	const char *kind;
	char name[64];
	unsigned index;

	/* The vectors read as the kind, and the results written as words. */
	kind = "u32";
	if (is_signed != 0)
		kind = "i32";
	pack_start("vec4<u32>");
	for (index = 0U; index < PACK_EDGES / 4U; index++) {
		pack_append("let v%u = vec4<%s>(vec4<u32>(a[%u], a[%u], a[%u], a[%u]));\n", index, kind,
			4U * index, 4U * index + 1U, 4U * index + 2U, 4U * index + 3U);
		pack_append("r[%u] = vec4<u32>(%s(v%u));\n", index, pack_names[which], index);
	}
	pack_append("}\n");

	/* Each word as the specification gives it. */
	for (index = 0U; index < PACK_EDGES; index++) {
		pack_input[index] = pack_edges[index];
		pack_expected[index] = pack_unary_value(which, pack_edges[index], is_signed);
	}
	(void)snprintf(name, sizeof(name), "pack-%s-%s", pack_names[which], kind);
	pack_refused_by_powervr();
	emit_run(name, pack_text, pack_input, PACK_EDGES, pack_expected, PACK_EDGES);
}

/* What the specification gives for a bit function of one value. */
static uint32_t
pack_unary_value(
	enum pack_unary which,
	uint32_t value,
	int is_signed)
{
	uint32_t result;
	uint32_t bit;
	uint32_t sought;

	/* Each as 17.5 says, counting bit by bit. */
	result = 0U;
	switch (which) {
	case PACK_ONES:
		for (bit = 0U; bit < 32U; bit++)
			result += (value >> bit) & 1U;
		break;
	case PACK_REVERSE:
		for (bit = 0U; bit < 32U; bit++)
			result |= ((value >> bit) & 1U) << (31U - bit);
		break;
	case PACK_LEADING_ZEROS:
		while (result < 32U && ((value >> (31U - result)) & 1U) == 0U)
			result++;
		break;
	case PACK_TRAILING_ZEROS:
		while (result < 32U && ((value >> result) & 1U) == 0U)
			result++;
		break;
	case PACK_FIRST_LEADING:
		/* For a negative i32 the highest 0 bit; none found is -1. */
		sought = value;
		if (is_signed != 0 && (value & 0x80000000U) != 0U)
			sought = ~value;
		result = 0xffffffffU;
		for (bit = 0U; bit < 32U; bit++) {
			if (((sought >> bit) & 1U) != 0U)
				result = bit;
		}
		break;
	default:
		result = 0xffffffffU;
		for (bit = 32U; bit > 0U; bit--) {
			if (((value >> (bit - 1U)) & 1U) != 0U)
				result = bit - 1U;
		}
		break;
	}

	/* Succeeded: the word. */
	return result;
}

/* A scalar, a vec2 and a vec3 of the functions whose types differ from their operands' inside. */
static void
pack_unary_widths(void)
{
	/* countLeadingZeros and reverseBits at the other widths, of both kinds. */
	pack_start("u32");
	pack_append("r[0] = countLeadingZeros(a[0]);\n");
	pack_append("r[1] = u32(countLeadingZeros(i32(a[1])));\n");
	pack_append("let two = countLeadingZeros(vec2<i32>(vec2<u32>(a[2], a[3])));\n");
	pack_append("r[2] = u32(two.x); r[3] = u32(two.y);\n");
	pack_append("let three = countTrailingZeros(vec3<u32>(a[0], a[1], a[2]));\n");
	pack_append("r[4] = three.x; r[5] = three.y; r[6] = three.z;\n");
	pack_append("r[7] = u32(firstLeadingBit(i32(a[3])));\n");
	pack_append("}\n");
	pack_input[0] = 0x00010000U;
	pack_input[1] = 0x80000000U;
	pack_input[2] = 0U;
	pack_input[3] = 0xfffffff0U;
	pack_expected[0] = 15U;
	pack_expected[1] = 0U;
	pack_expected[2] = 32U;
	pack_expected[3] = 0U;
	pack_expected[4] = 16U;
	pack_expected[5] = 31U;
	pack_expected[6] = 32U;
	pack_expected[7] = 3U;
	pack_refused_by_powervr();
	emit_run("pack-widths", pack_text, pack_input, 4U, pack_expected, 8U);
}

/*
 * extractBits and insertBits of four of the edge values with every offset and
 * width of the list, nine of the pairs to a module.
 */
static void
pack_field_cases(
	unsigned group,
	int is_signed)
{
	const char *kind;
	char name[64];
	uint32_t value;
	uint32_t bits;
	unsigned first;
	unsigned combination;
	unsigned offset;
	unsigned count;
	unsigned lane;
	unsigned word;

	/* The kind of the word the fields are taken from. */
	kind = "u32";
	if (is_signed != 0)
		kind = "i32";

	/* The offsets and widths, the values and the bits put in them (those of the group two on). */
	for (lane = 0U; lane < PACK_FIELDS; lane++)
		pack_input[lane] = pack_places[lane];
	for (lane = 0U; lane < 4U; lane++) {
		pack_input[PACK_FIELDS + lane] = pack_edges[4U * group + lane];
		pack_input[PACK_FIELDS + 4U + lane] = pack_edges[(4U * group + 8U + lane) % PACK_EDGES];
	}

	/* Nine of the thirty-six pairs to each module. */
	for (first = 0U; first < PACK_FIELDS * PACK_FIELDS; first += 9U) {
		pack_start("vec4<u32>");
		pack_append("let e = vec4<%s>(vec4<u32>(a[6], a[7], a[8], a[9]));\n", kind);
		pack_append("let n = vec4<%s>(vec4<u32>(a[10], a[11], a[12], a[13]));\n", kind);
		word = 0U;
		for (combination = 0U; combination < 9U; combination++) {
			offset = (first + combination) / PACK_FIELDS;
			count = (first + combination) % PACK_FIELDS;
			pack_append("r[%u] = vec4<u32>(extractBits(e, a[%u], a[%u]));\n", 2U * combination, offset, count);
			pack_append("r[%u] = vec4<u32>(insertBits(e, n, a[%u], a[%u]));\n", 2U * combination + 1U, offset, count);
			for (lane = 0U; lane < 4U; lane++) {
				value = pack_input[PACK_FIELDS + lane];
				pack_expected[word + lane] = pack_extract(value, pack_places[offset], pack_places[count], is_signed);
				bits = pack_input[PACK_FIELDS + 4U + lane];
				pack_expected[word + 4U + lane] = pack_insert(value, bits, pack_places[offset], pack_places[count]);
			}
			word += 8U;
		}
		pack_append("}\n");
		(void)snprintf(name, sizeof(name), "pack-field-%s-%u-%u", kind, group, first);
		pack_refused_by_powervr();
		emit_run(name, pack_text, pack_input, PACK_FIELDS + 8U, pack_expected, word);
	}
}

/* The offsets and widths past the word in other ways, and a scalar of each kind. */
static void
pack_field_far(void)
{
	/* (5, 40) takes the 27 bits above bit 5; (100, 1) takes none. */
	pack_start("u32");
	pack_append("r[0] = extractBits(a[0], a[1], a[2]);\n");
	pack_append("r[1] = u32(extractBits(i32(a[0]), a[1], a[2]));\n");
	pack_append("r[2] = extractBits(a[0], a[3], a[4]);\n");
	pack_append("r[3] = insertBits(a[0], a[5], a[3], a[4]);\n");
	pack_append("r[4] = insertBits(a[0], a[5], a[1], a[2]);\n");
	pack_append("r[5] = u32(insertBits(i32(a[0]), -1, a[4], a[1]));\n");
	pack_append("}\n");
	pack_input[0] = 0x9abcdef0U;
	pack_input[1] = 5U;
	pack_input[2] = 40U;
	pack_input[3] = 100U;
	pack_input[4] = 1U;
	pack_input[5] = 0x0000000fU;
	pack_expected[0] = pack_extract(0x9abcdef0U, 5U, 40U, 0);
	pack_expected[1] = pack_extract(0x9abcdef0U, 5U, 40U, 1);
	pack_expected[2] = 0U;
	pack_expected[3] = 0x9abcdef0U;
	pack_expected[4] = pack_insert(0x9abcdef0U, 0x0000000fU, 5U, 40U);
	pack_expected[5] = pack_insert(0x9abcdef0U, 0xffffffffU, 1U, 5U);
	pack_refused_by_powervr();
	emit_run("pack-field-far", pack_text, pack_input, 6U, pack_expected, 6U);
}

/* What the specification gives for extractBits. */
static uint32_t
pack_extract(
	uint32_t value,
	uint32_t offset,
	uint32_t count,
	int is_signed)
{
	uint32_t o;
	uint32_t c;
	uint32_t mask;
	uint32_t field;

	/* The offset and the width held inside the word. */
	o = offset;
	if (o > 32U)
		o = 32U;
	c = count;
	if (c > 32U - o)
		c = 32U - o;
	if (c == 0U)
		return 0U;

	/* The field moved to the bottom, its top bit copied up for an i32. */
	mask = 0xffffffffU >> (32U - c);
	field = (value >> o) & mask;
	if (is_signed != 0 && ((field >> (c - 1U)) & 1U) != 0U)
		field |= ~mask;

	/* Succeeded: the field. */
	return field;
}

/* What the specification gives for insertBits. */
static uint32_t
pack_insert(
	uint32_t value,
	uint32_t bits,
	uint32_t offset,
	uint32_t count)
{
	uint32_t o;
	uint32_t c;
	uint32_t mask;

	/* The offset and the width held inside the word. */
	o = offset;
	if (o > 32U)
		o = 32U;
	c = count;
	if (c > 32U - o)
		c = 32U - o;
	if (c == 0U)
		return value;

	/* The low bits of the new value put at the offset. */
	mask = (0xffffffffU >> (32U - c)) << o;

	/* Succeeded: the word. */
	return (value & ~mask) | ((bits << o) & mask);
}

/* dot4U8Packed and dot4I8Packed on patterns and on the ends of the bytes. */
static void
pack_dots(void)
{
	static const uint32_t words[8] = {
		0x01020304U, 0x05060708U, 0xffffffffU, 0xffffffffU,
		0x80808080U, 0x7f7f7f7fU, 0xfe017f80U, 0x0180ff7fU
	};
	uint32_t pair;
	uint32_t lane;
	uint32_t left;
	uint32_t right;
	uint32_t sum;
	int signed_sum;

	/* Each pair of words as unsigned and as signed bytes. */
	pack_start("u32");
	for (pair = 0U; pair < 4U; pair++) {
		pack_append("r[%u] = dot4U8Packed(a[%u], a[%u]);\n", 2U * pair, 2U * pair, 2U * pair + 1U);
		pack_append("r[%u] = u32(dot4I8Packed(a[%u], a[%u]));\n", 2U * pair + 1U, 2U * pair, 2U * pair + 1U);
		sum = 0U;
		signed_sum = 0;
		for (lane = 0U; lane < 4U; lane++) {
			left = (words[2U * pair] >> (8U * lane)) & 0xffU;
			right = (words[2U * pair + 1U] >> (8U * lane)) & 0xffU;
			sum += left * right;
			signed_sum += (int)(signed char)left * (int)(signed char)right;
		}
		pack_expected[2U * pair] = sum;
		pack_expected[2U * pair + 1U] = (uint32_t)signed_sum;
	}
	pack_append("}\n");
	memcpy(pack_input, words, sizeof(words));
	pack_refused_by_powervr();
	emit_run("pack-dots", pack_text, pack_input, 8U, pack_expected, 8U);
}

/*
 * The four normalized packings on values in range, out of it, and at the
 * halves where floor(0.5 + v) differs from rounding to even.
 */
static void
pack_normalized_cases(void)
{
	static const float values[PACK_NORMALS] = {
		-2.0f, -1.0f, -0.75f, -0.5f,
		-0.25f, -0.1f, 0.0f, 0.1f,
		0.25f, 0.5f, 0.75f, 1.0f,
		2.0f, 100.0f, -100.0f, 0.999f
	};
	uint32_t group;
	uint32_t lane;
	uint32_t word;
	uint32_t index;

	/* Four vec4 and eight vec2 of the sixteen values, each made in the shader from a thousandth. */
	pack_start("u32");
	for (index = 0U; index < PACK_NORMALS; index++) {
		pack_input[index] = (uint32_t)(int)(values[index] * 1000.0f);
		pack_append("let f%u = f32(i32(a[%u])) / 1000.0;\n", index, index);
	}
	word = 0U;
	for (group = 0U; group < 4U; group++) {
		pack_append("r[%u] = pack4x8snorm(vec4f(f%u, f%u, f%u, f%u));\n", word, 4U * group, 4U * group + 1U, 4U * group + 2U, 4U * group + 3U);
		pack_append("r[%u] = pack4x8unorm(vec4f(f%u, f%u, f%u, f%u));\n", word + 1U, 4U * group, 4U * group + 1U, 4U * group + 2U, 4U * group + 3U);
		pack_expected[word] = 0U;
		pack_expected[word + 1U] = 0U;
		for (lane = 0U; lane < 4U; lane++) {
			pack_expected[word] |= (pack_normalize(values[4U * group + lane], 127.0f, -1.0f) & 0xffU) << (8U * lane);
			pack_expected[word + 1U] |= (pack_normalize(values[4U * group + lane], 255.0f, 0.0f) & 0xffU) << (8U * lane);
		}
		word += 2U;
	}
	for (group = 0U; group < 8U; group++) {
		pack_append("r[%u] = pack2x16snorm(vec2f(f%u, f%u));\n", word, 2U * group, 2U * group + 1U);
		pack_append("r[%u] = pack2x16unorm(vec2f(f%u, f%u));\n", word + 1U, 2U * group, 2U * group + 1U);
		pack_expected[word] = 0U;
		pack_expected[word + 1U] = 0U;
		for (lane = 0U; lane < 2U; lane++) {
			pack_expected[word] |= (pack_normalize(values[2U * group + lane], 32767.0f, -1.0f) & 0xffffU) << (16U * lane);
			pack_expected[word + 1U] |= (pack_normalize(values[2U * group + lane], 65535.0f, 0.0f) & 0xffffU) << (16U * lane);
		}
		word += 2U;
	}
	pack_append("}\n");
	emit_run("pack-normalized", pack_text, pack_input, PACK_NORMALS, pack_expected, word);
}

/* floor(0.5 + scale * min(1, max(low, value))) as a whole number's two's complement. */
static uint32_t
pack_normalize(
	float value,
	float scale,
	float low)
{
	float held;
	float scaled;

	/* The value as the shader makes it from a thousandth. */
	held = (float)(int)(value * 1000.0f) / 1000.0f;
	if (held < low)
		held = low;
	if (held > 1.0f)
		held = 1.0f;
	scaled = scale * held;
	scaled = 0.5f + scaled;

	/* Succeeded: the rounded whole number. */
	return (uint32_t)(int)floorf(scaled);
}

/* pack2x16float on values binary16 holds exactly. */
static void
pack_floats(void)
{
	/* 0, 1, -1, 0.5, 2, -2.25, 1.5, 65504, -65504, 1024, 2 to the -14 and 100, in units of 2 to the -14. */
	static const int32_t values[12] = {
		0, 16384, -16384, 8192, 32768, -36864, 24576, 1073217536, -1073217536, 16777216, 1, 1638400
	};
	static const uint32_t halves[12] = {
		0x0000U, 0x3c00U, 0xbc00U, 0x3800U, 0x4000U, 0xc080U, 0x3e00U, 0x7bffU, 0xfbffU, 0x6400U, 0x0400U, 0x5640U
	};
	uint32_t index;

	/* A pair of values to a word. */
	pack_start("u32");
	for (index = 0U; index < 6U; index++) {
		pack_append("r[%u] = pack2x16float(vec2f(vec2<i32>(i32(a[%u]), i32(a[%u]))) / 16384.0);\n", index, 2U * index, 2U * index + 1U);
		pack_expected[index] = halves[2U * index] | (halves[2U * index + 1U] << 16U);
	}
	pack_append("}\n");
	for (index = 0U; index < 12U; index++)
		pack_input[index] = (uint32_t)values[index];
	emit_run("pack-half", pack_text, pack_input, 12U, pack_expected, 6U);
}

/* The five unpackings, their values at the ends and in between. */
static void
pack_unpacks(void)
{
	static const uint32_t words[4] = { 0x7f8081ffU, 0x00804001U, 0xc0003c00U, 0x7bff8000U };
	static float expected[64];
	uint32_t word;
	uint32_t lane;
	uint32_t byte;
	uint32_t half;
	uint32_t at;
	float value;

	/* Each word through each of the five. */
	pack_start("vec4<f32>");
	at = 0U;
	for (word = 0U; word < 2U; word++) {
		pack_append("r[%u] = unpack4x8snorm(a[%u]);\n", 4U * word, word);
		pack_append("r[%u] = unpack4x8unorm(a[%u]);\n", 4U * word + 1U, word);
		pack_append("r[%u] = vec4f(unpack2x16snorm(a[%u]), unpack2x16unorm(a[%u]));\n", 4U * word + 2U, word, word);
		pack_append("r[%u] = vec4f(unpack2x16float(a[%u]), unpack2x16float(a[%u]));\n", 4U * word + 3U, word + 2U, word + 2U);
		for (lane = 0U; lane < 4U; lane++) {
			byte = (words[word] >> (8U * lane)) & 0xffU;
			value = (float)(signed char)byte / 127.0f;
			if (value < -1.0f)
				value = -1.0f;
			expected[at + lane] = value;
			expected[at + 4U + lane] = (float)byte / 255.0f;
		}
		for (lane = 0U; lane < 2U; lane++) {
			half = (words[word] >> (16U * lane)) & 0xffffU;
			value = (float)(int16_t)half / 32767.0f;
			if (value < -1.0f)
				value = -1.0f;
			expected[at + 8U + lane] = value;
			expected[at + 10U + lane] = (float)half / 65535.0f;
		}
		at += 16U;
	}
	pack_append("}\n");

	/* The halves of the last two words: 1 and -2, then -0 and 65504. */
	expected[12] = 1.0f;
	expected[13] = -2.0f;
	expected[14] = 1.0f;
	expected[15] = -2.0f;
	expected[28] = -0.0f;
	expected[29] = 65504.0f;
	expected[30] = -0.0f;
	expected[31] = 65504.0f;
	memcpy(pack_input, words, sizeof(words));
	emit_run_near("pack-unpack", pack_text, pack_input, 4U, expected, 32U, 1.0e-6f);
}

/* pack4xI8, pack4xU8, their clamping forms and the unpacking of bytes. */
static void
pack_bytes(void)
{
	static const int32_t signed_values[8] = { -129, -128, 127, 128, 300, -300, 0, -1 };
	static const uint32_t unsigned_values[4] = { 0U, 255U, 256U, 0xffffffffU };
	uint32_t group;
	uint32_t lane;
	uint32_t word;
	uint32_t clamped;
	int32_t held;
	uint32_t plain;

	/* The signed values as two vectors, the unsigned ones as one. */
	pack_start("u32");
	word = 0U;
	for (group = 0U; group < 2U; group++) {
		pack_append("let s%u = vec4<i32>(vec4<u32>(a[%u], a[%u], a[%u], a[%u]));\n", group,
			4U * group, 4U * group + 1U, 4U * group + 2U, 4U * group + 3U);
		pack_append("r[%u] = pack4xI8(s%u);\n", word, group);
		pack_append("r[%u] = pack4xI8Clamp(s%u);\n", word + 1U, group);
		pack_expected[word] = 0U;
		pack_expected[word + 1U] = 0U;
		for (lane = 0U; lane < 4U; lane++) {
			held = signed_values[4U * group + lane];
			pack_input[4U * group + lane] = (uint32_t)held;
			pack_expected[word] |= ((uint32_t)held & 0xffU) << (8U * lane);
			if (held < -128)
				held = -128;
			if (held > 127)
				held = 127;
			pack_expected[word + 1U] |= ((uint32_t)held & 0xffU) << (8U * lane);
		}
		word += 2U;
	}
	pack_append("let u = vec4<u32>(a[8], a[9], a[10], a[11]);\n");
	pack_append("r[%u] = pack4xU8(u);\n", word);
	pack_append("r[%u] = pack4xU8Clamp(u);\n", word + 1U);
	pack_expected[word] = 0U;
	pack_expected[word + 1U] = 0U;
	for (lane = 0U; lane < 4U; lane++) {
		plain = unsigned_values[lane];
		pack_input[8U + lane] = plain;
		pack_expected[word] |= (plain & 0xffU) << (8U * lane);
		clamped = plain;
		if (clamped > 255U)
			clamped = 255U;
		pack_expected[word + 1U] |= clamped << (8U * lane);
	}
	word += 2U;

	/* Both unpackings of one word with a sign in each byte and without. */
	pack_append("let low = unpack4xI8(a[12]);\n");
	pack_append("let high = unpack4xU8(a[12]);\n");
	for (lane = 0U; lane < 4U; lane++) {
		pack_append("r[%u] = u32(low[%u]);\n", word + lane, lane);
		pack_append("r[%u] = high[%u];\n", word + 4U + lane, lane);
		plain = (0x80ff7f01U >> (8U * lane)) & 0xffU;
		pack_expected[word + lane] = (uint32_t)(int32_t)(signed char)plain;
		pack_expected[word + 4U + lane] = plain;
	}
	pack_input[12] = 0x80ff7f01U;
	word += 8U;
	pack_append("}\n");
	emit_run("pack-bytes", pack_text, pack_input, 13U, pack_expected, word);
}

/*
 * quantizeToF16: a value binary16 holds comes back as it is, and one it does
 * not comes back as one of its two neighbours (either rounding).
 */
static void
pack_quantize(void)
{
	uint32_t index;

	/* 1, -0.5, 65504 and 2 to the -14 exactly; a third as 0x3555 or 0x3556 (349440 and 349696 2 to the -20ths). */
	pack_start("vec4<u32>");
	pack_append("let exact = vec4f(f32(a[0]), -f32(a[1]) / 2.0, f32(a[2]), f32(a[3]) / 16384.0);\n");
	pack_append("r[0] = vec4<u32>(quantizeToF16(exact) == exact);\n");
	pack_append("let third = f32(a[0]) / f32(a[4]);\n");
	pack_append("let rounded = quantizeToF16(third);\n");
	pack_append("let near = vec2f(f32(a[5]), f32(a[6])) / 1048576.0;\n");
	pack_append("r[1] = vec4<u32>(u32(rounded == near.x) + u32(rounded == near.y), u32(third != rounded),\n");
	pack_append("\tu32(quantizeToF16(exact.w) == exact.w), u32(quantizeToF16(-third) < 0.0));\n");
	pack_append("}\n");
	pack_input[0] = 1U;
	pack_input[1] = 1U;
	pack_input[2] = 65504U;
	pack_input[3] = 1U;
	pack_input[4] = 3U;
	pack_input[5] = 349440U;
	pack_input[6] = 349696U;
	for (index = 0U; index < 8U; index++)
		pack_expected[index] = 1U;
	emit_run("pack-quantize", pack_text, pack_input, 7U, pack_expected, 8U);
}

/* frexp and modf of a vector and of a scalar, and their members of a let of a constant. */
static void
pack_split(void)
{
	/* 0, 1, -1.5, 8, 0.75, 100.75, -100.75 and 2 to the 28, in quarters. */
	static const int32_t values[8] = { 0, 4, -6, 32, 3, 403, -403, 1073741824 };
	static float parts[32];
	uint32_t index;
	int exponent;
	float fraction;
	float whole;

	/* The fraction, the exponent and the value back again. */
	pack_start("vec4<u32>");
	for (index = 0U; index < 2U; index++) {
		pack_append("let v%u = vec4f(f32(i32(a[%u])), f32(i32(a[%u])), f32(i32(a[%u])), f32(i32(a[%u]))) / 4.0;\n",
			index, 4U * index, 4U * index + 1U, 4U * index + 2U, 4U * index + 3U);
		pack_append("let s%u = frexp(v%u);\n", index, index);
		pack_append("r[%u] = vec4<u32>(vec4<i32>(s%u.fract * 1024.0 * 1024.0));\n", 3U * index, index);
		pack_append("r[%u] = vec4<u32>(s%u.exp);\n", 3U * index + 1U, index);
		pack_append("r[%u] = vec4<u32>(ldexp(s%u.fract, s%u.exp) == v%u);\n", 3U * index + 2U, index, index, index);
	}
	pack_append("let c = frexp(12.0);\n");
	pack_append("r[6] = vec4<u32>(u32(c.exp), u32(c.fract * 16.0), u32(frexp(f32(a[8])).exp), u32(frexp(f32(a[8])).fract * 16.0));\n");
	pack_append("}\n");

	/* The input's values are quarters, exact in f32. */
	for (index = 0U; index < 8U; index++) {
		pack_input[index] = (uint32_t)values[index];
		whole = (float)(int)pack_input[index] / 4.0f;
		fraction = frexpf(whole, &exponent);
		pack_expected[(index / 4U) * 12U + index % 4U] = (uint32_t)(int)(fraction * 1024.0f * 1024.0f);
		pack_expected[(index / 4U) * 12U + 4U + index % 4U] = (uint32_t)exponent;
		pack_expected[(index / 4U) * 12U + 8U + index % 4U] = 1U;
	}
	pack_input[8] = 12U;
	pack_expected[24] = 4U;
	pack_expected[25] = 12U;
	pack_expected[26] = 4U;
	pack_expected[27] = 12U;
	pack_refused_by_powervr();
	emit_run("pack-frexp", pack_text, pack_input, 9U, pack_expected, 28U);

	/* modf's fraction and whole part, compared as floats so that -0 is 0. */
	pack_start("vec4<f32>");
	for (index = 0U; index < 2U; index++) {
		pack_append("let v%u = vec4f(f32(i32(a[%u])), f32(i32(a[%u])), f32(i32(a[%u])), f32(i32(a[%u]))) / 4.0;\n",
			index, 4U * index, 4U * index + 1U, 4U * index + 2U, 4U * index + 3U);
		pack_append("r[%u] = modf(v%u).fract;\n", 2U * index, index);
		pack_append("r[%u] = modf(v%u).whole;\n", 2U * index + 1U, index);
	}
	pack_append("let c = modf(-1.5);\n");
	pack_append("let s = modf(f32(a[9]) / 4.0);\n");
	pack_append("r[4] = vec4f(c.fract, c.whole, s.fract, s.whole);\n");
	pack_append("}\n");
	for (index = 0U; index < 8U; index++) {
		whole = (float)(int)pack_input[index] / 4.0f;
		fraction = modff(whole, &whole);
		parts[(index / 4U) * 8U + index % 4U] = fraction;
		parts[(index / 4U) * 8U + 4U + index % 4U] = whole;
	}
	pack_input[9] = 7U;
	parts[16] = -0.5f;
	parts[17] = -1.0f;
	parts[18] = 0.75f;
	parts[19] = 1.0f;
	emit_run_near("pack-modf", pack_text, pack_input, 10U, parts, 20U, 0.0f);
}

/* ldexp with exponents in the float's range and far below it. */
static void
pack_scale(void)
{
	/* 1, -3.5, 0.5, 1, 1024, 0, 2 to the 29 and 1.5, in halves. */
	static const int32_t values[8] = { 2, -7, 1, 2, 2048, 0, 1073741824, 3 };
	static const int32_t exponents[8] = { 0, 3, 127, -126, -10, 100, -300, -2147483647 };
	static float scaled[9];
	uint32_t index;
	int exponent;

	/* Each value beside its exponent. */
	pack_start("f32");
	for (index = 0U; index < 8U; index++) {
		pack_input[index] = (uint32_t)values[index];
		pack_input[8U + index] = (uint32_t)exponents[index];
		pack_append("r[%u] = ldexp(f32(i32(a[%u])) / 2.0, i32(a[%u]));\n", index, index, 8U + index);
		exponent = exponents[index];
		if (exponent < -300)
			exponent = -300;
		scaled[index] = ldexpf((float)(int)pack_input[index] / 2.0f, exponent);
	}
	pack_append("r[8] = ldexp(vec2f(f32(a[0])), vec2<i32>(i32(a[9]), -1)).y;\n");
	pack_append("}\n");
	scaled[8] = 1.0f;
	emit_run_near("pack-ldexp", pack_text, pack_input, 16U, scaled, 9U, 0.0f);
}

/* The derivatives of the fragment's position, whose x and y grow by 1 a pixel to the right and down. */
static void
pack_derivatives(void)
{
	static const char *plain =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(position) at: vec4f) -> @location(0) vec4f {\n"
		"  return vec4f(dpdx(at.x), dpdy(at.y), fwidth(at.x), dpdy(at.x));\n}\n";
	static const char *coarse =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(position) at: vec4f) -> @location(0) vec4f {\n"
		"  return vec4f(dpdxCoarse(at.x), dpdyCoarse(at.y * 3.0), fwidthCoarse(at.x + at.y), dpdyCoarse(at.x));\n}\n";
	static const char *fine =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(position) at: vec4f) -> @location(0) vec4f {\n"
		"  return vec4f(dpdxFine(at.x * 2.0), dpdyFine(at.y), fwidthFine(-at.x), dpdxFine(at.y));\n}\n";
	static const char *vectors =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(position) at: vec4f) -> @location(0) vec4f {\n"
		"  return vec4f(dpdx(at.xy), dpdy(at.xy));\n}\n";
	static const float plain_values[4] = { 1.0f, 1.0f, 1.0f, 0.0f };
	static const float coarse_values[4] = { 1.0f, 3.0f, 2.0f, 0.0f };
	static const float fine_values[4] = { 2.0f, 1.0f, 1.0f, 0.0f };
	static const float vector_values[4] = { 1.0f, 0.0f, 0.0f, 1.0f };

	/* Each of the nine names, scalar and vector. */
	pack_picture("pack-derivative", plain, plain_values);
	pack_picture("pack-derivative-coarse", coarse, coarse_values);
	pack_picture("pack-derivative-fine", fine, fine_values);
	pack_picture("pack-derivative-vector", vectors, vector_values);
}

/* Draws a triangle over the picture and compares every pixel. */
static void
pack_picture(
	const char *name,
	const char *source,
	const float *expected)
{
	static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	static struct emit_picture picture;
	struct emit_input input;
	float values[4];
	char detail[160];
	uint32_t pixel;
	int same;
	int drawn;

	/* The positions at location 0, drawn into a float picture. */
	memset(&picture, 0, sizeof(picture));
	memset(&input, 0, sizeof(input));
	input.location = 0U;
	input.format = VK_FORMAT_R32G32_SFLOAT;
	input.stride = 8U;
	input.data = triangle;
	picture.inputs = &input;
	picture.input_count = 1U;
	picture.vertices = 3U;
	picture.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	drawn = emit_draw(name, source, &picture);
	if (!drawn)
		return;

	/* Every pixel holds the four values. */
	for (pixel = 0U; pixel < 16U * 16U; pixel++) {
		memcpy(values, &picture.pixels[pixel * 4U], sizeof(values));
		same = values[0] == expected[0] && values[1] == expected[1] && values[2] == expected[2] && values[3] == expected[3];
		if (same)
			continue;
		(void)snprintf(detail, sizeof(detail), "pixel %u is %g %g %g %g", pixel, (double)values[0], (double)values[1], (double)values[2], (double)values[3]);
		emit_check(name, 0, detail);
		return;
	}
	emit_check(name, 1, "");
}
