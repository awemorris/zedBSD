/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 3D pipeline commands and state the executor's draws write: the
 * command opcodes and lengths, the field values, and pure packers of the
 * commands whose layout Xe2 changed from the generation before it, so the
 * host can compare their words with the hardware's layout.
 *
 * A 3D command's header dword is the command type (3) and subtype (3) in
 * bits 31:27, the opcode in bits 26:24 and the sub-opcode in bits 23:16 --
 * the high sixteen bits below -- and the length (the dwords less two) in
 * the low bits.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GENXML_3D_H
#define DRIVERS_GPU_XE_VK_VK_GENXML_3D_H

#include <stdint.h>

/* Builds a 3D command's header from its high sixteen bits and its total dwords. */
#define XE2_3D_HEADER(opcode, dwords)	(((uint32_t)(opcode) << 16) | ((uint32_t)(dwords) - 2U))

/*
 * The commands' high sixteen bits and their lengths in dwords.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (the opcode, sub-opcode and length of each command named).
 */
#define XE2_CMD_VF_STATISTICS			0x680bU
#define XE2_CMD_DEPTH_BUFFER			0x7805U
#define XE2_CMD_STENCIL_BUFFER			0x7806U
#define XE2_CMD_HIER_DEPTH_BUFFER		0x7807U
#define XE2_CMD_VERTEX_BUFFERS			0x7808U
#define XE2_CMD_VERTEX_ELEMENTS			0x7809U
#define XE2_CMD_INDEX_BUFFER			0x780aU
#define XE2_CMD_VF				0x780cU
#define XE2_CMD_MULTISAMPLE			0x780dU
#define XE2_CMD_CC_STATE_POINTERS		0x780eU
#define XE2_CMD_SCISSOR_STATE_POINTERS		0x780fU
#define XE2_CMD_VS				0x7810U
#define XE2_CMD_GS				0x7811U
#define XE2_CMD_CLIP				0x7812U
#define XE2_CMD_SF				0x7813U
#define XE2_CMD_WM				0x7814U
#define XE2_CMD_CONSTANT_VS			0x7815U
#define XE2_CMD_CONSTANT_GS			0x7816U
#define XE2_CMD_CONSTANT_PS			0x7817U
#define XE2_CMD_SAMPLE_MASK			0x7818U
#define XE2_CMD_CONSTANT_HS			0x7819U
#define XE2_CMD_CONSTANT_DS			0x781aU
#define XE2_CMD_HS				0x781bU
#define XE2_CMD_TE				0x781cU
#define XE2_CMD_DS				0x781dU
#define XE2_CMD_STREAMOUT			0x781eU
#define XE2_CMD_SBE				0x781fU
#define XE2_CMD_PS				0x7820U
#define XE2_CMD_VIEWPORT_STATE_POINTERS_SF_CLIP	0x7821U
#define XE2_CMD_CPS_POINTERS			0x7822U
#define XE2_CMD_VIEWPORT_STATE_POINTERS_CC	0x7823U
#define XE2_CMD_BLEND_STATE_POINTERS		0x7824U
#define XE2_CMD_BINDING_TABLE_POINTERS_VS	0x7826U
#define XE2_CMD_BINDING_TABLE_POINTERS_HS	0x7827U
#define XE2_CMD_BINDING_TABLE_POINTERS_DS	0x7828U
#define XE2_CMD_BINDING_TABLE_POINTERS_GS	0x7829U
#define XE2_CMD_BINDING_TABLE_POINTERS_PS	0x782aU
#define XE2_CMD_SAMPLER_STATE_POINTERS_VS	0x782bU
#define XE2_CMD_SAMPLER_STATE_POINTERS_GS	0x782eU
#define XE2_CMD_SAMPLER_STATE_POINTERS_PS	0x782fU
#define XE2_CMD_VF_INSTANCING			0x7849U
#define XE2_CMD_VF_SGVS				0x784aU
#define XE2_CMD_VF_TOPOLOGY			0x784bU
#define XE2_CMD_WM_CHROMAKEY			0x784cU
#define XE2_CMD_PS_BLEND			0x784dU
#define XE2_CMD_WM_DEPTH_STENCIL		0x784eU
#define XE2_CMD_PS_EXTRA			0x784fU
#define XE2_CMD_RASTER				0x7850U
#define XE2_CMD_SBE_SWIZ			0x7851U
#define XE2_CMD_WM_HZ_OP			0x7852U
#define XE2_CMD_VF_SGVS_2			0x7856U
#define XE2_CMD_VFG				0x7857U
#define XE2_CMD_URB_ALLOC_VS			0x7858U
#define XE2_CMD_URB_ALLOC_HS			0x7859U
#define XE2_CMD_URB_ALLOC_DS			0x785aU
#define XE2_CMD_URB_ALLOC_GS			0x785bU
#define XE2_CMD_PRIMITIVE_REPLICATION		0x786cU
#define XE2_CMD_DEPTH_BOUNDS			0x7871U
#define XE2_CMD_MESH_CONTROL			0x7877U
#define XE2_CMD_TASK_CONTROL			0x787cU
#define XE2_CMD_DRAWING_RECTANGLE		0x7900U
#define XE2_CMD_POLY_STIPPLE_OFFSET		0x7906U
#define XE2_CMD_LINE_STIPPLE			0x7908U
#define XE2_CMD_AA_LINE_PARAMETERS		0x790aU
#define XE2_CMD_PUSH_CONSTANT_ALLOC_VS		0x7912U
#define XE2_CMD_PUSH_CONSTANT_ALLOC_HS		0x7913U
#define XE2_CMD_PUSH_CONSTANT_ALLOC_DS		0x7914U
#define XE2_CMD_PUSH_CONSTANT_ALLOC_GS		0x7915U
#define XE2_CMD_PUSH_CONSTANT_ALLOC_PS		0x7916U
#define XE2_CMD_SAMPLE_PATTERN			0x791cU
#define XE2_CMD_3DPRIMITIVE			0x7b00U

#define XE2_DEPTH_BUFFER_DWORDS			8U
#define XE2_STENCIL_BUFFER_DWORDS		8U
#define XE2_HIER_DEPTH_BUFFER_DWORDS		5U
#define XE2_VERTEX_BUFFER_STATE_DWORDS		4U
#define XE2_VERTEX_ELEMENT_STATE_DWORDS		2U
#define XE2_INDEX_BUFFER_DWORDS			5U
#define XE2_VF_DWORDS				2U
#define XE2_MULTISAMPLE_DWORDS			2U
#define XE2_POINTERS_DWORDS			2U
#define XE2_VS_DWORDS				9U
#define XE2_GS_DWORDS				10U
#define XE2_CLIP_DWORDS				4U
#define XE2_SF_DWORDS				4U
#define XE2_WM_DWORDS				2U
#define XE2_CONSTANT_DWORDS			11U
#define XE2_SAMPLE_MASK_DWORDS			2U
#define XE2_HS_DWORDS				8U
#define XE2_TE_DWORDS				5U
#define XE2_DS_DWORDS				11U
#define XE2_STREAMOUT_DWORDS			5U
#define XE2_SBE_DWORDS				6U
#define XE2_PS_DWORDS				12U
#define XE2_VF_INSTANCING_DWORDS		3U
#define XE2_VF_SGVS_DWORDS			2U
#define XE2_VF_TOPOLOGY_DWORDS			2U
#define XE2_WM_CHROMAKEY_DWORDS			2U
#define XE2_PS_BLEND_DWORDS			2U
#define XE2_WM_DEPTH_STENCIL_DWORDS		4U
#define XE2_PS_EXTRA_DWORDS			2U
#define XE2_RASTER_DWORDS			5U
#define XE2_SBE_SWIZ_DWORDS			11U
#define XE2_WM_HZ_OP_DWORDS			6U
#define XE2_VF_SGVS_2_DWORDS			3U
#define XE2_VFG_DWORDS				4U
#define XE2_URB_ALLOC_DWORDS			3U
#define XE2_PRIMITIVE_REPLICATION_DWORDS	6U
#define XE2_DEPTH_BOUNDS_DWORDS			4U
#define XE2_MESH_CONTROL_DWORDS			3U
#define XE2_TASK_CONTROL_DWORDS			3U
#define XE2_DRAWING_RECTANGLE_DWORDS		4U
#define XE2_POLY_STIPPLE_OFFSET_DWORDS		2U
#define XE2_LINE_STIPPLE_DWORDS			3U
#define XE2_AA_LINE_PARAMETERS_DWORDS		3U
#define XE2_PUSH_CONSTANT_ALLOC_DWORDS		2U
#define XE2_SAMPLE_PATTERN_DWORDS		9U
#define XE2_3DPRIMITIVE_DWORDS			10U
#define XE2_VF_STATISTICS_DWORDS		1U

/*
 * The sizes of the state the dynamic heap holds: one colour calculator
 * state, the blend state's header dword and an entry for each render
 * target, a viewport for the colour calculator, and the coarse pixel state.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (COLOR_CALC_STATE, BLEND_STATE, BLEND_STATE_ENTRY,
 * CC_VIEWPORT, CPS_STATE).
 */
#define XE2_COLOR_CALC_STATE_DWORDS		6U
#define XE2_BLEND_STATE_DWORDS			1U
#define XE2_BLEND_STATE_ENTRY_DWORDS		2U
#define XE2_CC_VIEWPORT_DWORDS			2U
#define XE2_CPS_STATE_BYTES			32U

/*
 * MI commands of a 3D batch: the no-op, a register written with an
 * immediate (MI_LOAD_REGISTER_IMM of n registers, two dwords each).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (MI_NOOP; MI_LOAD_REGISTER_IMM: MI command opcode 34, length
 * bias 2).
 */
#define XE2_MI_NOOP				0U
#define XE2_MI_LOAD_REGISTER_IMM(count)		((34U << 23) | (2U * (uint32_t)(count) - 1U))

/*
 * 3D_Prim_Topo_Type of Vulkan's list, strip and fan topologies, and of the
 * screen-space rectangle a copy or a fill draws without a vertex shader.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3D_Prim_Topo_Type).
 */
#define XE2_3DPRIM_POINTLIST			1U
#define XE2_3DPRIM_LINELIST			2U
#define XE2_3DPRIM_LINESTRIP			3U
#define XE2_3DPRIM_TRILIST			4U
#define XE2_3DPRIM_TRISTRIP			5U
#define XE2_3DPRIM_TRIFAN			6U
#define XE2_3DPRIM_LINELIST_ADJ			9U
#define XE2_3DPRIM_LINESTRIP_ADJ		10U
#define XE2_3DPRIM_TRILIST_ADJ			11U
#define XE2_3DPRIM_TRISTRIP_ADJ			12U
#define XE2_3DPRIM_RECTLIST			15U

/*
 * 3DPRIMITIVE, in its extended form of ten dwords: dword 0 bit 10
 * Indirect Parameter Enable, bit 11 Extended Parameters Present (the last
 * three dwords are read), bit 13 TBIMR
 * Enable (left clear: no tile-based immediate mode rendering); dword 1 bit
 * 8 the random (indexed) vertex access.  The registers an indirect draw
 * loads, and extended parameter 0.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DPRIMITIVE, 3DPRIMITIVE_EXTENDED) and
 * src/intel/vulkan/genX_cmd_draw.c (the
 * 3DPRIM_* registers at 0x2430 to 0x2440, and 0x2690 for extended
 * parameter 0).
 */
#define XE2_3DPRIMITIVE_INDIRECT		(1U << 10)
#define XE2_3DPRIMITIVE_EXTENDED		(1U << 11)
#define XE2_3DPRIMITIVE_RANDOM			(1U << 8)
#define XE2_REG_3DPRIM_START_VERTEX		0x2430U
#define XE2_REG_3DPRIM_VERTEX_COUNT		0x2434U
#define XE2_REG_3DPRIM_INSTANCE_COUNT		0x2438U
#define XE2_REG_3DPRIM_START_INSTANCE		0x243cU
#define XE2_REG_3DPRIM_BASE_VERTEX		0x2440U
#define XE2_REG_3DPRIM_XP0			0x2690U

/*
 * 3D_Vertex_Component_Control, and the fields of VERTEX_BUFFER_STATE
 * dword 0 (the buffer index in bits 31:26, L3 Bypass Disable in bit 25,
 * the MOCS in bits 22:16, Address Modify Enable in bit 14, the pitch in
 * bits 11:0) and VERTEX_ELEMENT_STATE dword 0 (the buffer index in bits
 * 31:26, Valid in bit 25, the format in bits 24:16, the offset in bits
 * 11:0), and 3DSTATE_INDEX_BUFFER dword 1 (the MOCS in bits 6:0, the
 * format in bits 9:8, L3 Bypass Disable in bit 11).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3D_Vertex_Component_Control, VERTEX_BUFFER_STATE,
 * VERTEX_ELEMENT_STATE, 3DSTATE_INDEX_BUFFER).
 */
#define XE2_VFCOMP_STORE_SRC			1U
#define XE2_VFCOMP_STORE_0			2U
#define XE2_VFCOMP_STORE_1_FP			3U
#define XE2_VFCOMP_STORE_1_INT			4U
#define XE2_VERTEX_BUFFER_L3_BYPASS_DISABLE	(1U << 25)
#define XE2_VERTEX_BUFFER_MODIFY		(1U << 14)
#define XE2_VERTEX_ELEMENT_VALID		(1U << 25)
#define XE2_INDEX_BYTE				0U
#define XE2_INDEX_WORD				1U
#define XE2_INDEX_DWORD				2U
#define XE2_INDEX_FORMAT_SHIFT			8U
#define XE2_INDEX_BUFFER_L3_BYPASS_DISABLE	(1U << 11)

/*
 * 3DSTATE_VF_SGVS dword 1: the vertex ID into component 0 of the element
 * in bits 5:0 (enable bit 15), the instance ID into component 0 of the
 * element in bits 21:16 (enable bit 31).  3DSTATE_VF_SGVS_2 dword 1:
 * extended parameter 0 into the component in bits 14:13 of the element in
 * bits 5:0 (enable bit 15), extended parameter 1 into the component in bits
 * 30:29 of the element in bits 21:16 (enable bit 31), bit 28 taking the
 * draw's start instance for it.  3DSTATE_VF_INSTANCING dword 1 bit 8, the
 * element steps per instance.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_VF_SGVS, 3DSTATE_VF_SGVS_2, 3DSTATE_VF_INSTANCING).
 */
#define XE2_SGVS_VERTEX_ID_ENABLE		(1U << 15)
#define XE2_SGVS_INSTANCE_ID_SHIFT		16U
#define XE2_SGVS_INSTANCE_ID_ENABLE		(1U << 31)
#define XE2_SGVS2_XP0_COMPONENT_SHIFT		13U
#define XE2_SGVS2_XP0_ENABLE			(1U << 15)
#define XE2_SGVS2_XP1_ELEMENT_SHIFT		16U
#define XE2_SGVS2_XP1_START_INSTANCE		(1U << 28)
#define XE2_SGVS2_XP1_COMPONENT_SHIFT		29U
#define XE2_SGVS2_XP1_ENABLE			(1U << 31)
#define XE2_VF_INSTANCING_ENABLE		(1U << 8)

/*
 * 3DSTATE_VF dword 0: bit 8 Indexed Draw Cut Index Enable, bit 12 Geometry
 * Distribution Enable (the vertex fetch work is spread by 3DSTATE_VFG).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_VF).
 */
#define XE2_VF_CUT_INDEX_ENABLE			(1U << 8)
#define XE2_VF_GEOMETRY_DISTRIBUTION		(1U << 12)

/*
 * 3DSTATE_VFG: dword 1 bit 3 List Cut Index Enable, bit 4 the distribution
 * mode (0, round robin strict), bits 1:0 the granularity (0, the batch; 1, whole instances);
 * dwords 2 and 3 the batch size scales of the lists of one, two, three and
 * more vertices (bits 2:0, 10:8, 18:16, 26:24 of dword 2), the strips and
 * the patches (bits 2:0 and 10:8 of dword 3) and the patch multiplier
 * (bits 20:16 of dword 3).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_VFG) and src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_vfg: the scales 2, 1, 2, 0, 3 and 1 and the multiplier
 * 31).
 */
#define XE2_VFG_INSTANCE_GRANULARITY		1U
#define XE2_VFG_LIST_CUT_INDEX			(1U << 3)
#define XE2_VFG_LIST_SCALES			((2U << 0) | (1U << 8) | (2U << 16) | (0U << 24))
#define XE2_VFG_STRIP_PATCH_SCALES		((3U << 0) | (1U << 8) | (31U << 16))

/*
 * The URB: allocations in 8 KiB chunks, entries in 64-byte units.  The
 * push constant space is 32 KiB, the first four chunks; the vertex stage
 * takes the chunks after it, at least 64 and at most 3832 entries, and a
 * geometry stage the chunks after the vertex stage's, at least 2 and at
 * most 1548 entries.
 *
 * Values referenced: Mesa 25.0.7 src/intel/common/intel_urb_config.c
 * (intel_get_urb_config: 8 KiB chunks, the geometry stage's two entries
 * at least), src/intel/dev/intel_device_info.c (GFX8_FEATURES
 * max_constant_urb_size_kb 32; XEHP_URB_MIN_MAX_ENTRIES vertex 64 to 3832
 * and geometry 1548, which XE2_FEATURES keeps).
 */
#define XE2_URB_CHUNK_KB			8U
#define XE2_URB_PUSH_CONSTANT_KB		32U
#define XE2_URB_VS_START_CHUNK			(XE2_URB_PUSH_CONSTANT_KB / XE2_URB_CHUNK_KB)
#define XE2_URB_VS_MIN_ENTRIES			64U
#define XE2_URB_VS_MAX_ENTRIES			3832U
#define XE2_URB_GS_MIN_ENTRIES			2U
#define XE2_URB_GS_MAX_ENTRIES			1548U

/*
 * The hardware configuration table's key of the URB's size in KiB (one
 * slice), which a GuC of Xe2 reports.
 *
 * Value referenced: Mesa 25.0.7 src/intel/dev/intel_hwconfig_types.h
 * (the URB size per slice in KB, key 68) and intel_hwconfig.c (which takes
 * it as the URB size on version 12.5 and later).
 */
#define XE2_HWCONFIG_URB_KB			68U

/*
 * 3DSTATE_SF dword 2 bits 30:29, the URB dereference block size (0, 32
 * entries; 1, one primitive's, which a geometry stage as the last stage
 * wants); dword 3: the point width in bits 10:0 (u8.3, 8 is 1.0), bit 11
 * the width from state rather than from the vertex, the triangle fan's
 * provoking vertex in bits 26:25.  3DSTATE_CLIP dword 2: bit 8 the
 * non-perspective barycentrics, the fan's provoking vertex in bits 1:0;
 * dword 3 bit 5 the forced render target array index 0.  The second vertex
 * of each triangle provokes a fan (Vulkan's first-vertex convention).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_SF, 3DSTATE_CLIP).
 */
#define XE2_SF_DEREF_PER_POLY			(1U << 29)
#define XE2_SF_POINT_WIDTH_ONE			8U
#define XE2_SF_POINT_WIDTH_FROM_STATE		(1U << 11)
#define XE2_SF_FAN_PROVOKING_SHIFT		25U
#define XE2_CLIP_FAN_PROVOKING_SHIFT		0U
#define XE2_FAN_PROVOKING_SECOND		1U
#define XE2_CLIP_VIEWPORT_XY_TEST		(1U << 28)
#define XE2_CLIP_NON_PERSPECTIVE_BARYCENTRIC	(1U << 8)
#define XE2_CLIP_FORCE_ZERO_RTA_INDEX		(1U << 5)

/*
 * 3DSTATE_RASTER dword 1: the cull modes (bits 17:16), the front winding
 * (bit 21), the API mode (bits 23:22, 2 for DX10.1 and later), the
 * multisample rasterization (bit 12), the depth offsets of the solid,
 * wireframe and point fills (bits 9:7), the front and back fill modes
 * (bits 6:5 and 4:3), the scissor (bit 1), and the far and near clip
 * tests (bits 0 and 26).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_RASTER).
 */
#define XE2_CULLMODE_BOTH			0U
#define XE2_CULLMODE_NONE			1U
#define XE2_CULLMODE_FRONT			2U
#define XE2_CULLMODE_BACK			3U
#define XE2_RASTER_CULL_SHIFT			16U
#define XE2_RASTER_FRONT_CCW_SHIFT		21U
#define XE2_RASTER_API_DX101			(2U << 22)
#define XE2_RASTER_DX_MULTISAMPLE_ENABLE	(1U << 12)
#define XE2_RASTER_DEPTH_OFFSET_ALL		((1U << 7) | (1U << 8) | (1U << 9))
#define XE2_RASTER_FRONT_FILL_SHIFT		5U
#define XE2_RASTER_BACK_FILL_SHIFT		3U
#define XE2_RASTER_FILL_MODE_MASK		3U
#define XE2_RASTER_SCISSOR_ENABLE		(1U << 1)
#define XE2_RASTER_Z_FAR_CLIP			(1U << 0)
#define XE2_RASTER_Z_NEAR_CLIP			(1U << 26)

/*
 * 3DSTATE_MULTISAMPLE dword 1 bits 3:1, the log2 of the samples, and
 * 3DSTATE_STREAMOUT dword 1 bit 30, API Rendering Disable (rasterizer
 * discard).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_MULTISAMPLE, 3DSTATE_STREAMOUT).
 */
#define XE2_MULTISAMPLE_COUNT_SHIFT		1U
#define XE2_STREAMOUT_RENDERING_DISABLE		(1U << 30)

/*
 * The sample positions of 3DSTATE_SAMPLE_PATTERN: the one sample at the
 * pixel's centre and the two at the standard places (dword 8), and the
 * four standard places (dword 7), as 4-bit x and y in sixteenths.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_SAMPLE_PATTERN) and src/intel/common/intel_sample_positions.h
 * (the 1x, 2x and 4x positions).
 */
#define XE2_SAMPLE_PATTERN_1X_CENTRE		((8U << 20) | (8U << 16))
#define XE2_SAMPLE_PATTERN_2X			((0x44U << 8) | 0xccU)
#define XE2_SAMPLE_PATTERN_4X			((0xaeU << 24) | (0x2aU << 16) | (0xe6U << 8) | 0x62U)

/*
 * 3DSTATE_WM dword 1: Statistics Enable (bit 31), Early Depth/Stencil
 * Control (bits 22:21: PSEXEC 1 tests after the shader, PREPS 2 before it
 * killing the fragments that fail), the barycentric modes (the perspective
 * pixel bit 11, the linear pixel bit 14), the AA line width (bit 6, 1.0)
 * and the walking granularity (bits 25:24, 2 for 64x64 pixels, the
 * hardware's default).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_WM).
 */
#define XE2_WM_STATISTICS			(1U << 31)
#define XE2_WM_EDSC_PSEXEC			(1U << 21)
#define XE2_WM_EDSC_PREPS			(2U << 21)
#define XE2_WM_BARYCENTRIC_PERSPECTIVE_PIXEL	(1U << 11)
#define XE2_WM_BARYCENTRIC_LINEAR_PIXEL		(1U << 14)
#define XE2_WM_LINE_AA_WIDTH_1_0		(1U << 6)
#define XE2_WM_WALK_64X64			(2U << 24)

/*
 * 3DSTATE_SBE dword 1: Attribute Swizzle Enable (bit 21), the attributes
 * (bits 27:22), Force Vertex URB Entry Read Length and Offset (bits 29 and
 * 28), the point sprite origin (bit 20, 0 the upper left), the read length
 * (bits 15:11) and offset (bits 10:5), the primitive ID override's
 * components (bits 19:16) and attribute (bits 4:0).  An attribute of
 * 3DSTATE_SBE_SWIZ taking the primitive ID: the constant source 3 (bits
 * 10:9) on all four components (bits 15:12).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_SBE, SF_OUTPUT_ATTRIBUTE_DETAIL).
 */
#define XE2_SBE_FORCE_READ_LENGTH		(1U << 29)
#define XE2_SBE_FORCE_READ_OFFSET		(1U << 28)
#define XE2_SBE_ATTRIBUTES_SHIFT		22U
#define XE2_SBE_SWIZZLE_ENABLE			(1U << 21)
#define XE2_SBE_READ_LENGTH_SHIFT		11U
#define XE2_SBE_READ_OFFSET_SHIFT		5U
#define XE2_SBE_PRIMITIVE_ID_OVERRIDE_XYZW	(0xfU << 16)
#define XE2_SBE_SWIZ_PRIMITIVE_ID		((3U << 9) | (0xfU << 12))

/*
 * 3DSTATE_PS_EXTRA dword 1: Pixel Shader Valid (bit 31), oMask Present
 * (bit 29), Kills Pixel (bit 28), Computed Depth Mode (bits 27:26, 1 the
 * depth written as is), Uses Source Depth (bit 24) and Source W (bit 23),
 * Has UAV (bit 2), Input Coverage Mask State (bits 1:0, 1 normal).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_PS_EXTRA).
 */
#define XE2_PS_EXTRA_VALID			(1U << 31)
#define XE2_PS_EXTRA_OMASK			(1U << 29)
#define XE2_PS_EXTRA_KILLS_PIXEL		(1U << 28)
#define XE2_PS_EXTRA_COMPUTED_DEPTH		(1U << 26)
#define XE2_PS_EXTRA_USES_SOURCE_DEPTH		(1U << 24)
#define XE2_PS_EXTRA_USES_SOURCE_W		(1U << 23)
#define XE2_PS_EXTRA_HAS_UAV			(1U << 2)
#define XE2_PS_EXTRA_COVERAGE_MASK_NORMAL	(1U << 0)

/*
 * 3DSTATE_PS_BLEND dword 1 and BLEND_STATE: alpha to coverage, the
 * writeable render target, the blend enable and the factors and functions,
 * the independent alpha; BLEND_STATE_ENTRY: the factors and functions,
 * the write disables, the logic op, the colour clamp to the target's
 * format.  BLENDFACTOR and BLENDFUNCTION.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_PS_BLEND, BLEND_STATE, BLEND_STATE_ENTRY,
 * COLOR_CALC_STATE, 3D_Color_Buffer_Blend_Factor,
 * 3D_Color_Buffer_Blend_Function).
 */
#define XE2_PS_BLEND_ALPHA_TO_COVERAGE		(1U << 31)
#define XE2_PS_BLEND_HAS_WRITEABLE_RT		(1U << 30)
#define XE2_PS_BLEND_ENABLE			(1U << 29)
#define XE2_PS_BLEND_SRC_ALPHA_FACTOR_SHIFT	24U
#define XE2_PS_BLEND_DST_ALPHA_FACTOR_SHIFT	19U
#define XE2_PS_BLEND_SRC_FACTOR_SHIFT		14U
#define XE2_PS_BLEND_DST_FACTOR_SHIFT		9U
#define XE2_PS_BLEND_INDEPENDENT_ALPHA		(1U << 7)
#define XE2_BLEND_ALPHA_TO_COVERAGE		(1U << 31)
#define XE2_BLEND_INDEPENDENT_ALPHA		(1U << 30)
#define XE2_BLEND_ALPHA_TO_ONE			(1U << 29)
#define XE2_BLEND_ENABLE			(1U << 31)
#define XE2_BLEND_SRC_FACTOR_SHIFT		26U
#define XE2_BLEND_DST_FACTOR_SHIFT		21U
#define XE2_BLEND_COLOR_FUNCTION_SHIFT		18U
#define XE2_BLEND_SRC_ALPHA_FACTOR_SHIFT	13U
#define XE2_BLEND_DST_ALPHA_FACTOR_SHIFT	8U
#define XE2_BLEND_ALPHA_FUNCTION_SHIFT		5U
#define XE2_BLEND_WRITE_DISABLE_ALPHA		(1U << 3)
#define XE2_BLEND_WRITE_DISABLE_RED		(1U << 2)
#define XE2_BLEND_WRITE_DISABLE_GREEN		(1U << 1)
#define XE2_BLEND_WRITE_DISABLE_BLUE		(1U << 0)
#define XE2_BLEND_LOGIC_OP_ENABLE		(1U << 31)
#define XE2_BLEND_LOGIC_OP_FUNCTION_SHIFT	27U
#define XE2_COLORCLAMP_RTFORMAT			2U
#define XE2_CC_BLEND_CONSTANT_DWORD		2U
#define XE2_BLENDFACTOR_ONE			1U
#define XE2_BLENDFACTOR_SRC_COLOR		2U
#define XE2_BLENDFACTOR_SRC_ALPHA		3U
#define XE2_BLENDFACTOR_DST_ALPHA		4U
#define XE2_BLENDFACTOR_DST_COLOR		5U
#define XE2_BLENDFACTOR_SRC_ALPHA_SATURATE	6U
#define XE2_BLENDFACTOR_CONST_COLOR		7U
#define XE2_BLENDFACTOR_CONST_ALPHA		8U
#define XE2_BLENDFACTOR_SRC1_COLOR		9U
#define XE2_BLENDFACTOR_SRC1_ALPHA		10U
#define XE2_BLENDFACTOR_ZERO			17U
#define XE2_BLENDFACTOR_INV_SRC_COLOR		18U
#define XE2_BLENDFACTOR_INV_SRC_ALPHA		19U
#define XE2_BLENDFACTOR_INV_DST_ALPHA		20U
#define XE2_BLENDFACTOR_INV_DST_COLOR		21U
#define XE2_BLENDFACTOR_INV_CONST_COLOR		23U
#define XE2_BLENDFACTOR_INV_CONST_ALPHA		24U
#define XE2_BLENDFACTOR_INV_SRC1_COLOR		25U
#define XE2_BLENDFACTOR_INV_SRC1_ALPHA		26U
#define XE2_BLENDFUNCTION_ADD			0U
#define XE2_BLENDFUNCTION_SUBTRACT		1U
#define XE2_BLENDFUNCTION_REVERSE_SUBTRACT	2U
#define XE2_BLENDFUNCTION_MIN			3U
#define XE2_BLENDFUNCTION_MAX			4U

/*
 * 3DSTATE_DEPTH_BUFFER's surface formats, and the surface types of the
 * depth and stencil buffers (2D, or null for none).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (3DSTATE_DEPTH_BUFFER: Surface Format D32_FLOAT 1, D16_UNORM
 * 5; Surface Type).
 */
#define XE2_DEPTH_FORMAT_D32_FLOAT		1U
#define XE2_DEPTH_FORMAT_D16_UNORM		5U
#define XE2_DEPTH_SURFTYPE_2D			1U
#define XE2_DEPTH_SURFTYPE_NULL			7U

/*
 * One stage's kernel in 3DSTATE_VS: the kernel's offset from the
 * instruction base (64-byte aligned), its samplers and binding table
 * entries (zero for none), the first payload register and the attributes
 * the fetcher delivers (vec4 slots), and the most threads.  A vertex
 * thread runs as many vertices as its kernel's width (sixteen on Xe2).
 */
struct xe2_vertex_stage {
	uint32_t kernel_offset;
	uint32_t samplers;
	uint32_t binding_entries;
	uint32_t grf_start;
	uint32_t attributes;
	uint32_t threads;
};

/*
 * The geometry kernel in 3DSTATE_GS: the kernel's offset (64-byte aligned),
 * the vertices of an input primitive, its samplers and binding table
 * entries, the first payload register (six bits), the output topology, the
 * output vertex in 32-byte units, the control data header in 32-byte
 * units and its format (0 cut bits, 1 stream IDs), the times the shader
 * runs for each primitive, nonzero when the payload carries the
 * primitive's number, and the most threads.  A geometry thread runs one
 * input primitive to a channel and takes its input vertices' URB handles in
 * its payload (no vertex data is pushed).
 */
struct xe2_geometry_stage {
	uint32_t kernel_offset;
	uint32_t vertices_in;
	uint32_t samplers;
	uint32_t binding_entries;
	uint32_t grf_start;
	uint32_t topology;
	uint32_t vertex_hwords;
	uint32_t control_hwords;
	uint32_t control_format;
	uint32_t invocations;
	uint32_t primitive_id;
	uint32_t threads;
};

/*
 * The pixel kernel in 3DSTATE_PS: the kernel's offset, its samplers and
 * binding table entries, the first payload register of its push and setup
 * data, the most threads in one pixel shader dispatcher, and nonzero when
 * the vector mask is on.  The kernel runs SIMD16, one polygon a thread.
 */
struct xe2_pixel_stage {
	uint32_t kernel_offset;
	uint32_t samplers;
	uint32_t binding_entries;
	uint32_t grf_start;
	uint32_t threads_per_psd;
	uint32_t vector_mask;
};

/*
 * A depth or stencil buffer: its surface type and format (stencil: none),
 * whether it is written, the pitch in bytes, the address, the extent, the
 * first layer and the layers less one, the rows from one layer to the
 * next, the MOCS, and nonzero for a multisampled buffer, which is in
 * Tile64 (its samples interleaved, as 3DSTATE_MULTISAMPLE counts them).
 * Any other buffer is in Tile4.  No level is in a mip tail.
 */
struct xe2_depth_surface {
	uint32_t type;
	uint32_t format;
	uint32_t write;
	uint32_t pitch;
	uint64_t address;
	uint32_t width;
	uint32_t height;
	uint32_t min_array_element;
	uint32_t depth;
	uint32_t qpitch;
	uint32_t mocs;
	uint32_t tile64;
};

/*
 * The tile modes and the mip tail starts of the depth and stencil buffers:
 * Tile4 (3) with 15, which starts no mip tail, or Tile64 (1) with 1, the
 * level after the one level of a multisampled buffer (as isl chooses).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (3DSTATE_DEPTH_BUFFER and 3DSTATE_STENCIL_BUFFER: Tiled Mode TILE4 3 and
 * TILE64 1 in bits 31:30 of dword 6, Mip Tail Start LOD in bits 29:26) and
 * src/intel/isl/isl.c (isl_choose_miptail_start_level).
 */
#define XE2_DEPTH_TILE4				(3U << 30)
#define XE2_DEPTH_TILE64			(1U << 30)
#define XE2_DEPTH_NO_MIP_TAIL			(15U << 26)
#define XE2_DEPTH_TILE64_MIP_TAIL		(1U << 26)

/*
 * The pixel kernel's SIMD width and polygon packing: kernel 0 SIMD16
 * (0), sixteen pixels of one polygon to a thread (POLY_PACK16_FIXED 3).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml (3DSTATE_PS:
 * Kernel[0] SIMD Width PS_SIMD16, Kernel[0] Poly Packing Policy) and
 * src/intel/common/intel_genX_state_brw.h (intel_set_ps_dispatch_state:
 * the SIMD16 kernel 0 with POLY_PACK16_FIXED).
 */
#define XE2_PS_POLY_PACK16_FIXED		3U

/*
 * 3DSTATE_GS dword 6 bit 10, Include Vertex Handles: the payload carries
 * the input vertices' URB handles, from which the kernel pulls its inputs.
 *
 * Value referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml (3DSTATE_GS:
 * Include Vertex Handles).
 */
#define XE2_GS_INCLUDE_VERTEX_HANDLES		(1U << 10)

/* Packs a 3DSTATE_VS of an enabled vertex stage with statistics. */
static inline void
xe2_pack_vertex_shader(
	uint32_t words[XE2_VS_DWORDS],
	const struct xe2_vertex_stage *stage)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_VS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four, none when the kernel samples nothing. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * The kernel; the samplers and the binding table entries; the first
	 * payload register and the read length in pairs of slots from slot 0;
	 * the threads less one, statistics and the enable.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_VS, XE2_VS_DWORDS);
	words[1] = stage->kernel_offset & ~63U;
	words[3] = (groups << 27) | ((stage->binding_entries & 0xffU) << 18);
	words[6] = (stage->grf_start << 20) | (((stage->attributes + 1U) / 2U) << 11);
	words[7] = ((stage->threads - 1U) << 22) | (1U << 10) | 1U;
}

/*
 * Packs a 3DSTATE_GS of an enabled geometry stage with statistics.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_gs).
 */
static inline void
xe2_pack_geometry_shader(
	uint32_t words[XE2_GS_DWORDS],
	const struct xe2_geometry_stage *stage)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_GS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four, none when the kernel samples nothing. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * The kernel; the vertices of an input primitive, the samplers and the
	 * binding table entries; the first payload register (bits 3:0, and
	 * bits 5:4 in bits 30:29), no vertex data read, the input vertices'
	 * handles included, the output topology and the output vertex's size
	 * in 16-byte units less one; the stage enabled, the primitive's number
	 * when asked, statistics, the instances of a primitive less one and the
	 * control data header's size; the threads less one and the control
	 * data's format.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_GS, XE2_GS_DWORDS);
	words[1] = stage->kernel_offset & ~63U;
	words[3] = (stage->vertices_in & 0x3fU) | ((stage->binding_entries & 0xffU) << 18) | (groups << 27);
	words[6] = (stage->grf_start & 0xfU) |
	    XE2_GS_INCLUDE_VERTEX_HANDLES |
	    (stage->topology << 17) |
	    ((stage->vertex_hwords * 2U - 1U) << 23) |
	    (((stage->grf_start >> 4) & 0x3U) << 29);
	words[7] = 1U |
	    ((stage->primitive_id != 0U ? 1U : 0U) << 4) |
	    (1U << 10) |
	    ((stage->invocations - 1U) << 15) |
	    (stage->control_hwords << 20);
	words[8] = (stage->threads - 1U) | (stage->control_format << 31);
}

/* Packs a 3DSTATE_PS of a SIMD16 pixel kernel 0. */
static inline void
xe2_pack_pixel_shader(
	uint32_t words[XE2_PS_DWORDS],
	const struct xe2_pixel_stage *stage)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_PS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * Kernel 0 enabled and SIMD16 with its start; the vector mask, the
	 * samplers and the binding table entries; the threads of a
	 * dispatcher less one; the first payload register of kernel 0 and its
	 * polygon packing.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_PS, XE2_PS_DWORDS);
	words[1] = (stage->kernel_offset & ~63U) | 1U;
	words[3] = (groups << 27) | ((stage->binding_entries & 0xffU) << 18);
	if (stage->vector_mask != 0U)
		words[3] |= 1U << 30;
	words[6] = (stage->threads_per_psd - 1U) << 23;
	words[7] = (stage->grf_start << 16) | (XE2_PS_POLY_PACK16_FIXED << 24);
}

/* Packs a 3DSTATE_DEPTH_BUFFER (format given) or a 3DSTATE_STENCIL_BUFFER (format 0). */
static inline void
xe2_pack_depth_surface(
	uint32_t words[XE2_DEPTH_BUFFER_DWORDS],
	uint32_t opcode,
	const struct xe2_depth_surface *surface)
{
	uint32_t index;

	/* Clears the words: a null buffer is only its type. */
	for (index = 0U; index < XE2_DEPTH_BUFFER_DWORDS; index++)
		words[index] = 0U;
	words[0] = XE2_3D_HEADER(opcode, XE2_DEPTH_BUFFER_DWORDS);
	words[1] = (surface->type << 29) | (surface->format << 24);
	if (surface->type == XE2_DEPTH_SURFTYPE_NULL)
		return;

	/*
	 * The write enable and the pitch; the address; the extent; the MOCS,
	 * the first layer and the layers; Tile4 or Tile64, no level in the mip tail;
	 * the QPitch and the render target view extent (the layers again).
	 */
	words[1] |= (surface->write << 28) | (surface->pitch - 1U);
	words[2] = (uint32_t)surface->address;
	words[3] = (uint32_t)(surface->address >> 32);
	words[4] = ((surface->width - 1U) << 1) | ((surface->height - 1U) << 17);
	words[5] = surface->mocs | ((surface->min_array_element & 0x7ffU) << 8) | ((surface->depth & 0x7ffU) << 20);
	words[6] = XE2_DEPTH_TILE4 | XE2_DEPTH_NO_MIP_TAIL;
	if (surface->tile64 != 0U)
		words[6] = XE2_DEPTH_TILE64 | XE2_DEPTH_TILE64_MIP_TAIL;
	words[7] = (surface->qpitch / 4U) | ((surface->depth & 0x7ffU) << 21);
}

/*
 * Packs a 3DSTATE_VFG: round robin strict over batches of vertices, the
 * cut index of a list taken when primitive restart is on.  The granularity
 * stays at the batch; xe_vk_gen_xe2_vfg() (vk-gen.c) raises it to whole
 * instances when the caller asks.
 */
static inline void
xe2_pack_vfg(
	uint32_t words[XE2_VFG_DWORDS],
	uint32_t list_cut_index)
{
	words[0] = XE2_3D_HEADER(XE2_CMD_VFG, XE2_VFG_DWORDS);
	words[1] = 0U;
	if (list_cut_index != 0U)
		words[1] = XE2_VFG_LIST_CUT_INDEX;
	words[2] = XE2_VFG_LIST_SCALES;
	words[3] = XE2_VFG_STRIP_PATCH_SCALES;
}

#endif
