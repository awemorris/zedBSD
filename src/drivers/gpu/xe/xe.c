/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe PCI driver: registration, attach and detach.
 *
 * Attach creates the device state and registers the device for a deferred
 * start; the hardware is brought up later by the device start (device.c).
 * Detach refuses while the start worker runs.
 */

#include "xe.h"
#include <drivers/pci/pci-xe.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The most products the attach table holds. */
#define XE_PCI_PRODUCTS_MAX	32U

static int xe_attach(struct drv_pci_device *pci, const struct drv_pci_id *id);
static int xe_detach(struct drv_pci_device *pci, unsigned flags);
static void xe_shutdown(struct drv_pci_device *pci);
static int xe_suspend(struct drv_pci_device *pci);
static int xe_resume(struct drv_pci_device *pci);
static int xe_rpm_suspend(void *context);
static int xe_rpm_resume(void *context);

/*
 * The attach table, filled from the platform's product list when the
 * driver registers.  PCI keeps a pointer to it for the kernel's lifetime.
 */
static struct drv_pci_id xe_identifiers[XE_PCI_PRODUCTS_MAX];

/*
 * The driver PCI binds the products to.  It lives for the kernel's
 * lifetime; its product count is set when the driver registers.
 */
static struct drv_pci_driver xe_driver = {
	"xe",
	xe_identifiers,
	0U,
	NULL,
	xe_attach,
	xe_detach,
	xe_shutdown,
	xe_suspend,
	xe_resume,
	{ 0U, 0U, 0U, 0U }
};

/*
 * What the runtime power management runs to put a device to sleep and to
 * wake it (pm.c's runtime steps).  The table never changes.
 */
static const struct xe_rpm_ops xe_rpm_ops = {
	xe_rpm_suspend,
	xe_rpm_resume
};

/*
 * Registers the xe PCI driver for the graphics devices it covers.
 *
 * Lunar Lake, Meteor Lake and Arrow Lake integrated graphics are matched.
 * A matched device whose IP versions the driver does not drive yet says so
 * in its start log and is left to the firmware.
 */
int
drv_pci_xe_driver_register(void)
{
	uint16_t products[XE_PCI_PRODUCTS_MAX];
	size_t count;
	size_t index;
	int error;

	/* Builds the attach table from the platform's products. */
	count = drv_xe_platform_products(products, XE_PCI_PRODUCTS_MAX);
	if (count > XE_PCI_PRODUCTS_MAX)
		return ENOSPC;

	for (index = 0U; index < count; index++) {
		xe_identifiers[index].vendor = XE_PCI_VENDOR_INTEL;
		xe_identifiers[index].device = products[index];
		xe_identifiers[index].subvendor = DRV_PCI_ANY_ID;
		xe_identifiers[index].subdevice = DRV_PCI_ANY_ID;
		xe_identifiers[index].class_code = 0U;
		xe_identifiers[index].class_mask = 0U;
		xe_identifiers[index].driver_data = 0U;
	}

	xe_driver.id_count = count;

	/* Offers root the start of the devices the driver holds. */
	drv_xe_device_start_ops_install();

	/* Hands probing, binding and the device lifecycle to PCI. */
	error = drv_pci_driver_register(&xe_driver);
	if (error != 0)
		return error;

	/* Succeeded: matching devices are attached during PCI scanning. */
	return 0;
}

/* Creates the device state of a matched function and registers it for its start. */
static int
xe_attach(
	struct drv_pci_device *pci,
	const struct drv_pci_id *id)
{
	struct xe_device *device;
	uint16_t product;
	enum xe_family family;
	int error;

	UNUSED_PARAMETER(id);

	/* The product names the family; the table holds only xe's products. */
	product = drv_pci_device_product(pci);
	family = drv_xe_platform_family(product);
	if (family == XE_FAMILY_NONE)
		return ENODEV;

	/* Allocates the device state before any hardware is touched. */
	device = kern_calloc(1U, sizeof(*device));
	if (device == NULL)
		return ENOMEM;

	/* Records the identity so every later log names the device. */
	device->pci = pci;
	device->product = product;
	device->revision = drv_pci_device_revision(pci);
	device->family = family;
	device->family_info = drv_xe_platform_family_info(family);
	device->stage = "attach";
	spin_init(&device->interrupt_lock, LOCK_RANK_DEVICE, "xe interrupts");
	spin_init(&device->kept_lock, LOCK_RANK_DEVICE, "xe kept memory");
	(void)mutex_init(&device->display_gate, LOCK_RANK_DEVICE, "xe display gate");

	/* Prepares the runtime power management before anything may take or drop a user of the device. */
	drv_xe_rpm_init(&device->rpm, &xe_rpm_ops, device, XE_RPM_DELAY_MS);

	/* Makes the device state PCI's to hand back at detach. */
	error = drv_pci_device_set_driver_data(pci, device);
	if (error != 0) {
		kern_free(device);
		return error;
	}

	kern_logf("xe: device 8086:%04x rev %02x (%s) attached\n",
	    (unsigned)device->product,
	    (unsigned)device->revision,
	    device->family_info->name);

	/* Defers the bring-up to a context where it may sleep and wait. */
	drv_xe_device_schedule_start(device);

	/* Succeeded: the device is registered and starts once the kernel is ready. */
	return 0;
}

/* Stops the device and frees its state. */
static int
xe_detach(
	struct drv_pci_device *pci,
	unsigned flags)
{
	struct xe_device *device;
	int error;

	UNUSED_PARAMETER(flags);

	/* An attach that already cleaned up has nothing left to detach. */
	device = drv_pci_device_driver_data(pci);
	if (device == NULL)
		return 0;

	/* Withdraws a pending start and gives back what the start took. */
	error = drv_xe_device_stop(device);
	if (error != 0)
		return error;

	/* Removes PCI's pointer before the state goes away. */
	error = drv_pci_device_set_driver_data(pci, NULL);
	if (error != 0)
		return error;

	kern_free(device);

	/* Succeeded: PCI may clear the driver binding. */
	return 0;
}

/*
 * Prepares the device for the machine going down: no GT is reset any
 * more, each GT's GuC is reset, so it stops reading memory the next system
 * will reuse, the interrupts are turned off, and the function is reset,
 * which stops the microcontrollers and unlocks the WOPCM for the next
 * system (and wipes the stolen memory, the firmware's framebuffer with
 * it).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_device.c
 * (xe_device_shutdown()).
 */
static void
xe_shutdown(
	struct drv_pci_device *pci)
{
	struct xe_device *device;
	unsigned index;
	int error;

	/* A function the driver holds no state for has nothing running. */
	device = drv_pci_device_driver_data(pci);
	if (device == NULL)
		return;

	/* A device in its runtime sleep is woken and stays awake: the steps below reach its registers. */
	error = drv_xe_rpm_disable(&device->rpm);
	if (error != 0)
		kern_logf("xe: device 8086:%04x could not be woken for the shutdown: %d\n", (unsigned)device->product, error);

	/* No reset runs while the device goes down. */
	drv_xe_recovery_fini(device);

	/* Resets each present GT's running GuC. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		if (device->gts[index].present != 0U)
			drv_xe_guc_halt(&device->gts[index]);
	}

	/* Turns every interrupt off, then resets the function, once the registers are mapped. */
	if (device->registers_mapped != 0U) {
		drv_xe_irq_reset(device);
		drv_xe_device_flr(device);
	}
}

/*
 * Suspends the device for S0 idle: the steps are pm.c's.  A device that was
 * not brought up has nothing to lose and is left as it is.
 */
static int
xe_suspend(
	struct drv_pci_device *pci)
{
	struct xe_device *device;
	int error;

	/* A function the driver holds no state for has nothing to lose. */
	device = drv_pci_device_driver_data(pci);
	if (device == NULL)
		return 0;

	/* Puts the device to sleep, or refuses with the device as it was. */
	error = drv_xe_device_suspend(device);
	if (error != 0)
		return error;

	/* Succeeded: the hardware may lose its power. */
	return 0;
}

/* Resumes the device after S0 idle: the steps are pm.c's. */
static int
xe_resume(
	struct drv_pci_device *pci)
{
	struct xe_device *device;
	int error;

	/* A function the driver holds no state for has nothing to restore. */
	device = drv_pci_device_driver_data(pci);
	if (device == NULL)
		return 0;

	/* Wakes the device; every step is tried and the first failure reported. */
	error = drv_xe_device_resume(device);
	if (error != 0)
		return error;

	/* Succeeded: the device works again. */
	return 0;
}

/* Puts the device to sleep for the runtime power management: pm.c's runtime suspend. */
static int
xe_rpm_suspend(
	void *context)
{
	struct xe_device *device;

	device = context;

	return drv_xe_device_runtime_suspend(device);
}

/* Wakes the device for the runtime power management: pm.c's runtime resume. */
static int
xe_rpm_resume(
	void *context)
{
	struct xe_device *device;

	device = context;

	return drv_xe_device_runtime_resume(device);
}
