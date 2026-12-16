/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake BAR0 of the ACE controller.  See regmodel.h.
 */

#include <stdlib.h>
#include <string.h>

#include "fake-kern.h"
#include "regmodel.h"

static void *
model_context(
	struct regmodel *model)
{
	return model;
}

static uint32_t
bar_load(
	const struct regmodel *model,
	uint32_t offset,
	unsigned width)
{
	uint32_t value;

	value = 0;
	memcpy(&value, model->bar + offset, width);
	return value;
}

static void
bar_store(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	uint32_t value)
{
	memcpy(model->bar + offset, &value, width);
}

uint32_t
regmodel_peek(
	const struct regmodel *model,
	uint32_t offset,
	unsigned width)
{
	return bar_load(model, offset, width);
}

void
regmodel_poke(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	uint32_t value)
{
	bar_store(model, offset, width, value);
}

static void
trace_add(
	struct regmodel *model,
	unsigned write,
	unsigned width,
	unsigned shared,
	uint32_t offset,
	uint32_t value)
{
	struct regmodel_trace *grown;
	size_t capacity;

	if (model->trace_count == model->trace_capacity) {
		capacity = model->trace_capacity == 0 ? 256 :
		    model->trace_capacity * 2;
		grown = realloc(model->trace, capacity * sizeof(*grown));
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "trace out of memory");
			return;
		}
		model->trace = grown;
		model->trace_capacity = capacity;
	}
	grown = &model->trace[model->trace_count++];
	grown->write = write;
	grown->width = width;
	grown->shared = shared;
	grown->under_irq_lock = model->irq_lock != NULL &&
	    fake_lock_held_by_me(model->irq_lock);
	grown->offset = offset;
	grown->value = value;
}

void
regmodel_init(
	struct regmodel *model,
	struct spinlock *irq_lock)
{
	memset(model, 0, sizeof(*model));
	model->irq_lock = irq_lock;
	model->io.context = model_context(model);
}

void
regmodel_free(
	struct regmodel *model)
{
	free(model->trace);
	model->trace = NULL;
	model->trace_count = 0;
	model->trace_capacity = 0;
}

void
regmodel_range(
	struct regmodel *model,
	uint32_t start,
	uint32_t end)
{
	if (model->range_count == REGMODEL_RANGES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many ranges");
		return;
	}
	model->range_start[model->range_count] = start;
	model->range_end[model->range_count] = end;
	model->range_count++;
}

void
regmodel_register(
	struct regmodel *model,
	const struct regmodel_rule *rule)
{
	if (model->rule_count == REGMODEL_RULES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many rules");
		return;
	}
	model->rules[model->rule_count++] = *rule;
}

void
regmodel_add_stream(
	struct regmodel *model,
	const struct regmodel_stream *stream)
{
	if (model->stream_count == REGMODEL_STREAMS_MAX) {
		fake_fail(__FILE__, __LINE__, "too many streams");
		return;
	}
	model->streams[model->stream_count++] = *stream;
}

void
regmodel_set_controller(
	struct regmodel *model,
	uint32_t gctl_offset,
	uint32_t crst_mask,
	uint32_t losidv_offset)
{
	model->gctl_offset = gctl_offset;
	model->crst_mask = crst_mask;
	model->losidv_offset = losidv_offset;
}

void
regmodel_add_window(
	struct regmodel *model,
	const struct regmodel_window *window)
{
	if (model->window_count == REGMODEL_RANGES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many windows");
		return;
	}
	model->windows[model->window_count++] = *window;
}

void
regmodel_set_bdl_reader(
	struct regmodel *model,
	regmodel_bdl_reader_t reader,
	void *context)
{
	model->bdl_reader = reader;
	model->bdl_context = context;
}

void
regmodel_set_dma_check(
	struct regmodel *model,
	regmodel_dma_check_t check,
	void *context)
{
	model->dma_check = check;
	model->dma_context = context;
}

void
regmodel_expect_start(
	struct regmodel *model,
	unsigned stream_index,
	uint64_t ring_bus,
	uint32_t fragment_bytes,
	uint32_t first_fragment)
{
	struct regmodel_stream *stream;

	if (stream_index >= model->stream_count) {
		fake_fail(__FILE__, __LINE__, "no stream %u", stream_index);
		return;
	}
	stream = &model->streams[stream_index];
	stream->expect_set = 1;
	stream->expect_ring_bus = ring_bus;
	stream->expect_fragment_bytes = fragment_bytes;
	stream->expect_first_fragment = first_fragment;
}

size_t
regmodel_trace_count(
	const struct regmodel *model)
{
	return model->trace_count;
}

const struct regmodel_trace *
regmodel_trace_at(
	const struct regmodel *model,
	size_t index)
{
	return index < model->trace_count ? &model->trace[index] : NULL;
}

void
regmodel_trace_clear(
	struct regmodel *model)
{
	model->trace_count = 0;
}

/*
 * Checks one access against the ranges, the widths and the link windows.
 */
static void
access_check(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	int write,
	int shared_path)
{
	unsigned index;
	int inside;
	const struct regmodel_rule *rule;

	inside = 0;
	for (index = 0; index < model->range_count; index++) {
		if (offset >= model->range_start[index] &&
		    offset + width <= model->range_end[index])
			inside = 1;
	}
	if (offset + width > REGMODEL_BAR_SIZE ||
	    (model->range_count != 0 && !inside))
		fake_fail(__FILE__, __LINE__, "access outside the registers: "
			  "offset 0x%x width %u", (unsigned)offset, width);
	for (index = 0; index < model->rule_count; index++) {
		rule = &model->rules[index];
		if (offset + width <= rule->offset ||
		    rule->offset + rule->width <= offset)
			continue;
		if (rule->offset != offset || rule->width != width)
			fake_fail(__FILE__, __LINE__, "access of width %u at "
				  "0x%x overlaps the %u-bit register at 0x%x",
				  width, (unsigned)offset, rule->width * 8U,
				  (unsigned)rule->offset);
		if (write && rule->shared && !shared_path)
			fake_fail(__FILE__, __LINE__, "shared register 0x%x "
				  "written outside update_shared32",
				  (unsigned)offset);
	}
	for (index = 0; index < model->window_count; index++) {
		const struct regmodel_window *window;

		window = &model->windows[index];
		if (offset >= window->start && offset < window->end &&
		    (bar_load(model, window->spa_offset, 4) &
		     window->spa_mask) == 0)
			fake_fail(__FILE__, __LINE__, "link window access at "
				  "0x%x with the link power down",
				  (unsigned)offset);
	}
}

static const struct regmodel_stream *
stream_by_ctl(
	const struct regmodel *model,
	uint32_t offset)
{
	unsigned index;

	for (index = 0; index < model->stream_count; index++) {
		if (offset >= model->streams[index].ctl_offset &&
		    offset < model->streams[index].ctl_offset + 3U)
			return &model->streams[index];
	}
	return NULL;
}

/*
 * Checks a start: everything the stream needs is programmed, and the buffer
 * list starts at the fragment the framework expects.
 */
static void
start_check(
	struct regmodel *model,
	struct regmodel_stream *stream)
{
	uint64_t bdl;
	uint64_t entry;
	uint64_t want;

	if (bar_load(model, stream->bdlpl_offset, 4) == 0 &&
	    bar_load(model, stream->bdlpu_offset, 4) == 0)
		fake_fail(__FILE__, __LINE__, "stream started without a "
			  "buffer list");
	if (bar_load(model, stream->cbl_offset, 4) == 0)
		fake_fail(__FILE__, __LINE__, "stream started without a "
			  "cyclic buffer length");
	if (bar_load(model, stream->lvi_offset, 2) == 0 &&
	    bar_load(model, stream->cbl_offset, 4) == 0)
		fake_fail(__FILE__, __LINE__, "stream started without a last "
			  "valid index");
	if (stream->pcmsycm_offset != 0 &&
	    (bar_load(model, stream->pcmsycm_offset, 2) == 0))
		fake_fail(__FILE__, __LINE__, "stream started without its "
			  "tag %u in the stream map", stream->tag);
	if (!stream->expect_set || model->bdl_reader == NULL)
		return;
	bdl = ((uint64_t)bar_load(model, stream->bdlpu_offset, 4) << 32) |
	    bar_load(model, stream->bdlpl_offset, 4);
	if (model->bdl_reader(model->bdl_context, bdl, &entry) != 0) {
		fake_fail(__FILE__, __LINE__, "the buffer list at 0x%lx is "
			  "not readable", (unsigned long)bdl);
		return;
	}
	want = stream->expect_ring_bus + (uint64_t)
	    stream->expect_first_fragment * stream->expect_fragment_bytes;
	if (entry != want)
		fake_fail(__FILE__, __LINE__, "stream starts at 0x%lx, "
			  "want 0x%lx", (unsigned long)entry,
			  (unsigned long)want);
}

static void
rule_apply(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	uint32_t value)
{
	unsigned index;
	struct regmodel_rule *rule;
	struct regmodel_stream *stream;
	uint32_t old;
	uint32_t srst;

	for (index = 0; index < model->rule_count; index++) {
		rule = &model->rules[index];
		if (rule->offset == offset && rule->width == width &&
		    rule->on_write != NULL)
			rule->on_write(model, offset, value, rule->context);
	}
	if (model->crst_mask != 0 && offset == model->gctl_offset &&
	    (value & model->crst_mask) == 0)
		regmodel_controller_reset(model, 0);
	stream = (struct regmodel_stream *)stream_by_ctl(model, offset);
	if (stream != NULL && offset == stream->ctl_offset) {
		srst = stream->srst_mask;
		old = bar_load(model, offset, 4);
		(void)old;
		if ((value & srst) == 0 && srst != 0 &&
		    bar_load(model, stream->dpib_offset, 4) != 0)
			bar_store(model, stream->dpib_offset, 4, 0);
	}
}

static void
write_access(
	struct regmodel *model,
	uint32_t offset,
	unsigned width,
	uint32_t value,
	int shared_path)
{
	struct regmodel_stream *stream;
	uint32_t before;

	access_check(model, offset, width, 1, shared_path);
	if (offset + width > REGMODEL_BAR_SIZE)
		return;
	stream = (struct regmodel_stream *)stream_by_ctl(model, offset);
	before = 0;
	if (stream != NULL)
		before = bar_load(model, stream->ctl_offset, 4);
	bar_store(model, offset, width, value);
	trace_add(model, 1, width, (unsigned)shared_path, offset, value);
	if (stream != NULL && offset == stream->ctl_offset &&
	    (before & stream->run_mask) == 0 &&
	    (value & stream->run_mask) != 0)
		start_check(model, stream);
	rule_apply(model, offset, width, value);
}

static uint32_t
read_access(
	struct regmodel *model,
	uint32_t offset,
	unsigned width)
{
	unsigned index;
	uint32_t value;

	access_check(model, offset, width, 0, 0);
	if (offset + width > REGMODEL_BAR_SIZE)
		return 0;
	value = bar_load(model, offset, width);
	for (index = 0; index < model->stream_count; index++) {
		const struct regmodel_stream *stream;

		stream = &model->streams[index];
		if (offset == stream->dpib_offset &&
		    (bar_load(model, stream->ctl_offset, 4) &
		     stream->run_mask) == 0) {
			model->stale_position_reads++;
			if (model->strict_stale)
				fake_fail(__FILE__, __LINE__, "position of a "
					  "stopped stream read");
		}
	}
	trace_add(model, 0, width, 0, offset, value);
	return value;
}

void
regmodel_controller_reset(
	struct regmodel *model,
	int positions_all_ones)
{
	unsigned index;
	const struct regmodel_stream *stream;

	for (index = 0; index < model->stream_count; index++) {
		stream = &model->streams[index];
		bar_store(model, stream->ctl_offset, 4, 0);
		bar_store(model, stream->cbl_offset, 4, 0);
		bar_store(model, stream->lvi_offset, 2, 0);
		bar_store(model, stream->bdlpl_offset, 4, 0);
		bar_store(model, stream->bdlpu_offset, 4, 0);
		bar_store(model, stream->dpib_offset, 4,
			  positions_all_ones ? 0xffffffffU : 0);
		if (stream->pcmsycm_offset != 0)
			bar_store(model, stream->pcmsycm_offset, 2, 0);
	}
	if (model->losidv_offset != 0)
		bar_store(model, model->losidv_offset, 2, 0);
}

void
regmodel_dma_advance(
	struct regmodel *model,
	unsigned stream_index,
	uint32_t bytes)
{
	const struct regmodel_stream *stream;
	uint32_t ring;
	uint32_t position;
	uint32_t fragment;

	if (stream_index >= model->stream_count)
		return;
	stream = &model->streams[stream_index];
	if ((bar_load(model, stream->ctl_offset, 4) & stream->run_mask) == 0)
		return;
	ring = bar_load(model, stream->cbl_offset, 4);
	if (ring == 0)
		return;
	if (model->dma_check != NULL && model->bdl_reader != NULL) {
		uint64_t bdl;
		uint64_t entry;

		bdl = ((uint64_t)bar_load(model, stream->bdlpu_offset, 4) <<
		    32) | bar_load(model, stream->bdlpl_offset, 4);
		if (model->bdl_reader(model->bdl_context, bdl, &entry) == 0 &&
		    !model->dma_check(model->dma_context, entry))
			fake_fail(__FILE__, __LINE__, "DMA into the freed "
				  "buffer at 0x%lx", (unsigned long)entry);
	}
	position = bar_load(model, stream->dpib_offset, 4) % ring;
	fragment = stream->expect_fragment_bytes;
	if (fragment != 0 && position / fragment != (position + bytes) /
	    fragment)
		bar_store(model, stream->sts_offset, 1,
			  bar_load(model, stream->sts_offset, 1) |
			  stream->bcis_mask);
	bar_store(model, stream->dpib_offset, 4, (position + bytes) % ring);
}

/*
 * The io table.
 */
static struct regmodel *
from(
	void *context)
{
	return context;
}

static uint8_t
io_read8(void *context, uint32_t offset)
{
	return (uint8_t)read_access(from(context), offset, 1);
}

static void
io_write8(void *context, uint32_t offset, uint8_t value)
{
	write_access(from(context), offset, 1, value, 0);
}

static uint16_t
io_read16(void *context, uint32_t offset)
{
	return (uint16_t)read_access(from(context), offset, 2);
}

static void
io_write16(void *context, uint32_t offset, uint16_t value)
{
	write_access(from(context), offset, 2, value, 0);
}

static uint32_t
io_read32(void *context, uint32_t offset)
{
	return read_access(from(context), offset, 4);
}

static void
io_write32(void *context, uint32_t offset, uint32_t value)
{
	write_access(from(context), offset, 4, value, 0);
}

static void
io_update_shared32(
	void *context,
	uint32_t offset,
	uint32_t mask,
	uint32_t value)
{
	struct regmodel *model;
	uint32_t current;

	model = from(context);
	if (model->irq_lock != NULL &&
	    !fake_lock_held_by_me(model->irq_lock))
		fake_fail(__FILE__, __LINE__, "update_shared32 of 0x%x "
			  "without irq_lock", (unsigned)offset);
	current = bar_load(model, offset, 4);
	current = (current & ~mask) | (value & mask);
	write_access(model, offset, 4, current, 1);
}

static void
io_spin_us(void *context, unsigned microseconds)
{
	(void)context;
	fake_clock_advance_us(microseconds);
}

static void
io_sleep_us(void *context, unsigned microseconds)
{
	(void)context;
	/* A mutex may be held across a sleep; a spinlock may not. */
	if (fake_spinlocks_held() != 0)
		fake_fail(__FILE__, __LINE__, "sleep_us with a spinlock held");
	fake_clock_advance_us(microseconds);
}

static uint64_t
io_now_us(void *context)
{
	(void)context;
	return fake_clock_us();
}

const struct drv_ace_io *
regmodel_io(
	struct regmodel *model)
{
	model->io.context = model;
	model->io.read8 = io_read8;
	model->io.write8 = io_write8;
	model->io.read16 = io_read16;
	model->io.write16 = io_write16;
	model->io.read32 = io_read32;
	model->io.write32 = io_write32;
	model->io.update_shared32 = io_update_shared32;
	model->io.spin_us = io_spin_us;
	model->io.sleep_us = io_sleep_us;
	model->io.now_us = io_now_us;
	return &model->io;
}
