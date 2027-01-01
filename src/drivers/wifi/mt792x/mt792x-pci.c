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
 *
 * Publishing makes the adapter visible as a network interface.  The
 * adapter's own MAC address is known only to its firmware, so the
 * publication step starts the firmware once, reads the address, stops the
 * chip again and only then registers the interface with that address; an
 * adapter whose firmware does not start is left unpublished.  The firmware
 * is a file on the root file system, which is mounted after the call that
 * asks for publication, so a thread waits for the root (up to 60 s) and
 * then publishes each adapter (mt792x-publish.h); a detach is refused
 * while the thread works on the adapter.  Opening the
 * interface starts the firmware again and tells it about the interface;
 * closing stops the chip.  The poll serves the interrupt: it acknowledges
 * it, services the rings and the firmware's events, runs the watchdogs and
 * delivers the queued reports to the WLAN layer, and asks to run again
 * while anything is outstanding.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/wifi/mt792x/pci-mt792x.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/packet-buf.h>
#include <drivers/kapi/net/wlan.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/vfs.h>
#include <drivers/kapi/net/wlan-link.h>
#include <drivers/kapi/sched-priority.h>

#include "mt792x-cmdbss.h"
#include "mt792x-hw.h"
#include "mt792x-publish.h"
#include "mt792x-regd.h"
#include "mt792x-regs.h"

/* The channels the scan lists: the radar channels too, which are only scanned passively. */
#define MT792X_PCI_REGD_OPTIONS MT792X_REGD_INCLUDE_RADAR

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

/* How long a firmware start (to read the MAC address, or to open) may take, in ms. */
#define MT792X_FIRMWARE_START_MS 30000U

/* The interface's MTU. */
#define MT792X_MTU 1500U

/* How long the WLAN layer may take to finish a detach's close, in ms. */
#define MT792X_DETACH_CLOSE_MS 5000U

/* How often an MCU notice that is not the wake-up cause is logged, in ms. */
#define MT792X_NOTICE_LOG_MS 1000U

/* The largest payload of the commands this file builds. */
#define MT792X_PCI_COMMAND_MAX 256U

/* How many restarts a recovery may make before a scan completes (or the user opens) and the interface is left down. */
#define MT792X_RESTART_MAX 3U

#if CONFIG_MT792X_TEST_FATAL
/*
 * The test fatal: how long after the keys are installed it is raised, how
 * many times per boot, how long the firmware has to report its own assert
 * before the driver latches the fatal itself, and the size of the "assert"
 * chip configuration command.
 */
#define MT792X_TEST_FATAL_DELAY_MS 30000U
#define MT792X_TEST_FATAL_LIMIT 5U
#define MT792X_TEST_FATAL_GRACE_MS 2000U
#define MT792X_TEST_CONFIG_BYTES 328U
#define MT792X_TEST_CONFIG_TEXT_OFFSET 8U
#define MT792X_TEST_CONFIG_COMMAND 0x00caU
#endif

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

/*
 * Whether the publication thread exists (1) or has finished (0).
 *
 * Set under registry_lock when the thread is made and cleared by the thread
 * as its last step, so a second call to devices_ready while it runs does
 * not make another thread.
 */
static int publisher_started;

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
static void pci_publish_one(struct mt792x_controller *controller);
static void pci_publisher_run(void *argument);
static int pci_publisher_root_ready(void *context);
static void pci_publisher_sleep(void *context, unsigned milliseconds);
static void *pci_publisher_claim(void *context);
static void pci_publisher_publish(void *context, void *adapter);
static void pci_publisher_release(void *context, void *adapter);
static void pci_publisher_gave_up(void *context);
static int pci_publish(struct mt792x_controller *controller, const uint8_t address[6]);
static void pci_publish_undo(struct mt792x_controller *controller);
static void pci_scan_profile(struct wlan_scan_profile *profile, int active);
static void pci_scan_profile_activate(struct mt792x_controller *controller);
static void pci_capabilities_register(struct mt792x_controller *controller);
static int pci_address_usable(const uint8_t address[6]);
static void pci_interface_name(const struct mt792x_controller *controller, char *buffer, size_t capacity);
static int pci_teardown_publication(struct mt792x_controller *controller, struct net_device **device);
static int pci_station_close(struct wlan_station *station);
static int pci_net_open(struct net_device *device);
static void pci_net_close(struct net_device *device);
static int pci_net_transmit(struct net_device *device, struct packet_buf *packet);
static unsigned pci_net_poll(struct net_device *device, unsigned budget);
static int pci_net_ioctl(struct net_device *device, unsigned long request, void *argument);
static int pci_open_interface(struct mt792x_controller *controller, uint64_t deadline);
static int pci_command_wait(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const uint8_t *payload, size_t length, uint64_t deadline, int32_t *status_out);
static void pci_acknowledge(struct mt792x_controller *controller);
static void pci_interrupt_open(struct mt792x_controller *controller);
static int pci_restart(void *context);
static void pci_epoch_begin(struct mt792x_controller *controller);
static void pci_restart_give_up(struct mt792x_controller *controller);
static void pci_station_ops_prepare(void);
#if CONFIG_MT792X_TEST_FATAL
static void pci_test_fatal(struct mt792x_controller *controller, uint64_t now);
#endif

/* What the publication thread does for each step; see mt792x-publish.h. */
static const struct mt792x_publish_ops pci_publisher_ops = {
	pci_publisher_root_ready,
	pci_publisher_sleep,
	pci_publisher_claim,
	pci_publisher_publish,
	pci_publisher_release,
	pci_publisher_gave_up
};

/*
 * The radio methods the station is attached with: the driver's own table
 * with the restart method added.  The restart needs the open path of this
 * file (the interface commands, the station open, the interrupts), so it is
 * set here and not in the table of the radio file.
 */
static struct wlan_radio_ops pci_station_ops;
static int pci_station_ops_ready;

/* The network device operations of the adapter's interface. */
static const struct net_device_ops mt792x_net_ops = {
	pci_net_open,
	pci_net_close,
	pci_net_transmit,
	pci_net_poll,
	pci_net_ioctl,
	NULL,
	NULL
};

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
 * Starts the thread that publishes the attached adapters as network
 * devices.
 *
 * Publishing needs the firmware files, which live on the root file system,
 * and this is called before that is mounted.  So the work is handed to a
 * thread that waits for the root and then publishes each adapter that is
 * attached and not yet published; see pci_publish_one().  An adapter that
 * cannot be published stays attached and is logged.  Only one thread runs
 * at a time.
 */
void
drv_pci_mt792x_devices_ready(void)
{
	struct thread *thread;
	unsigned long enabled;
	int started;
	int error;

	/* Nothing is attached when the driver was never registered. */
	if (registry_ready == 0)
		return;

	/* Makes sure only one thread is made. */
	enabled = spin_lock_irqsave(&registry_lock);
	started = publisher_started;
	publisher_started = 1;
	spin_unlock_irqrestore(&registry_lock, enabled);

	if (started != 0)
		return;

	/* Makes the thread; nobody joins it, its end releases it. */
	thread = NULL;
	error = kthread_create(pci_publisher_run, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		enabled = spin_lock_irqsave(&registry_lock);
		publisher_started = 0;
		spin_unlock_irqrestore(&registry_lock, enabled);

		kern_logf("mt792x: publisher not started error=%d\n", error);
		return;
	}

	kern_thread_start_detached(thread);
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

	/*
	 * Keeps the external memory interface of a connac3 chip from sleeping
	 * under the host, before the subsystem is reset.
	 *
	 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
	 * mt7925/pci.c (mt7925_pci_probe: the EMI sleep protection).
	 */
	if (error == 0 && controller->row->gen == MT792X_GEN_CONNAC3) {
		drv_mt792x_mmio_rmw32(&controller->mmio, MT792X_REG_EMI_CTRL,
				      0U, MT792X_EMI_SLEEP_PROTECT);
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
	struct net_device *net_device;
	char name[MT792X_PCI_NAME_MAX];
	unsigned long enabled;
	int busy;
	int error;

	/* No detach flag changes the order. */
	(void)flags;

	/* Finds the controller of the function. */
	controller = controller_find(device);
	if (controller == NULL)
		return ENODEV;

	/* Refuses a controller that is open or recovering. */
	mutex_lock(&controller->lifecycle_lock);
	if (controller->state != MT792X_STATE_ATTACHED &&
	    controller->state != MT792X_STATE_PUBLISHED) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}
	controller->detaching = 1U;
	mutex_unlock(&controller->lifecycle_lock);

	/*
	 * Refuses while the publication thread works on the adapter.  The check
	 * comes after detaching is set, and a claim sees detaching, so no claim
	 * can begin once the check passed.
	 */
	enabled = spin_lock_irqsave(&registry_lock);
	busy = drv_mt792x_publish_busy(&controller->publish);
	spin_unlock_irqrestore(&registry_lock, enabled);
	if (busy != 0) {
		mutex_lock(&controller->lifecycle_lock);
		controller->detaching = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Takes the interface and its station away while the chip is quiet. */
	net_device = NULL;
	error = pci_teardown_publication(controller, &net_device);
	if (error != 0) {
		mutex_lock(&controller->lifecycle_lock);
		controller->detaching = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Takes the lifecycle lock for the rest of the detach. */
	mutex_lock(&controller->lifecycle_lock);

	/* The interface's close may have left the chip needing another look. */
	if (controller->state != MT792X_STATE_ATTACHED &&
	    controller->state != MT792X_STATE_PUBLISHED) {
		controller->detaching = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Takes the interrupt away. */
	error = pci_irq_release(controller);
	if (error != 0) {
		controller->detaching = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Resets the chip; a chip that does not answer is still let go. */
	error = pci_device_stop(controller);
	if (error != 0) {
		pci_name(controller, name, sizeof(name));
		kern_logf("mt792x: pci %s reset at detach failed error=%d\n", name, error);
	} else {
		/* Only a chip known to be quiet no longer reads the ring memory. */
		drv_mt792x_dma_free(controller);
	}

	/* Returns the BAR; a failure keeps the controller for another try. */
	error = pci_bar_release(controller);
	if (error != 0) {
		controller->detaching = 0U;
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

	/* Frees what the controller held, then the interface's shell. */
	controller_free(controller);
	if (net_device != NULL)
		net_device_destroy(net_device);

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
 * Stops the chip: takes it for the host so it answers, then masks its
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

	/* Masks the interrupts, resets the subsystem and forgets the epoch. */
	error = drv_mt792x_device_stop(controller);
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

/*
 * The body of the publication thread: waits for the root file system, then
 * publishes each adapter, and ends.
 *
 * The thread's end releases it; nobody joins it.
 */
static void
pci_publisher_run(
	void *argument)
{
	unsigned long enabled;

	(void)argument;

	/* Waits for the root and publishes the adapters. */
	drv_mt792x_publish_run(&pci_publisher_ops, NULL);

	/* Lets a later call make a thread for adapters that attach after this one. */
	enabled = spin_lock_irqsave(&registry_lock);
	publisher_started = 0;
	spin_unlock_irqrestore(&registry_lock, enabled);
}

/* Tells whether the root file system is mounted. */
static int
pci_publisher_root_ready(
	void *context)
{
	(void)context;

	/* A root that is not there yet is not an error; only the fact is wanted. */
	return kern_root_mounted() != 0 ? 1 : 0;
}

/* Sleeps about the given time; the publication thread may sleep. */
static void
pci_publisher_sleep(
	void *context,
	unsigned milliseconds)
{
	(void)context;

	kern_thread_sleep_until(clock_ticks() + kern_ms_to_ticks(milliseconds));
}

/*
 * Takes the next adapter that is waiting to be published, or NULL.
 *
 * The claim is made under the registry lock, so a detach that checks the
 * claim after it marked the adapter detaching sees every claim that could
 * have been made before.
 */
static void *
pci_publisher_claim(
	void *context)
{
	struct mt792x_controller *controller;
	unsigned long enabled;
	size_t i;

	(void)context;

	enabled = spin_lock_irqsave(&registry_lock);

	for (i = 0; i < MT792X_CONTROLLER_MAX; i++) {
		controller = registry_controllers[i];
		if (controller == NULL)
			continue;

		/* Takes it once, unless it is being detached. */
		if (drv_mt792x_publish_claim(&controller->publish, controller->detaching) != 0) {
			spin_unlock_irqrestore(&registry_lock, enabled);
			return controller;
		}
	}

	spin_unlock_irqrestore(&registry_lock, enabled);

	/* Succeeded: nothing is left to publish. */
	return NULL;
}

/* Publishes one claimed adapter. */
static void
pci_publisher_publish(
	void *context,
	void *adapter)
{
	(void)context;

	pci_publish_one(adapter);
}

/* Gives a claimed adapter back, so a detach may go on. */
static void
pci_publisher_release(
	void *context,
	void *adapter)
{
	struct mt792x_controller *controller;
	unsigned long enabled;

	(void)context;

	controller = adapter;
	enabled = spin_lock_irqsave(&registry_lock);
	drv_mt792x_publish_release(&controller->publish);
	spin_unlock_irqrestore(&registry_lock, enabled);
}

/*
 * Logs each adapter the thread did not get to publish because the root file
 * system did not come.
 *
 * Each is claimed first, so it is neither tried later nor detached while it
 * is named.
 */
static void
pci_publisher_gave_up(
	void *context)
{
	struct mt792x_controller *controller;
	char name[MT792X_PCI_NAME_MAX];

	for (;;) {
		controller = pci_publisher_claim(context);
		if (controller == NULL)
			break;

		pci_name(controller, name, sizeof(name));
		kern_logf("mt792x: pci %s not published, no root file system within %u s\n",
			  name, (unsigned)(MT792X_PUBLISH_ROOT_WAIT_MS / 1000U));

		pci_publisher_release(context, controller);
	}
}

/*
 * Starts one adapter's firmware to learn its MAC address, stops the chip
 * again and publishes the interface with that address.
 *
 * Only an attached adapter that has no interface yet is considered.  An
 * adapter whose firmware does not start, whose stop cannot be confirmed or
 * whose address is unusable is left unpublished and the reason is logged;
 * no made-up address is ever published.  The firmware start takes the
 * lifecycle lock itself, so it runs without it.
 */
static void
pci_publish_one(
	struct mt792x_controller *controller)
{
	char name[MT792X_PCI_NAME_MAX];
	uint8_t address[6];
	uint64_t deadline;
	int have;
	int error;

	pci_name(controller, name, sizeof(name));

	/* Skips an adapter that is not waiting to be published. */
	mutex_lock(&controller->lifecycle_lock);
	if (controller->state != MT792X_STATE_ATTACHED ||
	    controller->net_device != NULL ||
	    controller->detaching != 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return;
	}
	mutex_unlock(&controller->lifecycle_lock);

	/* Starts the firmware, which is what tells the chip's address. */
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_FIRMWARE_START_MS);
	error = drv_mt792x_fwload_run(controller, deadline);
	if (error != 0) {
		kern_logf("mt792x: pci %s not published, firmware start failed error=%d\n",
			  name, error);
		return;
	}

	/* Takes the address, then stops the chip and gives it back to its firmware. */
	mutex_lock(&controller->lifecycle_lock);

	have = controller->nic.has_mac_address;
	kern_memcpy(address, controller->nic.mac_address, sizeof(address));

	error = drv_mt792x_device_stop(controller);
	controller->state = MT792X_STATE_ATTACHED;
	if (error == 0) {
		if (drv_mt792x_firmware_own(controller) != 0)
			kern_logf("mt792x: pci %s firmware own after address read failed\n", name);
	}

	mutex_unlock(&controller->lifecycle_lock);

	if (error != 0) {
		kern_logf("mt792x: pci %s not published, stop after address read failed error=%d\n",
			  name, error);
		return;
	}

	/* Refuses an address the firmware did not give or that cannot be a station's. */
	if (have == 0 || !pci_address_usable(address)) {
		kern_logf("mt792x: pci %s not published, the firmware gave no usable address\n", name);
		return;
	}

	/* Registers the interface. */
	error = pci_publish(controller, address);
	if (error != 0) {
		kern_logf("mt792x: pci %s not published error=%d\n", name, error);
		return;
	}

	/* Succeeded: the interface is visible. */
	pci_interface_name(controller, name, sizeof(name));
	kern_logf("mt792x: %s published\n", name);
}

/* Tells whether an address can be a station's: set, and not a group address. */
static int
pci_address_usable(
	const uint8_t address[6])
{
	size_t i;

	/* A group address is no station's. */
	if ((address[0] & 0x01U) != 0U)
		return 0;

	/* An all-zero address means the chip had none. */
	for (i = 0; i < 6U; i++) {
		if (address[i] != 0U)
			return 1;
	}

	return 0;
}

/* Writes the interface's name, or the PCI function's address when it has none yet. */
static void
pci_interface_name(
	const struct mt792x_controller *controller,
	char *buffer,
	size_t capacity)
{
	/* The interface's own name. */
	if (controller->net_device != NULL && controller->net_device->name[0] != '\0') {
		kern_snprintf(buffer, capacity, "%s", controller->net_device->name);
		return;
	}

	/* The function's address otherwise. */
	pci_name(controller, buffer, capacity);
}

/*
 * Builds the WLAN layer's scan profile: the channels of the world table,
 * all measured by the firmware.  Without active, none is probed; with it,
 * the channels the table allows to be probed are.
 */
static void
pci_scan_profile(
	struct wlan_scan_profile *profile,
	int active)
{
	uint32_t index;

	/* Lists the channels the world table allows. */
	kern_memset(profile, 0, sizeof(*profile));
	if (drv_mt792x_regd_scan_profile(MT792X_PCI_REGD_OPTIONS, profile) != 0) {
		kern_memset(profile, 0, sizeof(*profile));
		return;
	}

	/* Without active, no channel is probed. */
	if (active != 0)
		return;

	for (index = 0U; index < profile->channel_count; index++)
		profile->channels[index].flags &= ~WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED;
}

/*
 * Lets the scan probe the channels the world table allows to be probed.
 *
 * It runs once the radio can scan, while the station is still down; the
 * profile the station was attached with only listens.  A profile the station
 * does not take leaves the scan passive, which still finds the access points.
 * The lifecycle lock is held.
 */
static void
pci_scan_profile_activate(
	struct mt792x_controller *controller)
{
	struct wlan_scan_profile profile;
	char name[MT792X_PCI_NAME_MAX];
	int error;

	/* Builds the profile with the probes. */
	pci_scan_profile(&profile, 1);
	if (profile.channel_count == 0U)
		return;

	/* Replaces the station's profile. */
	error = wlan_station_scan_profile_update(controller->station, &profile);
	if (error != 0) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s scan profile not updated error=%d\n", name, error);
	}
}

/*
 * Tells the WLAN layer what the radio can do (HT, VHT, HE, block-ack
 * sessions, transmit completions).
 *
 * It runs once the firmware has reported the radio's streams and bands, while
 * the station is still down; the same description is given at every open
 * (the station keeps it until it is detached, and a restart after a recovery
 * needs no new one).  A description the station does not take leaves the
 * radio a legacy one, which still connects.  The lifecycle lock is held.
 */
static void
pci_capabilities_register(
	struct mt792x_controller *controller)
{
	struct wlan_radio_capabilities capabilities;
	char name[MT792X_PCI_NAME_MAX];
	int error;

	/* Builds the description from the chip's row and the firmware's answer. */
	error = drv_mt792x_caps_radio(controller->row, &controller->nic, &capabilities);
	if (error == 0)
		error = wlan_station_capabilities_set(controller->station, &capabilities);

	/* Without it the radio works as a legacy one. */
	if (error != 0) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s capabilities not registered error=%d\n", name, error);
	}
}

/*
 * Registers the adapter's interface under the first free name wlan0,
 * wlan1, and so on, and attaches the WLAN station to it.
 *
 * On success the controller is PUBLISHED.  On failure nothing stays
 * registered.
 */
static int
pci_publish(
	struct mt792x_controller *controller,
	const uint8_t address[6])
{
	struct wlan_scan_profile profile;
	struct wlan_station *station;
	struct net_device *device;
	unsigned long enabled;
	unsigned index;
	int error;

	/* Describes the interface. */
	device = net_device_alloc();
	if (device == NULL)
		return ENOSPC;

	device->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->mtu = MT792X_MTU;
	kern_memcpy(device->hwaddr, address, 6U);
	device->hwaddr_len = 6U;
	device->capabilities = NET_DEVICE_CAP_WLAN;
	device->ops = &mt792x_net_ops;
	device->driver_data = controller;

	/* Registers it under the first free name. */
	error = ENOSPC;
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		kern_memcpy(device->name, "wlan", 4U);
		device->name[4] = (char)('0' + index);
		device->name[5] = '\0';

		error = net_device_create(device);
		if (error != EEXIST)
			break;
	}

	/* Frees a shell that could not be registered. */
	if (error != 0) {
		device->driver_data = NULL;
		net_device_destroy(device);
		return error;
	}

	/* Makes it the controller's, which the interrupt handler may read. */
	mutex_lock(&controller->lifecycle_lock);

	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->net_device = device;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);
	controller->net_live = 1U;

	/* Drops the carrier and attaches the station. */
	station = NULL;
	error = net_device_set_carrier(device, 0);
	if (error == 0) {
		pci_scan_profile(&profile, 0);
		pci_station_ops_prepare();
		error = wlan_station_attach(device, &pci_station_ops, controller,
					    &profile, &station);
	}
	if (error == 0 && station == NULL)
		error = EIO;

	/* Takes a failed interface away again. */
	if (error != 0) {
		pci_publish_undo(controller);
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Succeeded: the interface and its station are published. */
	controller->station = station;
	controller->station_attached = 1U;
	controller->state = MT792X_STATE_PUBLISHED;

	mutex_unlock(&controller->lifecycle_lock);
	return 0;
}

/*
 * Takes back an interface that was registered but whose station did not
 * attach.  The lifecycle lock is held on entry and on return; it is dropped
 * while the interface is taken away.
 */
static void
pci_publish_undo(
	struct mt792x_controller *controller)
{
	struct net_device *device;
	unsigned long enabled;
	int error;

	device = controller->net_device;
	mutex_unlock(&controller->lifecycle_lock);

	/* Takes the registered interface away. */
	(void)net_device_set_carrier(device, 0);
	error = net_device_gone(device);

	mutex_lock(&controller->lifecycle_lock);

	/* An interface that cannot be taken away stays as it is. */
	if (error != 0) {
		kern_logf("mt792x: interface could not be taken back error=%d\n", error);
		return;
	}

	/* Forgets it and frees the shell. */
	controller->net_live = 0U;
	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->net_device = NULL;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);
	device->driver_data = NULL;

	mutex_unlock(&controller->lifecycle_lock);
	net_device_destroy(device);
	mutex_lock(&controller->lifecycle_lock);
}

/*
 * Takes the registered interface and its station away for a detach.
 *
 * The interface is taken out of service first, which closes it, then the
 * station is closed and detached.  The interface's shell is returned
 * through device and is destroyed by the caller once nothing can reach it
 * any more.  What was already done is not repeated, so a failed detach can
 * be retried.  The lifecycle lock must not be held.
 */
static int
pci_teardown_publication(
	struct mt792x_controller *controller,
	struct net_device **device)
{
	struct wlan_station *station;
	struct net_device *net_device;
	int net_live;
	int error;

	/* Reads what is published. */
	mutex_lock(&controller->lifecycle_lock);
	net_device = controller->net_device;
	net_live = controller->net_live;
	station = NULL;
	if (controller->station_attached != 0U)
		station = controller->station;
	mutex_unlock(&controller->lifecycle_lock);

	*device = net_device;

	/* Nothing was published. */
	if (net_device == NULL)
		return 0;

	/* Takes the interface out of service; its close runs here. */
	if (net_live != 0) {
		(void)net_device_set_carrier(net_device, 0);
		error = net_device_gone(net_device);
		if (error != 0)
			return error;

		mutex_lock(&controller->lifecycle_lock);
		controller->net_live = 0U;
		mutex_unlock(&controller->lifecycle_lock);

		/* No operation of the interface can run any more. */
		net_device->driver_data = NULL;
	}

	/* Closes and detaches the station. */
	if (station != NULL) {
		error = wlan_station_stop_cancel(station);
		if (error != 0)
			return error;

		error = pci_station_close(station);
		if (error == 0)
			error = wlan_station_detach(station);
		if (error != 0 && error != ENODEV)
			return error;

		mutex_lock(&controller->lifecycle_lock);
		controller->station = NULL;
		controller->station_attached = 0U;
		mutex_unlock(&controller->lifecycle_lock);
	}

	/* Succeeded: only the shell is left. */
	return 0;
}

/* Closes the station in the WLAN layer, retrying while it is busy. */
static int
pci_station_close(
	struct wlan_station *station)
{
	uint64_t deadline;
	int error;

	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_DETACH_CLOSE_MS);
	for (;;) {
		error = wlan_station_close(station);
		if (error != EBUSY)
			return error;

		/* Gives up when the deadline passed. */
		if (clock_ticks() >= deadline)
			return ETIMEDOUT;

		kern_thread_yield();
	}
}

/*
 * Opens the interface: starts the firmware, tells it about the interface,
 * opens the station and lets the interrupts through.
 *
 * Only a published adapter that no retirement still owns can be opened.
 * The firmware start takes the lifecycle lock itself.  A failure leaves the
 * adapter stopped.
 */
static int
pci_net_open(
	struct net_device *device)
{
	struct mt792x_controller *controller;
	struct wlan_station *station;
	char name[MT792X_PCI_NAME_MAX];
	uint64_t deadline;
	int stop_error;
	int error;

	/* Refuses a device without a controller. */
	if (device == NULL)
		return ENODEV;
	controller = device->driver_data;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* Refuses an adapter that is going away or has no station. */
	if (controller->detaching != 0U || controller->station_attached == 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return ENODEV;
	}
	station = controller->station;

	/* A retirement of the last epoch must finish first. */
	if (wlan_station_stop_busy(station) != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Only a stopped adapter starts. */
	if (controller->state != MT792X_STATE_PUBLISHED) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* The user's open replaces any restart a recovery still owes, and starts the count again. */
	controller->restart_owed = 0U;
	controller->restart_attempts = 0U;
	pci_epoch_begin(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Starts the firmware. */
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_FIRMWARE_START_MS);
	error = drv_mt792x_fwload_run(controller, deadline);
	if (error != 0) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s open failed at firmware error=%d\n", name, error);
		return error;
	}

	/* Tells the firmware about the interface and opens the station. */
	mutex_lock(&controller->lifecycle_lock);

	error = EIO;
	if (controller->state == MT792X_STATE_RUNNING)
		error = pci_open_interface(controller, deadline);

	/* Lets the scan probe now that the firmware runs; the station is still down. */
	if (error == 0)
		pci_scan_profile_activate(controller);

	/* Describes the radio's HT, VHT and HE and its block-ack sessions to the layer. */
	if (error == 0)
		pci_capabilities_register(controller);
	if (error == 0)
		error = wlan_station_open(station);

	/* Lets the interrupts through. */
	if (error == 0)
		pci_interrupt_open(controller);

	mutex_unlock(&controller->lifecycle_lock);

	if (error == 0) {
		/* Gives an interrupt that came during the start its poll. */
		net_device_schedule_poll(device);
		return 0;
	}

	/* Stops what was started; a stop that fails is retried by the WLAN layer. */
	pci_interface_name(controller, name, sizeof(name));
	kern_logf("mt792x: %s open failed error=%d\n", name, error);

	stop_error = drv_mt792x_radio_ops.quiesce(controller);
	if (stop_error != 0) {
		wlan_station_stop_request(station);
		wlan_station_stop_complete(station, stop_error);
	}

	return error;
}

/*
 * Closes the interface: stops the adapter through the same path the WLAN
 * layer retries when a close does not finish.
 */
static void
pci_net_close(
	struct net_device *device)
{
	struct mt792x_controller *controller;
	struct wlan_station *station;
	char name[MT792X_PCI_NAME_MAX];
	int error;

	/* Drops the carrier before anything else is undone. */
	if (device == NULL)
		return;
	(void)net_device_set_carrier(device, 0);

	controller = device->driver_data;
	if (controller == NULL)
		return;

	mutex_lock(&controller->lifecycle_lock);
	station = NULL;
	if (controller->station_attached != 0U)
		station = controller->station;

	/* The user's close replaces any restart a recovery still owes. */
	controller->restart_owed = 0U;
	mutex_unlock(&controller->lifecycle_lock);

	/* Records the close between the station's request and its result. */
	wlan_station_stop_request(station);
	error = drv_mt792x_radio_ops.stop_retry(controller);
	wlan_station_stop_complete(station, error);

	if (error != 0) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s close did not finish error=%d\n", name, error);
	}
}

/* Gives an Ethernet packet to the station, which makes the 802.11 frame. */
static int
pci_net_transmit(
	struct net_device *device,
	struct packet_buf *packet)
{
	struct mt792x_controller *controller;
	struct wlan_station *station;

	/* Refuses a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* Drops the packet of a device without a controller. */
	controller = NULL;
	if (device != NULL)
		controller = device->driver_data;
	if (controller == NULL) {
		packet_buf_free(packet);
		return ENODEV;
	}

	/* Takes the station. */
	mutex_lock(&controller->lifecycle_lock);
	station = NULL;
	if (controller->station_attached != 0U)
		station = controller->station;
	mutex_unlock(&controller->lifecycle_lock);

	if (station == NULL) {
		packet_buf_free(packet);
		return ENODEV;
	}

	/* The station consumes the packet whatever happens. */
	return wlan_station_transmit(station, packet);
}

/* Passes a WLAN ioctl to the station. */
static int
pci_net_ioctl(
	struct net_device *device,
	unsigned long request,
	void *argument)
{
	struct mt792x_controller *controller;

	/* Refuses a device without a controller or station. */
	if (device == NULL)
		return ENODEV;
	controller = device->driver_data;
	if (controller == NULL || controller->station_attached == 0U)
		return ENODEV;

	return wlan_station_ioctl(device, request, argument);
}

/*
 * The poll: serves the interrupt and the work that waits without one.
 *
 * Under the lifecycle lock it acknowledges the interrupt, services the
 * rings and the firmware's events, expires commands, runs the watchdogs
 * and the recovery when one is asked for.  With the lock dropped it
 * delivers the queued reports to the WLAN layer, then opens the interrupts
 * again and asks to run once more while tokens, commands, reports or ring
 * packets are outstanding.
 */
static unsigned
pci_net_poll(
	struct net_device *device,
	unsigned budget)
{
	struct mt792x_controller *controller;
	unsigned long enabled;
	uint64_t now;
	unsigned handled;
	unsigned delivered;
	int again;

	/* Nothing to poll without a device, a budget or a controller. */
	if (device == NULL || budget == 0U)
		return 0U;
	controller = device->driver_data;
	if (controller == NULL)
		return 0U;

	handled = 0U;
	mutex_lock(&controller->lifecycle_lock);

	if (controller->state == MT792X_STATE_RUNNING && controller->quarantined == 0U) {
		/* Serves the interrupt and the rings. */
		pci_acknowledge(controller);
		handled = drv_mt792x_txrx_poll(controller, budget);
		drv_mt792x_mcuq_drain_events(controller);

		/* Runs the watchdogs; their results matter only to the recovery. */
		now = clock_ticks();
		(void)drv_mt792x_mcuq_expire(controller, now);
#if CONFIG_MT792X_TEST_FATAL
		pci_test_fatal(controller, now);
#endif
		(void)drv_mt792x_txrx_watchdog(controller, now);

		/* Recovers when something latched a fatal cause. */
		if (controller->recovering != 0U)
			(void)drv_mt792x_recover_run(controller);
	} else {
		/* A stopped adapter has no interrupt to serve. */
		enabled = spin_lock_irqsave(&controller->interrupt_lock);
		controller->irq_latched = 0U;
		spin_unlock_irqrestore(&controller->interrupt_lock, enabled);
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Delivers the reports with no driver lock held. */
	delivered = drv_mt792x_txrx_report_flush(controller);

	/* Opens the interrupts again and decides whether to run once more. */
	mutex_lock(&controller->lifecycle_lock);

	again = 0;
	if (controller->state == MT792X_STATE_RUNNING) {
		pci_interrupt_open(controller);

		if (handled >= budget ||
		    controller->tokens.free_count != controller->tokens.count ||
		    drv_mt792x_mcuq_busy(controller) != 0 ||
		    drv_mt792x_report_pending(controller->reports) != 0U ||
		    controller->recovering != 0U)
			again = 1;
	}

	mutex_unlock(&controller->lifecycle_lock);

	if (again != 0)
		net_device_schedule_poll(device);

	/* Reports the work done. */
	return handled + delivered;
}

/*
 * Acknowledges the host interrupt causes the poll serves.
 *
 * The latch is cleared first, so an interrupt that comes after the status
 * is read is not lost.  A notice from the MCU is read and written back;
 * the wake-up cause needs nothing more (the rings are serviced anyway), and
 * any other cause is only counted and logged, because those bits also mark
 * the normal states of the firmware.
 */
static void
pci_acknowledge(
	struct mt792x_controller *controller)
{
	char name[MT792X_PCI_NAME_MAX];
	unsigned long enabled;
	uint32_t status;
	uint32_t cause;

	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->irq_latched = 0U;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Writes back the causes that are open, which clears them. */
	status = drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_HOST_INT_STATUS);
	status &= controller->irq_mask;
	if (status != 0U)
		drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_STATUS, status);

	/* Clears the MCU notice the same way. */
	if ((status & MT792X_HOST_INT_MCU_COMMAND) == 0U)
		return;

	cause = drv_mt792x_mmio_read32(&controller->mmio, MT792X_REG_MCU_TO_HOST);
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_MCU_TO_HOST, cause);

	/* Counts and logs a cause other than the wake-up, once a second. */
	if ((cause & ~MT792X_MCU_TO_HOST_WAKE_RX) == 0U)
		return;
	controller->mcu_notices++;
	if (controller->mcu_notice_log_ticks == 0U ||
	    clock_ticks() - controller->mcu_notice_log_ticks >= kern_ms_to_ticks(MT792X_NOTICE_LOG_MS)) {
		controller->mcu_notice_log_ticks = clock_ticks();
		if (controller->mcu_notice_log_ticks == 0U)
			controller->mcu_notice_log_ticks = 1U;
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s mcu notice 0x%x count %u\n", name,
			  (unsigned)cause, controller->mcu_notices);
	}
}

/*
 * Lets the chip's interrupts through: the open causes are written to the
 * host interrupt enable register.  The lifecycle lock is held and the
 * adapter runs.
 */
static void
pci_interrupt_open(
	struct mt792x_controller *controller)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->irq_enabled = 1U;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_ENABLE,
				controller->irq_mask);
}

/*
 * Tells the firmware about the interface: the device information with the
 * adapter's own address, then the basic BSS information of the station
 * interface that is not connected.  The lifecycle lock is held.
 */
static int
pci_open_interface(
	struct mt792x_controller *controller,
	uint64_t deadline)
{
	struct mt792x_mcu_command command;
	struct mt792x_dev_info device_info;
	struct mt792x_bss_info bss_info;
	uint8_t payload[MT792X_PCI_COMMAND_MAX];
	char name[MT792X_PCI_NAME_MAX];
	int32_t status;
	size_t length;
	uint8_t band_index;
	int error;

	/* The hardware band the interface starts on (the firmware chooses on an automatic one). */
	band_index = drv_mt792x_devices_band_index(controller->row, WLAN_BAND_2GHZ);

	/* Describes the interface to the firmware. */
	kern_memset(&device_info, 0, sizeof(device_info));
	device_info.active = 1U;
	device_info.band_index = band_index;
	kern_memcpy(device_info.address, controller->net_device->hwaddr, 6U);

	error = drv_mt792x_cmd_dev_info_build(controller->row->gen, &device_info,
					      payload, sizeof(payload), &length,
					      &command);
	if (error != 0)
		return error;

	error = pci_command_wait(controller, &command, payload, length, deadline, NULL);
	if (error != 0)
		return error;

	/* Describes the station's network, not yet connected to anything. */
	kern_memset(&bss_info, 0, sizeof(bss_info));
	bss_info.active = 1U;
	bss_info.band = WLAN_BAND_2GHZ;
	bss_info.band_index = band_index;
	bss_info.group_wcid = MT792X_WCID_GROUP;
	kern_memcpy(bss_info.own_address, controller->net_device->hwaddr, 6U);

	error = drv_mt792x_cmd_bss_info_build(controller->row->gen, &bss_info,
					      payload, sizeof(payload), &length,
					      &command);
	if (error != 0)
		return error;

	status = 0;
	error = pci_command_wait(controller, &command, payload, length, deadline, &status);
	if (error != 0)
		return error;

	/* Logs what a connac3 firmware answered to this command and what the transport counted so far. */
	if (controller->row->gen == MT792X_GEN_CONNAC3) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s open bss info answered status %d\n", name, (int)status);
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s connac3 start l2_accesses=%u firmware_log_events=%u seq_exhausted=%u ignore_expired=%u quiet_answers=%u unmatched_answers=%u rx_errors=%u index_refusals=%u/%u/%u\n",
			name, (unsigned)controller->mmio.l2_accesses,
			controller->mcuq.debug_events, controller->mcuq.seq_exhausted,
			controller->mcuq.ignore_expired, controller->mcuq.quiet_answers,
			controller->mcuq.unmatched_answers, controller->txrx_counts.rx_errors,
			(unsigned)controller->tx[MT792X_RING_TX_DATA].index_refusals,
			(unsigned)controller->tx[MT792X_RING_TX_MCU].index_refusals,
			(unsigned)controller->tx[MT792X_RING_TX_FWDL].index_refusals);
	}

	/* Succeeded: the firmware knows the interface. */
	return 0;
}

/*
 * Sends one command and waits for its answer, trying again while no
 * sequence number is free (parked numbers come free as the ring is
 * serviced).  A failed answer status fails the command.
 */
static int
pci_command_wait(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline,
	int32_t *status_out)
{
	char name[MT792X_PCI_NAME_MAX];
	int32_t status;
	int error;

	for (;;) {
		status = 0;
		error = drv_mt792x_mcuq_send_wait(controller, command, payload, length,
						  deadline, NULL, 0U, NULL, &status);
		if (error != ENOBUFS)
			break;

		/* Waits for a number: the ring is serviced and the wait is short. */
		if (clock_ticks() >= deadline)
			return ETIMEDOUT;
		(void)drv_mt792x_txrx_poll(controller, 32U);
		kern_usleep_range(500U, 1000U);
	}

	/* A command still waiting when the deadline passed is a timeout. */
	if (error == EINPROGRESS)
		return ETIMEDOUT;
	if (error != 0)
		return error;

	/* Gives the caller the answer's status. */
	if (status_out != NULL)
		*status_out = status;

	/* The firmware refused the command. */
	if (status != 0) {
		pci_interface_name(controller, name, sizeof(name));
		kern_logf("mt792x: %s command 0x%04x refused status %d\n", name,
			  (unsigned)command->id, (int)status);
		return EIO;
	}

	/* Succeeded: the command was answered. */
	return 0;
}

/*
 * Prepares the table the station is attached with: the radio file's methods
 * and the restart.  Done once; the copy is then only read.
 */
static void
pci_station_ops_prepare(void)
{
	if (pci_station_ops_ready != 0)
		return;

	pci_station_ops = drv_mt792x_radio_ops;
	pci_station_ops.restart = pci_restart;
	pci_station_ops_ready = 1;
}

/*
 * Starts a new firmware epoch's host state: the sessions of the old epoch
 * are over (the radio methods send commands again), no recovery is latched
 * and the test fatal starts afresh.  The lifecycle lock is held and the
 * controller is stopped.
 */
static void
pci_epoch_begin(
	struct mt792x_controller *controller)
{
	controller->session_stopped = 0U;
	controller->recovering = 0U;
	controller->test_state = 0U;
	controller->epoch++;
}

/*
 * Gives up the restarts of a recovery: the stopped controller becomes
 * PUBLISHED with the chip given back to its firmware, so the user's next
 * close and open start it again.  The lifecycle lock is held.
 */
static void
pci_restart_give_up(
	struct mt792x_controller *controller)
{
	char name[MT792X_PCI_NAME_MAX];

	controller->restart_owed = 0U;

	pci_interface_name(controller, name, sizeof(name));
	kern_logf("mt792x: %s recovery left the interface down after %u restarts; cycle WiFi to retry\n",
		  name, (unsigned)controller->restart_attempts);

	if (controller->state != MT792X_STATE_STOPPED_FOR_RESTART)
		return;

	controller->state = MT792X_STATE_PUBLISHED;
	if (drv_mt792x_firmware_own(controller) != 0)
		kern_logf("mt792x: %s firmware own after giving up failed\n", name);
}

/*
 * Restarts the firmware after a recovery stopped the device.
 *
 * The retirement thread calls it after the link loss the recovery reported,
 * once the WLAN layer's own stop (if one was pending) has finished, with no
 * common lease held.  It does what an open does: starts the firmware, tells
 * it about the interface, opens the station again (which clears the
 * terminal error the link loss left, so a scan and a join are admitted) and
 * lets the interrupts through.  Nothing is owed when the user closed the
 * interface or opened it again meanwhile, or when the adapter is going
 * away.  A start that fails is tried again within the bound of
 * MT792X_RESTART_MAX restarts (the count starts again when a scan
 * completes or the user opens); after that the interface stays down.
 */
static int
pci_restart(
	void *context)
{
	struct mt792x_controller *controller;
	struct wlan_station *station;
	char name[MT792X_PCI_NAME_MAX];
	uint64_t deadline;
	unsigned attempt;
	int stop_error;
	int again;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	station = NULL;
	if (controller->station_attached != 0U)
		station = controller->station;

	/* Nothing is owed: the request was replaced, or the adapter is going away. */
	if (controller->restart_owed == 0U || station == NULL || controller->detaching != 0U ||
	    (controller->state != MT792X_STATE_STOPPED_FOR_RESTART &&
	     controller->state != MT792X_STATE_PUBLISHED)) {
		controller->restart_owed = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* A run of restarts that never completed a scan is not repeated forever. */
	if (controller->restart_attempts >= MT792X_RESTART_MAX) {
		pci_restart_give_up(controller);
		mutex_unlock(&controller->lifecycle_lock);
		return EIO;
	}

	/*
	 * Counts this restart before it runs.  The restart stays owed while it
	 * runs, so a close or an open of the user's in the meantime (which
	 * clear it) is seen when the start fails.
	 */
	controller->restart_attempts++;
	attempt = controller->restart_attempts;
	pci_epoch_begin(controller);

	mutex_unlock(&controller->lifecycle_lock);

	/* Starts the firmware. */
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_FIRMWARE_START_MS);
	error = drv_mt792x_fwload_run(controller, deadline);

	/* Tells the firmware about the interface and opens the station. */
	mutex_lock(&controller->lifecycle_lock);

	if (error == 0) {
		error = EIO;
		if (controller->state == MT792X_STATE_RUNNING && controller->detaching == 0U)
			error = pci_open_interface(controller, deadline);
		if (error == 0)
			error = wlan_station_open(station);
		if (error == 0)
			pci_interrupt_open(controller);
	}

	pci_interface_name(controller, name, sizeof(name));
	/* A restart that failed is told on the console. */
	if (error != 0) {
		kern_logf("mt792x: %s restarted after recovery attempt=%u error=%d\n", name, attempt, error);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s restarted after recovery attempt=%u error=%d\n", name, attempt, error);
	}

	/* A restart that worked owes nothing more. */
	if (error == 0)
		controller->restart_owed = 0U;

	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: scans and joins are admitted again. */
	if (error == 0) {
		if (controller->net_device != NULL)
			net_device_schedule_poll(controller->net_device);
		return 0;
	}

	/* Stops what was started; a stop that fails is retried by the WLAN layer. */
	stop_error = drv_mt792x_radio_ops.quiesce(controller);
	if (stop_error != 0) {
		wlan_station_stop_request(station);
		wlan_station_stop_complete(station, stop_error);
	}

	/* Tries again within the bound, or leaves the interface down. */
	mutex_lock(&controller->lifecycle_lock);

	again = 0;
	if (controller->detaching == 0U && controller->restart_owed != 0U) {
		if (controller->restart_attempts < MT792X_RESTART_MAX) {
			again = 1;
		} else {
			pci_restart_give_up(controller);
		}
	}

	mutex_unlock(&controller->lifecycle_lock);

	if (again != 0)
		wlan_station_restart_request(station);

	/* Reports the failure; a later pass or the user's cycle tries again. */
	return error;
}

#if CONFIG_MT792X_TEST_FATAL
/*
 * Raises a firmware fatal for the recovery's test.
 *
 * Once the connection's keys are installed, MT792X_TEST_FATAL_DELAY_MS
 * later (at most MT792X_TEST_FATAL_LIMIT times per boot) the firmware is
 * told to assert with the chip configuration command carrying the text
 * "assert", which is how the reference driver's chip_reset debug file makes
 * it dump its core.  The firmware's core dump event then latches the
 * recovery.  A firmware that does not report it within
 * MT792X_TEST_FATAL_GRACE_MS (or a generation whose command is not built)
 * has the fatal latched here, so the recovery is exercised either way.
 * The poll runs only when there is traffic; a test that needs the fatal on
 * time keeps the link busy.  The lifecycle lock is held and the controller
 * runs.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/debugfs.c (mt7921_chip_reset) and mt76_connac_mcu.c
 * (mt76_connac_mcu_chip_config).
 */
static void
pci_test_fatal(
	struct mt792x_controller *controller,
	uint64_t now)
{
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_TEST_CONFIG_BYTES];
	char name[MT792X_PCI_NAME_MAX];
	int error;

	/* A connection without keys is not what the test waits for. */
	if (controller->connection.keyed == 0U) {
		controller->test_state = 0U;
		return;
	}

	/* A latched recovery already has its fatal. */
	if (controller->recovering != 0U)
		return;

	pci_interface_name(controller, name, sizeof(name));

	switch (controller->test_state) {
	case 0U:
		/* The keys just became active: starts the wait. */
		controller->test_due_ticks = now + kern_ms_to_ticks(MT792X_TEST_FATAL_DELAY_MS);
		controller->test_state = 1U;
		break;
	case 1U:
		if (now < controller->test_due_ticks)
			break;

		if (controller->test_count >= MT792X_TEST_FATAL_LIMIT) {
			controller->test_state = 3U;
			break;
		}

		/* Tells the firmware to assert, where the command is built. */
		error = ENOTSUP;
		if (controller->row->gen == MT792X_GEN_CONNAC2) {
			kern_memset(payload, 0, sizeof(payload));
			kern_memcpy(payload + MT792X_TEST_CONFIG_TEXT_OFFSET, "assert", 6U);
			kern_memset(&command, 0, sizeof(command));
			command.kind = MT792X_MCU_CE;
			command.id = MT792X_TEST_CONFIG_COMMAND;
			command.answer = MT792X_MCU_ANSWER_NONE;
			error = drv_mt792x_mcuq_send_async(controller, &command, payload,
							   sizeof(payload),
							   MT792X_MCU_PURPOSE_IGNORE, 0U);
		}

		controller->test_count++;
		kern_logf("mt792x: %s test fatal raised count=%u result=%d\n", name,
			  (unsigned)controller->test_count, error);
		controller->test_due_ticks = now + kern_ms_to_ticks(MT792X_TEST_FATAL_GRACE_MS);
		controller->test_state = 2U;
		break;
	case 2U:
		/* The firmware did not report its assert in time: the driver latches the fatal. */
		if (now < controller->test_due_ticks)
			break;

		controller->test_state = 3U;
		drv_mt792x_recover_latch(controller, MT792X_FATAL_TEST,
					 (int)controller->test_count);
		break;
	default:
		break;
	}
}
#endif
