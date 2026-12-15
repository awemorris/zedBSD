/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x report queue to the WLAN layer.
 *
 * Reports wait in a circle of entries, oldest first.  A frame's bytes wait
 * in one of a few frame slots, which pass through three states: free,
 * reserved (the receive path is copying into it) and queued (committed, and
 * kept until the poll has delivered the report).  A slot is reused only
 * from free, so a delivery that runs with no lock held reads bytes nothing
 * else writes.
 *
 * Declared in mt792x-report.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <drivers/kapi/kcrt.h>

#include <uapi/errno.h>

#include "mt792x-report.h"

/*
 * The states of a frame slot, kept in the queue's slot_busy array.
 *
 * Zero is free, so a cleared array is a queue with every slot free.
 */
#define SLOT_FREE 0U
#define SLOT_RESERVED 1U
#define SLOT_QUEUED 2U

/* Adds one entry at the tail of the queue. */
static int report_push(struct mt792x_report_queue *queue, const struct mt792x_report *report);

/* Tells whether a report kind carries a frame. */
static int report_kind_has_frame(enum mt792x_report_kind kind);

/*
 * Empties the queue.
 *
 * Every entry is dropped and every frame slot is free.  The frame bytes are
 * not cleared; a slot's bytes are always written before they are read.
 */
int
drv_mt792x_report_init(
	struct mt792x_report_queue *queue)
{
	/* Refuses a missing queue. */
	if (queue == NULL)
		return EINVAL;

	/* Clears the entries, the slot states and the merge mark. */
	kern_memset(queue->entries, 0, sizeof(queue->entries));
	queue->entry_head = 0;
	queue->entry_count = 0;
	kern_memset(queue->slot_busy, 0, sizeof(queue->slot_busy));
	queue->link_loss_queued = 0;
	kern_memset(queue->reserved, 0, sizeof(queue->reserved));

	/* Succeeded: the queue is empty. */
	return 0;
}

/*
 * Queues a transmit completion.
 *
 * The WLAN layer learns whether the peer acknowledged the frame and the
 * error code of the transmission.
 */
int
drv_mt792x_report_tx_complete(
	struct mt792x_report_queue *queue,
	uint64_t generation,
	uint64_t cookie,
	int acknowledged,
	int error)
{
	struct mt792x_report report;
	int status;

	/* Refuses a missing queue. */
	if (queue == NULL)
		return EINVAL;

	/* Builds the report from the arguments of the WLAN entry point. */
	kern_memset(&report, 0, sizeof(report));
	report.kind = MT792X_REPORT_TX_COMPLETE;
	report.generation = generation;
	report.cookie = cookie;
	report.error = error;
	if (acknowledged != 0)
		report.acknowledged = 1;

	/* Adds the report at the tail. */
	status = report_push(queue, &report);
	if (status != 0)
		return status;

	/* Succeeded: the completion is queued. */
	return 0;
}

/*
 * Hands out a free frame slot to copy one frame into.
 *
 * The slot stays reserved until it is committed or cancelled.
 */
int
drv_mt792x_report_frame_reserve(
	struct mt792x_report_queue *queue,
	uint16_t *slot,
	uint8_t **buffer)
{
	unsigned index;

	/* Refuses missing arguments. */
	if (queue == NULL)
		return EINVAL;
	if (slot == NULL)
		return EINVAL;
	if (buffer == NULL)
		return EINVAL;

	/* Looks for the lowest free slot. */
	for (index = 0;
	     index < MT792X_REPORT_FRAME_SLOTS;
	     index++) {
		if (queue->slot_busy[index] == SLOT_FREE)
			break;
	}

	/* Reports that every slot is held. */
	if (index >= MT792X_REPORT_FRAME_SLOTS)
		return ENOBUFS;

	/* Marks the slot as being filled and reports it. */
	queue->slot_busy[index] = SLOT_RESERVED;
	*slot = (uint16_t)index;
	*buffer = queue->frames[index];

	/* Succeeded: the caller owns the slot's bytes until it commits or cancels. */
	return 0;
}

/*
 * Queues the frame of a reserved slot.
 *
 * The slot passes from reserved to queued and stays so until the report is
 * released.  A report that cannot be queued gives its slot back.
 */
int
drv_mt792x_report_frame_commit(
	struct mt792x_report_queue *queue,
	const struct mt792x_report *report)
{
	int status;
	int has_frame;

	/* Refuses missing arguments. */
	if (queue == NULL)
		return EINVAL;
	if (report == NULL)
		return EINVAL;

	/* Refuses a slot that is not one this queue handed out for filling. */
	if (report->slot >= MT792X_REPORT_FRAME_SLOTS)
		return EINVAL;
	if (queue->slot_busy[report->slot] != SLOT_RESERVED)
		return EINVAL;

	/* Gives the reserved slot back when the report is not a frame report. */
	has_frame = report_kind_has_frame(report->kind);
	if (has_frame == 0) {
		queue->slot_busy[report->slot] = SLOT_FREE;
		return EINVAL;
	}

	/* Gives the reserved slot back when the length does not fit a slot. */
	if (report->length > MT792X_REPORT_FRAME_MAX) {
		queue->slot_busy[report->slot] = SLOT_FREE;
		return EINVAL;
	}

	/* Adds the report; a full queue gives the slot back. */
	status = report_push(queue, report);
	if (status != 0) {
		queue->slot_busy[report->slot] = SLOT_FREE;
		return status;
	}

	/* Holds the slot until the report is released. */
	queue->slot_busy[report->slot] = SLOT_QUEUED;

	/* Succeeded: the frame is queued. */
	return 0;
}

/*
 * Gives back a reserved slot without queuing it.
 *
 * Only a slot reserved and not yet committed can be cancelled.
 */
int
drv_mt792x_report_frame_cancel(
	struct mt792x_report_queue *queue,
	uint16_t slot)
{
	/* Refuses a missing queue. */
	if (queue == NULL)
		return EINVAL;

	/* Refuses a slot that is not reserved. */
	if (slot >= MT792X_REPORT_FRAME_SLOTS)
		return EINVAL;
	if (queue->slot_busy[slot] != SLOT_RESERVED)
		return EINVAL;

	/* Frees the slot. */
	queue->slot_busy[slot] = SLOT_FREE;

	/* Succeeded: the slot is free again. */
	return 0;
}

/*
 * Queues one link loss.
 *
 * The WLAN layer needs to hear of a lost link once, whatever number of
 * causes the driver sees before the poll delivers the first.  A later loss
 * merges into the one still waiting and the first error and generation stay.
 */
int
drv_mt792x_report_link_loss(
	struct mt792x_report_queue *queue,
	uint64_t generation,
	int error)
{
	struct mt792x_report report;
	int status;

	/* Refuses a missing queue. */
	if (queue == NULL)
		return EINVAL;

	/* Merges into the link loss that is still waiting. */
	if (queue->link_loss_queued != 0)
		return 0;

	/* Builds the report from the arguments of the WLAN entry point. */
	kern_memset(&report, 0, sizeof(report));
	report.kind = MT792X_REPORT_LINK_LOSS;
	report.generation = generation;
	report.error = error;

	/* Adds the report at the tail. */
	status = report_push(queue, &report);
	if (status != 0)
		return status;

	/* Remembers that a link loss waits, so a second one merges. */
	queue->link_loss_queued = 1;

	/* Succeeded: the link loss is queued. */
	return 0;
}

/*
 * Queues the end of one channel's scan.
 *
 * The scan-done event reaches the driver ahead of the frames of the same
 * poll, which are queued as they are read; queuing the end here puts it in
 * the report order, behind them, so the WLAN layer sees every beacon of the
 * dwell before the channel is over.
 */
int
drv_mt792x_report_scan_done(
	struct mt792x_report_queue *queue,
	uint64_t generation,
	uint32_t step)
{
	struct mt792x_report report;

	/* Refuses a missing queue. */
	if (queue == NULL)
		return EINVAL;

	/* Builds the report from the arguments of the WLAN entry point. */
	kern_memset(&report, 0, sizeof(report));
	report.kind = MT792X_REPORT_SCAN_DONE;
	report.generation = generation;
	report.step = step;

	/* Adds the report at the tail. */
	return report_push(queue, &report);
}

/*
 * Takes the oldest report.
 *
 * A frame's slot stays queued, so its bytes stay valid, until the report is
 * released.  A taken link loss lets the next one queue anew.
 */
int
drv_mt792x_report_take(
	struct mt792x_report_queue *queue,
	struct mt792x_report *report,
	const uint8_t **frame)
{
	const struct mt792x_report *oldest;
	int has_frame;

	/* Refuses missing arguments. */
	if (queue == NULL)
		return EINVAL;
	if (report == NULL)
		return EINVAL;
	if (frame == NULL)
		return EINVAL;

	/* Reports that nothing waits. */
	if (queue->entry_count == 0)
		return ENOENT;

	/* Copies the oldest entry out. */
	oldest = &queue->entries[queue->entry_head];
	*report = *oldest;

	/* Points a frame report at its slot's bytes. */
	*frame = NULL;
	has_frame = report_kind_has_frame(oldest->kind);
	if (has_frame != 0)
		*frame = queue->frames[oldest->slot];

	/* Lets a later link loss queue as a new entry. */
	if (oldest->kind == MT792X_REPORT_LINK_LOSS)
		queue->link_loss_queued = 0;

	/* Drops the entry from the circle. */
	queue->entry_head = (queue->entry_head + 1U) % MT792X_REPORT_ENTRY_MAX;
	queue->entry_count--;

	/* Succeeded: *report is the oldest report. */
	return 0;
}

/*
 * Releases what a taken report held.
 *
 * A frame report frees its slot; the other kinds hold nothing.
 */
int
drv_mt792x_report_release(
	struct mt792x_report_queue *queue,
	const struct mt792x_report *report)
{
	int has_frame;

	/* Refuses missing arguments. */
	if (queue == NULL)
		return EINVAL;
	if (report == NULL)
		return EINVAL;

	/* Holds nothing for a report that carried no frame. */
	has_frame = report_kind_has_frame(report->kind);
	if (has_frame == 0)
		return 0;

	/* Refuses a slot that is not queued: it is not held or was released. */
	if (report->slot >= MT792X_REPORT_FRAME_SLOTS)
		return EINVAL;
	if (queue->slot_busy[report->slot] != SLOT_QUEUED)
		return EINVAL;

	/* Frees the slot for a later frame. */
	queue->slot_busy[report->slot] = SLOT_FREE;

	/* Succeeded: the slot is free. */
	return 0;
}

/*
 * Reports how many reports wait.
 *
 * A missing queue has none.
 */
unsigned
drv_mt792x_report_pending(
	const struct mt792x_report_queue *queue)
{
	/* A missing queue has no report. */
	if (queue == NULL)
		return 0;

	/* Reports the number of entries in the circle. */
	return queue->entry_count;
}

/* Adds one entry at the tail of the circle, or says that it is full. */
static int
report_push(
	struct mt792x_report_queue *queue,
	const struct mt792x_report *report)
{
	unsigned tail;

	/* Refuses an entry when the circle is full. */
	if (queue->entry_count >= MT792X_REPORT_ENTRY_MAX)
		return ENOBUFS;

	/* Stores the entry after the newest one. */
	tail = (queue->entry_head + queue->entry_count) % MT792X_REPORT_ENTRY_MAX;
	queue->entries[tail] = *report;
	queue->entry_count++;

	/* Succeeded: the entry is the newest. */
	return 0;
}

/* Tells whether a report kind names a frame in a slot. */
static int
report_kind_has_frame(
	enum mt792x_report_kind kind)
{
	/* A received frame has a slot. */
	if (kind == MT792X_REPORT_FRAME)
		return 1;

	/* A frame received during a scan has a slot. */
	if (kind == MT792X_REPORT_SCAN_FRAME)
		return 1;

	/* The other kinds carry no frame. */
	return 0;
}
