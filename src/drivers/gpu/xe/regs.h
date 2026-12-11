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

#endif
