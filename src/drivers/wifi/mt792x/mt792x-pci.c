/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x PCI attach, power ownership and reset.
 *
 * Declared in mt792x-hw.h and pci-mt792x.h.
 *
 * Attaching a function maps BAR0, takes the chip from its firmware, reads
 * which chip it is, logs that, resets the Wi-Fi subsystem, takes one
 * interrupt and gives the chip back to its firmware.  It never loads
 * firmware and never publishes a network device; a later stage does both.
 * The controllers of the attached functions are kept in a small registry so
 * the publication step can find them.
 *
 * A chip that sleeps (firmware owned) is not reachable, so every path that
 * resets it takes it first.  The reset leaves the chip as it is after power
 * up: interrupts masked and no DMA.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/wifi/mt792x/pci-mt792x.h>

#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/net/net-device.h>

#include "mt792x-hw.h"
#include "mt792x-regs.h"

/* The PCI command register's offset and the bits the driver needs on. */
#define MT792X_PCI_COMMAND 0x04U
#define MT792X_PCI_COMMAND_MEMORY 0x0002U
#define MT792X_PCI_COMMAND_MASTER 0x0004U

/* How many times an own request is repeated before the chip is given up. */
#define MT792X_OWN_TRIES 10U

/* How long the chip may take to settle after one own request, in us. */
#define MT792X_OWN_SYNC_TIMEOUT_US 50000U

/* The wait after a driver-own request, for a link in a low-power state. */
#define MT792X_OWN_LINK_WAIT_US 2000U

/* How long the firmware may take to hand over the connac2 top register. */
#define MT792X_TOP_OWN_TIMEOUT_US 500000U

/* How long the subsystem reset is held, and how long its start may take. */
#define MT792X_WFSYS_HOLD_US 50000U
#define MT792X_WFSYS_INIT_TIMEOUT_US 500000U

/* The PCIe MAC interrupt enable value that lets every cause through. */
#define MT792X_PCIE_MAC_INT_ALL 0x000000ffU

/* How often releasing the interrupt is retried, and the wait between. */
#define MT792X_IRQ_RELEASE_TRIES 10U
#define MT792X_IRQ_RELEASE_WAIT_US 10000U

/* The longest PCI address text, "SSSS:BB:DD.F" and its NUL. */
#define MT792X_PCI_NAME_MAX 16U

static int pci_match(struct drv_pci_device *device, const struct drv_pci_id *identity);
static int pci_attach(struct drv_pci_device *device, const struct drv_pci_id *identity);
static int pci_detach(struct drv_pci_device *device, unsigned flags);
static void pci_shutdown(struct drv_pci_device *device);
static int pci_suspend(struct drv_pci_device *device);
static int pci_resume(struct drv_pci_device *device);

/*
 * The identities the driver asks the PCI core to offer: every function of
 * the two vendors.  pci_match() then keeps only the device numbers of the
 * device table, so the table stays the one list of chips.
 */
static const struct drv_pci_id mt792x_pci_ids[] = {
	/* vendor, device, subvendor, subdevice, class, class mask, data */
	{ MT792X_PCI_VENDOR_MEDIATEK, DRV_PCI_ANY_ID, DRV_PCI_ANY_ID, DRV_PCI_ANY_ID, 0U, 0U, 0U },
	{ MT792X_PCI_VENDOR_SECOND, DRV_PCI_ANY_ID, DRV_PCI_ANY_ID, DRV_PCI_ANY_ID, 0U, 0U, 0U }
};

/*
 * The PCI driver of the MT792x adapters.
 *
 * The PCI core keeps a pointer to it from the registration until the
 * kernel stops, so it lives for the whole run.
 */
static struct drv_pci_driver mt792x_pci_driver = {
	"mt792x",
	mt792x_pci_ids,
	sizeof(mt792x_pci_ids) / sizeof(mt792x_pci_ids[0]),
	pci_match,
	pci_attach,
	pci_detach,
	pci_shutdown,
	pci_suspend,
	pci_resume,
	{ 0U, 0U, 0U, 0U }
};

/*
 * The attached controllers, in no order; an empty slot is NULL.
 *
 * Attach fills a slot, detach empties it, and the publication step walks
 * the table.  registry_lock protects the slots, and registry_ready says
 * whether the driver was registered (the lock is set up) at all.
 */
static struct mt792x_controller *registry_controllers[MT792X_CONTROLLER_MAX];
static struct spinlock registry_lock;
static int registry_ready;

static int pci_irq(void *argument);
static void pci_name(const struct mt792x_controller *controller, char *buffer, size_t capacity);
static int registry_add(struct mt792x_controller *controller);
static void registry_remove(struct mt792x_controller *controller);
static struct mt792x_controller *controller_find(struct drv_pci_device *device);
static int controller_make(struct drv_pci_device *device, const struct mt792x_device *pci_row, struct mt792x_controller **result);
static void controller_free(struct mt792x_controller *controller);
static int pci_bar_acquire(struct mt792x_controller *controller);
static int pci_bar_restore(struct mt792x_controller *controller);
static int pci_bar_release(struct mt792x_controller *controller);
static int pci_chip_identify(struct mt792x_controller *controller);
static int pci_irq_acquire(struct mt792x_controller *controller);
static int pci_irq_release(struct mt792x_controller *controller);
static int pci_device_stop(struct mt792x_controller *controller);
static void pci_attach_fail(struct mt792x_controller *controller, const char *stage, int error);
static int own_wait(struct mt792x_controller *controller, uint32_t request, uint32_t value);

/*
 * Registers the PCI driver.
 *
 * The registry is set up on the first call; a second call registers
 * nothing new and reports the PCI core's answer again.
 */
int
drv_pci_mt792x_driver_register(void)
{
	size_t i;
	int error;

	/* Sets the registry up once. */
	if (registry_ready == 0) {
		spin_init(&registry_lock, LOCK_RANK_DEVICE, "MT792x registry");
		for (i = 0; i < MT792X_CONTROLLER_MAX; i++)
			registry_controllers[i] = NULL;
		registry_ready = 1;
	}

	/* Offers the driver to the PCI core. */
	error = drv_pci_driver_register(&mt792x_pci_driver);
	if (error != 0)
		return error;

	/* Succeeded: functions of the family now probe this driver. */
	return 0;
}

/*
 * Publishes the attached adapters as network devices.
 *
 * Attach is as far as this stage goes, so there is nothing to publish yet.
 */
void
drv_pci_mt792x_devices_ready(void)
{
}

/*
 * Takes the chip from the firmware.
 *
 * The own request is repeated until the chip's sync bit clears; connac2
 * then also takes the top low-power register from the firmware.
 */
int
drv_mt792x_driver_own(
	struct mt792x_controller *controller)
{
	int error;

	/* Asks the host own register to hand the chip over. */
	error = own_wait(controller, MT792X_HOST_OWN_CLEAR_OWN, 0U);
	if (error != 0) {
		kern_logf("mt792x: driver own failed error=%d\n", error);
		return error;
	}

	/* Only connac2 has the top register to take as well. */
	if (controller->row->gen != MT792X_GEN_CONNAC2)
		return 0;

	/* Asks the top low-power register for driver ownership. */
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_TOP_HOST_LPCR,
				MT792X_TOP_HOST_LPCR_DRIVER_OWN);

	/* Waits for the firmware to let go of it. */
	error = drv_mt792x_mmio_poll(&controller->mmio, MT792X_REG_TOP_HOST_LPCR,
				     MT792X_TOP_HOST_LPCR_FIRMWARE_OWN, 0U,
				     MT792X_TOP_OWN_TIMEOUT_US);
	if (error != 0) {
		kern_logf("mt792x: top driver own failed error=%d\n", error);
		return error;
	}

	/* Succeeded: the chip answers the host. */
	return 0;
}

/*
 * Gives the chip back to the firmware.
 *
 * The request is repeated until the chip reports that it settled.
 */
int
drv_mt792x_firmware_own(
	struct mt792x_controller *controller)
{
	int error;

	/* Asks the host own register to hand the chip back. */
	error = own_wait(controller, MT792X_HOST_OWN_SET_OWN, MT792X_HOST_OWN_SYNC);
	if (error != 0) {
		kern_logf("mt792x: firmware own failed error=%d\n", error);
		return error;
	}

	/* Succeeded: the firmware owns the chip. */
	return 0;
}

/*
 * Resets the Wi-Fi subsystem by the row's reset kind.
 *
 * The reset line is held low for a while and released, and the chip then
 * reports that the subsystem initialized.  The cached L1 window selection
 * is forgotten because the remap register may not survive the reset.
 */
int
drv_mt792x_wfsys_reset(
	struct mt792x_controller *controller)
{
	const struct mt792x_device *row;
	unsigned long enabled;
	int error;

	/* Refuses a controller without a chip row. */
	row = controller->row;
	if (row == NULL)
		return EINVAL;

	/* The combined infrastructure reset is not built. */
	if (row->reset_kind != MT792X_RESET_WFSYS)
		return ENOTSUP;
	if (row->wfsys_reset_register == 0U)
		return EINVAL;

	/* Holds the subsystem in reset. */
	drv_mt792x_mmio_rmw32(&controller->mmio, row->wfsys_reset_register,
			      MT792X_WFSYS_RESET_ASSERT_N, 0U);

	/* Gives the subsystem time to settle in reset. */
	kern_usleep_range(MT792X_WFSYS_HOLD_US, MT792X_WFSYS_HOLD_US + MT792X_WFSYS_HOLD_US / 4U);

	/* Releases the reset. */
	drv_mt792x_mmio_rmw32(&controller->mmio, row->wfsys_reset_register,
			      0U, MT792X_WFSYS_RESET_ASSERT_N);

	/* Waits for the subsystem to report that it initialized. */
	error = drv_mt792x_mmio_poll(&controller->mmio, row->wfsys_reset_register,
				     MT792X_WFSYS_INIT_DONE, MT792X_WFSYS_INIT_DONE,
				     MT792X_WFSYS_INIT_TIMEOUT_US);

	/* Forgets the L1 window the chip may no longer have selected. */
	enabled = spin_lock_irqsave(&controller->mmio.lock);

	controller->mmio.l1_valid = 0U;
	controller->mmio.l2_valid = 0U;

	spin_unlock_irqrestore(&controller->mmio.lock, enabled);

	/* Reports that the subsystem did not start. */
	if (error != 0)
		return error;

	/* Succeeded: the subsystem is freshly reset. */
	return 0;
}

/* Keeps only the device numbers of the device table. */
static int
pci_match(
	struct drv_pci_device *device,
	const struct drv_pci_id *identity)
{
	const struct mt792x_device *row;
	uint16_t product;
	uint16_t vendor;

	/* The offered identity is only a vendor filter. */
	(void)identity;

	/* Looks the function's numbers up in the device table. */
	vendor = drv_pci_device_vendor(device);
	product = drv_pci_device_product(device);
	row = drv_mt792x_devices_lookup_pci(vendor, product);
	if (row == NULL)
		return DRV_PCI_MATCH_NONE;

	/* Succeeded: the function is a chip of the family. */
	return DRV_PCI_MATCH_EXACT;
}

/*
 * Attaches one function: maps it, identifies the chip, resets it and takes
 * its interrupt, leaving the chip with its firmware.
 */
static int
pci_attach(
	struct drv_pci_device *device,
	const struct drv_pci_id *identity)
{
	const struct mt792x_device *pci_row;
	struct mt792x_controller *controller;
	const char *stage;
	void *driver_data;
	uint16_t product;
	uint16_t vendor;
	int cleanup_error;
	int error;

	/* The offered identity is only a vendor filter. */
	(void)identity;

	/* Refuses a function that is not a chip of the table. */
	vendor = drv_pci_device_vendor(device);
	product = drv_pci_device_product(device);
	pci_row = drv_mt792x_devices_lookup_pci(vendor, product);
	if (pci_row == NULL)
		return ENODEV;

	/* Refuses a function another driver holds. */
	driver_data = drv_pci_device_driver_data(device);
	if (driver_data != NULL)
		return EBUSY;

	/* Makes the controller. */
	error = controller_make(device, pci_row, &controller);
	if (error != 0)
		return error;

	/* Claims and maps BAR0 and turns the function on. */
	stage = "bar";
	error = pci_bar_acquire(controller);

	/* Binds the register access to the mapping. */
	if (error == 0) {
		stage = "mmio";
		error = drv_mt792x_mmio_init(&controller->mmio, controller->bar.address,
					     controller->bar.size, pci_row->remap);
	}

	/* The chip starts with its firmware, so first take it for the host. */
	if (error == 0) {
		stage = "firmware own";
		error = drv_mt792x_firmware_own(controller);
	}
	if (error == 0) {
		stage = "driver own";
		error = drv_mt792x_driver_own(controller);
	}

	/* Reads which chip this is and logs it. */
	if (error == 0) {
		stage = "chip";
		error = pci_chip_identify(controller);
	}

	/* Puts the chip in a known state. */
	if (error == 0) {
		stage = "reset";
		error = drv_mt792x_wfsys_reset(controller);
	}

	/* Masks the host interrupts and lets the PCIe MAC raise them. */
	if (error == 0) {
		drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_ENABLE, 0U);
		drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_PCIE_MAC_INT_ENABLE,
					MT792X_PCIE_MAC_INT_ALL);

		stage = "interrupt";
		error = pci_irq_acquire(controller);
	}

	/* Keeps the link out of the L0s state, which the chip does not survive. */
	if (error == 0) {
		drv_mt792x_mmio_rmw32(&controller->mmio, MT792X_REG_PCIE_MAC_PM,
				      0U, MT792X_PCIE_L0S_DISABLE);

		stage = "firmware own";
		error = drv_mt792x_firmware_own(controller);
	}

	/* Makes the queue that later stages put their reports in. */
	if (error == 0) {
		stage = "reports";
		controller->reports = kern_malloc(sizeof(*controller->reports));
		if (controller->reports == NULL) {
			error = ENOMEM;
		} else {
			error = drv_mt792x_report_init(controller->reports);
		}
	}

	/* Lists the controller and binds it to the function. */
	if (error == 0) {
		stage = "registry";
		error = registry_add(controller);
	}
	if (error == 0) {
		error = drv_pci_device_set_driver_data(device, controller);
		if (error == 0) {
			controller->driver_data_set = 1U;
		} else {
			registry_remove(controller);
		}
	}

	/* Succeeded: the controller is attached and waits to be published. */
	if (error == 0) {
		controller->state = MT792X_STATE_ATTACHED;
		return 0;
	}

	/* Undoes what was done, in the reverse order. */
	pci_attach_fail(controller, stage, error);

	/* A failed unwind leaves the controller held, so nothing is freed. */
	cleanup_error = pci_irq_release(controller);
	if (cleanup_error == 0)
		cleanup_error = pci_bar_release(controller);
	if (cleanup_error == 0)
		controller_free(controller);

	/* Reports why the function was not attached. */
	return error;
}

/*
 * Detaches one function: only a controller that is not open, with its
 * interrupt released, the chip reset and the BAR returned.
 */
static int
pci_detach(
	struct drv_pci_device *device,
	unsigned flags)
{
	struct mt792x_controller *controller;
	char name[MT792X_PCI_NAME_MAX];
	int error;

	/* No detach flag changes the order. */
	(void)flags;

	/* Finds the controller of the function. */
	controller = controller_find(device);
	if (controller == NULL)
		return ENODEV;

	/* Takes the lifecycle lock for the whole detach. */
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a controller that is open or recovering. */
	if (controller->state != MT792X_STATE_ATTACHED &&
	    controller->state != MT792X_STATE_PUBLISHED) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Takes the interrupt away. */
	error = pci_irq_release(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Resets the chip; a chip that does not answer is still let go. */
	error = pci_device_stop(controller);
	if (error != 0) {
		pci_name(controller, name, sizeof(name));
		kern_logf("mt792x: pci %s reset at detach failed error=%d\n", name, error);
	}

	/* Returns the BAR; a failure keeps the controller for another try. */
	error = pci_bar_release(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Forgets the controller. */
	registry_remove(controller);
	if (controller->driver_data_set != 0U) {
		(void)drv_pci_device_set_driver_data(device, NULL);
		controller->driver_data_set = 0U;
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Frees what the controller held. */
	controller_free(controller);

	/* Succeeded: the function is released. */
	return 0;
}

/*
 * Stops the chip for a restart or power off: interrupts masked and the
 * subsystem reset, so it raises no more DMA.
 */
static void
pci_shutdown(
	struct drv_pci_device *device)
{
	struct mt792x_controller *controller;
	char name[MT792X_PCI_NAME_MAX];
	int acquired;
	int error;

	/* Finds the controller of the function. */
	controller = controller_find(device);
	if (controller == NULL)
		return;

	/* Never sleeps for the lock: the system is going down anyway. */
	acquired = mutex_trylock(&controller->lifecycle_lock);

	/* Resets the chip. */
	error = pci_device_stop(controller);
	if (error != 0) {
		pci_name(controller, name, sizeof(name));
		kern_logf("mt792x: pci %s reset at shutdown failed error=%d\n", name, error);
	}

	/* Keeps the chip from mastering the bus while the system goes down. */
	(void)drv_pci_device_set_bus_master(device, false);

	/* Gives the lock back when it was taken. */
	if (acquired != 0)
		mutex_unlock(&controller->lifecycle_lock);
}

/*
 * Prepares for suspend: refuses an open adapter, otherwise stops the chip.
 */
static int
pci_suspend(
	struct drv_pci_device *device)
{
	struct mt792x_controller *controller;
	int error;

	/* Finds the controller of the function. */
	controller = controller_find(device);
	if (controller == NULL)
		return 0;

	mutex_lock(&controller->lifecycle_lock);

	/* Refuses to suspend an adapter whose firmware runs. */
	if (controller->state >= MT792X_STATE_STARTING) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Stops the chip; the next open starts it again. */
	error = pci_device_stop(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a chip that did not reset. */
	if (error != 0)
		return error;

	/* Succeeded: nothing of the chip is running. */
	return 0;
}

/* Resumes: nothing is running, so the next open starts the chip. */
static int
pci_resume(
	struct drv_pci_device *device)
{
	/* The chip is started by the next open. */
	(void)device;

	/* Succeeded. */
	return 0;
}

/*
 * Handles the adapter's interrupt.
 *
 * It masks the chip's host interrupts, latches the interrupt for the poll
 * and asks for the poll.  A shared line is answered only when the status
 * register shows a cause or an earlier interrupt is still latched; a
 * message-signalled interrupt is always the adapter's.
 */
static int
pci_irq(
	void *argument)
{
	struct mt792x_controller *controller;
	struct net_device *net_device;
	unsigned long enabled;
	uint32_t status;
	int ours;

	/* An interrupt without a controller is not ours. */
	controller = argument;
	if (controller == NULL)
		return 0;

	/* Reads the cause before the lock, as the register access takes its own. */
	status = drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_HOST_INT_STATUS);

	/* Decides whether the interrupt is the adapter's and latches it. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);

	ours = 1;
	if (controller->irq.type != DRV_PCI_IRQ_MSI) {
		if (status == 0U && controller->irq_latched == 0U)
			ours = 0;
	}

	net_device = NULL;
	if (ours != 0) {
		controller->irq_latched = 1U;
		net_device = controller->net_device;
	}

	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Another device's interrupt on a shared line. */
	if (ours == 0)
		return 0;

	/* Stops further host interrupts until the poll has served this one. */
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_ENABLE, 0U);

	/* Asks for the poll, when the adapter is published. */
	if (net_device != NULL)
		net_device_schedule_poll(net_device);

	/* The interrupt was the adapter's. */
	return 1;
}

/* Writes the controller's PCI address as "SSSS:BB:DD.F". */
static void
pci_name(
	const struct mt792x_controller *controller,
	char *buffer,
	size_t capacity)
{
	/* Formats the address. */
	kern_snprintf(buffer, capacity, "%04x:%02x:%02x.%x",
		      (unsigned)controller->identity.segment,
		      (unsigned)controller->identity.bus,
		      (unsigned)controller->identity.device,
		      (unsigned)controller->identity.function);
}

/* Lists a controller; ENOSPC when the registry is full. */
static int
registry_add(
	struct mt792x_controller *controller)
{
	unsigned long enabled;
	size_t i;
	int error;

	/* Takes a free slot. */
	error = ENOSPC;
	enabled = spin_lock_irqsave(&registry_lock);

	for (i = 0; i < MT792X_CONTROLLER_MAX; i++) {
		if (registry_controllers[i] == NULL) {
			registry_controllers[i] = controller;
			controller->registered = 1U;
			error = 0;
			break;
		}
	}

	spin_unlock_irqrestore(&registry_lock, enabled);

	/* Reports a full registry. */
	if (error != 0)
		return error;

	/* Succeeded: the controller is listed. */
	return 0;
}

/* Removes a controller from the registry if it is listed. */
static void
registry_remove(
	struct mt792x_controller *controller)
{
	unsigned long enabled;
	size_t i;

	/* Empties the controller's slot. */
	enabled = spin_lock_irqsave(&registry_lock);

	for (i = 0; i < MT792X_CONTROLLER_MAX; i++) {
		if (registry_controllers[i] == controller)
			registry_controllers[i] = NULL;
	}
	controller->registered = 0U;

	spin_unlock_irqrestore(&registry_lock, enabled);
}

/* Finds the controller bound to a PCI function, or NULL. */
static struct mt792x_controller *
controller_find(
	struct drv_pci_device *device)
{
	struct mt792x_controller *controller;
	void *driver_data;

	/* Reads what attach stored in the function. */
	driver_data = drv_pci_device_driver_data(device);
	if (driver_data == NULL)
		return NULL;

	/* Checks that the controller belongs to this function. */
	controller = driver_data;
	if (controller->pci != device)
		return NULL;

	/* Succeeded: the function's controller. */
	return controller;
}

/*
 * Allocates a cleared controller and records which function it is for.
 *
 * The locks are ready on return; nothing of the hardware is touched.
 */
static int
controller_make(
	struct drv_pci_device *device,
	const struct mt792x_device *pci_row,
	struct mt792x_controller **result)
{
	struct mt792x_controller *controller;
	struct drv_pci_address address;
	int error;

	/* Allocates the controller. */
	controller = kern_malloc(sizeof(*controller));
	if (controller == NULL)
		return ENOMEM;
	kern_memset(controller, 0, sizeof(*controller));

	/* Records the function and the row its device number names. */
	controller->pci = device;
	controller->pci_row = pci_row;
	controller->row = pci_row;
	controller->state = MT792X_STATE_ATTACHED;

	/* Prepares the locks. */
	error = mutex_init(&controller->lifecycle_lock, LOCK_RANK_DEVICE, "MT792x lifecycle");
	if (error != 0) {
		kern_free(controller);
		return error;
	}
	spin_init(&controller->interrupt_lock, LOCK_RANK_DEVICE, "MT792x interrupt");

	/* Records what the log line names the function by. */
	drv_pci_device_address(device, &address);
	controller->identity.segment = address.segment;
	controller->identity.bus = address.bus;
	controller->identity.device = address.device;
	controller->identity.function = address.function;
	controller->identity.revision = drv_pci_device_revision(device);
	controller->identity.vendor_id = drv_pci_device_vendor(device);
	controller->identity.device_id = drv_pci_device_product(device);
	controller->identity.subvendor_id = drv_pci_device_subvendor(device);
	controller->identity.subdevice_id = drv_pci_device_subproduct(device);

	/* Succeeded: the controller is made. */
	*result = controller;
	return 0;
}

/* Frees a controller and its report queue. */
static void
controller_free(
	struct mt792x_controller *controller)
{
	/* Frees the report queue, which attach may not have made. */
	if (controller->reports != NULL)
		kern_free(controller->reports);

	/* Frees the controller. */
	kern_free(controller);
}

/*
 * Claims BAR0, maps it uncached and turns memory decode and bus mastering
 * on.
 *
 * The enable state and the BAR's address are kept so the release can give
 * both back; the host's mapper may move the BAR while it maps it.
 */
static int
pci_bar_acquire(
	struct mt792x_controller *controller)
{
	const struct mt792x_remap_layout *layout;
	struct drv_pci_bar bar;
	char name[MT792X_PCI_NAME_MAX];
	uint16_t command;
	int error;

	layout = controller->pci_row->remap;

	/* Claims BAR0. */
	error = drv_pci_device_claim_bar(controller->pci, 0U);
	if (error != 0)
		return error;
	controller->bar_claimed = 1U;

	/* Reads BAR0. */
	error = drv_pci_device_bar(controller->pci, 0U, &bar);
	if (error != 0)
		return error;

	/* Refuses a BAR that is not memory or that is too small for the registers. */
	if ((bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64) ||
	    bar.size < layout->bar_size) {
		pci_name(controller, name, sizeof(name));
		kern_logf("mt792x: pci %s BAR0 refused type=%u size=%08x:%08x minimum=%08x\n",
			  name, (unsigned)bar.type, (unsigned)(bar.size >> 32),
			  (unsigned)bar.size, (unsigned)layout->bar_size);
		return EINVAL;
	}
	controller->original_bar = bar;

	/* Saves the enable state for the release. */
	error = drv_pci_device_save_enable_state(controller->pci, &controller->enable_state);
	if (error != 0)
		return error;
	controller->state_saved = 1U;

	/* Turns bus mastering off; the host's mapper may move the BAR from here on. */
	error = drv_pci_device_set_bus_master(controller->pci, false);
	if (error != 0)
		return error;
	controller->bar_moved = 1U;

	/* Maps BAR0 uncached. */
	error = drv_pci_device_map_bar(controller->pci, 0U,
				       DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
				       &controller->bar);
	if (error != 0)
		return error;
	controller->bar_mapped = 1U;

	/* Refuses a mapping that is missing or too small. */
	if (controller->bar.address == NULL)
		return EIO;
	if (controller->bar.size < layout->bar_size)
		return EIO;

	/* Turns memory decode on, then bus mastering for the interrupt writes. */
	error = drv_pci_device_enable_memory(controller->pci);
	if (error != 0)
		return error;
	error = drv_pci_device_set_bus_master(controller->pci, true);
	if (error != 0)
		return error;

	/* Reads the command register back to see that both bits took. */
	error = drv_pci_device_config_read16(controller->pci, MT792X_PCI_COMMAND, &command);
	if (error != 0)
		return error;
	if ((command & MT792X_PCI_COMMAND_MEMORY) == 0U)
		return EIO;
	if ((command & MT792X_PCI_COMMAND_MASTER) == 0U)
		return EIO;

	/* Succeeded: the registers are mapped and the function is on. */
	return 0;
}

/* Gives BAR0 its original address back if the mapper moved it. */
static int
pci_bar_restore(
	struct mt792x_controller *controller)
{
	struct drv_pci_bar current;
	int error;

	/* Nothing to restore when the BAR cannot have moved. */
	if (controller->bar_moved == 0U)
		return 0;

	/* Reads where the BAR is now. */
	error = drv_pci_device_bar(controller->pci, 0U, &current);
	if (error != 0)
		return error;

	/* Assigns the original address back to a moved BAR. */
	if (current.bus_address != controller->original_bar.bus_address) {
		error = drv_pci_device_assign_bar(controller->pci, 0U,
						  controller->original_bar.bus_address);
		if (error != 0)
			return error;
	}

	/* Succeeded: the BAR is where it was. */
	controller->bar_moved = 0U;
	return 0;
}

/*
 * Returns BAR0 and the function's enable state in the reverse order of
 * pci_bar_acquire().
 *
 * It can be repeated: what was returned is not returned twice, and a
 * failure leaves the rest for the next try.
 */
static int
pci_bar_release(
	struct mt792x_controller *controller)
{
	int error;

	/* The chip must not master the bus while its BAR is given back. */
	if (controller->bar_mapped != 0U || controller->state_saved != 0U)
		(void)drv_pci_device_set_bus_master(controller->pci, false);

	/* Unmaps BAR0. */
	if (controller->bar_mapped != 0U) {
		drv_pci_device_unmap_bar(controller->pci, &controller->bar);
		controller->bar_mapped = 0U;
	}

	/* Puts the BAR back where it was. */
	error = pci_bar_restore(controller);
	if (error != 0)
		return error;

	/* Restores the enable bits the function had. */
	if (controller->state_saved != 0U) {
		error = drv_pci_device_restore_enable_state(controller->pci,
							    &controller->enable_state);
		if (error != 0)
			return error;
		controller->state_saved = 0U;
	}

	/* Releases the claim on BAR0. */
	if (controller->bar_claimed != 0U) {
		drv_pci_device_release_bar(controller->pci, 0U);
		controller->bar_claimed = 0U;
	}

	/* Succeeded: the function is as attach found it. */
	return 0;
}

/*
 * Reads which chip is present, chooses its row and logs it.
 *
 * The chip number register wins over the PCI number.  A chip that is in no
 * row, or whose row is not enabled, is refused with a line that says so.
 */
static int
pci_chip_identify(
	struct mt792x_controller *controller)
{
	const struct mt792x_device *row;
	char name[MT792X_PCI_NAME_MAX];
	char text[MT792X_DESCRIBE_MAX];
	int error;
	int mismatch;

	/* Reads the chip number and revision. */
	controller->identity.chip_id_register =
		drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_CHIP_ID);
	controller->identity.hw_revision_register =
		drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_HW_REVISION);

	/* The bound option only matters for the number the MT7920 shares. */
	controller->identity.hw_bound_register = 0U;
	if ((controller->identity.chip_id_register & 0xffffU) == 0x7961U) {
		controller->identity.hw_bound_register =
			drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_HW_BOUND);
	}

	/* Chooses the row of the chip that is really there. */
	pci_name(controller, name, sizeof(name));
	error = drv_mt792x_devices_resolve_chip(controller->pci_row,
						controller->identity.chip_id_register,
						controller->identity.hw_bound_register,
						&row, &mismatch);
	if (error == ENODEV) {
		kern_logf("mt792x: pci %s chip 0x%04x not supported\n", name,
			  (unsigned)(controller->identity.chip_id_register & 0xffffU));
		return ENODEV;
	}
	if (error != 0)
		return error;

	/* Refuses a chip whose stage is not brought up. */
	if (row->enabled == 0U) {
		kern_logf("mt792x: pci %s family %s not enabled\n", name, row->name);
		return ENODEV;
	}

	/* The chip's row is the one the rest of the driver reads. */
	controller->row = row;

	/* The remap rules follow the chip's row when it differs from the PCI row. */
	if (row->remap != controller->pci_row->remap) {
		error = drv_mt792x_mmio_init(&controller->mmio, controller->bar.address,
					     controller->bar.size, row->remap);
		if (error != 0)
			return error;
	}

	/* Logs which chip this is. */
	error = drv_mt792x_devices_describe(row, &controller->identity, controller->pci_row,
					    mismatch, text, sizeof(text));
	if (error != 0)
		return error;
	kern_logf("mt792x: %s\n", text);

	/* Succeeded: the chip is known and its row is in use. */
	return 0;
}

/*
 * Takes one interrupt (message-signalled when the function has it, the
 * pin otherwise) and puts the handler on it.
 */
static int
pci_irq_acquire(
	struct mt792x_controller *controller)
{
	char name[MT792X_PCI_NAME_MAX];
	unsigned count;
	int error;

	/* Allocates exactly one vector. */
	count = 0U;
	error = drv_pci_device_allocate_irqs(controller->pci,
					     DRV_PCI_IRQ_ALLOW_MSI | DRV_PCI_IRQ_ALLOW_INTX,
					     1U, 1U, &controller->irq, &count);
	if (count != 0U)
		controller->irq_allocated = 1U;
	if (error != 0)
		return error;
	if (count != 1U)
		return EIO;

	/* Puts the handler on the vector. */
	error = drv_pci_device_establish_irq(controller->pci, &controller->irq, pci_irq,
					     controller, "mt792x", &controller->irq_cookie);
	if (error != 0)
		return error;
	controller->irq_established = 1U;

	/* Logs the kind of interrupt, which the first test reads. */
	pci_name(controller, name, sizeof(name));
	if (controller->irq.type == DRV_PCI_IRQ_MSI)
		kern_logf("mt792x: pci %s interrupt msi\n", name);
	else
		kern_logf("mt792x: pci %s interrupt intx\n", name);

	/* Succeeded: interrupts reach the handler once the chip raises them. */
	return 0;
}

/*
 * Takes the handler off the vector and frees the vector.
 *
 * A handler still running makes the removal busy; it is tried again a few
 * times.  It can be repeated.
 */
static int
pci_irq_release(
	struct mt792x_controller *controller)
{
	unsigned tries;
	int error;

	/* Removes the handler. */
	if (controller->irq_established != 0U) {
		error = EBUSY;
		for (tries = 0U; tries < MT792X_IRQ_RELEASE_TRIES; tries++) {
			error = drv_pci_device_disestablish_irq_checked(controller->pci,
									controller->irq_cookie);
			if (error != EBUSY)
				break;

			/* Lets the running handler finish. */
			kern_usleep_range(MT792X_IRQ_RELEASE_WAIT_US,
					  MT792X_IRQ_RELEASE_WAIT_US * 2U);
		}
		if (error != 0)
			return error;
		controller->irq_cookie = NULL;
		controller->irq_established = 0U;
	}

	/* Frees the vector. */
	if (controller->irq_allocated != 0U) {
		drv_pci_device_free_irqs(controller->pci, &controller->irq, 1U);
		controller->irq_allocated = 0U;
	}

	/* Succeeded: no interrupt reaches the controller. */
	return 0;
}

/*
 * Stops the chip: takes it for the host so it answers, masks its host
 * interrupts and resets the Wi-Fi subsystem.
 *
 * A chip that does not give itself to the host is reset all the same.
 */
static int
pci_device_stop(
	struct mt792x_controller *controller)
{
	int error;

	/* A sleeping chip does not take the reset, so wake it first. */
	error = drv_mt792x_driver_own(controller);
	if (error != 0)
		kern_logf("mt792x: stop continues after driver own error=%d\n", error);

	/* Masks the host interrupts. */
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_ENABLE, 0U);

	/* Resets the subsystem. */
	error = drv_mt792x_wfsys_reset(controller);
	if (error != 0)
		return error;

	/* Succeeded: the chip is quiet. */
	return 0;
}

/* Logs why an attach failed and where. */
static void
pci_attach_fail(
	struct mt792x_controller *controller,
	const char *stage,
	int error)
{
	char name[MT792X_PCI_NAME_MAX];

	/* Names the function, the stage and the error. */
	pci_name(controller, name, sizeof(name));
	kern_logf("mt792x: pci %s attach failed at %s error=%d\n", name, stage, error);
}

/*
 * Writes one own request and waits for the chip to settle, repeating the
 * request up to the limit.
 *
 * value is what the sync bit must read after the request.
 */
static int
own_wait(
	struct mt792x_controller *controller,
	uint32_t request,
	uint32_t value)
{
	unsigned tries;
	int error;

	/* Repeats the request until the chip settles. */
	error = ETIMEDOUT;
	for (tries = 0U; tries < MT792X_OWN_TRIES; tries++) {
		/* Asks the chip. */
		drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_OWN_CTRL, request);

		/* A request to take the chip waits out a link in a low-power state. */
		if (request == MT792X_HOST_OWN_CLEAR_OWN)
			kern_usleep_range(MT792X_OWN_LINK_WAIT_US, MT792X_OWN_LINK_WAIT_US * 2U);

		/* Waits for the sync bit to say the change settled. */
		error = drv_mt792x_mmio_poll(&controller->mmio, MT792X_REG_HOST_OWN_CTRL,
					     MT792X_HOST_OWN_SYNC, value,
					     MT792X_OWN_SYNC_TIMEOUT_US);
		if (error == 0)
			break;
	}

	/* Reports a chip that never settled. */
	if (error != 0)
		return ETIMEDOUT;

	/* Succeeded: the chip changed owner. */
	return 0;
}
