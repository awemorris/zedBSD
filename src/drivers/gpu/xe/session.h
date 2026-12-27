/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe GPU node: its sessions, their memory, their jobs, and the node's
 * registration with the GPU framework.
 *
 * Each open of the node is a session with its own GPU address space (a
 * per-process page table with an address space ID of its own) and, once
 * it first runs work, a context on the render engine and one on the copy
 * engine, registered with the primary GT's GuC, and once it first decodes
 * video a context on the media GT's first video decoder, registered with
 * that GT's GuC in the same address space.  A session's memory (its
 * storage resources and blobs) is physically contiguous system memory,
 * mapped into the session's address space and, for blobs, into the
 * program.  A blob may be shared with another open of the node, which
 * maps the same pages into its own address space.  The Vulkan executor decodes the command streams the session
 * submits and runs their work in the session's contexts.  Besides linear
 * rows the node names Intel's Tile4 for the RGB images it shares and its
 * display scans out (image-layout.h).
 *
 * Markers and supervised jobs are jobs of the render context that only
 * write their seqno: since every earlier job of the context finished
 * before them, their completion follows the session's work.
 *
 * The node is published by the device's start when the device has a
 * display (the firmware's picture taken over, display/bootfb.h); a device
 * without one is held until root asks for it (hw.gpu.start), and its node
 * renders only.
 */

#ifndef DRIVERS_GPU_XE_SESSION_H
#define DRIVERS_GPU_XE_SESSION_H

#include "xe.h"
#include "image-layout.h"
#include <drivers/gpu/gpu.h>
#include <kern/lock.h>
#include <kern/pmem.h>

#include <uapi/gpu-allocation.h>
#include <uapi/gpu-job.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The largest storage resource or blob a session is given, which is also
 * the largest Vulkan memory allocation: one physically contiguous run, so
 * a request fragmented memory cannot meet fails with ENOSPC.  Vulkan 1.1
 * asks for 2^30 at least.
 */
#define XE_MAX_RESOURCE_BYTES		(1024U * 1024U * 1024U)

/*
 * A session's GPU addresses: the executor's own objects below 4 GiB (a
 * compute thread reads its indirect data through a 32-bit address), the
 * program's memory from 4 GiB up to 2^47.  Each part is handed out by a
 * bump allocator that never gives an address twice, so a translation the
 * GPU may still hold never names a later object.  Every object starts on a
 * 64 KiB boundary, where a Tile64 surface at its start must begin.
 */
#define XE_SESSION_LOW_FIRST		0x0000000000100000ULL
#define XE_SESSION_LOW_END		0x0000000100000000ULL
#define XE_SESSION_HIGH_FIRST		0x0000000100000000ULL
#define XE_SESSION_HIGH_END		0x0000800000000000ULL
#define XE_SESSION_OBJECT_ALIGN		0x0000000000010000ULL

/*
 * The engines a session runs work on: the render engine and the copy
 * engine of the primary GT, and the first video decoder of the media GT.
 */
#define XE_SESSION_RENDER		0U
#define XE_SESSION_COPY			1U
#define XE_SESSION_VIDEO		2U
#define XE_SESSION_ENGINES		3U

/*
 * Submission timelines.  Zero is the default; the capset declares the
 * queue timelines, which the Vulkan client numbers from 1.  Every timeline
 * names the session's render context, where the executor runs its work.
 */
#define XE_TIMELINE_DEFAULT		0U
#define XE_TIMELINE_LIMIT		64U

/* The supervised job reservations one session holds at most. */
#define XE_SESSION_RESERVATIONS		XE_CONTEXT_JOBS

/* The most address space IDs; 0 is never given. */
#define XE_ADDRESS_SPACE_LIMIT		(1U << 20)

/*
 * The node's capabilities: storage, CPU copies, streams with completions,
 * jobs, the capset, blobs, their mappings, and sharing blobs and
 * allocations (an export without an image) between the node's opens.
 */
#define XE_CAPABILITIES		(GPU_CAP_RESOURCE | \
				 GPU_CAP_TRANSFER | \
				 GPU_CAP_COMMAND | \
				 GPU_CAP_NOTIFICATION | \
				 GPU_CAP_JOB | \
				 GPU_CAP_JOB_CAPACITY | \
				 GPU_CAP_CAPSET | \
				 GPU_CAP_BLOB | \
				 GPU_CAP_MAPPING | \
				 GPU_CAP_SHARE | \
				 GPU_CAP_ALLOCATION_SHARE)

struct gpu_display_present;
struct xe_session;
struct xe_vk_device;
struct xe_vk_session;

/*
 * One piece of a session's memory: a physically contiguous run of system
 * memory the CPU sees through the direct map, mapped at gpu_address in
 * its session's address space with a page attribute index.
 * write_combine is nonzero for memory the GPU does not snoop the CPU's
 * caches for, which the program maps uncached.
 *
 * It is linked in its session's list under the session's lock from its
 * creation to its destroy.
 *
 * Sharing: an import is an alias, an object of the importing session
 * whose pages are another object's (alias_of, its owner; NULL for an
 * object with pages of its own).  An owner's pages are held by itself
 * until its destroy, by each export of it and by each alias of it;
 * holders counts them, changed only by atomic operations since the
 * holders are in different sessions.  The last holder to let go gives
 * the pages back and frees the owner, which may outlive its destroy and
 * its session; its session pointer is not used after the destroy, device
 * is.  Any holder whose translations a GT did not drop notes the GT in the
 * owner's kept record before it lets go; the last holder then puts the
 * owner on the device's kept list, and the pages go back once those GTs
 * were reset.
 *
 * The image an owner's pages hold, as the first export with a description
 * gave it (image, valid once described is nonzero), is the same for every
 * export, alias and re-export of them: a later export with another
 * description is refused.  It is written once, under the node's lock,
 * before described is set with release ordering, and never changes; a
 * reader that sees described set reads it without the lock.
 */
struct xe_user_object {
	struct xe_session *session;
	struct xe_device *device;
	struct xe_user_object *next;
	struct kern_pmem run;
	void *address;
	uint64_t bytes;
	uint64_t gpu_address;
	unsigned pat_index;
	unsigned write_combine;
	unsigned mapped;

	/* The resource handle the program gave it, and its number in the session. */
	uint64_t handle;
	uint32_t slot;

	/* The owner of an alias's pages, and an owner's holders and the GTs its pages wait for. */
	struct xe_user_object *alias_of;
	uint32_t holders;
	struct xe_kept kept;
	/* The image the pages hold, as the first export with a description recorded it. */
	struct gpu_image_descriptor image;
	uint32_t described;
};

/*
 * Where one supervised job reservation of a session stands: free, reserved
 * (a context slot is held for it), committing (its job is being
 * submitted), or retained (a fault cancel left its completion with the
 * driver until the session stops).
 */
enum xe_reservation_state {
	XE_RESERVATION_FREE = 0,
	XE_RESERVATION_RESERVED,
	XE_RESERVATION_COMMITTING,
	XE_RESERVATION_RETAINED
};

/*
 * One supervised job reservation: the context and its slot, and the
 * completion the job finishes.  The token the framework holds is the
 * record's address, compared and never dereferenced before it is found.
 */
struct xe_reservation {
	enum xe_reservation_state state;
	struct xe_context *context;
	unsigned slot;
	struct drv_gpu_completion *completion;
};

/*
 * One open of the node.
 *
 * The lock serializes the session's memory and its contexts' creation;
 * the reservation lock (interrupts off) its reservations; the GT's
 * submission state lock may be taken under it, never the other way.
 * stopping is nonzero once the framework asked the session to stop.
 */
struct xe_session {
	struct xe_device *device;
	struct xe_session *next;
	uint32_t identifier;
	struct mutex lock;

	/* The address space, its ID, and the next address of each part. */
	struct xe_ppgtt ppgtt;
	uint32_t address_space;
	uint64_t next_low;
	uint64_t next_high;

	/* The memory, newest first, and the next number. */
	struct xe_user_object *objects;
	uint32_t next_slot;

	/* The contexts work runs in, NULL until first needed. */
	struct xe_context *contexts[XE_SESSION_ENGINES];

	/*
	 * Nonzero once a video context was made: the media GT may then hold
	 * translations of the address space, so every later unmap drops them
	 * there too, also after the context is gone (the ID is given again).
	 */
	unsigned media_translations;

	/*
	 * The GTs that may still walk the closed session's tables: the last
	 * record of the session, which goes with its address space.
	 */
	struct xe_kept kept;

	/* The supervised job reservations. */
	struct spinlock reservation_lock;
	struct xe_reservation reservations[XE_SESSION_RESERVATIONS];

	/* The stop the framework asked for, and its error. */
	unsigned stopping;
	int stop_error;

	/* The executor's side of the session, NULL without an executor. */
	struct xe_vk_session *vk;
};

/*
 * The node of a device: the operations it registered, the registration,
 * its sessions and the executor.
 *
 * It lives in its device.  The lock guards the session list and the
 * numbering; it is never held across a GPU wait.
 */
struct xe_node {
	struct drv_gpu_ops ops;
	struct drv_gpu_device *gpu;
	struct mutex lock;
	unsigned initialized;
	struct xe_session *sessions;
	uint32_t next_session;
	uint32_t next_address_space;
	struct xe_vk_device *vk;
};

/*
 * Publishes a device's node: binds every operation and registers it with
 * the GPU framework (node.c).  The device is up.
 */
int
drv_xe_node_publish(
	struct xe_device *device);

/*
 * Withdraws a device's node (node.c).  Returns 0, or EBUSY while sessions
 * are still open; the node stays registered for a retry.
 */
int
drv_xe_node_unpublish(
	struct xe_device *device);

/*
 * Tells the GPU framework that the device failed, once the driver's own
 * recovery failed it (node.c).  Nothing happens before the node is
 * published.  Never called from a framework callback.
 */
void
drv_xe_node_report_failure(
	struct xe_device *device,
	int error);

/*
 * Binds the session operations into the node's table (session.c).
 */
void
drv_xe_session_bind_ops(
	struct drv_gpu_ops *ops);

/*
 * Reports a session's context on one of its engines, making it the first
 * time (session.c).  Sleeps.
 */
int
drv_xe_session_context(
	struct xe_session *session,
	unsigned which,
	struct xe_context **result);

/*
 * Binds the resource, blob, mapping and sharing operations into the
 * node's table (resource.c).
 */
void
drv_xe_resource_bind_ops(
	struct drv_gpu_ops *ops);

/*
 * Makes an object of a session's memory, zeroed and mapped into its
 * address space: below 4 GiB when low is nonzero, from 4 GiB up
 * otherwise; for the GPU not to snoop the CPU's caches for it when
 * write_combine is nonzero (resource.c).  The caller holds the session's
 * lock.
 */
int
drv_xe_user_object_create(
	struct xe_session *session,
	uint64_t bytes,
	unsigned low,
	unsigned write_combine,
	struct xe_user_object **result);

/*
 * Adds a holder of the pages an object stores: the object's own, or its
 * owner's when it is an alias.  Reports the owner, whose pages stay until
 * drv_xe_user_object_let_go() (resource.c).  The caller holds the object
 * (a framework reference to it) while it calls.
 */
struct xe_user_object *
drv_xe_user_object_hold(
	struct xe_user_object *object);

/*
 * Lets one holder of an owner's pages go; the last gives them back
 * (resource.c).
 */
void
drv_xe_user_object_let_go(
	struct xe_user_object *owner);

/*
 * The image layouts the node names besides linear rows: Tile4 for the RGB
 * images it shares and its display scans out (resource.c, image-layout.h).
 */
extern const struct drv_gpu_layout_ops drv_xe_layout_ops;

/*
 * Lays out a frame a display presents from an object: where its blob's
 * export recorded it when the record names Tile4 (the presentation must
 * then name the record's offset, stride and format and no more than its
 * extent), else linear rows as the presentation says (resource.c).
 * Returns 0, or EINVAL for a presentation of a Tile4 image that is not
 * the image recorded.
 */
int
drv_xe_frame_layout(
	const struct xe_user_object *frame,
	const struct gpu_display_present *request,
	struct xe_frame_layout *layout);

/*
 * Writes back and drops the CPU's cached lines of a range of memory, so a
 * device that does not snoop the caches and the CPU see the same bytes
 * (resource.c).
 */
void
drv_xe_cpu_flush(
	const volatile void *address,
	size_t bytes);

/*
 * Unmaps an object of a session's memory, drops the GPU's translations of
 * it and gives its memory back (resource.c).  The caller holds the
 * session's lock.  Sleeps.
 */
void
drv_xe_user_object_destroy(
	struct xe_user_object *object);

/*
 * Binds the command, capset and queued-command operations into the
 * node's table (command.c).
 */
void
drv_xe_command_bind_ops(
	struct drv_gpu_ops *ops);

/*
 * Binds the supervised job operations into the node's table (job.c).
 */
void
drv_xe_job_bind_ops(
	struct drv_gpu_ops *ops);

/*
 * Finishes a session's retained reservations with an error, giving their
 * context slots back (job.c).
 */
void
drv_xe_job_release_retained(
	struct xe_session *session,
	int error);

#endif
