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
#include <hal/hal.h>

#include "kern/atomic.h"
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
};

/* The records, by interrupt number. */
#define IRQ_BUCKETS		64U

/* The number of records after which one line is written to the log. */
#define IRQ_RECORDS_NOTICE	4096U

static struct spinlock irq_table_lock = {
	{ 0 }, LOCK_RANK_IRQ_TABLE, "irq table", 0, 0
};
static struct irq_record *irq_buckets[IRQ_BUCKETS];
static unsigned irq_record_count;
static unsigned irq_record_noticed;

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
	unsigned long flags;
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
				*was_valid = atomic_raw_load_acquire(&record->valid);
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
	if (status != HAL_OK)
		atomic_raw_store_release(&record->valid, was_valid);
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
		number = -1;
	}

	/* Places the record under the vector's number. */
	record->irq = number;
	flags = spin_lock_irqsave(&irq_table_lock);
	irq_record_link_locked(record);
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
	flags = spin_lock_irqsave(&irq_table_lock);
	for (record = irq_buckets[irq_bucket(mapped_irq)]; record != NULL;
	     record = record->next) {
		if (record->irq != mapped_irq ||
		    atomic_raw_load_acquire(&record->retiring) == 0U)
			continue;
		if (status == HAL_OK)
			atomic_raw_store_release(&record->valid, 0U);
		atomic_raw_store_release(&record->retiring, 0U);
	}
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
	hal_physaddr_t address;
	int status;

	/* Reserves the vector and its routing; the device is not touched. */
	address = 0;
	status = hal_irq_alloc_msi(source, mapped_irq, &address, mapped_event);
	if (status != HAL_OK)
		return irq_error(status);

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
	int status;

	/* A vector with a handler still attached is refused as busy. */
	status = hal_irq_free_msi(mapped_irq);
	if (status != HAL_OK)
		return irq_error(status);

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
	int hal_trigger;
	int hal_polarity;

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

	/* Succeeded or not, as the HAL says. */
	return irq_error(hal_irq_set_mode(irq, hal_trigger, hal_polarity));
}

/*
 * Arms or disarms an interrupt as a wake source of a system sleep.
 */
int
kern_irq_set_wake(
	int irq,
	int enable)
{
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

	/* Succeeded: kept until it is changed. */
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
