/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Intel xe GPU driver: Meteor Lake, Arrow Lake and Lunar Lake
 * integrated graphics.
 *
 * A device has a primary GT (render, compute, copy) and a media GT (video
 * and the security engine), which share one register block and the
 * device's interrupt summary.  The PCI attach records the device; a start
 * worker brings it up once the kernel can run threads and timed waits
 * (device.c).  The driver publishes a GPU node only for a device whose
 * display it can show the desktop on; any other device it has brought up
 * is held for root's start (hw.gpu.start).  The driver does not drive a
 * display yet, so every device it brings up is held.
 */

#ifndef DRIVERS_GPU_XE_XE_H
#define DRIVERS_GPU_XE_XE_H

#include "mmio.h"
#include "platform.h"
#include <drivers/pci/pci.h>
#include <kern/lock.h>

#include <stddef.h>
#include <stdint.h>

/* Marks a parameter the function receives but does not need. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* The GTs of a device: the primary one first, then the media one. */
#define XE_GT_PRIMARY			0U
#define XE_GT_MEDIA			1U
#define XE_GT_COUNT			2U

/* The power wake domains of a GT, each with its own request and acknowledgment. */
enum xe_wake_domain {
	XE_WAKE_GT = 0,
	XE_WAKE_RENDER,
	XE_WAKE_VIDEO0,
	XE_WAKE_ENHANCE0 = XE_WAKE_VIDEO0 + XE_ENGINE_VIDEO_COUNT,
	XE_WAKE_SECURITY = XE_WAKE_ENHANCE0 + XE_ENGINE_ENHANCE_COUNT,
	XE_WAKE_DOMAIN_COUNT
};

/*
 * Where a device stands on its way to a GPU node.
 *
 * PENDING: attached, not brought up; HELD_BEFORE: held by xe.start=manual
 * until root's start, hardware untouched; STARTING: the start worker runs;
 * HELD_AFTER: brought up without a display, held for root's start;
 * PUBLISHED: the node is served; STOPPED: the start failed and the device
 * is left to the firmware.
 */
enum xe_device_state {
	XE_DEVICE_PENDING = 0,
	XE_DEVICE_HELD_BEFORE,
	XE_DEVICE_STARTING,
	XE_DEVICE_HELD_AFTER,
	XE_DEVICE_PUBLISHED,
	XE_DEVICE_STOPPED
};

/* One steering target: the group and instance a replicated register is read from. */
struct xe_steering_target {
	unsigned group;
	unsigned instance;
};

struct xe_device;

/*
 * One GT of a device.
 *
 * It lives inside its device.  present is zero for a media GT the device
 * does not have.  The wake lock serializes the domain counts with the
 * requests that go with them; the steering
 * lock serializes the use of the steering selector within the driver (the
 * hardware semaphore serializes it against the firmware).
 */
struct xe_gt {
	struct xe_device *device;
	unsigned index;
	unsigned present;
	const char *name;
	struct xe_ip_version version;
	const struct xe_graphics_ip *graphics;
	const struct xe_media_ip *media;
	struct xe_mmio mmio;

	/* The engines the IP may have, less those the fuses remove. */
	uint64_t engine_mask;

	/* The DSS fuses (geometry and compute), three words each; zero on the media GT. */
	uint32_t geometry_dss[3];
	uint32_t compute_dss[3];

	/* The steering target of each kind of replicated register. */
	struct xe_steering_target steering[XE_STEERING_KIND_COUNT];
	unsigned steering_ready;
	struct mutex steering_lock;

	/* How many holders keep each wake domain awake; wakes run in threads only. */
	struct mutex wake_lock;
	unsigned wake_count[XE_WAKE_DOMAIN_COUNT];
};

/*
 * One xe device: a PCI function the driver attached.
 *
 * Allocated at attach and freed at detach.  The start fields are protected
 * by the start registry's lock (device.c).
 */
struct xe_device {
	struct drv_pci_device *pci;
	uint16_t product;
	uint8_t revision;
	enum xe_family family;
	const struct xe_family_info *family_info;
	const char *stage;

	/* The PCI enable state taken at start and given back at stop. */
	struct drv_pci_enable_state enable_state;
	unsigned enabled;

	/* The register block (the first part of BAR 0). */
	struct drv_pci_mapping registers;
	unsigned bar_claimed;
	unsigned registers_mapped;

	/* The GTs and the display IP read from the device. */
	struct xe_gt gts[XE_GT_COUNT];
	struct xe_ip_version display_version;
	const struct xe_display_ip *display;

	/* Serializes the interrupt summary registers both GTs share. */
	struct spinlock interrupt_lock;

	/* The device's place on its way to a node. */
	enum xe_device_state state;
	struct xe_device *start_next;
	unsigned start_launched;
	unsigned start_returned;
	unsigned attach_counted;
	unsigned debug_gt;
};

/*
 * Registers an attached device for its start (device.c).
 */
void
drv_xe_device_schedule_start(
	struct xe_device *device);

/*
 * Offers root the start of the held devices (device.c); called once while
 * the driver registers.
 */
void
drv_xe_device_start_ops_install(void);

/*
 * Withdraws a device's pending start and gives back what its start took
 * (device.c).  Returns EBUSY while the start worker runs.
 */
int
drv_xe_device_stop(
	struct xe_device *device);

/*
 * Prepares a GT's software state: its view of the registers and its locks
 * (gt.c).
 */
void
drv_xe_gt_init(
	struct xe_gt *gt,
	struct xe_device *device,
	unsigned index);

/*
 * Wakes a domain of a GT, or counts one more holder of an awake domain
 * (gt.c).  Returns 0, ENODEV for a domain the GT does not have, or the
 * acknowledgment's ETIMEDOUT.
 */
int
drv_xe_gt_wake(
	struct xe_gt *gt,
	enum xe_wake_domain domain);

/*
 * Lets a domain of a GT sleep once its last holder is gone (gt.c).
 */
void
drv_xe_gt_sleep(
	struct xe_gt *gt,
	enum xe_wake_domain domain);

/*
 * Reads a GT's engine and DSS fuses and works out its engines and steering
 * targets (gt.c).  The GT domain must be awake.
 */
int
drv_xe_gt_read_fuses(
	struct xe_gt *gt);

/*
 * Reads a replicated register of a GT from the instance its steering
 * target names (gt.c).  Sleeps; the domain the register lives in must be
 * awake.
 */
int
drv_xe_gt_steered_read32(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t *value);

/*
 * Turns off and masks every interrupt source of the device and clears the
 * masters (irq.c).
 */
void
drv_xe_irq_reset(
	struct xe_device *device);

#endif
