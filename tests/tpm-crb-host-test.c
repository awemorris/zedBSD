/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the TPM's command and response buffer interface,
 * src/drivers/tpm/tpm-crb.c, against a model of locality 0's registers and of
 * the two buffers, which may be inside the registers' page or apart from it.
 * The model keeps the chip's state (idle, ready, receiving, executing,
 * completed) and counts every access that breaks the interface's rules.  Time
 * passes only when the driver pauses between two looks, so a wait's length is
 * exact.
 *
 * A chip can grant the locality late or never, be slow to become ready or
 * idle, take a cancelling or ignore it, keep START set after it finished, hide
 * its buffers' places while idle, or be gone, its registers all ones.  The
 * command's deadline and the question whether to give it up are set by the
 * test.
 *
 * A chip started through a firmware method runs a command only once the
 * firmware was asked (a fake tpm_acpi_start()), and one that shows its control
 * area alone has no locality and no CONTROL_REQUEST: any access to them is
 * counted against the driver.
 *
 * The expected values are the ones the PC Client Platform TPM Profile 1.06
 * gives (sections 6.4 and 6.5) and, for the firmware method, the TCG ACPI
 * Specification 1.4 (section 4.1), not what the source does.
 *
 * Run by tests/tpm-crb-host-test.sh.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include CRB_SOURCE

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/pmem.h>

/* The registers' offsets and bits as the profile gives them, apart from the source's. */
#define REG_LOC_STATE		0x000U
#define REG_LOC_CTRL		0x008U
#define REG_INTF_ID		0x030U
#define REG_VID			0x034U
#define REG_CTRL_REQ		0x040U
#define REG_CTRL_STS		0x044U
#define REG_CANCEL		0x048U
#define REG_START		0x04cU
#define REG_CMD_SIZE		0x058U
#define REG_CMD_LOW		0x05cU
#define REG_CMD_HIGH		0x060U
#define REG_RSP_SIZE		0x064U
#define REG_RSP_LOW		0x068U
#define REG_RSP_HIGH		0x06cU
#define REG_DATA		0x080U
#define BIT_LOC_ASSIGNED	0x00000002U
#define BIT_LOC_VALID		0x00000080U
#define BIT_LOC_REQUEST		0x00000001U
#define BIT_LOC_RELINQUISH	0x00000002U
#define BIT_CMD_READY		0x00000001U
#define BIT_GO_IDLE		0x00000002U
#define BIT_STS_FATAL		0x00000001U
#define BIT_STS_IDLE		0x00000002U

/* The model's ticks in a millisecond: a tick is 10 ms. */
#define TICK_MS			10U

/* The registers' page, and where buffers outside it are. */
#define PAGE			0xfed40000ULL
#define PAGE_SIZE		4096U
#define OUTER_COMMAND		0x7f000000ULL
#define OUTER_RESPONSE		0x7f002000ULL
#define OUTER_GOOD		0x7e000000ULL

/* The largest command and response the model keeps. */
#define MODEL_MESSAGE_MAX	4096U

/* Never, for a delay that does not end. */
#define NEVER			0xffffffffU

/* The most mappings the model remembers. */
#define MODEL_MAPS		8U

/* The chip's states. */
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
	uint32_t vendor;
	uint32_t interface_id;
	unsigned grant_ticks;		/* from the request to the locality, NEVER for never */
	uint64_t command_address;
	uint64_t response_address;
	uint32_t command_size;
	uint32_t response_size;
	int status_fatal;
	int gone;			/* nothing answers: every register reads all ones */
	int idle_hides;			/* while idle the buffers' registers read 0 */
	unsigned ready_ticks;		/* from cmdReady to the bit clearing, NEVER for never */
	unsigned idle_ticks;		/* from goIdle to the bit clearing, NEVER for never */
	int idle_sticks;		/* cmdReady clears but the chip stays idle */
	unsigned exec_ticks;		/* the command's run, NEVER for ever */
	unsigned cancel_ticks;		/* from the cancel to the end of the command */
	int cancel_ignored;
	unsigned start_lingers;		/* from the end of the command to START reading 0 */
	uint64_t fail_address;		/* the mapping of this address fails ... */
	int fail_error;			/* ... with this */
	uint8_t response[MODEL_MESSAGE_MAX];
	size_t response_bytes;		/* bytes the chip puts into the response buffer */
	int firmware_method;		/* the command runs only once the firmware was asked */
	int alone;			/* no locality and no CONTROL_REQUEST, the control area only */
	int firmware_fails;		/* the firmware says no and does nothing */

	/* What the registers hold. */
	enum model_state state;
	int assigned;
	int pending;
	uint64_t requested_at;
	uint32_t request;		/* CONTROL_REQUEST's bits */
	uint64_t request_at;
	uint32_t cancel;
	uint64_t cancel_at;
	uint32_t start;
	uint64_t started_at;
	uint64_t completed_at;

	/* What the driver did. */
	uint8_t command[MODEL_MESSAGE_MAX];
	size_t command_bytes;
	size_t read_next;
	unsigned writes;		/* register writes of any kind */
	unsigned ready_writes;
	unsigned idle_writes;
	unsigned cancel_writes;
	unsigned cancel_clears;
	unsigned start_writes;
	unsigned buffer_reads;
	unsigned buffer_writes;
	unsigned firmware_calls;
	uint32_t firmware_saw_start;	/* START as the last call found it */
	uint32_t firmware_saw_cancel;	/* CANCEL as the last call found it */
	unsigned maps;
	unsigned unmaps;
	uint64_t mapped_address[MODEL_MAPS];
	size_t mapped_size[MODEL_MAPS];
	uint8_t *mapped_at[MODEL_MAPS];
	int mapped_live[MODEL_MAPS];
	unsigned violations;
	char log[512];
};

static struct model chip_model;
static uint8_t model_page[PAGE_SIZE];
static uint8_t model_outer[2][PAGE_SIZE];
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

/* Where the chip keeps one of its buffers, given its address; which is 0 for the command, 1 for the response. */
static uint8_t *
model_buffer(
	uint64_t address,
	unsigned which)
{
	if (address >= PAGE && address - PAGE < PAGE_SIZE)
		return model_page + (address - PAGE);
	if (which == 1U && address == chip_model.command_address)
		return model_outer[0];
	return model_outer[which];
}

/* The bytes one buffer can hold: what the register says, cut to 4096 and to the end of the page. */
static size_t
model_room(
	uint64_t address,
	uint32_t size)
{
	size_t room;

	room = size;
	if (room > MODEL_MESSAGE_MAX)
		room = MODEL_MESSAGE_MAX;
	if (address >= PAGE && address - PAGE < PAGE_SIZE && room > PAGE_SIZE - (address - PAGE))
		room = PAGE_SIZE - (address - PAGE);
	return room;
}

/* Ends a command's run with the response in its buffer. */
static void
model_finish(
	int cancelled)
{
	/* A response of the header alone, with the code that says it was cancelled. */
	static const uint8_t canceled[10] = { 0x80, 0x01, 0, 0, 0, 10, 0, 0, 0x09, 0x09 };
	uint8_t *buffer;
	size_t room;
	size_t size;

	buffer = model_buffer(chip_model.response_address, 1U);
	room = model_room(chip_model.response_address, chip_model.response_size);
	if (cancelled) {
		size = sizeof(canceled) < room ? sizeof(canceled) : room;
		memcpy(buffer, canceled, size);
	} else {
		size = chip_model.response_bytes < room ? chip_model.response_bytes : room;
		memcpy(buffer, chip_model.response, size);
	}
	chip_model.state = MODEL_COMPLETION;
	chip_model.completed_at = model_ticks;
	chip_model.read_next = 0;
}

/* Ends what the passing of time ends. */
static void
model_advance(void)
{
	/* Grants a requested locality once its delay has passed. */
	if (chip_model.pending && chip_model.grant_ticks != NEVER &&
	    model_ticks - chip_model.requested_at >= chip_model.grant_ticks) {
		chip_model.pending = 0;
		chip_model.assigned = 1;
	}

	/* Does what CONTROL_REQUEST asked for, and clears the bit. */
	if ((chip_model.request & BIT_CMD_READY) != 0U && chip_model.ready_ticks != NEVER &&
	    model_ticks - chip_model.request_at >= chip_model.ready_ticks) {
		chip_model.request &= ~BIT_CMD_READY;
		if (!chip_model.idle_sticks) {
			chip_model.state = MODEL_READY;
			chip_model.command_bytes = 0;
		}
	}
	if ((chip_model.request & BIT_GO_IDLE) != 0U && chip_model.idle_ticks != NEVER &&
	    model_ticks - chip_model.request_at >= chip_model.idle_ticks) {
		chip_model.request &= ~BIT_GO_IDLE;
		chip_model.state = MODEL_IDLE;
	}

	/* Ends a command that is cancelled or has run its time. */
	if (chip_model.state == MODEL_EXECUTION) {
		if (chip_model.cancel != 0U && !chip_model.cancel_ignored &&
		    model_ticks - chip_model.cancel_at >= chip_model.cancel_ticks)
			model_finish(1);
		else if (chip_model.exec_ticks != NEVER && model_ticks - chip_model.started_at >= chip_model.exec_ticks)
			model_finish(0);
	}

	/*
	 * START reads 0 once the command has ended, some chips a little later; a
	 * command that waits for the firmware has not begun yet.
	 */
	if (chip_model.start != 0U && chip_model.state != MODEL_EXECUTION &&
	    !(chip_model.firmware_method && chip_model.state == MODEL_RECEPTION) &&
	    model_ticks - chip_model.completed_at >= chip_model.start_lingers)
		chip_model.start = 0;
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

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	used = strlen(chip_model.log);
	va_start(arguments, format);
	(void)vsnprintf(chip_model.log + used, sizeof(chip_model.log) - used, format, arguments);
	va_end(arguments);
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	uint8_t *at;
	unsigned index;

	CHECK(attributes == KERN_DEVICE_UNCACHED);
	if (chip_model.fail_error != 0 && address == chip_model.fail_address)
		return chip_model.fail_error;

	if (address == chip_model.command_address) {
		at = model_buffer(address, 0U);
	} else if (address == chip_model.response_address) {
		at = model_buffer(address, 1U);
	} else {
		model_violation("mapping of an address the chip does not name");
		return EINVAL;
	}

	index = chip_model.maps;
	if (index >= MODEL_MAPS) {
		model_violation("too many mappings");
		return ENOMEM;
	}
	chip_model.mapped_address[index] = address;
	chip_model.mapped_size[index] = size;
	chip_model.mapped_at[index] = at;
	chip_model.mapped_live[index] = 1;
	chip_model.maps++;
	*mapped = at;
	return 0;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	unsigned index;

	for (index = 0U; index < chip_model.maps; index++) {
		if (chip_model.mapped_live[index] && chip_model.mapped_at[index] == mapped &&
		    chip_model.mapped_size[index] == size) {
			chip_model.mapped_live[index] = 0;
			chip_model.unmaps++;
			return 0;
		}
	}
	model_violation("unmapping of what was not mapped so");
	return EINVAL;
}

/* Whether the control area answers: always where it stands alone, else to the locality's holder. */
static int
model_answers(void)
{
	return chip_model.alone || chip_model.assigned;
}

/* The fake firmware method: it looks at the control area and takes up what START or CANCEL ask. */
int
tpm_acpi_start(
	struct tpm_chip *chip)
{
	(void)chip;
	model_advance();
	chip_model.firmware_calls++;
	chip_model.firmware_saw_start = chip_model.start;
	chip_model.firmware_saw_cancel = chip_model.cancel;
	if (!chip_model.firmware_method)
		model_violation("the firmware asked for a chip that has no method");
	if (chip_model.firmware_fails)
		return EIO;

	if (chip_model.state == MODEL_RECEPTION && chip_model.start != 0U) {
		chip_model.state = MODEL_EXECUTION;
		chip_model.started_at = model_ticks;

		/* A cancel left set ends the command at once. */
		if (chip_model.cancel != 0U) {
			model_finish(1);
			chip_model.start = 0;
		}
	} else if (chip_model.state != MODEL_EXECUTION && chip_model.state != MODEL_COMPLETION) {
		model_violation("the firmware asked while there is nothing to do");
	}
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

/* Tells whether an address is a 32 bit register in the page, and gives its offset. */
static int
model_register(
	const volatile void *address,
	unsigned *offset)
{
	const volatile uint8_t *at;

	at = address;
	if (at < model_page || at >= model_page + REG_DATA)
		return 0;
	*offset = (unsigned)(at - model_page);
	return 1;
}

/* Gives one of the buffers an address lies in, and the offset in it. */
static int
model_in_buffer(
	const volatile void *address,
	uint64_t buffer_address,
	uint32_t buffer_size,
	unsigned which,
	size_t *offset)
{
	const volatile uint8_t *at;
	const uint8_t *start;

	at = address;
	start = model_buffer(buffer_address, which);
	if (at < start || at >= start + model_room(buffer_address, buffer_size))
		return 0;
	*offset = (size_t)(at - start);
	return 1;
}

/* The fake kernel: the registers and the buffers. */
uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	unsigned offset;
	uint32_t value;

	model_look();
	model_advance();

	if (chip_model.gone)
		return 0xffffffffU;

	if (!model_register(address, &offset)) {
		model_violation("32 bit read outside the registers");
		return 0xffffffffU;
	}
	if (chip_model.alone && offset <= REG_CTRL_REQ) {
		model_violation("a register read that a control area alone does not have");
		return 0xffffffffU;
	}

	/* What can be read without the locality. */
	if (offset == REG_LOC_STATE) {
		value = BIT_LOC_VALID;
		if (chip_model.assigned)
			value |= BIT_LOC_ASSIGNED;
		return value;
	}
	if (offset == REG_INTF_ID)
		return chip_model.interface_id;
	if (offset == REG_VID)
		return chip_model.vendor;

	/* The control area answers the locality's holder only. */
	if (!model_answers())
		return 0xffffffffU;

	if (offset == REG_CTRL_REQ)
		return chip_model.state == MODEL_EXECUTION ? 0U : chip_model.request;
	if (offset == REG_CTRL_STS) {
		value = 0;
		if (chip_model.status_fatal)
			value |= BIT_STS_FATAL;
		if (chip_model.state == MODEL_IDLE)
			value |= BIT_STS_IDLE;
		return value;
	}
	if (offset == REG_CANCEL)
		return chip_model.cancel;
	if (offset == REG_START)
		return chip_model.start;

	/* The buffers' places, which some chips hide while idle. */
	if (offset == REG_CMD_SIZE || offset == REG_CMD_LOW || offset == REG_CMD_HIGH ||
	    offset == REG_RSP_SIZE || offset == REG_RSP_LOW || offset == REG_RSP_HIGH) {
		if (chip_model.idle_hides && chip_model.state == MODEL_IDLE)
			return 0;
		if (offset == REG_CMD_SIZE)
			return chip_model.command_size;
		if (offset == REG_CMD_LOW)
			return (uint32_t)chip_model.command_address;
		if (offset == REG_CMD_HIGH)
			return (uint32_t)(chip_model.command_address >> 32);
		if (offset == REG_RSP_SIZE)
			return chip_model.response_size;
		if (offset == REG_RSP_LOW)
			return (uint32_t)chip_model.response_address;
		return (uint32_t)(chip_model.response_address >> 32);
	}

	model_violation("32 bit read of another register");
	return 0xffffffffU;
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	unsigned offset;

	model_advance();

	if (!model_register(address, &offset)) {
		model_violation("32 bit write outside the registers");
		return;
	}
	chip_model.writes++;

	if (chip_model.alone && offset <= REG_CTRL_REQ) {
		model_violation("a register written that a control area alone does not have");
		return;
	}

	if (offset == REG_INTF_ID) {
		model_violation("the interface's selection is written");
		return;
	}

	if (chip_model.gone)
		return;

	if (offset == REG_LOC_CTRL) {
		if (value == BIT_LOC_REQUEST) {
			if (!chip_model.assigned && !chip_model.pending) {
				chip_model.pending = 1;
				chip_model.requested_at = model_ticks;
			}
		} else if (value == BIT_LOC_RELINQUISH) {
			/* Gives the locality back, or takes a pending request back; a command under way is lost. */
			if (chip_model.assigned) {
				chip_model.state = MODEL_IDLE;
				chip_model.request = 0;
				chip_model.start = 0;
			}
			chip_model.assigned = 0;
			chip_model.pending = 0;
		} else {
			model_violation("LOC_CTRL written with other than one bit");
		}
		return;
	}

	/* The control area takes nothing without the locality. */
	if (!model_answers())
		return;

	if (offset == REG_CTRL_REQ) {
		if (value == BIT_CMD_READY)
			chip_model.ready_writes++;
		else if (value == BIT_GO_IDLE)
			chip_model.idle_writes++;
		else
			model_violation("CONTROL_REQUEST written with other than one bit");

		if (chip_model.state == MODEL_EXECUTION) {
			model_violation("CONTROL_REQUEST written while the command runs");
			return;
		}

		/* A chip with a response takes no cmdReady. */
		if (value == BIT_CMD_READY && chip_model.state == MODEL_COMPLETION)
			return;
		chip_model.request = value;
		chip_model.request_at = model_ticks;
		return;
	}

	if (offset == REG_CANCEL) {
		if (value == 1U) {
			chip_model.cancel_writes++;
			if (chip_model.state != MODEL_EXECUTION)
				model_violation("cancel of no command");
		} else if (value == 0U) {
			chip_model.cancel_clears++;
			if (chip_model.state == MODEL_EXECUTION)
				model_violation("cancel taken back while the command runs");
		} else {
			model_violation("CANCEL written with another value");
		}
		chip_model.cancel = value;
		chip_model.cancel_at = model_ticks;
		return;
	}

	if (offset == REG_START) {
		/* The driver takes a command back that the firmware refused; a chip with a locality ignores that. */
		if (value == 0U && chip_model.firmware_method && chip_model.firmware_fails) {
			if (chip_model.alone)
				chip_model.start = 0;
			return;
		}
		if (value != 1U) {
			model_violation("START written with another value");
			return;
		}
		chip_model.start_writes++;
		if (chip_model.state != MODEL_RECEPTION) {
			model_violation("START without a command");
			return;
		}
		chip_model.start = 1;

		/* A chip with a firmware method waits for it. */
		if (chip_model.firmware_method)
			return;
		chip_model.state = MODEL_EXECUTION;
		chip_model.started_at = model_ticks;

		/* A cancel left set ends the command at once. */
		if (chip_model.cancel != 0U) {
			model_finish(1);
			chip_model.start = 0;
		}
		return;
	}

	model_violation("32 bit write of another register");
}

uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	size_t offset;

	model_look();
	model_advance();

	chip_model.buffer_reads++;
	if (!model_in_buffer(address, chip_model.response_address, chip_model.response_size, 1U, &offset)) {
		model_violation("8 bit read outside the response buffer");
		return 0xff;
	}
	if (chip_model.gone || !model_answers())
		return 0xff;
	if (chip_model.state != MODEL_COMPLETION) {
		model_violation("the response read while the chip has none");
		return 0xff;
	}
	if (offset != chip_model.read_next)
		model_violation("the response read out of order");
	chip_model.read_next = offset + 1U;
	return *(const volatile uint8_t *)address;
}

void
kern_mmio_write8(
	volatile void *address,
	uint8_t value)
{
	size_t offset;

	model_advance();

	chip_model.buffer_writes++;
	if (!model_in_buffer(address, chip_model.command_address, chip_model.command_size, 0U, &offset)) {
		model_violation("8 bit write outside the command buffer");
		return;
	}
	if (chip_model.gone || !model_answers())
		return;
	if (chip_model.alone && offset == 0U && chip_model.start == 0U && chip_model.state != MODEL_EXECUTION) {
		chip_model.state = MODEL_RECEPTION;
		chip_model.command_bytes = 0;
	}
	if (chip_model.state == MODEL_READY) {
		chip_model.state = MODEL_RECEPTION;
		chip_model.command_bytes = 0;
	}
	if (chip_model.state != MODEL_RECEPTION) {
		model_violation("the command written while the chip takes none");
		return;
	}
	if (offset != chip_model.command_bytes)
		model_violation("the command written out of order");
	chip_model.command[offset] = value;
	chip_model.command_bytes = offset + 1U;
	*(volatile uint8_t *)address = value;
}

/* Says whether the driver gave the locality back and left no request. */
static int
locality_free(void)
{
	return !chip_model.assigned && !chip_model.pending;
}

/* Says whether every mapping was undone. */
static int
nothing_mapped(void)
{
	return chip_model.maps == chip_model.unmaps;
}

/* Puts a model chip back to a sound one with a buffer of each shared in the registers' page. */
static void
model_reset(
	struct tpm_chip *chip)
{
	memset(&chip_model, 0, sizeof(chip_model));
	memset(model_page, 0, sizeof(model_page));
	memset(model_outer, 0, sizeof(model_outer));
	memset(chip, 0, sizeof(*chip));
	chip->registers = model_page;
	chip->control = model_page + REG_CTRL_REQ;
	chip->interface = &tpm_crb_interface;
	interrupt_from = 0;

	chip_model.vendor = 0x00018086U;
	chip_model.interface_id = 0x00004011U;
	chip_model.command_address = PAGE + REG_DATA;
	chip_model.response_address = PAGE + REG_DATA;
	chip_model.command_size = PAGE_SIZE - REG_DATA;
	chip_model.response_size = PAGE_SIZE - REG_DATA;
	chip_model.ready_ticks = 1;
	chip_model.idle_ticks = 1;
	chip_model.exec_ticks = 2;
	chip_model.cancel_ticks = 2;
	chip_model.state = MODEL_IDLE;

	model_ticks = 1000U;
	model_looks = 0;
}

/* Places the two buffers. */
static void
place_buffers(
	uint64_t command_address,
	uint32_t command_size,
	uint64_t response_address,
	uint32_t response_size)
{
	chip_model.command_address = command_address;
	chip_model.command_size = command_size;
	chip_model.response_address = response_address;
	chip_model.response_size = response_size;
}

/* Probes a model set up by the test and leaves the chip as a command's caller would. */
static void
probe_ok(
	struct tpm_chip *chip)
{
	int error;

	error = tpm_crb_probe(chip, PAGE);
	CHECK(error == 0);
	if (error != 0) {
		/* Nothing after a failed probe can be tried. */
		printf("%u checks, %u failed\nFAIL\n", test_checks, test_failures);
		exit(1);
	}
	chip->deadline = UINT64_MAX;
	chip->wait = TPM_WAIT_USER;
	chip_model.ready_writes = 0;
	chip_model.idle_writes = 0;
	chip_model.cancel_writes = 0;
	chip_model.cancel_clears = 0;
	chip_model.start_writes = 0;
	chip_model.writes = 0;
	chip_model.buffer_reads = 0;
	chip_model.buffer_writes = 0;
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

/* Gives the model a response of have bytes whose header says said bytes, mixed with seed. */
static void
fill_response(
	size_t have,
	size_t said,
	unsigned seed)
{
	size_t index;

	for (index = 0; index < have; index++)
		chip_model.response[index] = (uint8_t)(index * 5U + seed);
	chip_model.response[0] = 0x80;
	chip_model.response[1] = 0x01;
	chip_model.response[2] = (uint8_t)(said >> 24);
	chip_model.response[3] = (uint8_t)(said >> 16);
	chip_model.response[4] = (uint8_t)(said >> 8);
	chip_model.response[5] = (uint8_t)said;
	chip_model.response_bytes = have;
}

/* Waits for done() as the command layer does. */
static void
wait_done(
	struct tpm_chip *chip)
{
	int finished;
	int error;
	unsigned looks;

	finished = 0;
	for (looks = 0U; looks < 1000U && !finished; looks++) {
		error = chip->interface->done(chip, &finished);
		CHECK(error == 0);
		if (!finished)
			tpm_pause(0);
	}
	CHECK(finished == 1);
}

/* Carries one command of size bytes through and checks every byte both ways. */
static void
run_command(
	struct tpm_chip *chip,
	size_t size,
	size_t response_bytes,
	unsigned seed)
{
	uint8_t *command;
	uint8_t *response;
	size_t received;
	int error;

	/* Exactly sized, so that ASan sees an access past either. */
	command = malloc(size);
	response = malloc(response_bytes);
	fill_command(command, size, size);
	fill_response(response_bytes, response_bytes, seed);

	error = chip->interface->request(chip);
	CHECK(error == 0);
	error = chip->interface->send(chip, command, size);
	CHECK(error == 0);
	CHECK(chip_model.command_bytes == size);
	CHECK(memcmp(chip_model.command, command, size) == 0);
	wait_done(chip);
	received = 0;
	error = chip->interface->receive(chip, response, response_bytes, &received);
	CHECK(error == 0);
	CHECK(received == response_bytes);
	CHECK(memcmp(response, chip_model.response, response_bytes) == 0);
	chip->interface->idle(chip);
	CHECK(locality_free());
	CHECK(chip_model.alone || chip_model.state == MODEL_IDLE);
	CHECK(chip_model.violations == 0U);
	free(command);
	free(response);
}

/* The probe tells a chip of this interface from none and from another. */
static void
test_probe_identity(void)
{
	static const uint32_t vendors[2] = { 0U, 0xffffffffU };
	static const uint32_t types[3] = { 0x00000000U, 0x0000000fU, 0x00000002U };
	struct tpm_chip chip;
	unsigned index;
	int error;

	for (index = 0U; index < 2U; index++) {
		model_reset(&chip);
		chip_model.vendor = vendors[index];
		error = tpm_crb_probe(&chip, PAGE);
		CHECK(error == ENODEV);
		CHECK(chip_model.writes == 0U);
		CHECK(chip.command_window == NULL);
	}

	for (index = 0U; index < 3U; index++) {
		model_reset(&chip);
		chip_model.interface_id = types[index];
		error = tpm_crb_probe(&chip, PAGE);
		CHECK(error == EOPNOTSUPP);
		CHECK(chip_model.writes == 0U);
	}

	/* The bits above the type do not matter. */
	model_reset(&chip);
	chip_model.interface_id = 0xfffffff1U;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(chip_model.violations == 0U);
}

/* The probe reads the two places, maps nothing that is in the page, and gives the locality back. */
static void
test_probe_windows(void)
{
	struct tpm_chip chip;
	int error;

	model_reset(&chip);
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(strcmp(chip_model.log, "tpm: command buffer 0xfed40080+3968, response buffer 0xfed40080+3968\n") == 0);
	CHECK(chip.command_window == model_page + 0x80);
	CHECK(chip.response_window == model_page + 0x80);
	CHECK(chip.command_window_size == 3968U);
	CHECK(chip.response_window_size == 3968U);
	CHECK(chip.wait == TPM_WAIT_POWER);
	CHECK(chip_model.maps == 0U);
	CHECK(locality_free());
	CHECK(chip_model.state == MODEL_IDLE);
	CHECK(chip_model.idle_writes == 1U);
	CHECK(chip_model.violations == 0U);

	/* Releasing what is in the page unmaps nothing, and releasing twice does no harm. */
	tpm_crb_release(&chip);
	CHECK(chip.command_window == NULL);
	CHECK(chip.response_window == NULL);
	CHECK(chip.command_window_size == 0U);
	CHECK(chip.response_window_size == 0U);
	tpm_crb_release(&chip);
	CHECK(chip_model.unmaps == 0U);
}

/* The probe's waits and the states a chip can be in when the firmware hands it over. */
static void
test_probe_locality(void)
{
	static const enum model_state states[3] = { MODEL_READY, MODEL_RECEPTION, MODEL_COMPLETION };
	struct tpm_chip chip;
	uint64_t began;
	unsigned index;
	int error;

	/* A locality never granted: ETIMEDOUT after TIMEOUT_A (750 ms, 75 ticks), and nothing is left. */
	model_reset(&chip);
	chip_model.grant_ticks = NEVER;
	began = model_ticks;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 75U && model_ticks - began <= 80U);
	CHECK(locality_free());
	CHECK(chip.command_window == NULL);
	CHECK(chip_model.maps == 0U);

	/* A locality granted late but within TIMEOUT_A. */
	model_reset(&chip);
	chip_model.grant_ticks = 70;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* A chip that shows its buffers' places while ready only. */
	model_reset(&chip);
	chip_model.idle_hides = 1;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(chip.command_window == model_page + 0x80);
	CHECK(chip.command_window_size == 3968U);
	CHECK(chip.response_window_size == 3968U);
	CHECK(locality_free());

	/* A chip that never becomes ready is read as it is, in bounded time, and given back. */
	model_reset(&chip);
	chip_model.ready_ticks = NEVER;
	began = model_ticks;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(model_ticks - began <= 70U);
	CHECK(chip.command_window == model_page + 0x80);
	CHECK(locality_free());

	/* What the firmware may leave behind. */
	for (index = 0U; index < 3U; index++) {
		model_reset(&chip);
		chip_model.state = states[index];
		error = tpm_crb_probe(&chip, PAGE);
		CHECK(error == 0);
		CHECK(chip_model.state == MODEL_IDLE);
		CHECK(locality_free());
		CHECK(chip_model.violations == 0U);
	}

	/* A command still running: the buffers are read, and nothing is written to the chip. */
	model_reset(&chip);
	chip_model.state = MODEL_EXECUTION;
	chip_model.start = 1;
	chip_model.exec_ticks = NEVER;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == 0);
	CHECK(chip_model.ready_writes == 0U);
	CHECK(chip_model.idle_writes == 0U);
	CHECK(chip_model.cancel_writes == 0U);
	CHECK(chip_model.cancel_clears == 0U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/*
 * One place and size for one of the two buffers, the other one staying good,
 * and what the probe says.
 */
struct place_case {
	uint64_t address;
	uint32_t size;
	int error;
	size_t window;
};

/* The places and sizes a buffer may and may not have. */
static void
test_probe_places(void)
{
	static const struct place_case cases[] = {
		{ OUTER_COMMAND, 9U, EIO, 0U },
		{ OUTER_COMMAND, 10U, 0, 10U },
		{ OUTER_COMMAND, 4096U, 0, 4096U },
		{ OUTER_COMMAND, 4097U, 0, 4096U },
		{ OUTER_COMMAND, 0xfffffffeU, 0, 4096U },
		{ OUTER_COMMAND, 0xffffffffU, EIO, 0U },
		{ 0U, 4096U, EIO, 0U },
		{ UINT64_MAX, 4096U, EIO, 0U },
		{ 0x00000000ffffffffULL, 64U, 0, 64U },
		{ 0xffffffff00000000ULL, 64U, 0, 64U },
		{ UINT64_MAX - 16U, 16U, 0, 16U },
		{ UINT64_MAX - 16U, 17U, EIO, 0U },
		{ PAGE, 64U, EIO, 0U },
		{ PAGE + 0x7fU, 64U, EIO, 0U },
		{ PAGE + 0x80U, 3968U, 0, 3968U },
		{ PAGE + 0x80U, 4096U, 0, 3968U },
		{ PAGE + 0xff7U, 4096U, EIO, 0U },
		{ PAGE + 0xff6U, 4096U, 0, 10U },
		{ PAGE - 0x100U, 4096U, 0, 4096U },
		{ PAGE + PAGE_SIZE, 4096U, 0, 4096U }
	};
	struct tpm_chip chip;
	unsigned index;
	unsigned side;
	size_t window;
	int error;

	/* Each case once as the command's place and once as the response's. */
	for (side = 0U; side < 2U; side++) {
		for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
			model_reset(&chip);
			if (side == 0U)
				place_buffers(cases[index].address, cases[index].size, OUTER_RESPONSE, 4096U);
			else
				place_buffers(OUTER_GOOD, 4096U, cases[index].address, cases[index].size);
			error = tpm_crb_probe(&chip, PAGE);
			CHECK(error == cases[index].error);
			CHECK(locality_free());
			if (error == 0) {
				window = side == 0U ? chip.command_window_size : chip.response_window_size;
				CHECK(window == cases[index].window);
				tpm_crb_release(&chip);
			}
			CHECK(nothing_mapped());
			CHECK(chip.command_window == NULL);
			CHECK(chip.response_window == NULL);
			CHECK(chip_model.violations == 0U);
		}
	}
}

/* A mapping the kernel refuses ends the probe with its error and nothing left mapped. */
static void
test_probe_map_refused(void)
{
	struct tpm_chip chip;
	int error;

	/* The command's address is the kernel's RAM. */
	model_reset(&chip);
	place_buffers(OUTER_COMMAND, 4096U, OUTER_RESPONSE, 4096U);
	chip_model.fail_address = OUTER_COMMAND;
	chip_model.fail_error = EINVAL;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == EINVAL);
	CHECK(chip_model.maps == 0U);
	CHECK(chip.command_window == NULL);
	CHECK(locality_free());

	/* The response's cannot be mapped: the command's is given back. */
	model_reset(&chip);
	place_buffers(OUTER_COMMAND, 4096U, OUTER_RESPONSE, 4096U);
	chip_model.fail_address = OUTER_RESPONSE;
	chip_model.fail_error = ENOMEM;
	error = tpm_crb_probe(&chip, PAGE);
	CHECK(error == ENOMEM);
	CHECK(chip_model.maps == 1U);
	CHECK(chip_model.unmaps == 1U);
	CHECK(chip.command_window == NULL);
	CHECK(chip.command_window_size == 0U);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* The layouts of the two buffers. */
struct layout {
	uint64_t command_address;
	uint32_t command_size;
	uint64_t response_address;
	uint32_t response_size;
	unsigned maps;
};

/* Every layout carries commands through, and the mappings are all undone. */
static void
test_commands(void)
{
	static const struct layout layouts[] = {
		{ PAGE + 0x80U, 3968U, PAGE + 0x80U, 3968U, 0U },
		{ OUTER_COMMAND, 4096U, OUTER_COMMAND, 4096U, 2U },
		{ OUTER_COMMAND, 4096U, OUTER_RESPONSE, 4096U, 2U },
		{ PAGE + 0x80U, 0x400U, OUTER_RESPONSE, 4096U, 1U },
		{ OUTER_COMMAND, 4096U, PAGE + 0x80U, 3968U, 1U }
	};
	struct tpm_chip chip;
	unsigned index;
	size_t command_size;
	size_t response_size;

	for (index = 0U; index < sizeof(layouts) / sizeof(layouts[0]); index++) {
		model_reset(&chip);
		place_buffers(layouts[index].command_address, layouts[index].command_size,
		    layouts[index].response_address, layouts[index].response_size);
		probe_ok(&chip);
		CHECK(chip_model.maps == layouts[index].maps);

		command_size = chip.command_window_size;
		response_size = chip.response_window_size;
		run_command(&chip, 10U, 12U, 3U);
		run_command(&chip, command_size, response_size, 11U);
		run_command(&chip, 100U, 10U, 17U);
		CHECK(chip_model.start_writes == 3U);

		tpm_crb_release(&chip);
		CHECK(nothing_mapped());
		CHECK(chip_model.violations == 0U);
	}
}

/* A chip the firmware left ready, receiving or with a response becomes ready by way of idle. */
static void
test_request_states(void)
{
	static const enum model_state states[4] = { MODEL_IDLE, MODEL_READY, MODEL_RECEPTION, MODEL_COMPLETION };
	struct tpm_chip chip;
	unsigned index;
	int error;

	for (index = 0U; index < 4U; index++) {
		model_reset(&chip);
		probe_ok(&chip);
		chip_model.state = states[index];
		error = chip.interface->request(&chip);
		CHECK(error == 0);
		CHECK(chip_model.state == MODEL_READY);
		CHECK(chip_model.assigned);
		CHECK(chip_model.idle_writes == (states[index] == MODEL_IDLE ? 0U : 1U));
		CHECK(chip_model.ready_writes == 1U);
		chip.interface->idle(&chip);
		CHECK(locality_free());
		CHECK(chip_model.violations == 0U);
	}
}

/* A command still running is waited for, not overrun. */
static void
test_request_running(void)
{
	struct tpm_chip chip;
	uint8_t command[20];
	uint8_t response[64];
	uint64_t began;
	size_t size;
	int error;

	/* It does not end: ETIMEDOUT after TIMEOUT_B (200 ticks), and nothing is written but the locality. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.state = MODEL_EXECUTION;
	chip_model.start = 1;
	chip_model.exec_ticks = NEVER;
	chip_model.cancel = 1;
	chip_model.cancel_ignored = 1;
	began = model_ticks;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 200U && model_ticks - began <= 210U);
	CHECK(locality_free());
	CHECK(chip_model.ready_writes == 0U);
	CHECK(chip_model.idle_writes == 0U);
	CHECK(chip_model.cancel_writes == 0U);
	CHECK(chip_model.cancel_clears == 0U);

	/* It ends a little later: the chip is made ready, and the old response never reaches receive. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.state = MODEL_EXECUTION;
	chip_model.start = 1;
	chip_model.started_at = model_ticks;
	chip_model.exec_ticks = 100;
	chip_model.start_lingers = 30;
	fill_response(40, 40, 99U);
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	CHECK(chip_model.state == MODEL_READY);
	chip_model.exec_ticks = 2;
	chip_model.start_lingers = 0;
	fill_response(20, 20, 5U);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == 0);
	wait_done(&chip);
	size = 0;
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == 0);
	CHECK(size == 20U);
	CHECK(memcmp(response, chip_model.response, 20U) == 0);
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* A cancel left set is taken back before the next command. */
static void
test_cancel_left(void)
{
	struct tpm_chip chip;

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.cancel = 1;
	run_command(&chip, 10U, 30U, 7U);
	CHECK(chip_model.cancel == 0U);
	CHECK(chip_model.cancel_clears >= 1U);
}

/* A chip that says it is broken. */
static void
test_fatal(void)
{
	struct tpm_chip chip;
	uint8_t command[20];
	int finished;
	int error;

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.status_fatal = 1;
	error = chip.interface->request(&chip);
	CHECK(error == ENXIO);
	CHECK(locality_free());
	CHECK(chip_model.ready_writes == 0U);
	CHECK(chip_model.idle_writes == 0U);
	CHECK(chip_model.cancel_clears == 0U);

	model_reset(&chip);
	probe_ok(&chip);
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == 0);
	chip_model.status_fatal = 1;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == ENXIO);
	CHECK(finished == 0);
	chip.interface->idle(&chip);
	CHECK(locality_free());
}

/* The sizes of the command and of the response. */
static void
test_sizes(void)
{
	struct tpm_chip chip;
	uint8_t command[101];
	uint8_t response[256];
	size_t size;
	int error;

	/* A command larger than the buffer: nothing is written. */
	model_reset(&chip);
	place_buffers(OUTER_COMMAND, 100U, OUTER_RESPONSE, 64U);
	probe_ok(&chip);
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == EINVAL);
	CHECK(chip_model.buffer_writes == 0U);
	CHECK(chip_model.start_writes == 0U);
	chip.interface->idle(&chip);
	CHECK(locality_free());

	/* The largest command the buffer takes, and a response of exactly the buffer. */
	run_command(&chip, 100U, 64U, 13U);

	/* A header that says less than 10 bytes, or more than the buffer. */
	fill_response(20, 9, 1U);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, 10U);
	CHECK(error == 0);
	wait_done(&chip);
	size = 1234U;
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == EIO);
	CHECK(size == 1234U);
	chip.interface->idle(&chip);

	fill_response(64, 65, 1U);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, 10U);
	CHECK(error == 0);
	wait_done(&chip);
	error = chip.interface->receive(&chip, response, sizeof(response), &size);
	CHECK(error == EIO);
	chip.interface->idle(&chip);

	/* More than the caller's room: the header only is read. */
	fill_response(60, 60, 1U);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, 10U);
	CHECK(error == 0);
	wait_done(&chip);
	chip_model.buffer_reads = 0;
	size = 1234U;
	error = chip.interface->receive(&chip, response, 59U, &size);
	CHECK(error == EMSGSIZE);
	CHECK(chip_model.buffer_reads == 10U);
	CHECK(size == 1234U);
	chip.interface->idle(&chip);

	/* No room for a header: nothing is read. */
	fill_response(10, 10, 1U);
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, 10U);
	CHECK(error == 0);
	wait_done(&chip);
	chip_model.buffer_reads = 0;
	error = chip.interface->receive(&chip, response, 9U, &size);
	CHECK(error == EMSGSIZE);
	CHECK(chip_model.buffer_reads == 0U);
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* done() looks once and never waits; a START that stays set is "not yet". */
static void
test_done(void)
{
	struct tpm_chip chip;
	uint8_t command[20];
	uint64_t began;
	int finished;
	int error;

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.exec_ticks = 5;
	chip_model.start_lingers = 3;
	fill_response(12, 12, 1U);
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == 0);

	began = model_ticks;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
	CHECK(model_ticks == began);

	model_ticks += 5U;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);

	model_ticks += 3U;
	finished = 0;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 1);
	chip.interface->idle(&chip);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);
}

/* Makes one request on a freshly probed chip that the caller then breaks. */
static uint64_t
request_time(
	struct tpm_chip *chip,
	uint64_t deadline_after,
	int expected)
{
	uint64_t began;
	int error;

	began = model_ticks;
	chip->deadline = began + deadline_after;
	error = chip->interface->request(chip);
	CHECK(error == expected);
	CHECK(locality_free());
	return model_ticks - began;
}

/* Every wait ends with its own time or with the command's, whichever comes first, and when asked to. */
static void
test_deadlines(void)
{
	struct tpm_chip chip;
	uint64_t taken;
	int error;

	/* The locality: TIMEOUT_A, or a deadline 10 ticks ahead, or one already passed. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.grant_ticks = NEVER;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 75U && taken <= 80U);
	taken = request_time(&chip, 10U, ETIMEDOUT);
	CHECK(taken >= 10U && taken <= 15U);
	chip.deadline = model_ticks - 1U;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(locality_free());

	/* A command still running: TIMEOUT_B or the deadline. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.exec_ticks = NEVER;
	chip_model.state = MODEL_EXECUTION;
	chip_model.start = 1;
	taken = request_time(&chip, 10U, ETIMEDOUT);
	CHECK(taken >= 10U && taken <= 15U);

	/* goIdle: TIMEOUT_C (200 ms, 20 ticks) or the deadline. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.state = MODEL_READY;
	chip_model.idle_ticks = NEVER;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 20U && taken <= 25U);
	chip_model.state = MODEL_READY;
	taken = request_time(&chip, 10U, ETIMEDOUT);
	CHECK(taken >= 10U && taken <= 15U);

	/* cmdReady: TIMEOUT_C or the deadline. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.ready_ticks = NEVER;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 20U && taken <= 25U);
	taken = request_time(&chip, 10U, ETIMEDOUT);
	CHECK(taken >= 10U && taken <= 15U);

	/* The chip says it took cmdReady but stays idle: TIMEOUT_C or the deadline. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.idle_sticks = 1;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 20U && taken <= 25U);
	taken = request_time(&chip, 10U, ETIMEDOUT);
	CHECK(taken >= 10U && taken <= 15U);

	/* The waits end at once when the command is to be given up. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.grant_ticks = NEVER;
	interrupt_from = model_ticks + 5U;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 5U && taken <= 8U);

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.ready_ticks = NEVER;
	interrupt_from = model_ticks + 5U;
	taken = request_time(&chip, 100000U, ETIMEDOUT);
	CHECK(taken >= 5U && taken <= 8U);
}

/* cancel() sets CANCEL and returns; idle() ends it when the chip did, and leaves it when it did not. */
static void
test_cancel(void)
{
	struct tpm_chip chip;
	uint8_t command[20];
	uint64_t began;
	int finished;
	int error;

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.exec_ticks = NEVER;
	fill_command(command, sizeof(command), sizeof(command));
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == 0);
	began = model_ticks;
	error = chip.interface->cancel(&chip);
	CHECK(error == 0);
	CHECK(model_ticks == began);
	CHECK(chip_model.cancel == 1U);
	CHECK(chip_model.cancel_writes == 1U);
	wait_done(&chip);
	chip_model.idle_writes = 0;
	chip.interface->idle(&chip);
	CHECK(chip_model.cancel == 0U);
	CHECK(chip_model.idle_writes == 1U);
	CHECK(chip_model.state == MODEL_IDLE);
	CHECK(locality_free());
	CHECK(chip_model.violations == 0U);

	/* A chip that ignores it goes on: the cancel stays, nothing else is written, the locality comes back. */
	model_reset(&chip);
	probe_ok(&chip);
	chip_model.exec_ticks = NEVER;
	chip_model.cancel_ignored = 1;
	error = chip.interface->request(&chip);
	CHECK(error == 0);
	error = chip.interface->send(&chip, command, sizeof(command));
	CHECK(error == 0);
	error = chip.interface->cancel(&chip);
	CHECK(error == 0);
	model_ticks += 500U;
	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
	chip_model.idle_writes = 0;
	chip_model.cancel_clears = 0;
	chip.interface->idle(&chip);
	CHECK(chip_model.cancel == 1U);
	CHECK(chip_model.cancel_clears == 0U);
	CHECK(chip_model.idle_writes == 0U);
	CHECK(locality_free());

	/* The next command takes the cancel back and runs. */
	chip_model.exec_ticks = 2;
	chip_model.cancel_ignored = 0;
	chip.deadline = UINT64_MAX;
	run_command(&chip, 10U, 20U, 23U);
}

/* A chip that is gone reads all ones: nothing is taken for an answer. */
static void
test_gone(void)
{
	struct tpm_chip chip;
	int finished;
	int error;

	model_reset(&chip);
	probe_ok(&chip);
	chip_model.gone = 1;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);

	finished = 1;
	error = chip.interface->done(&chip, &finished);
	CHECK(error == 0);
	CHECK(finished == 0);
	chip.interface->idle(&chip);
	CHECK(chip_model.buffer_reads == 0U);
}

/* A model of a chip that is started through a firmware method: start method 8, or 2 with the control area alone. */
static void
model_reset_firmware(
	struct tpm_chip *chip,
	uint32_t start_method)
{
	model_reset(chip);
	chip->start_method = start_method;
	chip_model.firmware_method = 1;
	if (start_method == TPM_START_ACPI) {
		chip_model.alone = 1;
		chip->registers = NULL;
		place_buffers(OUTER_COMMAND, 4096U, OUTER_RESPONSE, 4096U);
	}
}

/* Probes a model of either kind of chip with a firmware method. */
static void
probe_firmware(
	struct tpm_chip *chip,
	uint32_t start_method)
{
	int error;

	error = tpm_crb_probe(chip, start_method == TPM_START_ACPI ? 0U : PAGE);
	CHECK(error == 0);
	if (error != 0) {
		printf("%u checks, %u failed\nFAIL\n", test_checks, test_failures);
		exit(1);
	}
	chip->deadline = UINT64_MAX;
	chip->wait = TPM_WAIT_USER;
	chip_model.ready_writes = 0;
	chip_model.idle_writes = 0;
	chip_model.cancel_writes = 0;
	chip_model.cancel_clears = 0;
	chip_model.start_writes = 0;
	chip_model.writes = 0;
}

/* Commands run through the firmware method, which is asked once for each; start method 7 never asks it. */
static void
test_firmware_commands(void)
{
	static const uint32_t methods[2] = { TPM_START_ACPI, TPM_START_CRB_ACPI };
	struct tpm_chip chip;
	unsigned index;

	model_reset(&chip);
	probe_ok(&chip);
	chip.start_method = TPM_START_CRB;
	run_command(&chip, 100U, 40U, 3U);
	CHECK(chip_model.firmware_calls == 0U);

	for (index = 0U; index < 2U; index++) {
		model_reset_firmware(&chip, methods[index]);
		probe_firmware(&chip, methods[index]);
		CHECK(chip_model.firmware_calls == 0U);
		run_command(&chip, 10U, 12U, 3U);
		CHECK(chip_model.firmware_calls == 1U);
		CHECK(chip_model.firmware_saw_start == 1U);
		CHECK(chip_model.firmware_saw_cancel == 0U);
		run_command(&chip, chip.command_window_size, chip.response_window_size, 11U);
		CHECK(chip_model.firmware_calls == 2U);
		tpm_crb_release(&chip);
		CHECK(nothing_mapped());
		CHECK(chip_model.violations == 0U);
	}
}

/* A chip with the control area alone: two buffers mapped, no locality, no CONTROL_REQUEST. */
static void
test_firmware_alone(void)
{
	struct tpm_chip chip;
	uint64_t began;
	int error;

	/* The probe reads the buffers' places and maps both apart from the control area. */
	model_reset_firmware(&chip, TPM_START_ACPI);
	error = tpm_crb_probe(&chip, 0U);
	CHECK(error == 0);
	CHECK(strcmp(chip_model.log, "tpm: command buffer 0x7f000000+4096, response buffer 0x7f002000+4096\n") == 0);
	CHECK(chip_model.maps == 2U);
	CHECK(chip.command_window_size == 4096U);
	CHECK(chip.response_window_size == 4096U);
	CHECK(chip_model.ready_writes == 0U);
	CHECK(chip_model.idle_writes == 0U);
	CHECK(chip_model.violations == 0U);
	tpm_crb_release(&chip);
	CHECK(nothing_mapped());

	/* Buffers in the same page as the control area are mapped like any other. */
	model_reset_firmware(&chip, TPM_START_ACPI);
	place_buffers(PAGE + 0x80U, 1024U, PAGE + 0x80U, 1024U);
	probe_firmware(&chip, TPM_START_ACPI);
	CHECK(chip_model.maps == 2U);
	run_command(&chip, 1024U, 100U, 5U);
	tpm_crb_release(&chip);
	CHECK(nothing_mapped());

	/* A control area that answers nothing: no chip, and nothing mapped. */
	model_reset_firmware(&chip, TPM_START_ACPI);
	chip_model.gone = 1;
	error = tpm_crb_probe(&chip, 0U);
	CHECK(error == ENODEV);
	CHECK(chip_model.writes == 0U);
	CHECK(chip_model.maps == 0U);
	CHECK(chip.command_window == NULL);

	/* A command still running is waited for, and nothing at all is written. */
	model_reset_firmware(&chip, TPM_START_ACPI);
	probe_firmware(&chip, TPM_START_ACPI);
	chip_model.state = MODEL_EXECUTION;
	chip_model.start = 1;
	chip_model.exec_ticks = NEVER;
	chip_model.writes = 0;
	began = model_ticks;
	error = chip.interface->request(&chip);
	CHECK(error == ETIMEDOUT);
	CHECK(model_ticks - began >= 200U && model_ticks - began <= 210U);
	CHECK(chip_model.writes == 0U);
	CHECK(chip_model.violations == 0U);

	/* A broken chip says so. */
	model_reset_firmware(&chip, TPM_START_ACPI);
	probe_firmware(&chip, TPM_START_ACPI);
	chip_model.status_fatal = 1;
	error = chip.interface->request(&chip);
	CHECK(error == ENXIO);
	CHECK(chip_model.violations == 0U);
}

/* The firmware refuses the start: send says EIO, START is taken back, and the next command runs. */
static void
test_firmware_refuses(void)
{
	static const uint32_t methods[2] = { TPM_START_ACPI, TPM_START_CRB_ACPI };
	struct tpm_chip chip;
	uint8_t command[20];
	unsigned index;
	int error;

	for (index = 0U; index < 2U; index++) {
		model_reset_firmware(&chip, methods[index]);
		probe_firmware(&chip, methods[index]);
		chip_model.firmware_fails = 1;
		fill_command(command, sizeof(command), sizeof(command));
		error = chip.interface->request(&chip);
		CHECK(error == 0);
		error = chip.interface->send(&chip, command, sizeof(command));
		CHECK(error == EIO);
		CHECK(chip_model.firmware_calls == 1U);
		CHECK(chip_model.start == (methods[index] == TPM_START_ACPI ? 0U : 1U));
		chip.interface->idle(&chip);
		CHECK(chip_model.cancel_writes == 0U);
		if (methods[index] == TPM_START_CRB_ACPI) {
			CHECK(chip_model.cancel_clears == 0U);
			CHECK(locality_free());
		}
		CHECK(chip_model.violations == 0U);

		/* The next command goes through. */
		chip_model.firmware_fails = 0;
		run_command(&chip, 30U, 40U, 7U);
	}
}

/* cancel() sets CANCEL and then asks the firmware; the firmware's refusal is not reported. */
static void
test_firmware_cancel(void)
{
	static const uint32_t methods[2] = { TPM_START_ACPI, TPM_START_CRB_ACPI };
	struct tpm_chip chip;
	uint8_t command[20];
	unsigned index;
	unsigned refused;
	int error;

	for (index = 0U; index < 2U; index++) {
		for (refused = 0U; refused < 2U; refused++) {
			model_reset_firmware(&chip, methods[index]);
			probe_firmware(&chip, methods[index]);
			chip_model.exec_ticks = NEVER;
			fill_command(command, sizeof(command), sizeof(command));
			error = chip.interface->request(&chip);
			CHECK(error == 0);
			error = chip.interface->send(&chip, command, sizeof(command));
			CHECK(error == 0);
			chip_model.firmware_fails = (int)refused;
			error = chip.interface->cancel(&chip);
			CHECK(error == 0);
			CHECK(chip_model.firmware_calls == 2U);
			CHECK(chip_model.firmware_saw_cancel == 1U);
			wait_done(&chip);
			chip.interface->idle(&chip);
			CHECK(chip_model.cancel == 0U);
			CHECK(chip_model.violations == 0U);
			tpm_crb_release(&chip);
			CHECK(nothing_mapped());
		}
	}
}

int
main(void)
{
	test_probe_identity();
	test_probe_windows();
	test_probe_locality();
	test_probe_places();
	test_probe_map_refused();
	test_commands();
	test_request_states();
	test_request_running();
	test_cancel_left();
	test_fatal();
	test_sizes();
	test_done();
	test_deadlines();
	test_cancel();
	test_gone();
	test_firmware_commands();
	test_firmware_alone();
	test_firmware_refuses();
	test_firmware_cancel();

	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
