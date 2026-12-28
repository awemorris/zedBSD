/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The binding of the Moonphaser SoC v1 (mp1).
 *
 * The console is a teletype on the board's UART: the hardware layer writes
 * its output to the firmware's console, the UART driver takes it over once
 * the device tree has described the UART, and the UART's receive interrupt
 * types what arrives into it.
 *
 * The board publishes one boot device: the initial ramdisk the firmware
 * loaded, when there is one, or else the SD card in the slot.  The ramdisk
 * holds a GPT disk image whose only partition is the UFS root, so the
 * kernel's root search finds the root as on any GPT disk.  The card is
 * published beside the ramdisk as well.  The Ethernet MAC the device tree
 * describes is published as en0.  The PCI Express root port the device tree
 * describes is brought up, and the drivers of the device below it are bound.
 * Halting, rebooting and powering off go through the hardware layer.
 */

#include <stddef.h>
#include <stdint.h>

#include <hal/hal.h>
#if CONFIG_DRIVER_FDT_GHCI
#include "drivers/gpu/ghci/fdt-attach.h"
#endif
#include <drivers/disklabel/disklabel.h>
#include <drivers/generic/fdt.h>
#include <drivers/generic/ramdisk.h>
#include <drivers/generic/serial-console.h>
#include <drivers/serial/ns16550.h>
#include <drivers/serial/uart-line.h>
#if CONFIG_DRIVER_MP1_SDIO
#include <drivers/platform/mp1/mp1-mmc.h>
#endif
#if CONFIG_DRIVER_MP1_ETHERNET
#include <drivers/platform/mp1/mp1-ethernet.h>
#endif
#if CONFIG_DRIVER_MP1_PCIE
#include <drivers/platform/mp1/mp1-pcie.h>
#endif
#include <kern/boot.h>
#include <kern/disk.h>
#include <kern/klog.h>
#include <kern/partition.h>
#include <kern/platform.h>
#include <kern/pmem.h>
#include <kern/text-display.h>
#include <kern/tty.h>

/*
 * How much of memory at the device tree's address may be read.  The
 * hardware layer bounds the tree it accepts the same way.
 */
#define MP1_FDT_READ_LIMIT	(2U * 1024U * 1024U)

/* The block size the ramdisk is cut into; a disk image is laid out in it. */
#define MP1_BLOCK_SIZE		512U

/* The BIOS-style id the boot device has, the one the handoff names. */
#define MP1_BOOT_ID		0x80U

#ifndef MP1_DMA_DEFAULT_COHERENT
/*
 * Whether a device's DMA is coherent with the CPU's caches when neither its
 * node nor a parent of it says: it is not, since the SoC's DMA masters go
 * straight to memory, past the caches.
 */
#define MP1_DMA_DEFAULT_COHERENT	0
#endif

/* Marks a parameter that the kernel's platform interface passes but this board does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The device tree the hardware layer kept, opened once by
 * kern_platform_init() and read by the probes that follow it.  The blob it
 * refers to stays in place for the life of the system.
 */
static struct drv_fdt tree;

/* Nonzero when tree was opened; set with it, before any probe runs. */
static int tree_open;

/*
 * The UART the console reads, filled by kern_platform_init() before any
 * interrupt is on and kept for the life of the system, since its interrupt
 * handler reads it.
 */
static struct drv_ns16550 uart;

/*
 * Nonzero when the device tree described the UART and uart was filled;
 * without it the console is output only.  Set with uart.
 */
static int uart_present;

/*
 * The ramdisk's disk, published by kern_platform_init() and kept for the
 * life of the system; NULL when the firmware loaded no ramdisk.
 */
static struct disk *ramdisk;

#if CONFIG_DRIVER_MP1_SDIO
/*
 * The SD card's disk, published by kern_platform_init() and kept for the
 * life of the system; NULL when the slot is empty or the card failed.
 */
static struct disk *sd_card;
#endif

static void open_tree(void);
static void probe_uart(void);
static int publish_ramdisk(void);
#if CONFIG_DRIVER_MP1_SDIO
static void attach_sd_card(void);
#endif
#if CONFIG_DRIVER_MP1_ETHERNET
static void attach_ethernet(void);
#endif
#if CONFIG_DRIVER_MP1_PCIE
static void attach_pcie(void);
#endif
#if CONFIG_DRIVER_FDT_GHCI
static void attach_gpu(void);
#endif
static void console_uart_putc(int character);

/*
 * Publishes the boot device of the board: the ramdisk, or the SD card when
 * there is no ramdisk.
 *
 * Returns the number of devices published.
 */
size_t
kern_platform_init(
	const struct kern_boot_handoff *handoff,
	struct kern_boot_device *devices,
	size_t capacity)
{
	struct kern_boot_device *device;
	size_t index;
	int error;

	/* Rejects a handoff that is not the common record. */
	if (handoff == NULL || devices == NULL || capacity == 0)
		return 0;
	if (handoff->magic != KERN_HANDOFF_MAGIC)
		return 0;
	if (handoff->version != KERN_HANDOFF_VERSION_MULTIBOOT)
		return 0;
	if (handoff->size < sizeof(*handoff))
		return 0;

	/* Publishes the teletype as /dev/console's output. */
	drv_serial_console_init();

	/* Opens the device tree the probes read. */
	open_tree();

	/* Finds the UART the console will read once input starts. */
	probe_uart();

	/* Selects the partition scheme that tells GPT from MBR: the ramdisk's image is a GPT disk. */
	partition_set_scheme(&drv_partition_scheme_pcat_auto);

	/* Starts the disk registry empty, before any disk is published. */
	disk_registry_reset();

	/* Publishes the ramdisk, the boot device. */
	error = publish_ramdisk();

#if CONFIG_DRIVER_MP1_SDIO
	/* Publishes the SD card beside it. */
	attach_sd_card();

	/* Without the ramdisk the SD card is the boot device, if there is one. */
	if (error != 0 && sd_card == NULL)
		return 0;

	/* Says which disk the boot device is when there is no ramdisk. */
	if (error != 0)
		kern_logf("mp1: no ramdisk; the boot device is %s\n", sd_card->d_name);
#else
	/* Without the ramdisk the board has no boot device. */
	if (error != 0)
		return 0;
#endif

#if CONFIG_DRIVER_MP1_ETHERNET
	/* Publishes the Ethernet interface the device tree describes, after the disks. */
	attach_ethernet();
#endif

#if CONFIG_DRIVER_MP1_PCIE
	/* Brings up the PCI Express root port the device tree describes, after the disks. */
	attach_pcie();
#endif

#if CONFIG_DRIVER_FDT_GHCI
	/* Starts the GPU the device tree describes, after the disks. */
	attach_gpu();
#endif

	/* Describes the boot device the handoff names. */
	device = &devices[0];
	device->device_class = KERN_DEV_SD;
	device->display_index = 0;
	device->bios_id = MP1_BOOT_ID;
	device->flags = KERN_DEV_PRESENT;
	if (handoff->boot_bios_id == MP1_BOOT_ID)
		device->flags |= KERN_DEV_BOOT_ORIGIN;
	device->sector_size = MP1_BLOCK_SIZE;
	device->cylinders = 0;
	device->heads = 0;
	device->sectors = 0;
	device->controller_location = 0;

	/* Clears the record's reserved bytes. */
	for (index = 0; index < sizeof(device->reserved); index++)
		device->reserved[index] = 0;

	/* Succeeded: the single published device. */
	return 1;
}

/*
 * Finishes device discovery once interrupts are enabled: what waits behind
 * the PCI Express root port's USB ports and NVMe controllers is found now.
 */
void
kern_platform_refresh_devices(
	const struct kern_boot_device *devices,
	size_t count)
{
	UNUSED_PARAMETER(devices);
	UNUSED_PARAMETER(count);

#if CONFIG_DRIVER_MP1_PCIE
	/* Looks behind the root port now that its interrupts arrive. */
	drv_mp1_pcie_refresh();
#endif
}

/*
 * Starts typing what the UART receives into the console.
 */
int
kern_platform_input_init(
	void)
{
	int error;

#if CONFIG_DRIVER_MP1_PCIE
	/* Lets the USB keyboards and mice type, with or without a UART. */
	drv_mp1_pcie_input_ready();
#endif

	/* A board without a UART in its tree has no input. */
	if (!uart_present)
		return 0;

	/* Has the UART's receive interrupt feed the console. */
	error = drv_ns16550_start_input(&uart, drv_serial_console_receive);
	if (error != 0) {
		kern_logf("mp1: serial input unavailable (%d)\n", error);
		return error;
	}

	/* Shows the console's terminals the serial line, so that they can read and change its settings. */
	drv_ns16550_line_init(&uart, uart.clock_hz, uart.fallback_baud);
	tty_console_set_line(&drv_ns16550_line_ops, &uart);

	/* Succeeded: the serial line types into the console. */
	return 0;
}

/*
 * Resolves the published boot device to the ramdisk, or to the SD card when
 * there is no ramdisk.
 */
struct disk *
kern_platform_block_device(
	const struct kern_boot_device *device)
{
	/* Only the boot device has a disk. */
	if (device == NULL || device->device_class != KERN_DEV_SD)
		return NULL;

#if CONFIG_DRIVER_MP1_SDIO
	/* The ramdisk, when the firmware loaded one. */
	if (ramdisk != NULL)
		return ramdisk;

	/* Succeeded: the SD card, or none when the slot is empty. */
	return sd_card;
#else
	/* Succeeded: the ramdisk, or none when the firmware loaded none. */
	return ramdisk;
#endif
}

/*
 * Writes a debug string to the early console.
 */
void
kern_platform_debug_write(
	const char *text)
{
	void (*console)(int character);

	/* Ignores a missing string. */
	if (text == NULL)
		return;

	/*
	 * Writes nothing once the kernel's console is published: the log
	 * already wrote the record there, UART included.
	 */
	console = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (console != NULL)
		return;

	/* Emits every byte through the hardware layer. */
	while (*text != '\0') {
		hal_putc((unsigned char)*text);
		text++;
	}
}

/*
 * Halts the machine permanently.
 */
void
kern_platform_halt(
	void)
{
	/* Halts with interrupts disabled. */
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
}

/*
 * Turns the power off through the firmware, halting if that returns.
 */
int
kern_platform_poweroff(
	void)
{
	/* The hardware layer's power-off does not return when the firmware can turn the power off. */
	hal_poweroff();
	for (;;)
		hal_halt();
}

/*
 * Reboots the machine through the firmware.
 */
void
kern_platform_reboot(
	void)
{
	/* Halts in case the reset request returns. */
	hal_reset();
	for (;;)
		hal_halt();
}

/*
 * Resets the machine after a panic through the hardware layer, halting if
 * that returns.
 *
 * It takes no lock, writes no log and allocates nothing, as the panic path
 * requires.
 */
void
kern_platform_panic_reset(
	void)
{
	/* Halts in case the reset request returns. */
	hal_reset();
	for (;;)
		hal_halt();
}

#if CONFIG_DRIVER_FDT_GHCI
/*
 * Stops the GPU before a shutdown or reboot, so that it no longer reads or
 * writes memory when the machine resets.
 */
void
kern_platform_shutdown_prepare(
	void)
{
	/* The display, the interrupts and the processor of the GPU stop. */
	drv_ghci_fdt_shutdown();
}
#endif

/*
 * Opens the device tree the hardware layer kept.
 *
 * A tree that cannot be read leaves tree_open clear; the boot goes on.
 */
static void
open_tree(
	void)
{
	const uint64_t *fdt_range;
	const void *blob;
	int error;

	/* Finds the device tree's physical range the hardware layer kept. */
	fdt_range = hal_get_arch_handoff("riscv64.fdt");
	if (fdt_range == NULL) {
		kern_logf("mp1: no device tree was handed over\n");
		return;
	}

	/* Finds the tree in the direct map. */
	blob = kern_pmem_to_kernel((hal_physaddr_t)fdt_range[0]);
	if (blob == NULL) {
		kern_logf("mp1: device tree at %llx, %llu bytes, is outside managed memory\n",
			  (unsigned long long)fdt_range[0],
			  (unsigned long long)fdt_range[1]);
		return;
	}

	/* Refuses a tree whose header does not check out. */
	error = drv_fdt_open(&tree, blob, MP1_FDT_READ_LIMIT);
	if (error != 0) {
		kern_logf("mp1: unreadable device tree (%d)\n", error);
		return;
	}

	/* Lets the probes read the tree. */
	tree_open = 1;
}

/*
 * Finds the UART the device tree describes, for the console's input.
 *
 * A tree that cannot be read, or one without a UART, leaves the console
 * output only; the boot goes on.
 */
static void
probe_uart(
	void)
{
	int error;

	/* Leaves the console to the firmware when there is no tree. */
	if (!tree_open)
		return;

	/* Maps the UART the tree describes. */
	error = drv_ns16550_probe(&tree, &uart);
	if (error != 0) {
		kern_logf("mp1: no serial port (%d)\n", error);
		return;
	}

	/* Remembers the speed the tree names for the line, for the terminal to report until it can read it. */
	uart.fallback_baud = drv_fdt_stdout_baud(&tree);
	if (uart.fallback_baud == 0U)
		uart.fallback_baud = DRV_UART_BAUD_DEFAULT;

	/* Keeps the UART for the input start and reports where it is. */
	uart_present = 1;
	kern_logf("mp1: serial port at %llx, interrupt %d\n",
		  (unsigned long long)uart.physical,
		  uart.irq);

	/* Has the console's output, and the kernel's own, go through the UART driver from now on. */
	drv_serial_console_set_output(console_uart_putc);
}

/*
 * Writes one character of the console to its UART, ending each line with
 * a carriage return as the firmware's console did.  Never sleeps.
 */
static void
console_uart_putc(
	int character)
{
	/* A new line returns the carriage first. */
	if (character == '\n')
		drv_ns16550_putc_polled(&uart, (uint8_t)'\r');

	/* The character itself. */
	drv_ns16550_putc_polled(&uart, (uint8_t)character);
}

/*
 * Publishes the initial ramdisk the firmware loaded as a disk.
 *
 * Returns 0, ENOENT when the firmware loaded none, or another errno.
 */
static int
publish_ramdisk(
	void)
{
	const uint64_t *initrd_range;
	uint64_t physical;
	uint64_t size;
	uint8_t *first;
	uint8_t *last;
	int error;

	/* Finds the ramdisk's physical range; none means no boot device. */
	initrd_range = hal_get_arch_handoff("riscv64.initrd");
	if (initrd_range == NULL)
		return ENOENT;
	physical = initrd_range[0];
	size = initrd_range[1];

	/* Uses whole blocks only; a tail shorter than a block holds no data of the image. */
	size -= size % MP1_BLOCK_SIZE;
	if (size == 0)
		return ENOENT;

	/*
	 * Finds the ramdisk in the direct map.  RAM is mapped in one piece,
	 * so the range is usable when both its ends are in managed RAM and
	 * their aliases are as far apart as the addresses.
	 */
	first = kern_pmem_to_kernel((hal_physaddr_t)physical);
	if (first == NULL)
		goto unusable;
	last = kern_pmem_to_kernel((hal_physaddr_t)(physical + size - 1));
	if (last == NULL)
		goto unusable;
	if ((uint64_t)(last - first) != size - 1)
		goto unusable;

	/* Publishes the memory as the ramdisk's disk. */
	error = drv_ramdisk_create("ram0", first, size, &ramdisk);
	if (error != 0) {
		kern_logf("mp1: ramdisk unavailable (%d)\n", error);
		return error;
	}

	/* Reports the ramdisk's size and place. */
	kern_logf("mp1: ramdisk ram0 %llu KiB at %llx\n",
		  (unsigned long long)(size / 1024U),
		  (unsigned long long)physical);

	/* Succeeded: the ramdisk is a disk. */
	return 0;

unusable:
	/* Says which range was refused; otherwise the board only lacks a boot device. */
	kern_logf("mp1: ramdisk at %llx, %llu bytes, is not in one piece of managed memory\n",
		  (unsigned long long)physical,
		  (unsigned long long)size);
	return EFAULT;
}

#if CONFIG_DRIVER_MP1_SDIO
/*
 * Brings up the SD card slot the device tree describes and publishes its
 * card as a disk.
 *
 * A tree without the slot says nothing; a slot that fails is reported and
 * leaves the board without the card's disk.  The boot goes on either way.
 */
static void
attach_sd_card(
	void)
{
	int error;

	/* Without the tree there is no slot to find. */
	if (!tree_open)
		return;

	/* Brings the slot and its card up. */
	error = drv_mp1_mmc_attach(&tree, &sd_card);
	if (error != 0) {
		sd_card = NULL;
		if (error != ENOENT)
			kern_logf("mp1: no SD card (%d)\n", error);
		return;
	}

	/* Succeeded: the card is a disk. */
	kern_logf("mp1: SD card is %s\n", sd_card->d_name);
}
#endif

#if CONFIG_DRIVER_MP1_ETHERNET
/*
 * Brings up the Ethernet MAC the device tree describes as en0.
 *
 * A tree without one says nothing, and the driver reports a MAC that does not
 * start.  The boot goes on either way.
 */
static void
attach_ethernet(
	void)
{
	/* Without the tree there is no MAC to find. */
	if (!tree_open)
		return;

	/* The driver logs every failure but a tree without the MAC. */
	(void)drv_mp1_ethernet_attach(&tree, MP1_DMA_DEFAULT_COHERENT);
}
#endif

#if CONFIG_DRIVER_MP1_PCIE
/*
 * Brings up the PCI Express root port the device tree describes and binds the
 * drivers of the device below it.
 *
 * A tree without one says nothing, and the driver reports a root port that
 * does not start.  The boot goes on either way.
 */
static void
attach_pcie(
	void)
{
	/* Without the tree there is no root port to find. */
	if (!tree_open)
		return;

	/* The driver logs every failure but a tree without the root port. */
	(void)drv_mp1_pcie_init(&tree, MP1_DMA_DEFAULT_COHERENT);
}
#endif

#if CONFIG_DRIVER_FDT_GHCI
/*
 * Starts the GPU the device tree describes.
 *
 * A tree without one, or with it switched off, says nothing; a GPU that does
 * not start is reported and leaves the board without it.  The boot goes on
 * either way.
 */
static void
attach_gpu(
	void)
{
	int error;

	/* Without the tree there is no GPU to find. */
	if (!tree_open)
		return;

	/* Starts the GPU. */
	error = drv_ghci_fdt_attach(&tree);
	if (error != 0 && error != ENOENT)
		kern_logf("mp1: no GPU (%d)\n", error);
}
#endif
