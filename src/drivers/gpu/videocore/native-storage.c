/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Native upload owners separate logical callback completion, DMA retirement and final translation flush. */
#include <drivers/kapi/dcache.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/bcm2711-private.h"
#include "drivers/gpu/videocore/buffer-pool.h"
#include "drivers/gpu/videocore/native-state.h"
#include "drivers/gpu/videocore/native-storage.h"

/* The underlying contiguous owner accepts at most 256 MiB per physical allocation. */
#define NATIVE_STORAGE_BYTES (256ULL * 1024U * 1024U)

/* An idle view kept for reuse holds at most 16 MiB. */
#define NATIVE_CACHE_VIEW_BYTES (16ULL * 1024U * 1024U)

/* Next to the texture formatting unit, the CPU converts a changed box of at most 256 KiB of pixels in place. */
#define NATIVE_SNAPSHOT_UPDATE_BYTES (256U * 1024U)

static struct bcm2711_v3d_view *cache_take(struct bcm2711_v3d_space *space, uint64_t bytes, uint64_t owner);
static bool cache_put(struct bcm2711_v3d_space *space, struct bcm2711_v3d_view *view, bool clean);
static int storage_cleanable(const struct bcm2711_native_storage *storage);
static int snapshot_fill(struct bcm2711_native_snapshot *snapshot, const void *raster, size_t raster_bytes);
static int snapshot_narrow(struct bcm2711_native_snapshot *snapshot, const void *indices, size_t indices_bytes);
static int snapshot_update(struct bcm2711_native_snapshot *snapshot, const void *raster, size_t raster_bytes, bool unit, bool *updated);
static int snapshot_evict(struct bcm2711_v3d_space *space, uint64_t bytes, bool all);
static int snapshot_release(struct bcm2711_v3d_space *space, struct bcm2711_native_snapshot *snapshot);
static int snapshot_scrub(struct bcm2711_native_snapshot *snapshot);

/*
 * Allocates and maps one complete native upload interval before giving it to a prepared job owner.
 *
 * A failed translation publication remains owned by the native space's
 * existing quarantine.  The caller must close native admission after that
 * failure and use checked recovery rather than repeat publication blindly.
 */
int
bcm2711_native_storage_create(
	struct bcm2711_v3d_space *space,
	uint64_t bytes,
	struct bcm2711_native_storage **storage)
{
	/* Zeroed, as every storage was. */
	return bcm2711_native_storage_create_as(space, bytes, BCM2711_NATIVE_STORAGE_ZEROED, storage);
}

/*
 * Allocates and maps one complete native upload interval, a reused view
 * zeroed, or as it is for BCM2711_NATIVE_STORAGE_WRITTEN and for
 * BCM2711_NATIVE_STORAGE_OWNED when the building session left it.
 */
int
bcm2711_native_storage_create_as(
	struct bcm2711_v3d_space *space,
	uint64_t bytes,
	unsigned fill,
	struct bcm2711_native_storage **storage)
{
	struct bcm2711_native_storage *created;
	struct bcm2711_buffer *buffer;
	struct bcm2711_v3d_view *view;
	uint64_t limit;
	uint32_t physical_bits;
	bool keep;
	int error;

	/* Every failure leaves the caller without a partially initialized upload owner. */
	if (storage == NULL)
		return EINVAL;
	*storage = NULL;

	/* Only the actual initialized native address space can supply identified placement constraints. */
	if (space == NULL || space->native == NULL)
		return EINVAL;

	/* Per-allocation bounds also keep complete clean/copy operations representable on this architecture. */
	if (bytes == 0 || bytes > NATIVE_STORAGE_BYTES)
		return EINVAL;
	if (fill != BCM2711_NATIVE_STORAGE_ZEROED &&
	    fill != BCM2711_NATIVE_STORAGE_WRITTEN &&
	    fill != BCM2711_NATIVE_STORAGE_OWNED &&
	    fill != BCM2711_NATIVE_STORAGE_DEVICE)
		return EINVAL;

	/* Placement uses actual physical addressing capacity, without a guessed bus alias or framebuffer limit. */
	physical_bits = space->native->hardware.physical_bits;
	if (physical_bits < 30U || physical_bits > 36U)
		return ENOTSUP;
	limit = ((uint64_t)1 << physical_bits) - 1U;

	/* The CPU owner exists before any physical run or native translation can be acquired. */
	created = kern_calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* An owned storage carries the building session's mark into the cache when it is released. */
	if (fill == BCM2711_NATIVE_STORAGE_OWNED)
		created->owner = space->builder;

	/* A device-only storage skips the cleans of a cache that has no dirty line of it. */
	if (fill == BCM2711_NATIVE_STORAGE_DEVICE)
		created->device = true;

	/*
	 * An idle cached view of the same size is reused with its mapping:
	 * zeroed again, or as it is for a caller that writes every byte the
	 * device may read or for a device-only use, or for an owned use when
	 * the same session left it.  The cache keeps no dirty
	 * line, so a device-only view taken from it is already clean.
	 */
	view = cache_take(space, bytes, created->owner);
	if (view != NULL) {
		keep = fill == BCM2711_NATIVE_STORAGE_WRITTEN ||
		    fill == BCM2711_NATIVE_STORAGE_DEVICE ||
		    (fill == BCM2711_NATIVE_STORAGE_OWNED && created->owner != 0 && view->owner == created->owner);
		if (!keep)
			kern_memset(view->buffer->address, 0, (size_t)view->bytes);
		view->owner = 0;
		view->buffer->bytes = bytes;
		created->stale = keep;
		created->clean = created->device;
		created->space = space;
		created->view = view;
		created->bytes = bytes;
		*storage = created;

		/* Succeeded: the caller owns the cached VA and its zeroed physical run. */
		return 0;
	}

	/* Cached private storage has no exported user alias and is explicitly cleaned before device reads. */
	error = bcm2711_buffer_create(bytes, limit, 4096U, &buffer);

	/* Without a run for it, the idle snapshots and views give theirs back, and it is asked for once more. */
	if (error == ENOMEM && space->snapshot_bytes + space->cache_bytes != 0) {
		error = bcm2711_native_storage_drain(space);
		if (error == 0)
			error = bcm2711_buffer_create(bytes, limit, 4096U, &buffer);
	}
	if (error != 0) {
		kern_free(created);
		return error;
	}

	/* Mapping acquires its own allocation hold before the temporary source reference is retired. */
	error = bcm2711_v3d_memory_map(space, buffer, &view);
	bcm2711_buffer_release(buffer);
	if (error != 0) {
		kern_free(created);
		return error;
	}

	/* Only a complete owned mapping can become native upload storage. */
	created->space = space;
	created->view = view;
	created->bytes = bytes;
	*storage = created;

	/* Succeeded: the caller owns both the VA reservation and the zeroed physical run independently of public resources. */
	return 0;
}

/*
 * Cleans a complete cached upload allocation, including initialized page padding, before native publication.
 */
int
bcm2711_native_storage_clean(
	struct bcm2711_native_storage *storage)
{
	struct bcm2711_buffer *buffer;
	int error;

	/* Only a live, cached, whole private allocation can be written back. */
	error = storage_cleanable(storage);
	if (error != 0)
		return error;
	buffer = storage->view->buffer;

	/* A device-only storage with no dirty line has nothing to write back. */
	if (storage->clean)
		return 0;

	/* Cache maintenance completes CPU writes before the caller's later command publication barrier. */
	kern_dcache_clean_range(buffer->address, (size_t)buffer->memory.size);

	/* A device-only storage stays clean from here: the CPU writes nothing more into it. */
	if (storage->device)
		storage->clean = true;

	/* Succeeded: device reads can consume the immutable upload bytes without a dirty CPU cache alias. */
	return 0;
}

/*
 * Cleans one interval of a cached upload allocation after the CPU rewrote only that interval.
 */
int
bcm2711_native_storage_clean_range(
	struct bcm2711_native_storage *storage,
	uint64_t offset,
	uint64_t bytes)
{
	struct bcm2711_buffer *buffer;
	int error;

	/* Only a live, cached, whole private allocation can be written back. */
	error = storage_cleanable(storage);
	if (error != 0)
		return error;
	buffer = storage->view->buffer;

	/* The interval lies inside the declared upload bytes. */
	if (bytes == 0 || offset > storage->bytes || bytes > storage->bytes - offset)
		return EINVAL;

	/* Cache maintenance completes the interval's CPU writes before the caller's later command publication barrier. */
	kern_dcache_clean_range((uint8_t *)buffer->address + offset, (size_t)bytes);

	/* Succeeded: device reads of the interval see the CPU's writes. */
	return 0;
}

/*
 * Uploads the exact independently compiled instruction words into owned, aligned native code storage.
 */
int
bcm2711_native_program_upload(
	struct bcm2711_v3d_space *space,
	const struct bcm2711_shader_binary *binary,
	struct bcm2711_native_storage **storage)
{
	struct bcm2711_native_storage *created;
	uint8_t *destination;
	uint64_t bytes;
	uint64_t instruction;
	uint32_t index;
	uint32_t byte;
	int error;
	int released;

	/* A failed upload never publishes a half-filled native program to the caller. */
	if (storage == NULL)
		return EINVAL;
	*storage = NULL;

	/* Compiler products retain real immutable instruction arrays through their pipeline owners. */
	if (binary == NULL ||
	    binary->code == NULL ||
	    binary->code_count == 0)
		return EINVAL;

	/* Whole instruction byte counts are measured before allocation or any array access. */
	bytes = (uint64_t)binary->code_count * 8U;
	if (bytes > NATIVE_STORAGE_BYTES)
		return ENOTSUP;

	/* One native mapping owns the complete code stream; every code byte is written below, and the rest is never fetched as code. */
	error = bcm2711_native_storage_create_as(space, bytes, BCM2711_NATIVE_STORAGE_WRITTEN, &created);
	if (error != 0)
		return error;

	/* Numerical QPU words are stored explicitly in little-endian hardware order, independent of the host fixture. */
	destination = created->view->buffer->address;
	for (index = 0; index < binary->code_count; index++) {
		/* Every instruction keeps all eight native bytes without an unaligned CPU word store. */
		instruction = binary->code[index];
		for (byte = 0; byte < 8; byte++)
			destination[(size_t)index * 8U + byte] = (uint8_t)(instruction >> (byte * 8U));
	}

	/* All compiled bytes become visible before code addresses can enter a native record; the padding after them is never fetched as code. */
	error = bcm2711_native_storage_clean(created);
	if (error != 0) {
		released = bcm2711_native_storage_release(space, &created, true);
		if (released != 0)
			return released;
		return error;
	}

	/* Publication transfers the complete independent native code owner to its prepared job. */
	*storage = created;

	/* Succeeded: subsequent pipeline identity withdrawal cannot invalidate this job-owned uploaded instruction interval. */
	return 0;
}

/*
 * Consumes one upload owner only after native DMA retirement, preserving failed translation teardown in the space quarantine.
 * A caller-owned translation batch retains the mapped backing until checked end.
 */
int
bcm2711_native_storage_release(
	struct bcm2711_v3d_space *space,
	struct bcm2711_native_storage **storage,
	bool retired)
{
	struct bcm2711_native_storage *owned;
	bool cached;
	int error;

	/* A missing owner pointer cannot participate in an explicit consumption contract. */
	if (storage == NULL)
		return EINVAL;

	/* Already consumed owners require no further translation or physical retirement. */
	owned = *storage;
	if (owned == NULL)
		return 0;

	/* Logical callback completion alone never supplies proof that DMA stopped using this code or scratch interval. */
	if (!retired)
		return EBUSY;

	/* A malformed retirement context cannot consume an otherwise valid independent native owner. */
	if (space == NULL ||
	    space->native == NULL ||
	    owned->view == NULL)
		return EINVAL;

	/* A different controller cannot withdraw this owner's actual native VA reservation. */
	if (owned->space != space)
		return EINVAL;

	/* An idle view of a reusable size stays mapped for the next pass, marked with the session its bytes may belong to. */
	*storage = NULL;
	owned->view->owner = owned->owner;
	cached = cache_put(space, owned->view, owned->clean);
	if (cached) {
		kern_free(owned);
		return 0;
	}

	/* The native space owns a failed final unmap/flush; callers must never retry a consumed mapped reference. */
	error = bcm2711_v3d_memory_release(space, owned->view);
	kern_free(owned);
	if (error != 0)
		return error;

	/* Succeeded: the CPU root is consumed; a translation batch still owns backing until its checked end. */
	return 0;
}

/*
 * Unmaps every cached idle upload view and every unused snapshot.
 *
 * Recovery calls this after the native reset and before reclaiming
 * translations, so no cached reference keeps a VA reservation alive.  An
 * allocation that found no run calls it to have their RAM back, which is free
 * on return: a caller's open batch is ended here and begun again (no job runs
 * inside one).  On an error it may stay closed, and the caller's end fails.
 */
int
bcm2711_native_storage_drain(
	struct bcm2711_v3d_space *space)
{
	struct bcm2711_v3d_view *view;
	bool resume;
	int batch;
	int first;
	int error;

	/* Gathers the withdrawals in one batch; an engine that admits none leaves each release to itself. */
	resume = space->deferred;
	batch = 0;
	if (!resume)
		batch = bcm2711_v3d_memory_begin(space);

	/* Unused snapshots go first, so their pixels join the idle views released below. */
	first = snapshot_evict(space, 0, true);

	/* Releases both lists; a failed release stays in the space's quarantine. */
	for (;;) {
		/* Takes the next cached view from either list. */
		view = space->cache_pages;
		if (view != NULL) {
			space->cache_pages = view->cache_next;
		} else {
			view = space->cache_runs;
			if (view == NULL)
				break;
			space->cache_runs = view->cache_next;
		}
		view->cache_next = NULL;
		space->cache_bytes -= view->bytes;

		/* The cache's reference was the last, so this unmaps and frees the view. */
		error = bcm2711_v3d_memory_release(space, view);
		if (first == 0 && error != 0)
			first = error;
	}

	/* One flush precedes the return of every run, then a caller's batch goes on. */
	if (batch == 0) {
		error = bcm2711_v3d_memory_end(space);
		if (error == 0 && resume)
			error = bcm2711_v3d_memory_begin(space);
		if (first == 0 && error != 0)
			first = error;
	}

	/* Reports the first failed release. */
	if (first != 0)
		return first;

	/* Succeeded: no cached view holds a translation. */
	return 0;
}

/*
 * Drops each unused snapshot of a source nothing else holds, so that a run
 * whose last view was released is not kept for the copy made of it.  The
 * pixels join the idle views.  Nothing is dropped on an engine that is not
 * ready or has faulted: a release there only fails, which would fail the
 * caller too, and recovery drops every snapshot after its reset.
 */
int
bcm2711_native_snapshot_prune(
	struct bcm2711_v3d_space *space)
{
	unsigned long enabled;
	bool healthy;
	int error;

	/* Every asynchronous fault is recorded under the native IRQ guard. */
	enabled = spin_lock_irqsave(&space->native->hardware.guard);

	healthy = false;
	if (space->native->hardware.ready && !space->native->hardware.faulted)
		healthy = true;

	spin_unlock_irqrestore(&space->native->hardware.guard, enabled);

	/* The dead copies wait for recovery. */
	if (!healthy)
		return 0;

	/* Room for nothing new: only the dead sources' snapshots go. */
	error = snapshot_evict(space, 0, false);
	if (error != 0)
		return error;

	/* Succeeded: no unused snapshot keeps a source of its own. */
	return 0;
}

/*
 * Finds or makes the converted texture of one raster image interval and counts one more user.
 *
 * A snapshot is reused while its never-mapped source keeps the generation it
 * was converted at.  A stale unused one is converted again in place: only the
 * box the source's write ring names when it can, otherwise the whole image,
 * by the CPU or, when unit is set, by the caller's texture formatting unit job.
 * The caller holds the controller mutex, every earlier pass has retired, and
 * the caller drops its use with bcm2711_native_snapshot_put when its draw retires.
 */
int
bcm2711_native_snapshot_get(
	struct bcm2711_v3d_space *space,
	struct bcm2711_buffer *buffer,
	uint64_t offset,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	const void *raster,
	size_t raster_bytes,
	bool unit,
	struct bcm2711_native_snapshot **result)
{
	int error;

	/* An RGBA8 or BGRA8 image has four-byte texels. */
	error = bcm2711_native_snapshot_get_texel(space, buffer, offset, width, height, pitch, 4U, raster, raster_bytes, unit, result);
	if (error != 0)
		return error;

	/* Succeeded: the caller samples the snapshot's pixels until its draw retires. */
	return 0;
}

/*
 * Finds or makes the converted texture of one raster interval of one- to sixteen-byte texels.
 *
 * As bcm2711_native_snapshot_get; texel_bytes is part of the key.  A snapshot
 * of one- or two-byte texels is always converted whole (the plane of a
 * decoded picture changes whole).
 */
int
bcm2711_native_snapshot_get_texel(
	struct bcm2711_v3d_space *space,
	struct bcm2711_buffer *buffer,
	uint64_t offset,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint32_t texel_bytes,
	const void *raster,
	size_t raster_bytes,
	bool unit,
	struct bcm2711_native_snapshot **result)
{
	int error;

	/* Level 0 alone, in its strict UIF size. */
	error = bcm2711_native_snapshot_get_levels(space, buffer, offset, width, height, pitch, texel_bytes, raster, raster_bytes, unit, 1, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the caller samples the snapshot's pixels until its draw retires. */
	return 0;
}

/*
 * As bcm2711_native_snapshot_get_texel, for a mip tree of levels levels
 * (more than one) of tree_bytes, which only the texture formatting unit
 * fills (unit), whole, each time its source changed; levels is part of the
 * key.  One level is bcm2711_native_snapshot_get_texel.
 */
int
bcm2711_native_snapshot_get_levels(
	struct bcm2711_v3d_space *space,
	struct bcm2711_buffer *buffer,
	uint64_t offset,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint32_t texel_bytes,
	const void *raster,
	size_t raster_bytes,
	bool unit,
	uint32_t levels,
	uint32_t tree_bytes,
	struct bcm2711_native_snapshot **result)
{
	struct bcm2711_native_snapshot *snapshot;
	const void *whole;
	uint32_t bytes;
	bool updated;
	bool foreign;
	int error;

	/* A source a process can write through a CPU mapping has no generation to trust. */
	*result = NULL;
	if (space->snapshot_limit == 0 || buffer->host_mapped)
		return ENOTSUP;
	error = bcm2711_native_texture_size_texel(width, height, texel_bytes, &bytes);
	if (error != 0)
		return error;

	/* A mip tree is the unit's alone, and as large as its levels. */
	if (levels == 0)
		levels = 1;
	if (levels > 1U) {
		if (!unit || tree_bytes < bytes)
			return ENOTSUP;
		bytes = tree_bytes;
	}
	space->snapshot_serial++;

	/* A whole conversion left to the unit reads no raster on the CPU. */
	whole = raster;
	if (unit)
		whole = NULL;

	/* Finds the snapshot of exactly this interval and layout. */
	for (snapshot = space->snapshots; snapshot != NULL; snapshot = snapshot->next) {
		/* Every key field must match; a different view of the same run is another snapshot. */
		if (snapshot->buffer == buffer &&
		    snapshot->offset == offset &&
		    snapshot->width == width &&
		    snapshot->height == height &&
		    snapshot->pitch == pitch &&
		    snapshot->texel_bytes == texel_bytes &&
		    snapshot->levels == levels)
			break;
	}

	/*
	 * A known snapshot is converted again only when its source changed and
	 * no draw samples it.  One whose pixels may hold another session's
	 * earlier bytes is zeroed and converted whole before this session
	 * samples it.
	 */
	if (snapshot != NULL) {
		foreign = snapshot->owner != 0 && snapshot->owner != space->builder;
		if (foreign || !snapshot->valid || snapshot->generation != buffer->generation) {
			if (snapshot->users != 0)
				return ENOTSUP;
			if (foreign) {
				error = snapshot_scrub(snapshot);
				if (error != 0)
					return error;
			}

			/* Converted four-byte pixels with a known small change are brought up to date in place. */
			updated = false;
			if (snapshot->valid && texel_bytes == 4U && levels == 1U) {
				error = snapshot_update(snapshot, raster, raster_bytes, unit, &updated);
				if (error != 0)
					return error;
			}

			/* Anything else is converted whole. */
			if (!updated) {
				error = snapshot_fill(snapshot, whole, raster_bytes);
				if (error != 0)
					return error;
				space->snapshot_fills++;
			}
		}
		snapshot->users++;
		snapshot->used = space->snapshot_serial;
		*result = snapshot;
		return 0;
	}

	/* Makes room among unused snapshots; a full cache of used ones leaves the private copy. */
	error = snapshot_evict(space, bytes, false);
	if (error != 0)
		return error;

	/*
	 * Creates the new entry with its own pixels before converting; pixels
	 * the building session left are given again unzeroed, and the snapshot
	 * remembers that session until it is scrubbed (a CPU conversion
	 * rewrites the texture's bytes but not the rest of the page).
	 */
	snapshot = kern_calloc(1, sizeof(*snapshot));
	if (snapshot == NULL)
		return ENOMEM;
	error = bcm2711_native_storage_create_as(space, bytes, BCM2711_NATIVE_STORAGE_OWNED, &snapshot->pixels);
	if (error != 0) {
		kern_free(snapshot);
		return error;
	}
	if (snapshot->pixels->stale)
		snapshot->owner = snapshot->pixels->owner;
	snapshot->offset = offset;
	snapshot->width = width;
	snapshot->height = height;
	snapshot->pitch = pitch;
	snapshot->texel_bytes = texel_bytes;
	snapshot->levels = levels;

	/* The first conversion defines the generation the snapshot is valid for. */
	snapshot->buffer = buffer;
	error = snapshot_fill(snapshot, whole, raster_bytes);
	if (error != 0) {
		snapshot->buffer = NULL;
		(void)bcm2711_native_storage_release(space, &snapshot->pixels, true);
		kern_free(snapshot);
		return error;
	}
	space->snapshot_fills++;

	/* The snapshot holds its source run, so the run's flags and generation stay readable. */
	bcm2711_buffer_retain(buffer);
	snapshot->users = 1;
	snapshot->used = space->snapshot_serial;
	snapshot->next = space->snapshots;
	space->snapshots = snapshot;
	space->snapshot_bytes += snapshot->pixels->view->bytes;
	bcm2711_buffer_pool_snapshots(space->snapshot_bytes);
	*result = snapshot;

	/* Succeeded: the caller samples the snapshot's pixels until its draw retires. */
	return 0;
}

/*
 * Finds or makes the 16-bit copy of count 32-bit indices of a buffer.
 *
 * The key is the buffer, the offset and the count, with texel_bytes zero so
 * that no texture snapshot matches it.  A copy is narrowed again only when
 * its source's generation moved and no draw reads it; a source that held an
 * index too large is not read again until its generation moves.
 */
int
bcm2711_native_snapshot_get_indices(
	struct bcm2711_v3d_space *space,
	struct bcm2711_buffer *buffer,
	uint64_t offset,
	uint32_t count,
	const void *indices,
	size_t indices_bytes,
	struct bcm2711_native_snapshot **result)
{
	struct bcm2711_native_snapshot *snapshot;
	uint64_t bytes;
	bool foreign;
	int error;

	/* A source a process can write through a CPU mapping has no generation to trust. */
	*result = NULL;
	if (space->snapshot_limit == 0 || buffer->host_mapped || indices == NULL)
		return ENOTSUP;
	if (count == 0 || (uint64_t)count * 4U > indices_bytes)
		return EINVAL;
	bytes = ((uint64_t)count * 2U + 63U) & ~63ULL;
	space->snapshot_serial++;

	/* Finds the copy of exactly these indices. */
	for (snapshot = space->snapshots; snapshot != NULL; snapshot = snapshot->next) {
		/* Every key field must match. */
		if (snapshot->buffer == buffer &&
		    snapshot->offset == offset &&
		    snapshot->texel_bytes == 0 &&
		    snapshot->width == count)
			break;
	}

	/* A known copy: refused at this generation, or narrowed again when its source changed and no draw reads it. */
	if (snapshot != NULL) {
		if (snapshot->unfit && snapshot->generation == buffer->generation)
			return ENOTSUP;
		foreign = snapshot->owner != 0 && snapshot->owner != space->builder;
		if (foreign || !snapshot->valid || snapshot->generation != buffer->generation) {
			if (snapshot->users != 0)
				return ENOTSUP;
			if (foreign) {
				error = snapshot_scrub(snapshot);
				if (error != 0)
					return error;
			}
			error = snapshot_narrow(snapshot, indices, indices_bytes);
			if (error != 0)
				return error;
			space->snapshot_fills++;
		}
		snapshot->users++;
		snapshot->used = space->snapshot_serial;
		*result = snapshot;
		return 0;
	}

	/* Makes room among unused snapshots; a full cache of used ones leaves the 32-bit indices. */
	error = snapshot_evict(space, bytes, false);
	if (error != 0)
		return error;

	/* The new entry with its own storage, remembering a building session whose bytes the padding may hold. */
	snapshot = kern_calloc(1, sizeof(*snapshot));
	if (snapshot == NULL)
		return ENOMEM;
	error = bcm2711_native_storage_create_as(space, bytes, BCM2711_NATIVE_STORAGE_OWNED, &snapshot->pixels);
	if (error != 0) {
		kern_free(snapshot);
		return error;
	}
	if (snapshot->pixels->stale)
		snapshot->owner = snapshot->pixels->owner;
	snapshot->offset = offset;
	snapshot->width = count;
	snapshot->height = 1;
	snapshot->pitch = count * 4U;
	snapshot->texel_bytes = 0;
	snapshot->levels = 1;

	/*
	 * The first narrowing defines the generation; an unfit source is kept
	 * as a refusal, so its indices are not read again at this generation.
	 */
	snapshot->buffer = buffer;
	error = snapshot_narrow(snapshot, indices, indices_bytes);
	if (error != 0 && error != ENOTSUP) {
		snapshot->buffer = NULL;
		(void)bcm2711_native_storage_release(space, &snapshot->pixels, true);
		kern_free(snapshot);
		return error;
	}
	space->snapshot_fills++;
	bcm2711_buffer_retain(buffer);
	snapshot->used = space->snapshot_serial;
	snapshot->next = space->snapshots;
	space->snapshots = snapshot;
	space->snapshot_bytes += snapshot->pixels->view->bytes;
	bcm2711_buffer_pool_snapshots(space->snapshot_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the caller's draw reads the copy until it retires. */
	snapshot->users = 1;
	*result = snapshot;
	return 0;
}

/*
 * Drops one draw's use of a snapshot after the draw's DMA retired.
 */
void
bcm2711_native_snapshot_put(
	struct bcm2711_native_snapshot *snapshot)
{
	/* A snapshot with no user may be converted again or evicted by a later pass. */
	if (snapshot->users == 0)
		__builtin_trap();
	snapshot->users--;
}

/*
 * Marks a snapshot's pixels as converted once the unit job that writes them completed.
 *
 * A pass that never ran or failed leaves the snapshot invalid, and its next use converts it again.
 */
void
bcm2711_native_snapshot_filled(
	struct bcm2711_native_snapshot *snapshot)
{
	/* The generation recorded when the job was prepared stays the one the pixels match at least. */
	snapshot->valid = true;
}

/* Reports whether an upload owner is a live, cached, whole private allocation the CPU may clean. */
static int
storage_cleanable(
	const struct bcm2711_native_storage *storage)
{
	struct bcm2711_v3d_view *view;
	struct bcm2711_buffer *buffer;

	/* An absent or partially retired owner grants no usable native input. */
	if (storage == NULL || storage->view == NULL)
		return EINVAL;
	view = storage->view;

	/* Quarantined or dead translations cannot be cleaned back into executable ownership. */
	if (view->quarantined || view->references == 0)
		return EIO;

	/* Actual cached backing must cover the entire declared upload interval. */
	buffer = view->buffer;
	if (buffer == NULL || buffer->address == NULL)
		return EINVAL;

	/* This private owner never treats non-cacheable exported storage as a cached alias. */
	if (buffer->uncached)
		return EINVAL;

	/* Padding and logical bytes belong to the same whole mapped allocation. */
	if (storage->bytes == 0 ||
	    storage->bytes > buffer->bytes ||
	    buffer->bytes > buffer->memory.size ||
	    buffer->memory.size != view->bytes)
		return EINVAL;

	/* Succeeded: the owner's whole mapped allocation may be cleaned. */
	return 0;
}

/*
 * Takes one idle cached view of exactly the page-rounded size, or NULL; a
 * larger run the given nonzero owner left is preferred to another of the
 * same size.
 */
static struct bcm2711_v3d_view *
cache_take(
	struct bcm2711_v3d_space *space,
	uint64_t bytes,
	uint64_t owner)
{
	struct bcm2711_v3d_view **position;
	struct bcm2711_v3d_view **first;
	struct bcm2711_v3d_view *view;
	uint64_t rounded;

	/* Single pages come from their own list without a search. */
	rounded = (bytes + 4095U) & ~4095ULL;
	if (rounded == 4096U) {
		view = space->cache_pages;
		if (view == NULL)
			return NULL;
		space->cache_pages = view->cache_next;
		view->cache_next = NULL;
		space->cache_bytes -= view->bytes;
		return view;
	}

	/* Larger runs are matched by exact size, the owner's own first. */
	first = NULL;
	for (position = &space->cache_runs; *position != NULL; position = &(*position)->cache_next) {
		/* Remembers the first run of the same page count, and stops there without an owner or at one the owner left. */
		if ((*position)->bytes != rounded)
			continue;
		if (first == NULL)
			first = position;
		if (owner == 0 || (*position)->owner == owner)
			break;
	}
	if (*position == NULL)
		position = first;
	if (position == NULL)
		return NULL;
	view = *position;
	*position = view->cache_next;
	view->cache_next = NULL;
	space->cache_bytes -= view->bytes;

	/* Succeeded: the caller now owns the cache's reference of the view. */
	return view;
}

/* Keeps one retired private upload view mapped for reuse when it fits the cache; clean says it has no dirty line. */
static bool
cache_put(
	struct bcm2711_v3d_space *space,
	struct bcm2711_v3d_view *view,
	bool clean)
{
	/*
	 * Only a sole, healthy, cached-RAM private view of bounded size is kept.
	 * A view whose run came from the driver's buffer pool goes back at once:
	 * an idle one kept here would hold low RAM that the pool was set aside to
	 * give to later placements.
	 */
	if (view->references != 1 ||
	    view->quarantined ||
	    view->pending_release ||
	    view->buffer == NULL ||
	    view->buffer->uncached ||
	    view->buffer->pooled)
		return false;
	if (view->bytes > NATIVE_CACHE_VIEW_BYTES || space->cache_bytes + view->bytes > space->cache_limit)
		return false;

	/* A faulted engine retires views through recovery instead of keeping them. */
	if (!space->native->hardware.ready || space->native->hardware.faulted)
		return false;

	/*
	 * The cache keeps no dirty line: a view given again
	 * without zeroing must not later write back the bytes of a user that
	 * failed before cleaning over what the device wrote since.  A
	 * device-only view cleaned since its zeroing has none.
	 */
	if (!clean)
		kern_dcache_clean_range(view->buffer->address, (size_t)view->buffer->memory.size);

	/* Pushes the view on the list of its size class. */
	if (view->bytes == 4096U) {
		view->cache_next = space->cache_pages;
		space->cache_pages = view;
	} else {
		view->cache_next = space->cache_runs;
		space->cache_runs = view;
	}
	space->cache_bytes += view->bytes;

	/* Succeeded: the cache holds the view's last reference. */
	return true;
}

/*
 * Converts the snapshot's source raster into its UIF pixels and records the source generation.
 *
 * Without a raster the caller's texture formatting unit job writes the
 * pixels when its pass runs; the snapshot stays invalid until
 * bcm2711_native_snapshot_filled reports that job's completion.
 */
static int
snapshot_fill(
	struct bcm2711_native_snapshot *snapshot,
	const void *raster,
	size_t raster_bytes)
{
	int error;

	/* The generation is recorded first; a unit fill reads the source no earlier than this. */
	snapshot->generation = snapshot->buffer->generation;
	snapshot->valid = false;
	if (raster == NULL)
		return 0;

	/* The CPU conversion writes every block, including zero padding; four-byte texels have the faster copy. */
	if (snapshot->texel_bytes == 4U) {
		error = bcm2711_native_texture_copy(
			snapshot->width,
			snapshot->height,
			raster,
			snapshot->pitch,
			raster_bytes,
			snapshot->pixels->view->buffer->address,
			(size_t)snapshot->pixels->bytes);
	} else {
		error = bcm2711_native_texture_copy_texel(
			snapshot->width,
			snapshot->height,
			snapshot->texel_bytes,
			raster,
			snapshot->pitch,
			raster_bytes,
			snapshot->pixels->view->buffer->address,
			(size_t)snapshot->pixels->bytes);
	}

	/* A conversion that failed leaves the snapshot invalid. */
	if (error != 0)
		return error;

	/* The device reads the pixels only after the CPU cache wrote them back. */
	error = bcm2711_native_storage_clean(snapshot->pixels);
	if (error != 0)
		return error;

	/* Succeeded: the snapshot matches its source until the source's generation moves. */
	snapshot->valid = true;
	return 0;
}

/*
 * Narrows a copy's source indices to 16 bits and records the source
 * generation.  ENOTSUP marks the copy unfit when an index is 0xffff or more
 * (0xffff is the 16-bit restart index); the copy then stays invalid.
 */
static int
snapshot_narrow(
	struct bcm2711_native_snapshot *snapshot,
	const void *indices,
	size_t indices_bytes)
{
	const uint32_t *source;
	uint16_t *copy;
	uint32_t index;
	uint32_t value;
	int error;

	/* The generation is recorded first; the source is read no earlier than this. */
	snapshot->generation = snapshot->buffer->generation;
	snapshot->valid = false;
	snapshot->unfit = false;
	if ((uint64_t)snapshot->width * 4U > indices_bytes ||
	    (uint64_t)snapshot->width * 2U > snapshot->pixels->bytes)
		return EINVAL;

	/* Every index, refused at the first too large for 16 bits. */
	source = indices;
	copy = snapshot->pixels->view->buffer->address;
	for (index = 0; index < snapshot->width; index++) {
		/* One index. */
		value = source[index];
		if (value >= 0xffffU) {
			snapshot->unfit = true;
			return ENOTSUP;
		}
		copy[index] = (uint16_t)value;
	}

	/* The device reads the copy only after the CPU cache wrote it back. */
	error = bcm2711_native_storage_clean(snapshot->pixels);
	if (error != 0)
		return error;

	/* Succeeded: the copy matches its source until the source's generation moves. */
	snapshot->valid = true;
	return 0;
}

/*
 * Zeroes an unused snapshot's whole pixels, which may hold another
 * session's earlier bytes, and leaves it to be converted whole.
 */
static int
snapshot_scrub(
	struct bcm2711_native_snapshot *snapshot)
{
	/* Nothing of the earlier session remains, and the pixels match no generation. */
	kern_memset(snapshot->pixels->view->buffer->address, 0, (size_t)snapshot->pixels->view->bytes);
	snapshot->pixels->owner = 0;
	snapshot->owner = 0;
	snapshot->valid = false;

	/* The zeroes reach memory before the device or a later unit job writes the pixels. */
	return bcm2711_native_storage_clean(snapshot->pixels);
}

/*
 * Converts only the box a valid snapshot's source changed since the snapshot's generation.
 *
 * updated stays false when the source's write ring cannot name every change,
 * or, when unit is set, when the change is too large for the CPU; the caller
 * then converts the whole image.  A failure leaves the snapshot invalid.
 */
static int
snapshot_update(
	struct bcm2711_native_snapshot *snapshot,
	const void *raster,
	size_t raster_bytes,
	bool unit,
	bool *updated)
{
	uint64_t generation;
	uint64_t bytes;
	uint64_t column_bytes;
	uint32_t box[4];
	uint32_t column;
	uint32_t first_row;
	uint32_t end_row;
	bool known;
	int error;

	/* Without the raster on the CPU only a whole conversion by the unit is possible. */
	*updated = false;
	if (raster == NULL)
		return 0;

	/*
	 * Reads the generation before the ring, so the box covers at least every
	 * write up to it; a later write only widens the box.
	 */
	generation = snapshot->buffer->generation;
	known = bcm2711_v3d_memory_changes(snapshot->buffer, snapshot->offset, snapshot->generation, box);
	if (!known)
		return 0;

	/* Another view of the run at the same offset may name pixels outside this image. */
	if (box[2] > snapshot->width)
		box[2] = snapshot->width;
	if (box[3] > snapshot->height)
		box[3] = snapshot->height;

	/* No change inside the image leaves the pixels valid for the new generation. */
	if (box[0] >= box[2] || box[1] >= box[3]) {
		snapshot->generation = generation;
		*updated = true;
		return 0;
	}

	/* Next to the unit, the CPU takes only a small box of whole utiles. */
	bytes = (uint64_t)(((box[2] + 3U) & ~3U) - (box[0] & ~3U)) * (((box[3] + 3U) & ~3U) - (box[1] & ~3U)) * 4U;
	if (unit && bytes > NATIVE_SNAPSHOT_UPDATE_BYTES)
		return 0;

	/* The pixels are invalid from the first byte the CPU writes until the clean completes. */
	snapshot->valid = false;
	error = bcm2711_native_texture_copy_box(
		snapshot->width,
		snapshot->height,
		raster,
		snapshot->pitch,
		raster_bytes,
		snapshot->pixels->view->buffer->address,
		(size_t)snapshot->pixels->bytes,
		box);
	if (error != 0)
		return error;

	/*
	 * Writes back the changed block rows of each touched 32-pixel column, which
	 * is contiguous in the column-major layout.  Widening to utiles stays in the
	 * block rows and columns of the box.
	 */
	column_bytes = (uint64_t)((snapshot->height + 7U) / 8U) * 1024U;
	first_row = box[1] / 8U;
	end_row = (box[3] - 1U) / 8U + 1U;
	for (column = box[0] / 32U; column <= (box[2] - 1U) / 32U; column++) {
		error = bcm2711_native_storage_clean_range(
			snapshot->pixels,
			column * column_bytes + (uint64_t)first_row * 1024U,
			(uint64_t)(end_row - first_row) * 1024U);
		if (error != 0)
			return error;
	}

	/* The pixels match the source at the generation read before the ring. */
	snapshot->generation = generation;
	snapshot->valid = true;
	*updated = true;

	/* Succeeded: the snapshot is current without a whole conversion. */
	return 0;
}

/*
 * Evicts unused snapshots until bytes more fit, or every unused one when all is set.
 *
 * Snapshots whose source only the cache still holds go first, then the least
 * recently used.  ENOTSUP means the used snapshots alone fill the cache.
 */
static int
snapshot_evict(
	struct bcm2711_v3d_space *space,
	uint64_t bytes,
	bool all)
{
	struct bcm2711_native_snapshot **position;
	struct bcm2711_native_snapshot **oldest;
	struct bcm2711_native_snapshot *snapshot;
	uint64_t padded;
	int first;
	int error;

	/* Releases snapshots of destroyed sources and, for a drain, every unused one. */
	first = 0;
	position = &space->snapshots;
	while (*position != NULL) {
		snapshot = *position;

		/* A sampled snapshot stays until its draw retires. */
		if (snapshot->users != 0 || (!all && snapshot->buffer->references > 1)) {
			position = &snapshot->next;
			continue;
		}
		*position = snapshot->next;
		error = snapshot_release(space, snapshot);
		if (first == 0 && error != 0)
			first = error;
	}

	/* Evicts least recently used snapshots until the new pixels fit. */
	padded = (bytes + 4095U) & ~4095ULL;
	while (space->snapshot_bytes + padded > space->snapshot_limit) {
		/* Finds the unused snapshot used longest ago. */
		oldest = NULL;
		for (position = &space->snapshots; *position != NULL; position = &(*position)->next) {
			/* Only an unused snapshot is a candidate. */
			if ((*position)->users == 0 && (oldest == NULL || (*position)->used < (*oldest)->used))
				oldest = position;
		}

		/* Used snapshots alone fill the cache; the caller keeps a private copy. */
		if (oldest == NULL) {
			if (first != 0)
				return first;
			return ENOTSUP;
		}
		snapshot = *oldest;
		*oldest = snapshot->next;
		error = snapshot_release(space, snapshot);
		if (first == 0 && error != 0)
			first = error;
	}

	/* Reports the first failed release, which stays in the space's quarantine. */
	if (first != 0)
		return first;

	/* Succeeded: the requested bytes fit beside the remaining snapshots. */
	return 0;
}

/* Releases one unlinked unused snapshot's pixels and source hold. */
static int
snapshot_release(
	struct bcm2711_v3d_space *space,
	struct bcm2711_native_snapshot *snapshot)
{
	int error;

	/*
	 * Every pass that sampled the pixels has retired, so they can join the
	 * idle views, unmarked: other sessions may have converted or updated
	 * them since the session that made them.
	 */
	space->snapshot_bytes -= snapshot->pixels->view->bytes;
	bcm2711_buffer_pool_snapshots(space->snapshot_bytes);
	snapshot->pixels->owner = 0;
	error = bcm2711_native_storage_release(space, &snapshot->pixels, true);
	bcm2711_buffer_release(snapshot->buffer);
	kern_free(snapshot);
	if (error != 0)
		return error;

	/* Succeeded: neither the pixels nor the source hold remain. */
	return 0;
}
