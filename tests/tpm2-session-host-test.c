/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libsecurity's session with a chip
 * (userland/base/libsecurity/tpm2-session.c) and of the parent key that the
 * session is salted to (tpm2_parent_open() and tpm2_parent_close() in
 * tpm2-key.c).
 *
 * The chip is tests/tpm2-session-fake.py, started by this program and spoken
 * to over two pipes.  It computes every key, hash and HMAC with Python's own
 * hmac, hashlib and cryptography, from the formulas of the TPM 2.0 Library,
 * and checks each command's HMAC as a chip does.  The fixed hashes below were
 * made with Python's hashlib from the same formulas.
 *
 * Run by tests/tpm2-session-host-test.sh.  The argument is the chip's script.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The byte that memory nothing may write to holds. */
#define TEST_FILL	0xa5

/* The room of a reply. */
#define TEST_REPLY	512U

/* The handles the chip gives. */
#define CHIP_PARENT	0x80000001U
#define CHIP_SESSION	0x02000000U
#define CHIP_KEY	0x80000002U

/* How long a stage of the test has, in milliseconds. */
#define TEST_STAGE_MS	20000U

/* How many checks failed; the test's exit status. */
static int test_failures;

/* The pipes to the chip. */
static int chip_in;
static int chip_out;

/* The commands sent since the last count, as the device saw them. */
static unsigned sent_count;

static void test_check(int good, const char *what);
static uint64_t test_now_ms(void);
static void chip_start(const char *script);
static void chip_write(const void *bytes, size_t size);
static void chip_read(void *bytes, size_t size);
static size_t chip_frame(char kind, const void *payload, size_t size, uint8_t *answer, size_t capacity);
static void chip_mode(const char *mode);
static size_t chip_query(const char *name, uint8_t *answer, size_t capacity);
static uint32_t chip_number(const char *name);
static int chip_flushed(uint32_t handle);
static int test_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned timeout_ms);
static void test_device(struct tpm2_device *device);
static int test_open(struct tpm2_device *device, struct tpm2_parent *parent, struct tpm2_session *session);
static void test_call_fill(struct tpm2_call *call, uint32_t command, const struct tpm2_parent *parent, uint8_t *parameters, size_t size, uint8_t *reply);
static size_t test_parameters(uint8_t *parameters, size_t secret_size);
static void test_hashes(void);
static void test_parent(void);
static void test_session_open(void);
static void test_session_calls(void);
static void test_session_refused(void);
static void test_session_error(void);
static void test_retry(void);
static void test_short_x(void);
static void test_bounds(void);

/* Runs every case against the chip. */
int
main(int argc, char **argv)
{
	if (argc != 2) {
		printf("usage: tpm2-session-host-test FAKE.py\n");
		return 2;
	}

	/* A chip that died must not end the test without a word. */
	signal(SIGPIPE, SIG_IGN);
	chip_start(argv[1]);

	test_hashes();
	test_parent();
	test_session_open();
	test_session_calls();
	test_session_refused();
	test_session_error();
	test_retry();
	test_short_x();
	test_bounds();

	/* The chip ends when its input does. */
	close(chip_in);
	close(chip_out);
	wait(NULL);

	if (test_failures != 0) {
		printf("tpm2-session-host-test: %d failed\n", test_failures);
		return 1;
	}

	printf("tpm2-session-host-test: all passed\n");
	return 0;
}

/* Counts and names a failed check. */
static void
test_check(
	int good,
	const char *what)
{
	if (good)
		return;
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* The monotonic clock in milliseconds. */
static uint64_t
test_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Starts the chip with a pipe in each direction. */
static void
chip_start(
	const char *script)
{
	int to_chip[2];
	int from_chip[2];
	pid_t child;
	int made_to;
	int made_from;

	made_to = pipe(to_chip);
	made_from = pipe(from_chip);
	if (made_to != 0 || made_from != 0)
		exit(2);
	child = fork();
	if (child < 0)
		exit(2);
	if (child == 0) {
		dup2(to_chip[0], 0);
		dup2(from_chip[1], 1);
		close(to_chip[0]);
		close(to_chip[1]);
		close(from_chip[0]);
		close(from_chip[1]);
		execl("/usr/bin/python3", "python3", "-I", script, (char *)NULL);
		_exit(127);
	}
	close(to_chip[0]);
	close(from_chip[1]);
	chip_in = to_chip[1];
	chip_out = from_chip[0];
}

/* Writes all of a frame's bytes. */
static void
chip_write(
	const void *bytes,
	size_t size)
{
	const uint8_t *place;
	ssize_t written;

	place = bytes;
	while (size != 0U) {
		written = write(chip_in, place, size);
		if (written <= 0) {
			printf("the chip took no bytes\n");
			exit(2);
		}
		place += written;
		size -= (size_t)written;
	}
}

/* Reads all of the bytes asked for. */
static void
chip_read(
	void *bytes,
	size_t size)
{
	uint8_t *place;
	ssize_t got;

	place = bytes;
	while (size != 0U) {
		got = read(chip_out, place, size);
		if (got <= 0) {
			printf("the chip gave no answer\n");
			exit(2);
		}
		place += got;
		size -= (size_t)got;
	}
}

/* Sends one frame and takes its answer; gives the answer's size. */
static size_t
chip_frame(
	char kind,
	const void *payload,
	size_t size,
	uint8_t *answer,
	size_t capacity)
{
	uint8_t head[5];
	uint8_t length[4];
	size_t got;

	head[0] = (uint8_t)kind;
	head[1] = (uint8_t)(size >> 24);
	head[2] = (uint8_t)(size >> 16);
	head[3] = (uint8_t)(size >> 8);
	head[4] = (uint8_t)size;
	chip_write(head, sizeof(head));
	chip_write(payload, size);
	chip_read(length, sizeof(length));
	got = ((size_t)length[0] << 24) | ((size_t)length[1] << 16) | ((size_t)length[2] << 8) | (size_t)length[3];
	if (got > capacity) {
		printf("the chip's answer is too long\n");
		exit(2);
	}
	chip_read(answer, got);
	return got;
}

/* Tells the chip how to answer from now on. */
static void
chip_mode(
	const char *mode)
{
	uint8_t answer[4];

	chip_frame('F', mode, strlen(mode), answer, sizeof(answer));
	sent_count = 0U;
}

/* Asks the chip for a value. */
static size_t
chip_query(
	const char *name,
	uint8_t *answer,
	size_t capacity)
{
	return chip_frame('Q', name, strlen(name), answer, capacity);
}

/* Asks the chip for a number. */
static uint32_t
chip_number(
	const char *name)
{
	uint8_t answer[4];
	size_t size;

	size = chip_query(name, answer, sizeof(answer));
	if (size != 4U)
		exit(2);
	return ((uint32_t)answer[0] << 24) | ((uint32_t)answer[1] << 16) | ((uint32_t)answer[2] << 8) | answer[3];
}

/* Tells whether the chip was told to unload a handle. */
static int
chip_flushed(
	uint32_t handle)
{
	uint8_t answer[1024];
	size_t size;
	size_t index;
	uint32_t found;

	size = chip_query("flushed", answer, sizeof(answer));
	for (index = 0U; index + 4U <= size; index += 4U) {
		found = ((uint32_t)answer[index] << 24) | ((uint32_t)answer[index + 1U] << 16) |
		    ((uint32_t)answer[index + 2U] << 8) | answer[index + 3U];
		if (found == handle)
			return 1;
	}
	return 0;
}

/* The device's function: one command to the chip and its response back. */
static int
test_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	unsigned timeout_ms)
{
	uint8_t answer[TPM2_MESSAGE_MAX];
	size_t got;

	(void)context;
	test_check(timeout_ms != 0U, "transmit with no time left");
	sent_count++;
	got = chip_frame('T', command, size, answer, sizeof(answer));
	if (got > capacity)
		return EMSGSIZE;
	memcpy(response, answer, got);
	*response_size = got;
	return 0;
}

/* A device over the chip with time for a stage. */
static void
test_device(
	struct tpm2_device *device)
{
	device->transmit = test_transmit;
	device->context = NULL;
	device->max_command = TPM2_MESSAGE_MAX;
	device->max_response = TPM2_MESSAGE_MAX;
	device->deadline_ms = test_now_ms() + TEST_STAGE_MS;
}

/* A parent and a session on it, with the chip answering well; 1 when both opened. */
static int
test_open(
	struct tpm2_device *device,
	struct tpm2_parent *parent,
	struct tpm2_session *session)
{
	uint32_t code;
	int result;
	int error;

	test_device(device);
	chip_mode("ok");
	result = TPM2_RESULT_DEVICE;
	error = tpm2_parent_open(parent, device, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "a parent for a case");
	if (error != 0 || result != TPM2_RESULT_OK)
		return 0;
	code = 0xffffffffU;
	error = tpm2_session_open(session, device, parent, &code);
	test_check(error == 0 && code == 0U && session->open, "a session for a case");
	return error == 0 && code == 0U && session->open;
}

/* Parameters as a sized secret and two bytes behind it; gives their size. */
static size_t
test_parameters(
	uint8_t *parameters,
	size_t secret_size)
{
	size_t index;

	parameters[0] = (uint8_t)(secret_size >> 8);
	parameters[1] = (uint8_t)secret_size;
	for (index = 0U; index < secret_size; index++)
		parameters[2U + index] = (uint8_t)(0x30U + index);
	parameters[2U + secret_size] = 0x12U;
	parameters[3U + secret_size] = 0x34U;
	return secret_size + 4U;
}

/* A call under the parent, both ways encrypted, the session staying open. */
static void
test_call_fill(
	struct tpm2_call *call,
	uint32_t command,
	const struct tpm2_parent *parent,
	uint8_t *parameters,
	size_t size,
	uint8_t *reply)
{
	memset(call, 0, sizeof(*call));
	call->command = command;
	call->handle = parent->handle;
	call->name = parent->public_part.name;
	call->name_size = sizeof(parent->public_part.name);
	call->attributes = TPM2_SESSION_CONTINUE | TPM2_SESSION_DECRYPT | TPM2_SESSION_ENCRYPT;
	call->parameters = parameters;
	call->parameters_size = size;
	call->reply = reply;
	call->reply_capacity = TEST_REPLY;
}

/* The command's and the response's hashes against hashlib's. */
static void
test_hashes(void)
{
	static const uint8_t command_hash[32] = {
		0x5d, 0x0f, 0x49, 0xb5, 0x80, 0x18, 0x6f, 0xac, 0x04, 0x6a, 0x63, 0xa9, 0x36, 0x4b, 0x9b, 0xaa,
		0xdb, 0x6f, 0xc0, 0x5c, 0x01, 0xd9, 0xa8, 0x86, 0xf6, 0x90, 0x6e, 0xd1, 0xd5, 0x16, 0xe1, 0xb6
	};
	static const uint8_t response_hash[32] = {
		0x8a, 0xe5, 0x36, 0xd2, 0x19, 0x28, 0x14, 0x01, 0x70, 0x14, 0x21, 0xd9, 0xe4, 0xe6, 0x0d, 0x4d,
		0x95, 0x0c, 0x23, 0x01, 0x4f, 0xcf, 0xbe, 0x7f, 0x63, 0xa1, 0x9e, 0x19, 0xfe, 0xbe, 0xbb, 0xf9
	};
	static const uint8_t no_parameters[32] = {
		0x30, 0xfd, 0xb6, 0xbe, 0xbb, 0x2c, 0x2a, 0xb2, 0xdd, 0x54, 0xf6, 0xac, 0x0b, 0x22, 0xb5, 0x48,
		0xf3, 0x8a, 0xec, 0xda, 0xfb, 0xa5, 0x72, 0xe3, 0xda, 0x14, 0xb6, 0x10, 0xbe, 0xab, 0xdf, 0x47
	};
	uint8_t name[TPM2_NAME_SIZE];
	uint8_t parameters[20];
	uint8_t hash[32];
	size_t index;
	int error;

	name[0] = 0x00U;
	name[1] = 0x0bU;
	for (index = 0U; index < 32U; index++)
		name[2U + index] = (uint8_t)index;
	for (index = 0U; index < sizeof(parameters); index++)
		parameters[index] = (uint8_t)(0x40U + index);

	error = tpm2_command_hash(TPM2_CC_SIGN, name, sizeof(name), parameters, sizeof(parameters), hash);
	test_check(error == 0 && memcmp(hash, command_hash, 32U) == 0, "command hash");
	error = tpm2_response_hash(0U, TPM2_CC_LOAD, parameters, sizeof(parameters), hash);
	test_check(error == 0 && memcmp(hash, response_hash, 32U) == 0, "response hash");
	error = tpm2_response_hash(0x9a2U, TPM2_CC_SIGN, NULL, 0U, hash);
	test_check(error == 0 && memcmp(hash, no_parameters, 32U) == 0, "response hash without parameters");
}

/* The parent key: made, refused, unprintable, unloaded. */
static void
test_parent(void)
{
	static const struct {
		const char *mode;
		int result;
	} refusals[] = { { "owned-auth", TPM2_RESULT_OWNED }, { "hierarchy", TPM2_RESULT_OWNED } };
	struct tpm2_device device;
	struct tpm2_parent parent;
	uint8_t value[128];
	size_t index;
	size_t size;
	int result;
	int error;

	test_device(&device);
	chip_mode("ok");
	memset(&parent, 0, sizeof(parent));
	result = -1;
	error = tpm2_parent_open(&parent, &device, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "parent open");
	test_check(parent.handle == CHIP_PARENT, "parent handle");
	size = chip_query("x", value, sizeof(value));
	test_check(size == 32U && memcmp(parent.public_part.x, value, 32U) == 0, "parent x");
	size = chip_query("y", value, sizeof(value));
	test_check(size == 32U && memcmp(parent.public_part.y, value, 32U) == 0, "parent y");
	size = chip_query("name", value, sizeof(value));
	test_check(size == TPM2_NAME_SIZE && memcmp(parent.public_part.name, value, size) == 0, "parent name");
	tpm2_parent_close(&parent, &device);
	test_check(parent.handle == 0U && chip_flushed(CHIP_PARENT), "parent close unloads it");

	/* A second close sends nothing. */
	sent_count = 0U;
	tpm2_parent_close(&parent, &device);
	test_check(sent_count == 0U, "parent closed twice");

	/* Another system holds the owner. */
	for (index = 0U; index < 2U; index++) {
		test_device(&device);
		chip_mode(refusals[index].mode);
		result = -1;
		error = tpm2_parent_open(&parent, &device, &result);
		test_check(error == 0 && result == refusals[index].result, refusals[index].mode);
		test_check(parent.handle == 0U, "refused parent is not loaded");
	}

	/* A public part that is not the template's, and one cut off. */
	test_device(&device);
	chip_mode("bad-public");
	error = tpm2_parent_open(&parent, &device, &result);
	test_check(error == EBADMSG && parent.handle == 0U, "parent with other attributes");
	test_check(chip_flushed(CHIP_PARENT), "parent with other attributes is unloaded");
	test_device(&device);
	chip_mode("cut");
	error = tpm2_parent_open(&parent, &device, &result);
	test_check(error == EBADMSG && parent.handle == 0U, "parent answer cut off");
}

/* The session: opened with the chip's key, refused, unloaded and wiped. */
static void
test_session_open(void)
{
	int opened;
	static const char *const bad[] = { "open-short-nonce", "open-extra", "open-cut" };
	struct tpm2_session session;
	struct tpm2_session wiped;
	struct tpm2_parent parent;
	struct tpm2_device device;
	uint8_t value[64];
	uint32_t code;
	size_t size;
	size_t index;
	int error;

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	test_check(session.handle == CHIP_SESSION, "session handle");
	size = chip_query("session-key", value, sizeof(value));
	test_check(size == 32U && memcmp(session.session_key, value, 32U) == 0, "session key");
	test_check(memcmp(session.nonce_caller, session.nonce_chip, 32U) != 0, "two nonces");

	tpm2_session_close(&session, &device);
	memset(&wiped, 0, sizeof(wiped));
	test_check(chip_flushed(CHIP_SESSION), "session close unloads it");
	test_check(memcmp(&session, &wiped, sizeof(wiped)) == 0, "session close wipes it");
	sent_count = 0U;
	tpm2_session_close(&session, &device);
	test_check(sent_count == 0U, "session closed twice");

	/* The chip refuses: the code, and no session. */
	chip_mode("open-error");
	code = 0U;
	error = tpm2_session_open(&session, &device, &parent, &code);
	test_check(error == 0 && code == 0x4d6U && !session.open, "session refused by the chip");

	/* A response of another form. */
	for (index = 0U; index < sizeof(bad) / sizeof(bad[0]); index++) {
		chip_mode(bad[index]);
		error = tpm2_session_open(&session, &device, &parent, &code);
		test_check(error == EBADMSG && !session.open, bad[index]);
	}
	tpm2_parent_close(&parent, &device);
}

/* Create, Load and Sign in one session, checked by the chip and by the answers. */
static void
test_session_calls(void)
{
	int opened;
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t plain[128];
	uint8_t reply[TEST_REPLY];
	uint8_t expected[TEST_REPLY];
	uint8_t auth[32];
	uint8_t key_name[64];
	uint8_t nonce_before[32];
	uint32_t commands[2] = { TPM2_CC_CREATE, TPM2_CC_LOAD };
	size_t size;
	size_t expected_size;
	size_t index;
	int error;

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;

	/* The two commands under the parent, the session going on. */
	for (index = 0U; index < 2U; index++) {
		size = test_parameters(parameters, 40U);
		memcpy(plain, parameters, size);
		memset(reply, TEST_FILL, sizeof(reply));
		memcpy(nonce_before, session.nonce_chip, 32U);
		test_call_fill(&call, commands[index], &parent, parameters, size, reply);
		error = tpm2_session_call(&session, &device, &call);
		test_check(error == 0 && call.code == 0U, "call under the parent");
		test_check(memcmp(parameters + 2U, plain + 2U, 40U) != 0, "the first parameter is encrypted in place");
		test_check(memcmp(parameters + 42U, plain + 42U, 2U) == 0, "what follows is not");
		expected_size = chip_query("plain", expected, sizeof(expected));
		test_check(expected_size == size && memcmp(expected, plain, size) == 0, "the chip decrypts it");
		expected_size = chip_query("reply", expected, sizeof(expected));
		test_check(call.reply_size == expected_size && memcmp(reply, expected, expected_size) == 0, "reply decrypted");
		test_check(reply[call.reply_size] == TEST_FILL, "nothing past the reply");
		test_check(call.reply_handle == (commands[index] == TPM2_CC_LOAD ? CHIP_KEY : 0U), "reply handle");
		test_check(session.open, "session stays open");
		test_check(memcmp(nonce_before, session.nonce_chip, 32U) != 0, "the chip's nonce moved on");
	}
	test_check(chip_number("new-nonces") == 1U, "a new nonce for every command");

	/* Sign: the key's authValue, its trailing zeros off, and the session ends. */
	for (index = 0U; index < 32U; index++)
		auth[index] = index < 28U ? (uint8_t)(index + 1U) : 0U;
	chip_frame('A', auth, sizeof(auth), expected, sizeof(expected));
	test_check(chip_query("key-name", key_name, sizeof(key_name)) == TPM2_NAME_SIZE, "the key's name");
	size = test_parameters(parameters, 32U);
	memcpy(plain, parameters, size);
	test_call_fill(&call, TPM2_CC_SIGN, &parent, parameters, size, reply);
	call.handle = CHIP_KEY;
	call.name = key_name;
	call.auth = auth;
	call.auth_size = sizeof(auth);
	call.attributes = TPM2_SESSION_DECRYPT;
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == 0 && call.code == 0U, "sign");
	expected_size = chip_query("plain", expected, sizeof(expected));
	test_check(expected_size == size && memcmp(expected, plain, size) == 0, "the chip decrypts the digest");
	expected_size = chip_query("reply", expected, sizeof(expected));
	test_check(call.reply_size == expected_size && memcmp(reply, expected, expected_size) == 0, "signature as sent");
	test_check(!session.open, "the session ended with the command");

	sent_count = 0U;
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == EINVAL && sent_count == 0U, "a call on a closed session");
	tpm2_parent_close(&parent, &device);
}

/* A response that was changed or cut is refused and gives nothing out. */
static void
test_session_refused(void)
{
	int opened;
	static const char *const modes[] = {
		"hmac-bit", "param-bit", "attr-bit", "nonce", "old-nonce", "short-nonce", "extra",
		"long-parameters", "no-session-tag", "cut", "size-short", "header-only"
	};
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t reply[TEST_REPLY];
	uint8_t untouched[TEST_REPLY];
	uint8_t nonce_before[32];
	size_t size;
	size_t index;
	int error;

	memset(untouched, TEST_FILL, sizeof(untouched));
	for (index = 0U; index < sizeof(modes) / sizeof(modes[0]); index++) {
		opened = test_open(&device, &parent, &session);
		if (!opened)
			return;
		chip_mode(modes[index]);
		memcpy(nonce_before, session.nonce_chip, 32U);
		memset(reply, TEST_FILL, sizeof(reply));
		size = test_parameters(parameters, 40U);
		test_call_fill(&call, TPM2_CC_LOAD, &parent, parameters, size, reply);
		error = tpm2_session_call(&session, &device, &call);
		test_check(error == EBADMSG, modes[index]);
		test_check(memcmp(reply, untouched, sizeof(reply)) == 0, "nothing of a refused response");
		test_check(call.reply_size == 0U && call.reply_handle == 0U, "no size and no handle of a refused response");
		test_check(memcmp(nonce_before, session.nonce_chip, 32U) == 0, "a refused nonce is not kept");
		tpm2_session_close(&session, &device);
		tpm2_parent_close(&parent, &device);
	}
}

/* An error answer has no HMAC: the code is given and the session stays. */
static void
test_session_error(void)
{
	int opened;
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t reply[TEST_REPLY];
	uint8_t untouched[TEST_REPLY];
	size_t size;
	int error;

	memset(untouched, TEST_FILL, sizeof(untouched));
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	chip_mode("error");
	memset(reply, TEST_FILL, sizeof(reply));
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == 0 && call.code == 0x9a2U, "error code given");
	test_check(memcmp(reply, untouched, sizeof(reply)) == 0 && call.reply_size == 0U, "no reply with an error");
	test_check(session.open, "session stays after an error");

	/* The same session works for the next command. */
	chip_mode("ok");
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == 0 && call.code == 0U, "the session after an error");

	chip_mode("error-extra");
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == 0 && call.code == 0x101U, "error code of a longer answer");
	tpm2_session_close(&session, &device);
	tpm2_parent_close(&parent, &device);
}

/* The chip asks for the command again; the time runs out. */
static void
test_retry(void)
{
	int opened;
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t reply[TEST_REPLY];
	uint64_t start;
	uint64_t taken;
	size_t size;
	int error;

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	chip_mode("retry-once");
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	start = test_now_ms();
	error = tpm2_session_call(&session, &device, &call);
	taken = test_now_ms() - start;
	test_check(error == 0 && call.code == 0U, "call after one retry");
	test_check(sent_count == 2U && chip_number("same-commands") == 1U, "the same bytes sent again");
	test_check(taken >= TPM2_RETRY_MS, "a wait before the retry");

	chip_mode("retry-always");
	device.deadline_ms = test_now_ms() + 250U;
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	start = test_now_ms();
	error = tpm2_session_call(&session, &device, &call);
	taken = test_now_ms() - start;
	test_check(error == 0 && call.code == 0x922U, "the last answer when the time is over");
	test_check(sent_count >= 2U && sent_count <= 6U, "retries within the time");
	test_check(taken <= 400U, "no wait past the deadline");

	chip_mode("ok");
	device.deadline_ms = test_now_ms();
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == ETIMEDOUT && sent_count == 0U, "nothing sent after the deadline");

	test_device(&device);
	tpm2_session_close(&session, &device);
	tpm2_parent_close(&parent, &device);
}

/* A parent whose x the chip sends in 31 bytes. */
static void
test_short_x(void)
{
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t reply[TEST_REPLY];
	uint8_t name[64];
	uint32_t code;
	size_t size;
	int result;
	int error;

	test_device(&device);
	chip_mode("short-x");
	result = -1;
	error = tpm2_parent_open(&parent, &device, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "parent with a short x");
	test_check(parent.public_part.x[0] == 0U, "x filled on the left");
	size = chip_query("name", name, sizeof(name));
	test_check(memcmp(parent.public_part.name, name, size) == 0, "name over the bytes as sent");
	error = tpm2_session_open(&session, &device, &parent, &code);
	test_check(error == 0 && code == 0U && session.open, "session with a short x");
	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == 0 && call.code == 0U, "call with a short x");
	tpm2_session_close(&session, &device);
	tpm2_parent_close(&parent, &device);
}

/* What is refused before anything is sent, and a reply that does not fit. */
static void
test_bounds(void)
{
	int opened;
	struct tpm2_session session;
	struct tpm2_parent parent;
	struct tpm2_device device;
	struct tpm2_call call;
	uint8_t parameters[128];
	uint8_t reply[TEST_REPLY];
	uint8_t auth[TPM2_AUTH_MAX + 1U];
	size_t size;
	int error;

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;

	/* The first parameter says more than there is. */
	chip_mode("ok");
	size = test_parameters(parameters, 40U);
	parameters[1] = 100U;
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == EINVAL && sent_count == 0U, "a first parameter longer than the parameters");

	size = test_parameters(parameters, 40U);
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, 1U, reply);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == EINVAL && sent_count == 0U, "parameters shorter than a size");

	memset(auth, 1, sizeof(auth));
	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	call.auth = auth;
	call.auth_size = sizeof(auth);
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == EINVAL && sent_count == 0U, "an authValue too long");

	test_call_fill(&call, TPM2_CC_CREATE, &parent, parameters, size, reply);
	call.reply_capacity = 8U;
	error = tpm2_session_call(&session, &device, &call);
	test_check(error == EMSGSIZE && call.reply_size == 0U, "a reply that does not fit");

	tpm2_session_close(&session, &device);
	tpm2_parent_close(&parent, &device);
}
