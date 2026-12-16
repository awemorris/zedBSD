/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DMA streams of the Intel ACE audio driver.
 *
 * A stream is a register block of the controller that moves a ring of
 * samples through a list of buffer descriptors.  The driver takes one stream
 * for each direction when it sets up and keeps it until it detaches.  Only
 * the stream's position word is read without a lock; every other function
 * runs under the controller's mutex or, for the interrupt acknowledge, under
 * the interrupt lock.
 *
 * Procedure referenced: Linux 7.1 sound/soc/sof/intel/hda-stream.c
 * (hda_dsp_stream_hw_params, hda_dsp_stream_trigger, hda_dsp_stream_check,
 * hda_dsp_stream_init) and sound/hda/core/device.c
 * (snd_hdac_calc_stream_format).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include "ace-regs.h"
#include "ace-stream.h"

/*
 * The size and the alignment of a buffer descriptor list, and the size of
 * one entry, in bytes.  The list holds one entry for each fragment, so the
 * size fixes the most fragments a ring can have.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Buffer
 * Descriptor List and Buffer Descriptor List Entry.
 */
#define STREAM_BDL_BYTES 4096U
#define STREAM_BDL_ALIGN 128U
#define STREAM_BDL_ENTRY_BYTES 16U

/*
 * The fewest and the most fragments of a ring, and the unit the size of a
 * fragment is a multiple of.  The controller needs at least two entries in
 * the list; the most is what a list of STREAM_BDL_BYTES holds.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Buffer
 * Descriptor List Entry and Stream Descriptor Last Valid Index.
 */
#define STREAM_FRAGMENTS_MIN 2U
#define STREAM_FRAGMENTS_MAX 256U
#define STREAM_FRAGMENT_UNIT 128U

/*
 * The largest ring in bytes.  A frozen position is a byte offset inside the
 * ring and shares the word with the live mark, which is bit 31, so the ring
 * stays below it.
 */
#define STREAM_RING_MAX 0x7fffffffU

/*
 * The offsets of the three parts of a buffer descriptor list entry, the
 * 64-bit address, the 32-bit length and the 32-bit flags, and the flag that
 * asks for an interrupt when the entry's buffer is done.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Buffer
 * Descriptor List Entry.
 */
#define STREAM_BDL_ADDRESS_OFFSET 0U
#define STREAM_BDL_LENGTH_OFFSET 8U
#define STREAM_BDL_FLAGS_OFFSET 12U
#define STREAM_BDL_IOC 0x00000001U

/*
 * The interrupt enable bits of the first byte of the stream control register:
 * a completed buffer, a FIFO error and a descriptor error.  The stream number
 * is in the third byte of the register, in its upper four bits.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Stream
 * Descriptor Control; Linux 7.1 include/sound/hda_register.h (SD_INT_MASK).
 */
#define STREAM_CTL_INT_ENABLE 0x1cU
#define STREAM_CTL_TAG_OFFSET 2U
#define STREAM_CTL_TAG_BYTE_SHIFT 4U
#define STREAM_CTL_TAG_BYTE_MASK 0xf0U

/*
 * The time a stream may take to start, to stop and to enter or leave reset,
 * and how often its control register is looked at, in microseconds.  A
 * stream finishes the frame it is on before it stops, which is far below the
 * stop time.  The reset times are those of the HDA core; the others are
 * chosen to be far above what the hardware needs.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Stream
 * Descriptor Control (the stream reset bit); Linux 7.1
 * sound/hda/core/stream.c (snd_hdac_stream_reset: a poll step of 3
 * microseconds, a limit of 300 microseconds and a hold of 3 microseconds
 * for each of the two reset handshakes).
 */
#define STREAM_RUN_POLL_US 10U
#define STREAM_RUN_TIMEOUT_US 1000U
#define STREAM_RESET_POLL_US 3U
#define STREAM_RESET_TIMEOUT_US 300U
#define STREAM_RESET_HOLD_US 3U

/*
 * The most channels the format value can carry: the field holds the count
 * less one in four bits.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Stream
 * Format (CHAN).
 */
#define STREAM_FORMAT_CHANNELS_MAX 16U

/*
 * One sample rate the format value can carry and the rate fields that
 * encode it: bit 14 selects the 44.1 kHz base, bits 13:11 are the multiplier
 * less one and bits 10:8 are the divider less one.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Stream
 * Format; Linux 7.1 sound/hda/core/device.c (snd_hdac_calc_stream_format).
 */
struct stream_rate {
	unsigned rate;
	uint16_t code;
};

/*
 * One sample width the format value can carry and the bit field that
 * encodes it, in the position of bits 6:4.
 *
 * Value(s) referenced: High Definition Audio Specification 1.0a, Stream
 * Format (BITS).
 */
struct stream_bits {
	unsigned bits;
	uint16_t code;
};

/*
 * The sample rates the format value can carry, from the 48 kHz and 44.1 kHz
 * bases with the multipliers and dividers that real rates use.  The table is
 * constant and lives for the whole run.
 */
static const struct stream_rate stream_rates[] = {
	{ 8000U, 0x0500U },
	{ 11025U, 0x4300U },
	{ 16000U, 0x0200U },
	{ 22050U, 0x4100U },
	{ 32000U, 0x0a00U },
	{ 44100U, 0x4000U },
	{ 48000U, 0x0000U },
	{ 88200U, 0x4800U },
	{ 96000U, 0x0800U },
	{ 176400U, 0x5800U },
	{ 192000U, 0x1800U }
};

/*
 * The sample widths the format value can carry.  The table is constant and
 * lives for the whole run.
 */
static const struct stream_bits stream_widths[] = {
	{ 8U, 0x0000U },
	{ 16U, 0x0010U },
	{ 20U, 0x0020U },
	{ 24U, 0x0030U },
	{ 32U, 0x0040U }
};

/* Tells whether the table has every operation this file needs. */
static int ace_stream_io_complete(const struct drv_ace_io *io);

/* Returns the offset of a stream's register from the start of the controller. */
static uint32_t ace_stream_reg(const struct ace_stream *stream, uint32_t reg);

/* Writes a little-endian 32-bit value into a buffer descriptor list. */
static void ace_stream_put32(uint8_t *bytes, uint32_t value);

/* Freezes the position word at a fragment of the prepared ring. */
static void ace_stream_freeze_word(struct ace_stream *stream, uint32_t fragment);

/* Clears bits of the control register's first byte and waits for them. */
static int ace_stream_ctl_clear(struct ace_stream *stream, uint8_t bits, unsigned timeout_us);

/* Sets bits of the control register's first byte. */
static void ace_stream_ctl_set(struct ace_stream *stream, uint8_t bits);

/* Puts the stream's descriptor through the reset handshake. */
static int ace_stream_reset(struct ace_stream *stream);

/* Programs the stream number, the ring, the list and the interrupt enables. */
static void ace_stream_program(struct ace_stream *stream);

/*
 * Initialises the stream pool.
 *
 * The numbers of input and output streams are decoded from the global
 * capabilities value with masks.  A controller that has none of either kind
 * is refused, because the driver takes one stream of each direction.
 */
int
ace_stream_pool_init(
	struct ace_stream_pool *pool,
	const struct drv_ace_io *io,
	uint16_t gcap,
	struct drv_dma_device *dma)
{
	unsigned iss;
	unsigned oss;
	int complete;

	/* Refuses a missing pool, hardware port or DMA device. */
	if (pool == NULL)
		return EINVAL;
	if (io == NULL)
		return EINVAL;
	if (dma == NULL)
		return EINVAL;

	/* Refuses a hardware port that lacks an operation the streams use. */
	complete = ace_stream_io_complete(io);
	if (complete == 0)
		return EINVAL;

	/* Decodes the numbers of input and output streams. */
	iss = (unsigned)((gcap & ACE_GCAP_ISS_MASK) >> ACE_GCAP_ISS_SHIFT);
	oss = (unsigned)((gcap & ACE_GCAP_OSS_MASK) >> ACE_GCAP_OSS_SHIFT);

	/* Refuses a controller that cannot play or cannot record. */
	if (iss == 0)
		return ENODEV;
	if (oss == 0)
		return ENODEV;

	/* Starts the pool with no stream taken. */
	kern_memset(pool, 0, sizeof(*pool));
	pool->io = io;
	pool->dma = dma;
	pool->iss = iss;
	pool->oss = oss;

	/* Succeeded: the pool knows the stream counts and holds no stream. */
	return 0;
}

/*
 * Takes the stream of a direction and its descriptor list memory.
 *
 * Input streams come first in the controller's array, so the recording
 * stream is index 0 and the playback stream is the first one after the input
 * streams.  The tag of each is 1, the first tag of its direction.
 */
int
ace_stream_get(
	struct ace_stream_pool *pool,
	int capture,
	struct ace_stream **stream)
{
	struct ace_stream *taken;
	unsigned direction;
	int error;

	/* Refuses a pool that was not initialised or a missing result. */
	if (pool == NULL)
		return EINVAL;
	if (pool->io == NULL)
		return EINVAL;
	if (stream == NULL)
		return EINVAL;

	/* Picks the direction's slot and refuses a stream already taken. */
	direction = 0;
	if (capture != 0)
		direction = 1;
	if (pool->taken[direction] != 0)
		return EBUSY;
	taken = &pool->stream[direction];

	/*
	 * Allocates the descriptor list memory.  The clear leaves the stream
	 * unprepared with its position frozen at 0, an empty ring.
	 */
	kern_memset(taken, 0, sizeof(*taken));
	error = drv_dma_alloc_coherent(pool->dma,
				       STREAM_BDL_BYTES,
				       STREAM_BDL_ALIGN,
				       &taken->bdl);
	if (error != 0) {
		kern_memset(taken, 0, sizeof(*taken));

		return ENOMEM;
	}

	/* Clears the list so no entry is valid before a prepare fills it. */
	kern_memset(taken->bdl.address, 0, STREAM_BDL_BYTES);

	/* Names the stream: its place in the array, its tag and its direction. */
	taken->io = pool->io;
	taken->capture = 0;
	taken->index = pool->iss;
	if (capture != 0) {
		taken->capture = 1;
		taken->index = 0;
	}
	taken->tag = 1;

	/* Publishes the stream. */
	pool->taken[direction] = 1;
	*stream = taken;

	/* Succeeded: the caller owns the stream until it puts it back. */
	return 0;
}

/*
 * Returns a stream and frees its descriptor list memory.
 *
 * A pointer that is not one of the pool's two streams, or a stream that is
 * not taken, is ignored.
 */
void
ace_stream_put(
	struct ace_stream_pool *pool,
	struct ace_stream *stream)
{
	unsigned direction;

	/* Ignores a missing pool or stream. */
	if (pool == NULL)
		return;
	if (stream == NULL)
		return;

	/* Finds the slot the stream belongs to and ignores any other pointer. */
	if (stream == &pool->stream[0]) {
		direction = 0;
	} else if (stream == &pool->stream[1]) {
		direction = 1;
	} else {
		return;
	}

	/* Ignores a stream that is not taken. */
	if (pool->taken[direction] == 0)
		return;

	/* Frees the descriptor list memory and forgets the stream. */
	drv_dma_free_coherent(pool->dma, &stream->bdl);
	kern_memset(stream, 0, sizeof(*stream));
	pool->taken[direction] = 0;
}

/*
 * Sets up a stream to play or record a ring.
 *
 * The arguments are checked first, before the hardware is touched.  The
 * stream is then stopped, its status is cleared and it goes through the reset
 * handshake, which also clears the position counter.  The list is rebuilt
 * from the first fragment the DMA must start at, the stream's registers are
 * written and the position word is frozen at that fragment.
 */
int
ace_stream_prepare(
	struct ace_stream *stream,
	const struct drv_dma_buffer *ring,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint16_t format_code,
	uint32_t first_fragment)
{
	uint64_t ring_bytes;
	uint64_t ring_end;
	uint32_t word;
	int error;

	/* Refuses a stream that was not taken or a missing ring. */
	if (stream == NULL)
		return EINVAL;
	if (stream->io == NULL)
		return EINVAL;
	if (ring == NULL)
		return EINVAL;

	/* Refuses a stream whose DMA runs: the list must not change under it. */
	word = atomic_load_acquire(&stream->position);
	if ((word & ACE_STREAM_POSITION_LIVE) != 0)
		return EINVAL;

	/* Refuses a fragment count the list cannot describe. */
	if (fragments < STREAM_FRAGMENTS_MIN)
		return EINVAL;
	if (fragments > STREAM_FRAGMENTS_MAX)
		return EINVAL;

	/* Refuses a fragment size that is not a whole number of units. */
	if (fragment_bytes == 0)
		return EINVAL;
	if ((fragment_bytes % STREAM_FRAGMENT_UNIT) != 0)
		return EINVAL;

	/* Refuses a first fragment outside the ring. */
	if (first_fragment >= fragments)
		return EINVAL;

	/* Refuses a ring that is too large for the position word. */
	ring_bytes = (uint64_t)fragment_bytes * fragments;
	if (ring_bytes > STREAM_RING_MAX)
		return EINVAL;

	/* Refuses a ring buffer that is too small or whose address is off. */
	if (ring->size < ring_bytes)
		return EINVAL;
	if ((ring->device_address % STREAM_FRAGMENT_UNIT) != 0)
		return EINVAL;
	ring_end = ring->device_address + ring_bytes;
	if (ring_end < ring->device_address)
		return EINVAL;

	/* Refuses a stream that has no room for a list of this size. */
	if (stream->bdl.address == NULL)
		return EINVAL;
	if (stream->bdl.size < (uint64_t)fragments * STREAM_BDL_ENTRY_BYTES)
		return EINVAL;

	/* Marks the stream unprepared until every step has succeeded. */
	stream->prepared = 0;

	/* Stops the stream and its interrupts and waits for the DMA to stop. */
	error = ace_stream_ctl_clear(stream,
				     (uint8_t)(ACE_SD_CTL_RUN |
					       STREAM_CTL_INT_ENABLE),
				     STREAM_RUN_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Clears the status bits, with an 8-bit write so the control stays. */
	stream->io->write8(stream->io->context,
			   ace_stream_reg(stream, ACE_SD_STS),
			   (uint8_t)ACE_SD_STS_EVENTS);

	/* Puts the descriptor through reset so its counters start from 0. */
	error = ace_stream_reset(stream);
	if (error != 0)
		return error;

	/* Points the stream at no list while the list is rebuilt. */
	stream->io->write32(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_BDLPL),
			    0);
	stream->io->write32(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_BDLPU),
			    0);

	/* Rebuilds the list, entry 0 at the fragment the DMA starts from. */
	error = ace_bdl_fill(stream->bdl.address,
			     stream->bdl.size,
			     ring->device_address,
			     fragment_bytes,
			     fragments,
			     first_fragment);
	if (error != 0)
		return error;

	/* Remembers the ring before the position word is published. */
	stream->fragment_bytes = fragment_bytes;
	stream->fragments = fragments;
	stream->ring_bytes = (uint32_t)ring_bytes;
	stream->first_fragment = first_fragment;
	stream->format = format_code;

	/* Writes the stream's registers and enables its interrupts. */
	ace_stream_program(stream);

	/* Freezes the position at the fragment the DMA will start from. */
	ace_stream_freeze_word(stream, first_fragment);
	stream->prepared = 1;

	/* Succeeded: the stream is stopped and ready to start. */
	return 0;
}

/*
 * Starts the DMA.
 *
 * The run bit is set and then looked at; only when it is seen set does the
 * position word become live, so a reader never takes the hardware position
 * of a stream that is not running.  A stream that already runs is refused.
 */
int
ace_stream_start(
	struct ace_stream *stream)
{
	uint32_t word;
	int error;

	/* Refuses a missing or untaken stream. */
	if (stream == NULL)
		return EINVAL;
	if (stream->io == NULL)
		return EINVAL;

	/* Refuses a stream that was not prepared or already runs. */
	if (stream->prepared == 0)
		return EINVAL;
	word = atomic_load_acquire(&stream->position);
	if ((word & ACE_STREAM_POSITION_LIVE) != 0)
		return EINVAL;

	/* Starts the DMA and waits for the run bit to be seen. */
	ace_stream_ctl_set(stream, (uint8_t)ACE_SD_CTL_RUN);
	error = ace_io_poll8(stream->io,
			     ace_stream_reg(stream, ACE_SD_CTL),
			     ACE_SD_CTL_RUN,
			     ACE_SD_CTL_RUN,
			     STREAM_RUN_POLL_US,
			     STREAM_RUN_TIMEOUT_US);
	if (error != 0) {
		/* Takes the run bit back; the position word stays frozen. */
		(void)ace_stream_ctl_clear(stream,
					   (uint8_t)ACE_SD_CTL_RUN,
					   STREAM_RUN_TIMEOUT_US);

		return error;
	}

	/* Makes the position live from the fragment the DMA started at. */
	atomic_store_release(&stream->position,
			     ACE_STREAM_POSITION_LIVE | stream->first_fragment);

	/* Succeeded: the DMA runs and the position follows the hardware. */
	return 0;
}

/*
 * Freezes the position word without touching the hardware.
 *
 * The fragment is reduced modulo the fragment count.  A stream that was not
 * prepared has no ring, so its position freezes at 0.
 */
void
ace_stream_freeze(
	struct ace_stream *stream,
	uint32_t fragment)
{
	/* Ignores a missing stream. */
	if (stream == NULL)
		return;

	/* Replaces the word with the frozen offset. */
	ace_stream_freeze_word(stream, fragment);
}

/*
 * Stops the DMA after freezing the position.
 *
 * The word is frozen before the run bit is cleared, so a position read that
 * races the stop sees either the live word, with a hardware position that is
 * still inside the ring, or the frozen value; it never sees a live word once
 * the DMA is off.  The status bits are left for the caller to clear.  A run
 * bit that does not clear is cleared by resetting the stream; if even that
 * fails the function returns ETIMEDOUT with the stream left in reset.
 */
int
ace_stream_stop(
	struct ace_stream *stream,
	uint32_t freeze_fragment)
{
	int error;

	/* Refuses a missing or untaken stream. */
	if (stream == NULL)
		return EINVAL;
	if (stream->io == NULL)
		return EINVAL;

	/* Freezes the position first. */
	ace_stream_freeze_word(stream, freeze_fragment);

	/* Clears the run bit and waits for the DMA to stop. */
	error = ace_stream_ctl_clear(stream,
				     (uint8_t)ACE_SD_CTL_RUN,
				     STREAM_RUN_TIMEOUT_US);

	/*
	 * A run bit that stays set is cleared by resetting the stream, which
	 * stops its DMA, and waited for once more.  The reset is released
	 * afterwards when the run bit went down; otherwise the stream stays
	 * in reset and the caller holds the whole controller in reset.
	 */
	if (error != 0) {
		ace_stream_ctl_set(stream, (uint8_t)ACE_SD_CTL_SRST);
		error = ace_io_poll8(stream->io,
				     ace_stream_reg(stream, ACE_SD_CTL),
				     ACE_SD_CTL_RUN,
				     0,
				     STREAM_RUN_POLL_US,
				     STREAM_RUN_TIMEOUT_US);
		if (error != 0)
			return error;

		/* The run bit went down, so the reset is released again. */
		error = ace_stream_ctl_clear(stream,
					     (uint8_t)ACE_SD_CTL_SRST,
					     STREAM_RESET_TIMEOUT_US);
		if (error != 0)
			return error;
	}

	/* Succeeded: the DMA is off and the position is frozen. */
	return 0;
}

/*
 * Reads the stream position for the audio framework.
 *
 * It reads the word once with acquire ordering.  A frozen word is the
 * answer.  A live word names the fragment the DMA started at, and the
 * position is that fragment's byte offset plus what the DMA has moved,
 * modulo the ring.  The ring size and the fragment size were stored before
 * the live word was published and do not change while it is live.
 */
uint32_t
ace_stream_position(
	const struct ace_stream *stream)
{
	uint64_t offset;
	uint32_t word;
	uint32_t hardware;

	/* Reports 0 for a missing stream. */
	if (stream == NULL)
		return 0;

	/* Reads the word that tells whether the DMA runs. */
	word = atomic_load_acquire(&stream->position);

	/* Answers a frozen word as it is, without reading the hardware. */
	if ((word & ACE_STREAM_POSITION_LIVE) == 0)
		return word;

	/* Reports 0 for a live word with no ring behind it. */
	if (stream->ring_bytes == 0)
		return 0;

	/* Reads the position the DMA reached, taking a wild value as 0. */
	hardware = stream->io->read32(stream->io->context,
				      ACE_STREAM_DPIB(stream->index));
	if (hardware >= stream->ring_bytes)
		hardware = 0;

	/* Adds the byte offset the DMA started from and wraps at the ring. */
	offset = (uint64_t)(word & ~ACE_STREAM_POSITION_LIVE) *
	    stream->fragment_bytes;
	offset += hardware;

	/* Reports the position inside the ring. */
	return (uint32_t)(offset % stream->ring_bytes);
}

/*
 * Reads the link position of a stream for diagnostics.
 */
uint32_t
ace_stream_lpib(
	const struct ace_stream *stream)
{
	uint32_t position;

	/* Reports 0 for a missing stream. */
	if (stream == NULL)
		return 0;
	if (stream->io == NULL)
		return 0;

	/* Reads the link position register of the stream. */
	position = stream->io->read32(stream->io->context,
				      ace_stream_reg(stream, ACE_SD_LPIB));

	/* Reports the counter as the hardware gave it. */
	return position;
}

/*
 * Acknowledges the stream status bits of one interrupt.
 *
 * Only the interrupt bits of the streams the pool has taken are looked at;
 * their numbers are below 30 because each count is a four-bit field.
 * Each such stream's status is read and the event bits it showed are written
 * back as an 8-bit write, which clears them without touching the control
 * register next to it.
 */
unsigned
ace_stream_ack(
	struct ace_stream_pool *pool,
	uint32_t intsts,
	struct ace_stream_events *events)
{
	struct ace_stream *stream;
	unsigned direction;
	unsigned handled;
	uint32_t offset;
	uint8_t status;

	/* Reports nothing handled for a missing pool or event record. */
	if (pool == NULL)
		return 0;
	if (events == NULL)
		return 0;

	/* Starts with no event recorded. */
	kern_memset(events, 0, sizeof(*events));

	/* Acknowledges each taken stream whose interrupt bit is set. */
	handled = 0;
	for (direction = 0;
	     direction < 2U;
	     direction++) {
		if (pool->taken[direction] == 0)
			continue;
		stream = &pool->stream[direction];
		if ((intsts & (1U << stream->index)) == 0)
			continue;

		/* Reads the status the stream shows. */
		handled++;
		offset = ace_stream_reg(stream, ACE_SD_STS);
		status = pool->io->read8(pool->io->context, offset);

		/* Records what happened. */
		if ((status & ACE_SD_STS_BCIS) != 0)
			events->complete[direction] = 1;
		if ((status & (ACE_SD_STS_FIFOE | ACE_SD_STS_DESE)) != 0)
			events->error[direction] = 1;

		/* Clears the event bits that were seen, as an 8-bit write. */
		status = (uint8_t)(status & ACE_SD_STS_EVENTS);
		if (status != 0)
			pool->io->write8(pool->io->context, offset, status);
	}

	/* Reports how many streams had a bit set. */
	return handled;
}

/*
 * Computes the stream format value.
 *
 * The rate and the sample width are looked up in tables and the channel
 * count less one fills the low four bits.  The type bit stays 0 for PCM.
 */
int
ace_stream_format_code(
	unsigned rate,
	unsigned bits,
	unsigned channels,
	uint16_t *code)
{
	unsigned index;
	uint16_t value;
	int found;

	/* Refuses a missing result. */
	if (code == NULL)
		return EINVAL;

	/* Refuses a channel count the format cannot carry. */
	if (channels == 0)
		return ENOTSUP;
	if (channels > STREAM_FORMAT_CHANNELS_MAX)
		return ENOTSUP;

	/* Finds the rate fields of the sample rate. */
	value = 0;
	found = 0;
	for (index = 0;
	     index < sizeof(stream_rates) / sizeof(stream_rates[0]);
	     index++) {
		if (stream_rates[index].rate != rate)
			continue;
		value = (uint16_t)(value | stream_rates[index].code);
		found = 1;
		break;
	}
	if (found == 0)
		return ENOTSUP;

	/* Finds the width field of the sample width. */
	found = 0;
	for (index = 0;
	     index < sizeof(stream_widths) / sizeof(stream_widths[0]);
	     index++) {
		if (stream_widths[index].bits != bits)
			continue;
		value = (uint16_t)(value | stream_widths[index].code);
		found = 1;
		break;
	}
	if (found == 0)
		return ENOTSUP;

	/* Adds the channel count less one and publishes the value. */
	value = (uint16_t)(value | (channels - 1U));
	*code = value;

	/* Succeeded: *code is the format value. */
	return 0;
}

/*
 * Fills a buffer descriptor list with one entry per fragment.
 *
 * Entry i points at fragment (first_fragment + i) modulo the fragment count,
 * so entry 0 is the fragment the DMA starts from and the list covers the
 * whole ring once.  Every entry asks for an interrupt when its buffer is
 * done.  Nothing is written unless the whole list fits and the ring does not
 * run past the end of the address space.
 */
int
ace_bdl_fill(
	void *bdl,
	size_t bdl_size,
	uint64_t ring_bus,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint32_t first_fragment)
{
	uint8_t *entry;
	uint64_t ring_bytes;
	uint64_t address;
	uint64_t fragment;
	uint32_t index;

	/* Refuses a missing list or a size of 0. */
	if (bdl == NULL)
		return EINVAL;
	if (bdl_size == 0)
		return EINVAL;
	if (fragment_bytes == 0)
		return EINVAL;
	if (fragments == 0)
		return EINVAL;

	/* Refuses a first fragment outside the ring. */
	if (first_fragment >= fragments)
		return EINVAL;

	/* Refuses a list that does not fit in the memory it is given. */
	if ((uint64_t)fragments * STREAM_BDL_ENTRY_BYTES > bdl_size)
		return EINVAL;

	/* Refuses a ring that runs past the end of the address space. */
	ring_bytes = (uint64_t)fragments * fragment_bytes;
	if (ring_bus + ring_bytes < ring_bus)
		return EINVAL;

	/* Writes one entry for each fragment, starting at first_fragment. */
	entry = (uint8_t *)bdl;
	for (index = 0;
	     index < fragments;
	     index++) {
		fragment = ((uint64_t)first_fragment + index) % fragments;
		address = ring_bus + fragment * fragment_bytes;

		ace_stream_put32(entry + STREAM_BDL_ADDRESS_OFFSET,
				 (uint32_t)address);
		ace_stream_put32(entry + STREAM_BDL_ADDRESS_OFFSET + 4U,
				 (uint32_t)(address >> 32));
		ace_stream_put32(entry + STREAM_BDL_LENGTH_OFFSET,
				 fragment_bytes);
		ace_stream_put32(entry + STREAM_BDL_FLAGS_OFFSET,
				 STREAM_BDL_IOC);
		entry += STREAM_BDL_ENTRY_BYTES;
	}

	/* Succeeded: the list describes the whole ring. */
	return 0;
}

/*
 * Tells whether the table has every operation this file needs.
 */
static int
ace_stream_io_complete(
	const struct drv_ace_io *io)
{
	/* Refuses a table that lacks an access width or a short wait. */
	if (io->read8 == NULL)
		return 0;
	if (io->write8 == NULL)
		return 0;
	if (io->read16 == NULL)
		return 0;
	if (io->write16 == NULL)
		return 0;
	if (io->read32 == NULL)
		return 0;
	if (io->write32 == NULL)
		return 0;
	if (io->spin_us == NULL)
		return 0;
	if (io->sleep_us == NULL)
		return 0;
	if (io->now_us == NULL)
		return 0;

	/* Succeeded: every operation is there. */
	return 1;
}

/*
 * Returns the offset of a stream's register from the start of the controller.
 */
static uint32_t
ace_stream_reg(
	const struct ace_stream *stream,
	uint32_t reg)
{
	/* The register block of a stream starts at its place in the array. */
	return ACE_STREAM_REG(stream->index, reg);
}

/*
 * Writes a little-endian 32-bit value into a buffer descriptor list.
 */
static void
ace_stream_put32(
	uint8_t *bytes,
	uint32_t value)
{
	/* Stores the four bytes, lowest first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/*
 * Freezes the position word at a fragment of the prepared ring.
 *
 * The fragment is reduced modulo the fragment count and the word becomes
 * the byte offset of that fragment.  A stream with no ring freezes at 0.
 */
static void
ace_stream_freeze_word(
	struct ace_stream *stream,
	uint32_t fragment)
{
	uint64_t offset;

	/* Works out the byte offset of the fragment inside the ring. */
	offset = 0;
	if (stream->fragments != 0) {
		offset = (uint64_t)(fragment % stream->fragments) *
		    stream->fragment_bytes;
	}

	/* Publishes the frozen offset, replacing a live word. */
	atomic_store_release(&stream->position, (unsigned)offset);
}

/*
 * Clears bits of the control register's first byte and waits for them.
 *
 * Only the first byte is read and written, so the status byte that sits
 * next to the control register in the same doubleword is never touched.  The
 * wait is for the run and reset bits, the only ones whose clearing takes time,
 * and lasts at most timeout_us.
 */
static int
ace_stream_ctl_clear(
	struct ace_stream *stream,
	uint8_t bits,
	unsigned timeout_us)
{
	uint32_t offset;
	uint8_t control;
	int error;

	/* Writes the control byte back with the bits cleared. */
	offset = ace_stream_reg(stream, ACE_SD_CTL);
	control = stream->io->read8(stream->io->context, offset);
	control = (uint8_t)(control & ~bits);
	stream->io->write8(stream->io->context, offset, control);

	/* Waits for the run and reset bits among them to read back clear. */
	error = ace_io_poll8(stream->io,
			     offset,
			     bits & (ACE_SD_CTL_RUN | ACE_SD_CTL_SRST),
			     0,
			     STREAM_RUN_POLL_US,
			     timeout_us);
	if (error != 0)
		return error;

	/* Succeeded: the bits are clear. */
	return 0;
}

/*
 * Sets bits of the control register's first byte.
 */
static void
ace_stream_ctl_set(
	struct ace_stream *stream,
	uint8_t bits)
{
	uint32_t offset;
	uint8_t control;

	/* Writes the control byte back with the bits set. */
	offset = ace_stream_reg(stream, ACE_SD_CTL);
	control = stream->io->read8(stream->io->context, offset);
	control = (uint8_t)(control | bits);
	stream->io->write8(stream->io->context, offset, control);
}

/*
 * Puts the stream's descriptor through the reset handshake.
 *
 * The reset bit is set and seen set, held for a moment, cleared and seen
 * clear.  The hardware clears the position counter on the way.
 */
static int
ace_stream_reset(
	struct ace_stream *stream)
{
	int error;

	/* Asks for the reset and waits for the descriptor to enter it. */
	ace_stream_ctl_set(stream, (uint8_t)ACE_SD_CTL_SRST);
	error = ace_io_poll8(stream->io,
			     ace_stream_reg(stream, ACE_SD_CTL),
			     ACE_SD_CTL_SRST,
			     ACE_SD_CTL_SRST,
			     STREAM_RESET_POLL_US,
			     STREAM_RESET_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Holds the reset for a moment. */
	stream->io->spin_us(stream->io->context, STREAM_RESET_HOLD_US);

	/* Releases the reset and waits for the descriptor to leave it. */
	error = ace_stream_ctl_clear(stream,
				     (uint8_t)ACE_SD_CTL_SRST,
				     STREAM_RESET_TIMEOUT_US);
	if (error != 0)
		return error;

	/* Succeeded: the descriptor is out of reset with its counters at 0. */
	return 0;
}

/*
 * Programs the stream number, the ring, the list and the interrupt enables.
 */
static void
ace_stream_program(
	struct ace_stream *stream)
{
	uint32_t offset;
	uint8_t control;

	/* Writes the stream number into the upper bits of the third byte. */
	offset = ace_stream_reg(stream, ACE_SD_CTL) + STREAM_CTL_TAG_OFFSET;
	control = stream->io->read8(stream->io->context, offset);
	control = (uint8_t)(control & ~STREAM_CTL_TAG_BYTE_MASK);
	control = (uint8_t)(control | (stream->tag <<
				       STREAM_CTL_TAG_BYTE_SHIFT));
	stream->io->write8(stream->io->context, offset, control);

	/* Writes the ring length, the format and the last valid index. */
	stream->io->write32(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_CBL),
			    stream->ring_bytes);
	stream->io->write16(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_FMT),
			    stream->format);
	stream->io->write16(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_LVI),
			    (uint16_t)(stream->fragments - 1U));

	/* Points the stream at its descriptor list. */
	stream->io->write32(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_BDLPL),
			    (uint32_t)stream->bdl.device_address);
	stream->io->write32(stream->io->context,
			    ace_stream_reg(stream, ACE_SD_BDLPU),
			    (uint32_t)(stream->bdl.device_address >> 32));

	/* Enables the completion, FIFO error and descriptor error interrupts. */
	ace_stream_ctl_set(stream, (uint8_t)STREAM_CTL_INT_ENABLE);
}
