/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Interrupt registration and control for drivers.
 *
 * Each call forwards to the HAL. The acknowledgement token is passed
 * through unchanged; kern_irq_ack_t and hal_irq_ack_t have the same
 * representation, so a driver can hold one without naming a HAL type.
 *
 * A driver's handler does not go to the HAL as it is: the HAL gets the
 * kernel's trampoline, which counts the CPU's interrupt depth around the
 * handler.  The same depth is counted by the
 * timer and notification entries of the clock.
 */

#include <stddef.h>
#include <uapi/errno.h>
#include <uapi/system.h>
#include <hal/hal.h>

#include "kern/atomic.h"
#include "kern/clock.h"
#include "kern/irq.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/lock.h"

/*
 * Reports an errno for one HAL status.
 */
static int
irq_error(
	int status)
{
	/* Maps the statuses the interrupt paths can report. */
	switch (status) {
	case HAL_OK:
		return 0;
	case HAL_ERR_INVALID:
		return EINVAL;
	case HAL_ERR_BUSY:
		return EBUSY;
	case HAL_ERR_NOMEM:
		return ENOMEM;
	case HAL_ERR_UNSUPPORTED:
		return ENOTSUP;
	case HAL_ERR_STATE:
		return EBUSY;
	default:
		return EIO;
	}
}

/*
 * The interrupt depth of each CPU: how many handlers (and timer and
 * notification entries) the CPU is inside.  Only the CPU itself changes its
 * number, in interrupt context, where nesting is last in, first out; the
 * other readers are the CPU's own code and the statistics.
 */
static volatile unsigned irq_depth[HAL_CPU_MAX];

/* How often a switch was made at a depth other than 0. */
static volatile unsigned irq_depth_switch_count;
static volatile unsigned irq_depth_switch_logged;
static volatile unsigned irq_depth_switch_pending;
static volatile unsigned irq_depth_switch_depth;

/*
 * One registration of a driver handler, as the trampoline runs it.
 *
 * The record is what the HAL is given as the handler's argument.  It is
 * never freed once it was handed to hal_irq_register() or
 * hal_irq_attach_msi() and then removed with hal_irq_unregister(): that call
 * does not promise that a handler already running on another CPU has
 * ended, and the trampoline reads the record while it runs.  An ended
 * registration only clears valid, and a later registration of the same
 * (irq, handler, argument) uses the record again.  Only the removal of a
 * message-signalled handler through kern_irq_detach_msi_sync(), which
 * waits for the handler's end, frees its record.
 *
 * handler and argument never change after the record is made, so a
 * trampoline that runs while the record is reused reads the same values.
 */
struct irq_record {
	struct irq_record *next;
	int irq;
	kern_irq_handler_t handler;
	void *argument;
	volatile unsigned valid;

	/*
	 * Set while kern_irq_unregister_msi() is taking the registrations of
	 * a vector away, so that a registration that gets the vector's number
	 * again meanwhile is not taken with them.
	 */
	volatile unsigned retiring;

	/*
	 * Set, under the table's lock, while one kern_irq_register(),
	 * kern_irq_unregister() or kern_irq_attach_msi() of the record is
	 * between its change of valid and the end of its HAL call.  Another
	 * of those calls, and kern_irq_detach_msi_sync(), for the same record
	 * is refused with EBUSY meanwhile, and kern_irq_register_msi() does
	 * not take the record.
	 */
	unsigned busy;

	/*
	 * Nonzero on the one active registration for a shared line that adds
	 * to count on delivery, so shared lines count arrivals rather than
	 * handler runs.  All fields below count are written and read only
	 * under irq_table_lock; the trampoline touches only valid, primary,
	 * count, handler, and argument.
	 */
	volatile unsigned primary;
	volatile uint64_t count;
	unsigned kind;
	unsigned vector;
	char device[32];
	char name[32];
};

/*
 * Per-IRQ line attributes and pre-attached MSI metadata kept by number.
 *
 * Mode and wake calls may happen before or after a handler is registered,
 * and shared handlers on the same line share one mode and wake state, so
 * keeping them per IRQ number avoids ordering restrictions and duplicate
 * copies.  Entries are allocated only when mode, wake, or alloc_msi sets
 * state for a number.
 */
struct irq_line_state {
	struct irq_line_state *next;
	int irq;
	unsigned has_mode;
	unsigned trigger;
	unsigned polarity;
	unsigned wake;
	unsigned alloc_msi;
	char alloc_device[32];
};

/* Sort key used to select one row of the interrupt table without sorting an array. */
struct irq_table_key {
	uint32_t kind;
	int32_t irq;
	uint32_t vector;
	int32_t parent_irq;
	uintptr_t tie;
};

/* The records, by interrupt number. */
#define IRQ_BUCKETS		64U

/* Maximum number of rows reported by the interrupt table inspection call. */
#define IRQ_TABLE_ENTRY_LIMIT	4096U

/* The number of records after which one line is written to the log. */
#define IRQ_RECORDS_NOTICE	4096U

static struct spinlock irq_table_lock = {
	{ 0 }, LOCK_RANK_IRQ_TABLE, "irq table", 0, 0
};
static struct irq_record *irq_buckets[IRQ_BUCKETS];
static struct irq_line_state *irq_line_buckets[IRQ_BUCKETS];
static struct kern_irq_source *irq_sources;
static uint32_t irq_generation;
static unsigned irq_record_count;
static unsigned irq_record_noticed;

static void irq_zero_bytes(void *buffer, size_t size);
static void irq_copy_text(char *dst, size_t dst_size, const char *src);
static void irq_sanitize_text(char *buffer, size_t size);
static void irq_append_name(char *dst, size_t dst_size, const char *src, size_t *offset);
static struct irq_line_state *irq_line_find_locked(int irq);
static struct irq_line_state *irq_line_ensure(int irq);
static int irq_record_has_primary_locked(int irq, const struct irq_record *exclude);
static void irq_record_reset_locked(struct irq_record *record, int irq, unsigned kind, const char *device);
static void irq_record_retire_locked(int irq, struct irq_record *record);
static int irq_record_acquire(int irq, kern_irq_handler_t handler, void *argument, struct irq_record **result, unsigned *was_valid, int *created);
static int irq_is_first_line_in_bucket(unsigned bucket, const struct irq_record *target);
static int irq_key_less(const struct irq_table_key *left, const struct irq_table_key *right);
static void irq_fill_line_row_locked(unsigned bucket, int irq, struct system_interrupt_info *output);
static void irq_fill_record_row_locked(const struct irq_record *record, struct system_interrupt_info *output);
static void irq_fill_source_row_locked(const struct kern_irq_source *source, struct system_interrupt_info *output);

/*
 * Zeroes a caller-supplied buffer byte by byte.
 */
static void
irq_zero_bytes(
	void *buffer,
	size_t size)
{
	unsigned char *bytes;
	size_t index;

	bytes = buffer;

	/* Clears every byte so padding and unused tails stay zero. */
	for (index = 0U; index < size; index++)
		bytes[index] = 0U;
}

/*
 * Copies a C string into a fixed buffer, truncating and zero-padding the tail.
 */
static void
irq_copy_text(
	char *dst,
	size_t dst_size,
	const char *src)
{
	size_t index;

	/* Clears the destination first so trailing bytes are always zero. */
	irq_zero_bytes(dst, dst_size);
	if (src == NULL || dst_size == 0U)
		return;

	/* Copies up to the room before the terminating NUL. */
	for (index = 0U; index + 1U < dst_size && src[index] != '\0'; index++)
		dst[index] = src[index];
}

/*
 * Ensures a fixed buffer is NUL-terminated with zeroed trailing bytes.
 */
static void
irq_sanitize_text(
	char *buffer,
	size_t size)
{
	size_t index;

	if (size == 0U)
		return;

	/* Finds the first NUL within the allowed payload length. */
	for (index = 0U; index + 1U < size && buffer[index] != '\0'; index++)
		;

	/* Terminates and clears every byte past the end of the string. */
	for (; index < size; index++)
		buffer[index] = '\0';
}

/*
 * Appends a comma-separated name to a fixed buffer, truncating at the limit.
 */
static void
irq_append_name(
	char *dst,
	size_t dst_size,
	const char *src,
	size_t *offset)
{
	size_t pos;
	size_t index;

	if (src == NULL || src[0] == '\0' || dst_size == 0U)
		return;

	pos = *offset;
	if (pos + 1U >= dst_size)
		return;

	/* Inserts a comma before any name after the first. */
	if (pos > 0U) {
		dst[pos] = ',';
		pos++;
	}

	/* Appends as many bytes as fit before the terminating NUL. */
	for (index = 0U; pos + 1U < dst_size && src[index] != '\0'; index++) {
		dst[pos] = src[index];
		pos++;
	}
	dst[pos] = '\0';
	*offset = pos;
}

/*
 * Names the bucket of an interrupt number.
 */
static unsigned
irq_bucket(
	int irq)
{
	/* A negative number (a record not yet placed) has a bucket too. */
	return (unsigned)irq % IRQ_BUCKETS;
}

/*
 * Links a record into the bucket of its interrupt number, which the caller
 * holds the table lock for.
 */
static void
irq_record_link_locked(
	struct irq_record *record)
{
	unsigned bucket;

	/* Puts it at the head of its bucket. */
	bucket = irq_bucket(record->irq);
	record->next = irq_buckets[bucket];
	irq_buckets[bucket] = record;
}

/*
 * Unlinks a record from its bucket, which the caller holds the table lock
 * for.
 */
static void
irq_record_unlink_locked(
	struct irq_record *record)
{
	struct irq_record **link;

	/* Walks the bucket to the pointer that names the record. */
	link = &irq_buckets[irq_bucket(record->irq)];
	while (*link != NULL && *link != record)
		link = &(*link)->next;
	if (*link == record)
		*link = record->next;
	record->next = NULL;
}

/*
 * Finds the record of one registration, which the caller holds the table
 * lock for.
 */
static struct irq_record *
irq_record_find_locked(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;

	/* The registration is named by the interrupt, the handler and its argument. */
	record = irq_buckets[irq_bucket(irq)];
	while (record != NULL) {
		if (record->irq == irq && record->handler == handler &&
		    record->argument == argument)
			return record;
		record = record->next;
	}
	return NULL;
}

/*
 * Takes a record of a removed registration out of the table, wherever its
 * interrupt number was, for a registration that does not know its number
 * yet.  The caller holds the table lock.
 */
static struct irq_record *
irq_record_take_idle_locked(
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned bucket;

	/* An invalid record with the same handler and argument will do. */
	for (bucket = 0; bucket < IRQ_BUCKETS; bucket++) {
		record = irq_buckets[bucket];
		while (record != NULL) {
			if (record->handler == handler &&
			    record->argument == argument &&
			    record->busy == 0U &&
			    atomic_raw_load_acquire(&record->retiring) == 0U &&
			    atomic_raw_load_acquire(&record->valid) == 0U) {
				irq_record_unlink_locked(record);
				return record;
			}
			record = record->next;
		}
	}
	return NULL;
}

/*
 * Finds the per-IRQ metadata entry for irq; the caller holds irq_table_lock.
 */
static struct irq_line_state *
irq_line_find_locked(
	int irq)
{
	struct irq_line_state *line;

	/* Walks the bucket for this interrupt number. */
	for (line = irq_line_buckets[irq_bucket(irq)]; line != NULL;
	     line = line->next) {
		if (line->irq == irq)
			return line;
	}

	/* No metadata has been recorded for this interrupt number yet. */
	return NULL;
}

/*
 * Finds or allocates the per-IRQ metadata entry for irq (lock not held).
 */
static struct irq_line_state *
irq_line_ensure(
	int irq)
{
	struct irq_line_state *line;
	struct irq_line_state *fresh;
	unsigned long flags;
	unsigned bucket;

	/* Checks the common case where the entry already exists. */
	flags = spin_lock_irqsave(&irq_table_lock);
	line = irq_line_find_locked(irq);
	spin_unlock_irqrestore(&irq_table_lock, flags);
	if (line != NULL)
		return line;

	/* Allocates outside the lock so no allocator runs under the spinlock. */
	fresh = kern_malloc(sizeof(*fresh));
	if (fresh == NULL)
		return NULL;
	irq_zero_bytes(fresh, sizeof(*fresh));
	fresh->irq = irq;

	/* Inserts it unless a concurrent caller created one meanwhile. */
	bucket = irq_bucket(irq);
	flags = spin_lock_irqsave(&irq_table_lock);
	line = irq_line_find_locked(irq);
	if (line == NULL) {
		fresh->next = irq_line_buckets[bucket];
		irq_line_buckets[bucket] = fresh;
		line = fresh;
		fresh = NULL;
	}
	spin_unlock_irqrestore(&irq_table_lock, flags);
	if (fresh != NULL)
		kern_free(fresh);

	/* Succeeded: returns the published entry. */
	return line;
}

/*
 * Reports whether another active record on irq is already the line's counter.
 */
static int
irq_record_has_primary_locked(
	int irq,
	const struct irq_record *exclude)
{
	struct irq_record *record;

	/* Scans the bucket of irq for an active primary record. */
	for (record = irq_buckets[irq_bucket(irq)]; record != NULL;
	     record = record->next) {
		if (record != exclude && record->irq == irq &&
		    atomic_raw_load_acquire(&record->valid) != 0U &&
		    atomic_raw_load_relaxed(&record->primary) != 0U)
			return 1;
	}

	/* No other active record currently counts deliveries for irq. */
	return 0;
}

/*
 * Resets a record's table fields before a new or reused registration begins.
 */
static void
irq_record_reset_locked(
	struct irq_record *record,
	int irq,
	unsigned kind,
	const char *device)
{
	struct irq_line_state *line;

	/* Clears delivery count and descriptive metadata for reuse. */
	atomic_u64_store_release(&record->count, 0ULL);
	record->kind = kind;
	record->vector = 0U;
	irq_zero_bytes(record->device, sizeof(record->device));
	irq_zero_bytes(record->name, sizeof(record->name));
	if (device != NULL) {
		irq_copy_text(record->device, sizeof(record->device), device);
	} else if (kind == KERN_SYSTEM_INTERRUPT_MESSAGE) {
		line = irq_line_find_locked(irq);
		if (line != NULL && line->alloc_msi != 0U)
			irq_copy_text(record->device, sizeof(record->device),
				      line->alloc_device);
	}

	/* Only one active LINE registration per IRQ increments count on arrival. */
	if (kind == KERN_SYSTEM_INTERRUPT_LINE &&
	    irq_record_has_primary_locked(irq, record))
		atomic_raw_store_relaxed(&record->primary, 0U);
	else
		atomic_raw_store_relaxed(&record->primary, 1U);
}

/*
 * Retires a record that was just unregistered and hands off primary counting
 * if another active LINE registration still shares the same IRQ number.
 */
static void
irq_record_retire_locked(
	int irq,
	struct irq_record *record)
{
	struct irq_record *other;
	uint64_t transferred;

	irq_generation++;

	/* Non-primary records hold no shared total to hand off. */
	if (atomic_raw_load_relaxed(&record->primary) == 0U)
		return;
	atomic_raw_store_relaxed(&record->primary, 0U);
	if (record->kind != KERN_SYSTEM_INTERRUPT_LINE)
		return;

	/* Looks for a surviving active LINE registration sharing irq. */
	for (other = irq_buckets[irq_bucket(irq)]; other != NULL;
	     other = other->next) {
		if (other != record && other->irq == irq &&
		    other->kind == KERN_SYSTEM_INTERRUPT_LINE &&
		    atomic_raw_load_acquire(&other->valid) != 0U)
			break;
	}
	if (other == NULL)
		return;

	/* Moves the accumulated deliveries to the surviving primary record. */
	transferred = atomic_u64_load_acquire(&record->count);
	atomic_u64_store_release(&record->count, 0ULL);
	if (transferred != 0ULL)
		(void)atomic_u64_fetch_add_relaxed(&other->count, transferred);
	atomic_raw_store_relaxed(&other->primary, 1U);
}

/*
 * Makes a new record, not yet in the table.  Returns NULL when memory is
 * short.
 */
static struct irq_record *
irq_record_make(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned long flags;

	/* Takes the memory before the lock, so no allocator runs inside it. */
	record = kern_malloc(sizeof(*record));
	if (record == NULL)
		return NULL;
	record->next = NULL;
	record->irq = irq;
	record->handler = handler;
	record->argument = argument;
	record->valid = 0;
	record->retiring = 0;
	record->busy = 0;
	record->primary = 0;
	record->count = 0ULL;
	record->kind = 0U;
	record->vector = 0U;
	irq_zero_bytes(record->device, sizeof(record->device));
	irq_zero_bytes(record->name, sizeof(record->name));

	/* Counts it, and writes one line when the count gets large. */
	flags = spin_lock_irqsave(&irq_table_lock);
	irq_record_count++;
	spin_unlock_irqrestore(&irq_table_lock, flags);
	if (irq_record_count > IRQ_RECORDS_NOTICE &&
	    atomic_raw_fetch_add_relaxed(&irq_record_noticed, 1U) == 0U)
		kern_logf("irq: %u trampoline records\n", irq_record_count);
	return record;
}

/*
 * Finds the record for a registration, using the one a removed registration
 * of the same (irq, handler, argument) left, or makes one; marks it valid
 * and busy.  *was_valid tells whether it already was valid, which only a
 * driver that registers the same thing twice causes, and *created whether
 * the record is a new one.  Returns 0, ENOMEM when memory is short, or
 * EBUSY while another call for the same record has not finished.
 */
static int
irq_record_acquire(
	int irq,
	kern_irq_handler_t handler,
	void *argument,
	struct irq_record **result,
	unsigned *was_valid,
	int *created)
{
	struct irq_record *record;
	struct irq_record *fresh;
	struct irq_line_state *line;
	unsigned long flags;
	unsigned previously_valid;
	unsigned kind;
	int error;

	/* Looks for the registration's record, and makes one when there is none. */
	fresh = NULL;
	*created = 0;
	for (;;) {
		flags = spin_lock_irqsave(&irq_table_lock);
		record = irq_record_find_locked(irq, handler, argument);
		if (record == NULL && fresh != NULL) {
			record = fresh;
			fresh = NULL;
			irq_record_link_locked(record);
			*created = 1;
		}
		if (record != NULL) {
			error = EBUSY;
			if (record->busy == 0U) {
				record->busy = 1U;
				previously_valid =
				    atomic_raw_load_acquire(&record->valid);
				if (previously_valid == 0U) {
					kind = KERN_SYSTEM_INTERRUPT_LINE;
					line = irq_line_find_locked(irq);
					if (line != NULL &&
					    line->alloc_msi != 0U)
						kind =
						    KERN_SYSTEM_INTERRUPT_MESSAGE;
					irq_record_reset_locked(record, irq,
								kind, NULL);
				}
				*was_valid = previously_valid;
				atomic_raw_store_release(&record->valid, 1U);
				*result = record;
				error = 0;
			}
			spin_unlock_irqrestore(&irq_table_lock, flags);
			if (fresh != NULL) {
				/* Another thread made it meanwhile. */
				kern_free(fresh);
				flags = spin_lock_irqsave(&irq_table_lock);
				irq_record_count--;
				spin_unlock_irqrestore(&irq_table_lock, flags);
			}

			/* Reports a concurrent call on the same record. */
			if (error != 0)
				return error;

			/* Succeeded: the record is valid and marked busy. */
			return 0;
		}
		spin_unlock_irqrestore(&irq_table_lock, flags);
		fresh = irq_record_make(irq, handler, argument);
		if (fresh == NULL)
			return ENOMEM;
	}
}

/*
 * Gives back a record the HAL never held, which the caller made (the
 * table's lock is not held).  The record is in the table when linked is
 * not 0.
 */
static void
irq_record_discard(
	struct irq_record *record,
	int linked)
{
	unsigned long flags;

	/* Takes it out of the table and the count, then frees it. */
	flags = spin_lock_irqsave(&irq_table_lock);
	if (linked)
		irq_record_unlink_locked(record);
	irq_record_count--;
	spin_unlock_irqrestore(&irq_table_lock, flags);
	kern_free(record);
}

/*
 * Ends the call that irq_record_acquire() began, with the HAL's status.  A
 * record this call made that the HAL refused is given back; otherwise a
 * refusal puts valid back as it was, and the record is no longer busy.
 */
static void
irq_record_finish(
	struct irq_record *record,
	int status,
	unsigned was_valid,
	int created)
{
	unsigned long flags;

	/* The HAL never held a record this call made; nobody else has touched it. */
	if (status != HAL_OK && created) {
		irq_record_discard(record, 1);
		return;
	}

	/* Puts valid back when the HAL refused, and lets the next call in. */
	flags = spin_lock_irqsave(&irq_table_lock);
	if (status != HAL_OK) {
		atomic_raw_store_release(&record->valid, was_valid);
		if (was_valid == 0U)
			atomic_raw_store_relaxed(&record->primary, 0U);
	} else if (was_valid == 0U) {
		irq_generation++;
	}
	record->busy = 0U;
	spin_unlock_irqrestore(&irq_table_lock, flags);
}

/*
 * Runs a driver's handler, counting the depth around it.
 *
 * The HAL calls this for every interrupt a driver registered.  A record whose
 * registration ended is not run, but the interrupt is still ended at the
 * controller: the handler would have done that.
 */
static void
irq_trampoline(
	int irq,
	hal_irq_ack_t acknowledge,
	void *argument)
{
	struct irq_record *record;

	/* Counts the handler in. */
	record = argument;
	kern_irq_enter();

	/* Counts a live primary registration before running its handler. */
	if (atomic_raw_load_acquire(&record->valid) != 0U &&
	    atomic_raw_load_relaxed(&record->primary) != 0U)
		(void)atomic_u64_fetch_add_relaxed(&record->count, 1ULL);

	/* A removed registration is not run, only ended. */
	if (atomic_raw_load_acquire(&record->valid) != 0U)
		record->handler(irq, (kern_irq_ack_t)acknowledge,
				record->argument);
	else
		hal_irq_send_eoi(acknowledge);

	/* Counts the handler out. */
	kern_irq_exit();
}

/*
 * Counts one more handler on this CPU.
 */
void
kern_irq_enter(void)
{
	/* Only this CPU writes its number. */
	(void)atomic_raw_fetch_add_relaxed(&irq_depth[hal_cpu_current()], 1U);
}

/*
 * Counts one handler out on this CPU.
 */
void
kern_irq_exit(void)
{
	hal_cpu_id_t cpu;

	/* An exit without an enter is a mistake: a debug build stops. */
	cpu = hal_cpu_current();
	if (atomic_raw_load_relaxed(&irq_depth[cpu]) == 0U) {
#ifdef CONFIG_VM_COMMIT_VERIFY
		HAL_FATAL("interrupt depth below zero");
#endif
		return;
	}
	if (atomic_raw_fetch_add_relaxed(&irq_depth[cpu], (unsigned)-1) == 1U &&
	    atomic_raw_load_relaxed(&irq_depth_switch_pending) != 0U &&
	    atomic_raw_fetch_add_relaxed(&irq_depth_switch_pending,
					 (unsigned)-1) == 1U)
		kern_logf("irq: thread switch at interrupt depth %u\n",
			  irq_depth_switch_depth);
}

/*
 * Reports whether the CPU the caller runs on is inside an interrupt.
 */
bool
kern_in_interrupt(void)
{
	unsigned depth;
	bool enabled;

	/*
	 * Holds the CPU still: a thread at depth 0 that moved to another CPU
	 * in the middle of the read would read that CPU's depth.
	 */
	enabled = hal_irq_disable();
	depth = atomic_raw_load_relaxed(&irq_depth[hal_cpu_current()]);
	if (enabled)
		hal_irq_enable();

	/* Inside an interrupt when the depth is not 0. */
	return depth != 0U;
}

/*
 * Takes the depth off the CPU for a thread switch.
 */
unsigned
kern_irq_depth_park(void)
{
	hal_cpu_id_t cpu;
	unsigned depth;

	/* The depth of this CPU, with interrupts off. */
	cpu = hal_cpu_current();
	depth = atomic_raw_load_relaxed(&irq_depth[cpu]);
	if (depth == 0U)
		return 0U;

	/* A thread switch inside an interrupt: a handler slept or yielded. */
#ifdef CONFIG_VM_COMMIT_VERIFY
	HAL_FATAL("thread switch inside an interrupt");
#endif

	/*
	 * The depth goes with the thread that leaves, so the CPU does not stay
	 * "inside an interrupt" for every thread that runs on it next.
	 */
	atomic_raw_store_relaxed(&irq_depth[cpu], 0U);
	(void)atomic_raw_fetch_add_relaxed(&irq_depth_switch_count, 1U);
	return depth;
}

/*
 * Gives a thread's depth back to the CPU it runs on again.
 */
void
kern_irq_depth_unpark(
	unsigned depth)
{
	/* Nothing to give back at depth 0. */
	if (depth == 0U)
		return;

	/* The handler that was left goes on and counts itself out. */
	(void)atomic_raw_fetch_add_relaxed(
	    &irq_depth[hal_cpu_current()], depth);

	/*
	 * Asks for one line in the log, for the first time only.  It is
	 * written when the handler that was left counts itself out, not here:
	 * the thread has not yet finished the switch, and the log may take
	 * locks.
	 */
	if (atomic_raw_fetch_add_relaxed(&irq_depth_switch_logged, 1U) == 0U) {
		irq_depth_switch_depth = depth;
		atomic_raw_store_release(&irq_depth_switch_pending, 1U);
	}
}

/*
 * Reports how often a switch was made at a depth other than 0.
 */
unsigned
kern_irq_depth_switches(void)
{
	return atomic_raw_load_relaxed(&irq_depth_switch_count);
}

/*
 * Reports how many trampoline records there are.
 */
unsigned
kern_irq_trampoline_records(void)
{
	return irq_record_count;
}

/*
 * Installs a handler for one numbered interrupt.
 */
int
kern_irq_register(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned was_valid;
	int created;
	int status;
	int error;

	/* A line without a handler is a mistake the HAL used to refuse. */
	if (handler == NULL)
		return EINVAL;

	/* The HAL runs the trampoline, with the record as its argument. */
	error = irq_record_acquire(irq, handler, argument, &record, &was_valid,
				   &created);
	if (error != 0)
		return error;
	status = hal_irq_register(irq, irq_trampoline, record);
	irq_record_finish(record, status, was_valid, created);
	if (status != HAL_OK)
		return irq_error(status);

	/* Succeeded: the trampoline is installed for this line. */
	return 0;
}

/*
 * Removes the handler registered for one numbered interrupt.
 */
int
kern_irq_unregister(
	int irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned long flags;
	unsigned was_valid;
	int status;

	/*
	 * Removal must name the registration it owns.  The registration ends
	 * before the HAL is asked; if the HAL refuses, it stands.  While the
	 * HAL is asked the record is busy, so another call for it is refused
	 * with EBUSY rather than crossing this one.  The record stays: a
	 * handler on another CPU may still read it.
	 */
	flags = spin_lock_irqsave(&irq_table_lock);
	record = irq_record_find_locked(irq, handler, argument);
	if (record == NULL) {
		spin_unlock_irqrestore(&irq_table_lock, flags);
		return EINVAL;
	}
	if (record->busy != 0U) {
		spin_unlock_irqrestore(&irq_table_lock, flags);
		return EBUSY;
	}
	record->busy = 1U;
	was_valid = atomic_raw_load_acquire(&record->valid);
	atomic_raw_store_release(&record->valid, 0U);
	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Asks the HAL, then puts valid back if it refused. */
	status = hal_irq_unregister(irq, irq_trampoline, record);
	flags = spin_lock_irqsave(&irq_table_lock);
	if (status != HAL_OK)
		atomic_raw_store_release(&record->valid, was_valid);
	else if (was_valid != 0U)
		irq_record_retire_locked(irq, record);
	record->busy = 0U;
	spin_unlock_irqrestore(&irq_table_lock, flags);
	if (status != HAL_OK)
		return irq_error(status);

	/* Succeeded: the registration is removed. */
	return 0;
}

/*
 * Allocates one message-signalled interrupt for a device.
 */
int
kern_irq_register_msi(
	const char *source,
	kern_irq_handler_t handler,
	void *argument,
	int *mapped_irq,
	uint64_t *mapped_address,
	uint32_t *mapped_event)
{
	struct irq_record *record;
	unsigned long flags;
	hal_physaddr_t address;
	int number;
	int created;
	int status;

	/* A vector without a handler or without a place for its number is useless. */
	if (handler == NULL || mapped_irq == NULL)
		return EINVAL;

	/*
	 * The vector's number is not known until the HAL has chosen it, so
	 * the record is out of the table meanwhile: a removed registration's
	 * record with the same handler and argument, or a new one.
	 */
	flags = spin_lock_irqsave(&irq_table_lock);
	record = irq_record_take_idle_locked(handler, argument);
	spin_unlock_irqrestore(&irq_table_lock, flags);
	created = 0;
	if (record == NULL) {
		record = irq_record_make(-1, handler, argument);
		created = 1;
	}
	if (record == NULL)
		return ENOMEM;

	/* Clears any old counters or names before exposing the record to the HAL. */
	atomic_u64_store_release(&record->count, 0ULL);
	atomic_raw_store_relaxed(&record->primary, 1U);
	record->kind = KERN_SYSTEM_INTERRUPT_MESSAGE;
	record->vector = 0U;
	irq_copy_text(record->device, sizeof(record->device), source);
	irq_zero_bytes(record->name, sizeof(record->name));
	atomic_raw_store_release(&record->valid, 1U);

	/* Allocates the vector and its architecture mapping. */
	address = 0;
	number = -1;
	status = hal_irq_register_msi(source, irq_trampoline, record, &number,
				      &address, mapped_event);
	if (status != HAL_OK) {
		/* A record the HAL never held is given back. */
		if (created) {
			irq_record_discard(record, 0);
			return irq_error(status);
		}

		/* An older one goes back to the table for a later registration. */
		atomic_raw_store_release(&record->valid, 0U);
		atomic_raw_store_relaxed(&record->primary, 0U);
		number = -1;
	}

	/* Places the record under the vector's number. */
	record->irq = number;
	flags = spin_lock_irqsave(&irq_table_lock);
	irq_record_link_locked(record);
	if (status == HAL_OK)
		irq_generation++;
	spin_unlock_irqrestore(&irq_table_lock, flags);
	if (status != HAL_OK)
		return irq_error(status);
	*mapped_irq = number;

	/* Publishes the message address the device must write. */
	if (mapped_address != NULL)
		*mapped_address = (uint64_t)address;
	return 0;
}

/*
 * Releases one message-signalled interrupt.
 */
int
kern_irq_unregister_msi(
	int mapped_irq)
{
	struct irq_record *record;
	unsigned long flags;
	unsigned retired;
	int status;

	/*
	 * The registrations the vector has now are the ones that end.  Once
	 * the HAL has released the vector it may give the number to another
	 * registration at once, whose record must not end with them, so they
	 * are marked before the HAL is asked.
	 */
	flags = spin_lock_irqsave(&irq_table_lock);
	for (record = irq_buckets[irq_bucket(mapped_irq)]; record != NULL;
	     record = record->next)
		if (record->irq == mapped_irq &&
		    atomic_raw_load_acquire(&record->valid) != 0U &&
		    atomic_raw_load_acquire(&record->retiring) == 0U)
			atomic_raw_store_release(&record->retiring, 1U);
	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Releases the vector and its mapping. */
	status = hal_irq_unregister_msi(mapped_irq);

	/*
	 * The marked registrations end, or stand again when the HAL refused.
	 * The records stay (see struct irq_record): a handler on another CPU
	 * may still read one.
	 */
	retired = 0U;
	flags = spin_lock_irqsave(&irq_table_lock);
	for (record = irq_buckets[irq_bucket(mapped_irq)]; record != NULL;
	     record = record->next) {
		if (record->irq != mapped_irq ||
		    atomic_raw_load_acquire(&record->retiring) == 0U)
			continue;
		if (status == HAL_OK) {
			atomic_raw_store_release(&record->valid, 0U);
			atomic_raw_store_relaxed(&record->primary, 0U);
			retired++;
		}
		atomic_raw_store_release(&record->retiring, 0U);
	}
	if (retired != 0U)
		irq_generation++;
	spin_unlock_irqrestore(&irq_table_lock, flags);
	return irq_error(status);
}

/*
 * Allocates one message-signalled interrupt without a handler.
 */
int
kern_irq_alloc_msi(
	const char *source,
	int *mapped_irq,
	uint64_t *mapped_address,
	uint32_t *mapped_event)
{
	struct irq_line_state *line;
	unsigned long flags;
	hal_physaddr_t address;
	int status;

	/* Reserves the vector and its routing; the device is not touched. */
	address = 0;
	status = hal_irq_alloc_msi(source, mapped_irq, &address, mapped_event);
	if (status != HAL_OK)
		return irq_error(status);

	/* Remembers the source device string until the vector is attached or freed. */
	if (mapped_irq != NULL) {
		line = irq_line_ensure(*mapped_irq);
		if (line != NULL) {
			flags = spin_lock_irqsave(&irq_table_lock);

			line->alloc_msi = 1U;
			irq_copy_text(line->alloc_device,
				      sizeof(line->alloc_device), source);

			spin_unlock_irqrestore(&irq_table_lock, flags);
		}
	}

	/* Publishes the message address the device must write. */
	if (mapped_address != NULL)
		*mapped_address = (uint64_t)address;

	/* Succeeded: the vector is reserved for the caller. */
	return 0;
}

/*
 * Attaches a handler to a vector from kern_irq_alloc_msi().
 */
int
kern_irq_attach_msi(
	int mapped_irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned long flags;
	unsigned was_valid;
	int created;
	int status;
	int error;

	/* A vector without a handler is a mistake the HAL used to refuse. */
	if (handler == NULL)
		return EINVAL;

	/* The HAL runs the trampoline, with the record as its argument. */
	error = irq_record_acquire(mapped_irq, handler, argument, &record,
				   &was_valid, &created);
	if (error != 0)
		return error;
	if (was_valid == 0U) {
		flags = spin_lock_irqsave(&irq_table_lock);

		record->kind = KERN_SYSTEM_INTERRUPT_MESSAGE;
		atomic_raw_store_relaxed(&record->primary, 1U);

		spin_unlock_irqrestore(&irq_table_lock, flags);
	}
	status = hal_irq_attach_msi(mapped_irq, irq_trampoline, record);
	irq_record_finish(record, status, was_valid, created);
	if (status != HAL_OK)
		return irq_error(status);

	/* Succeeded: the next message runs the handler. */
	return 0;
}

/*
 * Detaches a handler and waits until no CPU still runs it.
 */
int
kern_irq_detach_msi_sync(
	int mapped_irq,
	kern_irq_handler_t handler,
	void *argument)
{
	struct irq_record *record;
	unsigned long flags;
	unsigned was_valid;
	int status;

	/*
	 * Removal must name the handler and argument that were attached.  The
	 * record leaves the table first, so an attach of the same names that
	 * comes while the HAL waits makes a record of its own and does not
	 * find the one that is about to be freed.  A busy record belongs to a
	 * concurrent attach and is refused with EBUSY.
	 */
	flags = spin_lock_irqsave(&irq_table_lock);
	record = irq_record_find_locked(mapped_irq, handler, argument);
	if (record == NULL) {
		spin_unlock_irqrestore(&irq_table_lock, flags);
		return EINVAL;
	}
	if (record->busy != 0U) {
		spin_unlock_irqrestore(&irq_table_lock, flags);
		return EBUSY;
	}
	was_valid = atomic_raw_load_acquire(&record->valid);
	irq_record_unlink_locked(record);
	spin_unlock_irqrestore(&irq_table_lock, flags);
	status = hal_irq_detach_msi_sync(mapped_irq, irq_trampoline, record);
	if (status != HAL_OK) {
		/* Still attached: the record goes back. */
		flags = spin_lock_irqsave(&irq_table_lock);
		irq_record_link_locked(record);
		spin_unlock_irqrestore(&irq_table_lock, flags);
		return irq_error(status);
	}

	/* Advances generation when a live registration left the table. */
	if (was_valid != 0U) {
		flags = spin_lock_irqsave(&irq_table_lock);

		irq_generation++;

		spin_unlock_irqrestore(&irq_table_lock, flags);
	}

	/*
	 * The HAL has waited for every run of the handler to end, so the
	 * record may be freed here; the other removals leave theirs.
	 */
	irq_record_discard(record, 0);

	/* Succeeded: the caller may free the handler's argument. */
	return 0;
}

/*
 * Releases a vector from kern_irq_alloc_msi().
 */
int
kern_irq_free_msi(
	int mapped_irq)
{
	struct irq_line_state *line;
	unsigned long flags;
	int status;

	/* A vector with a handler still attached is refused as busy. */
	status = hal_irq_free_msi(mapped_irq);
	if (status != HAL_OK)
		return irq_error(status);

	/* Clears any pre-attached source identity recorded for this vector. */
	flags = spin_lock_irqsave(&irq_table_lock);

	line = irq_line_find_locked(mapped_irq);
	if (line != NULL) {
		line->alloc_msi = 0U;
		irq_zero_bytes(line->alloc_device, sizeof(line->alloc_device));
	}

	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Succeeded: the vector may be allocated again. */
	return 0;
}

/*
 * Sets the trigger mode and polarity of one numbered interrupt.
 */
int
kern_irq_set_mode(
	int irq,
	unsigned trigger,
	unsigned polarity)
{
	struct irq_line_state *line;
	unsigned long flags;
	int hal_trigger;
	int hal_polarity;
	int status;

	/* The kernel's values as the HAL's. */
	if (trigger != KERN_IRQ_TRIGGER_EDGE && trigger != KERN_IRQ_TRIGGER_LEVEL)
		return EINVAL;
	if (polarity != KERN_IRQ_POLARITY_HIGH && polarity != KERN_IRQ_POLARITY_LOW)
		return EINVAL;
	hal_trigger = HAL_IRQ_TRIGGER_EDGE;
	if (trigger == KERN_IRQ_TRIGGER_LEVEL)
		hal_trigger = HAL_IRQ_TRIGGER_LEVEL;
	hal_polarity = HAL_IRQ_POLARITY_HIGH;
	if (polarity == KERN_IRQ_POLARITY_LOW)
		hal_polarity = HAL_IRQ_POLARITY_LOW;

	/* Asks the HAL to program the line before recording the setting. */
	status = hal_irq_set_mode(irq, hal_trigger, hal_polarity);
	if (status != HAL_OK)
		return irq_error(status);

	/* Stores the configured trigger and polarity per IRQ number. */
	line = irq_line_ensure(irq);
	if (line != NULL) {
		flags = spin_lock_irqsave(&irq_table_lock);

		line->has_mode = 1U;
		if (trigger == KERN_IRQ_TRIGGER_LEVEL)
			line->trigger = KERN_SYSTEM_INTERRUPT_TRIGGER_LEVEL;
		else
			line->trigger = KERN_SYSTEM_INTERRUPT_TRIGGER_EDGE;
		if (polarity == KERN_IRQ_POLARITY_LOW)
			line->polarity = KERN_SYSTEM_INTERRUPT_POLARITY_LOW;
		else
			line->polarity = KERN_SYSTEM_INTERRUPT_POLARITY_HIGH;

		spin_unlock_irqrestore(&irq_table_lock, flags);
	}

	/* Succeeded: the HAL and table now reflect the configured mode. */
	return 0;
}

/*
 * Arms or disarms an interrupt as a wake source of a system sleep.
 */
int
kern_irq_set_wake(
	int irq,
	int enable)
{
	struct irq_line_state *line;
	unsigned long flags;
	bool armed;
	int status;

	/* The kernel's flag as the HAL's. */
	armed = false;
	if (enable)
		armed = true;

	/* Succeeded or not, as the HAL says. */
	status = hal_irq_set_wake(irq, armed);
	if (status != HAL_OK)
		return irq_error(status);

	/* Stores the wake state per IRQ number. */
	line = irq_line_ensure(irq);
	if (line != NULL) {
		flags = spin_lock_irqsave(&irq_table_lock);

		if (enable != 0)
			line->wake = 1U;
		else
			line->wake = 0U;

		spin_unlock_irqrestore(&irq_table_lock, flags);
	}

	/* Succeeded: kept until it is changed. */
	return 0;
}

/*
 * Records the kind, vector, device identity, and driver name for an active
 * registration identified by (irq, handler, argument).
 */
int
kern_irq_describe(
	int irq,
	kern_irq_handler_t handler,
	void *argument,
	unsigned kind,
	unsigned vector,
	const char *device,
	const char *name)
{
	struct irq_record *record;
	unsigned long flags;

	/* Validates the registration key and interrupt kind. */
	if (handler == NULL)
		return EINVAL;
	if (kind < KERN_SYSTEM_INTERRUPT_LINE ||
	    kind > KERN_SYSTEM_INTERRUPT_MESSAGE)
		return EINVAL;

	/* Updates the active record's descriptive fields under the table lock. */
	flags = spin_lock_irqsave(&irq_table_lock);

	record = irq_record_find_locked(irq, handler, argument);
	if (record == NULL || atomic_raw_load_acquire(&record->valid) == 0U) {
		spin_unlock_irqrestore(&irq_table_lock, flags);

		return ENOENT;
	}
	record->kind = kind;
	record->vector = vector;
	if (kind != KERN_SYSTEM_INTERRUPT_LINE)
		atomic_raw_store_relaxed(&record->primary, 1U);
	irq_copy_text(record->device, sizeof(record->device), device);
	irq_copy_text(record->name, sizeof(record->name), name);

	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Succeeded: future table reads reflect the description. */
	return 0;
}

/*
 * Names the driver of a numbered interrupt line it has just registered.
 *
 * The line has no device identity of its own, so only the name is set.  A
 * registration that is not there is left alone: the caller has nothing to do
 * about it, so the report of kern_irq_describe() is dropped.
 */
void
kern_irq_name(
	int irq,
	kern_irq_handler_t handler,
	void *argument,
	const char *name)
{
	/* Records the name for the lines that lsirq lists. */
	(void)kern_irq_describe(irq, handler, argument, KERN_SYSTEM_INTERRUPT_LINE, 0U, NULL, name);
}

/*
 * Publishes a caller-owned host message interrupt source in the table.
 */
int
kern_irq_source_add(
	struct kern_irq_source *source)
{
	unsigned long flags;
	unsigned kind;

	/* Validates the caller-owned descriptor and its interrupt kind. */
	if (source == NULL)
		return EINVAL;
	kind = source->kind;
	if (kind == 0U)
		kind = KERN_SYSTEM_INTERRUPT_MESSAGE;
	if (kind < KERN_SYSTEM_INTERRUPT_LINE ||
	    kind > KERN_SYSTEM_INTERRUPT_MESSAGE)
		return EINVAL;

	/* Links the source under the table lock and advances the generation. */
	flags = spin_lock_irqsave(&irq_table_lock);

	if (source->active != 0U) {
		spin_unlock_irqrestore(&irq_table_lock, flags);

		return EBUSY;
	}
	source->kind = kind;
	source->flags |= KERN_SYSTEM_INTERRUPT_HOST;
	irq_sanitize_text(source->controller, sizeof(source->controller));
	irq_sanitize_text(source->device, sizeof(source->device));
	irq_sanitize_text(source->name, sizeof(source->name));
	source->active = 1U;
	source->next = irq_sources;
	irq_sources = source;
	irq_generation++;

	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Succeeded: the host message source is visible in the table. */
	return 0;
}

/*
 * Unlinks a host message interrupt source from the table.
 */
int
kern_irq_source_remove(
	struct kern_irq_source *source)
{
	struct kern_irq_source **link;
	unsigned long flags;
	int removed;

	if (source == NULL)
		return EINVAL;

	/* Unlinks under the table lock; the caller drains deliveries before freeing. */
	removed = 0;
	flags = spin_lock_irqsave(&irq_table_lock);

	for (link = &irq_sources; *link != NULL; link = &(*link)->next) {
		if (*link == source) {
			*link = source->next;
			source->next = NULL;
			source->active = 0U;
			irq_generation++;
			removed = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Reports a source that was not currently in the table. */
	if (removed == 0)
		return ENOENT;

	/* Succeeded: the source is no longer visible in the table. */
	return 0;
}

/*
 * Reports whether target is the first active LINE record for its IRQ in bucket.
 */
static int
irq_is_first_line_in_bucket(
	unsigned bucket,
	const struct irq_record *target)
{
	const struct irq_record *cursor;

	/* Walks earlier entries in the same bucket to avoid counting an IRQ twice. */
	for (cursor = irq_buckets[bucket];
	     cursor != NULL && cursor != target;
	     cursor = cursor->next) {
		if (cursor->kind == KERN_SYSTEM_INTERRUPT_LINE &&
		    cursor->irq == target->irq &&
		    atomic_raw_load_acquire(&cursor->valid) != 0U)
			return 0;
	}

	/* No earlier active LINE record in this bucket has the same IRQ number. */
	return 1;
}

/*
 * Compares two sort keys by (kind, irq, vector, parent_irq, tie).
 */
static int
irq_key_less(
	const struct irq_table_key *left,
	const struct irq_table_key *right)
{
	if (left->kind != right->kind)
		return left->kind < right->kind;
	if (left->irq != right->irq)
		return left->irq < right->irq;
	if (left->vector != right->vector)
		return left->vector < right->vector;
	if (left->parent_irq != right->parent_irq)
		return left->parent_irq < right->parent_irq;

	return left->tie < right->tie;
}

/*
 * Aggregates all active LINE records for irq into one output row under the lock.
 */
static void
irq_fill_line_row_locked(
	unsigned bucket,
	int irq,
	struct system_interrupt_info *output)
{
	const struct irq_record *record;
	const struct irq_line_state *line;
	uint64_t total;
	size_t name_offset;
	unsigned members;
	int have_vector;

	total = 0ULL;
	name_offset = 0U;
	members = 0U;
	have_vector = 0;

	/* Combines delivery count, device, and names across every handler on irq. */
	output->kind = KERN_SYSTEM_INTERRUPT_LINE;
	output->irq = (int32_t)irq;
	output->parent_irq = -1;
	for (record = irq_buckets[bucket]; record != NULL;
	     record = record->next) {
		if (record->kind != KERN_SYSTEM_INTERRUPT_LINE ||
		    record->irq != irq ||
		    atomic_raw_load_acquire(&record->valid) == 0U)
			continue;
		members++;
		total += atomic_u64_load_acquire(&record->count);
		if (have_vector == 0) {
			output->vector = record->vector;
			have_vector = 1;
		}
		if (output->device[0] == '\0' && record->device[0] != '\0')
			irq_copy_text(output->device, sizeof(output->device),
				      record->device);
		irq_append_name(output->name, sizeof(output->name),
				record->name, &name_offset);
	}
	output->count = total;
	if (members > 1U)
		output->flags |= KERN_SYSTEM_INTERRUPT_SHARED;

	/* Applies any mode and wake state recorded for this IRQ number. */
	line = irq_line_find_locked(irq);
	if (line != NULL) {
		if (line->has_mode != 0U) {
			output->trigger = line->trigger;
			output->polarity = line->polarity;
		}
		if (line->wake != 0U)
			output->flags |= KERN_SYSTEM_INTERRUPT_WAKE;
	}
}

/*
 * Copies one non-LINE registration record into an output row under the lock.
 */
static void
irq_fill_record_row_locked(
	const struct irq_record *record,
	struct system_interrupt_info *output)
{
	const struct irq_line_state *line;

	/* Populates the fixed-width record fields from the registration. */
	output->kind = record->kind;
	output->irq = (int32_t)record->irq;
	output->parent_irq = -1;
	output->vector = record->vector;
	output->count = atomic_u64_load_acquire(&record->count);
	irq_copy_text(output->device, sizeof(output->device), record->device);
	irq_copy_text(output->name, sizeof(output->name), record->name);

	/* Applies any mode and wake state recorded for this IRQ number. */
	line = irq_line_find_locked(record->irq);
	if (line != NULL) {
		if (line->has_mode != 0U) {
			output->trigger = line->trigger;
			output->polarity = line->polarity;
		}
		if (line->wake != 0U)
			output->flags |= KERN_SYSTEM_INTERRUPT_WAKE;
	}
}

/*
 * Copies one host message interrupt source into an output row under the lock.
 */
static void
irq_fill_source_row_locked(
	const struct kern_irq_source *source,
	struct system_interrupt_info *output)
{
	/* Populates the fixed-width host source fields. */
	output->kind = source->kind;
	output->irq = -1;
	output->parent_irq = (int32_t)source->parent_irq;
	output->vector = source->vector;
	output->flags = source->flags | KERN_SYSTEM_INTERRUPT_HOST;
	output->count = atomic_u64_load_acquire(&source->count);
	irq_copy_text(output->controller, sizeof(output->controller),
		      source->controller);
	irq_copy_text(output->device, sizeof(output->device), source->device);
	irq_copy_text(output->name, sizeof(output->name), source->name);
}

/*
 * Reads one row of the kernel interrupt table at sorted position index.
 */
int
kern_irq_get_interrupt(
	uint32_t index,
	struct system_interrupt_info *output)
{
	struct irq_table_key prev_key;
	struct irq_table_key best_key;
	struct irq_table_key cand_key;
	const struct irq_record *record;
	const struct irq_record *best_record;
	unsigned best_bucket;
	const struct kern_irq_source *source;
	const struct kern_irq_source *best_source;
	struct hal_cpu_mask requested;
	struct hal_cpu_mask effective;
	uint64_t tick_total;
	uint64_t notify_total;
	unsigned long flags;
	uint32_t seen_before;
	uint32_t kind;
	uint32_t kind_count;
	uint32_t step;
	uint32_t target_offset;
	unsigned bucket;
	unsigned word;
	int have_best;
	int found;

	if (output == NULL)
		return EINVAL;
	if (index >= IRQ_TABLE_ENTRY_LIMIT)
		return ENOENT;

	/* Clears the entire output struct so padding and reserved fields are zero. */
	irq_zero_bytes(output, sizeof(*output));
	seen_before = 0U;
	found = 0;

	/* Selects the index-th row under the table lock without allocating. */
	flags = spin_lock_irqsave(&irq_table_lock);

	for (kind = KERN_SYSTEM_INTERRUPT_LINE;
	     kind <= KERN_SYSTEM_INTERRUPT_MESSAGE;
	     kind++) {
		kind_count = 0U;

		/* Counts how many distinct rows belong to this kind. */
		for (bucket = 0U; bucket < IRQ_BUCKETS; bucket++) {
			for (record = irq_buckets[bucket]; record != NULL;
			     record = record->next) {
				if (record->kind != kind ||
				    atomic_raw_load_acquire(&record->valid) == 0U)
					continue;
				if (kind == KERN_SYSTEM_INTERRUPT_LINE &&
				    !irq_is_first_line_in_bucket(bucket, record))
					continue;
				kind_count++;
			}
		}
		for (source = irq_sources; source != NULL;
		     source = source->next) {
			if (source->kind == kind)
				kind_count++;
		}
		if (kind_count > IRQ_TABLE_ENTRY_LIMIT - seen_before)
			kind_count = IRQ_TABLE_ENTRY_LIMIT - seen_before;

		/* Moves to the next kind when index lies past this kind. */
		if (index >= seen_before + kind_count) {
			seen_before += kind_count;
			if (seen_before >= IRQ_TABLE_ENTRY_LIMIT)
				break;
			continue;
		}

		/* Selects the target_offset-th smallest key within this kind. */
		target_offset = index - seen_before;
		irq_zero_bytes(&prev_key, sizeof(prev_key));
		best_record = NULL;
		best_source = NULL;
		best_bucket = 0U;
		for (step = 0U; step <= target_offset; step++) {
			have_best = 0;
			best_record = NULL;
			best_source = NULL;
			best_bucket = 0U;
			for (bucket = 0U; bucket < IRQ_BUCKETS; bucket++) {
				for (record = irq_buckets[bucket];
				     record != NULL;
				     record = record->next) {
					if (record->kind != kind ||
					    atomic_raw_load_acquire(&record->valid) == 0U)
						continue;
					if (kind == KERN_SYSTEM_INTERRUPT_LINE &&
					    !irq_is_first_line_in_bucket(bucket, record))
						continue;
					cand_key.kind = kind;
					cand_key.irq = (int32_t)record->irq;
					cand_key.vector = record->vector;
					cand_key.parent_irq = -1;
					cand_key.tie = (uintptr_t)record;
					if (step > 0U &&
					    !irq_key_less(&prev_key, &cand_key))
						continue;
					if (have_best == 0 ||
					    irq_key_less(&cand_key, &best_key)) {
						best_key = cand_key;
						best_record = record;
						best_source = NULL;
						best_bucket = bucket;
						have_best = 1;
					}
				}
			}
			for (source = irq_sources; source != NULL;
			     source = source->next) {
				if (source->kind != kind)
					continue;
				cand_key.kind = kind;
				cand_key.irq = -1;
				cand_key.vector = source->vector;
				cand_key.parent_irq = (int32_t)source->parent_irq;
				cand_key.tie = (uintptr_t)source;
				if (step > 0U &&
				    !irq_key_less(&prev_key, &cand_key))
					continue;
				if (have_best == 0 ||
				    irq_key_less(&cand_key, &best_key)) {
					best_key = cand_key;
					best_record = NULL;
					best_source = source;
					have_best = 1;
				}
			}
			prev_key = best_key;
		}

		/* Copies the selected entry into the stack output struct. */
		if (best_record != NULL) {
			if (kind == KERN_SYSTEM_INTERRUPT_LINE)
				irq_fill_line_row_locked(best_bucket,
							 best_record->irq,
							 output);
			else
				irq_fill_record_row_locked(best_record,
							   output);
			found = 1;
		} else if (best_source != NULL) {
			irq_fill_source_row_locked(best_source, output);
			found = 1;
		}
		break;
	}

	/* Appends the two per-CPU LOCAL rows after all numbered and host rows. */
	if (found == 0 && seen_before < IRQ_TABLE_ENTRY_LIMIT) {
		if (index == seen_before) {
			output->kind = KERN_SYSTEM_INTERRUPT_LOCAL;
			output->irq = -1;
			output->parent_irq = -1;
			output->vector = 0U;
			irq_copy_text(output->name, sizeof(output->name),
				      "tick");
			found = 1;
		} else if (index == seen_before + 1U &&
			   seen_before + 1U < IRQ_TABLE_ENTRY_LIMIT) {
			output->kind = KERN_SYSTEM_INTERRUPT_LOCAL;
			output->irq = -1;
			output->parent_irq = -1;
			output->vector = 1U;
			irq_copy_text(output->name, sizeof(output->name),
				      "notify");
			found = 1;
		}
	}

	output->index = index;
	output->version = KERN_SYSTEM_INTERRUPT_VERSION;
	output->struct_size = (uint32_t)sizeof(*output);
	output->generation = irq_generation;

	spin_unlock_irqrestore(&irq_table_lock, flags);

	/* Reports end of table when index is past the last entry. */
	if (found == 0)
		return ENOENT;

	/* Reads local interrupt totals and hardware affinity outside the lock. */
	if (output->kind == KERN_SYSTEM_INTERRUPT_LOCAL) {
		kern_clock_local_irq_counts(&tick_total, &notify_total);
		if (output->vector == 0U)
			output->count = tick_total;
		else
			output->count = notify_total;
	}
	if (output->irq >= 0) {
		if (hal_irq_get_affinity((int)output->irq, &requested,
					 &effective) == HAL_OK) {
			for (word = 0U;
			     word < KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS &&
			     word < HAL_CPU_MASK_WORDS;
			     word++)
				output->affinity[word] = effective.bits[word];
		}
	}

	/* Succeeded: the output struct holds the requested interrupt row. */
	return 0;
}

/*
 * Stops delivery of one numbered interrupt.
 */
void
kern_irq_mask(
	int irq)
{
	hal_irq_mask(irq);
}

/*
 * Resumes delivery of one numbered interrupt.
 */
void
kern_irq_unmask(
	int irq)
{
	hal_irq_unmask(irq);
}

/*
 * Retires one acknowledgement.
 */
void
kern_irq_send_eoi(
	kern_irq_ack_t acknowledge)
{
	hal_irq_send_eoi((hal_irq_ack_t)acknowledge);
}

/*
 * Disables interrupt delivery on the current processor.
 */
bool
kern_irq_disable(
	void)
{
	/* Reports whether delivery was enabled beforehand. */
	return hal_irq_disable();
}

/*
 * Restores interrupt delivery on the current processor.
 */
void
kern_irq_enable(
	void)
{
	hal_irq_enable();
}
