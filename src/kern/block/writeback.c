/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writeback.
 *
 * One unit holds the dirty page admission that bounds how much may be
 * dirtied, the resolution of a mounted device to its physical cache domain,
 * and the per-device syncer threads that carry the writes out.
 */

#include <kern/writeback.h>
#include <kern/cache-memory.h>
#include <kern/disk.h>
#include <kern/atomic.h>
#include <kern/page.h>
#include <hal/hal.h>
#include <uapi/errno.h>
#include <kern/loop.h>
#include <kern/io-context.h>
#include <stddef.h>
#include <kern/io-scratch.h>
#include <kern/clock.h>
#include <kern/mount.h>
#include <kern/shutdown-limit.h>
#include <kern/vm-object.h>
#include <kern/thread.h>
#include <kern/sched.h>
#include <kern/kcrt.h>

#define WB_OFF 0U

#define WB_LIVE 1U

#define WB_PAUSED 2U

#define WB_AGE kern_ms_to_ticks(2000U)

/* How long a pause sleeps between two looks at the worker it waits out, in milliseconds. */
#define WB_PAUSE_POLL_MS 1U

#define WB_MEMORY (WRITEBACK_TICKET_BYTES + KERN_PAGE_SIZE)

/*
 * How long a writer waits for the device's writer to make room for the
 * pages it is about to dirty, in milliseconds, before it writes through
 * the file instead.
 */
#define WB_ROOM_WAIT_MS 2000U

/*
 * How long a thread that stores through a mapping is held back for each page
 * it makes dirty while its device holds too much, in milliseconds.  It is
 * short because a thread that has little to do with the load is held back
 * too, and the store then goes on: it cannot be refused.
 */
#define WB_STORE_WAIT_MS 200U

struct writeback_worker {
	struct writeback_unmount *unmount;
	struct writeback_budget budget;
	/*
	 * Its syncer thread, set once before it starts, by which the thread knows
	 * its own record; NULL while none was started.
	 */
	struct thread *thread;
	/*
	 * Set once a shutdown that went through gave up one of its volumes: the
	 * dirty pages that stay keep their credits, and with them the record.
	 */
	unsigned gave_up;
	/* The physical device it writes for, and the cache admission it holds there. */
	struct disk *leaf;
	struct disk *token;
	struct io_scratch memory;
	struct wait_queue wake;
	unsigned state;
	unsigned started;
	unsigned attached;
	unsigned charged;
	unsigned busy;
	unsigned requested;
	uint64_t passes;
	uint64_t errors;
	int last_error;
};

struct writeback_mount_policy {
	struct mount *mount;
	struct writeback_worker *worker;
};

static atomic_uint_t budget_guard;

static struct writeback_budget *budgets[WRITEBACK_DEVICE_MAX];

static uint64_t dirty_bytes;

static uint64_t reserved_bytes;

static uint64_t live_tickets;

static uint64_t refusals;

static atomic_uint_t policy_initialized;

static atomic_uint_t policy_shutdown;

static struct mutex policy_control;

static struct spinlock policy_registry;

static struct writeback_worker workers[WRITEBACK_DEVICE_MAX];

static struct writeback_mount_policy policies[MOUNT_MAX];

/*
 * Optional: asks a file system whether its volume has stopped taking writes.
 * A build without it takes every volume to be running.
 */
extern int mount_stopped(struct mount *) __attribute__((weak));

/* Optional: tells the system's events, once, of a volume that stopped. */
extern void mount_tell_stopped(struct mount *) __attribute__((weak));

static bool budget_lock(void);
static void budget_unlock(bool enabled);
static int budget_registered(struct writeback_budget *budget);
static void budget_current_limits(struct writeback_budget_stats *stats);
static int budget_room_locked(struct writeback_budget *budget, const struct writeback_budget_stats *limits, uint64_t bytes);
static int budget_wait_room(struct writeback_budget *budget, uint64_t bytes, uint64_t limit_ms);
static int ticket_open(struct writeback_budget *budget, struct writeback_ticket *ticket, int empty_on_refusal);
static struct writeback_worker *budget_worker_locked(struct writeback_budget *budget);
extern int loop_backing_disk_ref(struct disk *disk, struct disk **backing) __attribute__((weak));
static int policy_initialize(void);
static struct writeback_mount_policy *policy_find(struct mount *mount);
static int worker_prepare(struct writeback_worker *worker);
static int worker_dispose(struct writeback_worker *worker);
static int policy_enable(struct mount *mount);
static int policy_disable(struct mount *mount);
static int worker_pause(struct writeback_worker *worker);
static int worker_stranded(struct writeback_worker *worker);
static int unmount_begin(struct mount *, struct writeback_unmount *, int);
static unsigned worker_siblings(struct writeback_mount_policy *policy);
static void worker_run(void *argument);
static void worker_restore(struct writeback_worker *worker);
static int worker_sync_mount(struct mount *mount, void *scratch);

/*
 * Derives the dirty limits from a cache target: a quarter of the cache may
 * be dirty in all (the high water, past which writers wait), half of that
 * on one device, so that a slow device leaves room for the others, and the
 * device writers start writing back at an eighth of the high water (the
 * low water), before the writers have to wait.
 */
void
writeback_budget_limits(
	uint64_t target,
	uint64_t *high,
	uint64_t *low,
	uint64_t *device_high)
{
	uint64_t limit;

	/* Takes the quarter, on whole pages. */
	limit = (target / 4U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);

	/* Publishes page-aligned limits for the caller. */
	*high = limit;
	*low = (limit / 8U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);
	*device_high = (limit / 2U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);
}

/*
 * Registers one budget for a physical device and pins that device.
 *
 * The leaf must be a whole device rather than a partition, and neither the
 * budget nor the device may already be registered.
 */
int
writeback_budget_attach(
	struct writeback_budget *budget,
	struct disk *leaf)
{
	struct writeback_budget_stats limits;
	unsigned index;
	unsigned available;
	int error;
	bool enabled;

	/* Rejects a partition, a missing budget, and an unusable device limit. */
	if (budget == NULL || leaf == NULL || leaf->d_parent != NULL)
		return EINVAL;
	budget_current_limits(&limits);
	if (limits.device_high < WRITEBACK_TICKET_BYTES)
		return ENOMEM;

	/* Pins the device for as long as the registration lasts. */
	disk_ref(leaf);
	enabled = budget_lock();

	/* Looks for a duplicate registration and the first free slot. */
	available = WRITEBACK_DEVICE_MAX;
	error = 0;
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (budgets[index] == budget ||
		    (budgets[index] != NULL &&
		     budgets[index]->disk == leaf)) {
			error = EEXIST;
			break;
		}

		if (budgets[index] == NULL && available == WRITEBACK_DEVICE_MAX)
			available = index;
	}

	if (error == 0 && available == WRITEBACK_DEVICE_MAX)
		error = EAGAIN;

	/* Publishes an empty budget in the free slot. */
	if (error == 0) {
		kern_memset(budget, 0, sizeof(*budget));
		budget->disk = leaf;
		budgets[available] = budget;
	}

	budget_unlock(enabled);

	/* Drops the device reference that a refused registration does not keep. */
	if (error != 0)
		disk_release(leaf);

	/* Reports why the registration failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Removes a registered budget and releases its device.
 *
 * A budget that still holds dirty bytes, reservations or tickets stays
 * registered.
 */
int
writeback_budget_detach(
	struct writeback_budget *budget)
{
	struct disk *disk;
	unsigned index;
	bool enabled;

	/* Refuses an unregistered or still accounted budget. */
	enabled = budget_lock();
	if (!budget_registered(budget)) {
		budget_unlock(enabled);
		return ENOENT;
	}

	if (budget->dirty != 0 ||
	    budget->reserved != 0 ||
	    budget->tickets != 0) {
		budget_unlock(enabled);
		return EBUSY;
	}

	/* Unpublishes the budget and empties it under the guard. */
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (budgets[index] == budget)
			budgets[index] = NULL;
	}

	disk = budget->disk;
	kern_memset(budget, 0, sizeof(*budget));
	budget_unlock(enabled);

	/* Releases the device only after the budget is unreachable. */
	disk_release(disk);

	/* Reports the completed removal. */
	return 0;
}

/*
 * Stops or resumes new reservations against one registered budget.
 */
int
writeback_budget_quiesce(
	struct writeback_budget *budget,
	int enabled)
{
	bool irq;

	/* Accepts only the two defined states. */
	if (enabled != 0 && enabled != 1)
		return EINVAL;

	/* Records the state on a registered budget. */
	irq = budget_lock();
	if (!budget_registered(budget)) {
		budget_unlock(irq);
		return ENOENT;
	}

	budget->quiescing = (unsigned)enabled;
	budget_unlock(irq);

	/* Reports the applied state. */
	return 0;
}

/*
 * Reserves one fixed-size dirty ticket against a budget.
 *
 * The reservation is refused, and counted as a refusal, when it would exceed
 * either the global or the per-device limit.
 */
int
writeback_ticket_reserve(
	struct writeback_budget *budget,
	struct writeback_ticket *ticket)
{
	int error;

	/* Opens the ticket with its fixed reservation, or not at all. */
	error = ticket_open(budget, ticket, 0);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Converts part of a reservation into dirty bytes.
 *
 * A commit that exceeds the reservation, or that is not page aligned, is a
 * programming error and traps.
 */
void
writeback_ticket_commit(
	struct writeback_ticket *ticket,
	size_t bytes)
{
	struct writeback_budget *budget;
	bool enabled;

	/* Ignores an empty commit. */
	if (bytes == 0)
		return;

	/* Traps on a commit the ticket cannot cover. */
	enabled = budget_lock();
	if (ticket == NULL || !budget_registered(ticket->budget) ||
	    bytes > ticket->reserved || (bytes & (KERN_PAGE_SIZE - 1U)) != 0)
		HAL_FATAL("invalid dirty credit commit");

	/* Moves the bytes from reserved to dirty at both levels. */
	budget = ticket->budget;
	ticket->reserved -= bytes;
	budget->reserved -= bytes;
	reserved_bytes -= bytes;
	budget->dirty += bytes;
	dirty_bytes += bytes;
	budget_unlock(enabled);
}

/*
 * Returns the uncommitted remainder of a ticket and empties it.
 */
void
writeback_ticket_release(
	struct writeback_ticket *ticket)
{
	struct writeback_budget *budget;
	bool enabled;

	/* Ignores a ticket that holds no reservation. */
	if (ticket == NULL || ticket->budget == NULL)
		return;

	/* Traps when the accounting cannot account for this ticket. */
	enabled = budget_lock();
	budget = ticket->budget;
	if (!budget_registered(budget) || budget->tickets == 0 ||
	    budget->reserved < ticket->reserved || live_tickets == 0)
		HAL_FATAL("invalid dirty credit release");

	/* Gives the reservation back at both levels and empties the ticket. */
	budget->reserved -= ticket->reserved;
	reserved_bytes -= ticket->reserved;
	budget->tickets--;
	live_tickets--;
	kern_memset(ticket, 0, sizeof(*ticket));
	budget_unlock(enabled);
}

/*
 * Tops a ticket's reservation up to a number of bytes, without waiting.
 *
 * Reports EAGAIN when the budget takes no reservation (it is unregistered
 * or draining, or the bytes are more than the device may hold dirty at
 * all), and ENOSPC when the limits cannot hold the bytes now; the device's
 * writer is then asked to write back, and room may follow.
 */
int
writeback_ticket_fill(
	struct writeback_ticket *ticket,
	uint64_t bytes)
{
	struct writeback_budget_stats limits;
	struct writeback_worker *worker;
	struct writeback_budget *budget;
	unsigned long irq;
	uint64_t extra;
	bool enabled;
	int error;

	/* Rejects a ticket that was never opened, and a part of a page. */
	if (ticket == NULL || ticket->budget == NULL)
		return EINVAL;
	if ((bytes & (KERN_PAGE_SIZE - 1U)) != 0)
		return EINVAL;

	/* Reads the limits before entering the accounting guard. */
	budget_current_limits(&limits);
	budget = ticket->budget;
	error = 0;
	enabled = budget_lock();

	if (ticket->reserved >= bytes) {
		/* The ticket already holds enough. */
		error = 0;
	} else if (!budget_registered(budget) || budget->quiescing) {
		/* A draining budget takes no new reservation. */
		error = EAGAIN;
	} else if (bytes > limits.device_high) {
		/* Nor one larger than the device may ever hold dirty. */
		error = EAGAIN;
	} else {
		/* Asks for the difference, which both limits have to hold. */
		extra = bytes - ticket->reserved;
		if (!budget_room_locked(budget, &limits, extra)) {
			budget->refusals++;
			refusals++;
			error = ENOSPC;
		} else {
			reserved_bytes += extra;
			budget->reserved += extra;
			ticket->reserved += extra;
		}
	}

	budget_unlock(enabled);

	/* Asks the device's writer for write-back when the limits refused. */
	if (error == ENOSPC) {
		irq = spin_lock_irqsave(&policy_registry);

		worker = budget_worker_locked(budget);
		if (worker != NULL) {
			worker->requested = 1;
			waitq_wake_all(&worker->wake);
		}

		spin_unlock_irqrestore(&policy_registry, irq);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Waits for a ticket's device to have room for a number of dirty bytes.
 *
 * The caller holds no lock: the room comes from the device's writer, which
 * writes pages back under the files' own locks.  What the ticket still
 * reserves is given back first, so that writers waiting together do not
 * hold the room each other waits for; the ticket stays open.  Reports 0
 * once the room is there (a racing writer may still take it first),
 * EAGAIN when the budget stops taking reservations, ETIMEDOUT when no room
 * appeared in time, and the wait's error when a signal ended it.
 */
int
writeback_ticket_wait(
	struct writeback_ticket *ticket,
	uint64_t bytes)
{
	struct writeback_budget *budget;
	bool enabled;
	int error;

	/* Rejects a ticket that was never opened. */
	if (ticket == NULL || ticket->budget == NULL)
		return EINVAL;
	budget = ticket->budget;

	/* Gives back what the ticket still reserves, keeping it open. */
	enabled = budget_lock();
	if (!budget_registered(budget) || budget->reserved < ticket->reserved ||
	    reserved_bytes < ticket->reserved)
		HAL_FATAL("invalid dirty credit wait");
	budget->reserved -= ticket->reserved;
	reserved_bytes -= ticket->reserved;
	ticket->reserved = 0;
	budget_unlock(enabled);

	/* Waits for the device's writer to make the room. */
	error = budget_wait_room(budget, bytes, WB_ROOM_WAIT_MS);

	/* Reports why there is no room. */
	if (error != 0)
		return error;

	/* Succeeded: the room is there. */
	return 0;
}

/*
 * Charges a page that a store through a mapping is about to make dirty.
 *
 * Returns the budget of the mount's device that the bytes are charged to,
 * which writeback_budget_clean() gives them back to, or NULL when nothing
 * counts them: a mount without delayed writes, or one whose writer is paused
 * and waits for its dirty bytes to go.  The limits are not asked, as the
 * store cannot be refused; writeback_store_wait() holds its thread back
 * afterwards.  The caller holds the lock of the page's object, and this does
 * not sleep.
 */
struct writeback_budget *
writeback_store_charge(
	struct mount *mount,
	size_t bytes)
{
	struct writeback_mount_policy *policy;
	struct writeback_budget *budget;
	unsigned long irq;
	bool enabled;

	/* Counts nothing before the first mount with delayed writes. */
	if (mount == NULL || atomic_load_acquire(&policy_initialized) != 2)
		return NULL;

	/*
	 * Finds the device's budget and charges it under one hold of the
	 * registry, so that a writer that pauses afterwards finds the page.
	 */
	budget = NULL;
	irq = spin_lock_irqsave(&policy_registry);

	policy = policy_find(mount);
	if (atomic_load_acquire(&policy_shutdown) == 0 &&
	    policy != NULL &&
	    policy->worker->state == WB_LIVE)
		budget = &policy->worker->budget;

	/* Charges the bytes globally and to the device, unless it is draining. */
	if (budget != NULL) {
		enabled = budget_lock();
		if (!budget_registered(budget) || budget->quiescing) {
			budget = NULL;
		} else {
			budget->dirty += bytes;
			dirty_bytes += bytes;
		}
		budget_unlock(enabled);
	}

	spin_unlock_irqrestore(&policy_registry, irq);

	/* Reports the budget charged, or none. */
	return budget;
}

/*
 * Holds back a thread that has stored through a mapping while the device it
 * writes to holds too much dirty data.
 *
 * It asks the device's writer to start once enough is dirty.  While less
 * than a quarter of what the device may hold dirty is free, which is left to
 * the writers that reserve before they write, it sleeps until there is room
 * again, for a bounded time or until a signal comes.  The caller holds no
 * lock.  A budget outlives every device, so the one charged may be passed
 * without a reference; NULL means that nothing was charged.
 */
void
writeback_store_wait(
	struct writeback_budget *budget)
{
	struct writeback_budget_stats limits;
	uint64_t spare;
	bool enabled;
	int room;

	/* Lets a store go that no device is charged for. */
	if (budget == NULL)
		return;

	/* Starts the device's writer once enough is dirty, as a write does. */
	writeback_pressure(budget);

	/* Leaves a quarter of the device's share to the other writers. */
	budget_current_limits(&limits);
	spare = (limits.device_high / 4U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);
	if (spare == 0)
		return;

	/* Looks at the room without sleeping first, as there nearly always is some. */
	room = 1;
	enabled = budget_lock();
	if (budget_registered(budget))
		room = budget_room_locked(budget, &limits, spare);
	budget_unlock(enabled);
	if (room)
		return;

	/* Waits for the writer; the store goes on however the wait ends. */
	(void)budget_wait_room(budget, spare, WB_STORE_WAIT_MS);
}

/*
 * Retires dirty bytes that writeback has made clean again.
 */
void
writeback_budget_clean(
	struct writeback_budget *budget,
	size_t bytes)
{
	bool enabled;

	/* Ignores an empty retirement. */
	if (bytes == 0)
		return;

	/* Traps on a retirement larger than the recorded dirty quantity. */
	enabled = budget_lock();
	if (!budget_registered(budget) || bytes > budget->dirty ||
	    (bytes & (KERN_PAGE_SIZE - 1U)) != 0)
		HAL_FATAL("invalid dirty credit retirement");

	/* Discharges the bytes at both levels. */
	budget->dirty -= bytes;
	dirty_bytes -= bytes;
	budget_unlock(enabled);
}

/*
 * Copies the current limits and global accounting totals.
 */
void
writeback_budget_snapshot(
	struct writeback_budget_stats *stats)
{
	unsigned index;
	bool enabled;

	/* Permits callers to skip an optional snapshot. */
	if (stats == NULL)
		return;

	/* Fills the limits before entering the accounting guard. */
	kern_memset(stats, 0, sizeof(*stats));
	budget_current_limits(stats);

	/* Copies the totals and counts the registered devices. */
	enabled = budget_lock();
	stats->dirty = dirty_bytes;
	stats->reserved = reserved_bytes;
	stats->tickets = live_tickets;
	stats->refusals = refusals;
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (budgets[index] != NULL)
			stats->devices++;
	}

	budget_unlock(enabled);
}

/*
 * Copies one registered device budget without exposing unsynchronized
 * counters.
 *
 * The disk pointer is borrowed; this snapshot never grants a lifetime
 * reference.
 */
int
writeback_budget_read(
	struct writeback_budget *budget,
	struct writeback_budget *snapshot)
{
	bool enabled;

	/* Validates the destination before entering the accounting guard. */
	if (snapshot == NULL || snapshot == budget)
		return EINVAL;
	kern_memset(snapshot, 0, sizeof(*snapshot));

	/* Copies the whole budget of a registered device. */
	enabled = budget_lock();
	if (!budget_registered(budget)) {
		budget_unlock(enabled);
		return ENOENT;
	}

	*snapshot = *budget;
	budget_unlock(enabled);

	/* Reports the completed copy. */
	return 0;
}

/*
 * Resolves partition and file-backed layers to one pinned physical cache
 * domain.
 *
 * All intermediate admissions stay pinned until resolution ends, closing
 * detach and partition-reload races.
 */
int
writeback_domain_acquire(
	struct disk *disk,
	struct disk **domain_token,
	struct disk **leaf)
{
	struct disk *tokens[IO_CONTEXT_DEPTH_MAX];
	struct disk *token;
	struct disk *layer;
	struct disk *backing;
	unsigned count;
	unsigned index;
	int error;

	/* Rejects a missing output and admits the initial mounted device. */
	if (domain_token == NULL || leaf == NULL)
		return EINVAL;
	*domain_token = NULL;
	*leaf = NULL;
	count = 0;
	error = disk_cache_acquire(disk, &token);
	if (error != 0)
		return error;

	/* Holds a bounded chain while discovering each explicit backing relation. */
	for (;;) {
		/* Refuses a repeated layer or a chain longer than the bound. */
		for (index = 0; index < count; index++) {
			if (tokens[index] == token)
				break;
		}

		if (index != count || count == IO_CONTEXT_DEPTH_MAX) {
			disk_cache_release(token);
			error = ELOOP;
			break;
		}

		/* Keeps this layer admitted and asks its device for the one below it. */
		tokens[count] = token;
		count++;
		layer = disk_cache_leaf(token);
		backing = NULL;
		if (loop_backing_disk_ref != NULL)
			error = loop_backing_disk_ref(layer, &backing);
		else
			error = EOPNOTSUPP;

		/* A layer with no backing relation is the physical domain. */
		if (error == EOPNOTSUPP) {
			*domain_token = token;
			*leaf = layer;
			count--;
			error = 0;
			break;
		}

		if (error != 0)
			break;

		/* Converts the temporary backing reference into lifecycle admission. */
		error = disk_cache_acquire(backing, &token);
		disk_release(backing);
		if (error != 0)
			break;
	}

	/* Retires intermediate admissions, preserving only the successful output. */
	while (count != 0) {
		count--;
		disk_cache_release(tokens[count]);
	}

	/* Reports why the resolution failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Changes one mount policy only after its resources or durability boundary exist.
 * The caller owns a mount reference and handles user authorization separately.
 */
int
writeback_mount_set(
	struct mount *mount,
	int enabled)
{
	int error;

	/* Initializes sleeping control serialization before inspecting policy state. */
	if (mount == NULL || (enabled != 0 && enabled != 1))
		return EINVAL;
	error = policy_initialize();
	if (error != 0)
		return error;
	mutex_lock(&policy_control);

	if (atomic_load_acquire(&policy_shutdown) != 0) {
		mutex_unlock(&policy_control);
		return EBUSY;
	}

	if (enabled)
		error = policy_enable(mount);
	else
		error = policy_disable(mount);

	mutex_unlock(&policy_control);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Closes optional admission and pauses every writer before device teardown;
 * the shutdown writes the volumes itself.
 *
 * A failure leaves the boundary closed, so that the caller can still write the
 * volumes itself; the caller then opens it with writeback_shutdown_finish(0).
 *
 * Reports EBUSY without waiting while the policy is held.  An unmount holds it
 * while it writes its volume, which takes minutes on a failing disk, and the
 * caller writes the other volumes meanwhile.
 */
int
writeback_shutdown_begin(
	void)
{
	unsigned index;
	int acquired;
	int error;

	/* Serializes the boundary against policy construction and unmount tokens. */
	error = policy_initialize();
	if (error != 0)
		return error;
	acquired = mutex_trylock(&policy_control);
	if (!acquired)
		return EBUSY;

	if (atomic_load_acquire(&policy_shutdown) != 0) {
		mutex_unlock(&policy_control);
		return EBUSY;
	}

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (workers[index].unmount != NULL) {
			mutex_unlock(&policy_control);
			return EBUSY;
		}
	}

	atomic_store_release(&policy_shutdown, 1);

	/* Joins each worker, so that none writes beside the shutdown's own writes. */
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (workers[index].state != WB_LIVE)
			continue;
		error = worker_pause(&workers[index]);
		if (error != 0) {
			mutex_unlock(&policy_control);
			return error;
		}
	}

	mutex_unlock(&policy_control);

	/* Succeeded: no writer runs any more. */
	return 0;
}

/*
 * Tells the current thread, when it is a device's writer, that somebody waits
 * for its pass to end.
 *
 * The pass then leaves the rest to whoever waits, which writes it itself.
 * Reports 0 for any other thread.
 */
int
writeback_pass_ends(
	void)
{
	struct thread *thread;
	unsigned long irq;
	unsigned index;
	int ends;

	/* Without the policy, or without a thread, no writer runs. */
	if (atomic_load_acquire(&policy_initialized) != 2)
		return 0;
	thread = thread_current();
	if (thread == NULL)
		return 0;

	/* Looks the thread up among the writers, and looks at its state. */
	ends = 0;
	irq = spin_lock_irqsave(&policy_registry);

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (workers[index].thread != thread)
			continue;
		if (workers[index].state != WB_LIVE)
			ends = 1;
		break;
	}

	spin_unlock_irqrestore(&policy_registry, irq);

	/* Succeeded: reports whether the pass is waited for. */
	return ends;
}

/*
 * Restores a failed shutdown or retires clean policy owners before hardware stops.
 */
void
writeback_shutdown_finish(
	int committed)
{
	struct mount *mount;
	unsigned index;
	unsigned long irq;
	int stranded;
	int error;

	/*
	 * Only a successful begin owns the in-progress shutdown boundary.  It
	 * is looked at before the lock, which an unmount may hold for minutes
	 * when the begin found it held; only the caller's own begin sets it.
	 */
	if (atomic_load_acquire(&policy_initialized) != 2)
		return;
	if (atomic_load_acquire(&policy_shutdown) != 1)
		return;
	mutex_lock(&policy_control);

	if (!committed) {
		for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
			if (workers[index].state == WB_PAUSED)
				worker_restore(&workers[index]);
		}

		atomic_store_release(&policy_shutdown, 0);
		mutex_unlock(&policy_control);
		return;
	}

	/* Releases retained mount identities after the caller's final mount barriers. */
	for (index = 0; index < MOUNT_MAX; index++) {
		irq = spin_lock_irqsave(&policy_registry);
		mount = policies[index].mount;

		/* The writer of a volume the shutdown gave up may keep its dirty pages. */
		if (mount != NULL && shutdown_limit_gave_up(mount))
			policies[index].worker->gave_up = 1;
		policies[index].mount = NULL;
		policies[index].worker = NULL;
		spin_unlock_irqrestore(&policy_registry, irq);
		if (mount != NULL)
			mount_release(mount);
	}

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		irq = spin_lock_irqsave(&policy_registry);
		workers[index].state = WB_OFF;
		spin_unlock_irqrestore(&policy_registry, irq);

		/* Pages meant for a lost medium or a given-up volume keep their credits, and with them the owner, until the reset. */
		stranded = worker_stranded(&workers[index]);
		if (stranded)
			continue;

		/* A worker with nothing left gives its resources back. */
		error = worker_dispose(&workers[index]);
		if (error != 0) {
			irq = spin_lock_irqsave(&policy_registry);
			workers[index].last_error = error;
			workers[index].errors++;
			spin_unlock_irqrestore(&policy_registry, irq);
		}
	}

	atomic_store_release(&policy_shutdown, 2);

	mutex_unlock(&policy_control);
}

/*
 * Pauses a mount policy without committing its removal before filesystem checks.
 */
int
writeback_unmount_begin(
	struct mount *mount,
	struct writeback_unmount *token)
{
	return unmount_begin(mount, token, 0);
}

/* Pauses owners of an irrevocably lost medium without pretending to flush it. */
int
writeback_unmount_begin_revoked(
	struct mount *mount,
	struct writeback_unmount *token)
{
	return unmount_begin(mount, token, 1);
}

/* Caller retains mount/disk identity throughout this reversible boundary. */
static int
unmount_begin(
	struct mount *mount,
	struct writeback_unmount *token,
	int revoked)
{
	struct writeback_mount_policy *policy;
	struct writeback_worker *worker;
	int stopped;
	int error;

	/* Leaves an inactive token for mounts that have never enabled writeback. */
	if (mount == NULL || token == NULL || token->mount != NULL || token->worker != NULL)
		return EINVAL;
	if (revoked && (mount->m_disk == NULL || disk_media_status(mount->m_disk) == 0))
		return EINVAL;
	if (atomic_load_acquire(&policy_initialized) != 2)
		return 0;
	mutex_lock(&policy_control);

	if (atomic_load_acquire(&policy_shutdown) != 0) {
		mutex_unlock(&policy_control);
		return EBUSY;
	}

	policy = policy_find(mount);
	if (policy == NULL) {
		mutex_unlock(&policy_control);
		return 0;
	}

	worker = policy->worker;
	if (worker->unmount != NULL) {
		mutex_unlock(&policy_control);
		return EBUSY;
	}

	/* Joins existing owners while retaining the published policy reference. */
	error = worker_pause(worker);
	if (error != 0) {
		mutex_unlock(&policy_control);
		return error;
	}

	if (revoked) {
		/* No replacement of the retained media identity is allowed while paused. */
		error = mount->m_disk != NULL && disk_media_status(mount->m_disk) != 0 ? 0 : EINVAL;
	} else {
		stopped = 0;
		if (mount_stopped != NULL)
			stopped = mount_stopped(mount);

		/*
		 * A stopped volume has its pages taken only.  The policy's
		 * control lock is held here, and a sync that waits for a
		 * failing disk would keep every other mount waiting.
		 */
		if (stopped)
			error = vm_object_writeback_mount(mount, worker->memory.vaddr, WRITEBACK_TICKET_BYTES);
		else
			error = worker_sync_mount(mount, worker->memory.vaddr);
	}
	if (error != 0) {
		worker_restore(worker);
		mutex_unlock(&policy_control);
		return error;
	}

	/* Releases sleeping serialization before potentially recursive VFS teardown. */
	token->mount = mount;
	token->worker = worker;
	worker->unmount = token;

	mutex_unlock(&policy_control);

	return 0;
}

/*
 * Restores a refused unmount or retires its policy after successful filesystem checks.
 */
void
writeback_unmount_finish(
	struct writeback_unmount *token,
	int committed)
{
	struct writeback_mount_policy *policy;
	struct writeback_worker *worker;
	struct mount *mount;
	unsigned siblings;
	unsigned long irq;
	int error;

	/* Accepts the empty token used by ordinary through mounts. */
	if (token == NULL || token->mount == NULL)
		return;
	mutex_lock(&policy_control);

	worker = token->worker;
	mount = token->mount;
	policy = policy_find(mount);
	if (worker == NULL || worker->unmount != token || policy == NULL ||
	    policy->worker != worker)
		HAL_FATAL("writeback unmount lost policy");
	worker->unmount = NULL;
	kern_memset(token, 0, sizeof(*token));
	if (!committed) {
		worker_restore(worker);
		mutex_unlock(&policy_control);
		return;
	}

	/* Removes the retained mount before it can be destroyed by the namespace. */
	siblings = worker_siblings(policy);
	irq = spin_lock_irqsave(&policy_registry);

	policy->mount = NULL;
	policy->worker = NULL;
	if (siblings == 0)
		worker->state = WB_OFF;

	spin_unlock_irqrestore(&policy_registry, irq);

	mount_release(mount);
	if (siblings != 0) {
		worker_restore(worker);
	} else {
		/* Keeps failed clean resource releases charged and reusable without a mount. */
		error = worker_dispose(worker);
		if (error != 0) {
			irq = spin_lock_irqsave(&policy_registry);
			worker->last_error = error;
			worker->errors++;
			spin_unlock_irqrestore(&policy_registry, irq);
		}
	}

	mutex_unlock(&policy_control);
}

/*
 * Reports whether a filesystem owner may retain bounded checkpoint work.
 */
int
writeback_mount_active(struct mount *mount)
{
	struct writeback_mount_policy *policy;
	unsigned long irq;
	int active;

	if (mount == NULL || atomic_load_acquire(&policy_initialized) != 2)
		return 0;
	irq = spin_lock_irqsave(&policy_registry);

	policy = policy_find(mount);
	active = atomic_load_acquire(&policy_shutdown) == 0 &&
	    policy != NULL && policy->worker->state == WB_LIVE;

	spin_unlock_irqrestore(&policy_registry, irq);

	return active;
}

/* Reserves optional dirty ownership before the caller takes a content lease. */
int
writeback_mount_admit(
	struct mount *mount,
	struct writeback_ticket *ticket)
{
	struct writeback_mount_policy *policy;
	unsigned long irq;
	int error;

	/* Rejects incomplete caller-owned admission tokens. */
	if (mount == NULL || ticket == NULL)
		return EINVAL;

	/* Leaves through operation available while policy construction is incomplete. */
	if (atomic_load_acquire(&policy_initialized) != 2)
		return EAGAIN;
	irq = spin_lock_irqsave(&policy_registry);

	policy = policy_find(mount);
	if (atomic_load_acquire(&policy_shutdown) != 0 ||
	    policy == NULL || policy->worker->state != WB_LIVE) {
		spin_unlock_irqrestore(&policy_registry, irq);
		return EAGAIN;
	}

	/*
	 * Opens the ticket even when the limits cannot hold its reservation
	 * now: a write tops the ticket up for the pages it takes, waiting for
	 * room if it must, and a ticket without one only asks for write-back.
	 */
	error = ticket_open(&policy->worker->budget, ticket, 1);
	if (error != 0 || ticket->reserved == 0) {
		policy->worker->requested = 1;
		waitq_wake_all(&policy->worker->wake);
	}

	spin_unlock_irqrestore(&policy_registry, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Requests pressure work while a live ticket still pins its budget owner.
 */
void
writeback_pressure(
	struct writeback_budget *budget)
{
	struct writeback_budget snapshot;
	struct writeback_budget_stats totals;
	unsigned index;
	unsigned long irq;

	/*
	 * Leaves the writer asleep below the low water, so that small writes
	 * are written back by age rather than one by one.
	 */
	if (atomic_load_acquire(&policy_initialized) != 2 || budget == NULL)
		return;
	writeback_budget_snapshot(&totals);
	if (writeback_budget_read(budget, &snapshot) != 0)
		return;
	if (snapshot.dirty < totals.low && totals.dirty < totals.low)
		return;
	irq = spin_lock_irqsave(&policy_registry);

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (&workers[index].budget != budget || workers[index].state != WB_LIVE)
			continue;
		workers[index].requested = 1;
		waitq_wake_all(&workers[index].wake);
		break;
	}

	spin_unlock_irqrestore(&policy_registry, irq);
}

/*
 * Copies pointer-free observations without acquiring the sleeping control mutex.
 */
void
writeback_policy_snapshot(
	struct writeback_policy_stats *stats)
{
	unsigned index;
	unsigned long irq;

	/* Reports an empty policy before lazy initialization. */
	if (stats == NULL)
		return;
	kern_memset(stats, 0, sizeof(*stats));
	if (atomic_load_acquire(&policy_initialized) != 2)
		return;
	irq = spin_lock_irqsave(&policy_registry);

	for (index = 0; index < MOUNT_MAX; index++) {
		if (policies[index].mount != NULL)
			stats->mounts++;
	}

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		stats->memory_bytes += workers[index].memory.size;
		stats->passes += workers[index].passes;
		stats->errors += workers[index].errors;
		stats->busy += workers[index].busy;
		if (workers[index].leaf != NULL)
			stats->workers++;
		if (workers[index].last_error != 0)
			stats->last_error = workers[index].last_error;
	}

	spin_unlock_irqrestore(&policy_registry, irq);
}

/*
 * Reports policy names and physical counters without exposing kernel pointers.
 * The byte-buffer interface also supports an unaligned sysctl destination.
 */
void
writeback_policy_report(
	void *buffer)
{
	struct writeback_report_header header;
	struct writeback_mount_info entry;
	struct writeback_budget_stats totals;
	struct writeback_budget budget;
	struct writeback_worker *worker;
	unsigned index;
	unsigned long irq;
	char *output;

	/* Initializes every output byte, including unused records and ABI padding. */
	if (buffer == NULL)
		return;
	output = buffer;
	kern_memset(output, 0, sizeof(struct writeback_report));
	kern_memset(&header, 0, sizeof(header));
	header.version = WRITEBACK_REPORT_VERSION;
	writeback_budget_snapshot(&totals);
	header.high = totals.high;
	header.low = totals.low;
	header.device_high = totals.device_high;
	header.dirty = totals.dirty;
	header.reserved = totals.reserved;
	header.tickets = totals.tickets;
	header.refusals = totals.refusals;
	if (atomic_load_acquire(&policy_initialized) != 2) {
		kern_memcpy(output, &header, sizeof(header));
		return;
	}

	/* Copies stable policy identities while control cannot withdraw their owners. */
	irq = spin_lock_irqsave(&policy_registry);

	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		worker = &workers[index];
		header.memory_bytes += worker->memory.size;
		header.passes += worker->passes;
		header.errors += worker->errors;
		header.busy += worker->busy;
		if (worker->leaf != NULL)
			header.workers++;
		if (worker->last_error != 0)
			header.last_error = worker->last_error;
	}

	for (index = 0; index < MOUNT_MAX; index++) {
		if (policies[index].mount == NULL)
			continue;
		if (header.count == WRITEBACK_REPORT_MOUNTS)
			HAL_FATAL("writeback report capacity differs from mount table");
		worker = policies[index].worker;
		kern_memset(&entry, 0, sizeof(entry));
		kern_memcpy(entry.path, policies[index].mount->m_path, sizeof(entry.path));
		entry.path[sizeof(entry.path) - 1U] = '\0';
		if (worker->leaf != NULL) {
			kern_memcpy(entry.device, worker->leaf->d_name, sizeof(entry.device));
			entry.device[sizeof(entry.device) - 1U] = '\0';
		}

		if (writeback_budget_read(&worker->budget, &budget) == 0) {
			entry.device_dirty = budget.dirty;
			entry.device_reserved = budget.reserved;
			entry.device_tickets = budget.tickets;
		}

		entry.state = worker->state;
		kern_memcpy(output + offsetof(struct writeback_report, mounts) +
		    header.count * sizeof(entry), &entry, sizeof(entry));
		header.count++;
	}

	kern_memcpy(output, &header, sizeof(header));

	spin_unlock_irqrestore(&policy_registry, irq);
}

/* Tests whether one budget currently occupies a registration slot. */
static int
budget_registered(
	struct writeback_budget *budget)
{
	unsigned index;

	/* Treats a missing budget as unregistered. */
	if (budget == NULL)
		return 0;

	/* Searches the registration slots for this budget. */
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (budgets[index] == budget)
			return 1;
	}

	/* Reports a budget that no slot holds. */
	return 0;
}

/* Reads the limits that follow the current cache target. */
static void
budget_current_limits(
	struct writeback_budget_stats *stats)
{
	struct cache_memory_stats cache;

	/* Derives the limits from the cache target of this moment. */
	cache_memory_get_stats(&cache);
	writeback_budget_limits(
		cache.target_bytes,
		&stats->high,
		&stats->low,
		&stats->device_high);
}

/*
 * Reports whether both limits can hold more bytes on a budget; the caller
 * holds the accounting guard.
 */
static int
budget_room_locked(
	struct writeback_budget *budget,
	const struct writeback_budget_stats *limits,
	uint64_t bytes)
{
	uint64_t used;
	uint64_t device_used;

	/* Counts what is dirty or reserved, everywhere and on this device. */
	used = dirty_bytes + reserved_bytes;
	device_used = budget->dirty + budget->reserved;

	/* The global limit has to hold the bytes. */
	if (used > limits->high)
		return 0;
	if (bytes > limits->high - used)
		return 0;

	/* And so has the device's. */
	if (device_used > limits->device_high)
		return 0;
	if (bytes > limits->device_high - device_used)
		return 0;

	/* Both hold them. */
	return 1;
}

/*
 * Waits for a budget's device to have room for a number of dirty bytes.
 *
 * The caller holds no lock.  Reports 0 once the room is there, EAGAIN when
 * the budget stops taking reservations, ETIMEDOUT when no room appeared
 * within limit_ms, and the wait's error when a signal ended it.
 */
static int
budget_wait_room(
	struct writeback_budget *budget,
	uint64_t bytes,
	uint64_t limit_ms)
{
	struct writeback_budget_stats limits;
	struct writeback_worker *worker;
	unsigned long irq;
	uint64_t sequence;
	uint64_t deadline;
	uint64_t poll;
	bool enabled;
	int room;
	int quiescing;
	int error;

	/* Asks the device's writer for write-back, and waits a bounded time for the room. */
	deadline = clock_ticks() + kern_ms_to_ticks(limit_ms);
	error = 0;
	irq = spin_lock_irqsave(&policy_registry);

	worker = budget_worker_locked(budget);
	if (worker == NULL) {
		spin_unlock_irqrestore(&policy_registry, irq);
		return EAGAIN;
	}

	worker->requested = 1;
	waitq_wake_all(&worker->wake);

	for (;;) {
		/* Looks at the room, and at whether the budget still takes reservations. */
		budget_current_limits(&limits);
		enabled = budget_lock();
		room = budget_room_locked(budget, &limits, bytes);
		quiescing = budget->quiescing != 0;
		budget_unlock(enabled);

		/* Stops once there is room, the budget drains, or the time is up. */
		if (room) {
			error = 0;
			break;
		}
		if (quiescing || worker->state != WB_LIVE) {
			error = EAGAIN;
			break;
		}
		if (clock_ticks() >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		/*
		 * Sleeps until the writer ends a pass, looking again every
		 * poll, since the writer makes room page by page within one.
		 */
		sequence = waitq_sequence(&worker->wake);
		poll = clock_ticks() + kern_ms_to_ticks(WB_PAUSE_POLL_MS);
		error = waitq_sleep(&worker->wake, &policy_registry, sequence,
		    poll, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN && error != ETIMEDOUT)
			break;
		error = 0;
	}

	spin_unlock_irqrestore(&policy_registry, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the room is there. */
	return 0;
}

/*
 * Opens a ticket on a budget with the fixed reservation.
 *
 * A budget that is unregistered or draining refuses the ticket.  When the
 * limits cannot hold the reservation, the ticket is refused too, or, with
 * empty_on_refusal, opened without one (the refusal is still counted).
 */
static int
ticket_open(
	struct writeback_budget *budget,
	struct writeback_ticket *ticket,
	int empty_on_refusal)
{
	struct writeback_budget_stats limits;
	bool enabled;
	uint64_t reserve;

	/* Rejects a missing or already reserved ticket. */
	if (ticket == NULL)
		return EINVAL;
	if (ticket->budget != NULL)
		return EBUSY;
	kern_memset(ticket, 0, sizeof(*ticket));

	/* Refuses a budget that is unregistered or draining. */
	budget_current_limits(&limits);
	enabled = budget_lock();
	if (!budget_registered(budget) || budget->quiescing) {
		budget_unlock(enabled);
		return EAGAIN;
	}

	/* Takes the fixed reservation when both limits hold it, or none, or refuses. */
	reserve = WRITEBACK_TICKET_BYTES;
	if (!budget_room_locked(budget, &limits, reserve)) {
		budget->refusals++;
		refusals++;
		if (!empty_on_refusal) {
			budget_unlock(enabled);
			return EAGAIN;
		}

		reserve = 0;
	}

	/* Charges the reservation globally, per device, and to the ticket. */
	reserved_bytes += reserve;
	live_tickets++;
	budget->reserved += reserve;
	budget->tickets++;
	ticket->budget = budget;
	ticket->reserved = reserve;
	budget_unlock(enabled);

	/* Reports the opened ticket. */
	return 0;
}

/*
 * Finds the live worker that owns a budget, or none; the caller holds the
 * policy registry.
 */
static struct writeback_worker *
budget_worker_locked(
	struct writeback_budget *budget)
{
	unsigned index;

	/* Looks the budget up among the workers. */
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (&workers[index].budget != budget)
			continue;
		if (workers[index].state != WB_LIVE)
			return NULL;
		return &workers[index];
	}

	/* No worker owns it. */
	return NULL;
}

/* Guards the accounting without sleeping or entering another owner. */
static bool
budget_lock(
	void)
{
	bool enabled;

	/* Keeps completion-context writers from interrupting an owner of this guard. */
	enabled = hal_irq_disable();
	while (!atomic_try_acquire_zero(&budget_guard))
		hal_compiler_barrier();

	/* Reports the interrupt state the unlock has to restore. */
	return enabled;
}

/* Publishes the accounting before restoring the caller's interrupt state. */
static void
budget_unlock(
	bool enabled)
{
	/* Releases the guard, then restores interrupts only when they were enabled. */
	atomic_store_release(&budget_guard, 0);
	if (enabled)
		hal_irq_enable();
}

/* Initializes the bounded registry once without racing its sleeping primitives. */
static int
policy_initialize(void)
{
	unsigned expected;
	unsigned index;
	int error;

	/* Refuses a concurrent initializer instead of waiting on uninitialized locks. */
	if (atomic_load_acquire(&policy_initialized) == 2)
		return 0;
	expected = 0;
	if (!atomic_compare_exchange(&policy_initialized, &expected, 1))
		return EAGAIN;
	error = mutex_init(&policy_control, LOCK_RANK_WRITEBACK_CONTROL, "writeback control");
	if (error != 0) {
		atomic_store_release(&policy_initialized, 0);
		return error;
	}

	spin_init(&policy_registry, LOCK_RANK_WRITEBACK_REGISTRY, "writeback registry");
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++)
		waitq_init(&workers[index].wake, "writeback worker");
	atomic_store_release(&policy_initialized, 2);
	return 0;
}

/* Finds a stable policy while the registry guard or control mutex is held. */
static struct writeback_mount_policy *
policy_find(struct mount *mount)
{
	unsigned index;

	/* Searches the bounded mount table. */
	for (index = 0; index < MOUNT_MAX; index++) {
		if (policies[index].mount == mount)
			return &policies[index];
	}

	return NULL;
}

/* Allocates a private payload and control snapshot before starting its syncer. */
static int
worker_prepare(struct writeback_worker *worker)
{
	struct io_scratch memory;
	struct thread *thread;
	unsigned long irq;
	int error;

	/* Reuses resources retained after a retryable release failure. */
	if (!worker->attached) {
		error = writeback_budget_attach(&worker->budget, worker->leaf);
		if (error != 0)
			return error;
		worker->attached = 1;
	}

	if (worker->memory.size == 0) {
		kern_memset(&memory, 0, sizeof(memory));
		error = io_scratch_alloc(WB_MEMORY, &memory);
		if (error != HAL_OK || memory.vaddr == NULL || memory.size < WB_MEMORY) {
			if (memory.size != 0 && io_scratch_free(&memory) != HAL_OK)
				HAL_FATAL("writeback allocation rollback failed");
			return ENOMEM;
		}

		error = cache_memory_reserve(CACHE_MEMORY_WORKER, memory.size, 0);
		if (error != 0) {
			if (io_scratch_free(&memory) != HAL_OK)
				HAL_FATAL("writeback accounting rollback failed");
			return error;
		}

		cache_memory_commit(CACHE_MEMORY_WORKER, memory.size);
		kern_memset(memory.vaddr, 0, memory.size);
		irq = spin_lock_irqsave(&policy_registry);
		worker->memory = memory;
		worker->charged = 1;
		spin_unlock_irqrestore(&policy_registry, irq);
	}

	/* Starts at most one permanent reusable thread for this record. */
	if (!worker->started) {
		error = kthread_create(worker_run, worker, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0)
			return error;
		worker->started = 1;

		/* The thread finds its own record by this, from its first run on. */
		irq = spin_lock_irqsave(&policy_registry);

		worker->thread = thread;

		spin_unlock_irqrestore(&policy_registry, irq);

		thread_start(thread);
	}

	return 0;
}

/* Returns idle resources, preserving a failed HAL release as a retryable owner. */
static int
worker_dispose(struct writeback_worker *worker)
{
	struct io_scratch memory;
	struct disk *token;
	unsigned long irq;
	int error;

	/* The caller has stopped admission and waited for every active owner. */
	memory = worker->memory;
	if (memory.size != 0) {
		if (io_scratch_free(&memory) != HAL_OK)
			return EIO;
		if (worker->charged)
			cache_memory_release(CACHE_MEMORY_WORKER, worker->memory.size);
		irq = spin_lock_irqsave(&policy_registry);
		kern_memset(&worker->memory, 0, sizeof(worker->memory));
		worker->charged = 0;
		spin_unlock_irqrestore(&policy_registry, irq);
	}

	if (worker->attached) {
		error = writeback_budget_detach(&worker->budget);
		if (error != 0)
			HAL_FATAL("writeback disposal retained dirty owners");
		worker->attached = 0;
	}

	irq = spin_lock_irqsave(&policy_registry);

	token = worker->token;
	worker->leaf = NULL;
	worker->token = NULL;
	worker->state = WB_OFF;
	worker->requested = 0;

	spin_unlock_irqrestore(&policy_registry, irq);

	if (token != NULL)
		disk_cache_release(token);
	return 0;
}

/* Publishes an enabled mount only after all device resources are usable. */
static int
policy_enable(struct mount *mount)
{
	struct writeback_mount_policy *policy;
	struct writeback_worker *worker;
	struct disk *token;
	struct disk *leaf;
	unsigned index;
	unsigned long irq;
	int error;

	/* Restricts delayed data to a writable backend with an allocation proof. */
	if (mount->m_state != MOUNT_STATE_LIVE || mount->m_type == NULL ||
	    mount->m_type->writeback_range == NULL || mount->m_disk == NULL)
		return EOPNOTSUPP;
	if ((mount->m_flags & MOUNT_READ_ONLY) != 0)
		return EROFS;
	policy = policy_find(mount);
	if (policy != NULL)
		return policy->worker->unmount != NULL ? EBUSY : 0;
	policy = NULL;
	for (index = 0; index < MOUNT_MAX; index++) {
		if (policies[index].mount == NULL) {
			policy = &policies[index];
			break;
		}
	}

	if (policy == NULL)
		return ENOSPC;
	error = writeback_domain_acquire(mount->m_disk, &token, &leaf);
	if (error != 0)
		return error;

	/* Shares the physical worker, including across independent loop mounts. */
	worker = NULL;
	for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
		if (workers[index].leaf == leaf) {
			worker = &workers[index];
			break;
		}
	}

	if (worker == NULL) {
		for (index = 0; index < WRITEBACK_DEVICE_MAX; index++) {
			if (workers[index].leaf == NULL) {
				worker = &workers[index];
				break;
			}
		}

		if (worker == NULL) {
			disk_cache_release(token);
			return EAGAIN;
		}

		irq = spin_lock_irqsave(&policy_registry);
		worker->leaf = leaf;
		worker->token = token;
		spin_unlock_irqrestore(&policy_registry, irq);
	} else {
		disk_cache_release(token);
		if (worker->unmount != NULL)
			return EBUSY;
	}

	error = worker_prepare(worker);
	if (error != 0) {
		(void)worker_dispose(worker);
		irq = spin_lock_irqsave(&policy_registry);
		worker->last_error = error;
		worker->errors++;
		spin_unlock_irqrestore(&policy_registry, irq);
		return error;
	}

	/* Reopens any clean budget retained after a committed teardown release failure. */
	if (writeback_budget_quiesce(&worker->budget, 0) != 0)
		HAL_FATAL("writeback enable lost budget");

	/* Publishes the retained mount after worker construction succeeds. */
	mount_ref(mount);
	irq = spin_lock_irqsave(&policy_registry);

	policy->mount = mount;
	policy->worker = worker;
	worker->state = WB_LIVE;
	waitq_wake_all(&worker->wake);

	spin_unlock_irqrestore(&policy_registry, irq);

	return 0;
}

/* Reopens a paused physical budget after success or a retryable failure. */
static void
worker_restore(struct writeback_worker *worker)
{
	unsigned long irq;

	/* Restores budget admission before publishing a usable policy. */
	if (writeback_budget_quiesce(&worker->budget, 0) != 0)
		HAL_FATAL("writeback restore lost budget");
	irq = spin_lock_irqsave(&policy_registry);

	worker->state = WB_LIVE;
	waitq_wake_all(&worker->wake);

	spin_unlock_irqrestore(&policy_registry, irq);
}

/* Drains one target while preserving sibling policy and failed dirty ownership. */
static int
policy_disable(struct mount *mount)
{
	struct writeback_mount_policy *policy;
	struct writeback_worker *worker;
	struct writeback_budget snapshot;
	unsigned long irq;
	unsigned siblings;
	int error;

	/* Makes repeated disable idempotent. */
	policy = policy_find(mount);
	if (policy == NULL)
		return 0;
	worker = policy->worker;
	if (worker->unmount != NULL)
		return EBUSY;
	error = worker_pause(worker);
	if (error != 0)
		return error;
	error = worker_sync_mount(mount, worker->memory.vaddr);
	if (error != 0) {
		worker_restore(worker);
		return error;
	}

	/* Releases the final reserve before committing policy removal. */
	siblings = worker_siblings(policy);
	if (siblings == 0) {
		error = writeback_budget_read(&worker->budget, &snapshot);
		if (error != 0 || snapshot.dirty != 0) {
			worker_restore(worker);
			return error != 0 ? error : EBUSY;
		}

		error = worker_dispose(worker);
		if (error != 0) {
			worker_restore(worker);
			return error;
		}
	}

	irq = spin_lock_irqsave(&policy_registry);

	policy->mount = NULL;
	policy->worker = NULL;

	spin_unlock_irqrestore(&policy_registry, irq);

	mount_release(mount);
	if (siblings != 0)
		worker_restore(worker);
	return 0;
}

/* Performs bounded age/pressure passes above all lower BIO submission workers. */
static void
worker_run(void *argument)
{
	struct writeback_worker *worker;
	struct mount **snapshot;
	unsigned index;
	unsigned count;
	unsigned long irq;
	uint64_t deadline;
	uint64_t sequence;
	int error;
	int first_error;
	int ends;

	/* Keeps the static thread record reusable across successful off/on cycles. */
	worker = argument;
	deadline = clock_ticks() + WB_AGE;
	for (;;) {
		irq = spin_lock_irqsave(&policy_registry);
		while (worker->state != WB_LIVE ||
		    (!worker->requested && clock_ticks() < deadline)) {
			sequence = waitq_sequence(&worker->wake);
			(void)waitq_sleep(&worker->wake, &policy_registry, sequence,
			    worker->state == WB_LIVE ? deadline : 0, 0);
		}

		worker->requested = 0;
		worker->busy = 1;
		snapshot = (struct mount **)((char *)worker->memory.vaddr + WRITEBACK_TICKET_BYTES);
		count = 0;
		for (index = 0; index < MOUNT_MAX; index++) {
			if (policies[index].mount == NULL || policies[index].worker != worker)
				continue;
			snapshot[count] = policies[index].mount;
			mount_ref(snapshot[count++]);
		}

		spin_unlock_irqrestore(&policy_registry, irq);

		/*
		 * Drains independent mounts with scratch that cannot be borrowed
		 * recursively.  A pass somebody waits for leaves the mounts it has
		 * not reached, and a mount cut short is not a failure of this writer.
		 */
		first_error = 0;
		for (index = 0; index < count; index++) {
			ends = writeback_pass_ends();
			error = EAGAIN;
			if (!ends)
				error = worker_sync_mount(snapshot[index], worker->memory.vaddr);
			if (error != 0 && error != EAGAIN && first_error == 0)
				first_error = error;

			/* A volume that stopped, in this pass or since the last, is told of. */
			if (mount_tell_stopped != NULL)
				mount_tell_stopped(snapshot[index]);
			mount_release(snapshot[index]);
		}

		irq = spin_lock_irqsave(&policy_registry);
		worker->passes++;
		if (first_error != 0) {
			worker->errors++;
			worker->last_error = first_error;
		}

		worker->busy = 0;
		deadline = clock_ticks() + WB_AGE;
		waitq_wake_all(&worker->wake);
		spin_unlock_irqrestore(&policy_registry, irq);
	}
}

/* Drains background data without consuming a public mount error observer. */
static int
worker_sync_mount(
	struct mount *mount,
	void *scratch)
{
	int error;
	int pages_error;
	int stopped;

	/* Keeps dirty generations and their writer on a failed VM persistence attempt. */
	pages_error = vm_object_writeback_mount(mount, scratch, WRITEBACK_TICKET_BYTES);

	/* A pass that was cut short, and a volume that stopped, go no further. */
	if (pages_error == EAGAIN)
		return pages_error;
	stopped = 0;
	if (pages_error != 0 && mount_stopped != NULL)
		stopped = mount_stopped(mount);
	if (stopped)
		return pages_error;

	/*
	 * Flushes backend metadata without certifying unrelated concurrent VM
	 * writes.  One file whose pages cannot be written does not keep the
	 * metadata of the others from the disk.
	 */
	error = mount_sync_backend(mount);

	/* Reports the first failure. */
	if (pages_error != 0)
		return pages_error;
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Closes admission and joins every ticket and active pass before borrowing scratch. */
static int
worker_pause(struct writeback_worker *worker)
{
	struct writeback_budget snapshot;
	uint64_t sequence;
	uint64_t deadline;
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&policy_registry);

	worker->state = WB_PAUSED;

	spin_unlock_irqrestore(&policy_registry, irq);

	error = writeback_budget_quiesce(&worker->budget, 1);
	if (error != 0)
		HAL_FATAL("writeback pause lost budget");

	/* Waits without holding a file/content lease; a signal restores the old policy. */
	irq = spin_lock_irqsave(&policy_registry);

	for (;;) {
		error = writeback_budget_read(&worker->budget, &snapshot);
		if (error != 0)
			HAL_FATAL("writeback wait lost budget");
		if (!worker->busy && snapshot.tickets == 0)
			break;
		sequence = waitq_sequence(&worker->wake);
		deadline = clock_ticks() + kern_ms_to_ticks(WB_PAUSE_POLL_MS);
		error = waitq_sleep(&worker->wake, &policy_registry, sequence,
		    deadline, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN && error != ETIMEDOUT) {
			spin_unlock_irqrestore(&policy_registry, irq);
			worker_restore(worker);
			return error;
		}
	}

	spin_unlock_irqrestore(&policy_registry, irq);

	return 0;
}

/* Tests whether a worker still holds dirty pages of a lost medium or a given-up volume. */
static int
worker_stranded(
	struct writeback_worker *worker)
{
	struct writeback_budget snapshot;
	int media_error;
	int error;

	/* A worker that never served a device holds nothing. */
	if (worker->leaf == NULL)
		return 0;

	/* Only a lost medium or a given-up volume leaves dirty pages behind a drain that passed. */
	media_error = disk_media_status(worker->leaf);
	if (media_error == 0 && !worker->gave_up)
		return 0;

	/* A worker without a budget holds none. */
	error = writeback_budget_read(&worker->budget, &snapshot);
	if (error != 0)
		return 0;

	/* An empty budget holds none either. */
	if (snapshot.dirty == 0)
		return 0;

	/* Succeeded: the pages are still there. */
	return 1;
}

/* Counts other policies sharing the selected physical worker under control serialization. */
static unsigned
worker_siblings(struct writeback_mount_policy *policy)
{
	unsigned index;
	unsigned count;

	/* Retains sibling policy resources during a single-mount operation. */
	count = 0;
	for (index = 0; index < MOUNT_MAX; index++) {
		if (policies[index].mount != NULL && &policies[index] != policy &&
		    policies[index].worker == policy->worker)
			count++;
	}

	return count;
}
