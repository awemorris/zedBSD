/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's enroll-tpm and make-line (tpm.h): a new key and its line.
 *
 * The key is made in two steps.  The helper first gives the digest of the
 * chip's parent key and waits; only when it is told to go on does anything
 * that comes from the PIN go to the chip.  The made key and its signature are
 * then checked here, with the key's own public part and the challenge made
 * here, before a line is written from them.
 *
 * make-line reads and changes no file: its account is another system's.
 *
 * enroll-tpm is not implemented yet: it answers that there is no chip to use.
 */

#include "tpm.h"

#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The first user ID of a person, and the last one there can be (all bits set stands for none). */
#define ENROLL_UID_FIRST	1000U
#define ENROLL_UID_LAST		4294967294U

/* What the answer of make-line starts with. */
#define ENROLL_LINE_FIELD	"line="

static int enroll_begin(struct tpm_work *work, uid_t uid, char *pin, uint64_t started_ms, uint8_t *parent);
static int enroll_finish(struct tpm_work *work, uid_t uid, const uint8_t *parent, struct tpm_line *line);
static int enroll_key(const struct tpm_work *work, const struct tpm_record *record, struct tpm_line *line);
static int enroll_reason(int reason);
static int enroll_uid(const char *text, uid_t *uid);

/*
 * Makes a new key for an account and writes its line.  Not implemented yet.
 */
int
tpm_enroll(
	struct tpm_work *work,
	const char *name,
	char *pin,
	const char *chip,
	uint64_t started_ms)
{
	const char *word;
	int status;

	/* None of them is looked at yet. */
	(void)work;
	(void)name;
	(void)chip;
	(void)started_ms;

	/* The PIN is not used, and does not stay. */
	passkey_wipe(pin, strlen(pin));

	/* There is no chip to use. */
	word = tpm_reason_word(TPM_REASON_CHIP_NONE);
	status = tpm_answer_fail(word);
	return status;
}

/*
 * Makes a new key and answers its line.
 *
 * The name and the user ID are another system's, so they are only checked for
 * their form, and the chip's parent key is not compared with any line here.
 */
int
tpm_make_line(
	struct tpm_work *work,
	const char *name,
	const char *uid,
	char *pin,
	uint64_t started_ms)
{
	struct tpm_line line;
	char text[TPM_LINE_MAX];
	char fields[sizeof(ENROLL_LINE_FIELD) + TPM_LINE_MAX];
	uint8_t parent[TPM_PARENT_SIZE];
	const char *found;
	const char *word;
	uid_t account_uid;
	int is_pin;
	int reason;
	int status;
	int error;

	/* A name that keeps its line's fields apart, a person's user ID and four to six digits. */
	account_uid = 0;
	found = strpbrk(name, ": ");
	error = enroll_uid(uid, &account_uid);
	is_pin = passkey_is_pin(pin);
	if (found != NULL || error != 0 || !is_pin) {
		passkey_wipe(pin, strlen(pin));
		status = tpm_answer_fail("bad-request");
		return status;
	}

	/* The key, in its two steps; the PIN is wiped by the first. */
	reason = enroll_begin(work, account_uid, pin, started_ms, parent);
	if (reason == TPM_REASON_NONE)
		reason = enroll_finish(work, account_uid, parent, &line);

	/* Nothing secret stays, and a helper that still waits stops, on any way out. */
	pk_crypto_wipe(work->job.secret, sizeof(work->job.secret));
	tpm_helper_finish(&work->helper);

	/* A reason's word. */
	if (reason != TPM_REASON_NONE) {
		word = tpm_reason_word(reason);
		status = tpm_answer_fail(word);
		return status;
	}

	/* The line, which the caller puts in the other system's file. */
	error = tpm_line_write(name, &line, text, sizeof(text));
	if (error != 0) {
		word = tpm_reason_word(TPM_REASON_INTERNAL);
		status = tpm_answer_fail(word);
		return status;
	}

	/* The answer. */
	(void)snprintf(fields, sizeof(fields), "%s%s", ENROLL_LINE_FIELD, text);
	status = tpm_answer_ok(fields);
	return status;
}

/*
 * Starts making a key and gives the parent's digest; the helper then waits
 * for the go.  The PIN is wiped here.  Returns a TPM_REASON number.
 */
static int
enroll_begin(
	struct tpm_work *work,
	uid_t uid,
	char *pin,
	uint64_t started_ms,
	uint8_t *parent)
{
	struct tpm_record record;
	int reason;
	int error;

	/* No helper yet, so that the caller may finish it on any way out. */
	work->helper.process = -1;
	work->helper.from_helper = -1;
	work->helper.to_helper = -1;

	/* The value that opens the key is all the helper gets; the PIN is forgotten. */
	work->job.kind = TPM_JOB_ENROLL;
	work->job.line = NULL;
	error = tpm_secret_make(uid, pin, work->job.secret);
	passkey_wipe(pin, strlen(pin));
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* The chip and the helper; the time for the change of the file is kept back. */
	work->deadline_ms = started_ms + TPM_ENROLL_MS - TPM_ENROLL_FILE_MS;
	reason = tpm_work_start(work, TPM_ENROLL_CLAIM_MS, TPM_ENROLL_MS);
	if (reason == TPM_REASON_CHIP_GONE)
		return TPM_REASON_CHIP_NONE;
	if (reason == TPM_REASON_AGAIN)
		return TPM_REASON_DEVICE;
	if (reason != TPM_REASON_NONE)
		return reason;

	/* What the helper says first. */
	error = tpm_helper_read(&work->helper, &record, work->deadline_ms);
	if (error != 0)
		return TPM_REASON_DEVICE;
	if (record.kind == TPM_RECORD_FAIL) {
		reason = enroll_reason(record.reason);
		return reason;
	}

	/* Only the parent's digest is expected here. */
	if (record.kind != TPM_RECORD_PARENT)
		return TPM_REASON_DEVICE;

	/* Succeeded: the chip's parent key is known, and nothing of the PIN went to the chip. */
	memcpy(parent, record.parent, sizeof(record.parent));
	return TPM_REASON_NONE;
}

/*
 * Lets the helper go on and gives the account's line, without its name, of
 * the key it made under the parent.  Returns a TPM_REASON number.
 */
static int
enroll_finish(
	struct tpm_work *work,
	uid_t uid,
	const uint8_t *parent,
	struct tpm_line *line)
{
	struct tpm_record record;
	struct tm day;
	struct tm *converted;
	time_t now;
	size_t written;
	int reason;
	int error;

	/* The go. */
	error = tpm_helper_go(&work->helper);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* The made key, or why there is none. */
	error = tpm_helper_read(&work->helper, &record, work->deadline_ms);
	if (error != 0)
		return TPM_REASON_DEVICE;
	if (record.kind == TPM_RECORD_FAIL) {
		reason = enroll_reason(record.reason);
		return reason;
	}

	/* Only the made key is expected here. */
	if (record.kind != TPM_RECORD_MADE)
		return TPM_REASON_DEVICE;

	/* The key's two parts, proven by its signature of this request's challenge. */
	memset(line, 0, sizeof(*line));
	reason = enroll_key(work, &record, line);
	if (reason != TPM_REASON_NONE)
		return reason;

	/* Whose the line is and under which parent. */
	line->uid = uid;
	memcpy(line->parent, parent, sizeof(line->parent));

	/* The day it was made. */
	now = time(NULL);
	converted = localtime_r(&now, &day);
	if (converted == NULL)
		return TPM_REASON_DEVICE;
	written = strftime(line->date, sizeof(line->date), "%Y-%m-%d", &day);
	if (written == 0U)
		return TPM_REASON_DEVICE;

	/* The helper has nothing more to say, and the value made from the PIN is needed no more. */
	tpm_helper_finish(&work->helper);
	pk_crypto_wipe(work->job.secret, sizeof(work->job.secret));

	/* Succeeded: the line's values. */
	return TPM_REASON_NONE;
}

/*
 * Takes the two parts of a made key into the line and checks the key's
 * signature of the challenge here: what the helper says counts for nothing
 * else.  Returns a TPM_REASON number.
 */
static int
enroll_key(
	const struct tpm_work *work,
	const struct tpm_record *record,
	struct tpm_line *line)
{
	struct pk_crypto_part part;
	uint8_t hash[PK_SHA256_SIZE];
	size_t inside;
	int error;

	/* The public part, which must be a signing key of the template. */
	error = tpm2_public_read(record->public_part, record->public_size, TPM2_TEMPLATE_KEY, &line->public_part);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* A private part that the line's reader would refuse: its first two bytes give the length of the rest. */
	if (record->private_size < 3U)
		return TPM_REASON_DEVICE;
	inside = (size_t)record->private_part[0] << 8 | (size_t)record->private_part[1];
	if (inside + 2U != record->private_size)
		return TPM_REASON_DEVICE;

	/* The private part as the chip takes it back. */
	memcpy(line->private_part.bytes, record->private_part, record->private_size);
	line->private_part.size = record->private_size;

	/* What the key was to sign. */
	part.data = work->job.challenge;
	part.size = sizeof(work->job.challenge);
	error = pk_crypto_sha256(&part, 1U, hash);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* The proof that the public part's key signed it. */
	error = tpm2_signature_check(&line->public_part, hash, &record->signature);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* Succeeded: the key is what the helper said. */
	return TPM_REASON_NONE;
}

/*
 * Keeps of the helper's reasons those that mean something while a key is made:
 * no PIN is judged then, no line's key is there to be gone or of another chip,
 * and a chip that slept is not tried again.
 */
static int
enroll_reason(
	int reason)
{
	/* The words of a sign-in only. */
	switch (reason) {
	case TPM_REASON_BAD_SECRET:
	case TPM_REASON_INTERNAL:
	case TPM_REASON_CHIP_GONE:
	case TPM_REASON_CHIP_CHANGED:
	case TPM_REASON_AGAIN:
		return TPM_REASON_DEVICE;
	default:
		break;
	}

	/* The helper's reason. */
	return reason;
}

/* Reads a person's user ID: digits only, no zero in front; EINVAL for another text or number. */
static int
enroll_uid(
	const char *text,
	uid_t *uid)
{
	uint64_t number;
	size_t index;

	/* A zero in front, and an empty text, are no person's number. */
	if (text[0] < '1' || text[0] > '9')
		return EINVAL;

	/* One digit at a time, so that a number too large is seen before it wraps. */
	number = 0U;
	for (index = 0U; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;

		number = number * 10U + (uint64_t)(text[index] - '0');
		if (number > ENROLL_UID_LAST)
			return EINVAL;
	}

	/* A system's account. */
	if (number < ENROLL_UID_FIRST)
		return EINVAL;

	/* Succeeded: the user ID. */
	*uid = (uid_t)number;
	return 0;
}
