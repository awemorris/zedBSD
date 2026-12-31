/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /usr/libexec/passkey-tpm (docs/architecture/security.md, "Login
 * authentication", "The Secure PIN"): the PIN that a key in the machine's
 * TPM 2.0 checks, started by /usr/sbin/passkey with the same request.
 *
 *   main.c    the request, the start of a piece of work with the chip, and
 *             auth: the challenge and the check of the signature (root)
 *   enroll.c  enroll-tpm and make-line: a new key and its line (root)
 *   state.c   chip-state (root)
 *   store.c   the account, its line of /etc/passkey and the file (root)
 *   helper.c  the helper's process: its start, its empty root and the root
 *             side's end of its pipes
 *   chip.c    what the helper does: as _passkey, with the chip's node and its
 *             pipes only, it speaks to the chip through libsecurity and sends
 *             back records of fixed length
 *   wire.c    the pure parts: the value made from a PIN, the account's line,
 *             the helper's records (the host test runs them alone)
 *
 * The requests, one line on the standard input, its fields as passkey's:
 *
 *   auth NAME pin PIN            checks the PIN
 *   enroll-tpm NAME PIN CHIP     makes the key and writes the account's line in
 *                                the place of its hashed PIN; CHIP is "same",
 *                                or "changed" when the user was told that the
 *                                chip is another one and goes on
 *   make-line NAME UID PIN       makes the key and answers its line, without
 *                                reading or changing any file: for the
 *                                installer, whose account is in another root
 *   chip-state NAME              what the chip is and can do
 *
 * The answers, one line on the standard output:
 *
 *   ok uid=N                     auth, enroll-tpm
 *   ok line=LINE                 make-line
 *   ok uid=N chip=none|ready|owned|locked|unfit|silent
 *      key=none|match|gone|unknown owner-auth=0|1 lockout-auth=0|1 weak=0|1
 *      tries=N max=N interval=N  chip-state, one line
 *   fail REASON                  one of TPM_REASON_*'s words
 *
 * The signature is the proof: main.c makes the challenge itself and checks
 * the signature with the public key of the account's line.  That the helper
 * or the chip says "right" means nothing.
 */

#ifndef USERLAND_BASE_PASSKEY_TPM_H
#define USERLAND_BASE_PASSKEY_TPM_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "userland/base/libsecurity/device.h"
#include "userland/base/libsecurity/tpm2.h"

/* The sizes of the challenge, of the value made from the PIN, and of the parent key's digest. */
#define TPM_CHALLENGE_SIZE	32U
#define TPM_SECRET_SIZE		32U
#define TPM_PARENT_SIZE		PK_SHA256_SIZE

/* The longest line of an account, with its NUL, and the date's room in it. */
#define TPM_LINE_MAX		2048U
#define TPM_DATE_MAX		16U

/*
 * The times, in milliseconds.
 *
 * Signing in: sessiond waits 10 seconds for passkey and then counts a wrong
 * try, so everything must be answered before that.  The claim is waited for
 * at most CLAIM; from the claim to the answer of the signature SIGN; and
 * main.c answers ANSWER after its start whether the helper has ended or not.
 * The helper's cleaning up (CLEANUP: the cancelling of a command and the end
 * of the claim) goes on behind the answer.
 *
 * The enrolment and make-line may take ENROLL, the claim's wait included.
 * chip-state gives the chip back STATE after the claim, with key=unknown when
 * the parent key was not made by then.
 *
 * SPARE is what the helper wants to have left before it asks for a signature:
 * a command given up after it was sent may have shown the chip a wrong PIN, so
 * it is not sent when it could not be answered in time.  It also is the time
 * main.c has for reading that the signature was asked for.  CLOSE is the
 * helper's time for unloading what it loaded, after its last record.  FILE is
 * what an enrolment keeps for the change of /etc/passkey, whose lock may be
 * waited for.
 */
#define TPM_CLAIM_MS		3000U
#define TPM_SIGN_MS		4000U
#define TPM_ANSWER_MS		7500U
#define TPM_SIGN_SPARE_MS	500U
#define TPM_CLOSE_MS		1000U
#define TPM_CLEANUP_MS		4000U
#define TPM_ENROLL_CLAIM_MS	6000U
#define TPM_ENROLL_MS		35000U
#define TPM_ENROLL_FILE_MS	6000U
#define TPM_STATE_MS		2000U

/* What the helper is asked to do. */
#define TPM_JOB_SIGN		1
#define TPM_JOB_ENROLL		2
#define TPM_JOB_STATE		3

/*
 * The reasons of a "fail", the helper's records carry the number and wire.c
 * has the words.  The words after which sessiond must not count a try are the
 * ones where the chip did not judge the PIN.
 *
 *   BAD_SECRET    bad-secret          the PIN is wrong; counted
 *   INTERNAL      internal            after the signature was asked for, nobody
 *                                     knows; counted, or whoever drops answers
 *                                     would have tries without end
 *   CHIP_GONE     chip-gone           no node, or the key does not open though
 *                                     the parent is the same; may come back
 *   CHIP_CHANGED  chip-changed        the parent's digest differs from the
 *                                     line's: cleared, replaced, or another
 *                                     machine; never comes back
 *   CHIP_LOCKED   chip-locked         too many wrong tries, here or in another
 *                                     system of the machine
 *   CHIP_OWNED    chip-owned          another system locked the owner
 *   CHIP_UNFIT    chip-unfit          the chip cannot do it; enrolment only
 *   CHIP_NONE     chip-none           no TPM 2.0; enrolment only
 *   CHANGED       changed-meanwhile   the account changed during the enrolment
 *   DEVICE        device              the chip does not answer as it should
 *   BUSY          busy                another program holds the chip
 *   AGAIN         device              the machine went to sleep or came back
 *                                     before the signature was asked for: a
 *                                     sign-in starts once more from the
 *                                     beginning, and then it is DEVICE
 *
 * At a sign-in TPM2_RESULT_UNFIT is DEVICE, since the same chip made the key.
 */
#define TPM_REASON_NONE		0
#define TPM_REASON_BAD_SECRET	1
#define TPM_REASON_INTERNAL	2
#define TPM_REASON_CHIP_GONE	3
#define TPM_REASON_CHIP_CHANGED	4
#define TPM_REASON_CHIP_LOCKED	5
#define TPM_REASON_CHIP_OWNED	6
#define TPM_REASON_CHIP_UNFIT	7
#define TPM_REASON_CHIP_NONE	8
#define TPM_REASON_CHANGED	9
#define TPM_REASON_DEVICE	10
#define TPM_REASON_BUSY		11
#define TPM_REASON_AGAIN	12
#define TPM_REASON_MAX		12

/*
 * The records between the two processes: always TPM_RECORD_SIZE bytes with
 * every field at its own place, so that neither side reads a length the other
 * chose.  Numbers are big endian; a field the kind does not use is zero.
 *
 *	offset	size
 *	0	1	the version
 *	1	1	the kind
 *	2	1	the reason, 0 unless the kind is FAIL
 *	3	1	zero
 *	4	32	the parent's digest
 *	36	32	the signature's r
 *	68	32	the signature's s
 *	100	24	tries, max, interval, owner_auth, lockout_auth and
 *			owner_enabled, 4 bytes each
 *	124	2	the public part's size
 *	126	2	the private part's size
 *	128	128	the public part
 *	256	512	the private part
 *	768	256	zeros
 *
 *   PARENT   helper to main  the parent key's digest; an enrolment waits here
 *   GO       main to helper  go on; without it (or at the end of the pipe) the
 *                            helper stops, having sent the chip nothing that
 *                            comes from the PIN
 *   MADE     helper to main  the key's two parts and the signature
 *   SIGNED   helper to main  the signature
 *   STATE    helper to main  the count of tries and the settings; PARENT or
 *                            FAIL follows when the job has a line
 *   FAIL     helper to main  the reason; the last record
 *   SIGNING  helper to main  at a sign-in, right before the signature is
 *                            asked for: when no answer comes after it, the
 *                            try counts (INTERNAL), and before it, it does
 *                            not (DEVICE)
 */
#define TPM_RECORD_SIZE		1024U
#define TPM_RECORD_VERSION	1U
#define TPM_RECORD_PARENT	1U
#define TPM_RECORD_GO		2U
#define TPM_RECORD_MADE		3U
#define TPM_RECORD_SIGNED	4U
#define TPM_RECORD_STATE	5U
#define TPM_RECORD_FAIL		6U
#define TPM_RECORD_SIGNING	7U

/*
 * An account's line of /etc/passkey:
 *
 *	name:uid:tpm:1:o:PARENT:PUBLIC:PRIVATE:date
 *
 * 1 is the version of the templates and of tpm_secret_make(), o the way to
 * the parent key (TPM2_CreatePrimary under the owner, the only one).  PARENT
 * is the SHA-256 of the parent's public part, PUBLIC and PRIVATE the whole
 * TPM2B_PUBLIC and TPM2B_PRIVATE, all base64url without padding.  A line with
 * another version or way does not read and is chip-gone at a sign-in; an
 * enrolment cannot compare it, so there it is chip-changed.
 */
struct tpm_line {
	uid_t uid;
	uint8_t parent[TPM_PARENT_SIZE];
	struct tpm2_public public_part;
	struct tpm2_private private_part;
	char date[TPM_DATE_MAX];
};

/*
 * What the helper gets, by the fork: secret is the value made from the PIN,
 * which leads back to the PIN in no time and is handled like it; challenge is
 * main.c's; line is the account's for TPM_JOB_SIGN, NULL for an enrolment, and
 * for TPM_JOB_STATE the account's, or NULL when no parent key is to be made.
 *
 * device's context points into the job, so a job is never copied.
 */
struct tpm_job {
	int kind;
	uint8_t secret[TPM_SECRET_SIZE];
	uint8_t challenge[TPM_CHALLENGE_SIZE];
	const struct tpm_line *line;
	struct tpm2_node node;
	struct tpm2_device device;
};

/* A record taken apart; only the fields of its kind are filled, the others are zero. */
struct tpm_record {
	unsigned kind;
	int reason;
	uint8_t parent[TPM_PARENT_SIZE];
	uint8_t public_part[TPM2_PUBLIC_MAX];
	size_t public_size;
	uint8_t private_part[TPM2_PRIVATE_MAX];
	size_t private_size;
	struct tpm2_signature signature;
	struct tpm2_lockout lockout;
};

/*
 * The helper as main.c sees it: its process and the two pipes' ends, reading
 * from it and writing to it.
 */
struct tpm_helper {
	pid_t process;
	int from_helper;
	int to_helper;
};

/*
 * A piece of work with the chip, from the claim to the last record (main.c's
 * tpm_work_start()).  The caller fills job.kind, job.secret and job.line, and
 * deadline_ms (CLOCK_MONOTONIC), by which it stops waiting for the chip.  The
 * one object lies in locked memory, and main.c wipes it before the program
 * ends.
 */
struct tpm_work {
	struct tpm_job job;
	struct tpm_helper helper;
	uint64_t deadline_ms;
};

/*
 * An account as the system's files have it (store.c): its user ID, whether it
 * may sign in (a person's, neither locked nor expired, with a password or
 * with "*passkey", which stands for none), and the SHA-256 of its shadow
 * field.
 */
struct tpm_account {
	uid_t uid;
	int usable;
	uint8_t shadow[PK_SHA256_SIZE];
};

/*
 * Makes the value that opens the key from the account and the PIN (wire.c):
 * SHA-256("zedBSD passkey-tpm 1" with its NUL || uid, 4 bytes big endian ||
 * the PIN's characters), with the lowest bit of the last byte set.
 *
 * The size is always 32 bytes, since the size of an encrypted value can be
 * seen on the way to the chip.  The bit keeps the last byte from being zero:
 * the chip drops zeros at the end of a secret, and the two sides would then
 * compute with different ones.  It is no slow hash: only the chip can tell
 * whether a value is right, and the chip counts.
 */
int tpm_secret_make(uid_t uid, const char *pin, uint8_t *secret);

/* Writes an account's line without its newline, and takes one apart again (wire.c); EINVAL for one that does not read. */
int tpm_line_write(const char *name, const struct tpm_line *line, char *text, size_t capacity);
int tpm_line_read(const char *text, struct tpm_line *line);

/* Makes the TPM_RECORD_SIZE bytes of a record and takes them apart again (wire.c); EINVAL for one that does not read. */
int tpm_record_write(const struct tpm_record *record, uint8_t *bytes);
int tpm_record_read(const uint8_t *bytes, struct tpm_record *record);

/* Gives a reason's word (wire.c); "internal" for a number that is none. */
const char *tpm_reason_word(int reason);

/* Gives CLOCK_MONOTONIC in milliseconds, which every deadline here is measured by (wire.c). */
uint64_t tpm_now_ms(void);

/*
 * Starts the helper with a job and closes the caller's descriptor of the node,
 * on every way out (helper.c).  The child has no standard input or output, so
 * that passkey's caller never waits for it; it becomes _passkey in /var/empty
 * with passkey-fido2's sandbox, does the job (tpm_chip_run()), and ends by
 * itself TPM_CLEANUP_MS after the job's time at the latest.  The job's secret
 * stays with the caller, who may have to start once more.  Returns 0 or an
 * errno value; ENOENT when there is no account _passkey.
 */
int tpm_helper_start(struct tpm_helper *helper, struct tpm_job *job);

/* Reads one record from the helper until deadline_ms (CLOCK_MONOTONIC); ETIMEDOUT, EPIPE when it ended, or EINVAL. */
int tpm_helper_read(struct tpm_helper *helper, struct tpm_record *record, uint64_t deadline_ms);

/* Lets an enrolment that waits after TPM_RECORD_PARENT go on. */
int tpm_helper_go(struct tpm_helper *helper);

/* Closes the pipes, which stops a helper that waits, and does not wait for its end; may be called twice. */
void tpm_helper_finish(struct tpm_helper *helper);

/*
 * Does the helper's job on the claimed chip and sends its records on to_main
 * (chip.c).  The answer is sent before anything is unloaded, and the secret is
 * wiped as soon as the last command that needs it was made.  Leaves nothing
 * loaded in the chip and changes nothing in it.
 */
void tpm_chip_run(struct tpm_job *job, int from_main, int to_main);

/*
 * Claims the chip, waiting for it claim_ms at most, makes a new challenge and
 * starts the helper, which has work_ms from the claim, and not longer than the
 * work's deadline (main.c).  The files' text is wiped before the helper is
 * made.  Returns TPM_REASON_NONE, or the reason with nothing left open:
 * CHIP_GONE without a chip, BUSY, AGAIN or DEVICE.
 */
int tpm_work_start(struct tpm_work *work, unsigned claim_ms, unsigned work_ms);

/* Writes "ok FIELDS" or "fail WORD" at once and returns the exit status for it, 0 or 1 (main.c). */
int tpm_answer_ok(const char *fields);
int tpm_answer_fail(const char *word);

/*
 * The other requests, each to its answer; the exit status is returned
 * (enroll.c, state.c).  started_ms is the program's start.  pin is wiped as
 * soon as the value was made from it.
 */
int tpm_enroll(struct tpm_work *work, const char *name, char *pin, const char *chip, uint64_t started_ms);
int tpm_make_line(struct tpm_work *work, const char *name, const char *uid, char *pin, uint64_t started_ms);
int tpm_state(struct tpm_work *work, const char *name, uint64_t started_ms);

/* Looks an account up (store.c): 0, or ENOENT when there is none of the name. */
int tpm_account_find(const char *name, struct tpm_account *account);

/*
 * /etc/passkey (store.c), read whole into store.c's own memory by
 * tpm_store_load(), which the others then look at; no file is an empty one.
 * It gives EPERM for a file that is not root's alone.
 *
 * tpm_store_line() gives the account's line of kind tpm: ENOENT when it has
 * none, or when it also has one of kind pin, which then is the PIN (it was
 * set later, by a system that did not know the kind tpm); EINVAL for one that
 * does not read.
 *
 * tpm_store_parent() compares a parent's digest with the lines of kind tpm of
 * all accounts but name: 0 when one has it, ENOENT when there is no such
 * line, EACCES when there are and none has it.
 *
 * tpm_store_mark() makes one hash of all that must not change while a key is
 * being made: the account's shadow field and its lines of kind pin and tpm.
 *
 * tpm_store_replace() writes the file once, with line in the place of the
 * account's lines of kind tpm and pin; EROFS for a file of a later version.
 * tpm_store_sweep() removes what a change cut off by a lost power left beside
 * the file, which may hold an old hash.  Both are called with the accounts'
 * lock held, after a tpm_store_load() under the same lock.
 */
int tpm_store_load(void);
int tpm_store_line(const char *name, uid_t uid, struct tpm_line *line);
int tpm_store_parent(const char *name, const uint8_t *parent);
int tpm_store_mark(const char *name, const struct tpm_account *account, uint8_t *mark);
int tpm_store_replace(const char *name, const char *line);
void tpm_store_sweep(void);
void tpm_store_wipe(void);

#endif
