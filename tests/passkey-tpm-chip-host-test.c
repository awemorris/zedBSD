/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test's program for what passkey-tpm's helper does with the chip
 * (userland/base/passkey-tpm/chip.c): it claims the false chip
 * (tests/passkey-tpm-node.c), runs tpm_chip_run() in a child as the helper
 * does, and prints what came back.
 *
 *	test KIND VALUE LINE MS [close|go|stop|other|junk|cut]
 *
 * KIND is a TPM_JOB_* number, VALUE the 32 bytes made from the PIN in hex,
 * LINE an account's line or "-", MS the time the chip has.  With "close" the
 * reading end of the helper's pipe is closed before the helper starts.  The
 * other words say what an enrolment that waits after the parent key is told:
 * "go" is the go, "stop" closes the pipe, "other" is a record of another kind,
 * "junk" bytes that are no record, and "cut" the go without its end.
 *
 * Each record is printed at once, as "record KIND REASON R S"; then "good" or
 * "bad" for a signature checked against the line's public key, or, for a made
 * key, against the key's own.  A parent record is followed by "parent DIGEST",
 * a made one by "made PUBLIC PRIVATE" and a state one by
 * "state TRIES MAX INTERVAL OWNER-AUTH LOCKOUT-AUTH OWNER-ENABLED", the chip's
 * count and settings.  "child N" or "secret left" tells that the helper did not
 * end as it should.
 *
 * Run by tests/passkey-tpm-chip-host-test.py.
 */

#include "userland/base/passkey-tpm/tpm.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* The status the helper's child ends with when the value was left behind. */
#define CHILD_SECRET_LEFT	3

/* How long the whole program may take, in seconds. */
#define TEST_SECONDS		20U

/* How long the claim is waited for, in milliseconds. */
#define TEST_CLAIM_MS		1000U

static int hex_read(const char *text, uint8_t *bytes, size_t size);
static void hex_print(const uint8_t *bytes, size_t size);
static int record_read_all(int descriptor, uint8_t *bytes);
static void parent_answer(int descriptor, const char *word);

/* Runs one piece of work on the false chip and prints what came back. */
int
main(int argc, char **argv)
{
	static struct tpm_job job;
	static struct tpm_line line;
	struct tpm_record record;
	struct tpm2_public made;
	struct pk_crypto_part part;
	const char *word;
	uint8_t bytes[TPM_RECORD_SIZE];
	uint8_t hash[PK_SHA256_SIZE];
	uint8_t zeros[TPM_SECRET_SIZE];
	int to_main[2];
	int to_helper[2];
	unsigned milliseconds;
	unsigned index;
	int has_line;
	int closed;
	int status;
	int checked;
	int error;
	int made_main;
	int made_helper;
	pid_t child;
	pid_t waited;

	/* The arguments, and a time after which nothing is waited for. */
	if (argc < 5) {
		fprintf(stderr, "usage: test KIND VALUE LINE MS [close|go|stop|other|junk|cut]\n");
		return 2;
	}
	(void)alarm(TEST_SECONDS);
	(void)signal(SIGPIPE, SIG_IGN);
	word = "";
	if (argc > 5)
		word = argv[5];
	closed = 0;
	if (strcmp(word, "close") == 0)
		closed = 1;

	/* The job, as main.c fills it. */
	job.kind = atoi(argv[1]);
	error = hex_read(argv[2], job.secret, sizeof(job.secret));
	if (error != 0)
		return 2;
	for (index = 0U; index < TPM_CHALLENGE_SIZE; index++)
		job.challenge[index] = (uint8_t)(index * 7U + 1U);
	has_line = strcmp(argv[3], "-");
	if (has_line != 0) {
		error = tpm_line_read(argv[3], &line);
		if (error != 0) {
			printf("line %d\n", error);
			return 2;
		}
		job.line = &line;
	}
	milliseconds = (unsigned)strtoul(argv[4], NULL, 10);

	/* Claims the false chip. */
	error = tpm2_node_open(&job.node, &job.device, TEST_CLAIM_MS);
	if (error != 0) {
		printf("open %d\n", error);
		return 2;
	}

	/* The two pipes, and the helper's child. */
	made_main = pipe(to_main);
	made_helper = pipe(to_helper);
	if (made_main != 0 || made_helper != 0)
		return 2;
	if (closed)
		(void)close(to_main[0]);
	job.device.deadline_ms = tpm_now_ms() + milliseconds;
	fflush(stdout);
	child = fork();
	if (child < 0)
		return 2;
	if (child == 0) {
		(void)alarm(TEST_SECONDS);
		if (!closed)
			(void)close(to_main[0]);
		(void)close(to_helper[1]);
		tpm_chip_run(&job, to_helper[0], to_main[1]);
		memset(zeros, 0, sizeof(zeros));
		if (memcmp(job.secret, zeros, sizeof(zeros)) != 0)
			_exit(CHILD_SECRET_LEFT);
		_exit(0);
	}
	(void)close(to_main[1]);
	(void)close(to_helper[0]);

	/* The records, each at once. */
	while (!closed) {
		error = record_read_all(to_main[0], bytes);
		if (error != 0)
			break;
		error = tpm_record_read(bytes, &record);
		if (error != 0) {
			printf("unreadable\n");
			continue;
		}
		printf("record %u %d ", record.kind, record.reason);
		hex_print(record.signature.r, sizeof(record.signature.r));
		printf(" ");
		hex_print(record.signature.s, sizeof(record.signature.s));
		printf("\n");
		if (record.kind == TPM_RECORD_PARENT) {
			printf("parent ");
			hex_print(record.parent, sizeof(record.parent));
			printf("\n");
			fflush(stdout);
			/* Only an enrolment waits after its parent record. */
			if (job.kind == TPM_JOB_ENROLL)
				parent_answer(to_helper[1], word);
		}
		if (record.kind == TPM_RECORD_MADE) {
			printf("made ");
			hex_print(record.public_part, record.public_size);
			printf(" ");
			hex_print(record.private_part, record.private_size);
			printf("\n");
			part.data = job.challenge;
			part.size = sizeof(job.challenge);
			checked = pk_crypto_sha256(&part, 1U, hash);
			if (checked == 0)
				checked = tpm2_public_read(record.public_part, record.public_size, TPM2_TEMPLATE_KEY, &made);
			if (checked == 0)
				checked = tpm2_signature_check(&made, hash, &record.signature);
			if (checked == 0)
				printf("good\n");
			else
				printf("bad\n");
		}
		if (record.kind == TPM_RECORD_SIGNED) {
			part.data = job.challenge;
			part.size = sizeof(job.challenge);
			checked = pk_crypto_sha256(&part, 1U, hash);
			if (checked == 0)
				checked = tpm2_signature_check(&line.public_part, hash, &record.signature);
			if (checked == 0)
				printf("good\n");
			else
				printf("bad\n");
		}
		if (record.kind == TPM_RECORD_STATE) {
			printf("state %u %u %u %d %d %d\n", (unsigned)record.lockout.tries, (unsigned)record.lockout.max,
			    (unsigned)record.lockout.interval, record.lockout.owner_auth, record.lockout.lockout_auth,
			    record.lockout.owner_enabled);
		}
		fflush(stdout);
	}

	/* How the helper ended. */
	status = 0;
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 2;
	if (WIFEXITED(status) && WEXITSTATUS(status) == CHILD_SECRET_LEFT)
		printf("secret left\n");
	else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		printf("child %d\n", status);
	tpm2_node_close(&job.node);
	return 0;
}

/* Reads exactly size bytes of hex. */
static int
hex_read(
	const char *text,
	uint8_t *bytes,
	size_t size)
{
	size_t length;
	size_t index;
	unsigned value;
	int found;

	/* Two digits for each byte. */
	length = strlen(text);
	if (length != 2U * size)
		return EINVAL;

	/* Takes the digits byte by byte. */
	for (index = 0U; index < size; index++) {
		found = sscanf(text + 2U * index, "%2x", &value);
		if (found != 1)
			return EINVAL;
		bytes[index] = (uint8_t)value;
	}

	/* Succeeded: the bytes. */
	return 0;
}

/* Prints bytes as hex. */
static void
hex_print(
	const uint8_t *bytes,
	size_t size)
{
	size_t index;

	for (index = 0U; index < size; index++)
		printf("%02x", bytes[index]);
}

/* Reads one whole record; EPIPE at the end of the pipe. */
static int
record_read_all(
	int descriptor,
	uint8_t *bytes)
{
	size_t size;
	ssize_t got;

	size = 0U;
	while (size < TPM_RECORD_SIZE) {
		got = read(descriptor, bytes + size, TPM_RECORD_SIZE - size);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return EPIPE;
		size += (size_t)got;
	}
	return 0;
}

/* Answers a helper that waits after its parent record, as the word says. */
static void
parent_answer(
	int descriptor,
	const char *word)
{
	struct tpm_record record;
	uint8_t bytes[TPM_RECORD_SIZE];
	size_t size;
	ssize_t written;
	int error;

	/* The end of the pipe says stop. */
	if (strcmp(word, "stop") == 0) {
		(void)close(descriptor);
		return;
	}

	/* The bytes that are told. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_GO;
	if (strcmp(word, "other") == 0)
		record.kind = TPM_RECORD_SIGNING;
	error = tpm_record_write(&record, bytes);
	if (error != 0)
		return;
	if (strcmp(word, "junk") == 0)
		memset(bytes, 0xff, sizeof(bytes));

	/* All of them, or a part and then the end. */
	size = sizeof(bytes);
	if (strcmp(word, "cut") == 0)
		size = sizeof(bytes) / 2U;
	written = write(descriptor, bytes, size);
	if (written != (ssize_t)size)
		return;
	if (strcmp(word, "cut") == 0)
		(void)close(descriptor);
}
