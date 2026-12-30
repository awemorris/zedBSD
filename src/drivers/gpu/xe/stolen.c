/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stolen memory of an xe device.
 *
 * The firmware sets aside a part of system memory for the GPU.  BAR 2
 * shows it to the CPU: the GGTT's own table comes first, and the data
 * stolen memory follows 8 MiB in.  A GGTT entry marked device memory names
 * a stolen page by its offset from the start of BAR 2.  The top of the
 * data stolen memory belongs to the microcontrollers, and the firmware may
 * have given the security controller the part just below; the driver uses
 * neither, and keeps the pages the firmware's display reads.
 */

#include "xe.h"
#include "regs.h"
#include <kern/klog.h>

#include <uapi/errno.h>

static uint64_t xe_stolen_read64(const struct xe_mmio *mmio, uint32_t offset);

/*
 * Finds the stolen memory and the microcontrollers' part of it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated(), get_wopcm_size(), Wa_14019821291).
 */
int
drv_xe_stolen_init(
	struct xe_device *device)
{
	struct xe_memory *memory;
	struct xe_gt *primary;
	struct xe_gt *media;
	struct drv_pci_bar bar;
	uint32_t control;
	uint64_t reserved;
	uint64_t total;
	uint64_t security_base;
	uint64_t security_offset;
	uint64_t dsm_register;
	uint32_t bsm_low;
	uint32_t bsm_high;
	unsigned from_register;
	int error;

	memory = &device->memory;
	primary = &device->gts[XE_GT_PRIMARY];
	media = &device->gts[XE_GT_MEDIA];

	/* Reads the stolen memory's size and the microcontrollers' part of it. */
	control = drv_xe_mmio_read32(&primary->mmio, XE_REG_MEMORY_CONTROL);
	reserved = xe_stolen_read64(&primary->mmio, XE_REG_STOLEN_RESERVED);
	error = drv_xe_stolen_decode(control, reserved, &total, &memory->stolen_reserved_bytes);
	if (error != 0) {
		kern_logf("xe: stolen memory: control 0x%08x reserved 0x%016llx not understood: %d\n",
		    (unsigned)control,
		    (unsigned long long)reserved,
		    error);
		return error;
	}

	/* The data stolen memory sits 8 MiB into BAR 2, which must hold all of it. */
	error = drv_pci_device_bar(device->pci, XE_STOLEN_BAR, &bar);
	if (error != 0)
		return error;

	/* A BAR that cannot hold the GGTT's table and the stolen memory is not this device's. */
	if (bar.size < XE_STOLEN_DATA_OFFSET + total)
		return ENXIO;

	memory->stolen_bus_base = bar.bus_address + XE_STOLEN_DATA_OFFSET;
	memory->stolen_bytes = total - memory->stolen_reserved_bytes;

	/*
	 * A security controller's base the firmware placed inside the stolen
	 * memory takes everything from it up; the driver keeps below it.
	 */
	if (media->present != 0U && media->media->security_memory_in_stolen != 0U) {
		security_base = xe_stolen_read64(&media->mmio, XE_REG_SECURITY_MEMORY_BASE);
		security_base &= ~XE_SECURITY_MEMORY_BASE_LOW_BITS;

		/* Only a base inside what the driver would use moves the top down. */
		if (security_base >= memory->stolen_bus_base &&
		    security_base < memory->stolen_bus_base + memory->stolen_bytes) {
			security_offset = security_base - memory->stolen_bus_base;
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: stolen memory: %llu KiB kept for the security controller\n",
					(unsigned long long)((memory->stolen_bytes - security_offset) / 1024U));
			memory->stolen_bytes = security_offset;
		}
	}

	/*
	 * Where the data stolen memory lies in system memory, which the
	 * loader may name the framebuffer by instead of BAR 2: the PCI
	 * function's base, or the device's own register where the function
	 * gives none.  Both are shown.
	 */
	bsm_low = 0U;
	bsm_high = 0U;
	(void)drv_pci_device_config_read32(device->pci, XE_PCI_BSM_LOW, &bsm_low);
	(void)drv_pci_device_config_read32(device->pci, XE_PCI_BSM_HIGH, &bsm_high);
	dsm_register = xe_stolen_read64(&primary->mmio, XE_REG_DSMBASE);
	memory->stolen_physical_base = drv_xe_stolen_physical(bsm_low, bsm_high, dsm_register, &from_register);

	/* Starts the stolen memory with nothing used. */
	drv_xe_range_set_init(&memory->stolen, 0U, memory->stolen_bytes);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: stolen memory: %llu MiB at bus 0x%llx (DSM at 0x%llx in memory from the %s, PCI base 0x%llx, register 0x%llx), %llu MiB of it the microcontrollers'\n",
			(unsigned long long)(total / (1024U * 1024U)),
			(unsigned long long)memory->stolen_bus_base,
			(unsigned long long)memory->stolen_physical_base,
			(from_register != 0U) ? "register" : "PCI base",
			(unsigned long long)((bsm_low & XE_PCI_BSM_MASK) | ((uint64_t)bsm_high << 32)),
			(unsigned long long)(dsm_register & XE_DSMBASE_MASK),
			(unsigned long long)(memory->stolen_reserved_bytes / (1024U * 1024U)));

	/* Succeeded: the stolen memory is known. */
	return 0;
}

/*
 * Keeps a range of the stolen memory from any other use.
 *
 * A range that reaches past the usable part is clipped to it: the part
 * above is the microcontrollers' and is never used anyway.
 */
int
drv_xe_stolen_reserve(
	struct xe_device *device,
	uint64_t offset,
	uint64_t bytes)
{
	struct xe_memory *memory;
	int error;

	memory = &device->memory;

	/* A range wholly above the usable part needs nothing kept. */
	if (offset >= memory->stolen_bytes)
		return 0;

	/* Clips the range to the usable part. */
	if (bytes > memory->stolen_bytes - offset)
		bytes = memory->stolen_bytes - offset;

	/* Records the range as the firmware's. */
	error = drv_xe_range_reserve(&memory->stolen, offset, bytes, XE_RANGE_FIRMWARE);
	if (error != 0)
		return error;

	/* Succeeded: the range is kept. */
	return 0;
}

/* Reads a 64-bit register as its low word, then its high word. */
static uint64_t
xe_stolen_read64(
	const struct xe_mmio *mmio,
	uint32_t offset)
{
	uint64_t low;
	uint64_t high;

	/* Reads both halves. */
	low = drv_xe_mmio_read32(mmio, offset);
	high = drv_xe_mmio_read32(mmio, offset + 4U);

	/* The whole value. */
	return (high << 32) | low;
}
