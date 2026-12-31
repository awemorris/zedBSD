/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's chip-state (tpm.h): what the chip is and can do, for a screen
 * that offers the Secure PIN.  It takes no PIN or password and changes nothing
 * in the chip.
 *
 * The helper reads the count of wrong tries and the settings and then, when
 * the account has a line, makes the parent key.  That may take longer than a
 * screen should wait, and a sign-in waits for the same chip: it is given back
 * TPM_STATE_MS after the claim, with key=unknown when the parent key was not
 * made by then.
 *
 * The answer is for showing only.  Whether a sign-in succeeds is decided by
 * the sign-in.
 */

#include "tpm.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Room for the fields of the answer. */
#define STATE_FIELDS_MAX	256U

/*
 * What one chip-state finds out: whether the account has a line, what the
 * helper's records told, and the words the answer gives for the chip and for
 * the line's key.  The numbers of lockout are zero when they were not read.
 */
struct state_report {
	const char *chip;
	const char *key;
	struct tpm2_lockout lockout;
	int has_line;
	int numbers_read;
	int parent_made;
	int parent_refused;
};

/*
 * The account's line, which the job of the work points to and whose parent's
 * digest the helper's answer is compared with.  It is filled before the helper
 * starts and stays as it is until the program ends.
 */
static struct tpm_line state_line;

static void state_records(struct tpm_work *work, struct state_report *report);
static const char *state_chip_word(const struct state_report *report);
static int state_answer(const struct state_report *report, uid_t uid);

/*
 * Answers what the chip is and can do for an account, and returns the exit
 * status of the answer.  An account that may not sign in is answered too.
 */
int
tpm_state(
	struct tpm_work *work,
	const char *name,
	uint64_t started_ms)
{
	struct tpm_account account;
	struct state_report report;
	const char *word;
	int status;
	int reason;
	int error;

	/* The account of the name. */
	error = tpm_account_find(name, &account);
	if (error == ENOENT) {
		status = tpm_answer_fail("no-such-user");
		return status;
	}

	/* A lookup that failed in another way. */
	if (error != 0) {
		status = tpm_answer_fail("internal");
		return status;
	}

	/* The file, which must be readable and root's alone. */
	error = tpm_store_load();
	if (error != 0) {
		status = tpm_answer_fail("internal");
		return status;
	}

	/* Its line of the key, if any: one that does not read is a key that is gone. */
	memset(&report, 0, sizeof(report));
	report.key = "none";
	work->job.line = NULL;
	error = tpm_store_line(name, account.uid, &state_line);
	if (error == 0) {
		report.has_line = 1;
		report.key = "unknown";
		work->job.line = &state_line;
	} else if (error == EINVAL) {
		report.has_line = 1;
		report.key = "gone";
	}

	/* The helper's job, which has no value made from a PIN, and the time by which the answer is given. */
	work->job.kind = TPM_JOB_STATE;
	memset(work->job.secret, 0, sizeof(work->job.secret));
	work->deadline_ms = started_ms + TPM_ANSWER_MS;

	/* The chip and the helper. */
	reason = tpm_work_start(work, TPM_CLAIM_MS, TPM_STATE_MS);
	if (reason == TPM_REASON_BUSY) {
		word = tpm_reason_word(reason);
		status = tpm_answer_fail(word);
		return status;
	}

	/* What the helper tells; a chip that could not be claimed tells nothing. */
	if (reason == TPM_REASON_NONE) {
		state_records(work, &report);
		tpm_helper_finish(&work->helper);
		report.chip = state_chip_word(&report);
	} else if (reason == TPM_REASON_CHIP_GONE) {
		report.chip = "none";
	} else {
		report.chip = "silent";
	}

	/* The one line of the answer. */
	status = state_answer(&report, account.uid);
	return status;
}

/*
 * Reads the helper's records until the time of its job is over: the numbers,
 * and with a line the parent's digest or the reason it was not made.
 */
static void
state_records(
	struct tpm_work *work,
	struct state_report *report)
{
	struct tpm_record record;
	int differs;
	int error;

	/* The numbers come first; without them nothing is known of the chip. */
	error = tpm_helper_read(&work->helper, &record, work->job.device.deadline_ms);
	if (error != 0)
		return;
	if (record.kind != TPM_RECORD_STATE)
		return;
	report->numbers_read = 1;
	report->lockout = record.lockout;

	/* Without a line the helper has no more to say. */
	if (work->job.line == NULL)
		return;

	/* The parent key the chip made, or why it made none; none in time leaves the key unknown. */
	error = tpm_helper_read(&work->helper, &record, work->job.device.deadline_ms);
	if (error != 0)
		return;

	/* The parent's digest against the line's. */
	if (record.kind == TPM_RECORD_PARENT) {
		report->parent_made = 1;
		differs = memcmp(record.parent, work->job.line->parent, TPM_PARENT_SIZE);
		if (differs == 0)
			report->key = "match";
		else
			report->key = "gone";
		return;
	}

	/* A chip whose owner is locked refuses the parent key. */
	if (record.kind == TPM_RECORD_FAIL && record.reason == TPM_REASON_CHIP_OWNED)
		report->parent_refused = 1;
}

/* Gives the word for the chip after the helper worked: unfit, owned, locked or ready, in that order. */
static const char *
state_chip_word(
	const struct state_report *report)
{
	uint32_t tries_left;
	int fit;

	/* A chip that did not tell its numbers. */
	if (!report->numbers_read)
		return "silent";

	/* Settings too weak for a new key; a key that is there was made in spite of them. */
	fit = tpm2_lockout_fit(&report->lockout);
	if (!fit && !report->has_line)
		return "unfit";

	/* A chip that refused the parent key. */
	if (report->parent_refused)
		return "owned";

	/* The marks of an owner that another system took, unless the parent key was made after all. */
	if (!report->parent_made) {
		if (report->lockout.owner_auth || !report->lockout.owner_enabled)
			return "owned";
	}

	/* No try left for zedBSD. */
	tries_left = tpm2_lockout_left(&report->lockout);
	if (tries_left == 0U)
		return "locked";

	/* Succeeded: the chip can be used. */
	return "ready";
}

/* Writes the answer's line and returns the exit status for it. */
static int
state_answer(
	const struct state_report *report,
	uid_t uid)
{
	char fields[STATE_FIELDS_MAX];
	int weak;
	int fit;
	int status;

	/* Weak settings are told only when they were read. */
	weak = 0;
	if (report->numbers_read) {
		fit = tpm2_lockout_fit(&report->lockout);
		if (!fit)
			weak = 1;
	}

	/* The fields, in their order. */
	(void)snprintf(fields, sizeof(fields),
	    "uid=%u chip=%s key=%s owner-auth=%d lockout-auth=%d weak=%d tries=%u max=%u interval=%u",
	    (unsigned)uid, report->chip, report->key, report->lockout.owner_auth, report->lockout.lockout_auth, weak,
	    (unsigned)report->lockout.tries, (unsigned)report->lockout.max, (unsigned)report->lockout.interval);

	/* Succeeded: the answer is written. */
	status = tpm_answer_ok(fields);
	return status;
}
