/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the xe driver knows of each product and IP version.
 *
 * The PCI product decides only that a device is xe's and which family it
 * belongs to (Lunar Lake, or Meteor Lake and Arrow Lake).  The versions of
 * its graphics, media and display IPs are read from the device, and every
 * difference the driver acts on is a field of the IP's description here,
 * so the code does not branch on a product name.  A version missing from
 * the tables is not driven.
 *
 * Nothing here touches hardware, so the host tests use it as it is.
 */

#ifndef DRIVERS_GPU_XE_PLATFORM_H
#define DRIVERS_GPU_XE_PLATFORM_H

#include "guc-abi.h"
#include "lrc.h"

#include <stddef.h>
#include <stdint.h>

/* The PCI vendor of Intel. */
#define XE_PCI_VENDOR_INTEL		0x8086U

/*
 * The engines of a GT, one bit each in an engine mask.  The numbering is
 * the driver's own; a description's mask names the engines the IP may have
 * and the fuses remove the ones a part does not.
 */
#define XE_ENGINE_RENDER0		0U
#define XE_ENGINE_COPY0			1U
#define XE_ENGINE_COPY8			9U
#define XE_ENGINE_VIDEO0		10U
#define XE_ENGINE_VIDEO_COUNT		8U
#define XE_ENGINE_ENHANCE0		18U
#define XE_ENGINE_ENHANCE_COUNT		4U
#define XE_ENGINE_COMPUTE0		22U
#define XE_ENGINE_COMPUTE_COUNT		4U
#define XE_ENGINE_SECURITY0		26U
#define XE_ENGINE_COUNT			27U

/* One engine's bit in an engine mask. */
#define XE_ENGINE_BIT(engine)		(((uint64_t)1) << (engine))

/*
 * What the hardware calls one engine of the numbering above: its name, its
 * hardware class (lrc.h) and instance, and the base of its registers.
 */
struct xe_engine_info {
	const char *name;
	unsigned hw_class;
	unsigned instance;
	uint32_t mmio_base;
};

/* The families of products the driver attaches. */
enum xe_family {
	XE_FAMILY_NONE = 0,
	XE_FAMILY_METEOR_LAKE,
	XE_FAMILY_LUNAR_LAKE
};

/*
 * One inclusive range of register offsets whose registers are replicated
 * and read through the same steering target.  A table of ranges ends with
 * a range whose last offset is zero.
 */
struct xe_steering_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The kinds of steering target a replicated register can need.  Each GT
 * keeps one group and instance per kind; a register in no table is not
 * replicated.
 *
 * XE_STEERING_L3_BANK is the L3 bank of Xe_LPG and Xe_LPG+ (graphics 12.70
 * to 12.74): its range is 0xb100 to 0xb3ff, its group selects the first
 * memory slice the memory fuse (0x9118, bits 3:0) shows, and its instance
 * selects bank 0, or bank 2 when the compute fuse's L3 bank mask (0x9114,
 * bits 6:4) lacks bank 0.  Xe2_LPG reads those registers through its
 * instance 0 ranges and has no L3 bank table.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_gt_mcr.c lines 122 to
 * 125 (xelpg_l3bank_steering_table), lines 314 to 327
 * (init_steering_l3bank(), the branch for graphics 12.70 on) and lines
 * 535 to 540 (xe_gt_mcr_init(): the tables of graphics 12.70 to 12.74),
 * and drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 233, 236, 237 and 247
 * (XEHP_FUSE4, GT_L3_EXC_MASK, MIRROR_FUSE3, MEML3_EN_MASK).
 */
enum xe_steering_kind {
	XE_STEERING_INSTANCE0 = 0,
	XE_STEERING_DSS,
	XE_STEERING_NODE,
	XE_STEERING_MEDIA_SLICE,
	XE_STEERING_L3_BANK,
	XE_STEERING_KIND_COUNT
};

/*
 * Where one register setting of an IP's workarounds and tunings goes:
 * written once on the GT at each start (on every engine of its classes
 * when its offset counts from the engine's base); written on every engine
 * of its classes and saved by the GuC across the engine's reset; written
 * on the first render or compute engine only, for a register of the
 * render reset domain, and saved with that engine's reset; or written
 * into the golden context image of its classes, so every context starts
 * with it.
 */
enum xe_setting_place {
	XE_SETTING_GT = 0,
	XE_SETTING_ENGINE,
	XE_SETTING_RESET_DOMAIN,
	XE_SETTING_CONTEXT
};

/*
 * The flags of a register setting: the register is masked (the upper half
 * of a write names the bits it changes, and nothing needs reading), and
 * the offset counts from the base of the engine's registers.
 */
#define XE_SETTING_MASKED		0x1U
#define XE_SETTING_ENGINE_BASE		0x2U

/* Every hardware class, as the class mask of a register setting. */
#define XE_SETTING_ALL_CLASSES		0U

/* One hardware class's bit in a register setting's class mask. */
#define XE_SETTING_CLASS(hw_class)	(1U << (hw_class))

/*
 * One register setting of a workaround or a tuning: the register, the bits
 * it changes and the value it gives them, how the register is written,
 * where the setting goes, and the hardware classes of the engines it
 * applies to (XE_SETTING_ALL_CLASSES for every engine).  Constant, in the
 * IP descriptions.
 */
struct xe_register_setting {
	uint32_t offset;
	uint32_t clear;
	uint32_t set;
	unsigned flags;
	enum xe_setting_place place;
	unsigned classes;
};

/*
 * The settings of one register gathered from an IP's table for one engine
 * (or for the GT): the offset with the engine's base added, the bits the
 * settings change together, their value, and the setting flags.
 */
struct xe_register_value {
	uint32_t offset;
	uint32_t clear;
	uint32_t set;
	unsigned flags;
};

/* The most registers one place of one engine gathers from an IP's settings. */
#define XE_SETTINGS_PER_ENGINE		16U

/*
 * One graphics IP version: what the primary GT of a device with this
 * version has and how the driver treats it.
 *
 * Instances are constant tables that live as long as the kernel.  A
 * version whose driven field is zero is known but not yet driven: the
 * start stops at it with its reason in the log.
 */
struct xe_graphics_ip {
	unsigned version_x100;
	const char *name;
	unsigned driven;
	uint64_t engine_mask;
	unsigned page_table_levels;
	unsigned has_flat_ccs;
	unsigned dss_per_group;
	const struct xe_steering_range *steering[XE_STEERING_KIND_COUNT];

	/*
	 * The page attribute table both GTs are programmed with, the entry
	 * for address translation requests, the indices the kernel's own
	 * objects use (cached and coherent with the CPU, and uncached), and
	 * the indices of the programs' memory the CPU sees cached (the GPU
	 * snoops it) and uncached (the GPU does not).  A GGTT entry can name
	 * only indices 0 to 3.
	 */
	const uint32_t *pat_table;
	unsigned pat_count;
	uint32_t pat_translation;
	unsigned pat_kernel_cached;
	unsigned pat_kernel_uncached;
	unsigned pat_user_cached;
	unsigned pat_user_uncached;

	/*
	 * The global memory object control state table both GTs are
	 * programmed with, and its uncached index (which the GuC is told).
	 */
	const uint32_t *mocs_table;
	unsigned mocs_count;
	unsigned mocs_uncached;

	/* The workarounds the GuC of a GT with this IP is asked to apply. */
	const struct xe_guc_workaround *guc_workarounds;
	unsigned guc_workaround_count;

	/*
	 * How the device's contexts are laid out (of both GTs: the layout
	 * follows the graphics version), NULL for a version not driven.
	 */
	const struct xe_context_layout *contexts;

	/*
	 * Nonzero when the primary GT's engines read memory at the command
	 * streamer's priority, and when the GuC must save and restore each
	 * engine's idle delay across an engine reset.
	 */
	unsigned priority_memory_read;
	unsigned save_idle_delay;

	/* The primary GT's workaround and tuning register settings. */
	const struct xe_register_setting *settings;
	unsigned setting_count;

	/*
	 * The fields below are the differences between Xe2_LPG (graphics
	 * 20.04) and Xe_LPG or Xe_LPG+ (graphics 12.70, 12.71 and 12.74).  A
	 * flag is zero for Xe2_LPG's behaviour, except the three that guard
	 * memory (has_range_tlb_invalidation, has_address_space_id and
	 * ggtt_invalidation_descriptor): those name what the hardware has, so
	 * a description that leaves them zero takes the slower path that is
	 * right on every version, and the Xe2_LPG row sets them to one.
	 */

	/*
	 * Nonzero when the DSS fuses are one register each: the geometry DSS
	 * at 0x913c and the compute DSS at 0x9144.  Zero reads three of each
	 * (0x913c, 0x9150, 0x9154 and 0x9144, 0x9148, 0x914c).
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: 1.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pci.c lines 91 to
	 * 99 (graphics_xelpg: one fuse register of each kind) and lines 113 to
	 * 117 (graphics_xe2: three), drivers/gpu/drm/xe/xe_gt_topology.c lines
	 * 210 to 235 (xe_gt_topology_init()) and
	 * drivers/gpu/drm/xe/regs/xe_gt_regs.h lines 260 and 266
	 * (XELP_GT_GEOMETRY_DSS_ENABLE, XEHP_GT_COMPUTE_DSS_ENABLE).
	 */
	unsigned single_dss_fuse;

	/*
	 * Nonzero when the compute engines are not read from the compute fuse
	 * (0x9114, bits 19:16): every compute engine of engine_mask is kept.
	 * The IPs this applies to have one compute engine, which no fuse
	 * removes.
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: 1.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_hw_engine.c
	 * lines 768 to 791 (read_compute_fuses_from_dss(): nothing to do with
	 * at most one compute engine) and lines 811 to 817
	 * (read_compute_fuses(): the register only from graphics 20 on).
	 */
	unsigned ccs_fixed;

	/*
	 * Nonzero when the page attribute for address translation requests
	 * (0x47fc) is not written: the IP has no such register, and
	 * pat_translation is unused.
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: 1.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pat.c line 23
	 * (_PAT_ATS), lines 328 to 345 (program_pat(): the register only when
	 * the device has an entry for it), line 595 (the entry of graphics 20
	 * and 30) and lines 611 to 618 (Meteor Lake: no entry).
	 */
	unsigned no_pat_translation;

	/*
	 * The L3 cache control table both GTs are programmed with, one 32-bit
	 * register per pair of object control states (the state 2n in bits
	 * 15:0, the state 2n + 1 in bits 31:16), from 0xb020 on; NULL and 0
	 * when the IP has none.  The registers are replicated on the primary
	 * GT, and on the media GT plain or replicated as its description's
	 * mocs_unicast says.
	 * Xe2_LPG: NULL and 0.  Graphics 12.70 to 12.74: 8 registers.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_mocs.c lines 447
	 * to 496 (mtl_mocs_desc[]: the L3 cache control of each state), lines
	 * 625 to 632 (16 states, the unused ones as state 1), lines 683 to 686
	 * (the L3 table only before graphics 20) and lines 742 to 762
	 * (init_l3cc_table()), and drivers/gpu/drm/xe/regs/xe_gt_regs.h line
	 * 407 (XELP_LNCFCMOCS()).
	 */
	const uint32_t *mocs_l3_table;
	unsigned mocs_l3_count;

	/*
	 * The object control states the executor names in its commands, as
	 * indices of mocs_table: for its own state and buffers (cached), for
	 * images another process or the display reads, for memory read
	 * uncached, and for the copy engine's blits.
	 * Xe2_LPG: 1, 1, 0 and 1.  Graphics 12.70 to 12.74: 1, 14, 5 and 9.
	 *
	 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.c lines 113 to 125
	 * (isl_device_setup_mocs(), graphics 20 on: no uncached state is set,
	 * so it stays 0) and lines 127 to 139 (Meteor Lake and Arrow Lake).
	 */
	unsigned mocs_internal;
	unsigned mocs_external;
	unsigned mocs_executor_uncached;
	unsigned mocs_blitter;

	/*
	 * The workaround bits ORed into the GuC's control word of workarounds
	 * (its second word, GuC control 1) for the primary GT, besides the
	 * ones the driver works out from the GT (the dual queue).
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: bit 22, the timestamp counter
	 * check on leaving RC6.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc.c lines 188 to
	 * 227 (guc_ctl_wa_flags(): lines 220 and 221),
	 * drivers/gpu/drm/xe/xe_guc_fwif.h line 61
	 * (GUC_WA_ENABLE_TSC_CHECK_ON_RC6) and
	 * drivers/gpu/drm/xe/xe_wa_oob.rules lines 17 to 19 (14018913170 for
	 * graphics 12.70 to 12.74 and media 13.00).
	 */
	uint32_t guc_control_workarounds;

	/*
	 * Nonzero when the GuC's shim control (0xc064) is written without an
	 * object control state in bits 27:24: the IP's GuC takes none there.
	 * Zero writes mocs_uncached there.
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: 1.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc.c lines 1015
	 * and 1016 (guc_prepare_xfer(): the index only from graphics 20 on) and
	 * drivers/gpu/drm/xe/regs/xe_guc_regs.h lines 52 and 53
	 * (GUC_SHIM_CONTROL, GUC_MOCS_INDEX_MASK).
	 */
	unsigned no_guc_shim_mocs;

	/*
	 * Nonzero when the GuC can drop the translations of a range of an
	 * address space; zero makes every per-process invalidation drop every
	 * translation (drv_xe_platform_tlb_length() reports 0 for it).  The
	 * device's flag: both GTs follow the primary GT's description.
	 * Xe2_LPG: 1.  Graphics 12.70 to 12.74: 1.
	 *
	 * A zero here is never wrong, only slower: the full invalidation
	 * covers any range.  The Xe2_LPG row must set it to 1 to keep its
	 * range invalidations.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pci.c lines 57 and
	 * 58 (XE_HP_FEATURES: range invalidation), lines 91 to 99
	 * (graphics_xelpg takes XE_HP_FEATURES), line 105 (XE2_GFX_FEATURES)
	 * and line 980, and drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines 175 to
	 * 190 (send_tlb_inval_ppgtt(): the full invalidation without the flag
	 * or past the longest range).
	 */
	unsigned has_range_tlb_invalidation;

	/*
	 * Nonzero when the hardware tags translations with an address space
	 * ID, so a range invalidation names the address space it drops.  Zero
	 * sends address space 0 in a range invalidation, since no context
	 * carries an ID (drv_xe_platform_tlb_address_space()).  The device's
	 * flag: both GTs follow the primary GT's description.
	 * Xe2_LPG: 1.  Graphics 12.70 to 12.74: 0.
	 *
	 * A zero here makes a range invalidation drop the range in every
	 * address space, which is never wrong.  The Xe2_LPG row must set it
	 * to 1.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pci.c line 103
	 * (XE2_GFX_FEATURES: has_asid; graphics_xelpg at lines 91 to 99 has
	 * none) and line 975, drivers/gpu/drm/xe/xe_vm.c line 1789 (an address
	 * space ID only with has_asid, otherwise 0) and
	 * drivers/gpu/drm/xe/xe_lrc.c lines 1589 and 1590 (the context's ID
	 * only with has_asid).
	 */
	unsigned has_address_space_id;

	/*
	 * Nonzero when a GT drops its GGTT translations through the
	 * registers (before the GuC schedules work) with the two descriptor
	 * registers: 0x40 to 0xcf80, then 1 to 0xcf7c.  Zero writes 1 to
	 * 0xcee8 instead.  The device's flag: both GTs follow the primary
	 * GT's description.
	 * Xe2_LPG: 1.  Graphics 12.70 to 12.74: 0.
	 *
	 * Graphics 12.70 to 12.74 have no descriptor registers, so a wrong 1
	 * would leave stale GGTT translations; the zero is what every version
	 * before 20 takes.  The Xe2_LPG row must set it to 1.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
	 * lines 87 to 95 (send_tlb_inval_ggtt(): the descriptors from graphics
	 * 20 on, 0xcee8 before) and drivers/gpu/drm/xe/regs/xe_guc_regs.h
	 * lines 128 to 133 (GUC_TLB_INV_CR, GUC_TLB_INV_CR_INVALIDATE,
	 * PVC_GUC_TLB_INV_DESC0, PVC_GUC_TLB_INV_DESC0_VALID,
	 * PVC_GUC_TLB_INV_DESC1, PVC_GUC_TLB_INV_DESC1_INVALIDATE).
	 */
	unsigned ggtt_invalidation_descriptor;

	/*
	 * Nonzero when a render or compute job's closing flush is preceded by
	 * a pipe control that flushes only the depth cache (writing the
	 * status page's scratch word), as xe_ring_job's depth_flush_first.
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74: 1.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_ring_ops.c
	 * lines 218 to 220 (emit_render_cache_flush()) and
	 * drivers/gpu/drm/xe/xe_wa_oob.rules lines 40 and 41 (14016712196 for
	 * graphics 12.55 and 12.70 to 12.74).
	 */
	unsigned render_flush_depth_first;

	/*
	 * Nonzero when a render or compute job's closing flush does not name
	 * the untyped data port cache (xe_ring_job's untyped_flush stays 0).
	 * Xe2_LPG: 0 (the flush names it).  Graphics 12.70 to 12.74: 1.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_ring_ops.c
	 * lines 211 to 243 (emit_render_cache_flush(): the flush of graphics
	 * 12.70 to 12.74 names the pipeline's data cache and no untyped cache).
	 */
	unsigned no_untyped_flush;

	/*
	 * Nonzero when the default object control of commands that name none
	 * (the engine's command cache control, 0xc4 from its base) is written
	 * on every engine of both GTs; zero writes it on the primary GT's
	 * engines only.  The engines take mocs_uncached for both reads and
	 * writes.
	 * Xe2_LPG: 0.  Graphics 12.70 to 12.74 (with media 13.00): 1.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_hw_engine.c
	 * lines 388 to 416 (hw_engine_setup_default_state(): every engine) and
	 * drivers/gpu/drm/xe/regs/xe_engine_regs.h lines 98, 112 and 113
	 * (RING_CMD_CCTL(), CMD_CCTL_WRITE_OVERRIDE_MASK,
	 * CMD_CCTL_READ_OVERRIDE_MASK).
	 */
	unsigned cmd_cctl_all_engines;
};

/*
 * One media IP version: what the media GT of a device with this version
 * has.  Constant, like the graphics descriptions.
 */
struct xe_media_ip {
	unsigned version_x100;
	const char *name;
	unsigned driven;
	uint64_t engine_mask;
	const struct xe_steering_range *steering[XE_STEERING_KIND_COUNT];

	/*
	 * Nonzero when the media GT must see a register write after every
	 * this many GGTT entry writes, so the GGTT writes before it complete
	 * first.
	 */
	unsigned ggtt_write_flush;

	/*
	 * Nonzero when the firmware may give the security controller a part
	 * of the stolen memory just below the microcontrollers' part, which
	 * the driver must then leave alone.
	 */
	unsigned security_memory_in_stolen;

	/* The workarounds the GuC of a GT with this IP is asked to apply. */
	const struct xe_guc_workaround *guc_workarounds;
	unsigned guc_workaround_count;

	/* Nonzero when the GuC must save and restore each engine's idle delay across an engine reset. */
	unsigned save_idle_delay;

	/* The media GT's workaround and tuning register settings. */
	const struct xe_register_setting *settings;
	unsigned setting_count;

	/*
	 * The fields below are the differences between Xe2_LPM (media 20.00)
	 * and Xe_LPM+ (media 13.00); zero is Xe2_LPM's behaviour.
	 */

	/*
	 * Nonzero when the media GT's object control states (from 0x4000) and
	 * L3 cache control table (from 0xb020, the graphics description's
	 * mocs_l3_table) are plain registers, written once each; zero writes
	 * them as replicated registers.  The page attribute table is written
	 * plainly on the media GT either way.
	 * Xe2_LPM: 0.  Media 13.00: 1.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_mocs.c lines
	 * 258 to 266 (regs_are_mcr(): the media GT's registers are replicated
	 * only from media 20 on), lines 703 to 722 (__init_mocs_table()) and
	 * lines 742 to 762 (init_l3cc_table()).
	 */
	unsigned mocs_unicast;

	/*
	 * The workaround bits ORed into the media GT's GuC control word of
	 * workarounds, as the graphics description's guc_control_workarounds.
	 * Xe2_LPM: 0.  Media 13.00: bit 22, the timestamp counter check on
	 * leaving RC6.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc.c lines 220
	 * and 221 (guc_ctl_wa_flags()), drivers/gpu/drm/xe/xe_guc_fwif.h line
	 * 61 (GUC_WA_ENABLE_TSC_CHECK_ON_RC6) and
	 * drivers/gpu/drm/xe/xe_wa_oob.rules lines 17 and 18 (14018913170 for
	 * media 13.00).
	 */
	uint32_t guc_control_workarounds;
};

/*
 * One display IP version the driver knows.  Constant, like the graphics
 * descriptions: the version, the pipes whose planes the firmware may have
 * lit, and, for a version whose display engine the driver drives itself,
 * what that takes.
 */
struct xe_display_ip {
	unsigned version_x100;
	const char *name;

	/* How many pipes the display has; the firmware lit at most these. */
	unsigned pipe_count;

	/* Nonzero when the driver takes the firmware's display over and flips its plane (display/native.c); zero keeps the copies to the firmware's framebuffer. */
	unsigned native;

	/* The largest DMC program the version takes, in bytes. */
	uint32_t dmc_max_bytes;

	/* The DC states enabled once the DMC is loaded and nothing holds them off (display/de-regs.h). */
	uint32_t dc_allowed;

	/* Nonzero when the DMC runs in wake lock mode while DC states are enabled. */
	unsigned wake_lock;

	/* What the version does differently from display 20 (XE_DISPLAY_* bits); zero for display 20. */
	uint32_t traits;
};

/*
 * The firmware files and memory sizes of one family.  The files are read
 * from the root file system (/lib/firmware/<name>); the minimum versions
 * are those of the GuC's release.
 */
struct xe_family_info {
	enum xe_family family;
	const char *name;
	const char *guc_file;
	unsigned guc_min_major;
	unsigned guc_min_minor;
	unsigned guc_min_patch;
	const char *huc_file;
	const char *gsc_file;
	const char *dmc_file;
	uint32_t wopcm_bytes;
};

/* An IP version read from a device: its version times 100 and its revision. */
struct xe_ip_version {
	unsigned version_x100;
	unsigned revision;
	unsigned present;
};

/*
 * Reports the family of an Intel PCI product, or XE_FAMILY_NONE when the
 * driver does not attach it.
 */
enum xe_family
drv_xe_platform_family(
	uint16_t product);

/*
 * The traits of a PCI product that its IP versions do not tell, one bit
 * each, as drv_xe_platform_product_traits() reports them.
 *
 * XE_PRODUCT_U_SERIES marks the low power (U) parts of Meteor Lake and
 * Arrow Lake, 0x7d40, 0x7d45 and 0x7d41: their display's C20 PHY drives
 * an HDMI link with the transmitter's miscellaneous control 3 where the
 * other display 14 parts take 7.  The Arrow Lake S parts the hardware
 * would also give 3 are not told apart by their PCI product, and Linux
 * 7.2's test of the host bridge for them never matches, so they take 7
 * here as there.
 *
 * Values referenced: Linux 7.2 include/drm/intel/pciids.h lines 805 to 806
 * and 818 to 820 (INTEL_ARL_U_IDS, INTEL_MTL_U_IDS),
 * drivers/gpu/drm/i915/display/intel_display_device.c lines 1376 to 1380
 * (mtl_u_ids[]) and drivers/gpu/drm/i915/display/intel_cx0_phy.c lines
 * 2341 to 2370 (is_arrowlake_s_by_host_bridge(),
 * intel_c20_hdmi_tmds_tx_cgf_1()), the display code the xe driver builds.
 */
#define XE_PRODUCT_U_SERIES		0x1U

/*
 * Reports the traits of an Intel PCI product (XE_PRODUCT_* bits): 0 for a
 * product with none, and 0 for a product the driver does not attach.
 * Touches no hardware.
 */
unsigned
drv_xe_platform_product_traits(
	uint16_t product);

/*
 * What a display version does differently from display 20 (Xe2_LPD): one
 * bit for each difference, so that a display without a bit does what
 * display 20 does.  struct xe_display_ip's traits holds a version's bits,
 * drv_xe_platform_display_traits() adds those that depend on the product,
 * and every view of the display engine carries the result
 * (display/power-well.h, drv_xe_de_traits()).  The code that drives the
 * display reads the bits, never the version number.
 *
 * - XE_DISPLAY_LEGACY_AB: ports A and B have their PHY registers (at
 *   0x64000 and 0x64100, laid out apart from the Type-C ports' blocks)
 *   and their AUX channels (0x64010 and 0x64110) outside the PICA.
 * - XE_DISPLAY_D2D_PORT: a port's die-to-die link is enabled in its PHY's
 *   first buffer control, not in its DDI buffer control.
 * - XE_DISPLAY_NO_PICA: the PICA has no power well of its own.
 * - XE_DISPLAY_TC_FIA_PIN: a Type-C port's pin assignment is read from
 *   its FIA, not from the TCSS status.
 * - XE_DISPLAY_HPD_FILTER: the south display's hotplug takes the 250 us
 *   filter and the inverted sense of every port.
 * - XE_DISPLAY_HOLD_PHY: the PHYs are latched while power well 1 is off
 *   (two bits of the DC state enable word).
 * - XE_DISPLAY_DMC_PIPE_D: pipe D has a DMC program and event handlers.
 * - XE_DISPLAY_PIPEDMC_GATE: the pipe DMCs of pipes A and B keep their
 *   clock gating off from their first load.
 * - XE_DISPLAY_NO_FLIPQ: the DMCs have no flip queue: no W2 select, no
 *   pipe DMC flip queue control or interrupt.
 * - XE_DISPLAY_NO_GMBUS_GATE: the GMBUS clock gate is not toggled when
 *   the core comes up.
 * - XE_DISPLAY_CDCLK_MTL: the CD clock takes the Meteor Lake table, its
 *   control word carries the decimal clock, and the memory bus clock is
 *   the CD2X clock (a fixed ratio of 2).
 * - XE_DISPLAY_DBOX_BW: a pipe's memory bus box control carries the
 *   bandwidth credits of its display buffer bank.
 * - XE_DISPLAY_FEC_JITTER: a transcoder's chicken register takes the FEC
 *   jitter workaround when the transcoder is enabled.
 * - XE_DISPLAY_DPLS_GATE: the DPLS unit's clock gating is held off while
 *   a panel powers on.
 * - XE_DISPLAY_DPT_CHICKEN: each plane's chicken register keeps the DPT
 *   enabled.
 * - XE_DISPLAY_NO_ALPM: a transcoder's ALPM control is not restored.
 * - XE_DISPLAY_NO_EMP_SDP: the transcoder has no EMP-as-SDP line.
 * - XE_DISPLAY_C20_HDMI_TERM2: a C20 PHY driving HDMI takes the
 *   termination 2 and the transmitter's miscellaneous control 7.
 * - XE_DISPLAY_C20_HDMI_MISC3: with XE_DISPLAY_C20_HDMI_TERM2, the
 *   miscellaneous control is 3 instead (the U-series parts).
 *
 * XE_DISPLAY_TRAITS_XE_LPDP is display 14's (Xe_LPD+) word in the table;
 * XE_DISPLAY_C20_HDMI_MISC3 is not in it, as the product decides it.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_cx0_phy_regs.h lines 28 to 190 (__xe2lpd_port_idx and the PHY
 * registers of ports A and B), intel_dp_aux_regs.h lines 21 to 45
 * (__xe2lpd_aux_ch_idx, _DPA_AUX_CH_CTL), intel_ddi.c lines 2558 to 2585
 * (mtl_ddi_enable_d2d()), intel_display_power_map.c lines 1467 to 1582
 * and 1871 to 1875 (xelpdp_power_wells, xe2lpd_power_wells), intel_tc.c
 * lines 296 to 316, intel_hotplug_irq.c lines 1034 to 1073
 * (mtp_hpd_invert(), mtp_hpd_irq_setup()), intel_display_power.c lines
 * 1654 to 1760 (icl_display_core_init(), icl_display_core_uninit()),
 * intel_dmc.c lines 200 to 208, 486 to 503 and 916 to 944,
 * intel_cdclk.c lines 1473 to 1481, 2059 to 2080 and 2185 to 2209,
 * skl_watermark.c lines 3375 to 3437, intel_display.c lines 459 to 467,
 * intel_pps.c lines 988 to 1007, intel_dpt.c lines 12 to 27,
 * intel_vrr.c line 671 and intel_cx0_phy.c lines 2352 to 2373.
 */
#define XE_DISPLAY_LEGACY_AB		0x00000001U
#define XE_DISPLAY_D2D_PORT		0x00000002U
#define XE_DISPLAY_NO_PICA		0x00000004U
#define XE_DISPLAY_TC_FIA_PIN		0x00000008U
#define XE_DISPLAY_HPD_FILTER		0x00000010U
#define XE_DISPLAY_HOLD_PHY		0x00000020U
#define XE_DISPLAY_DMC_PIPE_D		0x00000040U
#define XE_DISPLAY_PIPEDMC_GATE		0x00000080U
#define XE_DISPLAY_NO_FLIPQ		0x00000100U
#define XE_DISPLAY_NO_GMBUS_GATE	0x00000200U
#define XE_DISPLAY_CDCLK_MTL		0x00000400U
#define XE_DISPLAY_DBOX_BW		0x00000800U
#define XE_DISPLAY_FEC_JITTER		0x00001000U
#define XE_DISPLAY_DPLS_GATE		0x00002000U
#define XE_DISPLAY_DPT_CHICKEN		0x00004000U
#define XE_DISPLAY_NO_ALPM		0x00008000U
#define XE_DISPLAY_NO_EMP_SDP		0x00010000U
#define XE_DISPLAY_C20_HDMI_TERM2	0x00020000U
#define XE_DISPLAY_C20_HDMI_MISC3	0x00040000U
#define XE_DISPLAY_TRAITS_XE_LPDP	0x0003ffffU

/*
 * Reports the display's traits on a product (XE_DISPLAY_* bits): the
 * version's, with XE_DISPLAY_C20_HDMI_MISC3 added on a U-series product
 * when the version has XE_DISPLAY_C20_HDMI_TERM2.  0 for a NULL display.
 * Touches no hardware.
 */
uint32_t
drv_xe_platform_display_traits(
	const struct xe_display_ip *display,
	uint16_t product);

/*
 * Reports the description of a family, or NULL for XE_FAMILY_NONE.
 */
const struct xe_family_info *
drv_xe_platform_family_info(
	enum xe_family family);

/*
 * Fills in the PCI products the driver attaches, at most capacity of them,
 * and reports how many there are.
 */
size_t
drv_xe_platform_products(
	uint16_t *products,
	size_t capacity);

/*
 * Decodes the value of an IP version register.
 */
void
drv_xe_platform_decode_version(
	uint32_t value,
	struct xe_ip_version *version);

/*
 * Reports the description of a graphics IP version, or NULL when unknown.
 */
const struct xe_graphics_ip *
drv_xe_platform_graphics_ip(
	unsigned version_x100);

/*
 * Reports the description of a media IP version, or NULL when unknown.
 */
const struct xe_media_ip *
drv_xe_platform_media_ip(
	unsigned version_x100);

/*
 * Reports the description of a display IP version, or NULL when unknown.
 */
const struct xe_display_ip *
drv_xe_platform_display_ip(
	unsigned version_x100);

/*
 * Reports what the hardware calls an engine of platform.h's numbering, or
 * NULL for a number past the last engine.
 */
const struct xe_engine_info *
drv_xe_platform_engine(
	unsigned engine);

/*
 * Reports which steering kind a register needs on a GT, by its adjusted
 * offset, or XE_STEERING_KIND_COUNT when it is not replicated.
 */
enum xe_steering_kind
drv_xe_platform_steering_kind(
	const struct xe_steering_range *const *tables,
	uint32_t offset);

/*
 * Works out the steering target of XE_STEERING_L3_BANK from two fuse
 * values: the group is the lowest memory slice bit 3:0 of memory_fuse
 * shows (0 when none does), and the instance is bank 0 when bit 0 of the
 * L3 bank mask, bits 6:4 of compute_fuse, is set, and bank 2 otherwise
 * (bank 0 is present on every part but those whose mask reads 010b).
 *
 * Input: memory_fuse is the value read at 0x9118 and compute_fuse the one
 * read at 0x9114, any values.  group and instance must not be NULL.
 * Output: group (0 to 3) and instance (0 or 2) are written.
 * Errors: none.  Touches no hardware.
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
	unsigned *instance);

/*
 * Reports the frequency of a GT's crystal clock code (bits 5:3 of its
 * clock configuration) and the base of the GT's tick-counted delays in
 * picoseconds: 0, or -1 for a code the driver does not know.
 */
int
drv_xe_platform_crystal(
	uint32_t code,
	uint32_t *hz,
	uint32_t *base_ps);

/*
 * Gathers the register settings of one place from an IP's table, for one
 * engine or, with engine NULL, for the GT's own registers: each register
 * once, with the bits and values of all its settings together, in the
 * table's order.  reset_domain is nonzero for the GT's first render or
 * compute engine.  Fills in at most capacity values and reports how many
 * registers the settings name (more than capacity when they do not fit).
 */
unsigned
drv_xe_platform_gather_settings(
	const struct xe_register_setting *table,
	unsigned count,
	enum xe_setting_place place,
	const struct xe_engine_info *engine,
	unsigned reset_domain,
	struct xe_register_value *values,
	unsigned capacity);

/*
 * The longest range, in bytes, one range invalidation may name: 2^63.  A
 * longer one drops every translation instead, so rounding the range up to
 * a power of two cannot overflow 64 bits.
 *
 * Value referenced: Linux 7.2 drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines
 * 150 to 155 (MAX_RANGE_TLB_INVALIDATION_LENGTH: the largest power of two
 * an unsigned long holds, on a 64-bit kernel).
 */
#define XE_TLB_RANGE_BYTES_MAX		(((uint64_t)1) << 63)

/*
 * Reports the length a per-process TLB invalidation of length bytes from
 * start asks the GuC for, on a device with graphics IP ip: length itself
 * when the IP has range invalidations, length is at most
 * XE_TLB_RANGE_BYTES_MAX and the range ends at or below
 * XE_TLB_RANGE_BYTES_MAX, and 0 otherwise, which the invalidation message
 * takes as every translation of every address space.  The end bound keeps
 * the range's power-of-two span, aligned to itself, within 2^63, so
 * widening it always stops.
 *
 * Input: ip is the primary GT's description (both GTs follow it); NULL is
 * allowed and reports 0.  start is the range's first byte, any value.
 * length is any value; 0 reports 0.
 * Output: the length to send, 0 or length; nothing is written.
 * Errors: none.  Touches no hardware, so the host tests call it as it is.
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
	uint64_t length);

/*
 * Reports the address space a range invalidation names, on a device with
 * graphics IP ip: address_space when the IP tags translations with an
 * address space ID, and 0 when it does not (no context carries an ID
 * then, and the range is dropped in every address space).
 *
 * Input: ip is the primary GT's description; NULL is allowed and reports
 * 0.  address_space is the session's address space ID, any value.
 * Output: the address space to send; nothing is written.
 * Errors: none.  Touches no hardware.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_vm.c line 1789 (an
 * address space ID only with has_asid; otherwise it stays 0) and
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c lines 185 and 186 (the ID word of
 * a range invalidation).
 */
uint32_t
drv_xe_platform_tlb_address_space(
	const struct xe_graphics_ip *ip,
	uint32_t address_space);

#endif
