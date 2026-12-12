/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x ring bookkeeping and descriptor codecs.
 *
 * A transmit ring is tracked by two indexes of the driver, the CPU index
 * (the next slot to fill) and the reclaimed index (the oldest slot the chip
 * may still own).  The chip reports how far it has consumed as its DMA
 * index; a reclaim moves the reclaimed index to the DMA index only when
 * that index lies inside the window the driver's own indexes allow, so a
 * stale or corrupt DMA index frees nothing.  A receive ring is a circle
 * armed whole, of which only the next index moves.
 *
 * Declared in mt792x-ring.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-ring.h"

/*
 * The byte offsets of a descriptor's four little-endian words: the buffer
 * address, the control word, the second buffer address and the info word.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/dma.h
 * (struct mt76_desc)
 */
#define DESC_OFFSET_ADDRESS 0U
#define DESC_OFFSET_CONTROL 4U
#define DESC_OFFSET_ADDRESS2 8U
#define DESC_OFFSET_INFO 12U

/*
 * The fields of the control word: the first segment's length, the mark of
 * the last segment of a packet, and the chip's done mark.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/dma.h
 * (MT_DMA_CTL_SD_LEN0, MT_DMA_CTL_LAST_SEC0, MT_DMA_CTL_DMA_DONE)
 */
#define DESC_CONTROL_LENGTH_SHIFT 16U
#define DESC_CONTROL_LAST 0x40000000UL
#define DESC_CONTROL_DONE 0x80000000UL

/* Steps a ring index to the next slot, with the wrap after the last. */
static uint16_t ring_next(uint16_t index, uint16_t count);

/*
 * Empties a transmit ring of count slots.
 *
 * Both indexes start at slot 0, so the ring holds nothing and the driver
 * may fill count - 1 slots.
 */
int
drv_mt792x_tx_ring_init(
	struct mt792x_tx_ring_state *ring,
	uint16_t count)
{
	/* Refuses a missing ring or a size the driver does not accept. */
	if (ring == NULL)
		return EINVAL;
	if (count < MT792X_RING_COUNT_MIN)
		return EINVAL;
	if (count > MT792X_RING_COUNT_MAX)
		return EINVAL;

	/* Starts the ring empty. */
	ring->count = count;
	ring->cpu = 0;
	ring->reclaimed = 0;
	ring->reserved = 0;

	/* Succeeded: the ring is empty. */
	return 0;
}

/*
 * Reports how many slots the driver may still reserve.
 *
 * One slot is always kept unused so a full ring never looks empty.
 */
uint16_t
drv_mt792x_tx_ring_space(
	const struct mt792x_tx_ring_state *ring)
{
	uint16_t used;

	/* An absent or uninitialized ring has no space. */
	if (ring == NULL)
		return 0;
	if (ring->count < MT792X_RING_COUNT_MIN)
		return 0;

	/* Counts the slots the chip may still own. */
	used = drv_mt792x_tx_ring_used(ring);

	/* Reports what is left of the count - 1 usable slots. */
	return (uint16_t)(ring->count - 1U - used);
}

/*
 * Reports how many slots the chip may still own.
 *
 * That is the distance from the reclaimed index to the CPU index, taken
 * modulo the ring size.
 */
uint16_t
drv_mt792x_tx_ring_used(
	const struct mt792x_tx_ring_state *ring)
{
	unsigned used;

	/* An absent or uninitialized ring owns nothing. */
	if (ring == NULL)
		return 0;
	if (ring->count < MT792X_RING_COUNT_MIN)
		return 0;

	/* Measures the distance, adding one lap so the difference is not negative. */
	used = ((unsigned)ring->cpu + (unsigned)ring->count - (unsigned)ring->reclaimed) %
		(unsigned)ring->count;

	/* Reports the distance. */
	return (uint16_t)used;
}

/*
 * Hands out the slot at the CPU index and advances the CPU index.
 *
 * The slot is the one the caller writes next; the caller then writes the
 * new CPU index to the chip.
 */
int
drv_mt792x_tx_ring_reserve(
	struct mt792x_tx_ring_state *ring,
	uint16_t *slot)
{
	uint16_t space;

	/* Refuses missing arguments. */
	if (ring == NULL)
		return EINVAL;
	if (slot == NULL)
		return EINVAL;

	/* Counts the slots still free. */
	space = drv_mt792x_tx_ring_space(ring);

	/* Refuses when every usable slot is in use. */
	if (space == 0)
		return ENOBUFS;

	/* Gives out the slot at the CPU index and moves the CPU index past it. */
	*slot = ring->cpu;
	ring->cpu = ring_next(ring->cpu, ring->count);

	/* Succeeded: *slot is the slot to fill. */
	return 0;
}

/*
 * Reclaims the slots the chip has consumed, up to its DMA index.
 *
 * The DMA index is accepted only inside the window from the reclaimed
 * index to the CPU index.  Anything outside it, a value from before the
 * reclaimed index included, is a stale or corrupt reading and changes
 * nothing.
 */
int
drv_mt792x_tx_ring_reclaim_to(
	struct mt792x_tx_ring_state *ring,
	uint16_t dma_index,
	uint16_t *first,
	uint16_t *reclaimed_count)
{
	uint16_t used;
	unsigned distance;

	/* Refuses missing arguments. */
	if (ring == NULL)
		return EINVAL;
	if (first == NULL)
		return EINVAL;
	if (reclaimed_count == NULL)
		return EINVAL;
	if (ring->count < MT792X_RING_COUNT_MIN)
		return EINVAL;

	/* Refuses an index that is not a slot of this ring. */
	if (dma_index >= ring->count)
		return ERANGE;

	/*
	 * Measures how far the DMA index is ahead of the reclaimed index and how
	 * far the CPU index is; the DMA index may not be ahead of the CPU index.
	 */
	used = drv_mt792x_tx_ring_used(ring);
	distance = ((unsigned)dma_index + (unsigned)ring->count - (unsigned)ring->reclaimed) %
		(unsigned)ring->count;
	if (distance > (unsigned)used)
		return ERANGE;

	/* Reports the slots given back and moves the reclaimed index to the DMA index. */
	*first = ring->reclaimed;
	*reclaimed_count = (uint16_t)distance;
	ring->reclaimed = dma_index;

	/* Succeeded: the slots [first, first + count) are the driver's again. */
	return 0;
}

/*
 * Resets a receive ring of count slots to slot 0.
 *
 * The caller arms every slot afterwards.
 */
int
drv_mt792x_rx_ring_init(
	struct mt792x_rx_ring_state *ring,
	uint16_t count)
{
	/* Refuses a missing ring or a size the driver does not accept. */
	if (ring == NULL)
		return EINVAL;
	if (count < MT792X_RING_COUNT_MIN)
		return EINVAL;
	if (count > MT792X_RING_COUNT_MAX)
		return EINVAL;

	/* Starts at slot 0. */
	ring->count = count;
	ring->next = 0;

	/* Succeeded: the ring starts at slot 0. */
	return 0;
}

/*
 * Gives the CPU index to write after (re)arming.
 *
 * Every slot is armed, so the chip may fill all of them but the one the
 * driver inspects next; that one's predecessor is the last slot handed over.
 */
uint16_t
drv_mt792x_rx_ring_cpu_index(
	const struct mt792x_rx_ring_state *ring)
{
	unsigned index;

	/* An absent or uninitialized ring has no slot before slot 0. */
	if (ring == NULL)
		return 0;
	if (ring->count < MT792X_RING_COUNT_MIN)
		return 0;

	/* Steps back one slot from next, with a wrap. */
	index = ((unsigned)ring->next + (unsigned)ring->count - 1U) % (unsigned)ring->count;

	/* Reports the slot before next. */
	return (uint16_t)index;
}

/*
 * Advances next by one slot.
 *
 * Called after the driver processed the slot at next and armed it again.
 */
void
drv_mt792x_rx_ring_advance(
	struct mt792x_rx_ring_state *ring)
{
	/* Ignores an absent or uninitialized ring. */
	if (ring == NULL)
		return;
	if (ring->count < MT792X_RING_COUNT_MIN)
		return;

	/* Moves to the next slot, wrapping after the last. */
	ring->next = ring_next(ring->next, ring->count);
}

/*
 * Writes a transmit descriptor of one segment.
 *
 * The segment is the whole packet (last mark set) and the chip's done mark
 * is clear: the chip sets it when it has taken the packet.
 */
int
drv_mt792x_desc_tx_encode(
	uint8_t desc[MT792X_DESC_SIZE],
	uint32_t address,
	uint16_t length)
{
	uint32_t control;

	/* Refuses a missing descriptor or a length the field cannot hold. */
	if (desc == NULL)
		return EINVAL;
	if (length == 0)
		return EINVAL;
	if (length > MT792X_DESC_LENGTH_MAX)
		return EINVAL;

	/* Builds the control word: the segment length and the last mark. */
	control = ((uint32_t)length << DESC_CONTROL_LENGTH_SHIFT) | DESC_CONTROL_LAST;

	/* Writes the four words; the second address and the info word stay zero. */
	mt792x_le32_store(desc + DESC_OFFSET_ADDRESS, address);
	mt792x_le32_store(desc + DESC_OFFSET_CONTROL, control);
	mt792x_le32_store(desc + DESC_OFFSET_ADDRESS2, 0);
	mt792x_le32_store(desc + DESC_OFFSET_INFO, 0);

	/* Succeeded: the descriptor is ready for the chip. */
	return 0;
}

/*
 * Tests whether the chip has finished a transmit descriptor.
 *
 * The chip sets the done mark in the control word when it has consumed the
 * descriptor.
 */
int
drv_mt792x_desc_tx_done(
	const uint8_t desc[MT792X_DESC_SIZE])
{
	uint32_t control;

	/* A missing descriptor is not done. */
	if (desc == NULL)
		return 0;

	/* Reads the control word the chip writes. */
	control = mt792x_le32_load(desc + DESC_OFFSET_CONTROL);

	/* Reports a descriptor the chip finished. */
	if ((control & DESC_CONTROL_DONE) != 0)
		return 1;

	/* Reports a descriptor the chip still owns. */
	return 0;
}

/*
 * Arms a receive descriptor with an empty buffer.
 *
 * The length field holds the buffer's size and the done mark is clear: the
 * chip rewrites the length with the frame's size and sets the mark when it
 * has filled the buffer.
 */
int
drv_mt792x_desc_rx_arm(
	uint8_t desc[MT792X_DESC_SIZE],
	uint32_t address,
	uint16_t buffer_length)
{
	uint32_t control;

	/* Refuses a missing descriptor or a length the field cannot hold. */
	if (desc == NULL)
		return EINVAL;
	if (buffer_length == 0)
		return EINVAL;
	if (buffer_length > MT792X_DESC_LENGTH_MAX)
		return EINVAL;

	/* Builds the control word: the buffer size, nothing else. */
	control = (uint32_t)buffer_length << DESC_CONTROL_LENGTH_SHIFT;

	/* Writes the four words; the second address and the info word stay zero. */
	mt792x_le32_store(desc + DESC_OFFSET_ADDRESS, address);
	mt792x_le32_store(desc + DESC_OFFSET_CONTROL, control);
	mt792x_le32_store(desc + DESC_OFFSET_ADDRESS2, 0);
	mt792x_le32_store(desc + DESC_OFFSET_INFO, 0);

	/* Succeeded: the descriptor is armed. */
	return 0;
}

/*
 * Reads a receive descriptor the chip may have filled.
 *
 * The chip owns the descriptor until its done mark is set; nothing in it is
 * read before that.  A length of 0 or longer than the buffer is a corrupt
 * descriptor, and a frame that does not end in this buffer is one this
 * driver does not take; both still report what was read so the caller can
 * count the drop and re-arm the slot.
 */
int
drv_mt792x_desc_rx_decode(
	const uint8_t desc[MT792X_DESC_SIZE],
	uint16_t buffer_length,
	struct mt792x_rx_desc_info *info)
{
	uint32_t control;
	uint32_t length;

	/* Refuses missing arguments. */
	if (desc == NULL)
		return EINVAL;
	if (info == NULL)
		return EINVAL;

	/* Reads the control word the chip writes. */
	control = mt792x_le32_load(desc + DESC_OFFSET_CONTROL);

	/* Reports a descriptor the chip has not filled yet; nothing is written. */
	if ((control & DESC_CONTROL_DONE) == 0)
		return EAGAIN;

	/* Reports what the chip wrote. */
	length = (control >> DESC_CONTROL_LENGTH_SHIFT) & MT792X_DESC_LENGTH_MAX;
	info->length = (uint16_t)length;
	info->last = 0;
	if ((control & DESC_CONTROL_LAST) != 0)
		info->last = 1;
	info->reserved = 0;
	info->info = mt792x_le32_load(desc + DESC_OFFSET_INFO);

	/* Refuses an empty frame and a frame longer than its buffer. */
	if (length == 0)
		return EINVAL;
	if (length > buffer_length)
		return EINVAL;

	/* Refuses a frame that continues in another buffer. */
	if (info->last == 0)
		return EMSGSIZE;

	/* Succeeded: *info describes one whole frame. */
	return 0;
}

/* Steps a ring index to the next slot, with the wrap after the last. */
static uint16_t
ring_next(
	uint16_t index,
	uint16_t count)
{
	unsigned next;

	/* Moves one slot forward. */
	next = (unsigned)index + 1U;

	/* Wraps after the last slot. */
	if (next >= (unsigned)count)
		next = 0;

	/* Reports the slot after index. */
	return (uint16_t)next;
}
