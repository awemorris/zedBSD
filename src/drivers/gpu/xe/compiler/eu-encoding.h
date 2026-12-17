/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 EU instruction encoding, field bit positions and values, for
 * compiler/eu.c.  A native instruction is four little-endian 32-bit words
 * (128 bits); ranges are HI, LO inclusive.
 *
 * XE2_ names a position or a value of the Xe2 layout (Lunar Lake); GEN125_
 * names one of the Gen12.5 layout (Meteor Lake, Arrow Lake) that differs from
 * Xe2's; XE_EU_ names a value the layouts of Gen12.5 and later share
 * (opcodes, types, regions, function selectors).  A field position that the
 * two layouts share keeps its XE2_ name, and the Gen12.5 layout uses it
 * from there.
 */

#ifndef DRIVERS_GPU_XE_COMPILER_EU_ENCODING_H
#define DRIVERS_GPU_XE_COMPILER_EU_ENCODING_H

/* The length of one native instruction, in 32-bit words. */
#define XE_EU_DWORDS			4U

/*
 * Control fields.  The conditional modifier shares bits 95:92 with the math
 * function and the sync function: a math or sync instruction has no
 * conditional modifier.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 20+
 * positions of exec_size, qtr_control, pred_control, flag_reg_nr,
 * flag_subreg_nr and swsb; the 12+ positions, which Xe2 keeps, of
 * hw_opcode, mask_control, saturate, pred_inv, cond_modifier and
 * math_function).
 */
#define XE2_EU_OPCODE_HI		6
#define XE2_EU_OPCODE_LO		0
#define XE2_EU_SWSB_HI			17
#define XE2_EU_SWSB_LO			8
#define XE2_EU_EXEC_SIZE_HI		20
#define XE2_EU_EXEC_SIZE_LO		18
#define XE2_EU_FLAG_SUBREG_NR_BIT	21
#define XE2_EU_FLAG_REG_NR_HI		23
#define XE2_EU_FLAG_REG_NR_LO		22
#define XE2_EU_QTR_CONTROL_HI		25
#define XE2_EU_QTR_CONTROL_LO		24
#define XE2_EU_PRED_CONTROL_HI		27
#define XE2_EU_PRED_CONTROL_LO		26
#define XE2_EU_PRED_INV_BIT		28
#define XE2_EU_NO_MASK_BIT		31
#define XE2_EU_SATURATE_BIT		34
#define XE2_EU_COND_MODIFIER_HI		95
#define XE2_EU_COND_MODIFIER_LO		92
#define XE2_EU_MATH_FUNCTION_HI		95
#define XE2_EU_MATH_FUNCTION_LO		92

/*
 * The control fields of Gen12.5 that sit elsewhere than in Xe2.  The flag
 * register number is one bit (f0 or f1), the scoreboard annotation is eight
 * bits, and the quarter and nibble controls (21:20 and 19) stay zero in a
 * SIMD8 kernel.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of exec_size, flag_reg_nr, flag_subreg_nr, pred_control and
 * swsb).
 */
#define GEN125_EU_SWSB_HI		15
#define GEN125_EU_SWSB_LO		8
#define GEN125_EU_EXEC_SIZE_HI		18
#define GEN125_EU_EXEC_SIZE_LO		16
#define GEN125_EU_FLAG_SUBREG_NR_BIT	22
#define GEN125_EU_FLAG_REG_NR_HI	23
#define GEN125_EU_FLAG_REG_NR_LO	23
#define GEN125_EU_PRED_CONTROL_HI	27
#define GEN125_EU_PRED_CONTROL_LO	24

/*
 * Destination (direct).  The subregister is a byte offset in the 64-byte
 * register: its bits 5:1 sit in 55:51, its bit 0 in bit 33.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of dst_reg_hw_type, dst_hstride, dst_reg_file and
 * dst_da_reg_nr; the 20+ position of dst_da1_subreg_nr and its bit 0).
 */
#define XE2_EU_DST_SUBREG_LOW_BIT	33
#define XE2_EU_DST_REG_TYPE_HI		39
#define XE2_EU_DST_REG_TYPE_LO		36
#define XE2_EU_DST_HSTRIDE_HI		49
#define XE2_EU_DST_HSTRIDE_LO		48
#define XE2_EU_DST_REG_FILE_BIT		50
#define XE2_EU_DST_SUBREG_HI		55
#define XE2_EU_DST_SUBREG_LO		51
#define XE2_EU_DST_REG_NR_HI		63
#define XE2_EU_DST_REG_NR_LO		56

/*
 * Gen12.5's destination subregister: the byte offset in the 32-byte
 * register, whole, in five bits.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * position of dst_da1_subreg_nr).
 */
#define GEN125_EU_DST_SUBREG_HI		55
#define GEN125_EU_DST_SUBREG_LO		51

/*
 * Source 0.  An immediate is said by its own bit, and the operand fields
 * then stay clear.  The vertical stride has three bits (86:84); bit 87 is
 * the subregister's bit 0, whose bits 5:1 sit in 71:67.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of src0_reg_hw_type, src0_abs, src0_negate, src0_is_imm,
 * src0_hstride, src0_reg_file, src0_da_reg_nr and src0_width; the 20+
 * positions of src0_da1_subreg_nr and src0_vstride).
 */
#define XE2_EU_SRC0_REG_TYPE_HI		43
#define XE2_EU_SRC0_REG_TYPE_LO		40
#define XE2_EU_SRC0_ABS_BIT		44
#define XE2_EU_SRC0_NEGATE_BIT		45
#define XE2_EU_SRC0_IS_IMM_BIT		46
#define XE2_EU_SRC0_HSTRIDE_HI		65
#define XE2_EU_SRC0_HSTRIDE_LO		64
#define XE2_EU_SRC0_REG_FILE_BIT	66
#define XE2_EU_SRC0_SUBREG_HI		71
#define XE2_EU_SRC0_SUBREG_LO		67
#define XE2_EU_SRC0_REG_NR_HI		79
#define XE2_EU_SRC0_REG_NR_LO		72
#define XE2_EU_SRC0_WIDTH_HI		83
#define XE2_EU_SRC0_WIDTH_LO		81
#define XE2_EU_SRC0_VSTRIDE_HI		86
#define XE2_EU_SRC0_VSTRIDE_LO		84
#define XE2_EU_SRC0_SUBREG_LOW_BIT	87

/*
 * Gen12.5's source 0: the subregister is the whole byte offset in 71:67,
 * and the vertical stride has four bits (87:84).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of src0_da1_subreg_nr and src0_vstride).
 */
#define GEN125_EU_SRC0_SUBREG_HI	71
#define GEN125_EU_SRC0_SUBREG_LO	67
#define GEN125_EU_SRC0_VSTRIDE_HI	87
#define GEN125_EU_SRC0_VSTRIDE_LO	84

/*
 * Source 1.  The vertical stride has three bits (118:116); the subregister
 * has no bit 0, so source 1 starts at an even byte.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of src1_is_imm, src1_reg_hw_type, src1_hstride, src1_reg_file,
 * src1_da_reg_nr, src1_width, src1_abs and src1_negate; the 20+ positions
 * of src1_da1_subreg_nr and src1_vstride).
 */
#define XE2_EU_SRC1_IS_IMM_BIT		47
#define XE2_EU_SRC1_REG_TYPE_HI		91
#define XE2_EU_SRC1_REG_TYPE_LO		88
#define XE2_EU_SRC1_HSTRIDE_HI		97
#define XE2_EU_SRC1_HSTRIDE_LO		96
#define XE2_EU_SRC1_REG_FILE_BIT	98
#define XE2_EU_SRC1_SUBREG_HI		103
#define XE2_EU_SRC1_SUBREG_LO		99
#define XE2_EU_SRC1_REG_NR_HI		111
#define XE2_EU_SRC1_REG_NR_LO		104
#define XE2_EU_SRC1_WIDTH_HI		115
#define XE2_EU_SRC1_WIDTH_LO		113
#define XE2_EU_SRC1_VSTRIDE_HI		118
#define XE2_EU_SRC1_VSTRIDE_LO		116
#define XE2_EU_SRC1_ABS_BIT		120
#define XE2_EU_SRC1_NEGATE_BIT		121

/*
 * Gen12.5's source 1: the subregister is the whole byte offset in 103:99
 * (an odd offset is allowed), and the vertical stride has four bits
 * (119:116).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * positions of src1_da1_subreg_nr and src1_vstride).
 */
#define GEN125_EU_SRC1_SUBREG_HI	103
#define GEN125_EU_SRC1_SUBREG_LO	99
#define GEN125_EU_SRC1_VSTRIDE_HI	119
#define GEN125_EU_SRC1_VSTRIDE_LO	116

/*
 * A 32-bit immediate occupies the last word.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (imm_ud,
 * 12+).
 */
#define XE2_EU_IMM32_HI			127
#define XE2_EU_IMM32_LO			96

/*
 * A branch's jump target (JIP): bytes from the branch instruction, in the
 * last word, with the src0 immediate bit set.  Its second target (an IF's
 * UIP) is in the third word, with the src1 immediate bit set.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (jip and
 * uip, 12+).
 */
#define XE2_EU_JIP_HI			127
#define XE2_EU_JIP_LO			96
#define XE2_EU_UIP_HI			95
#define XE2_EU_UIP_LO			64

/*
 * SEND / SENDC.  The operands carry a file bit and a register number and no
 * subregister, type or region; the two 32-bit descriptors are scattered:
 *   desc[31:30] -> 123:122   desc[29:25] -> 71:67   desc[24:20] -> 55:51
 *   desc[19:11] -> 121:113   desc[10:0]  -> 91:81
 *   ex_desc[31:28] -> 127:124  [27:26] -> 97:96  [25:24] -> 65:64
 *   ex_desc[23:11] -> 47:35    [10:6] -> 103:99 (the second payload's length)
 * The extended descriptor's bits 5:0 have no place.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the 12+
 * send descriptor, extended descriptor, eot and send operand fields, which
 * Xe2 keeps).
 */
#define XE2_EU_SEND_EOT_BIT		34
#define XE2_EU_SEND_SFID_HI		95
#define XE2_EU_SEND_SFID_LO		92
#define XE2_EU_SEND_DESC_31_30_HI	123
#define XE2_EU_SEND_DESC_31_30_LO	122
#define XE2_EU_SEND_DESC_29_25_HI	71
#define XE2_EU_SEND_DESC_29_25_LO	67
#define XE2_EU_SEND_DESC_24_20_HI	55
#define XE2_EU_SEND_DESC_24_20_LO	51
#define XE2_EU_SEND_DESC_19_11_HI	121
#define XE2_EU_SEND_DESC_19_11_LO	113
#define XE2_EU_SEND_DESC_10_0_HI	91
#define XE2_EU_SEND_DESC_10_0_LO	81
#define XE2_EU_SEND_EX_DESC_31_28_HI	127
#define XE2_EU_SEND_EX_DESC_31_28_LO	124
#define XE2_EU_SEND_EX_DESC_27_26_HI	97
#define XE2_EU_SEND_EX_DESC_27_26_LO	96
#define XE2_EU_SEND_EX_DESC_25_24_HI	65
#define XE2_EU_SEND_EX_DESC_25_24_LO	64
#define XE2_EU_SEND_EX_DESC_23_11_HI	47
#define XE2_EU_SEND_EX_DESC_23_11_LO	35
#define XE2_EU_SEND_EX_DESC_10_6_HI	103
#define XE2_EU_SEND_EX_DESC_10_6_LO	99
#define XE2_EU_SEND_EX_DESC_LOW_MASK	0x3fU

/*
 * The three-source (align1) layout, the one MAD takes: each field's highest
 * and lowest bit.  A source's subregister holds the byte offset in Gen12.5
 * and drops its bit 0 in Xe2 (the source starts at an even byte); the bit
 * positions are the same.  A vertical stride is split over two bits (0, 1, 4 or 8
 * elements as 0..3, the high bit first); source two has only a horizontal
 * stride.  The type is the low three bits of the operand's size and sign (F
 * is 2) with the execution type 1 for float.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the
 * three-source align1 fields, 12+, and the 20+ subregisters, which halve),
 * brw_reg_type.c (brw_type_encode_for_3src), brw_eu_emit.c
 * (to_3src_align1_vstride, to_3src_align1_hstride).
 */
#define XE2_EU_3SRC_DST_REG_NR_HI	63U
#define XE2_EU_3SRC_DST_REG_NR_LO	56U
#define XE2_EU_3SRC_DST_FILE_BIT	50U
#define XE2_EU_3SRC_DST_TYPE_HI		38U
#define XE2_EU_3SRC_DST_TYPE_LO		36U
#define XE2_EU_3SRC_EXEC_FLOAT_BIT	39U
#define XE2_EU_3SRC_SRC0_REG_NR_HI	79U
#define XE2_EU_3SRC_SRC0_REG_NR_LO	72U
#define XE2_EU_3SRC_SRC0_SUBREG_HI	71U
#define XE2_EU_3SRC_SRC0_SUBREG_LO	67U
#define XE2_EU_3SRC_SRC0_FILE_BIT	66U
#define XE2_EU_3SRC_SRC0_HSTRIDE_HI	65U
#define XE2_EU_3SRC_SRC0_HSTRIDE_LO	64U
#define XE2_EU_3SRC_SRC0_VSTRIDE_HIGH_BIT 43U
#define XE2_EU_3SRC_SRC0_VSTRIDE_LOW_BIT 35U
#define XE2_EU_3SRC_SRC0_TYPE_HI	42U
#define XE2_EU_3SRC_SRC0_TYPE_LO	40U
#define XE2_EU_3SRC_SRC0_NEGATE_BIT	45U
#define XE2_EU_3SRC_SRC0_ABS_BIT	44U
#define XE2_EU_3SRC_SRC1_REG_NR_HI	111U
#define XE2_EU_3SRC_SRC1_REG_NR_LO	104U
#define XE2_EU_3SRC_SRC1_SUBREG_HI	103U
#define XE2_EU_3SRC_SRC1_SUBREG_LO	99U
#define XE2_EU_3SRC_SRC1_FILE_BIT	98U
#define XE2_EU_3SRC_SRC1_HSTRIDE_HI	97U
#define XE2_EU_3SRC_SRC1_HSTRIDE_LO	96U
#define XE2_EU_3SRC_SRC1_VSTRIDE_HIGH_BIT 91U
#define XE2_EU_3SRC_SRC1_VSTRIDE_LOW_BIT 83U
#define XE2_EU_3SRC_SRC1_TYPE_HI	90U
#define XE2_EU_3SRC_SRC1_TYPE_LO	88U
#define XE2_EU_3SRC_SRC1_NEGATE_BIT	87U
#define XE2_EU_3SRC_SRC1_ABS_BIT	86U
#define XE2_EU_3SRC_SRC2_REG_NR_HI	127U
#define XE2_EU_3SRC_SRC2_REG_NR_LO	120U
#define XE2_EU_3SRC_SRC2_SUBREG_HI	119U
#define XE2_EU_3SRC_SRC2_SUBREG_LO	115U
#define XE2_EU_3SRC_SRC2_FILE_BIT	114U
#define XE2_EU_3SRC_SRC2_HSTRIDE_HI	113U
#define XE2_EU_3SRC_SRC2_HSTRIDE_LO	112U
#define XE2_EU_3SRC_SRC2_TYPE_HI	82U
#define XE2_EU_3SRC_SRC2_TYPE_LO	80U
#define XE2_EU_3SRC_SRC2_NEGATE_BIT	85U
#define XE2_EU_3SRC_SRC2_ABS_BIT	84U
#define XE_EU_3SRC_TYPE_F		2U
#define XE_EU_3SRC_VSTRIDE_0		0U
#define XE_EU_3SRC_VSTRIDE_8		3U

/*
 * Hardware opcodes.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.c (the hardware
 * opcodes of the opcode_descs table, 12+).
 */
#define XE_EU_OP_SYNC			1U
#define XE_EU_OP_IF			34U
#define XE_EU_OP_ENDIF			37U
#define XE_EU_OP_WHILE			39U
#define XE_EU_OP_SEND			49U
#define XE_EU_OP_SENDC			50U
#define XE_EU_OP_MATH			56U
#define XE_EU_OP_ADD			64U
#define XE_EU_OP_MUL			65U
#define XE_EU_OP_FRC			67U
#define XE_EU_OP_RNDD			69U
#define XE_EU_OP_RNDE			70U
#define XE_EU_OP_RNDZ			71U
#define XE_EU_OP_MAD			91U
#define XE_EU_OP_NOP			96U
#define XE_EU_OP_MOV			97U
#define XE_EU_OP_SEL			98U
#define XE_EU_OP_NOT			100U
#define XE_EU_OP_AND			101U
#define XE_EU_OP_OR			102U
#define XE_EU_OP_XOR			103U
#define XE_EU_OP_SHR			104U
#define XE_EU_OP_SHL			105U
#define XE_EU_OP_ASR			108U
#define XE_EU_OP_CMP			112U

/*
 * Conditional modifiers: what a CMP tests, or which source a SEL keeps.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * brw_conditional_mod).
 */
#define XE_EU_CMOD_Z			1U
#define XE_EU_CMOD_NZ			2U
#define XE_EU_CMOD_G			3U
#define XE_EU_CMOD_GE			4U
#define XE_EU_CMOD_L			5U
#define XE_EU_CMOD_LE			6U

/*
 * The predicate that enables a channel whose bit in the named flag
 * subregister is set.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_PREDICATE_NORMAL).
 */
#define XE_EU_PREDICATE_NORMAL		1U

/*
 * The architecture register numbers of the null register and of flag
 * register f0 (f1 is the next one).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_ARF_NULL, BRW_ARF_FLAG).
 */
#define XE_EU_ARF_NULL			0x00U
#define XE_EU_ARF_FLAG			0x30U

/*
 * Register files as compiler/eu.c names them; the hardware has one bit (GRF
 * or not) and the immediate bit.
 */
#define XE_EU_FILE_ARF			0U
#define XE_EU_FILE_GRF			1U
#define XE_EU_FILE_IMM			3U

/*
 * Register / immediate types: [float 8 | signed 4 | log2(bytes)].  An
 * immediate of eight signed 4-bit integers (V) is the signed byte encoding
 * with the vector immediate's size bits cleared; HF is the 16-bit float.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_reg_type.c
 * (brw_type_encode, 12+).
 */
#define XE_EU_TYPE_UB			0U
#define XE_EU_TYPE_UW			1U
#define XE_EU_TYPE_UD			2U
#define XE_EU_TYPE_V			4U
#define XE_EU_TYPE_W			5U
#define XE_EU_TYPE_D			6U
#define XE_EU_TYPE_HF			9U
#define XE_EU_TYPE_F			10U

/* The largest type encoding: four bits. */
#define XE_EU_TYPE_MAX			15U

/*
 * Exec size: log2 of the channel count.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_EXECUTE_*).
 */
#define XE_EU_EXEC_SIZE_1		0U
#define XE_EU_EXEC_SIZE_4		2U
#define XE_EU_EXEC_SIZE_8		3U
#define XE_EU_EXEC_SIZE_16		4U
#define XE_EU_EXEC_SIZE_32		5U

/*
 * Regions.  hstride 0,1,2,4 -> 0..3; width 1,2,4,8,16 -> 0..4; vstride
 * 0,1,2,4,8,16,32 -> 0..6.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_HORIZONTAL_STRIDE_*, BRW_WIDTH_*, BRW_VERTICAL_STRIDE_*).
 */
#define XE_EU_HSTRIDE_0			0U
#define XE_EU_HSTRIDE_1			1U
#define XE_EU_HSTRIDE_2			2U
#define XE_EU_HSTRIDE_4			3U
#define XE_EU_WIDTH_1			0U
#define XE_EU_WIDTH_2			1U
#define XE_EU_WIDTH_4			2U
#define XE_EU_WIDTH_8			3U
#define XE_EU_WIDTH_16			4U
#define XE_EU_VSTRIDE_0			0U
#define XE_EU_VSTRIDE_1			1U
#define XE_EU_VSTRIDE_2			2U
#define XE_EU_VSTRIDE_4			3U
#define XE_EU_VSTRIDE_8			4U
#define XE_EU_VSTRIDE_16		5U
#define XE_EU_VSTRIDE_32		6U

/*
 * Math function selectors.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_MATH_FUNCTION_*).
 */
#define XE_EU_MATH_SEL_INV		1U
#define XE_EU_MATH_SEL_LOG		2U
#define XE_EU_MATH_SEL_EXP		3U
#define XE_EU_MATH_SEL_SQRT		4U
#define XE_EU_MATH_SEL_RSQ		5U
#define XE_EU_MATH_SEL_SIN		6U
#define XE_EU_MATH_SEL_COS		7U
#define XE_EU_MATH_SEL_INT_QUOTIENT	12U
#define XE_EU_MATH_SEL_INT_REMAINDER	13U

/*
 * The sync functions: wait for nothing more than the instruction's
 * scoreboard dependency (sync.nop), for every write the thread sent
 * (sync.allwr), and for the thread's workgroup barrier (sync.bar).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * tgl_sync_function).
 */
#define XE_EU_SYNC_NOP			0U
#define XE_EU_SYNC_ALLWR		3U
#define XE_EU_SYNC_BAR			0x0eU

/*
 * The message descriptor: the payload and reply lengths in registers.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h
 * (brw_message_desc).
 */
#define XE_EU_DESC_MLEN_SHIFT		25
#define XE_EU_DESC_RLEN_SHIFT		20

/* The largest shared-function identifier the SEND encoding has room for. */
#define XE_EU_SFID_MAX			15U

/*
 * The software scoreboard annotation of Xe2 (ten bits):
 *   pipe | n             in order: wait for the n-th in-order instruction
 *                        before this one in the named pipe (0x08: every
 *                        pipe, written A@n); 0 waits for nothing
 *   0xc0 | id            an out-of-order instruction (a SEND) names itself
 *                        with token id (0..31)
 *   1 << 8 | n << 5 | id regdist n on every pipe, and token set id
 *   0x80 | id            sync on token id's destination (it has written it)
 *   0xa0 | id            sync on token id's sources (it has read them)
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (tgl_swsb_encode, 20+).
 */
#define XE2_EU_SWSB_PIPE_ALL		0x08U
#define XE2_EU_SWSB_TOKEN_SET		0xc0U
#define XE2_EU_SWSB_REGDIST_SET_ALL	0x100U
#define XE2_EU_SWSB_REGDIST_SHIFT	5
#define XE2_EU_SWSB_SYNC_DST		0x80U
#define XE2_EU_SWSB_SYNC_SRC		0xa0U
#define XE2_EU_SWSB_TOKEN_MASK		0x1fU
#define XE2_EU_SWSB_REGDIST_MAX		7U

/*
 * The software scoreboard annotation of Gen12.5 (eight bits):
 *   pipe | n             in order: as on Xe2 (0x08: every pipe, A@n)
 *   0x40 | id            an out-of-order instruction names itself with
 *                        token id (0..15)
 *   0x80 | n << 4 | id   regdist n, and token id
 *   0x20 | id            sync on token id's destination
 *   0x30 | id            sync on token id's sources
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (tgl_swsb_encode, below version 20).
 */
#define GEN125_EU_SWSB_PIPE_ALL		0x08U
#define GEN125_EU_SWSB_TOKEN_SET	0x40U
#define GEN125_EU_SWSB_REGDIST_SET	0x80U
#define GEN125_EU_SWSB_REGDIST_SHIFT	4
#define GEN125_EU_SWSB_SYNC_DST		0x20U
#define GEN125_EU_SWSB_SYNC_SRC		0x30U
#define GEN125_EU_SWSB_TOKEN_MASK	0x0fU
#define GEN125_EU_SWSB_REGDIST_MAX	7U

/*
 * The shared functions a SEND addresses: the message gateway (the workgroup
 * barrier), the thread spawner (the end of a compute thread), and the three
 * ports of the load/store cache (LSC): typed and untyped global memory and
 * shared local memory.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * brw_message_target: BRW_SFID_MESSAGE_GATEWAY, BRW_SFID_THREAD_SPAWNER,
 * GFX12_SFID_TGM, GFX12_SFID_SLM, GFX12_SFID_UGM).
 */
#define XE_EU_SFID_GATEWAY		3U
#define XE_EU_SFID_THREAD_SPAWNER	7U
#define XE_EU_SFID_TGM			13U
#define XE_EU_SFID_SLM			14U
#define XE_EU_SFID_UGM			15U

/*
 * The extended descriptor of a split SEND: the second payload's length in
 * bits 10:6.  An LSC message to a binding table entry names the entry in
 * bits 31:24.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h
 * (lsc_bti_ex_desc), brw_eu_inst.h (send_ex_desc, the src1 length).
 */
#define XE_EU_EX_DESC_SRC1_LEN_SHIFT	6
#define XE_EU_EX_DESC_SRC1_LEN_MAX	31U
#define XE_EU_LSC_EX_DESC_BTI_SHIFT	24

/*
 * The LSC message descriptor of Xe2:
 *   opcode 5:0   address size 8:7   data size 11:9   vector size 14:12
 *   transpose 15   cache control 19:16   reply length 24:20
 *   payload length 28:25   address type 30:29
 * A fence has the fence scope in 11:9, the flush type in 14:12 and its
 * route-to-LSC bit in 18, and is always a flat 32-bit address message.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h (lsc_msg_desc
 * for ver >= 20, lsc_fence_msg_desc, brw_message_desc).
 */
#define XE_EU_LSC_OPCODE_SHIFT		0
#define XE_EU_LSC_OPCODE_MAX		0x3fU
#define XE_EU_LSC_ADDR_SIZE_SHIFT	7
#define XE_EU_LSC_DATA_SIZE_SHIFT	9
#define XE_EU_LSC_VECTOR_SHIFT		12
#define XE_EU_LSC_TRANSPOSE		(1U << 15)
#define XE2_EU_LSC_CACHE_SHIFT		16
#define XE2_EU_LSC_CACHE_MAX		0xfU
#define XE_EU_LSC_ADDR_TYPE_SHIFT	29
#define XE_EU_LSC_FENCE_SCOPE_SHIFT	9
#define XE_EU_LSC_FENCE_FLUSH_SHIFT	12
#define XE_EU_LSC_FENCE_ROUTE_TO_LSC	(1U << 18)
#define XE_EU_DESC_MLEN_MAX		0xfU
#define XE_EU_DESC_RLEN_MAX		0x1fU

/*
 * LSC operations: loads and stores, the integer and float atomics, and the
 * fence.  A store of a component mask names in descriptor bits 15:12 the
 * components of each address it writes, one register of data to each, in
 * place of a vector size.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_opcode), brw_eu.h (lsc_msg_desc, the component mask's bits).
 */
#define XE_EU_LSC_OP_LOAD		0U
#define XE_EU_LSC_OP_STORE		4U
#define XE_EU_LSC_OP_STORE_CMASK	6U
#define XE_EU_LSC_CMASK_SHIFT		12
#define XE_EU_LSC_OP_ATOMIC_INC		8U
#define XE_EU_LSC_OP_ATOMIC_DEC		9U
#define XE_EU_LSC_OP_ATOMIC_LOAD	10U
#define XE_EU_LSC_OP_ATOMIC_STORE	11U
#define XE_EU_LSC_OP_ATOMIC_ADD		12U
#define XE_EU_LSC_OP_ATOMIC_SUB		13U
#define XE_EU_LSC_OP_ATOMIC_MIN		14U
#define XE_EU_LSC_OP_ATOMIC_MAX		15U
#define XE_EU_LSC_OP_ATOMIC_UMIN	16U
#define XE_EU_LSC_OP_ATOMIC_UMAX	17U
#define XE_EU_LSC_OP_ATOMIC_CMPXCHG	18U
#define XE_EU_LSC_OP_ATOMIC_FADD	19U
#define XE_EU_LSC_OP_ATOMIC_FSUB	20U
#define XE_EU_LSC_OP_ATOMIC_FMIN	21U
#define XE_EU_LSC_OP_ATOMIC_FMAX	22U
#define XE_EU_LSC_OP_ATOMIC_FCMPXCHG	23U
#define XE_EU_LSC_OP_ATOMIC_AND		24U
#define XE_EU_LSC_OP_ATOMIC_OR		25U
#define XE_EU_LSC_OP_ATOMIC_XOR		26U
#define XE_EU_LSC_OP_FENCE		31U

/*
 * LSC address types and sizes: a flat (virtual) address or an offset into
 * the surface a binding table entry names; 32- or 64-bit addresses.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_addr_surface_type, enum lsc_addr_size).
 */
#define XE_EU_LSC_ADDR_FLAT		0U
#define XE_EU_LSC_ADDR_BTI		3U
#define XE_EU_LSC_ADDR_A32		2U
#define XE_EU_LSC_ADDR_A64		3U

/*
 * LSC data sizes: the size of one element in memory, and (D8U32, D16U32)
 * the narrow ones widened to 32 bits in the register.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_data_size).
 */
#define XE_EU_LSC_DATA_D8		0U
#define XE_EU_LSC_DATA_D16		1U
#define XE_EU_LSC_DATA_D32		2U
#define XE_EU_LSC_DATA_D64		3U
#define XE_EU_LSC_DATA_D8U32		4U
#define XE_EU_LSC_DATA_D16U32		5U
#define XE_EU_LSC_DATA_MAX		6U

/*
 * LSC vector sizes: the code of 1, 2, 3, 4, 8, 16, 32 and 64 elements is
 * 0..7, in that order.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_vect_size).
 */
#define XE_EU_LSC_VECTOR_CODES		8U

/*
 * Xe2's LSC cache controls: the surface's or the state's setting, or an
 * override of both levels.  A load's and a store's are numbered apart.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * xe2_lsc_cache_load, enum xe2_lsc_cache_store).
 */
#define XE2_EU_LSC_CACHE_DEFAULT	0U
#define XE2_EU_LSC_LOAD_L1UC_L3UC	2U
#define XE2_EU_LSC_LOAD_L1UC_L3C	4U
#define XE2_EU_LSC_LOAD_L1C_L3C		8U
#define XE2_EU_LSC_STORE_L1UC_L3UC	2U
#define XE2_EU_LSC_STORE_L1UC_L3WB	4U
#define XE2_EU_LSC_STORE_L1WB_L3WB	14U

/*
 * Gen12.5's LSC cache controls, three bits at 19:17 of the descriptor: the
 * surface's or the state's setting, or an override of both levels.  A
 * load's and a store's are numbered apart.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h (lsc_msg_desc
 * below version 20), brw_eu_defines.h (enum lsc_cache_load, enum
 * lsc_cache_store).
 */
#define GEN125_EU_LSC_CACHE_SHIFT	17
#define GEN125_EU_LSC_CACHE_MAX		0x7U
#define GEN125_EU_LSC_CACHE_DEFAULT	0U
#define GEN125_EU_LSC_LOAD_L1UC_L3UC	1U
#define GEN125_EU_LSC_LOAD_L1C_L3C	4U
#define GEN125_EU_LSC_STORE_L1UC_L3UC	1U
#define GEN125_EU_LSC_STORE_L1UC_L3WB	2U

/*
 * LSC fence scopes and flush types: how far the thread's earlier memory
 * accesses must be seen (its workgroup, the tile, the GPU, the system) and
 * what the caches do on the way.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * lsc_fence_scope, enum lsc_flush_type).
 */
#define XE_EU_LSC_FENCE_THREADGROUP	0U
#define XE_EU_LSC_FENCE_LOCAL		1U
#define XE_EU_LSC_FENCE_TILE		2U
#define XE_EU_LSC_FENCE_GPU		3U
#define XE_EU_LSC_FENCE_ALL_GPU		4U
#define XE_EU_LSC_FENCE_SYSTEM_RELEASE	5U
#define XE_EU_LSC_FENCE_SCOPE_MAX	6U
#define XE_EU_LSC_FLUSH_NONE		0U
#define XE_EU_LSC_FLUSH_EVICT		1U
#define XE_EU_LSC_FLUSH_INVALIDATE	2U
#define XE_EU_LSC_FLUSH_MAX		6U

#endif /* DRIVERS_GPU_XE_COMPILER_EU_ENCODING_H */
