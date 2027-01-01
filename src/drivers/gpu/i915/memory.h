/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The driver's memory objects.
 *
 * Two kinds of object live here, and they are kept apart on purpose:
 *
 *   GT objects       the pages the GT itself owns -- status pages, rings,
 *                    context images, page-table pages, the scratch page and
 *                    display buffers.  They come from the kernel DMA device
 *                    (a DMA vector, or one coherent run above the vector
 *                    cap), are handed out from a fixed pool, and are bound
 *                    into the GGTT windows of ggtt.h.
 *   session objects  the storage of GPU sessions.  Each one is a single
 *                    physically contiguous run from the page manager, seen
 *                    through the kernel direct map, and is bound into a
 *                    session's private address space (ppgtt.h).
 *
 * The first holds the objects the GT start creates, with their GGTT
 * binding; the second is the software VM of the sessions.  They are unified later; until then neither borrows the other's
 * allocator.
 */

#ifndef DRIVERS_GPU_I915_MEMORY_H
#define DRIVERS_GPU_I915_MEMORY_H

#include <drivers/generic/dma.h>
#include <drivers/kapi/pmem.h>
#include <stddef.h>
#include <stdint.h>

struct i915_mmio;
struct i915_ppgtt;

/* The page every GT object and every GT page-table page is made of. */
#define I915_GT_PAGE_BYTES		4096U

/* How many 64-bit entries one table page holds. */
#define I915_GT_PTES_PER_PAGE		(I915_GT_PAGE_BYTES / 8U)

/*
 * The GT window: GGTT pages at the top of the GGTT for the GT's own
 * objects (64 MiB), and the bitmap words that track it.  A render context
 * takes about 30 pages (image, ring, timeline); 1 MiB ran out with a
 * compositor, its display swapchain and three clients.  The
 * GGTT is 4 GiB on Gen12 and zedBSD is a client OS: the windows are sized
 * for many windows and displays, not to save table space.
 */
#define I915_GT_GGTT_PAGES		16384U
#define I915_GT_GGTT_WORDS		(I915_GT_GGTT_PAGES / 32U)

/*
 * The display window: GGTT pages for scanout buffers directly below the GT
 * window (1 GiB: the compositor's swapchain and the clients' fullscreen
 * buffers, full HD or 4K, with 256 KiB alignment and guards), and the bitmap words that track it.
 */
#define I915_GT_DISPLAY_PAGES		262144U
#define I915_GT_DISPLAY_WORDS		(I915_GT_DISPLAY_PAGES / 32U)

/*
 * How many GT objects the pool holds: a status page, a ring and a context
 * image per engine, the scratch page, the page-table pages, and the
 * objects of the draw paths.  64 ran out once three contexts and four user
 * objects were live together, and 128 once about thirty windows were open:
 * the pool now grows a block of I915_GT_OBJECT_BLOCK slots at a
 * time, up to I915_GT_OBJECT_BLOCKS blocks.  A block is never moved or
 * freed while the device runs, so an object's address stays valid.
 */
#define I915_GT_OBJECT_BLOCK		128U
#define I915_GT_OBJECT_BLOCKS		16U
#define I915_GT_MAX_OBJECTS		(I915_GT_OBJECT_BLOCK * I915_GT_OBJECT_BLOCKS)

/*
 * How many borrowed display ranges the memory remembers for a resume: the
 * firmware's (a few), and the runs of the frames sessions present
 * (drv_i915_gt_display_bind_run(): 4 zero-copy frames of the resident
 * output, 24 overlay frames and 4 of the display 9 flips), with room to
 * spare.
 */
#define I915_GT_FOREIGN_MAX		40U

/* The page every session object and session page-table page is made of. */
#define I915_PAGE_BYTES			4096U

/*
 * The largest contiguous session object handed to a session, which is also
 * the largest Vulkan memory allocation the executor reports
 * (maxMemoryAllocationSize, which Vulkan 1.1 requires to be 2^30 at least;
 * a web browser's renderer asks for images of 32 and 64 MiB).  An object is
 * one physically contiguous run, so a request that fragmented memory cannot
 * meet fails with ENOSPC (out of device memory to Vulkan) and nothing else.
 */
#define I915_MAX_RESOURCE_BYTES		(1024U * 1024U * 1024U)

/*
 * The least size of the one memory heap the executor reports: half of the
 * system's memory when that is more.  The GPU shares the system's memory
 * and no total is enforced: it is a budget for applications that size their
 * caches by it, at least as large as one allocation.
 */
#define I915_VK_HEAP_BYTES		(1024ULL * 1024ULL * 1024ULL)

_Static_assert(I915_VK_HEAP_BYTES >= I915_MAX_RESOURCE_BYTES, "the heap must hold the largest allocation");

/*
 * The highest physical address the GPU is given: every supported platform
 * addresses 39 bits of DMA space, but a PCI bus that grants less (a DMA
 * remapping unit left on) holds the GPU's memory below 4 GiB.  The device
 * start sets it once, before the first allocation, and it is only read
 * afterwards.
 */
extern uint64_t drv_i915_dma_max_address;
#define I915_DMA_BITS			39U
#define I915_DMA_MAX_ADDRESS		drv_i915_dma_max_address

/*
 * One GT object: backing pages with a CPU-contiguous view and a DMA
 * mapping, optionally bound into one of the GGTT windows.
 *
 * It is a slot of the pool in struct i915_gt_mem; create claims it and
 * destroy gives it back.  An object marked keep is never destroyed or
 * unbound, because the display may still be reading it.
 */
struct i915_gt_object {
	/* The DMA vector that backs an object up to DRV_DMA_VECTOR_MAX_SIZE. */
	struct drv_dma_vector *vec;

	/*
	 * The one coherent run that backs an object above the vector cap (the
	 * 512 KiB migrate ring).  Either way the pages are page aligned.
	 */
	struct drv_dma_buffer big;

	/* Nonzero when the backing is the coherent run rather than the vector. */
	int contiguous;

	/* The CPU-contiguous view of the backing pages. */
	void *cpu;

	/* The size in bytes and in pages; always whole pages. */
	uint32_t bytes;
	unsigned pages;

	/* The GGTT index of the first page while bound. */
	unsigned ggtt_page;

	/* Nonzero when the binding is in the display window rather than the GT window. */
	int display;

	/* How many scratch guard pages sit on each side of a display binding. */
	unsigned display_guard;

	/*
	 * Nonzero while the display may still read the object: fini, destroy
	 * and the display unbind all refuse it, and leaking is the safe side.
	 */
	int keep;

	/* The GPU address the engines use; valid while bound. */
	uint64_t ggtt_offset;

	/* Nonzero while the object is bound into a GGTT window. */
	int bound;

	/* Nonzero while the pool slot holds an object. */
	int in_use;
};

/*
 * The GT's memory: the object pool and the two GGTT windows.
 *
 * It lives inside the device from the GGTT probe to the device stop and is
 * used only by the device start and the request worker, which never run at
 * once.  The GGTT page table itself is the upper half of BAR0.
 */
struct i915_gt_mem {
	/* The kernel DMA device the backing pages come from, and its address mask. */
	struct drv_dma_device *dma;
	uint64_t dma_mask;

	/* The mapped GGTT page table and how many entries it holds. */
	volatile uint8_t *table;
	unsigned entries;

	/* What a free GGTT entry holds: the scratch page's encoding. */
	uint64_t scratch_pte;

	/* The register block; kept for a flush register the Gen12 flush does not write. */
	struct i915_mmio *m;

	/* How many destroy and unbind requests were refused because the object is kept. */
	unsigned keep_refusals;

	/* The GT window: its first GGTT page, its size, and which pages are taken. */
	unsigned window_first;
	unsigned window_pages;
	uint32_t bitmap[I915_GT_GGTT_WORDS];
	unsigned allocated_pages;

	/* The display window: valid once display_pages is nonzero. */
	unsigned display_first;
	unsigned display_pages;
	uint32_t display_bitmap[I915_GT_DISPLAY_WORDS];
	unsigned display_allocated_pages;
	unsigned display_pte_writes;

	/* How many objects fini had to leave alone because they are kept. */
	unsigned kept_objects;

	/*
	 * The borrowed display ranges bound now: their backing's first page and
	 * their place, so that a resume can write their entries again.
	 * A slot is free while pages is zero.
	 */
	struct {
		uint64_t phys;
		unsigned ggtt_page;
		unsigned pages;
	} foreign[I915_GT_FOREIGN_MAX];

	/*
	 * The object pool: its blocks (the first object_block_count are
	 * allocated, each I915_GT_OBJECT_BLOCK slots) and how many slots are in
	 * use.  A block is added when every slot is taken and freed at fini.
	 */
	struct i915_gt_object *object_blocks[I915_GT_OBJECT_BLOCKS];
	unsigned object_block_count;
	unsigned objects_live;

	/* Diagnostics; never a substitute for a return value. */
	unsigned pte_writes;
	unsigned flushes;
	unsigned obj_alloc_fail;
	unsigned ggtt_alloc_fail;

	/* Nonzero between init and fini. */
	int inited;
};

/*
 * One session object: a contiguous run with a kernel CPU view.
 *
 * The registry keeps every live object reachable for detach and reset.  An
 * object destroyed while its context is quarantined stays on the registry
 * until a checked reset proves the GPU no longer names it.
 */
struct i915_gem_object {
	/* The physical run and its size in bytes and pages. */
	struct kern_pmem run;
	uint64_t bytes;
	unsigned pages;

	/* The CPU view through the kernel direct map. */
	void *address;

	/* The GGTT binding; never made any more, but a live one still blocks destroy. */
	uint32_t ggtt_offset;
	unsigned ggtt_pages;

	/* The address space the object is bound into and where. */
	struct i915_ppgtt *vm;
	uint64_t va;

	/* The session's slot and handle for the object. */
	uint32_t slot;
	uint64_t handle;

	/* Nonzero while the GPU may still name the object after its destroy. */
	unsigned quarantined;

	/* Nonzero while a submitted request uses the object. */
	unsigned busy;

	/* The registry list and the session list. */
	struct i915_gem_object *next;
	struct i915_gem_object *session_next;

	/*
	 * Sharing: an exported object counts its exports and the aliases
	 * imported from them, and its backing outlives its own destroy until
	 * the last of them is gone.  An alias borrows the backing (run,
	 * address) and frees only itself.
	 */
	struct i915_gem_object *alias_of;
	unsigned share_refs;

	/* Nonzero once the object was destroyed while shared: the backing waits for the last reference. */
	unsigned share_orphan;
};

/*
 * Every live session object of one device.
 *
 * It belongs to the device and is protected by the device mutex.
 */
struct i915_gem_registry {
	/* The live objects, newest first. */
	struct i915_gem_object *objects;

	/* How many objects the list holds. */
	unsigned object_count;

	/* How many objects were retained because the GPU may still name them. */
	unsigned quarantined_objects;
};

int drv_i915_gt_mem_init(struct i915_gt_mem *gm, struct drv_dma_device *dma, uint64_t dma_mask, void *table, unsigned entries, uint64_t scratch_pte, struct i915_mmio *m);
void drv_i915_gt_mem_fini(struct i915_gt_mem *gm);

struct i915_gt_object *drv_i915_gt_object_create(struct i915_gt_mem *gm, uint32_t bytes);
void drv_i915_gt_object_destroy(struct i915_gt_mem *gm, struct i915_gt_object *o);
int drv_i915_gt_object_page_dma(const struct i915_gt_object *o, unsigned page, uint64_t *dma_out);
void drv_i915_gt_clflush(const volatile void *address, size_t bytes);

int drv_i915_gem_create(struct i915_gem_registry *registry, uint64_t bytes, struct i915_gem_object **result);
int drv_i915_gem_make(uint64_t bytes, uint32_t wait_ms, struct i915_gem_object **result);
void drv_i915_gem_register(struct i915_gem_registry *registry, struct i915_gem_object *object);
void drv_i915_gem_discard(struct i915_gem_object *object);
void drv_i915_gem_destroy(struct i915_gem_registry *registry, struct i915_gem_object *object);
void drv_i915_gem_share_put(struct i915_gem_registry *registry, struct i915_gem_object *object);
int drv_i915_gem_bind_vm(struct i915_ppgtt *vm, struct i915_gem_object *object);
void drv_i915_gem_unbind_vm(struct i915_gem_object *object);
int drv_i915_gem_read(struct i915_gem_object *object, uint64_t offset, void *buffer, uint32_t bytes);
int drv_i915_gem_write(struct i915_gem_object *object, uint64_t offset, const void *buffer, uint32_t bytes);

#endif
