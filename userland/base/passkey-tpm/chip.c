/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's work on the chip (tpm.h): what the helper does with the
 * claimed chip and the records it sends back to the root side.
 *
 * Each piece of work gives back a TPM_REASON_* number; tpm_chip_run() sends
 * the reason of a failure and then unloads what was loaded, so that the root
 * side has its answer before the chip is cleaned up.
 */

#include "tpm.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

/* What the helper has at the chip while it works; what is not loaded is 0. */
struct chip_work {
	struct tpm_job *job;
	int from_main;
	int to_main;
	struct tpm2_lockout lockout;
	struct tpm2_parent parent;
	int parent_loaded;
	struct tpm2_session session;
	uint32_t key;
	int key_loaded;
};

static int chip_send(struct chip_work *work, const struct tpm_record *record);
static int chip_errno_reason(int error);
static int chip_result_reason(const struct chip_work *work, int result);
static int chip_parent(struct chip_work *work);
static int chip_session(struct chip_work *work);
static int chip_sign(struct chip_work *work);
static int chip_enroll(struct chip_work *work);
static int chip_state(struct chip_work *work);
static void chip_close(struct chip_work *work);

/*
 * Does the helper's job on the claimed chip.
 */
void
tpm_chip_run(
	struct tpm_job *job,
	int from_main,
	int to_main)
{
	struct chip_work work;
	struct tpm_record record;
	int reason;

	/* Nothing is loaded yet. */
	memset(&work, 0, sizeof(work));
	work.job = job;
	work.from_main = from_main;
	work.to_main = to_main;

	/* Does the job, which gives the reason of a failure and sends the records of a success. */
	switch (job->kind) {
	case TPM_JOB_SIGN:
		reason = chip_sign(&work);
		break;
	case TPM_JOB_ENROLL:
		reason = chip_enroll(&work);
		break;
	case TPM_JOB_STATE:
		reason = chip_state(&work);
		break;
	default:
		reason = TPM_REASON_INTERNAL;
		break;
	}

	/* The value made from the PIN is needed no more, on any way out. */
	pk_crypto_wipe(job->secret, sizeof(job->secret));

	/* Tells the root side why the job failed; when it is gone, nobody is left to tell. */
	if (reason != TPM_REASON_NONE) {
		memset(&record, 0, sizeof(record));
		record.kind = TPM_RECORD_FAIL;
		record.reason = reason;
		(void)chip_send(&work, &record);
	}

	/* Unloads what was loaded, behind the answer. */
	chip_close(&work);
}

/* Sends one record of TPM_RECORD_SIZE bytes to the root side. */
static int
chip_send(
	struct chip_work *work,
	const struct tpm_record *record)
{
	uint8_t bytes[TPM_RECORD_SIZE];
	size_t sent;
	ssize_t written;
	int error;

	/* Makes the bytes of the record. */
	error = tpm_record_write(record, bytes);
	if (error != 0)
		return error;

	/* Writes all of them, past an interruption and a short write. */
	sent = 0U;
	while (sent < sizeof(bytes)) {
		written = write(work->to_main, bytes + sent, sizeof(bytes) - sent);
		if (written < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}

		/* Counts what went through. */
		sent += (size_t)written;
	}

	/* Succeeded: the root side has the record. */
	return 0;
}

/* Gives the reason of an errno of the way to the chip. */
static int
chip_errno_reason(
	int error)
{
	/* The machine went to sleep or came back: the chip lost its keys and sessions. */
	if (error == EAGAIN)
		return TPM_REASON_AGAIN;
	if (error == ESTALE)
		return TPM_REASON_AGAIN;

	/* The chip does not answer as it should. */
	return TPM_REASON_DEVICE;
}

/* Gives the reason of what the chip answered to a command other than TPM2_Sign. */
static int
chip_result_reason(
	const struct chip_work *work,
	int result)
{
	/* The chip's words that depend on whether the key is being made now. */
	switch (result) {
	case TPM2_RESULT_LOCKED:
		return TPM_REASON_CHIP_LOCKED;
	case TPM2_RESULT_OWNED:
		return TPM_REASON_CHIP_OWNED;
	case TPM2_RESULT_GONE:
		/* A key just made cannot be gone: the chip does not work. */
		if (work->job->kind == TPM_JOB_ENROLL)
			return TPM_REASON_DEVICE;
		return TPM_REASON_CHIP_GONE;
	case TPM2_RESULT_UNFIT:
		/* At a sign-in the same chip made the key, so it is not the chip's fit. */
		if (work->job->kind == TPM_JOB_ENROLL)
			return TPM_REASON_CHIP_UNFIT;
		return TPM_REASON_DEVICE;
	default:
		break;
	}

	/* Everything else is a chip that does not work as it should. */
	return TPM_REASON_DEVICE;
}

/* Makes the parent key; it stays loaded until chip_close(). */
static int
chip_parent(
	struct chip_work *work)
{
	int result;
	int reason;
	int error;

	/* TPM2_CreatePrimary under the owner. */
	error = tpm2_parent_open(&work->parent, &work->job->device, &result);
	if (error != 0) {
		reason = chip_errno_reason(error);
		return reason;
	}

	/* A chip that refuses the parent. */
	if (result != TPM2_RESULT_OK) {
		reason = chip_result_reason(work, result);
		return reason;
	}

	/* Succeeded: the parent is loaded. */
	work->parent_loaded = 1;
	return TPM_REASON_NONE;
}

/* Opens the session salted to the parent. */
static int
chip_session(
	struct chip_work *work)
{
	uint32_t code;
	int result;
	int reason;
	int error;

	/* TPM2_StartAuthSession. */
	error = tpm2_session_open(&work->session, &work->job->device, &work->parent, &code);
	if (error != 0) {
		reason = chip_errno_reason(error);
		return reason;
	}

	/* A chip that refuses the session. */
	if (code != 0U) {
		result = tpm2_code_result(TPM2_CC_START_AUTH_SESSION, code);
		reason = chip_result_reason(work, result);
		return reason;
	}

	/* Succeeded: the session is open. */
	return TPM_REASON_NONE;
}

/*
 * Signs the challenge with the line's key.  The order of the steps matters:
 * nothing of the line's key or of the PIN goes to the chip before the parent's
 * digest was found equal, and the root side is told SIGNING before the
 * signature is asked for.
 */
static int
chip_sign(
	struct chip_work *work)
{
	struct tpm_job *job;
	const struct tpm_line *line;
	struct tpm2_signature signature;
	struct tpm_record record;
	struct pk_crypto_part part;
	uint8_t hash[PK_SHA256_SIZE];
	uint64_t now_ms;
	uint64_t left_ms;
	uint32_t tries_left;
	int differs;
	int result;
	int reason;
	int error;

	/* The job and the account's line. */
	job = work->job;
	line = job->line;

	/* Reads the chip's count of wrong tries, which costs none. */
	error = tpm2_lockout_read(&job->device, &work->lockout);
	if (error != 0) {
		reason = chip_errno_reason(error);
		return reason;
	}

	/* Stops before a parent key is made when the chip takes no more tries from us. */
	tries_left = tpm2_lockout_left(&work->lockout);
	if (tries_left == 0U)
		return TPM_REASON_CHIP_LOCKED;

	/* Makes the parent key. */
	reason = chip_parent(work);
	if (reason != TPM_REASON_NONE)
		return reason;

	/* The parent must be the one the key was made under: another chip gets nothing of the PIN. */
	differs = memcmp(work->parent.public_part.name + 2, line->parent, TPM_PARENT_SIZE);
	if (differs != 0)
		return TPM_REASON_CHIP_CHANGED;

	/* Opens the session. */
	reason = chip_session(work);
	if (reason != TPM_REASON_NONE)
		return reason;

	/* Loads the line's key under the parent. */
	error = tpm2_key_load(&work->session, &job->device, &work->parent, &line->public_part, &line->private_part,
	    &work->key, &result);
	if (error != 0) {
		reason = chip_errno_reason(error);
		return reason;
	}

	/* A chip that refuses the key. */
	if (result != TPM2_RESULT_OK) {
		reason = chip_result_reason(work, result);
		return reason;
	}

	/* The key is in the chip until chip_close(). */
	work->key_loaded = 1;

	/* The hash of the challenge is what the key signs. */
	part.data = job->challenge;
	part.size = sizeof(job->challenge);
	error = pk_crypto_sha256(&part, 1U, hash);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* A command given up after it was sent may have shown the chip a wrong PIN, so it needs time to be answered. */
	now_ms = tpm_now_ms();
	left_ms = 0U;
	if (job->device.deadline_ms > now_ms)
		left_ms = job->device.deadline_ms - now_ms;
	if (left_ms < TPM_SIGN_SPARE_MS)
		return TPM_REASON_DEVICE;

	/*
	 * From this record on, a missing answer counts the try.  A root side that
	 * is gone cannot count it, so then no signature is asked for.
	 */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_SIGNING;
	error = chip_send(work, &record);
	if (error != 0)
		return TPM_REASON_NONE;

	/* Asks for the signature, then forgets the value made from the PIN. */
	error = tpm2_key_sign(&work->session, &job->device, &line->public_part, work->key, job->secret, TPM_SECRET_SIZE, hash,
	    &signature, &result);
	pk_crypto_wipe(job->secret, sizeof(job->secret));

	/* Only the chip's refusal of the value is a wrong PIN; anything else after the command is unknown. */
	if (error != 0)
		return TPM_REASON_INTERNAL;
	if (result == TPM2_RESULT_WRONG)
		return TPM_REASON_BAD_SECRET;
	if (result != TPM2_RESULT_OK)
		return TPM_REASON_INTERNAL;

	/* Sends the signature, which the root side checks itself. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_SIGNED;
	record.signature = signature;
	(void)chip_send(work, &record);

	/* Succeeded: the root side has the signature. */
	return TPM_REASON_NONE;
}

/* Makes a new key for an enrolment.  Not implemented yet. */
static int
chip_enroll(
	struct chip_work *work)
{
	(void)work;

	/* The chip gets nothing. */
	return TPM_REASON_DEVICE;
}

/*
 * Tells what the chip is and can do: the count of tries and the settings
 * first, so that the root side has them even when the parent key is not made
 * in its time, then, for an account with a line, the digest of the parent key
 * the chip makes now.  No session is opened, and nothing of a key or a PIN
 * goes to the chip.
 */
static int
chip_state(
	struct chip_work *work)
{
	struct tpm_job *job;
	struct tpm_record record;
	int reason;
	int error;

	/* The job. */
	job = work->job;

	/* Reads the chip's count of wrong tries and its settings, which costs no try. */
	error = tpm2_lockout_read(&job->device, &work->lockout);
	if (error != 0) {
		reason = chip_errno_reason(error);
		return reason;
	}

	/* Sends them at once; a root side that is gone needs nothing further. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_STATE;
	record.lockout = work->lockout;
	error = chip_send(work, &record);
	if (error != 0)
		return TPM_REASON_NONE;

	/* Without a line there is no parent key to compare, so none is made. */
	if (job->line == NULL)
		return TPM_REASON_NONE;

	/* Makes the parent key, which costs no try either. */
	reason = chip_parent(work);
	if (reason != TPM_REASON_NONE)
		return reason;

	/* Sends the digest of its name, which the root side compares with the line's. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_PARENT;
	memcpy(record.parent, work->parent.public_part.name + 2, TPM_PARENT_SIZE);
	(void)chip_send(work, &record);

	/* Succeeded: the root side has the state. */
	return TPM_REASON_NONE;
}

/* Unloads what is loaded: the session, the key, the parent. */
static void
chip_close(
	struct chip_work *work)
{
	struct tpm_job *job;

	/* The device the unloading goes through. */
	job = work->job;

	/* The job's time may be over, and then nothing would be sent. */
	job->device.deadline_ms = tpm_now_ms() + TPM_CLOSE_MS;

	/* A session that was never opened sends nothing and is wiped. */
	tpm2_session_close(&work->session, &job->device);

	/* Unloads the key. */
	if (work->key_loaded)
		tpm2_handle_close(&job->device, work->key);

	/* Unloads the parent key. */
	if (work->parent_loaded)
		tpm2_parent_close(&work->parent, &job->device);
}
