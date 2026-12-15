/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB transfer deadlines: a list of entries ordered by expiry time
 *
 * The USB core ends an asynchronous transfer that has a time limit by
 * cancelling it when the limit passes.  It needs to know which transfer
 * expires first, to sleep until then, and to take the transfers whose limit
 * has passed, and then what to do with one whose transfer could not be
 * cancelled.  This file keeps that order and makes that decision, and nothing
 * else.  It holds no lock, allocates nothing and touches no hardware; the
 * caller owns the entries and holds its own lock around every call.
 *
 * The list head is a pointer to the earliest entry, NULL when the list is
 * empty, so a zeroed head is a valid empty list.  Entries are linked in
 * ascending order of their time; entries with the same time keep the order
 * they were inserted in.  Times are in scheduler ticks.  They are compared
 * as plain 64-bit numbers, which do not wrap in the life of a machine.
 */

#ifndef KERN_DRIVERS_USB_USB_DEADLINE_H
#define KERN_DRIVERS_USB_USB_DEADLINE_H

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

/*
 * One transfer's place in the deadline list.
 *
 * An entry lives inside the transfer it stands for, so it stays valid for as
 * long as that transfer does.  It is zeroed before first use.  linked is
 * non-zero exactly while the entry is on a list, which lets a caller remove
 * it without knowing whether it was ever inserted.
 */
struct drv_usb_deadline {
	/* The tick at which the transfer expires. */
	uint64_t when;

	/* The entry before this one, NULL for the earliest. */
	struct drv_usb_deadline *prev;

	/* The entry after this one, NULL for the latest. */
	struct drv_usb_deadline *next;

	/* Non-zero while the entry is on a list. */
	unsigned linked;
};

/*
 * Takes an entry off its list.
 *
 * Does nothing when the entry is not linked, so a caller may call it twice
 * or for an entry that was never inserted.
 */
static inline void
drv_usb_deadline_remove(
	struct drv_usb_deadline **head,
	struct drv_usb_deadline *entry)
{
	/* An entry that is not on a list needs nothing done. */
	if (entry->linked == 0)
		return;

	/* The entry before it, or the head, now points past it. */
	if (entry->prev != NULL)
		entry->prev->next = entry->next;
	else
		*head = entry->next;

	/* The entry after it now points back past it. */
	if (entry->next != NULL)
		entry->next->prev = entry->prev;

	/* The entry no longer belongs to any list. */
	entry->prev = NULL;
	entry->next = NULL;
	entry->linked = 0;
}

/*
 * Puts an entry on the list to expire at a tick.
 *
 * The entry goes after every entry whose time is not later than its own, so
 * entries with the same time are taken in the order they were inserted.  An
 * entry that is already on the list is moved to its new time.  The USB core
 * never inserts a linked entry; it traps before it would (usb.c).
 */
static inline void
drv_usb_deadline_insert(
	struct drv_usb_deadline **head,
	struct drv_usb_deadline *entry,
	uint64_t when)
{
	struct drv_usb_deadline *before;

	/* An entry that is already linked is moved, not linked twice. */
	drv_usb_deadline_remove(head, entry);

	/* The tick this entry expires at. */
	entry->when = when;

	/* Walk to the last entry that expires no later than this one. */
	before = NULL;
	while (1) {
		struct drv_usb_deadline *after;

		if (before == NULL)
			after = *head;
		else
			after = before->next;

		/* The end of the list, or the first entry that expires later. */
		if (after == NULL)
			break;
		if (after->when > when)
			break;

		before = after;
	}

	/* Link the entry after that one, or at the head when none is earlier. */
	entry->prev = before;
	if (before == NULL) {
		entry->next = *head;
		*head = entry;
	} else {
		entry->next = before->next;
		before->next = entry;
	}
	if (entry->next != NULL)
		entry->next->prev = entry;

	entry->linked = 1;
}

/*
 * Takes the earliest entry off the list if it has expired.
 *
 * An entry whose time equals now has expired.  Returns the entry, which is
 * no longer linked, or NULL when the list is empty or its earliest entry
 * expires after now.
 */
static inline struct drv_usb_deadline *
drv_usb_deadline_take_expired(
	struct drv_usb_deadline **head,
	uint64_t now)
{
	struct drv_usb_deadline *entry;

	/* An empty list has nothing to take. */
	entry = *head;
	if (entry == NULL)
		return NULL;

	/* The earliest entry is still in the future, so all of them are. */
	if (entry->when > now)
		return NULL;

	drv_usb_deadline_remove(head, entry);
	return entry;
}

/*
 * Reports the tick of the earliest entry, to sleep until.
 *
 * Returns 1 and stores the tick in *when, or returns 0 and stores 0 when the
 * list is empty.
 */
static inline unsigned
drv_usb_deadline_next(
	struct drv_usb_deadline **head,
	uint64_t *when)
{
	/* An empty list has no next deadline. */
	if (*head == NULL) {
		*when = 0;
		return 0;
	}

	/* The head is the earliest. */
	*when = (*head)->when;
	return 1;
}

/* How many times the core puts back an entry whose transfer could not yet be cancelled. */
#define DRV_USB_DEADLINE_REARM_MAX	50U

/* What the core does with an expired entry after it tried to cancel the transfer. */
enum drv_usb_deadline_verdict {
	/* The transfer ended, or will end, another way. */
	DRV_USB_DEADLINE_DROP = 0,

	/* Look again a little later. */
	DRV_USB_DEADLINE_REARM = 1,

	/* The cancel failed: log it and forget the entry. */
	DRV_USB_DEADLINE_REPORT = 2
};

/*
 * Decides what to do with an entry that has expired.
 *
 * cancel_error is the result of the attempt to cancel: 0 or an errno value
 * as the cancel returned it, or ENODEV or EAGAIN when no cancel was made
 * because the bus is stopped or the transfer is not yet pending.  armed,
 * terminal_claimed and pending say whether the transfer still has a
 * deadline, whether some path has already claimed its end, and whether it
 * is in the pending state; rearms is how many times it was put back for this
 * submission.  The first rule that applies decides.  Pure: it reads nothing
 * but its arguments.
 */
static inline enum drv_usb_deadline_verdict
drv_usb_deadline_judge(
	int cancel_error,
	unsigned armed,
	unsigned terminal_claimed,
	unsigned pending,
	unsigned rearms)
{
	/* The deadline was already taken off by the path that ended the transfer. */
	if (armed == 0)
		return DRV_USB_DEADLINE_DROP;

	/* Another path won the end of the transfer. */
	if (terminal_claimed != 0)
		return DRV_USB_DEADLINE_DROP;

	/* The cancel itself ended the transfer. */
	if (cancel_error == 0)
		return DRV_USB_DEADLINE_DROP;

	/* Another cancel is already ending it. */
	if (cancel_error == EALREADY)
		return DRV_USB_DEADLINE_DROP;

	/* The bus or the device is gone; stopping ends every transfer. */
	if (cancel_error == ENODEV)
		return DRV_USB_DEADLINE_DROP;

	/* Not pending yet, or racing with completion: try again, a few times. */
	if (cancel_error == EAGAIN || cancel_error == EBUSY) {
		if (rearms < DRV_USB_DEADLINE_REARM_MAX)
			return DRV_USB_DEADLINE_REARM;
		return DRV_USB_DEADLINE_REPORT;
	}

	/* The cancel saw a transfer that was not pending: it ended another way. */
	if (cancel_error == EINVAL && pending == 0)
		return DRV_USB_DEADLINE_DROP;

	/* The controller refused or failed the cancel; trying again will not help. */
	return DRV_USB_DEADLINE_REPORT;
}

#endif
