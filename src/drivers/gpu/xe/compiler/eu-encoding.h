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
 * XE2_ names a position or a value of the Xe2 layout (Lunar Lake); XE_EU_
 * names a value the layouts of Gen12.5 and later share (opcodes, types,
 * regions, function selectors).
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
 * and lowest bit.  A source's subregister drops its bit 0 (the source starts
 * at an even byte).  A vertical stride is split over two bits (0, 1, 4 or 8
 * elements as 0..3, the high bit first); source two has only a horizontal
 * stride.  The type is the low three bits of the operand's size and sign (F
 * is 2) with the execution type 1 for float.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_inst.h (the
 * three-source align1 fields, 12+, and the 20+ subregisters),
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

#endif /* DRIVERS_GPU_XE_COMPILER_EU_ENCODING_H */
