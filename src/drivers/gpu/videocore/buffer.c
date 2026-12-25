/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Every allocation has one contiguous run, a stable CPU view and checked owners. */
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/buffer.h"
#include "drivers/gpu/videocore/buffer-pool.h"

/* Bounds storage descriptions independently of available physical memory. */
#define BUFFER_MAX_BYTES (256ULL * 1024U * 1024U)

/* The last identity handed to a run; allocation is serialized by each device's mutex, and the counter only grows. */
static uint64_t buffer_identities;

/* Architectures without Normal non-cacheable RAM cannot satisfy coherent allocations. */
extern int kern_pmem_map_uncached(const struct kern_pmem *run, void **mapped) __attribute__((weak));
extern int kern_pmem_unmap_uncached(void *mapped, size_t size) __attribute__((weak));

static int place_run(size_t rounded, size_t alignment, uint64_t limit, struct bcm2711_buffer *buffer);
static int retire_run(struct bcm2711_buffer *buffer);

/*
 * Allocates a page-rounded contiguous run satisfying a device's address limit.
 * Failures leave no allocation owned by the caller.
 */
int
bcm2711_buffer_create(
	uint64_t bytes,
	uint64_t limit,
	size_t alignment,
	struct bcm2711_buffer **result)
{
	struct bcm2711_buffer *buffer;
	size_t rounded;
	int error;
	int released;

	/* Keeps byte rounding and physical placement representable. */
	*result = NULL;
	if (bytes == 0 || bytes > BUFFER_MAX_BYTES)
		return EINVAL;
	if (alignment < 4096U || (alignment & (alignment - 1U)) != 0)
		return EINVAL;
	rounded = (size_t)((bytes + 4095U) & ~4095ULL);

	/* Creates the owner before acquiring its physical allocation. */
	buffer = kern_calloc(1, sizeof(*buffer));
	if (buffer == NULL)
		return ENOMEM;

	/* Allocates under the native placement contract, without a bus-address alias. */
	error = place_run(rounded, alignment, limit, buffer);
	if (error != 0) {
		kern_free(buffer);
		return error;
	}

	/* Verifies the actual run rather than trusting requested placement flags. */
	if (buffer->memory.size != rounded ||
	    (buffer->memory.paddr & (alignment - 1U)) != 0 ||
	    buffer->memory.paddr > UINT64_MAX - (rounded - 1U) ||
	    (limit != 0 &&
	     (buffer->memory.paddr > limit ||
	      rounded - 1U > limit - buffer->memory.paddr))) {
		/* No device has seen this malformed placement, so physical retirement is safe. */
		released = retire_run(buffer);
		if (released != 0) {
			kern_logf("bcm2711: retained invalid placement (%d)\n", released);
			return ENOTSUP;
		}

		/* The descriptor no longer owns physical storage. */
		kern_free(buffer);
		return ENOTSUP;
	}

	/* A successful allocation must supply a usable CPU view of the whole run. */
	buffer->address = kern_pmem_to_kernel(buffer->memory.paddr);
	if (buffer->address == NULL) {
		released = retire_run(buffer);
		if (released != 0) {
			/* Preserves the descriptor of a run the allocator refused to retire. */
			kern_logf("bcm2711: unmapped allocation release failed %d\n", released);
			return EFAULT;
		}

		/* The allocator retired the failed CPU view without any DMA publication. */
		kern_free(buffer);
		return EFAULT;
	}

	/* Initializes the bytes before sharing this immutable placement with another owner. */
	kern_memset(buffer->address, 0, rounded);
	spin_init(&buffer->guard, LOCK_RANK_DEVICE, "bcm2711-buffer");
	buffer->bytes = bytes;
	buffer->references = 1;
	buffer->identity = __atomic_add_fetch(&buffer_identities, 1U, __ATOMIC_RELAXED);
	*result = buffer;

	/* Succeeded: the caller holds the initial reference to zeroed contiguous RAM. */
	return 0;
}

/*
 * Allocates one Normal non-cacheable run without retaining a cached CPU alias.
 */
int
bcm2711_buffer_create_uncached(
	uint64_t bytes,
	uint64_t limit,
	size_t alignment,
	struct bcm2711_buffer **result)
{
	struct bcm2711_buffer *buffer;
	void *mapped;
	int error;

	/* Both alias lifetime operations must exist before any physical allocation is acquired. */
	*result = NULL;
	if (kern_pmem_map_uncached == NULL || kern_pmem_unmap_uncached == NULL)
		return ENOTSUP;

	/* The initial unpublished owner supplies checked placement and zeroed bytes. */
	error = bcm2711_buffer_create(bytes, limit, alignment, &buffer);
	if (error != 0)
		return error;

	/* Mapping cleans and discards the former direct-map cache lines before publishing Normal NC translations. */
	mapped = NULL;
	error = kern_pmem_map_uncached(&buffer->memory, &mapped);
	if (error != 0) {
		bcm2711_buffer_release(buffer);
		return error;
	}

	/* No later CPU owner reads or writes the allocation's former cached direct-map address. */
	buffer->address = mapped;
	buffer->uncached = true;
	*result = buffer;

	/* Succeeded: all retained CPU owners use the same Normal non-cacheable RAM alias. */
	return 0;
}

/*
 * Retains storage protected by an existing reference or a publisher's mutex.
 */
void
bcm2711_buffer_retain(
	struct bcm2711_buffer *buffer)
{
	unsigned long enabled;

	/* Detects reference misuse before creating an unbounded lifetime or resurrection. */
	enabled = spin_lock_irqsave(&buffer->guard);

	if (buffer->references == 0 || buffer->references == UINT64_MAX)
		__builtin_trap();
	buffer->references++;

	spin_unlock_irqrestore(&buffer->guard, enabled);

	/* Succeeded: the physical allocation has another independently protected owner. */
	return;
}

/*
 * Releases one reference after its owner has stopped every DMA use.
 * A failed physical release keeps the run and descriptor allocated.
 */
void
bcm2711_buffer_release(
	struct bcm2711_buffer *buffer)
{
	unsigned long enabled;
	uint64_t remaining;
	int error;

	/* Drops exactly one live reference while another device may retain the allocation. */
	enabled = spin_lock_irqsave(&buffer->guard);

	if (buffer->references == 0)
		__builtin_trap();
	buffer->references--;
	remaining = buffer->references;

	spin_unlock_irqrestore(&buffer->guard, enabled);

	/* Other resource or DMA owners still need the same CPU and physical addresses. */
	if (remaining != 0)
		return;

	/* Every native, resource and VM owner has retired before its uncached translation can be removed. */
	if (buffer->uncached) {
		error = kern_pmem_unmap_uncached(buffer->address, buffer->memory.size);
		if (error != 0) {
			kern_logf("bcm2711: retained failed uncached release %d\n", error);
			return;
		}

		/* A failed later physical release retains RAM without exposing a stale CPU alias. */
		buffer->uncached = false;
		buffer->address = NULL;
	}

	/* Only the final stopped owner may return the physical run to where it came from. */
	error = retire_run(buffer);
	if (error != 0) {
		kern_logf("bcm2711: retained failed physical release %d\n", error);
		return;
	}

	/* No shared reference or native access remains. */
	kern_free(buffer);

	/* Succeeded: the last retired allocation no longer owns CPU or physical storage. */
	return;
}

/*
 * Places a new run: from the kernel's allocator first, and from the driver's
 * pool only when the allocator has no run for it, so that the pool stays
 * free for the placements made after low RAM has broken up.  When neither
 * has one, the allocator's answer is returned.
 */
static int
place_run(
	size_t rounded,
	size_t alignment,
	uint64_t limit,
	struct bcm2711_buffer *buffer)
{
	int error;
	int pooled;

	/* Takes the run from the kernel's allocator. */
	error = kern_pmem_alloc_limited(rounded, alignment, limit, 0, &buffer->memory);
	if (error == 0)
		return 0;

	/* Any other refusal is not a shortage the pool can answer. */
	if (error != ENOMEM)
		return error;

	/* Takes it from the pool instead; a pool without room leaves the first answer. */
	pooled = bcm2711_buffer_pool_take(rounded, alignment, limit, &buffer->memory);
	if (pooled != 0)
		return error;
	buffer->pooled = true;

	/* Succeeded: the run is the pool's. */
	return 0;
}

/* Returns a run to its source; a pool's run never reaches the kernel's allocator. */
static int
retire_run(
	struct bcm2711_buffer *buffer)
{
	int error;

	/* The pool takes back its own units, the allocator the rest. */
	if (buffer->pooled)
		error = bcm2711_buffer_pool_give(&buffer->memory);
	else
		error = kern_pmem_free(&buffer->memory);

	/* Reports why the run was kept. */
	if (error != 0)
		return error;

	/* Succeeded: the run is returned. */
	return 0;
}
