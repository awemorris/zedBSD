/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A stage 2 for testing stage 1: it checks the record stage 1 left, reads the
 * first block of the first partition and writes its CRC-32 on the console.
 */

#include "mp1.h"

/* The block read from the card; it lives in bss and is aligned for the reader. */
static uint32_t probe_block[MP1_BLOCK_BYTES / 4U];

/*
 * Reads the block and reports it.
 */
void
mp1_stage2_main(
	const struct mp1_record *record)
{
	struct mp1_sd_card card;
	uint32_t crc;
	int error;

	/* Refuses a record that stage 1 did not write. */
	if (record->magic != MP1_RECORD_MAGIC)
		mp1_stop(MP1_LED_STAGE2, "record", "bad magic");
	if (record->version != MP1_RECORD_VERSION)
		mp1_stop(MP1_LED_STAGE2, "record", "unknown version");
	if (record->size != (uint32_t)sizeof(*record))
		mp1_stop(MP1_LED_STAGE2, "record", "bad size");

	/* Goes on with the card as stage 1 left it. */
	mp1_sd_resume(&card, record->block_addressed, record->rca);
	error = mp1_sd_read(&card, MP1_PARTITION_LBA, 1U, probe_block);
	if (error != MP1_SD_OK)
		mp1_stop(MP1_LED_SD_READ, "block 2048", mp1_sd_result_name(error));

	/* Reports what the block holds. */
	crc = mp1_crc32(probe_block, sizeof(probe_block));
	mp1_uart_puts("loader: block 2048 crc32 ");
	mp1_uart_put_hex(crc, 8U);
	mp1_uart_puts("\n");

	mp1_wait();
}
