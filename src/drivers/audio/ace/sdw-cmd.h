/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire command words, their responses, and the pure decoding of the
 * device identity and of the paging of a register address.
 *
 * The module is pure: it neither reads a register nor takes a lock.  The
 * wire address handled here is the 16-bit address that appears in a command;
 * the 32-bit logical address of a peripheral register is split into a page
 * and a wire address by sdw_cmd_page_split.
 */

#ifndef SDW_CMD_H
#define SDW_CMD_H

#include <stddef.h>
#include <stdint.h>

/*
 * The most words one batch of commands carries.
 */
#define SDW_CMD_BATCH_MAX 8U

/*
 * The device number that addresses every peripheral at once.
 */
#define SDW_DEV_BROADCAST 15U

/*
 * The command operations the driver issues.
 *
 * The values are the encodings of the operation field of a command word.
 * Other encodings, including the ping the manager issues by itself, are
 * reserved and refused by sdw_cmd_build.
 */
enum sdw_cmd_op {
	SDW_CMD_OP_READ = 2,
	SDW_CMD_OP_WRITE = 3
};

/*
 * The identity a peripheral reports in its six identification bytes.
 *
 * One instance stands for one decoded identity.
 */
struct sdw_devid {
	/* fields: begin */
	unsigned reserved;
	unsigned version;
	unsigned unique;
	unsigned manufacturer;
	unsigned part;
	unsigned class_code;
	/* fields: end */
};

/*
 * The identity of a peripheral as the firmware describes it.
 *
 * One instance stands for one decoded _ADR value and is compared with a
 * struct sdw_devid.
 */
struct sdw_adr {
	/* fields: begin */
	unsigned reserved;
	unsigned link;
	unsigned version;
	unsigned unique;
	unsigned manufacturer;
	unsigned part;
	unsigned class_code;
	/* fields: end */
};

/*
 * One step of an uninterrupted sequence of register writes.
 *
 * A sequence is a table of these steps issued back to back; delay_us is a
 * busy wait of at most 50 microseconds after the write (0 for none).  The
 * address is the 32-bit logical address.
 */
struct sdw_seq_step {
	uint32_t address;
	uint32_t value;
	unsigned delay_us;
};

/*
 * Builds one command word.
 *
 * Input: op is a value of enum sdw_cmd_op; dev_num is 0, 1 to 11 or
 * SDW_DEV_BROADCAST; wire_address is 0 to 0xFFFF; data is the byte to write
 * (ignored for a read); ssp is nonzero to have the manager issue the command
 * at the next stream sync point; word is not NULL.
 * Output: on success *word is the command word; on error it is untouched.
 * Precondition: none.
 * Errors: EINVAL when op is not a command, dev_num is 12 to 14 or above 15,
 * or wire_address is above 0xFFFF.
 * Spec: Cadence manager command word layout (vendor specific); MIPI
 * SoundWire 1.2 for the device numbers.
 * Untrusted input: all arguments are range checked before they are shifted.
 * Locks: none; the function is pure.
 */
int
sdw_cmd_build(
	enum sdw_cmd_op op,
	unsigned dev_num,
	unsigned wire_address,
	uint8_t data,
	int ssp,
	uint32_t *word);

/*
 * Judges the responses of one batch of commands.
 *
 * Input: responses is an array of count response words, count is 1 to
 * SDW_CMD_BATCH_MAX; data is an array of count bytes, or NULL when the
 * caller does not read.
 * Output: on success data[i] is the byte read by command i.  On EIO and
 * ENODATA data is unspecified.
 * Precondition: none.
 * Errors: EIO when any word is a negative acknowledge, ENODATA when no word
 * is a negative acknowledge but a word has no acknowledge, EINVAL for a bad
 * count or a NULL responses.
 * Spec: Cadence manager response word layout (vendor specific).
 * Untrusted input: the words are arbitrary; at most count words are read.
 * Locks: none; the function is pure.
 */
int
sdw_cmd_result(
	const uint32_t *responses,
	unsigned count,
	uint8_t *data);

/*
 * Splits a logical register address into the page registers and the wire
 * address.
 *
 * Input: address is the 32-bit logical address, below 0x48000000; page1,
 * page2, wire_address and paged are not NULL.
 * Output: on success *paged is 0 and *wire_address is the address for an
 * address below 0x8000.  Otherwise *paged is 1, *page1 holds bits 30:23 of
 * the address, *page2 holds bits 22:15, and *wire_address is
 * (address & 0x7FFF) | 0x8000.
 * Precondition: none.
 * Errors: EINVAL when address is 0x48000000 or above.
 * Spec: MIPI SoundWire 1.2 address paging.
 * Untrusted input: address is arbitrary and fully range checked.
 * Locks: none; the function is pure.
 */
int
sdw_cmd_page_split(
	uint32_t address,
	uint8_t *page1,
	uint8_t *page2,
	uint16_t *wire_address,
	int *paged);

/*
 * Decodes the six identification bytes of a peripheral.
 *
 * Input: id is six bytes; out is not NULL.
 * Output: on success out holds the version, manufacturer, part, class and
 * unique number.
 * Precondition: none.
 * Errors: EINVAL for a NULL argument.
 * Spec: MIPI SoundWire 1.2 device identification registers.
 * Untrusted input: any six bytes decode.
 * Locks: none; the function is pure.
 */
int
sdw_devid_decode(
	const uint8_t id[6],
	struct sdw_devid *out);

/*
 * Decodes the address value that firmware gives a peripheral.
 *
 * Input: adr is the 64-bit value; out is not NULL.
 * Output: on success out holds the link, version, unique number,
 * manufacturer, part and class.
 * Precondition: none.
 * Errors: EINVAL for a NULL argument.
 * Spec: MIPI DisCo for SoundWire, the _ADR encoding.
 * Untrusted input: any value decodes.
 * Locks: none; the function is pure.
 */
int
sdw_adr_decode(
	uint64_t adr,
	struct sdw_adr *out);

#endif
