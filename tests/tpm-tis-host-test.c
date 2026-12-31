/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the TPM's FIFO interface, src/drivers/tpm/tpm-tis.c, against a
 * model of locality 0's registers.  The model keeps the chip's state
 * (idle, ready, receiving, executing, completed), hands out a burst count and
 * counts every access that breaks the interface's rules.  Time passes only
 * when the driver pauses between two looks, so a wait's length is exact.
 *
 * A chip can be slow at every byte, take a cancelling or ignore it, or be
 * gone, its registers all ones.  The command's deadline and the question
 * whether to give it up are set by the test.
 *
 * The expected values are the ones the PC Client Platform TPM Profile 1.06
 * gives (sections 6.5.1.4 and 6.5.2), not what the source does.
 *
 * Run by tests/tpm-tis-host-test.sh.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include TIS_SOURCE

/* The registers' offsets and bits as the profile gives them, apart from the source's. */
#define REG_ACCESS		0x000U
#define REG_STATUS		0x018U
#define REG_FIFO		0x024U
#define REG_INTERFACE_ID	0x030U
#define REG_DID_VID		0xf00U
#define BIT_ACCESS_REQUEST	0x02U
#define BIT_ACCESS_ACTIVE	0x20U
#define BIT_ACCESS_VALID	0x80U
#define BIT_EXPECT		0x00000008U
#define BIT_DATA_AVAIL		0x00000010U
#define BIT_GO			0x00000020U
#define BIT_READY		0x00000040U
#define BIT_VALID		0x00000080U
#define BIT_CANCEL		0x01000000U

/* The model's ticks in a millisecond: a tick is 10 ms. */
#define TICK_MS			10U

/* The largest command and response the model keeps. */
#define MODEL_MESSAGE_MAX	4096U

/* Never, for a delay that does not end. */
#define NEVER			0xffffffffU

/* The chip's states, the ones of the profile's status register. */
enum model_state {
	MODEL_IDLE,
	MODEL_READY,
	MODEL_RECEPTION,
	MODEL_EXECUTION,
	MODEL_COMPLETION
};

/*
 * One model chip: what a test sets up, what the registers hold, and what the
 * driver did to them.
 */
struct model {
	/* What the test sets. */
	uint32_t did_vid;
	uint32_t interface_id;
	uint32_t burst;			/* the most bytes the chip offers at a time */
	unsigned stall_after;		/* from this many FIFO bytes on the burst count is 0 ... */
	unsigned stall_ticks;		/* ... for this long, NEVER for ever */
	unsigned grant_ticks;		/* from the request to the locality, NEVER for never */
	int ready_never;		/* commandReady never comes */
	int completion_needs_two;	/* a write after completion only goes to idle */
	int expect_stuck;		/* Expect stays 1 after the last byte */
	unsigned expect_drops_at;	/* Expect drops after this many bytes, 0 for the command's size */
	unsigned exec_ticks;		/* the command's run, NEVER for ever */
	int valid_delay;		/* stsValid is 0 for one look after every FIFO access */
	unsigned slow_ticks;		/* the burst count is 0 for this long after every FIFO access */
	int cancel_ignored;		/* commandCancel does nothing */
	int gone;			/* nothing answers: every register reads all ones */
	uint8_t response[MODEL_MESSAGE_MAX];
	size_t response_size;		/* bytes the chip has to give */

	/* What the registers hold. */
	enum model_state state;
	int active;
	int pending;
	uint64_t requested_at;
	uint64_t ready_since;
	uint64_t stall_since;
	int stalled;
	uint64_t go_at;
	uint32_t offered;		/* what the last burst count still allows */
	int invalid_once;
	uint64_t slow_until;

	/* What the driver did. */
	uint8_t command[MODEL_MESSAGE_MAX];
	size_t command_size;
	size_t response_read;
	unsigned fifo_bytes;
	unsigned go_writes;
	unsigned ready_writes;
	unsigned cancel_writes;
	unsigned violations;
	unsigned interface_writes;
};

static struct model chip_model;
static uint8_t model_registers[TPM_REGISTERS_SIZE];
static uint64_t model_ticks;
static unsigned model_looks;
static uint64_t interrupt_from;		/* tpm_interrupted() says to give up from this tick on, 0 never */
static unsigned test_failures;
static unsigned test_checks;

#define CHECK(condition) check((condition), #condition, __LINE__)

/* Counts a check and says which failed. */
static void
check(
	int passed,
	const char *text,
	int line)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Counts an access that breaks the interface's rules. */
static void
model_violation(
	const char *text)
{
	chip_model.violations++;
	printf("violation: %s\n", text);
}

/* Gives a register's offset from the address the driver used. */
static unsigned
model_offset(
	const volatile void *address)
{
	return (unsigned)((const volatile uint8_t *)address - model_registers);
}

/* Ends what the passing of time ends. */
static void
model_advance(void)
{
	/* Grants a requested locality once its delay has passed. */
	if (chip_model.pending && chip_model.grant_ticks != NEVER &&
	    model_ticks - chip_model.requested_at >= chip_model.grant_ticks) {
		chip_model.pending = 0;
		chip_model.active = 1;
	}

	/* Ends a command's run. */
	if (chip_model.state == MODEL_EXECUTION && chip_model.exec_ticks != NEVER &&
	    model_ticks - chip_model.go_at >= chip_model.exec_ticks)
		chip_model.state = MODEL_COMPLETION;

	/* Ends a stall of the burst count. */
	if (chip_model.stalled && chip_model.stall_ticks != NEVER &&
	    model_ticks - chip_model.stall_since >= chip_model.stall_ticks)
		chip_model.stalled = 0;
}

/* Says whether the command has arrived whole. */
static int
model_expect(void)
{
	uint32_t declared;

	if (chip_model.expect_stuck)
		return 1;
	if (chip_model.expect_drops_at != 0U)
		return chip_model.command_size < chip_model.expect_drops_at;
	if (chip_model.command_size < 10U)
		return 1;

	declared = (uint32_t)chip_model.command[2] << 24 | (uint32_t)chip_model.command[3] << 16 |
	    (uint32_t)chip_model.command[4] << 8 | (uint32_t)chip_model.command[5];
	return chip_model.command_size < declared;
}

/* The status register as the chip would show it now. */
static uint32_t
model_status(void)
{
	uint32_t status;
	uint32_t burst;

	status = 0;
	burst = 0;

	/* stsValid can lag one look behind a FIFO access; Expect and dataAvail are then wrong. */
	if (chip_model.invalid_once) {
		chip_model.invalid_once = 0;
		status |= chip_model.state == MODEL_RECEPTION ? 0U : BIT_EXPECT;
		status |= BIT_DATA_AVAIL;
	} else {
		status |= BIT_VALID;
		if (chip_model.state == MODEL_RECEPTION && model_expect())
			status |= BIT_EXPECT;
		if (chip_model.state == MODEL_COMPLETION && chip_model.response_read < chip_model.response_size)
			status |= BIT_DATA_AVAIL;
	}

	if (chip_model.state == MODEL_READY && !chip_model.ready_never)
		status |= BIT_READY;

	/* The burst count: nothing while stalled, else up to the chip's buffer. */
	if (chip_model.state == MODEL_READY || chip_model.state == MODEL_RECEPTION) {
		burst = chip_model.burst;
	} else if (chip_model.state == MODEL_COMPLETION) {
		burst = chip_model.burst;
		if (burst > chip_model.response_size - chip_model.response_read)
			burst = (uint32_t)(chip_model.response_size - chip_model.response_read);
	}
	if (chip_model.stall_after != NEVER && chip_model.fifo_bytes >= chip_model.stall_after &&
	    !chip_model.stalled && chip_model.stall_since == 0U) {
		chip_model.stalled = 1;
		chip_model.stall_since = model_ticks;
	}
	if (chip_model.stalled || model_ticks < chip_model.slow_until)
		burst = 0;

	chip_model.offered = burst;
	return status | burst << 8;
}

/* The fake kernel: the clock. */
uint64_t
clock_ticks(void)
{
	return model_ticks;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return (milliseconds + TICK_MS - 1U) / TICK_MS;
}

/* The driver's pause: the only thing that lets time pass. */
void
tpm_pause(
	uint64_t started)
{
	(void)started;
	model_ticks++;
}

/* The driver's question whether the command is to be given up. */
int
tpm_interrupted(
	struct tpm_chip *chip)
{
	(void)chip;
	if (interrupt_from != 0U && model_ticks >= interrupt_from)
		return EAGAIN;
	return 0;
}

/* Stops a test that looks for ever without ever pausing. */
static void
model_look(void)
{
	model_looks++;
	if (model_looks > 1000000U) {
		printf("FAIL: the driver spins without pausing\n");
		exit(1);
	}
}

/* The fake kernel: the registers. */
uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	uint8_t value;

	model_look();
	model_advance();

	if (chip_model.gone)
		return 0xff;

	if (model_offset(address) == REG_ACCESS) {
		value = BIT_ACCESS_VALID;
		if (chip_model.active)
			value |= BIT_ACCESS_ACTIVE;
		if (chip_model.pending)
			value |= BIT_ACCESS_REQUEST;
		return value;
	}

	if (model_offset(address) == REG_FIFO) {
		if (!chip_model.active)
			model_violation("FIFO read without the locality");
		if (chip_model.offered == 0U)
			model_violation("FIFO read past the burst count");
		else
			chip_model.offered--;
		chip_model.fifo_bytes++;
		chip_model.invalid_once = chip_model.valid_delay;
		chip_model.slow_until = model_ticks + chip_model.slow_ticks;
		if (chip_model.state != MODEL_COMPLETION || chip_model.response_read >= chip_model.response_size) {
			model_violation("FIFO read with nothing there");
			return 0xff;
		}
		return chip_model.response[chip_model.response_read++];
	}

	model_violation("8 bit read of another register");
	return 0xff;
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	model_look();
	model_advance();

	if (chip_model.gone) {
		/* The burst count of all ones is what is offered. */
		chip_model.offered = 0xffffU;
		return 0xffffffffU;
	}

	if (model_offset(address) == REG_STATUS)
		return model_status();
	if (model_offset(address) == REG_DID_VID)
		return chip_model.did_vid;
	if (model_offset(address) == REG_INTERFACE_ID)
		return chip_model.interface_id;

	model_violation("32 bit read of another register");
	return 0xffffffffU;
}

void
kern_mmio_write8(
	volatile void *address,
	uint8_t value)
{
	model_advance();

	if (chip_model.gone)
		return;

	if (model_offset(address) == REG_ACCESS) {
		if (value == BIT_ACCESS_REQUEST) {
			if (!chip_model.active && !chip_model.pending) {
				chip_model.pending = 1;
				chip_model.requested_at = model_ticks;
			}
		} else if (value == BIT_ACCESS_ACTIVE) {
			/* Gives the locality back, or takes a pending request back; a command under way is lost. */
			if (chip_model.active)
				chip_model.state = MODEL_IDLE;
			chip_model.active = 0;
			chip_model.pending = 0;
		} else {
			model_violation("ACCESS written with other than one bit");
		}
		return;
	}

	if (model_offset(address) == REG_FIFO) {
		if (!chip_model.active) {
			model_violation("FIFO write without the locality");
			return;
		}
		if (chip_model.offered == 0U) {
			model_violation("FIFO write past the burst count");
			return;
		}
		chip_model.offered--;
		chip_model.fifo_bytes++;
		chip_model.invalid_once = chip_model.valid_delay;
		chip_model.slow_until = model_ticks + chip_model.slow_ticks;
		if (chip_model.state == MODEL_READY)
			chip_model.state = MODEL_RECEPTION;
		if (chip_model.state != MODEL_RECEPTION) {
			model_violation("FIFO write while no command is received");
			return;
		}
		chip_model.command[chip_model.command_size++] = value;
		return;
	}

	model_violation("8 bit write of another register");
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	model_advance();

	if (chip_model.gone)
		return;

	if (model_offset(address) == REG_INTERFACE_ID) {
		chip_model.interface_writes++;
		return;
	}
	if (model_offset(address) != REG_STATUS) {
		model_violation("32 bit write of another register");
		return;
	}

	/* A locality that is not active writes nothing. */
	if (!chip_model.active)
		return;

	if (value == BIT_READY) {
		chip_model.ready_writes++;
		if (chip_model.state == MODEL_IDLE) {
			chip_model.state = MODEL_READY;
			chip_model.command_size = 0;
		} else if (chip_model.state == MODEL_COMPLETION) {
			chip_model.state = chip_model.completion_needs_two ? MODEL_IDLE : MODEL_READY;
			chip_model.command_size = 0;
		} else if (chip_model.state != MODEL_READY) {
			chip_model.state = MODEL_IDLE;
		}
		return;
	}

	if (value == BIT_GO) {
		chip_model.go_writes++;
		if (chip_model.state != MODEL_RECEPTION || model_expect()) {
			model_violation("tpmGo before the whole command");
			return;
		}
		chip_model.state = MODEL_EXECUTION;
		chip_model.go_at = model_ticks;
		return;
	}

	if (value == BIT_CANCEL) {
		chip_model.cancel_writes++;
		if (chip_model.state == MODEL_EXECUTION && !chip_model.cancel_ignored) {
			/* The command ends with a response that says it was cancelled. */
			chip_model.state = MODEL_COMPLETION;
			chip_model.response_size = 10;
		}
		return;
	}

	model_violation("STATUS written with another value");
}

/* Puts a model chip back to a sound one that gives a 12 byte response. */
static void
model_reset(
	struct tpm_chip *chip)
{
	memset(&chip_model, 0, sizeof(chip_model));
	memset(chip, 0, sizeof(*chip));
	chip->registers = model_registers;
	chip->interface = &tpm_tis_interface;
	chip->deadline = UINT64_MAX;
	interrupt_from = 0;

	chip_model.did_vid = 0x00011014U;
	chip_model.burst = 64U;
	chip_model.stall_after = NEVER;
	chip_model.grant_ticks = 0;
	chip_model.exec_ticks = 2;
	chip_model.state = MODEL_IDLE;

	model_ticks = 1000U;
	model_looks = 0;
}

/* Builds a command of the given size whose header declares declared bytes. */
static void
fill_command(
	uint8_t *command,
	size_t size,
	size_t declared)
{
	size_t index;

	for (index = 0; index < size; index++)
		command[index] = (uint8_t)(index * 7U + 1U);
	command[0] = 0x80;
	command[1] = 0x01;
	command[2] = (uint8_t)(declared >> 24);
	command[3] = (uint8_t)(declared >> 16);
	command[4] = (uint8_t)(declared >> 8);
	command[5] = (uint8_t)declared;
}

/* Gives the model a response of have bytes whose header says said bytes. */
static void
fill_response(
	size_t have,
	size_t said)
{
	size_t index;

	for (index = 0; index < have; index++)
		chip_model.response[index] = (uint8_t)(index * 5U + 3U);
	chip_model.response[0] = 0x80;
	chip_model.response[1] = 0x01;
	chip_model.response[2] = (uint8_t)(said >> 24);
	chip_model.response[3] = (uint8_t)(said >> 16);
	chip_model.response[4] = (uint8_t)(said >> 8);
	chip_model.response[5] = (uint8_t)said;
	chip_model.response_size = have;
}

/* Says whether the driver gave the locality back and left no request. */
static int
locality_free(void)
{
	return !chip_model.active && !chip_model.pending;
}

/* The probe tells a chip of this interface from none and from another. */
static void
test_probe(void)
{
	struct tpm_chip chip;
	int error;

	model_reset(&chip);
	error = tpm_tis_probe(&chip);
	CHECK(error == 0);

	/* InterfaceType 1111 is the older FIFO without the identifier register. */
	chip_model.interface_id = 0x0000000fU;
	error = tpm_tis_probe(&chip);
	CHECK(error == 0);

	/* The bits above the type do not matter. */
	chip_model.interface_id = 0x00002100U;
	error = tpm_tis_probe(&chip);
	CHECK(error == 0);

	chip_model.interface_id = 0x00000001U;
	error = tpm_tis_probe(&chip);
	CHECK(error == EOPNOTSUPP);

	chip_model.interface_id = 0;
	chip_model.did_vid = 0;
	error = tpm_tis_probe(&chip);
	CHECK(error == ENODEV);

	chip_model.did_vid = 0xffffffffU;
	error = tpm_tis_probe(&chip);
	CHECK(error == ENODEV);

	CHECK(chip_model.interface_writes == 0U);
	CHECK(chip_model.violations == 0U);
}

/* The request takes the locality and makes the chip ready, or gives back what it took. */
static void
test_request(void)
{
	struct tpm_chip chip;
	uint64_t began;
	int error;

	model_reset(&chip);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	CHECK(chip_model.active);
	CHECK(chip_model.state == MODEL_READY);

	/* A locality granted late, but within TIMEOUT_A (750 ms, 75 ticks). */
	model_reset(&chip);
	chip_model.grant_ticks = 70;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	CHECK(chip_model.active);

	/* A locality never granted: ETIMEDOUT after TIMEOUT_A, and the request taken back. */
	model_reset(&chip);
	chip_model.grant_ticks = NEVER;
	began = model_ticks;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 75U);
	CHECK(model_ticks - began <= 80U);
	CHECK(locality_free());
	CHECK(chip_model.fifo_bytes == 0U);

	/* A chip that never becomes ready: ETIMEDOUT after TIMEOUT_B (2000 ms) and the locality back. */
	model_reset(&chip);
	chip_model.ready_never = 1;
	began = model_ticks;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 200U);
	CHECK(model_ticks - began <= 210U);
	CHECK(locality_free());

	/* A response the firmware left unread: the first write goes to idle, the second to ready. */
	model_reset(&chip);
	chip_model.state = MODEL_COMPLETION;
	chip_model.completion_needs_two = 1;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	CHECK(chip_model.state == MODEL_READY);
	CHECK(chip_model.violations == 0U);
}

/* Sends a command of size bytes after a request and checks every byte arrived. */
static void
send_and_check(
	struct tpm_chip *chip,
	size_t size)
{
	uint8_t *command;
	int error;

	/* Exactly sized, so that ASan sees a read past the command. */
	command = malloc(size);
	fill_command(command, size, size);

	error = chip->interface->request(chip);
	CHECK(error == 0);
	error = chip->interface->send(chip, command, size);
	CHECK(error == 0);
	CHECK(chip_model.command_size == size);
	CHECK(memcmp(chip_model.command, command, size) == 0);
	CHECK(chip_model.go_writes == 1U);
	CHECK(chip_model.state == MODEL_EXECUTION);
	CHECK(chip_model.active);
	CHECK(chip_model.violations == 0U);
	free(command);
}

/* The send follows the burst count and Expect. */
static void
test_send(void)
{
	static const uint32_t bursts[] = { 1U, 7U, 64U, 0xffffU };
	struct tpm_chip chip;
	uint8_t command[64];
	uint64_t began;
	size_t index;
	int error;

	/* Every burst size, the one of 1 included. */
	for (index = 0; index < sizeof(bursts) / sizeof(bursts[0]); index++) {
		model_reset(&chip);
		chip_model.burst = bursts[index];
		send_and_check(&chip, 10U);

		model_reset(&chip);
		chip_model.burst = bursts[index];
		send_and_check(&chip, 1000U);
	}

	/* stsValid late: the driver must wait for it before it believes Expect. */
	model_reset(&chip);
	chip_model.valid_delay = 1;
	send_and_check(&chip, 100U);

	/* The burst count at 0 for a while, within TIMEOUT_A. */
	model_reset(&chip);
	chip_model.burst = 8;
	chip_model.stall_after = 16;
	chip_model.stall_ticks = 60;
	send_and_check(&chip, 100U);

	/* The burst count at 0 for ever: ETIMEDOUT, no tpmGo, the locality back. */
	model_reset(&chip);
	chip_model.burst = 1;
	chip_model.stall_after = 4;
	chip_model.stall_ticks = NEVER;
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	began = model_ticks;
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 75U);
	CHECK(model_ticks - began <= 80U);
	CHECK(chip_model.go_writes == 0U);
	CHECK(locality_free());

	/* The later idle() of the caller does no harm. */
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* Expect stays 1 after the last byte: EIO, no tpmGo. */
	model_reset(&chip);
	chip_model.expect_stuck = 1;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == EIO);
	CHECK(chip_model.go_writes == 0U);
	CHECK(locality_free());

	/* Expect drops before the last byte: EIO, the last byte is not sent. */
	model_reset(&chip);
	chip_model.expect_drops_at = 20;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == EIO);
	CHECK(chip_model.command_size == sizeof(command) - 1U);
	CHECK(chip_model.go_writes == 0U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* done() looks once and never waits. */
static void
test_done(void)
{
	struct tpm_chip chip;
	uint64_t began;
	int finished;
	int error;

	model_reset(&chip);
	chip_model.exec_ticks = 5;
	fill_response(12, 12);
	send_and_check(&chip, 10U);

	began = model_ticks;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
	CHECK(model_ticks == began);

	model_ticks += 5U;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 1);

	/* dataAvail counts only with stsValid. */
	model_reset(&chip);
	chip_model.exec_ticks = NEVER;
	send_and_check(&chip, 10U);
	chip_model.invalid_once = 1;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
}

/* Runs a command to its end and takes the response into a buffer of capacity bytes. */
static int
receive_response(
	struct tpm_chip *chip,
	uint8_t *response,
	size_t capacity,
	size_t *size)
{
	int finished;
	int error;

	send_and_check(chip, 10U);
	finished = 0;
	while (!finished) {
		error = chip->interface->done(chip, &finished);
		CHECK(error == 0);
		tpm_pause(0);
	}
	chip_model.fifo_bytes = 0;

	return chip->interface->receive(chip, response, capacity, size);
}

/* The response is read by its header, within the buffer. */
static void
test_receive(void)
{
	static const uint32_t bursts[] = { 1U, 3U, 64U, 0xffffU };
	static const size_t sizes[] = { 10U, 11U, 300U, 4096U };
	struct tpm_chip chip;
	uint8_t *response;
	size_t size;
	size_t index;
	size_t other;
	uint64_t began;
	int error;

	/* Every response size with every burst size, into a buffer of exactly its size. */
	for (index = 0; index < sizeof(bursts) / sizeof(bursts[0]); index++) {
		for (other = 0; other < sizeof(sizes) / sizeof(sizes[0]); other++) {
			model_reset(&chip);
			chip_model.burst = bursts[index];
			chip_model.valid_delay = 1;
			fill_response(sizes[other], sizes[other]);
			response = malloc(sizes[other]);
			size = 0;
			error = receive_response(&chip, response, sizes[other], &size);
			CHECK(error == 0);
			CHECK(size == sizes[other]);
			CHECK(memcmp(response, chip_model.response, sizes[other]) == 0);
			CHECK(chip_model.response_read == sizes[other]);
			CHECK(chip_model.active);
			chip.interface->idle(&chip);
			CHECK(locality_free());
			CHECK(chip_model.violations == 0U);
			free(response);
		}
	}

	/* A header that says less than 10 bytes: EIO, nothing past the header is read. */
	model_reset(&chip);
	fill_response(10, 9);
	response = malloc(64);
	error = receive_response(&chip, response, 64, &size);
	CHECK(error == EIO);
	CHECK(chip_model.response_read == 10U);
	CHECK(locality_free());

	/* A size past the buffer: EMSGSIZE, nothing past the header is read or written. */
	model_reset(&chip);
	fill_response(200, 200);
	free(response);
	response = malloc(100);
	error = receive_response(&chip, response, 100, &size);
	CHECK(error == EMSGSIZE);
	CHECK(chip_model.response_read == 10U);
	CHECK(locality_free());

	/* A size of all ones. */
	model_reset(&chip);
	fill_response(10, 0xffffffffU);
	error = receive_response(&chip, response, 100, &size);
	CHECK(error == EMSGSIZE);
	CHECK(chip_model.response_read == 10U);
	CHECK(locality_free());

	/* A buffer without room for a header: EMSGSIZE and nothing is read. */
	model_reset(&chip);
	fill_response(10, 10);
	free(response);
	response = malloc(9);
	error = receive_response(&chip, response, 9, &size);
	CHECK(error == EMSGSIZE);
	CHECK(chip_model.response_read == 0U);
	CHECK(locality_free());

	/* The header says more than the chip has: the wait for more data runs out. */
	model_reset(&chip);
	fill_response(20, 40);
	free(response);
	response = malloc(40);
	began = model_ticks;
	error = receive_response(&chip, response, 40, &size);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 75U);
	CHECK(model_ticks - began <= 90U);
	CHECK(chip_model.response_read == 20U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* The header says less than the chip has: dataAvail is still set at the end, EIO. */
	model_reset(&chip);
	fill_response(40, 20);
	error = receive_response(&chip, response, 40, &size);
	CHECK(error == EIO);
	CHECK(chip_model.response_read == 20U);
	CHECK(locality_free());

	/* The burst count stays 0 in the middle: ETIMEDOUT. */
	model_reset(&chip);
	chip_model.burst = 4;
	fill_response(40, 40);
	send_and_check(&chip, 10U);
	model_ticks += 5U;
	chip_model.fifo_bytes = 0;
	chip_model.stall_after = 16;
	chip_model.stall_ticks = NEVER;
	error = chip.interface->receive(&chip, response, 40, &size);
	CHECK(error == ETIMEDOUT);
	CHECK(chip_model.response_read >= 16U);
	CHECK(chip_model.response_read < 40U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
	free(response);
}

/* idle() frees the chip's buffers and gives the locality back. */
static void
test_idle(void)
{
	struct tpm_chip chip;
	int error;

	model_reset(&chip);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	chip.interface->idle(&chip);
	CHECK(locality_free());

	/* The next command can be taken up again. */
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.interface_writes == 0U);
	CHECK(chip_model.violations == 0U);
}

/* A slow chip's send and receive end with the command's deadline, not only with each wait's time. */
static void
test_deadline(void)
{
	struct tpm_chip chip;
	uint8_t command[100];
	uint8_t response[100];
	uint64_t began;
	size_t size;
	int error;

	/* Every byte is late, but within TIMEOUT_A: 100 bytes would take 1000 ticks. */
	model_reset(&chip);
	chip_model.burst = 1;
	chip_model.slow_ticks = 10;
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	began = model_ticks;
	chip.deadline = began + 100U;
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 100U && model_ticks - began <= 115U);
	CHECK(chip_model.go_writes == 0U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* The same for the response. */
	model_reset(&chip);
	fill_response(100, 100);
	send_and_check(&chip, 10U);
	model_ticks += 5U;
	chip_model.burst = 1;
	chip_model.slow_ticks = 10;
	began = model_ticks;
	chip.deadline = began + 100U;
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 100U && model_ticks - began <= 115U);
	CHECK(chip_model.response_read < 100U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* A response that is there is read although the deadline has passed. */
	model_reset(&chip);
	fill_response(12, 12);
	send_and_check(&chip, 10U);
	model_ticks += 5U;
	chip.deadline = model_ticks - 1U;
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == 0);
	CHECK(size == 12U);

	/* The request's waits end with it too. */
	model_reset(&chip);
	chip_model.grant_ticks = NEVER;
	began = model_ticks;
	chip.deadline = began + 10U;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 10U && model_ticks - began <= 15U);
	CHECK(locality_free());

	model_reset(&chip);
	chip_model.ready_never = 1;
	began = model_ticks;
	chip.deadline = began + 10U;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 10U && model_ticks - began <= 15U);
	CHECK(locality_free());

	/* The wait ends at once when the command is to be given up. */
	model_reset(&chip);
	chip_model.burst = 1;
	chip_model.slow_ticks = 10;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	began = model_ticks;
	interrupt_from = began + 30U;
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 30U && model_ticks - began <= 45U);
	CHECK(chip_model.go_writes == 0U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* cancel() writes commandCancel and returns; the chip ends the command, or not. */
static void
test_cancel(void)
{
	struct tpm_chip chip;
	uint64_t began;
	int finished;
	int error;

	model_reset(&chip);
	chip_model.exec_ticks = NEVER;
	fill_response(10, 10);
	send_and_check(&chip, 10U);
	began = model_ticks;
	error = chip.interface->cancel(&chip);
	CHECK(error == 0);
	CHECK(model_ticks == began);
	CHECK(chip_model.cancel_writes == 1U);
	finished = 0;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 1);

	/* idle() drops the response that was not read. */
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.response_read == 0U);
	CHECK(chip_model.violations == 0U);

	/* A chip that ignores it goes on; idle() still gives the locality back. */
	model_reset(&chip);
	chip_model.exec_ticks = NEVER;
	chip_model.cancel_ignored = 1;
	send_and_check(&chip, 10U);
	error = chip.interface->cancel(&chip);
	CHECK(error == 0);
	model_ticks += 500U;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* A chip that is gone reads all ones: the command does not go through. */
static void
test_gone(void)
{
	struct tpm_chip chip;
	uint8_t command[20];
	uint8_t response[100];
	size_t size;
	int finished;
	int error;

	model_reset(&chip);
	chip_model.gone = 1;
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);

	/* Expect stays set after the last byte. */
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == EIO);

	/* Data seems available, and the size it claims is past any buffer. */
	finished = 0;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 1);
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == EMSGSIZE);
}

int
main(void)
{
	test_probe();
	test_request();
	test_send();
	test_done();
	test_receive();
	test_idle();
	test_deadline();
	test_cancel();
	test_gone();

	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
