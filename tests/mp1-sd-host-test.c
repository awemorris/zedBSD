/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests bootloader/mp1/sd.c on the host against a model of the SD controller's
 * registers and of a card.  tests/mp1-stage-host-test.py builds it with a copy
 * of mp1.h whose register and time accesses are the functions below.
 *
 * The model answers every command at once, so no test waits for the card.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp1.h"

/* The controller's registers, as offsets from its base. */
#define REG_CTRL	0x00U
#define REG_CLKDIV	0x04U
#define REG_CMD		0x08U
#define REG_ARG		0x0CU
#define REG_IRQ_STAT	0x1CU
#define REG_RESP0	0x24U
#define REG_DATA	0x34U

/* The status bits the model sets. */
#define ST_CMD_DONE	0x0008U
#define ST_DAT_DONE	0x0010U
#define ST_CMD_TIMEOUT	0x0020U
#define ST_CMD_CRC	0x0040U
#define ST_DAT_CRC	0x0100U
#define ST_TX_EMPTY	0x0400U
#define ST_RX_EMPTY	0x1000U

/* The states of the card the model knows. */
#define CARD_IDLE	0U
#define CARD_READY	1U
#define CARD_IDENT	2U
#define CARD_STANDBY	3U
#define CARD_TRANSFER	4U

#define CARD_RCA	0x1234U

/* The whole model; reset_model() gives it a fresh card between the cases. */
struct model {
	uint32_t cpu_hz;
	uint32_t periph_hz;
	uint32_t ctrl;
	uint32_t clkdiv;
	uint32_t arg;
	uint32_t status;
	uint32_t irq;
	uint32_t response;
	uint32_t fifo[128];
	uint32_t fifo_head;
	uint32_t fifo_count;

	uint32_t state;
	int application;
	int version2;
	int high_capacity;
	int absent;
	int wide;
	uint32_t power_up_polls;

	uint32_t fault_index;
	uint32_t fault_status;
	uint32_t fault_response;
	uint32_t fault_count;

	uint32_t init_clocks;
	uint32_t reads;
	uint32_t last_read_argument;
	uint32_t identify_divider;
	uint32_t protocol_errors;
	uint64_t time;
};

/* The one model; the register functions below work on it. */
static struct model model;

/* The checks made and failed so far. */
static unsigned checks;
static unsigned failed;

static void expect(int condition, const char *message);
static void reset_model(void);
static void run_command(uint32_t command);
static uint32_t pattern(uint64_t block, uint32_t word);
static int read_matches(struct mp1_sd_card *card, uint64_t lba, uint32_t blocks);
static void test_cards(void);
static void test_retries(void);
static void test_clocks(void);

/* Reads a modelled register. */
uint32_t
mp1_read32(
	uintptr_t address)
{
	uint32_t value;

	/* The clock rates of the SysRegs. */
	if (address == MP1_SYSREGS_CPU_HZ)
		return model.cpu_hz;
	if (address == MP1_SYSREGS_PERIPH_HZ)
		return model.periph_hz;

	/* The controller's registers. */
	switch (address - MP1_SDIO_BASE) {
	case 0x18U:
		value = model.status | ST_TX_EMPTY | (model.fifo_count << 24);
		if (model.fifo_count == 0U)
			value |= ST_RX_EMPTY;
		return value;
	case REG_IRQ_STAT:
		return model.irq;
	case REG_RESP0:
		return model.response;
	case REG_DATA:
		if (model.fifo_count == 0U) {
			model.protocol_errors++;
			return 0;
		}
		value = model.fifo[model.fifo_head];
		model.fifo_head++;
		model.fifo_count--;
		return value;
	default:
		return 0;
	}
}

/* Writes a modelled register. */
void
mp1_write32(
	uintptr_t address,
	uint32_t value)
{
	/* Only the controller matters to these tests. */
	switch (address - MP1_SDIO_BASE) {
	case REG_CTRL:
		if ((value & 0x04U) != 0U) {
			model.status = 0;
			model.irq = 0;
			model.fifo_count = 0;
		}
		if ((value & 0x18U) != 0U)
			model.fifo_count = 0;
		if ((value & 0x20U) != 0U)
			model.init_clocks++;
		model.ctrl = value & 0x43U;
		break;
	case REG_CLKDIV:
		model.clkdiv = value;
		break;
	case REG_ARG:
		model.arg = value;
		break;
	case REG_IRQ_STAT:
		model.irq &= ~value;
		break;
	case REG_CMD:
		if ((value & 0x8000U) != 0U)
			run_command(value);
		break;
	default:
		break;
	}
}

/* Time moves a little at every look, so every wait ends. */
uint64_t
mp1_time(void)
{
	model.time += 1000U;
	return model.time;
}

/*
 * Runs the tests and reports the count.
 */
int
main(void)
{
	test_cards();
	test_retries();
	test_clocks();

	/* The last line says how it went. */
	printf("%u checks, %u failed\n", checks, failed);
	if (failed != 0U)
		return 1;

	return 0;
}

/* Counts one check. */
static void
expect(
	int condition,
	const char *message)
{
	checks++;
	if (!condition) {
		failed++;
		printf("FAIL: %s\n", message);
	}
}

/* Puts a working version 2 high-capacity card and the current clocks in place. */
static void
reset_model(void)
{
	memset(&model, 0, sizeof(model));
	model.cpu_hz = 200000000U;
	model.periph_hz = 100000000U;
	model.version2 = 1;
	model.high_capacity = 1;
	model.power_up_polls = 3;
}

/* Answers a command the way the controller and a card would, at once. */
static void
run_command(
	uint32_t command)
{
	uint32_t index;
	uint32_t word;
	uint64_t block;
	int application;
	int check_crc;

	index = command & 0x3FU;
	check_crc = (command & 0x100U) != 0U;
	model.status = ST_CMD_DONE;
	model.irq |= 1U;
	application = model.application;
	model.application = 0;

	/* The identification runs at no more than 400 kHz. */
	if (index == 0U)
		model.identify_divider = model.clkdiv;

	/* R3 carries no CRC; every other response does. */
	if (index != 0U && (index != 41U) != check_crc)
		model.protocol_errors++;

	/* An injected fault replaces the card's answer. */
	if (model.fault_count != 0U && index == model.fault_index) {
		model.fault_count--;
		model.status |= model.fault_status;
		model.response = model.fault_response;
		if (index == 17U) {
			model.reads++;
			model.status |= ST_DAT_DONE;
			model.fifo_head = 0;
			model.fifo_count = 128;
			memset(model.fifo, 0, sizeof(model.fifo));
		}
		return;
	}

	if (model.absent != 0 && index != 0U) {
		model.status |= ST_CMD_TIMEOUT;
		return;
	}

	switch (index) {
	case 0:
		model.state = CARD_IDLE;
		model.wide = 0;
		break;
	case 8:
		if (model.version2 == 0) {
			model.status |= ST_CMD_TIMEOUT;
			break;
		}
		model.response = model.arg & 0xFFFU;
		break;
	case 55:
		if (model.state >= CARD_STANDBY && (model.arg >> 16) != CARD_RCA)
			model.protocol_errors++;
		model.response = 0x20U | (model.state << 9);
		model.application = 1;
		break;
	case 41:
		if (application == 0) {
			model.status |= ST_CMD_TIMEOUT;
			break;
		}
		model.response = 0x00300000U;
		if (model.power_up_polls != 0U) {
			model.power_up_polls--;
			break;
		}
		model.response |= 0x80000000U;
		if (model.high_capacity != 0 && (model.arg & 0x40000000U) != 0U)
			model.response |= 0x40000000U;
		model.state = CARD_READY;
		break;
	case 2:
		model.state = CARD_IDENT;
		break;
	case 3:
		model.response = CARD_RCA << 16;
		model.state = CARD_STANDBY;
		break;
	case 7:
		if ((model.arg >> 16) != CARD_RCA)
			model.protocol_errors++;
		model.response = 0x700U;
		model.state = CARD_TRANSFER;
		break;
	case 16:
		if (model.arg != 512U)
			model.protocol_errors++;
		model.response = 0x900U;
		break;
	case 6:
		if (application == 0 || model.arg != 2U)
			model.protocol_errors++;
		model.wide = 1;
		model.response = 0x920U;
		break;
	case 12:
		model.status |= ST_CMD_TIMEOUT;
		break;
	case 13:
		model.response = 0x900U;
		break;
	case 17:
		model.reads++;
		model.last_read_argument = model.arg;
		if (model.state != CARD_TRANSFER) {
			model.status |= ST_CMD_TIMEOUT;
			break;
		}
		if (model.wide != 0 && (model.ctrl & 0x02U) == 0U)
			model.protocol_errors++;
		if (model.periph_hz / (2U * (model.clkdiv + 1U)) > 17000000U)
			model.protocol_errors++;
		block = model.arg;
		if (model.high_capacity == 0)
			block = model.arg / 512U;
		for (word = 0; word < 128U; word++)
			model.fifo[word] = pattern(block, word);
		model.fifo_head = 0;
		model.fifo_count = 128;
		model.status |= ST_DAT_DONE;
		model.response = 0x900U;
		break;
	default:
		model.status |= ST_CMD_TIMEOUT;
		break;
	}
}

/* The words a block of the modelled card holds. */
static uint32_t
pattern(
	uint64_t block,
	uint32_t word)
{
	return (uint32_t)(block * 1000003U) ^ (word * 0x01010101U);
}

/* Reads blocks and compares them with what the card holds. */
static int
read_matches(
	struct mp1_sd_card *card,
	uint64_t lba,
	uint32_t blocks)
{
	static uint32_t buffer[8 * 128];
	uint32_t block;
	uint32_t word;
	int error;

	error = mp1_sd_read(card, lba, blocks, buffer);
	if (error != MP1_SD_OK)
		return 0;
	for (block = 0; block < blocks; block++) {
		for (word = 0; word < 128U; word++) {
			if (buffer[block * 128U + word] != pattern(lba + block, word))
				return 0;
		}
	}

	return 1;
}

/* The two kinds of card, an absent one and bad arguments. */
static void
test_cards(void)
{
	static uint32_t buffer[129];
	struct mp1_sd_card card;
	int error;

	reset_model();
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_OK, "init of a high-capacity card");
	expect(card.block_addressed == 1U && card.rca == CARD_RCA, "its addressing and RCA");
	expect(card.control == 0x03U && model.ctrl == 0x03U, "four bits wide with the clock on");
	expect(model.clkdiv == 2U && card.clock_hz == 16666666U, "16.7 MHz from 100 MHz");
	expect(model.identify_divider == 124U, "400 kHz from 100 MHz");
	expect(model.init_clocks == 1U, "one bring-up");
	expect(read_matches(&card, 5, 3), "blocks 5 to 7");
	expect(model.last_read_argument == 7U, "a block-addressed card takes the number");

	reset_model();
	model.version2 = 0;
	model.high_capacity = 0;
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_OK && card.block_addressed == 0U, "init of a version 1 card");
	expect(read_matches(&card, 3, 1), "block 3 of a byte-addressed card");
	expect(model.last_read_argument == 1536U, "a byte-addressed card takes the offset");
	error = mp1_sd_read(&card, 0x800000U, 1U, buffer);
	expect(error == MP1_SD_BAD_ARGUMENT, "a byte address beyond 32 bits");
	error = mp1_sd_read(&card, 0U, 1U, (uint8_t *)buffer + 1);
	expect(error == MP1_SD_BAD_ARGUMENT, "an unaligned buffer");

	reset_model();
	model.absent = 1;
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_NO_CARD, "no card");
	expect(model.init_clocks == 3U, "no card is tried three times");
	expect(model.protocol_errors == 0U, "protocol with no card");
}

/* Lost and damaged responses, data and card errors. */
static void
test_retries(void)
{
	static uint32_t buffer[128];
	struct mp1_sd_card card;
	int error;

	reset_model();
	model.fault_index = 3;
	model.fault_status = ST_CMD_CRC;
	model.fault_count = 1;
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_OK && model.init_clocks == 2U, "one damaged response restarts the bring-up");
	expect(read_matches(&card, 1, 1), "a read after the second bring-up");

	reset_model();
	model.fault_index = 2;
	model.fault_status = ST_CMD_CRC;
	model.fault_count = 3;
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_RESPONSE_CRC && model.init_clocks == 3U, "three failures stop the bring-up");
	expect(model.protocol_errors == 0U, "protocol while retrying");

	reset_model();
	(void)mp1_sd_init(&card);
	model.fault_index = 17;
	model.fault_status = ST_DAT_CRC;
	model.fault_response = 0x900U;
	model.fault_count = 2;
	model.reads = 0;
	expect(read_matches(&card, 9, 1) && model.reads == 3U, "a block is read on the third try");
	model.fault_count = 3;
	model.reads = 0;
	error = mp1_sd_read(&card, 9U, 1U, buffer);
	expect(error == MP1_SD_DATA_CRC && model.reads == 3U, "three data CRC errors fail the read");

	model.fault_status = 0;
	model.fault_response = 0x80000900U;
	model.fault_count = 3;
	error = mp1_sd_read(&card, 9U, 1U, buffer);
	expect(error == MP1_SD_CARD_ERROR, "an error bit in the card's status");
	expect(model.protocol_errors == 0U, "protocol of the reads");
}

/* The clock rates the SysRegs report, believed or not. */
static void
test_clocks(void)
{
	/* The periph rate reported, the divider and the card clock it gives. */
	static const uint32_t cases[][3] = {
		{ 100000000U, 2U, 16666666U },
		{ 125000000U, 3U, 15625000U },
		{ 10000000U, 0U, 5000000U },
		{ 1000000000U, 29U, 16666666U },
		{ 0U, 5U, 16666666U },
		{ 9999999U, 5U, 16666666U },
		{ 1000000001U, 5U, 16666666U },
		{ 2000000000U, 5U, 16666666U }
	};
	/* The CPU rate reported and the ticks of one second it gives. */
	static const uint32_t rates[][2] = {
		{ 200000000U, 200000000U },
		{ 10000000U, 10000000U },
		{ 1000000000U, 1000000000U },
		{ 0U, 400000000U },
		{ 9999999U, 400000000U },
		{ 1000000001U, 400000000U },
		{ 2000000000U, 400000000U }
	};
	struct mp1_sd_card card;
	size_t index;
	uint64_t ticks;
	int error;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reset_model();
		model.periph_hz = cases[index][0];
		mp1_sd_resume(&card, 1U, CARD_RCA);
		expect(model.clkdiv == cases[index][1] && card.clock_hz == cases[index][2], "the transfer divider");
	}

	reset_model();
	model.periph_hz = 125000000U;
	error = mp1_sd_init(&card);
	expect(error == MP1_SD_OK && model.identify_divider == 156U && model.clkdiv == 3U, "a 125 MHz peripheral clock");

	for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++) {
		reset_model();
		model.cpu_hz = rates[index][0];
		ticks = mp1_ticks(1000U);
		expect(ticks == rates[index][1], "the ticks of a second");
	}
}
