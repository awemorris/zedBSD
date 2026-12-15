/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The global GTT of an xe device.
 *
 * The GGTT is one 4 GiB address space both GTs, the GuC and the display
 * share; its table of 64-bit entries sits 8 MiB into BAR 0.  The driver
 * manages the part from the top of the microcontrollers' memory (WOPCM)
 * up to the GuC's limit, since the GuC reaches nothing below or above it.
 *
 * The firmware lit its display through entries it wrote, so the start keeps
 * them: it reads each lit plane's range first, records it (and the stolen
 * pages its entries name) as the firmware's, and only then points the
 * holes between the recorded ranges at the scratch page.  The firmware's
 * picture is untouched; the entries below the managed part, where the
 * firmware's framebuffer usually starts, are never written.
 *
 * After entry writes the GTs are told to drop their cached translations.
 * Before the GuC runs that is a register write on each GT; once the GuC
 * runs it is a request to the GuC.
 */

#include "xe.h"
#include "regs.h"
#include <kern/device-io.h>
#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/* The alignment of every range the driver binds. */
#define XE_GGTT_ALIGNMENT		((uint64_t)XE_PAGE_BYTES)

static void xe_ggtt_find_planes(struct xe_device *device);
static int xe_ggtt_keep_plane(struct xe_device *device, const struct xe_firmware_plane *plane);
static uint64_t xe_ggtt_read_entry(const struct xe_memory *memory, uint64_t ggtt_address);
static void xe_ggtt_write_entry(struct xe_device *device, uint64_t ggtt_address, uint64_t entry);
static void xe_ggtt_scratch_range(struct xe_device *device, uint64_t first, uint64_t end);

/*
 * Maps the GGTT, keeps what the firmware's planes read, and points every
 * other entry the driver manages at the scratch page.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ggtt.c
 * (xe_ggtt_init_early(), xe_ggtt_init(), xe_ggtt_initial_clear(),
 * xe_ggtt_clear()) and drivers/gpu/drm/xe/display/xe_plane_initial.c
 * (initial_plane_bo()).
 */
int
drv_xe_ggtt_init(
	struct xe_device *device)
{
	struct xe_memory *memory;
	uint64_t managed_first;
	uint64_t hole_first;
	uint64_t hole_end;
	unsigned index;
	int error;

	memory = &device->memory;

	/* Maps the table of entries, uncached: every write must reach the device in order. */
	error = drv_pci_device_map_bar_region(device->pci,
					      XE_REGISTER_BAR,
					      XE_GGTT_TABLE_OFFSET,
					      XE_GGTT_TABLE_BYTES,
					      DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
					      &memory->ggtt_table);
	if (error != 0)
		return error;

	memory->ggtt_mapped = 1U;
	(void)mutex_init(&memory->ggtt_lock, LOCK_RANK_DEVICE, "xe ggtt");

	/* The driver manages the GGTT from the top of the WOPCM to the GuC's limit. */
	managed_first = device->family_info->wopcm_bytes;
	drv_xe_range_set_init(&memory->ggtt, managed_first, XE_GGTT_GUC_TOP);

	/* Finds the planes the firmware lit and keeps what they read. */
	xe_ggtt_find_planes(device);
	for (index = 0U; index < memory->plane_count; index++) {
		error = xe_ggtt_keep_plane(device, &memory->planes[index]);
		if (error != 0)
			return error;
	}

	/* The scratch page every free entry names: zeros, and writes to it are lost harmlessly. */
	error = drv_xe_object_create(device, XE_PAGE_BYTES, &memory->scratch);
	if (error != 0)
		return error;

	/* Encodes the entry that names the scratch page, cached like the kernel's objects. */
	error = drv_xe_ggtt_entry(memory->scratch.buffer.device_address,
				  device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached,
				  0U,
				  &memory->scratch_entry);
	if (error != 0)
		return error;

	/* Points every hole of the managed part at the scratch page, around what the firmware keeps. */
	mutex_lock(&memory->ggtt_lock);

	hole_first = managed_first;
	for (;;) {
		/* The walk ends when no hole is left above the last one. */
		error = drv_xe_range_next_hole(&memory->ggtt, hole_first, &hole_first, &hole_end);
		if (error != 0)
			break;

		/* Scratches the hole and goes on above it. */
		xe_ggtt_scratch_range(device, hole_first, hole_end);
		hole_first = hole_end;
	}

	memory->ready = 1U;

	mutex_unlock(&memory->ggtt_lock);

	/* Makes both GTs forget the translations of the entries just written. */
	drv_xe_ggtt_invalidate(device);

	kern_logf("xe: GGTT: 0x%llx-0x%llx managed, %u firmware plane(s) kept\n",
	    (unsigned long long)managed_first,
	    (unsigned long long)XE_GGTT_GUC_TOP,
	    memory->plane_count);

	/* Succeeded: the GGTT can bind objects. */
	return 0;
}

/*
 * Unmaps the GGTT table.
 *
 * The entries keep what they hold; the scratch page they name is kept as
 * well (memory.h).
 */
void
drv_xe_ggtt_fini(
	struct xe_device *device)
{
	struct xe_memory *memory;

	memory = &device->memory;

	/* A table that was never mapped has nothing to give back. */
	if (memory->ggtt_mapped == 0U)
		return;

	/* No later bind may use the table. */
	memory->ready = 0U;

	/* Gives the mapping back. */
	drv_pci_device_unmap_bar(device->pci, &memory->ggtt_table);
	memory->ggtt_mapped = 0U;
}

/*
 * Maps a contiguous run of system memory into the GGTT where the GuC can
 * reach it, on a page.
 */
int
drv_xe_ggtt_bind(
	struct xe_device *device,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	uint64_t *ggtt_address)
{
	int error;

	/* Any page will do. */
	error = drv_xe_ggtt_bind_aligned(device, bus_address, bytes, pat_index, XE_GGTT_ALIGNMENT, ggtt_address);
	if (error != 0)
		return error;

	/* Succeeded: the run is reachable at its GGTT address. */
	return 0;
}

/*
 * Maps a contiguous run of system memory into the GGTT at an address that
 * is a multiple of alignment.
 */
int
drv_xe_ggtt_bind_aligned(
	struct xe_device *device,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	uint64_t alignment,
	uint64_t *ggtt_address)
{
	struct xe_memory *memory;
	uint64_t first;
	uint64_t offset;
	uint64_t entry;
	int error;

	memory = &device->memory;

	/* A run must be whole pages, at an alignment of whole pages. */
	if (bytes == 0U || (bytes % XE_PAGE_BYTES) != 0U)
		return EINVAL;
	if (alignment < XE_GGTT_ALIGNMENT || (alignment & (alignment - 1U)) != 0U)
		return EINVAL;

	/* Its first page's entry must encode: the address is a page and the index one a GGTT entry names. */
	error = drv_xe_ggtt_entry(bus_address, pat_index, 0U, &entry);
	if (error != 0)
		return error;

	/* So must its last page's, which bounds every address in between. */
	error = drv_xe_ggtt_entry(bus_address + bytes - XE_PAGE_BYTES, pat_index, 0U, &entry);
	if (error != 0)
		return error;

	/* Finds a range and writes the run's entries into it. */
	mutex_lock(&memory->ggtt_lock);

	/* Nothing is bound before the start has cleared the GGTT. */
	if (memory->ready == 0U) {
		mutex_unlock(&memory->ggtt_lock);
		return ENODEV;
	}

	/* Takes the lowest free range that fits at the alignment. */
	error = drv_xe_range_allocate(&memory->ggtt, bytes, alignment, XE_RANGE_OBJECT, &first);
	if (error != 0) {
		mutex_unlock(&memory->ggtt_lock);

		kern_logf("xe: GGTT: no room for %llu bytes: %d\n", (unsigned long long)bytes, error);
		return error;
	}

	/* Writes each page's entry; the checks above make every encoding succeed. */
	for (offset = 0U; offset < bytes; offset += XE_PAGE_BYTES) {
		(void)drv_xe_ggtt_entry(bus_address + offset, pat_index, 0U, &entry);
		xe_ggtt_write_entry(device, first + offset, entry);
	}

	mutex_unlock(&memory->ggtt_lock);

	/* Makes both GTs see the new entries rather than the scratch page's. */
	drv_xe_ggtt_invalidate(device);

	/* Succeeded: the run is reachable at its GGTT address. */
	*ggtt_address = first;
	return 0;
}

/*
 * Points a bound run's entries back at the scratch page and frees its
 * range.
 */
int
drv_xe_ggtt_unbind(
	struct xe_device *device,
	uint64_t ggtt_address)
{
	struct xe_memory *memory;
	uint64_t end;
	unsigned index;
	int error;

	memory = &device->memory;

	/* Finds the run's range, scratches its entries and forgets it. */
	mutex_lock(&memory->ggtt_lock);

	error = ENOENT;
	for (index = 0U; index < memory->ggtt.count; index++) {
		/* Skips every range but the one that starts at the address. */
		if (memory->ggtt.ranges[index].first != ggtt_address)
			continue;

		/* A range the firmware's display reads is never given back here. */
		if (memory->ggtt.ranges[index].kind == XE_RANGE_FIRMWARE) {
			error = EPERM;
			break;
		}

		/* Points the range back at the scratch page, then frees it. */
		end = memory->ggtt.ranges[index].end;
		xe_ggtt_scratch_range(device, ggtt_address, end);
		error = drv_xe_range_release(&memory->ggtt, ggtt_address);
		break;
	}

	mutex_unlock(&memory->ggtt_lock);

	/* An address that is not a bound object's changes nothing. */
	if (error != 0)
		return error;

	/* Makes both GTs drop the old translations. */
	drv_xe_ggtt_invalidate(device);

	/* Succeeded: the range is free again. */
	return 0;
}

/*
 * Makes both GTs drop their cached GGTT translations.
 *
 * A read of a device register first orders the entry writes before it
 * ahead of the GuC's next reads.  Each GT then takes the invalidation
 * (tlb.c): through its GuC's descriptors, with its GT domain awake, until
 * its submission is on, and through a request to its GuC after.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ggtt.c
 * (xe_ggtt_invalidate(), ggtt_invalidate_gt_tlb()) and
 * drivers/gpu/drm/xe/xe_guc_tlb_inval.c (send_tlb_inval_ggtt(), the path
 * for graphics 20 before the GuC's command transport runs).
 */
void
drv_xe_ggtt_invalidate(
	struct xe_device *device)
{
	struct xe_gt *gt;
	unsigned index;

	/* Orders the entry writes ahead of what the GTs read next. */
	(void)drv_xe_mmio_read32(&device->gts[XE_GT_PRIMARY].mmio, XE_REG_GGTT_WRITE_BARRIER);

	/* Tells each present GT to drop its GGTT translations, through its GuC once that schedules work. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		/* A media GT the device does not have caches nothing. */
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		drv_xe_tlb_invalidate_ggtt(gt);
	}
}

/*
 * Reads which planes the firmware lit: for each pipe of the display IP,
 * plane 1's surface and size.  A device without a known display lit none
 * the driver can see.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_get_initial_plane_config()).
 */
static void
xe_ggtt_find_planes(
	struct xe_device *device)
{
	struct xe_memory *memory;
	const struct xe_mmio *mmio;
	struct xe_firmware_plane *plane;
	uint32_t pipe_offset;
	uint32_t control;
	uint32_t stride;
	uint32_t size;
	uint32_t surface;
	uint64_t bytes;
	unsigned pipe;
	int error;

	memory = &device->memory;
	mmio = &device->gts[XE_GT_PRIMARY].mmio;
	memory->plane_count = 0U;

	/* Without a known display the driver cannot read its planes. */
	if (device->display == NULL)
		return;

	/* Looks at plane 1 of every pipe. */
	for (pipe = 0U; pipe < device->display->pipe_count; pipe++) {
		/* Reads the plane's registers. */
		pipe_offset = pipe * XE_PLANE_PIPE_STRIDE;
		control = drv_xe_mmio_read32(mmio, XE_REG_PLANE_CONTROL + pipe_offset);
		stride = drv_xe_mmio_read32(mmio, XE_REG_PLANE_STRIDE + pipe_offset);
		size = drv_xe_mmio_read32(mmio, XE_REG_PLANE_SIZE + pipe_offset);
		surface = drv_xe_mmio_read32(mmio, XE_REG_PLANE_SURFACE + pipe_offset);

		/* A pipe whose power is off reads all ones; it lit nothing. */
		if (control == 0xffffffffU)
			continue;

		/* A plane that is off, or whose layout is unknown, reads nothing the driver keeps. */
		error = drv_xe_plane_bytes(control, stride, size, &bytes);
		if (error != 0)
			continue;

		/* Records the plane's GGTT range. */
		plane = &memory->planes[memory->plane_count];
		plane->pipe = pipe;
		plane->ggtt_address = surface & XE_PLANE_SURFACE_MASK;
		plane->bytes = (bytes + XE_PAGE_BYTES - 1U) & ~((uint64_t)XE_PAGE_BYTES - 1U);
		memory->plane_count++;

		kern_logf("xe: firmware plane on pipe %c: GGTT 0x%llx, %llu KiB (control 0x%08x)\n",
		    'A' + (int)pipe,
		    (unsigned long long)plane->ggtt_address,
		    (unsigned long long)(plane->bytes / 1024U),
		    (unsigned)control);
	}
}

/*
 * Keeps what a lit plane reads: its GGTT range, clipped to the part the
 * driver manages, and every stolen page its entries name.
 */
static int
xe_ggtt_keep_plane(
	struct xe_device *device,
	const struct xe_firmware_plane *plane)
{
	struct xe_memory *memory;
	uint64_t first;
	uint64_t end;
	uint64_t address;
	uint64_t entry;
	uint64_t page;
	uint64_t run_first;
	uint64_t run_bytes;
	int error;

	memory = &device->memory;

	/* Keeps the part of the range the driver manages; the part below is never written. */
	first = plane->ggtt_address;
	end = plane->ggtt_address + plane->bytes;
	if (first < memory->ggtt.first)
		first = memory->ggtt.first;
	if (end > memory->ggtt.end)
		end = memory->ggtt.end;

	/* A range wholly outside the managed part is kept by not being managed. */
	if (first < end) {
		error = drv_xe_range_reserve(&memory->ggtt, first, end - first, XE_RANGE_FIRMWARE);
		if (error != 0) {
			kern_logf("xe: GGTT: the firmware plane's range 0x%llx-0x%llx cannot be kept: %d\n",
			    (unsigned long long)first,
			    (unsigned long long)end,
			    error);
			return error;
		}
	}

	/* Keeps each run of stolen pages the plane's entries name, as one range per run. */
	run_first = 0U;
	run_bytes = 0U;
	for (address = plane->ggtt_address;
	     address < plane->ggtt_address + plane->bytes;
	     address += XE_PAGE_BYTES) {
		/* Only a present entry marked device memory names a stolen page. */
		entry = xe_ggtt_read_entry(memory, address);
		if ((entry & XE_GGTT_PRESENT) == 0U || (entry & XE_GGTT_DEVICE_MEMORY) == 0U)
			continue;

		/* The entry counts from the start of BAR 2; the data stolen memory starts 8 MiB in. */
		page = entry & XE_GGTT_ADDRESS_MASK;
		if (page < XE_STOLEN_DATA_OFFSET)
			continue;
		page -= XE_STOLEN_DATA_OFFSET;

		/* A page that continues the run grows it. */
		if (run_bytes != 0U && page == run_first + run_bytes) {
			run_bytes += XE_PAGE_BYTES;
			continue;
		}

		/* Any other page ends the run before it and starts a new one. */
		if (run_bytes != 0U) {
			error = drv_xe_stolen_reserve(device, run_first, run_bytes);
			if (error != 0)
				return error;
		}

		run_first = page;
		run_bytes = XE_PAGE_BYTES;
	}

	/* Keeps the last run. */
	if (run_bytes != 0U) {
		error = drv_xe_stolen_reserve(device, run_first, run_bytes);
		if (error != 0)
			return error;
	}

	/* Succeeded: the plane's range and pages are kept. */
	return 0;
}

/* Reads the GGTT entry of an address. */
static uint64_t
xe_ggtt_read_entry(
	const struct xe_memory *memory,
	uint64_t ggtt_address)
{
	volatile uint8_t *table;

	/* Each 4 KiB page of the GGTT has one 8-byte entry. */
	table = memory->ggtt_table.address;

	/* The entry. */
	return kern_mmio_read64(table + (ggtt_address / XE_PAGE_BYTES) * 8U);
}

/*
 * Writes the GGTT entry of an address; the caller holds the GGTT lock.
 *
 * On a media IP that needs it, every so many entry writes are followed by
 * a write to a read-only media GT register, which completes only after the
 * entry writes before it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ggtt.c
 * (xe_ggtt_set_pte(), xe_ggtt_set_pte_and_flush(),
 * ggtt_update_access_counter(), Wa_22019338487).
 */
static void
xe_ggtt_write_entry(
	struct xe_device *device,
	uint64_t ggtt_address,
	uint64_t entry)
{
	struct xe_memory *memory;
	struct xe_gt *media;
	volatile uint8_t *table;

	memory = &device->memory;
	media = &device->gts[XE_GT_MEDIA];

	/* Writes the entry. */
	table = memory->ggtt_table.address;
	kern_mmio_write64(table + (ggtt_address / XE_PAGE_BYTES) * 8U, entry);

	/* Without a media GT that needs it, the write is complete. */
	if (media->present == 0U || media->media->ggtt_write_flush == 0U)
		return;

	/* Every so many writes, the media GT's dummy write flushes the ones before it. */
	memory->ggtt_writes++;
	if (memory->ggtt_writes >= media->media->ggtt_write_flush) {
		drv_xe_mmio_write32(&media->mmio, XE_REG_IP_VERSION, 0U);
		memory->ggtt_writes = 0U;
	}
}

/* Points every entry of [first, end) at the scratch page; the caller holds the GGTT lock. */
static void
xe_ggtt_scratch_range(
	struct xe_device *device,
	uint64_t first,
	uint64_t end)
{
	uint64_t address;

	/* Writes the scratch page's entry over the range. */
	for (address = first; address < end; address += XE_PAGE_BYTES)
		xe_ggtt_write_entry(device, address, device->memory.scratch_entry);
}

/*
 * ==== The sleep ====
 */

/* Stops the GGTT's table from being written before a sleep. */
int
drv_xe_ggtt_park(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Writes the whole GGTT table back from the records. */
int
drv_xe_ggtt_restore(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}
