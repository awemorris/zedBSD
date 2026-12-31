/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of src/drivers/tpm/tpm2.c: which commands a program may send,
 * the response codes, the way of one command through an interface, the
 * kernel's own commands (the start and the unloading), the pause, and the
 * sleep, the wake and the shutdown.
 *
 * The interface is a fake with a small model of a chip behind it: it keeps
 * loaded keys and sessions, answers TPM2_GetCapability, TPM2_Startup,
 * TPM2_Shutdown and TPM2_FlushContext, can lose its power and keep or lose
 * what TPM2_Shutdown saved, can be told to fail at any step, to run a command that
 * never ends, and to answer a cancelling or not.  A fatal signal and a stop
 * of the system can come while a command runs.  The kernel's calls are fakes
 * too, with a clock that moves when the driver sleeps or spins.  The source
 * is included.
 *
 * Run by tests/tpm2-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The kernel's thread and atomic headers do not build beside the host's; the two calls made of them stand here. */
#define KERN_DRIVERS_KAPI_THREAD_H
#define KERN_DRIVERS_KAPI_ATOMIC_H
void kern_thread_sleep_until(uint64_t deadline);
void atomic_spin_hint(void);

/* The part of the thread header that the fatal signal's question takes. */
struct thread;
enum signal_fatal {
	SIGNAL_FATAL_NONE = 0,
	SIGNAL_FATAL_KILL,
	SIGNAL_FATAL_RETIRE
};
struct thread *thread_current(void);
#define curthread	(thread_current())
enum signal_fatal signal_fatal_pending(const struct thread *thread);

#include TPM2_SOURCE

/* Where the fake clock begins; a unit is a millisecond. */
#define FAKE_NOW		1000000U

/* The most keys and sessions the model holds, and commands it remembers. */
#define MODEL_HANDLES		64U
#define MODEL_LOG		512U

/* The room of the responses the tests take. */
#define TEST_ROOM		512U

/* The chip's model and what the test tells it to do. */
struct model {
	/* Keys and sessions loaded. */
	uint32_t handles[MODEL_HANDLES];
	unsigned handle_count;
	unsigned page;

	/* Startup: whether it was made, and what it answers before that. */
	int started;
	unsigned startup_retries;
	uint32_t startup_code;

	/* The later answer startup_retries gives (TPM_RC_RETRY when 0), and what a Startup(CLEAR) answers. */
	uint32_t retry_code;
	uint32_t clear_code;

	/* Shutdown: what it answers, and whether what it saved is still there. */
	uint32_t shutdown_code;
	int saved;

	/* Properties. */
	uint32_t manufacturer;
	uint32_t firmware1;
	uint32_t firmware2;
	uint32_t max_command;
	uint32_t max_response;

	/* Faults of the interface. */
	int request_error;
	int send_error;
	int done_error;
	int receive_error;
	int never_done;
	unsigned done_polls;
	int short_response;

	/* A cancelled command ends cancel_ticks later, unless the chip ignores the cancelling. */
	int cancel_ignored;
	uint64_t cancel_ticks;
	int done_error_after_cancel;

	/* What comes while a command runs, after stop_after and fatal_after looks. */
	unsigned stop_after;
	int stop_value;
	unsigned fatal_after;
	enum signal_fatal fatal_value;
	int stop_at_step;

	/* Faults of the chip. */
	uint32_t forced_code;
	uint32_t forced_cc;
	uint32_t flush_code;
	int flush_keeps;
	unsigned capability_damage;

	/* The command in the chip. */
	uint8_t command[TEST_ROOM];
	size_t command_size;
	unsigned polls;
	int cancelled;
	uint64_t cancelled_at;

	/* What happened. */
	unsigned cancels;
	uint64_t seen_deadline;
	unsigned seen_wait;
	unsigned requests;
	unsigned sends;
	unsigned receives;
	unsigned idles;
	uint32_t log[MODEL_LOG];
	uint16_t log_argument[MODEL_LOG];
	unsigned log_count;
	uint16_t startup_type;
	unsigned startups;
};

static struct model model;
static uint64_t fake_now;
static unsigned fake_sleeps;
static unsigned fake_spins;
static int fake_stopping;
static uint32_t fake_condition;
static unsigned fake_conditions;
static enum signal_fatal fake_fatal;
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

/* The fake kernel. */
uint64_t
clock_ticks(void)
{
	return fake_now;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_us_to_ticks(
	uint64_t microseconds)
{
	return (microseconds + 999U) / 1000U;
}

void
kern_thread_sleep_until(
	uint64_t deadline)
{
	CHECK(deadline > fake_now);
	fake_sleeps++;
	fake_now = deadline;
}

/* A spin takes some time: ten of them make one unit. */
void
atomic_spin_hint(void)
{
	fake_spins++;
	if ((fake_spins % 10U) == 0U)
		fake_now++;
}

int
drv_security_stopping(
	struct drv_security *security)
{
	(void)security;
	return fake_stopping;
}

struct thread *
thread_current(void)
{
	return NULL;
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	(void)thread;
	return fake_fatal;
}

void
drv_security_condition(
	struct drv_security *security,
	uint32_t condition)
{
	(void)security;
	fake_conditions++;
	fake_condition = condition;
}

/* Big-endian words of the model's side. */
static uint32_t
get32(const uint8_t *at)
{
	return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | (uint32_t)at[3];
}

static void
put32(uint8_t *at, uint32_t value)
{
	at[0] = (uint8_t)(value >> 24);
	at[1] = (uint8_t)(value >> 16);
	at[2] = (uint8_t)(value >> 8);
	at[3] = (uint8_t)value;
}

/* Writes a response's header. */
static size_t
respond(uint8_t *response, size_t size, uint32_t code)
{
	response[0] = 0x80;
	response[1] = 0x01;
	put32(response + 2, (uint32_t)size);
	put32(response + 6, code);
	return size;
}

/* Tells whether a handle belongs to the range a query begins at. */
static int
in_range(uint32_t handle, uint32_t first)
{
	if ((first >> 24) == 0x80U)
		return (handle >> 24) == 0x80U;
	return (handle >> 24) == 0x02U || (handle >> 24) == 0x03U;
}

/* Answers TPM2_GetCapability. */
static size_t
model_capability(uint8_t *response)
{
	uint32_t capability = get32(model.command + 10);
	uint32_t property = get32(model.command + 14);
	uint32_t wanted = get32(model.command + 18);
	uint32_t value;
	unsigned count = 0;
	unsigned more = 0;
	unsigned index;
	size_t at = 19;

	if (capability == 6U) {
		switch (property) {
		case 0x105U: value = model.manufacturer; break;
		case 0x10bU: value = model.firmware1; break;
		case 0x10cU: value = model.firmware2; break;
		case 0x11eU: value = model.max_command; break;
		case 0x11fU: value = model.max_response; break;
		default: return respond(response, 10, 0x1c4U);
		}

		put32(response + at, property);
		put32(response + at + 4, value);
		at += 8;
		count = 1;
	} else {
		if (model.page != 0 && wanted > model.page)
			wanted = model.page;
		for (index = 0; index < model.handle_count; index++) {
			if (!in_range(model.handles[index], property))
				continue;
			if (count == wanted) {
				more = 1;
				break;
			}

			put32(response + at, model.handles[index]);
			at += 4;
			count++;
		}
	}

	response[10] = (uint8_t)more;
	put32(response + 11, capability);
	put32(response + 15, count);

	/* Damaged answers: a wrong capability, a count too large, a foreign handle, a cut response. */
	if (model.capability_damage == 1U)
		put32(response + 11, capability + 1U);
	if (model.capability_damage == 2U)
		put32(response + 15, 0x10000000U);
	if (model.capability_damage == 3U && capability == 1U) {
		put32(response + 15, 1U);
		put32(response + 19, 0x81000001U);
		at = 23;
	}
	if (model.capability_damage == 4U)
		at = 15;

	return respond(response, at, 0U);
}

/* The power went away: the chip is not started and holds nothing; keep tells whether what Shutdown saved survived. */
static void
model_reset(int keep)
{
	model.started = 0;
	model.handle_count = 0;
	if (!keep)
		model.saved = 0;
}

/* Answers one command. */
static size_t
model_answer(uint8_t *response)
{
	uint32_t cc = get32(model.command + 6);
	uint16_t type = (uint16_t)((model.command[10] << 8) | model.command[11]);
	uint32_t handle;
	unsigned index;

	/* Any command after TPM2_Shutdown(STATE) but another one makes what was saved useless. */
	if (model.started && cc != 0x144U && cc != 0x145U)
		model.saved = 0;

	if (model.forced_cc == cc && model.forced_code != 0U)
		return respond(response, 10, model.forced_code);

	switch (cc) {
	case 0x144U:
		model.startups++;
		model.startup_type = type;
		if (model.started)
			return respond(response, 10, 0x100U);
		if (model.startup_retries != 0U) {
			model.startup_retries--;
			if (model.retry_code != 0U)
				return respond(response, 10, model.retry_code);
			return respond(response, 10, 0x922U);
		}
		if (model.startup_code != 0U)
			return respond(response, 10, model.startup_code);
		if (type == TPM_SU_CLEAR && model.clear_code != 0U)
			return respond(response, 10, model.clear_code);
		if (type == TPM_SU_STATE && !model.saved)
			return respond(response, 10, 0x1c4U);
		model.started = 1;
		model.saved = 0;
		return respond(response, 10, 0U);
	case 0x145U:
		if (!model.started)
			return respond(response, 10, 0x100U);
		if (model.shutdown_code != 0U)
			return respond(response, 10, model.shutdown_code);
		model.saved = type == TPM_SU_STATE;
		return respond(response, 10, 0U);
	case 0x17aU:
		if (!model.started)
			return respond(response, 10, 0x100U);
		return model_capability(response);
	case 0x165U:
		handle = get32(model.command + 10);
		if (model.flush_code != 0U)
			return respond(response, 10, model.flush_code);
		for (index = 0; index < model.handle_count; index++) {
			if (model.handles[index] != handle)
				continue;
			if (!model.flush_keeps) {
				model.handle_count--;
				memmove(&model.handles[index], &model.handles[index + 1], (model.handle_count - index) * sizeof(model.handles[0]));
			}
			return respond(response, 10, 0U);
		}
		return respond(response, 10, 0x18bU);
	default:
		return respond(response, 10, 0U);
	}
}

/* The fake interface. */
/* A fatal signal or a stop that comes while the interface works. */
static void
arrive(void)
{
	if (model.stop_value != 0)
		fake_stopping = model.stop_value;
	if (model.fatal_value != SIGNAL_FATAL_NONE)
		fake_fatal = model.fatal_value;
}

static int
fake_request(struct tpm_chip *chip)
{
	model.requests++;
	model.seen_deadline = chip->deadline;
	model.seen_wait = chip->wait;
	if (model.stop_at_step == 1)
		arrive();
	return model.request_error;
}

static int
fake_send(struct tpm_chip *chip, const uint8_t *command, size_t size)
{
	model.sends++;
	model.cancelled = 0;
	if (model.stop_at_step == 2)
		arrive();
	if (model.send_error != 0)
		return model.send_error;
	CHECK(size >= 10 && size <= sizeof(model.command));
	CHECK(get32(command + 2) == size);
	memcpy(model.command, command, size);
	model.command_size = size;
	model.polls = 0;
	if (model.log_count < MODEL_LOG) {
		model.log_argument[model.log_count] = (uint16_t)((command[10] << 8) | command[11]);
		model.log[model.log_count++] = get32(command + 6);
	}
	return 0;
}

static int
fake_done(struct tpm_chip *chip, int *finished)
{
	if (model.done_error != 0)
		return model.done_error;
	model.polls++;
	*finished = 0;

	/* A cancelled command ends some time later, or never. */
	if (model.cancelled) {
		if (model.done_error_after_cancel != 0)
			return model.done_error_after_cancel;
		if (!model.cancel_ignored && fake_now - model.cancelled_at >= model.cancel_ticks)
			*finished = 1;
		return 0;
	}

	if (model.stop_after != 0U && model.polls == model.stop_after)
		fake_stopping = model.stop_value;
	if (model.fatal_after != 0U && model.polls == model.fatal_after)
		fake_fatal = model.fatal_value;
	if (!model.never_done && model.polls > model.done_polls)
		*finished = 1;
	return 0;
}

static int
fake_receive(struct tpm_chip *chip, uint8_t *response, size_t capacity, size_t *size)
{
	uint8_t answer[TEST_ROOM];
	size_t length;

	model.receives++;
	if (model.stop_at_step == 3)
		arrive();
	if (model.receive_error != 0)
		return model.receive_error;
	length = model_answer(answer);
	if (model.short_response)
		length = 6;
	if (length > capacity)
		return EMSGSIZE;
	memcpy(response, answer, length);
	*size = length;
	return 0;
}

static int
fake_cancel(struct tpm_chip *chip)
{
	model.cancels++;
	model.cancelled = 1;
	model.cancelled_at = fake_now;
	return 0;
}

static void
fake_idle(struct tpm_chip *chip)
{
	model.idles++;
}

static const struct tpm_interface_ops fake_interface = {
	.request = fake_request,
	.send = fake_send,
	.done = fake_done,
	.receive = fake_receive,
	.cancel = fake_cancel,
	.idle = fake_idle
};

/* A chip as attached, with a model that was started by the firmware. */
static struct tpm_chip chip;

static void
reset(void)
{
	memset(&model, 0, sizeof(model));
	memset(&chip, 0, sizeof(chip));
	model.started = 1;
	model.manufacturer = 0x53544d20U;
	model.firmware1 = 0x00090102U;
	model.firmware2 = 0x00000058U;
	model.max_command = 3968U;
	model.max_response = 3968U;
	chip.interface = &fake_interface;
	chip.start_method = TPM_START_FIFO;
	chip.condition = SECURITY_STATE_READY;
	chip.node = (struct drv_security *)&chip;
	fake_now = FAKE_NOW;
	fake_sleeps = 0;
	fake_spins = 0;
	fake_stopping = 0;
	fake_condition = 0;
	fake_conditions = 0;
	fake_fatal = SIGNAL_FATAL_NONE;
}

static void
load(uint32_t handle)
{
	model.handles[model.handle_count++] = handle;
}

static unsigned
logged(uint32_t cc)
{
	unsigned index;
	unsigned count = 0;

	for (index = 0; index < model.log_count; index++) {
		if (model.log[index] == cc)
			count++;
	}

	return count;
}

/* Builds a command of the given tag, code and handles, with extra bytes behind them; returns its size. */
static size_t
build(uint8_t *command, uint16_t tag, uint32_t cc, unsigned handles, uint32_t first, uint32_t second, size_t extra)
{
	size_t size = 10U + 4U * handles + extra;

	memset(command, 0, size);
	command[0] = (uint8_t)(tag >> 8);
	command[1] = (uint8_t)tag;
	put32(command + 2, (uint32_t)size);
	put32(command + 6, cc);
	if (handles > 0U)
		put32(command + 10, first);
	if (handles > 1U)
		put32(command + 14, second);
	return size;
}

/* Which of the handle kinds a command takes. */
static const uint32_t test_handles[] = {
	0x00000000U, 0x01ffffffU, 0x02000000U, 0x02ffffffU, 0x03000000U, 0x03ffffffU,
	0x04000000U, 0x40000001U, 0x40000007U, 0x40000009U, 0x4000000aU, 0x4000000bU,
	0x4000000cU, 0x7fffffffU, 0x80000000U, 0x80ffffffU, 0x81000000U, 0x81000001U,
	0xffffffffU
};
#define TEST_HANDLE_COUNT	(sizeof(test_handles) / sizeof(test_handles[0]))

static int
transient(uint32_t handle)
{
	return (handle >> 24) == 0x80U;
}

static void
test_check_commands(void)
{
	static const uint32_t allowed[] = { 0x131U, 0x153U, 0x157U, 0x15dU, 0x165U, 0x176U, 0x17aU };
	uint8_t command[64];
	uint32_t cc;
	size_t size;
	unsigned index;
	unsigned at;
	int expected;
	int error;
	int good;

	reset();

	/* Every code around the standard range, and the vendor's: only the seven pass. */
	for (cc = 0x100U; cc <= 0x1ffU; cc++) {
		expected = 0;
		for (index = 0; index < sizeof(allowed) / sizeof(allowed[0]); index++) {
			if (allowed[index] == cc)
				expected = 1;
		}

		size = build(command, 0x8002, cc, 2, 0x80000000U, 0x40000007U, 8);
		error = tpm2_check(&chip, command, size);
		if (cc == 0x131U) {
			CHECK(error == EPERM);	/* the handle is not the owner */
		} else if (expected) {
			CHECK(error == 0);
		} else {
			CHECK(error == EPERM);
		}
	}

	size = build(command, 0x8001, 0x20000131U, 1, 0x40000001U, 0, 0);
	CHECK(tpm2_check(&chip, command, size) == EPERM);
	size = build(command, 0x8001, TPM_CC_STARTUP, 0, 0, 0, 2);
	CHECK(tpm2_check(&chip, command, size) == EPERM);
	size = build(command, 0x8001, TPM_CC_SHUTDOWN, 0, 0, 0, 2);
	CHECK(tpm2_check(&chip, command, size) == EPERM);

	/* The handles of every command, at the edges of every type. */
	for (at = 0; at < TEST_HANDLE_COUNT; at++) {
		uint32_t handle = test_handles[at];

		size = build(command, 0x8002, 0x131U, 1, handle, 0, 4);
		good = handle == 0x40000001U;
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		size = build(command, 0x8002, 0x153U, 1, handle, 0, 4);
		good = transient(handle);
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		size = build(command, 0x8002, 0x157U, 1, handle, 0, 4);
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		size = build(command, 0x8002, 0x15dU, 1, handle, 0, 4);
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		size = build(command, 0x8001, 0x165U, 1, handle, 0, 0);
		good = transient(handle) || (handle >> 24) == 0x02U || (handle >> 24) == 0x03U;
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		/* tpmKey of the session: transient; bind: the null handle only. */
		size = build(command, 0x8001, 0x176U, 2, handle, 0x40000007U, 8);
		good = transient(handle);
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));

		size = build(command, 0x8001, 0x176U, 2, 0x80000001U, handle, 8);
		good = handle == 0x40000007U;
		CHECK(tpm2_check(&chip, command, size) == (good ? 0 : EPERM));
	}

	/* GetCapability has no handle, so anything behind the header passes. */
	size = build(command, 0x8001, 0x17aU, 0, 0, 0, 0);
	CHECK(tpm2_check(&chip, command, size) == 0);
}

static void
test_check_form(void)
{
	static const uint16_t bad_tags[] = { 0x0000, 0x00c4, 0x8000, 0x8003, 0x0180, 0xffff };
	static const struct {
		uint32_t cc;
		unsigned handles;
	} commands[] = {
		{ 0x131U, 1 }, { 0x153U, 1 }, { 0x157U, 1 }, { 0x15dU, 1 }, { 0x165U, 1 }, { 0x176U, 2 }, { 0x17aU, 0 }
	};
	uint8_t command[64];
	size_t size;
	size_t cut;
	unsigned index;

	reset();

	/* Shorter than a header. */
	size = build(command, 0x8001, 0x17aU, 0, 0, 0, 0);
	for (cut = 0; cut < 10; cut++) {
		put32(command + 2, (uint32_t)cut);
		CHECK(tpm2_check(&chip, command, cut) == EINVAL);
	}

	/* The header's size is not the size: a longer and a shorter claim. */
	size = build(command, 0x8001, 0x17aU, 0, 0, 0, 4);
	put32(command + 2, (uint32_t)size + 1U);
	CHECK(tpm2_check(&chip, command, size) == EINVAL);
	put32(command + 2, (uint32_t)size - 1U);
	CHECK(tpm2_check(&chip, command, size) == EINVAL);
	put32(command + 2, 0xffffffffU);
	CHECK(tpm2_check(&chip, command, size) == EINVAL);

	/* A tag that is neither of the two. */
	for (index = 0; index < sizeof(bad_tags) / sizeof(bad_tags[0]); index++) {
		size = build(command, bad_tags[index], 0x17aU, 0, 0, 0, 0);
		CHECK(tpm2_check(&chip, command, size) == EINVAL);
	}

	/* Too short for the handles. */
	for (index = 0; index < sizeof(commands) / sizeof(commands[0]); index++) {
		for (cut = 10; cut < 10U + 4U * commands[index].handles; cut++) {
			size = build(command, 0x8001, commands[index].cc, 2, 0x80000000U, 0x40000007U, 0);
			put32(command + 2, (uint32_t)cut);
			CHECK(tpm2_check(&chip, command, cut) == EINVAL);
		}
	}
}

static void
test_code(void)
{
	static const struct {
		uint32_t code;
		uint32_t expected;
	} cases[] = {
		{ 0x000U, 0x000U }, { 0x100U, 0x100U }, { 0x101U, 0x101U }, { 0x922U, 0x922U },
		{ 0x90aU, 0x90aU }, { 0x08eU, 0x08eU }, { 0x98eU, 0x08eU }, { 0x1c4U, 0x084U },
		{ 0x9a2U, 0x0a2U }, { 0x0a2U, 0x0a2U }, { 0x185U, 0x085U }, { 0x18bU, 0x08bU }
	};
	uint8_t response[16];
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		respond(response, 10, cases[index].code);
		CHECK(tpm2_code(response, 10) == cases[index].expected);
	}

	/* A response without a whole header is a failure. */
	respond(response, 10, 0U);
	CHECK(tpm2_code(response, 9) == TPM_RC_FAILURE);
}

/* Sends a GetCapability through tpm2_command(). */
static int
send_one(size_t *size, unsigned wait, uint64_t deadline)
{
	uint8_t command[64];
	uint8_t response[TEST_ROOM];
	size_t length;

	length = build(command, 0x8001, 0x17aU, 0, 0, 0, 12);
	put32(command + 10, 6U);
	put32(command + 14, 0x105U);
	put32(command + 18, 1U);
	return tpm2_command(&chip, command, length, response, sizeof(response), size, wait, deadline);
}

static void
test_command(void)
{
	size_t size;
	uint8_t command[64];
	uint8_t response[TEST_ROOM];
	size_t length;

	/* A whole command: one of each, and the response. */
	reset();
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 1000U) == 0);
	CHECK(size == 27);
	CHECK(model.requests == 1 && model.sends == 1 && model.receives == 1 && model.idles == 1);
	CHECK(chip.condition == SECURITY_STATE_READY && fake_conditions == 0);

	/* The chip takes a while: the wait spins first and then sleeps. */
	reset();
	model.done_polls = 100;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 1000U) == 0);
	CHECK(fake_spins > 0 && fake_sleeps > 0);
	CHECK(model.idles == 1);

	/* A response that is there is taken even past the deadline. */
	reset();
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW - 1U) == 0);

	/* It never finishes: cancelled at the deadline, the response dropped, and the chip is idled. */
	reset();
	model.never_done = 1;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 50U) == ETIMEDOUT);
	CHECK(fake_now >= FAKE_NOW + 50U && fake_now <= FAKE_NOW + 55U);
	CHECK(model.cancels == 1 && model.idles == 1 && model.receives == 0 && size == 0);
	CHECK(chip.condition == SECURITY_STATE_READY && fake_conditions == 0);

	/* A request that fails takes nothing to give back. */
	reset();
	model.request_error = ETIMEDOUT;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(model.sends == 0 && model.idles == 0);

	/* Every later step gives the locality back. */
	reset();
	model.send_error = EIO;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EIO);
	CHECK(model.idles == 1 && model.receives == 0);
	reset();
	model.done_error = ETIMEDOUT;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(model.idles == 1 && model.receives == 0);
	reset();
	model.receive_error = EMSGSIZE;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EMSGSIZE);
	CHECK(model.idles == 1 && size == 0 && chip.condition == SECURITY_STATE_READY);

	/* A response without a header. */
	reset();
	model.short_response = 1;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EIO);
	CHECK(chip.condition == SECURITY_STATE_READY);

	/* The interface says the chip is broken, at each step. */
	reset();
	model.request_error = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ENXIO);
	CHECK(chip.condition == SECURITY_STATE_FAILED && fake_condition == SECURITY_STATE_FAILED);
	reset();
	model.done_error = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ENXIO);
	CHECK(chip.condition == SECURITY_STATE_FAILED && fake_condition == SECURITY_STATE_FAILED);

	/* The chip says it failed: the response goes to the caller, the chip is FAILED. */
	reset();
	model.forced_cc = 0x17aU;
	model.forced_code = 0x101U;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == 0);
	CHECK(size == 10);
	CHECK(chip.condition == SECURITY_STATE_FAILED && fake_condition == SECURITY_STATE_FAILED);

	/* Another code is the program's affair. */
	reset();
	model.forced_cc = 0x17aU;
	model.forced_code = 0x922U;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == 0);
	CHECK(chip.condition == SECURITY_STATE_READY && model.sends == 1);

	/* Before a chip has a node, a failure is kept in the chip alone. */
	reset();
	chip.node = NULL;
	model.request_error = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_POWER, FAKE_NOW + 100U) == ENXIO);
	CHECK(chip.condition == SECURITY_STATE_FAILED && fake_conditions == 0);

	/* Nothing is begun while the system stops, save by the power's own commands. */
	reset();
	fake_stopping = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EAGAIN);
	CHECK(send_one(&size, TPM_WAIT_KERNEL, FAKE_NOW + 100U) == EAGAIN);
	CHECK(model.requests == 0);
	CHECK(send_one(&size, TPM_WAIT_POWER, FAKE_NOW + 100U) == 0);

	/* The node's transmit is the program's command. */
	reset();
	length = build(command, 0x8001, 0x17aU, 0, 0, 0, 12);
	put32(command + 10, 6U);
	put32(command + 14, 0x105U);
	put32(command + 18, 1U);
	size = 0;
	CHECK(tpm2_security_ops.transmit(&chip, command, length, response, sizeof(response), &size, FAKE_NOW + 100U) == 0);
	CHECK(size == 27);
}

/* Tells whether a chip's information is what a node needs to take commands after a recovery. */
static int
usable(const struct security_info *info)
{
	if (info->max_command < 10U || info->max_command > SECURITY_MESSAGE_MAX)
		return 0;
	if (info->max_response < 10U || info->max_response > SECURITY_MESSAGE_MAX)
		return 0;
	return 1;
}

static void
test_start(void)
{
	struct security_info info;

	/* The firmware started the chip: no Startup. */
	reset();
	chip.node = NULL;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.kind == SECURITY_KIND_TPM2 && info.link == SECURITY_LINK_FIFO);
	CHECK(info.start_method == TPM_START_FIFO && info.state == SECURITY_STATE_READY);
	CHECK(info.flags == 0 && info.generation == 0);
	CHECK(info.manufacturer == 0x53544d20U && chip.manufacturer == 0x53544d20U);
	CHECK(info.firmware[0] == 0x00090102U && info.firmware[1] == 0x00000058U);
	CHECK(info.max_command == 3968U && info.max_response == 3968U);
	CHECK(logged(TPM_CC_STARTUP) == 0);

	/* The firmware did not: Startup(CLEAR), once. */
	reset();
	chip.node = NULL;
	model.started = 0;
	chip.start_method = TPM_START_CRB;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(model.startups == 1 && model.startup_type == TPM_SU_CLEAR);
	CHECK(info.link == SECURITY_LINK_CRB && info.state == SECURITY_STATE_READY && usable(&info));
	CHECK(info.manufacturer == 0x53544d20U);

	/* The chip says later for a while. */
	reset();
	chip.node = NULL;
	model.started = 0;
	model.startup_retries = 3;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(model.startups == 4 && info.state == SECURITY_STATE_READY);

	/* It says later forever: given up after TPM_STARTUP_RETRY_MS. */
	reset();
	chip.node = NULL;
	model.started = 0;
	model.startup_retries = 0xffffffffU;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_STUCK && usable(&info));
	CHECK(fake_now - FAKE_NOW >= TPM_STARTUP_RETRY_MS && fake_now - FAKE_NOW < TPM_STARTUP_RETRY_MS + 20U);

	/* The chip failed. */
	reset();
	chip.node = NULL;
	model.forced_cc = 0x17aU;
	model.forced_code = 0x101U;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_FAILED && usable(&info));
	CHECK(model.sends == 1);

	/* Startup refused. */
	reset();
	chip.node = NULL;
	model.started = 0;
	model.startup_code = 0x1c4U;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_STUCK && usable(&info));

	/* It does not answer, but gives the command up when cancelled. */
	reset();
	chip.node = NULL;
	model.never_done = 1;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_STUCK && usable(&info));
	CHECK(fake_now - FAKE_NOW <= TPM_ATTACH_MS + 20U);

	/* Nor the cancelling: the wait for its end comes on top. */
	reset();
	chip.node = NULL;
	model.never_done = 1;
	model.cancel_ignored = 1;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_STUCK && usable(&info));
	CHECK(fake_now - FAKE_NOW <= TPM_ATTACH_MS + TPM_TIMEOUT_B_MS + 20U);

	/* The interface says it is broken. */
	reset();
	chip.node = NULL;
	model.request_error = ENXIO;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.state == SECURITY_STATE_FAILED && usable(&info));

	/* Sizes the class cannot use are brought into its range. */
	reset();
	chip.node = NULL;
	model.max_command = 65535U;
	model.max_response = 0U;
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(info.max_command == SECURITY_MESSAGE_MAX && info.max_response == SECURITY_MESSAGE_MAX);

	/* What the firmware left is unloaded. */
	reset();
	chip.node = NULL;
	load(0x80000000U);
	load(0x02000000U);
	load(0x03000001U);
	CHECK(tpm2_start(&chip, &info, FAKE_NOW + TPM_ATTACH_MS) == 0);
	CHECK(model.handle_count == 0 && info.state == SECURITY_STATE_READY);
}

static void
test_flush(void)
{
	unsigned index;

	/* Nothing loaded: two questions, nothing flushed. */
	reset();
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(logged(TPM_CC_FLUSH_CONTEXT) == 0 && logged(TPM_CC_GET_CAPABILITY) == 2);

	/* Every key and session goes. */
	reset();
	load(0x80000000U);
	load(0x80000001U);
	load(0x80ffffffU);
	load(0x02000000U);
	load(0x02000001U);
	load(0x03000000U);
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(model.handle_count == 0);
	CHECK(logged(TPM_CC_FLUSH_CONTEXT) == 6);

	/* More than one answer holds. */
	reset();
	model.page = 3;
	for (index = 0; index < 10U; index++)
		load(0x80000000U + index);
	for (index = 0; index < 7U; index++)
		load(0x02000000U + index);
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(model.handle_count == 0);

	/* A refused FlushContext. */
	reset();
	load(0x80000000U);
	model.flush_code = 0x18bU;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == EIO);

	/* A chip that keeps reporting what was flushed does not hold the driver forever. */
	reset();
	model.page = 1;
	load(0x80000000U);
	load(0x80000001U);
	model.flush_keeps = 1;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == EIO);
	CHECK(logged(TPM_CC_FLUSH_CONTEXT) < 100);

	/* Damaged answers. */
	for (index = 1; index <= 4U; index++) {
		reset();
		load(0x80000000U);
		model.capability_damage = index;
		CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == EIO);
		CHECK(logged(TPM_CC_FLUSH_CONTEXT) == 0);
	}

	/* The system stops: nothing is sent. */
	reset();
	load(0x80000000U);
	fake_stopping = EAGAIN;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == EAGAIN);
	CHECK(model.requests == 0 && model.handle_count == 1);
	fake_stopping = ENXIO;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == ENXIO);
	CHECK(model.requests == 0);

	/* The chip does not answer: the error comes back, and the chip is not stuck since it gave up. */
	reset();
	model.never_done = 1;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(model.cancels == 1 && chip.condition == SECURITY_STATE_READY);

	/* It does not give up either: stuck. */
	reset();
	model.never_done = 1;
	model.cancel_ignored = 1;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(chip.condition == SECURITY_STATE_STUCK && fake_condition == SECURITY_STATE_STUCK);

	/* A fatal signal does not end the unloading: it also runs while the process dies. */
	reset();
	load(0x80000000U);
	fake_fatal = SIGNAL_FATAL_KILL;
	model.done_polls = 10;
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(model.handle_count == 0 && model.cancels == 0);
}

/* A command is given up at its deadline, at a fatal signal and at a stop, and then cancelled. */
static void
test_cancel(void)
{
	size_t size;
	uint64_t spent;

	/* The chip answers the cancelling within TIMEOUT_B: the chip stays ready. */
	reset();
	model.never_done = 1;
	model.cancel_ticks = 1900U;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 50U) == ETIMEDOUT);
	spent = fake_now - FAKE_NOW;
	CHECK(spent >= 1950U && spent <= 1960U);
	CHECK(model.cancels == 1 && model.idles == 1 && model.receives == 0 && size == 0);
	CHECK(chip.condition == SECURITY_STATE_READY && fake_conditions == 0);

	/* It does not end within TIMEOUT_B: STUCK. */
	reset();
	model.never_done = 1;
	model.cancel_ticks = 2100U;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 50U) == ETIMEDOUT);
	spent = fake_now - FAKE_NOW;
	CHECK(spent >= 2050U && spent <= 2060U);
	CHECK(model.cancels == 1 && model.idles == 1);
	CHECK(chip.condition == SECURITY_STATE_STUCK && fake_condition == SECURITY_STATE_STUCK);

	/* It ignores the cancelling: STUCK. */
	reset();
	model.never_done = 1;
	model.cancel_ignored = 1;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 50U) == ETIMEDOUT);
	CHECK(chip.condition == SECURITY_STATE_STUCK && model.idles == 1);

	/* The interface says the chip is broken while the end is waited for: FAILED. */
	reset();
	model.never_done = 1;
	model.done_error_after_cancel = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 50U) == ETIMEDOUT);
	CHECK(chip.condition == SECURITY_STATE_FAILED);

	/* The command's deadline and what may end it are given to the interface. */
	reset();
	CHECK(send_one(&size, TPM_WAIT_KERNEL, FAKE_NOW + 77U) == 0);
	CHECK(model.seen_deadline == FAKE_NOW + 77U && model.seen_wait == TPM_WAIT_KERNEL);

	/* A fatal signal ends a program's command: a kill and an exec alike. */
	reset();
	model.never_done = 1;
	model.fatal_after = 5U;
	model.fatal_value = SIGNAL_FATAL_KILL;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 30000U) == EINTR);
	CHECK(fake_now - FAKE_NOW < 100U && model.cancels == 1 && model.idles == 1);
	CHECK(chip.condition == SECURITY_STATE_READY);
	reset();
	model.never_done = 1;
	model.fatal_after = 5U;
	model.fatal_value = SIGNAL_FATAL_RETIRE;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 30000U) == EINTR);

	/* A signal that is there already sends nothing. */
	reset();
	fake_fatal = SIGNAL_FATAL_KILL;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EINTR);
	CHECK(model.requests == 0);

	/* The kernel's own commands and the power's do not look at it. */
	reset();
	fake_fatal = SIGNAL_FATAL_KILL;
	model.done_polls = 100U;
	CHECK(send_one(&size, TPM_WAIT_KERNEL, FAKE_NOW + 1000U) == 0);
	CHECK(send_one(&size, TPM_WAIT_POWER, FAKE_NOW + 1000U) == 0);
	CHECK(model.cancels == 0);

	/* A sleep or a shutdown ends a program's and the kernel's command; DOWN is no failure of the chip. */
	reset();
	model.never_done = 1;
	model.stop_after = 5U;
	model.stop_value = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 30000U) == EAGAIN);
	CHECK(fake_now - FAKE_NOW < 100U && model.cancels == 1 && model.idles == 1 && model.receives == 0);
	reset();
	model.never_done = 1;
	model.stop_after = 5U;
	model.stop_value = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_KERNEL, FAKE_NOW + 30000U) == ENXIO);
	CHECK(model.cancels == 1 && chip.condition == SECURITY_STATE_READY && fake_conditions == 0);

	/* A chip that does not give up at a stop is STUCK, and the stop is the answer. */
	reset();
	model.never_done = 1;
	model.cancel_ignored = 1;
	model.stop_after = 5U;
	model.stop_value = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 30000U) == EAGAIN);
	spent = fake_now - FAKE_NOW;
	CHECK(spent >= TPM_TIMEOUT_B_MS && spent < TPM_TIMEOUT_B_MS + 100U);
	CHECK(chip.condition == SECURITY_STATE_STUCK);

	/* The power's commands are not stopped. */
	reset();
	model.done_polls = 100U;
	model.stop_after = 5U;
	model.stop_value = EAGAIN;
	model.fatal_after = 5U;
	model.fatal_value = SIGNAL_FATAL_KILL;
	CHECK(send_one(&size, TPM_WAIT_POWER, FAKE_NOW + 1000U) == 0);
	CHECK(model.cancels == 0 && size == 27);

	/* A response that is there is taken, though the stop has come meanwhile. */
	reset();
	model.stop_after = 1U;
	model.stop_value = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 1000U) == 0);
	CHECK(model.cancels == 0);

	/* A wait of the interface that ended for a stop or a signal answers with it, not with a timeout. */
	reset();
	model.send_error = ETIMEDOUT;
	model.stop_at_step = 2;
	model.stop_value = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EAGAIN);
	CHECK(model.cancels == 0 && model.idles == 1);
	reset();
	model.receive_error = ETIMEDOUT;
	model.stop_at_step = 3;
	model.fatal_value = SIGNAL_FATAL_KILL;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == EINTR);
	CHECK(model.idles == 1);
	reset();
	model.request_error = ETIMEDOUT;
	model.stop_at_step = 1;
	model.stop_value = ENXIO;
	CHECK(send_one(&size, TPM_WAIT_KERNEL, FAKE_NOW + 100U) == ENXIO);
	CHECK(chip.condition == SECURITY_STATE_READY && model.idles == 0);

	/* A broken chip stays broken, whatever stops at the same time. */
	reset();
	model.send_error = ENXIO;
	model.stop_at_step = 2;
	model.stop_value = EAGAIN;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ENXIO);
	CHECK(chip.condition == SECURITY_STATE_FAILED);

	/* Without a stop the timeout stays one. */
	reset();
	model.send_error = ETIMEDOUT;
	CHECK(send_one(&size, TPM_WAIT_USER, FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(chip.condition == SECURITY_STATE_READY && model.cancels == 0);
}

/* A STUCK chip is taken up again from the locality, and started if it lost that. */
static void
test_recover(void)
{
	int error;

	/* It answers again: READY. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	load(0x80000000U);
	CHECK(tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(chip.condition == SECURITY_STATE_READY);
	CHECK(model.requests == 1 && model.startups == 0);
	CHECK(tpm2_security_ops.flush(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(model.handle_count == 0);

	/* It lost its start: Startup(CLEAR). */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	model.started = 0;
	CHECK(tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U) == 0);
	CHECK(model.startups == 1 && model.startup_type == TPM_SU_CLEAR);
	CHECK(chip.condition == SECURITY_STATE_READY);

	/* A chip that is gone: nothing answers as it should, and it stays STUCK. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	model.send_error = EIO;
	error = tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U);
	CHECK(error != 0);
	CHECK(chip.condition == SECURITY_STATE_STUCK);

	/* A chip that still runs its command: stays STUCK. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	model.never_done = 1;
	model.cancel_ignored = 1;
	error = tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U);
	CHECK(error == ETIMEDOUT);
	CHECK(chip.condition == SECURITY_STATE_STUCK);
	CHECK(fake_now - FAKE_NOW <= 2000U + TPM_TIMEOUT_B_MS + 20U);

	/* A broken one is not brought back. */
	reset();
	chip.condition = SECURITY_STATE_FAILED;
	error = tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U);
	CHECK(error != 0);
	CHECK(chip.condition == SECURITY_STATE_FAILED && model.requests == 0);

	/* One that says it failed now is broken from here on. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	model.forced_cc = 0x17aU;
	model.forced_code = 0x101U;
	error = tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U);
	CHECK(error != 0);
	CHECK(chip.condition == SECURITY_STATE_FAILED);

	/* The system stops: nothing is sent. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	fake_stopping = EAGAIN;
	CHECK(tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U) == EAGAIN);
	CHECK(model.requests == 0 && chip.condition == SECURITY_STATE_STUCK);

	/* A fatal signal does not end it. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	fake_fatal = SIGNAL_FATAL_KILL;
	model.done_polls = 10U;
	CHECK(tpm2_security_ops.recover(&chip, FAKE_NOW + 2000U) == 0);
}

/* One command the chip got: its code and, for Startup and Shutdown, the kind. */
struct sent {
	uint32_t cc;
	uint16_t argument;
};

#define SENT_STARTUP(type)	{ TPM_CC_STARTUP, (type) }
#define SENT_SHUTDOWN(type)	{ TPM_CC_SHUTDOWN, (type) }

/* Tells whether the chip got exactly these commands, in this order, since the log was cleared. */
static int
sent_is(const struct sent *expected, unsigned count)
{
	unsigned index;

	if (model.log_count != count)
		return 0;
	for (index = 0; index < count; index++) {
		if (model.log[index] != expected[index].cc || model.log_argument[index] != expected[index].argument)
			return 0;
	}

	return 1;
}

static const struct sent sent_shutdown_state[] = { SENT_SHUTDOWN(TPM_SU_STATE) };
static const struct sent sent_shutdown_clear[] = { SENT_SHUTDOWN(TPM_SU_CLEAR) };
static const struct sent sent_startup_state[] = { SENT_STARTUP(TPM_SU_STATE) };
static const struct sent sent_startup_clear[] = { SENT_STARTUP(TPM_SU_CLEAR) };
static const struct sent sent_state_then_clear[] = { SENT_STARTUP(TPM_SU_STATE), SENT_STARTUP(TPM_SU_CLEAR) };

/* The node's sleep, with the time the class gives it. */
static int
suspend_chip(uint64_t deadline)
{
	return tpm2_security_ops.suspend(&chip, deadline);
}

/* The node's wake; *lost begins with a value that must not survive. */
static int
resume_chip(int *lost, uint64_t deadline)
{
	*lost = 7;
	return tpm2_security_ops.resume(&chip, lost, deadline);
}

/* Readies a test of the wake: a chip that was told to save its state, or not. */
static void
asleep(int saved)
{
	reset();
	chip.state_saved = saved;
	model.saved = saved;
	model.log_count = 0;
}

/* The sleep's cases: what is sent, what comes back and whether the state counts as saved. */
static void
test_suspend(void)
{
	/* S1: the chip saves its state. */
	reset();
	CHECK(suspend_chip(FAKE_NOW + 5000U) == 0);
	CHECK(chip.state_saved == 1 && chip.condition == SECURITY_STATE_READY);
	CHECK(sent_is(sent_shutdown_state, 1));
	CHECK(model.seen_wait == TPM_WAIT_POWER && model.seen_deadline == FAKE_NOW + 5000U);
	CHECK(fake_now == FAKE_NOW && model.saved == 1);

	/* S2: another code, and no state counts as saved. */
	reset();
	chip.state_saved = 1;
	model.shutdown_code = 0x08eU;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == EIO);
	CHECK(chip.state_saved == 0 && sent_is(sent_shutdown_state, 1) && fake_now == FAKE_NOW);
	CHECK(chip.condition == SECURITY_STATE_READY);
	reset();
	model.shutdown_code = 0x101U;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == EIO);
	CHECK(chip.state_saved == 0 && chip.condition == SECURITY_STATE_FAILED);

	/* S3: the chip does not answer and is cancelled at the deadline, or an interface fails. */
	reset();
	chip.state_saved = 1;
	model.never_done = 1;
	CHECK(suspend_chip(FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(chip.state_saved == 0 && model.cancels == 1 && model.idles == 1);
	CHECK(fake_now - FAKE_NOW >= 100U && fake_now - FAKE_NOW <= 105U);
	reset();
	model.never_done = 1;
	model.cancel_ignored = 1;
	CHECK(suspend_chip(FAKE_NOW + 100U) == ETIMEDOUT);
	CHECK(chip.state_saved == 0 && chip.condition == SECURITY_STATE_STUCK);
	CHECK(fake_now - FAKE_NOW >= 100U + TPM_TIMEOUT_B_MS && fake_now - FAKE_NOW <= 100U + TPM_TIMEOUT_B_MS + 20U);
	reset();
	model.request_error = EIO;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == EIO);
	CHECK(chip.state_saved == 0 && model.log_count == 0 && fake_now == FAKE_NOW);
	reset();
	model.receive_error = EMSGSIZE;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == EMSGSIZE);
	CHECK(chip.state_saved == 0);
	reset();
	model.send_error = ENXIO;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == ENXIO);
	CHECK(chip.state_saved == 0 && chip.condition == SECURITY_STATE_FAILED);

	/* S4: a chip that did not answer before is told nothing. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	chip.state_saved = 1;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == EIO);
	CHECK(chip.state_saved == 0 && model.requests == 0 && fake_now == FAKE_NOW);
	CHECK(chip.condition == SECURITY_STATE_STUCK);

	/* S5: nor is one that failed. */
	reset();
	chip.condition = SECURITY_STATE_FAILED;
	chip.state_saved = 1;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == ENXIO);
	CHECK(chip.state_saved == 0 && model.requests == 0 && fake_now == FAKE_NOW);

	/* S6: a deadline that is there or past sends nothing. */
	reset();
	chip.state_saved = 1;
	CHECK(suspend_chip(FAKE_NOW) == ETIMEDOUT);
	CHECK(chip.state_saved == 0 && model.requests == 0 && fake_now == FAKE_NOW);
	CHECK(chip.condition == SECURITY_STATE_READY);
	reset();
	CHECK(suspend_chip(FAKE_NOW - 1U) == ETIMEDOUT);
	CHECK(model.requests == 0);

	/* The stop of the system does not stop the sleep's own command. */
	reset();
	fake_stopping = EAGAIN;
	CHECK(suspend_chip(FAKE_NOW + 5000U) == 0);
	CHECK(chip.state_saved == 1 && sent_is(sent_shutdown_state, 1));
}

/* The wake's cases, one after another. */
static void
test_resume(void)
{
	static const uint32_t later[] = { TPM_RC_RETRY, TPM_RC_YIELDED, TPM_RC_TESTING };
	unsigned index;
	int lost;
	int saved;

	/* R1: the chip is still started, after either kind of Startup. */
	for (saved = 0; saved <= 1; saved++) {
		asleep(saved);
		CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
		CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
		CHECK(saved ? sent_is(sent_startup_state, 1) : sent_is(sent_startup_clear, 1));
		CHECK(model.seen_wait == TPM_WAIT_POWER && model.seen_deadline == FAKE_NOW + 3000U);
		CHECK(fake_now == FAKE_NOW);
	}

	/* R2: it lost its power and started: keys and sessions are gone. */
	for (saved = 0; saved <= 1; saved++) {
		asleep(saved);
		model_reset(1);
		CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
		CHECK(lost == 1 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
		CHECK(saved ? sent_is(sent_startup_state, 1) : sent_is(sent_startup_clear, 1));
		CHECK(model.started == 1 && fake_now == FAKE_NOW);
	}

	/* R3: what was saved is gone, so the chip is cleared. */
	asleep(1);
	model_reset(0);
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
	CHECK(lost == 1 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
	CHECK(sent_is(sent_state_then_clear, 2) && model.started == 1 && fake_now == FAKE_NOW);

	/* R3, and the Clear fails: its answer stands. */
	asleep(1);
	model_reset(0);
	model.clear_code = 0x101U;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ENXIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_FAILED);
	asleep(1);
	model_reset(0);
	model.clear_code = 0x08eU;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY);
	CHECK(sent_is(sent_state_then_clear, 2));

	/* VALUE after a Startup(CLEAR) is another code, and there is no second try. */
	asleep(0);
	model.started = 0;
	model.startup_code = 0x1c4U;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && sent_is(sent_startup_clear, 1));

	/* R4: the chip failed. */
	asleep(1);
	model.forced_cc = TPM_CC_STARTUP;
	model.forced_code = 0x101U;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ENXIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_FAILED && chip.state_saved == 0);
	CHECK(fake_condition == SECURITY_STATE_FAILED && fake_now == FAKE_NOW);

	/* R5: another code leaves the condition to the class. */
	asleep(1);
	model.forced_cc = TPM_CC_STARTUP;
	model.forced_code = 0x08eU;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
	CHECK(sent_is(sent_startup_state, 1) && fake_now == FAKE_NOW);

	/* R6: no answer, or an interface that fails. */
	asleep(1);
	model.request_error = ETIMEDOUT;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ETIMEDOUT);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
	asleep(1);
	model.send_error = EIO;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY);
	asleep(1);
	model.send_error = ENXIO;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ENXIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_FAILED);
	asleep(1);
	model.never_done = 1;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ETIMEDOUT);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY && model.cancels == 1);
	CHECK(fake_now - FAKE_NOW >= 3000U && fake_now - FAKE_NOW <= 3020U);

	/* R7: a chip that did not answer before may hold anything, so what it held counts as lost. */
	for (index = 0; index < 3U; index++) {
		asleep(1);
		chip.condition = SECURITY_STATE_STUCK;
		if (index == 1U)
			model_reset(1);
		if (index == 2U)
			model_reset(0);
		CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
		CHECK(lost == 1 && chip.condition == SECURITY_STATE_READY && chip.state_saved == 0);
		CHECK(fake_condition == SECURITY_STATE_READY && fake_now == FAKE_NOW);
		CHECK(index == 2U ? sent_is(sent_state_then_clear, 2) : sent_is(sent_startup_state, 1));
	}
	asleep(0);
	chip.condition = SECURITY_STATE_STUCK;
	model.send_error = EIO;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_STUCK);

	/* R8: a chip that failed is told nothing. */
	asleep(1);
	chip.condition = SECURITY_STATE_FAILED;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == ENXIO);
	CHECK(lost == 0 && chip.state_saved == 0 && model.requests == 0 && fake_now == FAKE_NOW);
	CHECK(chip.condition == SECURITY_STATE_FAILED);

	/* R9: "later" is asked again, whichever of the three it is. */
	for (index = 0; index < sizeof(later) / sizeof(later[0]); index++) {
		asleep(1);
		model_reset(1);
		model.retry_code = later[index];
		model.startup_retries = 3;
		CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
		CHECK(lost == 1 && model.startups == 4 && chip.condition == SECURITY_STATE_READY);
		CHECK(fake_now - FAKE_NOW < 100U);
	}

	/* R9: it says later forever and the last answer is taken after TPM_STARTUP_RETRY_MS. */
	asleep(1);
	model_reset(1);
	model.startup_retries = 0xffffffffU;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == EIO);
	CHECK(lost == 0 && chip.condition == SECURITY_STATE_READY);
	CHECK(fake_now - FAKE_NOW >= TPM_STARTUP_RETRY_MS && fake_now - FAKE_NOW < TPM_STARTUP_RETRY_MS + 20U);

	/* The stop of the system does not stop the wake's own command. */
	asleep(1);
	fake_stopping = EAGAIN;
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0);
	CHECK(sent_is(sent_startup_state, 1));
}

/* Two sleeps in a row, and the mark of the saved state used once. */
static void
test_sleep_twice(void)
{
	static const struct sent twice[] = {
		SENT_SHUTDOWN(TPM_SU_STATE), SENT_STARTUP(TPM_SU_STATE), SENT_SHUTDOWN(TPM_SU_STATE)
	};
	static const struct sent once_used[] = {
		SENT_SHUTDOWN(TPM_SU_STATE), SENT_STARTUP(TPM_SU_STATE), SENT_STARTUP(TPM_SU_CLEAR)
	};
	int lost;

	/* The chip kept its power. */
	reset();
	CHECK(suspend_chip(FAKE_NOW + 5000U) == 0);
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0 && lost == 0);
	CHECK(suspend_chip(FAKE_NOW + 5000U) == 0);
	CHECK(chip.state_saved == 1 && sent_is(twice, 3));

	/* A wake after a wake does not believe the old mark. */
	reset();
	CHECK(suspend_chip(FAKE_NOW + 5000U) == 0);
	model_reset(1);
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0 && lost == 1);
	CHECK(resume_chip(&lost, FAKE_NOW + 3000U) == 0 && lost == 0);
	CHECK(sent_is(once_used, 3));
}

/* The shutdown's cases. */
static void
test_shutdown(void)
{
	/* D1: the chip is told once; its answer is not looked at. */
	reset();
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(sent_is(sent_shutdown_clear, 1));
	CHECK(model.seen_wait == TPM_WAIT_POWER && model.seen_deadline == FAKE_NOW + 3000U);
	CHECK(fake_now == FAKE_NOW);
	reset();
	model.shutdown_code = 0x101U;
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(sent_is(sent_shutdown_clear, 1) && fake_now == FAKE_NOW);

	/* D1: a chip that answers neither does not hold the shutdown past the cancelling. */
	reset();
	model.never_done = 1;
	model.cancel_ignored = 1;
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(fake_now - FAKE_NOW >= 3000U && fake_now - FAKE_NOW <= 3000U + TPM_TIMEOUT_B_MS + 20U);
	CHECK(model.cancels == 1);

	/* D2: a chip that did not answer, or failed, is told nothing. */
	reset();
	chip.condition = SECURITY_STATE_STUCK;
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(model.requests == 0 && fake_now == FAKE_NOW);
	reset();
	chip.condition = SECURITY_STATE_FAILED;
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(model.requests == 0);

	/* D3: at the deadline or past it nothing is sent. */
	reset();
	tpm2_security_ops.shutdown(&chip, FAKE_NOW);
	CHECK(model.requests == 0 && fake_now == FAKE_NOW);
	reset();
	tpm2_security_ops.shutdown(&chip, FAKE_NOW - 1U);
	CHECK(model.requests == 0);

	/* A stop of the system and a fatal signal do not end the shutdown's command. */
	reset();
	fake_stopping = EAGAIN;
	fake_fatal = SIGNAL_FATAL_KILL;
	tpm2_security_ops.shutdown(&chip, FAKE_NOW + 3000U);
	CHECK(sent_is(sent_shutdown_clear, 1));
}

/* The sleep, the wake and the shutdown. */
static void
test_power(void)
{
	test_suspend();
	test_resume();
	test_sleep_twice();
	test_shutdown();
}

static void
test_pause(void)
{
	/* In the first moments it spins, and later it sleeps one unit. */
	reset();
	tpm_pause(FAKE_NOW);
	CHECK(fake_spins == 1 && fake_sleeps == 0);
	fake_now = FAKE_NOW + 5U;
	tpm_pause(FAKE_NOW);
	CHECK(fake_sleeps == 1 && fake_now == FAKE_NOW + 6U);
}

int
main(void)
{
	/* The node registers only when every operation is there. */
	CHECK(tpm2_security_ops.check == tpm2_check);
	CHECK(tpm2_security_ops.transmit != NULL && tpm2_security_ops.flush != NULL);
	CHECK(tpm2_security_ops.recover != NULL && tpm2_security_ops.suspend != NULL);
	CHECK(tpm2_security_ops.resume != NULL && tpm2_security_ops.shutdown != NULL);

	test_check_commands();
	test_check_form();
	test_code();
	test_command();
	test_start();
	test_flush();
	test_cancel();
	test_recover();
	test_power();
	test_pause();

	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
