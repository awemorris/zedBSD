/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe driver's product and IP version tables (see platform.h).
 */

#include "platform.h"
#include "regs.h"

/* One family's product row: a PCI product and the family it belongs to. */
struct xe_product {
	uint16_t product;
	enum xe_family family;
};

/*
 * The PCI products the driver attaches, Lunar Lake first, then Meteor Lake
 * and Arrow Lake, which share one family.  None of them is in the i915
 * driver's table.
 *
 * Values referenced: Linux 6.18.67 include/drm/intel/pciids.h
 * (INTEL_LNL_IDS, INTEL_MTL_IDS, INTEL_ARL_H_IDS, INTEL_ARL_U_IDS,
 * INTEL_ARL_S_IDS) and drivers/gpu/drm/xe/xe_pci.c (pciidlist[], where the
 * Arrow Lake products use the Meteor Lake description).
 */
static const struct xe_product xe_products[] = {
	{ 0x6420U, XE_FAMILY_LUNAR_LAKE },
	{ 0x64a0U, XE_FAMILY_LUNAR_LAKE },
	{ 0x64b0U, XE_FAMILY_LUNAR_LAKE },
	{ 0x7d40U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d45U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d55U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d60U, XE_FAMILY_METEOR_LAKE },
	{ 0x7dd5U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d51U, XE_FAMILY_METEOR_LAKE },
	{ 0x7dd1U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d41U, XE_FAMILY_METEOR_LAKE },
	{ 0x7d67U, XE_FAMILY_METEOR_LAKE },
	{ 0xb640U, XE_FAMILY_METEOR_LAKE }
};

/*
 * The families' firmware and memory sizes.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (XE_GUC_FIRMWARE_DEFS, XE_HUC_FIRMWARE_DEFS, XE_GSC_FIRMWARE_DEFS),
 * drivers/gpu/drm/i915/display/intel_dmc.c (XE2LPD_DMC_PATH, MTL_DMC_PATH)
 * and drivers/gpu/drm/xe/xe_wopcm.c (LNL_WOPCM_SIZE, MTL_WOPCM_SIZE).
 */
static const struct xe_family_info xe_families[] = {
	{
		XE_FAMILY_LUNAR_LAKE,
		"Lunar Lake",
		"xe/lnl_guc_70.bin", 70U, 45U, 2U,
		"xe/lnl_huc.bin",
		"xe/lnl_gsc_1.bin",
		"i915/xe2lpd_dmc.bin",
		8U * 1024U * 1024U
	},
	{
		XE_FAMILY_METEOR_LAKE,
		"Meteor Lake or Arrow Lake",
		"i915/mtl_guc_70.bin", 70U, 44U, 1U,
		"i915/mtl_huc_gsc.bin",
		"i915/mtl_gsc_1.bin",
		"i915/mtl_dmc.bin",
		4U * 1024U * 1024U
	}
};

/*
 * The replicated register ranges of the Xe2_LPG graphics IP, by steering
 * kind: those read from instance 0 of their group, those read from a
 * present DSS, and those read from a present node.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_mcr.c
 * (xe2lpg_instance0_steering_table, xe2lpg_dss_steering_table,
 * xe2lpg_sqidi_psmi_steering_table).
 */
static const struct xe_steering_range xe_steering_xe2_graphics_instance0[] = {
	{ 0x004000U, 0x004affU },
	{ 0x008700U, 0x00887fU },
	{ 0x00b000U, 0x00b3ffU },
	{ 0x00c800U, 0x00cfffU },
	{ 0x00d880U, 0x00d8ffU },
	{ 0x00dd00U, 0x00ddffU },
	{ 0x00e900U, 0x00e97fU },
	{ 0x00f000U, 0x00ffffU },
	{ 0x013400U, 0x0135ffU },
	{ 0U, 0U }
};
static const struct xe_steering_range xe_steering_xe2_graphics_dss[] = {
	{ 0x005200U, 0x0052ffU },
	{ 0x005500U, 0x007fffU },
	{ 0x008140U, 0x00815fU },
	{ 0x0094d0U, 0x00955fU },
	{ 0x009680U, 0x0096ffU },
	{ 0x00d800U, 0x00d87fU },
	{ 0x00dc00U, 0x00dcffU },
	{ 0x00de80U, 0x00e8ffU },
	{ 0x00e980U, 0x00e9ffU },
	{ 0x013000U, 0x0133ffU },
	{ 0U, 0U }
};
static const struct xe_steering_range xe_steering_xe2_graphics_node[] = {
	{ 0x000b00U, 0x000bffU },
	{ 0x001000U, 0x001fffU },
	{ 0U, 0U }
};

/*
 * The replicated register ranges of the Xe2_LPM media IP, at their
 * offsets in the register block (the media window already added): those
 * read from instance 0, and those read from the first present media slice.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_mcr.c
 * (xe2lpm_instance0_steering_table, xe2lpm_gpmxmt_steering_table).
 */
static const struct xe_steering_range xe_steering_xe2_media_instance0[] = {
	{ 0x384000U, 0x3847dfU },
	{ 0x384900U, 0x384affU },
	{ 0x389560U, 0x3895ffU },
	{ 0x38b600U, 0x38b8ffU },
	{ 0x38c800U, 0x38d07fU },
	{ 0x38f000U, 0x38f0ffU },
	{ 0x393c00U, 0x393c7fU },
	{ 0U, 0U }
};
static const struct xe_steering_range xe_steering_xe2_media_slice[] = {
	{ 0x388160U, 0x38817fU },
	{ 0x389480U, 0x3894cfU },
	{ 0U, 0U }
};

/*
 * The Xe2 page attribute table, one register value per index: no-promote
 * in bit 10, compression in bit 9, the L3 class of service in bits 7:6,
 * the L3 policy in bits 5:4, the L4 policy in bits 3:2 and the coherency
 * in bits 1:0.  Indices 16 to 19 are reserved and stay zero.  The value
 * for address translation requests is that of index 2.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pat.c
 * (xe2_pat_table, xe2_pat_ats, the XE2_PAT() field positions, and
 * xe_pat_init_early(): index 2 for cached kernel memory, index 3 for
 * uncached).
 */
static const uint32_t xe_pat_xe2[32] = {
	0x00cU, 0x00eU, 0x00fU, 0x03cU, 0x032U, 0x03eU, 0x41cU, 0x033U,
	0x030U, 0x20cU, 0x230U, 0x61cU, 0x23cU, 0x000U, 0x200U, 0x614U,
	0x000U, 0x000U, 0x000U, 0x000U, 0x04cU, 0x24cU, 0x04eU, 0x04fU,
	0x08cU, 0x28cU, 0x08eU, 0x08fU, 0x0ccU, 0x2ccU, 0x0ceU, 0x0cfU
};

/*
 * The Xe2 global memory object control state table: index 0 defers to
 * the page attributes; 1 caches in L3 only, 2 in L4 only, 3 in neither
 * and 4 in both, and every later index repeats index 4.  The fields are
 * ignore-PAT in bit 8, the L3 policy in bits 5:4 and the L4 policy in
 * bits 3:2.  Index 3 is the uncached one.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_mocs.c
 * (xe2_mocs_table, XE2_NUM_MOCS_ENTRIES, get_mocs_settings(): uc_index 3,
 * unused_entries_index 4, and the IG_PAT, L3_CACHE_POLICY_MASK and
 * L4_CACHE_POLICY_MASK field positions).
 */
static const uint32_t xe_mocs_xe2[16] = {
	0x00cU, 0x10cU, 0x130U, 0x13cU, 0x100U, 0x100U, 0x100U, 0x100U,
	0x100U, 0x100U, 0x100U, 0x100U, 0x100U, 0x100U, 0x100U, 0x100U
};

/*
 * The workarounds Xe2_LPG's GuC applies: it polls the shadow tail of the
 * page fault queue, turns off mid-thread preemption while compute runs
 * asynchronously, writes the given value (0xc40) to clear the render
 * context save's state at a late restore, resets the render engine twice
 * in a row when asked once, and resets the batch buffer stack pointer when
 * it switches functions (from release 70.44.0).  Those that apply only to
 * early steppings are not listed.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa_oob.rules
 * (18024947630, 16022287689, 13011645652, 14022293748, 16026508708 for
 * graphics 20.04) and drivers/gpu/drm/xe/xe_guc_ads.c (guc_waklv_init():
 * the data 0xc40 and the release 70.44.0).
 */
static const struct xe_guc_workaround xe_guc_workarounds_xe2_graphics[] = {
	{ XE_GUC_WA_SHADOW_TAIL_POLLING, 0U, 0U, { 0U, 0U } },
	{ XE_GUC_WA_NO_MTP_ASYNC_COMPUTE, 0U, 0U, { 0U, 0U } },
	{ XE_GUC_WA_RCSM_LATE_RESTORE, 0U, 1U, { 0x00000c40U, 0U } },
	{ XE_GUC_WA_RCS_RESET_PAIR, 0U, 0U, { 0U, 0U } },
	{ XE_GUC_WA_STACK_RESET_SWITCH, 0x00462c00U, 0U, { 0U, 0U } }
};

/*
 * The workarounds Xe2_LPM's GuC applies: the shadow tail polling and the
 * batch buffer stack pointer reset at a function switch (from release
 * 70.44.0).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa_oob.rules
 * (18024947630, 16026508708 for media 20.00) and
 * drivers/gpu/drm/xe/xe_guc_ads.c (guc_waklv_init(): the release 70.44.0).
 */
static const struct xe_guc_workaround xe_guc_workarounds_xe2_media[] = {
	{ XE_GUC_WA_SHADOW_TAIL_POLLING, 0U, 0U, { 0U, 0U } },
	{ XE_GUC_WA_STACK_RESET_SWITCH, 0x00462c00U, 0U, { 0U, 0U } }
};

/*
 * What the hardware calls each engine of platform.h's numbering: the
 * render engine, the nine copy engines, the eight video decoders, the four
 * video enhancement engines, the four compute engines and the security
 * engine, with their hardware classes, instances and register bases.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (engine_infos[]: class, instance, mmio_base) and
 * drivers/gpu/drm/xe/regs/xe_engine_regs.h (RENDER_RING_BASE,
 * BLT_RING_BASE, XEHPC_BCS1_RING_BASE to XEHPC_BCS8_RING_BASE,
 * BSD_RING_BASE to XEHP_BSD8_RING_BASE, VEBOX_RING_BASE to
 * XEHP_VEBOX4_RING_BASE, COMPUTE0_RING_BASE to COMPUTE3_RING_BASE,
 * GSCCS_RING_BASE).
 */
static const struct xe_engine_info xe_engine_infos[XE_ENGINE_COUNT] = {
	{ "rcs0", XE_HW_CLASS_RENDER, 0U, 0x002000U },
	{ "bcs0", XE_HW_CLASS_COPY, 0U, 0x022000U },
	{ "bcs1", XE_HW_CLASS_COPY, 1U, 0x3e0000U },
	{ "bcs2", XE_HW_CLASS_COPY, 2U, 0x3e2000U },
	{ "bcs3", XE_HW_CLASS_COPY, 3U, 0x3e4000U },
	{ "bcs4", XE_HW_CLASS_COPY, 4U, 0x3e6000U },
	{ "bcs5", XE_HW_CLASS_COPY, 5U, 0x3e8000U },
	{ "bcs6", XE_HW_CLASS_COPY, 6U, 0x3ea000U },
	{ "bcs7", XE_HW_CLASS_COPY, 7U, 0x3ec000U },
	{ "bcs8", XE_HW_CLASS_COPY, 8U, 0x3ee000U },
	{ "vcs0", XE_HW_CLASS_VIDEO, 0U, 0x1c0000U },
	{ "vcs1", XE_HW_CLASS_VIDEO, 1U, 0x1c4000U },
	{ "vcs2", XE_HW_CLASS_VIDEO, 2U, 0x1d0000U },
	{ "vcs3", XE_HW_CLASS_VIDEO, 3U, 0x1d4000U },
	{ "vcs4", XE_HW_CLASS_VIDEO, 4U, 0x1e0000U },
	{ "vcs5", XE_HW_CLASS_VIDEO, 5U, 0x1e4000U },
	{ "vcs6", XE_HW_CLASS_VIDEO, 6U, 0x1f0000U },
	{ "vcs7", XE_HW_CLASS_VIDEO, 7U, 0x1f4000U },
	{ "vecs0", XE_HW_CLASS_ENHANCE, 0U, 0x1c8000U },
	{ "vecs1", XE_HW_CLASS_ENHANCE, 1U, 0x1d8000U },
	{ "vecs2", XE_HW_CLASS_ENHANCE, 2U, 0x1e8000U },
	{ "vecs3", XE_HW_CLASS_ENHANCE, 3U, 0x1f8000U },
	{ "ccs0", XE_HW_CLASS_COMPUTE, 0U, 0x01a000U },
	{ "ccs1", XE_HW_CLASS_COMPUTE, 1U, 0x01c000U },
	{ "ccs2", XE_HW_CLASS_COMPUTE, 2U, 0x01e000U },
	{ "ccs3", XE_HW_CLASS_COMPUTE, 3U, 0x026000U },
	{ "gsccs0", XE_HW_CLASS_OTHER, 0U, 0x11a000U }
};

/*
 * The registers every Xe2 context image loads first, by offset from the
 * engine's base: the context save control, the ring's head, tail, start
 * and control, the batch's address (high, low) and state, the per-context
 * and indirect context pointers and offset, the context ID, the semaphore
 * token and the preemption batch state (low, high); then the context
 * timestamp (low, high), the indirect ring state, a spare register, the
 * counter threshold, the address space IDs and the page table root (high,
 * low).  The render image adds the scheduling attributes, the preemption
 * status and the power clock state; the copy image the copy engine's
 * software control and default object control.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (XE2_CTX_COMMON, xe2_rcs_offsets[], xe2_bcs_offsets[],
 * xe2_xcs_offsets[]).
 */
static const uint16_t xe_lrc_xe2_ring_registers[15] = {
	0x244U, 0x034U, 0x030U, 0x038U, 0x03cU, 0x168U, 0x140U, 0x110U,
	0x1c0U, 0x1c4U, 0x1c8U, 0x180U, 0x2b4U, 0x120U, 0x124U
};
static const uint16_t xe_lrc_xe2_context_registers[9] = {
	0x3a8U, 0x3acU, 0x108U, 0x284U, 0x280U, 0x27cU, 0x278U, 0x274U, 0x270U
};
static const uint16_t xe_lrc_xe2_render_registers[2] = {
	0x5a8U, 0x5acU
};
static const uint16_t xe_lrc_xe2_render_power_registers[1] = {
	0x0c8U
};
static const uint16_t xe_lrc_xe2_copy_registers[2] = {
	0x200U, 0x204U
};

/* The steps of the Xe2 images: every class's two first loads, and the render and copy classes' own. */
static const struct xe_lrc_step xe_lrc_xe2_render_steps[] = {
	{ 1U, 1U, 15U, xe_lrc_xe2_ring_registers },
	{ 1U, 1U, 9U, xe_lrc_xe2_context_registers },
	{ 2U, 1U, 2U, xe_lrc_xe2_render_registers },
	{ 6U, 0U, 1U, xe_lrc_xe2_render_power_registers }
};
static const struct xe_lrc_step xe_lrc_xe2_copy_steps[] = {
	{ 1U, 1U, 15U, xe_lrc_xe2_ring_registers },
	{ 1U, 1U, 9U, xe_lrc_xe2_context_registers },
	{ 13U, 1U, 2U, xe_lrc_xe2_copy_registers }
};
static const struct xe_lrc_step xe_lrc_xe2_other_steps[] = {
	{ 1U, 1U, 15U, xe_lrc_xe2_ring_registers },
	{ 1U, 1U, 9U, xe_lrc_xe2_context_registers }
};

/*
 * The 3D state commands an Xe2 render golden image is primed with, so a
 * context that does not set one of them does not inherit the last
 * context's setting: the first word of each (pipeline 3, opcode and
 * sub-opcode) and its length in words.  Xe2 sets the drawing rectangle
 * with its pipelined form.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_hpg_svg_state[], xe_lrc_emit_hwe_state_instructions(): the
 * replacement of the drawing rectangle on graphics 20),
 * drivers/gpu/drm/xe/instructions/xe_gfxpipe_commands.h (the CMD_3DSTATE_*
 * opcodes) and drivers/gpu/drm/xe/xe_wa_oob.rules (14019789679 for
 * graphics 12.70 to 20.04).
 */
static const struct xe_lrc_state_command xe_lrc_xe2_render_state[] = {
	{ 0x78150000U, 11U }, { 0x78190000U, 11U }, { 0x781a0000U, 11U }, { 0x78160000U, 11U },
	{ 0x78090000U, 69U }, { 0x78550000U, 5U }, { 0x784a0000U, 2U }, { 0x78560000U, 3U },
	{ 0x78100000U, 9U }, { 0x78260000U, 2U }, { 0x782b0000U, 2U }, { 0x78580000U, 3U },
	{ 0x781e0000U, 5U }, { 0x78600000U, 8U }, { 0x78610000U, 8U }, { 0x78620000U, 8U },
	{ 0x78630000U, 8U }, { 0x78120000U, 4U }, { 0x786c0000U, 6U }, { 0x78810000U, 2U },
	{ 0x78130000U, 4U }, { 0x780f0000U, 2U }, { 0x78210000U, 2U }, { 0x78500000U, 5U },
	{ 0x786e0000U, 4U }, { 0x78520000U, 6U }, { 0x780d0000U, 2U }, { 0x781b0000U, 9U },
	{ 0x78270000U, 2U }, { 0x782c0000U, 2U }, { 0x78590000U, 3U }, { 0x787c0000U, 3U },
	{ 0x787d0000U, 7U }, { 0x787e0000U, 10U }, { 0x78800000U, 3U }, { 0x781c0000U, 5U },
	{ 0x78790000U, 2U }, { 0x781d0000U, 11U }, { 0x78280000U, 2U }, { 0x782d0000U, 2U },
	{ 0x785a0000U, 3U }, { 0x78110000U, 10U }, { 0x78290000U, 2U }, { 0x782e0000U, 2U },
	{ 0x785b0000U, 3U }, { 0x78770000U, 3U }, { 0x787b0000U, 10U }, { 0x787f0000U, 3U },
	{ 0x787a0000U, 8U }, { 0x78000000U, 4U }
};

/*
 * How Xe2 contexts are laid out: a page of status then three pages of
 * render state, two of compute state and one of any other engine's state;
 * the engine state proper starts after the status page and the 96 words
 * of register loads.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_gt_lrc_size() for graphics 20, xe_lrc_reg_size(), xe_lrc_skip_size()).
 */
static const struct xe_context_layout xe_contexts_xe2 = {
	{ 4U * 4096U, 2U * 4096U, 2U * 4096U, 2U * 4096U, 2U * 4096U, 3U * 4096U },
	{
		xe_lrc_xe2_render_steps,
		xe_lrc_xe2_other_steps,
		xe_lrc_xe2_other_steps,
		xe_lrc_xe2_copy_steps,
		xe_lrc_xe2_other_steps,
		xe_lrc_xe2_other_steps
	},
	{
		sizeof(xe_lrc_xe2_render_steps) / sizeof(xe_lrc_xe2_render_steps[0]),
		sizeof(xe_lrc_xe2_other_steps) / sizeof(xe_lrc_xe2_other_steps[0]),
		sizeof(xe_lrc_xe2_other_steps) / sizeof(xe_lrc_xe2_other_steps[0]),
		sizeof(xe_lrc_xe2_copy_steps) / sizeof(xe_lrc_xe2_copy_steps[0]),
		sizeof(xe_lrc_xe2_other_steps) / sizeof(xe_lrc_xe2_other_steps[0]),
		sizeof(xe_lrc_xe2_other_steps) / sizeof(xe_lrc_xe2_other_steps[0])
	},
	4096U + 96U * 4U,
	xe_lrc_xe2_render_state,
	sizeof(xe_lrc_xe2_render_state) / sizeof(xe_lrc_xe2_render_state[0])
};

/*
 * The graphics IP versions.  Xe2_LPG (Lunar Lake) is driven; Xe_LPG and
 * Xe_LPG+ (Meteor Lake, Arrow Lake) are known and not driven yet: their
 * register steering, page attributes, object control states and
 * workarounds are not in the tables.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c
 * (graphics_ips[], graphics_xelpg, XE2_GFX_FEATURES: the engines, the
 * page table levels as vm_max_level + 1, has_flat_ccs) and
 * drivers/gpu/drm/xe/xe_gt_mcr.c (dss_per_group(), the fallback of 4 DSS
 * per steering group until the GuC's table says otherwise),
 * drivers/gpu/drm/xe/xe_hw_engine.c (hw_engine_setup_default_state(): the
 * priority memory read from graphics 20.01) and
 * drivers/gpu/drm/xe/xe_wa_oob.rules (16023105232 for graphics 20.01 to
 * 30.05: the idle delay in each engine's saved registers).
 */
static const struct xe_graphics_ip xe_graphics_ips[] = {
	{
		2004U, "Xe2_LPG", 1U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY8) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 1U) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 2U) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 3U),
		5U, 1U, 4U,
		{
			xe_steering_xe2_graphics_instance0,
			xe_steering_xe2_graphics_dss,
			xe_steering_xe2_graphics_node,
			NULL
		},
		xe_pat_xe2, 32U, 0x00fU, 2U, 3U,
		xe_mocs_xe2, 16U, 3U,
		xe_guc_workarounds_xe2_graphics,
		sizeof(xe_guc_workarounds_xe2_graphics) / sizeof(xe_guc_workarounds_xe2_graphics[0]),
		&xe_contexts_xe2,
		1U, 1U
	},
	{
		1270U, "Xe_LPG", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{ NULL, NULL, NULL, NULL },
		NULL, 0U, 0U, 0U, 0U,
		NULL, 0U, 0U,
		NULL, 0U,
		NULL,
		0U, 0U
	},
	{
		1271U, "Xe_LPG", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{ NULL, NULL, NULL, NULL },
		NULL, 0U, 0U, 0U, 0U,
		NULL, 0U, 0U,
		NULL, 0U,
		NULL,
		0U, 0U
	},
	{
		1274U, "Xe_LPG+", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{ NULL, NULL, NULL, NULL },
		NULL, 0U, 0U, 0U, 0U,
		NULL, 0U, 0U,
		NULL, 0U,
		NULL,
		0U, 0U
	}
};

/*
 * The media engines both media IP versions may have: eight video
 * decoders, four video enhancement engines and the security engine.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c
 * (media_xelpmp).
 */
#define XE_MEDIA_ENGINES \
	(((((uint64_t)1) << XE_ENGINE_VIDEO_COUNT) - 1U) << XE_ENGINE_VIDEO0 | \
	 ((((uint64_t)1) << XE_ENGINE_ENHANCE_COUNT) - 1U) << XE_ENGINE_ENHANCE0 | \
	 XE_ENGINE_BIT(XE_ENGINE_SECURITY0))

/*
 * The media IP versions.  Xe2_LPM (Lunar Lake) is driven; Xe_LPM+ (Meteor
 * Lake, Arrow Lake) is known and not driven yet.  Both may have the
 * security controller's memory in the stolen memory; Xe2_LPM also needs a
 * write to its GT after every 63 GGTT entry writes.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c (media_ips[]),
 * drivers/gpu/drm/xe/xe_wa_oob.rules (14019821291 for media 13.00 to
 * 20.00, 22019338487 for media 20.00) and drivers/gpu/drm/xe/xe_ggtt.c
 * (ggtt_update_access_counter(): 63 writes); the idle delay in each
 * engine's saved registers from drivers/gpu/drm/xe/xe_wa_oob.rules
 * (16023105232 for media 13.01 to 30.02).
 */
static const struct xe_media_ip xe_media_ips[] = {
	{
		2000U, "Xe2_LPM", 1U,
		XE_MEDIA_ENGINES,
		{
			xe_steering_xe2_media_instance0,
			NULL,
			NULL,
			xe_steering_xe2_media_slice
		},
		63U, 1U,
		xe_guc_workarounds_xe2_media,
		sizeof(xe_guc_workarounds_xe2_media) / sizeof(xe_guc_workarounds_xe2_media[0]),
		1U
	},
	{
		1300U, "Xe_LPM+", 0U,
		XE_MEDIA_ENGINES,
		{ NULL, NULL, NULL, NULL },
		0U, 1U,
		NULL, 0U,
		0U
	}
};

/*
 * The display IP versions.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_device.c (gmdid_display_map[],
 * and the four pipes of the pipe mask in XE_LPDP_FEATURES, which both
 * versions use).
 */
static const struct xe_display_ip xe_display_ips[] = {
	{ 2000U, "Xe2_LPD", 4U },
	{ 1400U, "Xe_LPD+", 4U }
};

/*
 * Reports the family of an Intel PCI product.
 */
enum xe_family
drv_xe_platform_family(
	uint16_t product)
{
	size_t index;

	/* Looks the product up in the attach table. */
	for (index = 0U; index < sizeof(xe_products) / sizeof(xe_products[0]); index++) {
		if (xe_products[index].product == product)
			return xe_products[index].family;
	}

	/* The driver does not attach the product. */
	return XE_FAMILY_NONE;
}

/*
 * Reports the description of a family.
 */
const struct xe_family_info *
drv_xe_platform_family_info(
	enum xe_family family)
{
	size_t index;

	/* Looks the family up. */
	for (index = 0U; index < sizeof(xe_families) / sizeof(xe_families[0]); index++) {
		if (xe_families[index].family == family)
			return &xe_families[index];
	}

	/* XE_FAMILY_NONE has no description. */
	return NULL;
}

/*
 * Fills in the PCI products the driver attaches.
 */
size_t
drv_xe_platform_products(
	uint16_t *products,
	size_t capacity)
{
	size_t count;
	size_t index;

	/* Copies as many products as fit. */
	count = sizeof(xe_products) / sizeof(xe_products[0]);
	for (index = 0U; index < count && index < capacity; index++)
		products[index] = xe_products[index].product;

	/* Reports how many products there are, whether or not all fitted. */
	return count;
}

/*
 * Decodes the value of an IP version register.
 */
void
drv_xe_platform_decode_version(
	uint32_t value,
	struct xe_ip_version *version)
{
	unsigned architecture;
	unsigned release;

	/* A register that reads zero belongs to an IP that is not there. */
	if (value == 0U) {
		version->version_x100 = 0U;
		version->revision = 0U;
		version->present = 0U;
		return;
	}

	/* The version is the architecture times 100 plus the release. */
	architecture = (value >> XE_IP_VERSION_ARCH_SHIFT) & XE_IP_VERSION_ARCH_MASK;
	release = (value >> XE_IP_VERSION_RELEASE_SHIFT) & XE_IP_VERSION_RELEASE_MASK;
	version->version_x100 = architecture * 100U + release;

	/* The revision is the stepping of that version. */
	version->revision = value & XE_IP_VERSION_REVISION_MASK;
	version->present = 1U;
}

/*
 * Reports the description of a graphics IP version.
 */
const struct xe_graphics_ip *
drv_xe_platform_graphics_ip(
	unsigned version_x100)
{
	size_t index;

	/* Looks the version up. */
	for (index = 0U; index < sizeof(xe_graphics_ips) / sizeof(xe_graphics_ips[0]); index++) {
		if (xe_graphics_ips[index].version_x100 == version_x100)
			return &xe_graphics_ips[index];
	}

	/* The version is not known. */
	return NULL;
}

/*
 * Reports the description of a media IP version.
 */
const struct xe_media_ip *
drv_xe_platform_media_ip(
	unsigned version_x100)
{
	size_t index;

	/* Looks the version up. */
	for (index = 0U; index < sizeof(xe_media_ips) / sizeof(xe_media_ips[0]); index++) {
		if (xe_media_ips[index].version_x100 == version_x100)
			return &xe_media_ips[index];
	}

	/* The version is not known. */
	return NULL;
}

/*
 * Reports the description of a display IP version.
 */
const struct xe_display_ip *
drv_xe_platform_display_ip(
	unsigned version_x100)
{
	size_t index;

	/* Looks the version up. */
	for (index = 0U; index < sizeof(xe_display_ips) / sizeof(xe_display_ips[0]); index++) {
		if (xe_display_ips[index].version_x100 == version_x100)
			return &xe_display_ips[index];
	}

	/* The version is not known. */
	return NULL;
}

/*
 * Reports which steering kind a register needs on a GT.
 */
enum xe_steering_kind
drv_xe_platform_steering_kind(
	const struct xe_steering_range *const *tables,
	uint32_t offset)
{
	const struct xe_steering_range *range;
	unsigned kind;

	/* Looks the offset up in each kind's ranges, in the order of the kinds. */
	for (kind = 0U; kind < XE_STEERING_KIND_COUNT; kind++) {
		/* A kind the IP does not have has no ranges. */
		if (tables[kind] == NULL)
			continue;

		/* Walks the kind's ranges up to the terminating one. */
		for (range = tables[kind];
		     range->last != 0U;
		     range++) {
			if (offset >= range->first && offset <= range->last)
				return (enum xe_steering_kind)kind;
		}
	}

	/* The register is not replicated. */
	return XE_STEERING_KIND_COUNT;
}

/*
 * Reports what the hardware calls an engine.
 */
const struct xe_engine_info *
drv_xe_platform_engine(
	unsigned engine)
{
	/* A number past the last engine names none. */
	if (engine >= XE_ENGINE_COUNT)
		return NULL;

	/* The engine's entry. */
	return &xe_engine_infos[engine];
}
