/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the DMA streams: the format value, the buffer descriptor list,
 * the stream pool, prepare, start, stop, the position word and the interrupt
 * acknowledge.
 *
 * The driver runs against the fake BAR0.  Every stream register is given the
 * width of the register map (the control register is three bytes and the
 * status byte next to it is its own 8-bit register, so a 32-bit access over
 * either is a failure) and a started stream is checked by the model.  The
 * run and reset bits of a stream follow a request after a delay the test
 * chooses, which is what the deadlines are measured against.  The position
 * word is sampled at the moment the run bit is written, so the order of
 * freezing and stopping is observed.
 *
 * The expected values are worked out by hand from the High Definition Audio
 * Specification 1.0a.  With GCAP 0x5600 there are 6 input streams and 5
 * output streams, so the recording stream is index 0 and the playback stream
 * is index 6; the registers of stream i start at 0x80 + 0x20 * i and its
 * position-in-buffer register is at 0x1084 + 0x20 * i.  The ring is 32 KiB
 * as 8 fragments of 4096 bytes at the bus address 0x100000.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/dma.h>
#include <drivers/kapi/atomic.h>
#include <uapi/errno.h>

#include "ace-regs.h"
#include "ace-stream.h"
#include "check.h"
#include "fake-audio.h"
#include "fake-dma.h"
#include "fake-kern.h"
#include "regmodel.h"

#define GCAP_FIXTURE 0x5600U
#define PLAY_INDEX 6U
#define CAPTURE_INDEX 0U
#define BASE(index) (0x80U + 0x20U * (index))
#define DPIB(index) (0x1084U + 0x20U * (index))
#define RING_BUS 0x100000U
#define FRAGMENT 4096U
#define FRAGMENTS 8U
#define RING_BYTES (FRAGMENT * FRAGMENTS)

#define CTL_RUN 0x02U
#define CTL_SRST 0x01U

/*
 * The fake of one stream's registers: what the hardware shows of the control
 * byte, the effect a delay holds back, and what the position word was when
 * the run bit last changed.
 */
struct sfx {
	uint32_t base;
	unsigned model_index;
	struct ace_stream *stream;
	uint8_t visible;
	uint8_t rise_mask;
	uint8_t fall_mask;
	uint64_t delay_us;
	int pending;
	uint8_t pending_mask;
	uint8_t pending_value;
	uint64_t visible_at;
	int srst_drops_run;
	unsigned run_set_word;
	unsigned run_set_count;
	unsigned run_clear_word;
	unsigned run_clear_count;
};

/*
 * The fake controller: the register model, the io table the driver gets,
 * the two streams' fakes and the pool.
 */
struct fixture {
	struct regmodel model;
	const struct drv_ace_io *base;
	struct drv_ace_io io;
	struct sfx stream[2];
	struct ace_stream_pool pool;
	struct drv_dma_buffer ring;
};

static struct fixture fx;

/* The device the pool is given; the fake allocator never looks at it. */
static char dma_device_byte;

/* Applies a held-back effect that is due. */
static void
fixture_apply(void)
{
	unsigned index;
	struct sfx *item;
	uint8_t current;

	for (index = 0; index < 2U; index++) {
		item = &fx.stream[index];
		if (item->pending == 0 || item->visible_at > fake_clock_us())
			continue;
		item->visible = (uint8_t)((item->visible &
					   ~item->pending_mask) |
					  item->pending_value);
		current = (uint8_t)regmodel_peek(&fx.model, item->base, 1);
		current = (uint8_t)((current & ~item->pending_mask) |
				    item->pending_value);
		regmodel_poke(&fx.model, item->base, 1, current);
		item->pending = 0;
	}
}

/* The control byte was written: a held-back bit shows only after a delay. */
static void
ctl_written(
	struct regmodel *model,
	uint32_t offset,
	uint32_t value,
	void *context)
{
	struct sfx *item;
	uint8_t written;
	uint8_t changed;
	uint8_t held;
	unsigned word;

	(void)model;
	(void)offset;
	item = context;
	written = (uint8_t)value;
	changed = (uint8_t)(written ^ item->visible);
	word = 0;
	if (item->stream != NULL)
		word = atomic_load_acquire(&item->stream->position);
	if ((changed & CTL_RUN) != 0) {
		if ((written & CTL_RUN) != 0) {
			item->run_set_word = word;
			item->run_set_count++;
		} else {
			item->run_clear_word = word;
			item->run_clear_count++;
		}
	}

	/* A stream put into reset stops its DMA at once, whatever was held back. */
	if (item->srst_drops_run != 0 && (written & CTL_SRST) != 0) {
		written = (uint8_t)(written & ~CTL_RUN);
		item->visible = (uint8_t)(item->visible & ~CTL_RUN);
		changed = (uint8_t)(written ^ item->visible);
		regmodel_poke(&fx.model, item->base, 1, written);
	}

	/* A newer write replaces what was held back. */
	item->pending = 0;
	held = (uint8_t)((changed & written & item->rise_mask) |
			 (changed & ~written & item->fall_mask));
	if (held != 0 && item->delay_us != 0) {
		item->pending = 1;
		item->pending_mask = held;
		item->pending_value = (uint8_t)(written & held);
		item->visible_at = fake_clock_us() + item->delay_us;
		written = (uint8_t)((written & ~held) | (item->visible & held));
		regmodel_poke(&fx.model, item->base, 1, written);
	}
	item->visible = written;
}

static uint8_t
io_read8(
	void *context,
	uint32_t offset)
{
	(void)context;
	fixture_apply();
	return fx.base->read8(fx.base->context, offset);
}

static void
rule_add(
	uint32_t offset,
	unsigned width,
	regmodel_write_rule_t on_write,
	void *context)
{
	struct regmodel_rule rule;

	memset(&rule, 0, sizeof(rule));
	rule.offset = offset;
	rule.width = width;
	rule.on_write = on_write;
	rule.context = context;
	regmodel_register(&fx.model, &rule);
}

/* Registers every stream register of one stream with its width. */
static void
stream_registers(
	unsigned stream_index,
	unsigned model_index,
	unsigned tag)
{
	struct sfx *item;
	struct regmodel_stream description;
	uint32_t base;

	base = BASE(stream_index);
	item = &fx.stream[model_index];
	item->base = base;
	item->model_index = model_index;
	rule_add(base + ACE_SD_CTL, 1, ctl_written, item);
	rule_add(base + ACE_SD_CTL + 2U, 1, NULL, NULL);
	rule_add(base + ACE_SD_STS, 1, NULL, NULL);
	rule_add(base + ACE_SD_LPIB, 4, NULL, NULL);
	rule_add(base + ACE_SD_CBL, 4, NULL, NULL);
	rule_add(base + ACE_SD_LVI, 2, NULL, NULL);
	rule_add(base + ACE_SD_FMT, 2, NULL, NULL);
	rule_add(base + ACE_SD_BDLPL, 4, NULL, NULL);
	rule_add(base + ACE_SD_BDLPU, 4, NULL, NULL);
	rule_add(DPIB(stream_index), 4, NULL, NULL);
	memset(&description, 0, sizeof(description));
	description.ctl_offset = base + ACE_SD_CTL;
	description.run_mask = CTL_RUN;
	description.srst_mask = CTL_SRST;
	description.sts_offset = base + ACE_SD_STS;
	description.bcis_mask = ACE_SD_STS_BCIS;
	description.cbl_offset = base + ACE_SD_CBL;
	description.lvi_offset = base + ACE_SD_LVI;
	description.bdlpl_offset = base + ACE_SD_BDLPL;
	description.bdlpu_offset = base + ACE_SD_BDLPU;
	description.dpib_offset = DPIB(stream_index);
	description.tag = tag;
	regmodel_add_stream(&fx.model, &description);
}

/*
 * Builds the fixture with the given GCAP and takes no stream yet.  The pool
 * is initialised only when pool_ok is set.
 */
static void
fixture_init(
	uint16_t gcap)
{
	int error;

	memset(&fx, 0, sizeof(fx));
	fake_dma_reset();
	regmodel_init(&fx.model, NULL);
	regmodel_range(&fx.model, 0, 0x2000U);
	fx.base = regmodel_io(&fx.model);
	fx.io = *fx.base;
	fx.io.read8 = io_read8;
	stream_registers(PLAY_INDEX, 0, 1);
	stream_registers(CAPTURE_INDEX, 1, 1);
	regmodel_set_bdl_reader(&fx.model, fake_audio_bdl_reader, NULL);
	fx.model.strict_stale = 1;
	fx.ring.address = NULL;
	fx.ring.device_address = RING_BUS;
	fx.ring.size = RING_BYTES;
	error = ace_stream_pool_init(&fx.pool, &fx.io, gcap,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, 0);
}

/* Takes the playback stream and tells the fake which stream object it is. */
static struct ace_stream *
take_playback(void)
{
	struct ace_stream *stream;
	int error;

	stream = NULL;
	error = ace_stream_get(&fx.pool, 0, &stream);
	CHECK_EQ_INT(error, 0);
	fx.stream[0].stream = stream;
	return stream;
}

static struct ace_stream *
take_capture(void)
{
	struct ace_stream *stream;
	int error;

	stream = NULL;
	error = ace_stream_get(&fx.pool, 1, &stream);
	CHECK_EQ_INT(error, 0);
	fx.stream[1].stream = stream;
	return stream;
}

static void
fixture_done(void)
{
	ace_stream_put(&fx.pool, &fx.pool.stream[0]);
	ace_stream_put(&fx.pool, &fx.pool.stream[1]);
	CHECK_EQ_U32(fake_dma_live(), 0);
	regmodel_free(&fx.model);
}

/* Reads a little-endian 32-bit value out of a buffer. */
static uint32_t
get32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	    ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Checks one entry of the register trace. */
static void
expect_trace(
	size_t index,
	unsigned write,
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	const struct regmodel_trace *entry;

	entry = regmodel_trace_at(&fx.model, index);
	if (entry == NULL) {
		fake_fail(__FILE__, __LINE__, "no trace entry %u",
			  (unsigned)index);
		return;
	}
	if (entry->write != write || entry->width != width ||
	    entry->offset != offset || entry->value != value)
		fake_fail(__FILE__, __LINE__, "trace %u: %s%u 0x%x 0x%x, want "
			  "%s%u 0x%x 0x%x", (unsigned)index,
			  entry->write ? "W" : "R", entry->width * 8,
			  (unsigned)entry->offset, (unsigned)entry->value,
			  write ? "W" : "R", width * 8, (unsigned)offset,
			  (unsigned)value);
}

/* Counts the trace entries that touch a register offset. */
static unsigned
trace_touches(
	uint32_t offset)
{
	size_t index;
	unsigned count;
	const struct regmodel_trace *entry;

	count = 0;
	for (index = 0; index < regmodel_trace_count(&fx.model); index++) {
		entry = regmodel_trace_at(&fx.model, index);
		if (entry->offset == offset)
			count++;
	}
	return count;
}

/*
 * Returns the run and reset bits of each write of the control byte of the
 * stream at base since the trace entry from, in order, up to max of them.
 */
static unsigned
ctl_writes(
	size_t from,
	uint32_t base,
	uint32_t *values,
	unsigned max)
{
	size_t index;
	unsigned count;
	const struct regmodel_trace *entry;

	count = 0;
	for (index = from; index < regmodel_trace_count(&fx.model); index++) {
		entry = regmodel_trace_at(&fx.model, index);
		if (entry->write == 0 || entry->width != 1 ||
		    entry->offset != base + ACE_SD_CTL)
			continue;
		if (count < max)
			values[count] = entry->value & (CTL_RUN | CTL_SRST);
		count++;
	}
	return count;
}

/* Prepares the stream for the usual ring from a first fragment. */
static int
prepare_usual(
	struct ace_stream *stream,
	uint32_t first_fragment)
{
	return ace_stream_prepare(stream, &fx.ring, FRAGMENT, FRAGMENTS,
				  0x0011U, first_fragment);
}

/*
 * The format value: the rate, width and channel fields of the 16-bit value
 * from the specification's Stream Format layout.  Bit 14 is the 44.1 kHz
 * base, bits 13:11 the multiplier less one, bits 10:8 the divider less one,
 * bits 6:4 the width (0 is 8, 1 is 16, 2 is 20, 3 is 24, 4 is 32 bits) and
 * bits 3:0 the channel count less one.
 */
static void
test_format_code(void)
{
	static const struct {
		unsigned rate;
		unsigned bits;
		unsigned channels;
		uint16_t want;
	} good[] = {
		{ 48000U, 16U, 2U, 0x0011U },
		{ 48000U, 8U, 1U, 0x0000U },
		{ 44100U, 16U, 2U, 0x4011U },
		{ 48000U, 24U, 6U, 0x0035U },
		{ 96000U, 32U, 8U, 0x0847U },
		{ 8000U, 16U, 1U, 0x0510U },
		{ 11025U, 16U, 2U, 0x4311U },
		{ 16000U, 16U, 2U, 0x0211U },
		{ 22050U, 16U, 2U, 0x4111U },
		{ 32000U, 20U, 2U, 0x0a21U },
		{ 88200U, 16U, 2U, 0x4811U },
		{ 176400U, 16U, 2U, 0x5811U },
		{ 192000U, 16U, 16U, 0x181fU }
	};
	static const struct {
		unsigned rate;
		unsigned bits;
		unsigned channels;
	} bad[] = {
		{ 12345U, 16U, 2U },
		{ 0U, 16U, 2U },
		{ 48000U, 12U, 2U },
		{ 48000U, 0U, 2U },
		{ 48000U, 64U, 2U },
		{ 48000U, 16U, 0U },
		{ 48000U, 16U, 17U }
	};
	unsigned index;
	uint16_t code;
	int error;

	/* Each good combination gives the hand-derived value. */
	for (index = 0; index < sizeof(good) / sizeof(good[0]); index++) {
		code = 0xbeefU;
		error = ace_stream_format_code(good[index].rate,
					       good[index].bits,
					       good[index].channels, &code);
		CHECK_EQ_INT(error, 0);
		CHECK_EQ_U32(code, good[index].want);
	}

	/* Each combination the format cannot carry is refused unchanged. */
	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		code = 0xbeefU;
		error = ace_stream_format_code(bad[index].rate,
					       bad[index].bits,
					       bad[index].channels, &code);
		CHECK_EQ_INT(error, ENOTSUP);
		CHECK_EQ_U32(code, 0xbeefU);
	}

	/* A missing result is refused. */
	error = ace_stream_format_code(48000U, 16U, 2U, NULL);
	CHECK_EQ_INT(error, EINVAL);
}

/*
 * The buffer descriptor list: entry i is 16 bytes, the 64-bit address, the
 * 32-bit length and the 32-bit flags with the completion interrupt in bit 0,
 * and entry i is the fragment (first + i) mod 8 of the ring.
 */
static void
test_bdl_fill(void)
{
	static const uint32_t firsts[] = { 0, 3, 7 };
	uint8_t bdl[256];
	unsigned which;
	unsigned entry;
	unsigned fragment;
	const uint8_t *bytes;
	int error;

	/* A list from each first fragment holds the rotated addresses. */
	for (which = 0; which < sizeof(firsts) / sizeof(firsts[0]); which++) {
		memset(bdl, 0xa5, sizeof(bdl));
		error = ace_bdl_fill(bdl, 128, RING_BUS, FRAGMENT, FRAGMENTS,
				     firsts[which]);
		CHECK_EQ_INT(error, 0);
		for (entry = 0; entry < FRAGMENTS; entry++) {
			bytes = bdl + 16U * entry;
			fragment = (firsts[which] + entry) % FRAGMENTS;
			CHECK_EQ_U32(get32(bytes), RING_BUS + fragment * FRAGMENT);
			CHECK_EQ_U32(get32(bytes + 4), 0);
			CHECK_EQ_U32(get32(bytes + 8), FRAGMENT);
			CHECK_EQ_U32(get32(bytes + 12), 1);
		}

		/* Nothing past the list is written. */
		CHECK_EQ_U32(bdl[128], 0xa5);
	}

	/* A 64-bit ring address fills the upper word. */
	error = ace_bdl_fill(bdl, 128, 0x123456000ULL, FRAGMENT, FRAGMENTS, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(get32(bdl + 16), 0x23457000U);
	CHECK_EQ_U32(get32(bdl + 20), 1);

	/* The first fragment must be below the count; nothing is written. */
	memset(bdl, 0xa5, sizeof(bdl));
	error = ace_bdl_fill(bdl, 128, RING_BUS, FRAGMENT, FRAGMENTS, 8);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(bdl[0], 0xa5);

	/* The list must fit: 8 entries need 128 bytes. */
	error = ace_bdl_fill(bdl, 127, RING_BUS, FRAGMENT, FRAGMENTS, 0);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(bdl[0], 0xa5);

	/* Zero sizes and a missing list are refused. */
	error = ace_bdl_fill(NULL, 128, RING_BUS, FRAGMENT, FRAGMENTS, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_bdl_fill(bdl, 0, RING_BUS, FRAGMENT, FRAGMENTS, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_bdl_fill(bdl, 128, RING_BUS, 0, FRAGMENTS, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_bdl_fill(bdl, 128, RING_BUS, FRAGMENT, 0, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A ring that runs past the end of the address space is refused. */
	error = ace_bdl_fill(bdl, 128, 0xfffffffffffff000ULL, FRAGMENT,
			     FRAGMENTS, 0);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(bdl[0], 0xa5);
}

/*
 * The pool: the stream counts come from GCAP, a direction's stream is taken
 * once, the list memory is aligned, cleared and returned, and a failed
 * allocation leaves the stream free.
 */
static void
test_pool(void)
{
	struct ace_stream_pool pool;
	struct drv_ace_io broken;
	struct ace_stream *play;
	struct ace_stream *capture;
	struct ace_stream *again;
	const uint8_t *bdl;
	unsigned index;
	int error;

	fixture_init(GCAP_FIXTURE);
	CHECK_EQ_U32(fx.pool.iss, 6);
	CHECK_EQ_U32(fx.pool.oss, 5);

	/* The arguments are checked. */
	error = ace_stream_pool_init(NULL, &fx.io, GCAP_FIXTURE,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_pool_init(&pool, NULL, GCAP_FIXTURE,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_pool_init(&pool, &fx.io, GCAP_FIXTURE, NULL);
	CHECK_EQ_INT(error, EINVAL);

	/* A table that lacks any operation is refused. */
	for (index = 0; index < 9U; index++) {
		broken = fx.io;
		if (index == 0)
			broken.read8 = NULL;
		if (index == 1)
			broken.write8 = NULL;
		if (index == 2)
			broken.read16 = NULL;
		if (index == 3)
			broken.write16 = NULL;
		if (index == 4)
			broken.read32 = NULL;
		if (index == 5)
			broken.write32 = NULL;
		if (index == 6)
			broken.spin_us = NULL;
		if (index == 7)
			broken.sleep_us = NULL;
		if (index == 8)
			broken.now_us = NULL;
		error = ace_stream_pool_init(&pool, &broken, GCAP_FIXTURE,
					     (struct drv_dma_device *)&dma_device_byte);
		CHECK_EQ_INT(error, EINVAL);
	}

	/* A controller with no input stream or no output stream is refused. */
	error = ace_stream_pool_init(&pool, &fx.io, 0x5000U,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, ENODEV);
	error = ace_stream_pool_init(&pool, &fx.io, 0x0600U,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, ENODEV);

	/* The counts are four-bit fields: all ones is 15 and 15. */
	error = ace_stream_pool_init(&pool, &fx.io, 0xffffU,
				     (struct drv_dma_device *)&dma_device_byte);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(pool.iss, 15);
	CHECK_EQ_U32(pool.oss, 15);

	/* The playback stream is the first after the input streams. */
	play = take_playback();
	CHECK(play != NULL);
	CHECK_EQ_U32(play->index, 6);
	CHECK_EQ_U32(play->tag, 1);
	CHECK_EQ_INT(play->capture, 0);
	CHECK(play->bdl.address != NULL);
	CHECK_EQ_U32(play->bdl.size, 4096);
	CHECK_EQ_U32(fake_dma_last_alignment(), 128);
	CHECK_EQ_U32((unsigned)(play->bdl.device_address % 128), 0);

	/* The list was cleared, whatever the memory held. */
	bdl = play->bdl.address;
	for (index = 0; index < 4096U; index++) {
		if (bdl[index] != 0) {
			fake_fail(__FILE__, __LINE__, "list byte %u is 0x%x",
				  index, bdl[index]);
			break;
		}
	}

	/* A fresh stream's position is 0. */
	CHECK_EQ_U32(ace_stream_position(play), 0);

	/* The same direction twice is busy. */
	again = NULL;
	error = ace_stream_get(&fx.pool, 0, &again);
	CHECK_EQ_INT(error, EBUSY);
	CHECK(again == NULL);

	/* The recording stream is index 0. */
	capture = take_capture();
	CHECK_EQ_U32(capture->index, 0);
	CHECK_EQ_U32(capture->tag, 1);
	CHECK_EQ_INT(capture->capture, 1);

	/* A pool that was never initialised is refused. */
	memset(&pool, 0, sizeof(pool));
	error = ace_stream_get(&pool, 0, &again);
	CHECK_EQ_INT(error, EINVAL);

	/* A missing result or pool is refused. */
	error = ace_stream_get(&fx.pool, 0, NULL);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_get(NULL, 0, &again);
	CHECK_EQ_INT(error, EINVAL);

	/* Putting back a stream frees its memory and the stream can be taken. */
	ace_stream_put(&fx.pool, capture);
	CHECK_EQ_U32(fake_dma_live(), 1);
	again = NULL;
	error = ace_stream_get(&fx.pool, 1, &again);
	CHECK_EQ_INT(error, 0);
	CHECK(again == capture);
	CHECK_EQ_U32(fake_dma_live(), 2);

	/* A put of a pointer that is not the pool's, or of NULL, is ignored. */
	ace_stream_put(&fx.pool, NULL);
	ace_stream_put(NULL, play);
	ace_stream_put(&fx.pool, (struct ace_stream *)&pool);
	CHECK_EQ_U32(fake_dma_live(), 2);

	/* A put of a stream that is not taken is ignored. */
	ace_stream_put(&fx.pool, play);
	CHECK_EQ_U32(fake_dma_live(), 1);
	ace_stream_put(&fx.pool, play);
	CHECK_EQ_U32(fake_dma_live(), 1);

	/* A failed allocation is ENOMEM and leaves the stream free. */
	fake_dma_fail(1);
	again = NULL;
	error = ace_stream_get(&fx.pool, 0, &again);
	CHECK_EQ_INT(error, ENOMEM);
	CHECK(again == NULL);
	CHECK_EQ_U32(fx.pool.taken[0], 0);
	error = ace_stream_get(&fx.pool, 0, &again);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(fake_dma_live(), 2);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * Prepare of the playback stream from fragment 0: the whole register
 * sequence in order, all with the widths of the register map, then the list
 * in memory and the frozen position.  The sequence is the specification's
 * stop, status clear, reset handshake, list pointer clear, then the stream
 * number, ring length, format, last valid index, list pointer and the
 * interrupt enables.
 */
static void
test_prepare_trace(void)
{
	struct ace_stream *stream;
	const uint8_t *bdl;
	uint32_t base;
	unsigned entry;
	uint64_t bus;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	base = BASE(PLAY_INDEX);
	CHECK_EQ_U32(base, 0x140);

	/*
	 * The stream-number byte has a stale number and other bits that must
	 * survive, and the control byte has the interrupt enables of an earlier
	 * prepare that must be cleared.
	 */
	regmodel_poke(&fx.model, base + 2U, 1, 0x7aU);
	regmodel_poke(&fx.model, base, 1, 0x1cU);
	fx.stream[0].visible = 0x1cU;
	bus = stream->bdl.device_address;
	regmodel_trace_clear(&fx.model);

	error = prepare_usual(stream, 0);
	CHECK_EQ_INT(error, 0);

	/* The register sequence is exactly this. */
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 21);
	expect_trace(0, 0, 1, 0x140, 0x1c);
	expect_trace(1, 1, 1, 0x140, 0x00);
	expect_trace(2, 0, 1, 0x140, 0x00);
	expect_trace(3, 1, 1, 0x143, 0x1c);
	expect_trace(4, 0, 1, 0x140, 0x00);
	expect_trace(5, 1, 1, 0x140, 0x01);
	expect_trace(6, 0, 1, 0x140, 0x01);
	expect_trace(7, 0, 1, 0x140, 0x01);
	expect_trace(8, 1, 1, 0x140, 0x00);
	expect_trace(9, 0, 1, 0x140, 0x00);
	expect_trace(10, 1, 4, 0x158, 0);
	expect_trace(11, 1, 4, 0x15c, 0);
	expect_trace(12, 0, 1, 0x142, 0x7a);
	expect_trace(13, 1, 1, 0x142, 0x1a);
	expect_trace(14, 1, 4, 0x148, 32768);
	expect_trace(15, 1, 2, 0x152, 0x0011);
	expect_trace(16, 1, 2, 0x14c, 7);
	expect_trace(17, 1, 4, 0x158, (uint32_t)bus);
	expect_trace(18, 1, 4, 0x15c, (uint32_t)(bus >> 32));
	expect_trace(19, 0, 1, 0x140, 0x00);
	expect_trace(20, 1, 1, 0x140, 0x1c);

	/* The registers hold the values. */
	CHECK_EQ_U32(regmodel_peek(&fx.model, base + ACE_SD_CBL, 4), 32768);
	CHECK_EQ_U32(regmodel_peek(&fx.model, base + ACE_SD_LVI, 2), 7);
	CHECK_EQ_U32(regmodel_peek(&fx.model, base + ACE_SD_FMT, 2), 0x0011);
	CHECK_EQ_U32(regmodel_peek(&fx.model, base, 1), 0x1c);
	CHECK_EQ_U32(regmodel_peek(&fx.model, base + 2U, 1), 0x1a);

	/* The list in memory has the 8 entries. */
	bdl = stream->bdl.address;
	for (entry = 0; entry < FRAGMENTS; entry++) {
		CHECK_EQ_U32(get32(bdl + 16U * entry),
			     RING_BUS + entry * FRAGMENT);
		CHECK_EQ_U32(get32(bdl + 16U * entry + 4U), 0);
		CHECK_EQ_U32(get32(bdl + 16U * entry + 8U), FRAGMENT);
		CHECK_EQ_U32(get32(bdl + 16U * entry + 12U), 1);
	}

	/* The position is frozen at 0 and no position register was read. */
	CHECK_EQ_U32(ace_stream_position(stream), 0);
	CHECK_EQ_U32(fx.model.stale_position_reads, 0);
	CHECK_EQ_U32(trace_touches(DPIB(PLAY_INDEX)), 0);

	/* A second prepare from fragment 5 rewrites the list rotated. */
	error = prepare_usual(stream, 5);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(get32(bdl), RING_BUS + 5U * FRAGMENT);
	CHECK_EQ_U32(get32(bdl + 16U * 3U), RING_BUS + 0U * FRAGMENT);
	CHECK_EQ_U32(get32(bdl + 16U * 7U), RING_BUS + 4U * FRAGMENT);
	CHECK_EQ_U32(ace_stream_position(stream), 5U * FRAGMENT);
	CHECK_EQ_U32(regmodel_peek(&fx.model, base + 2U, 1), 0x1a);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * Start, position and stop from fragment 3.  The word is frozen when the
 * run bit is written and live after it is seen; the position is the start
 * fragment's offset plus the hardware position, modulo the ring; a hardware
 * position at or above the ring, or all ones, counts as 0; and a stop
 * freezes the word before the run bit drops.
 */
static void
test_start_stop(void)
{
	struct ace_stream *stream;
	struct sfx *item;
	uint32_t dpib;
	size_t before;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	item = &fx.stream[0];
	dpib = DPIB(PLAY_INDEX);

	/* A stream that was never prepared does not start and nothing moves. */
	regmodel_trace_clear(&fx.model);
	error = ace_stream_start(stream);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	error = prepare_usual(stream, 3);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(ace_stream_position(stream), 3U * FRAGMENT);

	/* The model checks the list starts at fragment 3. */
	regmodel_expect_start(&fx.model, 0, RING_BUS, FRAGMENT, 3);
	regmodel_trace_clear(&fx.model);
	error = ace_stream_start(stream);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 3);
	expect_trace(0, 0, 1, 0x140, 0x1c);
	expect_trace(1, 1, 1, 0x140, 0x1e);
	expect_trace(2, 0, 1, 0x140, 0x1e);

	/* The word was frozen when the run bit was written, live after. */
	CHECK_EQ_U32(item->run_set_count, 1);
	CHECK_EQ_U32(item->run_set_word, 3U * FRAGMENT);
	CHECK_EQ_U32(atomic_load_acquire(&stream->position),
		     ACE_STREAM_POSITION_LIVE | 3U);

	/* A running stream does not start or prepare again. */
	before = regmodel_trace_count(&fx.model);
	error = ace_stream_start(stream);
	CHECK_EQ_INT(error, EINVAL);
	error = prepare_usual(stream, 0);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), before);

	/* The position is 3 fragments plus the hardware position. */
	regmodel_poke(&fx.model, dpib, 4, 0);
	CHECK_EQ_U32(ace_stream_position(stream), 12288U);
	regmodel_poke(&fx.model, dpib, 4, 100);
	CHECK_EQ_U32(ace_stream_position(stream), 12388U);

	/* It wraps at the ring: 12288 + 24000 - 32768. */
	regmodel_poke(&fx.model, dpib, 4, 24000);
	CHECK_EQ_U32(ace_stream_position(stream), 3520U);

	/* A hardware position at the ring size, or all ones, counts as 0. */
	regmodel_poke(&fx.model, dpib, 4, 32768U);
	CHECK_EQ_U32(ace_stream_position(stream), 12288U);
	regmodel_poke(&fx.model, dpib, 4, 0xffffffffU);
	CHECK_EQ_U32(ace_stream_position(stream), 12288U);
	regmodel_poke(&fx.model, dpib, 4, 32767U);
	CHECK_EQ_U32(ace_stream_position(stream), 12287U);

	/* The stop freezes at fragment 5 before the run bit drops. */
	regmodel_trace_clear(&fx.model);
	error = ace_stream_stop(stream, 5);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 3);
	expect_trace(0, 0, 1, 0x140, 0x1e);
	expect_trace(1, 1, 1, 0x140, 0x1c);
	expect_trace(2, 0, 1, 0x140, 0x1c);
	CHECK_EQ_U32(item->run_clear_count, 1);
	CHECK_EQ_U32(item->run_clear_word, 5U * FRAGMENT);
	CHECK_EQ_U32(atomic_load_acquire(&stream->position), 5U * FRAGMENT);

	/* After the stop the position is the frozen value; no hardware read. */
	regmodel_poke(&fx.model, dpib, 4, 777);
	regmodel_trace_clear(&fx.model);
	CHECK_EQ_U32(ace_stream_position(stream), 20480U);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);
	CHECK_EQ_U32(fx.model.stale_position_reads, 0);

	/* The fragment of a stop and of a freeze is taken modulo the count. */
	error = ace_stream_stop(stream, 11);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(ace_stream_position(stream), 12288U);
	regmodel_trace_clear(&fx.model);
	ace_stream_freeze(stream, 7);
	CHECK_EQ_U32(ace_stream_position(stream), 28672U);
	ace_stream_freeze(stream, 9);
	CHECK_EQ_U32(ace_stream_position(stream), 4096U);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);
	ace_stream_freeze(NULL, 1);

	/* A stream restarts from its prepared fragment and a freeze while it
	 * runs makes the word frozen again without a hardware access. */
	regmodel_expect_start(&fx.model, 0, RING_BUS, FRAGMENT, 3);
	error = ace_stream_start(stream);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(atomic_load_acquire(&stream->position),
		     ACE_STREAM_POSITION_LIVE | 3U);
	regmodel_trace_clear(&fx.model);
	ace_stream_freeze(stream, 6);
	CHECK_EQ_U32(ace_stream_position(stream), 24576U);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	/* A missing stream reads 0 and stops with EINVAL. */
	CHECK_EQ_U32(ace_stream_position(NULL), 0);
	error = ace_stream_stop(NULL, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_start(NULL);
	CHECK_EQ_INT(error, EINVAL);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The size and address checks of prepare: nothing in the hardware is
 * touched for a bad argument, the extremes that are allowed work.
 */
static void
test_prepare_bad(void)
{
	struct ace_stream *stream;
	struct ace_stream blank;
	struct drv_dma_buffer ring;
	const uint8_t *bdl;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	regmodel_trace_clear(&fx.model);

	/* A fragment count outside 2 to 256. */
	error = ace_stream_prepare(stream, &fx.ring, 128, 1, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_prepare(stream, &fx.ring, 128, 0, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_prepare(stream, &fx.ring, 128, 257, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A fragment size that is 0 or not a multiple of 128. */
	error = ace_stream_prepare(stream, &fx.ring, 0, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_prepare(stream, &fx.ring, 4000, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_prepare(stream, &fx.ring, 4096 + 64, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A first fragment that is not below the count. */
	error = ace_stream_prepare(stream, &fx.ring, FRAGMENT, 8, 0x11, 8);
	CHECK_EQ_INT(error, EINVAL);

	/* A missing ring, a ring that is too small, an address off 128. */
	error = ace_stream_prepare(stream, NULL, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	ring = fx.ring;
	ring.size = RING_BYTES - 1U;
	error = ace_stream_prepare(stream, &ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	ring = fx.ring;
	ring.device_address = RING_BUS + 64U;
	error = ace_stream_prepare(stream, &ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A ring that runs past the address space. */
	ring = fx.ring;
	ring.device_address = 0xffffffffffffff80ULL;
	error = ace_stream_prepare(stream, &ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A ring of 2 GiB does not fit beside the live mark. */
	ring = fx.ring;
	ring.size = (size_t)0x80000000U;
	error = ace_stream_prepare(stream, &ring, 0x00800000U, 256, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);

	/* A missing or untaken stream. */
	error = ace_stream_prepare(NULL, &fx.ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	/* A stream that has no hardware port, or no list memory. */
	memset(&blank, 0, sizeof(blank));
	blank.bdl.address = &blank;
	blank.bdl.size = 4096;
	error = ace_stream_prepare(&blank, &fx.ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	blank.bdl.address = NULL;
	blank.prepared = 1;
	error = ace_stream_start(&blank);
	CHECK_EQ_INT(error, EINVAL);
	blank.prepared = 0;
	error = ace_stream_start(&blank);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_stop(&blank, 0);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(ace_stream_lpib(&blank), 0);
	blank.io = &fx.io;
	blank.index = PLAY_INDEX;
	blank.bdl.size = 4096;
	error = ace_stream_prepare(&blank, &fx.ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	blank.bdl.address = &blank;
	blank.bdl.size = 127;
	error = ace_stream_prepare(&blank, &fx.ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_stream_start(&blank);
	CHECK_EQ_INT(error, EINVAL);

	/* A live word on a stream with no ring reads 0, not a division. */
	atomic_store_release(&blank.position, ACE_STREAM_POSITION_LIVE | 2U);
	CHECK_EQ_U32(ace_stream_position(&blank), 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	/* The smallest ring: 2 fragments of 128 bytes. */
	ring = fx.ring;
	ring.size = 256;
	error = ace_stream_prepare(stream, &ring, 128, 2, 0x11, 1);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, BASE(PLAY_INDEX) + ACE_SD_LVI, 2),
		     1);
	CHECK_EQ_U32(regmodel_peek(&fx.model, BASE(PLAY_INDEX) + ACE_SD_CBL, 4),
		     256);
	CHECK_EQ_U32(ace_stream_position(stream), 128);
	bdl = stream->bdl.address;
	CHECK_EQ_U32(get32(bdl), RING_BUS + 128U);
	CHECK_EQ_U32(get32(bdl + 16), RING_BUS);

	/* The largest list: 256 fragments of 128 bytes fill the 4096 bytes. */
	ring = fx.ring;
	ring.size = 128U * 256U;
	error = ace_stream_prepare(stream, &ring, 128, 256, 0x11, 255);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, BASE(PLAY_INDEX) + ACE_SD_LVI, 2),
		     255);
	CHECK_EQ_U32(ace_stream_position(stream), 128U * 255U);
	CHECK_EQ_U32(get32(bdl), RING_BUS + 128U * 255U);
	CHECK_EQ_U32(get32(bdl + 16U * 255U), RING_BUS + 128U * 254U);
	CHECK_EQ_U32(get32(bdl + 16U * 255U + 8U), 128);

	/* A ring buffer larger than the ring is accepted; only the ring counts. */
	ring = fx.ring;
	ring.size = RING_BYTES * 2U;
	error = ace_stream_prepare(stream, &ring, FRAGMENT, 8, 0x11, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(regmodel_peek(&fx.model, BASE(PLAY_INDEX) + ACE_SD_CBL, 4),
		     32768);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The deadlines.  A held-back bit shows after a delay; the wait ends at the
 * deadline, and a bit that shows exactly at the deadline is seen (the last
 * read after the deadline).  The run bit has 1000 microseconds, the reset
 * handshake 300 microseconds for each of its two edges.
 */
#define DEADLINE_START 0U
#define DEADLINE_STOP 1U
#define DEADLINE_PREPARE_STOP 2U
#define DEADLINE_RESET_ENTER 3U
#define DEADLINE_RESET_LEAVE 4U

static void
test_deadline(
	unsigned what,
	int late)
{
	struct ace_stream *stream;
	struct sfx *item;
	uint64_t limit;
	uint64_t start;
	uint64_t elapsed;
	uint32_t ctl;
	int want;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	item = &fx.stream[0];
	limit = 1000;
	if (what >= DEADLINE_RESET_ENTER)
		limit = 300;
	want = 0;
	if (late != 0)
		want = ETIMEDOUT;

	/* Each case arms its held-back edge after the setup it needs. */
	if (what == DEADLINE_START) {
		CHECK_EQ_INT(prepare_usual(stream, 3), 0);
		item->rise_mask = CTL_RUN;
	} else if (what == DEADLINE_STOP) {
		CHECK_EQ_INT(prepare_usual(stream, 3), 0);
		CHECK_EQ_INT(ace_stream_start(stream), 0);
		item->fall_mask = CTL_RUN;
	} else if (what == DEADLINE_PREPARE_STOP) {
		/*
		 * The stream was prepared, then the run bit came on in the
		 * hardware while the word is frozen.
		 */
		CHECK_EQ_INT(prepare_usual(stream, 3), 0);
		regmodel_poke(&fx.model, item->base, 1, 0x1eU);
		item->visible = 0x1eU;
		item->fall_mask = CTL_RUN;
	} else if (what == DEADLINE_RESET_ENTER) {
		CHECK_EQ_INT(prepare_usual(stream, 3), 0);
		item->rise_mask = CTL_SRST;
	} else {
		CHECK_EQ_INT(prepare_usual(stream, 3), 0);
		item->fall_mask = CTL_SRST;
	}
	item->delay_us = limit + (late != 0 ? 1U : 0U);
	regmodel_expect_start(&fx.model, 0, RING_BUS, FRAGMENT, 3);
	start = fake_clock_us();

	if (what == DEADLINE_START) {
		error = ace_stream_start(stream);
	} else if (what == DEADLINE_STOP) {
		error = ace_stream_stop(stream, 5);
	} else {
		error = prepare_usual(stream, 3);
	}
	elapsed = fake_clock_us() - start;
	CHECK_EQ_INT(error, want);
	ctl = regmodel_peek(&fx.model, item->base, 1);

	/*
	 * The wait lasted the whole deadline when it failed.  Leaving reset is
	 * waited for after the 3 microseconds the reset is held.
	 */
	if (late != 0 && what == DEADLINE_RESET_LEAVE)
		CHECK_EQ_U64(elapsed, limit + 3U);
	else if (late != 0 && what == DEADLINE_STOP)
		CHECK_EQ_U64(elapsed, 2U * limit);
	else if (late != 0)
		CHECK_EQ_U64(elapsed, limit);
	if (late != 0 && what == DEADLINE_STOP)
		CHECK(elapsed <= 2U * limit + 10U);
	else
		CHECK(elapsed <= limit + 10U);

	/* A failed start takes the run bit back and leaves the word frozen. */
	if (what == DEADLINE_START && late != 0) {
		CHECK_EQ_U32(ctl & CTL_RUN, 0);
		CHECK_EQ_U32(atomic_load_acquire(&stream->position),
			     3U * FRAGMENT);
		CHECK_EQ_U32(item->run_clear_count, 0);
		expect_trace(regmodel_trace_count(&fx.model) - 2, 1, 1,
			     item->base, 0x1c);
	}
	if (what == DEADLINE_START && late == 0)
		CHECK_EQ_U32(atomic_load_acquire(&stream->position),
			     ACE_STREAM_POSITION_LIVE | 3U);

	/*
	 * A failed stop leaves the word frozen and the run bit on, and the
	 * stream in reset: the reset was tried and did not bring the run bit
	 * down either.
	 */
	if (what == DEADLINE_STOP) {
		CHECK_EQ_U32(atomic_load_acquire(&stream->position),
			     5U * FRAGMENT);
		if (late != 0) {
			CHECK_EQ_U32(ctl & CTL_RUN, CTL_RUN);
			CHECK_EQ_U32(ctl & CTL_SRST, CTL_SRST);
		}
	}

	/* A failed prepare is not prepared: the stream does not start. */
	if (what >= DEADLINE_PREPARE_STOP && late != 0) {
		item->rise_mask = 0;
		item->fall_mask = 0;
		error = ace_stream_start(stream);
		CHECK_EQ_INT(error, EINVAL);
	}

	/* The model's start checks and the read rules held. */
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * A stop whose run bit stays up resets the stream.  The reset is set after
 * the first deadline of 1000 microseconds; a stream whose run bit then goes
 * down is let out of reset again, so the stop succeeds, takes 1000
 * microseconds and leaves neither bit set.  The order of the writes is the
 * clear of the run bit, the set of the reset bit and the clear of the reset
 * bit.
 */
static void
test_stop_reset(void)
{
	struct ace_stream *stream;
	struct sfx *item;
	uint32_t written[4];
	size_t before;
	uint64_t start;
	uint64_t elapsed;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	item = &fx.stream[0];
	CHECK_EQ_INT(prepare_usual(stream, 3), 0);
	regmodel_expect_start(&fx.model, 0, RING_BUS, FRAGMENT, 3);
	CHECK_EQ_INT(ace_stream_start(stream), 0);

	/* The run bit does not follow the clear until the stream is reset. */
	item->fall_mask = CTL_RUN;
	item->delay_us = 100000U;
	item->srst_drops_run = 1;
	before = regmodel_trace_count(&fx.model);
	start = fake_clock_us();
	error = ace_stream_stop(stream, 5);
	elapsed = fake_clock_us() - start;
	CHECK_EQ_INT(error, 0);
	CHECK(elapsed >= 1000U);
	CHECK(elapsed <= 1010U);
	CHECK_EQ_U32(regmodel_peek(&fx.model, item->base, 1) & (CTL_RUN | CTL_SRST), 0);
	CHECK_EQ_U32(atomic_load_acquire(&stream->position), 5U * FRAGMENT);

	/*
	 * The writes of the control byte are the clear of the run bit, the set of
	 * the reset bit (the run bit still shows) and the clear of the reset
	 * bit.
	 */
	CHECK_EQ_U32(ctl_writes(before, item->base, written, 4U), 3U);
	CHECK_EQ_U32(written[0], 0U);
	CHECK_EQ_U32(written[1], CTL_RUN | CTL_SRST);
	CHECK_EQ_U32(written[2], 0U);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The interrupt acknowledge: the status of a taken stream whose bit is set is
 * read and its event bits are written back as 8 bits; the events say what
 * was seen; only taken streams and bits 0 to 29 count.
 */
static void
test_ack(void)
{
	struct ace_stream_events events;
	struct ace_stream *play;
	struct ace_stream *capture;
	uint32_t play_sts;
	uint32_t capture_sts;
	unsigned handled;

	fixture_init(GCAP_FIXTURE);
	play = take_playback();
	play_sts = BASE(PLAY_INDEX) + ACE_SD_STS;
	capture_sts = BASE(CAPTURE_INDEX) + ACE_SD_STS;
	CHECK_EQ_U32(play_sts, 0x143);
	CHECK_EQ_U32(capture_sts, 0x83);

	/* A completed buffer is read and written back as 8 bits. */
	regmodel_poke(&fx.model, play_sts, 1, 0x24U);
	regmodel_trace_clear(&fx.model);
	memset(&events, 0xff, sizeof(events));
	handled = ace_stream_ack(&fx.pool, 1U << PLAY_INDEX, &events);
	CHECK_EQ_U32(handled, 1);
	CHECK_EQ_U32(events.complete[0], 1);
	CHECK_EQ_U32(events.error[0], 0);
	CHECK_EQ_U32(events.complete[1], 0);
	CHECK_EQ_U32(events.error[1], 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 2);
	expect_trace(0, 0, 1, play_sts, 0x24);
	expect_trace(1, 1, 1, play_sts, 0x04);

	/* A FIFO error and a descriptor error are errors, not completions. */
	regmodel_poke(&fx.model, play_sts, 1, 0x18U);
	regmodel_trace_clear(&fx.model);
	handled = ace_stream_ack(&fx.pool, 1U << PLAY_INDEX, &events);
	CHECK_EQ_U32(handled, 1);
	CHECK_EQ_U32(events.complete[0], 0);
	CHECK_EQ_U32(events.error[0], 1);
	expect_trace(1, 1, 1, play_sts, 0x18);
	regmodel_poke(&fx.model, play_sts, 1, 0x08U);
	handled = ace_stream_ack(&fx.pool, 1U << PLAY_INDEX, &events);
	CHECK_EQ_U32(events.error[0], 1);
	regmodel_poke(&fx.model, play_sts, 1, 0x10U);
	handled = ace_stream_ack(&fx.pool, 1U << PLAY_INDEX, &events);
	CHECK_EQ_U32(events.error[0], 1);

	/* The ready bit alone is no event and nothing is written. */
	regmodel_poke(&fx.model, play_sts, 1, 0x20U);
	regmodel_trace_clear(&fx.model);
	handled = ace_stream_ack(&fx.pool, 1U << PLAY_INDEX, &events);
	CHECK_EQ_U32(handled, 1);
	CHECK_EQ_U32(events.complete[0], 0);
	CHECK_EQ_U32(events.error[0], 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 1);

	/* A stream that is not taken, or whose bit is clear, is not read. */
	regmodel_poke(&fx.model, capture_sts, 1, 0x04U);
	regmodel_trace_clear(&fx.model);
	handled = ace_stream_ack(&fx.pool, 1U, &events);
	CHECK_EQ_U32(handled, 0);
	handled = ace_stream_ack(&fx.pool, 0, &events);
	CHECK_EQ_U32(handled, 0);
	handled = ace_stream_ack(&fx.pool, 0xc0000000U, &events);
	CHECK_EQ_U32(handled, 0);
	handled = ace_stream_ack(&fx.pool, 1U << 5, &events);
	CHECK_EQ_U32(handled, 0);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	/* With both streams taken, both are acknowledged in their direction. */
	capture = take_capture();
	CHECK(capture != NULL);
	regmodel_poke(&fx.model, play_sts, 1, 0x04U);
	regmodel_poke(&fx.model, capture_sts, 1, 0x0cU);
	regmodel_trace_clear(&fx.model);
	handled = ace_stream_ack(&fx.pool, 0xffffffffU, &events);
	CHECK_EQ_U32(handled, 2);
	CHECK_EQ_U32(events.complete[0], 1);
	CHECK_EQ_U32(events.error[0], 0);
	CHECK_EQ_U32(events.complete[1], 1);
	CHECK_EQ_U32(events.error[1], 1);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 4);
	expect_trace(0, 0, 1, play_sts, 0x04);
	expect_trace(1, 1, 1, play_sts, 0x04);
	expect_trace(2, 0, 1, capture_sts, 0x0c);
	expect_trace(3, 1, 1, capture_sts, 0x0c);

	/* Missing arguments handle nothing. */
	CHECK_EQ_U32(ace_stream_ack(NULL, 0xffffffffU, &events), 0);
	CHECK_EQ_U32(ace_stream_ack(&fx.pool, 0xffffffffU, NULL), 0);

	(void)play;
	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/*
 * The link position register is read as it is; a stream put back and taken
 * again starts unprepared with a frozen position of 0.
 */
static void
test_lpib_reuse(void)
{
	struct ace_stream *stream;
	int error;

	fixture_init(GCAP_FIXTURE);
	stream = take_playback();
	regmodel_poke(&fx.model, BASE(PLAY_INDEX) + ACE_SD_LPIB, 4, 0x12345678U);
	CHECK_EQ_U32(ace_stream_lpib(stream), 0x12345678U);
	CHECK_EQ_U32(ace_stream_lpib(NULL), 0);

	/* A stream with a prepared ring is forgotten when it is put back. */
	CHECK_EQ_INT(prepare_usual(stream, 4), 0);
	CHECK_EQ_U32(ace_stream_position(stream), 4U * FRAGMENT);
	ace_stream_put(&fx.pool, stream);
	CHECK(fx.pool.stream[0].io == NULL);
	CHECK_EQ_U32(fx.pool.stream[0].prepared, 0);
	stream = take_playback();
	CHECK_EQ_U32(ace_stream_position(stream), 0);

	/* A stream with no ring freezes and stops at 0 whatever the fragment. */
	ace_stream_freeze(stream, 5);
	CHECK_EQ_U32(ace_stream_position(stream), 0);
	CHECK_EQ_INT(ace_stream_stop(stream, 3), 0);
	CHECK_EQ_U32(ace_stream_position(stream), 0);
	regmodel_trace_clear(&fx.model);
	error = ace_stream_start(stream);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(regmodel_trace_count(&fx.model), 0);

	CHECK_EQ_U32(fake_failures(), 0);
	fixture_done();
}

/* One case of the table: a test function and the variant it is given. */
struct test_case {
	void (*run)(unsigned variant);
	unsigned variant;
};

#define CASE(function, variant) { function, variant }

/* Adapters for the cases that take no variant or a split variant. */
static void case_format(unsigned v) { (void)v; test_format_code(); }
static void case_bdl(unsigned v) { (void)v; test_bdl_fill(); }
static void case_pool(unsigned v) { (void)v; test_pool(); }
static void case_prepare(unsigned v) { (void)v; test_prepare_trace(); }
static void case_start_stop(unsigned v) { (void)v; test_start_stop(); }
static void case_bad(unsigned v) { (void)v; test_prepare_bad(); }
static void case_ack(unsigned v) { (void)v; test_ack(); }
static void case_lpib(unsigned v) { (void)v; test_lpib_reuse(); }
static void case_stop_reset(unsigned v) { (void)v; test_stop_reset(); }
static void case_deadline(unsigned v) { test_deadline(v / 2U, (int)(v % 2U)); }

int
main(void)
{
	static const struct test_case cases[] = {
		CASE(case_format, 0),
		CASE(case_bdl, 0),
		CASE(case_pool, 0),
		CASE(case_prepare, 0),
		CASE(case_start_stop, 0),
		CASE(case_bad, 0),
		CASE(case_deadline, 0),
		CASE(case_deadline, 1),
		CASE(case_deadline, 2),
		CASE(case_deadline, 3),
		CASE(case_deadline, 4),
		CASE(case_deadline, 5),
		CASE(case_deadline, 6),
		CASE(case_deadline, 7),
		CASE(case_deadline, 8),
		CASE(case_deadline, 9),
		CASE(case_ack, 0),
		CASE(case_lpib, 0),
		CASE(case_stop_reset, 0)
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run(cases[index].variant);
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-stream: case %u failed\n", index);
			failed = 1;
		}
	}
	return failed;
}
