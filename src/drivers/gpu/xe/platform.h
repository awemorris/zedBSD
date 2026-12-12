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
 */
enum xe_steering_kind {
	XE_STEERING_INSTANCE0 = 0,
	XE_STEERING_DSS,
	XE_STEERING_NODE,
	XE_STEERING_MEDIA_SLICE,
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

#endif
