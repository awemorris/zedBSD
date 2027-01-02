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

#include "context-state.h"
#include "display/power-well.h"
#include "guc-abi.h"
#include "lrc.h"
#include "memory.h"
#include "mmio.h"
#include "platform.h"
#include "rpm.h"
#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <kern/lock.h>
#include <kern/waitq.h>

#include <uapi/xe.h>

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
 * HELD_AFTER: brought up without a display (or with a node that could
 * not be published), held for root's start; PUBLISHED: the node is served,
 * published by the start when the display came up, else by root's start; STOPPED: the start failed and the device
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

	/*
	 * The offset into the data stolen memory the plane's first GGTT entry
	 * names, where the entry is present and marked device memory
	 * (stolen_known is then 1).
	 */
	uint64_t stolen_offset;
	unsigned stolen_known;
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

	/*
	 * Where the session's memory is counted: its objects and these
	 * tables.  NULL before the framework gave the account and from the
	 * session's close on.
	 */
	struct drv_gpu_memory_account *account;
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
	/*
	 * The GPU's own DMA device (the width the PCI function's owner grants,
	 * segments up to 4 GiB), and how many address bits that is.  Set while
	 * dma_created is 1, which is when the driver made the device and must
	 * give it back.
	 */
	struct drv_dma_device *dma;
	unsigned dma_bits;
	unsigned dma_created;

	/* The stolen memory: its bus base, its size less the microcontrollers' part, and its used ranges. */
	uint64_t stolen_bus_base;
	uint64_t stolen_bytes;
	uint64_t stolen_reserved_bytes;

	/* Where the data stolen memory lies in system memory (0 when the device does not say). */
	uint64_t stolen_physical_base;
	struct xe_range_set stolen;

	/* The mapped GGTT table, its used ranges and the lock over both. */
	struct drv_pci_mapping ggtt_table;
	unsigned ggtt_mapped;
	struct mutex ggtt_lock;
	struct xe_range_set ggtt;

	/*
	 * What every used range of the GGTT maps (memory.h's binding
	 * records), which drv_xe_ggtt_restore() writes back after the table
	 * was lost.  Under the GGTT lock.
	 */
	struct xe_ggtt_binding *ggtt_bindings;

	/*
	 * Nonzero from drv_xe_ggtt_park() to drv_xe_ggtt_restore(): a bind
	 * or an unbind changes the ranges and the records only, and writes
	 * no entry and makes no invalidation.  Under the GGTT lock.
	 */
	unsigned ggtt_shadow;

	/*
	 * The binds and unbinds that wrote entries and are making the GTs
	 * drop their translations with the GGTT lock let go; a park waits for
	 * 0.  Under the GGTT lock.
	 */
	unsigned ggtt_invalidating;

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

/*
 * The HuC image the media GT loads (huc.c): what its headers say, and a
 * kernel object holding the whole file, bound into the GGTT, which the DMA
 * copies from and whose RSA key the GuC authenticates it with.  ready is
 * zero on a device without a media GT or without a usable file.
 */
struct xe_huc_image {
	struct xe_huc_image_info info;
	struct xe_object object;
	unsigned ready;
};

/*
 * A GT's HuC at its last GuC start: whether the WOPCM split left the HuC
 * room, whether its image was copied in and whether the GuC authenticated
 * it.  All zero on the primary GT.
 */
struct xe_huc {
	unsigned room;
	unsigned transferred;
	unsigned authenticated;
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

struct xe_context;
struct drv_gpu_completion;

/*
 * One engine of a GT the driver submits to: its number in platform.h's
 * numbering and what the hardware calls it, its GuC class and logical
 * instance (its place among the GT's engines of its class), the wake
 * domain its registers live in, its own hardware status page, the
 * registers the GuC saves and restores around its reset, and the contexts
 * made on it (linked under the GT's submission state lock, for the user
 * interrupt to find their finished jobs).
 */
struct xe_engine {
	struct xe_gt *gt;
	unsigned number;
	const struct xe_engine_info *info;
	unsigned guc_class;
	unsigned logical;
	enum xe_wake_domain domain;
	struct xe_object status;
	struct xe_ads_register registers[XE_ADS_REGISTERS_PER_ENGINE];
	unsigned register_count;
	struct xe_context *contexts;
	uint64_t interrupts;
};

/* The jobs one context has reserved or in flight at most, and the size of its ring. */
#define XE_CONTEXT_JOBS			16U
#define XE_CONTEXT_RING_BYTES		(16U * 1024U)

/*
 * Where one job slot of a context stands: free, reserved for a job not yet
 * written, or written into the ring and not yet finished.
 */
enum xe_job_slot_state {
	XE_JOB_FREE = 0,
	XE_JOB_RESERVED,
	XE_JOB_RUNNING
};

/*
 * One job of a context: its slot's state, the seqno it writes when done,
 * the ring's tail after its commands (the head once it is done), and the
 * GPU framework's completion it finishes (NULL for the kernel's own jobs,
 * which are waited for by seqno).
 */
struct xe_job_slot {
	enum xe_job_slot_state state;
	uint32_t seqno;
	uint32_t ring_end;
	struct drv_gpu_completion *completion;
};

/*
 * Memory a GT may still reach, on its device's list until every such GT
 * was reset.  gts has a bit for each GT waited for and proofs the count of
 * its resets when the wait began; give_back frees the holder, which
 * contains this record.  Under the device's kept lock.
 */
struct xe_kept {
	struct xe_kept *next;
	unsigned gts;
	uint32_t proofs[XE_GT_COUNT];
	void *holder;
	void (*give_back)(void *holder);
};

/*
 * One context the driver runs work in: on one engine, with its image and
 * ring in one object, the GuC ID it is registered under, its state with
 * the GuC (context-state.h) and its job slots.
 *
 * The state, the error, the slots and the retired place are guarded by
 * the GT's submission state lock; the ring's tail and the seqno count by
 * the GT's submission lock.  error is the first failure: EIO once the GuC
 * reset the context, ETIMEDOUT once an answer never came; a failed context
 * takes no more work.
 */
struct xe_context {
	struct xe_engine *engine;
	struct xe_context *next;
	struct xe_object object;
	uint32_t *image;
	uint32_t *ring;
	uint32_t ring_tail;
	uint32_t ring_head;
	unsigned id;
	unsigned page_tables;
	enum xe_context_state state;
	int error;
	uint32_t next_seqno;
	struct xe_job_slot slots[XE_CONTEXT_JOBS];

	/*
	 * A stop asked of the context (drv_xe_context_stop()): stopping is
	 * nonzero from the ask on, disable_wanted while the scheduling still
	 * has to be turned off (an enable awaited its answer when asked), and
	 * the deadline (in ticks) of the GuC's answer.  Under the state lock.
	 */
	unsigned stopping;
	unsigned disable_wanted;
	uint64_t stop_deadline;

	/*
	 * Nonzero once its owner destroyed a context the GuC never took down:
	 * the GT's next reset, which forgets it, gives its ID and memory back.
	 */
	unsigned abandoned;

	/*
	 * Nonzero once a job of it was ended without its seqno written, so the
	 * engine may still run it: until the GuC or a GT reset shows the engine
	 * let go, a sleep does not count the context as forgotten.  Under the
	 * state lock.
	 */
	unsigned unproven;

	/* The memory faults the GuC reported under the context, under the state lock. */
	unsigned memory_errors;
};

/* The most words one job of the kernel's own may write into a ring. */
#define XE_SUBMIT_WORDS_MAX		1024U

/*
 * A GT's submission through its GuC: its engines, its contexts by GuC ID,
 * the golden images recorded once per hardware class, and the GuC's TLB
 * invalidations.
 *
 * It lives in its GT.  The lock serializes the senders: every message
 * that moves a context and every write into a ring, and the words buffer
 * jobs are built in.  The state lock (taken with interrupts off, by the
 * receiver thread and the interrupt handler too, and never held while a
 * message is sent) guards the contexts' states and slots, the IDs and the
 * TLB seqnos; the state queue wakes whoever waits on any of them.  Lock
 * order: the lock, then the transport's send lock; the state lock is
 * taken alone.
 */
struct xe_submission {
	unsigned initialized;
	unsigned enabled;
	struct mutex lock;
	struct spinlock state_lock;
	struct wait_queue state_queue;

	/* The GT's engines, those of the security engine aside. */
	struct xe_engine engines[XE_ENGINE_COUNT];
	unsigned engine_count;

	/* The GuC IDs taken, where the next search starts, and the context of each. */
	uint32_t id_bitmap[XE_CONTEXT_ID_WORDS];
	unsigned id_hint;
	struct xe_context *contexts[XE_CONTEXT_IDS];

	/* The golden image of each hardware class, once recorded (NULL before). */
	uint32_t *golden[XE_HW_CLASS_COUNT];

	/* The words a job is built in, under the lock. */
	uint32_t words[XE_SUBMIT_WORDS_MAX + XE_RING_JOB_WORDS_MAX];

	/* The next TLB invalidation's seqno, and the last one the GuC answered. */
	uint32_t tlb_next;
	uint32_t tlb_done;

	/*
	 * stopped is nonzero while the GT holds no translation: it was never
	 * started, or was reset and its GuC has not run since.  proofs counts
	 * the GT's resets.  tlb_silent is nonzero from an invalidation the GuC
	 * did not answer until it answers again or starts anew.  Under the
	 * state lock.
	 */
	unsigned stopped;
	uint32_t proofs;
	unsigned tlb_silent;

	/* What the submission has seen, for its report. */
	uint64_t events;
	uint64_t strays;

	/* The memory faults under no known context, and the GuC's state captures. */
	uint64_t memory_unknown;
	uint64_t state_captures;

	/*
	 * Why new work is refused (drv_xe_submission_admit()): 0 while the GT
	 * takes work, EAGAIN while it is reset, EIO once the device failed.
	 * Under the state lock.
	 */
	int blocked;

	/*
	 * Nonzero from drv_xe_submission_quiesce() to
	 * drv_xe_submission_wake(): a context's reserve and submit wait on
	 * the state queue (they do not fail), apart from blocked.  Under the
	 * state lock.
	 */
	unsigned asleep;
};

/*
 * A GT's frequency and sleep management, which the GuC runs: the data it
 * shares with the GuC, whether it runs, the fused highest and lowest
 * frequencies, the efficient and the most efficient ones, and the range
 * the GuC keeps the GT in (all in MHz).  The sleep lock guards the sleep
 * time: the last raw count read and the nanoseconds counted so far, which
 * outlive the count's 32-bit wrap.
 */
struct xe_power {
	struct xe_object data;
	unsigned running;
	uint32_t highest_mhz;
	uint32_t lowest_mhz;
	uint32_t efficient_mhz;
	uint32_t most_efficient_mhz;
	uint32_t min_mhz;
	uint32_t max_mhz;
	struct spinlock sleep_lock;
	unsigned sleep_initialized;
	uint32_t sleep_raw;
	uint64_t sleep_ns;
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

	/*
	 * The frequency the command streamer's timestamp counts at, and the
	 * base of the GT's tick-counted delays in picoseconds (an engine's
	 * idle delay counts in eight of them); zero until the clock is read.
	 */
	uint32_t timestamp_hz;
	uint32_t tick_base_ps;

	/* How many holders keep each wake domain awake; wakes run in threads only. */
	struct mutex wake_lock;
	unsigned wake_count[XE_WAKE_DOMAIN_COUNT];

	/* The GT's GuC, and the HuC it loads on the media GT. */
	struct xe_guc guc;
	struct xe_huc huc;

	/* The GT's submission through its GuC. */
	struct xe_submission submission;

	/* The GT's frequency and sleep management through its GuC. */
	struct xe_power power;
};

/*
 * One xe device: a PCI function the driver attached.
 *
 * Allocated at attach and freed at detach.  The start fields are protected
 * by the start registry's lock (device.c).
 */
/* The most GT resets the recovery runs within XE_RECOVERY_BURST_MS before it fails the device instead. */
#define XE_RECOVERY_BURST		3U
#define XE_RECOVERY_BURST_MS		10000U

/*
 * A device's recovery: the thread that resets a GT whose GuC failed, the
 * device's failure, and what the resets did.
 *
 * It lives in its device.  The lock serializes the resets (of a GT, and of
 * the device at root's request) and keeps the reports' register reads
 * away from a reset.  The request lock (taken with interrupts off, alone)
 * guards the requests, the stop and the failure; the queue wakes the
 * thread and whoever waits for it to leave.
 */
struct xe_recovery {
	unsigned initialized;
	struct mutex lock;
	struct spinlock request_lock;
	struct wait_queue queue;

	/* The GTs whose reset was asked (one bit each), and the first reason asked. */
	unsigned requested;
	const char *reason[XE_GT_COUNT];

	/* The thread runs until stop; running is nonzero until it has left. */
	unsigned stop;
	unsigned running;

	/* Nonzero once the device's start brought its GuCs up: only then is a reset asked for run. */
	unsigned armed;

	/*
	 * How many holds keep resets from starting, and how many resets run:
	 * the thread's from the taking of an ask, and a device reset, each
	 * until it is finished.
	 */
	unsigned holds;
	unsigned busy;

	/* Nonzero once the device failed, and the error it failed with. */
	unsigned failed;
	int failure;

	/* The resets each GT went through, those that failed, and when the latest ones started (ticks). */
	uint64_t resets[XE_GT_COUNT];
	uint64_t reset_failures;
	uint64_t burst[XE_RECOVERY_BURST];
	unsigned burst_next;

	/* Whether the last shutdown reset the function, and how it ended. */
	int flr_result;
};

struct xe_telemetry;
struct xe_node;
struct xe_backlight;
struct xe_bootfb;
struct xe_native;
struct xe_outputs;
struct xe_overlay;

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

	/*
	 * The display gate: one AUX message, one GMBUS transfer or one CD
	 * clock change at a time, whichever view of the display engine runs it
	 * (power-well.h's gate), and the display core's power down and up.
	 * Its edges (a mutex on the left may be held while the one on the
	 * right is taken, never the other way): the display outputs, the
	 * backlight and the overlay before the gate; the gate before the
	 * display power's dc_lock (power-well.h), the only mutex taken under
	 * it.  The native display's cursor lock is never taken under it.  A
	 * display engine's spinlock, the log and sleeps of the transfer's
	 * waits are.
	 */
	struct mutex display_gate;

	/*
	 * The display's power state every view of the display engine shares:
	 * the "DC off" holders, the DC states and the wake lock.  Made by the
	 * display's attach (bootfb.c) once the display version is known.
	 */
	struct xe_de_power de_power;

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

	/* The GuC image both GTs load, and the HuC image the media GT loads. */
	struct xe_guc_image guc_image;
	struct xe_huc_image huc_image;

	/* The device's place on its way to a node. */
	enum xe_device_state state;
	struct xe_device *start_next;
	unsigned start_launched;
	unsigned start_returned;
	unsigned attach_counted;
	unsigned debug_gt;

	/* Nonzero when xe.native=off keeps the display's copies; set at the launch, read by the display. */
	unsigned native_off;

	/* Nonzero when xe.mtl=off leaves a Meteor Lake or Arrow Lake device untouched; set at the launch. */
	unsigned mtl_off;

	/* The recovery from a GuC's failure, and the device's failure. */
	struct xe_recovery recovery;

	/* The memory a GT may still reach (struct xe_kept), under the kept lock, which is taken alone. */
	struct spinlock kept_lock;
	struct xe_kept *kept;

	/* The device's record in hw.gputelemetry once listed (power.c), NULL before. */
	struct xe_telemetry *telemetry;

	/* The GPU node once published (session.h), NULL before and after. */
	struct xe_node *node;

	/* The display on the firmware's framebuffer (display/bootfb.h), NULL when the device has none. */
	struct xe_bootfb *bootfb;

	/* The firmware's panel taken over and flipped (display/native.h), NULL while the copies show the frames. */
	struct xe_native *native;

	/* The light of the firmware's panel (display/backlight.h), NULL when it is not offered. */
	struct xe_backlight *backlight;

	/* The external outputs (display/outputs.h), NULL without the native display or without a port. */
	struct xe_outputs *outputs;

	/* The panel's overlay plane (display/overlay.h), NULL without the native display or before it is made. */
	struct xe_overlay *overlay;

	/*
	 * The system sleep (pm.c): nonzero from a suspend that returned 0 to
	 * the end of the resume.  Written by the suspend and the resume only,
	 * which the PCI core never runs at once.
	 */
	unsigned suspended;

	/*
	 * The display's entry families held for the system sleep (the
	 * XE_HOLD_* bits of display/native.h): each bit is set and cleared
	 * under its family's lock (PANEL the lease, CURSOR the cursor's lock,
	 * COUNT the native display's count lock, LIGHT the backlight's
	 * mutex, OUTPUTS the outputs' mutex) and read under the same lock.
	 */
	unsigned display_quiesced;

	/*
	 * The runtime sleep (pm.c): nonzero from a runtime suspend that
	 * returned 0 to the end of the runtime resume, and the PCI state the
	 * runtime suspend saved for the resume to write back.  Written by the
	 * runtime power management's operations only.
	 */
	unsigned runtime_suspended;
	struct drv_pci_saved_state pci_saved;

	/* The runtime power management (rpm.h), made at the attach. */
	struct xe_rpm rpm;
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
 * Reports the steering target of a replicated register of a GT (gt.c):
 * nonzero with the group and instance when the register is replicated and
 * the fuses are read, zero otherwise.
 */
unsigned
drv_xe_gt_steering_target(
	const struct xe_gt *gt,
	uint32_t offset,
	unsigned *group,
	unsigned *instance);

/*
 * Writes one gathered register setting (platform.h) of a GT (gt.c).
 * Sleeps; the domain the register lives in must be awake.
 */
int
drv_xe_gt_write_setting(
	struct xe_gt *gt,
	const struct xe_register_value *setting);

/*
 * Reads a GT's clocks into timestamp_hz and tick_base_ps (gt.c).  The GT
 * domain must be awake.
 */
int
drv_xe_gt_read_clock(
	struct xe_gt *gt);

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
 * Maps a contiguous run of system memory into the GGTT at an address that
 * is a multiple of alignment (a power of two, at least a page), as
 * drv_xe_ggtt_bind() does otherwise (ggtt.c).
 */
int
drv_xe_ggtt_bind_aligned(
	struct xe_device *device,
	uint64_t bus_address,
	uint64_t bytes,
	unsigned pat_index,
	uint64_t alignment,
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
 * Stops the GGTT's table from being written before a sleep (ggtt.c).
 *
 * Output: ggtt_shadow set, under the GGTT lock, then the GGTT lock let go
 * and taken again every 1 ms until ggtt_invalidating is 0 (up to 2000
 * ms).  From then on a bind or an unbind changes the ranges and the
 * records only.  On EBUSY ggtt_shadow stays set: the caller's undo runs
 * drv_xe_ggtt_restore(), which clears it.
 *
 * Returns 0, or EBUSY (logged) when an invalidation did not end in time.
 * Precondition: the GGTT lock not held; may sleep.
 */
int
drv_xe_ggtt_park(
	struct xe_device *device);

/*
 * Writes the whole GGTT table back from the records after it was lost
 * (ggtt.c).
 *
 * Output: under the GGTT lock, every entry of a recorded run written from
 * its record (memory.h's struct xe_ggtt_binding), every other entry the
 * driver manages the scratch page's, and ggtt_shadow cleared;
 * ggtt_invalidating raised, the GGTT lock let go, both GTs' translations
 * dropped (drv_xe_ggtt_invalidate(), never under the GGTT lock), the lock
 * taken again and ggtt_invalidating lowered.
 *
 * Returns 0 (an int so the sleep's steps are called alike).
 * Precondition: the GGTT lock not held; may sleep.
 */
int
drv_xe_ggtt_restore(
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
 * Binds a kernel object into the GGTT with a page attribute index at an
 * address that is a multiple of alignment (object.c).
 */
int
drv_xe_object_bind_aligned(
	struct xe_device *device,
	struct xe_object *object,
	unsigned pat_index,
	uint64_t alignment);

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
 * (ppgtt.c).  A failure maps nothing.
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
 * Has a GT's DMA engine copy bytes from a GGTT address into the WOPCM,
 * with the given control bits besides the start bit (guc.c).  Returns 0,
 * or ETIMEDOUT when the copy did not finish.
 */
int
drv_xe_guc_dma(
	struct xe_gt *gt,
	uint64_t source,
	uint32_t target,
	uint32_t bytes,
	uint32_t flags);

/*
 * Reads the family's HuC image into a GGTT-bound object on a device with
 * a media GT; a missing or unusable file leaves the device without a HuC
 * (huc.c).
 */
void
drv_xe_huc_image_init(
	struct xe_device *device);

/*
 * Gives the HuC image's object back (huc.c).
 */
void
drv_xe_huc_image_fini(
	struct xe_device *device);

/*
 * Reports the bytes a GT's WOPCM split must leave the HuC: its header and
 * code on the media GT of a device with a HuC image, else 0 (huc.c).
 */
uint32_t
drv_xe_huc_upload_bytes(
	const struct xe_gt *gt);

/*
 * Copies the HuC into the WOPCM before the GuC's load, when the split
 * left it room (huc.c).  The GT domain must be awake.
 */
void
drv_xe_huc_transfer(
	struct xe_gt *gt);

/*
 * Has the GuC authenticate the HuC copied in, once its transport answers
 * (huc.c).  A failure is logged; the GT runs without the HuC.  Sleeps.
 */
void
drv_xe_huc_authenticate(
	struct xe_gt *gt);

/*
 * Starts a GT's GuC: splits the WOPCM, loads a minimal GuC to read the
 * hardware configuration, resets it and loads it again (guc.c).  The GT
 * domain must be awake.
 */
int
drv_xe_guc_start(
	struct xe_gt *gt);

/*
 * Starts a GT's GuC again after a sleep (guc.c): the same as the start,
 * but no job runs and the golden images recorded before are copied into
 * the ADS, for a GT whose submission still sleeps cannot take work.
 * Returns ENODEV, with nothing loaded, when a class has no golden image.
 * The GT domain must be awake.
 */
int
drv_xe_guc_restart(
	struct xe_gt *gt);

/*
 * Stops a running GuC by resetting it (guc.c).
 */
void
drv_xe_guc_halt(
	struct xe_gt *gt);

/*
 * Makes a GT's GuC drop what it keeps of the driver before a sleep
 * (guc.c).
 *
 * Input: a GT whose contexts are quiesced (drv_xe_submission_quiesce()
 * returned 0) and whose GT domain the caller holds awake.
 *
 * Output: guc-abi.h's XE_H2G_DROP_CLIENT_STATE sent over the register
 * path; on success the GuC is let go as drv_xe_guc_halt() does (the
 * transport stopped, submission.enabled 0, loaded 0).  On failure nothing
 * changes.
 *
 * Returns 0 (also when the GuC is not loaded), or the register path's
 * errno.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_suspend()).
 */
int
drv_xe_guc_park_for_sleep(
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
 * Reads one value of the primary GT's GuC hardware configuration table
 * (guc.c).  Returns 0 with the value, or ENOENT when there is none.
 */
int
drv_xe_guc_hwconfig_value(
	const struct xe_device *device,
	uint32_t key,
	uint32_t *value);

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
 * Turns the device's interrupt masks and enables back on after a sleep, as
 * drv_xe_irq_install() does once the handler is attached (irq.c): the
 * tile master and the display's sources the install turns on.  The GuC's
 * and the engines' interrupts are the GuC start's.  The handler stays
 * attached across the sleep.
 *
 * Returns 0, or the errno of a step that failed.
 */
int
drv_xe_irq_rearm(
	struct xe_device *device);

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

/*
 * Lists a GT's engines (all but the security engine), gives each its
 * hardware status page and works out the registers the GuC saves and
 * restores around its reset (engine.c).
 */
int
drv_xe_engines_init(
	struct xe_gt *gt);

/*
 * Sets each engine of a GT up for submission through the GuC: its status
 * page, its mode and the defaults of its registers (engine.c).  Sleeps.
 */
int
drv_xe_engines_start(
	struct xe_gt *gt);

/*
 * Gives a GT's engines' status pages and golden images back (engine.c).
 * The GuC must no longer run.
 */
void
drv_xe_engines_fini(
	struct xe_gt *gt);

/*
 * Finds a GT's engine by hardware class and instance, or NULL (engine.c).
 */
struct xe_engine *
drv_xe_engine_find(
	struct xe_gt *gt,
	unsigned hw_class,
	unsigned instance);

/*
 * Runs a GT's first job and records the golden image of each of its
 * engine classes, then copies the images into the GuC's ADS (engine.c).
 * Done after the GuC's load and the transport; the images are recorded
 * once and copied again after every later load.
 */
int
drv_xe_engines_record_golden(
	struct xe_gt *gt);

/*
 * Retires the finished jobs of every context of an engine whose user
 * interrupt came (context.c).  Called from the interrupt handler.
 */
void
drv_xe_engine_interrupt(
	struct xe_engine *engine);

/*
 * Prepares a GT's submission state: its locks and IDs; the GT holds no
 * translation until its GuC is about to run (context.c).
 */
void
drv_xe_submission_init(
	struct xe_gt *gt);

/*
 * Turns a GT's submission on once its contexts' golden images are in the
 * ADS: the global scheduling policies (context.c).
 */
int
drv_xe_submission_enable(
	struct xe_gt *gt);

/*
 * Makes a context on an engine, from the class's golden image when there
 * is one, in the GGTT or, when root is nonzero, in the page tables at root
 * with an address space ID (context.c).  The context is registered with
 * the GuC at its first job.
 */
int
drv_xe_context_create(
	struct xe_engine *engine,
	uint64_t root,
	uint32_t address_space,
	struct xe_context **result);

/*
 * Takes the context down: scheduling off, deregistered, its ID and memory
 * given back (context.c).  Sleeps.  Returns 0, or EBUSY for a context the
 * GuC no longer answers for, which keeps its ID and memory until its GT is
 * reset; the caller keeps what the context's page tables map until then.
 */
int
drv_xe_context_destroy(
	struct xe_context *context);

/*
 * Reserves a job slot of a context.  Returns 0 with the slot, EAGAIN when
 * every slot is taken, or the context's error (context.c).
 */
int
drv_xe_context_reserve(
	struct xe_context *context,
	unsigned *slot);

/*
 * Gives a reserved slot back unused (context.c).
 */
void
drv_xe_context_unreserve(
	struct xe_context *context,
	unsigned slot);

/*
 * Reports how many job slots of a context are free (context.c).
 */
unsigned
drv_xe_context_capacity(
	struct xe_context *context);

/*
 * Writes a job into a reserved slot of a context and has the GuC schedule
 * it: inline commands and a batch to start (none when batch_address is
 * 0), finishing completion (NULL for none) when the job's seqno is
 * written.  Returns 0 with the job's seqno, or ENOSPC when the ring has no
 * room yet, or the context's or the transport's error, which gives the
 * slot back (context.c).  Sleeps.
 */
int
drv_xe_context_submit(
	struct xe_context *context,
	unsigned slot,
	const uint32_t *inline_words,
	unsigned inline_count,
	uint64_t batch_address,
	struct drv_gpu_completion *completion,
	uint32_t *seqno);

/*
 * Waits up to timeout_ms for a context's job of the given seqno to
 * finish.  Returns 0, ETIMEDOUT, or the context's error (context.c).
 */
int
drv_xe_context_wait(
	struct xe_context *context,
	uint32_t seqno,
	unsigned timeout_ms);

/*
 * Waits up to timeout_ms until no job of a context runs, whether its
 * jobs end by their seqno or by the context's failure.  Returns 0 or
 * ETIMEDOUT (context.c).
 */
int
drv_xe_context_drain(
	struct xe_context *context,
	unsigned timeout_ms);

/*
 * Acts on an event the GuC sent about contexts, an engine or a TLB
 * invalidation (context.c).  Returns 1 when the event was one of those,
 * 0 otherwise.  Called by the receiver thread.
 */
int
drv_xe_submission_event(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words);

/*
 * Has a GT drop its GGTT translations: through its GuC once the GT's
 * submission is on, through the registers before (tlb.c).  Sleeps once
 * the GuC does it.
 */
void
drv_xe_tlb_invalidate_ggtt(
	struct xe_gt *gt);

/*
 * Has a GT drop the translations of a range of an address space, or every
 * translation when length is 0, through its GuC (tlb.c).  Sleeps.
 * Returns 0 once the GT holds none of them (it answered, or it was reset
 * and nothing ran since).  Any other value leaves them possibly held, and
 * the caller keeps the memory (drv_xe_kept_note(), drv_xe_keep()); a GuC
 * that does not answer is asked to be reset.
 */
int
drv_xe_tlb_invalidate_range(
	struct xe_gt *gt,
	uint32_t address_space,
	uint64_t start,
	uint64_t length);

/*
 * Records the GuC's answer to a TLB invalidation (tlb.c).  Called by the
 * receiver thread.
 */
void
drv_xe_tlb_done(
	struct xe_gt *gt,
	uint32_t seqno);

/*
 * Reports how many times a GT was reset (context.c keeps the count,
 * tlb.c reads it).  Read it after the entries are emptied and before the
 * GT is asked to drop them: a later reset then proves them gone.
 */
uint32_t
drv_xe_submission_proofs(
	struct xe_gt *gt);

/*
 * Adds a GT to those a record waits for, from its reset count proof
 * (tlb.c).
 */
void
drv_xe_kept_note(
	struct xe_device *device,
	struct xe_kept *kept,
	unsigned gt_index,
	uint32_t proof);

/*
 * Puts a noted record on its device's list; give_back(holder) is called
 * once every GT noted was reset, which may be at once (tlb.c).  The caller
 * no longer touches the holder.  May sleep.
 */
void
drv_xe_keep(
	struct xe_device *device,
	struct xe_kept *kept,
	void *holder,
	void (*give_back)(void *holder));

/*
 * Reports whether a record on the device's list waits for a GT (tlb.c).
 */
int
drv_xe_kept_waits(
	struct xe_device *device,
	unsigned gt_index);

/*
 * Gives back the records whose GTs were all reset since their note
 * (tlb.c).  May sleep; called with no spinlock held.
 */
void
drv_xe_kept_release(
	struct xe_device *device);

/*
 * Records that a GT's GuC is about to run, so the GT may hold translations
 * again (context.c).  Called before the command transport is turned on.
 */
void
drv_xe_submission_starting(
	struct xe_gt *gt);

/*
 * Lets each engine of a GT interrupt the host when a job of it is done
 * (irq.c).
 */
void
drv_xe_irq_engines_enable(
	struct xe_gt *gt);

/*
 * Copies the golden images a GT recorded into its GuC's ADS (guc.c).
 */
void
drv_xe_guc_golden_install(
	struct xe_gt *gt);

struct drv_gpu_report;

/*
 * Prepares a device's recovery and starts its thread (recovery.c).
 */
int
drv_xe_recovery_init(
	struct xe_device *device);

/*
 * Lets GT resets be asked for, once the device's start brought its GuCs
 * up (recovery.c).
 */
void
drv_xe_recovery_arm(
	struct xe_device *device);

/*
 * Stops a device's recovery thread, waiting for the resets that run
 * (recovery.c).
 */
void
drv_xe_recovery_fini(
	struct xe_device *device);

/*
 * Keeps the recovery thread and drv_xe_device_reset() from starting a
 * reset from a suspend to the end of the resume (recovery.c).  Waits for
 * the resets that run; a reset asked for meanwhile is kept and runs after
 * drv_xe_recovery_release().  May sleep; errors: none.
 */
void
drv_xe_recovery_hold(
	struct xe_device *device);

/*
 * Ends drv_xe_recovery_hold(): a reset asked for meanwhile runs now
 * (recovery.c).  Errors: none.
 */
void
drv_xe_recovery_release(
	struct xe_device *device);

/*
 * Resets an awake GT whose GuC was stopped, for a sleep that must show the
 * GT let go (recovery.c).  Never waits for another reset.  Returns 0, EBUSY
 * while another reset runs, ENODEV before the recovery is prepared, or the
 * reset's failure.
 */
int
drv_xe_recovery_reset_idle(
	struct xe_gt *gt);

/*
 * Drops a reset asked for a GT that was just reset (recovery.c).
 */
void
drv_xe_recovery_settled(
	struct xe_gt *gt);

/*
 * Asks the recovery thread to reset a GT, naming why (recovery.c).  Any
 * thread may ask, the receiver too; a failed device ignores the ask.
 */
void
drv_xe_gt_reset_request(
	struct xe_gt *gt,
	const char *reason);

/*
 * Fails a device (recovery.c): new work is refused, and every context of
 * both GTs fails with error and finishes its jobs with it.  The hardware
 * is not touched and no memory a context may still reach is given back.
 * Idempotent.
 */
void
drv_xe_device_fault(
	struct xe_device *device,
	int error);

/*
 * Resets both GTs of a device and sets them up again, then lets the
 * device take work (recovery.c).  Waits until no sleep holds the
 * recovery, so the caller holds a user of the runtime power management
 * and is not a thread that takes the device to sleep.  Returns 0 only once
 * both GTs' GuCs run again, ENODEV for a device that has not started or
 * stops; a failure leaves the device failed.
 */
int
drv_xe_device_reset(
	struct xe_device *device);

/*
 * Fills one piece of one of the device's reports (recovery.c).  Returns 0,
 * ENOTSUP for a kind the driver does not have, or EINVAL for a GT it does
 * not have.
 */
int
drv_xe_device_diagnose(
	struct xe_device *device,
	struct drv_gpu_report *report);

/*
 * Resets the device's function before the machine restarts, unless the
 * firmware forbids it (recovery.c).  The device's GuCs must be stopped.
 */
void
drv_xe_device_flr(
	struct xe_device *device);

/*
 * Reports whether a GT takes new work (context.c): 0, EAGAIN while it is
 * reset, or EIO once the device failed.
 */
int
drv_xe_submission_admit(
	struct xe_gt *gt);

/*
 * Sets whether a GT takes new work (context.c): 0, EAGAIN or EIO.  A
 * failed device's EIO stays unless clear_failure is nonzero.
 */
void
drv_xe_submission_block(
	struct xe_gt *gt,
	int reason,
	unsigned clear_failure);

/*
 * Fails every context of a GT with error and finishes its jobs with it
 * (context.c).  With forget nonzero (the GT's GuC was reset) every context
 * is forgotten by the GuC as well, an abandoned one gives its ID and
 * memory back, and the memory kept for the GT goes back.  Forget is
 * nonzero only after the whole GT was reset.
 */
void
drv_xe_submission_fail(
	struct xe_gt *gt,
	int error,
	unsigned forget);

/*
 * Asks a context to stop (context.c): it takes no more work, fails with
 * error, and its scheduling is turned off.  Does not wait.
 */
void
drv_xe_context_stop(
	struct xe_context *context,
	int error);

/*
 * Reports whether a stopping context has stopped (context.c): 0 once its
 * scheduling is off and every job is finished, EAGAIN before.  A GuC that
 * does not answer in time has the GT reset, which stops the context.
 */
int
drv_xe_context_stop_poll(
	struct xe_context *context);

/*
 * Stops a context whose job ran past its time and waits until the engine
 * runs nothing of it (context.c).  The context fails with error and takes
 * no more work.  Returns 0 once it has stopped, or ETIMEDOUT when neither
 * the GuC nor a reset of the GT ended it in time.  The caller may sleep.
 */
int
drv_xe_context_end(
	struct xe_context *context,
	int error);

/*
 * Fills a GT's contexts into a report's records, from the first-th on, at
 * most capacity of them (context.c).  Returns how many the GT has.
 */
unsigned
drv_xe_submission_contexts(
	struct xe_gt *gt,
	unsigned first,
	struct xe_diagnose_context *records,
	unsigned capacity);

/*
 * Stops a GT's submission for a sleep and waits for its work to end
 * (context.c).
 *
 * Output: submission.asleep set under the state lock (a context's
 * reserve and submit wait for the wake from then on), then a wait until
 * every context's jobs retired, up to timeout_ms.  On EBUSY asleep is
 * cleared and the waiters woken.  blocked (the recovery's refusal) is
 * never touched.
 *
 * Returns 0 (asleep stays set), or EBUSY when the work did not end in
 * time.  May sleep.
 */
int
drv_xe_submission_quiesce(
	struct xe_gt *gt,
	uint32_t timeout_ms);

/*
 * Makes a quiesced GT's contexts forgotten by the GuC, as its GuC is let
 * go for the sleep (context.c).  reset is nonzero only when the whole GT
 * was reset just now.
 *
 * Output with reset: every context takes the event XE_CONTEXT_FORGOTTEN
 * (each moves to unregistered; its error stays 0, its GuC ID, ring and LRC
 * are kept), an abandoned one gives its ID and memory back as
 * drv_xe_submission_fail() with forget does, and the memory kept for the
 * GT goes back.  Without reset: nothing is given back; a context that is
 * unproven or abandoned is lost, and so is every registered one when the
 * GuC did not stop (a lost one fails with EIO); the rest are forgotten as
 * above.  Precondition: drv_xe_submission_quiesce() returned 0.  Errors:
 * none.
 */
void
drv_xe_submission_forget(
	struct xe_gt *gt,
	unsigned reset);

/*
 * Reports whether a sleep leaves a GT with work or memory not shown let go
 * (context.c): an unproven or abandoned context, or memory kept for the
 * GT.
 */
int
drv_xe_submission_unsettled(
	struct xe_gt *gt);

/*
 * Ends a GT's sleep (context.c): submission.asleep cleared and the
 * waiting reserves and submits woken; the next submit of a forgotten
 * context registers it again.  Also safe on a GT that was not quiesced.
 * Errors: none.
 */
void
drv_xe_submission_wake(
	struct xe_gt *gt);

/*
 * Starts a GT's frequency and sleep management through its GuC once its
 * submission is on (power.c): the power gating, the GuC's power
 * management with its range checked against the fused frequencies, and
 * the render C-states handed to the GuC.  A GuC whose management does not
 * start leaves the GT at the firmware's frequency, logged; the start goes
 * on.
 */
void
drv_xe_power_start(
	struct xe_gt *gt);

/*
 * Takes the render C-states back from a GT's GuC and turns them off,
 * before the GuC stops (power.c).
 */
void
drv_xe_power_stop(
	struct xe_gt *gt);

/*
 * Gives a GT's power management data back (power.c).
 */
void
drv_xe_power_fini(
	struct xe_gt *gt);

/*
 * Forgets the raw sleep count the residency was last read from, as the
 * count starts again after a sleep (power.c).  The nanoseconds counted so
 * far are kept, so hw.gputelemetry's sleep_ns never goes back.  Takes the
 * sleep lock; errors: none.
 */
void
drv_xe_power_forget_residency(
	struct xe_gt *gt);

/*
 * Lists a started device in hw.gputelemetry, once (power.c).
 */
void
drv_xe_telemetry_register(
	struct xe_device *device);

/*
 * Takes a device out of hw.gputelemetry before it goes away (power.c).
 */
void
drv_xe_telemetry_unregister(
	struct xe_device *device);

/*
 * Puts a device to sleep for a system suspend (S0ix) (pm.c).
 *
 * Input: the device the PCI core suspends.  A device that is pending,
 * held before the start or stopped is left as it is (0); one that is
 * starting is refused (EBUSY); one held after the start has its GTs put
 * to sleep only; a published one goes through every step (the display's
 * too).
 *
 * Output: on 0, suspended set and the hardware ready to lose its power.
 * On failure every step done (the failed one included) is undone in the
 * resume's order and suspended stays 0.
 *
 * Returns 0, EBUSY (starting, work that did not end, a display that
 * cannot sleep), or the first errno of a failed step.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_suspend()).
 */
int
drv_xe_device_suspend(
	struct xe_device *device);

/*
 * Wakes a device after a system suspend (pm.c).
 *
 * Output: with suspended 0 nothing is done; otherwise every step is tried
 * whatever failed before it, and suspended is cleared.  A GT whose GuC
 * does not start is handed to the recovery's GT reset; a display core that
 * does not come up leaves the display failed (display/native.h).
 *
 * Returns 0 or the first errno of a failed step.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_resume()).
 */
int
drv_xe_device_resume(
	struct xe_device *device);

/*
 * Puts an unused device to sleep (D3hot): the runtime power management's
 * suspend operation (pm.c).
 *
 * Input: a device with no user: no work, and every output dark.
 *
 * Output: on 0 runtime_suspended set, the PCI state saved in pci_saved
 * and the function in D3hot; the recovery stays held until the runtime
 * resume.  On failure the steps done are undone in reverse and the saved
 * PCI state is discarded.
 *
 * Returns 0, EBUSY (work that did not end in 100 ms), or the errno of the
 * failed step.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_runtime_suspend(), the D3hot path).
 */
int
drv_xe_device_runtime_suspend(
	struct xe_device *device);

/*
 * Wakes a device from D3hot: the runtime power management's resume
 * operation (pm.c).  Every step is tried; runtime_suspended is cleared.
 *
 * Returns 0 or the first errno of a failed step (the runtime power
 * management then takes the device as failed).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_runtime_resume(), the D3hot path).
 */
int
drv_xe_device_runtime_resume(
	struct xe_device *device);

#endif
