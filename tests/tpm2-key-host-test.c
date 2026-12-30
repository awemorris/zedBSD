/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libsecurity's keys (userland/base/libsecurity/tpm2-key.c):
 * the chip's count of wrong tries and its limits, and the signing key made,
 * loaded and used under the parent through a session.
 *
 * The chip is tests/tpm2-session-fake.py with its real keys, started by this
 * program and spoken to over two pipes.  It computes every key and HMAC with
 * Python's own hmac, hashlib and cryptography, from the formulas of the TPM
 * 2.0 Library, counts wrong secrets, and checks each signature itself.  The
 * expected limits below are computed by hand from the rules in tpm2.h.
 *
 * Run by tests/tpm2-key-host-test.sh.  The argument is the chip's script.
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

/* The handle the chip gives the signing key. */
#define CHIP_KEY	0x80000002U

/* How long a stage of the test has, in milliseconds. */
#define TEST_STAGE_MS	20000U

/* A secret that opens a key, as long as a key's secret is. */
#define TEST_AUTH_SIZE	32U

/* A key made once and used by the cases. */
struct test_key {
	struct tpm2_public public_part;
	struct tpm2_private private_part;
	uint8_t auth[TEST_AUTH_SIZE];
};

/* How many checks failed; the test's exit status. */
static int test_failures;

/* The pipes to the chip. */
static int chip_in;
static int chip_out;

/* The commands sent since the last mode, as the device saw them. */
static unsigned sent_count;

/* An errno the device gives for TPM2_Sign instead of sending it; 0 sends. */
static int sign_fails;

static void test_check(int good, const char *what);
static uint64_t test_now_ms(void);
static void chip_start(const char *script);
static void chip_write(const void *bytes, size_t size);
static void chip_read(void *bytes, size_t size);
static size_t chip_frame(char kind, const void *payload, size_t size, uint8_t *answer, size_t capacity);
static void chip_mode(const char *mode);
static size_t chip_query(const char *name, uint8_t *answer, size_t capacity);
static uint32_t chip_number(const char *name);
static void chip_limits(uint32_t tries, uint32_t max, uint32_t interval, uint32_t permanent, uint32_t startup);
static int chip_verifies(const uint8_t *hash, const struct tpm2_signature *signature);
static void put_u32(uint8_t *bytes, uint32_t value);
static uint32_t get_u32(const uint8_t *bytes);
static int test_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned timeout_ms);
static void test_device(struct tpm2_device *device);
static int test_open(struct tpm2_device *device, struct tpm2_parent *parent, struct tpm2_session *session);
static void test_close(struct tpm2_device *device, struct tpm2_parent *parent, struct tpm2_session *session);
static int test_wiped(const struct tpm2_session *session);
static int test_make(struct test_key *key, unsigned seed);
static void test_hash(uint8_t *hash, unsigned seed);
static void test_limits(void);
static void test_lockout_read(void);
static void test_enrolment(struct test_key *key);
static void test_sign_in(const struct test_key *key);
static void test_wrong_secret(const struct test_key *key);
static void test_sign_unsure(const struct test_key *key);
static void test_create_refused(void);
static void test_load_refused(const struct test_key *key);
static void test_arguments(const struct test_key *key);

/* Runs every case against the chip. */
int
main(int argc, char **argv)
{
	struct test_key key;
	uint8_t empty[4];
	int made;

	if (argc != 2) {
		printf("usage: tpm2-key-host-test FAKE.py\n");
		return 2;
	}

	/* A chip that died must not end the test without a word. */
	signal(SIGPIPE, SIG_IGN);
	chip_start(argv[1]);
	chip_frame('K', NULL, 0U, empty, sizeof(empty));

	test_limits();
	test_lockout_read();

	/* The other cases use a key, so they need the enrolment first. */
	made = test_make(&key, 1U);
	if (made) {
		test_enrolment(&key);
		test_sign_in(&key);
		test_wrong_secret(&key);
		test_sign_unsure(&key);
		test_load_refused(&key);
		test_arguments(&key);
	}
	test_create_refused();

	/* The chip ends when its input does. */
	close(chip_in);
	close(chip_out);
	wait(NULL);

	if (test_failures != 0) {
		printf("tpm2-key-host-test: %d failed\n", test_failures);
		return 1;
	}

	printf("tpm2-key-host-test: all passed\n");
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
	put_u32(head + 1, (uint32_t)size);
	chip_write(head, sizeof(head));
	if (size != 0U)
		chip_write(payload, size);
	chip_read(length, sizeof(length));
	got = get_u32(length);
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
	return get_u32(answer);
}

/* Sets the chip's count of tries and its settings. */
static void
chip_limits(
	uint32_t tries,
	uint32_t max,
	uint32_t interval,
	uint32_t permanent,
	uint32_t startup)
{
	uint8_t payload[20];
	uint8_t answer[4];

	put_u32(payload, tries);
	put_u32(payload + 4, max);
	put_u32(payload + 8, interval);
	put_u32(payload + 12, permanent);
	put_u32(payload + 16, startup);
	chip_frame('L', payload, sizeof(payload), answer, sizeof(answer));
}

/* Tells whether the chip's own check takes a signature of the last key it made. */
static int
chip_verifies(
	const uint8_t *hash,
	const struct tpm2_signature *signature)
{
	uint8_t payload[96];
	uint8_t answer[4];
	size_t size;

	memcpy(payload, hash, 32U);
	memcpy(payload + 32, signature->r, 32U);
	memcpy(payload + 64, signature->s, 32U);
	size = chip_frame('V', payload, sizeof(payload), answer, sizeof(answer));
	return size == 1U && answer[0] == 1U;
}

/* Writes a number in 4 bytes, the highest first. */
static void
put_u32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

/* Reads a number of 4 bytes, the highest first. */
static uint32_t
get_u32(
	const uint8_t *bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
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
	if (sign_fails != 0 && get_u32(command + 6) == TPM2_CC_SIGN)
		return sign_fails;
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
	sign_fails = 0;
	chip_mode("ok");
	result = TPM2_RESULT_DEVICE;
	error = tpm2_parent_open(parent, device, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "a parent for a case");
	if (error != 0 || result != TPM2_RESULT_OK)
		return 0;
	code = 0xffffffffU;
	error = tpm2_session_open(session, device, parent, &code);
	test_check(error == 0 && code == 0U && session->open, "a session for a case");
	sent_count = 0U;
	return error == 0 && code == 0U && session->open;
}

/* Unloads what a case opened, with the chip answering well. */
static void
test_close(
	struct tpm2_device *device,
	struct tpm2_parent *parent,
	struct tpm2_session *session)
{
	test_device(device);
	sign_fails = 0;
	chip_mode("ok");
	tpm2_session_close(session, device);
	tpm2_handle_close(device, CHIP_KEY);
	tpm2_parent_close(parent, device);
}

/* Tells whether a session holds nothing any more. */
static int
test_wiped(
	const struct tpm2_session *session)
{
	struct tpm2_session empty;
	int different;

	memset(&empty, 0, sizeof(empty));
	different = memcmp(session, &empty, sizeof(empty));
	return different == 0;
}

/* Makes a key whose secret ends in zeros, as a chip trims them; 1 when made. */
static int
test_make(
	struct test_key *key,
	unsigned seed)
{
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	unsigned index;
	int result;
	int error;
	int opened;

	memset(key, 0, sizeof(*key));
	for (index = 0U; index < TEST_AUTH_SIZE - 2U; index++)
		key->auth[index] = (uint8_t)(seed * 7U + index + 1U);

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return 0;
	result = -1;
	error = tpm2_key_create(&session, &device, &parent, key->auth, sizeof(key->auth), &key->public_part, &key->private_part, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "a key is made");
	test_check(session.open, "the session stays open after a create");
	test_close(&device, &parent, &session);
	return error == 0 && result == TPM2_RESULT_OK;
}

/* A hash that differs with the seed. */
static void
test_hash(
	uint8_t *hash,
	unsigned seed)
{
	unsigned index;

	for (index = 0U; index < 32U; index++)
		hash[index] = (uint8_t)(seed * 13U + index);
}

/* The rules of the limits, by hand: the reserve is the smaller of 8 and max / 3. */
static void
test_limits(void)
{
	static const struct {
		uint32_t tries;
		uint32_t max;
		uint32_t interval;
		int fit;
		uint32_t left;
	} cases[] = {
		/* The measured X9: 32 - 8 = 24 tries. */
		{ 0U, 32U, 7200U, 1, 24U },
		{ 23U, 32U, 7200U, 1, 1U },
		{ 24U, 32U, 7200U, 1, 0U },
		{ 32U, 32U, 7200U, 1, 0U },
		{ 40U, 32U, 7200U, 1, 0U },
		/* A chip that never forgets or never counts, and one that forgets too slowly. */
		{ 0U, 32U, 0U, 0, 24U },
		{ 0U, 32U, 86400U, 1, 24U },
		{ 0U, 32U, 86401U, 0, 24U },
		/* (10000 - 32) x 61 = 608048 is a week or more, x 60 = 598080 is not. */
		{ 0U, 32U, 61U, 1, 24U },
		{ 0U, 32U, 60U, 0, 24U },
		/* (10000 - 9900) x 6048 = 604800 exactly. */
		{ 0U, 9900U, 6048U, 1, 9892U },
		{ 0U, 9900U, 6047U, 0, 9892U },
		{ 0U, 9999U, 86400U, 0, 9991U },
		{ 0U, 10000U, 86400U, 0, 9992U },
		{ 0U, 0xffffffffU, 7200U, 0, 0xfffffff7U },
		/* max - reserve: 7 - 2 = 5, 6 - 2 = 4, 10 - 3 = 7. */
		{ 0U, 7U, 7200U, 1, 5U },
		{ 0U, 6U, 7200U, 0, 4U },
		{ 0U, 10U, 7200U, 1, 7U },
		{ 0U, 2U, 7200U, 0, 2U },
		{ 0U, 0U, 7200U, 0, 0U },
		{ 5U, 2U, 7200U, 0, 0U }
	};
	struct tpm2_lockout lockout;
	char what[96];
	uint32_t left;
	size_t index;
	int fit;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&lockout, 0, sizeof(lockout));
		lockout.tries = cases[index].tries;
		lockout.max = cases[index].max;
		lockout.interval = cases[index].interval;
		fit = tpm2_lockout_fit(&lockout);
		left = tpm2_lockout_left(&lockout);
		snprintf(what, sizeof(what), "fit of case %zu (got %d)", index, fit);
		test_check(fit == cases[index].fit, what);
		snprintf(what, sizeof(what), "left of case %zu (got %u)", index, (unsigned)left);
		test_check(left == cases[index].left, what);
	}
}

/* The chip's count and settings, read without counting anything. */
static void
test_lockout_read(void)
{
	static const char *const bad[] = { "cap-tag", "cap-short", "cap-other", "cap-extra", "cap-capability" };
	struct tpm2_device device;
	struct tpm2_lockout lockout;
	uint8_t codes[256];
	size_t size;
	size_t index;
	int error;

	/* The X9's attributes: the lockout's authorization set, the owner's not. */
	test_device(&device);
	chip_limits(3U, 32U, 7200U, 0x404U, 0x8000000fU);
	chip_mode("ok");
	memset(&lockout, 0xff, sizeof(lockout));
	error = tpm2_lockout_read(&device, &lockout);
	test_check(error == 0, "lockout read");
	test_check(lockout.tries == 3U && lockout.max == 32U && lockout.interval == 7200U, "count, max and interval");
	test_check(lockout.owner_auth == 0 && lockout.lockout_auth == 1 && lockout.owner_enabled == 1, "attributes");

	chip_limits(0U, 10U, 600U, 0x001U, 0x8000000dU);
	error = tpm2_lockout_read(&device, &lockout);
	test_check(error == 0 && lockout.max == 10U && lockout.interval == 600U, "other limits");
	test_check(lockout.owner_auth == 1 && lockout.lockout_auth == 0 && lockout.owner_enabled == 0, "other attributes");

	/* Only GetCapability went to the chip, so nothing was counted. */
	size = chip_query("codes", codes, sizeof(codes));
	for (index = 0U; index + 4U <= size; index += 4U)
		test_check(get_u32(codes + index) == TPM2_CC_GET_CAPABILITY, "only GetCapability");

	chip_mode("cap-error");
	error = tpm2_lockout_read(&device, &lockout);
	test_check(error != 0, "a refused read is an error");
	for (index = 0U; index < sizeof(bad) / sizeof(bad[0]); index++) {
		chip_mode(bad[index]);
		error = tpm2_lockout_read(&device, &lockout);
		test_check(error == EBADMSG, bad[index]);
	}
	chip_limits(0U, 32U, 7200U, 0x404U, 0x8000000fU);
}

/* The enrolment's commands: the key loaded and signing, and the chip left as it was. */
static void
test_enrolment(
	struct test_key *key)
{
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_signature signature;
	uint8_t codes[512];
	uint8_t attributes[64];
	uint8_t hash[32];
	uint32_t permanent;
	uint32_t handle;
	uint32_t code;
	size_t size;
	size_t index;
	int result;
	int error;
	int opened;
	int verified;

	permanent = chip_number("permanent");
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	handle = 0U;
	result = -1;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &key->private_part, &handle, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK && handle == CHIP_KEY, "load");
	test_check(session.open, "the session stays open after a load");

	test_hash(hash, 1U);
	result = -1;
	memset(&signature, 0, sizeof(signature));
	error = tpm2_key_sign(&session, &device, &key->public_part, handle, key->auth, sizeof(key->auth), hash, &signature, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "sign");
	verified = chip_verifies(hash, &signature);
	test_check(verified, "the signature holds for the chip's key");
	error = tpm2_signature_check(&key->public_part, hash, &signature);
	test_check(error == 0, "the signature holds for the public part");
	test_check(test_wiped(&session), "sign closes and wipes the session");

	tpm2_handle_close(&device, handle);
	tpm2_parent_close(&parent, &device);
	test_check(chip_number("loaded") == 0U, "nothing stays loaded");
	test_check(chip_number("tries") == 0U, "a right secret is not counted");
	test_check(chip_number("permanent") == permanent, "no setting changed");

	/* Create, Load: the session goes on and hides both ways; Sign hides the command only. */
	size = chip_query("attributes", attributes, sizeof(attributes));
	test_check(size == 3U * 8U, "three commands under the session");
	for (index = 0U; index + 8U <= size; index += 8U) {
		code = get_u32(attributes + index);
		if (code == TPM2_CC_SIGN)
			test_check(get_u32(attributes + index + 4U) == 0x20U, "sign's attributes");
		else
			test_check(get_u32(attributes + index + 4U) == 0x61U, "create's and load's attributes");
	}

	/* The seven commands the kernel lets through and nothing else. */
	size = chip_query("codes", codes, sizeof(codes));
	for (index = 0U; index + 4U <= size; index += 4U) {
		code = get_u32(codes + index);
		test_check(code == TPM2_CC_CREATE_PRIMARY || code == TPM2_CC_START_AUTH_SESSION || code == TPM2_CC_CREATE ||
		    code == TPM2_CC_LOAD || code == TPM2_CC_SIGN || code == TPM2_CC_FLUSH_CONTEXT ||
		    code == TPM2_CC_GET_CAPABILITY, "a command of the list");
	}
}

/* A sign-in: the stored parts loaded again, and the chip asked for its limits first. */
static void
test_sign_in(
	const struct test_key *key)
{
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_signature signature;
	struct tpm2_lockout lockout;
	struct tpm2_public stored_public;
	uint8_t hash[32];
	uint32_t handle;
	uint32_t left;
	int result;
	int error;
	int fit;
	int verified;
	int opened;

	test_device(&device);
	chip_mode("ok");
	error = tpm2_lockout_read(&device, &lockout);
	fit = tpm2_lockout_fit(&lockout);
	left = tpm2_lockout_left(&lockout);
	test_check(error == 0 && fit == 1 && left == 24U, "the chip's limits");

	/* The public part read back from its bytes, as from /etc/passkey. */
	error = tpm2_public_read(key->public_part.bytes, key->public_part.size, TPM2_TEMPLATE_KEY, &stored_public);
	test_check(error == 0, "the public part reads back");

	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	error = tpm2_key_load(&session, &device, &parent, &stored_public, &key->private_part, &handle, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "load of a stored key");
	test_hash(hash, 2U);
	error = tpm2_key_sign(&session, &device, &stored_public, handle, key->auth, sizeof(key->auth), hash, &signature, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "sign with a stored key");
	verified = chip_verifies(hash, &signature);
	test_check(verified, "the stored key's signature holds");
	test_close(&device, &parent, &session);
}

/* A wrong secret is WRONG and counted once; at the chip's limit it is unsure. */
static void
test_wrong_secret(
	const struct test_key *key)
{
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_signature signature;
	struct tpm2_signature untouched;
	struct tpm2_lockout lockout;
	uint8_t wrong[TEST_AUTH_SIZE];
	uint8_t hash[32];
	uint32_t handle;
	uint32_t left;
	int result;
	int error;
	int opened;

	memcpy(wrong, key->auth, sizeof(wrong));
	wrong[0] ^= 1U;
	test_hash(hash, 3U);
	memset(&untouched, 0x5a, sizeof(untouched));

	/* 23 wrong tries of the X9's 32: one is left. */
	chip_limits(23U, 32U, 7200U, 0x404U, 0x8000000fU);
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &key->private_part, &handle, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "load before a wrong secret");
	memcpy(&signature, &untouched, sizeof(signature));
	result = -1;
	error = tpm2_key_sign(&session, &device, &key->public_part, handle, wrong, sizeof(wrong), hash, &signature, &result);
	test_check(error == 0 && result == TPM2_RESULT_WRONG, "a wrong secret");
	test_check(memcmp(&signature, &untouched, sizeof(signature)) == 0, "no signature for a wrong secret");
	test_check(test_wiped(&session), "a wrong secret ends the session");
	test_check(chip_number("tries") == 24U, "counted once");
	error = tpm2_lockout_read(&device, &lockout);
	left = tpm2_lockout_left(&lockout);
	test_check(error == 0 && left == 0U, "zedBSD stops with the reserve of 8 left");
	test_close(&device, &parent, &session);

	/* At the chip's own limit its refusal cannot be told from a forged one. */
	chip_limits(32U, 32U, 7200U, 0x404U, 0x8000000fU);
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &key->private_part, &handle, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "load while the chip is locked");
	result = -1;
	error = tpm2_key_sign(&session, &device, &key->public_part, handle, key->auth, sizeof(key->auth), hash, &signature, &result);
	test_check(error == 0 && result == TPM2_RESULT_UNSURE, "a locked chip at sign is unsure");
	test_close(&device, &parent, &session);
	chip_limits(0U, 32U, 7200U, 0x404U, 0x8000000fU);
}

/* Whatever goes wrong after the command left is unsure, never an error of the device. */
static void
test_sign_unsure(
	const struct test_key *key)
{
	static const struct {
		const char *mode;
		int device_error;
		int result;
	} cases[] = {
		{ "failure", 0, TPM2_RESULT_UNSURE },
		{ "lockout", 0, TPM2_RESULT_UNSURE },
		{ "binding", 0, TPM2_RESULT_UNSURE },
		{ "unfit", 0, TPM2_RESULT_UNSURE },
		{ "error", 0, TPM2_RESULT_WRONG },
		{ "retry-once", 0, TPM2_RESULT_OK },
		{ "hmac-bit", 0, TPM2_RESULT_UNSURE },
		{ "param-bit", 0, TPM2_RESULT_UNSURE },
		{ "cut", 0, TPM2_RESULT_UNSURE },
		{ "header-only", 0, TPM2_RESULT_UNSURE },
		{ "sig-scheme", 0, TPM2_RESULT_UNSURE },
		{ "sig-extra", 0, TPM2_RESULT_UNSURE },
		{ "ok", ETIMEDOUT, TPM2_RESULT_UNSURE },
		{ "ok", ESTALE, TPM2_RESULT_UNSURE },
		{ "ok", EIO, TPM2_RESULT_UNSURE }
	};
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_signature signature;
	uint8_t hash[32];
	uint32_t handle;
	char what[64];
	size_t index;
	int result;
	int error;
	int opened;

	test_hash(hash, 4U);
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		opened = test_open(&device, &parent, &session);
		if (!opened)
			return;
		error = tpm2_key_load(&session, &device, &parent, &key->public_part, &key->private_part, &handle, &result);
		test_check(error == 0 && result == TPM2_RESULT_OK, "load for an unsure case");
		chip_mode(cases[index].mode);
		sign_fails = cases[index].device_error;
		result = -1;
		error = tpm2_key_sign(&session, &device, &key->public_part, handle, key->auth, sizeof(key->auth), hash, &signature, &result);
		snprintf(what, sizeof(what), "sign case %zu %s (error %d, result %d)", index, cases[index].mode, error, result);
		test_check(error == 0 && result == cases[index].result, what);
		test_check(test_wiped(&session), "the session ends with the sign");
		test_close(&device, &parent, &session);
	}

	/* The chip keeps asking for the command again until the time is over. */
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &key->private_part, &handle, &result);
	test_check(error == 0 && result == TPM2_RESULT_OK, "load before the retries");
	chip_mode("retry-always");
	device.deadline_ms = test_now_ms() + 250U;
	result = -1;
	error = tpm2_key_sign(&session, &device, &key->public_part, handle, key->auth, sizeof(key->auth), hash, &signature, &result);
	test_check(error == 0 && result == TPM2_RESULT_UNSURE, "asked again until the deadline");
	test_check(test_wiped(&session), "the session ends after the retries");
	test_close(&device, &parent, &session);
}

/* What a create gets back that it must refuse or name. */
static void
test_create_refused(void)
{
	static const struct {
		const char *mode;
		int error;
		int result;
		int open;
	} cases[] = {
		{ "error", 0, TPM2_RESULT_DEVICE, 1 },
		{ "lockout", 0, TPM2_RESULT_LOCKED, 1 },
		{ "unfit", 0, TPM2_RESULT_UNFIT, 1 },
		{ "failure", 0, TPM2_RESULT_DEVICE, 1 },
		{ "private-huge", EBADMSG, -1, 0 },
		{ "public-bad", EBADMSG, -1, 0 },
		{ "hmac-bit", EBADMSG, -1, 0 },
		{ "cut", EBADMSG, -1, 0 }
	};
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct test_key key;
	uint8_t auth[TEST_AUTH_SIZE];
	char what[64];
	size_t index;
	int result;
	int error;
	int opened;

	memset(auth, 9, sizeof(auth));
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		opened = test_open(&device, &parent, &session);
		if (!opened)
			return;
		chip_mode(cases[index].mode);
		memset(&key, 0, sizeof(key));
		result = -1;
		error = tpm2_key_create(&session, &device, &parent, auth, sizeof(auth), &key.public_part, &key.private_part, &result);
		snprintf(what, sizeof(what), "create %s (error %d, result %d)", cases[index].mode, error, result);
		test_check(error == cases[index].error && result == cases[index].result, what);
		test_check(key.private_part.size == 0U && key.public_part.size == 0U, "no key from a refused create");
		test_check(session.open == cases[index].open, "the session after a refused create");
		if (!cases[index].open)
			test_check(test_wiped(&session), "a refused answer ends the session");
		test_close(&device, &parent, &session);
		test_check(chip_number("loaded") == 0U, "nothing stays loaded after a create");
	}

	/* An error of the device is given as it is. */
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;
	device.deadline_ms = test_now_ms();
	error = tpm2_key_create(&session, &device, &parent, auth, sizeof(auth), &key.public_part, &key.private_part, &result);
	test_check(error == ETIMEDOUT, "create after the deadline");
	test_close(&device, &parent, &session);
}

/* A key the chip does not open, or does not name as the stored one. */
static void
test_load_refused(
	const struct test_key *key)
{
	static const struct {
		const char *mode;
		int spoil;
		int error;
		int result;
	} cases[] = {
		{ "ok", 1, 0, TPM2_RESULT_GONE },
		{ "binding", 0, 0, TPM2_RESULT_GONE },
		{ "lockout", 0, 0, TPM2_RESULT_LOCKED },
		{ "failure", 0, 0, TPM2_RESULT_DEVICE },
		{ "wrong-name", 0, EBADMSG, -1 },
		{ "hmac-bit", 0, EBADMSG, -1 }
	};
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_private private_part;
	uint32_t handle;
	char what[64];
	size_t index;
	int result;
	int error;
	int opened;
	int different;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		opened = test_open(&device, &parent, &session);
		if (!opened)
			return;
		chip_mode(cases[index].mode);
		private_part = key->private_part;
		if (cases[index].spoil)
			private_part.bytes[private_part.size - 1U] ^= 1U;
		handle = 0xffffffffU;
		result = -1;
		error = tpm2_key_load(&session, &device, &parent, &key->public_part, &private_part, &handle, &result);
		snprintf(what, sizeof(what), "load case %zu %s (error %d, result %d)", index, cases[index].mode, error, result);
		test_check(error == cases[index].error && result == cases[index].result, what);
		test_check(handle == 0U, "no handle from a refused load");
		if (cases[index].error != 0)
			test_check(test_wiped(&session), "a refused answer ends the session");

		/*
		 * A key that answered another name is unloaded.  The handle of an
		 * answer that failed its check is not known to be true, so that
		 * key stays until the claim ends.
		 */
		different = strcmp(cases[index].mode, "wrong-name");
		if (different == 0) {
			chip_mode("ok");
			test_check(chip_number("loaded") == 1U, "only the parent stays loaded");
		}
		test_close(&device, &parent, &session);
		test_check(chip_number("loaded") == 0U, "nothing stays loaded after a load");
	}
}

/* What is refused before anything is sent. */
static void
test_arguments(
	const struct test_key *key)
{
	struct tpm2_device device;
	struct tpm2_parent parent;
	struct tpm2_session session;
	struct tpm2_session closed;
	struct tpm2_signature signature;
	struct tpm2_private broken;
	struct test_key made;
	uint8_t auth[TPM2_AUTH_MAX + 1U];
	uint8_t hash[32];
	uint32_t handle;
	int result;
	int error;
	int opened;

	memset(auth, 1, sizeof(auth));
	test_hash(hash, 5U);
	opened = test_open(&device, &parent, &session);
	if (!opened)
		return;

	error = tpm2_key_create(&session, &device, &parent, auth, sizeof(auth), &made.public_part, &made.private_part, &result);
	test_check(error == EINVAL && sent_count == 0U && session.open, "create with a secret too long");

	broken = key->private_part;
	broken.bytes[1]++;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &broken, &handle, &result);
	test_check(error == EINVAL && sent_count == 0U, "load of a private part whose length is wrong");
	broken = key->private_part;
	broken.size = 1U;
	error = tpm2_key_load(&session, &device, &parent, &key->public_part, &broken, &handle, &result);
	test_check(error == EINVAL && sent_count == 0U, "load of a private part too short");

	memset(&closed, 0, sizeof(closed));
	error = tpm2_key_sign(&closed, &device, &key->public_part, CHIP_KEY, key->auth, sizeof(key->auth), hash, &signature, &result);
	test_check(error == EINVAL && sent_count == 0U, "sign on a closed session");
	error = tpm2_key_sign(&session, &device, &key->public_part, CHIP_KEY, auth, sizeof(auth), hash, &signature, &result);
	test_check(error == EINVAL, "sign with a secret too long");
	test_check(test_wiped(&session), "sign closes the session even so");
	test_check(sent_count == 1U, "only the flush of the session went to the chip");
	test_close(&device, &parent, &session);
}
