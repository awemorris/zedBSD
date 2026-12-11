/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Intel xe GPU driver: Meteor Lake, Arrow Lake and Lunar Lake
 * integrated graphics.
 *
 * A device has a primary GT (render, compute, copy) and a media GT (video
 * and the security engine), which share one register block and the
 * device's interrupt summary.  The PCI attach records the device; a start
 * worker brings it up once the kernel can run threads and timed waits
 * (device.c).  The driver publishes a GPU node only for a device whose
 * display it can show the desktop on; any other device it has brought up
 * is held for root's start (hw.gpu.start).  The driver does not drive a
 * display yet, so every device it brings up is held.  The device's memory
 * (memory.h) is set up in the bring-up, after the GTs' fuses.
 */

#ifndef DRIVERS_GPU_XE_XE_H
#define DRIVERS_GPU_XE_XE_H

#include "guc-abi.h"
#include "memory.h"
#include "mmio.h"
#include "platform.h"
#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <kern/lock.h>
#include <kern/waitq.h>

#include <stddef.h>
#include <stdint.h>

/* Marks a parameter the function receives but does not need. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* The GTs of a device: the primary one first, then the media one. */
#define XE_GT_PRIMARY			0U
#define XE_GT_MEDIA			1U
#define XE_GT_COUNT			2U

/* The power wake domains of a GT, each with its own request and acknowledgment. */
enum xe_wake_domain {
	XE_WAKE_GT = 0,
	XE_WAKE_RENDER,
	XE_WAKE_VIDEO0,
	XE_WAKE_ENHANCE0 = XE_WAKE_VIDEO0 + XE_ENGINE_VIDEO_COUNT,
	XE_WAKE_SECURITY = XE_WAKE_ENHANCE0 + XE_ENGINE_ENHANCE_COUNT,
	XE_WAKE_DOMAIN_COUNT
};

/*
 * Where a device stands on its way to a GPU node.
 *
 * PENDING: attached, not brought up; HELD_BEFORE: held by xe.start=manual
 * until root's start, hardware untouched; STARTING: the start worker runs;
 * HELD_AFTER: brought up without a display, held for root's start;
 * PUBLISHED: the node is served; STOPPED: the start failed and the device
 * is left to the firmware.
 */
enum xe_device_state {
	XE_DEVICE_PENDING = 0,
	XE_DEVICE_HELD_BEFORE,
	XE_DEVICE_STARTING,
	XE_DEVICE_HELD_AFTER,
	XE_DEVICE_PUBLISHED,
	XE_DEVICE_STOPPED
};

/* One steering target: the group and instance a replicated register is read from. */
struct xe_steering_target {
	unsigned group;
	unsigned instance;
};

/* The most planes the firmware may have lit, one per pipe. */
#define XE_FIRMWARE_PLANES_MAX		4U

/* The most levels a per-process page table has. */
#define XE_PT_LEVELS_MAX		5U

struct xe_device;

/*
 * One object of the kernel's that the GPU reads or writes: a run of
 * physically contiguous system memory the CPU sees cached, and, while it is
 * bound, the GGTT range it is mapped at.
 *
 * The owner embeds it; allocated is zero for an object without memory.
 */
struct xe_object {
	struct drv_dma_buffer buffer;
	uint64_t bytes;
	unsigned allocated;
	unsigned bound;
	uint64_t ggtt_address;
	unsigned pat_index;
};

/*
 * A plane the firmware lit: its pipe and the GGTT range it reads, which
 * the driver keeps until its own display takes the head over.
 */
struct xe_firmware_plane {
	unsigned pipe;
	uint64_t ggtt_address;
	uint64_t bytes;
};

/*
 * One table of a per-process page table: its page, and below the lowest
 * level the tables its entries point at (NULL where an entry holds the
 * level's empty entry).  The tree owns every table in it.
 */
struct xe_page_table {
	struct xe_object page;
	unsigned level;
	struct xe_page_table **children;
};

/*
 * A per-process GPU address space: a tree of page tables whose root the
 * GPU is given.
 *
 * Every entry no mapping uses holds its level's empty entry: a null page at
 * the levels that map pages, and above them a pointer to the scratch table
 * one level down, whose entries are empty in turn.  Unused addresses
 * therefore read zeros instead of faulting.  The owner serializes every
 * call on one address space.
 */
struct xe_ppgtt {
	struct xe_device *device;
	unsigned levels;
	struct xe_page_table *root;
	struct xe_object scratch[XE_PT_LEVELS_MAX];
	uint64_t empty_entry[XE_PT_LEVELS_MAX];
};

/*
 * The device's memory.
 *
 * Set up by the bring-up and lives with the device.  The GGTT lock
 * serializes every change of the GGTT's entries and its range set; the
 * stolen range set is changed only by the bring-up.  The scratch page, once
 * the GGTT points at it, is never given back: a detach leaves it, because
 * the table still names it.
 */
struct xe_memory {
	/* The PCI function's DMA owner, and how many address bits it grants. */
	struct drv_dma_device *dma;
	unsigned dma_bits;

	/* The stolen memory: its bus base, its size less the microcontrollers' part, and its used ranges. */
	uint64_t stolen_bus_base;
	uint64_t stolen_bytes;
	uint64_t stolen_reserved_bytes;
	struct xe_range_set stolen;

	/* The mapped GGTT table, its used ranges and the lock over both. */
	struct drv_pci_mapping ggtt_table;
	unsigned ggtt_mapped;
	struct mutex ggtt_lock;
	struct xe_range_set ggtt;

	/* Entry writes since the media GT last saw a register write, when it must. */
	unsigned ggtt_writes;

	/* The page every unused GGTT entry names, and that entry. */
	struct xe_object scratch;
	uint64_t scratch_entry;

	/* The planes the firmware lit and the driver keeps. */
	struct xe_firmware_plane planes[XE_FIRMWARE_PLANES_MAX];
	unsigned plane_count;

	/* Nonzero when the firmware enabled flat compression; the driver never compresses. */
	unsigned compression_enabled;

	/* Nonzero once the GGTT is cleared and can bind objects. */
	unsigned ready;
};

/*
 * A firmware file read whole: its bytes, and the buffer the release frees.
 */
struct xe_firmware {
	const uint8_t *data;
	unsigned size;
	void *allocation;
};

/*
 * The GuC image a device loads into both GTs: what its header says, and a
 * kernel object holding the whole file, bound into the GGTT, which the
 * GuC's DMA copies from and whose RSA key the boot ROM may read.  It lives
 * with the device once read.
 */
struct xe_guc_image {
	struct xe_guc_image_info info;
	struct xe_object object;
	unsigned ready;
};

struct thread;

/*
 * A sender waiting for the GuC's reply to one request.
 *
 * It lives on the sender's stack and is linked into its transport's
 * waiters only while the sender waits; the transport's lock guards the
 * link and every field the reply fills in.  answered is set once a final
 * reply (success, failure or retry) came; busy once the GuC said it needs
 * longer, which gives the sender a new wait; canceled once the transport
 * was halted or broken under it.  A waiter that is answered or canceled is
 * no longer linked.
 */
struct xe_ct_waiter {
	struct xe_ct_waiter *next;
	unsigned fence;
	unsigned answered;
	unsigned busy;
	unsigned canceled;
	unsigned type;
	uint32_t data;
	uint32_t error;
	uint32_t hint;
};

/*
 * A GT's command transport with its GuC: one object holding the two rings
 * and their descriptors, the sending side, the waiting senders and the
 * receiver thread that reads what the GuC writes.
 *
 * It lives in its GT's GuC.  The send lock serializes the writers of the
 * host-to-GuC ring and the fence count; the receive lock serializes the
 * receiver's reading of the GuC-to-host ring with the ring's reset.  The
 * lock (taken with interrupts off, also by the interrupt handler) guards
 * the waiters, the state flags and the receiver's wake-up.  The receiver
 * never sends and never takes the send lock, so a sender waiting for a
 * reply cannot block the reply.  Lock order: send lock, then the lock;
 * receive lock, then the lock.
 */
struct xe_ct {
	struct xe_object object;
	unsigned initialized;

	/* The sending side: the ring's tail as the driver last wrote it, and the next fence. */
	struct mutex send_lock;
	uint32_t send_tail;
	unsigned next_fence;

	/*
	 * enabled: the GuC takes messages; set once the transport is on,
	 * cleared when the GuC is halted.  broken: a ring was found
	 * overwritten; nothing is sent until the transport is turned on again.
	 */
	struct spinlock lock;
	unsigned enabled;
	unsigned broken;
	struct xe_ct_waiter *waiters;
	struct wait_queue reply_queue;

	/* The receiving side: the ring's head as the driver last read it, and the message read. */
	struct mutex receive_lock;
	uint32_t receive_head;
	uint32_t message[XE_CT_MESSAGE_WORDS];

	/*
	 * The receiver thread.  receive_pending is set by the interrupt and
	 * cleared by the receiver before it reads; receiver_stop asks it to
	 * leave; receiver_running is cleared when it has left.
	 */
	struct thread *receiver;
	struct wait_queue receive_queue;
	unsigned receive_pending;
	unsigned receiver_stop;
	unsigned receiver_running;

	/* What the transport has seen, for its report. */
	uint64_t interrupts;
	uint64_t replies;
	uint64_t events;
	uint64_t strays;
};

/*
 * A GT's GuC: its WOPCM part, the objects it reads (its ADS with the layout
 * of its parts and the engines it describes, its log, and on the primary
 * GT the hardware configuration table it wrote), the load parameters of
 * the last load, the status it ended with, and its command transport.
 *
 * It lives in its GT.  loaded is nonzero while the GuC runs an image, which
 * a stop resets before the objects are given back.
 */
struct xe_guc {
	uint32_t wopcm_base;
	uint32_t wopcm_bytes;
	unsigned wopcm_was_locked;
	struct xe_object ads;
	struct xe_ads_layout ads_layout;
	uint64_t ads_engines;
	struct xe_object log;
	struct xe_object hwconfig;
	uint32_t hwconfig_bytes;
	uint32_t params[XE_GUC_PARAM_COUNT];
	uint32_t status;
	unsigned loaded;
	struct xe_ct ct;
};

/*
 * One GT of a device.
 *
 * It lives inside its device.  present is zero for a media GT the device
 * does not have.  The wake lock serializes the domain counts with the
 * requests that go with them; the steering
 * lock serializes the use of the steering selector within the driver (the
 * hardware semaphore serializes it against the firmware).
 */
struct xe_gt {
	struct xe_device *device;
	unsigned index;
	unsigned present;
	const char *name;
	struct xe_ip_version version;
	const struct xe_graphics_ip *graphics;
	const struct xe_media_ip *media;
	struct xe_mmio mmio;

	/* The engines the IP may have, less those the fuses remove. */
	uint64_t engine_mask;

	/* The DSS fuses (geometry and compute), three words each; zero on the media GT. */
	uint32_t geometry_dss[3];
	uint32_t compute_dss[3];

	/* The steering target of each kind of replicated register. */
	struct xe_steering_target steering[XE_STEERING_KIND_COUNT];
	unsigned steering_ready;
	struct mutex steering_lock;

	/* How many holders keep each wake domain awake; wakes run in threads only. */
	struct mutex wake_lock;
	unsigned wake_count[XE_WAKE_DOMAIN_COUNT];

	/* The GT's GuC. */
	struct xe_guc guc;
};

/*
 * One xe device: a PCI function the driver attached.
 *
 * Allocated at attach and freed at detach.  The start fields are protected
 * by the start registry's lock (device.c).
 */
struct xe_device {
	struct drv_pci_device *pci;
	uint16_t product;
	uint8_t revision;
	enum xe_family family;
	const struct xe_family_info *family_info;
	const char *stage;

	/* The PCI enable state taken at start and given back at stop. */
	struct drv_pci_enable_state enable_state;
	unsigned enabled;

	/* The register block (the first part of BAR 0). */
	struct drv_pci_mapping registers;
	unsigned bar_claimed;
	unsigned registers_mapped;

	/* The GTs and the display IP read from the device. */
	struct xe_gt gts[XE_GT_COUNT];
	struct xe_ip_version display_version;
	const struct xe_display_ip *display;

	/*
	 * Serializes the interrupt summary registers both GTs share, and
	 * interrupts_on: nonzero while the handler may turn the tile master
	 * back on.
	 */
	struct spinlock interrupt_lock;
	unsigned interrupts_on;

	/* The device's one message interrupt, the handler's cookie, and what is held of them. */
	struct drv_pci_irq irq;
	unsigned irq_count;
	void *irq_cookie;
	unsigned irq_allocated;
	unsigned irq_established;

	/* Interrupts the handler served, and identities it found that name no GuC. */
	uint64_t irq_served;
	uint64_t irq_strays;

	/* The stolen memory, the GGTT and the kernel's objects. */
	struct xe_memory memory;
	unsigned bus_master_set;

	/* The GuC image both GTs load. */
	struct xe_guc_image guc_image;

	/* The device's place on its way to a node. */
	enum xe_device_state state;
	struct xe_device *start_next;
	unsigned start_launched;
	unsigned start_returned;
	unsigned attach_counted;
	unsigned debug_gt;
};

/*
 * Registers an attached device for its start (device.c).
 */
void
drv_xe_device_schedule_start(
	struct xe_device *device);

/*
 * Offers root the start of the held devices (device.c); called once while
 * the driver registers.
 */
void
drv_xe_device_start_ops_install(void);

/*
 * Withdraws a device's pending start and gives back what its start took
 * (device.c).  Returns EBUSY while the start worker runs.
 */
int
drv_xe_device_stop(
	struct xe_device *device);

/*
 * Prepares a GT's software state: its view of the registers and its locks
 * (gt.c).
 */
void
drv_xe_gt_init(
	struct xe_gt *gt,
	struct xe_device *device,
	unsigned index);

/*
 * Wakes a domain of a GT, or counts one more holder of an awake domain
 * (gt.c).  Returns 0, ENODEV for a domain the GT does not have, or the
 * acknowledgment's ETIMEDOUT.
 */
int
drv_xe_gt_wake(
	struct xe_gt *gt,
	enum xe_wake_domain domain);

/*
 * Lets a domain of a GT sleep once its last holder is gone (gt.c).
 */
void
drv_xe_gt_sleep(
	struct xe_gt *gt,
	enum xe_wake_domain domain);

/*
 * Reads a GT's engine and DSS fuses and works out its engines and steering
 * targets (gt.c).  The GT domain must be awake.
 */
int
drv_xe_gt_read_fuses(
	struct xe_gt *gt);

/*
 * Reads a replicated register of a GT from the instance its steering
 * target names (gt.c).  Sleeps; the domain the register lives in must be
 * awake.
 */
int
drv_xe_gt_steered_read32(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t *value);

/*
 * Writes every instance of a replicated register of a GT at once (gt.c).
 * Sleeps; the domain the register lives in must be awake.
 */
int
drv_xe_gt_multicast_write32(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t value);

/*
 * Programs a GT's page attribute table and memory object control states
 * (pat.c).  The GT domain must be awake.
 */
int
drv_xe_gt_program_attributes(
	struct xe_gt *gt);

/*
 * Finds the stolen memory and the microcontrollers' part of it (stolen.c).
 * The GT domains must be awake.
 */
int
drv_xe_stolen_init(
	struct xe_device *device);

/*
 * Keeps a range of the stolen memory from any other use (stolen.c).
 */
int
drv_xe_stolen_reserve(
	struct xe_device *device,
	uint64_t offset,
	uint64_t bytes);

/*
 * Maps the GGTT, keeps what the firmware's planes read, and points every
 * other entry the driver manages at the scratch page (ggtt.c).
 */
int
drv_xe_ggtt_init(
	struct xe_device *device);

/*
 * Unmaps the GGTT table (ggtt.c).
 */
void
drv_xe_ggtt_fini(
	struct xe_device *device);

/*
 * Maps a contiguous run of system memory into the GGTT where the GuC can
 * reach it (ggtt.c).  Returns 0 with the GGTT address, EINVAL, ENOSPC or
 * ENODEV before the GGTT is ready.
 */
int
drv_xe_ggtt_bind(
	struct xe_device *device,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	uint64_t *ggtt_address);

/*
 * Points a bound run's entries back at the scratch page and frees its
 * range (ggtt.c).
 */
int
drv_xe_ggtt_unbind(
	struct xe_device *device,
	uint64_t ggtt_address);

/*
 * Makes both GTs drop their cached GGTT translations (ggtt.c).
 */
void
drv_xe_ggtt_invalidate(
	struct xe_device *device);

/*
 * Allocates a zeroed kernel object of at least the given size (object.c).
 */
int
drv_xe_object_create(
	struct xe_device *device,
	uint64_t bytes,
	struct xe_object *object);

/*
 * Binds a kernel object into the GGTT with a page attribute index
 * (object.c).
 */
int
drv_xe_object_bind(
	struct xe_device *device,
	struct xe_object *object,
	unsigned pat_index);

/*
 * Unbinds a kernel object if it is bound and gives its memory back
 * (object.c).
 */
void
drv_xe_object_destroy(
	struct xe_device *device,
	struct xe_object *object);

/*
 * Creates an empty per-process address space (ppgtt.c).
 */
int
drv_xe_ppgtt_create(
	struct xe_device *device,
	struct xe_ppgtt *ppgtt);

/*
 * Maps a contiguous run of bus addresses at a GPU address, page by page
 * (ppgtt.c).
 */
int
drv_xe_ppgtt_map(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	unsigned writable);

/*
 * Returns a range of GPU addresses to the empty entry (ppgtt.c).
 */
void
drv_xe_ppgtt_unmap(
	struct xe_ppgtt *ppgtt,
	uint64_t gpu_address,
	uint64_t bytes);

/*
 * Frees every table of an address space (ppgtt.c).
 */
void
drv_xe_ppgtt_destroy(
	struct xe_ppgtt *ppgtt);

/*
 * Reads a firmware file from /lib/firmware on the root file system, waiting
 * for the root up to a bound (firmware.c).  Returns 0, ENOENT, or the read's
 * failure.
 */
int
drv_xe_firmware_request(
	struct xe_firmware *firmware,
	const char *name);

/*
 * Drops a firmware file (firmware.c).
 */
void
drv_xe_firmware_release(
	struct xe_firmware *firmware);

/*
 * Reads the family's GuC image, checks its header and version, and places
 * it in a GGTT-bound object both GTs load from (guc.c).
 */
int
drv_xe_guc_image_init(
	struct xe_device *device);

/*
 * Gives the GuC image's object back (guc.c).
 */
void
drv_xe_guc_image_fini(
	struct xe_device *device);

/*
 * Starts a GT's GuC: splits the WOPCM, loads a minimal GuC to read the
 * hardware configuration, resets it and loads it again (guc.c).  The GT
 * domain must be awake.
 */
int
drv_xe_guc_start(
	struct xe_gt *gt);

/*
 * Stops a running GuC by resetting it (guc.c).
 */
void
drv_xe_guc_halt(
	struct xe_gt *gt);

/*
 * Stops a GT's GuC and gives its objects back (guc.c).
 */
void
drv_xe_guc_stop(
	struct xe_gt *gt);

/*
 * Sends a GT's GuC a request of up to four words through its message
 * registers and waits for the reply (guc.c).  Returns 0 with the reply's
 * data, or ETIMEDOUT, ENXIO for a refused request, or EPROTO.
 */
int
drv_xe_guc_message(
	struct xe_gt *gt,
	const uint32_t *request,
	unsigned words,
	uint32_t *data);

/*
 * Turns off and masks every interrupt source of the device and clears the
 * masters (irq.c).
 */
void
drv_xe_irq_reset(
	struct xe_device *device);

/*
 * Takes the device's message interrupt, attaches the handler and turns the
 * tile master on (irq.c).  Every source stays masked until its owner
 * unmasks it.
 */
int
drv_xe_irq_install(
	struct xe_device *device);

/*
 * Turns every source and the masters off and gives the interrupt back
 * (irq.c).
 */
void
drv_xe_irq_uninstall(
	struct xe_device *device);

/*
 * Lets a GT's GuC interrupt the host when it writes to its GuC-to-host
 * ring (irq.c).
 */
void
drv_xe_irq_guc_enable(
	struct xe_gt *gt);

/*
 * Makes a GT's command transport: its object and its receiver thread
 * (ct.c).  Done once; the transport is turned on by drv_xe_ct_enable().
 */
int
drv_xe_ct_init(
	struct xe_gt *gt);

/*
 * Turns a GT's command transport on with its freshly loaded GuC: empty
 * rings, their addresses given through the message registers (ct.c).  The
 * GT domain must be awake.
 */
int
drv_xe_ct_enable(
	struct xe_gt *gt);

/*
 * Marks a GT's command transport off, as its GuC is about to stop: no
 * message is sent any more and every waiting sender is failed (ct.c).
 */
void
drv_xe_ct_halt(
	struct xe_gt *gt);

/*
 * Turns a GT's command transport off, stops its receiver thread and gives
 * its object back (ct.c).  The GuC must no longer run.
 */
void
drv_xe_ct_fini(
	struct xe_gt *gt);

/*
 * Sends a request to a GT's GuC through the command transport and waits
 * for its reply (ct.c).  Sleeps.  Returns 0 with the reply's data, ENXIO
 * for a request the GuC refused, ETIMEDOUT, ENODEV while the transport is
 * off, or EPIPE once a ring was found overwritten.
 */
int
drv_xe_ct_request(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words,
	uint32_t *data);

/*
 * Sends a request to a GT's GuC through the command transport without
 * waiting for a reply; the GuC answers only a failure, which the receiver
 * reports (ct.c).  Sleeps while the ring is full.
 */
int
drv_xe_ct_post(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words);

/*
 * Wakes a GT's receiver thread: its GuC wrote to the GuC-to-host ring
 * (ct.c).  Called from the interrupt handler.
 */
void
drv_xe_ct_interrupt(
	struct xe_gt *gt);

#endif
