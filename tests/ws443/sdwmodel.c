/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake SoundWire manager and peripherals.  See sdwmodel.h.
 */

#include <stdlib.h>
#include <string.h>

#include "fake-kern.h"
#include "sdwmodel.h"

void
sdwmodel_init(
	struct sdwmodel *model)
{
	memset(model, 0, sizeof(*model));
}

void
sdwmodel_free(
	struct sdwmodel *model)
{
	free(model->trace);
	model->trace = NULL;
	model->trace_count = 0;
	model->trace_capacity = 0;
}

void
sdwmodel_allow(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t start,
	uint32_t end)
{
	unsigned count;

	count = model->range_count[space];
	if (count == SDWMODEL_RANGES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many ranges");
		return;
	}
	model->range_start[space][count] = start;
	model->range_end[space][count] = end;
	model->range_count[space]++;
}

static void
trace_add(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	unsigned write,
	uint32_t offset,
	uint32_t value)
{
	struct sdwmodel_access *grown;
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
	grown->space = space;
	grown->write = write;
	grown->offset = offset;
	grown->value = value;
}

static int
allowed(
	const struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	unsigned index;

	for (index = 0; index < model->range_count[space]; index++) {
		if (offset >= model->range_start[space][index] &&
		    offset + 4U <= model->range_end[space][index])
			return 1;
	}
	return 0;
}

uint32_t
sdwmodel_read32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset)
{
	uint32_t value;

	if (!allowed(model, space, offset)) {
		fake_fail(__FILE__, __LINE__, "read of offset 0x%x outside "
			  "the %s space", (unsigned)offset,
			  space == SDWMODEL_SPACE_IP ? "IP" : "base");
		return 0;
	}
	memcpy(&value, &model->space[space][offset], 4);
	trace_add(model, space, 0, offset, value);
	return value;
}

void
sdwmodel_write32(
	struct sdwmodel *model,
	enum sdwmodel_space space,
	uint32_t offset,
	uint32_t value)
{
	if (!allowed(model, space, offset)) {
		fake_fail(__FILE__, __LINE__, "write of offset 0x%x outside "
			  "the %s space", (unsigned)offset,
			  space == SDWMODEL_SPACE_IP ? "IP" : "base");
		return;
	}
	memcpy(&model->space[space][offset], &value, 4);
	trace_add(model, space, 1, offset, value);
}

void
sdwmodel_attach(
	struct sdwmodel *model,
	unsigned slot,
	const uint8_t device_id[6])
{
	if (slot >= SDWMODEL_PERIPHERALS) {
		fake_fail(__FILE__, __LINE__, "no peripheral slot %u", slot);
		return;
	}
	memset(&model->peripheral[slot], 0, sizeof(model->peripheral[slot]));
	model->peripheral[slot].present = 1;
	memcpy(model->peripheral[slot].device_id, device_id, 6);
	model->peripheral[slot].interrupt_mask = 0x07;
}

size_t
sdwmodel_trace_count(
	const struct sdwmodel *model)
{
	return model->trace_count;
}

const struct sdwmodel_access *
sdwmodel_trace_at(
	const struct sdwmodel *model,
	size_t index)
{
	return index < model->trace_count ? &model->trace[index] : NULL;
}
