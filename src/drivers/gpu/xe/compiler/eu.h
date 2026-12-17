/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * EU instruction encoder of the xe backend: turns one instruction into its
 * 128-bit word, for one of two instruction set targets.
 *
 * A target (struct xe_eu_target) is the instruction set of a family of
 * graphics versions: Xe2 (Lunar Lake) and Gen12.5 (Meteor Lake and Arrow
 * Lake).  Both run a kernel on as many channels as one general register
 * holds 32-bit values: sixteen channels (SIMD16) of a 64-byte register on
 * Xe2, eight (SIMD8) of a 32-byte register on Gen12.5.  So on either target
 * an ordinary operand is one whole register, and the register counts of
 * every message are the same.
 *
 * The values (opcodes, field positions, scoreboard annotations) are in
 * compiler/eu-encoding.h; instruction selection is the code generator's
 * job.  Only the compiler and its host tests use this header.
 */

#ifndef DRIVERS_GPU_XE_COMPILER_EU_H
#define DRIVERS_GPU_XE_COMPILER_EU_H

#include <stddef.h>
#include <stdint.h>

/* The field layout of one graphics version's instructions (compiler/eu.c). */
struct xe_eu_format;

/*
 * The instruction set target of one family of graphics versions: what the
 * code generator and the encoder need to know about it beyond the field
 * layout.
 *
 * One constant instance exists per target (xe_eu_target_xe2,
 * xe_eu_target_gen125), defined in compiler/eu.c and never changed; a
 * compile names one, and every buffer and binary of that compile keeps a
 * pointer to it.  The compiler picks the instance from the graphics version
 * of the device's description (drv_xe_shader_target() in
 * compiler/compiler.h); the code generator and the encoder then read these
 * fields and never compare graphics version numbers.
 *
 *  - name: the target's name for logs and tests ("Xe2", "Gen12.5").
 *  - grf_bytes: the bytes of one general register: 64 (Xe2), 32 (Gen12.5).
 *  - simd: the channels of one thread, which is also the number of 32-bit
 *    values one general register holds: 16 (Xe2), 8 (Gen12.5).
 *  - grf_count: the general registers of a thread: 128 on both.
 *  - sbid_count: the software scoreboard tokens an out-of-order instruction
 *    may name, 0 to sbid_count - 1: 16 on both (Xe2's annotation has room
 *    for 32, but only graphics 30 and later have them).
 *  - send_regdist_with_token: nonzero when a SEND may carry an in-order
 *    register distance on every pipe together with the token it sets (Xe2);
 *    zero when it may not, and the wait goes on a sync.nop before the SEND
 *    (Gen12.5, whose SEND has no inferred pipe to wait on).
 *  - math_out_of_order: nonzero when a MATH instruction runs out of order,
 *    as a SEND does: it names a token, a later reader of its destination
 *    syncs on the token, and it does not count among the in-order
 *    instructions a register distance counts back over (Gen12.5); zero when
 *    MATH is in order, on a pipe of its own (Xe2).
 *  - urb_through_lsc: nonzero when the URB is written and read through LSC
 *    messages (Xe2); zero when through the URB shared function's own SIMD8
 *    messages (Gen12.5).
 *  - slm_fence_after_allwr: nonzero when a fence of shared local memory
 *    must have a sync.allwr right before it (Gen12.5: Wa_14014063774
 *    applies to every Meteor Lake and Arrow Lake product); zero on Xe2.
 *  - lsc_cache_shift, lsc_cache_max: where the cache control sits in an
 *    LSC message descriptor and its largest value: bits 19:16 (shift 16,
 *    0xf) on Xe2, bits 19:17 (shift 17, 0x7) on Gen12.5.
 *  - lsc_load_uncached, lsc_store_uncached, lsc_store_l3_writeback: the
 *    cache control codes of a load that caches at neither level, of a store
 *    that caches at neither level, and of a store that writes back to L3
 *    only (L1UC_L3UC, L1UC_L3UC, L1UC_L3WB); 0 is the surface's own setting
 *    on both targets.
 *  - sampler_level_layer_packed: nonzero when a cube array's sample_l and
 *    sample_b (and their _c forms) take the level of detail or the bias and
 *    the array layer in one parameter (Xe2); zero when the layer follows the
 *    coordinate, last (Gen12.5).
 *  - format: the field layout the encoder writes (opaque outside
 *    compiler/eu.c); NULL while the target's layout is not there, and a
 *    buffer prepared for such a target refuses every instruction.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (grf_size, the 12.5 and 20 families), src/intel/compiler/brw_eu.h
 * (lsc_msg_desc: the cache control's bits by version),
 * brw_eu_defines.h (enum lsc_cache_load, enum lsc_cache_store, enum
 * xe2_lsc_cache_load, enum xe2_lsc_cache_store), brw_lower_scoreboard.cpp
 * (the tokens allocated, num_sbids; inferred_sync_pipe and
 * baked_ordered_dependency_mode: a SEND's register distance before version
 * 20; ordered_unit), brw_ir_fs.h (is_unordered: MATH before version 20),
 * brw_fs_nir.cpp (Wa_14014063774), intel_nir_lower_texture.c
 * (pack_lod_and_array_index), brw_nir.c (combined_lod_and_array_index),
 * brw_lower_logical_sends.cpp (the Bspec 64985 layout of sample_b), and the
 * build's generated src/intel/dev/intel_wa.c (the products Wa_14014063774
 * applies to).
 */
struct xe_eu_target {
	const char *name;
	uint32_t grf_bytes;
	uint32_t simd;
	uint32_t grf_count;
	uint32_t sbid_count;
	uint32_t send_regdist_with_token;
	uint32_t math_out_of_order;
	uint32_t urb_through_lsc;
	uint32_t slm_fence_after_allwr;
	uint32_t lsc_cache_shift;
	uint32_t lsc_cache_max;
	uint32_t lsc_load_uncached;
	uint32_t lsc_store_uncached;
	uint32_t lsc_store_l3_writeback;
	uint32_t sampler_level_layer_packed;
	const struct xe_eu_format *format;
};

/* The Xe2 target (Lunar Lake: graphics 20.04). */
extern const struct xe_eu_target xe_eu_target_xe2;

/* The Gen12.5 target (Meteor Lake and Arrow Lake: graphics 12.70, 12.71 and 12.74). */
extern const struct xe_eu_target xe_eu_target_gen125;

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

	/* The target the words are encoded for, named when the buffer is prepared and kept for its life. */
	const struct xe_eu_target *target;

	/* The layout the words are encoded in: the target's, kept for the buffer's life. */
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
 * A flag subregister: sixteen channel bits a comparison writes and a
 * predicate reads, one per channel of the dispatch from bit 0 (the low
 * eight on Gen12.5).
 */
enum xe_eu_flag {
	XE_EU_FLAG_F0_0 = 0,
	XE_EU_FLAG_F0_1,
	XE_EU_FLAG_F1_0,
	XE_EU_FLAG_F1_1,
	XE_EU_FLAG_COUNT
};

/*
 * Prepares an empty instruction buffer that encodes for `target`.
 *
 * Input: `buffer` not NULL, its contents ignored; `target` is one of
 * xe_eu_target_xe2 and xe_eu_target_gen125, not NULL.
 *
 * Output: the buffer is empty, has no storage and no error, counts no
 * in-order instruction, and names `target` and its layout.  When the
 * target has no layout (`format` NULL) the buffer starts with its error
 * set, so every emitter leaves it empty and the caller sees the failure.
 *
 * Preconditions: none; a buffer that held storage is released with
 * drv_xe_eu_free() first, or its storage leaks.
 *
 * Errors: none returned; see the output for a target without a layout.
 */
void drv_xe_eu_init(struct xe_eu_buf *buffer, const struct xe_eu_target *target);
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
