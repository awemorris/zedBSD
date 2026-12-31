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
 */

#include "vm/raw-vector.h"
#include "vm/raw.h"
#include "vm/raw-bytes.h"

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
		default:
			/* Succeeded: the instruction at pc is no vector instruction. */
			return pc;
		}

		/* One instruction was asked for, and it is done. */
		if (one != 0)
			return pc;
	}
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
