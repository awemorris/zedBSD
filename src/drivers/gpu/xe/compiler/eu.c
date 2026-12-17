/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * EU instruction encoder of the xe backend (see eu.h).
 *
 * Each instruction is four little-endian 32-bit words.  Field bit positions,
 * hardware opcode values, register types and the descriptor layout of SEND
 * are in compiler/eu-encoding.h.  A buffer is encoded in one layout (struct
 * xe_eu_format), chosen when it is prepared; the emitters ask the layout
 * where each field that moves between graphics versions goes.  Two layouts
 * exist.  In Xe2 a register holds 64 bytes, so a subregister (a byte offset)
 * is written halved, with its bit 0 in a field of its own where the layout
 * has one.  In Gen12.5 a register holds 32 bytes and the subregister is the
 * byte offset itself.
 *
 * SOFTWARE SCOREBOARD.  The hardware does not track register dependencies
 * between instructions; the program says them in the SWSB annotation.  This
 * encoder says the one thing that is always true of its output: every
 * instruction depends on the one before it.
 *
 *   - an in-order instruction (every ALU instruction and the branches, and
 *     on Xe2 MATH too) waits for the previous in-order instruction on every
 *     pipe (A@1); a flag a CMP writes is read only by a later in-order
 *     instruction, so the same wait covers it.  The wait counts back over
 *     the instructions as they ran, so the first instruction of a loop,
 *     reached again from the WHILE, still waits for the one before it;
 *   - a SEND, out of order, names itself with token 0 and is followed by a
 *     sync.nop that waits until it has written its destination (or, having
 *     none, has read its sources), so nothing overlaps it and token 0 is
 *     free again.  Where the target says a SEND may carry a register
 *     distance beside its token (Xe2), the SEND itself waits for the
 *     previous in-order instruction (A@1 $0).  Where it may not (Gen12.5),
 *     a sync.nop A@1 comes first and the SEND carries the token alone
 *     ($0);
 *   - on a target whose MATH runs out of order (Gen12.5), MATH is a message
 *     in this sense: the sync.nop A@1 before it, the token on it, the
 *     sync.nop wait after it, and it does not count as an in-order
 *     instruction for the waits that follow;
 *   - the SEND that ends the thread needs nothing after it.
 *
 * XXX: this serialises the kernel.  It is correct for any program this
 * compiler emits and leaves on the table the pipelining a dataflow analysis
 * would allow.
 */

#include "eu.h"
#include <kern/kcrt.h>

#include <kern/kmem.h>

#include "eu-encoding.h"

/*
 * The one scoreboard token this encoder uses.
 *
 * Nothing else is in flight when it is set (see the scoreboard note above).
 */
#define XE_EU_TOKEN			0U

/* The scoreboard class of an instruction, as xe_eu_common() takes it. */
#define XE_EU_OUT_OF_ORDER		0
#define XE_EU_IN_ORDER			1

/* The first buffer capacity, in words; the buffer doubles from there. */
#define XE_EU_FIRST_CAPACITY		64U

/*
 * Which channels an instruction runs on, as xe_eu_scope() takes it: the
 * channels of the dispatch that the execution mask leaves enabled, all of
 * them regardless of the mask (NoMask), the first one regardless of the mask
 * (a SIMD1 NoMask instruction, which writes one element), or four regardless
 * of the mask (a SIMD4 NoMask instruction, for one quad of pixels).
 */
#define XE_EU_SCOPE_MASKED		0
#define XE_EU_SCOPE_ALL			1
#define XE_EU_SCOPE_SCALAR		2
#define XE_EU_SCOPE_FOUR		3

/* A one-bit field a layout does not have. */
#define XE_EU_NO_BIT			0xffffU

/* The largest general register number an operand field can hold. */
#define XE_EU_REG_NR_MAX		0xffU

/*
 * One multi-bit field of the 128-bit instruction: its highest and lowest
 * bit, inclusive.
 */
struct xe_eu_field {
	unsigned high;
	unsigned low;
};

/*
 * Where one operand's parts sit in a layout.
 *
 * A destination has no width, vertical stride or source modifier.  The
 * subregister field holds the byte offset shifted right by the layout's
 * subreg_shift; the bits shifted out go to subreg_low_bit, or must be zero
 * when it is XE_EU_NO_BIT.
 */
struct xe_eu_operand_layout {
	unsigned file_bit;
	struct xe_eu_field type;
	struct xe_eu_field subreg;
	unsigned subreg_low_bit;
	struct xe_eu_field reg_nr;
	struct xe_eu_field hstride;
	struct xe_eu_field width;
	struct xe_eu_field vstride;
	unsigned abs_bit;
	unsigned negate_bit;
	unsigned is_imm_bit;
};

/*
 * The instruction layout of one graphics version: the fields that move
 * between versions and the version's scoreboard annotations.
 *
 * One constant instance exists per supported version; a buffer points at
 * the one it encodes for from drv_xe_eu_init() on.  What every version from
 * Gen12.5 on keeps in place (opcodes, types, immediates, branch targets, the
 * SEND descriptors, the three-source operands but their subregisters) is
 * written from compiler/eu-encoding.h directly.
 */
struct xe_eu_format {
	unsigned graphics_ver;

	/* The execution size of the dispatch: the channels a masked instruction runs on. */
	uint32_t dispatch_exec_size;

	/* Control fields. */
	struct xe_eu_field exec_size;
	struct xe_eu_field pred_control;
	struct xe_eu_field flag_reg;
	unsigned flag_subreg_bit;

	/* The operands, and how far a subregister's byte offset is shifted to fit its field. */
	struct xe_eu_operand_layout dst;
	struct xe_eu_operand_layout src0;
	struct xe_eu_operand_layout src1;
	unsigned subreg_shift;

	/* How far a three-source operand's subregister is shifted; it has no bit 0 field. */
	unsigned three_src_subreg_shift;

	/* The scoreboard annotation's field and its forms. */
	struct xe_eu_field swsb;
	uint32_t swsb_pipe_all;
	uint32_t swsb_token_set;
	uint32_t swsb_regdist_set;
	unsigned swsb_regdist_shift;
	uint32_t swsb_sync_dst;
	uint32_t swsb_sync_src;
};

/* The hardware conditional modifier of each enum xe_eu_cond, in its order. */
static const uint32_t xe_eu_cond_bits[XE_EU_COND_COUNT] = {
	XE_EU_CMOD_Z,
	XE_EU_CMOD_NZ,
	XE_EU_CMOD_G,
	XE_EU_CMOD_GE,
	XE_EU_CMOD_L,
	XE_EU_CMOD_LE,
};

/*
 * The element counts an LSC vector size code stands for, the code being the
 * index.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_vect_size).
 */
static const uint32_t xe_eu_lsc_vectors[XE_EU_LSC_VECTOR_CODES] = {
	1U,
	2U,
	3U,
	4U,
	8U,
	16U,
	32U,
	64U,
};

/*
 * The Xe2 layout (compiler/eu-encoding.h): Lunar Lake.
 *
 * A kernel runs sixteen channels, one 64-byte register of 32-bit values.
 */
static const struct xe_eu_format xe_eu_format_xe2 = {
	20U,
	XE_EU_EXEC_SIZE_16,
	{ XE2_EU_EXEC_SIZE_HI, XE2_EU_EXEC_SIZE_LO },
	{ XE2_EU_PRED_CONTROL_HI, XE2_EU_PRED_CONTROL_LO },
	{ XE2_EU_FLAG_REG_NR_HI, XE2_EU_FLAG_REG_NR_LO },
	XE2_EU_FLAG_SUBREG_NR_BIT,
	{
		XE2_EU_DST_REG_FILE_BIT,
		{ XE2_EU_DST_REG_TYPE_HI, XE2_EU_DST_REG_TYPE_LO },
		{ XE2_EU_DST_SUBREG_HI, XE2_EU_DST_SUBREG_LO },
		XE2_EU_DST_SUBREG_LOW_BIT,
		{ XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO },
		{ XE2_EU_DST_HSTRIDE_HI, XE2_EU_DST_HSTRIDE_LO },
		{ 0U, 0U },
		{ 0U, 0U },
		XE_EU_NO_BIT,
		XE_EU_NO_BIT,
		XE_EU_NO_BIT,
	},
	{
		XE2_EU_SRC0_REG_FILE_BIT,
		{ XE2_EU_SRC0_REG_TYPE_HI, XE2_EU_SRC0_REG_TYPE_LO },
		{ XE2_EU_SRC0_SUBREG_HI, XE2_EU_SRC0_SUBREG_LO },
		XE2_EU_SRC0_SUBREG_LOW_BIT,
		{ XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO },
		{ XE2_EU_SRC0_HSTRIDE_HI, XE2_EU_SRC0_HSTRIDE_LO },
		{ XE2_EU_SRC0_WIDTH_HI, XE2_EU_SRC0_WIDTH_LO },
		{ XE2_EU_SRC0_VSTRIDE_HI, XE2_EU_SRC0_VSTRIDE_LO },
		XE2_EU_SRC0_ABS_BIT,
		XE2_EU_SRC0_NEGATE_BIT,
		XE2_EU_SRC0_IS_IMM_BIT,
	},
	{
		XE2_EU_SRC1_REG_FILE_BIT,
		{ XE2_EU_SRC1_REG_TYPE_HI, XE2_EU_SRC1_REG_TYPE_LO },
		{ XE2_EU_SRC1_SUBREG_HI, XE2_EU_SRC1_SUBREG_LO },
		XE_EU_NO_BIT,
		{ XE2_EU_SRC1_REG_NR_HI, XE2_EU_SRC1_REG_NR_LO },
		{ XE2_EU_SRC1_HSTRIDE_HI, XE2_EU_SRC1_HSTRIDE_LO },
		{ XE2_EU_SRC1_WIDTH_HI, XE2_EU_SRC1_WIDTH_LO },
		{ XE2_EU_SRC1_VSTRIDE_HI, XE2_EU_SRC1_VSTRIDE_LO },
		XE2_EU_SRC1_ABS_BIT,
		XE2_EU_SRC1_NEGATE_BIT,
		XE2_EU_SRC1_IS_IMM_BIT,
	},
	1U,
	1U,
	{ XE2_EU_SWSB_HI, XE2_EU_SWSB_LO },
	XE2_EU_SWSB_PIPE_ALL,
	XE2_EU_SWSB_TOKEN_SET,
	XE2_EU_SWSB_REGDIST_SET_ALL,
	XE2_EU_SWSB_REGDIST_SHIFT,
	XE2_EU_SWSB_SYNC_DST,
	XE2_EU_SWSB_SYNC_SRC,
};

/*
 * The Gen12.5 layout (compiler/eu-encoding.h): Meteor Lake and Arrow Lake.
 *
 * A kernel runs eight channels, one 32-byte register of 32-bit values.  A
 * subregister is the byte offset itself, so no field shifts it and none
 * keeps a bit 0 apart.  Every position the layout shares with Xe2 is
 * spelled with the Xe2 name.
 */
static const struct xe_eu_format xe_eu_format_gen125 = {
	12U,
	XE_EU_EXEC_SIZE_8,
	{ GEN125_EU_EXEC_SIZE_HI, GEN125_EU_EXEC_SIZE_LO },
	{ GEN125_EU_PRED_CONTROL_HI, GEN125_EU_PRED_CONTROL_LO },
	{ GEN125_EU_FLAG_REG_NR_HI, GEN125_EU_FLAG_REG_NR_LO },
	GEN125_EU_FLAG_SUBREG_NR_BIT,
	{
		XE2_EU_DST_REG_FILE_BIT,
		{ XE2_EU_DST_REG_TYPE_HI, XE2_EU_DST_REG_TYPE_LO },
		{ GEN125_EU_DST_SUBREG_HI, GEN125_EU_DST_SUBREG_LO },
		XE_EU_NO_BIT,
		{ XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO },
		{ XE2_EU_DST_HSTRIDE_HI, XE2_EU_DST_HSTRIDE_LO },
		{ 0U, 0U },
		{ 0U, 0U },
		XE_EU_NO_BIT,
		XE_EU_NO_BIT,
		XE_EU_NO_BIT,
	},
	{
		XE2_EU_SRC0_REG_FILE_BIT,
		{ XE2_EU_SRC0_REG_TYPE_HI, XE2_EU_SRC0_REG_TYPE_LO },
		{ GEN125_EU_SRC0_SUBREG_HI, GEN125_EU_SRC0_SUBREG_LO },
		XE_EU_NO_BIT,
		{ XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO },
		{ XE2_EU_SRC0_HSTRIDE_HI, XE2_EU_SRC0_HSTRIDE_LO },
		{ XE2_EU_SRC0_WIDTH_HI, XE2_EU_SRC0_WIDTH_LO },
		{ GEN125_EU_SRC0_VSTRIDE_HI, GEN125_EU_SRC0_VSTRIDE_LO },
		XE2_EU_SRC0_ABS_BIT,
		XE2_EU_SRC0_NEGATE_BIT,
		XE2_EU_SRC0_IS_IMM_BIT,
	},
	{
		XE2_EU_SRC1_REG_FILE_BIT,
		{ XE2_EU_SRC1_REG_TYPE_HI, XE2_EU_SRC1_REG_TYPE_LO },
		{ GEN125_EU_SRC1_SUBREG_HI, GEN125_EU_SRC1_SUBREG_LO },
		XE_EU_NO_BIT,
		{ XE2_EU_SRC1_REG_NR_HI, XE2_EU_SRC1_REG_NR_LO },
		{ XE2_EU_SRC1_HSTRIDE_HI, XE2_EU_SRC1_HSTRIDE_LO },
		{ XE2_EU_SRC1_WIDTH_HI, XE2_EU_SRC1_WIDTH_LO },
		{ GEN125_EU_SRC1_VSTRIDE_HI, GEN125_EU_SRC1_VSTRIDE_LO },
		XE2_EU_SRC1_ABS_BIT,
		XE2_EU_SRC1_NEGATE_BIT,
		XE2_EU_SRC1_IS_IMM_BIT,
	},
	0U,
	0U,
	{ GEN125_EU_SWSB_HI, GEN125_EU_SWSB_LO },
	GEN125_EU_SWSB_PIPE_ALL,
	GEN125_EU_SWSB_TOKEN_SET,
	GEN125_EU_SWSB_REGDIST_SET,
	GEN125_EU_SWSB_REGDIST_SHIFT,
	GEN125_EU_SWSB_SYNC_DST,
	GEN125_EU_SWSB_SYNC_SRC,
};

/*
 * The Xe2 target (see struct xe_eu_target): SIMD16 kernels of 64-byte
 * registers, encoded in the Xe2 layout.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c (the
 * graphics 20 family's grf_size), src/intel/compiler/brw_lower_scoreboard.cpp
 * (num_sbids), brw_eu.h (lsc_msg_desc for ver >= 20), brw_eu_defines.h
 * (enum xe2_lsc_cache_load, enum xe2_lsc_cache_store).
 */
const struct xe_eu_target xe_eu_target_xe2 = {
	"Xe2",
	64U,
	16U,
	128U,
	16U,
	1U,
	0U,
	1U,
	0U,
	XE2_EU_LSC_CACHE_SHIFT,
	XE2_EU_LSC_CACHE_MAX,
	XE2_EU_LSC_LOAD_L1UC_L3UC,
	XE2_EU_LSC_STORE_L1UC_L3UC,
	XE2_EU_LSC_STORE_L1UC_L3WB,
	1U,
	&xe_eu_format_xe2,
};

/*
 * The Gen12.5 target (see struct xe_eu_target): SIMD8 kernels of 32-byte
 * registers, encoded in the Gen12.5 layout.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c (the
 * graphics 12.5 family's grf_size), src/intel/compiler/brw_lower_scoreboard.cpp
 * (num_sbids, inferred_sync_pipe, baked_ordered_dependency_mode,
 * ordered_unit), brw_ir_fs.h (is_unordered), brw_eu.h (lsc_msg_desc below
 * version 20), brw_eu_defines.h (enum
 * lsc_cache_load, enum lsc_cache_store), brw_fs_nir.cpp and the generated
 * src/intel/dev/intel_wa.c (Wa_14014063774 for MTL_H, MTL_U, ARL_H and
 * ARL_U).
 */
const struct xe_eu_target xe_eu_target_gen125 = {
	"Gen12.5",
	32U,
	8U,
	128U,
	16U,
	0U,
	1U,
	0U,
	1U,
	GEN125_EU_LSC_CACHE_SHIFT,
	GEN125_EU_LSC_CACHE_MAX,
	GEN125_EU_LSC_LOAD_L1UC_L3UC,
	GEN125_EU_LSC_STORE_L1UC_L3UC,
	GEN125_EU_LSC_STORE_L1UC_L3WB,
	0U,
	&xe_eu_format_gen125,
};

static struct xe_eu_reg xe_eu_grf_typed(uint32_t nr, uint32_t type);
static struct xe_eu_reg xe_eu_flag_operand(enum xe_eu_flag flag);
static uint32_t *xe_eu_reserve(struct xe_eu_buf *buffer);
static void xe_eu_common(struct xe_eu_buf *buffer, uint32_t *inst, uint32_t opcode, int order);
static void xe_eu_scope(const struct xe_eu_buf *buffer, uint32_t *inst, int scope);
static void xe_eu_flag(const struct xe_eu_buf *buffer, uint32_t *inst, enum xe_eu_flag flag);
static void xe_eu_predicate(const struct xe_eu_buf *buffer, uint32_t *inst, enum xe_eu_flag flag);
static void xe_eu_alu2_common(struct xe_eu_buf *buffer, int predicated, enum xe_eu_flag flag, int scope, enum xe_eu_alu op, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1);
static void xe_eu_send_common(struct xe_eu_buf *buffer, int predicated, enum xe_eu_flag flag, int scope, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, uint32_t sfid, uint32_t descriptor, uint32_t ex_descriptor, int conditional, int end_of_thread);
static void xe_eu_send_operands(struct xe_eu_buf *buffer, uint32_t *inst, struct xe_eu_reg dst, struct xe_eu_reg src0, struct xe_eu_reg src1, uint32_t descriptor, uint32_t ex_descriptor);
static void xe_eu_sync(struct xe_eu_buf *buffer, uint32_t swsb);
static void xe_eu_wait_in_order(struct xe_eu_buf *buffer);
static void xe_eu_wait_for_message(struct xe_eu_buf *buffer, struct xe_eu_reg dst);
static int xe_eu_lsc_vector_code(uint32_t vector, uint32_t *code);
static uint32_t xe_eu_message_lengths(struct xe_eu_buf *buffer, uint32_t payload, uint32_t reply);
static int xe_eu_mad_source(struct xe_eu_reg reg, uint32_t *vstride);
static void xe_eu_mad_subreg(struct xe_eu_buf *buffer, uint32_t *inst, unsigned high, unsigned low, uint32_t subnr);
static void xe_eu_branch_target(uint32_t *inst, int both);
static void xe_eu_dst(struct xe_eu_buf *buffer, uint32_t *inst, struct xe_eu_reg reg);
static void xe_eu_source(struct xe_eu_buf *buffer, uint32_t *inst, const struct xe_eu_operand_layout *layout, struct xe_eu_reg reg);
static void xe_eu_subreg(struct xe_eu_buf *buffer, uint32_t *inst, const struct xe_eu_operand_layout *layout, uint32_t subnr);
static void xe_eu_reg_nr(struct xe_eu_buf *buffer, uint32_t *inst, unsigned high, unsigned low, uint32_t nr);
static uint32_t xe_eu_hw_type(struct xe_eu_buf *buffer, uint32_t type);
static uint32_t xe_eu_file_bit(struct xe_eu_reg reg);
static void xe_eu_field(uint32_t *inst, struct xe_eu_field field, uint32_t value);
static void xe_eu_set(uint32_t *inst, unsigned high, unsigned low, uint32_t value);
static void xe_eu_bit(uint32_t *inst, unsigned position, uint32_t value);

/*
 * Prepares an empty instruction buffer that encodes for `target`.
 *
 * A target without a layout leaves the buffer failed from the start.
 */
void
drv_xe_eu_init(
	struct xe_eu_buf *buffer,
	const struct xe_eu_target *target)
{
	/* Starts with no storage, no error and no instruction to wait for. */
	buffer->words = NULL;
	buffer->count = 0U;
	buffer->capacity = 0U;
	buffer->error = 0;
	buffer->in_order = 0U;

	/* Encodes for the target, in its layout. */
	buffer->target = target;
	buffer->format = target->format;

	/* A target whose layout is not there encodes nothing. */
	if (buffer->format == NULL)
		buffer->error = 1;
}

/*
 * Releases the storage of an instruction buffer.
 *
 * The error and the scoreboard count are left as they are.
 */
void
drv_xe_eu_free(
	struct xe_eu_buf *buffer)
{
	/* Releases the instruction words, if any were ever reserved. */
	if (buffer->words != NULL)
		kern_free(buffer->words);

	/* Leaves the buffer empty. */
	buffer->words = NULL;
	buffer->count = 0U;
	buffer->capacity = 0U;
}

/*
 * Returns the encoded instruction words and their length in bytes.
 */
const uint32_t *
drv_xe_eu_data(
	const struct xe_eu_buf *buffer,
	size_t *bytes)
{
	/* Reports the length alongside the words. */
	*bytes = buffer->count * sizeof(uint32_t);

	/* Succeeded: the words stay owned by the buffer. */
	return buffer->words;
}

/*
 * Names a general register as sixteen 32-bit floats, one to a channel.
 */
struct xe_eu_reg
drv_xe_eu_grf(
	uint32_t nr)
{
	struct xe_eu_reg reg;

	/* Builds the float channels of the register. */
	reg = xe_eu_grf_typed(nr, XE_EU_TYPE_F);

	/* Succeeded: the operand is a whole float register. */
	return reg;
}

/*
 * Names a general register as sixteen unsigned 32-bit words.
 *
 * This is how handles, and anything else copied bit for bit, are read.
 */
struct xe_eu_reg
drv_xe_eu_grf_ud(
	uint32_t nr)
{
	struct xe_eu_reg reg;

	/* Builds the unsigned-word channels of the register. */
	reg = xe_eu_grf_typed(nr, XE_EU_TYPE_UD);

	/* Succeeded: the operand is a whole unsigned-word register. */
	return reg;
}

/*
 * Names a general register as sixteen signed 32-bit words.
 *
 * This is how a Boolean (all ones for true, zero for false) is read.
 */
struct xe_eu_reg
drv_xe_eu_grf_d(
	uint32_t nr)
{
	struct xe_eu_reg reg;

	/* Builds the signed-word channels of the register. */
	reg = xe_eu_grf_typed(nr, XE_EU_TYPE_D);

	/* Succeeded: the operand is a whole signed-word register. */
	return reg;
}

/*
 * Names one float of a general register, replicated to every channel.
 *
 * The float sits at byte `subnr` and is read with region <0;1,0>: how a value
 * that is the same for the whole dispatch, such as a push constant, is read.
 */
struct xe_eu_reg
drv_xe_eu_grf_scalar(
	uint32_t nr,
	uint32_t subnr)
{
	struct xe_eu_reg reg;

	/* Names the register and the float inside it. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_GRF;
	reg.nr = nr;
	reg.subnr = subnr;
	reg.type = XE_EU_TYPE_F;

	/* A zero vertical and horizontal stride replicate the one float. */
	reg.vstride = XE_EU_VSTRIDE_0;
	reg.width = XE_EU_WIDTH_1;
	reg.hstride = XE_EU_HSTRIDE_0;

	/* Succeeded: the operand reads one float to every channel. */
	return reg;
}

/*
 * Names the low (or, with `high`, the high) 16 bits of each 32-bit channel
 * of a general register, as unsigned words.
 *
 * The region is <16;8,2>:uw from byte 0 or 2 -- every second word, however
 * many channels run: the halves of the second source of a 32-bit integer
 * multiply lowered to two 32 x 16-bit ones, which Xe2 needs because it has
 * no 32 x 32-bit multiply.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_integer_multiplication.cpp.
 */
struct xe_eu_reg
drv_xe_eu_grf_uw_half(
	uint32_t nr,
	int high)
{
	struct xe_eu_reg reg;

	/* Names the register as unsigned words. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_GRF;
	reg.nr = nr;
	reg.type = XE_EU_TYPE_UW;

	/* The high half starts two bytes into each channel. */
	reg.subnr = 0U;
	if (high != 0)
		reg.subnr = 2U;

	/* Every second word: eight of them to a 32-byte row. */
	reg.vstride = XE_EU_VSTRIDE_16;
	reg.width = XE_EU_WIDTH_8;
	reg.hstride = XE_EU_HSTRIDE_2;

	/* Succeeded: the operand reads one half of each channel. */
	return reg;
}

/*
 * Names a general register operand with an explicit region: the element of
 * `type` at byte `subnr`, read with <vstride;width,hstride> (each in its
 * XE_EU_VSTRIDE_ / XE_EU_WIDTH_ / XE_EU_HSTRIDE_ encoding).
 *
 * The derivatives read a value's pixels in quads this way, and the pixel
 * position reads the subspan coordinates of the thread payload.
 */
struct xe_eu_reg
drv_xe_eu_grf_region(
	uint32_t nr,
	uint32_t subnr,
	uint32_t type,
	uint32_t vstride,
	uint32_t width,
	uint32_t hstride)
{
	struct xe_eu_reg reg;

	/* Names the register, the element and the type it is read as. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_GRF;
	reg.nr = nr;
	reg.subnr = subnr;
	reg.type = type;

	/* Reads it with the region given. */
	reg.vstride = vstride;
	reg.width = width;
	reg.hstride = hstride;

	/* Succeeded: the operand reads the region. */
	return reg;
}

/*
 * Returns the same operand read negated.
 *
 * It is a source modifier, not valid for a destination or an immediate.
 */
struct xe_eu_reg
drv_xe_eu_negate(
	struct xe_eu_reg reg)
{
	/* Negating twice reads the value unchanged again. */
	reg.negate = reg.negate ^ 1U;

	/* Succeeded: the operand now carries the negate modifier. */
	return reg;
}

/*
 * Returns the same operand read as its absolute value.
 *
 * It is a source modifier of a float operand, applied before any negation.
 */
struct xe_eu_reg
drv_xe_eu_abs(
	struct xe_eu_reg reg)
{
	/* The absolute value of an absolute value is the same. */
	reg.absolute = 1U;

	/* Succeeded: the operand now carries the absolute modifier. */
	return reg;
}

/*
 * Names a 32-bit float immediate operand from its bits.
 */
struct xe_eu_reg
drv_xe_eu_imm_f(
	uint32_t bits)
{
	struct xe_eu_reg reg;

	/* Carries the float bits unchanged; no floating point is involved. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_IMM;
	reg.type = XE_EU_TYPE_F;
	reg.immediate = bits;

	/* Succeeded: the operand is a float immediate. */
	return reg;
}

/*
 * Names a 32-bit signed integer immediate operand.
 */
struct xe_eu_reg
drv_xe_eu_imm_d(
	uint32_t value)
{
	struct xe_eu_reg reg;

	/* Carries the integer bits unchanged. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_IMM;
	reg.type = XE_EU_TYPE_D;
	reg.immediate = value;

	/* Succeeded: the operand is an integer immediate. */
	return reg;
}

/*
 * Names a 32-bit unsigned integer immediate operand.
 */
struct xe_eu_reg
drv_xe_eu_imm_ud(
	uint32_t value)
{
	struct xe_eu_reg reg;

	/* Carries the integer bits unchanged. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_IMM;
	reg.type = XE_EU_TYPE_UD;
	reg.immediate = value;

	/* Succeeded: the operand is an unsigned integer immediate. */
	return reg;
}

/*
 * Names an immediate of eight signed 4-bit integers (V): element n in bits
 * 4 n + 3 .. 4 n.
 *
 * Adding 0x11001010 to the replicated subspan coordinates of a pixel
 * thread makes each pixel's x and y.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_fs.cpp (the
 * pixel position).
 */
struct xe_eu_reg
drv_xe_eu_imm_v(
	uint32_t value)
{
	struct xe_eu_reg reg;

	/* Carries the eight nibbles unchanged. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_IMM;
	reg.type = XE_EU_TYPE_V;
	reg.immediate = value;

	/* Succeeded: the operand is a vector immediate. */
	return reg;
}

/*
 * Names the null register.
 *
 * As a float operand it carries the ordinary whole-register region.
 */
struct xe_eu_reg
drv_xe_eu_null(
	void)
{
	struct xe_eu_reg reg;

	/* The null register is an architecture register. */
	reg = xe_eu_grf_typed(XE_EU_ARF_NULL, XE_EU_TYPE_F);
	reg.file = XE_EU_FILE_ARF;

	/* Succeeded: the operand discards a result or supplies nothing. */
	return reg;
}

/*
 * Encodes a move.
 *
 * A destination of another type than float makes it a move of that type.
 */
void
drv_xe_eu_mov(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order move and its two operands. */
	xe_eu_common(buffer, inst, XE_EU_OP_MOV, XE_EU_IN_ORDER);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src);
}

/*
 * Encodes a move on every channel of the dispatch regardless of the
 * execution mask.
 *
 * A message header is cleared this way before it is filled: a channel the
 * dispatch left disabled must not keep junk in the header.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_generator.cpp
 * (generate_scratch_header).
 */
void
drv_xe_eu_mov_all(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order move and its two operands, outside the mask. */
	xe_eu_common(buffer, inst, XE_EU_OP_MOV, XE_EU_IN_ORDER);
	xe_eu_scope(buffer, inst, XE_EU_SCOPE_ALL);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src);
}

/*
 * Encodes a move of one element on the first channel alone, regardless of
 * the execution mask (a SIMD1 NoMask MOV).
 *
 * The offset of a message goes into its header this way.
 */
void
drv_xe_eu_mov_scalar(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order move of the one element, outside the mask. */
	xe_eu_common(buffer, inst, XE_EU_OP_MOV, XE_EU_IN_ORDER);
	xe_eu_scope(buffer, inst, XE_EU_SCOPE_SCALAR);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src);
}

/*
 * Encodes a move on four channels regardless of the execution mask (a SIMD4
 * NoMask MOV), the destination's first element naming the quad.
 *
 * A fine y derivative gathers each quad's rows this way: no one region of
 * sixteen channels repeats the top row of every quad.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_generator.cpp
 * (generate_quad_swizzle, the XYXY and ZWZW swizzles).
 */
void
drv_xe_eu_mov_four(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order move of the quad, outside the mask. */
	xe_eu_common(buffer, inst, XE_EU_OP_MOV, XE_EU_IN_ORDER);
	xe_eu_scope(buffer, inst, XE_EU_SCOPE_FOUR);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src);
}

/*
 * Encodes a one-source operation other than a move: not, round down, round
 * toward zero, round to even or fraction.
 *
 * An operation outside the enum poisons the buffer.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: ffloor, ftrunc, fround_even, ffract, inot).
 */
void
drv_xe_eu_alu1(
	struct xe_eu_buf *buffer,
	enum xe_eu_unary op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src)
{
	uint32_t *inst;
	uint32_t opcode;

	/* Picks the hardware opcode of the operation. */
	if (op == XE_EU_NOT) {
		opcode = XE_EU_OP_NOT;
	} else if (op == XE_EU_RNDD) {
		opcode = XE_EU_OP_RNDD;
	} else if (op == XE_EU_FRC) {
		opcode = XE_EU_OP_FRC;
	} else if (op == XE_EU_RNDZ) {
		opcode = XE_EU_OP_RNDZ;
	} else if (op == XE_EU_RNDE) {
		opcode = XE_EU_OP_RNDE;
	} else {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order instruction and its two operands. */
	xe_eu_common(buffer, inst, opcode, XE_EU_IN_ORDER);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src);
}

/*
 * Encodes a two-source arithmetic, logic or shift instruction.
 *
 * Add, multiply, and, or, exclusive or and the three shifts are encoded;
 * any other operation, and an immediate first source, poison the buffer.
 */
void
drv_xe_eu_alu2(
	struct xe_eu_buf *buffer,
	enum xe_eu_alu op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	/* Encodes the instruction for every channel of the mask. */
	xe_eu_alu2_common(buffer, 0, XE_EU_FLAG_F0_0, XE_EU_SCOPE_MASKED, op, dst, src0, src1);
}

/*
 * Encodes a two-source instruction for the channels whose bit of `flag` is
 * set.
 *
 * The operands are those of drv_xe_eu_alu2(); every other channel keeps
 * its destination.  An integer division steps this way: a channel whose
 * remainder reached the divisor subtracts it and sets its quotient bit.
 */
void
drv_xe_eu_alu2_masked(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	enum xe_eu_alu op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* Encodes the instruction predicated on the flag. */
	xe_eu_alu2_common(buffer, 1, flag, XE_EU_SCOPE_MASKED, op, dst, src0, src1);
}

/*
 * Encodes a two-source instruction on the first channel alone, regardless
 * of the execution mask: a SIMD1 NoMask instruction that writes the one
 * element the destination's subregister names.
 *
 * The operands are those of drv_xe_eu_alu2(), a source normally read as a
 * scalar region.  A message header field is computed this way out of r0.
 */
void
drv_xe_eu_alu2_scalar(
	struct xe_eu_buf *buffer,
	enum xe_eu_alu op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	/* Encodes the instruction for the first channel, outside the mask. */
	xe_eu_alu2_common(buffer, 0, XE_EU_FLAG_F0_0, XE_EU_SCOPE_SCALAR, op, dst, src0, src1);
}

/*
 * Encodes a two-source instruction on four channels regardless of the
 * execution mask: a SIMD4 NoMask instruction, the destination's first
 * element naming the quad.
 *
 * Only integer operands suit it on Xe2: a float destination must keep each
 * channel's byte position in its sources, which a quad read <0;2,1> does
 * not (drv_xe_eu_mov_four() then gathers the rows first).
 */
void
drv_xe_eu_alu2_four(
	struct xe_eu_buf *buffer,
	enum xe_eu_alu op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	/* Encodes the instruction for four channels, outside the mask. */
	xe_eu_alu2_common(buffer, 0, XE_EU_FLAG_F0_0, XE_EU_SCOPE_FOUR, op, dst, src0, src1);
}

/*
 * Encodes a comparison.
 *
 * Each channel's bit of `flag` becomes the result of `src0 cond src1`, and
 * a register destination receives all ones for true and zero for false.
 * With `predicated`, only the channels whose bit of `flag` is already set
 * are compared, so a cleared bit stays cleared: how a discard keeps the
 * pixels it has already discarded.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (nir_intrinsic_demote).
 */
void
drv_xe_eu_cmp(
	struct xe_eu_buf *buffer,
	enum xe_eu_cond cond,
	enum xe_eu_flag flag,
	int predicated,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	uint32_t *inst;

	/* A test outside the enum, or a flag outside the two flag registers, is refused. */
	if (cond >= XE_EU_COND_COUNT || flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* The hardware has one immediate slot, and it belongs to the second source. */
	if (src0.file == XE_EU_FILE_IMM) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order comparison, the flag it writes and the test. */
	xe_eu_common(buffer, inst, XE_EU_OP_CMP, XE_EU_IN_ORDER);
	xe_eu_flag(buffer, inst, flag);
	xe_eu_set(inst, XE2_EU_COND_MODIFIER_HI, XE2_EU_COND_MODIFIER_LO, xe_eu_cond_bits[cond]);

	/* A predicated comparison reads the same flag it writes. */
	if (predicated != 0)
		xe_eu_predicate(buffer, inst, flag);

	/* Encodes the operands. */
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src0);
	xe_eu_source(buffer, inst, &buffer->format->src1, src1);
}

/*
 * Encodes a minimum or a maximum: SEL with a conditional modifier.
 *
 * `cond` LT keeps the smaller source and GE the larger one; no flag is
 * involved.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_builder.h
 * (emit_minmax).
 */
void
drv_xe_eu_minmax(
	struct xe_eu_buf *buffer,
	enum xe_eu_cond cond,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	uint32_t *inst;

	/* Only the minimum and the maximum form are encoded. */
	if (cond != XE_EU_COND_LT && cond != XE_EU_COND_GE) {
		buffer->error = 1;
		return;
	}

	/* The hardware has one immediate slot, and it belongs to the second source. */
	if (src0.file == XE_EU_FILE_IMM) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order selection with its test and its operands. */
	xe_eu_common(buffer, inst, XE_EU_OP_SEL, XE_EU_IN_ORDER);
	xe_eu_set(inst, XE2_EU_COND_MODIFIER_HI, XE2_EU_COND_MODIFIER_LO, xe_eu_cond_bits[cond]);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src0);
	xe_eu_source(buffer, inst, &buffer->format->src1, src1);
}

/*
 * Encodes a per-channel selection: SEL predicated on a flag.
 *
 * A channel whose bit of `flag` is set takes `src0`, any other `src1`.
 * With integer operands the selected bits are copied unchanged.
 */
void
drv_xe_eu_select(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	uint32_t *inst;

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* The hardware has one immediate slot, and it belongs to the second source. */
	if (src0.file == XE_EU_FILE_IMM) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order selection predicated on the flag, and its operands. */
	xe_eu_common(buffer, inst, XE_EU_OP_SEL, XE_EU_IN_ORDER);
	xe_eu_predicate(buffer, inst, flag);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src0);
	xe_eu_source(buffer, inst, &buffer->format->src1, src1);
}

/*
 * Loads a flag subregister from the 16-bit word at byte `subnr` of general
 * register `nr`.
 *
 * It is a SIMD1 move outside the channel mask, which loads the dispatched
 * pixels of a fragment thread into the discard flag.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_fs.cpp (the
 * discard flag).
 */
void
drv_xe_eu_flag_load(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	uint32_t nr,
	uint32_t subnr)
{
	struct xe_eu_reg dst;
	struct xe_eu_reg src;

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* The flag subregister, and the word of the general register read once. */
	dst = xe_eu_flag_operand(flag);
	src = drv_xe_eu_grf_scalar(nr, subnr);
	src.type = XE_EU_TYPE_UW;

	/* Encodes a move of the one word, outside the mask. */
	drv_xe_eu_mov_scalar(buffer, dst, src);
}

/*
 * Clears a flag subregister: a SIMD1 move of 0 outside the channel mask.
 *
 * A comparison writes only the bits of the channels it runs on, so the bits
 * of the others stay what they were; the flag is cleared this way before
 * the comparison of an "any" vote.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_subgroup_ops.cpp (the "any" vote).
 */
void
drv_xe_eu_flag_clear(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag)
{
	struct xe_eu_reg dst;
	struct xe_eu_reg src;

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* The flag subregister, and a 16-bit zero. */
	dst = xe_eu_flag_operand(flag);
	src = drv_xe_eu_imm_ud(0U);
	src.type = XE_EU_TYPE_UW;

	/* Encodes a move of the zero, outside the mask. */
	drv_xe_eu_mov_scalar(buffer, dst, src);
}

/*
 * Moves a flag subregister's sixteen channel bits, zero-extended, into the
 * dword at byte `subnr` of general register `nr`: one channel, outside the
 * mask.  The counterpart of drv_xe_eu_flag_load().
 */
void
drv_xe_eu_flag_store(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	uint32_t nr,
	uint32_t subnr)
{
	struct xe_eu_reg dst;
	struct xe_eu_reg src;

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* The dword of the general register, written for the one channel. */
	dst = drv_xe_eu_grf_region(nr, subnr, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1);

	/* The flag subregister, as a 16-bit scalar source. */
	src = xe_eu_flag_operand(flag);
	src.vstride = XE_EU_VSTRIDE_0;
	src.width = XE_EU_WIDTH_1;
	src.hstride = XE_EU_HSTRIDE_0;

	/* Encodes a move of the one word, outside the mask. */
	drv_xe_eu_mov_scalar(buffer, dst, src);
}

/*
 * Encodes a float multiply-add: dst = src0 + src1 * src2.
 *
 * The three-source layout is encoded for float registers only: a whole
 * destination register, sources that are whole registers read <8;8,1> or
 * one float replicated <0;1,0> at an even byte.  Anything else poisons the
 * buffer (the code generator then keeps MUL and ADD).
 */
void
drv_xe_eu_mad(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	struct xe_eu_reg src2)
{
	uint32_t *inst;
	uint32_t vstride0;
	uint32_t vstride1;
	int check0;
	int check1;
	int check2;

	/* Checks each source's region and finds the two vertical strides the layout says. */
	check0 = xe_eu_mad_source(src0, &vstride0);
	check1 = xe_eu_mad_source(src1, &vstride1);
	check2 = xe_eu_mad_source(src2, NULL);

	/* A destination that is not a whole float register, or a source the layout cannot say, is refused. */
	if (dst.file != XE_EU_FILE_GRF ||
	    dst.type != XE_EU_TYPE_F ||
	    dst.subnr != 0U ||
	    check0 != 0 ||
	    check1 != 0 ||
	    check2 != 0) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* The opcode, the dispatch's channels and the in-order dependency, as for any ALU instruction. */
	xe_eu_common(buffer, inst, XE_EU_OP_MAD, XE_EU_IN_ORDER);

	/* The float execution and the destination: a whole register, stride 1. */
	xe_eu_bit(inst, XE2_EU_3SRC_EXEC_FLOAT_BIT, 1U);
	xe_eu_reg_nr(buffer, inst, XE2_EU_3SRC_DST_REG_NR_HI, XE2_EU_3SRC_DST_REG_NR_LO, dst.nr);
	xe_eu_bit(inst, XE2_EU_3SRC_DST_FILE_BIT, 1U);
	xe_eu_set(inst, XE2_EU_3SRC_DST_TYPE_HI, XE2_EU_3SRC_DST_TYPE_LO, XE_EU_3SRC_TYPE_F);

	/* Source 0, the addend. */
	xe_eu_reg_nr(buffer, inst, XE2_EU_3SRC_SRC0_REG_NR_HI, XE2_EU_3SRC_SRC0_REG_NR_LO, src0.nr);
	xe_eu_mad_subreg(buffer, inst, XE2_EU_3SRC_SRC0_SUBREG_HI, XE2_EU_3SRC_SRC0_SUBREG_LO, src0.subnr);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC0_FILE_BIT, 1U);
	xe_eu_set(inst, XE2_EU_3SRC_SRC0_HSTRIDE_HI, XE2_EU_3SRC_SRC0_HSTRIDE_LO, src0.hstride);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC0_VSTRIDE_HIGH_BIT, vstride0 >> 1);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC0_VSTRIDE_LOW_BIT, vstride0 & 1U);
	xe_eu_set(inst, XE2_EU_3SRC_SRC0_TYPE_HI, XE2_EU_3SRC_SRC0_TYPE_LO, XE_EU_3SRC_TYPE_F);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC0_NEGATE_BIT, src0.negate & 1U);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC0_ABS_BIT, src0.absolute & 1U);

	/* Source 1, the first factor. */
	xe_eu_reg_nr(buffer, inst, XE2_EU_3SRC_SRC1_REG_NR_HI, XE2_EU_3SRC_SRC1_REG_NR_LO, src1.nr);
	xe_eu_mad_subreg(buffer, inst, XE2_EU_3SRC_SRC1_SUBREG_HI, XE2_EU_3SRC_SRC1_SUBREG_LO, src1.subnr);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC1_FILE_BIT, 1U);
	xe_eu_set(inst, XE2_EU_3SRC_SRC1_HSTRIDE_HI, XE2_EU_3SRC_SRC1_HSTRIDE_LO, src1.hstride);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC1_VSTRIDE_HIGH_BIT, vstride1 >> 1);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC1_VSTRIDE_LOW_BIT, vstride1 & 1U);
	xe_eu_set(inst, XE2_EU_3SRC_SRC1_TYPE_HI, XE2_EU_3SRC_SRC1_TYPE_LO, XE_EU_3SRC_TYPE_F);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC1_NEGATE_BIT, src1.negate & 1U);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC1_ABS_BIT, src1.absolute & 1U);

	/* Source 2, the second factor: its vertical stride is implied. */
	xe_eu_reg_nr(buffer, inst, XE2_EU_3SRC_SRC2_REG_NR_HI, XE2_EU_3SRC_SRC2_REG_NR_LO, src2.nr);
	xe_eu_mad_subreg(buffer, inst, XE2_EU_3SRC_SRC2_SUBREG_HI, XE2_EU_3SRC_SRC2_SUBREG_LO, src2.subnr);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC2_FILE_BIT, 1U);
	xe_eu_set(inst, XE2_EU_3SRC_SRC2_HSTRIDE_HI, XE2_EU_3SRC_SRC2_HSTRIDE_LO, src2.hstride);
	xe_eu_set(inst, XE2_EU_3SRC_SRC2_TYPE_HI, XE2_EU_3SRC_SRC2_TYPE_LO, XE_EU_3SRC_TYPE_F);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC2_NEGATE_BIT, src2.negate & 1U);
	xe_eu_bit(inst, XE2_EU_3SRC_SRC2_ABS_BIT, src2.absolute & 1U);
}

/*
 * Encodes a math function: a one-operand float function, whose second
 * source is the null register, or the quotient or the remainder of an
 * integer division of src0 by src1.
 *
 * Math runs in order on Xe2 (in a pipe of its own), so the next
 * instruction's wait on every pipe covers it.  On a target whose math is out
 * of order (Gen12.5) it is a message in the scoreboard's terms: a sync.nop
 * A@1 before it, token 0 on it, a sync.nop wait on the token after it, and
 * it is not counted among the in-order instructions.  The integer division
 * reads its operands as their type says (signed D or unsigned UD) and takes
 * no source modifier; a negated or absolute integer source poisons the
 * buffer, and so does an integer division on a layout below Xe2, which has
 * no such hardware instruction.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c
 * (gfx6_math), brw_ir_fs.h (is_unordered), brw_lower_scoreboard.cpp
 * (ordered_unit), brw_nir.c (nir_lower_idiv for verx10 >= 125).
 */
void
drv_xe_eu_math(
	struct xe_eu_buf *buffer,
	enum xe_eu_math func,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	uint32_t *inst;
	uint32_t selector;

	/* The function maps to its math selector. */
	if (func == XE_EU_MATH_INV) {
		selector = XE_EU_MATH_SEL_INV;
	} else if (func == XE_EU_MATH_RSQ) {
		selector = XE_EU_MATH_SEL_RSQ;
	} else if (func == XE_EU_MATH_SQRT) {
		selector = XE_EU_MATH_SEL_SQRT;
	} else if (func == XE_EU_MATH_SIN) {
		selector = XE_EU_MATH_SEL_SIN;
	} else if (func == XE_EU_MATH_COS) {
		selector = XE_EU_MATH_SEL_COS;
	} else if (func == XE_EU_MATH_LOG) {
		selector = XE_EU_MATH_SEL_LOG;
	} else if (func == XE_EU_MATH_EXP) {
		selector = XE_EU_MATH_SEL_EXP;
	} else if (func == XE_EU_MATH_INT_QUOTIENT) {
		selector = XE_EU_MATH_SEL_INT_QUOTIENT;
	} else if (func == XE_EU_MATH_INT_REMAINDER) {
		selector = XE_EU_MATH_SEL_INT_REMAINDER;
	} else {
		buffer->error = 1;
		return;
	}

	/*
	 * A layout below Xe2 has no hardware integer division: Mesa lowers
	 * the division in the shader there (brw_nir.c, nir_lower_idiv).
	 */
	if (func == XE_EU_MATH_INT_QUOTIENT || func == XE_EU_MATH_INT_REMAINDER) {
		if (buffer->format->graphics_ver < 20U) {
			buffer->error = 1;
			return;
		}
	}

	/* The integer division takes no source modifier. */
	if (func == XE_EU_MATH_INT_QUOTIENT || func == XE_EU_MATH_INT_REMAINDER) {
		if (src0.negate != 0U ||
		    src0.absolute != 0U ||
		    src1.negate != 0U ||
		    src1.absolute != 0U) {
			buffer->error = 1;
			return;
		}
	}

	/* A math that runs out of order waits for the in-order instructions as a message does. */
	if (buffer->target->math_out_of_order != 0U)
		xe_eu_wait_in_order(buffer);

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes the math instruction, in order or naming itself with the token, its function and its operands. */
	if (buffer->target->math_out_of_order != 0U) {
		xe_eu_common(buffer, inst, XE_EU_OP_MATH, XE_EU_OUT_OF_ORDER);
	} else {
		xe_eu_common(buffer, inst, XE_EU_OP_MATH, XE_EU_IN_ORDER);
	}
	xe_eu_set(inst, XE2_EU_MATH_FUNCTION_HI, XE2_EU_MATH_FUNCTION_LO, selector);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src0);
	xe_eu_source(buffer, inst, &buffer->format->src1, src1);

	/* A math that runs out of order is waited for until it has written its destination. */
	if (buffer->target->math_out_of_order != 0U)
		xe_eu_wait_for_message(buffer, dst);
}

/*
 * Encodes a message to a shared function.
 *
 * `src0` and, for a split payload, `src1` are the first registers of the two
 * payload runs whose lengths the descriptors carry (desc: mlen, rlen, the
 * function's control; ex_desc: the length of the second run).
 * `conditional` selects SENDC, the form a render-target write takes.
 * `end_of_thread`: the message retires the thread (where its payload must
 * sit is the caller's business).
 */
void
drv_xe_eu_send(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	uint32_t sfid,
	uint32_t descriptor,
	uint32_t ex_descriptor,
	int conditional,
	int end_of_thread)
{
	/* Encodes the message for every channel of the mask. */
	xe_eu_send_common(buffer,
			  0,
			  XE_EU_FLAG_F0_0,
			  XE_EU_SCOPE_MASKED,
			  dst,
			  src0,
			  src1,
			  sfid,
			  descriptor,
			  ex_descriptor,
			  conditional,
			  end_of_thread);
}

/*
 * Encodes a message to a shared function for the channels whose bit of
 * `flag` is set.
 *
 * The operands are those of drv_xe_eu_send().  A render-target write that
 * ends the thread is sent this way when the shader discards: the pixels the
 * flag no longer holds are not written, and the thread still ends when no
 * pixel is left.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_fs.cpp (the
 * render-target write predicated on the discard flag).
 */
void
drv_xe_eu_send_masked(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	uint32_t sfid,
	uint32_t descriptor,
	uint32_t ex_descriptor,
	int conditional,
	int end_of_thread)
{
	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* Encodes the message predicated on the flag. */
	xe_eu_send_common(buffer,
			  1,
			  flag,
			  XE_EU_SCOPE_MASKED,
			  dst,
			  src0,
			  src1,
			  sfid,
			  descriptor,
			  ex_descriptor,
			  conditional,
			  end_of_thread);
}

/*
 * Encodes a message to a shared function on every channel of the dispatch
 * regardless of the execution mask.
 *
 * The operands are those of drv_xe_eu_send().  A spilled register is read
 * back from scratch memory this way: the fill is a temporary of the
 * instruction that needs it, so every channel of it is read, whichever are
 * enabled.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_reg_allocate.cpp
 * (emit_unspill).
 */
void
drv_xe_eu_send_all(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	uint32_t sfid,
	uint32_t descriptor,
	uint32_t ex_descriptor)
{
	/* Encodes the message for every channel, outside the mask. */
	xe_eu_send_common(buffer,
			  0,
			  XE_EU_FLAG_F0_0,
			  XE_EU_SCOPE_ALL,
			  dst,
			  src0,
			  src1,
			  sfid,
			  descriptor,
			  ex_descriptor,
			  0,
			  0);
}

/*
 * Encodes the message that ends the thread for every channel, outside the
 * mask.
 *
 * A compute thread ends this way: a message of the thread's payload with no
 * destination to the thread spawner.
 */
void
drv_xe_eu_send_all_end(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg src0,
	uint32_t sfid,
	uint32_t descriptor)
{
	/* Encodes the message for every channel, outside the mask, with the end-of-thread bit. */
	xe_eu_send_common(buffer,
			  0,
			  XE_EU_FLAG_F0_0,
			  XE_EU_SCOPE_ALL,
			  drv_xe_eu_null(),
			  src0,
			  drv_xe_eu_null(),
			  sfid,
			  descriptor,
			  0U,
			  0,
			  1);
}

/*
 * Encodes a message to a shared function on the first channel alone,
 * regardless of the execution mask (a SIMD1 NoMask SEND).
 *
 * The operands are those of drv_xe_eu_send().  A memory fence is sent this
 * way: one message for the thread, whose reply says the fence is done.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c
 * (brw_memory_fence).
 */
void
drv_xe_eu_send_scalar(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	uint32_t sfid,
	uint32_t descriptor)
{
	/* Encodes the message for the first channel, outside the mask. */
	xe_eu_send_common(buffer,
			  0,
			  XE_EU_FLAG_F0_0,
			  XE_EU_SCOPE_SCALAR,
			  dst,
			  src0,
			  drv_xe_eu_null(),
			  sfid,
			  descriptor,
			  0U,
			  0,
			  0);
}

/*
 * Packs the descriptor of an LSC message (see struct xe_eu_lsc) for
 * drv_xe_eu_send() and its kin.
 *
 * A field the descriptor has no room for, a vector size that is not one of
 * the eight, or a transposed message other than a load or a store poisons
 * the buffer; the descriptor returned then is zero.
 *
 * The cache control sits where the target's lsc_cache_shift says and may
 * be as large as its lsc_cache_max: bits 19:16 on Xe2, bits 19:17 on
 * Gen12.5.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h (lsc_msg_desc,
 * lsc_opcode_has_transpose, brw_message_desc).
 */
uint32_t
drv_xe_eu_lsc_desc(
	struct xe_eu_buf *buffer,
	const struct xe_eu_lsc *message)
{
	uint32_t descriptor;
	uint32_t lengths;
	uint32_t vector;
	int error;

	/* The operation, the address, the element size and the cache control each fit their field. */
	if (message->opcode > XE_EU_LSC_OPCODE_MAX ||
	    message->addr_type > XE_EU_LSC_ADDR_BTI ||
	    message->addr_size > XE_EU_LSC_ADDR_A64 ||
	    message->data_size > XE_EU_LSC_DATA_MAX ||
	    message->cache > buffer->target->lsc_cache_max) {
		buffer->error = 1;
		return 0U;
	}

	/* Only a load or a store moves a transposed block. */
	if (message->transpose != 0U &&
	    message->opcode != XE_EU_LSC_OP_LOAD &&
	    message->opcode != XE_EU_LSC_OP_STORE) {
		buffer->error = 1;
		return 0U;
	}

	/* The element count has a code of its own. */
	error = xe_eu_lsc_vector_code(message->vector, &vector);
	if (error != 0) {
		buffer->error = 1;
		return 0U;
	}

	/* The lengths in registers; a length past its field poisons the buffer. */
	lengths = xe_eu_message_lengths(buffer, message->payload, message->reply);

	/* Packs the fields. */
	descriptor = lengths;
	descriptor |= message->opcode << XE_EU_LSC_OPCODE_SHIFT;
	descriptor |= message->addr_size << XE_EU_LSC_ADDR_SIZE_SHIFT;
	descriptor |= message->data_size << XE_EU_LSC_DATA_SIZE_SHIFT;
	descriptor |= vector << XE_EU_LSC_VECTOR_SHIFT;
	descriptor |= message->cache << buffer->target->lsc_cache_shift;
	descriptor |= message->addr_type << XE_EU_LSC_ADDR_TYPE_SHIFT;

	/* A transposed block says so. */
	if (message->transpose != 0U)
		descriptor |= XE_EU_LSC_TRANSPOSE;

	/* Succeeded: the descriptor of the message. */
	return descriptor;
}

/*
 * Packs the descriptor of an LSC fence: the thread's earlier memory
 * accesses are seen as far as `scope` says, with the cache flush `flush`
 * (XE_EU_LSC_FENCE_* and XE_EU_LSC_FLUSH_*).
 *
 * A scope or a flush type outside its encoding poisons the buffer; the
 * descriptor returned then is zero.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h
 * (lsc_fence_msg_desc, brw_message_desc).
 */
uint32_t
drv_xe_eu_lsc_fence_desc(
	struct xe_eu_buf *buffer,
	uint32_t scope,
	uint32_t flush,
	uint32_t payload,
	uint32_t reply)
{
	uint32_t descriptor;
	uint32_t lengths;

	/* The scope and the flush type each fit their field. */
	if (scope > XE_EU_LSC_FENCE_SCOPE_MAX || flush > XE_EU_LSC_FLUSH_MAX) {
		buffer->error = 1;
		return 0U;
	}

	/* The lengths in registers; a length past its field poisons the buffer. */
	lengths = xe_eu_message_lengths(buffer, payload, reply);

	/* Packs a fence of a flat 32-bit address message. */
	descriptor = lengths;
	descriptor |= XE_EU_LSC_OP_FENCE << XE_EU_LSC_OPCODE_SHIFT;
	descriptor |= XE_EU_LSC_ADDR_A32 << XE_EU_LSC_ADDR_SIZE_SHIFT;
	descriptor |= scope << XE_EU_LSC_FENCE_SCOPE_SHIFT;
	descriptor |= flush << XE_EU_LSC_FENCE_FLUSH_SHIFT;
	descriptor |= XE_EU_LSC_ADDR_FLAT << XE_EU_LSC_ADDR_TYPE_SHIFT;

	/* Succeeded: the descriptor of the fence. */
	return descriptor;
}

/*
 * Encodes a sync of function `function` (XE_EU_SYNC_*) with no dependency:
 * sync.bar waits until the thread's workgroup barrier message is answered,
 * sync.allwr until every write the thread sent is done.  Any other function
 * poisons the buffer.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_generator.cpp
 * (generate_barrier).
 */
void
drv_xe_eu_sync_function(
	struct xe_eu_buf *buffer,
	uint32_t function)
{
	uint32_t *inst;

	/* Only the barrier and the all-writes wait are asked for. */
	if (function != XE_EU_SYNC_BAR && function != XE_EU_SYNC_ALLWR) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes a SIMD1 sync of the function, outside the channel mask, with no scoreboard dependency. */
	xe_eu_set(inst, XE2_EU_OPCODE_HI, XE2_EU_OPCODE_LO, XE_EU_OP_SYNC);
	xe_eu_set(inst, XE2_EU_COND_MODIFIER_HI, XE2_EU_COND_MODIFIER_LO, function);
	xe_eu_field(inst, buffer->format->exec_size, XE_EU_EXEC_SIZE_1);
	xe_eu_bit(inst, XE2_EU_NO_MASK_BIT, 1U);
}

/*
 * Encodes a no-op.
 */
void
drv_xe_eu_nop(
	struct xe_eu_buf *buffer)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Only the opcode is set; the no-op carries no scoreboard annotation. */
	xe_eu_set(inst, XE2_EU_OPCODE_HI, XE2_EU_OPCODE_LO, XE_EU_OP_NOP);
}

/*
 * Returns the index of the instruction encoded next.
 *
 * A loop remembers it at its start, for the WHILE at its end to jump back
 * to.
 */
uint32_t
drv_xe_eu_position(
	const struct xe_eu_buf *buffer)
{
	/* Four words to an instruction. */
	return (uint32_t)(buffer->count / XE_EU_DWORDS);
}

/*
 * Encodes the WHILE that ends a loop: the channels whose bit of `flag` is
 * set jump back to instruction `target`, the others wait after the WHILE
 * until the loop ends.
 *
 * The form is a null signed-integer destination on the dispatch's channels,
 * the jump in bytes from the WHILE to the target in the JIP.  A target at or
 * after the WHILE, or a poisoned buffer, encodes nothing.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c
 * (brw_WHILE).
 */
void
drv_xe_eu_while(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag,
	uint32_t target)
{
	struct xe_eu_reg null;
	uint32_t *inst;
	uint32_t here;
	int32_t jump;

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return;
	}

	/* A loop jumps back to an instruction before its end. */
	here = drv_xe_eu_position(buffer);
	if (target >= here) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* The jump, in bytes, back from the WHILE to the first instruction of the loop. */
	jump = -(int32_t)((here - target) * XE_EU_DWORDS * 4U);

	/* Encodes an in-order WHILE predicated on the flag, its null destination and its jump. */
	xe_eu_common(buffer, inst, XE_EU_OP_WHILE, XE_EU_IN_ORDER);
	xe_eu_predicate(buffer, inst, flag);
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	xe_eu_dst(buffer, inst, null);
	xe_eu_branch_target(inst, 0);
	xe_eu_set(inst, XE2_EU_JIP_HI, XE2_EU_JIP_LO, (uint32_t)jump);
}

/*
 * Encodes an IF on `flag`: the channels whose bit of the flag is clear stop
 * running until the matching ENDIF, and when no channel is left the thread
 * jumps to the ENDIF.  Returns the IF's position; its targets are written by
 * drv_xe_eu_patch_if() once the ENDIF is placed.
 *
 * The form is a null signed-integer destination on the dispatch's channels
 * under the execution mask, the JIP and the UIP immediate.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c (brw_IF).
 */
uint32_t
drv_xe_eu_if(
	struct xe_eu_buf *buffer,
	enum xe_eu_flag flag)
{
	struct xe_eu_reg null;
	uint32_t *inst;
	uint32_t here;

	/* The IF's position, which the patch names it by. */
	here = drv_xe_eu_position(buffer);

	/* A flag outside the two flag registers is refused. */
	if (flag >= XE_EU_FLAG_COUNT) {
		buffer->error = 1;
		return here;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return here;

	/* Encodes an in-order IF predicated on the flag, with a null destination. */
	xe_eu_common(buffer, inst, XE_EU_OP_IF, XE_EU_IN_ORDER);
	xe_eu_predicate(buffer, inst, flag);
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	xe_eu_dst(buffer, inst, null);

	/* Both targets are immediates, zero until the ENDIF is placed. */
	xe_eu_branch_target(inst, 1);

	/* Succeeded: the IF waits for its targets. */
	return here;
}

/*
 * Encodes the ENDIF of an IF: the channels the IF stopped run again.
 * Returns its position.  Its JIP -- where the thread goes when no channel is
 * left after it -- is the next instruction until drv_xe_eu_patch_endif()
 * points it at the end of an enclosing loop.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c
 * (brw_set_uip_jip).
 */
uint32_t
drv_xe_eu_endif(
	struct xe_eu_buf *buffer)
{
	uint32_t *inst;
	uint32_t here;

	/* The ENDIF's position, which the patches name it by. */
	here = drv_xe_eu_position(buffer);

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return here;

	/*
	 * Encodes an in-order ENDIF whose JIP is the next instruction, in bytes;
	 * the JIP is a signed-integer immediate source 0 (the immediate's
	 * value is the JIP's word, set after it).
	 */
	xe_eu_common(buffer, inst, XE_EU_OP_ENDIF, XE_EU_IN_ORDER);
	xe_eu_source(buffer, inst, &buffer->format->src0, drv_xe_eu_imm_d(0U));
	xe_eu_set(inst, XE2_EU_JIP_HI, XE2_EU_JIP_LO, XE_EU_DWORDS * 4U);

	/* Succeeded: the ENDIF is placed. */
	return here;
}

/*
 * Points an IF's JIP and UIP at its ENDIF, for an IF without an ELSE.
 * Positions outside what the buffer holds poison it.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_emit.c
 * (patch_IF_ELSE).
 */
void
drv_xe_eu_patch_if(
	struct xe_eu_buf *buffer,
	uint32_t if_position,
	uint32_t endif_position)
{
	uint32_t *inst;
	uint32_t jump;
	uint32_t end;

	/* A poisoned buffer encoded neither instruction. */
	if (buffer->error != 0)
		return;

	/* The ENDIF comes after its IF, and both are in the buffer. */
	end = drv_xe_eu_position(buffer);
	if (endif_position <= if_position || endif_position >= end) {
		buffer->error = 1;
		return;
	}

	/* Both targets are the ENDIF, in bytes from the IF. */
	inst = buffer->words + (size_t)if_position * XE_EU_DWORDS;
	jump = (endif_position - if_position) * XE_EU_DWORDS * 4U;
	xe_eu_set(inst, XE2_EU_JIP_HI, XE2_EU_JIP_LO, jump);
	xe_eu_set(inst, XE2_EU_UIP_HI, XE2_EU_UIP_LO, jump);
}

/*
 * Points an ENDIF's JIP at `target`, the WHILE of the loop it is inside.
 * Positions outside what the buffer holds poison it.
 */
void
drv_xe_eu_patch_endif(
	struct xe_eu_buf *buffer,
	uint32_t endif_position,
	uint32_t target)
{
	uint32_t *inst;
	uint32_t end;

	/* A poisoned buffer encoded neither instruction. */
	if (buffer->error != 0)
		return;

	/* The target comes after the ENDIF, and both are in the buffer. */
	end = drv_xe_eu_position(buffer);
	if (target <= endif_position || target >= end) {
		buffer->error = 1;
		return;
	}

	/* The JIP, in bytes from the ENDIF. */
	inst = buffer->words + (size_t)endif_position * XE_EU_DWORDS;
	xe_eu_set(inst, XE2_EU_JIP_HI, XE2_EU_JIP_LO, (target - endif_position) * XE_EU_DWORDS * 4U);
}

/* Names a general register operand: one element of `type` to a channel, read whole. */
static struct xe_eu_reg
xe_eu_grf_typed(
	uint32_t nr,
	uint32_t type)
{
	struct xe_eu_reg reg;

	/* Names the register and the type its channels are read as. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_GRF;
	reg.nr = nr;
	reg.type = type;

	/* The region <8;8,1>: consecutive elements, however many channels run. */
	reg.vstride = XE_EU_VSTRIDE_8;
	reg.width = XE_EU_WIDTH_8;
	reg.hstride = XE_EU_HSTRIDE_1;

	/* Succeeded: the operand reads consecutive elements from the register's start. */
	return reg;
}

/* Names a flag subregister as a 16-bit operand of the architecture file. */
static struct xe_eu_reg
xe_eu_flag_operand(
	enum xe_eu_flag flag)
{
	struct xe_eu_reg reg;

	/* f0.0, f0.1, f1.0, f1.1: the register is the high bit, the word in it the low one. */
	kern_memset(&reg, 0, sizeof(reg));
	reg.file = XE_EU_FILE_ARF;
	reg.nr = XE_EU_ARF_FLAG + (uint32_t)flag / 2U;
	reg.subnr = ((uint32_t)flag % 2U) * 2U;
	reg.type = XE_EU_TYPE_UW;

	/* Succeeded: the operand names the sixteen bits of the subregister. */
	return reg;
}

/* Reserves and zeroes one instruction, returning its four words. */
static uint32_t *
xe_eu_reserve(
	struct xe_eu_buf *buffer)
{
	uint32_t *grown;
	uint32_t *inst;
	size_t capacity;

	/* A prior error stops further encoding. */
	if (buffer->error != 0)
		return NULL;

	/* The buffer doubles geometrically to amortize the growth. */
	if (buffer->count + XE_EU_DWORDS > buffer->capacity) {
		/* The first growth takes the first capacity; each later one doubles. */
		if (buffer->capacity == 0U) {
			capacity = XE_EU_FIRST_CAPACITY;
		} else {
			capacity = buffer->capacity * 2U;
		}

		/* Allocates the larger storage; a failure poisons the buffer. */
		grown = kern_calloc(capacity, sizeof(uint32_t));
		if (grown == NULL) {
			buffer->error = 1;
			return NULL;
		}

		/* Moves the instructions encoded so far into the larger storage. */
		if (buffer->words != NULL) {
			kern_memcpy(grown, buffer->words, buffer->count * sizeof(uint32_t));
			kern_free(buffer->words);
		}

		/* Publishes the larger storage. */
		buffer->words = grown;
		buffer->capacity = capacity;
	}

	/* The new instruction starts zeroed so only set fields carry bits. */
	inst = &buffer->words[buffer->count];
	kern_memset(inst, 0, XE_EU_DWORDS * sizeof(uint32_t));
	buffer->count += XE_EU_DWORDS;

	/* Succeeded: the caller fills the four words. */
	return inst;
}

/*
 * Sets the control fields every instruction carries: the opcode, the
 * dispatch's execution size and the scoreboard annotation.  `order` is
 * XE_EU_IN_ORDER or XE_EU_OUT_OF_ORDER (a SEND, or on a target whose math is
 * out of order a MATH, which names itself with the token).
 */
static void
xe_eu_common(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	uint32_t opcode,
	int order)
{
	const struct xe_eu_format *format;
	uint32_t swsb;

	/* The layout the buffer encodes in. */
	format = buffer->format;

	/* Encodes the opcode and the dispatch's execution size. */
	xe_eu_set(inst, XE2_EU_OPCODE_HI, XE2_EU_OPCODE_LO, opcode);
	xe_eu_field(inst, format->exec_size, format->dispatch_exec_size);

	/*
	 * Waits for the previous in-order instruction on every pipe; the first
	 * one has nothing before it.  An out-of-order instruction also names
	 * itself with the token.  A target that cannot put a register distance
	 * beside the token gets the token alone: the caller has put the wait
	 * for the in-order instructions in a sync.nop before the instruction.
	 */
	if (order == XE_EU_OUT_OF_ORDER &&
	    buffer->in_order != 0U &&
	    buffer->target->send_regdist_with_token != 0U) {
		swsb = format->swsb_regdist_set | (1U << format->swsb_regdist_shift) | XE_EU_TOKEN;
	} else if (order == XE_EU_OUT_OF_ORDER) {
		swsb = format->swsb_token_set | XE_EU_TOKEN;
	} else if (buffer->in_order != 0U) {
		swsb = format->swsb_pipe_all | 1U;
	} else {
		swsb = 0U;
	}

	/* Encodes the scoreboard annotation. */
	xe_eu_field(inst, format->swsb, swsb);

	/*
	 * The in-order count is what the next instruction's register distance
	 * counts back over; only an in-order instruction moves it.
	 */
	if (order == XE_EU_IN_ORDER)
		buffer->in_order++;
}

/*
 * Narrows an instruction to the channels `scope` names: the dispatch under
 * the execution mask (what xe_eu_common() encoded), all of its channels
 * outside it, the first channel outside it, or four channels outside it.
 */
static void
xe_eu_scope(
	const struct xe_eu_buf *buffer,
	uint32_t *inst,
	int scope)
{
	/* The masked form is what the common fields already say. */
	if (scope == XE_EU_SCOPE_MASKED)
		return;

	/* A scalar instruction runs one channel, a quad four. */
	if (scope == XE_EU_SCOPE_SCALAR)
		xe_eu_field(inst, buffer->format->exec_size, XE_EU_EXEC_SIZE_1);
	if (scope == XE_EU_SCOPE_FOUR)
		xe_eu_field(inst, buffer->format->exec_size, XE_EU_EXEC_SIZE_4);

	/* Every other form ignores the execution mask. */
	xe_eu_bit(inst, XE2_EU_NO_MASK_BIT, 1U);
}

/* Names the flag subregister an instruction's conditional modifier writes or its predicate reads. */
static void
xe_eu_flag(
	const struct xe_eu_buf *buffer,
	uint32_t *inst,
	enum xe_eu_flag flag)
{
	/* f0.0, f0.1, f1.0, f1.1: the register is the high bit, the subregister the low one. */
	xe_eu_field(inst, buffer->format->flag_reg, (uint32_t)flag >> 1);
	xe_eu_bit(inst, buffer->format->flag_subreg_bit, (uint32_t)flag & 1U);
}

/* Runs an instruction only on the channels whose bit of `flag` is set. */
static void
xe_eu_predicate(
	const struct xe_eu_buf *buffer,
	uint32_t *inst,
	enum xe_eu_flag flag)
{
	/* Names the flag and reads it as the plain predicate. */
	xe_eu_flag(buffer, inst, flag);
	xe_eu_field(inst, buffer->format->pred_control, XE_EU_PREDICATE_NORMAL);
}

/*
 * Encodes a two-source instruction on the channels `scope` names,
 * predicated on `flag` when `predicated` is nonzero (see drv_xe_eu_alu2()).
 */
static void
xe_eu_alu2_common(
	struct xe_eu_buf *buffer,
	int predicated,
	enum xe_eu_flag flag,
	int scope,
	enum xe_eu_alu op,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1)
{
	uint32_t *inst;
	uint32_t opcode;

	/* Picks the hardware opcode; a subtraction is refused. */
	if (op == XE_EU_ADD) {
		opcode = XE_EU_OP_ADD;
	} else if (op == XE_EU_MUL) {
		opcode = XE_EU_OP_MUL;
	} else if (op == XE_EU_AND) {
		opcode = XE_EU_OP_AND;
	} else if (op == XE_EU_OR) {
		opcode = XE_EU_OP_OR;
	} else if (op == XE_EU_XOR) {
		opcode = XE_EU_OP_XOR;
	} else if (op == XE_EU_SHL) {
		opcode = XE_EU_OP_SHL;
	} else if (op == XE_EU_SHR) {
		opcode = XE_EU_OP_SHR;
	} else if (op == XE_EU_ASR) {
		opcode = XE_EU_OP_ASR;
	} else {
		buffer->error = 1;
		return;
	}

	/* The hardware has one immediate slot, and it belongs to the second source. */
	if (src0.file == XE_EU_FILE_IMM) {
		buffer->error = 1;
		return;
	}

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes an in-order instruction on its channels and its three operands. */
	xe_eu_common(buffer, inst, opcode, XE_EU_IN_ORDER);
	xe_eu_scope(buffer, inst, scope);
	xe_eu_dst(buffer, inst, dst);
	xe_eu_source(buffer, inst, &buffer->format->src0, src0);
	xe_eu_source(buffer, inst, &buffer->format->src1, src1);

	/* A masked instruction runs only on the channels whose bit of the flag is set. */
	if (predicated != 0)
		xe_eu_predicate(buffer, inst, flag);
}

/*
 * Encodes a SEND or SENDC on the channels `scope` names, predicated on
 * `flag` when `predicated` is nonzero (see drv_xe_eu_send()).
 */
static void
xe_eu_send_common(
	struct xe_eu_buf *buffer,
	int predicated,
	enum xe_eu_flag flag,
	int scope,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	uint32_t sfid,
	uint32_t descriptor,
	uint32_t ex_descriptor,
	int conditional,
	int end_of_thread)
{
	uint32_t *inst;
	uint32_t opcode;

	/* The extended descriptor's low six bits have no place in the instruction. */
	if ((ex_descriptor & XE2_EU_SEND_EX_DESC_LOW_MASK) != 0U) {
		buffer->error = 1;
		return;
	}

	/* The shared-function field has four bits. */
	if (sfid > XE_EU_SFID_MAX) {
		buffer->error = 1;
		return;
	}

	/* A target whose message cannot carry a register distance waits for the in-order instructions first. */
	xe_eu_wait_in_order(buffer);

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* A render-target write is the conditional form of the message. */
	opcode = XE_EU_OP_SEND;
	if (conditional != 0)
		opcode = XE_EU_OP_SENDC;

	/* Encodes the control fields, the token, the channels and the shared function. */
	xe_eu_common(buffer, inst, opcode, XE_EU_OUT_OF_ORDER);
	xe_eu_scope(buffer, inst, scope);
	xe_eu_set(inst, XE2_EU_SEND_SFID_HI, XE2_EU_SEND_SFID_LO, sfid);

	/* A masked message goes only to the channels whose bit of the flag is set. */
	if (predicated != 0)
		xe_eu_predicate(buffer, inst, flag);

	/* Encodes the operands and the descriptors. */
	xe_eu_send_operands(buffer, inst, dst, src0, src1, descriptor, ex_descriptor);

	/* The message that ends the thread needs nothing after it. */
	if (end_of_thread != 0) {
		xe_eu_bit(inst, XE2_EU_SEND_EOT_BIT, 1U);
		return;
	}

	/* Waits until the message is done with its registers. */
	xe_eu_wait_for_message(buffer, dst);
}

/*
 * Encodes a SEND's operands -- a file bit and a register number, nothing
 * else -- and scatters its two descriptors as compiler/eu-encoding.h says.
 */
static void
xe_eu_send_operands(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	struct xe_eu_reg dst,
	struct xe_eu_reg src0,
	struct xe_eu_reg src1,
	uint32_t descriptor,
	uint32_t ex_descriptor)
{
	const struct xe_eu_format *format;

	/* The layout the buffer encodes in. */
	format = buffer->format;

	/* Encodes the operands: a file bit and a register number, nothing else. */
	xe_eu_bit(inst, format->dst.file_bit, xe_eu_file_bit(dst));
	xe_eu_reg_nr(buffer, inst, format->dst.reg_nr.high, format->dst.reg_nr.low, dst.nr);
	xe_eu_bit(inst, format->src0.file_bit, xe_eu_file_bit(src0));
	xe_eu_reg_nr(buffer, inst, format->src0.reg_nr.high, format->src0.reg_nr.low, src0.nr);
	xe_eu_bit(inst, format->src1.file_bit, xe_eu_file_bit(src1));
	xe_eu_reg_nr(buffer, inst, format->src1.reg_nr.high, format->src1.reg_nr.low, src1.nr);

	/* Scatters the message descriptor. */
	xe_eu_set(inst, XE2_EU_SEND_DESC_31_30_HI, XE2_EU_SEND_DESC_31_30_LO, descriptor >> 30);
	xe_eu_set(inst, XE2_EU_SEND_DESC_29_25_HI, XE2_EU_SEND_DESC_29_25_LO, descriptor >> 25);
	xe_eu_set(inst, XE2_EU_SEND_DESC_24_20_HI, XE2_EU_SEND_DESC_24_20_LO, descriptor >> 20);
	xe_eu_set(inst, XE2_EU_SEND_DESC_19_11_HI, XE2_EU_SEND_DESC_19_11_LO, descriptor >> 11);
	xe_eu_set(inst, XE2_EU_SEND_DESC_10_0_HI, XE2_EU_SEND_DESC_10_0_LO, descriptor);

	/* Scatters the extended descriptor the same way. */
	xe_eu_set(inst, XE2_EU_SEND_EX_DESC_31_28_HI, XE2_EU_SEND_EX_DESC_31_28_LO, ex_descriptor >> 28);
	xe_eu_set(inst, XE2_EU_SEND_EX_DESC_27_26_HI, XE2_EU_SEND_EX_DESC_27_26_LO, ex_descriptor >> 26);
	xe_eu_set(inst, XE2_EU_SEND_EX_DESC_25_24_HI, XE2_EU_SEND_EX_DESC_25_24_LO, ex_descriptor >> 24);
	xe_eu_set(inst, XE2_EU_SEND_EX_DESC_23_11_HI, XE2_EU_SEND_EX_DESC_23_11_LO, ex_descriptor >> 11);
	xe_eu_set(inst, XE2_EU_SEND_EX_DESC_10_6_HI, XE2_EU_SEND_EX_DESC_10_6_LO, ex_descriptor >> 6);
}

/*
 * Encodes a sync.nop: the front end waits here until the named dependency is
 * resolved.
 */
static void
xe_eu_sync(
	struct xe_eu_buf *buffer,
	uint32_t swsb)
{
	uint32_t *inst;

	/* Reserves the instruction; a poisoned or full buffer takes nothing. */
	inst = xe_eu_reserve(buffer);
	if (inst == NULL)
		return;

	/* Encodes a SIMD1 sync with the dependency it waits on, outside the channel mask. */
	xe_eu_set(inst, XE2_EU_OPCODE_HI, XE2_EU_OPCODE_LO, XE_EU_OP_SYNC);
	xe_eu_field(inst, buffer->format->swsb, swsb);
	xe_eu_field(inst, buffer->format->exec_size, XE_EU_EXEC_SIZE_1);
	xe_eu_bit(inst, XE2_EU_NO_MASK_BIT, 1U);
}

/*
 * Encodes the wait that stands in front of a message on a target whose
 * messages cannot carry a register distance: a sync.nop that waits for the
 * previous in-order instruction on every pipe (A@1).
 *
 * It is put only when an in-order instruction has been encoded, the same
 * condition under which xe_eu_common() writes a register distance.  The
 * previous instruction being a sync does not matter: a sync that waits for a
 * token or for the writes in flight does not wait for the in-order pipes.
 * A target whose messages carry the distance itself gets nothing here.
 */
static void
xe_eu_wait_in_order(
	struct xe_eu_buf *buffer)
{
	/* The message carries its own register distance. */
	if (buffer->target->send_regdist_with_token != 0U)
		return;

	/* The first instructions of the kernel have no in-order instruction to wait for. */
	if (buffer->in_order == 0U)
		return;

	/* Waits for the previous in-order instruction on every pipe. */
	xe_eu_sync(buffer, buffer->format->swsb_pipe_all | 1U);
}

/*
 * Encodes the sync.nop that follows a message: it waits until the message,
 * named by the token, has written its destination `dst`, or, having none,
 * has read its sources, so token 0 is free for the next message.
 */
static void
xe_eu_wait_for_message(
	struct xe_eu_buf *buffer,
	struct xe_eu_reg dst)
{
	uint32_t swsb;

	/*
	 * A message with a destination is waited for until it has written it;
	 * one without, until it has read its sources.
	 */
	if (dst.file == XE_EU_FILE_GRF) {
		swsb = buffer->format->swsb_sync_dst | XE_EU_TOKEN;
	} else {
		swsb = buffer->format->swsb_sync_src | XE_EU_TOKEN;
	}

	/* Waits for the token. */
	xe_eu_sync(buffer, swsb);
}

/*
 * Finds the code of an LSC vector of `vector` elements; returns 0, or -1 for
 * a count without one.
 */
static int
xe_eu_lsc_vector_code(
	uint32_t vector,
	uint32_t *code)
{
	uint32_t index;

	/* Looks the count up among the eight. */
	for (index = 0U; index < XE_EU_LSC_VECTOR_CODES; index++) {
		if (xe_eu_lsc_vectors[index] == vector) {
			*code = index;
			return 0;
		}
	}

	/* No code says this count. */
	return -1;
}

/*
 * Returns the payload and reply lengths, in registers, placed in a message
 * descriptor.  A length past its field poisons the buffer and is dropped.
 */
static uint32_t
xe_eu_message_lengths(
	struct xe_eu_buf *buffer,
	uint32_t payload,
	uint32_t reply)
{
	/* Each length fits its field. */
	if (payload > XE_EU_DESC_MLEN_MAX || reply > XE_EU_DESC_RLEN_MAX) {
		buffer->error = 1;
		return 0U;
	}

	/* Succeeded: both lengths in their fields. */
	return (payload << XE_EU_DESC_MLEN_SHIFT) | (reply << XE_EU_DESC_RLEN_SHIFT);
}

/*
 * Checks that a MAD source is a float register read whole (<8;8,1>) or as
 * one replicated float (<0;1,0>), and gives its three-source vertical
 * stride (NULL for source two, which has none).  Returns 0, or -1 for a
 * source the layout cannot say.
 */
static int
xe_eu_mad_source(
	struct xe_eu_reg reg,
	uint32_t *vstride)
{
	/* A float register only. */
	if (reg.file != XE_EU_FILE_GRF || reg.type != XE_EU_TYPE_F)
		return -1;

	/* One float replicated. */
	if (reg.vstride == XE_EU_VSTRIDE_0 && reg.hstride == XE_EU_HSTRIDE_0) {
		if (vstride != NULL)
			*vstride = XE_EU_3SRC_VSTRIDE_0;
		return 0;
	}

	/* A whole register, one float to a channel. */
	if (reg.vstride == XE_EU_VSTRIDE_8 && reg.hstride == XE_EU_HSTRIDE_1 && reg.subnr == 0U) {
		if (vstride != NULL)
			*vstride = XE_EU_3SRC_VSTRIDE_8;
		return 0;
	}

	/* Succeeded: no other region. */
	return -1;
}

/*
 * Encodes a three-source operand's subregister, a byte offset, in bits
 * `high` down to `low`: shifted right by the layout's three-source shift
 * (Xe2 halves it, Gen12.5 keeps it whole).  An offset with bits the shift
 * drops, or one beyond the field, has no encoding and poisons the buffer.
 */
static void
xe_eu_mad_subreg(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	unsigned high,
	unsigned low,
	uint32_t subnr)
{
	uint32_t shift;
	uint32_t limit;

	/* The bits the field drops, and the first offset past what it can hold. */
	shift = buffer->format->three_src_subreg_shift;
	limit = 1U << (high - low + 1U + shift);

	/* The operand starts at a byte the layout can name. */
	if ((subnr & ((1U << shift) - 1U)) != 0U) {
		buffer->error = 1;
		return;
	}

	/* An offset past the register is refused. */
	if (subnr >= limit) {
		buffer->error = 1;
		return;
	}

	/* Encodes the offset in the layout's units. */
	xe_eu_set(inst, high, low, subnr >> shift);
}

/*
 * Marks a branch's targets as immediates: the JIP alone (`both` zero, a
 * WHILE) or the JIP and the UIP (an IF).  The caller writes the targets
 * afterwards.
 */
static void
xe_eu_branch_target(
	uint32_t *inst,
	int both)
{
	/* The JIP's source is an immediate. */
	xe_eu_bit(inst, XE2_EU_SRC0_IS_IMM_BIT, 1U);

	/* So is an IF's UIP source. */
	if (both != 0)
		xe_eu_bit(inst, XE2_EU_SRC1_IS_IMM_BIT, 1U);
}

/* Encodes a destination register. */
static void
xe_eu_dst(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	struct xe_eu_reg reg)
{
	const struct xe_eu_operand_layout *layout;
	uint32_t stride;
	uint32_t type;

	/* Where the destination's parts go, and the type it is written as. */
	layout = &buffer->format->dst;
	type = xe_eu_hw_type(buffer, reg.type);

	/*
	 * A destination is written with horizontal stride one, or two when it
	 * asks for it: the 16-bit halves of 32-bit channels, as a packed half
	 * float is written.
	 */
	stride = XE_EU_HSTRIDE_1;
	if (reg.hstride == XE_EU_HSTRIDE_2)
		stride = XE_EU_HSTRIDE_2;

	/* Encodes the file, the type, the stride, the subregister and the register. */
	xe_eu_bit(inst, layout->file_bit, xe_eu_file_bit(reg));
	xe_eu_field(inst, layout->type, type);
	xe_eu_field(inst, layout->hstride, stride);
	xe_eu_subreg(buffer, inst, layout, reg.subnr);
	xe_eu_reg_nr(buffer, inst, layout->reg_nr.high, layout->reg_nr.low, reg.nr);
}

/*
 * Encodes one source, a register or an immediate, in the fields `layout`
 * names.
 */
static void
xe_eu_source(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	const struct xe_eu_operand_layout *layout,
	struct xe_eu_reg reg)
{
	/* Encodes the type the source is read as. */
	xe_eu_field(inst, layout->type, xe_eu_hw_type(buffer, reg.type));

	/* An immediate says so with its own bit and carries its value in the last word. */
	if (reg.file == XE_EU_FILE_IMM) {
		xe_eu_bit(inst, layout->is_imm_bit, 1U);
		xe_eu_set(inst, XE2_EU_IMM32_HI, XE2_EU_IMM32_LO, reg.immediate);
		return;
	}

	/* Encodes the register, its region and its source modifiers. */
	xe_eu_bit(inst, layout->file_bit, xe_eu_file_bit(reg));
	xe_eu_reg_nr(buffer, inst, layout->reg_nr.high, layout->reg_nr.low, reg.nr);
	xe_eu_subreg(buffer, inst, layout, reg.subnr);
	xe_eu_field(inst, layout->hstride, reg.hstride);
	xe_eu_field(inst, layout->width, reg.width);
	xe_eu_field(inst, layout->vstride, reg.vstride);
	xe_eu_bit(inst, layout->negate_bit, reg.negate & 1U);
	xe_eu_bit(inst, layout->abs_bit, reg.absolute & 1U);
}

/*
 * Encodes an operand's subregister, a byte offset in the register: shifted
 * into its field, with the bits shifted out in the layout's low bit.  An
 * offset beyond the field, or one with low bits the layout has no place
 * for, poisons the buffer.
 */
static void
xe_eu_subreg(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	const struct xe_eu_operand_layout *layout,
	uint32_t subnr)
{
	uint32_t shift;
	uint32_t low;
	uint32_t limit;

	/* The bits the field drops, and the first offset past what it can hold. */
	shift = buffer->format->subreg_shift;
	low = subnr & ((1U << shift) - 1U);
	limit = 1U << (layout->subreg.high - layout->subreg.low + 1U + shift);

	/* An offset past the register is refused. */
	if (subnr >= limit) {
		buffer->error = 1;
		return;
	}

	/* The dropped bits go to the layout's low bit, or must be zero without one. */
	if (layout->subreg_low_bit != XE_EU_NO_BIT) {
		xe_eu_bit(inst, layout->subreg_low_bit, low);
	} else if (low != 0U) {
		buffer->error = 1;
		return;
	}

	/* Encodes the rest of the offset. */
	xe_eu_field(inst, layout->subreg, subnr >> shift);
}

/*
 * Encodes a register number in bits `high` down to `low`; one past the
 * field's eight bits poisons the buffer.
 */
static void
xe_eu_reg_nr(
	struct xe_eu_buf *buffer,
	uint32_t *inst,
	unsigned high,
	unsigned low,
	uint32_t nr)
{
	/* A register the field cannot name is refused. */
	if (nr > XE_EU_REG_NR_MAX) {
		buffer->error = 1;
		return;
	}

	/* Encodes the number. */
	xe_eu_set(inst, high, low, nr);
}

/*
 * Returns the hardware encoding of an operand type.  A name outside the
 * four-bit encoding poisons the buffer.
 */
static uint32_t
xe_eu_hw_type(
	struct xe_eu_buf *buffer,
	uint32_t type)
{
	/* A name outside the four-bit encoding is no type at all. */
	if (type > XE_EU_TYPE_MAX) {
		buffer->error = 1;
		return 0U;
	}

	/* Succeeded: the types are named in the hardware's own encoding. */
	return type;
}

/* Returns the hardware file bit of an operand: one for a general register, zero otherwise. */
static uint32_t
xe_eu_file_bit(
	struct xe_eu_reg reg)
{
	/* The hardware has one bit: general register or not. */
	if (reg.file == XE_EU_FILE_GRF)
		return 1U;

	/* Anything else (the null register, a flag) is the architecture file. */
	return 0U;
}

/* Writes value into one field of the instruction. */
static void
xe_eu_field(
	uint32_t *inst,
	struct xe_eu_field field,
	uint32_t value)
{
	/* The field's bits are its range in the instruction. */
	xe_eu_set(inst, field.high, field.low, value);
}

/* Writes value into the inclusive bit range [high:low] of the instruction. */
static void
xe_eu_set(
	uint32_t *inst,
	unsigned high,
	unsigned low,
	uint32_t value)
{
	unsigned position;

	/* Each bit of the value takes its place from the low end upward. */
	for (position = low; position <= high; position++)
		xe_eu_bit(inst, position, (value >> (position - low)) & 1U);
}

/* Sets or clears one bit of the 128-bit instruction. */
static void
xe_eu_bit(
	uint32_t *inst,
	unsigned position,
	uint32_t value)
{
	uint32_t mask;

	/* The instruction is four little-endian words; the bit selects one. */
	mask = 1U << (position % 32U);

	/* Sets or clears the bit as the value's low bit says. */
	if ((value & 1U) != 0U) {
		inst[position / 32U] |= mask;
	} else {
		inst[position / 32U] &= ~mask;
	}
}
