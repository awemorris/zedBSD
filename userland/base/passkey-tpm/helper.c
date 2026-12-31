/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's helper (tpm.h): the process without rights that speaks to the
 * chip, and the root side's end of its pipes.
 *
 * The helper is a child of passkey-tpm, so it has the job and the claimed
 * node by the fork.  It becomes _passkey inside the empty root /var/empty and
 * holds nothing but /dev/null as its standard descriptors, the node and the
 * two pipes: what reads the chip's answers can neither read a file nor reach
 * the network, and can do no worse than fail.  It ends by itself, by its
 * alarm at the latest.
 */

#include "tpm.h"

#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

/* The account the helper becomes, and the room for its entry. */
#define HELPER_ACCOUNT		"_passkey"
#define HELPER_ACCOUNT_BUFFER	1024U

static int helper_account(uid_t *uid, gid_t *gid);
static void helper_run(struct tpm_job *job, int from_main, int to_main, uid_t uid, gid_t gid);
static int helper_sandbox(struct tpm_job *job, int from_main, int to_main, uid_t uid, gid_t gid);
static void helper_close_others(int node, int from_main, int to_main);
static unsigned helper_seconds(int kind);

/*
 * Starts the helper with a job and closes the caller's descriptor of the node.
 */
int
tpm_helper_start(
	struct tpm_helper *helper,
	struct tpm_job *job)
{
	int from_child[2];
	int to_child[2];
	uid_t uid;
	gid_t gid;
	pid_t child;
	int result;
	int error;

	/* No process and no pipe until all of it started. */
	helper->process = -1;
	helper->from_helper = -1;
	helper->to_helper = -1;

	/* Finds whom the helper becomes. */
	error = helper_account(&uid, &gid);
	if (error != 0) {
		tpm2_node_close(&job->node);
		return error;
	}

	/* The pipe the helper writes its records on. */
	result = pipe(from_child);
	if (result != 0) {
		error = errno;
		tpm2_node_close(&job->node);
		return error;
	}

	/* The pipe the helper reads the go from. */
	result = pipe(to_child);
	if (result != 0) {
		error = errno;
		(void)close(from_child[0]);
		(void)close(from_child[1]);
		tpm2_node_close(&job->node);
		return error;
	}

	/* The helper, with nothing of the root side's output waiting to be written twice. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0) {
		error = errno;
		(void)close(from_child[0]);
		(void)close(from_child[1]);
		(void)close(to_child[0]);
		(void)close(to_child[1]);
		tpm2_node_close(&job->node);
		return error;
	}

	/* The child closes the root side's ends, or it would not see the root side close; it never comes back. */
	if (child == 0) {
		(void)close(from_child[0]);
		(void)close(to_child[1]);
		helper_run(job, to_child[0], from_child[1], uid, gid);
		_exit(2);
	}

	/* The root side keeps its own ends and gives the node to the helper alone. */
	(void)close(from_child[1]);
	(void)close(to_child[0]);
	tpm2_node_close(&job->node);

	/* The caller talks to the helper through these. */
	helper->process = child;
	helper->from_helper = from_child[0];
	helper->to_helper = to_child[1];

	/* Succeeded: the helper runs, and the job's secret stays with the caller. */
	return 0;
}

/*
 * Reads one record from the helper, until deadline_ms at the latest.
 */
int
tpm_helper_read(
	struct tpm_helper *helper,
	struct tpm_record *record,
	uint64_t deadline_ms)
{
	uint8_t bytes[TPM_RECORD_SIZE];
	struct pollfd wait;
	uint64_t now;
	uint64_t left;
	size_t used;
	ssize_t got;
	int ready;
	int error;

	/* A record arrives whole or in pieces; a part that has arrived is taken even after the deadline. */
	used = 0U;
	while (used < sizeof(bytes)) {
		/* What is left of the time, in what poll() takes. */
		now = tpm_now_ms();
		left = 0U;
		if (deadline_ms > now)
			left = deadline_ms - now;
		if (left > (uint64_t)INT_MAX)
			left = (uint64_t)INT_MAX;

		/* Waits for more from the helper. */
		wait.fd = helper->from_helper;
		wait.events = POLLIN;
		wait.revents = 0;
		ready = poll(&wait, 1, (int)left);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			return errno;
		if (ready == 0)
			return ETIMEDOUT;

		/* Takes it; an end of the pipe is a helper that ended. */
		got = read(helper->from_helper, bytes + used, sizeof(bytes) - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return errno;
		if (got == 0)
			return EPIPE;
		used += (size_t)got;
	}

	/* The record is read by the rules, which refuse one that does not fit them. */
	error = tpm_record_read(bytes, record);
	if (error != 0)
		return error;

	/* Succeeded: the record is the caller's. */
	return 0;
}

/*
 * Lets an enrolment that waits after TPM_RECORD_PARENT go on.
 */
int
tpm_helper_go(
	struct tpm_helper *helper)
{
	uint8_t bytes[TPM_RECORD_SIZE];
	struct tpm_record record;
	struct sigaction ignore;
	struct sigaction previous;
	size_t sent;
	ssize_t wrote;
	int result;
	int error;

	/* A record of the go has no fields. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_GO;
	error = tpm_record_write(&record, bytes);
	if (error != 0)
		return error;

	/* A helper that is gone must give EPIPE and not a signal that ends the root side. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	(void)sigemptyset(&ignore.sa_mask);
	result = sigaction(SIGPIPE, &ignore, &previous);
	if (result != 0)
		return errno;

	/* Writes the record whole. */
	error = 0;
	sent = 0U;
	while (sent < sizeof(bytes)) {
		wrote = write(helper->to_helper, bytes + sent, sizeof(bytes) - sent);
		if (wrote < 0 && errno == EINTR)
			continue;
		if (wrote < 0) {
			error = errno;
			break;
		}

		sent += (size_t)wrote;
	}

	/* Puts the caller's handling of the signal back. */
	(void)sigaction(SIGPIPE, &previous, NULL);

	/* Reports why the helper could not be told. */
	if (error != 0)
		return error;

	/* Succeeded: the helper goes on. */
	return 0;
}

/*
 * Closes the helper's pipes, which stops a helper that waits for the root side.
 */
void
tpm_helper_finish(
	struct tpm_helper *helper)
{
	/* The reading end first, so that a helper that sees the other end close gets EPIPE when it writes. */
	if (helper->from_helper >= 0) {
		(void)close(helper->from_helper);
		helper->from_helper = -1;
	}

	/* The writing end; the helper's read ends. */
	if (helper->to_helper >= 0) {
		(void)close(helper->to_helper);
		helper->to_helper = -1;
	}
}

/* Looks up the IDs of the account _passkey; ENOENT when there is none, or it is root. */
static int
helper_account(
	uid_t *uid,
	gid_t *gid)
{
	struct passwd account;
	struct passwd *found;
	char buffer[HELPER_ACCOUNT_BUFFER];
	int error;

	/* Its entry; a lookup that fails leaves no account to become. */
	found = NULL;
	error = getpwnam_r(HELPER_ACCOUNT, &account, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL)
		return ENOENT;

	/* A helper must not be root. */
	if (account.pw_uid == 0)
		return ENOENT;

	/* Succeeded: its IDs. */
	*uid = account.pw_uid;
	*gid = account.pw_gid;
	return 0;
}

/* Sandboxes the child, does the job and ends; it never returns. */
static void
helper_run(
	struct tpm_job *job,
	int from_main,
	int to_main,
	uid_t uid,
	gid_t gid)
{
	struct sigaction ignore;
	int error;

	/* A root side that closed its end gives EPIPE, not a signal that ends the helper in the middle of its work. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	(void)sigemptyset(&ignore.sa_mask);
	(void)sigaction(SIGPIPE, &ignore, NULL);

	/* Gives up everything but the node and the pipes; without that the chip is not spoken to. */
	error = helper_sandbox(job, from_main, to_main, uid, gid);
	if (error != 0) {
		pk_crypto_wipe(job->secret, sizeof(job->secret));
		_exit(2);
	}

	/* The job, which sends its records; its secret goes with it. */
	tpm_chip_run(job, from_main, to_main);
	pk_crypto_wipe(job->secret, sizeof(job->secret));

	/* _exit, so that what the root side's stdio holds is not written twice. */
	_exit(0);
}

/*
 * Gives up everything but the node and the pipes: the standard descriptors on
 * /dev/null and no other descriptor, no core file, a descriptor limit of the
 * ones held, an alarm, the empty root (no program to start in it), _passkey's
 * group and user, and the job's memory locked.  Returns 0 or an errno value.
 */
static int
helper_sandbox(
	struct tpm_job *job,
	int from_main,
	int to_main,
	uid_t uid,
	gid_t gid)
{
	struct sigaction ending;
	struct rlimit none;
	struct rlimit files;
	struct rlimit current;
	sigset_t alarms;
	rlim_t used;
	unsigned seconds;
	int descriptor;
	int result;

	/* Nothing read from or written to the root side's own standard descriptors. */
	descriptor = open("/dev/null", O_RDWR);
	if (descriptor < 0)
		return errno;
	result = dup2(descriptor, 0);
	if (result < 0)
		return errno;
	result = dup2(descriptor, 1);
	if (result < 0)
		return errno;
	result = dup2(descriptor, 2);
	if (result < 0)
		return errno;

	/* The opened one is closed unless it took the place of a standard one. */
	if (descriptor > 2)
		(void)close(descriptor);

	/* What the root side left open beyond them is not the helper's. */
	helper_close_others(job->node.descriptor, from_main, to_main);

	/* The descriptors held: the three standard ones, the node and the two pipes. */
	used = 3U;
	if (job->node.descriptor > 2)
		used++;
	if (from_main > 2)
		used++;
	if (to_main > 2)
		used++;

	/* No core file, which would hold the secret. */
	none.rlim_cur = 0;
	none.rlim_max = 0;
	result = setrlimit(RLIMIT_CORE, &none);
	if (result != 0)
		return errno;

	/* No further descriptor than the ones held. */
	result = getrlimit(RLIMIT_NOFILE, &current);
	if (result != 0)
		return errno;

	/* A limit is never set above the hard one. */
	if (used > current.rlim_max)
		used = current.rlim_max;
	files.rlim_cur = used;
	files.rlim_max = used;
	result = setrlimit(RLIMIT_NOFILE, &files);
	if (result != 0)
		return errno;

	/* The helper's own end: the alarm's signal ends it, whatever the root side did with it. */
	memset(&ending, 0, sizeof(ending));
	ending.sa_handler = SIG_DFL;
	(void)sigemptyset(&ending.sa_mask);
	result = sigaction(SIGALRM, &ending, NULL);
	if (result != 0)
		return errno;
	(void)sigemptyset(&alarms);
	(void)sigaddset(&alarms, SIGALRM);
	result = sigprocmask(SIG_UNBLOCK, &alarms, NULL);
	if (result != 0)
		return errno;
	seconds = helper_seconds(job->kind);
	(void)alarm(seconds);

	/* The empty root. */
	result = chroot("/var/empty");
	if (result != 0)
		return errno;
	result = chdir("/");
	if (result != 0)
		return errno;

	/* _passkey's group alone, then its user (root cannot come back). */
	result = setgroups(1U, &gid);
	if (result != 0)
		return errno;
	result = setgid(gid);
	if (result != 0)
		return errno;
	result = setuid(uid);
	if (result != 0)
		return errno;

	/* The job holds the secret: it is kept out of swap, which a fork does not inherit; without it the job goes on. */
	(void)mlock(job, sizeof(*job));

	/* Succeeded: the helper holds nothing else. */
	return 0;
}

/* Closes every descriptor from 3 on but the node's and the two pipes'. */
static void
helper_close_others(
	int node,
	int from_main,
	int to_main)
{
	int highest;
	int descriptor;

	/* The highest of the three. */
	highest = 2;
	if (node > highest)
		highest = node;
	if (from_main > highest)
		highest = from_main;
	if (to_main > highest)
		highest = to_main;

	/* The ones between them. */
	for (descriptor = 3; descriptor < highest; descriptor++) {
		/* One of the three stays. */
		if (descriptor == node ||
		    descriptor == from_main ||
		    descriptor == to_main)
			continue;

		(void)close(descriptor);
	}

	/* All above them. */
	(void)closefrom(highest + 1);
}

/* Gives the seconds after which the helper ends: its job's time and its cleaning up. */
static unsigned
helper_seconds(
	int kind)
{
	unsigned milliseconds;

	/* Signing in, unless the job is another. */
	milliseconds = TPM_SIGN_MS;
	if (kind == TPM_JOB_ENROLL)
		milliseconds = TPM_ENROLL_MS;
	if (kind == TPM_JOB_STATE)
		milliseconds = TPM_STATE_MS;

	/* The alarm counts whole seconds. */
	return (milliseconds + TPM_CLEANUP_MS) / 1000U;
}
