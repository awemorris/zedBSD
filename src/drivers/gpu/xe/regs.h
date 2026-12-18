/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Register offsets and fields of the xe driver's GTs: version
 * identification, power wake requests, register steering, fuses and the
 * interrupt summary.  An offset below XE_MEDIA_WINDOW_LENGTH is relative to
 * its GT and moves by XE_MEDIA_WINDOW_BASE on the media GT (mmio.h); an
 * offset above it is absolute.
 */

#ifndef DRIVERS_GPU_XE_REGS_H
#define DRIVERS_GPU_XE_REGS_H

/* The PCI BAR that holds the register block and, past 8 MiB, the GGTT's entries. */
#define XE_REGISTER_BAR			0U

/* How much of that BAR the register block takes. */
#define XE_REGISTER_BLOCK_BYTES		(4U * 1024U * 1024U)

/*
 * The media GT's window into the register block: its GT-relative registers
 * sit this far into the block, and only offsets below the length move.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (MEDIA_GT_GSI_OFFSET, MEDIA_GT_GSI_LENGTH).
 */
#define XE_MEDIA_WINDOW_BASE		0x380000U
#define XE_MEDIA_WINDOW_LENGTH		0x40000U

/*
 * The IP version registers: architecture in bits 31:22, release in bits
 * 21:14, revision in bits 5:0.  The graphics and the media GT read the
 * same GT-relative offset; the display has its own absolute one.  A value
 * of zero means the IP is absent.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (GMD_ID and its fields) and drivers/gpu/drm/xe/xe_pci.c (read_gmdid());
 * the display offset from drivers/gpu/drm/i915/display/intel_display_device.c
 * (probe_gmdid_display()).
 */
#define XE_REG_IP_VERSION		0x00d8cU
#define XE_REG_DISPLAY_IP_VERSION	0x510a0U
#define XE_IP_VERSION_ARCH_SHIFT	22U
#define XE_IP_VERSION_ARCH_MASK		0x3ffU
#define XE_IP_VERSION_RELEASE_SHIFT	14U
#define XE_IP_VERSION_RELEASE_MASK	0xffU
#define XE_IP_VERSION_REVISION_MASK	0x3fU

/*
 * The power wake requests and their acknowledgments, one pair per domain.
 * A request writes the kernel's bit together with its mask bit in the high
 * half; the acknowledgment shows the kernel's bit.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (FORCEWAKE_GT, FORCEWAKE_ACK_GT_MTL, FORCEWAKE_RENDER,
 * FORCEWAKE_ACK_RENDER, FORCEWAKE_MEDIA_VDBOX, FORCEWAKE_ACK_MEDIA_VDBOX,
 * FORCEWAKE_MEDIA_VEBOX, FORCEWAKE_ACK_MEDIA_VEBOX, FORCEWAKE_GSC,
 * FORCEWAKE_ACK_GSC, FORCEWAKE_KERNEL, FORCEWAKE_MT, FORCEWAKE_MT_MASK) and
 * drivers/gpu/drm/xe/xe_force_wake.c (the 50 ms acknowledgment wait).
 */
#define XE_REG_WAKE_GT			0x0a188U
#define XE_REG_WAKE_GT_ACK		0x00dfcU
#define XE_REG_WAKE_RENDER		0x0a278U
#define XE_REG_WAKE_RENDER_ACK		0x00d84U
#define XE_REG_WAKE_VIDEO_BASE		0x0a540U
#define XE_REG_WAKE_VIDEO_ACK_BASE	0x00d50U
#define XE_REG_WAKE_ENHANCE_BASE	0x0a560U
#define XE_REG_WAKE_ENHANCE_ACK_BASE	0x00d70U
#define XE_REG_WAKE_SECURITY		0x0a618U
#define XE_REG_WAKE_SECURITY_ACK	0x00df8U
#define XE_WAKE_KERNEL_BIT		0x00000001U
#define XE_WAKE_KERNEL_MASK_BIT		0x00010000U
#define XE_WAKE_ACK_TIMEOUT_US		50000U

/*
 * Register steering: the semaphore the driver shares with the firmware
 * (a read that returns 1 takes it, a write of 1 gives it back) and the
 * selector of the group and instance a replicated register is read from.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (STEER_SEMAPHORE, MTL_MCR_SELECTOR, MCR_MULTICAST, MTL_MCR_GROUPID,
 * MTL_MCR_INSTANCEID) and drivers/gpu/drm/xe/xe_gt_mcr.c (mcr_lock(), the
 * 10 us wait for the semaphore).
 */
#define XE_REG_STEERING_SEMAPHORE	0x00fd0U
#define XE_REG_STEERING_SELECT		0x00fd4U
#define XE_STEERING_MULTICAST		0x80000000U
#define XE_STEERING_GROUP_SHIFT		8U
#define XE_STEERING_GROUP_MASK		0xfU
#define XE_STEERING_INSTANCE_MASK	0xfU
#define XE_STEERING_SEMAPHORE_TIMEOUT_US	10U

/*
 * The fuses of the engines and of the dual subslices (DSS).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (XEHP_FUSE4, CCS_EN_MASK, GT_L3_EXC_MASK, MIRROR_FUSE3, MEML3_EN_MASK,
 * XE2_NODE_ENABLE_MASK, XELP_GT_GEOMETRY_DSS_ENABLE, GT_VEBOX_VDBOX_DISABLE,
 * GT_VEBOX_DISABLE_MASK, GT_VDBOX_DISABLE_MASK, XEHP_GT_COMPUTE_DSS_ENABLE,
 * XEHPC_GT_COMPUTE_DSS_ENABLE_EXT, XE2_GT_COMPUTE_DSS_2,
 * XE2_GT_GEOMETRY_DSS_1, XE2_GT_GEOMETRY_DSS_2).
 */
#define XE_REG_FUSE_COMPUTE		0x09114U
#define XE_FUSE_COMPUTE_ENGINES_SHIFT	16U
#define XE_FUSE_COMPUTE_ENGINES_MASK	0xfU
#define XE_FUSE_COMPUTE_L3_BANKS_SHIFT	4U
#define XE_FUSE_COMPUTE_L3_BANKS_MASK	0x7U
#define XE_REG_FUSE_MEMORY		0x09118U
#define XE_FUSE_MEMORY_SLICES_MASK	0xfU
#define XE_FUSE_MEMORY_NODES_SHIFT	16U
#define XE_FUSE_MEMORY_NODES_MASK	0xffffU
#define XE_REG_FUSE_MEDIA		0x09140U
#define XE_FUSE_MEDIA_VIDEO_MASK	0xffU
#define XE_FUSE_MEDIA_ENHANCE_SHIFT	16U
#define XE_FUSE_MEDIA_ENHANCE_MASK	0xfU
#define XE_REG_GEOMETRY_DSS_0		0x0913cU
#define XE_REG_GEOMETRY_DSS_1		0x09150U
#define XE_REG_GEOMETRY_DSS_2		0x09154U
#define XE_REG_COMPUTE_DSS_0		0x09144U
#define XE_REG_COMPUTE_DSS_1		0x09148U
#define XE_REG_COMPUTE_DSS_2		0x0914cU

/*
 * The interrupt summary of the device (absolute offsets): the tile master,
 * the graphics master under it, the engine class enables and the engine
 * masks.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_irq_regs.h
 * (DG1_MSTR_TILE_INTR, GFX_MSTR_IRQ, RENDER_COPY_INTR_ENABLE,
 * VCS_VECS_INTR_ENABLE, GUC_SG_INTR_ENABLE, GPM_WGBOXPERF_INTR_ENABLE,
 * CRYPTO_RSVD_INTR_ENABLE, GUNIT_GSC_INTR_ENABLE, CCS_RSVD_INTR_ENABLE,
 * RCS0_RSVD_INTR_MASK, BCS_RSVD_INTR_MASK, VCS0_VCS1_INTR_MASK,
 * VCS2_VCS3_INTR_MASK, VECS0_VECS1_INTR_MASK, HECI2_RSVD_INTR_MASK,
 * GUC_SG_INTR_MASK, GPM_WGBOXPERF_INTR_MASK, CRYPTO_RSVD_INTR_MASK,
 * GUNIT_GSC_INTR_MASK, CCS0_CCS1_INTR_MASK, CCS2_CCS3_INTR_MASK,
 * XEHPC_BCS7_BCS8_INTR_MASK).
 */
#define XE_REG_TILE_INTERRUPT		0x190008U
#define XE_REG_GRAPHICS_INTERRUPT	0x190010U
#define XE_REG_RENDER_COPY_ENABLE	0x190030U
#define XE_REG_VIDEO_ENHANCE_ENABLE	0x190034U
#define XE_REG_GUC_ENABLE		0x190038U
#define XE_REG_POWER_ENABLE		0x19003cU
#define XE_REG_CRYPTO_ENABLE		0x190040U
#define XE_REG_SECURITY_ENABLE		0x190044U
#define XE_REG_COMPUTE_ENABLE		0x190048U
#define XE_REG_RENDER_MASK		0x190090U
#define XE_REG_COPY_MASK		0x1900a0U
#define XE_REG_VIDEO_0_1_MASK		0x1900a8U
#define XE_REG_VIDEO_2_3_MASK		0x1900acU
#define XE_REG_ENHANCE_0_1_MASK		0x1900d0U
#define XE_REG_SECURITY_HECI_MASK	0x1900e4U
#define XE_REG_GUC_MASK			0x1900e8U
#define XE_REG_POWER_MASK		0x1900ecU
#define XE_REG_CRYPTO_MASK		0x1900f0U
#define XE_REG_SECURITY_MASK		0x1900f4U
#define XE_REG_COMPUTE_0_1_MASK		0x190100U
#define XE_REG_COMPUTE_2_3_MASK		0x190104U
#define XE_REG_COPY_7_8_MASK		0x19011cU

/*
 * What the masters say and how a GT's interrupt is named.  The tile
 * master's bit 31 turns the device's interrupt on, and bit 0 says the tile
 * has something; the graphics master's bits 0 and 1 say which GT bank does.
 * A bank's register has a bit per source; selecting one bit in the bank's
 * selector makes the bank's identity register name it: valid in bit 31,
 * the instance in bits 25:20, the class in bits 18:16 and the source's own
 * interrupt bits in 15:0.  Writing the identity back acknowledges it, and
 * writing the bank's bits back clears them.  The GuCs are class 4: the
 * primary GT's instance 0, the media GT's instance 16.  A GuC's interrupt
 * bit 15 says it wrote to its GuC-to-host ring.  The enable register has
 * one GuC bit for both GTs (bit 31); the mask register has the primary
 * GT's GuC in bits 31:16 and the media GT's in 15:0.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_irq_regs.h
 * (DG1_MSTR_IRQ, DG1_MSTR_TILE(), GT_DW_IRQ(), GT_INTR_DW(),
 * INTR_IDENTITY_REG(), INTR_DATA_VALID, INTR_ENGINE_INSTANCE(),
 * INTR_ENGINE_CLASS(), INTR_ENGINE_INTR(), OTHER_GUC_INSTANCE,
 * IIR_REG_SELECTOR(), ENGINE1_MASK, ENGINE0_MASK),
 * drivers/gpu/drm/xe/regs/xe_guc_regs.h (GUC_INTR_GUC2HOST),
 * drivers/gpu/drm/xe/xe_hw_engine_types.h (XE_ENGINE_CLASS_OTHER),
 * drivers/gpu/drm/xe/xe_irq.c (OTHER_MEDIA_GUC_INSTANCE, gt_irq_handler(),
 * pick_engine_gt()) and drivers/gpu/drm/xe/xe_guc.c (guc_enable_irq()).
 */
#define XE_TILE_INTERRUPT_ON		0x80000000U
#define XE_TILE_INTERRUPT_TILE0		0x00000001U
#define XE_GRAPHICS_INTERRUPT_BANKS	0x00000003U
#define XE_REG_GT_BANK			0x190018U
#define XE_REG_GT_IDENTITY		0x190060U
#define XE_REG_GT_SELECTOR		0x190070U
#define XE_GT_BANK_COUNT		2U
#define XE_IDENTITY_VALID		0x80000000U
#define XE_IDENTITY_INSTANCE_SHIFT	20U
#define XE_IDENTITY_INSTANCE_MASK	0x3fU
#define XE_IDENTITY_CLASS_SHIFT		16U
#define XE_IDENTITY_CLASS_MASK		0x7U
#define XE_IDENTITY_BITS_MASK		0xffffU
#define XE_IDENTITY_CLASS_OTHER		4U
#define XE_IDENTITY_GUC_PRIMARY		0U
#define XE_IDENTITY_GUC_MEDIA		16U
#define XE_GUC_INTERRUPT_RECEIVE	0x8000U
#define XE_GUC_ENABLE_RECEIVE		(XE_GUC_INTERRUPT_RECEIVE << 16)
#define XE_GUC_MASK_PRIMARY_SHIFT	16U
#define XE_GUC_MASK_MEDIA_SHIFT		0U

/*
 * The power unit's and the miscellaneous unit's interrupt blocks: each a
 * status, mask, identity and enable register in a row.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_irq_regs.h
 * (PCU_IRQ_OFFSET, GU_MISC_IRQ_OFFSET) and drivers/gpu/drm/xe/xe_irq.c
 * (IMR, IIR, IER).
 */
#define XE_REG_POWER_UNIT_BLOCK		0x444e0U
#define XE_REG_MISC_UNIT_BLOCK		0x444f0U
#define XE_BLOCK_MASK			0x4U
#define XE_BLOCK_IDENTITY		0x8U
#define XE_BLOCK_ENABLE			0xcU

/*
 * The graphics memory control: the size of the GGTT's table (the GGMS
 * field, which must read 3 for 8 MiB) and of the data stolen memory (the
 * GMS field: 0 to 4 in steps of 32 MiB, 0xf0 to 0xfe in steps of 4 MiB
 * from 4 MiB).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (GGC, GMS_MASK, GGMS_MASK) and drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated()).
 */
#define XE_REG_MEMORY_CONTROL		0x108040U
#define XE_MEMORY_CONTROL_GGMS_SHIFT	6U
#define XE_MEMORY_CONTROL_GGMS_MASK	0x3U
#define XE_MEMORY_CONTROL_GGMS_8MIB	0x3U
#define XE_MEMORY_CONTROL_GMS_SHIFT	8U
#define XE_MEMORY_CONTROL_GMS_MASK	0xffU

/*
 * The part of the stolen memory the microcontrollers keep at its top (a
 * 64-bit register read as two words): its size code in bits 9:7, where 0
 * to 3 mean 1, 2, 4 and 8 MiB and 5 and 6 mean 16 and 32 MiB.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (STOLEN_RESERVED, WOPCM_SIZE_MASK) and
 * drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c (get_wopcm_size()).
 */
#define XE_REG_STOLEN_RESERVED		0x1082c0U
#define XE_STOLEN_RESERVED_SIZE_SHIFT	7U
#define XE_STOLEN_RESERVED_SIZE_MASK	0x7U

/*
 * The base the firmware gives the security controller's private memory,
 * a 64-bit media GT register read as two words; the low six bits are not
 * part of the address.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (GSCPSMI_BASE) and drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated(), Wa_14019821291).
 */
#define XE_REG_SECURITY_MEMORY_BASE	0x0880cU
#define XE_SECURITY_MEMORY_BASE_LOW_BITS	0x3fULL

/*
 * The first word of the compression metadata's range, whose bit 0 says
 * whether the firmware enabled flat compression.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (XE2_FLAT_CCS_BASE_RANGE_LOWER, XE2_FLAT_CCS_ENABLE).
 */
#define XE_REG_COMPRESSION_RANGE_LOW	0x08800U
#define XE_COMPRESSION_ENABLED		0x1U

/*
 * The page attribute table of a GT: entries 0 to 7 from the first base,
 * 8 to 31 from the second, and the entry used for address translation
 * service requests.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pat.c
 * (_PAT_ATS, _PAT_INDEX()).
 */
#define XE_REG_PAT_LOW_BASE		0x04800U
#define XE_REG_PAT_HIGH_BASE		0x04848U
#define XE_PAT_LOW_ENTRIES		8U
#define XE_REG_PAT_TRANSLATION		0x047fcU

/*
 * The global memory object control state table of a GT, one register
 * per index.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (XEHP_GLOBAL_MOCS()).
 */
#define XE_REG_MOCS_BASE		0x04000U

/*
 * The L3 cache control table of a GT, one register per pair of object
 * control states.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/regs/xe_gt_regs.h lines
 * 405 to 407 (XELP_LNCFCMOCS(), XEHP_LNCFCMOCS()).
 */
#define XE_REG_MOCS_L3_BASE		0x0b020U

/*
 * The GuC's TLB invalidation descriptors, written by the driver before the
 * GuC runs to drop a GT's cached GGTT translations: the second word with
 * its invalidate bit, then the first with its valid bit.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_guc_regs.h
 * (PVC_GUC_TLB_INV_DESC0, PVC_GUC_TLB_INV_DESC0_VALID,
 * PVC_GUC_TLB_INV_DESC1, PVC_GUC_TLB_INV_DESC1_INVALIDATE).
 */
#define XE_REG_TLB_DESCRIPTOR0		0x0cf7cU
#define XE_TLB_DESCRIPTOR0_VALID	0x00000001U
#define XE_REG_TLB_DESCRIPTOR1		0x0cf80U
#define XE_TLB_DESCRIPTOR1_INVALIDATE	0x00000040U

/*
 * The GuC's TLB invalidation control register, which drops a GT's cached
 * GGTT translations on a device without the descriptors above, with its
 * invalidate bit.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/regs/xe_guc_regs.h lines
 * 128 to 129 (GUC_TLB_INV_CR, GUC_TLB_INV_CR_INVALIDATE).
 */
#define XE_REG_TLB_CONTROL		0x0cee8U
#define XE_TLB_CONTROL_INVALIDATE	0x00000001U

/*
 * A device register whose read orders the GGTT writes before it ahead of
 * what the GuC reads next.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (VF_CAP_REG) and drivers/gpu/drm/xe/xe_ggtt.c (xe_ggtt_invalidate()).
 */
#define XE_REG_GGTT_WRITE_BARRIER	0x1901f8U

/*
 * Where the GGTT's entries sit in the register BAR, how far they reach,
 * and the top of the range the GuC can address through it.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ggtt.c
 * (xe_ggtt_init_early(): the table at 8 MiB into the BAR, 8 MiB of it for
 * 4 GiB) and drivers/gpu/drm/xe/regs/xe_gtt_defs.h (GUC_GGTT_TOP).
 */
#define XE_GGTT_TABLE_OFFSET		(8U * 1024U * 1024U)
#define XE_GGTT_TABLE_BYTES		(8U * 1024U * 1024U)
#define XE_GGTT_GUC_TOP			0xfee00000ULL

/*
 * The stolen memory's place in BAR 2: the data stolen memory begins this
 * far past the base the GGTT's device-memory entries count from.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated()).
 */
#define XE_STOLEN_BAR			2U
#define XE_STOLEN_DATA_OFFSET		(8U * 1024U * 1024U)

/*
 * Where the data stolen memory lies in system memory, which the firmware's
 * display, the loader and the CPU's view of it through BAR 2 all name
 * differently: the PCI function's base of data stolen memory (config
 * words 0xc0 and 0xc4, bits 63:20 the address), and the same address in
 * the 64-bit register the device itself holds.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (DSMBASE, BDSM_MASK) and drivers/gpu/drm/i915/i915_reg.h
 * (INTEL_GEN11_BSM_DW0, INTEL_GEN11_BSM_DW1, INTEL_BSM_MASK).
 */
#define XE_PCI_BSM_LOW			0xc0U
#define XE_PCI_BSM_HIGH			0xc4U
#define XE_PCI_BSM_MASK			0xfff00000U
#define XE_REG_DSMBASE			0x1080c0U
#define XE_DSMBASE_MASK			0xfffffffffff00000ULL

/*
 * The universal plane 1 of each pipe: control (enable in bit 31, tiling
 * in bits 12:10), stride (bits 11:0, in units the tiling sets), size
 * (height less one in bits 31:16) and surface (the GGTT address in bits
 * 31:12).  The pipes are 0x1000 apart.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_CTL_1_A, _PLANE_CTL_1_B, PLANE_CTL_ENABLE, PLANE_CTL_TILED_MASK,
 * _PLANE_STRIDE_1_A, PLANE_STRIDE__MASK, _PLANE_SIZE_1_A,
 * PLANE_HEIGHT_MASK, _PLANE_SURF_1_A, PLANE_SURF_ADDR_MASK).
 */
#define XE_REG_PLANE_CONTROL		0x70180U
#define XE_REG_PLANE_STRIDE		0x70188U
#define XE_REG_PLANE_SIZE		0x70190U
#define XE_REG_PLANE_SURFACE		0x7019cU
#define XE_PLANE_PIPE_STRIDE		0x1000U
#define XE_PLANE_ENABLED		0x80000000U
#define XE_PLANE_TILING_SHIFT		10U
#define XE_PLANE_TILING_MASK		0x7U
#define XE_PLANE_STRIDE_MASK		0xfffU
#define XE_PLANE_HEIGHT_SHIFT		16U
#define XE_PLANE_HEIGHT_MASK		0xffffU
#define XE_PLANE_SURFACE_MASK		0xfffff000U

/*
 * The GuC's registers of a GT: its status, the WOPCM split (the GuC's size
 * with its lock bit, its base with its valid bit and the bit that lets the
 * GuC load the HuC), the shim control (the read caches, clock gating and,
 * in bits 27:24, the uncached object control state index), the scratch
 * registers the load parameters go in, the RSA scratch registers, and the
 * DMA engine that copies an image into the WOPCM (source and destination,
 * each with its address space in bits 20:16, the size, and the control with
 * its masked start and move bits).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_guc_regs.h
 * (GUC_STATUS, GUC_WOPCM_SIZE, GUC_WOPCM_SIZE_LOCKED, GUC_SHIM_CONTROL,
 * GUC_MOCS_INDEX_MASK, GUC_ENABLE_MIA_CLOCK_GATING,
 * GUC_ENABLE_READ_CACHE_FOR_WOPCM_DATA, GUC_ENABLE_READ_CACHE_FOR_SRAM_DATA,
 * GUC_ENABLE_READ_CACHE_LOGIC, SOFT_SCRATCH(), UOS_RSA_SCRATCH(),
 * DMA_ADDR_0_LOW, DMA_ADDR_0_HIGH, DMA_ADDR_1_LOW, DMA_ADDR_1_HIGH,
 * DMA_ADDRESS_SPACE_WOPCM, DMA_ADDRESS_SPACE_GGTT, DMA_COPY_SIZE, DMA_CTRL,
 * UOS_MOVE, START_DMA, DMA_GUC_WOPCM_OFFSET, HUC_LOADING_AGENT_GUC,
 * GUC_WOPCM_OFFSET_VALID) and drivers/gpu/drm/xe/xe_uc_fw.c (uc_fw_xfer():
 * the 100 ms wait).
 */
#define XE_REG_GUC_STATUS		0x0c000U
#define XE_REG_GUC_WOPCM_SIZE		0x0c050U
#define XE_GUC_WOPCM_LOCKED		0x00000001U
#define XE_REG_GUC_SHIM			0x0c064U
#define XE_GUC_SHIM_MOCS_SHIFT		24U
#define XE_GUC_SHIM_CLOCK_GATING	0x00008000U
#define XE_GUC_SHIM_CACHE_WOPCM		0x00000400U
#define XE_GUC_SHIM_CACHE_SRAM		0x00000200U
#define XE_GUC_SHIM_CACHE_LOGIC		0x00000002U
#define XE_REG_GUC_SCRATCH		0x0c180U
#define XE_REG_GUC_RSA_SCRATCH		0x0c200U
#define XE_REG_GUC_DMA_SOURCE_LOW	0x0c300U
#define XE_REG_GUC_DMA_SOURCE_HIGH	0x0c304U
#define XE_REG_GUC_DMA_TARGET_LOW	0x0c308U
#define XE_REG_GUC_DMA_TARGET_HIGH	0x0c30cU
#define XE_GUC_DMA_SPACE_WOPCM		(7U << 16)
#define XE_GUC_DMA_SPACE_GGTT		(8U << 16)
#define XE_REG_GUC_DMA_SIZE		0x0c310U
#define XE_REG_GUC_DMA_CONTROL		0x0c314U
#define XE_GUC_DMA_MOVE			0x00000010U
#define XE_GUC_DMA_START		0x00000001U
#define XE_GUC_DMA_TIMEOUT_US		100000U
#define XE_REG_GUC_WOPCM_BASE		0x0c340U
#define XE_GUC_WOPCM_HUC_BY_GUC		0x00000002U
#define XE_GUC_WOPCM_VALID		0x00000001U

/*
 * The GT's reset domains (the GuC's alone in bit 3, with a 5 ms wait), the
 * power interrupt mask (whose bit 9 must be clear for the GuC's timer
 * interrupt), the doorbell enable of the power configuration, and the
 * doorbells each SQIDI has (bits 23:16, less one).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (GDRST, GRDOM_GUC, PMINTRMSK, ARAT_EXPIRED_INTRMSK),
 * drivers/gpu/drm/xe/regs/xe_guc_regs.h (GT_PM_CONFIG, GT_DOORBELL_ENABLE,
 * DIST_DBS_POPULATED, DOORBELLS_PER_SQIDI_MASK) and
 * drivers/gpu/drm/xe/xe_guc.c (xe_guc_reset(), guc_prepare_xfer()).
 */
#define XE_REG_GT_RESET			0x0941cU
#define XE_GT_RESET_GUC			0x00000008U
#define XE_GT_RESET_GUC_TIMEOUT_US	5000U
#define XE_REG_POWER_INTERRUPT_MASK	0x0a168U
#define XE_POWER_TIMER_MASKED		0x00000200U
#define XE_REG_POWER_CONFIG		0x13816cU
#define XE_POWER_DOORBELLS_ENABLED	0x00000001U
#define XE_REG_DOORBELLS		0x00d08U
#define XE_DOORBELLS_PER_SQIDI_SHIFT	16U
#define XE_DOORBELLS_PER_SQIDI_MASK	0xffU

/*
 * The registers a GT's GuC is messaged through (absolute offsets): four
 * message words for each GT, and the interrupt that tells the GuC a
 * message waits.  A request waits 50 ms for its first reply, and 1 s more
 * after a busy reply.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_guc_regs.h
 * (VF_SW_FLAG(), VF_SW_FLAG_COUNT, MED_VF_SW_FLAG(), GUC_HOST_INTERRUPT,
 * MED_GUC_HOST_INTERRUPT) and drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_mmio_send_recv(), xe_guc_notify()).
 */
#define XE_REG_GUC_MESSAGE_PRIMARY	0x190240U
#define XE_REG_GUC_MESSAGE_MEDIA	0x190310U
#define XE_GUC_MESSAGE_WORDS		4U
#define XE_REG_GUC_DOORBELL_PRIMARY	0x1901f0U
#define XE_REG_GUC_DOORBELL_MEDIA	0x190304U
#define XE_GUC_REPLY_TIMEOUT_US		50000U
#define XE_GUC_BUSY_TIMEOUT_US		1000000U

/*
 * The engine registers the driver sets, by offset from the engine's base:
 * the hardware status page's address, the interrupt mask of the hardware
 * status writes, the ring's mode (bit 8 stops it), the interrupt mask, the
 * default object control of the command streamer (masked: write in bits
 * 13:8, read in bits 6:1), the command streamer's chicken bits (masked:
 * bit 7 reads memory at the streamer's priority), the idle delay, the mode
 * (masked: bit 3 leaves the legacy ring mode), and the copy engine's
 * default object control (write in bits 14:9, read in bits 6:1).  The
 * render reset domain's unit mode (masked: bit 0 enables the compute
 * engines) is absolute.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_engine_regs.h
 * (RING_HWS_PGA, RING_HWSTAM, RING_MI_MODE, STOP_RING, RING_IMR,
 * RING_CMD_CCTL, CMD_CCTL_WRITE_OVERRIDE_MASK, CMD_CCTL_READ_OVERRIDE_MASK,
 * CSFE_CHICKEN1, CS_PRIORITY_MEM_READ, RING_IDLEDLY, RING_MODE,
 * GFX_DISABLE_LEGACY_MODE, BLIT_CCTL, BLIT_CCTL_DST_MOCS_MASK,
 * BLIT_CCTL_SRC_MOCS_MASK) and drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (RCU_MODE, RCU_MODE_CCS_ENABLE).
 */
#define XE_ENGINE_STATUS_PAGE		0x080U
#define XE_ENGINE_STATUS_MASK		0x098U
#define XE_ENGINE_RING_MODE		0x09cU
#define XE_ENGINE_INTERRUPT_MASK	0x0a8U
#define XE_ENGINE_DEFAULT_CONTROL	0x0c4U
#define XE_ENGINE_STREAMER_CHICKEN	0x0d4U
#define XE_ENGINE_COPY_CONTROL		0x204U
#define XE_ENGINE_IDLE_DELAY		0x23cU
#define XE_ENGINE_MODE			0x29cU
#define XE_ENGINE_RING_STOP		0x00000100U
#define XE_ENGINE_WRITE_CONTROL_SHIFT	8U
#define XE_ENGINE_READ_CONTROL_SHIFT	1U
#define XE_ENGINE_CONTROL_FIELD		0x3fU
#define XE_ENGINE_COPY_WRITE_SHIFT	9U
#define XE_ENGINE_PRIORITY_READ		0x00000080U
#define XE_ENGINE_MODE_NO_LEGACY	0x00000008U
#define XE_REG_RENDER_UNIT_MODE		0x14800U
#define XE_RENDER_UNIT_COMPUTE		0x00000001U

/*
 * The engine registers read to report a memory fault, by offset from the
 * engine's base: the ring's tail and head, the active head with its upper
 * half, the batch buffer's address with its upper half, the faulting
 * address of the command streamer's fetch with its upper half, the
 * instruction pointer's header and the done bits of the engine's units,
 * and the error identity and status.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_engine_regs.h
 * (RING_TAIL, RING_HEAD, RING_ACTHD, RING_ACTHD_UDW, RING_BBADDR,
 * RING_BBADDR_UDW, RING_DMA_FADD, RING_DMA_FADD_UDW, RING_IPEHR,
 * RING_INSTDONE, RING_EIR, RING_ESR).
 */
#define XE_ENGINE_TAIL			0x030U
#define XE_ENGINE_HEAD			0x034U
#define XE_ENGINE_ACTHD_HIGH		0x05cU
#define XE_ENGINE_DMA_FADD_HIGH		0x060U
#define XE_ENGINE_IPEHR			0x068U
#define XE_ENGINE_INSTDONE		0x06cU
#define XE_ENGINE_ACTHD			0x074U
#define XE_ENGINE_DMA_FADD		0x078U
#define XE_ENGINE_EIR			0x0b0U
#define XE_ENGINE_ESR			0x0b8U
#define XE_ENGINE_BBADDR		0x140U
#define XE_ENGINE_BBADDR_HIGH		0x168U

/*
 * The bits of an engine's interrupt the driver takes under the GuC: the
 * user interrupt (bit 0) and the pipe control notify (bit 4), both in the
 * low half of an engine's field, and the copy engines' field pairs.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_irq_regs.h
 * (GT_RENDER_USER_INTERRUPT, GT_RENDER_PIPECTL_NOTIFY_INTERRUPT) and
 * drivers/gpu/drm/xe/xe_irq.c (xe_irq_enable_hwe(): the irqs, dmask and
 * smask, and which mask register each engine pair uses).
 */
#define XE_IRQ_ENGINE_USER		0x0001U
#define XE_IRQ_ENGINE_NOTIFY		0x0010U

/* The half of a masked register's value that names the bits a write changes. */
#define XE_MASKED_SHIFT			16U

/*
 * A GT's clock configuration (the crystal's frequency in bits 5:3, the
 * timestamp's shift in bits 2:1) and its timestamp mode (bit 0 divides the
 * timestamp's source).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (RPM_CONFIG0, RPM_CONFIG0_CRYSTAL_CLOCK_FREQ_MASK,
 * RPM_CONFIG0_CTC_SHIFT_PARAMETER_MASK, CTC_MODE,
 * CTC_SOURCE_DIVIDE_LOGIC).
 */
#define XE_REG_CLOCK_CONFIG		0x0d00U
#define XE_CLOCK_CRYSTAL_SHIFT		3U
#define XE_CLOCK_CRYSTAL_MASK		0x7U
#define XE_CLOCK_TIMESTAMP_SHIFT	1U
#define XE_CLOCK_TIMESTAMP_MASK		0x3U
#define XE_REG_TIMESTAMP_MODE		0xa26cU
#define XE_TIMESTAMP_MODE_DIVIDER	0x00000001U

/*
 * An engine's idle delay (from its register base, as XE_ENGINE_IDLE_DELAY:
 * the delay in bits 20:0, and bit 31 keeps the engine from switching
 * contexts until it is preempted) and its power context's longest wait
 * (bits 19:0, in units of 640 ns).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_engine_regs.h
 * (RING_IDLEDLY, IDLE_DELAY, INHIBIT_SWITCH_UNTIL_PREEMPTED,
 * RING_PWRCTX_MAXCNT, IDLE_WAIT_TIME) and drivers/gpu/drm/xe/xe_hw_engine.c
 * (adjust_idledly(): the 640 ns units).
 */
#define XE_ENGINE_IDLE_DELAY_MASK	0x001fffffU
#define XE_ENGINE_IDLE_INHIBIT		0x80000000U
#define XE_ENGINE_IDLE_LONGEST		0x054U
#define XE_ENGINE_IDLE_LONGEST_MASK	0x000fffffU
#define XE_ENGINE_IDLE_LONGEST_NS	640U

/*
 * The whole GT's reset (bit 0 of the domain reset register, which the
 * hardware clears when the reset is through, within 5 ms).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gt_regs.h
 * (GDRST, GRDOM_FULL) and drivers/gpu/drm/xe/xe_gt.c (do_gt_reset(): the
 * wait of 5000 us).
 */
#define XE_GT_RESET_FULL		0x00000001U
#define XE_GT_RESET_FULL_TIMEOUT_US	5000U

/*
 * The function reset the driver asks of the device (bit 31 of the control
 * register starts it and reads 1 until the teardown is done; bit 31 of the
 * debug register reads 1 once the device is set up again, and a write of 1
 * clears it), the firmware's bit that forbids it (bit 31 of the protected
 * control register), and the time each step may take (3 s).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (GU_CNTL_PROTECTED, DRIVERINT_FLR_DIS, GU_CNTL, DRIVERFLR, GU_DEBUG,
 * DRIVERFLR_STATUS) and drivers/gpu/drm/xe/xe_device.c (__xe_driver_flr():
 * flr_timeout).
 */
#define XE_REG_FLR_PROTECTED		0x10100cU
#define XE_FLR_FORBIDDEN		0x80000000U
#define XE_REG_FLR_CONTROL		0x101010U
#define XE_FLR_START			0x80000000U
#define XE_REG_FLR_STATUS		0x101018U
#define XE_FLR_DONE			0x80000000U
#define XE_FLR_TIMEOUT_US		3000000U

/*
 * The GT's frequencies and sleep: the fused highest and lowest frequency of
 * the graphics and of the media GT (bits 8:0 and 24:16, raw units), the
 * efficient and the most efficient frequency of each (bits 8:0), the
 * frequency the GT runs at now (relative, bits 8:0, 0 while asleep), the
 * frequency requested (bits 31:23), the render C-state control and state,
 * the power gating enables (render bit 0, media bit 1, each video
 * decoder's two units from bit 3 on, two bits each), and the time the
 * graphics GT and the media GT slept (units of 1.28 us, 32 bits).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_regs.h
 * (MTL_RP_STATE_CAP, MTL_GT_RPA_FREQUENCY, MTL_GT_RPE_FREQUENCY,
 * MTL_MEDIAP_STATE_CAP, MTL_RPN_CAP_MASK, MTL_RP0_CAP_MASK,
 * MTL_MPA_FREQUENCY, MTL_RPA_MASK, MTL_MPE_FREQUENCY, MTL_RPE_MASK),
 * drivers/gpu/drm/xe/regs/xe_gt_regs.h (MTL_MIRROR_TARGET_WP1,
 * MTL_CAGF_MASK, RPNSWREQ, REQ_RATIO_MASK, RC_CONTROL, RC_STATE,
 * POWERGATE_ENABLE, RENDER_POWERGATE_ENABLE, MEDIA_POWERGATE_ENABLE,
 * VDN_HCP_POWERGATE_ENABLE, VDN_MFXVDENC_POWERGATE_ENABLE, GT_GFX_RC6,
 * MTL_MEDIA_MC6) and drivers/gpu/drm/xe/xe_gt_idle.c (xe_gt_idle_init():
 * the 1280 ns units).
 */
#define XE_REG_GRAPHICS_FUSED_FREQUENCY	0x138000U
#define XE_REG_GRAPHICS_MOST_EFFICIENT	0x138008U
#define XE_REG_GRAPHICS_EFFICIENT	0x13800cU
#define XE_REG_MEDIA_FUSED_FREQUENCY	0x138020U
#define XE_REG_MEDIA_MOST_EFFICIENT	0x138028U
#define XE_REG_MEDIA_EFFICIENT		0x13802cU
#define XE_FUSED_HIGHEST_MASK		0x000001ffU
#define XE_FUSED_LOWEST_SHIFT		16U
#define XE_FUSED_LOWEST_MASK		0x000001ffU
#define XE_FREQUENCY_FIELD_MASK		0x000001ffU
#define XE_REG_FREQUENCY_NOW		0x0c60U
#define XE_REG_FREQUENCY_REQUEST	0xa008U
#define XE_FREQUENCY_REQUEST_SHIFT	23U
#define XE_REG_RENDER_SLEEP_CONTROL	0xa090U
#define XE_REG_RENDER_SLEEP_STATE	0xa094U
#define XE_REG_POWER_GATING		0xa210U
#define XE_POWER_GATING_RENDER		0x00000001U
#define XE_POWER_GATING_MEDIA		0x00000002U
#define XE_POWER_GATING_DECODER_SHIFT	3U
#define XE_POWER_GATING_DECODER_UNITS	0x3U
#define XE_REG_GRAPHICS_SLEEP_TIME	0x138108U
#define XE_REG_MEDIA_SLEEP_TIME		0x138048U
#define XE_SLEEP_TIME_UNIT_NS		1280U

#endif
