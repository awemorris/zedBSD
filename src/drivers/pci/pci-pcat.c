/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI Configuration Mechanism #1 host.
 */

#include <drivers/pci/pci-pcat.h>
#include <drivers/pci/pci.h>
#if CONFIG_DRIVER_ACPI
#include <drivers/acpi/acpi.h>
#endif
#include <uapi/errno.h>
#include <drivers/kapi/pmem.h>
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include "drivers/kapi/device-io.h"
#include "drivers/kapi/irq.h"
#include <drivers/kapi/kcrt.h>

#define PCI_CONFIG_ADDRESS 0x0cf8U
#define PCI_CONFIG_DATA 0x0cfcU

/*
 * The MSI-X capability's message control register and its table size, the
 * number of entries less one (PCI Local Bus Specification 3.0, the MSI-X
 * capability structure).
 */
#define PCAT_MSIX_CONTROL 0x02U
#define PCAT_MSIX_TABLE_SIZE 0x07ffU

/*
 * The default DMA address width of a PCI function, and the widest one a
 * driver may declare for its device.  Every function is a 32-bit DMA
 * master until its driver says otherwise from the device's capability.
 */
#define PCAT_DMA_DEFAULT_BITS 32U
#define PCAT_DMA_LIMIT_BITS 64U

/*
 * A DMA remapping unit's global status register, with its translation
 * enable status, and its protected memory enable register, with its enable
 * and region status (Intel Virtualization Technology for Directed I/O,
 * the register descriptions).  A unit the firmware left translating or
 * protecting memory decides which addresses a device may reach, so every
 * function then stays at the default width.
 */
#define VTD_REGISTERS_SIZE 0x1000U
#define VTD_GSTS 0x1cU
#define VTD_GSTS_TES 0x80000000U
#define VTD_PMEN 0x64U
#define VTD_PMEN_EPM 0x80000000U
#define VTD_PMEN_PRS 0x00000001U

/*
 * A PCI-to-PCI bridge's header type, and the registers of its secondary
 * and subordinate bus numbers (PCI-to-PCI Bridge Architecture
 * Specification, the type 1 configuration header).
 */
#define PCAT_HEADER_TYPE_MASK 0x7fU
#define PCAT_HEADER_TYPE_BRIDGE 0x01U
#define PCAT_BRIDGE_SECONDARY 0x19U
#define PCAT_BRIDGE_SUBORDINATE 0x1aU

#if CONFIG_DRIVER_ACPI
/*
 * A search for a bus number among the buses the PCI core already has: the
 * segment and the bus, and whether a root bus or a bridge already
 * presents it.
 */
struct pcat_bus_search {
	uint16_t segment;
	uint8_t number;
	bool taken;
};
#endif

static volatile unsigned config_lock;
static struct drv_dma_device *pcat_dma;
static uint32_t pci_small_mmio_next = 0xf0800000U;

struct pcat_bar_mapping {
	struct drv_pci_device *device;
	unsigned bar_index;
	uint64_t bus_address;
	size_t size;
	void *virtual_address;
	unsigned references;
	struct pcat_bar_mapping *next;
};

static struct pcat_bar_mapping *bar_mappings;

/*
 * The widest DMA address a driver may declare on a root bus of this host,
 * in bits.  drv_pci_pcat_init() reads the DMA remapping units once and
 * sets it before the first root bus is made; every root bus made later
 * takes the same value.
 */
static unsigned pcat_dma_limit;

#if defined(__x86_64__)
extern int amd64_acpi_ecam_address(uint16_t, uint8_t, uint8_t, uint8_t, uint64_t *);
extern int amd64_acpi_ecam_pointer(uint16_t, uint8_t, uint8_t, uint8_t, volatile uint8_t **);
extern int amd64_acpi_dmar_unit(unsigned, uint64_t *);
#endif

static int ecam_function_address(const struct drv_pci_address *address, uint64_t *result);
static unsigned pcat_dma_limit_bits(void);
static int pcat_config_read(void *context, const struct drv_pci_address *address, unsigned offset, unsigned width, uint32_t *result);
static int ecam_map(const struct drv_pci_address *address, volatile uint8_t **result);
static bool lock_enter(void);
static void port_write32(uint16_t port, uint32_t value);
static uint32_t address_value(const struct drv_pci_address *address, unsigned offset);
static uint32_t port_read32(uint16_t port);
static void lock_leave(bool enabled);
static int pcat_config_write(void *context, const struct drv_pci_address *address, unsigned offset, unsigned width, uint32_t value);
static int pcat_map_bar(void *context, struct drv_pci_device *device, const struct drv_pci_bar *bar, unsigned flags, struct drv_pci_mapping *mapping);
static void pcat_unmap_bar(void *context, struct drv_pci_mapping *mapping);
static int pcat_allocate_irqs(void *context, struct drv_pci_device *device, enum drv_pci_irq_type type, unsigned minimum, unsigned maximum, struct drv_pci_irq *irqs, unsigned *count);
static void pcat_free_irqs(void *context, struct drv_pci_device *device, struct drv_pci_irq *irqs, unsigned count);
#if CONFIG_DRIVER_ACPI
static int acpi_root_visit(const struct drv_acpi_pci_root *root, void *argument);
static bool bus_taken(uint16_t segment, uint8_t number);
static int root_bus_taken_visit(struct drv_pci_bus *bus, void *argument);
static int bridge_bus_taken_visit(struct drv_pci_device *device, void *argument);
#endif

/* Device operation and registration tables. */
static const struct drv_pci_bus_ops pcat_bus_ops = {
	.config_space_size = 4096,
	.config_read = pcat_config_read,
	.config_write = pcat_config_write,
	.map_bar = pcat_map_bar,
	.unmap_bar = pcat_unmap_bar,
	.allocate_irqs = pcat_allocate_irqs,
	.free_irqs = pcat_free_irqs,
#if CONFIG_DRIVER_ACPI
	/* The BARs the firmware left unassigned are placed once ACPI gives the windows (BUG-210). */
	.defer_unassigned = 1
#else
	.defer_unassigned = 0
#endif
};

/*
 * Implements the drv pci pcat init operation.
 */
int
drv_pci_pcat_init(
	void)
{
	int function_result;

#ifdef KERN_TEST_CHECKPOINTS
	uint32_t value0, value4;
	const struct drv_pci_address address0 = {0, 0, 0, 0};
	const struct drv_pci_address address4 = {0, 0, 4, 0};
#endif

	/* Describes what this bus can address for DMA. */
	const struct drv_dma_constraints constraints = {
		.address_bits = PCAT_DMA_DEFAULT_BITS,
		.max_segment_size = 16U * 1024U * 1024U,
		.segment_boundary = 0,
		.coherent = 1};
	struct drv_pci_bus *root;
	uint64_t ecam;
	int error;

	/* Checks the ecam function address result. */
	if (ecam_function_address(&(const struct drv_pci_address){0, 0, 0, 0},
				  &ecam) == 0) {
		kern_logf("pci: ECAM segment 0000 bus 00 at %08x:%08x\n",
			   (uint32_t)((uint64_t)ecam >> 32), (uint32_t)ecam);
	}

#ifdef KERN_TEST_CHECKPOINTS
	value0 = 0;
	value4 = 0;
	(void)pcat_config_read(NULL, &address0, 0, 4, &value0);
	(void)pcat_config_read(NULL, &address4, 0, 4, &value4);
	kern_logf("WS004 PCI CONFIG %08x %08x\n", value0, value4);
#endif

	/* Checks the operation status. */
	error = drv_dma_device_create(&constraints, &pcat_dma);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_pci_bus_create_root(0, 0, &pcat_bus_ops, NULL, pcat_dma,
					&root);
	if (error != 0) {
		(void)drv_dma_device_destroy(pcat_dma);

		/* Failed. */
		return error;
	}

	/* Lets a driver declare a wider DMA address where nothing remaps or guards memory. */
	pcat_dma_limit = pcat_dma_limit_bits();
	error = drv_pci_bus_set_dma_limit_bits(root, pcat_dma_limit);
	if (error != 0)
		return error;

	/* Obtains the drv pci scan all result. */
	function_result = drv_pci_scan_all();

	/* Returns the computed result. */
	return function_result;
}

#if CONFIG_DRIVER_ACPI
/*
 * Adds the root bus of every other host bridge the ACPI namespace lists, and scans it.
 *
 * drv_pci_pcat_init() makes only the root bus of segment 0, bus 0, and
 * the buses behind its bridges.  A processor with several PCIe root
 * complexes presents a root bus for each, which no bridge on bus 0 leads
 * to and only the namespace names.  Once the namespace is loaded, each
 * host bridge whose root bus the core does not have yet -- as a root bus,
 * or as a bus behind a bridge -- gets one, and the functions found there
 * are attached; those with an unassigned memory BAR wait for
 * drv_pci_pcat_assign_deferred() like those of bus 0.  A segment other
 * than 0 is reached only through ECAM, so a bridge of a segment the MCFG
 * table does not cover is passed over.
 *
 * Procedure referenced: Linux v6.19 drivers/acpi/pci_root.c
 * (acpi_pci_root_add: a root bus for every PNP0A03 or PNP0A08 device,
 * numbered by its _SEG and the bus range of its _CRS).
 */
void
drv_pci_pcat_add_acpi_roots(
	void)
{
	int error;

	/* A host that did not come up has no DMA owner to give the buses. */
	if (pcat_dma == NULL)
		return;

	/* Makes the root bus of each host bridge the core does not have yet. */
	error = drv_acpi_pci_root_foreach(acpi_root_visit, NULL);
	if (error != 0)
		kern_logf("pci: the ACPI host bridges could not be listed (%d)\n", error);
}
#endif

/*
 * Reports the widest DMA address a driver may declare for its function:
 * the full width, unless a DMA remapping unit is left translating or
 * protecting memory, or cannot be read.
 */
static unsigned
pcat_dma_limit_bits(
	void)
{
#if defined(__x86_64__)
	volatile uint8_t *registers;
	void *mapped;
	uint64_t base;
	uint32_t status;
	uint32_t protection;
	unsigned index;
	int found;
	int error;

	/* Each DMA remapping unit the firmware lists. */
	for (index = 0;; index++) {
		/* The unit's register base; past the last unit every one was quiet. */
		found = amd64_acpi_dmar_unit(index, &base);
		if (found == 0)
			break;
		if (found < 0) {
			kern_logf("pci: DMA remapping unit %u not known; DMA stays %u bits\n", index, PCAT_DMA_DEFAULT_BITS);
			return PCAT_DMA_DEFAULT_BITS;
		}

		/* Maps its registers. */
		error = kern_device_map(base, VTD_REGISTERS_SIZE, KERN_DEVICE_UNCACHED, &mapped);
		if (error != 0) {
			kern_logf("pci: DMA remapping unit at 0x%llx not mapped (%d); DMA stays %u bits\n",
				  (unsigned long long)base, error, PCAT_DMA_DEFAULT_BITS);
			return PCAT_DMA_DEFAULT_BITS;
		}

		/* Reads whether it translates and whether it guards memory regions. */
		registers = mapped;
		status = kern_mmio_read32(registers + VTD_GSTS);
		protection = kern_mmio_read32(registers + VTD_PMEN);
		(void)kern_device_unmap(mapped, VTD_REGISTERS_SIZE);
		kern_logf("pci: DMA remapping unit at 0x%llx status 0x%08x protection 0x%08x\n",
			  (unsigned long long)base, status, protection);

		/* A unit the firmware left on decides what a device reaches. */
		if ((status & VTD_GSTS_TES) != 0 || (protection & (VTD_PMEN_EPM | VTD_PMEN_PRS)) != 0) {
			kern_logf("pci: DMA remapping is on; DMA stays %u bits\n", PCAT_DMA_DEFAULT_BITS);
			return PCAT_DMA_DEFAULT_BITS;
		}
	}

	/* Succeeded: no unit remaps or guards memory. */
	return PCAT_DMA_LIMIT_BITS;
#else
	/* A 32-bit kernel keeps every function at the default width. */
	return PCAT_DMA_DEFAULT_BITS;
#endif
}

/* Supports the ecam function address operation. */
static int
ecam_function_address(
	const struct drv_pci_address *address,
	uint64_t *result)
{
#if defined(__x86_64__)
	int error;

	/* Obtains the amd64 acpi ecam address result. */
	error = amd64_acpi_ecam_address(address->segment,
						  address->bus, address->device,
						  address->function, result);

	/* Failed. */
	return error;

#else
	(void)address;
	(void)result;

	/* Returns the computed result. */
	return ENOTSUP;
#endif
}

/* Supports the pcat config read operation. */
static int
pcat_config_read(
	void *context,
	const struct drv_pci_address *address,
	unsigned offset,
	unsigned width,
	uint32_t *result)
{
	volatile uint8_t *base_local;
	volatile uint8_t *base_local1;
	int error;
	uint32_t value;
	bool enabled;

	(void)context;

	/* Handles the address availability. */
	if (address == NULL || result == NULL || address->device >= 32U ||
	    address->function >= 8U || offset + width > 4096U ||
	    (width != 1 && width != 2 && width != 4) ||
	    (width == 2 && (offset & 1U)) || (width == 4 && (offset & 3U))) {
		/* Failed. */
		return EINVAL;
	}

	/* Checks the current offset. */
	if (offset >= 256U || address->segment != 0) {
		/* Checks the operation status. */
		error = ecam_map(address, &base_local);
		if (error != 0)
			return error;

		/* Handles the width condition. */
		if (width == 1)
			value = base_local[offset];
		else if (width == 2)
			value = *(volatile uint16_t *)(base_local + offset);
		else
			value = *(volatile uint32_t *)(base_local + offset);
		*result = value;
		/* Succeeded. */
		return 0;
	}

	/* Checks the ecam map result. */
	if (ecam_map(address, &base_local1) == 0) {
		/* Handles the width condition. */
		if (width == 1)
			value = base_local1[offset];
		else if (width == 2)
			value = *(volatile uint16_t *)(base_local1 + offset);
		else
			value = *(volatile uint32_t *)(base_local1 + offset);
		*result = value;
		/* Succeeded. */
		return 0;
	}

	enabled = lock_enter();
	port_write32(PCI_CONFIG_ADDRESS, address_value(address, offset));
	value = port_read32(PCI_CONFIG_DATA);
	lock_leave(enabled);
	value >>= (offset & 3U) * 8U;

	/* Handles the width condition. */
	if (width == 1)
		value &= 0xffU;
	else if (width == 2)
		value &= 0xffffU;
	*result = value;
	/* Succeeded. */
	return 0;
}

/* Supports the ecam map operation. */
static int
ecam_map(
	const struct drv_pci_address *address,
	volatile uint8_t **result)
{
#if defined(__x86_64__)
	int error;

	/* Computes the function result. */
	error =
		amd64_acpi_ecam_pointer(address->segment, address->bus,
					address->device, address->function,
					result) == 0
			? 0
			: ENOTSUP;

	/* Failed. */
	return error;

#else
	(void)address;
	(void)result;

	/* Failed. */
	return ENOTSUP;
#endif
}

/* Supports the lock enter operation. */
static bool
lock_enter(
	void)
{
	bool enabled = kern_irq_disable();

	/* Continue while the operation condition remains true. */
	while (__atomic_exchange_n(&config_lock, 1U, __ATOMIC_ACQUIRE) != 0)
		__asm__ volatile("pause");

	/* Returns the computed result. */
	return enabled;
}

/* Supports the port write32 operation. */
static void
port_write32(
	uint16_t port,
	uint32_t value)
{
	__asm__ volatile("outl %0,%w1" : : "a"(value), "Nd"(port));
}

/* Supports the address value operation. */
static uint32_t
address_value(
	const struct drv_pci_address *address,
	unsigned offset)
{
	/* Returns the computed result. */
	return 0x80000000U | ((uint32_t)address->bus << 16) |
	       ((uint32_t)address->device << 11) |
	       ((uint32_t)address->function << 8) | (offset & ~3U);
}

/* Supports the port read32 operation. */
static uint32_t
port_read32(
	uint16_t port)
{
	uint32_t value;

	__asm__ volatile("inl %w1,%0" : "=a"(value) : "Nd"(port));

	/* Returns the computed result. */
	return value;
}

/* Supports the lock leave operation. */
static void
lock_leave(
	bool enabled)
{
	__atomic_store_n(&config_lock, 0U, __ATOMIC_RELEASE);

	/* Handles the enabled condition. */
	if (enabled)
		kern_irq_enable();
}

/* Supports the pcat config write operation. */
static int
pcat_config_write(
	void *context,
	const struct drv_pci_address *address,
	unsigned offset,
	unsigned width,
	uint32_t value)
{
	volatile uint8_t *base;
	uint32_t current, shift, mask;
	bool enabled;

	(void)context;

	/* Handles the address availability. */
	if (address == NULL || address->device >= 32U ||
	    address->function >= 8U || offset + width > 4096U ||
	    (width != 1 && width != 2 && width != 4) ||
	    (width == 2 && (offset & 1U)) || (width == 4 && (offset & 3U))) {
		/* Failed. */
		return EINVAL;
	}

	/* Checks the ecam map result. */
	if (ecam_map(address, &base) == 0) {
		/* Handles the width condition. */
		if (width == 1)
			base[offset] = (uint8_t)value;
		else if (width == 2) {
			*(volatile uint16_t *)(base + offset) = (uint16_t)value;
		} else {
			*(volatile uint32_t *)(base + offset) = value;
		}

		kern_io_barrier();

		/* Succeeded. */
		return 0;
	}

	/* Handles the address condition. */
	if (address->segment != 0 || offset >= 256U)
		return ENOTSUP;
	enabled = lock_enter();
	port_write32(PCI_CONFIG_ADDRESS, address_value(address, offset));

	/* Handles the width condition. */
	if (width == 4) {
		current = value;
	} else {
		current = port_read32(PCI_CONFIG_DATA);
		shift = (offset & 3U) * 8U;
		mask = (width == 1 ? 0xffU : 0xffffU) << shift;
		current = (current & ~mask) | ((value << shift) & mask);
		port_write32(PCI_CONFIG_ADDRESS,
			     address_value(address, offset));
	}

	port_write32(PCI_CONFIG_DATA, current);
	lock_leave(enabled);

	/* Succeeded. */
	return 0;
}

/* Maps a PCI memory BAR or retains an existing mapping that covers its subrange. */
static int
pcat_map_bar(
	void *context,
	struct drv_pci_device *device,
	const struct drv_pci_bar *bar,
	unsigned flags,
	struct drv_pci_mapping *mapping)
{
	uint32_t alignment;
	uint32_t assigned;
	struct kern_pmem *memory;
	void *address;
	uint32_t attr;
	struct pcat_bar_mapping *record;
	uint64_t relative;
	size_t offset;
	int error;

	/* This PC/AT host uses its shared BAR registry rather than a per-call context. */
	(void)context;

	/* Refuses absent output storage, port-I/O BARs and unassigned or empty memory ranges. */
	if (bar == NULL ||
	    mapping == NULL ||
	    bar->type == DRV_PCI_BAR_IO ||
	    bar->bus_address == 0 ||
	    bar->size == 0)
		return EINVAL;

	/* Retains existing BAR windows when MSI-X or another consumer needs only a subrange. */
	for (record = bar_mappings;
	     record != NULL;
	     record = record->next) {
		/* A window belongs to one device and one BAR even when bus addresses coincide. */
		if (record->device != device || record->bar_index != bar->index)
			continue;

		/* Computes the subrange offset only after ruling out unsigned underflow. */
		if (bar->bus_address < record->bus_address)
			continue;

		/* Checks the full bus-width offset before narrowing it to a virtual byte offset. */
		relative = bar->bus_address - record->bus_address;
		if (relative > record->size)
			continue;

		/* The subrange must fit after its offset without wrapping its physical end. */
		offset = (size_t)relative;
		if (bar->size > record->size - offset)
			continue;

		/* A borrowed handle exposes its own physical base but does not own the full window. */
		mapping->address = (uint8_t *)record->virtual_address + offset;
		mapping->physical_address = bar->bus_address;
		mapping->size = bar->size;
		mapping->type = bar->type;
		mapping->private_data[0] = 0;
		mapping->private_data[1] = (uintptr_t)record;

		/* Outstanding subrange handles prevent the original owner from unmapping the window. */
		record->references++;

		/* Succeeded: this handle retains the existing window without another hardware mapping. */
		return 0;
	}

	/* Allocates the original window's ownership token before requesting a device mapping. */
	memory = kern_malloc(sizeof(*memory));
	if (memory == NULL)
		return ENOMEM;

	/* Retains the assigned bus range until mapping or relocation determines the final base. */
	memory->paddr = bar->bus_address;
	memory->size = (size_t)bar->size;

	/* kern_device_map accepts cache policy only and supplies access rights itself. */
	attr = KERN_DEVICE_UNCACHED;
	if ((flags & DRV_PCI_MAP_WRITETHROUGH) != 0)
		attr = KERN_DEVICE_WRITETHROUGH;

	/* Attempts the actual assigned physical address before considering legacy BAR relocation. */
	error = kern_device_map(memory->paddr, memory->size, attr, &address);
	if (error != 0) {
		/* The legacy relocation range admits only memory BARs no larger than sixteen MiB. */
		if ((bar->type != DRV_PCI_BAR_MEMORY32 &&
		     bar->type != DRV_PCI_BAR_MEMORY64) ||
		    bar->size > 0x01000000U) {
			kern_free(memory);
			return ENOMEM;
		}

		/* Large eligible BARs use the existing fixed fallback; small ones share the upper range. */
		if (bar->size >= 0x00400000U) {
			assigned = 0xf0000000U;
		} else {
			/* Aligns the next small window before checking the relocation range's upper bound. */
			alignment = (uint32_t)bar->size;
			assigned = (pci_small_mmio_next + alignment - 1U) & ~(alignment - 1U);
			if (assigned > 0xf1000000U - bar->size) {
				kern_free(memory);
				return ENOMEM;
			}

			/* Preserves the existing reservation order even if later BAR assignment fails. */
			pci_small_mmio_next = assigned + (uint32_t)bar->size;
		}

		/* Completes hardware BAR reassignment before trying the fallback physical address. */
		error = drv_pci_device_assign_bar(device, bar->index, assigned);
		if (error != 0) {
			kern_free(memory);
			return ENOMEM;
		}

		/* The original owner must retain the relocated physical base used by the kernel mapping. */
		memory->paddr = assigned;
		error = kern_device_map(memory->paddr, memory->size, attr, &address);
		if (error != 0) {
			kern_free(memory);
			return ENOMEM;
		}

		/* Records the actual relocated BAR only after its device window exists. */
		kern_logf(
			"pci: BAR%u assigned to %08x (%u KiB)\n",
			bar->index,
			assigned,
			(unsigned)(bar->size / 1024U));
	}

	/* Describes the original owner using the physical address that actually mapped. */
	mapping->address = address;
	mapping->physical_address = memory->paddr;
	mapping->size = memory->size;
	mapping->type = bar->type;
	mapping->private_data[0] = (uintptr_t)memory;

	/* Allocates shared-range tracking before making this window available to later borrowers. */
	record = kern_malloc(sizeof(*record));
	if (record == NULL) {
		/* Preserves the construction failure if releasing the unpublished window also fails. */
		error = kern_device_unmap(mapping->address, memory->size);
		if (error != 0) {
			kern_free(memory);
			kern_memset(mapping, 0, sizeof(*mapping));
			return ENOMEM;
		}

		/* Removes the local ownership token after retiring the unpublished hardware mapping. */
		kern_free(memory);
		kern_memset(mapping, 0, sizeof(*mapping));
		return ENOMEM;
	}

	/* Initializes the shared record with one reference held by this original owner. */
	record->device = device;
	record->bar_index = bar->index;
	record->bus_address = memory->paddr;
	record->size = memory->size;
	record->virtual_address = mapping->address;
	record->references = 1;
	record->next = bar_mappings;

	/* Publishes the fully mapped range and links the owner's handle to its shared lifetime. */
	bar_mappings = record;
	mapping->private_data[1] = (uintptr_t)record;

	/* Succeeded: the caller owns the original window and future subranges can retain it. */
	return 0;
}

/* Supports the pcat unmap bar operation. */
static void
pcat_unmap_bar(
	void *context,
	struct drv_pci_mapping *mapping)
{
	struct kern_pmem *memory;
	struct pcat_bar_mapping *record, **link;

	(void)context;

	/* Handles the mapping availability. */
	if (mapping == NULL)
		return;

	/* Handles the mapping condition. */
	record = (struct pcat_bar_mapping *)mapping->private_data[1];
	if (mapping->private_data[0] == 0) {
		/* Handles the record availability. */
		if (record != NULL && record->references != 0)
			record->references--;
		kern_memset(mapping, 0, sizeof(*mapping));

		/* Returns the computed result. */
		return;
	}

	memory = (struct kern_pmem *)mapping->private_data[0];

	/* Handles the record availability. */
	if (record != NULL) {
		/* Handles the record condition. */
		if (record->references != 1U) {
			kern_logf("pci: BAR%u unmap retained with %u "
				   "references\n",
				   record->bar_index, record->references);

			/* Returns the computed result. */
			return;
		}

		/* Process each linked entry. */
		for (link = &bar_mappings; *link != NULL;
		     link = &(*link)->next) {
			/* Handles the link condition. */
			if (*link == record) {
				*link = record->next;
				break;
			}
		}

		kern_free(record);
	}

	(void)kern_device_unmap(mapping->address, memory->size);
	kern_free(memory);
	kern_memset(mapping, 0, sizeof(*mapping));
}

/*
 * Supports the pcat allocate irqs operation.
 *
 * MSI-X gives from minimum up to maximum vectors, as many as the table
 * holds, entry i for vector i; MSI and the pin give one.
 */
static int
pcat_allocate_irqs(
	void *context,
	struct drv_pci_device *device,
	enum drv_pci_irq_type type,
	unsigned minimum,
	unsigned maximum,
	struct drv_pci_irq *irqs,
	unsigned *count)
{
	uint8_t id;
	uint8_t line;
	uint16_t control;
	unsigned capability;
	unsigned entries;
	unsigned index;
	int error;

	(void)context;

	/* Handles the device availability. */
	if (device == NULL || irqs == NULL || count == NULL)
		return EINVAL;

	/* Refuses an empty or inverted range. */
	if (minimum == 0U || maximum < minimum)
		return ENOTSUP;

	/* Gives several vectors from the MSI-X table. */
	if (type == DRV_PCI_IRQ_MSIX) {
		/* Finds the capability; a device without one has no MSI-X. */
		error = drv_pci_device_find_capability(device, 0x11U, &capability);
		if (error != 0)
			return ENOTSUP;

		/* Reads how many entries the table holds. */
		error = drv_pci_device_config_read16(device, capability + PCAT_MSIX_CONTROL, &control);
		if (error != 0)
			return EIO;
		entries = (unsigned)(control & PCAT_MSIX_TABLE_SIZE) + 1U;

		/* A table smaller than the minimum cannot serve the caller. */
		if (entries < minimum)
			return ENOTSUP;

		/* Gives no more vectors than the caller asked for. */
		if (entries > maximum)
			entries = maximum;

		/* Names one table entry for each vector. */
		for (index = 0; index < entries; index++) {
			irqs[index].type = type;
			irqs[index].index = index;
			irqs[index].vector = 0;
			irqs[index].private_data[0] = capability;
			irqs[index].private_data[1] = 0;
		}

		/* Succeeded: the caller establishes each vector it was given. */
		*count = entries;
		return 0;
	}

	/* MSI and the pin give one vector only. */
	if (minimum != 1U)
		return ENOTSUP;

	/* Handles the type condition. */
	if (type == DRV_PCI_IRQ_MSI) {
		/* Checks the drv pci device find capability result. */
		id = 0x05U;
		if (drv_pci_device_find_capability(device, id, &capability) !=
		    0) {
			/* Failed. */
			return ENOTSUP;
		}
		irqs[0].type = type;
		irqs[0].index = 0;
		irqs[0].vector = 0;
		irqs[0].private_data[0] = capability;
		irqs[0].private_data[1] = 0;
		*count = 1;
		/* Succeeded. */
		return 0;
	}

	/* Handles the type condition. */
	if (type != DRV_PCI_IRQ_INTX)
		return ENOTSUP;

	/* Checks the drv pci device config read8 result. */
	if (drv_pci_device_config_read8(device, 0x3cU, &line) != 0 ||
	    line == 0xffU || line == 0) {
		/* Failed. */
		return ENODEV;
	}
	irqs[0].type = type;
	irqs[0].index = 0;
	irqs[0].vector = line;
	irqs[0].private_data[0] = irqs[0].private_data[1] = 0;
	*count = 1;
	/* Succeeded. */
	return 0;
}

/* Supports the pcat free irqs operation. */
static void
pcat_free_irqs(
	void *context,
	struct drv_pci_device *device,
	struct drv_pci_irq *irqs,
	unsigned count)
{
	(void)context;
	(void)device;
	(void)irqs;
	(void)count;
}

/*
 * PC/AT PCI
 */

#if CONFIG_DRIVER_ACPI
/* Makes and scans the root bus of one ACPI host bridge, unless the core has the bus already. */
static int
acpi_root_visit(
	const struct drv_acpi_pci_root *root,
	void *argument)
{
	struct drv_pci_address first;
	struct drv_pci_bus *bus;
	uint64_t ecam;
	bool taken;
	int error;

	/* The walk carries nothing for the visitor. */
	(void)argument;

	/* A bus that is already a root bus, or behind a bridge, is not made twice. */
	taken = bus_taken(root->segment, root->bus);
	if (taken)
		return 0;

	/* Passes over a segment other than 0 that ECAM does not reach; segment 0 is read through ports as well. */
	if (root->segment != 0U) {
		first.segment = root->segment;
		first.bus = root->bus;
		first.device = 0;
		first.function = 0;
		error = ecam_function_address(&first, &ecam);
		if (error != 0) {
			kern_logf("pci: host bridge %04x:%02x-%02x passed over: no ECAM for its segment (%d)\n",
				  root->segment,
				  root->bus,
				  root->last_bus,
				  error);
			return 0;
		}
	}

	/* Makes the root bus; a failure leaves the bridge's buses out and goes on. */
	error = drv_pci_bus_create_root(root->segment, root->bus, &pcat_bus_ops, NULL, pcat_dma, &bus);
	if (error != 0) {
		kern_logf("pci: root bus %04x:%02x could not be made (%d)\n", root->segment, root->bus, error);
		return 0;
	}

	/* Lets a driver on it declare the same DMA width as on bus 0. */
	error = drv_pci_bus_set_dma_limit_bits(bus, pcat_dma_limit);
	if (error != 0)
		kern_logf("pci: root bus %04x:%02x keeps the default DMA width (%d)\n", root->segment, root->bus, error);

	/* Finds the functions of the bus and of the buses behind its bridges, and attaches them. */
	kern_logf("pci: root bus %04x:%02x of the ACPI host bridge of buses %02x-%02x\n",
		  root->segment,
		  root->bus,
		  root->bus,
		  root->last_bus);
	error = drv_pci_bus_scan_tree(bus);
	if (error != 0)
		kern_logf("pci: root bus %04x:%02x scan failed (%d)\n", root->segment, root->bus, error);

	/* Goes on with the next host bridge. */
	return 0;
}

/* Tells whether the core already has a bus: a root bus of that number, or one inside a bridge's bus range. */
static bool
bus_taken(
	uint16_t segment,
	uint8_t number)
{
	struct pcat_bus_search search;

	/* Looks among the root buses, then among the ranges of the bridges. */
	search.segment = segment;
	search.number = number;
	search.taken = false;
	(void)drv_pci_foreach_bus(root_bus_taken_visit, &search);
	if (!search.taken)
		(void)drv_pci_foreach_device(bridge_bus_taken_visit, &search);

	/* Succeeded: whether some bus or bridge has the number. */
	return search.taken;
}

/* Notes a root bus of the segment and number looked for. */
static int
root_bus_taken_visit(
	struct drv_pci_bus *bus,
	void *argument)
{
	struct pcat_bus_search *search;
	uint16_t segment;
	uint8_t number;

	/* Reads the root bus's segment and number. */
	search = argument;
	segment = drv_pci_bus_segment(bus);
	number = drv_pci_bus_number(bus);

	/* The same segment and number is the bus looked for; the search ends. */
	if (segment == search->segment && number == search->number) {
		search->taken = true;
		return 1;
	}

	/* Goes on with the next root bus. */
	return 0;
}

/* Notes a bridge of the segment whose secondary to subordinate range holds the number looked for. */
static int
bridge_bus_taken_visit(
	struct drv_pci_device *device,
	void *argument)
{
	struct pcat_bus_search *search;
	struct drv_pci_address location;
	uint8_t header_type;
	uint8_t secondary;
	uint8_t subordinate;
	int error;

	/* Passes over a function of another segment. */
	search = argument;
	drv_pci_device_address(device, &location);
	if (location.segment != search->segment)
		return 0;

	/* Only a PCI-to-PCI bridge leads to other buses. */
	header_type = drv_pci_device_header_type(device);
	if ((header_type & PCAT_HEADER_TYPE_MASK) != PCAT_HEADER_TYPE_BRIDGE)
		return 0;

	/* Reads the buses behind the bridge; one that cannot be read leads nowhere known. */
	error = drv_pci_device_config_read8(device, PCAT_BRIDGE_SECONDARY, &secondary);
	if (error != 0)
		return 0;
	error = drv_pci_device_config_read8(device, PCAT_BRIDGE_SUBORDINATE, &subordinate);
	if (error != 0)
		return 0;

	/* A bridge without a secondary bus leads nowhere yet. */
	if (secondary == 0U)
		return 0;

	/* A number inside the bridge's range is behind it; the search ends. */
	if (search->number >= secondary && search->number <= subordinate) {
		search->taken = true;
		return 1;
	}

	/* Goes on with the next function. */
	return 0;
}
#endif
