/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the SD memory card layer on a fake controller with a fake SD
 * card behind it.
 *
 * The fake controller implements struct drv_sd_host_ops.  The fake card
 * keeps the SD state machine (idle, ready, ident, stby, tran, data, rcv,
 * prg), answers the commands the SD rules allow in each state, stores
 * blocks, and takes injected faults.  It returns a response in the layout
 * sd-card.h describes.  A card can also stay busy, in programming or in
 * another state, lose or corrupt the answers of one command, and change what
 * it says of itself after a reset.  The kernel functions the layer calls are
 * replaced here: a counter that moves by the sleeps, a mutex that fails the run when
 * it is taken twice or slept on with a long sleep, and a disk registry that
 * counts what is allocated, published and destroyed.
 *
 * Each scenario runs in its own process, since the layer keeps its two units
 * for the life of the system:
 *
 *   sd-card-host-test SCENARIO
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/mmc/sd-card.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <uapi/errno.h>

/* The fake card's capacity in blocks. */
#define CARD_BLOCKS		4096U
#define CARD_BYTES		((size_t)CARD_BLOCKS * 512U)

/* The card's states, numbered as the current state field of its status. */
#define ST_IDLE			0U
#define ST_READY		1U
#define ST_IDENT		2U
#define ST_STBY			3U
#define ST_TRAN			4U
#define ST_DATA			5U
#define ST_RCV			6U
#define ST_PRG			7U

/* The bits of the card status the model sets. */
#define R1_OUT_OF_RANGE		0x80000000U
#define R1_WP_VIOLATION		0x04000000U
#define R1_CARD_ECC_FAILED	0x00200000U
#define R1_ERROR		0x00080000U
#define R1_READY_FOR_DATA	0x00000100U
#define R1_APP_CMD		0x00000020U

/* The most commands a scenario may send before it is taken as looping for ever. */
#define COMMAND_LIMIT		400000U

/* A busy time that never ends. */
#define FOR_EVER		(~(uint64_t)0 / 2U)

/* One command the layer sent. */
struct sent {
	uint32_t index;
	uint32_t argument;
	enum drv_sd_response kind;
	uint32_t block_size;
	uint32_t block_count;
	int write;
	int app;
	unsigned resets_before;
};

/* One clock the layer set, and how many block commands had been sent by then. */
struct clock_set {
	uint64_t hz;
	unsigned block_commands;
};

/* The fake controller and the card in its slot. */
struct model {
	/* The card. */
	int present;
	int version2;
	int high_capacity;
	uint32_t rca;
	uint32_t cid[4];
	uint32_t csd[4];
	uint8_t scr[8];
	uint8_t switch_selected;
	unsigned state;
	int app;
	int powered_polls;
	int powered_left;
	int programming_left;
	uint8_t memory[CARD_BYTES];

	/* Injected faults. */
	int data_crc;
	int fail_multiple;
	int stop_out_of_range;
	uint32_t status_error;
	int status_error_count;
	int write_protect_command;
	int write_protect_status;
	int programming_polls;
	int hung;
	int swap_on_reset;

	/* How the card describes itself. */
	int switch_support;
	int drop_capacity_bit;
	int set_capacity_bit;
	uint32_t echo_flip;
	int no_app_bit;
	uint32_t swap_csd_size;
	uint32_t swap_csd_bit;

	/* One command answered with a fault, or with an error bit, so many times. */
	uint32_t fault_index;
	int fault_app;
	enum drv_sd_fault fault_kind;
	int fault_skip;
	int fault_count;
	int fault_without_errno;
	int errno_without_fault;
	uint32_t error_index;
	int error_app;
	int error_count;

	/*
	 * A write keeps the card programming this long, only the next write when
	 * program_once is set; CMD13 may answer another state for ever.
	 */
	uint64_t program_us;
	int program_once;
	int fail_multiple_after_reset;
	uint64_t busy_until;
	unsigned stuck_state;
	int status_error_skip;

	/* A block whose data never moves. */
	int bad_block_set;
	uint32_t bad_block;

	/* What happened. */
	unsigned total_commands;
	unsigned reset_while_programming;
	unsigned unlocked_commands;
	struct sent log[4096];
	unsigned sent_count;
	unsigned counts[64][2];
	struct clock_set clocks[64];
	unsigned clock_count;
	uint32_t widths[16];
	unsigned width_count;
	unsigned resets;
	unsigned block_commands;
	unsigned violations;
};

static struct model card;

/* The fake monotonic counter in microseconds. */
static uint64_t fake_now;

/* The locks held, the long sleeps and the sleeps of one millisecond. */
static int locks_held;
static unsigned long_sleeps;
static unsigned millisecond_sleeps;
static unsigned pause_sleeps;

/* The disks: allocated, published, destroyed, and what was told. */
static unsigned disks_allocated;
static unsigned disks_published;
static unsigned disks_destroyed;
static int create_fail;
static struct disk *held_disks[64];
static unsigned gone_calls;
static unsigned gone_posted;
static struct disk *gone_disk;
static unsigned forgot_calls;
static uint32_t stats_kind;

/* The lines logged. */
static unsigned log_lines;

/* The completed request's outcome. */
static int completed_error;
static size_t completed_bytes;

/* How many checks failed. */
static int failures;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("PASS: %s\n", what);
	} else {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Sets width bits of a 128-bit register at start. */
static void
set_bits(
	uint32_t *words,
	uint32_t start,
	uint32_t width,
	uint32_t value)
{
	uint32_t bit;
	uint32_t position;

	for (bit = 0; bit < width; bit++) {
		position = start + bit;
		if (((value >> bit) & 1U) != 0)
			words[position / 32U] |= 1U << (position % 32U);
		else
			words[position / 32U] &= ~(1U << (position % 32U));
	}
}

/* Writes a version 1 CSD's capacity fields. */
static void
set_csd_v1(
	uint32_t size,
	uint32_t multiplier,
	uint32_t length)
{
	memset(card.csd, 0, sizeof(card.csd));
	set_bits(card.csd, 126U, 2U, 0U);
	set_bits(card.csd, 84U, 12U, 0x5b5U);
	set_bits(card.csd, 80U, 4U, length);
	set_bits(card.csd, 62U, 12U, size);
	set_bits(card.csd, 47U, 3U, multiplier);
}

/* Writes a version 2 (or later) CSD with the given structure and size. */
static void
set_csd_v2(
	uint32_t structure,
	uint32_t size)
{
	memset(card.csd, 0, sizeof(card.csd));
	set_bits(card.csd, 126U, 2U, structure);
	set_bits(card.csd, 84U, 12U, 0x5b5U);
	set_bits(card.csd, 80U, 4U, 9U);
	set_bits(card.csd, 48U, 22U, size);
}

/* Builds a card: version 2 or 1, its CID, CSD, SCR and contents. */
static void
insert_card(
	int version2)
{
	size_t index;

	memset(&card, 0, sizeof(card));
	card.present = 1;
	card.version2 = version2;
	card.high_capacity = version2;
	card.rca = 0xb368U;
	card.powered_polls = 2;
	card.switch_selected = 1U;
	card.switch_support = 1;

	/* Manufacturer 03, OEM "SD", product "SU08G", revision 8.0, serial 12345678. */
	set_bits(card.cid, 120U, 8U, 0x03U);
	set_bits(card.cid, 104U, 16U, ('S' << 8) | 'D');
	set_bits(card.cid, 96U, 8U, 'S');
	set_bits(card.cid, 88U, 8U, 'U');
	set_bits(card.cid, 80U, 8U, '0');
	set_bits(card.cid, 72U, 8U, '8');
	set_bits(card.cid, 64U, 8U, 'G');
	set_bits(card.cid, 56U, 8U, 0x80U);
	set_bits(card.cid, 24U, 32U, 0x12345678U);

	/* 4096 blocks: version 2 (3 + 1) * 1024, version 1 (1023 + 1) << 11 bytes. */
	if (version2)
		set_csd_v2(1U, 3U);
	else
		set_csd_v1(1023U, 0U, 9U);

	/* Specification 2.00, one and four data lines. */
	card.scr[0] = 0x02U;
	card.scr[1] = 0x05U;

	/* A pattern that names each block. */
	for (index = 0; index < CARD_BYTES; index++)
		card.memory[index] = (uint8_t)(index * 7U + index / 512U);
}

/* The card status in the current state. */
static uint32_t
card_status(
	void)
{
	uint32_t status;

	status = card.state << 9;
	if (card.state == ST_TRAN || card.state == ST_STBY || card.state == ST_PRG)
		status |= R1_READY_FOR_DATA;
	return status;
}

/* Fails a command the card does not answer. */
static int
no_response(
	struct drv_sd_command *command)
{
	command->fault = DRV_SD_FAULT_NO_RESPONSE;
	return ETIMEDOUT;
}

/* Answers a short response. */
static int
answer(
	struct drv_sd_command *command,
	uint32_t value)
{
	command->response[0] = value;
	command->response[1] = 0;
	command->response[2] = 0;
	command->response[3] = 0;
	command->fault = DRV_SD_FAULT_NONE;
	return 0;
}

/* The response a command expects, from the SD command table. */
static enum drv_sd_response
expected_kind(
	uint32_t index,
	int app)
{
	if (app) {
		if (index == 41U)
			return DRV_SD_RESPONSE_SHORT_NO_CRC;
		return DRV_SD_RESPONSE_SHORT;
	}
	if (index == 0U)
		return DRV_SD_RESPONSE_NONE;
	if (index == 2U || index == 9U)
		return DRV_SD_RESPONSE_LONG;
	if (index == 7U || index == 12U)
		return DRV_SD_RESPONSE_BUSY;
	return DRV_SD_RESPONSE_SHORT;
}

/*
 * Takes the injected fault of this command, if it has one.  The command does
 * not reach the card, and what the response holds is then garbage with error
 * bits, which the layer must not read.  A data fault is put on after the card
 * ran the command, by the caller.
 */
static int
take_fault(
	struct drv_sd_command *command,
	int app)
{
	if (card.fault_count == 0 || command->index != card.fault_index || app != card.fault_app)
		return 0;
	if (card.fault_skip > 0) {
		card.fault_skip--;
		return 0;
	}
	card.fault_count--;
	return 1;
}

/* The errno a fault goes with. */
static int
fault_errno(
	enum drv_sd_fault fault)
{
	switch (fault) {
	case DRV_SD_FAULT_NO_RESPONSE:
	case DRV_SD_FAULT_DATA_TIMEOUT:
		return ETIMEDOUT;
	case DRV_SD_FAULT_RESPONSE_CRC:
	case DRV_SD_FAULT_DATA_CRC:
		return EILSEQ;
	default:
		return EIO;
	}
}

/* Runs a block read or write. */
static int
run_blocks(
	struct drv_sd_command *command)
{
	uint32_t block;
	uint32_t count;
	uint32_t status;
	int write;
	int multiple;

	write = command->index == 24U || command->index == 25U;
	multiple = command->index == 18U || command->index == 25U;
	count = command->block_count;
	card.block_commands++;

	if (command->data == NULL || command->block_size != 512U || command->write != write ||
	    (!multiple && count != 1U) || (multiple && count < 2U)) {
		card.violations++;
		command->fault = DRV_SD_FAULT_HOST;
		return EINVAL;
	}

	/* A byte-addressed card takes a byte address. */
	block = command->argument;
	if (!card.high_capacity) {
		if (command->argument % 512U != 0)
			card.violations++;
		block = command->argument / 512U;
	}

	/* The response carries the state before the data. */
	status = card_status();
	if (block + count > CARD_BLOCKS) {
		answer(command, status | R1_OUT_OF_RANGE);
		command->fault = DRV_SD_FAULT_DATA_TIMEOUT;
		return ETIMEDOUT;
	}

	/* A protected card refuses a write and then lets the data time out. */
	if (write && card.write_protect_command) {
		answer(command, status | R1_WP_VIOLATION);
		command->fault = DRV_SD_FAULT_DATA_TIMEOUT;
		return ETIMEDOUT;
	}

	/* A multiple-block command stays open until CMD12, a single one does not. */
	if (multiple)
		card.state = write ? ST_RCV : ST_DATA;

	answer(command, status);

	if (card.bad_block_set && card.bad_block >= block && card.bad_block < block + count) {
		command->fault = DRV_SD_FAULT_DATA_TIMEOUT;
		return ETIMEDOUT;
	}
	if (card.fail_multiple && multiple) {
		command->fault = DRV_SD_FAULT_DATA_TIMEOUT;
		return ETIMEDOUT;
	}
	if (card.data_crc > 0) {
		card.data_crc--;
		command->fault = DRV_SD_FAULT_DATA_CRC;
		return EILSEQ;
	}

	if (write)
		memcpy(card.memory + (size_t)block * 512U, command->data, (size_t)count * 512U);
	else
		memcpy(command->data, card.memory + (size_t)block * 512U, (size_t)count * 512U);

	/* A card may stay programming for long after a write. */
	if (write && card.program_us != 0) {
		card.busy_until = card.program_us == FOR_EVER ? FOR_EVER : fake_now + card.program_us;
		if (card.program_once)
			card.program_us = 0;
	}

	/* A card programs what it received before it is ready again. */
	if (write && !multiple)
		card.programming_left = card.programming_polls;
	return 0;
}

/* Runs one command against the card. */
static int
run_command(
	struct drv_sd_command *command)
{
	uint32_t status;
	uint32_t value;
	unsigned word;
	int app;

	app = card.app;
	card.app = 0;

	/* CMD0 expects no response, so an empty slot takes it too. */
	if (command->index == 0U) {
		if (fake_now < card.busy_until)
			card.reset_while_programming++;
		card.busy_until = 0;
		card.state = ST_IDLE;
		command->fault = DRV_SD_FAULT_NONE;
		return 0;
	}
	if (!card.present || card.hung)
		return no_response(command);

	if (app) {
		switch (command->index) {
		case 41:
			if (card.state != ST_IDLE && card.state != ST_READY)
				return no_response(command);
			if (card.powered_left > 0) {
				card.powered_left--;
				return answer(command, 0x00ff8000U);
			}
			card.state = ST_READY;
			value = 0x80ff8000U;
			if (card.high_capacity)
				value |= 0x40000000U;
			if (card.drop_capacity_bit > 0) {
				card.drop_capacity_bit--;
				value &= ~0x40000000U;
			}
			if (card.set_capacity_bit)
				value |= 0x40000000U;
			return answer(command, value);
		case 51:
			if (card.state != ST_TRAN || command->block_size != 8U || command->block_count != 1U)
				return no_response(command);
			memcpy(command->data, card.scr, 8U);
			return answer(command, card_status());
		case 6:
			if (card.state != ST_TRAN)
				return no_response(command);
			return answer(command, card_status());
		default:
			return no_response(command);
		}
	}

	switch (command->index) {
	case 8:
		if (!card.version2 || card.state != ST_IDLE)
			return no_response(command);
		return answer(command, (command->argument & 0xfffU) ^ card.echo_flip);
	case 55:
		if (card.state >= ST_STBY && (command->argument >> 16) != card.rca)
			return no_response(command);
		card.app = 1;
		if (card.no_app_bit)
			return answer(command, card_status());
		return answer(command, card_status() | R1_APP_CMD);
	case 2:
		if (card.state != ST_READY)
			return no_response(command);
		card.state = ST_IDENT;
		for (word = 0; word < 4U; word++)
			command->response[word] = card.cid[word];
		command->fault = DRV_SD_FAULT_NONE;
		return 0;
	case 3:
		if (card.state != ST_IDENT)
			return no_response(command);
		card.state = ST_STBY;
		return answer(command, card.rca << 16);
	case 9:
		if (card.state != ST_STBY || (command->argument >> 16) != card.rca)
			return no_response(command);
		for (word = 0; word < 4U; word++)
			command->response[word] = card.csd[word];
		command->fault = DRV_SD_FAULT_NONE;
		return 0;
	case 7:
		if (card.state != ST_STBY || (command->argument >> 16) != card.rca)
			return no_response(command);
		status = card_status();
		card.state = ST_TRAN;
		return answer(command, status);
	case 16:
		if (card.state != ST_TRAN || command->argument != 512U)
			return no_response(command);
		return answer(command, card_status());
	case 6:
		if (card.state != ST_TRAN || command->block_size != 64U || command->block_count != 1U)
			return no_response(command);
		memset(command->data, 0, 64U);
		command->data[12] = 0x80U;
		command->data[13] = card.switch_support ? 0x03U : 0x01U;
		if ((command->argument & 0x80000000U) != 0)
			command->data[16] = card.switch_selected;
		return answer(command, card_status());
	case 17:
	case 18:
	case 24:
	case 25:
		if (card.state != ST_TRAN)
			return no_response(command);
		return run_blocks(command);
	case 12:
		/* A card with no transfer open finds CMD12 illegal and stays silent. */
		if (card.state != ST_DATA && card.state != ST_RCV)
			return no_response(command);
		status = card_status();
		if (card.state == ST_RCV)
			card.programming_left = card.programming_polls;
		card.state = ST_TRAN;
		if (card.stop_out_of_range > 0) {
			card.stop_out_of_range--;
			status |= R1_OUT_OF_RANGE;
		}
		return answer(command, status);
	case 13:
		if (card.state < ST_STBY || (command->argument >> 16) != card.rca)
			return no_response(command);
		status = card_status();
		if (fake_now < card.busy_until && card.state == ST_TRAN)
			return answer(command, ST_PRG << 9);
		if (card.stuck_state != 0)
			return answer(command, card.stuck_state << 9);
		if (card.programming_left > 0 && card.state == ST_TRAN) {
			card.programming_left--;
			status = (ST_PRG << 9) | R1_READY_FOR_DATA;
		}
		if (card.status_error_skip > 0) {
			card.status_error_skip--;
		} else if (card.status_error_count > 0) {
			card.status_error_count--;
			status |= card.status_error;
		}
		if (card.write_protect_status) {
			card.write_protect_status = 0;
			status |= R1_WP_VIOLATION;
		}
		return answer(command, status);
	default:
		return no_response(command);
	}
}

/* The host's send_command: records the command, then runs it. */
static int
host_send_command(
	void *context,
	struct drv_sd_command *command)
{
	struct sent *record;
	int app;
	int error;

	(void)context;
	app = card.app;
	card.total_commands++;
	if (command->index < 64U)
		card.counts[command->index][app != 0]++;
	if (card.total_commands > COMMAND_LIMIT) {
		printf("FAIL: the layer never stops sending commands\n");
		exit(1);
	}
	if (locks_held != 1)
		card.unlocked_commands++;
	if (card.sent_count < sizeof(card.log) / sizeof(card.log[0])) {
		record = &card.log[card.sent_count];
		record->index = command->index;
		record->argument = command->argument;
		record->kind = command->response_kind;
		record->block_size = command->block_size;
		record->block_count = command->block_count;
		record->write = command->write;
		record->app = app;
		record->resets_before = card.resets;
		card.sent_count++;
	}
	if (command->response_kind != expected_kind(command->index, app))
		card.violations++;
	if (command->data == NULL && (command->block_size != 0 || command->block_count != 0))
		card.violations++;

	command->fault = DRV_SD_FAULT_NONE;
	if (take_fault(command, app)) {
		card.app = 0;
		if (card.errno_without_fault) {
			command->response[0] = R1_WP_VIOLATION;
			return EIO;
		}
		if (card.fault_kind == DRV_SD_FAULT_DATA_CRC || card.fault_kind == DRV_SD_FAULT_DATA_TIMEOUT) {
			/* The card takes the command; only its data or its busy time fails. */
			(void)run_command(command);
			command->fault = card.fault_kind;
		} else {
			command->fault = card.fault_kind;
			if (card.fault_kind != DRV_SD_FAULT_NO_RESPONSE)
				command->response[0] = R1_WP_VIOLATION;
		}
		command->status = 0x1000U + (uint32_t)command->fault;
		if (card.fault_without_errno)
			return 0;
		return fault_errno(card.fault_kind);
	}
	error = run_command(command);
	if (card.error_count > 0 && command->index == card.error_index && app == card.error_app) {
		card.error_count--;
		command->response[0] |= R1_ERROR;
	}
	command->status = 0x1000U + (uint32_t)command->fault;
	return error;
}

/* The host's set_clock: sets exactly what was asked. */
static int
host_set_clock(
	void *context,
	uint64_t hz,
	uint64_t *actual)
{
	(void)context;
	if (card.clock_count < 64U) {
		card.clocks[card.clock_count].hz = hz;
		card.clocks[card.clock_count].block_commands = card.block_commands;
		card.clock_count++;
	}
	*actual = hz;
	return 0;
}

/* The host's set_bus_width. */
static int
host_set_bus_width(
	void *context,
	uint32_t lines)
{
	(void)context;
	if (card.width_count < 16U)
		card.widths[card.width_count++] = lines;
	return 0;
}

/* The host's reset: a controller that hung works again, and a swapped card shows. */
static int
host_reset(
	void *context)
{
	(void)context;
	if (locks_held != 1)
		card.unlocked_commands++;
	card.resets++;
	if (card.fail_multiple_after_reset)
		card.fail_multiple = 1;
	card.hung = 0;
	card.app = 0;
	if (card.swap_on_reset) {
		card.swap_on_reset = 0;
		set_bits(card.cid, 24U, 32U, 0x0badf00dU);
	}
	if (card.swap_csd_size != 0 && card.resets > 1U)
		set_bits(card.csd, 48U, 22U, card.swap_csd_size);
	if (card.swap_csd_bit != 0 && card.resets > 1U)
		set_bits(card.csd, card.swap_csd_bit, 1U, 1U);
	card.powered_left = card.powered_polls;
	return 0;
}

/* The fake controller's operations. */
static const struct drv_sd_host_ops host_ops = {
	.send_command = host_send_command,
	.set_clock = host_set_clock,
	.set_bus_width = host_set_bus_width,
	.reset = host_reset
};

bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	fake_now += 1U;
	*counter = fake_now;
	*frequency_hz = 1000000U;
	return true;
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)max_us;
	fake_now += min_us;
	if (min_us >= 100000U) {
		long_sleeps++;
		if (locks_held != 0) {
			printf("FAIL: a long sleep with the mutex held\n");
			failures++;
		}
	}
	if (min_us == 1000U)
		millisecond_sleeps++;
	if (min_us == 10000U)
		pause_sleeps++;
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	if (mutex->locked != 0) {
		printf("FAIL: the mutex was taken twice\n");
		failures++;
	}
	mutex->locked = 1;
	locks_held++;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	if (mutex->locked == 0) {
		printf("FAIL: a free mutex was released\n");
		failures++;
	}
	mutex->locked = 0;
	locks_held--;
}

struct disk *
disk_alloc(
	void)
{
	struct disk *disk;

	disk = calloc(1, sizeof(struct disk));
	if (disk != NULL && disks_allocated < 64U)
		held_disks[disks_allocated] = disk;
	disks_allocated++;
	return disk;
}

int
disk_create(
	struct disk *disk)
{
	(void)disk;
	if (create_fail)
		return ENOMEM;
	disks_published++;
	return 0;
}

int
disk_destroy(
	struct disk *disk)
{
	unsigned index;

	disks_destroyed++;
	for (index = 0; index < 64U; index++) {
		if (held_disks[index] == disk)
			held_disks[index] = NULL;
	}
	free(disk);
	return 0;
}

/* Frees the disks the layer published, as the kernel would once it retired them. */
static void
retire_disks(
	void)
{
	unsigned index;

	for (index = 0; index < 64U; index++) {
		free(held_disks[index]);
		held_disks[index] = NULL;
	}
}

void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	(void)disk;
	stats_kind = kind;
}

/* As the kernel does: every call closes the medium, and the removal is posted once per disk. */
void
disk_media_gone(
	struct disk *disk)
{
	gone_calls++;
	if (disk != gone_disk) {
		gone_disk = disk;
		gone_posted++;
	}
}

void
disk_persistence_forget(
	struct disk *disk)
{
	(void)disk;
	forgot_calls++;
}

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	(void)bio;
	completed_error = error;
	completed_bytes = transferred;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	log_lines++;
	va_start(arguments, format);
	printf("  log: ");
	vprintf(format, arguments);
	va_end(arguments);
}

/* The host description of the tests: four lines, runs of 32. */
static struct drv_sd_host
make_host(
	unsigned unit,
	uint64_t max_frequency)
{
	struct drv_sd_host host;

	memset(&host, 0, sizeof(host));
	host.name = "fake-mmc";
	host.ops = &host_ops;
	host.unit = unit;
	host.bus_width = 4U;
	host.max_frequency = max_frequency;
	host.run_blocks = 32U;
	return host;
}

/* Attaches the card in the slot to a unit. */
static int
attach(
	unsigned unit,
	uint64_t max_frequency,
	struct disk **disk)
{
	struct drv_sd_host host;

	host = make_host(unit, max_frequency);
	return drv_sd_card_attach(&host, disk);
}

/* Forgets the commands, clocks and sleeps seen so far. */
static void
clear_history(
	void)
{
	card.sent_count = 0;
	memset(card.counts, 0, sizeof(card.counts));
	card.clock_count = 0;
	card.width_count = 0;
	card.block_commands = 0;
	long_sleeps = 0;
	millisecond_sleeps = 0;
	pause_sleeps = 0;
}

/* Counts the commands of one index, application or not, past what the log keeps. */
static unsigned
count_sent(
	uint32_t index,
	int app)
{
	return card.counts[index][app != 0];
}

/* Submits one request to the disk and reports its error. */
static int
submit(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data)
{
	struct bio bio;

	memset(&bio, 0, sizeof(bio));
	bio.b_op = op;
	bio.b_disk = disk;
	bio.b_block = block;
	bio.b_mapped_block = block;
	bio.b_block_count = count;
	bio.b_data = data;
	completed_error = -1;
	completed_bytes = 0;
	(void)disk->d_ops->submit(disk, &bio);
	if (completed_error == 0 && completed_bytes != (size_t)count * 512U && op != BIO_FLUSH) {
		printf("FAIL: a completed request moved %lu bytes\n", (unsigned long)completed_bytes);
		failures++;
	}
	return completed_error;
}

/* A read that must return the card's blocks. */
static int
read_matches(
	struct disk *disk,
	uint32_t block,
	uint32_t count)
{
	static uint8_t data[64U * 512U];
	int error;

	memset(data, 0xcc, sizeof(data));
	error = submit(disk, BIO_READ, block, count, data);
	if (error != 0)
		return 0;
	return memcmp(data, card.memory + (size_t)block * 512U, (size_t)count * 512U) == 0;
}

/* A write whose blocks must reach the card. */
static int
write_reaches(
	struct disk *disk,
	uint32_t block,
	uint32_t count,
	uint8_t value)
{
	static uint8_t data[64U * 512U];
	int error;

	memset(data, value, sizeof(data));
	error = submit(disk, BIO_WRITE, block, count, data);
	if (error != 0)
		return 0;
	return memcmp(data, card.memory + (size_t)block * 512U, (size_t)count * 512U) == 0;
}

/* Attaches a capacity card and reports the block count, or 0. */
static uint64_t
capacity_of(
	unsigned unit,
	int *result)
{
	struct drv_sd_card_info info;
	struct disk *disk;
	int error;

	error = attach(unit, 25000000ULL, &disk);
	*result = error;
	if (error != 0)
		return 0;
	error = drv_sd_card_info(unit, &info);
	if (error != 0 || info.block_count != disk->d_block_count)
		return 0;
	return info.block_count;
}

static void
scenario_capacity_v1(
	void)
{
	uint64_t blocks;
	int error;

	/* (4095 + 1) * 2^(7 + 2) * 2^9 bytes = 4096 * 512 blocks. */
	insert_card(0);
	set_csd_v1(4095U, 7U, 9U);
	blocks = capacity_of(0, &error);
	check(error == 0 && blocks == 2097152ULL, "a version 1 CSD with READ_BL_LEN 9 gives 2097152 blocks");

	insert_card(0);
	set_csd_v1(4095U, 7U, 10U);
	blocks = capacity_of(1, &error);
	check(error == 0 && blocks == 4194304ULL, "a version 1 CSD with READ_BL_LEN 10 gives 4194304 blocks");
}

static void
scenario_capacity_v2(
	void)
{
	uint64_t blocks;
	int error;

	/* (7579 + 1) * 1024 blocks. */
	insert_card(1);
	set_csd_v2(1U, 7579U);
	blocks = capacity_of(0, &error);
	check(error == 0 && blocks == 7761920ULL, "a version 2 CSD with C_SIZE 7579 gives 7761920 blocks");

	insert_card(1);
	set_csd_v2(2U, 7579U);
	log_lines = 0;
	blocks = capacity_of(1, &error);
	check(error == ENOTSUP, "a version 3 CSD is ENOTSUP");
	check(log_lines == 1U, "the failure is logged once");
	check(disks_allocated == 1U, "no disk is allocated for it");

	set_csd_v2(1U, 7579U);
	blocks = capacity_of(1, &error);
	check(error == 0 && blocks == 7761920ULL, "the unit is free after the failure");
}

static void
scenario_sequence(
	void)
{
	static const struct {
		uint32_t index;
		int app;
		uint32_t argument;
	} expected[] = {
		{ 0, 0, 0 },
		{ 8, 0, 0x123U },
		{ 55, 0, 0 }, { 41, 1, 0x40300000U },
		{ 55, 0, 0 }, { 41, 1, 0x40300000U },
		{ 55, 0, 0 }, { 41, 1, 0x40300000U },
		{ 2, 0, 0 },
		{ 3, 0, 0 },
		{ 9, 0, 0xb3680000U },
		{ 7, 0, 0xb3680000U },
		{ 16, 0, 512U },
		{ 55, 0, 0xb3680000U }, { 51, 1, 0 },
		{ 55, 0, 0xb3680000U }, { 6, 1, 2U },
		{ 6, 0, 0x00ffffffU },
		{ 6, 0, 0x80fffff1U }
	};
	struct drv_sd_card_info info;
	struct disk *disk;
	unsigned count;
	unsigned position;
	int matches;
	int error;

	insert_card(1);
	error = attach(0, 50000000ULL, &disk);
	check(error == 0, "a version 2 card attaches");
	if (error != 0)
		return;

	count = sizeof(expected) / sizeof(expected[0]);
	matches = card.sent_count == count;
	for (position = 0; position < count && position < card.sent_count; position++) {
		if (card.log[position].index != expected[position].index ||
		    card.log[position].app != expected[position].app ||
		    card.log[position].argument != expected[position].argument) {
			printf("  command %u is %u (app %d) %08x\n",
			       position,
			       card.log[position].index,
			       card.log[position].app,
			       card.log[position].argument);
			matches = 0;
		}
	}
	check(matches, "CMD0, 8, ACMD41, 2, 3, 9, 7, 16, ACMD51, ACMD6, CMD6 check and set, with their arguments");
	check(card.violations == 0, "every command has its response kind and data shape");
	check(card.resets == 1U, "the controller is reset once");
	check(card.width_count == 1U && card.widths[0] == 4U, "the controller goes to four lines");
	check(card.clock_count == 2U && card.clocks[0].hz == 25000000ULL && card.clocks[1].hz == 50000000ULL,
	      "the clock runs at 25 MHz and then 50 MHz");

	error = drv_sd_card_info(0, &info);
	check(error == 0, "the card is described");
	check(info.csd_version == 2U && info.high_capacity == 1, "it is a high-capacity version 2 card");
	check(info.block_count == 4096ULL && info.rca == 0xb368U, "the capacity and the address are right");
	check((info.ocr & 0x40000000U) != 0, "the conditions are kept");
	check(info.manufacturer == 0x03U && strcmp(info.oem, "SD") == 0 && strcmp(info.product, "SU08G") == 0,
	      "the identity is decoded");
	check(info.revision == 0x80U && info.serial == 0x12345678U, "the revision and serial are decoded");
	check(info.bus_width == 4U && info.card_clock == 50000000ULL && info.high_speed == 1 && info.slowed == 0,
	      "the bus is as it runs");

	check(strcmp(disk->d_name, "mmcblk0") == 0, "the disk is mmcblk0");
	check(disk->d_flags == DISK_REMOVABLE && disk->d_block_size == 512U && disk->d_block_count == 4096ULL &&
	      disk->d_max_transfer_blocks == 32U, "the disk is removable, 512-byte, with runs of 32");
	check(stats_kind == 6U, "the disk counts as SD/MMC");

	clear_history();
	check(read_matches(disk, 5, 1), "a one-block read returns the block");
	check(card.sent_count == 1U && card.log[0].index == 17U && card.log[0].argument == 5U, "it is CMD17 alone");

	clear_history();
	check(read_matches(disk, 9, 8), "an eight-block read returns the blocks");
	check(card.sent_count == 2U && card.log[0].index == 18U && card.log[0].block_count == 8U &&
	      card.log[1].index == 12U, "it is CMD18 and CMD12");

	clear_history();
	check(write_reaches(disk, 100, 3, 0x5a), "a three-block write reaches the card");
	check(card.sent_count == 3U && card.log[0].index == 25U && card.log[1].index == 12U &&
	      card.log[2].index == 13U, "it is CMD25, CMD12 and CMD13");

	clear_history();
	check(read_matches(disk, 200, 40), "a forty-block read returns the blocks");
	check(count_sent(18, 0) == 2U && card.log[0].block_count == 32U && card.log[2].block_count == 8U &&
	      card.log[2].argument == 232U, "it moves in runs of 32");
	check(card.violations == 0, "no command broke a rule");
}

static void
scenario_version1(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(0);
	error = attach(1, 50000000ULL, &disk);
	check(error == 0, "a card that does not answer CMD8 attaches");
	if (error != 0)
		return;
	check(card.log[2].index == 55U && card.log[3].index == 41U && card.log[3].argument == 0x00300000U,
	      "ACMD41 does not ask for high capacity");
	check(strcmp(disk->d_name, "mmcblk1") == 0, "the disk is mmcblk1");
	error = drv_sd_card_info(1, &info);
	check(error == 0 && info.csd_version == 1U && info.high_capacity == 0 && info.block_count == 4096ULL,
	      "it is a version 1 card of 4096 blocks");
	clear_history();
	check(read_matches(disk, 3, 1) && card.log[0].argument == 3U * 512U, "it is addressed by byte");
	check(write_reaches(disk, 7, 2, 0x11), "a write reaches it");
	check(card.violations == 0, "no command broke a rule");
}

static void
scenario_empty_slot(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	card.present = 0;
	disk = NULL;
	log_lines = 0;
	error = attach(0, 25000000ULL, &disk);
	check(error == ENODEV, "an empty slot is ENODEV");
	check(log_lines == 0, "nothing is logged");
	check(disk == NULL && disks_allocated == 0, "no disk is allocated");
	check(card.sent_count == 3U && card.log[1].index == 8U && card.log[2].index == 55U,
	      "it ends after the first CMD55");
	check(card.resets == 1U, "an empty slot is not tried again");

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0 && disk != NULL, "the unit is free to attach again");
}

static void
scenario_one_line_scr(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	card.scr[1] = 0x01U;
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "a card with one data line attaches");
	check(card.width_count == 0 && count_sent(6, 1) == 0U, "the bus is not widened");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.bus_width == 1U, "the card runs on one line");
}

static void
scenario_speed_limits(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0 && count_sent(6, 0) == 0U, "a 25 MHz slot sends no CMD6");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 25000000ULL && info.high_speed == 0, "it runs at 25 MHz");

	insert_card(1);
	card.switch_selected = 0x0fU;
	error = attach(1, 50000000ULL, &disk);
	check(error == 0 && count_sent(6, 0) == 2U, "a refused switch still attaches");
	error = drv_sd_card_info(1, &info);
	check(error == 0 && info.card_clock == 25000000ULL && info.high_speed == 0, "it stays at 25 MHz");
}

static void
scenario_data_crc_once(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	card.data_crc = 1;
	check(read_matches(disk, 20, 4), "a read after a data CRC error returns the blocks");
	check(count_sent(18, 0) == 2U, "the read is sent again");
	check(count_sent(12, 0) >= 2U, "CMD12 ends the failed read");
	check(gone_calls == 0, "the card is not told as gone");

	clear_history();
	card.data_crc = 1;
	check(write_reaches(disk, 40, 4, 0x77), "a write after a data CRC error reaches the card");
	check(count_sent(25, 0) == 2U, "the write is sent again");
}

static void
scenario_crc_streak(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	unsigned position;
	unsigned after_reset;
	int error;

	insert_card(1);
	error = attach(0, 50000000ULL, &disk);
	check(error == 0, "a high speed card attaches");
	if (error != 0)
		return;

	/* One error at 50 MHz moves to 25 MHz; three more in a row move to 12.5 MHz. */
	clear_history();
	card.data_crc = 4;
	check(read_matches(disk, 40, 4), "the read gets through after four CRC errors");
	check(count_sent(18, 0) == 5U, "it took five tries");
	check(card.clock_count == 2U &&
	      card.clocks[0].hz == 25000000ULL && card.clocks[0].block_commands == 1U &&
	      card.clocks[1].hz == 12500000ULL && card.clocks[1].block_commands == 4U,
	      "25 MHz after the first error, 12.5 MHz after three more");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 12500000ULL && info.slowed == 1, "the card is slowed");

	/* A reset and a new identification keep the limit, without high speed. */
	clear_history();
	card.hung = 1;
	check(read_matches(disk, 60, 1), "the card is brought back by a reset");
	check(card.resets == 2U, "the controller was reset again");
	after_reset = 0;
	for (position = 0; position < card.sent_count; position++) {
		if (card.log[position].resets_before == 2U && card.log[position].index == 6U && !card.log[position].app)
			after_reset++;
	}
	check(after_reset == 0, "no CMD6 after the reset");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 12500000ULL && info.slowed == 1, "it still runs at 12.5 MHz");

	/* A new card starts at the slot's limit again. */
	clear_history();
	disk = NULL;
	error = drv_sd_card_reattach(0, &disk);
	check(error == 0 && disk != NULL, "reattach brings the card up");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 50000000ULL && info.slowed == 0 && info.high_speed == 1,
	      "the clock is back at 50 MHz");
}

static void
scenario_crc_per_request(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	card.data_crc = 2;
	check(read_matches(disk, 1, 1), "two errors, then the read gets through");
	card.data_crc = 2;
	check(read_matches(disk, 2, 1), "two more in the next request");
	check(card.clock_count == 0, "errors of two requests do not add up");
	card.data_crc = 3;
	check(read_matches(disk, 3, 1), "three in one request, then it gets through");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 12500000ULL, "three in a row move to 12.5 MHz");
}

static void
scenario_split_run(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	card.fail_multiple = 1;
	clear_history();
	check(read_matches(disk, 8, 4), "a read whose multiple-block command fails goes block by block");
	check(count_sent(18, 0) == 5U && count_sent(17, 0) == 4U, "five tries, then four single blocks");

	clear_history();
	check(write_reaches(disk, 16, 4, 0x42), "a write goes block by block too");
	check(count_sent(25, 0) == 5U && count_sent(24, 0) == 4U, "five tries, then four single blocks");
}

static void
scenario_out_of_range(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;

	clear_history();
	card.stop_out_of_range = 1;
	check(read_matches(disk, 4092, 4), "a read to the last block ignores OUT_OF_RANGE");
	check(count_sent(18, 0) == 1U, "it is not tried again");

	clear_history();
	card.stop_out_of_range = 1;
	check(read_matches(disk, 4000, 4), "a read short of the end is tried again");
	check(count_sent(18, 0) == 2U, "it was sent twice");

	clear_history();
	card.stop_out_of_range = 1;
	check(write_reaches(disk, 4092, 4, 0x21), "a write to the last block is tried again");
	check(count_sent(25, 0) == 2U, "it was sent twice");
}

/* One block written with a transient card error in CMD13. */
static void
status_error_once(
	struct disk *disk,
	uint32_t bit,
	const char *what)
{
	clear_history();
	card.status_error = bit;
	card.status_error_count = 1;
	check(write_reaches(disk, 50, 1, 0x33), what);
	check(count_sent(24, 0) == 2U, "the write was sent twice");
}

static void
scenario_status_errors(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;

	status_error_once(disk, R1_ERROR, "an ERROR in CMD13 is retried");
	status_error_once(disk, R1_CARD_ECC_FAILED, "a CARD_ECC_FAILED in CMD13 is retried");

	clear_history();
	card.status_error = R1_ERROR;
	card.status_error_count = 1000;
	error = submit(disk, BIO_WRITE, 51, 1, data);
	check(error == EIO, "a lasting error is EIO");
	check(count_sent(24, 0) == 5U, "after five tries");
	card.status_error_count = 0;
	check(gone_calls == 0 && read_matches(disk, 1, 1), "the disk is still alive");
}

static void
scenario_write_protect(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;

	clear_history();
	card.write_protect_command = 1;
	error = submit(disk, BIO_WRITE, 8, 4, data);
	check(error == EROFS, "WP_VIOLATION in CMD25's R1 is EROFS");
	check(count_sent(25, 0) == 1U && count_sent(24, 0) == 0U, "the write is sent once");
	card.write_protect_command = 0;
	check(gone_calls == 0 && read_matches(disk, 8, 4), "the disk is still alive");

	clear_history();
	card.write_protect_status = 1;
	error = submit(disk, BIO_WRITE, 9, 1, data);
	check(error == EROFS, "WP_VIOLATION in CMD13 is EROFS");
	check(count_sent(24, 0) == 1U, "the write is sent once");
	check(gone_calls == 0 && read_matches(disk, 9, 1), "the disk is still alive");
}

static void
scenario_programming(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	card.programming_polls = 3;
	check(write_reaches(disk, 12, 1, 0x66), "a write to a card still programming succeeds");
	check(count_sent(13, 0) == 4U, "CMD13 is asked until the card is in the transfer state");
	check(millisecond_sleeps == 3U, "a millisecond is slept between the questions");
}

static void
scenario_reset_same_card(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	card.hung = 1;
	check(read_matches(disk, 30, 4), "the same card goes on after a reset");
	check(card.resets == 2U && forgot_calls == 1U, "it was reset once and its persistence proof dropped");
	check(gone_calls == 0, "the disk is not told as gone");
}

static void
scenario_other_card(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	card.hung = 1;
	card.swap_on_reset = 1;
	error = submit(disk, BIO_READ, 30, 1, data);
	check(error != 0, "another card after the reset fails the request");
	check(forgot_calls == 0, "its persistence is not touched");
	check(card.resets == 2U, "another card is not tried again");
	check(gone_calls == 1U && gone_posted == 1U, "the disk is told as gone");

	clear_history();
	error = submit(disk, BIO_READ, 31, 1, data);
	check(error == EIO && card.sent_count == 0, "later requests are EIO without a command");
	check(gone_posted == 1U, "the removal is posted once");
	error = drv_sd_card_check(0);
	check(error == ENXIO, "the check says it is gone");
}

static void
scenario_check(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	check(read_matches(disk, 1, 1), "a read succeeds");

	clear_history();
	error = drv_sd_card_check(0);
	check(error == 0 && card.sent_count == 0, "a check within 5 s of a transfer asks nothing");

	fake_now += 6000000ULL;
	error = drv_sd_card_check(0);
	check(error == 0 && card.sent_count == 1U && card.log[0].index == 13U, "after that it asks CMD13");

	clear_history();
	card.present = 0;
	error = drv_sd_card_check(0);
	check(error == ENXIO, "a card that stopped answering is ENXIO");
	check(card.sent_count > 3U && card.log[0].index == 13U && card.log[1].index == 13U &&
	      card.log[2].index == 13U && card.log[3].index == 12U,
	      "it was asked three times and then recovered");
	check(long_sleeps >= 2U, "the check paused between its questions");
	check(card.resets == 4U, "three resets were tried");

	clear_history();
	error = drv_sd_card_check(0);
	check(error == ENXIO && card.sent_count == 0, "it stays gone without a command");
	error = submit(disk, BIO_READ, 1, 1, data);
	check(error == EIO && gone_calls == 1U, "a request is EIO and the disk is told as gone");
}

static void
scenario_reattach_empty(
	void)
{
	struct disk *disk;
	int error;
	unsigned allocated;
	unsigned attempt;
	unsigned empty;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	card.present = 0;
	log_lines = 0;
	allocated = disks_allocated;
	empty = 0;
	for (attempt = 0; attempt < 10U; attempt++) {
		disk = (struct disk *)&card;
		error = drv_sd_card_reattach(0, &disk);
		if (error == ENODEV && disk == NULL)
			empty++;
	}
	check(empty == 10U, "ten reattaches of an empty slot are ENODEV without a disk");
	check(log_lines == 0, "nothing is logged");
	check(disks_allocated == allocated, "no disk is allocated");

	insert_card(1);
	error = drv_sd_card_reattach(0, &disk);
	check(error == 0 && disk != NULL, "a card put in is published");
}

static void
scenario_create_fail(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	create_fail = 1;
	error = attach(0, 25000000ULL, &disk);
	check(error == ENOMEM, "a disk that cannot be published fails the attach");
	check(disk == NULL, "no disk is returned");
	check(disks_allocated == 1U && disks_destroyed == 1U, "the disk is destroyed once");

	create_fail = 0;
	error = attach(0, 25000000ULL, &disk);
	check(error == 0 && disk != NULL, "the unit is free again");
}

static void
scenario_requests(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		return;
	clear_history();
	error = submit(disk, BIO_FLUSH, 0, 0, NULL);
	check(error == 0 && card.sent_count == 0, "a flush succeeds without a command");
	error = submit(disk, (enum bio_op)99, 0, 0, NULL);
	check(error == EOPNOTSUPP && card.sent_count == 0, "a discard is EOPNOTSUPP");
	error = disk->d_ops->ioctl(disk, 1UL, NULL);
	check(error == EOPNOTSUPP, "a control request is EOPNOTSUPP");
}

static void
scenario_arguments(
	void)
{
	struct drv_sd_card_info info;
	struct drv_sd_host host;
	struct disk *disk;
	int error;

	insert_card(1);
	error = drv_sd_card_check(0);
	check(error == ENODEV, "a check of an unattached unit is ENODEV");
	error = drv_sd_card_reattach(0, &disk);
	check(error == ENODEV, "a reattach of an unattached unit is ENODEV");
	error = drv_sd_card_info(0, &info);
	check(error == ENODEV, "an unattached unit has no card");

	host = make_host(0, 25000000ULL);
	host.run_blocks = 0;
	error = drv_sd_card_attach(&host, &disk);
	check(error == EINVAL, "no run blocks is EINVAL");
	host = make_host(0, 25000000ULL);
	host.run_blocks = 129U;
	error = drv_sd_card_attach(&host, &disk);
	check(error == EINVAL, "more than 128 run blocks is EINVAL");
	host = make_host(0, 25000000ULL);
	host.bus_width = 8U;
	error = drv_sd_card_attach(&host, &disk);
	check(error == EINVAL, "an eight-line bus is EINVAL");
	host = make_host(2, 25000000ULL);
	error = drv_sd_card_attach(&host, &disk);
	check(error == EBUSY, "unit 2 is EBUSY");
	check(card.sent_count == 0, "none of them sent a command");

	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "unit 0 attaches");
	error = attach(0, 25000000ULL, &disk);
	check(error == EBUSY, "a unit in use is EBUSY");
}

/* A card attached to unit 0 at the default speed, or NULL. */
static struct disk *
attached_card(
	int version2)
{
	struct disk *disk;
	int error;

	insert_card(version2);
	disk = NULL;
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the card attaches");
	if (error != 0)
		exit(1);
	clear_history();
	return disk;
}

/* Injects a fault into the next commands of one index. */
static void
inject(
	uint32_t index,
	int app,
	enum drv_sd_fault fault,
	int count)
{
	card.fault_index = index;
	card.fault_app = app;
	card.fault_kind = fault;
	card.fault_count = count;
	card.fault_skip = 0;
}

/* Whether a block of the card still holds the pattern it was inserted with. */
static int
untouched(
	uint32_t block)
{
	size_t index;

	for (index = (size_t)block * 512U; index < (size_t)block * 512U + 512U; index++) {
		if (card.memory[index] != (uint8_t)(index * 7U + index / 512U))
			return 0;
	}
	return 1;
}

static void
scenario_capacity_bit_once(
	void)
{
	struct disk *disk;

	disk = attached_card(1);
	card.hung = 1;
	card.drop_capacity_bit = 1;
	check(write_reaches(disk, 2, 1, 0xab), "a write after a flipped capacity bit reaches its own block");
	check(untouched(1024U % CARD_BLOCKS), "no other block is written");
	check(card.resets == 3U && gone_calls == 0, "the identification was done again");
}

static void
scenario_capacity_bit_lasting(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	struct disk *again;
	int error;

	disk = attached_card(1);
	card.hung = 1;
	card.drop_capacity_bit = 1000;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	check(error != 0, "a write fails while the conditions disagree with the CSD");
	check(untouched(2U) && untouched(1024U) && count_sent(24, 0) == 1U, "nothing is written");
	check(gone_calls == 1U, "the disk is told as gone");

	insert_card(1);
	card.drop_capacity_bit = 1000;
	again = NULL;
	error = attach(1, 25000000ULL, &again);
	check(error == EIO && again == NULL, "a version 2 CSD without the capacity bit does not attach");
	check(card.resets == 3U, "it was tried three times");

	insert_card(0);
	card.set_capacity_bit = 1;
	error = attach(1, 25000000ULL, &again);
	check(error == EIO && again == NULL, "a version 1 CSD with the capacity bit does not attach");
}

static void
scenario_changed_csd(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.hung = 1;
	card.swap_csd_size = 7U;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	check(error != 0 && gone_calls == 1U, "the same identity with another CSD is another card");
	check(forgot_calls == 0 && untouched(2U), "nothing is written to it");
}

static void
scenario_changed_csd_low_word(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.hung = 1;
	card.swap_csd_bit = 31U;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	check(error != 0 && gone_calls == 1U && untouched(2U), "a fixed bit in the lowest word makes another card too");
}

/* A card that sets a write protect bit of its CSD, whose CRC changes with it, while its disk is in use. */
static void
scenario_protects_itself(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.hung = 1;
	card.swap_csd_bit = 13U;
	check(read_matches(disk, 2, 1) && gone_calls == 0, "a card that protected itself is still the same card");
	clear_history();
	error = submit(disk, BIO_WRITE, 2, 4, data);
	check(error == EROFS && gone_calls == 0, "a write to it is EROFS");
	check(count_sent(25, 0) == 0U && count_sent(24, 0) == 0U && untouched(2U), "and is not sent");
	check(read_matches(disk, 3, 1), "it is still read");

	/* The write that met the change is refused as well. */
	insert_card(1);
	error = attach(1, 25000000ULL, &disk);
	check(error == 0, "another card attaches");
	if (error != 0)
		return;
	clear_history();
	card.hung = 1;
	card.swap_csd_bit = 12U;
	error = submit(disk, BIO_WRITE, 5, 1, data);
	check(error == EROFS && gone_calls == 0 && untouched(5U), "the write in progress is EROFS too");
}

/* A version 1 card that misses the first CMD55 of a recovery looks like an empty slot. */
static void
scenario_missed_first_question(
	void)
{
	struct disk *disk;

	disk = attached_card(0);
	card.hung = 1;
	inject(55U, 0, DRV_SD_FAULT_NO_RESPONSE, 1);
	check(read_matches(disk, 2, 1) && gone_calls == 0, "one lost CMD55 response during a recovery does not lose the card");
	check(card.resets == 3U, "the identification was done again");
}

static void
scenario_identify_retry(
	void)
{
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.hung = 1;
	card.powered_polls = 0;
	inject(9U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1);
	check(read_matches(disk, 2, 1), "one bad CSD response during a recovery does not lose the card");
	check(card.resets == 3U && pause_sleeps == 1U && gone_calls == 0, "it was identified again after 10 ms");

	clear_history();
	card.hung = 1;
	inject(8U, 0, DRV_SD_FAULT_NO_RESPONSE, 1);
	check(read_matches(disk, 3, 1) && gone_calls == 0, "one lost CMD8 response does not lose the card");

	insert_card(1);
	card.powered_polls = 0;
	clear_history();
	inject(9U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1);
	error = attach(1, 25000000ULL, &disk);
	check(error == 0 && card.resets == 2U && pause_sleeps == 1U, "one bad CSD response at the attach is tried again");
}

static void
scenario_identify_gives_up(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	insert_card(1);
	card.powered_polls = 0;
	inject(9U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1000);
	log_lines = 0;
	error = attach(0, 25000000ULL, &disk);
	check(error == EILSEQ, "a lasting error fails the attach");
	check(count_sent(9, 0) == 3U && pause_sleeps == 2U && log_lines == 1U, "after three tries, logged once");

	card.fault_count = 0;
	error = attach(0, 25000000ULL, &disk);
	check(error == 0, "the unit is free again");
	if (error != 0)
		return;
	clear_history();
	card.hung = 1;
	inject(9U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1000);
	error = submit(disk, BIO_READ, 2, 1, data);
	check(error != 0 && gone_calls == 1U, "a lasting error during a recovery loses the card");
	check(count_sent(9, 0) == 3U, "after three tries");
}

static void
scenario_long_programming(
	void)
{
	struct disk *disk;
	uint64_t before;

	disk = attached_card(1);
	card.program_us = 5000000ULL;
	before = fake_now;
	check(write_reaches(disk, 2, 1, 0x12), "a write that programs for 5 s succeeds");
	check(count_sent(24, 0) == 1U && card.resets == 1U && card.reset_while_programming == 0U,
	      "it is sent once and the card is not reset");
	check(fake_now - before >= 5000000ULL && fake_now - before < 6000000ULL, "it waited the 5 s");

	clear_history();
	check(write_reaches(disk, 8, 4, 0x13), "a multiple-block write that programs for 5 s succeeds");
	check(count_sent(25, 0) == 1U && card.resets == 1U, "it is sent once");
}

static void
scenario_stuck_programming(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	uint64_t before;
	uint64_t spent;
	int error;

	disk = attached_card(1);
	card.program_us = FOR_EVER;
	before = fake_now;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	spent = fake_now - before;
	check(error == ETIMEDOUT, "a write whose programming never ends fails");
	check(spent >= 20000000ULL && spent < 23000000ULL, "after two waits of 10 s");
	check(count_sent(24, 0) == 2U && card.resets == 3U && gone_calls == 0, "the card is reset, the write sent once more, and no further");

	/* The next request starts afresh and is retried as usual. */
	card.program_us = 0;
	clear_history();
	card.data_crc = 1;
	check(read_matches(disk, 2, 1) && card.resets == 3U, "the next request is retried without a reset");

	card.program_us = FOR_EVER;
	clear_history();
	before = fake_now;
	error = submit(disk, BIO_WRITE, 8, 4, data);
	spent = fake_now - before;
	check(error == ETIMEDOUT && spent >= 20000000ULL && spent < 23000000ULL, "a multiple-block write waits 10 s twice too");
	check(count_sent(25, 0) == 2U && count_sent(24, 0) == 0U, "and is not moved a block at a time");

	/* A busy time the host gave up on, then programming that never ends. */
	card.program_us = 0;
	clear_history();
	card.busy_until = FOR_EVER;
	inject(24U, 0, DRV_SD_FAULT_DATA_TIMEOUT, 1);
	card.state = ST_TRAN;
	before = fake_now;
	error = submit(disk, BIO_WRITE, 3, 1, data);
	spent = fake_now - before;
	check(error == 0 && spent >= 10000000ULL && spent < 11500000ULL, "a recovery waits 10 s once, and the write sent again succeeds");
	check(count_sent(24, 0) == 2U && count_sent(12, 0) == 1U, "the wait is not repeated");
}

static void
scenario_programming_once(
	void)
{
	struct disk *disk;
	uint64_t before;
	uint64_t spent;

	/* A write whose programming never ends, on a card that works after the reset. */
	disk = attached_card(1);
	card.program_us = FOR_EVER;
	card.program_once = 1;
	before = fake_now;
	check(write_reaches(disk, 2, 1, 0x31), "a write is sent again after the card is reset and succeeds");
	spent = fake_now - before;
	check(count_sent(24, 0) == 2U && card.resets == 2U, "it is sent twice with one reset");
	check(spent >= 10000000ULL && spent < 11500000ULL, "after one wait of 10 s");

	/* The next request has its own one more send. */
	clear_history();
	card.program_us = FOR_EVER;
	check(write_reaches(disk, 8, 4, 0x32), "a later multiple-block write is sent again too");
	check(count_sent(25, 0) == 2U && count_sent(24, 0) == 0U && card.resets == 3U, "with its own reset");
}

static void
scenario_programming_last_try(
	void)
{
	struct disk *disk;

	/* Four tries lose their answer, and the fifth, the last, runs past the programming time. */
	disk = attached_card(1);
	card.program_us = FOR_EVER;
	card.program_once = 1;
	inject(24U, 0, DRV_SD_FAULT_NO_RESPONSE, 4);
	check(write_reaches(disk, 2, 1, 0x33), "the last try's overrun still has the write sent again");
	check(count_sent(24, 0) == 6U, "six sends");
}

static void
scenario_programming_resent_fails(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	int error;

	/* The programming overruns once, and after the reset the whole run never moves. */
	disk = attached_card(1);
	card.program_us = FOR_EVER;
	card.program_once = 1;
	card.fail_multiple_after_reset = 1;
	error = submit(disk, BIO_WRITE, 8, 4, data);
	check(error != 0, "the write fails");
	check(count_sent(25, 0) == 5U && count_sent(24, 0) == 0U, "and after an overrun it is not moved a block at a time");
}

static void
scenario_stuck_in_a_block(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	uint64_t before;
	int error;

	/* The whole run never moves, and the programming of its first block alone never ends. */
	disk = attached_card(1);
	card.fail_multiple = 1;
	card.program_us = FOR_EVER;
	before = fake_now;
	error = submit(disk, BIO_WRITE, 8, 4, data);
	check(error == ETIMEDOUT && count_sent(24, 0) == 2U, "the request ends at the first block that waited 10 s twice");
	check(fake_now - before < 24000000ULL, "with two waits");
}

static void
scenario_check_after_stuck(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.program_us = FOR_EVER;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	check(error == ETIMEDOUT, "a write whose programming never ends fails");

	/* The check recovers by CMD12 again, not by a reset left over from that write. */
	clear_history();
	fake_now += 6000000ULL;
	inject(13U, 0, DRV_SD_FAULT_NO_RESPONSE, 3);
	error = drv_sd_card_check(0);
	check(error == 0 && count_sent(12, 0) == 1U && card.resets == 3U, "a later check recovers without a reset");
}

static void
scenario_silent_programming(
	void)
{
	struct disk *disk;
	uint64_t before;

	disk = attached_card(1);
	card.program_us = 3000ULL;
	inject(13U, 0, DRV_SD_FAULT_NO_RESPONSE, 1);
	before = fake_now;
	check(write_reaches(disk, 2, 1, 0x21), "a lost status answer is retried");
	check(count_sent(24, 0) == 2U && fake_now - before < 500000ULL, "at once, without a long wait");
}

static void
scenario_stuck_receiving(
	void)
{
	static uint8_t data[512];
	struct disk *disk;
	uint64_t before;
	uint64_t spent;
	int error;

	disk = attached_card(1);
	card.stuck_state = ST_RCV;
	before = fake_now;
	error = submit(disk, BIO_WRITE, 2, 1, data);
	spent = fake_now - before;
	check(error == ETIMEDOUT, "a card that never leaves the receive state fails the write");
	check(spent >= 1000000ULL && spent < 30000000ULL, "in bounded time");
	check(count_sent(24, 0) == 5U, "each of the five tries waited for itself");
}

static void
scenario_stop_faults(
	void)
{
	static const enum drv_sd_fault faults[] = {
		DRV_SD_FAULT_NO_RESPONSE,
		DRV_SD_FAULT_RESPONSE_CRC,
		DRV_SD_FAULT_HOST,
		DRV_SD_FAULT_DATA_TIMEOUT
	};
	struct disk *disk;
	unsigned index;

	disk = attached_card(1);
	for (index = 0; index < sizeof(faults) / sizeof(faults[0]); index++) {
		clear_history();
		inject(12U, 0, faults[index], 1);
		check(read_matches(disk, 8, 4) && count_sent(18, 0) == 2U, "a read with a failed CMD12 is retried");
		clear_history();
		inject(12U, 0, faults[index], 1);
		check(write_reaches(disk, 16, 4, (uint8_t)index) && count_sent(25, 0) == 2U, "a write with a failed CMD12 is retried");
	}
}

static void
scenario_data_faults(
	void)
{
	struct disk *disk;

	disk = attached_card(1);
	inject(17U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1);
	check(read_matches(disk, 5, 1) && count_sent(17, 0) == 2U, "a garbled response is not read, and the read retried");

	clear_history();
	inject(24U, 0, DRV_SD_FAULT_HOST, 1);
	check(write_reaches(disk, 6, 1, 0x31) && count_sent(24, 0) == 2U, "a controller fault leaves the response unread");

	clear_history();
	card.errno_without_fault = 1;
	inject(24U, 0, DRV_SD_FAULT_HOST, 1);
	check(write_reaches(disk, 7, 1, 0x32) && count_sent(24, 0) == 2U, "an errno without a fault is the controller's");
	card.errno_without_fault = 0;

	clear_history();
	card.fault_without_errno = 1;
	inject(24U, 0, DRV_SD_FAULT_DATA_CRC, 1);
	check(write_reaches(disk, 9, 1, 0x33) && count_sent(24, 0) == 2U, "a fault without an errno fails the command");
}

static void
scenario_late_status_error(
	void)
{
	struct disk *disk;

	disk = attached_card(1);
	card.programming_polls = 2;
	card.status_error = R1_ERROR;
	card.status_error_skip = 2;
	card.status_error_count = 1;
	check(write_reaches(disk, 50, 1, 0x44) && count_sent(24, 0) == 2U, "an error bit in a later CMD13 is retried");
}

static void
scenario_bad_block(
	void)
{
	static uint8_t data[4U * 512U];
	struct disk *disk;
	int error;

	disk = attached_card(1);
	card.bad_block_set = 1;
	card.bad_block = 10U;
	error = submit(disk, BIO_READ, 8, 4, data);
	check(error != 0, "a block that never moves fails the run it is split from");
	check(count_sent(17, 0) == 7U, "the two before it once, it five times, none after");
}

static void
scenario_large_card(
	void)
{
	struct disk *disk;
	uint64_t blocks;
	int error;

	insert_card(1);
	set_csd_v2(1U, 0x1ffffU);
	blocks = capacity_of(0, &error);
	check(error == 0 && blocks == 134217728ULL, "a C_SIZE above 16 bits is read whole");

	insert_card(0);
	set_csd_v1(4095U, 7U, 11U);
	blocks = capacity_of(1, &error);
	check(error == 0 && blocks == 8388608ULL, "a version 1 card of 4 GiB attaches");
	if (error != 0)
		return;
	disk = held_disks[1];
	clear_history();
	error = submit(disk, BIO_READ, 8388608ULL, 1, card.memory);
	check(error == EINVAL && count_sent(17, 0) == 0U, "a block past the 32-bit byte address is not sent");
}

static void
scenario_bad_csd(
	void)
{
	struct disk *disk;
	int error;

	insert_card(0);
	set_csd_v1(4095U, 7U, 12U);
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO, "a version 1 card above 4 GiB is refused");

	insert_card(0);
	set_csd_v1(0U, 0U, 0U);
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO, "a card without capacity is refused");
}

static void
scenario_identify_refusals(
	void)
{
	struct disk *disk;
	uint64_t before;
	int error;

	insert_card(1);
	card.powered_polls = 1000000;
	before = fake_now;
	error = attach(0, 25000000ULL, &disk);
	check(error == ETIMEDOUT, "a card that never powers up is given up on");
	check(fake_now - before < 4000000ULL, "after three tries of a second");

	insert_card(1);
	card.echo_flip = 0x01U;
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO, "another pattern echoed by CMD8 is refused");

	insert_card(1);
	card.echo_flip = 0x300U;
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO, "another voltage echoed by CMD8 is refused");

	insert_card(1);
	card.no_app_bit = 1;
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO && count_sent(41, 1) == 0U, "CMD55 without APP_CMD sends no application command");

	insert_card(1);
	card.rca = 0;
	clear_history();
	error = attach(0, 25000000ULL, &disk);
	check(error == EIO && count_sent(7, 0) == 0U, "address zero is refused");
}

static void
scenario_select_errors(
	void)
{
	static const struct {
		uint32_t index;
		int app;
		uint32_t next;
		int next_app;
	} commands[] = {
		{ 7U, 0, 16U, 0 },
		{ 16U, 0, 51U, 1 },
		{ 6U, 1, 17U, 0 }
	};
	struct disk *disk;
	unsigned index;
	int error;

	for (index = 0; index < sizeof(commands) / sizeof(commands[0]); index++) {
		insert_card(1);
		card.error_index = commands[index].index;
		card.error_app = commands[index].app;
		card.error_count = 1000;
		clear_history();
		error = attach(0, 25000000ULL, &disk);
		check(error == EIO, "a lasting error bit in the bring-up fails the attach");
		check(count_sent(commands[index].next, commands[index].next_app) == 0U, "nothing follows the refused command");
	}

	insert_card(1);
	card.error_index = 16U;
	card.error_count = 1;
	error = attach(0, 25000000ULL, &disk);
	check(error == 0 && card.resets >= 2U, "an error bit once is tried again");
}

static void
scenario_write_protect_bits(
	void)
{
	struct disk *disk;
	int error;

	disk = attached_card(1);
	check((disk->d_flags & DISK_READ_ONLY) == 0, "an unprotected card is writable");

	insert_card(1);
	set_bits(card.csd, 12U, 1U, 1U);
	error = attach(1, 25000000ULL, &disk);
	check(error == 0 && (disk->d_flags & DISK_READ_ONLY) != 0, "a temporarily protected card is read-only");

	insert_card(1);
	set_bits(card.csd, 13U, 1U, 1U);
	disk = NULL;
	error = drv_sd_card_reattach(1, &disk);
	check(error == 0 && (disk->d_flags & DISK_READ_ONLY) != 0, "a permanently protected card is read-only");

	insert_card(1);
	error = drv_sd_card_reattach(1, &disk);
	check(error == 0 && (disk->d_flags & DISK_READ_ONLY) == 0, "the next card is writable again");
}

static void
scenario_switch_conditions(
	void)
{
	struct disk *disk;
	int error;

	insert_card(1);
	card.scr[0] = 0x00U;
	clear_history();
	error = attach(0, 50000000ULL, &disk);
	check(error == 0 && count_sent(6, 0) == 0U, "a card of specification 1.0 is not asked to switch");

	insert_card(1);
	set_bits(card.csd, 84U, 12U, 0x1b5U);
	clear_history();
	error = attach(1, 50000000ULL, &disk);
	check(error == 0 && count_sent(6, 0) == 0U, "a card without the switch class is not asked");

	insert_card(1);
	card.switch_support = 0;
	clear_history();
	error = drv_sd_card_reattach(1, &disk);
	check(error == 0 && count_sent(6, 0) == 1U, "a card without high speed is not switched");
}

static void
scenario_switch_check_fails(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	inject(6U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1);
	clear_history();
	error = attach(0, 50000000ULL, &disk);
	check(error == 0, "a failed CMD6 question leaves the card attached");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 25000000ULL && info.high_speed == 0, "at 25 MHz");
	check(count_sent(6, 0) == 1U && count_sent(13, 0) == 1U && card.resets == 1U,
	      "after CMD13 found it in the transfer state, without another bring-up");
}

static void
scenario_switch_fails(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	inject(6U, 0, DRV_SD_FAULT_DATA_CRC, 1);
	card.fault_skip = 1;
	clear_history();
	error = attach(0, 50000000ULL, &disk);
	check(error == 0, "a failed switch is followed by another bring-up");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 25000000ULL && info.high_speed == 0, "at 25 MHz");
	check(count_sent(6, 0) == 2U && card.resets == 2U, "which does not ask for high speed");

	disk = NULL;
	error = drv_sd_card_reattach(0, &disk);
	check(error == 0, "a new card");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 50000000ULL && info.high_speed == 1, "is asked again");
}

static void
scenario_response_crc_slows(
	void)
{
	struct disk *disk;
	struct drv_sd_card_info info;
	int error;

	insert_card(1);
	error = attach(0, 50000000ULL, &disk);
	check(error == 0, "a high speed card attaches");
	if (error != 0)
		return;
	inject(17U, 0, DRV_SD_FAULT_RESPONSE_CRC, 1);
	check(read_matches(disk, 1, 1), "a read after a response CRC error returns the block");
	error = drv_sd_card_info(0, &info);
	check(error == 0 && info.card_clock == 25000000ULL && info.slowed == 1, "the clock moves down to 25 MHz");
}

/* The scenarios by name. */
static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "capacity-v1", scenario_capacity_v1 },
	{ "capacity-v2", scenario_capacity_v2 },
	{ "sequence", scenario_sequence },
	{ "version1", scenario_version1 },
	{ "empty-slot", scenario_empty_slot },
	{ "one-line-scr", scenario_one_line_scr },
	{ "speed-limits", scenario_speed_limits },
	{ "data-crc-once", scenario_data_crc_once },
	{ "crc-streak", scenario_crc_streak },
	{ "crc-per-request", scenario_crc_per_request },
	{ "split-run", scenario_split_run },
	{ "out-of-range", scenario_out_of_range },
	{ "status-errors", scenario_status_errors },
	{ "write-protect", scenario_write_protect },
	{ "programming", scenario_programming },
	{ "reset-same-card", scenario_reset_same_card },
	{ "other-card", scenario_other_card },
	{ "check", scenario_check },
	{ "reattach-empty", scenario_reattach_empty },
	{ "create-fail", scenario_create_fail },
	{ "requests", scenario_requests },
	{ "arguments", scenario_arguments },
	{ "capacity-bit-once", scenario_capacity_bit_once },
	{ "capacity-bit-lasting", scenario_capacity_bit_lasting },
	{ "changed-csd", scenario_changed_csd },
	{ "changed-csd-low-word", scenario_changed_csd_low_word },
	{ "protects-itself", scenario_protects_itself },
	{ "missed-first-question", scenario_missed_first_question },
	{ "identify-retry", scenario_identify_retry },
	{ "identify-gives-up", scenario_identify_gives_up },
	{ "long-programming", scenario_long_programming },
	{ "stuck-programming", scenario_stuck_programming },
	{ "programming-once", scenario_programming_once },
	{ "programming-last-try", scenario_programming_last_try },
	{ "programming-resent-fails", scenario_programming_resent_fails },
	{ "stuck-in-a-block", scenario_stuck_in_a_block },
	{ "check-after-stuck", scenario_check_after_stuck },
	{ "silent-programming", scenario_silent_programming },
	{ "stuck-receiving", scenario_stuck_receiving },
	{ "stop-faults", scenario_stop_faults },
	{ "data-faults", scenario_data_faults },
	{ "late-status-error", scenario_late_status_error },
	{ "bad-block", scenario_bad_block },
	{ "large-card", scenario_large_card },
	{ "bad-csd", scenario_bad_csd },
	{ "identify-refusals", scenario_identify_refusals },
	{ "select-errors", scenario_select_errors },
	{ "write-protect-bits", scenario_write_protect_bits },
	{ "switch-conditions", scenario_switch_conditions },
	{ "switch-check-fails", scenario_switch_check_fails },
	{ "switch-fails", scenario_switch_fails },
	{ "response-crc-slows", scenario_response_crc_slows }
};

int
main(
	int argc,
	char **argv)
{
	unsigned index;
	unsigned count;

	count = sizeof(scenarios) / sizeof(scenarios[0]);
	if (argc == 2 && strcmp(argv[1], "list") == 0) {
		for (index = 0; index < count; index++)
			printf("%s\n", scenarios[index].name);
		return 0;
	}
	for (index = 0; index < count; index++) {
		if (argc != 2 || strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		scenarios[index].run();

		/* Every disk is either published or destroyed, and no lock is held. */
		check(disks_allocated == disks_published + disks_destroyed, "no disk is leaked");
		check(locks_held == 0, "no lock is left held");
		check(card.unlocked_commands == 0, "every command and reset is under the unit's lock");
		retire_disks();
		if (failures != 0) {
			printf("%s: FAIL (%d)\n", scenarios[index].name, failures);
			return 1;
		}
		printf("%s: PASS\n", scenarios[index].name);
		return 0;
	}
	fprintf(stderr, "usage: %s list | SCENARIO\n", argv[0]);
	return 2;
}
