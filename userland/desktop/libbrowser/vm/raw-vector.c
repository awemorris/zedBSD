/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loop of the vector instructions of WebAssembly's code units
 * (vm/raw-vector.h).  A v128 is two number registers, the low half in the
 * first: its byte 0 is the low byte of the first register, and lane 0 is the
 * lowest lane.  Every instruction reads all it reads before it writes, so its
 * result may overlap an operand in any way.  The check of a unit (raw.c) has
 * seen every register number, so only the lane numbers are masked here.
 *
 * The operations on lanes are plain loops of C over a fixed number of lanes,
 * without a branch in their bodies where the operation allows it, so that the
 * compiler may make vector instructions of them; the result is the same bits
 * whether it does or not.  A floating-point operation that gives a NaN gives
 * the canonical one, as the scalar operations do (vm/raw-float.h), but pmin,
 * pmax, abs and neg, which keep the operand's bits.
 */

#include "vm/raw-vector.h"
#include "vm/raw.h"
#include "vm/raw-bytes.h"
#include "vm/raw-float.h"

#include <stdint.h>
#include <string.h>

/*
 * The shapes of the loop's cases, which use the loop's own locals.  A memory
 * instruction has the address's register in the low half of its second word
 * and the offset in the third; VECTOR_PLACE points place at its bytes, or ends
 * the loop with a trap, nothing written, when they are not all in the memory.
 */
#define VECTOR_PLACE(bytes) \
	second = words[pc + 1U]; \
	address = (uint64_t)(uint32_t)registers[second & 0xFFFFU] + words[pc + 2U]; \
	if (address + (bytes) > memory_bytes) { \
		*trapped = 1; \
		return pc; \
	} \
	place = memory + address

/* Eight bytes read, each lane of from widened to to (from says whether with a sign). */
#define VECTOR_LOAD_WIDEN(operation, from, to, lanes, count, bits) \
	case operation: \
		VECTOR_PLACE(8U); \
		value = raw_load_64(place); \
		for (index = 0U; index < (count); index++) \
			lanes[index] = (to)(from)(value >> (index * (bits))); \
		vector_write(&registers[a], lanes, (bits) / 4U); \
		pc += 3U; \
		break

/* A value read from the memory, into every lane: repeat has one bit at the bottom of each lane. */
#define VECTOR_LOAD_SPLAT(operation, bytes, load, repeat) \
	case operation: \
		VECTOR_PLACE(bytes); \
		value = (load) * (repeat); \
		registers[a] = value; \
		registers[a + 1U] = value; \
		pc += 3U; \
		break

/* The low bits of a register, the lane's width, into every lane. */
#define VECTOR_SPLAT(operation, mask, repeat) \
	case operation: \
		value = (registers[words[pc + 1U] & 0xFFFFU] & (mask)) * (repeat); \
		registers[a] = value; \
		registers[a + 1U] = value; \
		pc += 2U; \
		break

/* A lane of bits bits, its number in the third word, as a number (value). */
#define VECTOR_EXTRACT(operation, bits, expression) \
	case operation: \
		lane = words[pc + 2U] & (128U / (bits) - 1U); \
		value = vector_lane(&registers[words[pc + 1U] & 0xFFFFU], lane, (bits)); \
		registers[a] = (expression); \
		pc += 3U; \
		break

/* A vector with one lane of bits bits replaced by the number register in the second word's high half. */
#define VECTOR_REPLACE(operation, bits) \
	case operation: \
		second = words[pc + 1U]; \
		vector_get(halves, registers, second & 0xFFFFU); \
		value = registers[second >> 16]; \
		lane = words[pc + 2U] & (128U / (bits) - 1U); \
		vector_set_lane(halves, lane, (bits), value); \
		vector_put(registers, a, halves); \
		pc += 3U; \
		break

/* A vector (the second word's high half) with one lane of bytes bytes read from the memory. */
#define VECTOR_LOAD_LANE(operation, bytes, load) \
	case operation: \
		VECTOR_PLACE(bytes); \
		vector_get(halves, registers, second >> 16); \
		lane = words[pc + 3U] & (16U / (bytes) - 1U); \
		vector_set_lane(halves, lane, (bytes) * 8U, (load)); \
		vector_put(registers, a, halves); \
		pc += 4U; \
		break

/* One lane of bytes bytes of a vector (the second word's high half) written to the memory. */
#define VECTOR_STORE_LANE(operation, bytes, store) \
	case operation: \
		VECTOR_PLACE(bytes); \
		lane = words[pc + 3U] & (16U / (bytes) - 1U); \
		value = vector_lane(&registers[second >> 16], lane, (bytes) * 8U); \
		store; \
		pc += 4U; \
		break

/* Two vectors' bits, each half by itself: left and right are the halves. */
#define VECTOR_BITS(operation, expression) \
	case operation: \
		second = words[pc + 1U]; \
		vector_get(left, registers, second & 0xFFFFU); \
		vector_get(right, registers, second >> 16); \
		for (index = 0U; index < 2U; index++) \
			halves[index] = (expression); \
		vector_put(registers, a, halves); \
		pc += 2U; \
		break

/*
 * The lanes of an instruction's operands (x and y, the specification's names)
 * and of its result (z), read by their width.  f and g are the lanes of w and
 * d taken as floating-point numbers.
 */
union vector_lanes {
	uint8_t b[16];
	uint16_t h[8];
	uint32_t w[4];
	uint64_t d[2];
	float f[4];
	double g[2];
};

/*
 * The operand of the second word's low half as lanes of width bytes (x), or
 * those of its two halves (x, then y); and the end of a case, which writes z.
 */
#define VECTOR_READ_ONE(width) \
	vector_read(&x, (width), &registers[words[pc + 1U] & 0xFFFFU])

#define VECTOR_READ_TWO(width) \
	second = words[pc + 1U]; \
	vector_read(&x, (width), &registers[second & 0xFFFFU]); \
	vector_read(&y, (width), &registers[second >> 16])

#define VECTOR_WRITE(width) \
	vector_write(&registers[a], &z, (width)); \
	pc += 2U; \
	break

/* Each lane of the result from the lanes of its number in two vectors. */
#define VECTOR_BINARY(operation, member, count, expression) \
	case operation: \
		VECTOR_READ_TWO((uint32_t)sizeof(x.member[0])); \
		for (index = 0U; index < (count); index++) \
			z.member[index] = (expression); \
		VECTOR_WRITE((uint32_t)sizeof(z.member[0]))

/* Each lane of the result from the lane of its number in one vector. */
#define VECTOR_UNARY(operation, member, count, expression) \
	case operation: \
		VECTOR_READ_ONE((uint32_t)sizeof(x.member[0])); \
		for (index = 0U; index < (count); index++) \
			z.member[index] = (expression); \
		VECTOR_WRITE((uint32_t)sizeof(z.member[0]))

/* All ones in the lanes where the relation holds, of numbers taken as number. */
#define VECTOR_COMPARE(operation, member, count, number, relation) \
	VECTOR_BINARY(operation, member, count, 0U - (uint32_t)((number)x.member[index] relation (number)y.member[index]))

#define VECTOR_COMPARE_64(operation, number, relation) \
	VECTOR_BINARY(operation, d, 2U, 0ULL - (uint64_t)((number)x.d[index] relation (number)y.d[index]))

/* The sum or difference of two signed lanes, held within low and high. */
#define VECTOR_SIGNED_SATURATE(operation, member, count, number, sign, low, high) \
	VECTOR_BINARY(operation, member, count, \
	    vector_clamp((int32_t)(number)x.member[index] sign (int32_t)(number)y.member[index], (low), (high)))

/* The smaller or the larger of two lanes (relation says which), of numbers taken as number. */
#define VECTOR_PICK(operation, member, count, number, relation) \
	VECTOR_BINARY(operation, member, count, \
	    vector_choose(0U - (uint32_t)((number)x.member[index] relation (number)y.member[index]), x.member[index], y.member[index]))

/* Each lane moved by the i32 in the second word's high half, modulo the lane's bits. */
#define VECTOR_SHIFT(operation, member, count, bits, expression) \
	case operation: \
		second = words[pc + 1U]; \
		vector_read(&x, (uint32_t)sizeof(x.member[0]), &registers[second & 0xFFFFU]); \
		shift = (uint32_t)registers[second >> 16] & ((bits) - 1U); \
		for (index = 0U; index < (count); index++) \
			z.member[index] = (expression); \
		VECTOR_WRITE((uint32_t)sizeof(z.member[0]))

/* 1 when no lane is zero. */
#define VECTOR_ALL_TRUE(operation, member, count) \
	case operation: \
		VECTOR_READ_ONE((uint32_t)sizeof(x.member[0])); \
		truth = 1U; \
		for (index = 0U; index < (count); index++) \
			truth &= (uint32_t)(x.member[index] != 0U); \
		registers[a] = truth; \
		pc += 2U; \
		break

/* The top bit of each lane (top is its number), at the bit of the lane's number. */
#define VECTOR_BITMASK(operation, member, count, top) \
	case operation: \
		VECTOR_READ_ONE((uint32_t)sizeof(x.member[0])); \
		value = 0U; \
		for (index = 0U; index < (count); index++) \
			value |= (uint64_t)(x.member[index] >> (top)) << index; \
		registers[a] = value; \
		pc += 2U; \
		break

/* The signed lanes of two vectors held within low and high, the first's below the second's. */
#define VECTOR_NARROW(operation, from, to, half, number, low, high) \
	case operation: \
		VECTOR_READ_TWO((uint32_t)sizeof(x.from[0])); \
		for (index = 0U; index < (half); index++) { \
			z.to[index] = vector_clamp((int32_t)(number)x.from[index], (low), (high)); \
			z.to[index + (half)] = vector_clamp((int32_t)(number)y.from[index], (low), (high)); \
		} \
		VECTOR_WRITE((uint32_t)sizeof(z.to[0]))

/* The count lanes from first, each widened to wide with number's sign. */
#define VECTOR_EXTEND(operation, from, to, count, first, number, wide) \
	case operation: \
		VECTOR_READ_ONE((uint32_t)sizeof(x.from[0])); \
		for (index = 0U; index < (count); index++) \
			z.to[index] = (wide)(number)x.from[index + (first)]; \
		VECTOR_WRITE((uint32_t)sizeof(z.to[0]))

/* The products of the count lanes from first, each taken as number and multiplied as product. */
#define VECTOR_EXTMUL(operation, from, to, count, first, number, product, wide) \
	case operation: \
		VECTOR_READ_TWO((uint32_t)sizeof(x.from[0])); \
		for (index = 0U; index < (count); index++) \
			z.to[index] = (wide)((product)(number)x.from[index + (first)] * (product)(number)y.from[index + (first)]); \
		VECTOR_WRITE((uint32_t)sizeof(z.to[0]))

/* The sums of the lanes of each pair, widened. */
#define VECTOR_EXTADD(operation, from, to, count, number, wide) \
	case operation: \
		VECTOR_READ_ONE((uint32_t)sizeof(x.from[0])); \
		for (index = 0U; index < (count); index++) \
			z.to[index] = (wide)((int32_t)(number)x.from[2U * index] + (int32_t)(number)x.from[2U * index + 1U]); \
		VECTOR_WRITE((uint32_t)sizeof(z.to[0]))

/*
 * One floating-point operation on the lanes of two vectors, then, in a loop of
 * its own, the canonical NaN in the lanes that came out as a NaN: a test in the
 * first loop would keep the compiler from making vector instructions of it.
 */
#define VECTOR_ARITHMETIC(operation, numbers, member, count, mask, mask_type, canonical, sign) \
	case operation: \
		VECTOR_READ_TWO((uint32_t)sizeof(x.member[0])); \
		for (index = 0U; index < (count); index++) \
			z.numbers[index] = x.numbers[index] sign y.numbers[index]; \
		for (index = 0U; index < (count); index++) { \
			mask = 0U - (mask_type)(z.numbers[index] != z.numbers[index]); \
			z.member[index] = (z.member[index] & ~mask) | ((canonical) & mask); \
		} \
		VECTOR_WRITE((uint32_t)sizeof(z.member[0]))

static __inline uint32_t vector_clamp(int32_t value, int32_t low, int32_t high);
static __inline uint32_t vector_choose(uint32_t mask, uint32_t chosen, uint32_t other);
static __inline uint64_t vector_choose_64(uint64_t mask, uint64_t chosen, uint64_t other);
static __inline uint32_t vector_ones(uint32_t byte);
static __inline uint8_t vector_add_saturated_8(uint8_t first, uint8_t second);
static __inline uint16_t vector_add_saturated_16(uint16_t first, uint16_t second);
static __inline uint32_t vector_f32_min(uint32_t first_bits, uint32_t second_bits, float first, float second);
static __inline uint32_t vector_f32_max(uint32_t first_bits, uint32_t second_bits, float first, float second);
static __inline uint64_t vector_f64_min(uint64_t first_bits, uint64_t second_bits, double first, double second);
static __inline uint64_t vector_f64_max(uint64_t first_bits, uint64_t second_bits, double first, double second);
static __inline void vector_get(uint64_t *halves, const uint64_t *registers, uint32_t number);
static __inline void vector_put(uint64_t *registers, uint32_t number, const uint64_t *halves);
static __inline uint64_t vector_lane(const uint64_t *halves, uint32_t lane, uint32_t bits);
static __inline void vector_set_lane(uint64_t *halves, uint32_t lane, uint32_t bits, uint64_t value);
static __inline uint32_t vector_turned(uint32_t place, uint32_t width);
static __inline void vector_read(void *lanes, uint32_t width, const uint64_t *registers);
static __inline void vector_write(uint64_t *registers, const void *lanes, uint32_t width);
static __inline void vector_selectors(uint8_t *selectors, const uint32_t *words);

/*
 * Runs the vector instructions from pc on.
 *
 * With one set only the instruction at pc is run.  Returns the pc of the first
 * instruction that is no vector instruction, or, with *trapped set to 1, of the
 * instruction that reaches past the memory and wrote nothing.  words are the
 * unit's, which the check has seen whole; registers, globals and the memory are
 * the running frame's and instance's.
 */
uint32_t
vm_raw_vector_run(
	const uint32_t *words,
	uint32_t pc,
	uint64_t *registers,
	uint64_t *const *globals,
	unsigned char *memory,
	uint64_t memory_bytes,
	int one,
	int *trapped)
{
	uint64_t halves[2];
	uint64_t left[2];
	uint64_t right[2];
	uint64_t chooser[2];
	uint64_t *global;
	uint8_t pair[32];
	uint8_t bytes[16];
	uint8_t selectors[16];
	uint16_t lanes16[8];
	uint32_t lanes32[4];
	uint64_t lanes64[2];
	union vector_lanes x;
	union vector_lanes y;
	union vector_lanes z;
	uint64_t mask64;
	uint32_t mask32;
	uint32_t shift;
	uint32_t truth;
	int is_signed;
	unsigned char *place;
	uint64_t address;
	uint64_t value;
	uint32_t word;
	uint32_t a;
	uint32_t second;
	uint32_t source;
	uint32_t condition;
	uint32_t lane;
	uint32_t index;

	/* Nothing has trapped yet. */
	*trapped = 0;

	/* Instruction after instruction until one that is no vector instruction. */
	for (;;) {
		word = words[pc];
		a = word >> 16;
		switch (word & 0xFFFFU) {
		case VM_RAW_V128_MOVE:
			vector_get(halves, registers, words[pc + 1U] & 0xFFFFU);
			vector_put(registers, a, halves);
			pc += 2U;
			break;
		case VM_RAW_V128_SELECT:
			/* The first vector when the i32 in the third word's register is not zero. */
			second = words[pc + 1U];
			condition = (uint32_t)registers[words[pc + 2U] & 0xFFFFU];
			source = second >> 16;
			if (condition != 0U)
				source = second & 0xFFFFU;
			vector_get(halves, registers, source);
			vector_put(registers, a, halves);
			pc += 3U;
			break;
		case VM_RAW_V128_GLOBAL_GET:
			/* A global of a vector is two words in a row. */
			global = globals[words[pc + 1U]];
			halves[0] = global[0];
			halves[1] = global[1];
			vector_put(registers, a, halves);
			pc += 2U;
			break;
		case VM_RAW_V128_GLOBAL_SET:
			vector_get(halves, registers, a);
			global = globals[words[pc + 1U]];
			global[0] = halves[0];
			global[1] = halves[1];
			pc += 2U;
			break;
		case VM_RAW_V128_LOAD:
			VECTOR_PLACE(16U);
			halves[0] = raw_load_64(place);
			halves[1] = raw_load_64(place + 8);
			vector_put(registers, a, halves);
			pc += 3U;
			break;
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD8X8_S, int8_t, uint16_t, lanes16, 8U, 8U);
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD8X8_U, uint8_t, uint16_t, lanes16, 8U, 8U);
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD16X4_S, int16_t, uint32_t, lanes32, 4U, 16U);
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD16X4_U, uint16_t, uint32_t, lanes32, 4U, 16U);
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD32X2_S, int32_t, uint64_t, lanes64, 2U, 32U);
		VECTOR_LOAD_WIDEN(VM_RAW_V128_LOAD32X2_U, uint32_t, uint64_t, lanes64, 2U, 32U);
		VECTOR_LOAD_SPLAT(VM_RAW_V128_LOAD8_SPLAT, 1U, (uint64_t)place[0], 0x0101010101010101ULL);
		VECTOR_LOAD_SPLAT(VM_RAW_V128_LOAD16_SPLAT, 2U, (uint64_t)raw_load_16(place), 0x0001000100010001ULL);
		VECTOR_LOAD_SPLAT(VM_RAW_V128_LOAD32_SPLAT, 4U, (uint64_t)raw_load_32(place), 0x0000000100000001ULL);
		VECTOR_LOAD_SPLAT(VM_RAW_V128_LOAD64_SPLAT, 8U, raw_load_64(place), 1ULL);
		case VM_RAW_V128_LOAD32_ZERO:
			VECTOR_PLACE(4U);
			halves[0] = raw_load_32(place);
			halves[1] = 0U;
			vector_put(registers, a, halves);
			pc += 3U;
			break;
		case VM_RAW_V128_LOAD64_ZERO:
			VECTOR_PLACE(8U);
			halves[0] = raw_load_64(place);
			halves[1] = 0U;
			vector_put(registers, a, halves);
			pc += 3U;
			break;
		VECTOR_LOAD_LANE(VM_RAW_V128_LOAD8_LANE, 1U, (uint64_t)place[0]);
		VECTOR_LOAD_LANE(VM_RAW_V128_LOAD16_LANE, 2U, (uint64_t)raw_load_16(place));
		VECTOR_LOAD_LANE(VM_RAW_V128_LOAD32_LANE, 4U, (uint64_t)raw_load_32(place));
		VECTOR_LOAD_LANE(VM_RAW_V128_LOAD64_LANE, 8U, raw_load_64(place));
		case VM_RAW_V128_STORE:
			VECTOR_PLACE(16U);
			vector_get(halves, registers, second >> 16);
			raw_store_64(place, halves[0]);
			raw_store_64(place + 8, halves[1]);
			pc += 3U;
			break;
		VECTOR_STORE_LANE(VM_RAW_V128_STORE8_LANE, 1U, place[0] = (unsigned char)value);
		VECTOR_STORE_LANE(VM_RAW_V128_STORE16_LANE, 2U, raw_store_16(place, (uint16_t)value));
		VECTOR_STORE_LANE(VM_RAW_V128_STORE32_LANE, 4U, raw_store_32(place, (uint32_t)value));
		VECTOR_STORE_LANE(VM_RAW_V128_STORE64_LANE, 8U, raw_store_64(place, value));
		case VM_RAW_V128_CONST:
			/* Four words, the low one first. */
			halves[0] = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
			halves[1] = (uint64_t)words[pc + 3U] | ((uint64_t)words[pc + 4U] << 32);
			vector_put(registers, a, halves);
			pc += 5U;
			break;
		case VM_RAW_I8X16_SHUFFLE:
			/* The bytes of both operands in a row, chosen by the low five bits of each of the 16 numbers. */
			second = words[pc + 1U];
			vector_read(pair, 1U, &registers[second & 0xFFFFU]);
			vector_read(pair + 16, 1U, &registers[second >> 16]);
			vector_selectors(selectors, &words[pc + 2U]);
			for (index = 0U; index < 16U; index++)
				bytes[index] = pair[selectors[index] & 31U];
			vector_write(&registers[a], bytes, 1U);
			pc += 6U;
			break;
		case VM_RAW_I8X16_SWIZZLE:
			/* The bytes of the first operand, chosen by those of the second; a number of 16 or more gives 0. */
			second = words[pc + 1U];
			vector_read(pair, 1U, &registers[second & 0xFFFFU]);
			vector_read(selectors, 1U, &registers[second >> 16]);
			for (index = 0U; index < 16U; index++) {
				bytes[index] = 0U;
				if (selectors[index] < 16U)
					bytes[index] = pair[selectors[index]];
			}
			vector_write(&registers[a], bytes, 1U);
			pc += 2U;
			break;
		VECTOR_SPLAT(VM_RAW_I8X16_SPLAT, 0xFFULL, 0x0101010101010101ULL);
		VECTOR_SPLAT(VM_RAW_I16X8_SPLAT, 0xFFFFULL, 0x0001000100010001ULL);
		VECTOR_SPLAT(VM_RAW_I32X4_SPLAT, 0xFFFFFFFFULL, 0x0000000100000001ULL);
		VECTOR_SPLAT(VM_RAW_I64X2_SPLAT, UINT64_MAX, 1ULL);
		VECTOR_SPLAT(VM_RAW_F32X4_SPLAT, 0xFFFFFFFFULL, 0x0000000100000001ULL);
		VECTOR_SPLAT(VM_RAW_F64X2_SPLAT, UINT64_MAX, 1ULL);
		VECTOR_EXTRACT(VM_RAW_I8X16_EXTRACT_LANE_S, 8U, (uint32_t)(int32_t)(int8_t)value);
		VECTOR_EXTRACT(VM_RAW_I8X16_EXTRACT_LANE_U, 8U, value);
		VECTOR_EXTRACT(VM_RAW_I16X8_EXTRACT_LANE_S, 16U, (uint32_t)(int32_t)(int16_t)value);
		VECTOR_EXTRACT(VM_RAW_I16X8_EXTRACT_LANE_U, 16U, value);
		VECTOR_EXTRACT(VM_RAW_I32X4_EXTRACT_LANE, 32U, value);
		VECTOR_EXTRACT(VM_RAW_I64X2_EXTRACT_LANE, 64U, value);
		VECTOR_EXTRACT(VM_RAW_F32X4_EXTRACT_LANE, 32U, value);
		VECTOR_EXTRACT(VM_RAW_F64X2_EXTRACT_LANE, 64U, value);
		VECTOR_REPLACE(VM_RAW_I8X16_REPLACE_LANE, 8U);
		VECTOR_REPLACE(VM_RAW_I16X8_REPLACE_LANE, 16U);
		VECTOR_REPLACE(VM_RAW_I32X4_REPLACE_LANE, 32U);
		VECTOR_REPLACE(VM_RAW_I64X2_REPLACE_LANE, 64U);
		VECTOR_REPLACE(VM_RAW_F32X4_REPLACE_LANE, 32U);
		VECTOR_REPLACE(VM_RAW_F64X2_REPLACE_LANE, 64U);
		case VM_RAW_V128_NOT:
			vector_get(left, registers, words[pc + 1U] & 0xFFFFU);
			halves[0] = ~left[0];
			halves[1] = ~left[1];
			vector_put(registers, a, halves);
			pc += 2U;
			break;
		VECTOR_BITS(VM_RAW_V128_AND, left[index] & right[index]);
		VECTOR_BITS(VM_RAW_V128_ANDNOT, left[index] & ~right[index]);
		VECTOR_BITS(VM_RAW_V128_OR, left[index] | right[index]);
		VECTOR_BITS(VM_RAW_V128_XOR, left[index] ^ right[index]);
		case VM_RAW_V128_BITSELECT:
			/* The bits of the first where the third has a one, else of the second. */
			second = words[pc + 1U];
			vector_get(left, registers, second & 0xFFFFU);
			vector_get(right, registers, second >> 16);
			vector_get(chooser, registers, words[pc + 2U] & 0xFFFFU);
			for (index = 0U; index < 2U; index++)
				halves[index] = (left[index] & chooser[index]) | (right[index] & ~chooser[index]);
			vector_put(registers, a, halves);
			pc += 3U;
			break;
		case VM_RAW_V128_ANY_TRUE:
			vector_get(halves, registers, words[pc + 1U] & 0xFFFFU);
			registers[a] = 0U;
			if ((halves[0] | halves[1]) != 0U)
				registers[a] = 1U;
			pc += 2U;
			break;

		/* The comparisons of the I8X16 lanes. */
		VECTOR_COMPARE(VM_RAW_I8X16_EQ, b, 16U, uint8_t, ==);
		VECTOR_COMPARE(VM_RAW_I8X16_NE, b, 16U, uint8_t, !=);
		VECTOR_COMPARE(VM_RAW_I8X16_LT_S, b, 16U, int8_t, <);
		VECTOR_COMPARE(VM_RAW_I8X16_LT_U, b, 16U, uint8_t, <);
		VECTOR_COMPARE(VM_RAW_I8X16_GT_S, b, 16U, int8_t, >);
		VECTOR_COMPARE(VM_RAW_I8X16_GT_U, b, 16U, uint8_t, >);
		VECTOR_COMPARE(VM_RAW_I8X16_LE_S, b, 16U, int8_t, <=);
		VECTOR_COMPARE(VM_RAW_I8X16_LE_U, b, 16U, uint8_t, <=);
		VECTOR_COMPARE(VM_RAW_I8X16_GE_S, b, 16U, int8_t, >=);
		VECTOR_COMPARE(VM_RAW_I8X16_GE_U, b, 16U, uint8_t, >=);

		/* The comparisons of the I16X8 lanes. */
		VECTOR_COMPARE(VM_RAW_I16X8_EQ, h, 8U, uint16_t, ==);
		VECTOR_COMPARE(VM_RAW_I16X8_NE, h, 8U, uint16_t, !=);
		VECTOR_COMPARE(VM_RAW_I16X8_LT_S, h, 8U, int16_t, <);
		VECTOR_COMPARE(VM_RAW_I16X8_LT_U, h, 8U, uint16_t, <);
		VECTOR_COMPARE(VM_RAW_I16X8_GT_S, h, 8U, int16_t, >);
		VECTOR_COMPARE(VM_RAW_I16X8_GT_U, h, 8U, uint16_t, >);
		VECTOR_COMPARE(VM_RAW_I16X8_LE_S, h, 8U, int16_t, <=);
		VECTOR_COMPARE(VM_RAW_I16X8_LE_U, h, 8U, uint16_t, <=);
		VECTOR_COMPARE(VM_RAW_I16X8_GE_S, h, 8U, int16_t, >=);
		VECTOR_COMPARE(VM_RAW_I16X8_GE_U, h, 8U, uint16_t, >=);

		/* The comparisons of the I32X4 lanes. */
		VECTOR_COMPARE(VM_RAW_I32X4_EQ, w, 4U, uint32_t, ==);
		VECTOR_COMPARE(VM_RAW_I32X4_NE, w, 4U, uint32_t, !=);
		VECTOR_COMPARE(VM_RAW_I32X4_LT_S, w, 4U, int32_t, <);
		VECTOR_COMPARE(VM_RAW_I32X4_LT_U, w, 4U, uint32_t, <);
		VECTOR_COMPARE(VM_RAW_I32X4_GT_S, w, 4U, int32_t, >);
		VECTOR_COMPARE(VM_RAW_I32X4_GT_U, w, 4U, uint32_t, >);
		VECTOR_COMPARE(VM_RAW_I32X4_LE_S, w, 4U, int32_t, <=);
		VECTOR_COMPARE(VM_RAW_I32X4_LE_U, w, 4U, uint32_t, <=);
		VECTOR_COMPARE(VM_RAW_I32X4_GE_S, w, 4U, int32_t, >=);
		VECTOR_COMPARE(VM_RAW_I32X4_GE_U, w, 4U, uint32_t, >=);

		/* The comparisons of the i64 lanes, of which there are no unsigned ones. */
		VECTOR_COMPARE_64(VM_RAW_I64X2_EQ, uint64_t, ==);
		VECTOR_COMPARE_64(VM_RAW_I64X2_NE, uint64_t, !=);
		VECTOR_COMPARE_64(VM_RAW_I64X2_LT_S, int64_t, <);
		VECTOR_COMPARE_64(VM_RAW_I64X2_GT_S, int64_t, >);
		VECTOR_COMPARE_64(VM_RAW_I64X2_LE_S, int64_t, <=);
		VECTOR_COMPARE_64(VM_RAW_I64X2_GE_S, int64_t, >=);

		/* Addition, subtraction and multiplication, which wrap. */
		VECTOR_BINARY(VM_RAW_I8X16_ADD, b, 16U, (uint8_t)(x.b[index] + y.b[index]));
		VECTOR_BINARY(VM_RAW_I8X16_SUB, b, 16U, (uint8_t)(x.b[index] - y.b[index]));
		VECTOR_BINARY(VM_RAW_I16X8_ADD, h, 8U, (uint16_t)(x.h[index] + y.h[index]));
		VECTOR_BINARY(VM_RAW_I16X8_SUB, h, 8U, (uint16_t)(x.h[index] - y.h[index]));
		VECTOR_BINARY(VM_RAW_I16X8_MUL, h, 8U, (uint16_t)((uint32_t)x.h[index] * y.h[index]));
		VECTOR_BINARY(VM_RAW_I32X4_ADD, w, 4U, (x.w[index] + y.w[index]));
		VECTOR_BINARY(VM_RAW_I32X4_SUB, w, 4U, (x.w[index] - y.w[index]));
		VECTOR_BINARY(VM_RAW_I32X4_MUL, w, 4U, (x.w[index] * y.w[index]));
		VECTOR_BINARY(VM_RAW_I64X2_ADD, d, 2U, (x.d[index] + y.d[index]));
		VECTOR_BINARY(VM_RAW_I64X2_SUB, d, 2U, (x.d[index] - y.d[index]));
		VECTOR_BINARY(VM_RAW_I64X2_MUL, d, 2U, (x.d[index] * y.d[index]));

		/* Saturating addition and subtraction: a signed one stops at the ends of the lane, an unsigned one at 0 and all ones. */
		VECTOR_SIGNED_SATURATE(VM_RAW_I8X16_ADD_SAT_S, b, 16U, int8_t, +, -128, 127);
		VECTOR_SIGNED_SATURATE(VM_RAW_I8X16_SUB_SAT_S, b, 16U, int8_t, -, -128, 127);
		VECTOR_BINARY(VM_RAW_I8X16_ADD_SAT_U, b, 16U, vector_add_saturated_8(x.b[index], y.b[index]));
		VECTOR_BINARY(VM_RAW_I8X16_SUB_SAT_U, b, 16U,
		    (uint8_t)((x.b[index] - y.b[index]) & (0U - (uint32_t)(x.b[index] > y.b[index]))));
		VECTOR_SIGNED_SATURATE(VM_RAW_I16X8_ADD_SAT_S, h, 8U, int16_t, +, -32768, 32767);
		VECTOR_SIGNED_SATURATE(VM_RAW_I16X8_SUB_SAT_S, h, 8U, int16_t, -, -32768, 32767);
		VECTOR_BINARY(VM_RAW_I16X8_ADD_SAT_U, h, 8U, vector_add_saturated_16(x.h[index], y.h[index]));
		VECTOR_BINARY(VM_RAW_I16X8_SUB_SAT_U, h, 8U,
		    (uint16_t)((x.h[index] - y.h[index]) & (0U - (uint32_t)(x.h[index] > y.h[index]))));

		/* The smaller and the larger lane. */
		VECTOR_PICK(VM_RAW_I8X16_MIN_S, b, 16U, int8_t, <);
		VECTOR_PICK(VM_RAW_I8X16_MIN_U, b, 16U, uint8_t, <);
		VECTOR_PICK(VM_RAW_I8X16_MAX_S, b, 16U, int8_t, >);
		VECTOR_PICK(VM_RAW_I8X16_MAX_U, b, 16U, uint8_t, >);
		VECTOR_PICK(VM_RAW_I16X8_MIN_S, h, 8U, int16_t, <);
		VECTOR_PICK(VM_RAW_I16X8_MIN_U, h, 8U, uint16_t, <);
		VECTOR_PICK(VM_RAW_I16X8_MAX_S, h, 8U, int16_t, >);
		VECTOR_PICK(VM_RAW_I16X8_MAX_U, h, 8U, uint16_t, >);
		VECTOR_PICK(VM_RAW_I32X4_MIN_S, w, 4U, int32_t, <);
		VECTOR_PICK(VM_RAW_I32X4_MIN_U, w, 4U, uint32_t, <);
		VECTOR_PICK(VM_RAW_I32X4_MAX_S, w, 4U, int32_t, >);
		VECTOR_PICK(VM_RAW_I32X4_MAX_U, w, 4U, uint32_t, >);

		/* The average rounded up, computed wider than the lane. */
		VECTOR_BINARY(VM_RAW_I8X16_AVGR_U, b, 16U, (uint8_t)(((uint32_t)x.b[index] + y.b[index] + 1U) >> 1));
		VECTOR_BINARY(VM_RAW_I16X8_AVGR_U, h, 8U, (uint16_t)(((uint32_t)x.h[index] + y.h[index] + 1U) >> 1));

		/* The absolute value and the negation; the most negative number stays itself. */
		VECTOR_UNARY(VM_RAW_I8X16_ABS, b, 16U, (uint8_t)vector_choose(0U - (uint32_t)(x.b[index] >> 7), 0U - x.b[index], x.b[index]));
		VECTOR_UNARY(VM_RAW_I16X8_ABS, h, 8U, (uint16_t)vector_choose(0U - (uint32_t)(x.h[index] >> 15), 0U - x.h[index], x.h[index]));
		VECTOR_UNARY(VM_RAW_I32X4_ABS, w, 4U, vector_choose(0U - (x.w[index] >> 31), 0U - x.w[index], x.w[index]));
		VECTOR_UNARY(VM_RAW_I64X2_ABS, d, 2U, vector_choose_64(0ULL - (x.d[index] >> 63), 0ULL - x.d[index], x.d[index]));
		VECTOR_UNARY(VM_RAW_I8X16_NEG, b, 16U, (uint8_t)(0U - x.b[index]));
		VECTOR_UNARY(VM_RAW_I16X8_NEG, h, 8U, (uint16_t)(0U - x.h[index]));
		VECTOR_UNARY(VM_RAW_I32X4_NEG, w, 4U, 0U - x.w[index]);
		VECTOR_UNARY(VM_RAW_I64X2_NEG, d, 2U, 0ULL - x.d[index]);
		VECTOR_UNARY(VM_RAW_I8X16_POPCNT, b, 16U, (uint8_t)vector_ones(x.b[index]));

		/* The shifts. */
		VECTOR_SHIFT(VM_RAW_I8X16_SHL, b, 16U, 8U, (uint8_t)((uint32_t)x.b[index] << shift));
		VECTOR_SHIFT(VM_RAW_I8X16_SHR_S, b, 16U, 8U, (uint8_t)((int32_t)(int8_t)x.b[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I8X16_SHR_U, b, 16U, 8U, (uint8_t)(x.b[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I16X8_SHL, h, 8U, 16U, (uint16_t)((uint32_t)x.h[index] << shift));
		VECTOR_SHIFT(VM_RAW_I16X8_SHR_S, h, 8U, 16U, (uint16_t)((int32_t)(int16_t)x.h[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I16X8_SHR_U, h, 8U, 16U, (uint16_t)(x.h[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I32X4_SHL, w, 4U, 32U, x.w[index] << shift);
		VECTOR_SHIFT(VM_RAW_I32X4_SHR_S, w, 4U, 32U, (uint32_t)((int32_t)x.w[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I32X4_SHR_U, w, 4U, 32U, x.w[index] >> shift);
		VECTOR_SHIFT(VM_RAW_I64X2_SHL, d, 2U, 64U, x.d[index] << shift);
		VECTOR_SHIFT(VM_RAW_I64X2_SHR_S, d, 2U, 64U, (uint64_t)((int64_t)x.d[index] >> shift));
		VECTOR_SHIFT(VM_RAW_I64X2_SHR_U, d, 2U, 64U, x.d[index] >> shift);

		/* Whether every lane is not zero, and the top bits of the lanes. */
		VECTOR_ALL_TRUE(VM_RAW_I8X16_ALL_TRUE, b, 16U);
		VECTOR_BITMASK(VM_RAW_I8X16_BITMASK, b, 16U, 7U);
		VECTOR_ALL_TRUE(VM_RAW_I16X8_ALL_TRUE, h, 8U);
		VECTOR_BITMASK(VM_RAW_I16X8_BITMASK, h, 8U, 15U);
		VECTOR_ALL_TRUE(VM_RAW_I32X4_ALL_TRUE, w, 4U);
		VECTOR_BITMASK(VM_RAW_I32X4_BITMASK, w, 4U, 31U);
		VECTOR_ALL_TRUE(VM_RAW_I64X2_ALL_TRUE, d, 2U);
		VECTOR_BITMASK(VM_RAW_I64X2_BITMASK, d, 2U, 63U);

		/* The signed lanes of two vectors, saturated to the narrower signed or unsigned range. */
		VECTOR_NARROW(VM_RAW_I8X16_NARROW_I16X8_S, h, b, 8U, int16_t, -128, 127);
		VECTOR_NARROW(VM_RAW_I8X16_NARROW_I16X8_U, h, b, 8U, int16_t, 0, 255);
		VECTOR_NARROW(VM_RAW_I16X8_NARROW_I32X4_S, w, h, 4U, int32_t, -32768, 32767);
		VECTOR_NARROW(VM_RAW_I16X8_NARROW_I32X4_U, w, h, 4U, int32_t, 0, 65535);

		/* The low or high half of the lanes, widened to twice the width. */
		VECTOR_EXTEND(VM_RAW_I16X8_EXTEND_LOW_I8X16_S, b, h, 8U, 0U, int8_t, uint16_t);
		VECTOR_EXTEND(VM_RAW_I16X8_EXTEND_LOW_I8X16_U, b, h, 8U, 0U, uint8_t, uint16_t);
		VECTOR_EXTEND(VM_RAW_I16X8_EXTEND_HIGH_I8X16_S, b, h, 8U, 8U, int8_t, uint16_t);
		VECTOR_EXTEND(VM_RAW_I16X8_EXTEND_HIGH_I8X16_U, b, h, 8U, 8U, uint8_t, uint16_t);
		VECTOR_EXTEND(VM_RAW_I32X4_EXTEND_LOW_I16X8_S, h, w, 4U, 0U, int16_t, uint32_t);
		VECTOR_EXTEND(VM_RAW_I32X4_EXTEND_LOW_I16X8_U, h, w, 4U, 0U, uint16_t, uint32_t);
		VECTOR_EXTEND(VM_RAW_I32X4_EXTEND_HIGH_I16X8_S, h, w, 4U, 4U, int16_t, uint32_t);
		VECTOR_EXTEND(VM_RAW_I32X4_EXTEND_HIGH_I16X8_U, h, w, 4U, 4U, uint16_t, uint32_t);
		VECTOR_EXTEND(VM_RAW_I64X2_EXTEND_LOW_I32X4_S, w, d, 2U, 0U, int32_t, uint64_t);
		VECTOR_EXTEND(VM_RAW_I64X2_EXTEND_LOW_I32X4_U, w, d, 2U, 0U, uint32_t, uint64_t);
		VECTOR_EXTEND(VM_RAW_I64X2_EXTEND_HIGH_I32X4_S, w, d, 2U, 2U, int32_t, uint64_t);
		VECTOR_EXTEND(VM_RAW_I64X2_EXTEND_HIGH_I32X4_U, w, d, 2U, 2U, uint32_t, uint64_t);

		/* The products of the low or high half of the lanes of two vectors, which do not overflow the wider lanes. */
		VECTOR_EXTMUL(VM_RAW_I16X8_EXTMUL_LOW_I8X16_S, b, h, 8U, 0U, int8_t, int32_t, uint16_t);
		VECTOR_EXTMUL(VM_RAW_I16X8_EXTMUL_LOW_I8X16_U, b, h, 8U, 0U, uint8_t, uint32_t, uint16_t);
		VECTOR_EXTMUL(VM_RAW_I16X8_EXTMUL_HIGH_I8X16_S, b, h, 8U, 8U, int8_t, int32_t, uint16_t);
		VECTOR_EXTMUL(VM_RAW_I16X8_EXTMUL_HIGH_I8X16_U, b, h, 8U, 8U, uint8_t, uint32_t, uint16_t);
		VECTOR_EXTMUL(VM_RAW_I32X4_EXTMUL_LOW_I16X8_S, h, w, 4U, 0U, int16_t, int32_t, uint32_t);
		VECTOR_EXTMUL(VM_RAW_I32X4_EXTMUL_LOW_I16X8_U, h, w, 4U, 0U, uint16_t, uint32_t, uint32_t);
		VECTOR_EXTMUL(VM_RAW_I32X4_EXTMUL_HIGH_I16X8_S, h, w, 4U, 4U, int16_t, int32_t, uint32_t);
		VECTOR_EXTMUL(VM_RAW_I32X4_EXTMUL_HIGH_I16X8_U, h, w, 4U, 4U, uint16_t, uint32_t, uint32_t);
		VECTOR_EXTMUL(VM_RAW_I64X2_EXTMUL_LOW_I32X4_S, w, d, 2U, 0U, int32_t, int64_t, uint64_t);
		VECTOR_EXTMUL(VM_RAW_I64X2_EXTMUL_LOW_I32X4_U, w, d, 2U, 0U, uint32_t, uint64_t, uint64_t);
		VECTOR_EXTMUL(VM_RAW_I64X2_EXTMUL_HIGH_I32X4_S, w, d, 2U, 2U, int32_t, int64_t, uint64_t);
		VECTOR_EXTMUL(VM_RAW_I64X2_EXTMUL_HIGH_I32X4_U, w, d, 2U, 2U, uint32_t, uint64_t, uint64_t);

		/* The sums of adjacent lanes. */
		VECTOR_EXTADD(VM_RAW_I16X8_EXTADD_PAIRWISE_I8X16_S, b, h, 8U, int8_t, uint16_t);
		VECTOR_EXTADD(VM_RAW_I16X8_EXTADD_PAIRWISE_I8X16_U, b, h, 8U, uint8_t, uint16_t);
		VECTOR_EXTADD(VM_RAW_I32X4_EXTADD_PAIRWISE_I16X8_S, h, w, 4U, int16_t, uint32_t);
		VECTOR_EXTADD(VM_RAW_I32X4_EXTADD_PAIRWISE_I16X8_U, h, w, 4U, uint16_t, uint32_t);
		case VM_RAW_I32X4_DOT_I16X8_S:
			/* The sum of the two products of each pair, which wraps only when all four are -32768. */
			VECTOR_READ_TWO(2U);
			for (index = 0U; index < 4U; index++) {
				z.w[index] = (uint32_t)((int32_t)(int16_t)x.h[2U * index] * (int16_t)y.h[2U * index]) +
				    (uint32_t)((int32_t)(int16_t)x.h[2U * index + 1U] * (int16_t)y.h[2U * index + 1U]);
			}
			VECTOR_WRITE(4U);

		/* The product of two Q15 numbers, rounded, held within an i16: only -32768 by -32768 is past it. */
		VECTOR_BINARY(VM_RAW_I16X8_Q15MULR_SAT_S, h, 8U,
		    vector_clamp(((int32_t)(int16_t)x.h[index] * (int16_t)y.h[index] + 0x4000) >> 15, -32768, 32767));

		/* The floating-point operations: each rounds once, and a NaN is the canonical one. */
		VECTOR_ARITHMETIC(VM_RAW_F32X4_ADD, f, w, 4U, mask32, uint32_t, RAW_F32_CANONICAL, +);
		VECTOR_ARITHMETIC(VM_RAW_F32X4_SUB, f, w, 4U, mask32, uint32_t, RAW_F32_CANONICAL, -);
		VECTOR_ARITHMETIC(VM_RAW_F32X4_MUL, f, w, 4U, mask32, uint32_t, RAW_F32_CANONICAL, *);
		VECTOR_ARITHMETIC(VM_RAW_F32X4_DIV, f, w, 4U, mask32, uint32_t, RAW_F32_CANONICAL, /);
		VECTOR_ARITHMETIC(VM_RAW_F64X2_ADD, g, d, 2U, mask64, uint64_t, RAW_F64_CANONICAL, +);
		VECTOR_ARITHMETIC(VM_RAW_F64X2_SUB, g, d, 2U, mask64, uint64_t, RAW_F64_CANONICAL, -);
		VECTOR_ARITHMETIC(VM_RAW_F64X2_MUL, g, d, 2U, mask64, uint64_t, RAW_F64_CANONICAL, *);
		VECTOR_ARITHMETIC(VM_RAW_F64X2_DIV, g, d, 2U, mask64, uint64_t, RAW_F64_CANONICAL, /);

		/* min and max: a NaN is the canonical one, and -0 is below +0. */
		VECTOR_BINARY(VM_RAW_F32X4_MIN, w, 4U, vector_f32_min(x.w[index], y.w[index], x.f[index], y.f[index]));
		VECTOR_BINARY(VM_RAW_F32X4_MAX, w, 4U, vector_f32_max(x.w[index], y.w[index], x.f[index], y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_MIN, d, 2U, vector_f64_min(x.d[index], y.d[index], x.g[index], y.g[index]));
		VECTOR_BINARY(VM_RAW_F64X2_MAX, d, 2U, vector_f64_max(x.d[index], y.d[index], x.g[index], y.g[index]));

		/* pmin is y < x ? y : x, and pmax is x < y ? y : x, the bits of the one taken as they are. */
		VECTOR_BINARY(VM_RAW_F32X4_PMIN, w, 4U,
		    vector_choose(0U - (uint32_t)(y.f[index] < x.f[index]), y.w[index], x.w[index]));
		VECTOR_BINARY(VM_RAW_F32X4_PMAX, w, 4U,
		    vector_choose(0U - (uint32_t)(x.f[index] < y.f[index]), y.w[index], x.w[index]));
		VECTOR_BINARY(VM_RAW_F64X2_PMIN, d, 2U,
		    vector_choose_64(0ULL - (uint64_t)(y.g[index] < x.g[index]), y.d[index], x.d[index]));
		VECTOR_BINARY(VM_RAW_F64X2_PMAX, d, 2U,
		    vector_choose_64(0ULL - (uint64_t)(x.g[index] < y.g[index]), y.d[index], x.d[index]));

		/* abs and neg touch the sign's bit only. */
		VECTOR_UNARY(VM_RAW_F32X4_ABS, w, 4U, x.w[index] & ~RAW_F32_SIGN);
		VECTOR_UNARY(VM_RAW_F64X2_ABS, d, 2U, x.d[index] & ~RAW_F64_SIGN);
		VECTOR_UNARY(VM_RAW_F32X4_NEG, w, 4U, x.w[index] ^ RAW_F32_SIGN);
		VECTOR_UNARY(VM_RAW_F64X2_NEG, d, 2U, x.d[index] ^ RAW_F64_SIGN);

		/* The square root and the roundings, as the scalar operations. */
		VECTOR_UNARY(VM_RAW_F32X4_SQRT, w, 4U, raw_f32_sqrt(x.w[index]));
		VECTOR_UNARY(VM_RAW_F32X4_CEIL, w, 4U, raw_f32_ceil(x.w[index]));
		VECTOR_UNARY(VM_RAW_F32X4_FLOOR, w, 4U, raw_f32_floor(x.w[index]));
		VECTOR_UNARY(VM_RAW_F32X4_TRUNC, w, 4U, raw_f32_trunc(x.w[index]));
		VECTOR_UNARY(VM_RAW_F32X4_NEAREST, w, 4U, raw_f32_nearest(x.w[index]));
		VECTOR_UNARY(VM_RAW_F64X2_SQRT, d, 2U, raw_f64_sqrt(x.d[index]));
		VECTOR_UNARY(VM_RAW_F64X2_CEIL, d, 2U, raw_f64_ceil(x.d[index]));
		VECTOR_UNARY(VM_RAW_F64X2_FLOOR, d, 2U, raw_f64_floor(x.d[index]));
		VECTOR_UNARY(VM_RAW_F64X2_TRUNC, d, 2U, raw_f64_trunc(x.d[index]));
		VECTOR_UNARY(VM_RAW_F64X2_NEAREST, d, 2U, raw_f64_nearest(x.d[index]));

		/* The comparisons; with a NaN only ne holds. */
		VECTOR_BINARY(VM_RAW_F32X4_EQ, w, 4U, 0U - (uint32_t)(x.f[index] == y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_EQ, d, 2U, 0ULL - (uint64_t)(x.g[index] == y.g[index]));
		VECTOR_BINARY(VM_RAW_F32X4_NE, w, 4U, 0U - (uint32_t)(x.f[index] != y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_NE, d, 2U, 0ULL - (uint64_t)(x.g[index] != y.g[index]));
		VECTOR_BINARY(VM_RAW_F32X4_LT, w, 4U, 0U - (uint32_t)(x.f[index] < y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_LT, d, 2U, 0ULL - (uint64_t)(x.g[index] < y.g[index]));
		VECTOR_BINARY(VM_RAW_F32X4_GT, w, 4U, 0U - (uint32_t)(x.f[index] > y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_GT, d, 2U, 0ULL - (uint64_t)(x.g[index] > y.g[index]));
		VECTOR_BINARY(VM_RAW_F32X4_LE, w, 4U, 0U - (uint32_t)(x.f[index] <= y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_LE, d, 2U, 0ULL - (uint64_t)(x.g[index] <= y.g[index]));
		VECTOR_BINARY(VM_RAW_F32X4_GE, w, 4U, 0U - (uint32_t)(x.f[index] >= y.f[index]));
		VECTOR_BINARY(VM_RAW_F64X2_GE, d, 2U, 0ULL - (uint64_t)(x.g[index] >= y.g[index]));
		case VM_RAW_I32X4_TRUNC_SAT_F32X4_S:
		case VM_RAW_I32X4_TRUNC_SAT_F32X4_U:
			/* Toward zero; a NaN gives 0 and a number outside the range its end, so none fails. */
			VECTOR_READ_ONE(4U);
			is_signed = (word & 0xFFFFU) == VM_RAW_I32X4_TRUNC_SAT_F32X4_S;
			for (index = 0U; index < 4U; index++)
				(void)raw_f32_to_i32(x.w[index], is_signed, 1, &z.w[index]);
			VECTOR_WRITE(4U);
		case VM_RAW_I32X4_TRUNC_SAT_F64X2_S_ZERO:
		case VM_RAW_I32X4_TRUNC_SAT_F64X2_U_ZERO:
			/* The two lanes of the operand as the f32 form does, the high two lanes zero. */
			VECTOR_READ_ONE(8U);
			is_signed = (word & 0xFFFFU) == VM_RAW_I32X4_TRUNC_SAT_F64X2_S_ZERO;
			for (index = 0U; index < 2U; index++) {
				(void)raw_f64_to_i32(x.d[index], is_signed, 1, &z.w[index]);
				z.w[index + 2U] = 0U;
			}
			VECTOR_WRITE(4U);

		/* An i32 to the nearest float, rounded once. */
		VECTOR_UNARY(VM_RAW_F32X4_CONVERT_I32X4_S, w, 4U, raw_i32_to_f32(x.w[index], 1));
		VECTOR_UNARY(VM_RAW_F32X4_CONVERT_I32X4_U, w, 4U, raw_i32_to_f32(x.w[index], 0));
		case VM_RAW_F64X2_CONVERT_LOW_I32X4_S:
		case VM_RAW_F64X2_CONVERT_LOW_I32X4_U:
			/* The low two lanes, exactly. */
			VECTOR_READ_ONE(4U);
			is_signed = (word & 0xFFFFU) == VM_RAW_F64X2_CONVERT_LOW_I32X4_S;
			for (index = 0U; index < 2U; index++)
				z.d[index] = raw_i32_to_f64(x.w[index], is_signed);
			VECTOR_WRITE(8U);
		case VM_RAW_F32X4_DEMOTE_F64X2_ZERO:
			/* The two lanes rounded, the high two lanes zero. */
			VECTOR_READ_ONE(8U);
			for (index = 0U; index < 2U; index++) {
				z.w[index] = raw_f64_demote(x.d[index]);
				z.w[index + 2U] = 0U;
			}
			VECTOR_WRITE(4U);
		case VM_RAW_F64X2_PROMOTE_LOW_F32X4:
			/* The low two lanes, exactly. */
			VECTOR_READ_ONE(4U);
			for (index = 0U; index < 2U; index++)
				z.d[index] = raw_f32_promote(x.w[index]);
			VECTOR_WRITE(8U);
		default:
			/* Succeeded: the instruction at pc is no vector instruction. */
			return pc;
		}

		/* One instruction was asked for, and it is done. */
		if (one != 0)
			return pc;
	}
}

/* The number held within low and high, which fit a lane; no branch. */
static __inline uint32_t
vector_clamp(
	int32_t value,
	int32_t low,
	int32_t high)
{
	uint32_t below;
	uint32_t above;
	uint32_t held;

	/* All ones where the number is past an end, which takes its place. */
	below = 0U - (uint32_t)(value < low);
	above = 0U - (uint32_t)(value > high);
	held = vector_choose(below, (uint32_t)low, (uint32_t)value);

	/* Succeeded: the number within the ends. */
	return vector_choose(above, (uint32_t)high, held);
}

/* The bits of chosen where mask has ones, and of other elsewhere. */
static __inline uint32_t
vector_choose(
	uint32_t mask,
	uint32_t chosen,
	uint32_t other)
{
	/* Succeeded: one or the other, bit by bit. */
	return (chosen & mask) | (other & ~mask);
}

/* The same for 64 bits. */
static __inline uint64_t
vector_choose_64(
	uint64_t mask,
	uint64_t chosen,
	uint64_t other)
{
	/* Succeeded: one or the other, bit by bit. */
	return (chosen & mask) | (other & ~mask);
}

/* The number of one bits of a byte. */
static __inline uint32_t
vector_ones(
	uint32_t byte)
{
	uint32_t counts;

	/* The counts of each pair of bits, then of each four, then of the eight. */
	counts = byte - ((byte >> 1) & 0x55U);
	counts = (counts & 0x33U) + ((counts >> 2) & 0x33U);

	/* Succeeded: the count. */
	return (counts + (counts >> 4)) & 0x0FU;
}

/* The sum of two unsigned bytes, all ones where it does not fit. */
static __inline uint8_t
vector_add_saturated_8(
	uint8_t first,
	uint8_t second)
{
	uint8_t sum;

	/* A wrapped sum is below what was added to. */
	sum = (uint8_t)(first + second);

	/* Succeeded: the sum, or all ones. */
	return (uint8_t)(sum | (0U - (uint32_t)(sum < first)));
}

/* The same for 16 bits. */
static __inline uint16_t
vector_add_saturated_16(
	uint16_t first,
	uint16_t second)
{
	uint16_t sum;

	/* A wrapped sum is below what was added to. */
	sum = (uint16_t)(first + second);

	/* Succeeded: the sum, or all ones. */
	return (uint16_t)(sum | (0U - (uint32_t)(sum < first)));
}

/* The smaller of two floats by their bits, without a branch: a NaN is the canonical one, -0 is below +0. */
static __inline uint32_t
vector_f32_min(
	uint32_t first_bits,
	uint32_t second_bits,
	float first,
	float second)
{
	uint32_t less;
	uint32_t equal;
	uint32_t nan;
	uint32_t smaller;

	/* All ones where each holds; equal numbers have equal bits but for the zeros, where the sign stays. */
	less = 0U - (uint32_t)(first < second);
	equal = 0U - (uint32_t)(first == second);
	nan = 0U - (uint32_t)((first != first) | (second != second));
	smaller = vector_choose(less, first_bits, second_bits);
	smaller |= first_bits & equal & RAW_F32_SIGN;

	/* Succeeded: the smaller, or the canonical NaN. */
	return vector_choose(nan, RAW_F32_CANONICAL, smaller);
}

/* The larger of two floats by their bits, without a branch: a NaN is the canonical one, +0 is above -0. */
static __inline uint32_t
vector_f32_max(
	uint32_t first_bits,
	uint32_t second_bits,
	float first,
	float second)
{
	uint32_t greater;
	uint32_t equal;
	uint32_t nan;
	uint32_t larger;

	/* Of equal zeros the sign stays only when both have it. */
	greater = 0U - (uint32_t)(first > second);
	equal = 0U - (uint32_t)(first == second);
	nan = 0U - (uint32_t)((first != first) | (second != second));
	larger = vector_choose(greater, first_bits, second_bits);
	larger &= ~(equal & RAW_F32_SIGN & ~first_bits);

	/* Succeeded: the larger, or the canonical NaN. */
	return vector_choose(nan, RAW_F32_CANONICAL, larger);
}

/* The smaller of two doubles by their bits, without a branch: a NaN is the canonical one, -0 is below +0. */
static __inline uint64_t
vector_f64_min(
	uint64_t first_bits,
	uint64_t second_bits,
	double first,
	double second)
{
	uint64_t less;
	uint64_t equal;
	uint64_t nan;
	uint64_t smaller;

	/* All ones where each holds; equal numbers have equal bits but for the zeros, where the sign stays. */
	less = 0ULL - (uint64_t)(first < second);
	equal = 0ULL - (uint64_t)(first == second);
	nan = 0ULL - (uint64_t)((first != first) | (second != second));
	smaller = vector_choose_64(less, first_bits, second_bits);
	smaller |= first_bits & equal & RAW_F64_SIGN;

	/* Succeeded: the smaller, or the canonical NaN. */
	return vector_choose_64(nan, RAW_F64_CANONICAL, smaller);
}

/* The larger of two doubles by their bits, without a branch: a NaN is the canonical one, +0 is above -0. */
static __inline uint64_t
vector_f64_max(
	uint64_t first_bits,
	uint64_t second_bits,
	double first,
	double second)
{
	uint64_t greater;
	uint64_t equal;
	uint64_t nan;
	uint64_t larger;

	/* Of equal zeros the sign stays only when both have it. */
	greater = 0ULL - (uint64_t)(first > second);
	equal = 0ULL - (uint64_t)(first == second);
	nan = 0ULL - (uint64_t)((first != first) | (second != second));
	larger = vector_choose_64(greater, first_bits, second_bits);
	larger &= ~(equal & RAW_F64_SIGN & ~first_bits);

	/* Succeeded: the larger, or the canonical NaN. */
	return vector_choose_64(nan, RAW_F64_CANONICAL, larger);
}

/* Reads a vector's two registers, the low half first. */
static __inline void
vector_get(
	uint64_t *halves,
	const uint64_t *registers,
	uint32_t number)
{
	halves[0] = registers[number];
	halves[1] = registers[number + 1U];
}

/* Writes a vector's two registers, the low half first. */
static __inline void
vector_put(
	uint64_t *registers,
	uint32_t number,
	const uint64_t *halves)
{
	registers[number] = halves[0];
	registers[number + 1U] = halves[1];
}

/* The bits of one lane of a width of 8, 16, 32 or 64 bits. */
static __inline uint64_t
vector_lane(
	const uint64_t *halves,
	uint32_t lane,
	uint32_t bits)
{
	uint32_t in_half;
	uint32_t shift;
	uint64_t mask;

	/* Where the lane is, and the bits of its width. */
	in_half = 64U / bits;
	shift = (lane % in_half) * bits;
	mask = UINT64_MAX >> (64U - bits);

	/* Succeeded: the lane's bits. */
	return (halves[lane / in_half] >> shift) & mask;
}

/* Replaces one lane of a width of 8, 16, 32 or 64 bits with the low bits of a value. */
static __inline void
vector_set_lane(
	uint64_t *halves,
	uint32_t lane,
	uint32_t bits,
	uint64_t value)
{
	uint32_t in_half;
	uint32_t shift;
	uint64_t mask;

	/* Where the lane is, and the bits of its width. */
	in_half = 64U / bits;
	shift = (lane % in_half) * bits;
	mask = UINT64_MAX >> (64U - bits);

	/* The other lanes of the half are kept. */
	halves[lane / in_half] = (halves[lane / in_half] & ~(mask << shift)) | ((value & mask) << shift);
}

/* The byte of a vector that a place of its lanes holds on a machine that keeps the high byte first. */
static __inline uint32_t
vector_turned(
	uint32_t place,
	uint32_t width)
{
	uint32_t within;

	/* A lane's bytes are turned; the lanes stay in their order. */
	within = place % width;
	return place - within + (width - 1U - within);
}

/* Reads a vector's two registers into lanes of width bytes, lane 0 first. */
static __inline void
vector_read(
	void *lanes,
	uint32_t width,
	const uint64_t *registers)
{
	unsigned char *bytes;
	uint32_t index;
	uint32_t from;
	int little;

	/* The registers are the lanes as they stand on a machine that keeps the low byte first. */
	little = raw_little_endian();
	if (little) {
		memcpy(lanes, registers, 16U);
		return;
	}

	/* Elsewhere each byte goes to its place in the machine's lanes. */
	bytes = lanes;
	for (index = 0U; index < 16U; index++) {
		from = vector_turned(index, width);
		bytes[index] = (unsigned char)(registers[from / 8U] >> (8U * (from % 8U)));
	}
}

/* Writes lanes of width bytes, lane 0 first, into a vector's two registers. */
static __inline void
vector_write(
	uint64_t *registers,
	const void *lanes,
	uint32_t width)
{
	const unsigned char *bytes;
	uint32_t index;
	uint32_t to;
	int little;

	/* The lanes are the registers as they stand on a machine that keeps the low byte first. */
	little = raw_little_endian();
	if (little) {
		memcpy(registers, lanes, 16U);
		return;
	}

	/* Elsewhere each byte of the machine's lanes goes to its place in the registers. */
	bytes = lanes;
	registers[0] = 0U;
	registers[1] = 0U;
	for (index = 0U; index < 16U; index++) {
		to = vector_turned(index, width);
		registers[to / 8U] |= (uint64_t)bytes[index] << (8U * (to % 8U));
	}
}

/* The 16 numbers of a shuffle, four to a word, the low byte first. */
static __inline void
vector_selectors(
	uint8_t *selectors,
	const uint32_t *words)
{
	uint32_t index;
	int little;

	/* The words are the bytes as they stand on a machine that keeps the low byte first. */
	little = raw_little_endian();
	if (little) {
		memcpy(selectors, words, 16U);
		return;
	}

	/* Elsewhere each number is taken out of its word. */
	for (index = 0U; index < 16U; index++)
		selectors[index] = (uint8_t)(words[index / 4U] >> (8U * (index % 4U)));
}
