/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /usr/libexec/passkey-tpm's root side (tpm.h): the request, and signing in
 * with the account's line of /etc/passkey.  The challenge is made here and the
 * signature over it is checked here with the public key of the line: what the
 * helper or the chip says counts for nothing else.
 *
 * The PIN is wiped as soon as the value was made from it, and that value as
 * soon as the sign-in is decided.  A sign-in is answered TPM_ANSWER_MS after
 * the start at the latest, whatever the helper does, because whoever asked
 * counts a try that is not answered in time.
 *
 * Enrolment, make-line and chip-state are in enroll.c and state.c.
 */

#include "tpm.h"

#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

/* The exit statuses. */
#define MAIN_EXIT_OK		0
#define MAIN_EXIT_FAIL		1
#define MAIN_EXIT_INTERNAL	2

/* Room for the fields of an "ok". */
#define MAIN_FIELDS_MAX		32U

/*
 * The one piece of work of a run.  It holds the value made from the PIN, so it
 * lies in locked memory and is wiped before the program ends; it is never
 * copied, since the device of its job points into it.
 */
static struct tpm_work main_work;

/*
 * The account's line at a sign-in, which the job of main_work points to and
 * whose public key checks the signature.  It is filled before the first try
 * and stays as it is until the program ends.
 */
static struct tpm_line main_line;

static void main_setup(void);
static int main_read(char *buffer, size_t capacity, size_t *length);
static int main_answer(struct tpm_work *work, struct passkey_request *request, uint64_t started_ms);
static int main_sign_in(struct tpm_work *work, const char *name, char *pin, uint64_t started_ms);
static const char *main_prepare(struct tpm_work *work, const char *name, const char *pin, uid_t *uid);
static int main_try(struct tpm_work *work);
static int main_records(struct tpm_work *work);
static int main_failed(int reason, int asked);
static int main_lost(int asked);
static int main_check(struct tpm_work *work, const struct tpm2_signature *signature);

/*
 * Answers one request.
 */
int
main(
	void)
{
	struct passkey_request request;
	char buffer[PASSKEY_REQUEST_MAX + 1U];
	uint64_t started_ms;
	size_t length;
	uid_t real;
	int status;
	int error;

	/* Root alone. */
	real = getuid();
	if (real != 0)
		return MAIN_EXIT_INTERNAL;

	/* The times of an answer count from here; then a clean process. */
	started_ms = tpm_now_ms();
	main_setup();

	/* The job will hold the value made from the PIN: it is kept out of swap, and without that the work goes on. */
	(void)mlock(&main_work, sizeof(main_work));

	/* The request, which is wiped at once when it does not read. */
	length = 0U;
	error = main_read(buffer, sizeof(buffer), &length);
	if (error == 0)
		error = passkey_request_parse(buffer, length, &request);
	if (error != 0) {
		passkey_wipe(buffer, sizeof(buffer));
		status = tpm_answer_fail("bad-request");
		return status;
	}

	/* The answer to it. */
	status = main_answer(&main_work, &request, started_ms);

	/* Nothing secret stays. */
	passkey_wipe(buffer, sizeof(buffer));
	pk_crypto_wipe(&main_work, sizeof(main_work));

	/* The status of the answer. */
	return status;
}

/*
 * Claims the chip, makes a new challenge and starts the helper.
 */
int
tpm_work_start(
	struct tpm_work *work,
	unsigned claim_ms,
	unsigned work_ms)
{
	uint64_t now_ms;
	uint64_t left_ms;
	uint64_t end_ms;
	int error;

	/* No helper yet. */
	work->helper.process = -1;
	work->helper.from_helper = -1;
	work->helper.to_helper = -1;

	/* The file's text has other people's hashes, and a fork would hand it to the helper. */
	tpm_store_wipe();

	/* The claim is not waited for longer than the work has left. */
	now_ms = tpm_now_ms();
	if (work->deadline_ms <= now_ms)
		return TPM_REASON_DEVICE;
	left_ms = work->deadline_ms - now_ms;
	if (claim_ms > left_ms)
		claim_ms = (unsigned)left_ms;

	/* A challenge that nothing was signed for before. */
	error = pk_crypto_random(work->job.challenge, sizeof(work->job.challenge));
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* The claim of the chip; a refusal leaves nothing open. */
	error = tpm2_node_open(&work->job.node, &work->job.device, claim_ms);
	if (error == ENODEV)
		return TPM_REASON_CHIP_GONE;
	if (error == EBUSY)
		return TPM_REASON_BUSY;
	if (error == EAGAIN || error == ESTALE)
		return TPM_REASON_AGAIN;
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* Nothing is sent without a deadline: work_ms from the claim, and not past the work's end. */
	end_ms = tpm_now_ms() + work_ms;
	if (end_ms > work->deadline_ms)
		end_ms = work->deadline_ms;
	work->job.device.deadline_ms = end_ms;

	/* The helper takes the node; a start that failed has closed it. */
	error = tpm_helper_start(&work->helper, &work->job);
	if (error != 0)
		return TPM_REASON_DEVICE;

	/* Succeeded: the helper works on the job. */
	return TPM_REASON_NONE;
}

/*
 * Writes "ok FIELDS" at once.
 */
int
tpm_answer_ok(
	const char *fields)
{
	/* The one line of the answer. */
	(void)printf("ok %s\n", fields);
	(void)fflush(stdout);

	/* The status of a success. */
	return MAIN_EXIT_OK;
}

/*
 * Writes "fail WORD" at once.
 */
int
tpm_answer_fail(
	const char *word)
{
	/* The one line of the answer. */
	(void)printf("fail %s\n", word);
	(void)fflush(stdout);

	/* The status of a failure. */
	return MAIN_EXIT_FAIL;
}

/* Clears the environment, keeps no core file, takes the default signals and gives fd 2 to /dev/null. */
static void
main_setup(
	void)
{
	struct rlimit none;
	sigset_t all;
	int descriptor;
	int signal_number;

	/* No variable of the caller's. */
	(void)clearenv();
	(void)setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);

	/* No core file of a process that holds secrets. */
	none.rlim_cur = 0;
	none.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &none);

	/* The signals as a new process has them; SIGPIPE is ignored so a closed pipe reports EPIPE. */
	for (signal_number = 1; signal_number < 32; signal_number++)
		(void)signal(signal_number, SIG_DFL);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)sigemptyset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, NULL);

	/* fd 2 is /dev/null, so a file opened later never takes it. */
	descriptor = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (descriptor >= 0 && descriptor != 2) {
		(void)dup2(descriptor, 2);
		(void)close(descriptor);
	}
}

/* Reads the whole request from the standard input; EMSGSIZE when it does not fit. */
static int
main_read(
	char *buffer,
	size_t capacity,
	size_t *length)
{
	ssize_t count;
	size_t used;

	/* Until the end of input, one byte beyond the bound being an error. */
	used = 0U;
	for (;;) {
		count = read(0, buffer + used, capacity - used);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return errno;
		if (count == 0)
			break;
		used += (size_t)count;
		if (used == capacity)
			return EMSGSIZE;
	}

	/* Succeeded: the request. */
	*length = used;
	return 0;
}

/* Carries out a request that was read and returns the exit status of its answer. */
static int
main_answer(
	struct tpm_work *work,
	struct passkey_request *request,
	uint64_t started_ms)
{
	int status;
	int same;

	/* What is asked. */
	switch (request->operation) {
	case PASSKEY_OP_AUTH:
		/* Signing in takes the PIN only: a password or a security key is not this program's. */
		same = strcmp(request->fields[2], "pin");
		if (same != 0) {
			status = tpm_answer_fail("bad-request");
			break;
		}

		status = main_sign_in(work, request->fields[1], request->fields[3], started_ms);
		break;
	case PASSKEY_OP_ENROLL_TPM:
		status = tpm_enroll(work, request->fields[1], request->fields[2], request->fields[3], started_ms);
		break;
	case PASSKEY_OP_MAKE_LINE:
		status = tpm_make_line(work, request->fields[1], request->fields[2], request->fields[3], started_ms);
		break;
	case PASSKEY_OP_CHIP_STATE:
		status = tpm_state(work, request->fields[1], started_ms);
		break;
	default:
		status = tpm_answer_fail("bad-request");
		break;
	}

	/* The status of the answer. */
	return status;
}

/* Signs an account in with its PIN and returns the exit status of the answer. */
static int
main_sign_in(
	struct tpm_work *work,
	const char *name,
	char *pin,
	uint64_t started_ms)
{
	char fields[MAIN_FIELDS_MAX];
	const char *word;
	uid_t uid;
	int is_pin;
	int reason;
	int status;

	/* Only four to six digits are a PIN. */
	is_pin = passkey_is_pin(pin);
	if (!is_pin) {
		passkey_wipe(pin, strlen(pin));
		status = tpm_answer_fail("bad-request");
		return status;
	}

	/* The account, its line and the value made from the PIN, after which the PIN is forgotten on every way. */
	uid = 0;
	word = main_prepare(work, name, pin, &uid);
	passkey_wipe(pin, strlen(pin));
	if (word != NULL) {
		pk_crypto_wipe(work->job.secret, sizeof(work->job.secret));
		status = tpm_answer_fail(word);
		return status;
	}

	/* The helper's job, and the time by which the answer is given. */
	work->job.kind = TPM_JOB_SIGN;
	work->job.line = &main_line;
	work->deadline_ms = started_ms + TPM_ANSWER_MS;

	/* One try, and one more from the beginning when the machine slept in between; then it is the chip that fails. */
	reason = main_try(work);
	if (reason == TPM_REASON_AGAIN)
		reason = main_try(work);
	if (reason == TPM_REASON_AGAIN)
		reason = TPM_REASON_DEVICE;

	/* The value made from the PIN is needed no more. */
	pk_crypto_wipe(work->job.secret, sizeof(work->job.secret));

	/* A reason's word. */
	if (reason != TPM_REASON_NONE) {
		word = tpm_reason_word(reason);
		status = tpm_answer_fail(word);
		return status;
	}

	/* The signature held: the account's user ID. */
	(void)snprintf(fields, sizeof(fields), "uid=%u", (unsigned)uid);
	status = tpm_answer_ok(fields);
	return status;
}

/*
 * Finds the account of a sign-in and its line, and makes the value from the
 * PIN into the job.  Returns NULL with the user ID, or the word of the failure;
 * no chip is claimed for any of these.
 */
static const char *
main_prepare(
	struct tpm_work *work,
	const char *name,
	const char *pin,
	uid_t *uid)
{
	struct tpm_account account;
	const char *word;
	int error;

	/* The account of the name, which may sign in. */
	error = tpm_account_find(name, &account);
	if (error == ENOENT)
		return "no-such-user";
	if (error != 0) {
		word = tpm_reason_word(TPM_REASON_DEVICE);
		return word;
	}

	/* Locked, expired or a system's account. */
	if (!account.usable)
		return "locked-account";

	/* The file, which must be readable and root's alone. */
	error = tpm_store_load();
	if (error != 0)
		return "internal";

	/* Its line of the key; one that does not read is a key this system cannot open. */
	error = tpm_store_line(name, account.uid, &main_line);
	if (error == ENOENT)
		return "not-enrolled";
	if (error != 0) {
		word = tpm_reason_word(TPM_REASON_CHIP_GONE);
		return word;
	}

	/* The value that opens the key. */
	error = tpm_secret_make(account.uid, pin, work->job.secret);
	if (error != 0) {
		word = tpm_reason_word(TPM_REASON_DEVICE);
		return word;
	}

	/* Succeeded: the job can be done. */
	*uid = account.uid;
	return NULL;
}

/* Makes one try with the chip: TPM_REASON_NONE when the signature of this try's challenge held, else the reason. */
static int
main_try(
	struct tpm_work *work)
{
	int reason;

	/* The chip, a new challenge and the helper. */
	reason = tpm_work_start(work, TPM_CLAIM_MS, TPM_SIGN_MS);
	if (reason != TPM_REASON_NONE)
		return reason;

	/* What the helper answers. */
	reason = main_records(work);

	/* A helper still at work ends by itself; it is not waited for. */
	tpm_helper_finish(&work->helper);

	/* The try's outcome. */
	return reason;
}

/*
 * Reads the helper's records until the answer of a sign-in.  Whether the
 * signature was asked for decides what a missing or a wrong answer means:
 * after it, the try must count, and before it, it must not.
 */
static int
main_records(
	struct tpm_work *work)
{
	struct tpm_record record;
	int asked;
	int reason;
	int error;

	/* Record by record until the answer. */
	asked = 0;
	for (;;) {
		/* A helper that ends, a time that is over or a record that does not read. */
		error = tpm_helper_read(&work->helper, &record, work->deadline_ms);
		if (error != 0)
			break;

		/* What the helper says. */
		switch (record.kind) {
		case TPM_RECORD_SIGNING:
			/* The signature is asked for once. */
			if (asked)
				return TPM_REASON_INTERNAL;
			asked = 1;
			break;
		case TPM_RECORD_SIGNED:
			/* A signature that was never asked for is none. */
			if (!asked)
				return TPM_REASON_DEVICE;
			reason = main_check(work, &record.signature);
			return reason;
		case TPM_RECORD_FAIL:
			reason = main_failed(record.reason, asked);
			return reason;
		default:
			reason = main_lost(asked);
			return reason;
		}
	}

	/* No answer came. */
	reason = main_lost(asked);
	return reason;
}

/* Gives the reason of a failure that the helper told, by whether the signature was asked for. */
static int
main_failed(
	int reason,
	int asked)
{
	/* After the signature was asked for, only the chip's refusal of the value is known. */
	if (asked) {
		if (reason == TPM_REASON_BAD_SECRET)
			return reason;
		return TPM_REASON_INTERNAL;
	}

	/* Before it the chip judged no PIN, so no word that counts a try may be given. */
	if (reason == TPM_REASON_BAD_SECRET)
		return TPM_REASON_DEVICE;
	if (reason == TPM_REASON_INTERNAL)
		return TPM_REASON_DEVICE;

	/* The helper's reason. */
	return reason;
}

/* Gives the reason of a talk with the helper that broke off, by whether the signature was asked for. */
static int
main_lost(
	int asked)
{
	/* Nobody knows what the chip saw. */
	if (asked)
		return TPM_REASON_INTERNAL;

	/* The chip judged nothing. */
	return TPM_REASON_DEVICE;
}

/* Checks the signature of this try's challenge with the public key of the account's line. */
static int
main_check(
	struct tpm_work *work,
	const struct tpm2_signature *signature)
{
	struct pk_crypto_part part;
	uint8_t hash[PK_SHA256_SIZE];
	int error;

	/* What was to be signed. */
	part.data = work->job.challenge;
	part.size = sizeof(work->job.challenge);
	error = pk_crypto_sha256(&part, 1U, hash);
	if (error != 0)
		return TPM_REASON_INTERNAL;

	/* The proof that the key of the line signed it. */
	error = tpm2_signature_check(&work->job.line->public_part, hash, signature);
	if (error != 0)
		return TPM_REASON_INTERNAL;

	/* Succeeded: the account's own key signed. */
	return TPM_REASON_NONE;
}
