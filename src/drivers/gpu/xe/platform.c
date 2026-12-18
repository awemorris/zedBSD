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

/*
 * One family's product row: a PCI product, the family it belongs to and
 * the traits (XE_PRODUCT_* bits) its IP versions do not tell.
 */
struct xe_product {
	uint16_t product;
	enum xe_family family;
	unsigned traits;
};

/*
 * The PCI products the driver attaches, Lunar Lake first, then Meteor Lake
 * and Arrow Lake, which share one family.  None of them is in the i915
 * driver's table.
 *
 * Values referenced: Linux 6.18.67 include/drm/intel/pciids.h
 * (INTEL_LNL_IDS, INTEL_MTL_IDS, INTEL_ARL_H_IDS, INTEL_ARL_U_IDS,
 * INTEL_ARL_S_IDS) and drivers/gpu/drm/xe/xe_pci.c (pciidlist[], where the
 * Arrow Lake products use the Meteor Lake description); the traits from
 * Linux 7.2 include/drm/intel/pciids.h lines 805 to 806 and 818 to 820
 * (INTEL_ARL_U_IDS, INTEL_MTL_U_IDS) and
 * drivers/gpu/drm/i915/display/intel_display_device.c lines 1376 to 1380
 * (mtl_u_ids[]).
 */
static const struct xe_product xe_products[] = {
	{ 0x6420U, XE_FAMILY_LUNAR_LAKE, 0U },
	{ 0x64a0U, XE_FAMILY_LUNAR_LAKE, 0U },
	{ 0x64b0U, XE_FAMILY_LUNAR_LAKE, 0U },
	{ 0x7d40U, XE_FAMILY_METEOR_LAKE, XE_PRODUCT_U_SERIES },
	{ 0x7d45U, XE_FAMILY_METEOR_LAKE, XE_PRODUCT_U_SERIES },
	{ 0x7d55U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0x7d60U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0x7dd5U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0x7d51U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0x7dd1U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0x7d41U, XE_FAMILY_METEOR_LAKE, XE_PRODUCT_U_SERIES },
	{ 0x7d67U, XE_FAMILY_METEOR_LAKE, 0U },
	{ 0xb640U, XE_FAMILY_METEOR_LAKE, 0U }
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
 * The replicated register ranges of the Xe_LPG and Xe_LPG+ graphics IPs
 * (graphics 12.70 to 12.74), by steering kind: those read from instance 0
 * of their group, those read from a present DSS, and the L3 bank
 * registers, which a bank of the L3 selects.  They have no node table.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_gt_mcr.c lines 110 to
 * 120 (xelpg_instance0_steering_table), lines 122 to 125
 * (xelpg_l3bank_steering_table), lines 162 to 172
 * (xelpg_dss_steering_table) and lines 535 to 540 (xe_gt_mcr_init_early():
 * the tables of graphics 12.70 to 12.74).
 */
static const struct xe_steering_range xe_steering_xelpg_graphics_instance0[] = {
	{ 0x000b00U, 0x000bffU },
	{ 0x001000U, 0x001fffU },
	{ 0x004000U, 0x0048ffU },
	{ 0x008700U, 0x0087ffU },
	{ 0x00b000U, 0x00b0ffU },
	{ 0x00c800U, 0x00cfffU },
	{ 0x00d880U, 0x00d8ffU },
	{ 0x00dd00U, 0x00ddffU },
	{ 0U, 0U }
};
static const struct xe_steering_range xe_steering_xelpg_graphics_dss[] = {
	{ 0x005200U, 0x0052ffU },
	{ 0x005500U, 0x007fffU },
	{ 0x008140U, 0x00815fU },
	{ 0x0094d0U, 0x00955fU },
	{ 0x009680U, 0x0096ffU },
	{ 0x00d800U, 0x00d87fU },
	{ 0x00dc00U, 0x00dcffU },
	{ 0x00de80U, 0x00e8ffU },
	{ 0U, 0U }
};
static const struct xe_steering_range xe_steering_xelpg_graphics_l3_bank[] = {
	{ 0x00b100U, 0x00b3ffU },
	{ 0U, 0U }
};

/*
 * The replicated register ranges of the Xe_LPM+ media IP (media 13.00), at
 * their offsets in the register block (the media window already added):
 * those read from the first present media slice (which Linux names
 * OADDRM).  Media 13.00 has no instance 0 ranges; those start at media
 * 13.01.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_gt_mcr.c lines 183 to
 * 187 (xelpmp_oaddrm_steering_table) and lines 505 to 519
 * (xe_gt_mcr_init_early(): media below 13.01 sets only the OADDRM table).
 */
static const struct xe_steering_range xe_steering_xelpmp_slice[] = {
	{ 0x393200U, 0x39323fU },
	{ 0x393400U, 0x3934ffU },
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
 * uncached).  Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (the Xe2 features' cached_coherent and writecombining entries: index 1
 * for the programs' memory the CPU sees cached, index 0 for the memory the
 * CPU sees uncached).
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
 * The Xe_LPG page attribute table: the L4 policy in bits 3:2 (write-back
 * 0, write-through 1, uncached 3) and the coherency in bits 1:0 (none 0,
 * one-way 2, two-way 3).  Index 0 is write-back and not coherent, 1
 * write-through, 2 uncached, 3 write-back and coherent one way with the
 * CPU, and 4 write-back and coherent both ways.  Only the first four
 * indices fit a GGTT entry.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pat.c lines 36 to 43
 * (XELPG_L4_POLICY_MASK, XELPG_PAT_3_UC, XELPG_PAT_1_WT, XELPG_PAT_0_WB,
 * the XELPG_*_COH_* modes), lines 112 to 118 (xelpg_pat_table) and lines
 * 611 to 618 (xe_pat_init_early(): index 3 for cached kernel memory, index
 * 2 for uncached).  Values referenced: Mesa 25.0.7
 * src/intel/dev/intel_device_info.c lines 1189 to 1198 (the Meteor Lake
 * features' cached_coherent and writecombining entries: index 3 for the
 * programs' memory the CPU sees cached, index 1 for the memory the CPU
 * sees uncached).
 */
static const uint32_t xe_pat_xelpg[5] = {
	0x000U, 0x004U, 0x00cU, 0x002U, 0x003U
};

/*
 * The Xe_LPG global memory object control state table: index 0 defers to
 * the page attributes; 1 caches in L3 and L4; 2, 4, 6 and 8 cache in L4
 * and 3, 5, 7 and 9 do not (their L3 control differs, see the L3 table);
 * 14 is the display's, cached in L3 and write-through in L4; 15 is the
 * non-displayable compression control surface's, cached in L4; 10 to 13
 * are not used and repeat index 1.  The fields are ignore-PAT in bit 8 and
 * the L4 policy in bits 3:2 (write-through 1, uncached 3).  Index 9 is the
 * uncached one.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_mocs.c lines 66 to
 * 69 (IG_PAT and the cache policy masks), lines 99 to 101 (L4_1_WT,
 * L4_3_UC), lines 447 to 496 (mtl_mocs_desc[]) and lines 625 to 632
 * (get_mocs_settings(): 16 states, uc_index 9, the unused ones as state
 * 1).
 */
static const uint32_t xe_mocs_xelpg[16] = {
	0x000U, 0x100U, 0x100U, 0x10cU, 0x100U, 0x10cU, 0x100U, 0x10cU,
	0x100U, 0x10cU, 0x100U, 0x100U, 0x100U, 0x100U, 0x104U, 0x100U
};

/*
 * The Xe_LPG L3 cache control table, eight registers each holding the L3
 * control of two object control states (state 2n in bits 15:0, 2n + 1 in
 * bits 31:16).  A state's L3 control is the lookup bit 7, the global
 * observation bit 6, and the cacheability in bits 5:4 (uncached 1,
 * write-back 3): states 0, 1, 10 to 14 look up and write back (0xb0), 2
 * and 3 look up and are uncached (0x90), 4 and 5 look up with global
 * observation (0xd0), 6 and 7 do not look up (0x10), and 8, 9 and 15 do
 * not look up and observe globally (0x50).
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_mocs.c lines 447 to
 * 496 (mtl_mocs_desc[]), lines 683 to 686, lines 725 to 762
 * (get_entry_l3cc(), l3cc_combine(), init_l3cc_table()) and
 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 407 to 418 (the L3 fields of
 * XELP_LNCFCMOCS()).
 */
static const uint32_t xe_mocs_l3_xelpg[8] = {
	0x00b000b0U, 0x00900090U, 0x00d000d0U, 0x00100010U,
	0x00500050U, 0x00b000b0U, 0x00b000b0U, 0x005000b0U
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
 * The workarounds the GuC of Xe_LPG, Xe_LPG+ and Xe_LPM+ applies: it blocks
 * interrupts while the GuC waits for a memory sequence to go idle, and
 * resets the batch buffer stack pointer when it switches functions (from
 * release 70.44.0).  Those that apply only to early steppings are not
 * listed.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa_oob.rules lines 38
 * to 39 (16021333562 for graphics 12.00 to 12.74 and media 13.00) and
 * lines 48 to 49 (16026508708), drivers/gpu/drm/xe/xe_guc_ads.c lines 298
 * to 300 and 328 to 329 (guc_waklv_init(): the release 70.44.0) and
 * drivers/gpu/drm/xe/abi/guc_klvs_abi.h lines 497 and 504
 * (GUC_WORKAROUND_KLV_BLOCK_INTERRUPTS_WHEN_MGSR_BLOCKED,
 * GUC_WA_KLV_RESET_BB_STACK_PTR_ON_VF_SWITCH).
 */
static const struct xe_guc_workaround xe_guc_workarounds_xelpg[] = {
	{ XE_GUC_WA_BLOCK_INTERRUPTS_MGSR, 0U, 0U, { 0U, 0U } },
	{ XE_GUC_WA_STACK_RESET_SWITCH, 0x00462c00U, 0U, { 0U, 0U } }
};

/*
 * The register settings of Xe2_LPG's primary GT.  Those of the hardware's
 * workaround lists that apply only to steppings before B0 are left out,
 * as everywhere in the driver.
 */
static const struct xe_register_setting xe_settings_xe2_graphics[] = {
	/*
	 * The L3 cache: the power timer's initial value (bits 9:0) of 0x7f,
	 * the compression control bit 23 set and bit 18 cleared, the
	 * overfetch of compressible partial writes (bit 28) and of 256-byte
	 * compressible reads (bit 20), the stateless compression format
	 * (bits 3:0) of 0, and the read-write flush of the whole cache
	 * (bit 17).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_tuning.c
	 * (gt_tunings[]: "Tuning: L3 cache", "Tuning: Compression Overfetch",
	 * "Tuning: Enable compressible partial write overfetch in L3",
	 * "Tuning: L2 Overfetch Compressible Only", "Tuning: Stateless
	 * compression control", for graphics 20.01 on, and "Tuning: L3 RW
	 * flush all Cache", for 20.04) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h (XEHP_L3SQCREG5,
	 * L3_PWM_TIMER_INIT_VAL_MASK, CCCHKNREG1, L3CMPCTRL, ENCOMPPERFFIX,
	 * L3SQCREG3, COMPPWOVERFETCHEN, L3SQCREG2, COMPMEMRD256BOVRFETCHEN,
	 * STATELESS_COMPRESSION_CTRL, UNIFIED_COMPRESSION_FORMAT,
	 * SCRATCH3_LBCF, RWFLUSHALLEN).
	 */
	{ 0x00b158U, 0x000003ffU, 0x0000007fU, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x008828U, 0x00840000U, 0x00800000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b108U, 0x10000000U, 0x10000000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b104U, 0x00100000U, 0x00100000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x004148U, 0x0000000fU, 0x00000000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b154U, 0x00020000U, 0x00020000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },

	/*
	 * Every engine: no context status or timestamp report into the
	 * global or the per-process status page (masked bits 15 and 14 of
	 * the command streamer's chicken bits), and no idle message while a
	 * semaphore waits (masked bit 12 of the power state control).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (engine_was[]: 18032095049 and 16021639441, 16023105232) and
	 * drivers/gpu/drm/xe/regs/xe_engine_regs.h (CSFE_CHICKEN1,
	 * GHWSP_CSB_REPORT_DIS, PPHWSP_CSB_AND_TIMESTAMP_REPORT_DIS,
	 * RING_PSMI_CTL, RC_SEMA_IDLE_MSG_DISABLE).
	 */
	{ 0x0000d4U, 0x0000c000U, 0x0000c000U, XE_SETTING_MASKED | XE_SETTING_ENGINE_BASE, XE_SETTING_ENGINE, XE_SETTING_ALL_CLASSES },
	{ 0x000050U, 0x00001000U, 0x00001000U, XE_SETTING_MASKED | XE_SETTING_ENGINE_BASE, XE_SETTING_ENGINE, XE_SETTING_ALL_CLASSES },

	/*
	 * The render engine: the clear optimization off (masked bit 6 of the
	 * half slice's chicken bits 7), and no null query for an any-hit
	 * shader (bit 10 of the ray tracing control).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (engine_was[]: 14021402888), drivers/gpu/drm/xe/xe_tuning.c
	 * (engine_tunings[]: "Tuning: Disable NULL query for Anyhit Shader",
	 * graphics 20.00 on) and drivers/gpu/drm/xe/regs/xe_gt_regs.h
	 * (HALF_SLICE_CHICKEN7, CLEAR_OPTIMIZATION_DISABLE, RT_CTRL,
	 * DIS_NULL_QUERY).
	 */
	{ 0x00e194U, 0x00000040U, 0x00000040U, XE_SETTING_MASKED, XE_SETTING_ENGINE, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x00e530U, 0x00000400U, 0x00000400U, 0U, XE_SETTING_ENGINE, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },

	/*
	 * The render reset domain, on its first render or compute engine:
	 * the load store cache's sequential access upgrade off (bit 13 of its
	 * chicken bits), its allocation starvation fix off and its sampler
	 * loads under the render surface's control (bits 15 and 12 of the
	 * upper word), the end-of-thread pending check's flush off (masked
	 * bit 14 of row chicken 3), no thread dispatch push (masked bit 9 of
	 * row chicken 4), the shared local memory restore at a mid-thread
	 * preemption and no spare resource check (masked bits 11 and 6 of the
	 * thread dispatch chicken bits), and no early end of thread (masked
	 * bit 1 of the row chicken bits).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (engine_was[]: 18032247524, 16018712365, 14018471104, 14020338487,
	 * 18034896535, 16018610683, 13012615864, 16018737384) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h (LSC_CHICKEN_BIT_0,
	 * SEQUENTIAL_ACCESS_UPGRADE_DISABLE, LSC_CHICKEN_BIT_0_UDW,
	 * XE2_ALLOC_DPA_STARVE_FIX_DIS, ENABLE_SMP_LD_RENDER_SURFACE_CONTROL,
	 * ROW_CHICKEN3, XE2_EUPEND_CHK_FLUSH_DIS, ROW_CHICKEN4,
	 * DISABLE_TDL_PUSH, TDL_TSL_CHICKEN, SLM_WMTP_RESTORE,
	 * RES_CHK_SPR_DIS, ROW_CHICKEN, EARLY_EOT_DIS).
	 */
	{ 0x00e7c8U, 0x00002000U, 0x00002000U, 0U, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e7ccU, 0x00008000U, 0x00008000U, 0U, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e7ccU, 0x00001000U, 0x00001000U, 0U, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e49cU, 0x00004000U, 0x00004000U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e48cU, 0x00000200U, 0x00000200U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e4c4U, 0x00000800U, 0x00000800U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e4c4U, 0x00000040U, 0x00000040U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e4f0U, 0x00000002U, 0x00000002U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },

	/*
	 * The render engine's context: no credit interface between the
	 * vertex fetch and the tessellation (masked bit 13 of the vertex
	 * fetch's scratch pad), the pixel shader's end collect and its flush
	 * ignoring the pixel shader's dispatch (masked bits 5 and 10 of the
	 * pixel shader's chicken bits), no bottom clip rectangle test
	 * (masked bit 14 of the common slice's chicken bits 1), the fast
	 * clip of tile-based rendering (masked bit 5 of the raster's chicken
	 * bits 2), no compression of the hierarchical depth plane (masked
	 * bit 10 of the windower's chicken bits 3), no automatic strips for
	 * meshes (bits 16 and 15 of the fixed function mode, which is not
	 * masked) and none partial or whole in the vertex fetch (masked bits
	 * 9 and 6 of its skip control), and no clip of a negative bounding
	 * box (masked bit 6 of the raster's chicken bits 1).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (lrc_was[]: 14019386621, 14019877138, 14019988906, 18033852989,
	 * 14021567978, 14020756599, 14021490052, 15016589081) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h (VF_SCRATCHPAD,
	 * XE2_VFG_TED_CREDIT_INTERFACE_DISABLE, XEHP_PSS_CHICKEN,
	 * FD_END_COLLECT, FLSH_IGNORES_PSD, COMMON_SLICE_CHICKEN1,
	 * DISABLE_BOTTOM_CLIP_RECTANGLE_TEST, CHICKEN_RASTER_2,
	 * TBIMR_FAST_CLIP, WM_CHICKEN3, HIZ_PLANE_COMPRESSION_DIS, FF_MODE,
	 * DIS_MESH_PARTIAL_AUTOSTRIP, DIS_MESH_AUTOSTRIP, VFLSKPD,
	 * DIS_PARTIAL_AUTOSTRIP, DIS_AUTOSTRIP, CHICKEN_RASTER_1,
	 * DIS_CLIP_NEGATIVE_BOUNDING_BOX).
	 */
	{ 0x0083a8U, 0x00002000U, 0x00002000U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x007044U, 0x00000020U, 0x00000020U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x007044U, 0x00000400U, 0x00000400U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x007010U, 0x00004000U, 0x00004000U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x006208U, 0x00000020U, 0x00000020U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x005588U, 0x00000400U, 0x00000400U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x006210U, 0x00018000U, 0x00018000U, 0U, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x0062a8U, 0x00000240U, 0x00000240U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x006204U, 0x00000040U, 0x00000040U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) }
};

/*
 * The register settings of Xe2_LPM's media GT.
 */
static const struct xe_register_setting xe_settings_xe2_media[] = {
	/*
	 * Each video decoder's clock gating off where the hardware needs it:
	 * the image enhancement unit (bit 22 of the gating control at 0x3f10
	 * from the engine), the pipe of the multi-format codec (bit 3 at
	 * 0x3f1c), and the 3D unit's shared resources (bit 5 at 0x3f08).
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (gt_was[]: 14017421178, 16021867713, 14019449301, each on every
	 * video decoder) and drivers/gpu/drm/xe/regs/xe_engine_regs.h
	 * (VDBOX_CGCTL3F10, IECPUNIT_CLKGATE_DIS, VDBOX_CGCTL3F1C,
	 * MFXPIPE_CLKGATE_DIS, VDBOX_CGCTL3F08, CG3DDISHRS_CLKGATE_DIS).
	 */
	{ 0x003f10U, 0x00400000U, 0x00400000U, XE_SETTING_ENGINE_BASE, XE_SETTING_GT, XE_SETTING_CLASS(XE_HW_CLASS_VIDEO) },
	{ 0x003f1cU, 0x00000008U, 0x00000008U, XE_SETTING_ENGINE_BASE, XE_SETTING_GT, XE_SETTING_CLASS(XE_HW_CLASS_VIDEO) },
	{ 0x003f08U, 0x00000020U, 0x00000020U, XE_SETTING_ENGINE_BASE, XE_SETTING_GT, XE_SETTING_CLASS(XE_HW_CLASS_VIDEO) },

	/*
	 * The media GT's L3 cache, as the primary GT's: the power timer's
	 * initial value, the compression control, the two overfetches, the
	 * stateless compression format and the read-write flush.
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_tuning.c
	 * (gt_tunings[]: the "- media" entries, for media 20.00 on and, the
	 * stateless compression control, 13.01 on; "Tuning: L3 RW flush all
	 * cache - media" for 20.00) and drivers/gpu/drm/xe/regs/xe_gt_regs.h
	 * (XE2LPM_L3SQCREG5, XE2LPM_CCCHKNREG1, XE2LPM_L3SQCREG3,
	 * XE2LPM_L3SQCREG2, STATELESS_COMPRESSION_CTRL,
	 * XE2LPM_SCRATCH3_LBCF).
	 */
	{ 0x00b658U, 0x000003ffU, 0x0000007fU, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x0082a8U, 0x00840000U, 0x00800000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b608U, 0x10000000U, 0x10000000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b604U, 0x00100000U, 0x00100000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x004148U, 0x0000000fU, 0x00000000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x00b654U, 0x00020000U, 0x00020000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },

	/*
	 * Every engine: no context status or timestamp report into the
	 * status pages, and no idle message while a semaphore waits, as on
	 * the primary GT.
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wa.c
	 * (engine_was[]: 16021639441, 16023105232) and
	 * drivers/gpu/drm/xe/regs/xe_engine_regs.h (CSFE_CHICKEN1,
	 * RING_PSMI_CTL).
	 */
	{ 0x0000d4U, 0x0000c000U, 0x0000c000U, XE_SETTING_MASKED | XE_SETTING_ENGINE_BASE, XE_SETTING_ENGINE, XE_SETTING_ALL_CLASSES },
	{ 0x000050U, 0x00001000U, 0x00001000U, XE_SETTING_MASKED | XE_SETTING_ENGINE_BASE, XE_SETTING_ENGINE, XE_SETTING_ALL_CLASSES }
};

/*
 * The register settings of Xe_LPG's and Xe_LPG+'s primary GT (graphics
 * 12.70 and 12.71).  Those of the hardware's workaround lists that apply
 * only to early steppings are left out, as everywhere in the driver, and
 * so are the settings only the i915 driver makes.
 */
static const struct xe_register_setting xe_settings_xelpg_1270[] = {
	/*
	 * The GT: the compute module's TLB forced to miss (bit 3 of its
	 * control) and the shader queue's RAR enforcement on (bit 23 of
	 * SQCNT1).
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 228 to
	 * 235 (gt_was[]: 14018575942, 22016670082) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 210, 214, 478 and 483
	 * (SQCNT1, ENFORCE_RAR, COMP_MOD_CTRL, FORCE_MISS_FTLB).
	 */
	{ 0x00cf30U, 0x00000008U, 0x00000008U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x008718U, 0x00800000U, 0x00800000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },

	/*
	 * The render engine: the indirect state base address overridden
	 * (masked bit 0 of the sampler mode).
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_tuning.c lines 111
	 * to 115 (engine_tunings[]: "Tuning: Set Indirect State Override") and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 506 and 512
	 * (SAMPLER_MODE, INDIRECT_STATE_BASE_ADDR_OVERRIDE).
	 */
	{ 0x00e18cU, 0x00000001U, 0x00000001U, XE_SETTING_MASKED, XE_SETTING_ENGINE, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },

	/*
	 * The render reset domain, on its first render or compute engine: the
	 * end-of-thread flush fix off (masked bit 9 of row chicken 3), atomic
	 * chaining of typed writes off (masked bit 3 of the data cache's
	 * chicken bits 0) and the thread dispatch's SVHS gating off (masked
	 * bit 1 of row chicken 2).
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 515 to
	 * 530 (engine_was[]: 14017856879, 14015150844, 14020495402) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 531, 534, 550, 555, 564
	 * and 566 (ROW_CHICKEN3, DIS_FIX_EOT1_FLUSH, ROW_CHICKEN2,
	 * DISABLE_TDL_SVHS_GATING, XEHP_HDC_CHICKEN0,
	 * DIS_ATOMIC_CHAINING_TYPED_WRITES).
	 */
	{ 0x00e49cU, 0x00000200U, 0x00000200U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e5f0U, 0x00000008U, 0x00000008U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e4f4U, 0x00000002U, 0x00000002U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },

	/*
	 * The context: the pixel shader's end collect (masked bit 5 of the
	 * pixel shader's chicken bits, render engine), the multisample
	 * optimization reduction off (masked bit 11 of cache mode 1, every
	 * engine) and the L3 power timer's initial value (bits 9:0) of 0x7f
	 * (render engine).  The L3 register is not masked, so the context
	 * image's own value is read and changed.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 653 to
	 * 656 (lrc_was[]: 14019877138) and lines 726 to 729 (18019271663),
	 * drivers/gpu/drm/xe/xe_tuning.c lines 161 to 165 (lrc_tunings[]:
	 * "Tuning: L3 cache") and drivers/gpu/drm/xe/regs/xe_gt_regs.h lines
	 * 155, 156, 169, 171, 451 and 452 (CACHE_MODE_1,
	 * MSAA_OPTIMIZATION_REDUC_DISABLE, XEHP_PSS_CHICKEN, FD_END_COLLECT,
	 * XEHP_L3SQCREG5, L3_PWM_TIMER_INIT_VAL_MASK).
	 */
	{ 0x007044U, 0x00000020U, 0x00000020U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x007004U, 0x00000800U, 0x00000800U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_ALL_CLASSES },
	{ 0x00b158U, 0x000003ffU, 0x0000007fU, 0U, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) }
};

/*
 * The register settings of Xe_LPG+'s primary GT (graphics 12.74): those of
 * Xe_LPG's without the atomic chaining of typed writes, which the hardware
 * fixed before this version.
 */
static const struct xe_register_setting xe_settings_xelpg_1274[] = {
	/*
	 * The GT: the compute module's TLB forced to miss and the shader
	 * queue's RAR enforcement, as on Xe_LPG.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 228 to
	 * 235 (gt_was[]: 14018575942, 22016670082) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 210, 214, 478 and 483
	 * (SQCNT1, ENFORCE_RAR, COMP_MOD_CTRL, FORCE_MISS_FTLB).
	 */
	{ 0x00cf30U, 0x00000008U, 0x00000008U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },
	{ 0x008718U, 0x00800000U, 0x00800000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES },

	/*
	 * The render engine: the indirect state base address overridden.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_tuning.c lines 111
	 * to 115 (engine_tunings[]: "Tuning: Set Indirect State Override") and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 506 and 512
	 * (SAMPLER_MODE, INDIRECT_STATE_BASE_ADDR_OVERRIDE).
	 */
	{ 0x00e18cU, 0x00000001U, 0x00000001U, XE_SETTING_MASKED, XE_SETTING_ENGINE, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },

	/*
	 * The render reset domain, on its first render or compute engine: the
	 * end-of-thread flush fix off and the thread dispatch's SVHS gating
	 * off.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 515 to
	 * 519 and 526 to 530 (engine_was[]: 14017856879, 14020495402) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 531, 534, 550 and 555
	 * (ROW_CHICKEN3, DIS_FIX_EOT1_FLUSH, ROW_CHICKEN2,
	 * DISABLE_TDL_SVHS_GATING).
	 */
	{ 0x00e49cU, 0x00000200U, 0x00000200U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },
	{ 0x00e4f4U, 0x00000002U, 0x00000002U, XE_SETTING_MASKED, XE_SETTING_RESET_DOMAIN, XE_SETTING_ALL_CLASSES },

	/*
	 * The context: the pixel shader's end collect, the multisample
	 * optimization reduction off and the L3 power timer's initial value,
	 * as on Xe_LPG.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 653 to
	 * 656 (lrc_was[]: 14019877138) and lines 726 to 729 (18019271663),
	 * drivers/gpu/drm/xe/xe_tuning.c lines 161 to 165 (lrc_tunings[]:
	 * "Tuning: L3 cache") and drivers/gpu/drm/xe/regs/xe_gt_regs.h lines
	 * 155, 156, 169, 171, 451 and 452 (CACHE_MODE_1,
	 * MSAA_OPTIMIZATION_REDUC_DISABLE, XEHP_PSS_CHICKEN, FD_END_COLLECT,
	 * XEHP_L3SQCREG5, L3_PWM_TIMER_INIT_VAL_MASK).
	 */
	{ 0x007044U, 0x00000020U, 0x00000020U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) },
	{ 0x007004U, 0x00000800U, 0x00000800U, XE_SETTING_MASKED, XE_SETTING_CONTEXT, XE_SETTING_ALL_CLASSES },
	{ 0x00b158U, 0x000003ffU, 0x0000007fU, 0U, XE_SETTING_CONTEXT, XE_SETTING_CLASS(XE_HW_CLASS_RENDER) }
};

/*
 * The register settings of Xe_LPM+'s media GT.
 */
static const struct xe_register_setting xe_settings_xelpmp[] = {
	/*
	 * Each video decoder's multi-format codec pipe clock gating off (bit
	 * 3 of the gating control at 0x3f1c from the engine), and the shader
	 * queue's RAR enforcement on (bit 23 of the media GT's SQCNT1, a
	 * plain register).
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_wa.c lines 151 to
	 * 156 (gt_was[]: 16021867713 on every video decoder) and lines 239 to
	 * 242 (22016670082), drivers/gpu/drm/xe/regs/xe_engine_regs.h lines
	 * 234 and 235 (VDBOX_CGCTL3F1C, MFXPIPE_CLKGATE_DIS) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 211 and 214
	 * (XELPMP_SQCNT1, ENFORCE_RAR).
	 */
	{ 0x003f1cU, 0x00000008U, 0x00000008U, XE_SETTING_ENGINE_BASE, XE_SETTING_GT, XE_SETTING_CLASS(XE_HW_CLASS_VIDEO) },
	{ 0x008718U, 0x00800000U, 0x00800000U, 0U, XE_SETTING_GT, XE_SETTING_ALL_CLASSES }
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
 * The first 15 registers (the copy engine of Xe_LPG loads the first 13)
 * and the render image's two scheduling registers and its power clock
 * register are the same on Xe_LPG and Xe_LPG+, whose images use these
 * tables too.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (XE2_CTX_COMMON, xe2_rcs_offsets[], xe2_bcs_offsets[],
 * xe2_xcs_offsets[]).  Values referenced for Xe_LPG and Xe_LPG+: Linux
 * 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 238 to 300 (gen12_xcs_offsets[],
 * dg2_xcs_offsets[]) and lines 484 to 530 (mtl_rcs_offsets[]).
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
	sizeof(xe_lrc_xe2_render_state) / sizeof(xe_lrc_xe2_render_state[0]),
	XE_LRC_WORD_ADDRESS_SPACE, XE_LRC_WORD_TIMESTAMP_HIGH
};

/*
 * The registers the Xe_LPG and Xe_LPG+ images load after the first 15, by
 * offset from the engine's base: the context's status and the page
 * directory pointers (high and low, 3 to 0).  Xe2 has other registers at
 * the second and third places.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 238 to
 * 300 (gen12_xcs_offsets[], dg2_xcs_offsets[]) and lines 484 to 530
 * (mtl_rcs_offsets[]).
 */
static const uint16_t xe_lrc_xelpg_context_registers[9] = {
	0x3a8U, 0x28cU, 0x288U, 0x284U, 0x280U, 0x27cU, 0x278U, 0x274U, 0x270U
};

/*
 * The steps of the Xe_LPG and Xe_LPG+ images: the render image's four
 * loads, the copy image's two (its first with 13 registers and five words
 * left before the second), and the two of every other class.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 484 to
 * 530 (mtl_rcs_offsets[]), lines 238 to 268 (gen12_xcs_offsets[]) and
 * lines 270 to 300 (dg2_xcs_offsets[]), and lines 621 to 647
 * (reg_offsets(): the table of each class).
 */
static const struct xe_lrc_step xe_lrc_xelpg_render_steps[] = {
	{ 1U, 1U, 15U, xe_lrc_xe2_ring_registers },
	{ 1U, 1U, 9U, xe_lrc_xelpg_context_registers },
	{ 2U, 1U, 2U, xe_lrc_xe2_render_registers },
	{ 6U, 0U, 1U, xe_lrc_xe2_render_power_registers }
};
static const struct xe_lrc_step xe_lrc_xelpg_copy_steps[] = {
	{ 1U, 1U, 13U, xe_lrc_xe2_ring_registers },
	{ 5U, 1U, 9U, xe_lrc_xelpg_context_registers }
};
static const struct xe_lrc_step xe_lrc_xelpg_other_steps[] = {
	{ 1U, 1U, 15U, xe_lrc_xe2_ring_registers },
	{ 1U, 1U, 9U, xe_lrc_xelpg_context_registers }
};

/*
 * The 3D state commands an Xe_LPG or Xe_LPG+ render golden image is
 * primed with, the same as Xe2's but for the last: the drawing rectangle
 * in its non-pipelined form (opcode 1, sub-opcode 0), where Xe2 uses the
 * pipelined one.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 2378 to
 * 2429 (xe_hpg_svg_state[]) and lines 2431 to 2490
 * (xe_lrc_emit_hwe_state_instructions(): the replacement of the drawing
 * rectangle only from graphics 20),
 * drivers/gpu/drm/xe/instructions/xe_gfxpipe_commands.h lines 35, 57 and
 * 150 (GFXPIPE_3D_CMD, CMD_3DSTATE_DRAWING_RECTANGLE_FAST,
 * CMD_3DSTATE_DRAWING_RECTANGLE) and drivers/gpu/drm/xe/xe_wa_oob.rules
 * lines 34 and 35 (14019789679 for graphics 12.70 to 20.04).
 */
static const struct xe_lrc_state_command xe_lrc_xelpg_render_state[] = {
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
	{ 0x787a0000U, 8U }, { 0x79000000U, 4U }
};

/*
 * How Xe_LPG and Xe_LPG+ contexts are laid out: a page of status then 13
 * pages of render or compute state and one of any other engine's state;
 * the engine state proper starts after the status page and the 96 words
 * of register loads.  The images hold neither an address space ID nor a
 * 64-bit context timestamp, so the two words are not set.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 115 to
 * 159 (xe_gt_lrc_hang_replay_size(), xe_gt_lrc_size() for graphics before
 * 20: no indirect ring state page) and lines 720 to 730
 * (xe_lrc_reg_size()).
 */
static const struct xe_context_layout xe_contexts_xelpg = {
	{ 14U * 4096U, 2U * 4096U, 2U * 4096U, 2U * 4096U, 2U * 4096U, 14U * 4096U },
	{
		xe_lrc_xelpg_render_steps,
		xe_lrc_xelpg_other_steps,
		xe_lrc_xelpg_other_steps,
		xe_lrc_xelpg_copy_steps,
		xe_lrc_xelpg_other_steps,
		xe_lrc_xelpg_other_steps
	},
	{
		sizeof(xe_lrc_xelpg_render_steps) / sizeof(xe_lrc_xelpg_render_steps[0]),
		sizeof(xe_lrc_xelpg_other_steps) / sizeof(xe_lrc_xelpg_other_steps[0]),
		sizeof(xe_lrc_xelpg_other_steps) / sizeof(xe_lrc_xelpg_other_steps[0]),
		sizeof(xe_lrc_xelpg_copy_steps) / sizeof(xe_lrc_xelpg_copy_steps[0]),
		sizeof(xe_lrc_xelpg_other_steps) / sizeof(xe_lrc_xelpg_other_steps[0]),
		sizeof(xe_lrc_xelpg_other_steps) / sizeof(xe_lrc_xelpg_other_steps[0])
	},
	4096U + 96U * 4U,
	xe_lrc_xelpg_render_state,
	sizeof(xe_lrc_xelpg_render_state) / sizeof(xe_lrc_xelpg_render_state[0]),
	0U, 0U
};

/*
 * The graphics IP versions.  Xe2_LPG (Lunar Lake) is driven; Xe_LPG and
 * Xe_LPG+ (Meteor Lake, Arrow Lake) have their tables but are not driven
 * yet.  Xe_LPG and Xe_LPG+ share one context layout.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c
 * (graphics_ips[], graphics_xelpg, XE2_GFX_FEATURES: the engines, the
 * page table levels as vm_max_level + 1, has_flat_ccs) and
 * drivers/gpu/drm/xe/xe_gt_mcr.c (dss_per_group(), the fallback of 4 DSS
 * per steering group until the GuC's table says otherwise),
 * drivers/gpu/drm/xe/xe_hw_engine.c (hw_engine_setup_default_state(): the
 * priority memory read from graphics 20.01) and
 * drivers/gpu/drm/xe/xe_wa_oob.rules (16023105232 for graphics 20.01 to
 * 30.05: the idle delay in each engine's saved registers).  Values
 * referenced for the Xe_LPG rows: Linux 7.2 drivers/gpu/drm/xe/xe_pci.c
 * lines 57 and 58, 91 to 99 (graphics_xelpg: its engines, page table
 * levels, one DSS fuse register of each kind, range invalidations and no
 * address space IDs), lines 101 to 103 (XE2_GFX_FEATURES: has_asid, which
 * Xe_LPG lacks) and lines 370 to 381, drivers/gpu/drm/xe/xe_guc.c lines
 * 220 and 221 and 1015 and 1016 (the GuC's control word and shim control),
 * drivers/gpu/drm/xe/xe_wa_oob.rules lines 17 to 19 (14018913170), 40 and
 * 41 (14016712196) and 46 and 47 (no idle delay before graphics 20.01),
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines 87 to 95 (no descriptor
 * registers before graphics 20) and Mesa 25.0.7 src/intel/isl/isl.c lines
 * 113 to 139 (the executor's object control states).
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
		xe_pat_xe2, 32U, 0x00fU, 2U, 3U, 1U, 0U,
		xe_mocs_xe2, 16U, 3U,
		xe_guc_workarounds_xe2_graphics,
		sizeof(xe_guc_workarounds_xe2_graphics) / sizeof(xe_guc_workarounds_xe2_graphics[0]),
		&xe_contexts_xe2,
		1U, 1U,
		xe_settings_xe2_graphics,
		sizeof(xe_settings_xe2_graphics) / sizeof(xe_settings_xe2_graphics[0]),
		0U, 0U, 0U,
		NULL, 0U,

		/* Xe2_LPG's executor uses state 1 for its own, external and blitter work and sets no uncached state. */
		1U, 1U, 0U, 1U,
		0U, 0U,

		/* Xe2_LPG has range invalidations, address space IDs and the GGTT invalidation descriptors. */
		1U, 1U, 1U,
		0U, 0U, 0U
	},
	{
		1270U, "Xe_LPG", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{
			xe_steering_xelpg_graphics_instance0,
			xe_steering_xelpg_graphics_dss,
			NULL,
			NULL,
			xe_steering_xelpg_graphics_l3_bank
		},
		xe_pat_xelpg, 5U, 0U, 3U, 2U, 3U, 1U,
		xe_mocs_xelpg, 16U, 9U,
		xe_guc_workarounds_xelpg,
		sizeof(xe_guc_workarounds_xelpg) / sizeof(xe_guc_workarounds_xelpg[0]),
		&xe_contexts_xelpg,
		0U, 0U,
		xe_settings_xelpg_1270,
		sizeof(xe_settings_xelpg_1270) / sizeof(xe_settings_xelpg_1270[0]),

		/* Xe_LPG has one DSS fuse register of each kind, a fixed compute engine and no page attribute for address translation. */
		1U, 1U, 1U,
		xe_mocs_l3_xelpg, 8U,

		/* The executor's own, external, uncached and blitter object control states. */
		1U, 14U, 5U, 9U,

		/* The GuC's timestamp counter check on leaving RC6, and a shim control without an object control state. */
		XE_GUC_WA_TSC_CHECK_ON_RC6, 1U,

		/* Xe_LPG has range invalidations, no address space IDs and no GGTT invalidation descriptors. */
		1U, 0U, 0U,

		/* Its render flush starts with a depth cache flush, names no untyped cache, and every engine of both GTs takes the default object control. */
		1U, 1U, 1U
	},
	{
		1271U, "Xe_LPG", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{
			xe_steering_xelpg_graphics_instance0,
			xe_steering_xelpg_graphics_dss,
			NULL,
			NULL,
			xe_steering_xelpg_graphics_l3_bank
		},
		xe_pat_xelpg, 5U, 0U, 3U, 2U, 3U, 1U,
		xe_mocs_xelpg, 16U, 9U,
		xe_guc_workarounds_xelpg,
		sizeof(xe_guc_workarounds_xelpg) / sizeof(xe_guc_workarounds_xelpg[0]),
		&xe_contexts_xelpg,
		0U, 0U,
		xe_settings_xelpg_1270,
		sizeof(xe_settings_xelpg_1270) / sizeof(xe_settings_xelpg_1270[0]),

		/* Xe_LPG has one DSS fuse register of each kind, a fixed compute engine and no page attribute for address translation. */
		1U, 1U, 1U,
		xe_mocs_l3_xelpg, 8U,

		/* The executor's own, external, uncached and blitter object control states. */
		1U, 14U, 5U, 9U,

		/* The GuC's timestamp counter check on leaving RC6, and a shim control without an object control state. */
		XE_GUC_WA_TSC_CHECK_ON_RC6, 1U,

		/* Xe_LPG has range invalidations, no address space IDs and no GGTT invalidation descriptors. */
		1U, 0U, 0U,

		/* Its render flush starts with a depth cache flush, names no untyped cache, and every engine of both GTs takes the default object control. */
		1U, 1U, 1U
	},
	{
		1274U, "Xe_LPG+", 0U,
		XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		XE_ENGINE_BIT(XE_ENGINE_COMPUTE0),
		4U, 0U, 4U,
		{
			xe_steering_xelpg_graphics_instance0,
			xe_steering_xelpg_graphics_dss,
			NULL,
			NULL,
			xe_steering_xelpg_graphics_l3_bank
		},
		xe_pat_xelpg, 5U, 0U, 3U, 2U, 3U, 1U,
		xe_mocs_xelpg, 16U, 9U,
		xe_guc_workarounds_xelpg,
		sizeof(xe_guc_workarounds_xelpg) / sizeof(xe_guc_workarounds_xelpg[0]),
		&xe_contexts_xelpg,
		0U, 0U,
		xe_settings_xelpg_1274,
		sizeof(xe_settings_xelpg_1274) / sizeof(xe_settings_xelpg_1274[0]),

		/* Xe_LPG has one DSS fuse register of each kind, a fixed compute engine and no page attribute for address translation. */
		1U, 1U, 1U,
		xe_mocs_l3_xelpg, 8U,

		/* The executor's own, external, uncached and blitter object control states. */
		1U, 14U, 5U, 9U,

		/* The GuC's timestamp counter check on leaving RC6, and a shim control without an object control state. */
		XE_GUC_WA_TSC_CHECK_ON_RC6, 1U,

		/* Xe_LPG has range invalidations, no address space IDs and no GGTT invalidation descriptors. */
		1U, 0U, 0U,

		/* Its render flush starts with a depth cache flush, names no untyped cache, and every engine of both GTs takes the default object control. */
		1U, 1U, 1U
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
 * Lake, Arrow Lake) has its tables but is not driven yet.  Both may have
 * the security controller's memory in the stolen memory; Xe2_LPM also needs
 * a write to its GT after every 63 GGTT entry writes.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c (media_ips[]),
 * drivers/gpu/drm/xe/xe_wa_oob.rules (14019821291 for media 13.00 to
 * 20.00, 22019338487 for media 20.00) and drivers/gpu/drm/xe/xe_ggtt.c
 * (ggtt_update_access_counter(): 63 writes); the idle delay in each
 * engine's saved registers from drivers/gpu/drm/xe/xe_wa_oob.rules
 * (16023105232 for media 13.01 to 30.02).  Values referenced for Xe_LPM+:
 * Linux 7.2 drivers/gpu/drm/xe/xe_pci.c lines 146 to 152 and 182
 * (media_xelpmp), drivers/gpu/drm/xe/xe_wa_oob.rules lines 15 (14019821291),
 * 17 and 18 (14018913170), 30 to 32 (22019338487: media 20.00 only) and 46
 * and 47, drivers/gpu/drm/xe/xe_mocs.c lines 258 to 266 (the media GT's
 * registers are plain before media 20) and drivers/gpu/drm/xe/xe_guc.c
 * lines 220 and 221.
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
		1U,
		xe_settings_xe2_media,
		sizeof(xe_settings_xe2_media) / sizeof(xe_settings_xe2_media[0]),
		0U, 0U
	},
	{
		1300U, "Xe_LPM+", 0U,
		XE_MEDIA_ENGINES,
		{
			NULL,
			NULL,
			NULL,
			xe_steering_xelpmp_slice,
			NULL
		},
		0U, 1U,
		xe_guc_workarounds_xelpg,
		sizeof(xe_guc_workarounds_xelpg) / sizeof(xe_guc_workarounds_xelpg[0]),
		0U,
		xe_settings_xelpmp,
		sizeof(xe_settings_xelpmp) / sizeof(xe_settings_xelpmp[0]),

		/* Xe_LPM+ writes its object control states as plain registers, and the GuC checks the timestamp counter on leaving RC6. */
		1U,
		XE_GUC_WA_TSC_CHECK_ON_RC6
	}
};

/*
 * The display IP versions.  Display 20's engine is driven natively: its
 * largest DMC program, DC6 as the deepest state (the DC6 enable bit), and
 * no wake lock, which the hardware has but Linux leaves off before
 * display 30.  Display 14 keeps the firmware's framebuffer for now.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_device.c (gmdid_display_map[],
 * and the four pipes of the pipe mask in XE_LPDP_FEATURES, which both
 * versions use), drivers/gpu/drm/i915/display/intel_dmc.c
 * (XE2LPD_DMC_MAX_FW_SIZE, XELPDP_DMC_MAX_FW_SIZE),
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (get_allowed_dc_mask(): max_dc 2 for display 20) and
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c
 * (intel_dmc_wl_sanitize_param()).
 *
 * Display 14 enables DC6 at most, as display 20 does: its DC3CO state
 * serves only the panel self refresh, which the driver does not use; its
 * traits are platform.h's XE_DISPLAY_TRAITS_XE_LPDP.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_power.c lines 950 to 966 (get_allowed_dc_mask()).
 */
static const struct xe_display_ip xe_display_ips[] = {
	{ 2000U, "Xe2_LPD", 4U, 1U, 0x8000U, 0x00000002U, 0U, 0U },
	{ 1400U, "Xe_LPD+", 4U, 0U, 0x7000U, 0x00000002U, 0U, XE_DISPLAY_TRAITS_XE_LPDP }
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

/*
 * Gathers the register settings of one place from an IP's table, for one
 * engine or for the GT's own registers.
 */
unsigned
drv_xe_platform_gather_settings(
	const struct xe_register_setting *table,
	unsigned count,
	enum xe_setting_place place,
	const struct xe_engine_info *engine,
	unsigned reset_domain,
	struct xe_register_value *values,
	unsigned capacity)
{
	const struct xe_register_setting *setting;
	uint32_t offset;
	unsigned gathered;
	unsigned index;
	unsigned value;

	/*
	 * Walks the table: each setting of the place that applies here adds
	 * its bits to its register's value, or starts the register's value.
	 */
	gathered = 0U;
	for (index = 0U; index < count; index++) {
		setting = &table[index];
		if (setting->place != place)
			continue;

		/*
		 * The GT's own registers are the GT settings not counted from an
		 * engine's base; an engine takes the other places' settings, and
		 * the GT settings counted from its base.
		 */
		if (engine == NULL) {
			if (place != XE_SETTING_GT || (setting->flags & XE_SETTING_ENGINE_BASE) != 0U)
				continue;
		} else if (place == XE_SETTING_GT && (setting->flags & XE_SETTING_ENGINE_BASE) == 0U) {
			continue;
		}

		/* An engine of another class does not take the setting. */
		if (engine != NULL &&
		    setting->classes != XE_SETTING_ALL_CLASSES &&
		    (setting->classes & XE_SETTING_CLASS(engine->hw_class)) == 0U)
			continue;

		/* The render reset domain's settings go on its first render or compute engine only. */
		if (place == XE_SETTING_RESET_DOMAIN && reset_domain == 0U)
			continue;

		/* The register's offset, from the engine's base where the setting counts from it. */
		offset = setting->offset;
		if ((setting->flags & XE_SETTING_ENGINE_BASE) != 0U)
			offset += engine->mmio_base;

		/* Finds the register among those gathered so far. */
		for (value = 0U; value < gathered && value < capacity; value++) {
			if (values[value].offset == offset)
				break;
		}

		/* A register gathered before takes the setting's bits too. */
		if (value < gathered && value < capacity) {
			values[value].clear |= setting->clear;
			values[value].set |= setting->set;
			continue;
		}

		/* A new register, kept while there is room, and counted always. */
		if (gathered < capacity) {
			values[gathered].offset = offset;
			values[gathered].clear = setting->clear;
			values[gathered].set = setting->set;
			values[gathered].flags = setting->flags & XE_SETTING_MASKED;
		}

		gathered++;
	}

	/* The number of registers the settings name. */
	return gathered;
}

/*
 * Reports the frequency of a crystal clock code and the base of the GT's
 * tick-counted delays it gives.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_clock.c
 * (f19_2_mhz, f24_mhz, f25_mhz, f38_4_mhz, ts_base_83, ts_base_52,
 * ts_base_80, read_crystal_clock()) and
 * drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (RPM_CONFIG0_CRYSTAL_CLOCK_FREQ_24_MHZ and the other codes).
 */
int
drv_xe_platform_crystal(
	uint32_t code,
	uint32_t *hz,
	uint32_t *base_ps)
{
	/* Each code the hardware reports. */
	switch (code) {
	case 0U:
		/* 24 MHz. */
		*hz = 24000000U;
		*base_ps = 83333U;
		break;
	case 1U:
		/* 19.2 MHz. */
		*hz = 19200000U;
		*base_ps = 52083U;
		break;
	case 2U:
		/* 38.4 MHz. */
		*hz = 38400000U;
		*base_ps = 52083U;
		break;
	case 3U:
		/* 25 MHz. */
		*hz = 25000000U;
		*base_ps = 80000U;
		break;
	default:
		/* A code the driver does not know. */
		return -1;
	}

	/* Succeeded: the crystal is known. */
	return 0;
}

/*
 * Reports the traits of an Intel PCI product.
 *
 * Touches no hardware: the traits are the attach table's.
 *
 * Values referenced: Linux 7.2 include/drm/intel/pciids.h lines 805 to 806
 * and 818 to 820 (INTEL_ARL_U_IDS, INTEL_MTL_U_IDS) and
 * drivers/gpu/drm/i915/display/intel_display_device.c lines 1376 to 1380
 * (mtl_u_ids[]).
 */
unsigned
drv_xe_platform_product_traits(
	uint16_t product)
{
	size_t index;

	/* Looks the product up in the attach table. */
	for (index = 0U; index < sizeof(xe_products) / sizeof(xe_products[0]); index++) {
		if (xe_products[index].product == product)
			return xe_products[index].traits;
	}

	/* The driver does not attach the product, so it has no traits. */
	return 0U;
}

/*
 * Reports the traits of a display version on a product.
 *
 * Touches no hardware: the traits are the version's, and the product
 * decides only the HDMI miscellaneous control of a C20 PHY.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * lines 2341 to 2373 (is_arrowlake_s_by_host_bridge(),
 * intel_c20_hdmi_tmds_tx_cgf_1()).
 */
uint32_t
drv_xe_platform_display_traits(
	const struct xe_display_ip *display,
	uint16_t product)
{
	uint32_t traits;
	unsigned product_traits;

	/* A display the driver does not know has no differences. */
	if (display == NULL)
		return 0U;

	/* The version's differences from display 20. */
	traits = display->traits;

	/* The U-series products of a version with the termination 2 take the miscellaneous control 3. */
	product_traits = drv_xe_platform_product_traits(product);
	if ((traits & XE_DISPLAY_C20_HDMI_TERM2) != 0U) {
		if ((product_traits & XE_PRODUCT_U_SERIES) != 0U)
			traits |= XE_DISPLAY_C20_HDMI_MISC3;
	}

	/* Succeeded: the version's traits on this product. */
	return traits;
}

/*
 * Works out the steering target of XE_STEERING_L3_BANK from two fuse
 * values.
 *
 * The group is the lowest memory slice bit 3:0 of memory_fuse shows (0
 * when none does), and the instance is bank 0 when bit 0 of the L3 bank
 * mask, bits 6:4 of compute_fuse, is set, and bank 2 otherwise.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_gt_mcr.c lines 314
 * to 327 (init_steering_l3bank(), the branch for graphics 12.70 on) and
 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 233, 236, 237 and 247.
 */
void
drv_xe_platform_l3_bank_target(
	uint32_t memory_fuse,
	uint32_t compute_fuse,
	unsigned *group,
	unsigned *instance)
{
	uint32_t banks;
	uint32_t slices;
	unsigned bit;

	/* Takes the memory slices the memory fuse shows. */
	slices = memory_fuse & XE_FUSE_MEMORY_SLICES_MASK;

	/*
	 * Finds the lowest slice that is shown: its number is the group, and
	 * a fuse that shows none leaves the group at 0.
	 */
	bit = 0U;
	while (slices != 0U && (slices & 0x1U) == 0U) {
		slices >>= 1;
		bit++;
	}
	*group = bit;

	/* Takes the L3 bank mask of the compute fuse. */
	banks = (compute_fuse >> XE_FUSE_COMPUTE_L3_BANKS_SHIFT) & XE_FUSE_COMPUTE_L3_BANKS_MASK;

	/* Bank 0 is present on every part but those whose mask reads 010b. */
	if ((banks & 0x1U) != 0U) {
		*instance = 0U;
	} else {
		*instance = 2U;
	}
}

/*
 * Reports the length a per-process TLB invalidation asks the GuC for.
 *
 * The range goes to the GuC as it is only when the IP has range
 * invalidations and the range, its length and its end, stays within
 * XE_TLB_RANGE_BYTES_MAX; everything else reports 0, which the
 * invalidation message takes as every translation of every address space.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
 * lines 157 to 201 (send_tlb_inval_ppgtt(): lines 175 to 177 fall back to
 * the full invalidation; lines 118 to 148, normalize_invalidation_range(),
 * align a range that stays).
 */
uint64_t
drv_xe_platform_tlb_length(
	const struct xe_graphics_ip *ip,
	uint64_t start,
	uint64_t length)
{
	/* A missing description is treated as an IP with no range invalidation. */
	if (ip == NULL)
		return 0U;

	/* An IP without range invalidations drops every translation. */
	if (ip->has_range_tlb_invalidation == 0U)
		return 0U;

	/* A range longer than the longest one drops every translation. */
	if (length > XE_TLB_RANGE_BYTES_MAX)
		return 0U;

	/*
	 * A range that ends past the longest one drops every translation.
	 * The comparison subtracts the length, which the test above bounds,
	 * so it cannot go below zero and the end is never added up.
	 */
	if (start > XE_TLB_RANGE_BYTES_MAX - length)
		return 0U;

	/* The range stays as asked. */
	return length;
}

/*
 * Reports the address space a range invalidation names.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_vm.c line 1789 (an
 * address space ID only with has_asid; otherwise it stays 0) and
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines 185 and 186 (the ID word of
 * a range invalidation).
 */
uint32_t
drv_xe_platform_tlb_address_space(
	const struct xe_graphics_ip *ip,
	uint32_t address_space)
{
	/* A missing description names no address space. */
	if (ip == NULL)
		return 0U;

	/* An IP that does not tag translations drops the range in every address space. */
	if (ip->has_address_space_id == 0U)
		return 0U;

	/* The IP tags translations, so the range names its address space. */
	return address_space;
}
