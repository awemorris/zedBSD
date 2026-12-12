/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bookkeeping of the MT792x WFDMA rings and their descriptors.
 *
 * A transmit ring is a circle of descriptors.  The driver owns the slots
 * from its reclaim index up to its CPU index; the chip owns the slots from
 * its DMA index up to the CPU index and moves the DMA index as it consumes
 * them.  The driver never writes a slot the chip still owns and never
 * reclaims past the chip's DMA index: every reclaim is checked against the
 * window the state allows.  A receive ring is armed whole and taken in
 * order.  Descriptors are 16 little-endian bytes.  Pure: the caller does the
 * MMIO and the DMA synchronization.
 */

#ifndef KERN_DRIVERS_MT792X_RING_H
#define KERN_DRIVERS_MT792X_RING_H

#include <stdint.h>

/* The size of one WFDMA descriptor in bytes. */
#define MT792X_DESC_SIZE 16U

/* The longest buffer one descriptor segment describes (a 14-bit length). */
#define MT792X_DESC_LENGTH_MAX 0x3fffU

/* The ring sizes this driver accepts. */
#define MT792X_RING_COUNT_MIN 2U
#define MT792X_RING_COUNT_MAX 4096U

/*
 * One transmit ring's indexes.
 *
 * cpu is the next slot the driver writes; reclaimed is the oldest slot the
 * chip may still own.  Used slots are (cpu - reclaimed) mod count; at most
 * count - 1 are used, so a full ring never looks empty.  Owned by the
 * controller, protected by its lifecycle lock.
 */
struct mt792x_tx_ring_state {
	uint16_t count;
	uint16_t cpu;
	uint16_t reclaimed;
	uint16_t reserved;
};

/*
 * One receive ring's indexes.
 *
 * next is the next slot the chip fills and the driver inspects.  Every slot
 * is armed except while the driver processes it.
 */
struct mt792x_rx_ring_state {
	uint16_t count;
	uint16_t next;
};

/* What one completed receive descriptor says. */
struct mt792x_rx_desc_info {
	uint16_t length;
	uint8_t last;
	uint8_t reserved;
	uint32_t info;
};

/*
 * Empties a transmit ring of count slots.  Returns 0, EINVAL for NULL or a
 * count outside MT792X_RING_COUNT_MIN..MT792X_RING_COUNT_MAX.
 */
int drv_mt792x_tx_ring_init(struct mt792x_tx_ring_state *ring, uint16_t count);

/* How many slots the driver may still reserve (count - 1 - used). */
uint16_t drv_mt792x_tx_ring_space(const struct mt792x_tx_ring_state *ring);

/* How many slots the chip may still own ((cpu - reclaimed) mod count). */
uint16_t drv_mt792x_tx_ring_used(const struct mt792x_tx_ring_state *ring);

/*
 * Hands out the slot at the CPU index and advances the CPU index.
 *
 * The caller writes the descriptor of *slot and then writes the new CPU
 * index (ring->cpu) to the chip.  Returns 0 with *slot written; ENOBUFS when
 * no slot is free; EINVAL for NULL.
 */
int drv_mt792x_tx_ring_reserve(struct mt792x_tx_ring_state *ring,
	uint16_t *slot);

/*
 * Reclaims the slots the chip has consumed, up to its DMA index.
 *
 * dma_index must lie in the window from reclaimed to cpu (both included,
 * modulo count).  The slots [reclaimed, dma_index) are reclaimed: *first
 * gets the old reclaimed index and *reclaimed_count their number (0 when
 * dma_index equals reclaimed).  Returns 0; ERANGE when dma_index is outside
 * the window or not below count (nothing changes, outputs not written);
 * EINVAL for NULL.
 */
int drv_mt792x_tx_ring_reclaim_to(struct mt792x_tx_ring_state *ring,
	uint16_t dma_index, uint16_t *first, uint16_t *reclaimed_count);

/* Resets a receive ring of count slots to slot 0.  Same errors as tx init. */
int drv_mt792x_rx_ring_init(struct mt792x_rx_ring_state *ring, uint16_t count);

/*
 * The CPU index to write after (re)arming: the slot before next.
 */
uint16_t drv_mt792x_rx_ring_cpu_index(const struct mt792x_rx_ring_state *ring);

/* Advances next by one slot after the driver re-armed the slot at next. */
void drv_mt792x_rx_ring_advance(struct mt792x_rx_ring_state *ring);

/*
 * Writes a transmit descriptor: one segment at address of length bytes,
 * marked last, DMA-done clear, the other words zero.  Returns 0; EINVAL for
 * NULL, length 0 or above MT792X_DESC_LENGTH_MAX.
 */
int drv_mt792x_desc_tx_encode(uint8_t desc[MT792X_DESC_SIZE], uint32_t address,
	uint16_t length);

/*
 * Tests whether the chip has finished a transmit descriptor (DMA-done set).
 */
int drv_mt792x_desc_tx_done(const uint8_t desc[MT792X_DESC_SIZE]);

/*
 * Arms a receive descriptor with a buffer at address of buffer_length bytes
 * (DMA-done clear, the length field holding buffer_length).  Returns 0;
 * EINVAL for NULL, a zero length or one above MT792X_DESC_LENGTH_MAX.
 */
int drv_mt792x_desc_rx_arm(uint8_t desc[MT792X_DESC_SIZE], uint32_t address,
	uint16_t buffer_length);

/*
 * Reads a receive descriptor the chip may have filled.
 *
 * Returns 0 with *info written when DMA-done is set, the length is nonzero
 * and not above buffer_length; EAGAIN when DMA-done is clear (not filled
 * yet); EMSGSIZE when the frame does not end in this buffer (last clear) and
 * EINVAL when the length is 0 or above buffer_length (in both cases *info is
 * written so the caller can count and re-arm).
 */
int drv_mt792x_desc_rx_decode(const uint8_t desc[MT792X_DESC_SIZE],
	uint16_t buffer_length, struct mt792x_rx_desc_info *info);

#endif
