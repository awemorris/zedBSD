/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 video commands of the executor's decode: the MFX commands of an
 * H.264 VLD decode in the short format driver interface and the HCP
 * commands of an H.265 decode in the long format, with the MI and VD
 * commands around them -- the command opcodes and packet lengths, and the
 * dwords and bits of the fields the decodes program.
 *
 * A video command's header dword is
 *   (Command Type 3 << 29) | (Pipeline 2 << 27) | (Media Command Opcode << 24) |
 *   (SubOpcode A << 21) | (SubOpcode B << 16) | (DWord Length = dwords - 2)
 * and the high sixteen bits are the opcode constants below; the MI commands
 * and MFX_WAIT, whose headers have another form, are given as whole header
 * dwords.  A field at bit b of the command is bit (b % 32) of dword
 * (b / 32).  An address field keeps the address's own bits where they are.
 * The memory object control state of an address is not kept here: the
 * caller gives it.
 *
 * Every name here starts with XE_VCMD_; the constants of the decodes
 * themselves (XE_VIDEO_*) live in vk-video-h264.h, vk-video-h265.h,
 * vk-video-mfx.h and vk-video-hcp.h.  The MFX_AVC_SLICE_STATE,
 * MFX_AVC_REF_IDX_STATE, MFX_AVC_WEIGHTOFFSET_STATE and HCP_FQM_STATE
 * commands have only their opcodes and lengths (and for HCP_FQM_STATE the
 * fields below): the short format decode does not write the first three.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GENXML_VIDEO_H
#define DRIVERS_GPU_XE_VK_VK_GENXML_VIDEO_H

#include <stdint.h>

/* Builds a video command header from an opcode and the packet's dword count. */
#define XE_VCMD_HEADER(opcode, dwords)	(((uint32_t)(opcode) << 16) | ((dwords) - 2U))


/*
 * MI_FLUSH_DW: MI Command Opcode 38, five dwords, DWord Length
 * 3.  Dword 0 bit 7 is Video Pipeline Cache Invalidate.  The other four
 * dwords (the post-sync address and data) stay zero: no post-sync write.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (MI_FLUSH_DW).
 */
#define XE_VCMD_MI_FLUSH_DW			0x13000003U
#define XE_VCMD_MI_FLUSH_DW_DWORDS		5U
#define XE_VCMD_MI_FLUSH_DW_INVALIDATE		(1U << 7)

/*
 * MI_FORCE_WAKEUP: MI Command Opcode 29, two dwords, DWord
 * Length 0.  Dword 1 bit 9 is MFX Power Well Control and bits 31:16 the
 * Mask Bits that let it be written (the mask written is 768).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (MI_FORCE_WAKEUP).
 */
#define XE_VCMD_MI_FORCE_WAKEUP			0x0e800000U
#define XE_VCMD_MI_FORCE_WAKEUP_DWORDS		2U
#define XE_VCMD_FORCE_WAKEUP_MFX		(1U << 9)
#define XE_VCMD_FORCE_WAKEUP_MASK_SHIFT		16U
#define XE_VCMD_FORCE_WAKEUP_MASK		768U

/*
 * MFX_WAIT: one dword, Command Type 3, Command Subtype 1 (bits
 * 28:27), SubOpcode 0, DWord Length 0 (its bias is one).  Bit 8 is MFX Sync
 * Control Flag.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen75.xml (MFX_WAIT).
 */
#define XE_VCMD_MFX_WAIT			0x68000000U
#define XE_VCMD_MFX_WAIT_SYNC			(1U << 8)

/*
 * The opcodes of the MFX commands (the high sixteen bits of the header).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files it
 * imports (the opcode fields of each command below).
 */
#define XE_VCMD_MFX_PIPE_MODE_SELECT		0x7000U
#define XE_VCMD_MFX_SURFACE_STATE		0x7001U
#define XE_VCMD_MFX_PIPE_BUF_ADDR_STATE		0x7002U
#define XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE	0x7003U
#define XE_VCMD_MFX_BSP_BUF_BASE_ADDR_STATE	0x7004U
#define XE_VCMD_MFX_QM_STATE			0x7007U
#define XE_VCMD_MFX_AVC_IMG_STATE		0x7100U
#define XE_VCMD_MFX_AVC_DIRECTMODE_STATE	0x7102U
#define XE_VCMD_MFD_AVC_PICID_STATE		0x7125U
#define XE_VCMD_MFD_AVC_DPB_STATE		0x7126U
#define XE_VCMD_MFD_AVC_SLICEADDR		0x7127U
#define XE_VCMD_MFD_AVC_BSD_OBJECT		0x7128U
#define XE_VCMD_MFX_AVC_SLICE_STATE		0x7103U
#define XE_VCMD_MFX_AVC_REF_IDX_STATE		0x7104U
#define XE_VCMD_MFX_AVC_WEIGHTOFFSET_STATE	0x7105U

/*
 * The packet lengths of the MFX commands, in dwords.  MFX_AVC_SLICE_STATE is
 * ten dwords here.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files it
 * imports (the "length" of each command below).
 */
#define XE_VCMD_MFX_PIPE_MODE_SELECT_DWORDS	5U
#define XE_VCMD_MFX_SURFACE_STATE_DWORDS	6U
#define XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_DWORDS	65U
#define XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS	26U
#define XE_VCMD_MFX_BSP_BUF_BASE_ADDR_STATE_DWORDS	10U
#define XE_VCMD_MFX_QM_STATE_DWORDS		18U
#define XE_VCMD_MFX_AVC_IMG_STATE_DWORDS	21U
#define XE_VCMD_MFX_AVC_DIRECTMODE_STATE_DWORDS	71U
#define XE_VCMD_MFD_AVC_PICID_STATE_DWORDS	10U
#define XE_VCMD_MFD_AVC_DPB_STATE_DWORDS	27U
#define XE_VCMD_MFD_AVC_SLICEADDR_DWORDS	4U
#define XE_VCMD_MFD_AVC_BSD_OBJECT_DWORDS	7U
#define XE_VCMD_MFX_AVC_SLICE_STATE_DWORDS	10U
#define XE_VCMD_MFX_AVC_REF_IDX_STATE_DWORDS	10U
#define XE_VCMD_MFX_AVC_WEIGHTOFFSET_STATE_DWORDS	98U

/*
 * MFX_PIPE_MODE_SELECT, dword 1: Standard Select (3:0, AVC 2),
 * Codec Select (4, Decode 0), Pre Deblocking Output Enable (8), Post
 * Deblocking Output Enable (9), Decoder Mode Select (16:15, VLD 0) and
 * Decoder Short Format Mode (17, the short format driver interface 0).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (MFX_PIPE_MODE_SELECT).
 */
#define XE_VCMD_MODE_STANDARD_AVC		2U
#define XE_VCMD_MODE_POST_DEBLOCKING		(1U << 9)

/*
 * MFX_SURFACE_STATE.  Dword 1: Surface ID (3:0, the reference
 * picture 0).  Dword 2: Width (17:4) and Height (31:18), both less one.
 * Dword 3: Tile Walk (0, YMAJOR 1), Tiled Surface (1), Surface Pitch
 * (19:3, bytes less one), Interleave Chroma (27) and Surface Format
 * (31:28, PLANAR_420_8 4).  Dword 4: Y Offset for U(Cb) (14:0) and X Offset
 * (30:16).  Dword 5: Y Offset for V(Cr) (15:0) and X Offset (28:16).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml
 * (MFX_SURFACE_STATE).
 */
#define XE_VCMD_SURFACE_WIDTH_SHIFT		4U
#define XE_VCMD_SURFACE_HEIGHT_SHIFT		18U
#define XE_VCMD_SURFACE_WALK_YMAJOR		(1U << 0)
#define XE_VCMD_SURFACE_TILED			(1U << 1)
#define XE_VCMD_SURFACE_PITCH_SHIFT		3U
#define XE_VCMD_SURFACE_INTERLEAVE_CHROMA	(1U << 27)
#define XE_VCMD_SURFACE_FORMAT_SHIFT		28U
#define XE_VCMD_SURFACE_PLANAR_420_8		4U

/*
 * MFX_PIPE_BUF_ADDR_STATE: the dword each address starts at
 * (two dwords, the low and the high) and each attributes dword.  The
 * reference pictures are sixteen addresses of two dwords from dword 19,
 * with one attributes dword for all of them at 51.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (MFX_PIPE_BUF_ADDR_STATE).
 */
#define XE_VCMD_BUF_PRE_DEBLOCKING		1U
#define XE_VCMD_BUF_POST_DEBLOCKING		4U
#define XE_VCMD_BUF_ORIGINAL_SOURCE		7U
#define XE_VCMD_BUF_STREAM_OUT			10U
#define XE_VCMD_BUF_INTRA_ROW_STORE		13U
#define XE_VCMD_BUF_DEBLOCKING_ROW_STORE	16U
#define XE_VCMD_BUF_REFERENCES			19U
#define XE_VCMD_BUF_REFERENCE_ATTRIBUTES	51U
#define XE_VCMD_BUF_MB_STATUS			52U
#define XE_VCMD_BUF_MB_ILDB_STREAM_OUT		55U
#define XE_VCMD_BUF_SECOND_MB_ILDB		58U
#define XE_VCMD_BUF_COMPRESSION			61U
#define XE_VCMD_BUF_SCALED_REFERENCE		62U

/*
 * MFX_IND_OBJ_BASE_ADDR_STATE: five objects of an address (two
 * dwords), an attributes dword and an upper bound (two dwords), from dword
 * 1 in steps of five; the first is the indirect bitstream object.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen80.xml
 * (MFX_IND_OBJ_BASE_ADDR_STATE).
 */
#define XE_VCMD_IND_OBJECTS			5U
#define XE_VCMD_IND_OBJECT_DWORDS		5U

/*
 * MFX_BSP_BUF_BASE_ADDR_STATE: the BSD/MPC row store at dword 1,
 * the MPR row store at dword 4 and the bitplane read buffer at dword 7,
 * each an address of two dwords and an attributes dword.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml
 * (MFX_BSP_BUF_BASE_ADDR_STATE).
 */
#define XE_VCMD_BSP_BSD_MPC_ROW_STORE		1U
#define XE_VCMD_BSP_MPR_ROW_STORE		4U
#define XE_VCMD_BSP_BITPLANE			7U

/*
 * MFD_AVC_DPB_STATE.  Dword 1: Non-Existing Frame (bit i) and
 * Long Term Frame (bit 16 + i) of the sixteen DPB entries.  Dword 2: Used
 * for Reference (two bits from 2i, FRAME 3).  Dwords 3 to 10: the LTST
 * Frame Number List, sixteen bits each, two to a dword.  Dwords 11 to 26:
 * the view IDs and view orders, zero without MVC.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml
 * (MFD_AVC_DPB_STATE).
 */
#define XE_VCMD_DPB_LONG_TERM_SHIFT		16U
#define XE_VCMD_DPB_FRAME			3U
#define XE_VCMD_DPB_FRAME_NUMBERS		3U

/*
 * MFD_AVC_PICID_STATE.  Dword 1 bit 0: PictureID Remapping
 * Disable (0, the 16-bit picture IDs are used).  Dwords 2 to 9: the
 * sixteen Picture IDs, sixteen bits each, two to a dword; 0xffff for an
 * entry no reference uses.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen75.xml
 * (MFD_AVC_PICID_STATE).
 */
#define XE_VCMD_PICID_IDS			2U
#define XE_VCMD_PICID_UNUSED			0xffffU

/*
 * MFX_AVC_IMG_STATE (the 21-dword form).
 *   dword 1: Frame Size (15:0, macroblocks)
 *   dword 2: Frame Width (7:0) and Frame Height (23:16), macroblocks less one
 *   dword 3: Image Structure (9:8, a frame 0), Weighted BiPrediction IDC
 *            (11:10), Weighted Prediction Enable (12), First Chroma QP
 *            Offset (20:16) and Second Chroma QP Offset (28:24), both signed
 *   dword 4: Field Picture (0), MBAFF Mode (1), Frame MB Only (2), 8x8 IDCT
 *            Transform Mode (3), Direct 8x8 Inference (4), Constrained Intra
 *            Prediction (5), Non-Reference Picture (6), Entropy Coding Sync
 *            Enable (7, CABAC) and Chroma Format IDC (11:10)
 *   dword 5: Trellis Quantization Chroma Disable (27)
 *   dword 13: Initial QP Value (7:0, signed), Number of Active Reference
 *            Pictures from L0 (13:8) and L1 (21:16), Number of Reference
 *            Frames (28:24)
 *   dword 14: Pic Order Present (0), Delta Pic Order Always Zero (1), Pic
 *            Order Count Type (3:2), Redundant Pic Count Present (11),
 *            Deblocking Filter Control Present (15), Log2 Max Frame Number
 *            (23:16) and Log2 Max Pic Order Count LSB (31:24), both less four
 *   dword 15: Current Picture Frame Number (31:16)
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (MFX_AVC_IMG_STATE).
 */
#define XE_VCMD_IMG_HEIGHT_SHIFT		16U
#define XE_VCMD_IMG_WEIGHTED_BIPRED_SHIFT	10U
#define XE_VCMD_IMG_WEIGHTED_PRED		(1U << 12)
#define XE_VCMD_IMG_CHROMA_OFFSET_SHIFT		16U
#define XE_VCMD_IMG_SECOND_CHROMA_SHIFT		24U
#define XE_VCMD_IMG_QP_OFFSET_MASK		0x1fU
#define XE_VCMD_IMG_FRAME_MB_ONLY		(1U << 2)
#define XE_VCMD_IMG_TRANSFORM_8X8		(1U << 3)
#define XE_VCMD_IMG_DIRECT_8X8			(1U << 4)
#define XE_VCMD_IMG_CONSTRAINED_INTRA		(1U << 5)
#define XE_VCMD_IMG_NON_REFERENCE		(1U << 6)
#define XE_VCMD_IMG_CABAC			(1U << 7)
#define XE_VCMD_IMG_CHROMA_FORMAT_SHIFT		10U
#define XE_VCMD_IMG_TRELLIS_CHROMA_DISABLE	(1U << 27)
#define XE_VCMD_IMG_QP_MASK			0xffU
#define XE_VCMD_IMG_L0_SHIFT			8U
#define XE_VCMD_IMG_L1_SHIFT			16U
#define XE_VCMD_IMG_REFERENCES_SHIFT		24U
#define XE_VCMD_IMG_PIC_ORDER_PRESENT		(1U << 0)
#define XE_VCMD_IMG_DELTA_ALWAYS_ZERO		(1U << 1)
#define XE_VCMD_IMG_POC_TYPE_SHIFT		2U
#define XE_VCMD_IMG_REDUNDANT_PIC_COUNT		(1U << 11)
#define XE_VCMD_IMG_DEBLOCKING_CONTROL		(1U << 15)
#define XE_VCMD_IMG_LOG2_FRAME_NUM_SHIFT	16U
#define XE_VCMD_IMG_LOG2_POC_LSB_SHIFT		24U
#define XE_VCMD_IMG_FRAME_NUM_SHIFT		16U

/*
 * MFX_QM_STATE.  Dword 1: the matrix (1:0): 4x4 intra 0, 4x4
 * inter 1, 8x8 intra 2, 8x8 inter 3.  Dwords 2 to 17: the Forward Quantizer
 * Matrix, 64 bytes in raster order, four to a dword from the low byte (a
 * 4x4 matrix is the Y, Cb and Cr lists one after the other).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml (MFX_QM_STATE).
 */
#define XE_VCMD_QM_4X4_INTRA			0U
#define XE_VCMD_QM_4X4_INTER			1U
#define XE_VCMD_QM_8X8_INTRA			2U
#define XE_VCMD_QM_8X8_INTER			3U
#define XE_VCMD_QM_BYTES			64U

/*
 * MFX_AVC_DIRECTMODE_STATE: sixteen Direct MV Buffer addresses
 * of two dwords from dword 1, their attributes at dword 33, the Direct MV
 * Buffer (Write) address at 34 and its attributes at 36, and the POC List
 * from dword 37: the top and the bottom field order counts of the sixteen
 * entries, then the current picture's (entries 32 and 33).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen80.xml
 * (MFX_AVC_DIRECTMODE_STATE).
 */
#define XE_VCMD_DIRECT_BUFFERS			1U
#define XE_VCMD_DIRECT_ATTRIBUTES		33U
#define XE_VCMD_DIRECT_WRITE			34U
#define XE_VCMD_DIRECT_WRITE_ATTRIBUTES		36U
#define XE_VCMD_DIRECT_POC_LIST			37U
#define XE_VCMD_DIRECT_POC_ENTRIES		34U

/*
 * MFD_AVC_SLICEADDR and MFD_AVC_BSD_OBJECT: dword 1 the
 * Indirect BSD Data Length (bytes), dword 2 the Indirect BSD Data Start
 * Address (28:0, bytes from the indirect bitstream object's address).
 * The BSD object's inline data are dwords 3 to 5:
 *   dword 4: Last Slice (3), Fix Prev MB Skipped (7)
 *   dword 5: Intra Prediction Error Control (0), Intra 8x8/4x4 Prediction
 *            Error Concealment Control (1), I Slice Concealment Mode (31,
 *            intra concealment 1)
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (MFD_AVC_SLICEADDR, MFD_AVC_BSD_OBJECT).
 */
#define XE_VCMD_BSD_START_MASK			0x1fffffffU
#define XE_VCMD_BSD_LAST_SLICE			(1U << 3)
#define XE_VCMD_BSD_FIX_PREV_MB_SKIPPED		(1U << 7)
#define XE_VCMD_BSD_INTRA_ERROR_CONTROL		(1U << 0)
#define XE_VCMD_BSD_INTRA_CONCEALMENT		(1U << 1)
#define XE_VCMD_BSD_I_SLICE_CONCEALMENT		(1U << 31)

/*
 * MEMORYADDRESSATTRIBUTES (the dword that follows an address): MOCS (6:0) is
 * the low field of the dword; the rest (arbitration priority, compression,
 * cache select, tiled resource mode) stays zero, except the Tiled Resource
 * Mode (14:13) of the HCP's decoded and reference pictures, where 3
 * (TRMODE_TILEF) names Tile4.  The HCP uses it for those two pictures only;
 * every other buffer is linear.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (MEMORYADDRESSATTRIBUTES, Tiled Resource Mode).
 */
#define XE_VCMD_ATTRIBUTES_MOCS_MASK		0x7fU
#define XE_VCMD_ATTRIBUTES_TILE_MODE_SHIFT	13U
#define XE_VCMD_ATTRIBUTES_TILE_MODE_TILE4	3U

/*
 * The HEVC decoder (HCP) of the same engine.
 *
 * MI_FORCE_WAKEUP dword 1 bit 8 is HEVC Power Well Control (under the
 * same mask bits as the MFX well).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (MI_FORCE_WAKEUP).
 */
#define XE_VCMD_FORCE_WAKEUP_HEVC		(1U << 8)

/*
 * The opcodes (the high sixteen bits of the header) of the HCP commands and
 * of the two VD commands that bracket them: Command Type 3, Pipeline 2,
 * Media Command Opcode 7 (bits 26:23) and the SubOpcode (22:16); the VD
 * pipeline flush is Media Command Opcode 15 with SubOpcodes 0.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files it
 * imports (the opcode fields of HCP_PIPE_MODE_SELECT,
 * HCP_SURFACE_STATE, HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE,
 * HCP_QM_STATE, HCP_FQM_STATE, HCP_PIC_STATE, HCP_TILE_STATE, HCP_REF_IDX_STATE,
 * HCP_WEIGHTOFFSET_STATE, HCP_SLICE_STATE, HCP_BSD_OBJECT,
 * VD_CONTROL_STATE and VD_PIPELINE_FLUSH).
 */
#define XE_VCMD_HCP_PIPE_MODE_SELECT		0x7380U
#define XE_VCMD_HCP_SURFACE_STATE		0x7381U
#define XE_VCMD_HCP_PIPE_BUF_ADDR_STATE		0x7382U
#define XE_VCMD_HCP_IND_OBJ_BASE_ADDR_STATE	0x7383U
#define XE_VCMD_HCP_QM_STATE			0x7384U
#define XE_VCMD_HCP_FQM_STATE			0x7385U
#define XE_VCMD_HCP_PIC_STATE			0x7390U
#define XE_VCMD_HCP_TILE_STATE			0x7391U
#define XE_VCMD_HCP_REF_IDX_STATE		0x7392U
#define XE_VCMD_HCP_WEIGHTOFFSET_STATE		0x7393U
#define XE_VCMD_HCP_SLICE_STATE			0x7394U
#define XE_VCMD_HCP_BSD_OBJECT			0x73a0U
#define XE_VCMD_VD_CONTROL_STATE		0x738aU
#define XE_VCMD_VD_PIPELINE_FLUSH		0x7780U

/*
 * The packet lengths of those commands, in dwords.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files it
 * imports (the "length" of each command above).
 */
#define XE_VCMD_HCP_PIPE_MODE_SELECT_DWORDS	7U
#define XE_VCMD_HCP_SURFACE_STATE_DWORDS	5U
#define XE_VCMD_HCP_PIPE_BUF_ADDR_STATE_DWORDS	121U
#define XE_VCMD_HCP_IND_OBJ_BASE_ADDR_STATE_DWORDS	29U
#define XE_VCMD_HCP_QM_STATE_DWORDS		18U
#define XE_VCMD_HCP_FQM_STATE_DWORDS		34U
#define XE_VCMD_HCP_PIC_STATE_DWORDS		41U
#define XE_VCMD_HCP_TILE_STATE_DWORDS		17U
#define XE_VCMD_HCP_REF_IDX_STATE_DWORDS	18U
#define XE_VCMD_HCP_WEIGHTOFFSET_STATE_DWORDS	42U
#define XE_VCMD_HCP_SLICE_STATE_DWORDS		13U
#define XE_VCMD_HCP_BSD_OBJECT_DWORDS		3U
#define XE_VCMD_VD_CONTROL_STATE_DWORDS		3U
#define XE_VCMD_VD_PIPELINE_FLUSH_DWORDS	2U

/*
 * VD_CONTROL_STATE dword 1: Pipeline Initialization (0) and Memory
 * Implicit Flush (bit 66 of the command, dword 2 bit 2).  VD_PIPELINE_FLUSH
 * dword 1: HEVC Pipeline Done (0), VD Command/Message Parser Done (4) and
 * HEVC Pipeline Command Flush (16).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (VD_CONTROL_STATE, VD_PIPELINE_FLUSH).
 */
#define XE_VCMD_VD_PIPELINE_INITIALIZATION	(1U << 0)
#define XE_VCMD_VD_MEMORY_IMPLICIT_FLUSH	(1U << 2)
#define XE_VCMD_VD_HEVC_DONE			(1U << 0)
#define XE_VCMD_VD_PARSER_DONE			(1U << 4)
#define XE_VCMD_VD_HEVC_COMMAND_FLUSH		(1U << 16)

/*
 * HCP_SURFACE_STATE: dword 1 the Surface Pitch less one (16:0) and the
 * Surface ID (31:28, the decoded picture 0, the reference pictures 5);
 * dword 2 the Y Offset for U(Cb) (14:0, the rows of the Y plane) and the
 * Surface Format (31:27, PLANAR_420_8 4); dword 3 the Default Alpha Value
 * (15:0).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (HCP_SURFACE_STATE).
 */
#define XE_VCMD_HCP_SURFACE_ID_SHIFT		28U
#define XE_VCMD_HCP_SURFACE_DECODED		0U
#define XE_VCMD_HCP_SURFACE_REFERENCE		5U
#define XE_VCMD_HCP_SURFACE_FORMAT_SHIFT	27U
#define XE_VCMD_HCP_SURFACE_PLANAR_420_8	4U
#define XE_VCMD_HCP_SURFACE_ALPHA		0xffffU

/*
 * HCP_PIPE_BUF_ADDR_STATE: the dword each buffer's address starts at (its
 * attributes follow the address, the reference pictures' and the
 * collocated motion vectors' after their eight addresses).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (HCP_PIPE_BUF_ADDR_STATE).
 */
#define XE_VCMD_HCP_BUF_DECODED			1U
#define XE_VCMD_HCP_BUF_LINE_BUFFERS		4U
#define XE_VCMD_HCP_BUF_CURRENT_MV		31U
#define XE_VCMD_HCP_BUF_REFERENCES		37U
#define XE_VCMD_HCP_BUF_REFERENCE_ATTRIBUTES	53U
#define XE_VCMD_HCP_BUF_COLLOCATED_MV		66U
#define XE_VCMD_HCP_BUF_COLLOCATED_ATTRIBUTES	82U
#define XE_VCMD_HCP_REFERENCES			8U

/*
 * HCP_PIC_STATE.  Dword 1: Frame Width (10:0) and Height (26:16) In
 * Minimum Coding Block Size, less one.  Dword 2: Min CU Size (1:0), LCU
 * Size (3:2), Min TU Size (5:4), Max TU Size (7:6), Min PCM Size (9:8),
 * Max PCM Size (11:10) and Chroma Subsampling (31:29).  Dword 3: Log2
 * Max Transform Skip Size (22:20).  Dword 4: Sample
 * Adaptive Offset Enable (3), PCM Enable (4), CU QP Delta Enable (5), Max
 * DQP Depth (7:6), PCM Loop Filter Disable (8), Constrained Intra
 * Prediction (9), Log2 Parallel Merge Level (12:10), Sign Data Hiding
 * (13), Loop Filter Enable (15, across tiles), Entropy Coding Sync Enable
 * (16), Tiling Enable (17), Weighted BiPredication Enable (18), Weighted
 * Predication Enable (19), Top Field (21), Transform Skip Enable (22), AMP
 * Enable (23), Transquant Bypass Enable (25) and Strong Intra Smoothing
 * Enable (26).  Dword 5: Picture Cb (4:0) and Cr (9:5) QP Offset, Intra
 * (12:10) and Inter (15:13) Max Transform Hierarchy Depth, Chroma (19:16)
 * and Luma (23:20) PCM Sample Bit Depth, Chroma (26:24) and Luma (29:27)
 * Bit Depth.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (HCP_PIC_STATE).
 */
#define XE_VCMD_HCP_PIC_HEIGHT_SHIFT		16U
#define XE_VCMD_HCP_PIC_LCU_SHIFT		2U
#define XE_VCMD_HCP_PIC_MIN_TU_SHIFT		4U
#define XE_VCMD_HCP_PIC_MAX_TU_SHIFT		6U
#define XE_VCMD_HCP_PIC_MIN_PCM_SHIFT		8U
#define XE_VCMD_HCP_PIC_MAX_PCM_SHIFT		10U
#define XE_VCMD_HCP_PIC_CHROMA_SHIFT		29U
#define XE_VCMD_HCP_PIC_SKIP_SIZE_SHIFT		20U
#define XE_VCMD_HCP_PIC_SAO			(1U << 3)
#define XE_VCMD_HCP_PIC_PCM			(1U << 4)
#define XE_VCMD_HCP_PIC_CU_QP_DELTA		(1U << 5)
#define XE_VCMD_HCP_PIC_DQP_DEPTH_SHIFT		6U
#define XE_VCMD_HCP_PIC_PCM_FILTER_OFF		(1U << 8)
#define XE_VCMD_HCP_PIC_CONSTRAINED_INTRA	(1U << 9)
#define XE_VCMD_HCP_PIC_MERGE_LEVEL_SHIFT	10U
#define XE_VCMD_HCP_PIC_SIGN_HIDING		(1U << 13)
#define XE_VCMD_HCP_PIC_FILTER_TILES		(1U << 15)
#define XE_VCMD_HCP_PIC_ENTROPY_SYNC		(1U << 16)
#define XE_VCMD_HCP_PIC_TILES			(1U << 17)
#define XE_VCMD_HCP_PIC_WEIGHTED_BIPRED		(1U << 18)
#define XE_VCMD_HCP_PIC_WEIGHTED_PRED		(1U << 19)
#define XE_VCMD_HCP_PIC_TOP_FIELD		(1U << 21)
#define XE_VCMD_HCP_PIC_TRANSFORM_SKIP		(1U << 22)
#define XE_VCMD_HCP_PIC_AMP			(1U << 23)
#define XE_VCMD_HCP_PIC_TRANSQUANT_BYPASS	(1U << 25)
#define XE_VCMD_HCP_PIC_STRONG_INTRA		(1U << 26)
#define XE_VCMD_HCP_PIC_CR_OFFSET_SHIFT		5U
#define XE_VCMD_HCP_PIC_INTRA_DEPTH_SHIFT	10U
#define XE_VCMD_HCP_PIC_INTER_DEPTH_SHIFT	13U
#define XE_VCMD_HCP_PIC_PCM_CHROMA_SHIFT	16U
#define XE_VCMD_HCP_PIC_PCM_LUMA_SHIFT		20U
#define XE_VCMD_HCP_PIC_DEPTH_CHROMA_SHIFT	24U
#define XE_VCMD_HCP_PIC_DEPTH_LUMA_SHIFT	27U
#define XE_VCMD_HCP_QP_OFFSET_MASK		0x1fU

/*
 * HCP_QM_STATE dword 1: Prediction Type (0, intra 0), SizeID (2:1),
 * Color Component (4:3) and DC Coefficient (12:5); then the 64 bytes of
 * the matrix, four a dword from the low byte.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (HCP_QM_STATE).
 */
#define XE_VCMD_HCP_QM_SIZE_SHIFT		1U
#define XE_VCMD_HCP_QM_COLOR_SHIFT		3U
#define XE_VCMD_HCP_QM_DC_SHIFT			5U
#define XE_VCMD_HCP_QM_BYTES			64U

/*
 * HCP_FQM_STATE dword 1: Intra/Inter (0), SizeID (2:1), Color Component
 * (4:3) and the FQM DC Value (31:16); then the 128 bytes of the forward
 * quantizer matrix, sixteen-bit entries, four bytes a dword from the low
 * byte.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (HCP_FQM_STATE).
 */
#define XE_VCMD_HCP_FQM_SIZE_SHIFT		1U
#define XE_VCMD_HCP_FQM_COLOR_SHIFT		3U
#define XE_VCMD_HCP_FQM_DC_SHIFT		16U
#define XE_VCMD_HCP_FQM_BYTES			128U

/*
 * HCP_TILE_STATE: dword 1 Number of Tile Rows (4:0) and Columns (9:5),
 * less one; the low eight bits of each tile column's first CTB from
 * dword 2 (four a dword, five dwords) and of each tile row's from dword 7
 * (six dwords); the two high bits of each from dword 13 (columns) and 15
 * (rows), two bits an entry from the low bit of a 64-bit field.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (HCP_TILE_STATE, HCP_TILE_POSITION_IN_CTB_MSB) and gen90.xml
 * (HCP_TILE_POSITION_IN_CTB).
 */
#define XE_VCMD_HCP_TILE_COLUMNS_SHIFT		5U
#define XE_VCMD_HCP_TILE_COLUMN_DWORDS		5U
#define XE_VCMD_HCP_TILE_ROW_DWORDS		6U

/*
 * HCP_REF_IDX_STATE: dword 1 Reference Picture List Select (0) and Number
 * of Reference Indexes Active less one (4:1); sixteen entries from dword
 * 2: Reference Picture tb Value (7:0), List Entry (10:8, the reference
 * picture's place in HCP_PIPE_BUF_ADDR_STATE), Chroma (11) and Luma (12)
 * Weighted Prediction, Long Term Reference (13), Field Pic (14) and Top
 * Field (15).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml
 * (HCP_REF_IDX_STATE, HCP_REF_LIST_ENTRY).
 */
#define XE_VCMD_HCP_REF_ACTIVE_SHIFT		1U
#define XE_VCMD_HCP_REF_ENTRIES			16U
#define XE_VCMD_HCP_REF_ENTRY_SHIFT		8U
#define XE_VCMD_HCP_REF_CHROMA_WEIGHTED		(1U << 11)
#define XE_VCMD_HCP_REF_LUMA_WEIGHTED		(1U << 12)
#define XE_VCMD_HCP_REF_LONG_TERM		(1U << 13)
#define XE_VCMD_HCP_REF_TOP_FIELD		(1U << 15)

/*
 * HCP_WEIGHTOFFSET_STATE: dword 1 Reference Picture List Select (0);
 * sixteen luma entries from dword 2 (Delta Luma Weight 7:0, Luma Offset
 * 15:8), sixteen chroma entries from dword 18 (Delta Chroma Weight and
 * Chroma Offset of Cb in 7:0 and 15:8, of Cr in 23:16 and 31:24), then
 * eight dwords of the offsets' high bytes (zero at eight bits).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen110.xml
 * (HCP_WEIGHTOFFSET_STATE, HCP_WEIGHTOFFSET_LUMA_ENTRY) and gen90.xml
 * (HCP_WEIGHTOFFSET_CHROMA_ENTRY).
 */
#define XE_VCMD_HCP_WEIGHT_ENTRIES		16U
#define XE_VCMD_HCP_WEIGHT_HIGH_DWORDS		8U

/*
 * HCP_SLICE_STATE.  Dword 1: Slice Horizontal (9:0) and Vertical (25:16)
 * Position in CTBs; dword 2 those of the next slice.  Dword 3: Slice Type
 * (1:0, B 0, P 1, I 2), Last Slice (2), Slice QP Sign (3), Dependent Slice
 * (4), Slice Temporal MVP Enable (5), Slice QP (11:6), Slice Cb (16:12)
 * and Cr (21:17) QP Offset.  Dword 4: Slice Header Disable Deblocking
 * Filter (0), Slice TC (4:1) and Beta (8:5) Offset Div2, Slice Loop Filter
 * Enable (10), Slice SAO Chroma (11) and Luma (12), MVD L1 Zero (13), Low
 * Delay (14), Collocated From L0 (15), Log2 Weight Denominator Chroma
 * (18:16) and Luma (21:19), CABAC Init (22), Max Merge Index (25:23) and
 * Collocated MV Temporal Buffer Index (28:26).  Dword 5: Slice Header
 * Length (15:0).  Dword 11: Original Slice Start Ctb X (9:0) and Y
 * (25:16).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml
 * (HCP_SLICE_STATE).
 */
#define XE_VCMD_HCP_SLICE_Y_SHIFT		16U
#define XE_VCMD_HCP_SLICE_LAST			(1U << 2)
#define XE_VCMD_HCP_SLICE_QP_SIGN		(1U << 3)
#define XE_VCMD_HCP_SLICE_DEPENDENT		(1U << 4)
#define XE_VCMD_HCP_SLICE_TEMPORAL_MVP		(1U << 5)
#define XE_VCMD_HCP_SLICE_QP_SHIFT		6U
#define XE_VCMD_HCP_SLICE_CB_SHIFT		12U
#define XE_VCMD_HCP_SLICE_CR_SHIFT		17U
#define XE_VCMD_HCP_SLICE_DEBLOCKING_OFF	(1U << 0)
#define XE_VCMD_HCP_SLICE_TC_SHIFT		1U
#define XE_VCMD_HCP_SLICE_BETA_SHIFT		5U
#define XE_VCMD_HCP_SLICE_FILTER_SLICES		(1U << 10)
#define XE_VCMD_HCP_SLICE_SAO_CHROMA		(1U << 11)
#define XE_VCMD_HCP_SLICE_SAO_LUMA		(1U << 12)
#define XE_VCMD_HCP_SLICE_MVD_L1_ZERO		(1U << 13)
#define XE_VCMD_HCP_SLICE_LOW_DELAY		(1U << 14)
#define XE_VCMD_HCP_SLICE_COLLOCATED_L0		(1U << 15)
#define XE_VCMD_HCP_SLICE_CHROMA_DENOM_SHIFT	16U
#define XE_VCMD_HCP_SLICE_LUMA_DENOM_SHIFT	19U
#define XE_VCMD_HCP_SLICE_CABAC_INIT		(1U << 22)
#define XE_VCMD_HCP_SLICE_MERGE_SHIFT		23U
#define XE_VCMD_HCP_SLICE_COLLOCATED_SHIFT	26U
#define XE_VCMD_HCP_SLICE_OFFSET_MASK		0xfU
#define XE_VCMD_HCP_SLICE_HEADER_MASK	0xffffU

/*
 * HCP_BSD_OBJECT: dword 1 the Indirect BSD Data Length (bytes), dword 2
 * the Indirect BSD Data Start Address (28:0, bytes from the indirect
 * bitstream object's address).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen90.xml
 * (HCP_BSD_OBJECT).
 */
#define XE_VCMD_HCP_BSD_START_MASK		0x1fffffffU

/*
 * The H.264 encode: the VDEnc commands and the MFX commands of the encode
 * of an AVC picture on the media GT's VCS0, the MI_STORE_REGISTER_MEM that
 * reads the frame's byte count, and the dwords and bits of the fields the
 * encode programs -- those the reference encoders set for a constant
 * quantizer, and those a Gen12.0 builder has set that mean the same on
 * Xe2.  The decode's lengths above stay as they are; the two encode
 * commands that are longer on Xe2 have their own names (ENCODE_DWORDS).
 * Mesa's xe2.xml takes most of these commands from the files it imports
 * (gen125.xml, gen120.xml, gen110.xml, gen90.xml, gen70.xml and older), so
 * the references below name xe2.xml, the file Mesa builds the Xe2 packers
 * from.
 */

/*
 * MI_STORE_REGISTER_MEM: MI Command Opcode 36, four dwords, DWord Length 2.
 * Dword 0 bit 19 is Add CS MMIO Start Offset: the register address is then
 * the offset from the start of the engine's own register block, and dword 1
 * holds that offset (bits 22:2); dwords 2 and 3 are the destination
 * address.  A register of the media GT (0x1c0000 up to 0x200000) is given
 * as its low fourteen bits with that bit set.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/gen110.xml
 * (MI_STORE_REGISTER_MEM); Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/common/hw/mhw_mi_impl.h (the relative register
 * address) and media_softlet/agnostic/Xe2_M_plus/Xe2_LPM_base/hw/
 * mhw_mmio_xe2_lpm_base.h (the frame byte count register).
 */
#define XE_VCMD_MI_STORE_REGISTER_MEM		0x12000002U
#define XE_VCMD_MI_STORE_REGISTER_MEM_DWORDS	4U
#define XE_VCMD_MI_SRM_MMIO_RELATIVE		(1U << 19)
#define XE_VCMD_MFC_BITSTREAM_BYTECOUNT_FRAME	0x8a0U

/*
 * MFX_PIPE_MODE_SELECT, dword 1, the bits of an encode: Codec Select (4,
 * Encode 1), Frame Statistics Stream Out Enable (6), Scaled Surface Enable
 * (7), Pre Deblocking Output Enable (8), Stream Out Enable (10), VDEnc Mode
 * (13) and Decoder Short Format Mode (17, the long format driver interface
 * 1); the Post Deblocking Output Enable (9) is above.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_PIPE_MODE_SELECT).
 */
#define XE_VCMD_MODE_CODEC_ENCODE		(1U << 4)
#define XE_VCMD_MODE_FRAME_STATISTICS		(1U << 6)
#define XE_VCMD_MODE_SCALED_SURFACE		(1U << 7)
#define XE_VCMD_MODE_PRE_DEBLOCKING		(1U << 8)
#define XE_VCMD_MODE_STREAM_OUT			(1U << 10)
#define XE_VCMD_MODE_VDENC			(1U << 13)
#define XE_VCMD_MODE_LONG_FORMAT		(1U << 17)

/*
 * MFX_SURFACE_STATE of an encode: Surface ID (dword 1, 3:0) is the
 * reference picture 0, the source input picture 4 or the reconstructed
 * down-scaled reference picture 5; the Y Offset for U(Cb) is dword 4 bits
 * 14:0 and the Y Offset for V(Cr) dword 5 bits 15:0 (the VDEnc surface
 * states below have the same two dwords).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_SURFACE_STATE, VDENC_SURFACE_STATE_FIELDS).
 */
#define XE_VCMD_SURFACE_ID_REFERENCE		0U
#define XE_VCMD_SURFACE_ID_SOURCE		4U
#define XE_VCMD_SURFACE_ID_SCALED_RECONSTRUCTION	5U
#define XE_VCMD_SURFACE_Y_OFFSET_U_MASK		0x7fffU
#define XE_VCMD_SURFACE_Y_OFFSET_V_MASK		0xffffU

/*
 * MFX_PIPE_BUF_ADDR_STATE and MFX_AVC_SLICE_STATE are longer on Xe2 than
 * the lengths the decode keeps: the encode's pipe buffer command is 68
 * dwords (dwords 65 to 67, a slice size stream-out destination, stay zero)
 * and its slice state 11 (dword 10 holds clamp values that stay zero).
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (the sizes of the two commands).
 */
#define XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_ENCODE_DWORDS	68U
#define XE_VCMD_MFX_AVC_SLICE_STATE_ENCODE_DWORDS	11U

/*
 * MFX_IND_OBJ_BASE_ADDR_STATE of an encode: the PAK bitstream object is the
 * fifth object (dword 21 on); each object is an address (two dwords), an
 * attributes dword (two dwords after the address) and an upper bound (two
 * dwords from the third).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_IND_OBJ_BASE_ADDR_STATE).
 */
#define XE_VCMD_IND_PAK_BSE_OBJECT		4U
#define XE_VCMD_IND_OBJECT_ATTRIBUTES		2U
#define XE_VCMD_IND_OBJECT_UPPER_BOUND		3U

/*
 * MFX_FQM_STATE: dword 1 the matrix (1:0, the same four values as the
 * MFX_QM_STATE's); dwords 2 to 33 the Forward Quantizer Matrix, 128 bytes of
 * sixteen-bit entries, four bytes to a dword from the low byte.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml (MFX_FQM_STATE).
 */
#define XE_VCMD_MFX_FQM_STATE			0x7008U
#define XE_VCMD_MFX_FQM_STATE_DWORDS		34U
#define XE_VCMD_MFX_FQM_BYTES			128U

/*
 * MFX_AVC_IMG_STATE, the fields an encode programs besides the decode's
 * above.
 *   dword 3: Rho Domain Rate Control Enable (13)
 *   dword 4: MB MV Format (8, follow the MB type 1), MV Unpacked Enable (12)
 *   dword 5: Intra MB Max Bit Control (0), Inter MB Max Bit Control (1),
 *            Frame Bitrate Max Report (2), Frame Bitrate Min Report (3),
 *            Force IPCM Control (7)
 *   dword 6: Intra MB Conformance Max Size (11:0) and Inter MB Conformance
 *            Max Size (27:16), in bits
 *   dword 10: Frame Bitrate Min (13:0), its Unit Mode (14) and Unit (15),
 *            Frame Bitrate Max (29:16), its Unit Mode (30) and Unit (31)
 *   dword 17: Extended Rho Domain Statistics Enable (8)
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_AVC_IMG_STATE).
 */
#define XE_VCMD_IMG_RHO_DOMAIN			(1U << 13)
#define XE_VCMD_IMG_MB_MV_FOLLOW		(1U << 8)
#define XE_VCMD_IMG_MV_UNPACKED			(1U << 12)
#define XE_VCMD_IMG_INTRA_MB_MAX_BIT		(1U << 0)
#define XE_VCMD_IMG_INTER_MB_MAX_BIT		(1U << 1)
#define XE_VCMD_IMG_BITRATE_MAX_REPORT		(1U << 2)
#define XE_VCMD_IMG_BITRATE_MIN_REPORT		(1U << 3)
#define XE_VCMD_IMG_FORCE_IPCM			(1U << 7)
#define XE_VCMD_IMG_INTRA_MB_SIZE_MASK		0xfffU
#define XE_VCMD_IMG_INTER_MB_SIZE_SHIFT		16U
#define XE_VCMD_IMG_INTER_MB_SIZE_MASK		0xfffU
#define XE_VCMD_IMG_BITRATE_MIN_UNIT_MODE	(1U << 14)
#define XE_VCMD_IMG_BITRATE_MIN_UNIT		(1U << 15)
#define XE_VCMD_IMG_BITRATE_MAX_SHIFT		16U
#define XE_VCMD_IMG_BITRATE_MAX_MASK		0x3fffU
#define XE_VCMD_IMG_BITRATE_MAX_UNIT_MODE	(1U << 30)
#define XE_VCMD_IMG_BITRATE_MAX_UNIT		(1U << 31)
#define XE_VCMD_IMG_EXTENDED_RHO_DOMAIN		(1U << 8)

/*
 * MFX_AVC_SLICE_STATE.  Dword 1: Slice Type (3:0, P 0, B 1, I 2).
 *   dword 2: Log2 Weight Denominator Luma (2:0) and Chroma (10:8), Number
 *            of Reference Pictures in Inter Prediction List 0 (21:16) and
 *            List 1 (29:24)
 *   dword 3: Slice Alpha C0 Offset Div2 (3:0) and Beta Offset Div2 (11:8),
 *            both signed, Slice Quantization Parameter (21:16), CABAC Init
 *            IDC (25:24), Disable Deblocking Filter Indicator (28:27),
 *            Direct Prediction Type (29, spatial 1), Weighted Prediction
 *            Indicator (31:30)
 *   dword 4: Slice Start MB Number (14:0), Slice Horizontal Position
 *            (23:16) and Vertical Position (31:24)
 *   dword 5: Next Slice Horizontal Position (7:0) and Vertical Position
 *            (23:16)
 *   dword 6: Slice ID (7:4), CABAC Zero Word Insertion Enable (12), Emulation
 *            Byte Slice Insert Enable (13), Slice Data Insertion Present
 *            (16), Header Insertion Present (17), Last Slice Group (19),
 *            Rate Control Panic Type (22, CBP panic 1), Rate Control
 *            Triggle Mode (29:28, loose 2), Reset Rate Control Counter
 *            (30)
 *   dword 7: Indirect PAK-BSE Data Start Address (28:0, bytes)
 *   dword 9: Round Intra (26:24) with its enable (27), Round Inter (30:28)
 *            with its enable (31)
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_AVC_SLICE_STATE).
 */
#define XE_VCMD_SLICE_TYPE_P			0U
#define XE_VCMD_SLICE_TYPE_B			1U
#define XE_VCMD_SLICE_TYPE_I			2U
#define XE_VCMD_SLICE_LOG2_CHROMA_SHIFT		8U
#define XE_VCMD_SLICE_L0_SHIFT			16U
#define XE_VCMD_SLICE_L1_SHIFT			24U
#define XE_VCMD_SLICE_OFFSET_MASK		0xfU
#define XE_VCMD_SLICE_BETA_SHIFT		8U
#define XE_VCMD_SLICE_QP_SHIFT			16U
#define XE_VCMD_SLICE_QP_MASK			0x3fU
#define XE_VCMD_SLICE_CABAC_INIT_SHIFT		24U
#define XE_VCMD_SLICE_DEBLOCKING_SHIFT		27U
#define XE_VCMD_SLICE_DIRECT_SPATIAL		(1U << 29)
#define XE_VCMD_SLICE_WEIGHTED_SHIFT		30U
#define XE_VCMD_SLICE_START_MASK		0x7fffU
#define XE_VCMD_SLICE_HPOS_SHIFT		16U
#define XE_VCMD_SLICE_VPOS_SHIFT		24U
#define XE_VCMD_SLICE_POSITION_MASK		0xffU
#define XE_VCMD_SLICE_NEXT_VPOS_SHIFT		16U
#define XE_VCMD_SLICE_ID_SHIFT			4U
#define XE_VCMD_SLICE_CABAC_ZERO_WORD		(1U << 12)
#define XE_VCMD_SLICE_EMULATION_INSERT		(1U << 13)
#define XE_VCMD_SLICE_DATA_INSERT		(1U << 16)
#define XE_VCMD_SLICE_HEADER_INSERT		(1U << 17)
#define XE_VCMD_SLICE_LAST			(1U << 19)
#define XE_VCMD_SLICE_PANIC_CBP			(1U << 22)
#define XE_VCMD_SLICE_TRIGGER_SHIFT		28U
#define XE_VCMD_SLICE_TRIGGER_LOOSE		2U
#define XE_VCMD_SLICE_RESET_COUNTER		(1U << 30)
#define XE_VCMD_SLICE_BSE_START_MASK		0x1fffffffU
#define XE_VCMD_SLICE_ROUND_INTRA_SHIFT		24U
#define XE_VCMD_SLICE_ROUND_INTRA_ENABLE	(1U << 27)
#define XE_VCMD_SLICE_ROUND_INTER_SHIFT		28U
#define XE_VCMD_SLICE_ROUND_INTER_ENABLE	(1U << 31)

/*
 * MFX_AVC_REF_IDX_STATE.  Dword 1 bit 0 is the Reference Picture List Select
 * (L0 0, L1 1); the 32 Reference List Entries are one byte each from dword
 * 2, four to a dword from the low byte.  An entry names the reference
 * picture by its place in MFX_PIPE_BUF_ADDR_STATE's references (bits 4:1,
 * so the place shifted left by one; bit 0 is the bottom field flag); 0x80 is
 * an entry no reference uses, and every entry past the active ones is that.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (MFX_AVC_REF_IDX_STATE) and src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_avc_ref_idx_state); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/common/codec/hal/enc/avc/
 * features/encode_avc_basic_feature.h (the layout of an entry).
 */
#define XE_VCMD_REF_IDX_ENTRIES			32U
#define XE_VCMD_REF_IDX_PLACE_SHIFT		1U
#define XE_VCMD_REF_IDX_UNUSED			0x80U

/*
 * MFX_PAK_INSERT_OBJECT: Command Type 3, Pipeline 2, Media Command Opcode
 * 0, SubOpcode A 2, SubOpcode B 8; its length is 2 plus the inserted
 * dwords (DWord Length is variable), so it has no length constant.  Dword
 * 1: Bitstream Start Reset (0), End of Slice (1), Last Header (2),
 * Emulation Byte Bits Insert Enable (3), Skip Emulation Byte Count (7:4),
 * Data Bits in Last DW (13:8, the valid bits of the last dword, 32 for a
 * full one), Slice Header Indicator (14), Header Length Excluded From Size
 * (15) and Data Byte Offset (17:16).  The bytes follow from dword 2.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/gen70.xml
 * (MFX_PAK_INSERT_OBJECT); Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (the opcode of the command).
 */
#define XE_VCMD_MFX_PAK_INSERT_OBJECT		0x7048U
#define XE_VCMD_PAK_INSERT_BITSTREAM_START_RESET	(1U << 0)
#define XE_VCMD_PAK_INSERT_END_OF_SLICE		(1U << 1)
#define XE_VCMD_PAK_INSERT_LAST_HEADER		(1U << 2)
#define XE_VCMD_PAK_INSERT_EMULATION		(1U << 3)
#define XE_VCMD_PAK_INSERT_SKIP_EMUL_SHIFT	4U
#define XE_VCMD_PAK_INSERT_DATABITS_SHIFT	8U
#define XE_VCMD_PAK_INSERT_SLICE_HEADER		(1U << 14)
#define XE_VCMD_PAK_INSERT_HEADER_LENGTH_EXCLUDED	(1U << 15)

/*
 * VD_PIPELINE_FLUSH, dword 1, the bits of an AVC VDEnc encode besides the
 * Parser Done (4) above: VDEnc Pipeline Done (1), MFX Pipeline Done (3)
 * and VDEnc Pipeline Command Flush (17).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VD_PIPELINE_FLUSH).
 */
#define XE_VCMD_VD_PIPELINE_FLUSH_VDENC_DONE	(1U << 1)
#define XE_VCMD_VD_PIPELINE_FLUSH_MFX_DONE	(1U << 3)
#define XE_VCMD_VD_PIPELINE_FLUSH_VDENC_COMMAND	(1U << 17)

/*
 * The opcodes of the VDEnc commands (Media Command Opcode 1) and their
 * packet lengths, in dwords.  VDENC_AVC_IMG_STATE is 26 dwords here: Mesa's
 * genxml has 20, and the last six are unnamed.  VDENC_CMD3 is 22 values of
 * a dword each from dword 1, the table the encoder takes for the
 * quantizer.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml and the files it
 * imports (the opcode fields and the "length" of each command below);
 * Intel media-driver intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/
 * Xe2_LPM/hw/vdbox/mhw_vdbox_vdenc_hwcmd_xe2_lpm.h (the size of
 * VDENC_AVC_IMG_STATE).
 */
#define XE_VCMD_VDENC_PIPE_MODE_SELECT		0x7080U
#define XE_VCMD_VDENC_SRC_SURFACE_STATE		0x7081U
#define XE_VCMD_VDENC_REF_SURFACE_STATE		0x7082U
#define XE_VCMD_VDENC_DS_REF_SURFACE_STATE	0x7083U
#define XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE	0x7084U
#define XE_VCMD_VDENC_AVC_IMG_STATE		0x7085U
#define XE_VCMD_VDENC_WALKER_STATE		0x7087U
#define XE_VCMD_VDENC_WEIGHTSOFFSETS_STATE	0x7088U
#define XE_VCMD_VDENC_CMD3			0x708aU
#define XE_VCMD_VDENC_CONTROL_STATE		0x708bU
#define XE_VCMD_VDENC_AVC_SLICE_STATE		0x708cU

#define XE_VCMD_VDENC_PIPE_MODE_SELECT_DWORDS	6U
#define XE_VCMD_VDENC_SRC_SURFACE_STATE_DWORDS	6U
#define XE_VCMD_VDENC_REF_SURFACE_STATE_DWORDS	6U
#define XE_VCMD_VDENC_DS_REF_SURFACE_STATE_DWORDS	10U
#define XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE_DWORDS	89U
#define XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS	26U
#define XE_VCMD_VDENC_WALKER_STATE_DWORDS	3U
#define XE_VCMD_VDENC_WEIGHTSOFFSETS_STATE_DWORDS	7U
#define XE_VCMD_VDENC_CMD3_DWORDS		23U
#define XE_VCMD_VDENC_CONTROL_STATE_DWORDS	2U
#define XE_VCMD_VDENC_AVC_SLICE_STATE_DWORDS	4U
#define XE_VCMD_VDENC_CMD3_VALUES		22U

/*
 * VDENC_CONTROL_STATE dword 1 bit 1: VDEnc Initialization.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_CONTROL_STATE).
 */
#define XE_VCMD_VDENC_INITIALIZATION		(1U << 1)

/*
 * VDENC_PIPE_MODE_SELECT.
 *   dword 1: Standard Select (3:0, AVC 2, as MFX_PIPE_MODE_SELECT's), Frame
 *            Statistics Stream Out Enable (5), TLB Prefetch Enable (7), PAK
 *            Chroma Sub Sampling Type (16:15, 4:2:0 1), Output Range
 *            Control After Color Space Conversion (17), Primary Channel
 *            Selection for RGB Encoding (22:21) and First Secondary
 *            Channel Selection (24:23)
 *   dword 2: HME Region Prefetch Enable (0), Top Prefetch Enable Mode
 *            (2:1), Left Prefetch At Wrap Around (3), Hz Shift 32 Minus 1
 *            (11:8), Number of Vertical Requests (19:16) and of
 *            Horizontal Requests (23:20)
 *   dword 3: Source Luma Packed Data TLB Prefetch Enable (0), Source Chroma
 *            TLB Prefetch Enable (1), Hz Shift 32 Minus 1 for the source
 *            (11:8) and Prefetch Offset for Source (27:24)
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_PIPE_MODE_SELECT).
 */
#define XE_VCMD_VDENC_MODE_FRAME_STATISTICS	(1U << 5)
#define XE_VCMD_VDENC_MODE_TLB_PREFETCH		(1U << 7)
#define XE_VCMD_VDENC_MODE_CHROMA_SHIFT		15U
#define XE_VCMD_VDENC_MODE_CHROMA_420		1U
#define XE_VCMD_VDENC_MODE_OUTPUT_RANGE		(1U << 17)
#define XE_VCMD_VDENC_MODE_RGB_PRIMARY_SHIFT	21U
#define XE_VCMD_VDENC_MODE_RGB_SECONDARY_SHIFT	23U
#define XE_VCMD_VDENC_MODE_HME_PREFETCH		(1U << 0)
#define XE_VCMD_VDENC_MODE_TOP_PREFETCH_SHIFT	1U
#define XE_VCMD_VDENC_MODE_LEFT_PREFETCH	(1U << 3)
#define XE_VCMD_VDENC_MODE_HZ_SHIFT_SHIFT	8U
#define XE_VCMD_VDENC_MODE_VERTICAL_SHIFT	16U
#define XE_VCMD_VDENC_MODE_HORIZONTAL_SHIFT	20U
#define XE_VCMD_VDENC_MODE_SOURCE_LUMA_TLB	(1U << 0)
#define XE_VCMD_VDENC_MODE_SOURCE_CHROMA_TLB	(1U << 1)
#define XE_VCMD_VDENC_MODE_SOURCE_HZ_SHIFT	8U
#define XE_VCMD_VDENC_MODE_SOURCE_OFFSET_SHIFT	24U

/*
 * VDENC_SRC_SURFACE_STATE, VDENC_REF_SURFACE_STATE and the first surface of
 * VDENC_DS_REF_SURFACE_STATE (dwords 2 to 5 of each; the second surface of
 * the down-scaled one is dwords 6 to 9 and stays zero).  The fields the
 * MFX_SURFACE_STATE above names have the same places: Width (dword 2, 17:4)
 * and Height (31:18), both less one; Tile Walk (dword 3, 0), Tiled Surface
 * (1) and Surface Pitch (19:3, bytes less one); Y Offset for U(Cb) (dword
 * 4) and for V(Cr) (dword 5).  Dword 2 bit 3 is the Color Space Selection
 * (the source sets it).  Dword 3 also has the Chroma Downsample Filter
 * Control (22:20) and the Surface Format (31:27, PLANAR_420_8 4).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_SRC_SURFACE_STATE, VDENC_REF_SURFACE_STATE,
 * VDENC_DS_REF_SURFACE_STATE, VDENC_SURFACE_STATE_FIELDS).
 */
#define XE_VCMD_VDENC_SURFACE_COLORSPACE	(1U << 3)
#define XE_VCMD_VDENC_SURFACE_FILTER_SHIFT	20U
#define XE_VCMD_VDENC_SURFACE_FORMAT_SHIFT	27U
#define XE_VCMD_VDENC_SURFACE_PLANAR_420_8	4U

/*
 * VDENC_PIPE_BUF_ADDR_STATE: the dword each buffer's address starts at (two
 * dwords, the low and the high; the attributes dword, with the MOCS in
 * XE_VCMD_ATTRIBUTES_MOCS_MASK, is two dwords after the address).  The
 * down-scaled references, the intra prediction row store and the collocated
 * motion vector write buffer are the ones an AVC encode with one reference
 * uses.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_PIPE_BUF_ADDR_STATE, VDENC_PICTURE, VDENC_SURFACE_CONTROL_BITS).
 */
#define XE_VCMD_VDENC_BUF_DS_FWD_REF0		1U
#define XE_VCMD_VDENC_BUF_DS_FWD_REF1		4U
#define XE_VCMD_VDENC_BUF_DS_BWD_REF0		7U
#define XE_VCMD_VDENC_BUF_ORIGINAL		10U
#define XE_VCMD_VDENC_BUF_STREAM_IN		13U
#define XE_VCMD_VDENC_BUF_ROW_STORE		16U
#define XE_VCMD_VDENC_BUF_COLOCATED_READ	19U
#define XE_VCMD_VDENC_BUF_FWD_REF0		22U
#define XE_VCMD_VDENC_BUF_FWD_REF1		25U
#define XE_VCMD_VDENC_BUF_FWD_REF2		28U
#define XE_VCMD_VDENC_BUF_BWD_REF0		31U
#define XE_VCMD_VDENC_BUF_STATISTICS		34U
#define XE_VCMD_VDENC_BUF_DS_FWD_REF0_4X	37U
#define XE_VCMD_VDENC_BUF_DS_FWD_REF1_4X	40U
#define XE_VCMD_VDENC_BUF_DS_BWD_REF0_4X	43U
#define XE_VCMD_VDENC_BUF_LCU_PAK_OBJECT	46U
#define XE_VCMD_VDENC_BUF_SCALED_8X		49U
#define XE_VCMD_VDENC_BUF_SCALED_4X		52U
#define XE_VCMD_VDENC_BUF_INTRA_ROW_STORE	77U
#define XE_VCMD_VDENC_BUF_COLOCATED_WRITE	83U
#define XE_VCMD_VDENC_BUF_ADDITIONAL_DS		86U

/*
 * VDENC_AVC_IMG_STATE.  The fields below are where the Intel media
 * driver's description of Xe2 puts them; Mesa's genxml has the
 * picture height and width as sixteen-bit fields (15:0 and 31:16) and the
 * number of L1 references as four bits (27:24), and has no field at dword
 * 12 bit 29.
 *   dword 1: Picture Type (3:2, I 0, P 1, B 2), Transform 8x8 Flag (4),
 *            Colloc MV WR En (5), Subpel Mode (7:6)
 *   dword 2: Colloc MV RD En (13), Bidirectional Weight (23:18)
 *   dword 3: Picture Height Minus One (7:0), Picture Width (24:16), in
 *            macroblocks
 *   dword 5: Fwd Ref Idx 0 (3:0), Bwd Ref Idx 0 (7:4), Fwd Ref Idx 1 (11:8),
 *            Fwd Ref Idx 2 (19:16), Number of L0 References Minus One
 *            (23:20), Number of L1 References Minus One (26:24)
 *   dword 12: Min Qp (7:0), Max Qp (15:8), Num B Frames Between Fwd And Bwd
 *            (30:29)
 *   dword 14: Qp Prime Y (7:0), Trellis Quant En (19)
 *   dwords 15 to 19: POC Number for the current picture, Fwd Ref 0, 1, 2
 *            and Bwd Ref 0, one each, in bits 15:8
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_vdenc_hwcmd_xe2_lpm.h (VDENC_AVC_IMG_STATE_CMD); Mesa 26.3.1
 * src/intel/genxml/gen125.xml (VDENC_AVC_IMG_STATE) and
 * src/intel/vulkan/genX_cmd_video_enc.c (anv_vdenc_h264_picture_type).
 */
#define XE_VCMD_VDENC_IMG_PICTURE_SHIFT		2U
#define XE_VCMD_VDENC_IMG_PICTURE_I		0U
#define XE_VCMD_VDENC_IMG_PICTURE_P		1U
#define XE_VCMD_VDENC_IMG_PICTURE_B		2U
#define XE_VCMD_VDENC_IMG_TRANSFORM_8X8		(1U << 4)
#define XE_VCMD_VDENC_IMG_COLOCATED_WRITE	(1U << 5)
#define XE_VCMD_VDENC_IMG_SUBPEL_SHIFT		6U
#define XE_VCMD_VDENC_IMG_COLOCATED_READ	(1U << 13)
#define XE_VCMD_VDENC_IMG_BIDIR_WEIGHT_SHIFT	18U
#define XE_VCMD_VDENC_IMG_HEIGHT_MASK		0xffU
#define XE_VCMD_VDENC_IMG_WIDTH_SHIFT		16U
#define XE_VCMD_VDENC_IMG_WIDTH_MASK		0x1ffU
#define XE_VCMD_VDENC_IMG_FWD_REF0_SHIFT	0U
#define XE_VCMD_VDENC_IMG_BWD_REF0_SHIFT	4U
#define XE_VCMD_VDENC_IMG_FWD_REF1_SHIFT	8U
#define XE_VCMD_VDENC_IMG_FWD_REF2_SHIFT	16U
#define XE_VCMD_VDENC_IMG_L0_SHIFT		20U
#define XE_VCMD_VDENC_IMG_L1_SHIFT		24U
#define XE_VCMD_VDENC_IMG_L1_MASK		0x7U
#define XE_VCMD_VDENC_IMG_MAX_QP_SHIFT		8U
#define XE_VCMD_VDENC_IMG_B_FRAMES_SHIFT	29U
#define XE_VCMD_VDENC_IMG_TRELLIS		(1U << 19)
#define XE_VCMD_VDENC_IMG_POC_SHIFT		8U

/*
 * VDENC_AVC_SLICE_STATE.  Dword 1: Round Intra (2:0) with its enable (3),
 * Round Inter (6:4) with its enable (7).  Dword 3: Log2 Weight Denominator
 * Luma (2:0).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_AVC_SLICE_STATE).
 */
#define XE_VCMD_VDENC_SLICE_ROUND_INTRA_ENABLE	(1U << 3)
#define XE_VCMD_VDENC_SLICE_ROUND_INTER_SHIFT	4U
#define XE_VCMD_VDENC_SLICE_ROUND_INTER_ENABLE	(1U << 7)

/*
 * VDENC_WALKER_STATE.  Dword 1: MB/LCU Start Y Position (8:0), Start X
 * Position (24:16) and First Super Slice (28).  Dword 2: Next Slice MB Start
 * Y Position (9:0) and MB/LCU Start X Position (25:16).
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_WALKER_STATE).
 */
#define XE_VCMD_VDENC_WALKER_START_X_SHIFT	16U
#define XE_VCMD_VDENC_WALKER_FIRST_SLICE	(1U << 28)
#define XE_VCMD_VDENC_WALKER_NEXT_Y_MASK	0x3ffU
#define XE_VCMD_VDENC_WALKER_NEXT_X_SHIFT	16U

/*
 * VDENC_WEIGHTSOFFSETS_STATE: one byte for each of the weights and offsets
 * of the luma, from dword 1: Weights Forward Reference 0 (7:0), Offset
 * Forward Reference 0 (15:8), Weights Forward Reference 1 (23:16), Offset
 * (31:24); dword 2: Weights Forward Reference 2 (7:0), its offset (15:8),
 * Weights Backward Reference 0 (23:16) and its offset (31:24).  The Cb and
 * Cr weights and offsets (dwords 3 to 6) stay zero.
 *
 * Values referenced: Mesa 26.3.1 src/intel/genxml/xe2.xml
 * (VDENC_WEIGHTSOFFSETS_STATE).
 */
#define XE_VCMD_VDENC_WEIGHTS_OFFSET_SHIFT	8U
#define XE_VCMD_VDENC_WEIGHTS_REF1_SHIFT	16U
#define XE_VCMD_VDENC_WEIGHTS_BWD_SHIFT		16U

#endif
