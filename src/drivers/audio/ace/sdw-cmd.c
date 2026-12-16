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
 * The position of each field of a command word.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (the command word field definitions).  The synchronisation tag is bit 31,
 * the operation bits 30:28, the device number bits 27:24, the register
 * address bits 23:8 and the data bits 7:0.
 */
#define CMD_SSP_TAG		0x80000000UL
#define CMD_OP_SHIFT		28
#define CMD_DEV_SHIFT		24
#define CMD_ADDRESS_SHIFT	8

/*
 * The bits of a response word.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (the response word field definitions).  Bit 0 is the acknowledge, bit 1
 * the negative acknowledge, bits 15:8 the data that was read.
 */
#define RESP_ACK		0x01UL
#define RESP_NAK		0x02UL
#define RESP_DATA_SHIFT		8

/*
 * The first logical address that does not exist, the first one that needs a
 * page, and the part of an address the wire carries.
 *
 * Value(s) referenced: Linux 7.1 include/linux/soundwire/sdw_registers.h
 * (the address page mask definitions) and include/linux/soundwire/sdw.h
 * (the highest register address).  The page registers hold address bits
 * 30:23 and 22:15, and the wire carries the low 15 bits with bit 15 set.
 */
#define ADDRESS_LIMIT		0x48000000UL
#define ADDRESS_PAGED		0x8000UL
#define ADDRESS_WIRE_MASK	0x7FFFUL

/*
 * Builds one command word.
 *
 * The word layout is the manager's: the stream-sync tag, the operation, the
 * device number, the 16-bit wire address and the data byte.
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
	uint32_t built;

	/* Refuses a missing output. */
	if (word == NULL)
		return EINVAL;

	/* Refuses an operation that is not a read or a write. */
	if (op != SDW_CMD_OP_READ && op != SDW_CMD_OP_WRITE)
		return EINVAL;

	/*
	 * Refuses a device number that no peripheral can have: 12 to 14 are
	 * not assignable and nothing above 15 fits the field.
	 */
	if (dev_num >= 12U && dev_num != SDW_DEV_BROADCAST)
		return EINVAL;

	/* Refuses an address that does not fit the 16-bit wire field. */
	if (wire_address > 0xFFFFU)
		return EINVAL;

	/* Packs the operation, the device number and the address. */
	built = (uint32_t)op << CMD_OP_SHIFT;
	built |= (uint32_t)dev_num << CMD_DEV_SHIFT;
	built |= (uint32_t)wire_address << CMD_ADDRESS_SHIFT;

	/* A read carries no data, a write carries the byte to write. */
	if (op == SDW_CMD_OP_WRITE)
		built |= data;

	/* Asks for the command to be issued at the next sync point. */
	if (ssp != 0)
		built |= CMD_SSP_TAG;

	/* Hands the built word to the caller. */
	*word = built;

	/* Succeeded: the word is built. */
	return 0;
}

/*
 * Judges the responses of one batch of commands.
 *
 * A negative acknowledge in any word outranks a missing acknowledge in
 * another, because the first means the peripheral refused and the second only
 * that nobody answered.
 */
int
sdw_cmd_result(
	const uint32_t *responses,
	unsigned count,
	uint8_t *data)
{
	unsigned index;
	unsigned refused;
	unsigned silent;

	/* Refuses a missing array or a count the batch cannot have. */
	if (responses == NULL || count == 0U || count > SDW_CMD_BATCH_MAX)
		return EINVAL;

	/* Counts the words that were refused and the words nobody answered. */
	refused = 0;
	silent = 0;
	for (index = 0; index < count; index++) {
		if ((responses[index] & RESP_NAK) != 0)
			refused++;
		if ((responses[index] & RESP_ACK) == 0)
			silent++;
	}

	/* A refusal by the peripheral is an error of the device. */
	if (refused != 0)
		return EIO;

	/* No answer at all means the peripheral is not there. */
	if (silent != 0)
		return ENODATA;

	/* Copies out the bytes that the reads returned. */
	if (data != NULL) {
		for (index = 0; index < count; index++)
			data[index] = (uint8_t)(responses[index] >> RESP_DATA_SHIFT);
	}

	/* Succeeded: every word was acknowledged. */
	return 0;
}

/*
 * Splits a logical register address into the page registers and the wire
 * address.
 */
int
sdw_cmd_page_split(
	uint32_t address,
	uint8_t *page1,
	uint8_t *page2,
	uint16_t *wire_address,
	int *paged)
{
	/* Refuses a missing output. */
	if (page1 == NULL || page2 == NULL || wire_address == NULL ||
	    paged == NULL)
		return EINVAL;

	/* Refuses an address above the highest one a peripheral decodes. */
	if (address >= ADDRESS_LIMIT)
		return EINVAL;

	/* A low address goes on the wire as it is, with no page. */
	if (address < ADDRESS_PAGED) {
		*paged = 0;
		*page1 = 0;
		*page2 = 0;
		*wire_address = (uint16_t)address;

		/* Succeeded: no page is needed. */
		return 0;
	}

	/*
	 * A high address needs the two page registers and a wire address
	 * whose bit 15 selects the paged window.
	 */
	*paged = 1;
	*page1 = (uint8_t)((address >> 23) & 0xFFU);
	*page2 = (uint8_t)((address >> 15) & 0xFFU);
	*wire_address = (uint16_t)((address & ADDRESS_WIRE_MASK) | ADDRESS_PAGED);

	/* Succeeded: the address is split. */
	return 0;
}

/*
 * Decodes the six identification bytes of a peripheral.
 */
int
sdw_devid_decode(
	const uint8_t id[6],
	struct sdw_devid *out)
{
	/* Refuses a missing argument. */
	if (id == NULL || out == NULL)
		return EINVAL;

	/*
	 * Byte 0 holds the version in its high nibble and the unique number
	 * in its low nibble; bytes 1 and 2 the manufacturer, bytes 3 and 4
	 * the part, byte 5 the class, each most significant byte first.
	 */
	out->reserved = 0;
	out->version = (unsigned)(id[0] >> 4);
	out->unique = (unsigned)(id[0] & 0x0FU);
	out->manufacturer = ((unsigned)id[1] << 8) | (unsigned)id[2];
	out->part = ((unsigned)id[3] << 8) | (unsigned)id[4];
	out->class_code = (unsigned)id[5];

	/* Succeeded: the identity is decoded. */
	return 0;
}

/*
 * Decodes the address value that firmware gives a peripheral.
 */
int
sdw_adr_decode(
	uint64_t adr,
	struct sdw_adr *out)
{
	/* Refuses a missing output. */
	if (out == NULL)
		return EINVAL;

	/*
	 * The value is the six identification bytes in bits 47:0 with the
	 * link number in bits 51:48.
	 */
	out->reserved = 0;
	out->link = (unsigned)((adr >> 48) & 0x0FU);
	out->version = (unsigned)((adr >> 44) & 0x0FU);
	out->unique = (unsigned)((adr >> 40) & 0x0FU);
	out->manufacturer = (unsigned)((adr >> 24) & 0xFFFFU);
	out->part = (unsigned)((adr >> 8) & 0xFFFFU);
	out->class_code = (unsigned)(adr & 0xFFU);

	/* Succeeded: the address is decoded. */
	return 0;
}
