/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's start and stop.
 *
 * The bring-up sleeps and waits on timers, which is not safe in the boot
 * device-probe context where PCI attach runs.  Attach therefore only
 * registers the device here, and the kernel reports separately when
 * threads and timed waits work.  Once both have happened -- in either
 * order -- one start worker per device runs the bring-up.
 *
 * A device takes one of these paths (xe.h, enum xe_device_state):
 *
 *   PENDING -> STARTING -> PUBLISHED     brought up with a display
 *   PENDING -> STARTING -> HELD_AFTER    brought up without a display
 *   HELD_AFTER -> PUBLISHED              root's start publishes the node
 *   PENDING -> HELD_BEFORE -> STARTING   xe.start=manual, then root's start
 *   STARTING -> STOPPED                  the start failed
 *
 * A node is a promise that the desktop can appear on it, so the start
 * worker publishes the node by itself only for a device whose display came
 * up (the firmware's picture taken over, display/bootfb.h).  A device
 * counts on hw.gpu.attaching while it may still become a GPU node: from
 * its registration (or root's start) until its start returns, after the
 * node is published, so the graphical login finds it.  Held devices do not
 * count, so the graphical login does not wait for them.  hw.gpu.start
 * reports the held devices of both kinds; root's start brings a
 * HELD_BEFORE device up (publishing its node when its display comes up)
 * and publishes a HELD_AFTER device's node, which renders only.
 */

#include "xe.h"
#include "regs.h"
#include "session.h"
#include "display/bootfb.h"
#include <kern/boot.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/sched.h>
#include <kern/sysctl.h>
#include <kern/thread.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The most devices the registry lists for the held count; a machine has one integrated GPU. */
#define XE_START_DEVICES_MAX	4U

/*
 * How many address bits the GPU's DMA drives.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c (mtl_desc,
 * lnl_desc: dma_mask_size 46).
 */
#define XE_DMA_BITS		46U

/*
 * The devices that attached and the kernel's readiness.
 *
 * Attach adds a device to the pending list; the readiness report sets
 * ready.  Whichever comes second launches the start worker, and a launched
 * device leaves the list, so each device is started at most once.  The
 * list of all devices lets hw.gpu.start count the held ones.
 */
struct xe_start_registry {
	/*
	 * Protects every other field and the start fields of each device;
	 * initialized on first use and taken with interrupts disabled.
	 */
	struct spinlock lock;

	/* Nonzero once the lock has been initialized. */
	unsigned lock_ready;

	/* Nonzero once the kernel has reported that timed waits work. */
	unsigned ready;

	/* Nonzero when xe.start=manual holds the devices until root's start; set with ready. */
	unsigned manual;

	/* Nonzero once root has asked for the start; a later device then starts by itself. */
	unsigned released;

	/* Nonzero when xe.debug=gt asks for the GTs' detail in the log; set with ready. */
	unsigned debug_gt;

	/* Nonzero when xe.native=off keeps every display's copies; set with ready. */
	unsigned native_off;

	/* Nonzero when xe.mtl=off leaves the Meteor Lake and Arrow Lake devices untouched; set with ready. */
	unsigned mtl_off;

	/* The registered devices whose worker has not been launched. */
	struct xe_device *pending;

	/* Every attached device, by attach order, for the held count. */
	struct xe_device *devices[XE_START_DEVICES_MAX];
	unsigned device_count;
};

/*
 * The one start registry of the driver.
 *
 * It lives for the whole kernel lifetime.  Its zero value means no device
 * has registered and the kernel has not reported readiness yet.
 */
static struct xe_start_registry xe_start_registry;

static uint64_t xe_start_held(void);
static int xe_start_release(void);

/*
 * The operations behind hw.gpu.start: how many devices are held, and
 * root's start.  The table never changes.
 */
static const struct kern_gpu_start_ops xe_start_ops = {
	xe_start_held,
	xe_start_release
};

static void xe_start_registry_init(void);
static int xe_start_held_locked(void);
static int xe_boot_word(enum kern_boot_parameter_key key, const char *word);
static void xe_start_launch(void);
static void xe_start_worker(void *argument);
static void xe_attach_settled_locked(struct xe_device *device);
static int xe_device_start(struct xe_device *device);
static int xe_start_registers(struct xe_device *device);
static int xe_start_versions(struct xe_device *device);
static int xe_start_gt(struct xe_gt *gt);
static int xe_start_memory(struct xe_device *device);
static int xe_start_memory_awake(struct xe_device *device);
static int xe_start_guc(struct xe_device *device);
static void xe_start_report(const struct xe_device *device);

/*
 * Records that the kernel can run the device bring-up.
 *
 * Called once from the boot path after threads and timer wakeups are up.
 * It launches a start worker for every device that already attached,
 * unless xe.start=manual holds them, and returns without waiting.
 */
void
drv_xe_runtime_ready(void)
{
	struct xe_device *device;
	unsigned held;
	int manual;
	int debug;
	int native_off;
	int mtl_off;
	unsigned long enabled;

	/* Makes sure the registry lock exists before it is taken. */
	xe_start_registry_init();

	/* Reads whether root starts the devices, whether the GTs are logged in detail, whether the displays are copied and whether Meteor Lake is left alone. */
	manual = xe_boot_word(KERN_BOOT_PARAMETER_XE_START, "manual");
	debug = xe_boot_word(KERN_BOOT_PARAMETER_XE_DEBUG, "gt");
	native_off = xe_boot_word(KERN_BOOT_PARAMETER_XE_NATIVE, "off");
	mtl_off = xe_boot_word(KERN_BOOT_PARAMETER_XE_MTL, "off");

	/* Marks the kernel ready for every current and later device. */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	xe_start_registry.ready = 1U;

	/* Holds the attached devices for root under xe.start=manual. */
	held = 0U;
	if (manual) {
		xe_start_registry.manual = 1U;

		/* A held device is no GPU node on its way, so the graphical login does not wait for it. */
		for (device = xe_start_registry.pending;
		     device != NULL;
		     device = device->start_next) {
			device->state = XE_DEVICE_HELD_BEFORE;
			xe_attach_settled_locked(device);
			held++;
		}
	}

	/* Every device launched from now on logs its GTs in detail under xe.debug=gt. */
	xe_start_registry.debug_gt = (unsigned)debug;
	xe_start_registry.native_off = (unsigned)native_off;
	xe_start_registry.mtl_off = (unsigned)mtl_off;

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/* Tells root how to start the held devices. */
	if (manual) {
		kern_logf("xe: xe.start=manual: %u device(s) held; root starts them with: sysctl hw.gpu.start=1\n",
		    held);
	}

	/* Tells root that the Meteor Lake and Arrow Lake devices will be left alone. */
	if (mtl_off) {
		kern_logf("xe: xe.mtl=off: Meteor Lake and Arrow Lake devices are left to the firmware's framebuffer\n");
	}

	/* Starts the devices that attached before readiness, unless they are held. */
	xe_start_launch();
}

/*
 * Offers root the start of the held devices.
 */
void
drv_xe_device_start_ops_install(void)
{
	/* Makes sure the registry lock exists before the operations can take it. */
	xe_start_registry_init();

	/* Adds the operations to those behind hw.gpu.start. */
	kern_gpu_start_ops_set(&xe_start_ops);
}

/*
 * Registers an attached device for its start.
 *
 * The device is started by a worker once the kernel has reported readiness;
 * if it already has, the worker is launched now.
 */
void
drv_xe_device_schedule_start(
	struct xe_device *device)
{
	int held;
	unsigned long enabled;

	/* Makes sure the registry lock exists before it is taken. */
	xe_start_registry_init();

	/* Queues the device for its start worker and lists it for the held count. */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	device->start_next = xe_start_registry.pending;
	xe_start_registry.pending = device;

	/* A device past the list's room still starts; it is only missing from the held count. */
	if (xe_start_registry.device_count < XE_START_DEVICES_MAX) {
		xe_start_registry.devices[xe_start_registry.device_count] = device;
		xe_start_registry.device_count++;
	}

	/*
	 * The device counts as a GPU node on its way until its start returns,
	 * so the graphical login waits for it rather than falling back to the
	 * console.  A device held for root's start counts from root's start.
	 */
	held = xe_start_held_locked();
	device->state = XE_DEVICE_PENDING;

	/* A held device waits for root uncounted; any other counts from now. */
	if (held) {
		device->state = XE_DEVICE_HELD_BEFORE;
	} else {
		device->attach_counted = 1U;
		kern_gpu_attach_begin();
	}

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/* Says what the start of the device waits for. */
	if (held) {
		kern_logf("xe: device 8086:%04x registered; held for root's start (sysctl hw.gpu.start=1)\n",
		    (unsigned)device->product);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: device 8086:%04x registered; the start waits for kernel readiness\n",
				(unsigned)device->product);
	}

	/* Starts the device now when readiness came first. */
	xe_start_launch();
}

/*
 * Withdraws a device's pending start and gives back what its start took.
 */
int
drv_xe_device_stop(
	struct xe_device *device)
{
	struct xe_device **link;
	unsigned index;
	unsigned long enabled;
	int error;

	/* A published node with open sessions keeps the device; the detach is retried later. */
	error = drv_xe_node_unpublish(device);
	if (error != 0)
		return error;

	/* Takes the device off the registry, unless its start worker still runs. */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	/* A running bring-up owns the hardware; the detach is retried later. */
	if (device->start_launched != 0U && device->start_returned == 0U) {
		spin_unlock_irqrestore(&xe_start_registry.lock, enabled);
		return EBUSY;
	}

	/* Unlinks a start that never launched. */
	for (link = &xe_start_registry.pending;
	     *link != NULL;
	     link = &(*link)->start_next) {
		if (*link == device) {
			*link = device->start_next;
			break;
		}
	}

	/* Drops the device from the held count's list, filling its place with the last one. */
	for (index = 0U; index < xe_start_registry.device_count; index++) {
		if (xe_start_registry.devices[index] == device) {
			xe_start_registry.device_count--;
			xe_start_registry.devices[index] = xe_start_registry.devices[xe_start_registry.device_count];
			break;
		}
	}

	/* A device that goes away is no node on its way. */
	xe_attach_settled_locked(device);

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/*
	 * The runtime power management stops managing the device: a sleeping
	 * device is woken and stays awake, since the steps below reach its
	 * registers.  A device that cannot be woken is torn down as it is.
	 */
	error = drv_xe_rpm_disable(&device->rpm);
	if (error != 0)
		kern_logf("xe: device 8086:%04x could not be woken for the stop: %d\n", (unsigned)device->product, error);

	/* Without a node nothing shows on the display any more: its view goes; the firmware's picture stays. */
	drv_xe_bootfb_fini(device);

	/* Turns the device's interrupts off and gives the message back. */
	if (device->irq_allocated != 0U)
		drv_xe_irq_uninstall(device);

	/* The telemetry no longer reads the device, and no GT is reset any more: the recovery's thread leaves, after a reset it runs. */
	drv_xe_telemetry_unregister(device);
	drv_xe_recovery_fini(device);

	/* Stops each GT's GuC before the memory it reads goes away, then the image it loaded. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		if (device->gts[index].present != 0U)
			drv_xe_guc_stop(&device->gts[index]);
	}

	drv_xe_guc_image_fini(device);
	drv_xe_huc_image_fini(device);

	/* Stops the GPU's own memory accesses. */
	if (device->bus_master_set != 0U) {
		(void)drv_pci_device_set_bus_master(device->pci, false);
		device->bus_master_set = 0U;
	}

	/* Memory that still waited for a GT reset stays taken: nothing showed that the GT let it go. */
	if (device->kept != NULL)
		kern_logf("xe: device 8086:%04x: memory kept for a GT reset is not given back\n", (unsigned)device->product);

	/* Unmaps the GGTT table; its entries and the scratch page they name stay as they are. */
	drv_xe_ggtt_fini(device);

	/* Gives back the GPU's DMA device; the bus may refuse while a buffer of it lives, and the result is dropped. */
	if (device->memory.dma_created != 0U) {
		(void)drv_dma_device_destroy(device->memory.dma);
		device->memory.dma = NULL;
		device->memory.dma_created = 0U;
	}

	/* Unmaps the register block the start mapped. */
	if (device->registers_mapped != 0U) {
		drv_pci_device_unmap_bar(device->pci, &device->registers);
		device->registers_mapped = 0U;
	}

	/* Releases the BAR the start claimed. */
	if (device->bar_claimed != 0U) {
		drv_pci_device_release_bar(device->pci, XE_REGISTER_BAR);
		device->bar_claimed = 0U;
	}

	/* Restores the PCI enable bits the start changed. */
	if (device->enabled != 0U) {
		(void)drv_pci_device_restore_enable_state(device->pci, &device->enable_state);
		device->enabled = 0U;
	}

	/* Stops the runtime power management's thread; nothing takes or drops a user of the device any more. */
	drv_xe_rpm_fini(&device->rpm);

	/* Succeeded: the device holds nothing. */
	return 0;
}

/* Initializes the registry lock the first time the registry is used. */
static void
xe_start_registry_init(void)
{
	/*
	 * Registration, attach and the readiness report all run on the boot
	 * thread before any worker exists, so the first use cannot race.
	 */
	if (xe_start_registry.lock_ready != 0U)
		return;

	spin_init(&xe_start_registry.lock, LOCK_RANK_DEVICE, "xe start");
	xe_start_registry.lock_ready = 1U;
}

/* Reports whether root holds the pending devices; the caller holds the registry lock. */
static int
xe_start_held_locked(void)
{
	/* Without xe.start=manual nothing is held. */
	if (xe_start_registry.manual == 0U)
		return 0;

	/* After root's start nothing is held any more. */
	if (xe_start_registry.released != 0U)
		return 0;

	/* Succeeded: the pending devices wait for root. */
	return 1;
}

/* Counts the devices held for root's start, of both kinds (hw.gpu.start read). */
static uint64_t
xe_start_held(void)
{
	uint64_t count;
	unsigned index;
	enum xe_device_state state;
	unsigned long enabled;

	/* Counts the listed devices that are held. */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	count = 0U;
	for (index = 0U; index < xe_start_registry.device_count; index++) {
		/* Both kinds of held device count. */
		state = xe_start_registry.devices[index]->state;
		if (state == XE_DEVICE_HELD_BEFORE || state == XE_DEVICE_HELD_AFTER)
			count++;
	}

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/* Reports the count. */
	return count;
}

/*
 * Starts the held devices (hw.gpu.start=1).
 *
 * A device held before its bring-up is brought up now.  A device held
 * after its bring-up (it has no display of its own) has its node
 * published.  Returns 0 once at least one bring-up is launched or one
 * node published, the first publication's error when none could be, or
 * ENODEV when none is held.
 */
static int
xe_start_release(void)
{
	struct xe_device *publish[XE_START_DEVICES_MAX];
	struct xe_device *device;
	unsigned before;
	unsigned after;
	unsigned published;
	unsigned index;
	unsigned long enabled;
	int first_error;
	int error;

	/* Releases the devices held before their bring-up and takes those held after it. */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	before = 0U;
	after = 0U;
	for (index = 0U; index < xe_start_registry.device_count; index++) {
		device = xe_start_registry.devices[index];

		/* A device held after its bring-up is published below; marked now, so no second start takes it. */
		if (device->state == XE_DEVICE_HELD_AFTER) {
			device->state = XE_DEVICE_PUBLISHED;
			publish[after] = device;
			after++;
			continue;
		}

		/* Any device not held before its bring-up is left as it is. */
		if (device->state != XE_DEVICE_HELD_BEFORE)
			continue;

		/* The device now counts as a GPU node on its way, so a later graphical login waits for it. */
		before++;
		device->state = XE_DEVICE_PENDING;
		device->attach_counted = 1U;
		kern_gpu_attach_begin();
	}

	/* Released, the registry starts later devices by itself. */
	if (before != 0U)
		xe_start_registry.released = 1U;

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/* Publishes the nodes of the devices brought up without a display. */
	published = 0U;
	first_error = 0;
	for (index = 0U; index < after; index++) {
		device = publish[index];
		error = drv_xe_node_publish(device);
		if (error == 0) {
			published++;
			continue;
		}

		/* A node that could not be published leaves its device held. */
		if (first_error == 0)
			first_error = error;

		enabled = spin_lock_irqsave(&xe_start_registry.lock);
		device->state = XE_DEVICE_HELD_AFTER;
		spin_unlock_irqrestore(&xe_start_registry.lock, enabled);
	}

	/* Refuses a start with nothing it did. */
	if (before == 0U && published == 0U) {
		if (first_error != 0)
			return first_error;

		kern_logf("xe: hw.gpu.start: no device is held for root's start\n");
		return ENODEV;
	}

	/* Notes root's start in the log. */
	kern_logf("xe: hw.gpu.start: root starts %u held device(s) and publishes %u node(s)\n", before, published);

	/* Launches the start workers of the released devices. */
	if (before != 0U)
		xe_start_launch();

	/* Succeeded: the held devices are starting or served. */
	return 0;
}

/* Reports whether a word-valued boot parameter was given as the word. */
static int
xe_boot_word(
	enum kern_boot_parameter_key key,
	const char *word)
{
	const struct kern_boot_parameters *parameters;
	const char *value;
	int different;

	/* Without valid boot parameters nothing was given. */
	parameters = kern_boot_parameters_current();
	if (parameters == NULL)
		return 0;

	/* A parameter that was not given is not the word. */
	value = kern_boot_parameters_value(parameters, key);
	if (value == NULL)
		return 0;

	/* Compares the given word. */
	different = kern_strcmp(value, word);
	if (different != 0)
		return 0;

	/* Succeeded: the parameter is the word. */
	return 1;
}

/* Launches a start worker for every pending device once the kernel is ready. */
static void
xe_start_launch(void)
{
	struct xe_device *device;
	struct thread *thread;
	int held;
	int error;
	unsigned long enabled;

	/* Hands the pending devices to workers one at a time. */
	for (;;) {
		/* Takes the next device off the list, once the kernel is ready and root does not hold it. */
		enabled = spin_lock_irqsave(&xe_start_registry.lock);

		held = xe_start_held_locked();
		device = NULL;
		if (xe_start_registry.ready != 0U &&
		    xe_start_registry.pending != NULL &&
		    !held) {
			device = xe_start_registry.pending;
			xe_start_registry.pending = device->start_next;
			device->start_next = NULL;
			device->start_launched = 1U;
			device->state = XE_DEVICE_STARTING;
			device->debug_gt = xe_start_registry.debug_gt;
			device->native_off = xe_start_registry.native_off;
			device->mtl_off = xe_start_registry.mtl_off;
		}

		spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

		/* Nothing is left to launch, the kernel is not ready yet, or root holds the devices. */
		if (device == NULL)
			return;

		/* Creates the worker that runs this device's bring-up. */
		error = kthread_create(xe_start_worker, device, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0) {
			kern_logf("xe: device 8086:%04x: the start worker could not be created: %d\n",
			    (unsigned)device->product,
			    error);

			/* A device without a worker never becomes a node. */
			enabled = spin_lock_irqsave(&xe_start_registry.lock);

			device->state = XE_DEVICE_STOPPED;
			device->start_returned = 1U;
			xe_attach_settled_locked(device);

			spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

			continue;
		}

		/* The worker reclaims itself when the bring-up returns. */
		thread->detached = 1U;
		thread_start(thread);
	}
}

/* Runs one device's bring-up on its own worker. */
static void
xe_start_worker(
	void *argument)
{
	struct xe_device *device;
	int display;
	int publish_error;
	int error;
	unsigned long enabled;

	/* The worker was created for exactly this device. */
	device = argument;

	/* Brings the device up; a failure names the step it stopped at. */
	error = xe_device_start(device);

	/* Only a device that came up with its display publishes its node by itself. */
	display = 0;
	if (error == 0)
		display = drv_xe_bootfb_ready(device);

	/* Publishes the node while the device still counts as a node on its way, so the login waits for it. */
	publish_error = 0;
	if (display) {
		device->stage = "publish";
		publish_error = drv_xe_node_publish(device);
	}

	/*
	 * Records where the device ended: published, held for root, or
	 * stopped.  Either way it is no longer a node on its way.
	 */
	enabled = spin_lock_irqsave(&xe_start_registry.lock);

	device->start_returned = 1U;

	/* Where the device ended. */
	if (error != 0) {
		/* A failed bring-up stops the device. */
		device->state = XE_DEVICE_STOPPED;
	} else if (display && publish_error == 0) {
		/* The published node serves it. */
		device->state = XE_DEVICE_PUBLISHED;
	} else {
		/* Without a display, or with a node that could not be published, it waits for root. */
		device->state = XE_DEVICE_HELD_AFTER;
	}

	xe_attach_settled_locked(device);

	spin_unlock_irqrestore(&xe_start_registry.lock, enabled);

	/* Reports where a failed start stopped; the firmware's picture stays. */
	if (error != 0) {
		kern_logf("xe: device 8086:%04x start stopped at %s: %d\n",
		    (unsigned)device->product,
		    device->stage,
		    error);
		return;
	}

	/* Reports a node that could not be published; root may try again. */
	if (display && publish_error != 0) {
		kern_logf("xe: device 8086:%04x: the node was not published (%d); held for root's start (sysctl hw.gpu.start=1)\n",
		    (unsigned)device->product,
		    publish_error);
		return;
	}

	/* Reports a device without a display, which renders only once root starts it. */
	if (!display) {
		kern_logf("xe: device 8086:%04x brought up without a display; held for root's start (sysctl hw.gpu.start=1)\n",
		    (unsigned)device->product);
		return;
	}

	/* Succeeded: the node shows the desktop on the firmware's picture. */
	kern_logf("xe: device 8086:%04x brought up with its display; node published\n",
	    (unsigned)device->product);
}

/* Takes a counted device off hw.gpu.attaching; the caller holds the registry lock. */
static void
xe_attach_settled_locked(
	struct xe_device *device)
{
	/* A device that no longer counts has nothing to take off. */
	if (device->attach_counted == 0U)
		return;

	/* The node is published, held or will never be; the login stops waiting for it. */
	device->attach_counted = 0U;
	kern_gpu_attach_end();
}

/*
 * Brings the device up as far as the driver can: the register block, the
 * IP versions, the interrupts turned off, each GT's wake domain, fuses and
 * steering, the device's memory, the device's interrupt, then each GT's
 * GuC and its command transport, and last the display on the firmware's
 * framebuffer.  A step that fails names itself in device->stage;
 * what the steps before it took is given back by the device stop.
 */
static int
xe_device_start(
	struct xe_device *device)
{
	unsigned index;
	int error;

	/* Leaves a Meteor Lake or Arrow Lake device untouched under xe.mtl=off: no register, no PCI state. */
	if (device->mtl_off != 0U && device->family == XE_FAMILY_METEOR_LAKE) {
		device->stage = "disabled";
		kern_logf("xe: device 8086:%04x is Meteor Lake or Arrow Lake graphics; disabled by xe.mtl=off, no GPU node\n",
		    (unsigned)device->product);
		return ENOTSUP;
	}

	/* Enables memory decoding and maps the register block. */
	error = xe_start_registers(device);
	if (error != 0)
		return error;

	/* Reads the IP versions and refuses versions the driver does not drive. */
	error = xe_start_versions(device);
	if (error != 0)
		return error;

	/* Turns off every interrupt the firmware may have left on; the driver takes none yet. */
	device->stage = "interrupt_reset";
	drv_xe_irq_reset(device);

	/* Brings each present GT up. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A media GT the device does not have is skipped. */
		if (device->gts[index].present == 0U)
			continue;

		/* Wakes the GT, reads its fuses and steering, and lets it sleep. */
		error = xe_start_gt(&device->gts[index]);
		if (error != 0)
			return error;
	}

	/* Sets up the stolen memory, the memory attributes and the GGTT, and lets the GPU master the bus. */
	error = xe_start_memory(device);
	if (error != 0)
		return error;

	/* Takes the device's interrupt, with every source still masked. */
	device->stage = "interrupt_install";
	error = drv_xe_irq_install(device);
	if (error != 0)
		return error;

	/* The recovery's thread, which resets a GT whose GuC fails once the start is through. */
	device->stage = "recovery";
	error = drv_xe_recovery_init(device);
	if (error != 0)
		return error;

	/* Reads the GuC image and starts each GT's GuC. */
	error = xe_start_guc(device);
	if (error != 0)
		return error;

	/* From here on a failing GuC has its GT reset, and the device is in the GPU telemetry. */
	drv_xe_recovery_arm(device);
	drv_xe_telemetry_register(device);

	/* Says what was found. */
	xe_start_report(device);

	/*
	 * Takes the firmware's picture over as the node's display.  A device
	 * whose framebuffer cannot be used still renders; it is held for root.
	 */
	device->stage = "display";
	(void)drv_xe_bootfb_init(device);

	/*
	 * Lets the device sleep once nothing uses it.  A device that cannot
	 * have the thread stays awake, which only costs power.
	 */
	device->stage = "runtime_pm";
	error = drv_xe_rpm_enable(&device->rpm);
	if (error != 0)
		kern_logf("xe: device 8086:%04x: the runtime power management is not enabled: %d\n", (unsigned)device->product, error);

	/* Succeeded: the device is up as far as the driver goes. */
	device->stage = "up";
	return 0;
}

/* Enables memory decoding and maps the register block, uncached. */
static int
xe_start_registers(
	struct xe_device *device)
{
	struct drv_pci_bar bar;
	int error;

	/* Records the enable bits to give back, then turns memory decoding on. */
	device->stage = "pci_enable_state";
	error = drv_pci_device_save_enable_state(device->pci, &device->enable_state);
	if (error != 0)
		return error;

	device->enabled = 1U;

	device->stage = "pci_enable_memory";
	error = drv_pci_device_enable_memory(device->pci);
	if (error != 0)
		return error;

	/* Claims BAR 0, which must hold at least the register block. */
	device->stage = "pci_bar";
	error = drv_pci_device_bar(device->pci, XE_REGISTER_BAR, &bar);
	if (error != 0)
		return error;

	/* A BAR smaller than the register block is not this kind of device. */
	if (bar.size < XE_REGISTER_BLOCK_BYTES)
		return ENXIO;

	device->stage = "claim_bar";
	error = drv_pci_device_claim_bar(device->pci, XE_REGISTER_BAR);
	if (error != 0)
		return error;

	device->bar_claimed = 1U;

	/* Maps the register block uncached. */
	device->stage = "map_registers";
	error = drv_pci_device_map_bar_region(device->pci,
					      XE_REGISTER_BAR,
					      0U,
					      XE_REGISTER_BLOCK_BYTES,
					      DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
					      &device->registers);
	if (error != 0)
		return error;

	device->registers_mapped = 1U;

	/* Succeeded: the registers can be read. */
	return 0;
}

/*
 * Reads the graphics, media and display IP versions and binds each GT to
 * its description.  A graphics or media version the tables do not know,
 * or know but do not drive yet, stops the start before the driver writes
 * any register; a display version it does not know is only noted.
 */
static int
xe_start_versions(
	struct xe_device *device)
{
	struct xe_gt *primary;
	struct xe_gt *media;
	uint32_t value;

	/* Prepares both GTs' views of the registers. */
	primary = &device->gts[XE_GT_PRIMARY];
	media = &device->gts[XE_GT_MEDIA];
	drv_xe_gt_init(primary, device, XE_GT_PRIMARY);
	drv_xe_gt_init(media, device, XE_GT_MEDIA);

	/* The graphics IP: every xe device has one, and it must be driven. */
	device->stage = "graphics_version";
	value = drv_xe_mmio_read32(&primary->mmio, XE_REG_IP_VERSION);
	drv_xe_platform_decode_version(value, &primary->version);
	primary->graphics = drv_xe_platform_graphics_ip(primary->version.version_x100);
	if (primary->version.present == 0U || primary->graphics == NULL) {
		kern_logf("xe: device 8086:%04x: graphics IP version register 0x%08x is not one the driver knows; not started\n",
		    (unsigned)device->product,
		    (unsigned)value);
		return ENODEV;
	}

	if (primary->graphics->driven == 0U) {
		kern_logf("xe: device 8086:%04x: graphics IP %s %u.%02u is not driven yet; not started\n",
		    (unsigned)device->product,
		    primary->graphics->name,
		    primary->version.version_x100 / 100U,
		    primary->version.version_x100 % 100U);
		return ENOTSUP;
	}

	primary->present = 1U;

	/* The media IP: absent when the register reads zero, else it must be driven. */
	device->stage = "media_version";
	value = drv_xe_mmio_read32(&media->mmio, XE_REG_IP_VERSION);
	drv_xe_platform_decode_version(value, &media->version);
	if (media->version.present != 0U) {
		media->media = drv_xe_platform_media_ip(media->version.version_x100);
		if (media->media == NULL || media->media->driven == 0U) {
			kern_logf("xe: device 8086:%04x: media IP version register 0x%08x is not one the driver drives; not started\n",
			    (unsigned)device->product,
			    (unsigned)value);
			return ENOTSUP;
		}

		media->present = 1U;
	}

	/* The display IP: noted only, since the driver does not drive a display yet. */
	value = drv_xe_mmio_read32(&primary->mmio, XE_REG_DISPLAY_IP_VERSION);
	drv_xe_platform_decode_version(value, &device->display_version);
	device->display = drv_xe_platform_display_ip(device->display_version.version_x100);

	/* Succeeded: both GTs are bound to their descriptions. */
	return 0;
}

/* Wakes a GT, reads its fuses, steering targets and clocks, and lets it sleep again. */
static int
xe_start_gt(
	struct xe_gt *gt)
{
	int error;

	/* Keeps the GT awake while its fuses are read. */
	gt->device->stage = "gt_wake";
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return error;

	/* Works out the GT's engines and steering targets. */
	gt->device->stage = "gt_fuses";
	error = drv_xe_gt_read_fuses(gt);

	/* Reads the GT's clocks, which the engines' delays and the timestamps count in. */
	if (error == 0) {
		gt->device->stage = "gt_clock";
		error = drv_xe_gt_read_clock(gt);
	}

	/* Lets the GT sleep again, whether or not the fuses and the clocks were read. */
	drv_xe_gt_sleep(gt, XE_WAKE_GT);
	if (error != 0)
		return error;

	/* Succeeded: the GT's engines and clocks are known. */
	return 0;
}

/*
 * Sets up the device's memory: the DMA owner, then, with both GTs awake,
 * the stolen memory, each GT's memory attributes and the GGTT.  Bus
 * mastering is turned on only once every GGTT entry the driver manages
 * names the scratch page or the firmware's planes.
 */
static int
xe_start_memory(
	struct xe_device *device)
{
	struct drv_dma_constraints constraints;
	struct drv_dma_device *owner;
	struct xe_gt *gt;
	unsigned index;
	unsigned woken;
	int error;

	/* Declares the GPU's DMA width; a bus that remaps memory keeps the function at 32 bits. */
	device->stage = "dma_width";
	error = drv_pci_device_set_dma_bits(device->pci, XE_DMA_BITS);
	if (error != 0)
		return error;

	owner = drv_pci_device_dma(device->pci);
	if (owner == NULL)
		return ENODEV;

	device->memory.dma_bits = drv_dma_device_address_bits(owner);
	if (device->memory.dma_bits < XE_DMA_BITS) {
		kern_logf("xe: device 8086:%04x: the PCI bus grants %u-bit DMA of %u; the GPU's memory stays below that\n",
		    (unsigned)device->product,
		    device->memory.dma_bits,
		    XE_DMA_BITS);
	}

	/*
	 * The GPU's own DMA device: the width just settled, segments up to
	 * 4 GiB, coherent.  The PCI function's owner limits a segment to what
	 * the bus can map in one run (16 MiB on a PC), too little for a
	 * scanout buffer.  A start that runs again keeps the device it made.
	 */
	if (device->memory.dma_created == 0U) {
		kern_memset(&constraints, 0, sizeof(constraints));
		constraints.address_bits = device->memory.dma_bits;
		constraints.max_segment_size = 0xffffffffU;
		constraints.segment_boundary = 0U;
		constraints.coherent = 1;

		device->stage = "dma_device_create";
		error = drv_dma_device_create(&constraints, &device->memory.dma);
		if (error != 0)
			return error;

		device->memory.dma_created = 1U;
	}

	/* Keeps every present GT awake while its registers are set. */
	device->stage = "memory_wake";
	woken = 0U;
	error = 0;
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A media GT the device does not have is skipped. */
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		error = drv_xe_gt_wake(gt, XE_WAKE_GT);
		if (error != 0)
			break;

		woken |= 1U << index;
	}

	/* Sets the memory up while the GTs are awake. */
	if (error == 0)
		error = xe_start_memory_awake(device);

	/* Lets the GTs sleep again, whether or not the memory was set up. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		if ((woken & (1U << index)) != 0U)
			drv_xe_gt_sleep(&device->gts[index], XE_WAKE_GT);
	}

	/* A step that failed names itself in the stage. */
	if (error != 0)
		return error;

	/* Lets the GPU reach memory now that the GGTT names only kept or scratch pages. */
	device->stage = "bus_master";
	error = drv_pci_device_set_bus_master(device->pci, true);
	if (error != 0)
		return error;

	device->bus_master_set = 1U;

	/* Succeeded: the GGTT can bind the kernel's objects. */
	return 0;
}

/*
 * Sets up the stolen memory, reads whether the firmware enabled flat
 * compression, programs each GT's memory attributes and clears the GGTT.
 * The GTs are awake.
 */
static int
xe_start_memory_awake(
	struct xe_device *device)
{
	struct xe_gt *gt;
	uint32_t compression;
	unsigned index;
	int error;

	/* Finds the stolen memory and the microcontrollers' part of it. */
	device->stage = "stolen";
	error = drv_xe_stolen_init(device);
	if (error != 0)
		return error;

	/*
	 * Notes whether the firmware enabled flat compression, on an IP that
	 * has it; the register does not exist on the others.  The driver
	 * never uses a compressing page attribute, so compression metadata is
	 * never read either way.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_device.c lines
	 * 831 to 856 (probe_has_flat_ccs(): read only from graphics 20 on,
	 * with has_flat_ccs).
	 */
	device->memory.compression_enabled = 0U;
	if (device->gts[XE_GT_PRIMARY].graphics->has_flat_ccs != 0U) {
		device->stage = "compression";
		error = drv_xe_gt_steered_read32(&device->gts[XE_GT_PRIMARY], XE_REG_COMPRESSION_RANGE_LOW, &compression);
		if (error != 0)
			return error;

		if ((compression & XE_COMPRESSION_ENABLED) != 0U)
			device->memory.compression_enabled = 1U;
	}

	/* Programs the page attributes and object control states of each present GT. */
	device->stage = "memory_attributes";
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A media GT the device does not have is skipped. */
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		error = drv_xe_gt_program_attributes(gt);
		if (error != 0)
			return error;
	}

	/* Maps the GGTT, keeps the firmware's planes and scratches the rest. */
	device->stage = "ggtt";
	error = drv_xe_ggtt_init(device);
	if (error != 0)
		return error;

	/* Succeeded: the memory is set up. */
	return 0;
}

/*
 * Reads the GuC image and starts the GuC of each present GT, with the GT
 * awake.  A GuC that does not come up stops the start: the driver has no
 * submission without it.
 */
static int
xe_start_guc(
	struct xe_device *device)
{
	struct xe_gt *gt;
	unsigned index;
	int error;

	/* Reads the image both GTs load. */
	device->stage = "guc_image";
	error = drv_xe_guc_image_init(device);
	if (error != 0)
		return error;

	/* Reads the image the media GT's HuC runs, when it has one (the GT starts without it otherwise). */
	drv_xe_huc_image_init(device);

	/* Starts each present GT's GuC. */
	device->stage = "guc_start";
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A media GT the device does not have is skipped. */
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		/* Keeps the GT awake while its GuC loads. */
		error = drv_xe_gt_wake(gt, XE_WAKE_GT);
		if (error != 0)
			return error;

		error = drv_xe_guc_start(gt);
		drv_xe_gt_sleep(gt, XE_WAKE_GT);
		if (error != 0)
			return error;
	}

	/* Succeeded: every GT's GuC runs. */
	return 0;
}

/* Logs the versions, engines and the steering targets, the L3 bank's included, the bring-up found. */
static void
xe_start_report(
	const struct xe_device *device)
{
	const struct xe_gt *gt;
	const char *compression_name;
	const char *display_name;
	unsigned index;

	/* Names the display IP, known or not. */
	display_name = "none";
	if (device->display != NULL) {
		display_name = device->display->name;
	} else if (device->display_version.present != 0U) {
		display_name = "unknown";
	}

	/* Tells an IP without flat compression from a firmware that left it off. */
	compression_name = "off";
	if (device->gts[XE_GT_PRIMARY].graphics->has_flat_ccs == 0U) {
		compression_name = "none on this IP";
	} else if (device->memory.compression_enabled != 0U) {
		compression_name = "enabled by the firmware (unused)";
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: device 8086:%04x (%s): display IP %s %u.%02u\n",
			(unsigned)device->product,
			device->family_info->name,
			display_name,
			device->display_version.version_x100 / 100U,
			device->display_version.version_x100 % 100U);

	/* The memory the GPU reaches and whether the firmware enabled flat compression. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: device 8086:%04x: %u-bit DMA, %llu MiB stolen for the driver, flat compression %s\n",
			(unsigned)device->product,
			device->memory.dma_bits,
			(unsigned long long)(device->memory.stolen_bytes / (1024U * 1024U)),
			compression_name);

	/* Names each present GT's IP, its engines and, under xe.debug=gt, its DSS and steering. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A GT the device does not have has nothing to report. */
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		/* The IP's name and version, and the engines left after the fuses. */
		if (gt->graphics != NULL) {
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: %s GT: %s %u.%02u rev %u, engines 0x%08x\n",
					gt->name,
					gt->graphics->name,
					gt->version.version_x100 / 100U,
					gt->version.version_x100 % 100U,
					gt->version.revision,
					(unsigned)gt->engine_mask);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: %s GT: %s %u.%02u rev %u, engines 0x%08x\n",
					gt->name,
					gt->media->name,
					gt->version.version_x100 / 100U,
					gt->version.version_x100 % 100U,
					gt->version.revision,
					(unsigned)gt->engine_mask);
		}

		/* The detail asked for with xe.debug=gt. */
		if (device->debug_gt != 0U) {
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: %s GT: geometry DSS %08x %08x %08x, compute DSS %08x %08x %08x\n",
					gt->name,
					(unsigned)gt->geometry_dss[0],
					(unsigned)gt->geometry_dss[1],
					(unsigned)gt->geometry_dss[2],
					(unsigned)gt->compute_dss[0],
					(unsigned)gt->compute_dss[1],
					(unsigned)gt->compute_dss[2]);
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: %s GT: steering dss %u/%u node %u/%u media-slice %u/%u l3-bank %u/%u\n",
					gt->name,
					gt->steering[XE_STEERING_DSS].group,
					gt->steering[XE_STEERING_DSS].instance,
					gt->steering[XE_STEERING_NODE].group,
					gt->steering[XE_STEERING_NODE].instance,
					gt->steering[XE_STEERING_MEDIA_SLICE].group,
					gt->steering[XE_STEERING_MEDIA_SLICE].instance,
					gt->steering[XE_STEERING_L3_BANK].group,
					gt->steering[XE_STEERING_L3_BANK].instance);

			/* Only a GT with a graphics IP has compute engines to place. */
			if (gt->graphics != NULL) {
				kern_logf_debug(KERN_LOG_CLASS_XE,
						"xe: %s GT: compute engines %s\n",
						gt->name,
						gt->graphics->ccs_fixed != 0U ? "fixed by the IP" : "from the fuse");
			}
		}
	}
}
