/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Xe2 EU instruction encoder: turns one instruction into its 128-bit word.
 *
 * The values (opcodes, field positions, scoreboard annotations) are in
 * compiler/eu-encoding.h; instruction selection is the code generator's
 * job.  A kernel runs sixteen channels (SIMD16): one 64-byte general
 * register holds a 32-bit value of every channel, so an ordinary operand
 * is one whole register.  Only the compiler and its host tests use this
 * header.
 */

#ifndef DRIVERS_GPU_XE_COMPILER_EU_H
#define DRIVERS_GPU_XE_COMPILER_EU_H

#include <stddef.h>
#include <stdint.h>

/* The field layout of one graphics version's instructions (compiler/eu.c). */
struct xe_eu_format;

/*
 * A growable buffer of encoded EU instructions.
 *
 * The code generator owns one for the length of one compile.  Once `error`
 * is set, every further emitter leaves the buffer as it is, so a failure
 * anywhere in a sequence is seen once at the end.
 */
struct xe_eu_buf {
	uint32_t *words;
	size_t count;
	size_t capacity;
	int error;

	/* In-order instructions so far: what the scoreboard's register distance counts back over. */
	unsigned in_order;

	/* The layout the words are encoded in, chosen when the buffer is prepared and kept for its life. */
	const struct xe_eu_format *format;
};

/*
 * One instruction operand: register file, number, subregister (a byte
 * offset), type and region, or an immediate.
 *
 * Operands are values; the helpers below build them and the emitters encode
 * them.
 */
struct xe_eu_reg {
	uint32_t file;
	uint32_t nr;
	uint32_t subnr;
	uint32_t type;
	uint32_t vstride;
	uint32_t width;
	uint32_t hstride;
	uint32_t immediate;

	/* Source modifier: the operand is read as -value. */
	uint32_t negate;

	/* Source modifier: the operand is read as |value| (before any negation). */
	uint32_t absolute;
};

/*
 * One message to the load/store cache (LSC), as the code generator describes
 * it before drv_xe_eu_lsc_desc() packs its descriptor.
 *
 * The fields take the XE_EU_LSC_ values of compiler/eu-encoding.h: the
 * operation, the address type (flat, or a binding table entry) and size,
 * the size of one element in memory, how many elements each channel moves
 * (`vector`: 1, 2, 3, 4, 8, 16, 32 or 64), whether the message is a
 * transposed block of one channel (loads and stores only) and Xe2's cache
 * control.  `payload` and `reply` are the address-and-data and the reply
 * lengths in registers, which depend on the dispatch's channels and are
 * the caller's to count.
 */
struct xe_eu_lsc {
	uint32_t opcode;
	uint32_t addr_type;
	uint32_t addr_size;
	uint32_t data_size;
	uint32_t vector;
	uint32_t transpose;
	uint32_t cache;
	uint32_t payload;
	uint32_t reply;
};

/*
 * The two-source arithmetic and logic operations a caller can ask for.
 *
 * ADD and MUL (of floats or of integers, as the operand types say), AND,
 * OR, XOR, SHL, SHR and ASR are encoded; SUB is refused by poisoning the
 * buffer (a subtraction is an ADD with its second source negated).  The
 * logic and shift operations take integer operands; SHR shifts zeros in,
 * ASR copies of the sign bit.
 */
enum xe_eu_alu {
	XE_EU_ADD = 0,
	XE_EU_MUL,
	XE_EU_SUB,
	XE_EU_AND,
	XE_EU_OR,
	XE_EU_SHL,
	XE_EU_SHR,
	XE_EU_XOR,
	XE_EU_ASR,
	XE_EU_ALU_COUNT
};

/*
 * The math functions a caller can ask for.
 *
 * Each maps to one hardware math selector.  The float functions read one
 * float source; the integer division's quotient and remainder read two
 * integer sources, signed or unsigned as their type says, without source
 * modifiers.
 */
enum xe_eu_math {
	XE_EU_MATH_INV = 0,
	XE_EU_MATH_RSQ,
	XE_EU_MATH_SQRT,
	XE_EU_MATH_SIN,
	XE_EU_MATH_COS,
	XE_EU_MATH_LOG,
	XE_EU_MATH_EXP,
	XE_EU_MATH_INT_QUOTIENT,
	XE_EU_MATH_INT_REMAINDER,
	XE_EU_MATH_COUNT
};

/*
 * The one-source operations other than a move.
 *
 * NOT takes an integer operand; RNDD (round down), RNDZ (round toward
 * zero), RNDE (round to the nearest, ties to even) and FRC (fraction)
 * take a float.
 */
enum xe_eu_unary {
	XE_EU_NOT = 0,
	XE_EU_RNDD,
	XE_EU_FRC,
	XE_EU_RNDZ,
	XE_EU_RNDE,
	XE_EU_UNARY_COUNT
};

/*
 * A conditional modifier: what a comparison tests, or which source a
 * selection keeps.
 *
 * With floats every test but NE is false when either source is NaN; NE is
 * true then.
 */
enum xe_eu_cond {
	XE_EU_COND_EQ = 0,
	XE_EU_COND_NE,
	XE_EU_COND_GT,
	XE_EU_COND_GE,
	XE_EU_COND_LT,
	XE_EU_COND_LE,
	XE_EU_COND_COUNT
};

/*
 * A flag subregister: sixteen channel bits -- one per channel of the
 * dispatch -- a comparison writes and a predicate reads.
 */
enum xe_eu_flag {
	XE_EU_FLAG_F0_0 = 0,
	XE_EU_FLAG_F0_1,
	XE_EU_FLAG_F1_0,
	XE_EU_FLAG_F1_1,
	XE_EU_FLAG_COUNT
};

void drv_xe_eu_init(struct xe_eu_buf *buffer);
void drv_xe_eu_free(struct xe_eu_buf *buffer);
const uint32_t *drv_xe_eu_data(const struct xe_eu_buf *buffer, size_t *bytes);

struct xe_eu_reg drv_xe_eu_grf(uint32_t nr);
struct xe_eu_reg drv_xe_eu_grf_ud(uint32_t nr);
struct xe_eu_reg drv_xe_eu_grf_d(uint32_t nr);
struct xe_eu_reg drv_xe_eu_grf_scalar(uint32_t nr, uint32_t subnr);
struct xe_eu_reg drv_xe_eu_grf_uw_half(uint32_t nr, int high);
struct xe_eu_reg drv_xe_eu_grf_region(uint32_t nr, uint32_t subnr, uint32_t type, uint32_t vstride, uint32_t width, uint32_t hstride);
struct xe_eu_reg drv_xe_eu_negate(struct xe_eu_reg reg);
struct xe_eu_reg drv_xe_eu_abs(struct xe_eu_reg reg);
struct xe_eu_reg drv_xe_eu_imm_f(uint32_t bits);
struct xe_eu_reg drv_xe_eu_imm_d(uint32_t value);
struct xe_eu_reg drv_xe_eu_imm_ud(uint32_t value);
struct xe_eu_reg drv_xe_eu_imm_v(uint32_t value);
struct xe_eu_reg drv_xe_eu_null(void);

void drv_xe_eu_mov(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src);
void drv_xe_eu_mov_all(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src);
void drv_xe_eu_mov_scalar(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src);
void drv_xe_eu_mov_four(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src);
void drv_xe_eu_alu1(struct xe_eu_buf *buffer, enum xe_eu_unary op, struct xe_eu_reg dst, struct xe_eu_reg src);
void drv_xe_eu_alu2(struct xe_eu_buf *buffer, enum xe_eu_alu op, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_alu2_masked(struct xe_eu_buf *buffer, enum xe_eu_flag flag, enum xe_eu_alu op, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_alu2_scalar(struct xe_eu_buf *buffer, enum xe_eu_alu op, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_alu2_four(struct xe_eu_buf *buffer, enum xe_eu_alu op, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_cmp(struct xe_eu_buf *buffer, enum xe_eu_cond cond, enum xe_eu_flag flag, int predicated, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_minmax(struct xe_eu_buf *buffer, enum xe_eu_cond cond, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_select(struct xe_eu_buf *buffer, enum xe_eu_flag flag, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_flag_load(struct xe_eu_buf *buffer, enum xe_eu_flag flag, uint32_t nr, uint32_t subnr);
void drv_xe_eu_flag_clear(struct xe_eu_buf *buffer, enum xe_eu_flag flag);
void drv_xe_eu_flag_store(struct xe_eu_buf *buffer, enum xe_eu_flag flag, uint32_t nr, uint32_t subnr);
void drv_xe_eu_mad(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, struct xe_eu_reg src2);
void drv_xe_eu_math(struct xe_eu_buf *buffer, enum xe_eu_math func, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
void drv_xe_eu_send(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, uint32_t sfid, uint32_t descriptor, uint32_t ex_descriptor, int conditional, int end_of_thread);
void drv_xe_eu_send_masked(struct xe_eu_buf *buffer, enum xe_eu_flag flag, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, uint32_t sfid, uint32_t descriptor, uint32_t ex_descriptor, int conditional, int end_of_thread);
void drv_xe_eu_send_all(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, uint32_t sfid, uint32_t descriptor, uint32_t ex_descriptor);
void drv_xe_eu_send_all_end(struct xe_eu_buf *buffer, struct xe_eu_reg src0, uint32_t sfid, uint32_t descriptor);
void drv_xe_eu_send_scalar(struct xe_eu_buf *buffer, struct xe_eu_reg dst, struct xe_eu_reg src0, uint32_t sfid, uint32_t descriptor);
uint32_t drv_xe_eu_lsc_desc(struct xe_eu_buf *buffer, const struct xe_eu_lsc *message);
uint32_t drv_xe_eu_lsc_fence_desc(struct xe_eu_buf *buffer, uint32_t scope, uint32_t flush, uint32_t payload, uint32_t reply);
void drv_xe_eu_sync_function(struct xe_eu_buf *buffer, uint32_t function);
void drv_xe_eu_nop(struct xe_eu_buf *buffer);
uint32_t drv_xe_eu_position(const struct xe_eu_buf *buffer);
void drv_xe_eu_while(struct xe_eu_buf *buffer, enum xe_eu_flag flag, uint32_t target);
uint32_t drv_xe_eu_if(struct xe_eu_buf *buffer, enum xe_eu_flag flag);
uint32_t drv_xe_eu_endif(struct xe_eu_buf *buffer);
void drv_xe_eu_patch_if(struct xe_eu_buf *buffer, uint32_t if_position, uint32_t endif_position);
void drv_xe_eu_patch_endif(struct xe_eu_buf *buffer, uint32_t endif_position, uint32_t target);

#endif /* DRIVERS_GPU_XE_COMPILER_EU_H */
