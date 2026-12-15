/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_KLOG_HAL_LINE_H
#define KERN_KERN_KLOG_HAL_LINE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The lines the HAL prints, one character at a time, put together without a
 * lock.
 *
 * The HAL hands the kernel its text a character at a time, from any context
 * (a fault, an interrupt, a non-maskable interrupt), where the kernel log's
 * lock cannot be waited for.  Each CPU puts the characters it is given into
 * a slot of a small pool; a line that is complete (a newline, or a full slot)
 * waits in the pool until a holder of the log's lock moves it to the ring.
 * The pool is plain data over atomic operations, so the host can test it.
 */

/* The most bytes one line of the HAL keeps; a longer line is split. */
#define KLOG_HAL_LINE_BYTES 240U

/* How many lines can be built or can wait for the ring at one time. */
#if defined(__x86_64__) || defined(HAL_BOARD_RPI4) || defined(HAL_BOARD_RPI5)
#define KLOG_HAL_SLOTS 32U
#else
#define KLOG_HAL_SLOTS 8U
#endif

/* A slot nobody uses; this is the state of a pool that is all zero. */
#define KLOG_HAL_SLOT_FREE 0U

/* A slot a CPU is putting a line into. */
#define KLOG_HAL_SLOT_OPEN 1U

/* A slot that holds a complete line that waits for the ring. */
#define KLOG_HAL_SLOT_READY 2U

/*
 * One line of the HAL, being built or waiting for the ring.
 *
 * The slot is owned by the CPU that took it from FREE to OPEN until that CPU
 * marks it READY; from then on whoever drains the pool owns it until it is
 * FREE again.  The sequence orders the complete lines by the time they were
 * completed.
 */
struct klog_hal_slot {
	uint32_t state;
	uint32_t sequence;
	uint32_t used;
	char text[KLOG_HAL_LINE_BYTES];
};

/*
 * The slots of the pool, and the numbers that go with them.
 *
 * An all-zero pool (static storage) is an empty one.  The next sequence is
 * allowed to wrap; the lines are compared by their distance.  The lost
 * count is the characters that found no slot, taken by the next drain.
 */
struct klog_hal_pool {
	struct klog_hal_slot slots[KLOG_HAL_SLOTS];
	uint32_t next_sequence;
	uint32_t lost;
};

/*
 * Puts one character into the line a CPU is building.
 *
 * open holds the slot of the line plus one, or 0 when the CPU has no line
 * open; it belongs to the caller and is changed here.  Reports 1 when the
 * character completed the line (a newline, or the slot is full), which is
 * then ready to be drained; 0 otherwise, and also when no slot was free and
 * the character was lost.
 */
int
klog_hal_line_putc(
	struct klog_hal_pool *pool,
	uint8_t *open,
	int character);

/*
 * Hands every complete line, the oldest first, to append, and frees it.
 *
 * The caller holds the lock of the ring append writes to.  lost receives
 * the number of characters that found no slot since the last drain.  Reports
 * how many lines were handed over.
 */
size_t
klog_hal_line_drain(
	struct klog_hal_pool *pool,
	void (*append)(void *context, const char *bytes, size_t length),
	void *context,
	uint32_t *lost);

#endif
