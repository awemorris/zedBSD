/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake CS35L56 amplifier.  See ampmodel.h.
 */

#include <errno.h>
#include <string.h>

#include "ampmodel.h"
#include "fake-kern.h"

void
ampmodel_init(
	struct ampmodel *model)
{
	memset(model, 0, sizeof(*model));
}

void
ampmodel_define(
	struct ampmodel *model,
	uint32_t address,
	uint32_t reset_value)
{
	struct ampmodel_register *entry;

	if (model->reg_count == AMPMODEL_REGISTERS_MAX) {
		fake_fail(__FILE__, __LINE__, "too many registers");
		return;
	}
	entry = &model->reg[model->reg_count++];
	entry->address = address;
	entry->value = reset_value;
	entry->reset_value = reset_value;
	entry->present = 1;
}

static struct ampmodel_register *
find(
	struct ampmodel *model,
	uint32_t address)
{
	unsigned index;

	for (index = 0; index < model->reg_count; index++) {
		if (model->reg[index].address == address)
			return &model->reg[index];
	}
	return NULL;
}

static int
transfer_begin(
	struct ampmodel *model,
	uint32_t address,
	struct ampmodel_register **entry)
{
	if (fake_clock_us() < model->reset_until_us) {
		fake_fail(__FILE__, __LINE__, "transfer during the reset");
		return EBUSY;
	}
	*entry = find(model, address);
	if (*entry == NULL) {
		fake_fail(__FILE__, __LINE__, "register 0x%x is not in the "
			  "amp", (unsigned)address);
		return EIO;
	}
	model->transfers++;
	return 0;
}

int
ampmodel_read(
	struct ampmodel *model,
	uint32_t address,
	uint32_t *value)
{
	struct ampmodel_register *entry;
	int error;

	error = transfer_begin(model, address, &entry);
	if (error != 0)
		return error;
	*value = entry->value;
	return 0;
}

int
ampmodel_write(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value)
{
	struct ampmodel_register *entry;
	int error;

	error = transfer_begin(model, address, &entry);
	if (error != 0)
		return error;
	entry->value = value;
	return 0;
}

void
ampmodel_soft_reset(
	struct ampmodel *model,
	unsigned duration_us)
{
	unsigned index;

	for (index = 0; index < model->reg_count; index++)
		model->reg[index].value = model->reg[index].reset_value;
	model->reset_until_us = fake_clock_us() + duration_us;
}
