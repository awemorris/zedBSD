/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for account-probe's safety-critical helpers: account
 * ownership classification, explicit non-recursive directory cleanup, secret
 * token generation and output redaction, chunked log tail scanning, and
 * accountd process selection.
 *
 *	account-probe-host-test DIRECTORY
 *
 * DIRECTORY must be a fresh directory inside the build tree; real host
 * accounts, /run and /var/db are never touched.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

static int probe_host_getpeereid(int fd, uid_t *uid, gid_t *gid);
static int probe_host_ptrace(int request, pid_t pid, void *addr, int data);

/* Host compatibility shims so main.c compiles unchanged on Linux without invoking real syscalls. */
#define getpeereid	probe_host_getpeereid
#define ptrace		probe_host_ptrace
#define main		account_probe_main
#include "userland/tests/account-probe/main.c"
#undef main
#undef ptrace
#undef getpeereid

/* Total number of failed assertions across all test cases. */
static int test_failures;

static void test_check(int condition, const char *what);
static int test_path_exists(const char *path);
static void test_make_file(const char *path, const char *content, size_t length);
static void test_make_socket(const char *path);
static void test_account_classification(void);
static void test_clean_dir_cases(const char *base_dir);
static void test_secret_and_output(const char *base_dir);
static void test_log_tail_scan(const char *base_dir);
static void test_process_selection(void);

/*
 * Runs all host unit tests inside argv[1] and prints a final PASS/FAIL line.
 */
int
main(
	int argc,
	char **argv)
{
	/* Requires the temporary work directory path as the single operand. */
	if (argc != 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: account-probe-host-test DIRECTORY\n");
		return 2;
	}

	/* Exercises each helper group in turn. */
	test_account_classification();
	test_clean_dir_cases(argv[1]);
	test_secret_and_output(argv[1]);
	test_log_tail_scan(argv[1]);
	test_process_selection();

	/* Reports the overall host test outcome. */
	if (test_failures != 0) {
		printf("account-probe-host: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: all host unit checks passed. */
	printf("account-probe-host: PASS\n");
	return 0;
}

/* Stub getpeereid for compiling main.c unchanged on Linux host. */
static int
probe_host_getpeereid(
	int fd,
	uid_t *uid,
	gid_t *gid)
{
	(void)fd;
	(void)uid;
	(void)gid;
	errno = ENOSYS;
	return -1;
}

/* Stub ptrace for compiling main.c unchanged on Linux host. */
static int
probe_host_ptrace(
	int request,
	pid_t pid,
	void *addr,
	int data)
{
	(void)request;
	(void)pid;
	(void)addr;
	(void)data;
	errno = ENOSYS;
	return -1;
}

/* Records and prints a failed assertion. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints each failure immediately so the cause is visible in logs. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		test_failures++;
	}
}

/* Reports whether path exists according to lstat (without following symlinks). */
static int
test_path_exists(
	const char *path)
{
	struct stat st;
	int status;

	/* Checks existence via lstat. */
	status = lstat(path, &st);
	if (status == 0)
		return 1;

	/* Reports absent path. */
	return 0;
}

/* Creates a regular file with exact byte content. */
static void
test_make_file(
	const char *path,
	const char *content,
	size_t length)
{
	ssize_t written;
	int fd;

	/* Opens and writes the file. */
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	test_check(fd >= 0, "create test file");
	if (fd < 0)
		return;
	if (length > 0U) {
		written = write(fd, content, length);
		test_check(written == (ssize_t)length, "write test file");
	}
	(void)close(fd);
}

/* Binds a Unix domain socket at path and closes the descriptor, leaving the socket inode. */
static void
test_make_socket(
	const char *path)
{
	struct sockaddr_un address;
	size_t length;
	int fd;
	int status;

	/* Creates and binds a short-lived local socket entry. */
	length = strlen(path);
	test_check(length < sizeof(address.sun_path), "socket path fits sockaddr_un");
	if (length >= sizeof(address.sun_path))
		return;
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	test_check(fd >= 0, "create Unix socket");
	if (fd < 0)
		return;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, path, length + 1U);
	status = bind(fd, (const struct sockaddr *)&address, sizeof(address));
	test_check(status == 0, "bind Unix socket");
	(void)close(fd);
}

/* Verifies that only accounts with the exact temporary marker comment are classified as owned. */
static void
test_account_classification(
	void)
{
	enum probe_account_state result;

	/* Absent account may be created. */
	result = probe_classify_account(0, NULL);
	test_check(result == PROBE_ACCOUNT_ABSENT, "absent account classified as absent");

	/* Exact marker comment identifies a leftover temporary account. */
	result = probe_classify_account(1, PROBE_COMMENT);
	test_check(result == PROBE_ACCOUNT_OWNED, "exact temporary comment classified as owned");

	/* Any other comment, empty, NULL, prefix, suffix or case variant must never be touched. */
	result = probe_classify_account(1, "Real Person");
	test_check(result == PROBE_ACCOUNT_FOREIGN, "different comment classified as foreign");

	result = probe_classify_account(1, "");
	test_check(result == PROBE_ACCOUNT_FOREIGN, "empty comment classified as foreign");

	result = probe_classify_account(1, NULL);
	test_check(result == PROBE_ACCOUNT_FOREIGN, "NULL comment classified as foreign");

	result = probe_classify_account(1, "account-probe temporary extra");
	test_check(result == PROBE_ACCOUNT_FOREIGN, "longer comment classified as foreign");

	result = probe_classify_account(1, "account-probe");
	test_check(result == PROBE_ACCOUNT_FOREIGN, "shorter prefix comment classified as foreign");

	result = probe_classify_account(1, "Account-Probe Temporary");
	test_check(result == PROBE_ACCOUNT_FOREIGN, "different case comment classified as foreign");
}

/* Verifies explicit cleanup removes known files and leaves unknown files, non-sockets and symlinks intact. */
static void
test_clean_dir_cases(
	const char *base_dir)
{
	uid_t known[2];
	char dir_path[512];
	char users_path[512];
	char file_path[640];
	char sock_path[512];
	char target_path[512];
	char detail[192];
	int status;
	int error;

	known[0] = 1005U;
	known[1] = 1006U;

	/* Case 1: clean directory containing only known files plus a real Unix socket. */
	(void)snprintf(dir_path, sizeof(dir_path), "%s/case1", base_dir);
	(void)snprintf(users_path, sizeof(users_path), "%s/case1/users", base_dir);
	(void)snprintf(sock_path, sizeof(sock_path), "%s/case1.sock", base_dir);
	status = mkdir(dir_path, 0700);
	test_check(status == 0, "mkdir case1");
	status = mkdir(users_path, 0700);
	test_check(status == 0, "mkdir case1/users");
	(void)snprintf(file_path, sizeof(file_path), "%s/key", dir_path);
	test_make_file(file_path, "k", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/key.new", dir_path);
	test_make_file(file_path, "k", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/1005", users_path);
	test_make_file(file_path, "u", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/1005.new", users_path);
	test_make_file(file_path, "u", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/1005.bad", users_path);
	test_make_file(file_path, "u", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/1006", users_path);
	test_make_file(file_path, "u", 1U);
	test_make_socket(sock_path);

	error = probe_clean_dir(dir_path, sock_path, known, 2U, detail, sizeof(detail));
	test_check(error == 0, "case1 known files cleaned cleanly");
	test_check(!test_path_exists(dir_path), "case1 directory removed");
	test_check(!test_path_exists(sock_path), "case1 socket removed");

	/* Case 2: unknown file in base directory must stay and be named in detail. */
	(void)snprintf(dir_path, sizeof(dir_path), "%s/case2", base_dir);
	(void)snprintf(users_path, sizeof(users_path), "%s/case2/users", base_dir);
	status = mkdir(dir_path, 0700);
	test_check(status == 0, "mkdir case2");
	status = mkdir(users_path, 0700);
	test_check(status == 0, "mkdir case2/users");
	(void)snprintf(file_path, sizeof(file_path), "%s/key", dir_path);
	test_make_file(file_path, "k", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/stranger.txt", dir_path);
	test_make_file(file_path, "keep", 4U);

	error = probe_clean_dir(dir_path, NULL, known, 2U, detail, sizeof(detail));
	test_check(error == EEXIST, "case2 returns EEXIST for unknown file in base dir");
	test_check(strstr(detail, "stranger.txt") != NULL, "case2 detail names stranger.txt");
	test_check(test_path_exists(dir_path), "case2 base directory preserved");
	test_check(test_path_exists(file_path), "case2 stranger.txt preserved");

	/* Case 3: unknown user file inside users/ must stay along with users/ and base dir. */
	(void)snprintf(dir_path, sizeof(dir_path), "%s/case3", base_dir);
	(void)snprintf(users_path, sizeof(users_path), "%s/case3/users", base_dir);
	status = mkdir(dir_path, 0700);
	test_check(status == 0, "mkdir case3");
	status = mkdir(users_path, 0700);
	test_check(status == 0, "mkdir case3/users");
	(void)snprintf(file_path, sizeof(file_path), "%s/1005", users_path);
	test_make_file(file_path, "u", 1U);
	(void)snprintf(file_path, sizeof(file_path), "%s/9999", users_path);
	test_make_file(file_path, "other", 5U);

	error = probe_clean_dir(dir_path, NULL, known, 1U, detail, sizeof(detail));
	test_check(error == EEXIST, "case3 returns EEXIST for unknown file in users/");
	test_check(strstr(detail, "users/9999") != NULL, "case3 detail names users/9999");
	test_check(test_path_exists(dir_path), "case3 base directory preserved");
	test_check(test_path_exists(users_path), "case3 users directory preserved");
	test_check(test_path_exists(file_path), "case3 users/9999 preserved");

	/* Case 4: regular file at socket path is refused and left untouched. */
	(void)snprintf(sock_path, sizeof(sock_path), "%s/not-a-sock", base_dir);
	test_make_file(sock_path, "regular", 7U);
	error = probe_clean_dir(NULL, sock_path, known, 2U, detail, sizeof(detail));
	test_check(error == EINVAL, "case4 refuses non-socket path");
	test_check(test_path_exists(sock_path), "case4 regular file preserved");

	/* Case 5: symlink at base directory is refused without following. */
	(void)snprintf(target_path, sizeof(target_path), "%s/real-target", base_dir);
	(void)snprintf(dir_path, sizeof(dir_path), "%s/link-dir", base_dir);
	status = mkdir(target_path, 0700);
	test_check(status == 0, "mkdir real-target");
	(void)snprintf(file_path, sizeof(file_path), "%s/key", target_path);
	test_make_file(file_path, "keep", 4U);
	status = symlink(target_path, dir_path);
	test_check(status == 0, "create symlink for case5");

	error = probe_clean_dir(dir_path, NULL, known, 2U, detail, sizeof(detail));
	test_check(error == ENOTDIR, "case5 refuses symlink directory");
	test_check(test_path_exists(dir_path), "case5 symlink preserved");
	test_check(test_path_exists(file_path), "case5 symlink target file preserved");

	/* Case 6: absent directory and socket return 0 cleanly. */
	(void)snprintf(dir_path, sizeof(dir_path), "%s/never-created", base_dir);
	(void)snprintf(sock_path, sizeof(sock_path), "%s/never-created.sock", base_dir);
	error = probe_clean_dir(dir_path, sock_path, known, 2U, detail, sizeof(detail));
	test_check(error == 0, "case6 absent paths succeed");
}

/* Verifies secret token format, uniqueness and non-leakage in formatted/emitted output. */
static void
test_secret_and_output(
	const char *base_dir)
{
	struct probe_state state;
	unsigned char captured[2048];
	char line[PROBE_LINE_MAX];
	char leaked_reason[128];
	char cap_path[512];
	size_t i;
	ssize_t got;
	int saved_stdout;
	int cap_fd;
	int error;
	int ch;
	int is_hex;

	/* Generates two tokens and checks prefix, length, hex alphabet and distinctness. */
	memset(&state, 0, sizeof(state));
	error = probe_make_secret(state.secret1);
	test_check(error == 0, "generate first secret token");
	error = probe_make_secret(state.secret2);
	test_check(error == 0, "generate second secret token");
	test_check(strlen(state.secret1) == PROBE_SECRET_LEN, "first secret is 32 chars");
	test_check(strlen(state.secret2) == PROBE_SECRET_LEN, "second secret is 32 chars");
	test_check(memcmp(state.secret1, "APRB", 4U) == 0, "first secret starts with APRB");
	test_check(memcmp(state.secret2, "APRB", 4U) == 0, "second secret starts with APRB");
	test_check(strcmp(state.secret1, state.secret2) != 0, "two generated secrets differ");
	for (i = 4U; i < PROBE_SECRET_LEN; i++) {
		ch = (unsigned char)state.secret1[i];
		is_hex = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F');
		test_check(is_hex, "secret1 character is uppercase hex");
		ch = (unsigned char)state.secret2[i];
		is_hex = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F');
		test_check(is_hex, "secret2 character is uppercase hex");
	}

	/* Checks probe_format_result strips secrets even if a reason string contains one. */
	probe_format_result(line, sizeof(line), "sample", 1, NULL, state.secret1, state.secret2);
	test_check(strcmp(line, "account-probe: sample: PASS") == 0, "PASS line format");
	test_check(strstr(line, state.secret1) == NULL, "PASS line has no secret1");

	(void)snprintf(leaked_reason, sizeof(leaked_reason), "bad value %s here", state.secret1);
	probe_format_result(line, sizeof(line), "sample", 0, leaked_reason, state.secret1, state.secret2);
	test_check(strstr(line, state.secret1) == NULL, "FAIL line redacts secret1");
	test_check(strstr(line, "redacted") != NULL, "FAIL line notes redaction for secret1");

	(void)snprintf(leaked_reason, sizeof(leaked_reason), "second %s leaked", state.secret2);
	probe_format_result(line, sizeof(line), "sample", 0, leaked_reason, state.secret1, state.secret2);
	test_check(strstr(line, state.secret2) == NULL, "FAIL line redacts secret2");
	test_check(strstr(line, "redacted") != NULL, "FAIL line notes redaction for secret2");

	/* Captures real probe_report stdout output and verifies neither secret appears in it. */
	(void)snprintf(cap_path, sizeof(cap_path), "%s/captured-stdout.txt", base_dir);
	(void)fflush(stdout);
	saved_stdout = dup(1);
	test_check(saved_stdout >= 0, "dup stdout for capture");
	cap_fd = open(cap_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	test_check(cap_fd >= 0, "open capture file");
	if (saved_stdout >= 0 && cap_fd >= 0) {
		(void)dup2(cap_fd, 1);
		probe_report(&state, "check-a", 1, NULL);
		probe_report(&state, "check-b", 0, "plain reason");
		(void)snprintf(leaked_reason, sizeof(leaked_reason), "secret=%s", state.secret1);
		probe_report(&state, "check-c", 0, leaked_reason);
		(void)fflush(stdout);
		(void)dup2(saved_stdout, 1);
	}
	if (saved_stdout >= 0)
		(void)close(saved_stdout);
	if (cap_fd >= 0) {
		(void)lseek(cap_fd, 0, SEEK_SET);
		got = read(cap_fd, captured, sizeof(captured));
		(void)close(cap_fd);
		test_check(got > 0, "captured probe_report output");
		if (got > 0) {
			test_check(!probe_bytes_contain(captured, (size_t)got, state.secret1), "captured stdout contains no secret1");
			test_check(!probe_bytes_contain(captured, (size_t)got, state.secret2), "captured stdout contains no secret2");
		}
	}
	test_check(state.failures == 2, "probe_report counted two failures");
}

/* Verifies chunk-boundary matching and tail-window bounds in probe_stream_has_secret. */
static void
test_log_tail_scan(
	const char *base_dir)
{
	char log_path[512];
	char secret1[PROBE_SECRET_LEN + 1U];
	char secret2[PROBE_SECRET_LEN + 1U];
	char filler[PROBE_LOG_CHUNK_SIZE];
	int fd;
	int found;
	int error;

	/* Prepares two test tokens and a filler block. */
	error = probe_make_secret(secret1);
	test_check(error == 0, "log scan secret1");
	error = probe_make_secret(secret2);
	test_check(error == 0, "log scan secret2");
	memset(filler, 'x', sizeof(filler));

	/* Clean log yields 0 matches. */
	(void)snprintf(log_path, sizeof(log_path), "%s/log-clean.txt", base_dir);
	test_make_file(log_path, "normal log lines without any token\n", 35U);
	fd = open(log_path, O_RDONLY);
	test_check(fd >= 0, "open clean log");
	if (fd >= 0) {
		found = -1;
		error = probe_stream_has_secret(fd, 4096U, secret1, secret2, &found);
		(void)close(fd);
		test_check(error == 0 && found == 0, "clean log reports 0 matches");
	}

	/* Token split right across the 8192-byte chunk read boundary is still caught. */
	(void)snprintf(log_path, sizeof(log_path), "%s/log-boundary.txt", base_dir);
	fd = open(log_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	test_check(fd >= 0, "open boundary log");
	if (fd >= 0) {
		(void)write(fd, filler, PROBE_LOG_CHUNK_SIZE - 10U);
		(void)write(fd, secret2, PROBE_SECRET_LEN);
		(void)write(fd, filler, 100U);
		found = 0;
		error = probe_stream_has_secret(fd, 65536U, secret1, secret2, &found);
		(void)close(fd);
		test_check(error == 0 && found == 1, "chunk-boundary token detected");
	}

	/* Token older than the tail window is ignored, while one inside it is caught. */
	(void)snprintf(log_path, sizeof(log_path), "%s/log-tail.txt", base_dir);
	fd = open(log_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	test_check(fd >= 0, "open tail log");
	if (fd >= 0) {
		(void)write(fd, secret1, PROBE_SECRET_LEN);
		(void)write(fd, filler, 2048U);
		found = -1;
		error = probe_stream_has_secret(fd, 1024U, secret1, secret2, &found);
		test_check(error == 0 && found == 0, "token before tail window ignored");

		found = -1;
		error = probe_stream_has_secret(fd, 4096U, secret1, secret2, &found);
		(void)close(fd);
		test_check(error == 0 && found == 1, "token inside tail window detected");
	}
}

/* Verifies private child discovery and unambiguous system accountd store selection. */
static void
test_process_selection(
	void)
{
	struct probe_proc procs[8];
	struct probe_proc_list list;
	pid_t store_pid;
	pid_t net_pid;
	pid_t parent_pid;
	size_t matches;
	int error;

	/* Builds a snapshot containing one private daemon (PID 200) and one system daemon (PID 100). */
	memset(procs, 0, sizeof(procs));
	procs[0].pid = 100;
	procs[0].ppid = 1;
	procs[0].uid = 0;
	(void)snprintf(procs[0].command, sizeof(procs[0].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[1].pid = 101;
	procs[1].ppid = 100;
	procs[1].uid = 82;
	(void)snprintf(procs[1].command, sizeof(procs[1].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[2].pid = 102;
	procs[2].ppid = 100;
	procs[2].uid = 83;
	(void)snprintf(procs[2].command, sizeof(procs[2].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[3].pid = 200;
	procs[3].ppid = 50;
	procs[3].uid = 0;
	(void)snprintf(procs[3].command, sizeof(procs[3].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[4].pid = 201;
	procs[4].ppid = 200;
	procs[4].uid = 82;
	(void)snprintf(procs[4].command, sizeof(procs[4].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[5].pid = 202;
	procs[5].ppid = 200;
	procs[5].uid = 83;
	(void)snprintf(procs[5].command, sizeof(procs[5].command), "%s", PROBE_ACCOUNTD_PATH);

	list.items = procs;
	list.count = 6U;
	list.capacity = 6U;

	/* Locates private store (201) and net (202) under daemon 200. */
	store_pid = -1;
	net_pid = -1;
	error = probe_find_private_children(&list, 200, 82U, 83U, &store_pid, &net_pid);
	test_check(error == 0 && store_pid == 201 && net_pid == 202, "private children found");

	/* Finds unique system store (101) while excluding private daemon 200. */
	store_pid = -1;
	parent_pid = -1;
	matches = 0U;
	error = probe_find_service_store(&list, 200, 82U, &store_pid, &parent_pid, &matches);
	test_check(error == 0 && store_pid == 101 && parent_pid == 100 && matches == 1U, "unique system store found");

	/* Ambiguous snapshot (two system daemons) returns EEXIST and touches neither. */
	procs[6].pid = 300;
	procs[6].ppid = 1;
	procs[6].uid = 0;
	(void)snprintf(procs[6].command, sizeof(procs[6].command), "%s", PROBE_ACCOUNTD_PATH);

	procs[7].pid = 301;
	procs[7].ppid = 300;
	procs[7].uid = 82;
	(void)snprintf(procs[7].command, sizeof(procs[7].command), "%s", PROBE_ACCOUNTD_PATH);

	list.count = 8U;
	error = probe_find_service_store(&list, 200, 82U, &store_pid, &parent_pid, &matches);
	test_check(error == EEXIST && store_pid == -1 && matches == 2U, "ambiguous system stores rejected");

	/* Snapshot with only our own private daemon returns ENOENT (0 system matches). */
	list.items = procs + 3;
	list.count = 3U;
	error = probe_find_service_store(&list, 200, 82U, &store_pid, &parent_pid, &matches);
	test_check(error == ENOENT && store_pid == -1 && matches == 0U, "no system store returns ENOENT");

	/* Cleanup signal reset restores positive wait budgets after a caught signal. */
	probe_caught_signal = SIGTERM;
	test_check(probe_time_left_ms(NULL, probe_clock_ms() + 1000) == 0, "caught signal aborts normal waits");
	probe_ignore_signals();
	test_check(probe_caught_signal == 0, "cleanup signal ignore clears caught signal");
	test_check(probe_time_left_ms(NULL, probe_clock_ms() + 1000) > 0, "cleanup waits have positive budget after signal");
}
