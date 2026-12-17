/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One GT of an xe device: its view of the registers, its power wake
 * domains, its fuses and its register steering.
 *
 * A wake domain is woken by a request bit and is awake once the
 * acknowledgment shows it.  The driver takes the domain an operation needs
 * around that operation; the bring-up keeps the GT domain awake while it
 * reads the fuses.  A replicated register is read through the steering
 * selector, which the GuC firmware uses as well: the driver takes the
 * hardware semaphore first and gives it back when the read is done.
 */

#include "xe.h"
#include "regs.h"
#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/* The value the steering semaphore reads when it has been taken, and the write that gives it back. */
#define XE_STEERING_SEMAPHORE_TAKEN	0x1U

/* A register that reads all ones belongs to a device that no longer answers. */
#define XE_REGISTER_DEAD		0xffffffffU

static int xe_gt_wake_registers(const struct xe_gt *gt, enum xe_wake_domain domain, uint32_t *request, uint32_t *acknowledge);
static unsigned xe_gt_lowest_bit(uint32_t value);
static void xe_gt_steering_init(struct xe_gt *gt);
static int xe_gt_first_dss(const struct xe_gt *gt, unsigned *dss);

/*
 * Prepares a GT's software state: its view of the registers and its locks.
 */
void
drv_xe_gt_init(
	struct xe_gt *gt,
	struct xe_device *device,
	unsigned index)
{
	uint32_t window_base;
	uint32_t window_length;

	/* Starts from an empty record that belongs to the device. */
	kern_memset(gt, 0, sizeof(*gt));
	gt->device = device;
	gt->index = index;

	/* The media GT's relative registers sit in its window; the primary GT has none. */
	window_base = 0U;
	window_length = 0U;
	gt->name = "primary";
	if (index == XE_GT_MEDIA) {
		window_base = XE_MEDIA_WINDOW_BASE;
		window_length = XE_MEDIA_WINDOW_LENGTH;
		gt->name = "media";
	}

	/* Borrows the device's register block through the GT's window. */
	drv_xe_mmio_init(&gt->mmio,
			 device->registers.address,
			 device->registers.size,
			 window_base,
			 window_length);

	/* The locks of the wake domains and of the steering selector. */
	(void)mutex_init(&gt->wake_lock, LOCK_RANK_DEVICE, "xe gt wake");
	(void)mutex_init(&gt->steering_lock, LOCK_RANK_DEVICE, "xe gt steering");
}

/*
 * Wakes a domain of a GT, or counts one more holder of an awake domain.
 */
int
drv_xe_gt_wake(
	struct xe_gt *gt,
	enum xe_wake_domain domain)
{
	uint32_t request;
	uint32_t acknowledge;
	uint32_t last;
	int error;

	/* A domain the GT does not have cannot be woken. */
	error = xe_gt_wake_registers(gt, domain, &request, &acknowledge);
	if (error != 0)
		return error;

	/* Counts the holder, and wakes the domain when it is the first. */
	mutex_lock(&gt->wake_lock);

	/* Only the first holder's wake reaches the hardware. */
	if (gt->wake_count[domain] == 0U) {
		/* Sets the kernel's request bit, through its mask bit, and waits for the hardware to agree. */
		drv_xe_mmio_write32(&gt->mmio, request, XE_WAKE_KERNEL_MASK_BIT | XE_WAKE_KERNEL_BIT);
		error = drv_xe_mmio_wait32(&gt->mmio,
					   acknowledge,
					   XE_WAKE_KERNEL_BIT,
					   XE_WAKE_KERNEL_BIT,
					   XE_WAKE_ACK_TIMEOUT_US,
					   1,
					   &last);

		/* A register that reads all ones says the device is gone, not slow. */
		if (error == 0 && last == XE_REGISTER_DEAD)
			error = EIO;

		/* A refused wake takes its request back and counts no holder. */
		if (error != 0) {
			drv_xe_mmio_write32(&gt->mmio, request, XE_WAKE_KERNEL_MASK_BIT);
			mutex_unlock(&gt->wake_lock);

			kern_logf("xe: %s GT: wake domain %u not acknowledged (0x%05x reads 0x%08x): %d\n",
			    gt->name,
			    (unsigned)domain,
			    (unsigned)acknowledge,
			    (unsigned)last,
			    error);
			return error;
		}
	}

	gt->wake_count[domain]++;

	mutex_unlock(&gt->wake_lock);

	/* Succeeded: the domain is awake for this holder. */
	return 0;
}

/*
 * Lets a domain of a GT sleep once its last holder is gone.
 */
void
drv_xe_gt_sleep(
	struct xe_gt *gt,
	enum xe_wake_domain domain)
{
	uint32_t request;
	uint32_t acknowledge;
	uint32_t last;
	int error;

	/* A domain the GT does not have was never woken. */
	error = xe_gt_wake_registers(gt, domain, &request, &acknowledge);
	if (error != 0)
		return;

	/* Drops the holder, and lets the domain sleep when it was the last. */
	mutex_lock(&gt->wake_lock);

	/* A domain without holders has nothing to drop. */
	if (gt->wake_count[domain] != 0U) {
		gt->wake_count[domain]--;

		/* The last holder's release lets the domain sleep. */
		if (gt->wake_count[domain] == 0U) {
			/* Clears the kernel's request bit and waits for the hardware to let go. */
			drv_xe_mmio_write32(&gt->mmio, request, XE_WAKE_KERNEL_MASK_BIT);
			error = drv_xe_mmio_wait32(&gt->mmio,
						   acknowledge,
						   XE_WAKE_KERNEL_BIT,
						   0U,
						   XE_WAKE_ACK_TIMEOUT_US,
						   1,
						   &last);
			if (error != 0) {
				kern_logf("xe: %s GT: wake domain %u still acknowledged after its release (0x%08x)\n",
				    gt->name,
				    (unsigned)domain,
				    (unsigned)last);
			}
		}
	}

	mutex_unlock(&gt->wake_lock);
}

/*
 * Reads a GT's engine and DSS fuses and works out its engines and steering
 * targets.
 */
int
drv_xe_gt_read_fuses(
	struct xe_gt *gt)
{
	uint32_t fuse;
	uint32_t present;
	unsigned index;

	/* Starts from every engine the IP may have. */
	if (gt->graphics != NULL) {
		gt->engine_mask = gt->graphics->engine_mask;
	} else {
		gt->engine_mask = gt->media->engine_mask;
	}

	/* A register block that reads all ones has no fuses to read. */
	fuse = drv_xe_mmio_read32(&gt->mmio, XE_REG_IP_VERSION);
	if (fuse == XE_REGISTER_DEAD)
		return EIO;

	/*
	 * Primary GT: the compute engines whose bit the compute fuse shows are
	 * present unless the IP has a fixed set of them (the copy engines are
	 * not fused on these IPs), and the DSS the geometry and compute fuses
	 * show; an IP with one fuse register of each kind has only the first.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_hw_engine.c lines
	 * 768 to 817 (read_compute_fuses_from_dss(), read_compute_fuses_from_reg(),
	 * read_compute_fuses()) and drivers/gpu/drm/xe/xe_gt_topology.c lines 209
	 * to 235 (xe_gt_topology_init()).
	 */
	if (gt->graphics != NULL) {
		/* An IP with a fixed set of compute engines is not told by the fuse. */
		if (gt->graphics->ccs_fixed == 0U) {
			fuse = drv_xe_mmio_read32(&gt->mmio, XE_REG_FUSE_COMPUTE);
			present = (fuse >> XE_FUSE_COMPUTE_ENGINES_SHIFT) & XE_FUSE_COMPUTE_ENGINES_MASK;

			/* Removes each compute engine the fuse does not show. */
			for (index = 0U; index < XE_ENGINE_COMPUTE_COUNT; index++) {
				if ((present & (1U << index)) == 0U)
					gt->engine_mask &= ~XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + index);
			}
		}

		/* Records the DSS that render geometry and those that run compute. */
		gt->geometry_dss[0] = drv_xe_mmio_read32(&gt->mmio, XE_REG_GEOMETRY_DSS_0);
		if (gt->graphics->single_dss_fuse == 0U) {
			gt->geometry_dss[1] = drv_xe_mmio_read32(&gt->mmio, XE_REG_GEOMETRY_DSS_1);
			gt->geometry_dss[2] = drv_xe_mmio_read32(&gt->mmio, XE_REG_GEOMETRY_DSS_2);
		} else {
			gt->geometry_dss[1] = 0U;
			gt->geometry_dss[2] = 0U;
		}

		gt->compute_dss[0] = drv_xe_mmio_read32(&gt->mmio, XE_REG_COMPUTE_DSS_0);
		if (gt->graphics->single_dss_fuse == 0U) {
			gt->compute_dss[1] = drv_xe_mmio_read32(&gt->mmio, XE_REG_COMPUTE_DSS_1);
			gt->compute_dss[2] = drv_xe_mmio_read32(&gt->mmio, XE_REG_COMPUTE_DSS_2);
		} else {
			gt->compute_dss[1] = 0U;
			gt->compute_dss[2] = 0U;
		}
	}

	/*
	 * Media GT: the video and enhancement engines whose bit the media fuse
	 * shows are present.  The security engine only talks to the security
	 * controller's firmware, which the driver does not load, so it is left
	 * out.
	 *
	 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
	 * (read_media_fuses(), check_gsc_availability()).
	 */
	if (gt->media != NULL) {
		fuse = drv_xe_mmio_read32(&gt->mmio, XE_REG_FUSE_MEDIA);
		present = fuse & XE_FUSE_MEDIA_VIDEO_MASK;

		/* Removes each video engine the fuse does not show. */
		for (index = 0U; index < XE_ENGINE_VIDEO_COUNT; index++) {
			if ((present & (1U << index)) == 0U)
				gt->engine_mask &= ~XE_ENGINE_BIT(XE_ENGINE_VIDEO0 + index);
		}

		/* Removes each enhancement engine the fuse does not show. */
		present = (fuse >> XE_FUSE_MEDIA_ENHANCE_SHIFT) & XE_FUSE_MEDIA_ENHANCE_MASK;
		for (index = 0U; index < XE_ENGINE_ENHANCE_COUNT; index++) {
			if ((present & (1U << index)) == 0U)
				gt->engine_mask &= ~XE_ENGINE_BIT(XE_ENGINE_ENHANCE0 + index);
		}

		gt->engine_mask &= ~XE_ENGINE_BIT(XE_ENGINE_SECURITY0);
	}

	/* Works out where each kind of replicated register is read from. */
	xe_gt_steering_init(gt);

	/* Succeeded: the engines and the steering targets are known. */
	return 0;
}

/*
 * Reads a replicated register of a GT from the instance its steering
 * target names.
 */
int
drv_xe_gt_steered_read32(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t *value)
{
	const struct xe_steering_range *const *tables;
	enum xe_steering_kind kind;
	uint32_t select;
	uint32_t last;
	int error;

	/* Finds the IP's ranges of replicated registers. */
	if (gt->graphics != NULL) {
		tables = gt->graphics->steering;
	} else {
		tables = gt->media->steering;
	}

	/* A register that is not replicated reads directly. */
	kind = drv_xe_platform_steering_kind(tables, drv_xe_mmio_offset(&gt->mmio, offset));
	if (kind == XE_STEERING_KIND_COUNT) {
		*value = drv_xe_mmio_read32(&gt->mmio, offset);
		return 0;
	}

	/* A steering target is known only once the fuses are read. */
	if (gt->steering_ready == 0U)
		return EAGAIN;

	/* Builds the selector of the target: multicast stays on for a read. */
	select = XE_STEERING_MULTICAST;
	select |= (gt->steering[kind].group & XE_STEERING_GROUP_MASK) << XE_STEERING_GROUP_SHIFT;
	select |= gt->steering[kind].instance & XE_STEERING_INSTANCE_MASK;

	/* Steers and reads while holding the selector against the driver and the firmware. */
	mutex_lock(&gt->steering_lock);

	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_STEERING_SEMAPHORE,
				   XE_STEERING_SEMAPHORE_TAKEN,
				   XE_STEERING_SEMAPHORE_TAKEN,
				   XE_STEERING_SEMAPHORE_TIMEOUT_US,
				   0,
				   &last);
	if (error != 0) {
		mutex_unlock(&gt->steering_lock);

		kern_logf("xe: %s GT: the steering semaphore was not given (0x%08x)\n", gt->name, (unsigned)last);
		return error;
	}

	drv_xe_mmio_write32(&gt->mmio, XE_REG_STEERING_SELECT, select);
	*value = drv_xe_mmio_read32(&gt->mmio, offset);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_STEERING_SEMAPHORE, XE_STEERING_SEMAPHORE_TAKEN);

	mutex_unlock(&gt->steering_lock);

	/* Succeeded: the value of the steered instance. */
	return 0;
}

/*
 * Writes every instance of a replicated register of a GT at once.
 *
 * The selector keeps its multicast bit between the driver's uses, so the
 * write reaches every instance; the semaphore only keeps the firmware from
 * steering the selector to one instance meanwhile.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_mcr.c
 * (xe_gt_mcr_multicast_write(), mcr_lock(), mcr_unlock()).
 */
int
drv_xe_gt_multicast_write32(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t value)
{
	uint32_t last;
	int error;

	/* Writes while holding the selector against the driver and the firmware. */
	mutex_lock(&gt->steering_lock);

	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_STEERING_SEMAPHORE,
				   XE_STEERING_SEMAPHORE_TAKEN,
				   XE_STEERING_SEMAPHORE_TAKEN,
				   XE_STEERING_SEMAPHORE_TIMEOUT_US,
				   0,
				   &last);
	if (error != 0) {
		mutex_unlock(&gt->steering_lock);

		kern_logf("xe: %s GT: the steering semaphore was not given (0x%08x)\n", gt->name, (unsigned)last);
		return error;
	}

	drv_xe_mmio_write32(&gt->mmio, offset, value);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_STEERING_SEMAPHORE, XE_STEERING_SEMAPHORE_TAKEN);

	mutex_unlock(&gt->steering_lock);

	/* Succeeded: every instance holds the value. */
	return 0;
}

/*
 * Reports the steering target of a replicated register of a GT: nonzero
 * with the group and instance filled in when the register is replicated
 * and the target is known, zero otherwise.
 */
unsigned
drv_xe_gt_steering_target(
	const struct xe_gt *gt,
	uint32_t offset,
	unsigned *group,
	unsigned *instance)
{
	const struct xe_steering_range *const *tables;
	enum xe_steering_kind kind;

	/* Finds the IP's ranges of replicated registers. */
	if (gt->graphics != NULL) {
		tables = gt->graphics->steering;
	} else {
		tables = gt->media->steering;
	}

	/* A register that is not replicated, or a GT whose fuses are not read yet, has no target. */
	kind = drv_xe_platform_steering_kind(tables, drv_xe_mmio_offset(&gt->mmio, offset));
	if (kind == XE_STEERING_KIND_COUNT || gt->steering_ready == 0U)
		return 0U;

	*group = gt->steering[kind].group;
	*instance = gt->steering[kind].instance;

	/* The register is read through this target. */
	return 1U;
}

/*
 * Writes one gathered register setting of a GT: a masked register takes
 * the changed bits in its upper half, a register whose every bit the
 * setting gives takes the value as it is, and any other register is read,
 * changed and written back (through its steering target and to every
 * instance when it is replicated).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_reg_sr.c
 * (apply_one_mmio()).
 */
int
drv_xe_gt_write_setting(
	struct xe_gt *gt,
	const struct xe_register_value *setting)
{
	uint32_t value;
	unsigned group;
	unsigned instance;
	unsigned replicated;
	int error;

	/* A masked register needs no read: the upper half names the bits that change. */
	if ((setting->flags & XE_SETTING_MASKED) != 0U) {
		value = (setting->clear << XE_MASKED_SHIFT) | setting->set;
		drv_xe_mmio_write32(&gt->mmio, setting->offset, value);
		return 0;
	}

	/* The register's other bits are kept, unless the setting gives every bit. */
	value = 0U;
	if (setting->clear != 0xffffffffU) {
		error = drv_xe_gt_steered_read32(gt, setting->offset, &value);
		if (error != 0)
			return error;
	}

	value = (value & ~setting->clear) | setting->set;

	/* A register that is not replicated is written directly. */
	replicated = drv_xe_gt_steering_target(gt, setting->offset, &group, &instance);
	if (replicated == 0U) {
		drv_xe_mmio_write32(&gt->mmio, setting->offset, value);
		return 0;
	}

	/* Writes every instance of a replicated register. */
	error = drv_xe_gt_multicast_write32(gt, setting->offset, value);
	if (error != 0)
		return error;

	/* Succeeded: the register holds the setting. */
	return 0;
}

/*
 * Reads a GT's clocks: the frequency the command streamer's timestamp
 * counts at, and the base of the GT's tick-counted delays.  A crystal the
 * driver does not know leaves both zero.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_clock.c
 * (xe_gt_clock_init(), read_crystal_clock(), check_ctc_mode()).
 */
int
drv_xe_gt_read_clock(
	struct xe_gt *gt)
{
	uint32_t mode;
	uint32_t config;
	uint32_t crystal;
	uint32_t shift;
	int known;

	/* The timestamp's divider is not documented for Xe2; the driver goes on as if it were off. */
	mode = drv_xe_mmio_read32(&gt->mmio, XE_REG_TIMESTAMP_MODE);
	if ((mode & XE_TIMESTAMP_MODE_DIVIDER) != 0U)
		kern_logf("xe: %s GT: the timestamp divider is on, which is not expected\n", gt->name);

	/* The crystal's frequency, and the shift the timestamp counts at. */
	config = drv_xe_mmio_read32(&gt->mmio, XE_REG_CLOCK_CONFIG);
	crystal = (config >> XE_CLOCK_CRYSTAL_SHIFT) & XE_CLOCK_CRYSTAL_MASK;
	shift = (config >> XE_CLOCK_TIMESTAMP_SHIFT) & XE_CLOCK_TIMESTAMP_MASK;

	/* The crystal's frequency and the tick base it gives; an unknown crystal leaves the clock unknown. */
	known = drv_xe_platform_crystal(crystal, &gt->timestamp_hz, &gt->tick_base_ps);
	if (known != 0) {
		gt->timestamp_hz = 0U;
		gt->tick_base_ps = 0U;
		kern_logf("xe: %s GT: unknown crystal clock %u\n", gt->name, (unsigned)crystal);
		return 0;
	}

	/* The timestamp counts once every 2^(3 - shift) crystal cycles. */
	gt->timestamp_hz >>= 3U - shift;

	/* Succeeded: the GT's clocks are known. */
	return 0;
}

/*
 * Reports the request and acknowledgment registers of a wake domain, or
 * ENODEV when the GT does not have the domain.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_force_wake.c
 * (xe_force_wake_init_gt(), xe_force_wake_init_engines()).
 */
static int
xe_gt_wake_registers(
	const struct xe_gt *gt,
	enum xe_wake_domain domain,
	uint32_t *request,
	uint32_t *acknowledge)
{
	unsigned instance;

	/* An absent GT has no domains, and a domain past the last does not exist. */
	if (gt->present == 0U || (unsigned)domain >= XE_WAKE_DOMAIN_COUNT)
		return ENODEV;

	/* Every GT has the GT domain. */
	if (domain == XE_WAKE_GT) {
		*request = XE_REG_WAKE_GT;
		*acknowledge = XE_REG_WAKE_GT_ACK;
		return 0;
	}

	/* Only the primary GT renders. */
	if (domain == XE_WAKE_RENDER) {
		if (gt->graphics == NULL)
			return ENODEV;

		*request = XE_REG_WAKE_RENDER;
		*acknowledge = XE_REG_WAKE_RENDER_ACK;
		return 0;
	}

	/* A video engine's domain exists when the engine does. */
	if (domain >= XE_WAKE_VIDEO0 && domain < XE_WAKE_ENHANCE0) {
		instance = (unsigned)domain - XE_WAKE_VIDEO0;
		if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_VIDEO0 + instance)) == 0U)
			return ENODEV;

		*request = XE_REG_WAKE_VIDEO_BASE + instance * 4U;
		*acknowledge = XE_REG_WAKE_VIDEO_ACK_BASE + instance * 4U;
		return 0;
	}

	/* An enhancement engine's domain exists when the engine does. */
	if (domain >= XE_WAKE_ENHANCE0 && domain < XE_WAKE_SECURITY) {
		instance = (unsigned)domain - XE_WAKE_ENHANCE0;
		if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_ENHANCE0 + instance)) == 0U)
			return ENODEV;

		*request = XE_REG_WAKE_ENHANCE_BASE + instance * 4U;
		*acknowledge = XE_REG_WAKE_ENHANCE_ACK_BASE + instance * 4U;
		return 0;
	}

	/* The security engine's domain exists when the engine does. */
	if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_SECURITY0)) == 0U)
		return ENODEV;

	*request = XE_REG_WAKE_SECURITY;
	*acknowledge = XE_REG_WAKE_SECURITY_ACK;

	/* Succeeded: the security engine's domain. */
	return 0;
}

/* Reports the index of the lowest set bit of a nonzero word, or 32 for zero. */
static unsigned
xe_gt_lowest_bit(
	uint32_t value)
{
	unsigned index;

	/* Counts the clear bits below the first set one. */
	for (index = 0U; index < 32U; index++) {
		if ((value & (1U << index)) != 0U)
			return index;
	}

	/* No bit is set. */
	return 32U;
}

/*
 * Works out the steering target of each kind of replicated register from
 * the fuses: instance 0 of group 0; the first present DSS, split into a
 * group and an instance by the IP's DSS per group; the first present
 * node; the L3 bank of an IP that steers it; the first media slice that
 * has its first video or enhancement engine.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_gt_mcr.c lines 297
 * to 345 and 505 to 540 (init_steering_dss(), init_steering_sqidi_psmi(),
 * init_steering_oaddrm(), init_steering_l3bank(),
 * xe_gt_mcr_get_dss_steering()); the L3 bank is lines 314 to 327
 * (init_steering_l3bank()).
 */
static void
xe_gt_steering_init(
	struct xe_gt *gt)
{
	unsigned dss;
	unsigned node;
	unsigned bank_group;
	unsigned bank_instance;
	uint32_t fuse;
	uint32_t compute_fuse;
	int error;

	/* Instance 0 of group 0 is always present. */
	gt->steering[XE_STEERING_INSTANCE0].group = 0U;
	gt->steering[XE_STEERING_INSTANCE0].instance = 0U;

	/* The primary GT steers to its first present DSS and node. */
	if (gt->graphics != NULL) {
		/* The first DSS either fuse shows; without one, DSS 0. */
		error = xe_gt_first_dss(gt, &dss);
		if (error != 0)
			dss = 0U;

		gt->steering[XE_STEERING_DSS].group = dss / gt->graphics->dss_per_group;
		gt->steering[XE_STEERING_DSS].instance = dss % gt->graphics->dss_per_group;

		/* The first node the memory fuse shows: two instances per group. */
		fuse = drv_xe_mmio_read32(&gt->mmio, XE_REG_FUSE_MEMORY);
		node = xe_gt_lowest_bit((fuse >> XE_FUSE_MEMORY_NODES_SHIFT) & XE_FUSE_MEMORY_NODES_MASK);
		if (node == 32U)
			node = 0U;

		gt->steering[XE_STEERING_NODE].group = node >> 1;
		gt->steering[XE_STEERING_NODE].instance = node & 1U;

		/* An IP with an L3 bank table steers it from the memory and compute fuses. */
		gt->steering[XE_STEERING_L3_BANK].group = 0U;
		gt->steering[XE_STEERING_L3_BANK].instance = 0U;
		if (gt->graphics->steering[XE_STEERING_L3_BANK] != NULL) {
			compute_fuse = drv_xe_mmio_read32(&gt->mmio, XE_REG_FUSE_COMPUTE);
			drv_xe_platform_l3_bank_target(fuse, compute_fuse, &bank_group, &bank_instance);
			gt->steering[XE_STEERING_L3_BANK].group = bank_group;
			gt->steering[XE_STEERING_L3_BANK].instance = bank_instance;
		}
	}

	/* The media GT steers to its first slice unless that slice has neither of its first engines. */
	if (gt->media != NULL) {
		gt->steering[XE_STEERING_MEDIA_SLICE].group = 1U;
		if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_VIDEO0)) != 0U)
			gt->steering[XE_STEERING_MEDIA_SLICE].group = 0U;
		if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_ENHANCE0)) != 0U)
			gt->steering[XE_STEERING_MEDIA_SLICE].group = 0U;

		gt->steering[XE_STEERING_MEDIA_SLICE].instance = 0U;
	}

	/* The targets may now be used. */
	gt->steering_ready = 1U;
}

/*
 * Reports the lowest DSS that renders geometry or runs compute, or ENOENT
 * when the fuses show none.
 */
static int
xe_gt_first_dss(
	const struct xe_gt *gt,
	unsigned *dss)
{
	unsigned word;
	unsigned bit;
	uint32_t either;

	/* Looks at the three fuse words in order, each 32 DSS wide. */
	for (word = 0U; word < 3U; word++) {
		either = gt->geometry_dss[word] | gt->compute_dss[word];
		bit = xe_gt_lowest_bit(either);
		if (bit != 32U) {
			*dss = word * 32U + bit;
			return 0;
		}
	}

	/* No DSS is present. */
	return ENOENT;
}
