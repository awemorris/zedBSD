/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device tree binding of GHCI: a node compatible with lumiere,mp1-gpu,
 * whose first reg range holds the register window and whose one interrupt
 * is a level, active-high line.
 *
 * Only the node's status says whether there is a GPU: an SoC built without
 * one answers an access to the registers with a bus error, which stops the
 * kernel, so no register is touched to find out.  The GPU has no memory of
 * its own and reaches the processor's physical addresses; a node whose DMA
 * does not snoop the processor's caches has the processor reach host memory
 * through uncached views.
 *
 * The interrupt is taken by the start (through ghci_bus_ops) once the GPU
 * has been reset.  The SoC has no bus mastering switch, so the start's and
 * the stop's reset of the GPU is what ends its accesses to memory.
 *
 * The attach first puts the GPU through the SoC's reset line for it.  A
 * reset of the processors alone takes the memory interconnect with them but
 * not the GPU, so a GPU that was drawing waits for answers that never come,
 * and its own reset, which waits for its memory accesses to end, never ends.
 *
 * Values referenced: lumiere-gpu 191eea56 fw/mp1-bootloader/dts/mp1.dts
 * (the gpu node: its compatible, registers, interrupt, status and
 * lumiere,sysregs; the system controller's registers).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/fdt.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

#include "fdt-attach.h"
#include "ghci.h"

/* The node the driver binds. */
#define GPU_COMPATIBLE			"lumiere,mp1-gpu"

/*
 * The IDs the device is named by, Amaterrace's own: the tree names no
 * vendor, and the tools find a GHCI node by the ghci:<vendor>:<device> name.
 */
#define VENDOR_AMATERRACE		0x5441U
#define DEVICE_AMATERRACE		0x4748U

/* The register window the driver maps: one page, of which GHCI 1.0 uses the first 1 KiB. */
#define REGISTER_BYTES			0x1000U

/*
 * The system controller's reset control register: a set bit lets a block
 * run, a clear one holds it in reset.  The register window is one page.
 *
 * Values referenced: lumiere-gpu ff7b9ea9 rtl/soc/mp1/sysregs/mp_sysregs.v
 * (RESET_CTRL).
 */
#define SYSREGS_BYTES			0x1000U
#define SYSREGS_RESET_CONTROL		0x14U
#define SYSREGS_RESET_BITS		32U

/* How long the GPU is held in reset, and given to leave it, in milliseconds. */
#define RESET_HOLD_MS			2U

/* The tries at letting the handler go while it may still run on another processor, a millisecond apart. */
#define RELEASE_TRIES			1000U

/* Marks a parameter that the handler's interface passes but this binding does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The bus record of the node: its register window and its interrupt, with
 * the device it carries.  It lives from the attach to the end of the system;
 * a start that fails frees it unless its handler cannot be let go.
 */
struct ghci_fdt {
	struct ghci_device device;
	void *registers;
	int irq;
	int irq_registered;
};

/*
 * The started GPU, or NULL when there is none.  It is set by the one attach
 * while the platform starts, and read by the shutdown.
 */
static struct ghci_fdt *attached;

static int pulse_reset(const struct drv_fdt *fdt, uint32_t node);
static int read_interrupt(const struct drv_fdt *fdt, uint32_t node, int *irq);
static int interrupt_take(struct ghci_device *device);
static void handle_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);
static int interrupt_release(struct ghci_device *device);
static int bus_master(struct ghci_device *device, int on);

/*
 * The operations the start calls on the bus; they live as long as the
 * kernel.
 */
static const struct ghci_bus_ops ghci_fdt_bus_ops = {
	interrupt_take,
	interrupt_release,
	bus_master
};

/*
 * Starts the GPU the device tree describes.
 *
 * No register is touched unless the tree has the GPU's node and it is
 * enabled.
 */
int
drv_ghci_fdt_attach(
	const struct drv_fdt *fdt)
{
	struct ghci_fdt *bus;
	struct ghci_device *device;
	uint64_t address;
	uint64_t size;
	uint32_t node;
	bool enabled;
	int coherent;
	int irq;
	int error;

	/* Refuses no tree to read. */
	if (fdt == NULL)
		return EINVAL;

	/* One GPU is driven, and its record is kept. */
	if (attached != NULL)
		return EALREADY;

	/* Finds the GPU; a tree without it, or with it switched off, has none. */
	error = drv_fdt_find_compatible(fdt, GPU_COMPATIBLE, DRV_FDT_NO_NODE, &node);
	if (error != 0)
		return ENOENT;
	enabled = drv_fdt_node_enabled(fdt, node);
	if (!enabled)
		return ENOENT;

	/* Finds the registers, which must be a whole page at least, on a page's boundary. */
	error = drv_fdt_reg(fdt, node, 0U, &address, &size);
	if (error != 0)
		return ENXIO;
	if (size < REGISTER_BYTES)
		return ENXIO;
	if ((address & (REGISTER_BYTES - 1U)) != 0U)
		return ENXIO;

	/* Finds the interrupt line; the GPU is not polled, so a node without one is broken. */
	error = read_interrupt(fdt, node, &irq);
	if (error != 0)
		return error;

	/* Puts the GPU in its power-on state, whatever it was doing before this kernel. */
	error = pulse_reset(fdt, node);
	if (error != 0)
		return error;

	/* The bus record with the device. */
	bus = kern_calloc(1U, sizeof(*bus));
	if (bus == NULL)
		return ENOMEM;
	bus->irq = irq;

	/* Maps the first page of the registers, uncached. */
	error = kern_device_map(address, REGISTER_BYTES, KERN_DEVICE_UNCACHED, &bus->registers);
	if (error != 0) {
		kern_free(bus);
		return error;
	}

	/* Describes the device to the driver: the window, the IDs and the one range it decodes. */
	device = &bus->device;
	device->bus = bus;
	device->bus_ops = &ghci_fdt_bus_ops;
	device->pci_vendor = VENDOR_AMATERRACE;
	device->pci_device = DEVICE_AMATERRACE;
	device->registers = bus->registers;
	device->register_bytes = REGISTER_BYTES;
	device->bars[0].physical = address;
	device->bars[0].bytes = size;
	device->bar_count = 1U;

	/* A DMA that does not snoop the caches has the processor reach host memory uncached. */
	coherent = drv_fdt_dma_coherent(fdt, node, 0);
	device->host_uncached = 0;
	if (!coherent)
		device->host_uncached = 1;

	/* The SoC has no bus mastering switch to find on. */
	device->bus_master_found = 0;

	/* Starts the device: identify, reset, capabilities, ring, interrupt, registration. */
	error = ghci_device_start(device);
	if (error != 0) {
		/* A handler that may still run keeps the record it is given. */
		if (device->interrupt_taken) {
			kern_logf("ghci: %s: interrupt not let go; its record is kept\n", device->name);
			return error;
		}

		/* Gives back the mapping and the record. */
		(void)kern_device_unmap(bus->registers, REGISTER_BYTES);
		kern_free(bus);
		return error;
	}

	/* Succeeded: the node is a GHCI device, which the shutdown can stop. */
	attached = bus;
	return 0;
}

/*
 * Stops what the started GPU does before the machine restarts: the display,
 * the interrupts and the processor.
 */
void
drv_ghci_fdt_shutdown(
	void)
{
	/* A board without a started GPU has nothing to stop. */
	if (attached == NULL)
		return;

	/* Stops the GPU's accesses to memory. */
	ghci_device_quiet(&attached->device);
}

/*
 * Puts the GPU through the reset line its node names: lumiere,sysregs holds
 * the system controller's phandle and the GPU's bit in its reset control.
 *
 * The GPU may have accesses to memory under way: the interconnect ends them
 * in its place, so none of them stops the writes of the rest of the system.
 *
 * A node that names no line has none to use, which is no error.  Returns
 * ENXIO for a line the tree describes wrongly, or the error of the mapping.
 */
static int
pulse_reset(
	const struct drv_fdt *fdt,
	uint32_t node)
{
	const uint8_t *value;
	void *registers;
	volatile uint8_t *control;
	uint64_t address;
	uint64_t size;
	uint32_t length;
	uint32_t phandle;
	uint32_t bit;
	uint32_t controller;
	uint32_t running;
	int error;

	/* A GPU without the property is reset by its own register alone. */
	error = drv_fdt_property(fdt, node, "lumiere,sysregs", &value, &length);
	if (error != 0)
		return 0;

	/* The controller's phandle and the GPU's bit. */
	if (length < 8U)
		return ENXIO;
	phandle = (uint32_t)drv_fdt_cells_value(value, 0U, 1U);
	bit = (uint32_t)drv_fdt_cells_value(value, 1U, 1U);
	if (bit >= SYSREGS_RESET_BITS)
		return ENXIO;

	/* Finds the controller's registers. */
	error = drv_fdt_find_phandle(fdt, phandle, &controller);
	if (error != 0)
		return ENXIO;
	error = drv_fdt_reg(fdt, controller, 0U, &address, &size);
	if (error != 0)
		return ENXIO;
	if (size < SYSREGS_BYTES)
		return ENXIO;
	if ((address & (SYSREGS_BYTES - 1U)) != 0U)
		return ENXIO;

	/* Maps them for the time of the reset. */
	error = kern_device_map(address, SYSREGS_BYTES, KERN_DEVICE_UNCACHED, &registers);
	if (error != 0)
		return error;
	control = (volatile uint8_t *)registers + SYSREGS_RESET_CONTROL;

	/*
	 * Holds the GPU in reset, leaving the other blocks' bits; the read
	 * back makes sure the write arrived before the time is counted.
	 */
	running = kern_mmio_read32(control);
	kern_mmio_write32(control, running & ~(1U << bit));
	(void)kern_mmio_read32(control);
	ghci_sleep_ms(RESET_HOLD_MS);

	/* Lets it go, and gives it time to come out before its registers are read. */
	kern_mmio_write32(control, running | (1U << bit));
	(void)kern_mmio_read32(control);
	ghci_sleep_ms(RESET_HOLD_MS);

	/* Succeeded: the GPU is as it is after power on. */
	(void)kern_device_unmap(registers, SYSREGS_BYTES);
	return 0;
}

/* Reads the one cell of the node's interrupt, the line's number; ENXIO for none or zero. */
static int
read_interrupt(
	const struct drv_fdt *fdt,
	uint32_t node,
	int *irq)
{
	const uint8_t *value;
	uint32_t length;
	uint64_t line;
	int error;

	/* The property must hold a cell. */
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	if (error != 0)
		return ENXIO;
	if (length < 4U)
		return ENXIO;

	/* Line 0 names no source. */
	line = drv_fdt_cells_value(value, 0U, 1U);
	if (line == 0U)
		return ENXIO;

	/* Succeeded: the line's number. */
	*irq = (int)line;
	return 0;
}

/* Puts the handler on the node's line and lets the line be delivered. */
static int
interrupt_take(
	struct ghci_device *device)
{
	struct ghci_fdt *bus;
	int error;

	/* The interrupt, not the poll, serves the device from here. */
	bus = device->bus;
	device->polled = 0;

	/* The line is level and active high. */
	error = kern_irq_set_mode(bus->irq, KERN_IRQ_TRIGGER_LEVEL, KERN_IRQ_POLARITY_HIGH);
	if (error != 0)
		return error;

	/* The handler. */
	error = kern_irq_register(bus->irq, handle_interrupt, bus);
	if (error != 0)
		return error;
	bus->irq_registered = 1;

	/* Names the line for lsirq. */
	kern_irq_name(bus->irq, handle_interrupt, bus, "ghci");

	/* Lets the controller deliver the line. */
	kern_irq_unmask(bus->irq);

	/* Succeeded: the handler serves the GPU's interrupt. */
	return 0;
}

/* Serves the GPU's interrupt and ends it at the controller. */
static void
handle_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct ghci_fdt *bus;

	UNUSED_PARAMETER(irq);

	/* Finds the device the handler was installed for. */
	bus = argument;

	/* Does the GPU's work and clears its cause. */
	(void)ghci_cp_interrupt(&bus->device);

	/* The line is level: it ends only after the GPU stopped raising it. */
	kern_irq_send_eoi(acknowledge);
}

/*
 * Lets go of the handler.  A handler still running on another processor is
 * waited for a bounded time; returns 0, or EBUSY with the handler kept,
 * after which its argument must not be freed.
 */
static int
interrupt_release(
	struct ghci_device *device)
{
	struct ghci_fdt *bus;
	unsigned tries;
	int error;

	/* Nothing to let go of when no handler was installed. */
	bus = device->bus;
	if (!bus->irq_registered)
		return 0;

	/* Removes the handler, retried while it may still run. */
	error = 0;
	for (tries = 0U; tries < RELEASE_TRIES; tries++) {
		error = kern_irq_unregister(bus->irq, handle_interrupt, bus);
		if (error != EBUSY)
			break;
		ghci_sleep_ms(1U);
	}
	if (error == EBUSY)
		return EBUSY;
	bus->irq_registered = 0;

	/* Succeeded: no handler of the device is left. */
	return 0;
}

/*
 * Answers a request to turn bus mastering on or off.  The SoC has no switch:
 * the GPU always reaches memory, so off is refused, and a stop whose reset
 * did not end keeps the memory the GPU may still use.
 */
static int
bus_master(
	struct ghci_device *device,
	int on)
{
	UNUSED_PARAMETER(device);

	/* Only the GPU's reset ends its accesses. */
	if (!on)
		return ENOTSUP;

	/* Succeeded: the GPU reaches memory. */
	return 0;
}
