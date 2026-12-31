/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of passkey-tpm's helper (userland/base/passkey-tpm/helper.c,
 * tpm.h): the start of the child and its sandbox, and the root side's end of
 * the pipes.
 *
 * The privileged calls of the sandbox, pipe() and fork() are the test's own
 * (tests/passkey-tpm-helper-host-test.sh gives helper.c a header for it), and
 * so is tpm_chip_run(), whose behaviour each case picks.  The child's calls
 * are written into memory that both processes share.
 */

#include "userland/base/passkey-tpm/tpm.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The IDs of the account _passkey of the test. */
#define TEST_UID	79
#define TEST_GID	80

/* How far behind a deadline a return may come, in milliseconds. */
#define TEST_LATE_MS	100U

/* The descriptors looked at when the open ones are counted. */
#define TEST_DESCRIPTORS	256

/* The calls of the sandbox, in the order they are made in; the values name them in the shared log. */
#define CALL_CHROOT	1
#define CALL_CHDIR	2
#define CALL_SETGROUPS	3
#define CALL_SETGID	4
#define CALL_SETUID	5
#define CALL_MLOCK	6
#define CALL_MAX	16

/* What the test's tpm_chip_run() does in a case. */
#define SCENE_OBSERVE	1
#define SCENE_SPLIT	2
#define SCENE_ECHO_GO	3
#define SCENE_SLEEP	4
#define SCENE_HALF_SLEEP	5
#define SCENE_BROKEN	6
#define SCENE_RETURN	7
#define SCENE_HALF_RETURN	8
#define SCENE_WAIT_END	9

/* What the helper did, written by the child and read by the test; it lies in memory shared by the two. */
struct test_log {
	int calls[CALL_MAX];
	int call_count;
	int chip_ran;

	/* At chroot(): whether 0 to 2 were /dev/null, the limits and the alarm. */
	int null_at_chroot;
	unsigned long files_at_chroot;
	unsigned long core_at_chroot;
	unsigned alarm_at_chroot;
	int chroot_path_right;
	int chdir_path_right;
	int groups_right;
	int gid_right;
	int uid_right;
	int locked_right;

	/* In the job: the open descriptors, the limits, the alarm, the signals and the secret. */
	int descriptors;
	int null_in_job;
	unsigned long files_in_job;
	unsigned long core_in_job;
	unsigned alarm_in_job;
	int alarm_default;
	int alarm_open;
	int secret_right;
	int read_result;
	int write_result;
	int write_errno;
};

/* The child's log, shared by both processes. */
static struct test_log *test_log;

/* What a case picks: the job's part, and the calls that fail; the child inherits them by the fork. */
static int test_scene;
static int test_fail_call;
static int test_account;
static int test_fail_pipe;
static int test_fail_fork;
static int test_pipe_count;

/* The address and size that mlock() must be called with in the child. */
static const void *test_job_address;

/* The number of failed checks. */
static int test_failures;

static void test_check(int condition, const char *text, int line);
static void test_call(int call);
static int test_is_null_device(int descriptor);
static int test_standard_null(void);
static unsigned test_alarm_left(void);
static int test_open_count(void);
static void test_job_init(struct tpm_job *job, int kind);
static void test_reset(void);
static void test_wait(pid_t process, int status_wanted);
static void test_write_all(int descriptor, const uint8_t *bytes, size_t size);
static void test_sleep_ms(unsigned milliseconds);
static void test_record(uint8_t *bytes, unsigned kind);
static void test_start_failures(void);
static void test_sandbox(void);
static void test_sandbox_failures(void);
static void test_reads(void);
static void test_go_and_finish(void);

#define CHECK(condition) test_check((condition), #condition, __LINE__)

/* Stands for chroot(): records what was in place before it. */
int
test_chroot(
	const char *path)
{
	struct rlimit files;
	struct rlimit core;
	int same;

	test_call(CALL_CHROOT);
	test_log->null_at_chroot = test_standard_null();
	(void)getrlimit(RLIMIT_NOFILE, &files);
	(void)getrlimit(RLIMIT_CORE, &core);
	test_log->files_at_chroot = (unsigned long)files.rlim_max;
	test_log->core_at_chroot = (unsigned long)core.rlim_max;
	test_log->alarm_at_chroot = test_alarm_left();
	same = strcmp(path, "/var/empty");
	test_log->chroot_path_right = same == 0;
	if (test_fail_call == CALL_CHROOT) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

/* Stands for chdir(). */
int
test_chdir(
	const char *path)
{
	int same;

	test_call(CALL_CHDIR);
	same = strcmp(path, "/");
	test_log->chdir_path_right = same == 0;
	if (test_fail_call == CALL_CHDIR) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

/* Stands for setgroups(): one group, _passkey's. */
int
test_setgroups(
	size_t count,
	const gid_t *list)
{
	test_call(CALL_SETGROUPS);
	test_log->groups_right = 0;
	if (count == 1U && list[0] == TEST_GID)
		test_log->groups_right = 1;
	if (test_fail_call == CALL_SETGROUPS) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

/* Stands for setgid(). */
int
test_setgid(
	gid_t gid)
{
	test_call(CALL_SETGID);
	test_log->gid_right = gid == TEST_GID;
	if (test_fail_call == CALL_SETGID) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

/* Stands for setuid(). */
int
test_setuid(
	uid_t uid)
{
	test_call(CALL_SETUID);
	test_log->uid_right = uid == TEST_UID;
	if (test_fail_call == CALL_SETUID) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

/* Stands for getpwnam_r(): _passkey as the case picks it. */
int
test_getpwnam_r(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size,
	struct passwd **result)
{
	int same;

	(void)buffer;
	(void)size;
	*result = NULL;
	same = strcmp(name, "_passkey");
	if (same != 0 || test_account == 1)
		return 0;
	if (test_account == 3)
		return EIO;

	memset(account, 0, sizeof(*account));
	account->pw_uid = TEST_UID;
	account->pw_gid = TEST_GID;
	if (test_account == 2)
		account->pw_uid = 0;
	*result = account;
	return 0;
}

/* Stands for mlock(): the job is what must be locked. */
int
test_mlock(
	const void *address,
	size_t size)
{
	test_call(CALL_MLOCK);
	test_log->locked_right = 0;
	if (address == test_job_address && size == sizeof(struct tpm_job))
		test_log->locked_right = 1;
	if (test_fail_call == CALL_MLOCK) {
		errno = ENOMEM;
		return -1;
	}

	return 0;
}

/* Stands for pipe(): the nth call may fail. */
int
test_pipe(
	int *descriptors)
{
	int result;

	test_pipe_count++;
	if (test_pipe_count == test_fail_pipe) {
		errno = EMFILE;
		return -1;
	}

	result = pipe(descriptors);
	return result;
}

/* Stands for fork(): may fail. */
pid_t
test_fork(
	void)
{
	pid_t child;

	if (test_fail_fork) {
		errno = EAGAIN;
		return -1;
	}

	child = fork();
	return child;
}

/* Stands for libsecurity's closing of the node: closes the descriptor the job holds. */
void
tpm2_node_close(
	struct tpm2_node *node)
{
	if (node->descriptor < 0)
		return;

	(void)close(node->descriptor);
	node->descriptor = -1;
}

/* Stands for the helper's work on the chip; what it does is the case's. */
void
tpm_chip_run(
	struct tpm_job *job,
	int from_main,
	int to_main)
{
	uint8_t bytes[TPM_RECORD_SIZE];
	struct tpm_record record;
	struct rlimit files;
	struct rlimit core;
	struct sigaction action;
	sigset_t mask;
	uint8_t secret[TPM_SECRET_SIZE];
	ssize_t got;
	ssize_t wrote;
	size_t used;
	int descriptor;
	int result;
	int error;
	int same;

	test_log->chip_ran = 1;
	switch (test_scene) {
	case SCENE_OBSERVE:
		/* What the job was given and what the sandbox left. */
		memset(secret, 0x5a, sizeof(secret));
		same = memcmp(job->secret, secret, sizeof(secret));
		test_log->secret_right = same == 0;
		for (descriptor = 0; descriptor < TEST_DESCRIPTORS; descriptor++) {
			result = fcntl(descriptor, F_GETFD);
			if (result != -1)
				test_log->descriptors++;
		}

		test_log->null_in_job = test_standard_null();
		(void)getrlimit(RLIMIT_NOFILE, &files);
		(void)getrlimit(RLIMIT_CORE, &core);
		test_log->files_in_job = (unsigned long)files.rlim_cur;
		test_log->core_in_job = (unsigned long)core.rlim_cur;
		test_log->alarm_in_job = test_alarm_left();
		(void)sigaction(SIGALRM, NULL, &action);
		test_log->alarm_default = action.sa_handler == SIG_DFL;
		(void)sigprocmask(SIG_BLOCK, NULL, &mask);
		result = sigismember(&mask, SIGALRM);
		test_log->alarm_open = result == 0;
		test_record(bytes, TPM_RECORD_SIGNING);
		test_write_all(to_main, bytes, sizeof(bytes));
		break;
	case SCENE_SPLIT:
		/* One record in two pieces. */
		test_record(bytes, TPM_RECORD_SIGNING);
		test_write_all(to_main, bytes, 500U);
		test_sleep_ms(100U);
		test_write_all(to_main, bytes + 500, sizeof(bytes) - 500U);
		break;
	case SCENE_ECHO_GO:
		/* Waits for the go, and sends it back. */
		used = 0U;
		while (used < sizeof(bytes)) {
			got = read(from_main, bytes + used, sizeof(bytes) - used);
			if (got <= 0)
				return;
			used += (size_t)got;
		}

		error = tpm_record_read(bytes, &record);
		if (error != 0 || record.kind != TPM_RECORD_GO)
			return;

		test_write_all(to_main, bytes, sizeof(bytes));
		break;
	case SCENE_SLEEP:
		/* Says nothing for a while. */
		test_sleep_ms(3000U);
		break;
	case SCENE_HALF_SLEEP:
		/* Stops in the middle of a record. */
		test_record(bytes, TPM_RECORD_SIGNING);
		test_write_all(to_main, bytes, 300U);
		test_sleep_ms(1000U);
		break;
	case SCENE_BROKEN:
		/* A record that does not read. */
		memset(bytes, 0xff, sizeof(bytes));
		test_write_all(to_main, bytes, sizeof(bytes));
		break;
	case SCENE_HALF_RETURN:
		/* Ends in the middle of a record. */
		test_record(bytes, TPM_RECORD_SIGNING);
		test_write_all(to_main, bytes, 300U);
		break;
	case SCENE_WAIT_END:
		/* Waits for the root side to close, then writes to it. */
		got = read(from_main, bytes, sizeof(bytes));
		test_log->read_result = (int)got;
		test_sleep_ms(50U);
		memset(bytes, 0, sizeof(bytes));
		wrote = write(to_main, bytes, sizeof(bytes));
		test_log->write_result = (int)wrote;
		test_log->write_errno = errno;
		break;
	default:
		break;
	}
}

/* Runs all the cases. */
int
main(
	void)
{
	void *shared;
	struct sigaction action;

	shared = mmap(NULL, sizeof(*test_log), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (shared == MAP_FAILED)
		return 1;
	test_log = shared;

	/* A write into a pipe nobody reads ends this process unless the code under test handles it. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	(void)sigaction(SIGPIPE, &action, NULL);

	test_start_failures();
	test_sandbox();
	test_sandbox_failures();
	test_reads();
	test_go_and_finish();

	if (test_failures != 0) {
		printf("%d check(s) failed\n", test_failures);
		return 1;
	}

	return 0;
}

/* Counts a failed check and says which. */
static void
test_check(
	int condition,
	const char *text,
	int line)
{
	if (condition)
		return;

	test_failures++;
	printf("line %d: %s\n", line, text);
	(void)fflush(stdout);
}

/* Appends a call to the shared log. */
static void
test_call(
	int call)
{
	if (test_log->call_count >= CALL_MAX)
		return;

	test_log->calls[test_log->call_count] = call;
	test_log->call_count++;
}

/* Tells whether a descriptor is /dev/null. */
static int
test_is_null_device(
	int descriptor)
{
	struct stat null_status;
	struct stat status;
	int result;

	result = stat("/dev/null", &null_status);
	if (result != 0)
		return 0;
	result = fstat(descriptor, &status);
	if (result != 0)
		return 0;

	return S_ISCHR(status.st_mode) && status.st_rdev == null_status.st_rdev;
}

/* Tells whether all of 0, 1 and 2 are /dev/null. */
static int
test_standard_null(
	void)
{
	int descriptor;
	int null;

	for (descriptor = 0; descriptor < 3; descriptor++) {
		null = test_is_null_device(descriptor);
		if (!null)
			return 0;
	}

	return 1;
}

/* Gives the seconds of the pending alarm, and leaves it set. */
static unsigned
test_alarm_left(
	void)
{
	unsigned left;

	left = alarm(0);
	(void)alarm(left);
	return left;
}

/* Counts the open descriptors. */
static int
test_open_count(
	void)
{
	int descriptor;
	int count;
	int result;

	count = 0;
	for (descriptor = 0; descriptor < TEST_DESCRIPTORS; descriptor++) {
		result = fcntl(descriptor, F_GETFD);
		if (result != -1)
			count++;
	}

	return count;
}

/* Fills a job as main.c would, with a stand-in node. */
static void
test_job_init(
	struct tpm_job *job,
	int kind)
{
	memset(job, 0, sizeof(*job));
	job->kind = kind;
	memset(job->secret, 0x5a, sizeof(job->secret));
	job->node.descriptor = open("/dev/null", O_RDONLY);
	test_job_address = job;
}

/* Puts the case's switches and the log back. */
static void
test_reset(
	void)
{
	memset(test_log, 0, sizeof(*test_log));
	test_scene = SCENE_RETURN;
	test_fail_call = 0;
	test_account = 0;
	test_fail_pipe = 0;
	test_fail_fork = 0;
	test_pipe_count = 0;
}

/* Collects the child and looks at how it ended. */
static void
test_wait(
	pid_t process,
	int status_wanted)
{
	pid_t waited;
	int status;

	status = -1;
	waited = waitpid(process, &status, 0);
	CHECK(waited == process);
	CHECK(WIFEXITED(status));
	CHECK(WEXITSTATUS(status) == status_wanted);
}

/* Writes bytes whole. */
static void
test_write_all(
	int descriptor,
	const uint8_t *bytes,
	size_t size)
{
	ssize_t wrote;
	size_t sent;

	sent = 0U;
	while (sent < size) {
		wrote = write(descriptor, bytes + sent, size - sent);
		if (wrote <= 0)
			return;
		sent += (size_t)wrote;
	}
}

/* Sleeps. */
static void
test_sleep_ms(
	unsigned milliseconds)
{
	(void)poll(NULL, 0, (int)milliseconds);
}

/* Makes the bytes of a record of a kind that has no fields. */
static void
test_record(
	uint8_t *bytes,
	unsigned kind)
{
	struct tpm_record record;
	int error;

	memset(&record, 0, sizeof(record));
	record.kind = kind;
	error = tpm_record_write(&record, bytes);
	CHECK(error == 0);
}

/* The starts that fail: the account, a pipe or fork; nothing stays open and no child is made. */
static void
test_start_failures(
	void)
{
	static struct tpm_job job;
	static const int account_cases[] = { 1, 2, 3 };
	struct tpm_helper helper;
	pid_t waited;
	int node;
	int before;
	int after;
	int error;
	int result;
	size_t index;

	/* No account _passkey, a root one, and a lookup that fails. */
	for (index = 0; index < sizeof(account_cases) / sizeof(account_cases[0]); index++) {
		test_reset();
		test_account = account_cases[index];
		before = test_open_count();
		test_job_init(&job, TPM_JOB_SIGN);
		node = job.node.descriptor;
		error = tpm_helper_start(&helper, &job);
		CHECK(error == ENOENT);
		CHECK(job.node.descriptor == -1);
		result = fcntl(node, F_GETFD);
		CHECK(result == -1);
		after = test_open_count();
		CHECK(after == before);
		waited = waitpid(-1, NULL, WNOHANG);
		CHECK(waited == -1 && errno == ECHILD);
	}

	/* The first pipe, the second one. */
	for (index = 1; index <= 2; index++) {
		test_reset();
		test_fail_pipe = (int)index;
		before = test_open_count();
		test_job_init(&job, TPM_JOB_SIGN);
		error = tpm_helper_start(&helper, &job);
		CHECK(error == EMFILE);
		CHECK(job.node.descriptor == -1);
		after = test_open_count();
		CHECK(after == before);
		CHECK(helper.from_helper == -1 && helper.to_helper == -1);
	}

	/* The fork. */
	test_reset();
	test_fail_fork = 1;
	before = test_open_count();
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == EAGAIN);
	CHECK(job.node.descriptor == -1);
	after = test_open_count();
	CHECK(after == before);
	waited = waitpid(-1, NULL, WNOHANG);
	CHECK(waited == -1 && errno == ECHILD);
}

/* The sandbox of each kind of job: its descriptors, limits, alarm and the order of its calls. */
static void
test_sandbox(
	void)
{
	static struct tpm_job job;
	static const int kinds[] = { TPM_JOB_SIGN, TPM_JOB_ENROLL, TPM_JOB_STATE };
	static const unsigned seconds[] = { 8U, 39U, 6U };
	static const int order[] = { CALL_CHROOT, CALL_CHDIR, CALL_SETGROUPS, CALL_SETGID, CALL_SETUID, CALL_MLOCK };
	struct tpm_helper helper;
	struct tpm_record record;
	struct sigaction ignored;
	struct sigaction previous;
	sigset_t alarms;
	sigset_t previous_mask;
	uint8_t secret[TPM_SECRET_SIZE];
	uint64_t now;
	int extra[4];
	int before;
	int after;
	int error;
	int same;
	int at;
	size_t index;
	size_t step;

	memset(secret, 0x5a, sizeof(secret));

	/* The root side ignores and blocks SIGALRM, which the helper must undo for its own time limit. */
	memset(&ignored, 0, sizeof(ignored));
	ignored.sa_handler = SIG_IGN;
	(void)sigaction(SIGALRM, &ignored, &previous);
	(void)sigemptyset(&alarms);
	(void)sigaddset(&alarms, SIGALRM);
	(void)sigprocmask(SIG_BLOCK, &alarms, &previous_mask);

	for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		test_reset();
		test_scene = SCENE_OBSERVE;

		/* Descriptors the caller holds besides the three of its own: none may reach the helper. */
		for (at = 0; at < 3; at++)
			extra[at] = open("/dev/null", O_RDONLY);
		extra[3] = dup2(extra[0], 200);

		before = test_open_count();
		test_job_init(&job, kinds[index]);
		error = tpm_helper_start(&helper, &job);
		CHECK(error == 0);
		if (error != 0)
			return;

		/* The root side holds two ends in place of the node, and keeps the secret. */
		CHECK(job.node.descriptor == -1);
		after = test_open_count();
		CHECK(after == before + 2);
		same = memcmp(job.secret, secret, sizeof(secret));
		CHECK(same == 0);

		now = tpm_now_ms();
		error = tpm_helper_read(&helper, &record, now + 3000U);
		CHECK(error == 0);
		CHECK(record.kind == TPM_RECORD_SIGNING);
		test_wait(helper.process, 0);
		tpm_helper_finish(&helper);
		for (at = 0; at < 4; at++)
			(void)close(extra[at]);

		/* What the job saw. */
		CHECK(test_log->chip_ran == 1);
		CHECK(test_log->secret_right == 1);
		CHECK(test_log->descriptors == 6);
		CHECK(test_log->null_in_job == 1);
		CHECK(test_log->files_in_job == 6UL);
		CHECK(test_log->core_in_job == 0UL);
		CHECK(test_log->alarm_in_job == seconds[index]);
		CHECK(test_log->alarm_default == 1);
		CHECK(test_log->alarm_open == 1);

		/* /dev/null, the limits and the alarm come before the empty root; then the group and the user. */
		CHECK(test_log->null_at_chroot == 1);
		CHECK(test_log->files_at_chroot == 6UL);
		CHECK(test_log->core_at_chroot == 0UL);
		CHECK(test_log->alarm_at_chroot == seconds[index]);
		CHECK(test_log->chroot_path_right == 1);
		CHECK(test_log->chdir_path_right == 1);
		CHECK(test_log->groups_right == 1);
		CHECK(test_log->gid_right == 1);
		CHECK(test_log->uid_right == 1);
		CHECK(test_log->locked_right == 1);
		CHECK(test_log->call_count == 6);
		for (step = 0; step < sizeof(order) / sizeof(order[0]); step++)
			CHECK(test_log->calls[step] == order[step]);
	}

	(void)sigprocmask(SIG_SETMASK, &previous_mask, NULL);
	(void)sigaction(SIGALRM, &previous, NULL);
}

/* A sandbox that fails: the job is not run, the helper ends with 2 and the root side reads the end. */
static void
test_sandbox_failures(
	void)
{
	static struct tpm_job job;
	static const int failing[] = { CALL_CHROOT, CALL_CHDIR, CALL_SETGROUPS, CALL_SETGID, CALL_SETUID };
	struct tpm_helper helper;
	struct tpm_record record;
	uint64_t now;
	int error;
	size_t index;

	for (index = 0; index < sizeof(failing) / sizeof(failing[0]); index++) {
		test_reset();
		test_fail_call = failing[index];
		test_job_init(&job, TPM_JOB_SIGN);
		error = tpm_helper_start(&helper, &job);
		CHECK(error == 0);
		if (error != 0)
			return;

		now = tpm_now_ms();
		error = tpm_helper_read(&helper, &record, now + 3000U);
		CHECK(error == EPIPE);
		test_wait(helper.process, 2);
		tpm_helper_finish(&helper);
		CHECK(test_log->chip_ran == 0);
	}

	/* Memory that cannot be locked does not stop the job. */
	test_reset();
	test_fail_call = CALL_MLOCK;
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	now = tpm_now_ms();
	error = tpm_helper_read(&helper, &record, now + 3000U);
	CHECK(error == EPIPE);
	test_wait(helper.process, 0);
	tpm_helper_finish(&helper);
	CHECK(test_log->chip_ran == 1);
}

/* The reading of records: in pieces, late, never, cut off and broken. */
static void
test_reads(
	void)
{
	static struct tpm_job job;
	struct tpm_helper helper;
	struct tpm_record record;
	uint64_t deadline;
	uint64_t ended;
	int error;
	size_t index;
	static const int silent[] = { SCENE_SLEEP, SCENE_HALF_SLEEP };
	static const int closed[] = { SCENE_RETURN, SCENE_HALF_RETURN };

	/* One record in two pieces. */
	test_reset();
	test_scene = SCENE_SPLIT;
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = tpm_helper_read(&helper, &record, tpm_now_ms() + 3000U);
	CHECK(error == 0);
	CHECK(record.kind == TPM_RECORD_SIGNING);
	test_wait(helper.process, 0);
	tpm_helper_finish(&helper);

	/* A record that has arrived is read even after the deadline. */
	test_reset();
	test_scene = SCENE_SPLIT;
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	test_wait(helper.process, 0);
	error = tpm_helper_read(&helper, &record, tpm_now_ms() - 1000U);
	CHECK(error == 0);
	CHECK(record.kind == TPM_RECORD_SIGNING);
	tpm_helper_finish(&helper);

	/* Nothing, or half of a record, until the deadline. */
	for (index = 0; index < sizeof(silent) / sizeof(silent[0]); index++) {
		test_reset();
		test_scene = silent[index];
		test_job_init(&job, TPM_JOB_SIGN);
		error = tpm_helper_start(&helper, &job);
		CHECK(error == 0);
		if (error != 0)
			return;
		deadline = tpm_now_ms() + 300U;
		error = tpm_helper_read(&helper, &record, deadline);
		ended = tpm_now_ms();
		CHECK(error == ETIMEDOUT);
		CHECK(ended >= deadline);
		CHECK(ended < deadline + TEST_LATE_MS);
		test_wait(helper.process, 0);
		tpm_helper_finish(&helper);
	}

	/* The other side closed, before a record or inside one. */
	for (index = 0; index < sizeof(closed) / sizeof(closed[0]); index++) {
		test_reset();
		test_scene = closed[index];
		test_job_init(&job, TPM_JOB_SIGN);
		error = tpm_helper_start(&helper, &job);
		CHECK(error == 0);
		if (error != 0)
			return;
		error = tpm_helper_read(&helper, &record, tpm_now_ms() + 3000U);
		CHECK(error == EPIPE);
		test_wait(helper.process, 0);
		tpm_helper_finish(&helper);
	}

	/* 1024 bytes that are no record. */
	test_reset();
	test_scene = SCENE_BROKEN;
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = tpm_helper_read(&helper, &record, tpm_now_ms() + 3000U);
	CHECK(error == EINVAL);
	test_wait(helper.process, 0);
	tpm_helper_finish(&helper);
}

/* The go, and the finish of a helper that works or waits. */
static void
test_go_and_finish(
	void)
{
	static struct tpm_job job;
	struct tpm_helper helper;
	struct tpm_record record;
	struct sigaction action;
	uint64_t started;
	uint64_t ended;
	pid_t waited;
	int from_helper;
	int to_helper;
	int result;
	int error;
	int status;

	/* The helper gets the go. */
	test_reset();
	test_scene = SCENE_ECHO_GO;
	test_job_init(&job, TPM_JOB_ENROLL);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = tpm_helper_go(&helper);
	CHECK(error == 0);
	error = tpm_helper_read(&helper, &record, tpm_now_ms() + 3000U);
	CHECK(error == 0);
	CHECK(record.kind == TPM_RECORD_GO);
	test_wait(helper.process, 0);
	tpm_helper_finish(&helper);

	/* A go to a helper that is gone fails; the root side lives on and its SIGPIPE is as it was. */
	test_reset();
	test_scene = SCENE_RETURN;
	test_job_init(&job, TPM_JOB_ENROLL);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	test_wait(helper.process, 0);
	error = tpm_helper_go(&helper);
	CHECK(error == EPIPE);
	result = sigaction(SIGPIPE, NULL, &action);
	CHECK(result == 0 && action.sa_handler == SIG_DFL);
	tpm_helper_finish(&helper);

	/* A helper that waits for the root side stops when the root side closes; its writing gets no signal. */
	test_reset();
	test_scene = SCENE_WAIT_END;
	test_job_init(&job, TPM_JOB_ENROLL);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	test_sleep_ms(100U);
	from_helper = helper.from_helper;
	to_helper = helper.to_helper;
	tpm_helper_finish(&helper);
	CHECK(helper.from_helper == -1 && helper.to_helper == -1);
	result = fcntl(from_helper, F_GETFD);
	CHECK(result == -1);
	result = fcntl(to_helper, F_GETFD);
	CHECK(result == -1);
	tpm_helper_finish(&helper);
	CHECK(helper.from_helper == -1 && helper.to_helper == -1);
	test_wait(helper.process, 0);
	CHECK(test_log->read_result == 0);
	CHECK(test_log->write_result == -1);
	CHECK(test_log->write_errno == EPIPE);

	/* The finish does not wait for a helper that is still busy, and sends it no signal. */
	test_reset();
	test_scene = SCENE_SLEEP;
	test_job_init(&job, TPM_JOB_SIGN);
	error = tpm_helper_start(&helper, &job);
	CHECK(error == 0);
	if (error != 0)
		return;
	test_sleep_ms(100U);
	started = tpm_now_ms();
	tpm_helper_finish(&helper);
	ended = tpm_now_ms();
	CHECK(ended - started < TEST_LATE_MS);
	waited = waitpid(helper.process, &status, WNOHANG);
	CHECK(waited == 0);
	test_wait(helper.process, 0);
}
