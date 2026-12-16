/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire command words of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "sdw-cmd.h"

/*
 * Builds one command word.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cmd_build(
	enum sdw_cmd_op op,
	unsigned dev_num,
	unsigned wire_address,
	uint8_t data,
	int ssp,
	uint32_t *word)
{
	(void)op;
	(void)dev_num;
	(void)wire_address;
	(void)data;
	(void)ssp;
	(void)word;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Judges the responses of one batch of commands.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cmd_result(
	const uint32_t *responses,
	unsigned count,
	uint8_t *data)
{
	(void)responses;
	(void)count;
	(void)data;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Splits a logical register address into the page registers and the wire
 * address.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cmd_page_split(
	uint32_t address,
	uint8_t *page1,
	uint8_t *page2,
	uint16_t *wire_address,
	int *paged)
{
	(void)address;
	(void)page1;
	(void)page2;
	(void)wire_address;
	(void)paged;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Decodes the six identification bytes of a peripheral.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_devid_decode(
	const uint8_t id[6],
	struct sdw_devid *out)
{
	(void)id;
	(void)out;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Decodes the address value that firmware gives a peripheral.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_adr_decode(
	uint64_t adr,
	struct sdw_adr *out)
{
	(void)adr;
	(void)out;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
