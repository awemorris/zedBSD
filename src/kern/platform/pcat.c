/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC/AT platform.
 *
 * Boot storage comes from the BIOS IDE units; PCI, USB, and the configured
 * network and graphics drivers are registered before the host bridge is
 * probed.
 */

#include "hal/hal.h"
#include "kern/platform.h"
#include "kern/disk.h"
#include "kern/clock.h"
#include "kern/sched.h"
#include "kern/partition.h"
#include "kern/kmem.h"
#include "kern/kcrt.h"
#include "kern/boot-banner.h"
#include "kern/klog.h"
#include "kern/platform/driver-startup.h"
#include "drivers/disklabel/disklabel.h"
#include "drivers/platform/pcat/cmos-clock.h"
#include "drivers/platform/pcat/pcat-ide.h"
#include "drivers/pci/pci-pcat.h"
#include "drivers/platform/pcat/ps2-8042.h"
#include "drivers/platform/pcat/serial-mirror.h"
#include "drivers/pci/pci.h"
#include "drivers/usb/usb.h"
#include "uapi/errno.h"

#if CONFIG_DRIVER_ACPI
#include <drivers/acpi/acpi.h>
#endif

#if CONFIG_DRIVER_TYPEC
#include <drivers/typec/ucsi-acpi.h>
#endif

#if CONFIG_DRIVER_TPM
#include <drivers/tpm/tpm-acpi.h>
#endif

#if CONFIG_DRIVER_PCI_ACE
#include <drivers/audio/pci-ace.h>
#endif

#if CONFIG_DRIVER_USB_HID
#include <drivers/usb/usb-hid.h>
#endif

#if CONFIG_DRIVER_PCI_NVME
#include <drivers/pci/pci-nvme.h>
#endif

#if CONFIG_DRIVER_PCI_AHCI
#include <drivers/pci/pci-ahci.h>
#endif

#if CONFIG_DRIVER_GRAPHICS
#include "drivers/platform/pcat/graphics/pcat.h"
#endif

#if CONFIG_DRIVER_PCI_LPSS_I2C
#include <drivers/i2c/lpss-i2c.h>
#endif

#if CONFIG_DRIVER_I2C_HID
#include <drivers/i2c/i2c-hid.h>
#endif

/*
 * How long each way of resetting the machine is given before the next one
 * is tried, in microseconds: a reset that works takes effect at once.
 */
#define REBOOT_WAIT_US		100000U

/*
 * The reset control register of the PC chipsets (Intel's PCH, and the
 * AMD and QEMU chipsets alike): SYS_RST (bit 1) chooses a system reset
 * over an INIT, RST_CPU (bit 2) starts the reset on its rising edge, and
 * FULL_RST (bit 3) also cycles the power, a cold reset.
 */
#define RESET_CONTROL_PORT	0xcf9U
#define RESET_CONTROL_SYS_RST	0x02U
#define RESET_CONTROL_RST_CPU	0x04U
#define RESET_CONTROL_FULL_RST	0x08U

/*
 * The keyboard controller's status and command port, its input buffer
 * full bit, and the command that pulses the CPU's reset line.
 */
#define KBC_PORT		0x64U
#define KBC_STATUS_INPUT_FULL	0x02U
#define KBC_PULSE_RESET		0xfeU

/* How many reads of the status bound the wait for the controller's input buffer. */
#define KBC_DRAIN_SPINS		1000000U

/* How long the boot waits for the disk it was started from, in seconds. */
#define BOOT_STORAGE_WAIT_SECONDS	5U

/*
 * The boot parameter by which the loader names the FAT it was started from
 * (its volume serial number, as XXXX-XXXX), and the room for the serial.
 */
#define BOOT_FAT_PARAMETER	"boot0=UUID="
#define BOOT_FAT_UUID_MAX	16U

/* How many partitions of one disk are looked at for the boot FAT. */
#define BOOT_DISK_PARTITIONS	16U

/*
 * Where a FAT boot sector keeps its extended boot signature (0x29) and the
 * volume serial number after it: FAT12 and FAT16 at the first place,
 * FAT32 at the second.
 */
#define FAT_SIGNATURE_OFFSET_16	38U
#define FAT_SIGNATURE_OFFSET_32	66U
#define FAT_EXTENDED_SIGNATURE	0x29U
#define FAT_SECTOR_SIGNATURE_OFFSET	510U

/*
 * The partition entries of the disk being looked at for the boot FAT.
 *
 * Only the boot worker uses it, once, while the boot storage is discovered;
 * it is a file-scope table so that the table is not on that thread's stack.
 */
static struct partition boot_disk_entries[BOOT_DISK_PARTITIONS];

static void reset_sequence(int report) __attribute__((noreturn));
static void reboot_wait(uint64_t microseconds);
static void reset_control_reset(void);
static void keyboard_reset(void);
static uint8_t port_read(uint16_t port);
static void port_write(uint16_t port, uint8_t value);
static void probe_fixed_disks(void);
static void log_early_console(void);
static int boot_fat_uuid(char *uuid, size_t size);
static void wait_for_boot_disk(const char *uuid);
static int boot_disk_present(const char *uuid);
static int disk_holds_boot_fat(struct disk *disk, const char *uuid);
static int sector_holds_boot_fat(const uint8_t *sector, unsigned signature_offset, const char *uuid);

/*
 * The UEFI variable store.  Only the amd64 kernel links it (its calls into
 * the firmware use the x64 convention), so the i386 PC kernel finds it
 * null and skips it.
 */
extern int drv_pcat_uefi_variables_init(void) __attribute__((weak));

/*
 * The x86 processor driver.  Only the amd64 kernel links it, so the i386
 * PC kernel finds it null and its CPUs keep the performance framework's
 * default description.
 */
extern int drv_cpu_x86_init(void) __attribute__((weak));
extern void drv_cpu_x86_cpu_start(kern_cpu_id_t cpu) __attribute__((weak));

/*
 * The Intel TCO watchdog.  Only the amd64 kernel links it, so the i386
 * PC kernel finds both null and has no watchdog.
 */
extern int drv_intel_tco_pci_register(void) __attribute__((weak));
extern int drv_intel_tco_start(void) __attribute__((weak));

/*
 * The SDHCI ACPI driver (e.g. Intel Atom Moorefield / Bay Trail PNP0D40).
 */
extern int drv_sdhci_acpi_probe(void) __attribute__((weak));

#if CONFIG_KERNEL_USB_HID_CHECKPOINT
int drv_usb_hid_checkpoint_driver_register(void);
#endif

#if CONFIG_DRIVER_ACPI
static int
pcat_acpi_crs_visitor(
	const struct drv_acpi_resource *res,
	void *argument)
{
	(void)argument;
	if (res->kind == DRV_ACPI_RESOURCE_MEMORY) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi:   crs mem 0x%llx + 0x%llx\n",
			  (unsigned long long)res->base,
			  (unsigned long long)res->length);
	} else if (res->kind == DRV_ACPI_RESOURCE_IRQ) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi:   crs irq %llu\n", (unsigned long long)res->base);
	}
	return 0;
}

static int
pcat_acpi_dump_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct drv_acpi_object *hid = NULL;
	char path[128];
	uint64_t adr;
	(void)depth;
	(void)argument;

	if (drv_acpi_evaluate(node, "_HID", NULL, 0, &hid) == 0 && hid != NULL) {
		drv_acpi_node_path(node, path, sizeof(path));
		if (drv_acpi_object_type(hid) == DRV_ACPI_TYPE_STRING) {
			size_t len;
			const char *s = drv_acpi_object_string(hid, &len);
			kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi: dev %s _HID=%s\n", path, s ? s : "");
		} else if (drv_acpi_object_type(hid) == DRV_ACPI_TYPE_INTEGER) {
			kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi: dev %s _HID=0x%llx\n", path,
				  (unsigned long long)drv_acpi_object_integer(hid));
		}
		drv_acpi_object_release(hid);

		if (drv_acpi_evaluate_integer(node, "_ADR", &adr) == 0) {
			kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi:   _ADR=0x%llx\n", (unsigned long long)adr);
		}
		(void)drv_acpi_resources_walk(node, "_CRS", pcat_acpi_crs_visitor, NULL);
	}
	return 0;
}
#endif

#ifdef KERN_TEST_CHECKPOINTS
int ws004_pci_msi_qemu_register(void);
void ws004_pci_msi_qemu_raise(void);
#endif

/*
 * Initializes the PC/AT platform and enumerates its boot devices.
 *
 * Every configured driver is registered with the PCI and USB cores before
 * the host bridge is probed, so that the devices found there bind at once.
 * The BIOS IDE units become the boot device table.
 */
size_t
kern_platform_init(
	const struct kern_boot_handoff *handoff,
	struct kern_boot_device *devices,
	size_t capacity)
{
	struct disk *disk;
	struct kern_boot_device *device;
	size_t count;
	unsigned slot;
	unsigned i;
	int err;
#if CONFIG_DRIVER_TPM && CONFIG_DRIVER_ACPI
	int tpm_error;
#endif

	count = 0;

	/* Rejects a missing table or a handoff that is not a multiboot one. */
	if (handoff == 0 ||
	    devices == 0 ||
	    capacity == 0 ||
	    handoff->magic != KERN_HANDOFF_MAGIC ||
	    handoff->version != KERN_HANDOFF_VERSION_MULTIBOOT)
		return 0;

	/* Selects the partition scheme and starts with no disks. */
	partition_set_scheme(&drv_partition_scheme_pcat_auto);
	disk_registry_reset();

	/* Brings up the PCI core and devices. */
	if (kern_driver_startup_pci_devices() != 0)
		kern_logf("pci: pci device registration failed\n");

	/* Brings up the USB core and devices. */
	if (kern_driver_startup_usb_devices() != 0)
		kern_logf("usb: usb device registration failed\n");

	/* Brings up the ISA core and devices. */
	if (kern_driver_startup_isa_devices() != 0)
		kern_logf("isa: isa device registration failed\n");

	/* Brings up the PC/AT graphics driver. */
#if CONFIG_DRIVER_GRAPHICS_PCAT
	if (drv_pcat_graphics_pci_register() != 0)
		kern_logf("graphics: PCI driver registration failed\n");
#endif

	/* Lets the TCO watchdog bind its function, which it does only when the boot parameter asks. */
	if (drv_intel_tco_pci_register != NULL) {
		/* Registers the watchdog's driver with the PCI core. */
		err = drv_intel_tco_pci_register();
		if (err != 0)
			kern_logf("watchdog: PCI driver registration failed (%d)\n", err);
	}

	/* Probes the host bridge, which binds the registered drivers. */
	if (drv_pci_pcat_init() != 0)
		kern_logf("pci: PC/AT host initialization failed\n");

	kern_log_boot_step("the PCI functions are attached");
	drv_pci_dump();

	/*
	 * Loads the firmware's ACPI tables once the PCI functions are known.
	 * A platform without ACPI (ENODEV) was logged by the driver already.
	 */
#if CONFIG_DRIVER_ACPI
	err = drv_acpi_attach();
	if (err != 0 && err != ENODEV)
		kern_logf("acpi: attachment failed (error %d)\n", err);

	kern_log_boot_step("ACPI is attached");
	(void)drv_acpi_walk(NULL, pcat_acpi_dump_visitor, NULL);

	/*
	 * Adds the root buses of the other host bridges the namespace lists
	 * (a processor with several PCIe root complexes has one for each,
	 * and its GPU may be behind any of them), then gives the memory BARs
	 * the firmware left unassigned an address in the _CRS windows of their
	 * root bus's host bridge, and attaches the functions that waited for
	 * it (the 5330's LPSS I2C controllers, whose buses the touch pad's
	 * I2C-HID probe below needs).  Without a namespace there are no other
	 * host bridges and no windows, and the functions are attached as they
	 * are.
	 */
	if (err == 0) {
		drv_pci_pcat_add_acpi_roots();
		drv_pci_pcat_assign_deferred();
	} else {
		(void)drv_pci_probe_deferred();
	}

	kern_log_boot_step("the deferred PCI functions are attached");
	drv_pci_dump();
#endif /* CONFIG_DRIVER_ACPI */

	/*
	 * Registers the ACE audio driver only now: its attach reads the
	 * SoundWire properties and the NHLT from the namespace, which the
	 * ACPI driver has just built.  The registration probes the functions
	 * that no driver has bound yet.
	 */
#if CONFIG_DRIVER_PCI_ACE
	if (drv_pci_ace_driver_register() != 0)
		kern_logf("pci: ACE audio driver registration failed\n");
#endif

	/*
	 * Looks for the TPM 2.0 the firmware describes, once the namespace
	 * that holds its device is loaded.  The driver says why it leaves a
	 * chip alone; a machine without a TPM says nothing.
	 */
#if CONFIG_DRIVER_TPM && CONFIG_DRIVER_ACPI
	if (err == 0) {
		tpm_error = drv_tpm_acpi_attach();
		if (tpm_error == 0)
			kern_log_boot_step("the TPM is attached");
	}
#endif /* CONFIG_DRIVER_TPM && CONFIG_DRIVER_ACPI */

	/*
	 * Starts the USB-C connectors' UCSI driver on the
	 * namespace, once the Embedded Controller its _STA and _DSM read is
	 * attached.  A platform without a UCSI device (ENODEV) has none.
	 */
#if CONFIG_DRIVER_TYPEC
	if (err == 0) {
		err = drv_ucsi_acpi_attach();
		if (err != 0 && err != ENODEV)
			kern_logf("ucsi: attachment failed (error %d)\n", err);

		kern_log_boot_step("UCSI is attached");
	}
#endif /* CONFIG_DRIVER_TYPEC */

	/* The kernel sets the CMOS clock too when clock_settime() sets the time. */
	kern_clock_set_rtc_writer(drv_pcat_cmos_clock_write);

	/*
	 * Reaches the firmware's variables when the loader moved UEFI's runtime
	 * services into the kernel's window; a BIOS boot has none, and then the
	 * variable requests answer EOPNOTSUPP.
	 */
	if (drv_pcat_uefi_variables_init != NULL)
		(void)drv_pcat_uefi_variables_init();

	/*
	 * Describes the CPUs to the performance framework: where each sits
	 * and what kind of core it is, and, in a kernel with the performance
	 * control, how each is controlled.  Each CPU reads its own place.
	 */
	if (drv_cpu_x86_init != NULL)
		(void)drv_cpu_x86_init();

	/*
	 * Arms the TCO watchdog the boot parameter asked for, once the
	 * namespace that may name the power management controller is
	 * attached; from here a kernel that stops is reset.
	 */
	if (drv_intel_tco_start != NULL)
		(void)drv_intel_tco_start();

	/* Lists every BIOS IDE unit as a boot device. */
	(void)drv_pcat_ide_init();
	for (slot = 0; slot < 4U && count < capacity; slot++) {
		disk = drv_pcat_ide_bios_unit((uint8_t)(0x80U + slot));
		if (disk == 0)
			continue;
		device = &devices[count];
		device->device_class = KERN_DEV_IDE;
		device->display_index = (uint8_t)count;
		device->bios_id = (uint8_t)(0x80U + slot);
		device->flags = KERN_DEV_PRESENT;
		if (device->bios_id == handoff->boot_bios_id)
			device->flags |= KERN_DEV_BOOT_ORIGIN;
		device->sector_size = 512;
		device->cylinders = 0;
		device->heads = 0;
		device->sectors = 0;
		device->controller_location = (uint8_t)slot;
		for (i = 0; i < sizeof(device->reserved); i++)
			device->reserved[i] = 0;
		count++;
	}

	/* Prepares the graphics driver. */
#if CONFIG_DRIVER_GRAPHICS_PCAT
	if (!drv_pcat_graphics_prepare())
		kern_logf("graphics: PC/AT driver unavailable\n");
#endif

	/* Keeps what the hardware layer printed before the kernel's console in the log. */
	log_early_console();

	/* Reports the number of boot devices. */
	return count;
}

/*
 * Finishes device discovery once interrupts are enabled.
 *
 * The USB roots are probed first.  When the loader names the FAT it was
 * started from (boot0=UUID=), the fixed disks (NVMe, SATA) are probed at
 * once and the platform waits a bounded time only while that FAT is on none
 * of the disks found so far: a machine started from its internal disk does
 * not wait for USB storage, and one started from a USB stick waits for the
 * stick.  Without that parameter the platform waits a bounded time for the
 * first disk before the fixed disks are probed, so that a PCI namespace
 * cannot make removable boot media look absent.
 */
void
kern_platform_refresh_devices(
	const struct kern_boot_device *d,
	size_t n)
{
	char uuid[BOOT_FAT_UUID_MAX];
	uint64_t deadline;
	int named;

	(void)d;
	(void)n;

	/* Raises the MSI fixture interrupt under test. */
#ifdef KERN_TEST_CHECKPOINTS
	ws004_pci_msi_qemu_raise();
#endif

	/* Probes the USB roots and readies the PCI WLAN devices. */
	kern_driver_probe_usb_roots_and_pci_wlan();
	kern_log_boot_step("the USB roots are probed");

	/* The boot FAT the loader names decides how long to wait, and for what. */
	named = boot_fat_uuid(uuid, sizeof(uuid));
	if (named) {
		probe_fixed_disks();
		kern_log_boot_step("the fixed disks are probed");
		wait_for_boot_disk(uuid);
		return;
	}

	/* Without a name, waits up to five seconds for the first disk to arrive. */
	if (disk_count() == 0) {
		deadline = clock_ticks() + kern_ms_to_ticks(BOOT_STORAGE_WAIT_SECONDS * 1000U);
		kern_logf("boot: waiting up to 5 seconds for boot storage\n");
		while (disk_count() == 0 && clock_ticks() < deadline)
			sched_yield();
		if (disk_count() == 0)
			kern_logf("boot: boot-storage wait expired\n");
	}

	/* The fixed disks follow the removable media's bounded discovery window. */
	probe_fixed_disks();
}

/*
 * Initializes the platform input devices.
 */
int
kern_platform_input_init(
	void)
{
	int error;

	/*
	 * USB enumeration precedes VFS input construction.  The platform-input
	 * boundary runs after input core and console registration, so dynamic
	 * HID publication preserves console event0 and its subscriber route.
	 */
#if CONFIG_DRIVER_USB_HID && !CONFIG_KERNEL_USB_HID_CHECKPOINT
	drv_usb_hid_input_ready();
#endif

	/* Attaches the PS/2 mouse. */
	error = drv_pcat_ps2_8042_init();
	if (error != 0)
		return error;

	/*
	 * Lets the serial console be typed at, now that the terminal above it
	 * can take what arrives.  A build without the serial console leaves
	 * this doing nothing.
	 */
	drv_pcat_serial_mirror_start_input();

#if CONFIG_DRIVER_PCI_LPSS_I2C && CONFIG_DRIVER_ACPI && CONFIG_DRIVER_I2C_HID
	/*
	 * Starts the HID over I2C devices the ACPI tables name (a laptop's
	 * touch pad); each publishes its input device from its own
	 * thread once it has come up, and one that does not come up leaves
	 * the PS/2 mouse as the pointer.
	 */
	(void)drv_i2c_hid_probe();
#endif

	/* Succeeded. */
	return 0;
}

/*
 * Finds the disk behind a boot device.
 */
struct disk *
kern_platform_block_device(
	const struct kern_boot_device *device)
{
	struct disk *disk;

	/* Only BIOS IDE units are boot devices on this platform. */
	if (device == 0 || device->device_class != KERN_DEV_IDE)
		return 0;

	/* Looks up the unit by its BIOS identifier. */
	disk = drv_pcat_ide_bios_unit(device->bios_id);

	/* Reports the disk, or none. */
	return disk;
}

/*
 * Discards debug text.
 *
 * The PC/AT has no debug output; every record stays in the log ring and on
 * the console.
 */
void
kern_platform_debug_write(
	const char *text)
{
	(void)text;
}

/*
 * Halts the CPU forever.
 */
void
kern_platform_halt(
	void)
{
	/* Shutdown barriers have finished. Use the existing terminal CPU-stop
	 * broadcast: a local CLI/HLT leaves other CPUs scheduling workers. */
	hal_cpu_panic_all();
}

/*
 * Turns the power off through ACPI's S5 soft-off.
 *
 * It returns only the reason the power stayed on: ENODEV from a firmware
 * without ACPI or without _S5, ETIMEDOUT when the write took no effect.
 */
int
kern_platform_poweroff(
	void)
{
	int error;

#if CONFIG_DRIVER_ACPI
	/* Asks the ACPI driver for S5, which normally does not return. */
	error = drv_acpi_poweroff();
#else
	/* A kernel built without the ACPI driver has no way to turn the power off. */
	error = ENODEV;
#endif
	if (error != 0)
		return error;

	/* The driver returned without an error, which it never does. */
	return EOPNOTSUPP;
}

/*
 * Reads, on a CPU itself as it starts, what the x86 processor driver keeps
 * of it: where it sits among the cores and what kind of core it is.
 */
void
kern_platform_cpu_start(
	kern_cpu_id_t cpu)
{
	/* The i386 PC kernel has no processor driver and keeps nothing. */
	if (drv_cpu_x86_cpu_start != NULL)
		drv_cpu_x86_cpu_start(cpu);
}

/*
 * Turns the power off through ACPI's S5 soft-off without _PTS, for the
 * thermal emergency: the firmware's preparation may wait on the embedded
 * controller or on the hardware that overheats.
 *
 * It returns only the reason the power stayed on, as
 * kern_platform_poweroff() does.
 */
int
kern_platform_poweroff_emergency(
	void)
{
	int error;

#if CONFIG_DRIVER_ACPI
	/* Asks the ACPI driver for S5 without telling the firmware first. */
	error = drv_acpi_poweroff_emergency();
#else
	/* A kernel built without the ACPI driver has no way to turn the power off. */
	error = ENODEV;
#endif
	if (error != 0)
		return error;

	/* The driver returned without an error, which it never does. */
	return EOPNOTSUPP;
}

/*
 * Tries the ways to reset the machine in turn: the FADT's reset register,
 * then the chipset's reset control register, then the keyboard controller,
 * and halts when none of them reset it.  The caller says whether each
 * failed attempt is reported in the log: a reset after a panic must not
 * take the log's lock.
 *
 * Machines differ in which of them works (the Latitude 5320 kept
 * running after the keyboard controller's pulse, which was the only way
 * tried).  The FADT's register comes first, as the operating systems the
 * firmware is written for use it; on the Latitude 5330 it is a request to
 * firmware (0x73 written to the SMI command port 0xb2).
 */
static void
reset_sequence(
	int report)
{
#if CONFIG_DRIVER_ACPI
	int error;

	/* The FADT's reset register, when ACPI names one; a reset that works takes effect within the wait. */
	error = drv_acpi_reset_machine();
	if (error == 0) {
		reboot_wait(REBOOT_WAIT_US);
		if (report != 0)
			kern_logf("platform: reboot: the ACPI reset register did not reset the machine\n");
	}
#endif

	/* The chipset's reset control register. */
	reset_control_reset();
	if (report != 0)
		kern_logf("platform: reboot: the reset control register did not reset the machine\n");

	/* The keyboard controller's reset line, then a halt in case that fails too. */
	keyboard_reset();
	kern_platform_halt();
}

/*
 * Reboots the machine: through the FADT's reset register, then the
 * chipset's reset control register, then the keyboard controller, and
 * halts when none of them reset it.
 */
void
kern_platform_reboot(
	void)
{
	/* Reports each attempt that did not take effect. */
	reset_sequence(1);
}

/*
 * Resets the machine after a panic by the same ways as a reboot, without
 * the log: it takes no lock and writes nothing.
 */
void
kern_platform_panic_reset(
	void)
{
	/* The log may be locked by a CPU that was stopped, so nothing is written. */
	reset_sequence(0);
}

/* Spins for a time, by the monotonic counter, or by a bounded count of port reads when there is none. */
static void
reboot_wait(
	uint64_t microseconds)
{
	uint64_t start;
	uint64_t now;
	uint64_t frequency;
	uint64_t rate;
	uint64_t span;
	uint64_t spin;
	bool available;

	/* The counter and its rate. */
	available = kern_rtc_read_counter(&start, &frequency);
	if (!available || frequency == 0U) {
		/* Without them, one read of an unused port takes about a microsecond on the PC buses. */
		for (spin = 0U; spin < microseconds; spin++)
			(void)port_read(0x80U);
		return;
	}

	/* The counts the wait lasts, rounded up. */
	span = (microseconds * frequency + 999999U) / 1000000U;

	/* Spins until they have passed; a counter that fails or changes rate ends the wait. */
	for (;;) {
		available = kern_rtc_read_counter(&now, &rate);
		if (!available || rate != frequency)
			return;
		if (now - start >= span)
			return;
	}
}

/*
 * Resets the machine through the chipset's reset control register: a
 * system reset with the power cycled, started by the rising edge of
 * RST_CPU, then waits for it.
 */
static void
reset_control_reset(void)
{
	uint8_t control;

	/* The register's other bits are kept; the reset's own bits start clear. */
	control = port_read(RESET_CONTROL_PORT);
	control &= (uint8_t)~(RESET_CONTROL_SYS_RST | RESET_CONTROL_RST_CPU | RESET_CONTROL_FULL_RST);

	/* A system reset with the power cycled is chosen first, then started by RST_CPU's rising edge. */
	port_write(RESET_CONTROL_PORT, (uint8_t)(control | RESET_CONTROL_SYS_RST | RESET_CONTROL_FULL_RST));
	reboot_wait(50U);
	port_write(RESET_CONTROL_PORT, (uint8_t)(control | RESET_CONTROL_SYS_RST | RESET_CONTROL_RST_CPU | RESET_CONTROL_FULL_RST));

	/* A reset that works takes effect within the wait. */
	reboot_wait(REBOOT_WAIT_US);
}

/* Pulses the CPU's reset line through the keyboard controller, then waits for it. */
static void
keyboard_reset(void)
{
	unsigned spin;
	uint8_t status;

	/* Waits a bounded time for the controller's input buffer to drain. */
	for (spin = 0U; spin < KBC_DRAIN_SPINS; spin++) {
		status = port_read(KBC_PORT);
		if ((status & KBC_STATUS_INPUT_FULL) == 0U)
			break;
	}

	/* The pulse; a reset that works takes effect within the wait. */
	port_write(KBC_PORT, KBC_PULSE_RESET);
	reboot_wait(REBOOT_WAIT_US);
}

/* Reads one byte from an I/O port. */
static uint8_t
port_read(
	uint16_t port)
{
	uint8_t value;

	/* The byte the port gives. */
	__asm__ volatile("inb %1,%0" : "=a"(value) : "Nd"(port));
	return value;
}

/* Writes one byte to an I/O port. */
static void
port_write(
	uint16_t port,
	uint8_t value)
{
	/* The byte goes to the port. */
	__asm__ volatile("outb %0,%1" : : "a"(value), "Nd"(port));
}

/*
 * Puts the lines the hardware layer's early console printed in the kernel's
 * log, once the kernel's console has taken the screen over.
 *
 * The log has the kernel's own lines already, and the screen has these
 * lines, so they go to the ring only, between two lines that say what they
 * are.  The banner the hardware layer drew first is the log's first record
 * already, so it is left out here.  Nothing is done while the early console
 * still has the screen: its copy keeps growing then, and is read when the
 * console is published.
 */
static void
log_early_console(void)
{
	const uint32_t *lost;
	const char *text;
	const char *banner;
	size_t length;
	size_t banner_length;
	int difference;
	int drawn;
	int error;

	/* The copy is complete only after the kernel's console is published. */
	if (kern_log_console_current() == NULL)
		return;

	/* A machine whose hardware layer keeps no copy, or a copy with nothing in it, has nothing to add. */
	text = hal_get_arch_handoff("pcat.console-log");
	if (text == NULL)
		return;

	/* The log holds the banner from its start. */
	drawn = kern_boot_banner_drawn();
	if (drawn) {
		banner = kern_boot_banner();
		banner_length = kern_strlen(banner);
		difference = kern_strncmp(text, banner, banner_length);
		if (difference == 0)
			text += banner_length;
	}

	/* A copy with nothing more in it adds nothing. */
	if (text[0] == '\0')
		return;
	lost = hal_get_arch_handoff("pcat.console-log-lost");
	length = kern_strlen(text);

	/* The lines, between two lines that name them. */
	kern_logf_debug(KERN_LOG_CLASS_HAL, "hal: the early console's lines follow (%u bytes, %u not kept)\n",
	    (unsigned)length, lost != NULL ? (unsigned)*lost : 0U);
	error = kern_log_write_unblocked(text, length);
	if (error != 0)
		kern_logf("hal: the early console's lines were not logged (%d)\n", error);

	/* The closing line starts on a line of its own. */
	if (error == 0 && text[length - 1U] != '\n')
		(void)kern_log_write_unblocked("\n", 1U);
	kern_logf_debug(KERN_LOG_CLASS_HAL, "hal: end of the early console's lines\n");
}

/* Probes the NVMe namespaces and the SATA disks behind AHCI. */
static void
probe_fixed_disks(
	void)
{
	/* The NVMe namespaces. */
#if CONFIG_DRIVER_PCI_NVME
	drv_pci_nvme_probe_namespaces();
#endif

	/* The SATA disks behind AHCI. */
#if CONFIG_DRIVER_PCI_AHCI
	drv_pci_ahci_probe_ports();
#endif

	/* The SD cards attached via ACPI (e.g. Intel Atom / Moorefield PNP0D40). */
#if CONFIG_DRIVER_ACPI_SDHCI
	if (drv_sdhci_acpi_probe != NULL)
		(void)drv_sdhci_acpi_probe();
#endif
}

/*
 * Copies the serial of the FAT the loader was started from, as boot0=UUID=
 * gives it on the boot command line.  Reports 0 when the line names none.
 */
static int
boot_fat_uuid(
	char *uuid,
	size_t size)
{
	const char *line;
	const char *cursor;
	size_t prefix;
	size_t length;
	int differs;

	/* The command line the loader handed over. */
	line = hal_get_arch_handoff("boot.command-line");
	if (line == NULL)
		return 0;

	/* Looks for the parameter at the start of each word. */
	prefix = kern_strlen(BOOT_FAT_PARAMETER);
	for (cursor = line;
	     *cursor != '\0';
	     cursor++) {
		/* Only the start of the line or of a word can begin a parameter. */
		if (cursor != line && cursor[-1] != ' ')
			continue;

		differs = kern_strncmp(cursor, BOOT_FAT_PARAMETER, prefix);
		if (differs != 0)
			continue;

		/* The serial runs to the end of the word. */
		cursor += prefix;
		length = 0;
		while (cursor[length] != '\0' && cursor[length] != ' ')
			length++;

		/* A serial that is empty or longer than any FAT's is not one. */
		if (length == 0 || length >= size)
			return 0;

		kern_memcpy(uuid, cursor, length);
		uuid[length] = '\0';

		/* Succeeded: the line names the boot FAT. */
		return 1;
	}

	/* The line names no boot FAT. */
	return 0;
}

/*
 * Waits a bounded time for the disk that holds the boot FAT, looking again
 * each time another disk arrives.
 */
static void
wait_for_boot_disk(
	const char *uuid)
{
	uint64_t deadline;
	unsigned seen;
	unsigned count;
	int present;

	/* The disks found so far may already hold it. */
	seen = disk_count();
	present = boot_disk_present(uuid);
	if (present)
		return;

	/* Waits while it is missing, looking again when the number of disks changes. */
	deadline = clock_ticks() + kern_ms_to_ticks(BOOT_STORAGE_WAIT_SECONDS * 1000U);
	kern_logf("boot: waiting up to 5 seconds for the boot disk (FAT %s)\n", uuid);
	while (!present && clock_ticks() < deadline) {
		sched_yield();

		/* Only a new disk can bring the boot FAT. */
		count = disk_count();
		if (count == seen)
			continue;

		seen = count;
		present = boot_disk_present(uuid);
	}

	/*
	 * The VFS decides what the missing boot FAT means: it stops the boot
	 * only if a parameter takes a file from it.
	 */
	if (!present) {
		kern_logf("boot: boot-storage wait expired\n");
		return;
	}

	/* Notes when the boot disk came. */
	kern_log_boot_step("the boot disk is found");
}

/* Reports whether any whole disk found so far has a partition holding the boot FAT. */
static int
boot_disk_present(
	const char *uuid)
{
	struct disk *disk;
	unsigned index;
	int holds;

	/* Each whole disk; the partitions are not published yet. */
	for (index = 0; index < disk_count(); index++) {
		disk = disk_at(index);
		if (disk == NULL)
			continue;

		/* A partition already published is looked at through its disk. */
		holds = 0;
		if ((disk->d_flags & DISK_PARTITION) == 0)
			holds = disk_holds_boot_fat(disk, uuid);
		disk_release(disk);

		/* This disk holds it. */
		if (holds)
			return 1;
	}

	/* No disk found so far holds it. */
	return 0;
}

/* Reports whether one of a disk's partitions starts with the boot FAT's boot sector. */
static int
disk_holds_boot_fat(
	struct disk *disk,
	const char *uuid)
{
	uint8_t *sector;
	unsigned index;
	int count;
	int error;
	int holds;

	/* A disk whose blocks are smaller than a boot sector holds no FAT. */
	if (disk->d_block_size < FAT_SECTOR_SIGNATURE_OFFSET + 2U)
		return 0;

	/* The partition table; a disk without one holds no partition. */
	count = partition_scan(disk, boot_disk_entries, BOOT_DISK_PARTITIONS);
	if (count <= 0)
		return 0;

	/* Room for one block. */
	sector = kern_malloc(disk->d_block_size);
	if (sector == NULL)
		return 0;

	/* The first block of each partition. */
	holds = 0;
	for (index = 0; index < (unsigned)count; index++) {
		/* An empty partition has no boot sector. */
		if (boot_disk_entries[index].p_block_count == 0)
			continue;

		error = disk_read_direct(disk, boot_disk_entries[index].p_data_block, 1U, sector);
		if (error != 0)
			continue;

		/* The FAT12 and FAT16 place of the serial, then the FAT32 one. */
		holds = sector_holds_boot_fat(sector, FAT_SIGNATURE_OFFSET_16, uuid);
		if (holds)
			break;

		holds = sector_holds_boot_fat(sector, FAT_SIGNATURE_OFFSET_32, uuid);
		if (holds)
			break;
	}

	kern_free(sector);

	/* Reports whether a partition held it. */
	if (holds)
		return 1;

	/* None of its partitions does. */
	return 0;
}

/*
 * Reports whether a boot sector carries the extended boot signature at the
 * given place and, after it, the volume serial the loader named.
 */
static int
sector_holds_boot_fat(
	const uint8_t *sector,
	unsigned signature_offset,
	const char *uuid)
{
	char serial[BOOT_FAT_UUID_MAX];
	const uint8_t *bytes;
	uint32_t value;
	unsigned index;
	char left;
	char right;

	/* A boot sector ends with 55 AA. */
	if (sector[FAT_SECTOR_SIGNATURE_OFFSET] != 0x55U)
		return 0;
	if (sector[FAT_SECTOR_SIGNATURE_OFFSET + 1U] != 0xaaU)
		return 0;

	/* Without the extended signature there is no serial. */
	if (sector[signature_offset] != FAT_EXTENDED_SIGNATURE)
		return 0;

	/* The serial, little-endian, in the XXXX-XXXX form the loader writes. */
	bytes = sector + signature_offset + 1U;
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;
	(void)kern_snprintf(serial, sizeof(serial), "%04X-%04X",
	    (unsigned)(value >> 16),
	    (unsigned)(value & 0xffffU));

	/* Compares it with the named one, letters in either case. */
	for (index = 0; serial[index] != '\0'; index++) {
		left = serial[index];
		right = uuid[index];
		if (left >= 'a' && left <= 'f')
			left = (char)(left - 'a' + 'A');
		if (right >= 'a' && right <= 'f')
			right = (char)(right - 'a' + 'A');
		if (left != right)
			return 0;
	}

	/* The named serial must end where this one does. */
	if (uuid[index] != '\0')
		return 0;

	/* Succeeded: this is the boot FAT. */
	return 1;
}
