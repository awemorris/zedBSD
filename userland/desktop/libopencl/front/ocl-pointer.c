/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * 64-bit integer emulation, pointer access chains and raw global memory
 * load/store lowering for the OpenCL SPIR-V frontend.
 *
 * Every 64-bit integer or device pointer is represented as a pair of 32-bit
 * scalar IR values (lo, hi).  On 32-bit targets the high address word of each
 * raw global memory access is emitted as a zero ICONST.
 */

#define OCL_FRONT_INTERNAL

#include "ocl-front.h"

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

/* Bit masks and shift counts used in 64-bit scalar emulation. */
#define PTR_MASK_LOW16		0xFFFFU
#define PTR_MASK_SHIFT32	31U
#define PTR_MASK_SHIFT64	63U
#define PTR_HALF_BITS		16U
#define PTR_WORD_BITS		32U
#define PTR_SIGN_SHIFT		31U

/* Forward declarations of internal pointer helpers. */
static int power_of_two_shift(uint32_t value, uint32_t *out_shift);
static int ptr_add_offset(struct ocl_builder *builder, uint32_t address_bits, uint32_t base_lo, uint32_t base_hi, const struct ocl_val *idx_val, uint32_t idx_width, uint32_t stride, uint32_t *out_lo, uint32_t *out_hi);
static int ptr_add_const_bytes(struct ocl_builder *builder, uint32_t address_bits, uint32_t base_lo, uint32_t base_hi, uint32_t delta, uint32_t *out_lo, uint32_t *out_hi);
static int emit_raw_load_word(struct ocl_builder *builder, uint32_t address_bits, uint32_t addr_lo, uint32_t addr_hi, int is_volatile, int predicated, uint32_t pred_ir, uint32_t *out_word);
static int emit_raw_store_word(struct ocl_builder *builder, uint32_t address_bits, uint32_t addr_lo, uint32_t addr_hi, uint32_t word_val, int predicated, uint32_t pred_ir);
static int emit_ult64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_bool);
static int emit_slt64(struct ocl_builder *builder, uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi, uint32_t *out_bool);

/*
 * Emits a 64-bit addition (a_lo, a_hi) + (b_lo, b_hi) using 32-bit IR
 * arithmetic and a SELECT-converted carry from ULT(sum_lo, a_lo).
 */
int
ocl_ptr_add64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t sum_lo;
	uint32_t carry_bool;
	uint32_t one;
	uint32_t zero;
	uint32_t carry_u32;
	uint32_t hi_ab;
	uint32_t sum_hi;
	int error;

	/* Computes the low 32-bit sum and detects unsigned carry-out. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, a_lo, b_lo, &sum_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, sum_lo, a_lo, &carry_bool);
	if (error != 0)
		return error;

	/* Converts the IR Boolean carry into integer 1 or 0 via SELECT. */
	error = ocl_emit_iconst(builder, 1U, &one);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, 0U, &zero);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, carry_bool, one, zero, &carry_u32);
	if (error != 0)
		return error;

	/* Sums the high 32-bit words together with the propagated carry. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, a_hi, b_hi, &hi_ab);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, hi_ab, carry_u32, &sum_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns both words of the 64-bit sum. */
	*out_lo = sum_lo;
	*out_hi = sum_hi;
	return 0;
}

/*
 * Emits a 64-bit subtraction (a_lo, a_hi) - (b_lo, b_hi) using 32-bit IR
 * arithmetic and a SELECT-converted borrow from ULT(a_lo, b_lo).
 */
int
ocl_ptr_sub64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t diff_lo;
	uint32_t borrow_bool;
	uint32_t one;
	uint32_t zero;
	uint32_t borrow_u32;
	uint32_t hi_ab;
	uint32_t diff_hi;
	int error;

	/* Computes the low 32-bit difference and detects unsigned borrow. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_ISUB, a_lo, b_lo, &diff_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, a_lo, b_lo, &borrow_bool);
	if (error != 0)
		return error;

	/* Converts the IR Boolean borrow into integer 1 or 0 via SELECT. */
	error = ocl_emit_iconst(builder, 1U, &one);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, 0U, &zero);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, borrow_bool, one, zero, &borrow_u32);
	if (error != 0)
		return error;

	/* Subtracts the high 32-bit words and the propagated borrow. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_ISUB, a_hi, b_hi, &hi_ab);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ISUB, hi_ab, borrow_u32, &diff_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns both words of the 64-bit difference. */
	*out_lo = diff_lo;
	*out_hi = diff_hi;
	return 0;
}

/*
 * Emits a 64-bit multiplication modulo 2^64 by splitting the low 32-bit
 * operands into 16-bit halves and adding the high cross terms.
 */
int
ocl_ptr_mul64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t mask16;
	uint32_t shift16;
	uint32_t a0;
	uint32_t a1;
	uint32_t b0;
	uint32_t b1;
	uint32_t p00;
	uint32_t p01;
	uint32_t p10;
	uint32_t p11;
	uint32_t p00_hi;
	uint32_t p01_lo;
	uint32_t p10_lo;
	uint32_t p01_hi;
	uint32_t p10_hi;
	uint32_t mid0;
	uint32_t mid;
	uint32_t mid_hi;
	uint32_t hi_lo0;
	uint32_t hi_lo1;
	uint32_t hi_lo;
	uint32_t cross1;
	uint32_t cross2;
	uint32_t res_lo;
	uint32_t hi_tmp;
	uint32_t res_hi;
	int error;

	/* Prepares the 16-bit split mask and shift amount. */
	error = ocl_emit_iconst(builder, PTR_MASK_LOW16, &mask16);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_HALF_BITS, &shift16);
	if (error != 0)
		return error;

	/* Splits a_lo and b_lo into 16-bit halves. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, a_lo, mask16, &a0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, a_lo, shift16, &a1);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, b_lo, mask16, &b0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, b_lo, shift16, &b1);
	if (error != 0)
		return error;

	/* Computes the four 16x16->32 partial products. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a0, b0, &p00);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a0, b1, &p01);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a1, b0, &p10);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a1, b1, &p11);
	if (error != 0)
		return error;

	/* Computes the middle column without 32-bit overflow to capture carries into bit 32. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, p00, shift16, &p00_hi);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, p01, mask16, &p01_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, p10, mask16, &p10_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, p00_hi, p01_lo, &mid0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, mid0, p10_lo, &mid);
	if (error != 0)
		return error;

	/* Accumulates the high 32 bits of a_lo * b_lo. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, p01, shift16, &p01_hi);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, p10, shift16, &p10_hi);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, mid, shift16, &mid_hi);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, p11, p01_hi, &hi_lo0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, hi_lo0, p10_hi, &hi_lo1);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, hi_lo1, mid_hi, &hi_lo);
	if (error != 0)
		return error;

	/* Computes the low 32-bit product and folds in the high-word cross products. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a_lo, b_lo, &res_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a_lo, b_hi, &cross1);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, a_hi, b_lo, &cross2);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, hi_lo, cross1, &hi_tmp);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, hi_tmp, cross2, &res_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns both words of the 64-bit product. */
	*out_lo = res_lo;
	*out_hi = res_hi;
	return 0;
}

/*
 * Emits a 64-bit left shift by a compile-time constant shift amount (0..63).
 *
 * Used for power-of-two pointer stride scaling without general shift overhead.
 */
int
ocl_ptr_shl64_const(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t shift,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t s_const;
	uint32_t inv_const;
	uint32_t res_lo;
	uint32_t hi_shifted;
	uint32_t carry;
	uint32_t res_hi;
	uint32_t zero;
	int error;

	/* Masks shift into 0..63 and handles the zero-shift identity. */
	shift &= PTR_MASK_SHIFT64;
	if (shift == 0U) {
		*out_lo = a_lo;
		*out_hi = a_hi;
		return 0;
	}

	/* Shifts of 32 bits or more clear the low word and shift a_lo into hi. */
	if (shift >= PTR_WORD_BITS) {
		error = ocl_emit_iconst(builder, 0U, &zero);
		if (error != 0)
			return error;

		if (shift == PTR_WORD_BITS) {
			*out_lo = zero;
			*out_hi = a_lo;
			return 0;
		}

		error = ocl_emit_iconst(builder, shift - PTR_WORD_BITS, &s_const);
		if (error != 0)
			return error;

		error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_lo, s_const, &res_hi);
		if (error != 0)
			return error;

		*out_lo = zero;
		*out_hi = res_hi;
		return 0;
	}

	/* Shifts of 1..31 bits carry the top bits of a_lo into the low bits of a_hi. */
	error = ocl_emit_iconst(builder, shift, &s_const);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_WORD_BITS - shift, &inv_const);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_lo, s_const, &res_lo);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_hi, s_const, &hi_shifted);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, a_lo, inv_const, &carry);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IOR, hi_shifted, carry, &res_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns the shifted 64-bit pair. */
	*out_lo = res_lo;
	*out_hi = res_hi;
	return 0;
}

/*
 * Emits a 64-bit left shift by a runtime shift amount (masked mod 64).
 *
 * Explicitly guards shift == 0 and shift >= 32 because IR SHL/SHR operate
 * modulo 32.
 */
int
ocl_ptr_shl64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t shift_lo,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t c63;
	uint32_t c31;
	uint32_t c32;
	uint32_t zero;
	uint32_t s;
	uint32_t s32;
	uint32_t ge32;
	uint32_t eq0;
	uint32_t inv_s;
	uint32_t lo_small;
	uint32_t hi_part;
	uint32_t carry_raw;
	uint32_t carry;
	uint32_t hi_small;
	uint32_t hi_big;
	uint32_t res_lo;
	uint32_t res_hi;
	int error;

	/* Masks the shift count to 0..63 and classifies it around 0 and 32. */
	error = ocl_emit_iconst(builder, PTR_MASK_SHIFT64, &c63);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_MASK_SHIFT32, &c31);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_WORD_BITS, &c32);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, 0U, &zero);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, shift_lo, c63, &s);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, s, c31, &s32);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_UGE, s, c32, &ge32);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, s32, zero, &eq0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ISUB, c32, s32, &inv_s);
	if (error != 0)
		return error;

	/* Computes the shift result for s < 32, clearing carry when s == 0. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_lo, s32, &lo_small);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_hi, s32, &hi_part);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, a_lo, inv_s, &carry_raw);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, eq0, zero, carry_raw, &carry);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IOR, hi_part, carry, &hi_small);
	if (error != 0)
		return error;

	/* Computes the high word for s >= 32 and selects between both regimes. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_lo, s32, &hi_big);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, ge32, zero, lo_small, &res_lo);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, ge32, hi_big, hi_small, &res_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns the left-shifted 64-bit value. */
	*out_lo = res_lo;
	*out_hi = res_hi;
	return 0;
}

/*
 * Emits a 64-bit logical or arithmetic right shift by a runtime shift amount
 * (masked mod 64).
 */
int
ocl_ptr_shr64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t shift_lo,
	int arithmetic,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	enum drv_gpu_shader_ir_op high_op;
	uint32_t c63;
	uint32_t c31;
	uint32_t c32;
	uint32_t zero;
	uint32_t s;
	uint32_t s32;
	uint32_t ge32;
	uint32_t eq0;
	uint32_t inv_s;
	uint32_t lo_part;
	uint32_t carry_raw;
	uint32_t carry;
	uint32_t lo_small;
	uint32_t hi_small;
	uint32_t lo_big;
	uint32_t hi_big;
	uint32_t res_lo;
	uint32_t res_hi;
	int error;

	/* Chooses logical or arithmetic shift for the high word. */
	high_op = DRV_GPU_IR_SHR;
	if (arithmetic != 0)
		high_op = DRV_GPU_IR_ASR;

	/* Masks the shift count to 0..63 and classifies it around 0 and 32. */
	error = ocl_emit_iconst(builder, PTR_MASK_SHIFT64, &c63);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_MASK_SHIFT32, &c31);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, PTR_WORD_BITS, &c32);
	if (error != 0)
		return error;

	error = ocl_emit_iconst(builder, 0U, &zero);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, shift_lo, c63, &s);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IAND, s, c31, &s32);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_UGE, s, c32, &ge32);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, s32, zero, &eq0);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ISUB, c32, s32, &inv_s);
	if (error != 0)
		return error;

	/* Computes the s < 32 result, clearing the high-to-low carry when s == 0. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_SHR, a_lo, s32, &lo_part);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, a_hi, inv_s, &carry_raw);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, eq0, zero, carry_raw, &carry);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IOR, lo_part, carry, &lo_small);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, high_op, a_hi, s32, &hi_small);
	if (error != 0)
		return error;

	/* Computes the s >= 32 result, filling hi with 0 or the sign bit of a_hi. */
	error = ocl_emit_binop(builder, high_op, a_hi, s32, &lo_big);
	if (error != 0)
		return error;

	if (arithmetic != 0) {
		error = ocl_emit_binop(builder, DRV_GPU_IR_ASR, a_hi, c31, &hi_big);
		if (error != 0)
			return error;
	} else {
		hi_big = zero;
	}

	/* Selects between s >= 32 and s < 32. */
	error = ocl_emit_select(builder, ge32, lo_big, lo_small, &res_lo);
	if (error != 0)
		return error;

	error = ocl_emit_select(builder, ge32, hi_big, hi_small, &res_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns the right-shifted 64-bit value. */
	*out_lo = res_lo;
	*out_hi = res_hi;
	return 0;
}

/*
 * Emits a 64-bit integer comparison producing an IR Boolean value.
 *
 * Handles all ten SPIR-V integer relational opcodes (equal, not equal,
 * signed and unsigned order comparisons).
 */
int
ocl_ptr_cmp64(
	struct ocl_builder *builder,
	uint32_t spirv_op,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_bool)
{
	uint32_t eq_lo;
	uint32_t eq_hi;
	uint32_t ne_lo;
	uint32_t ne_hi;
	uint32_t tmp;
	int error;

	/* Lowers each 64-bit relational opcode into IR comparisons and Boolean ops. */
	switch (spirv_op) {
	case OCL_OP_I_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, a_lo, b_lo, &eq_lo);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, a_hi, b_hi, &eq_hi);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_AND, eq_lo, eq_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_I_NOT_EQUAL:
		error = ocl_emit_binop(builder, DRV_GPU_IR_INE, a_lo, b_lo, &ne_lo);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_INE, a_hi, b_hi, &ne_hi);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_OR, ne_lo, ne_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_U_LESS_THAN:
		error = emit_ult64(builder, a_lo, a_hi, b_lo, b_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_U_GREATER_THAN:
		error = emit_ult64(builder, b_lo, b_hi, a_lo, a_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_U_GREATER_THAN_EQUAL:
		error = emit_ult64(builder, a_lo, a_hi, b_lo, b_hi, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_U_LESS_THAN_EQUAL:
		error = emit_ult64(builder, b_lo, b_hi, a_lo, a_hi, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_S_LESS_THAN:
		error = emit_slt64(builder, a_lo, a_hi, b_lo, b_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_S_GREATER_THAN:
		error = emit_slt64(builder, b_lo, b_hi, a_lo, a_hi, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_S_GREATER_THAN_EQUAL:
		error = emit_slt64(builder, a_lo, a_hi, b_lo, b_hi, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	case OCL_OP_S_LESS_THAN_EQUAL:
		error = emit_slt64(builder, b_lo, b_hi, a_lo, a_hi, &tmp);
		if (error != 0)
			return error;
		error = ocl_emit_uop(builder, DRV_GPU_IR_NOT, tmp, out_bool);
		if (error != 0)
			return error;
		return 0;

	default:
		return ENOTSUP;
	}
}

/*
 * Lowers OpPtrAccessChain, OpInBoundsPtrAccessChain, OpAccessChain and
 * OpInBoundsAccessChain into byte address arithmetic or built-in component
 * indexing.
 */
int
ocl_ptr_access_chain(
	struct ocl_builder *builder,
	const struct ocl_module *mod,
	const struct ocl_val *base,
	uint32_t result_type,
	const struct ocl_val *indices,
	uint32_t index_count,
	int has_element,
	struct ocl_val *out_ptr,
	uint32_t word_offset,
	struct ocl_front_diagnostic *diag)
{
	const struct ocl_type *base_type;
	const struct ocl_type *cur_type;
	const struct ocl_type *idx_type;
	uint32_t cur_type_id;
	uint32_t addr_lo;
	uint32_t addr_hi;
	uint32_t stride;
	uint32_t idx;
	uint32_t start_idx;
	int error;

	/* Clears the output pointer descriptor before filling it. */
	kern_memset(out_ptr, 0, sizeof(*out_ptr));

	/* Handles constant component selection into an Input built-in variable. */
	if (base->is_builtin_ptr != 0U) {
		if (has_element != 0 || index_count != 1U || base->builtin_comp >= 0) {
			ocl_diag_set(diag, OCL_OP_ACCESS_CHAIN, word_offset, "unsupported built-in access chain");
			return ENOTSUP;
		}
		if (indices[0].is_const_u32 == 0U || indices[0].const_u32 >= OCL_SPV_MAX_VECTOR) {
			ocl_diag_set(diag, OCL_OP_ACCESS_CHAIN, word_offset, "dynamic index into built-in is not supported");
			return ENOTSUP;
		}
		out_ptr->valid = 1U;
		out_ptr->type_id = result_type;
		out_ptr->count = 1U;
		out_ptr->is_builtin_ptr = 1U;
		out_ptr->builtin_kind = base->builtin_kind;
		out_ptr->builtin_comp = (int32_t)indices[0].const_u32;
		return 0;
	}

	/* Validates that base is a CrossWorkgroup pointer. */
	if (base->type_id == 0U || base->type_id >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "invalid base pointer type");
		return EINVAL;
	}

	base_type = &mod->types[base->type_id];
	if (base_type->kind != OCL_TYPE_POINTER || base_type->storage_class != OCL_SC_CROSS_WORKGROUP) {
		ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "unsupported pointer storage class in access chain");
		return ENOTSUP;
	}

	addr_lo = base->lo[0];
	addr_hi = base->hi[0];
	cur_type_id = base_type->elem_type;
	start_idx = 0U;

	/* Applies the Element pointer offset for OpPtrAccessChain / OpInBoundsPtrAccessChain. */
	if (has_element != 0) {
		if (index_count < 1U) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "missing element index in pointer access chain");
			return EINVAL;
		}

		error = ocl_module_type_bytes(mod, cur_type_id, &stride);
		if (error != 0) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "unsupported pointee type in pointer access chain");
			return error;
		}

		if (indices[0].type_id == 0U || indices[0].type_id >= mod->bound) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "invalid index type in pointer access chain");
			return EINVAL;
		}

		idx_type = &mod->types[indices[0].type_id];
		if (idx_type->kind != OCL_TYPE_INT) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "pointer access chain index must be integer");
			return EINVAL;
		}

		error = ptr_add_offset(builder,
				       mod->address_bits,
				       addr_lo,
				       addr_hi,
				       &indices[0],
				       idx_type->width,
				       stride,
				       &addr_lo,
				       &addr_hi);
		if (error != 0)
			return error;
		start_idx = 1U;
	}

	/* Applies any subsequent indices stepping into a vector pointee. */
	for (idx = start_idx; idx < index_count; idx++) {
		cur_type = &mod->types[cur_type_id];
		if (cur_type->kind != OCL_TYPE_VECTOR) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "unsupported composite step in pointer access chain");
			return ENOTSUP;
		}

		cur_type_id = cur_type->elem_type;
		error = ocl_module_type_bytes(mod, cur_type_id, &stride);
		if (error != 0) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "unsupported element type in pointer access chain");
			return error;
		}

		if (indices[idx].type_id == 0U || indices[idx].type_id >= mod->bound) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "invalid composite index type");
			return EINVAL;
		}

		idx_type = &mod->types[indices[idx].type_id];
		if (idx_type->kind != OCL_TYPE_INT) {
			ocl_diag_set(diag, OCL_OP_PTR_ACCESS_CHAIN, word_offset, "composite index must be integer");
			return EINVAL;
		}

		error = ptr_add_offset(builder,
				       mod->address_bits,
				       addr_lo,
				       addr_hi,
				       &indices[idx],
				       idx_type->width,
				       stride,
				       &addr_lo,
				       &addr_hi);
		if (error != 0)
			return error;
	}

	/* Publishes the computed CrossWorkgroup pointer value. */
	out_ptr->valid = 1U;
	out_ptr->type_id = result_type;
	out_ptr->count = 1U;
	out_ptr->lo[0] = addr_lo;
	out_ptr->hi[0] = addr_hi;
	out_ptr->is_volatile = base->is_volatile;

	/* Succeeded: pointer access chain lowered. */
	return 0;
}

/*
 * Lowers a CrossWorkgroup OpLoad into one or more 4-byte DRV_GPU_IR_LOAD_RAW
 * instructions.
 *
 * Emits two consecutive 4-byte loads per 64-bit component and loops over
 * vector components when loading a vector type.
 */
int
ocl_ptr_load_global(
	struct ocl_builder *builder,
	const struct ocl_module *mod,
	const struct ocl_val *ptr,
	uint32_t result_type,
	int is_volatile,
	int predicated,
	uint32_t pred_ir,
	struct ocl_val *out_val,
	uint32_t word_offset,
	struct ocl_front_diagnostic *diag)
{
	enum ocl_type_kind elem_kind;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	uint32_t elem_bytes;
	uint32_t byte_off;
	uint32_t addr_lo;
	uint32_t addr_hi;
	uint32_t hi_lo;
	uint32_t hi_hi;
	int volatile_load;
	int error;

	/* Clears the output value descriptor. */
	kern_memset(out_val, 0, sizeof(*out_val));

	/* Inspects the loaded value's element width and component count. */
	error = ocl_module_type_elem_info(mod, result_type, &elem_kind, &width, &count);
	if (error != 0 || elem_kind == OCL_TYPE_BOOL) {
		ocl_diag_set(diag, OCL_OP_LOAD, word_offset, "unsupported type in global load");
		return ENOTSUP;
	}

	if (width != 32U && width != 64U) {
		ocl_diag_set(diag, OCL_OP_LOAD, word_offset, "unsupported load width");
		return ENOTSUP;
	}

	/* Propagates volatility from either the pointer decoration or MemoryAccess. */
	volatile_load = 0;
	if (is_volatile != 0 || ptr->is_volatile != 0U)
		volatile_load = 1;

	/* Loads each component (one 32-bit word or two consecutive 32-bit words). */
	elem_bytes = width / 8U;
	for (comp = 0U; comp < count; comp++) {
		byte_off = comp * elem_bytes;
		error = ptr_add_const_bytes(builder,
					    mod->address_bits,
					    ptr->lo[0],
					    ptr->hi[0],
					    byte_off,
					    &addr_lo,
					    &addr_hi);
		if (error != 0)
			return error;

		error = emit_raw_load_word(builder,
					   mod->address_bits,
					   addr_lo,
					   addr_hi,
					   volatile_load,
					   predicated,
					   pred_ir,
					   &out_val->lo[comp]);
		if (error != 0)
			return error;

		if (width == 64U) {
			error = ptr_add_const_bytes(builder,
						    mod->address_bits,
						    addr_lo,
						    addr_hi,
						    4U,
						    &hi_lo,
						    &hi_hi);
			if (error != 0)
				return error;

			error = emit_raw_load_word(builder,
						   mod->address_bits,
						   hi_lo,
						   hi_hi,
						   volatile_load,
						   predicated,
						   pred_ir,
						   &out_val->hi[comp]);
			if (error != 0)
				return error;
		}
	}

	/* Publishes the loaded value descriptor. */
	out_val->valid = 1U;
	out_val->type_id = result_type;
	out_val->count = count;

	/* Succeeded: global memory load lowered. */
	return 0;
}

/*
 * Lowers a CrossWorkgroup OpStore into one or more 4-byte DRV_GPU_IR_STORE_RAW
 * instructions.
 */
int
ocl_ptr_store_global(
	struct ocl_builder *builder,
	const struct ocl_module *mod,
	const struct ocl_val *ptr,
	const struct ocl_val *val,
	int predicated,
	uint32_t pred_ir,
	uint32_t word_offset,
	struct ocl_front_diagnostic *diag)
{
	enum ocl_type_kind elem_kind;
	uint32_t width;
	uint32_t count;
	uint32_t comp;
	uint32_t elem_bytes;
	uint32_t byte_off;
	uint32_t addr_lo;
	uint32_t addr_hi;
	uint32_t hi_lo;
	uint32_t hi_hi;
	int error;

	/* Inspects the stored value's element width and component count. */
	error = ocl_module_type_elem_info(mod, val->type_id, &elem_kind, &width, &count);
	if (error != 0 || elem_kind == OCL_TYPE_BOOL) {
		ocl_diag_set(diag, OCL_OP_STORE, word_offset, "unsupported type in global store");
		return ENOTSUP;
	}

	if (width != 32U && width != 64U) {
		ocl_diag_set(diag, OCL_OP_STORE, word_offset, "unsupported store width");
		return ENOTSUP;
	}

	/* Stores each component (one 32-bit word or two consecutive 32-bit words). */
	elem_bytes = width / 8U;
	for (comp = 0U; comp < count; comp++) {
		byte_off = comp * elem_bytes;
		error = ptr_add_const_bytes(builder,
					    mod->address_bits,
					    ptr->lo[0],
					    ptr->hi[0],
					    byte_off,
					    &addr_lo,
					    &addr_hi);
		if (error != 0)
			return error;

		error = emit_raw_store_word(builder,
					    mod->address_bits,
					    addr_lo,
					    addr_hi,
					    val->lo[comp],
					    predicated,
					    pred_ir);
		if (error != 0)
			return error;

		if (width == 64U) {
			error = ptr_add_const_bytes(builder,
						    mod->address_bits,
						    addr_lo,
						    addr_hi,
						    4U,
						    &hi_lo,
						    &hi_hi);
			if (error != 0)
				return error;

			error = emit_raw_store_word(builder,
						    mod->address_bits,
						    hi_lo,
						    hi_hi,
						    val->hi[comp],
						    predicated,
						    pred_ir);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: global memory store lowered. */
	return 0;
}

/* Reports whether value is a nonzero power of two and computes its bit shift. */
static int
power_of_two_shift(
	uint32_t value,
	uint32_t *out_shift)
{
	uint32_t shift;

	/* Zero and non-powers of two cannot be represented as a single shift. */
	if (value == 0U || (value & (value - 1U)) != 0U)
		return 0;

	/* Counts trailing zero bits. */
	shift = 0U;
	while ((value >> shift) > 1U)
		shift++;

	/* Succeeded: value equals 1 << shift. */
	*out_shift = shift;
	return 1;
}

/* Adds a scaled integer index (idx_val * stride) to a 32-bit or 64-bit address. */
static int
ptr_add_offset(
	struct ocl_builder *builder,
	uint32_t address_bits,
	uint32_t base_lo,
	uint32_t base_hi,
	const struct ocl_val *idx_val,
	uint32_t idx_width,
	uint32_t stride,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t idx_lo;
	uint32_t idx_hi;
	uint32_t shift;
	uint32_t c_shift;
	uint32_t c_stride;
	uint32_t c_zero;
	uint32_t off_lo;
	uint32_t off_hi;
	int is_pow2;
	int error;

	/* Handles 32-bit physical addresses directly in 32-bit arithmetic. */
	if (address_bits == 32U) {
		idx_lo = idx_val->lo[0];
		is_pow2 = power_of_two_shift(stride, &shift);
		if (is_pow2 != 0 && shift == 0U) {
			off_lo = idx_lo;
		} else if (is_pow2 != 0) {
			error = ocl_emit_iconst(builder, shift, &c_shift);
			if (error != 0)
				return error;
			error = ocl_emit_binop(builder, DRV_GPU_IR_SHL, idx_lo, c_shift, &off_lo);
			if (error != 0)
				return error;
		} else {
			error = ocl_emit_iconst(builder, stride, &c_stride);
			if (error != 0)
				return error;
			error = ocl_emit_binop(builder, DRV_GPU_IR_IMUL, idx_lo, c_stride, &off_lo);
			if (error != 0)
				return error;
		}

		error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, base_lo, off_lo, out_lo);
		if (error != 0)
			return error;
		*out_hi = base_hi;
		return 0;
	}

	/* Sign-extends a 32-bit index to 64 bits per SPIR-V OpPtrAccessChain semantics. */
	idx_lo = idx_val->lo[0];
	if (idx_width == 64U) {
		idx_hi = idx_val->hi[0];
	} else {
		error = ocl_emit_iconst(builder, PTR_SIGN_SHIFT, &c_shift);
		if (error != 0)
			return error;
		error = ocl_emit_binop(builder, DRV_GPU_IR_ASR, idx_lo, c_shift, &idx_hi);
		if (error != 0)
			return error;
	}

	/* Scales the 64-bit index by stride via constant shift or 64-bit multiply. */
	is_pow2 = power_of_two_shift(stride, &shift);
	if (is_pow2 != 0) {
		error = ocl_ptr_shl64_const(builder, idx_lo, idx_hi, shift, &off_lo, &off_hi);
		if (error != 0)
			return error;
	} else {
		error = ocl_emit_iconst(builder, stride, &c_stride);
		if (error != 0)
			return error;
		error = ocl_emit_iconst(builder, 0U, &c_zero);
		if (error != 0)
			return error;
		error = ocl_ptr_mul64(builder, idx_lo, idx_hi, c_stride, c_zero, &off_lo, &off_hi);
		if (error != 0)
			return error;
	}

	/* Adds the byte offset onto the 64-bit base pointer. */
	error = ocl_ptr_add64(builder, base_lo, base_hi, off_lo, off_hi, out_lo, out_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns the offset 64-bit pointer. */
	return 0;
}

/* Adds a small unsigned byte constant to a 32-bit or 64-bit address. */
static int
ptr_add_const_bytes(
	struct ocl_builder *builder,
	uint32_t address_bits,
	uint32_t base_lo,
	uint32_t base_hi,
	uint32_t delta,
	uint32_t *out_lo,
	uint32_t *out_hi)
{
	uint32_t c_delta;
	uint32_t c_zero;
	int error;

	/* Leaves the address unchanged when delta is zero. */
	if (delta == 0U) {
		*out_lo = base_lo;
		*out_hi = base_hi;
		return 0;
	}

	/* Materializes the byte delta and performs 32-bit or 64-bit addition. */
	error = ocl_emit_iconst(builder, delta, &c_delta);
	if (error != 0)
		return error;

	if (address_bits == 32U) {
		error = ocl_emit_binop(builder, DRV_GPU_IR_IADD, base_lo, c_delta, out_lo);
		if (error != 0)
			return error;
		*out_hi = base_hi;
		return 0;
	}

	error = ocl_emit_iconst(builder, 0U, &c_zero);
	if (error != 0)
		return error;

	error = ocl_ptr_add64(builder, base_lo, base_hi, c_delta, c_zero, out_lo, out_hi);
	if (error != 0)
		return error;

	/* Succeeded: returns the adjusted address. */
	return 0;
}

/* Emits one 4-byte DRV_GPU_IR_LOAD_RAW instruction in global space. */
static int
emit_raw_load_word(
	struct ocl_builder *builder,
	uint32_t address_bits,
	uint32_t addr_lo,
	uint32_t addr_hi,
	int is_volatile,
	int predicated,
	uint32_t pred_ir,
	uint32_t *out_word)
{
	uint32_t src[5];
	uint32_t high_word;
	uint32_t immediate;
	uint32_t component;
	uint32_t src_count;
	int error;

	/* Emits a fresh zero ICONST high word on 32-bit address targets. */
	if (address_bits == 32U) {
		error = ocl_emit_iconst(builder, 0U, &high_word);
		if (error != 0)
			return error;
	} else {
		high_word = addr_hi;
	}

	/* Builds the operand list and volatile/predicated flags for LOAD_RAW. */
	immediate = 4U;
	if (is_volatile != 0)
		immediate |= DRV_GPU_IR_RAW_VOLATILE;

	src[0] = addr_lo;
	src[1] = high_word;
	component = 0U;
	src_count = 2U;
	if (predicated != 0) {
		component = 1U;
		src[2] = pred_ir;
		src_count = 3U;
	}

	/* Emits the global 4-byte raw load instruction. */
	error = ocl_emit_inst(builder,
			      DRV_GPU_IR_LOAD_RAW,
			      immediate,
			      DRV_GPU_IR_SPACE_GLOBAL,
			      component,
			      0U,
			      src,
			      src_count,
			      1,
			      out_word);
	if (error != 0)
		return error;

	/* Succeeded: emitted LOAD_RAW. */
	return 0;
}

/* Emits one 4-byte DRV_GPU_IR_STORE_RAW instruction in global space. */
static int
emit_raw_store_word(
	struct ocl_builder *builder,
	uint32_t address_bits,
	uint32_t addr_lo,
	uint32_t addr_hi,
	uint32_t word_val,
	int predicated,
	uint32_t pred_ir)
{
	uint32_t src[5];
	uint32_t high_word;
	uint32_t component;
	uint32_t src_count;
	int error;

	/* Emits a fresh zero ICONST high word on 32-bit address targets. */
	if (address_bits == 32U) {
		error = ocl_emit_iconst(builder, 0U, &high_word);
		if (error != 0)
			return error;
	} else {
		high_word = addr_hi;
	}

	/* Builds the operand list and predicate flag for STORE_RAW. */
	src[0] = addr_lo;
	src[1] = high_word;
	src[2] = word_val;
	component = 0U;
	src_count = 3U;
	if (predicated != 0) {
		component = 1U;
		src[3] = pred_ir;
		src_count = 4U;
	}

	/* Emits the global 4-byte raw store instruction. */
	error = ocl_emit_inst(builder,
			      DRV_GPU_IR_STORE_RAW,
			      4U,
			      DRV_GPU_IR_SPACE_GLOBAL,
			      component,
			      0U,
			      src,
			      src_count,
			      0,
			      NULL);
	if (error != 0)
		return error;

	/* Succeeded: emitted STORE_RAW. */
	return 0;
}

/* Emits unsigned 64-bit less-than: (a_hi <u b_hi) || (a_hi == b_hi && a_lo <u b_lo). */
static int
emit_ult64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_bool)
{
	uint32_t hi_lt;
	uint32_t hi_eq;
	uint32_t lo_lt;
	uint32_t tie_lt;
	int error;

	/* Compares high words first, breaking ties with an unsigned low-word test. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, a_hi, b_hi, &hi_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, a_hi, b_hi, &hi_eq);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, a_lo, b_lo, &lo_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_AND, hi_eq, lo_lt, &tie_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_OR, hi_lt, tie_lt, out_bool);
	if (error != 0)
		return error;

	/* Succeeded: emitted unsigned 64-bit less-than. */
	return 0;
}

/* Emits signed 64-bit less-than: (a_hi <s b_hi) || (a_hi == b_hi && a_lo <u b_lo). */
static int
emit_slt64(
	struct ocl_builder *builder,
	uint32_t a_lo,
	uint32_t a_hi,
	uint32_t b_lo,
	uint32_t b_hi,
	uint32_t *out_bool)
{
	uint32_t hi_lt;
	uint32_t hi_eq;
	uint32_t lo_lt;
	uint32_t tie_lt;
	int error;

	/* Compares high words signed, breaking ties with an unsigned low-word test. */
	error = ocl_emit_binop(builder, DRV_GPU_IR_ILT, a_hi, b_hi, &hi_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_IEQ, a_hi, b_hi, &hi_eq);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_ULT, a_lo, b_lo, &lo_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_AND, hi_eq, lo_lt, &tie_lt);
	if (error != 0)
		return error;

	error = ocl_emit_binop(builder, DRV_GPU_IR_OR, hi_lt, tie_lt, out_bool);
	if (error != 0)
		return error;

	/* Succeeded: emitted signed 64-bit less-than. */
	return 0;
}
