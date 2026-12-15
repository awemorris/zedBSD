/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x driver's queue of reports to the WLAN layer.
 *
 * Received frames, transmit completions and link losses must reach the
 * WLAN layer through entry points that take the station's control gate, so
 * the driver may not call them while it holds its own lifecycle lock or
 * while it runs inside a radio method.  The receive and event paths
 * therefore only queue here, copying each frame into a slot of the queue;
 * the poll later delivers the queue with no driver lock held.  A frame slot
 * is reused only after its report was delivered, so ring buffers can be
 * re-armed, and rings torn down, at any time.  Pure: the owner (the
 * controller) serializes every call with its lifecycle lock.
 */

#ifndef KERN_DRIVERS_MT792X_REPORT_H
#define KERN_DRIVERS_MT792X_REPORT_H

#include <stddef.h>
#include <stdint.h>

/*
 * The queue's limits: entries (one per token, frame slot and link loss, so
 * a full token table and full frame slots always fit), frame slots, and
 * the largest frame a slot holds (the largest receive buffer plus the CCMP
 * header and MIC the driver puts back).
 */
#define MT792X_REPORT_FRAME_SLOTS 32U
#define MT792X_REPORT_FRAME_MAX 4112U
#define MT792X_REPORT_ENTRY_MAX 576U

/* What one queued report is. */
enum mt792x_report_kind {
	/* wlan_station_report_tx_complete() */
	MT792X_REPORT_TX_COMPLETE = 1,
	/* wlan_station_report_frame() */
	MT792X_REPORT_FRAME = 2,
	/* wlan_station_report_scan_frame() */
	MT792X_REPORT_SCAN_FRAME = 3,
	/* wlan_station_report_link_loss() */
	MT792X_REPORT_LINK_LOSS = 4,
	/* wlan_station_report_scan_channel_complete() */
	MT792X_REPORT_SCAN_DONE = 5
};

/*
 * One queued report: the arguments of the WLAN entry point its kind names.
 * For a frame, slot names the frame slot and length its bytes; the
 * security and signal fields are those of struct wlan_radio_rx_frame.  For a
 * scan done, generation is the scan's and step the index of the channel that
 * ended.
 */
struct mt792x_report {
	enum mt792x_report_kind kind;
	uint64_t generation;
	uint64_t cookie;
	uint64_t key_generation;
	uint64_t packet_number;
	int error;
	int32_t rssi_dbm;
	uint32_t step;
	uint16_t slot;
	uint16_t length;
	uint8_t acknowledged;
	uint8_t channel;
	uint8_t cipher;
	uint8_t decrypted;
	uint8_t key_index;
	uint8_t integrity_error;
	uint8_t reserved[2];
};

/*
 * The queue.  entries is a circle of entry_count reports from entry_head;
 * slot_busy marks frame slots handed out and not yet released.  The owner
 * allocates it (it is large) and keeps it for the controller's life.
 */
struct mt792x_report_queue {
	struct mt792x_report entries[MT792X_REPORT_ENTRY_MAX];
	unsigned entry_head;
	unsigned entry_count;
	uint8_t slot_busy[MT792X_REPORT_FRAME_SLOTS];
	uint8_t link_loss_queued;
	uint8_t reserved[3];
	uint8_t frames[MT792X_REPORT_FRAME_SLOTS][MT792X_REPORT_FRAME_MAX];
};

/* Empties the queue.  EINVAL for NULL. */
int drv_mt792x_report_init(struct mt792x_report_queue *queue);

/*
 * Queues a transmit completion.  Returns 0; ENOBUFS when the queue is full
 * (cannot happen while entries outnumber tokens and slots); EINVAL for NULL.
 */
int drv_mt792x_report_tx_complete(struct mt792x_report_queue *queue,
	uint64_t generation, uint64_t cookie, int acknowledged, int error);

/*
 * Hands out a free frame slot to copy one frame into.  Returns 0 with
 * *slot, *buffer (MT792X_REPORT_FRAME_MAX bytes); ENOBUFS when every slot
 * is busy (the caller leaves the frame on its ring and stops for this
 * poll); EINVAL for NULL.
 */
int drv_mt792x_report_frame_reserve(struct mt792x_report_queue *queue,
	uint16_t *slot, uint8_t **buffer);

/*
 * Queues the frame of a reserved slot.  report->kind must be FRAME or
 * SCAN_FRAME and report->slot the reserved slot; length at most
 * MT792X_REPORT_FRAME_MAX.  Returns 0; EINVAL for NULL, a wrong kind, a slot
 * not reserved or a bad length (the slot is then released); ENOBUFS when the
 * entries are full (the slot is released).
 */
int drv_mt792x_report_frame_commit(struct mt792x_report_queue *queue,
	const struct mt792x_report *report);

/* Gives back a reserved slot without queuing it.  EINVAL for a bad slot. */
int drv_mt792x_report_frame_cancel(struct mt792x_report_queue *queue,
	uint16_t slot);

/*
 * Queues one link loss.  A second loss while one is queued and not yet
 * taken is merged into it (the first error and generation stay).  Returns
 * 0; ENOBUFS when full; EINVAL for NULL.
 */
int drv_mt792x_report_link_loss(struct mt792x_report_queue *queue,
	uint64_t generation, int error);

/*
 * Queues the end of one channel's scan, behind the frames queued before it:
 * the WLAN layer hears of the channel's end only after it heard of the
 * beacons that came in before it.  Returns 0; ENOBUFS when full; EINVAL for
 * NULL.
 */
int drv_mt792x_report_scan_done(struct mt792x_report_queue *queue,
	uint64_t generation, uint32_t step);

/*
 * Takes the oldest report.  For a frame, *frame points at its slot, which
 * stays reserved until drv_mt792x_report_release().  Returns 0; ENOENT when
 * empty; EINVAL for NULL.
 */
int drv_mt792x_report_take(struct mt792x_report_queue *queue,
	struct mt792x_report *report, const uint8_t **frame);

/*
 * Releases what a taken report held (its frame slot).  Call after the WLAN
 * entry point returned.  EINVAL for NULL or a frame report whose slot is
 * not reserved.
 */
int drv_mt792x_report_release(struct mt792x_report_queue *queue,
	const struct mt792x_report *report);

/* How many reports wait.  0 for NULL. */
unsigned drv_mt792x_report_pending(const struct mt792x_report_queue *queue);

#endif
