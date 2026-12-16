/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A fake CS35L56 amplifier behind the codec's SPI controller: the skeleton.
 *
 * The amp keeps a table of 32-bit registers by address.  A soft reset
 * returns every register to its default, so a value written before the reset
 * is seen gone.  A transfer that arrives while the reset is in progress is a
 * test failure.  Time is the fake kernel's virtual clock.  The register map
 * and the framing of the SPI transfers are added by the phases that
 * implement them.
 */

#ifndef ACE_TEST_AMPMODEL_H
#define ACE_TEST_AMPMODEL_H

#include <stddef.h>
#include <stdint.h>

#define AMPMODEL_REGISTERS_MAX	128U

struct ampmodel_register {
	uint32_t address;
	uint32_t value;
	uint32_t reset_value;
	int present;
};

struct ampmodel {
	struct ampmodel_register reg[AMPMODEL_REGISTERS_MAX];
	unsigned reg_count;
	uint64_t reset_until_us;
	unsigned transfers;
};

void
ampmodel_init(
	struct ampmodel *model);

/*
 * Declares a register with the value it has after a reset.
 */
void
ampmodel_define(
	struct ampmodel *model,
	uint32_t address,
	uint32_t reset_value);

/*
 * Reads and writes a register.  An address that is not defined, and a
 * transfer during a reset, are failures.  Returns 0 or an errno.
 */
int
ampmodel_read(
	struct ampmodel *model,
	uint32_t address,
	uint32_t *value);

int
ampmodel_write(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value);

/*
 * Starts a soft reset: every register returns to its default and transfers
 * are refused for duration_us of virtual time.
 */
void
ampmodel_soft_reset(
	struct ampmodel *model,
	unsigned duration_us);

#endif
