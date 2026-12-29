/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * account-probe: verifies accountd's user separation, file permissions,
 * process tracing limits and restart behavior on a running system.
 *
 *	account-probe [--service]
 *
 * Root runs it.  It creates two temporary accounts marked with a fixed
 * comment, starts a private accountd instance, verifies permissions, peer
 * credential isolation, ptrace denial, restart persistence and log hygiene,
 * and cleans up everything it created on every exit path.
 */

#include "userland/desktop/accountd/protocol.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>

/* Fixed paths for programs, sockets, storage directories and system log. */
#define PROBE_ACCOUNTD_PATH	"/usr/sbin/accountd"
#define PROBE_USERADD_PATH	"/usr/sbin/useradd"
#define PROBE_USERDEL_PATH	"/usr/sbin/userdel"
#define PROBE_SLEEP_PATH	"/bin/sleep"
#define PROBE_RUN_DIR		"/run"
#define PROBE_PRIVATE_SOCK	"/run/account-probe.sock"
#define PROBE_PEER_SOCK		"/run/account-probe-peer.sock"
#define PROBE_PRIVATE_DIR	"/var/db/account-probe"
#define PROBE_PRIVATE_KEY	"/var/db/account-probe/key"
#define PROBE_PRIVATE_USERS	"/var/db/account-probe/users"
#define PROBE_RUN_DENIED_FILE	"/run/account-probe-denied.tmp"
#define PROBE_SYSTEM_USERS_DIR	"/var/db/accountd/users"
#define PROBE_LOG_PATH		"/var/log/messages"

/* Temporary account names, identifying comment and shell. */
#define PROBE_USER1_NAME	"acprobe1"
#define PROBE_USER2_NAME	"acprobe2"
#define PROBE_COMMENT		"account-probe temporary"
#define PROBE_USER_SHELL	"/bin/sh"
#define PROBE_SECRET_LABEL	"account-probe"

/* Default service account user IDs used when /etc/passwd has no entry. */
#define PROBE_STORE_DEFAULT_UID	82U
#define PROBE_NET_DEFAULT_UID	83U
#define PROBE_GREETER_UID	78U
#define PROBE_PERSON_UID_MIN	1000U

/* Secret token shape: "APRB" followed by 28 hexadecimal characters. */
#define PROBE_SECRET_PREFIX	"APRB"
#define PROBE_SECRET_PREFIX_LEN	4U
#define PROBE_SECRET_RAW_BYTES	14U
#define PROBE_SECRET_LEN	32U

/* Overall and per-operation time limits in milliseconds. */
#define PROBE_OVERALL_MS	120000
#define PROBE_WAIT_MS		5000
#define PROBE_SERVICE_WAIT_MS	60000
#define PROBE_POLL_STEP_MS	25

/* Buffer limits for paths, messages, known user IDs and log tail scans. */
#define PROBE_PATH_MAX		256U
#define PROBE_LINE_MAX		512U
#define PROBE_KNOWN_UID_MAX	4U
#define PROBE_LOG_TAIL_MAX	(4U * 1024U * 1024U)
#define PROBE_EXIT_NOT_RUN	77

/*
 * Classification of an existing password database entry for one of the probe's
 * temporary account names.
 */
enum probe_account_state {
	PROBE_ACCOUNT_ABSENT = 0,
	PROBE_ACCOUNT_OWNED = 1,
	PROBE_ACCOUNT_FOREIGN = 2
};

/*
 * Full runtime state of one probe invocation, tracking everything created so
 * that the single cleanup pass can tear down only what this run owns.
 */
struct probe_state {
	int service_mode;
	int system_sock_present;
	int system_secret_written;
	int user1_created;
	int user2_created;
	int cleaned_up;
	int failures;
	int64_t overall_deadline;
	uid_t uid1;
	gid_t gid1;
	uid_t uid2;
	gid_t gid2;
	uid_t store_uid;
	gid_t store_gid;
	uid_t net_uid;
	uid_t known_uids[PROBE_KNOWN_UID_MAX];
	size_t known_uid_count;
	pid_t daemon_pid;
	char secret1[PROBE_SECRET_LEN + 1U];
	char secret2[PROBE_SECRET_LEN + 1U];
};

/*
 * Signal number caught by the probe's termination or alarm handler.
 *
 * Set only from probe_on_signal and cleared before installing handlers; a
 * non-zero value causes every wait loop to abort and proceed to cleanup.
 */
static volatile sig_atomic_t probe_caught_signal;

static void probe_on_signal(int number);
static void probe_install_signals(void);
static void probe_ignore_signals(void);
static void probe_reset_child_signals(void);
static int64_t probe_clock_ms(void);
static void probe_sleep_ms(int milliseconds);
static int probe_time_left_ms(const struct probe_state *state, int64_t local_deadline);
static int probe_aborted(const struct probe_state *state);
static void probe_wipe(void *buffer, size_t length);
static int probe_contains_token(const char *text, const char *token);
static void probe_format_result(char *out, size_t out_size, const char *name, int passed, const char *reason, const char *secret1, const char *secret2);
static void probe_report(struct probe_state *state, const char *name, int passed, const char *reason);
static enum probe_account_state probe_classify_account(int present, const char *gecos);
static int probe_make_secret(char out[PROBE_SECRET_LEN + 1U]);
static void probe_add_known_uid(struct probe_state *state, uid_t uid);
static int probe_is_known_user_file(const char *name, const uid_t *uids, size_t uid_count);
static int probe_unlink_socket_only(const char *path, char *detail, size_t detail_size);
static int probe_clean_dir(const char *dir_path, const char *sock_path, const uid_t *uids, size_t uid_count, char *detail, size_t detail_size);
static int probe_wait_child(const struct probe_state *state, pid_t pid, int timeout_ms, int *exit_status);
static int probe_run_command(const struct probe_state *state, const char *path, char *const argv[], int timeout_ms, int *exit_code);
static int probe_drop_ids(uid_t uid, gid_t gid);
static int probe_connect_socket(const char *path);
static int probe_send_all(const struct probe_state *state, int fd, const void *data, size_t length, int timeout_ms);
static int probe_recv_frame(const struct probe_state *state, int fd, unsigned char *buffer, size_t capacity, struct acp_header *header, int timeout_ms);
static int probe_list_ping(const struct probe_state *state, const char *sock_path, int timeout_ms);
static int probe_secret_erase_as(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid);
static int probe_start_daemon(struct probe_state *state);
static int probe_stop_daemon(struct probe_state *state, int expect_zero, int *exit_code);
static void probe_resolve_service_ids(struct probe_state *state);
static int probe_prepare(struct probe_state *state);
static void probe_check_permissions(struct probe_state *state);
static void probe_cleanup(struct probe_state *state);

/*
 * Runs the accountd isolation probe from setup through cleanup.
 *
 * Returns 0 when all checks pass, 1 when any check fails, or 77 when the
 * system preconditions for running the probe are not met.
 */
int
main(
	int argc,
	char **argv)
{
	struct probe_state state;
	struct stat status_buf;
	int prep_result;
	int stat_result;

	/* Initializes the run state before inspecting arguments or environment. */
	memset(&state, 0, sizeof(state));
	state.daemon_pid = -1;

	/* Parses the optional --service flag and rejects unknown arguments. */
	if (argc == 2 && strcmp(argv[1], "--service") == 0) {
		state.service_mode = 1;
	} else if (argc != 1) {
		fprintf(stderr, "usage: account-probe [--service]\n");
		printf("account-probe: FAIL (1)\n");
		(void)fflush(stdout);
		return 1;
	}

	/* Refuses to run without root privileges. */
	if (getuid() != 0 || geteuid() != 0) {
		printf("account-probe: not run (must be root)\n");
		(void)fflush(stdout);
		return PROBE_EXIT_NOT_RUN;
	}

	/* Refuses to run when the daemon binary is absent. */
	stat_result = stat(PROBE_ACCOUNTD_PATH, &status_buf);
	if (stat_result != 0 || !S_ISREG(status_buf.st_mode)) {
		printf("account-probe: not run (%s not found)\n", PROBE_ACCOUNTD_PATH);
		(void)fflush(stdout);
		return PROBE_EXIT_NOT_RUN;
	}

	/* Installs signal handlers and arms the overall 120-second deadline. */
	state.overall_deadline = probe_clock_ms() + PROBE_OVERALL_MS;
	probe_install_signals();
	(void)alarm((unsigned)(PROBE_OVERALL_MS / 1000));

	/* Prepares temporary accounts, secrets and the private accountd instance. */
	prep_result = probe_prepare(&state);
	if (prep_result == PROBE_EXIT_NOT_RUN) {
		(void)alarm(0U);
		probe_wipe(state.secret1, sizeof(state.secret1));
		probe_wipe(state.secret2, sizeof(state.secret2));
		return PROBE_EXIT_NOT_RUN;
	}

	/* Runs each verification stage unless setup failed or the run was aborted. */
	if (prep_result == 0 && !probe_aborted(&state))
		probe_check_permissions(&state);

	/* Records a timeout or signal interruption that ended the run early. */
	if (prep_result == 0 && probe_aborted(&state))
		probe_report(&state, "run", 0, "interrupted or timed out");

	/* Runs the single cleanup pass and emits the cleanup verification line. */
	probe_cleanup(&state);

	/* Wipes secrets from process memory before exiting. */
	probe_wipe(state.secret1, sizeof(state.secret1));
	probe_wipe(state.secret2, sizeof(state.secret2));

	/* Reports a run with one or more failed checks. */
	if (state.failures != 0) {
		printf("account-probe: FAIL (%d)\n", state.failures);
		(void)fflush(stdout);
		return 1;
	}

	/* Succeeded: all checks and cleanup verification passed. */
	printf("account-probe: PASS\n");
	(void)fflush(stdout);
	return 0;
}

/* Records a terminating or alarm signal so active loops jump to cleanup. */
static void
probe_on_signal(
	int number)
{
	/* Stores the first caught signal number. */
	if (probe_caught_signal == 0)
		probe_caught_signal = number;
}

/* Installs non-restarting handlers for termination signals and alarm. */
static void
probe_install_signals(
	void)
{
	static const int handled[] = { SIGINT, SIGTERM, SIGHUP, SIGALRM };
	struct sigaction action;
	size_t i;

	/* Ignores SIGPIPE so closed peer sockets return EPIPE instead of killing us. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* Installs the flag-setting handler without SA_RESTART. */
	probe_caught_signal = 0;
	memset(&action, 0, sizeof(action));
	action.sa_handler = probe_on_signal;
	(void)sigemptyset(&action.sa_mask);
	for (i = 0U; i < sizeof(handled) / sizeof(handled[0]); i++)
		(void)sigaction(handled[i], &action, NULL);
}

/* Ignores termination and alarm signals while the single cleanup pass runs. */
static void
probe_ignore_signals(
	void)
{
	/* Clears the alarm and ignores interrupt signals during teardown. */
	(void)alarm(0U);
	(void)signal(SIGINT, SIG_IGN);
	(void)signal(SIGTERM, SIG_IGN);
	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGALRM, SIG_IGN);
}

/* Restores default signal dispositions inside a forked child process. */
static void
probe_reset_child_signals(
	void)
{
	/* Cancels any inherited alarm and restores default signal handling. */
	(void)alarm(0U);
	(void)signal(SIGINT, SIG_DFL);
	(void)signal(SIGTERM, SIG_DFL);
	(void)signal(SIGHUP, SIG_DFL);
	(void)signal(SIGALRM, SIG_DFL);
	(void)signal(SIGPIPE, SIG_IGN);
}

/* Returns monotonic time in milliseconds, or 0 if the clock is unavailable. */
static int64_t
probe_clock_ms(
	void)
{
	struct timespec now;
	int status;

	/* Reads the monotonic clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Succeeded: converts seconds and nanoseconds to milliseconds. */
	return (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L);
}

/* Sleeps for a short polling interval in milliseconds. */
static void
probe_sleep_ms(
	int milliseconds)
{
	struct timespec delay;

	/* Converts milliseconds into a timespec and waits once. */
	delay.tv_sec = milliseconds / 1000;
	delay.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&delay, NULL);
}

/* Computes remaining milliseconds until the earlier of local and overall deadlines. */
static int
probe_time_left_ms(
	const struct probe_state *state,
	int64_t local_deadline)
{
	int64_t effective;
	int64_t now;
	int64_t remaining;

	/* Aborts waiting immediately when a signal has arrived. */
	if (probe_caught_signal != 0)
		return 0;

	/* Chooses the tighter of the per-step and overall run deadlines. */
	effective = local_deadline;
	if (state != NULL && state->overall_deadline > 0 && state->overall_deadline < effective)
		effective = state->overall_deadline;

	/* Reports zero when the deadline has already passed. */
	now = probe_clock_ms();
	if (now >= effective)
		return 0;

	/* Clamps the remaining duration to a positive int. */
	remaining = effective - now;
	if (remaining > 600000)
		remaining = 600000;

	/* Succeeded: remaining milliseconds to wait. */
	return (int)remaining;
}

/* Reports whether the run has been interrupted by a signal or overall timeout. */
static int
probe_aborted(
	const struct probe_state *state)
{
	int64_t now;

	/* Reports signal interruption. */
	if (probe_caught_signal != 0)
		return 1;

	/* Reports overall timeout expiration. */
	now = probe_clock_ms();
	if (state->overall_deadline > 0 && now >= state->overall_deadline)
		return 1;

	/* Succeeded: the run may continue. */
	return 0;
}

/* Overwrites sensitive bytes in memory using volatile writes. */
static void
probe_wipe(
	void *buffer,
	size_t length)
{
	volatile unsigned char *bytes;
	size_t i;

	/* Clears every byte so dead-store elimination cannot remove the wipe. */
	bytes = (volatile unsigned char *)buffer;
	for (i = 0U; i < length; i++)
		bytes[i] = 0U;
}

/* Reports whether a non-empty secret token appears anywhere in text. */
static int
probe_contains_token(
	const char *text,
	const char *token)
{
	const char *match;

	/* Ignores missing strings or empty tokens. */
	if (text == NULL || token == NULL || token[0] == '\0')
		return 0;

	/* Searches for the token bytes in the message. */
	match = strstr(text, token);
	if (match != NULL)
		return 1;

	/* Succeeded: token is absent. */
	return 0;
}

/* Formats one check line while ensuring neither secret token can appear in output. */
static void
probe_format_result(
	char *out,
	size_t out_size,
	const char *name,
	int passed,
	const char *reason,
	const char *secret1,
	const char *secret2)
{
	const char *safe_reason;
	int leaked;

	/* Formats passing checks without a reason field. */
	if (passed) {
		(void)snprintf(out, out_size, "account-probe: %s: PASS", name);
		return;
	}

	/* Replaces any failure detail that contains a secret token with a safe notice. */
	safe_reason = reason;
	if (safe_reason == NULL || safe_reason[0] == '\0')
		safe_reason = "failed";
	leaked = probe_contains_token(safe_reason, secret1);
	if (leaked == 0)
		leaked = probe_contains_token(safe_reason, secret2);
	if (leaked != 0)
		safe_reason = "redacted";

	/* Formats the failure line with the sanitized reason. */
	(void)snprintf(out, out_size, "account-probe: %s: FAIL %s", name, safe_reason);
}

/* Prints one check result line and increments the failure counter on FAIL. */
static void
probe_report(
	struct probe_state *state,
	const char *name,
	int passed,
	const char *reason)
{
	char line[PROBE_LINE_MAX];

	/* Formats, sanitizes and flushes the check line before any child fork. */
	probe_format_result(line,
			    sizeof(line),
			    name,
			    passed,
			    reason,
			    state->secret1,
			    state->secret2);
	printf("%s\n", line);
	(void)fflush(stdout);

	/* Counts failures for the final summary line. */
	if (!passed)
		state->failures++;
}

/* Classifies an existing account entry by whether its comment matches the probe marker. */
static enum probe_account_state
probe_classify_account(
	int present,
	const char *gecos)
{
	int differs;

	/* Reports a name that does not exist in /etc/passwd. */
	if (!present)
		return PROBE_ACCOUNT_ABSENT;

	/* Refuses an account with a missing or different comment field. */
	if (gecos == NULL)
		return PROBE_ACCOUNT_FOREIGN;
	differs = strcmp(gecos, PROBE_COMMENT);
	if (differs != 0)
		return PROBE_ACCOUNT_FOREIGN;

	/* Succeeded: the account carries the exact temporary probe comment. */
	return PROBE_ACCOUNT_OWNED;
}

/* Generates a fresh 32-character secret token beginning with APRB from OS entropy. */
static int
probe_make_secret(
	char out[PROBE_SECRET_LEN + 1U])
{
	static const char hex_digits[] = "0123456789ABCDEF";
	unsigned char raw[PROBE_SECRET_RAW_BYTES];
	size_t i;
	int status;

	/* Draws 14 random bytes to encode 28 uppercase hexadecimal digits. */
	status = getentropy(raw, sizeof(raw));
	if (status != 0)
		return errno;

	/* Writes the fixed prefix followed by the hexadecimal encoding. */
	memcpy(out, PROBE_SECRET_PREFIX, PROBE_SECRET_PREFIX_LEN);
	for (i = 0U; i < PROBE_SECRET_RAW_BYTES; i++) {
		out[PROBE_SECRET_PREFIX_LEN + i * 2U] = hex_digits[(raw[i] >> 4) & 0x0fU];
		out[PROBE_SECRET_PREFIX_LEN + i * 2U + 1U] = hex_digits[raw[i] & 0x0fU];
	}
	out[PROBE_SECRET_LEN] = '\0';
	probe_wipe(raw, sizeof(raw));

	/* Succeeded: 32-character token is ready. */
	return 0;
}

/* Records a temporary user ID whose vault files cleanup is permitted to remove. */
static void
probe_add_known_uid(
	struct probe_state *state,
	uid_t uid)
{
	size_t i;

	/* Skips duplicates already in the list. */
	for (i = 0U; i < state->known_uid_count; i++) {
		if (state->known_uids[i] == uid)
			return;
	}

	/* Appends the user ID while space remains. */
	if (state->known_uid_count < PROBE_KNOWN_UID_MAX) {
		state->known_uids[state->known_uid_count] = uid;
		state->known_uid_count++;
	}
}

/* Reports whether a filename inside users/ matches one of the known UIDs and suffixes. */
static int
probe_is_known_user_file(
	const char *name,
	const uid_t *uids,
	size_t uid_count)
{
	static const char *const suffixes[] = { "", ".new", ".bad" };
	char expected[64];
	size_t i;
	size_t j;
	int differs;

	/* Compares the entry against every permitted "<uid>", "<uid>.new" and "<uid>.bad". */
	for (i = 0U; i < uid_count; i++) {
		for (j = 0U; j < sizeof(suffixes) / sizeof(suffixes[0]); j++) {
			(void)snprintf(expected, sizeof(expected), "%lu%s", (unsigned long)uids[i], suffixes[j]);
			differs = strcmp(name, expected);
			if (differs == 0)
				return 1;
		}
	}

	/* Succeeded: the entry is not a known user file. */
	return 0;
}

/* Unlinks a path only if it is absent or a Unix socket, never touching other file types. */
static int
probe_unlink_socket_only(
	const char *path,
	char *detail,
	size_t detail_size)
{
	struct stat st;
	int status;

	/* Ignores a missing socket path. */
	if (path == NULL)
		return 0;
	status = lstat(path, &st);
	if (status != 0) {
		if (errno == ENOENT)
			return 0;
		(void)snprintf(detail, detail_size, "lstat %s: %s", path, strerror(errno));
		return errno;
	}

	/* Refuses to unlink anything that is not a socket. */
	if (!S_ISSOCK(st.st_mode)) {
		(void)snprintf(detail, detail_size, "%s is not a socket", path);
		return EINVAL;
	}

	/* Removes the socket entry. */
	status = unlink(path);
	if (status != 0 && errno != ENOENT) {
		(void)snprintf(detail, detail_size, "unlink %s: %s", path, strerror(errno));
		return errno;
	}

	/* Succeeded: the socket path is gone. */
	return 0;
}

/*
 * Removes the probe's socket and private storage directory by explicit names only.
 *
 * Refuses to recurse or follow symlinks; if any unrecognized entry exists in
 * dir_path or dir_path/users, leaves that entry and its directory intact,
 * writes the unexpected entry's name into detail, and returns EEXIST.
 */
static int
probe_clean_dir(
	const char *dir_path,
	const char *sock_path,
	const uid_t *uids,
	size_t uid_count,
	char *detail,
	size_t detail_size)
{
	static const char *const root_files[] = { "key", "key.new" };
	static const char *const user_suffixes[] = { "", ".new", ".bad" };
	struct stat st;
	struct dirent *entry;
	char filename[64];
	DIR *dir_stream;
	DIR *users_stream;
	int dir_fd;
	int users_fd;
	int status;
	int error;
	size_t i;
	size_t j;

	/* Clears the caller's diagnostic detail buffer. */
	if (detail != NULL && detail_size > 0U)
		detail[0] = '\0';

	/* Removes the socket path first when provided. */
	error = probe_unlink_socket_only(sock_path, detail, detail_size);
	if (error != 0)
		return error;

	/* Stops cleanly when the private storage directory does not exist. */
	if (dir_path == NULL)
		return 0;
	status = lstat(dir_path, &st);
	if (status != 0) {
		if (errno == ENOENT)
			return 0;
		(void)snprintf(detail, detail_size, "lstat %s: %s", dir_path, strerror(errno));
		return errno;
	}

	/* Refuses a symlink or non-directory at the storage directory path. */
	if (!S_ISDIR(st.st_mode)) {
		(void)snprintf(detail, detail_size, "%s is not a directory", dir_path);
		return ENOTDIR;
	}

	/* Opens the storage directory without following symlinks. */
	dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir_fd < 0) {
		error = errno;
		(void)snprintf(detail, detail_size, "open %s: %s", dir_path, strerror(error));
		return error;
	}

	/* Removes the two explicitly named key files when present. */
	for (i = 0U; i < sizeof(root_files) / sizeof(root_files[0]); i++) {
		status = unlinkat(dir_fd, root_files[i], 0);
		if (status != 0 && errno != ENOENT) {
			error = errno;
			(void)close(dir_fd);
			(void)snprintf(detail, detail_size, "unlink %s: %s", root_files[i], strerror(error));
			return error;
		}
	}

	/* Cleans known user files inside users/ and rejects any unexpected file there. */
	users_fd = openat(dir_fd, "users", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (users_fd >= 0) {
		/* Unlinks only the vault files belonging to UIDs created or owned by the probe. */
		for (i = 0U; i < uid_count; i++) {
			for (j = 0U; j < sizeof(user_suffixes) / sizeof(user_suffixes[0]); j++) {
				(void)snprintf(filename, sizeof(filename), "%lu%s", (unsigned long)uids[i], user_suffixes[j]);
				status = unlinkat(users_fd, filename, 0);
				if (status != 0 && errno != ENOENT) {
					error = errno;
					(void)close(users_fd);
					(void)close(dir_fd);
					(void)snprintf(detail, detail_size, "unlink users/%s: %s", filename, strerror(error));
					return error;
				}
			}
		}

		/* Verifies no unknown files remain in users/ before removing it. */
		users_stream = fdopendir(users_fd);
		if (users_stream == NULL) {
			error = errno;
			(void)close(users_fd);
			(void)close(dir_fd);
			(void)snprintf(detail, detail_size, "fdopendir users: %s", strerror(error));
			return error;
		}
		for (;;) {
			entry = readdir(users_stream);
			if (entry == NULL)
				break;
			if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
				continue;
			if (probe_is_known_user_file(entry->d_name, uids, uid_count))
				continue;
			(void)snprintf(detail, detail_size, "unknown file users/%s", entry->d_name);
			(void)closedir(users_stream);
			(void)close(dir_fd);
			return EEXIST;
		}
		(void)closedir(users_stream);

		/* Removes the now-empty users/ directory. */
		status = unlinkat(dir_fd, "users", AT_REMOVEDIR);
		if (status != 0 && errno != ENOENT) {
			error = errno;
			(void)close(dir_fd);
			(void)snprintf(detail, detail_size, "rmdir users: %s", strerror(error));
			return error;
		}
	} else if (errno != ENOENT) {
		error = errno;
		(void)close(dir_fd);
		(void)snprintf(detail, detail_size, "open users: %s", strerror(error));
		return error;
	}

	/* Verifies no unknown files remain in the storage directory before removing it. */
	dir_stream = fdopendir(dir_fd);
	if (dir_stream == NULL) {
		error = errno;
		(void)close(dir_fd);
		(void)snprintf(detail, detail_size, "fdopendir %s: %s", dir_path, strerror(error));
		return error;
	}
	for (;;) {
		entry = readdir(dir_stream);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(detail, detail_size, "unknown file %s", entry->d_name);
		(void)closedir(dir_stream);
		return EEXIST;
	}
	(void)closedir(dir_stream);

	/* Removes the empty private storage directory. */
	status = rmdir(dir_path);
	if (status != 0 && errno != ENOENT) {
		error = errno;
		(void)snprintf(detail, detail_size, "rmdir %s: %s", dir_path, strerror(error));
		return error;
	}

	/* Succeeded: all known probe files and directories are removed. */
	return 0;
}

/* Waits for a child process up to timeout_ms, killing and reaping it on timeout. */
static int
probe_wait_child(
	const struct probe_state *state,
	pid_t pid,
	int timeout_ms,
	int *exit_status)
{
	int64_t deadline;
	pid_t waited;
	int status;
	int remaining;

	/* Polls waitpid until the child exits or the wait budget expires. */
	deadline = probe_clock_ms() + timeout_ms;
	for (;;) {
		waited = waitpid(pid, &status, WNOHANG);
		if (waited == pid) {
			if (exit_status != NULL)
				*exit_status = status;
			return 0;
		}
		if (waited < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			break;
		if (remaining > PROBE_POLL_STEP_MS)
			remaining = PROBE_POLL_STEP_MS;
		probe_sleep_ms(remaining);
	}

	/* Terminates and reaps an unresponsive child so no process leaks. */
	(void)kill(pid, SIGKILL);
	deadline = probe_clock_ms() + PROBE_WAIT_MS;
	for (;;) {
		waited = waitpid(pid, &status, WNOHANG);
		if (waited == pid)
			break;
		if (waited < 0 && errno != EINTR)
			break;
		if (probe_clock_ms() >= deadline)
			break;
		probe_sleep_ms(PROBE_POLL_STEP_MS);
	}

	/* Reports that the child did not exit within the wait limit. */
	return ETIMEDOUT;
}

/* Executes an absolute-path command with stdin/stdout/stderr redirected to /dev/null. */
static int
probe_run_command(
	const struct probe_state *state,
	const char *path,
	char *const argv[],
	int timeout_ms,
	int *exit_code)
{
	pid_t child;
	int devnull;
	int status;
	int error;

	/* Flushes buffered output before forking. */
	(void)fflush(stdout);
	(void)fflush(stderr);
	child = fork();
	if (child < 0)
		return errno;

	/* Runs the command silently in the child process. */
	if (child == 0) {
		probe_reset_child_signals();
		devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			(void)dup2(devnull, 0);
			(void)dup2(devnull, 1);
			(void)dup2(devnull, 2);
			if (devnull > 2)
				(void)close(devnull);
		}
		(void)execv(path, argv);
		_exit(127);
	}

	/* Waits for the child within the step timeout. */
	status = 0;
	error = probe_wait_child(state, child, timeout_ms, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status))
		return ECHILD;
	if (exit_code != NULL)
		*exit_code = WEXITSTATUS(status);

	/* Succeeded: the command exited normally. */
	return 0;
}

/* Permanently drops supplementary groups, group ID and user ID in a child process. */
static int
probe_drop_ids(
	uid_t uid,
	gid_t gid)
{
	int status;

	/* Clears supplementary groups while still root. */
	status = setgroups(0U, NULL);
	if (status != 0)
		return errno;

	/* Sets the primary group ID. */
	status = setgid(gid);
	if (status != 0)
		return errno;

	/* Sets the user ID last, relinquishing superuser privilege. */
	status = setuid(uid);
	if (status != 0)
		return errno;

	/* Succeeded: the process now runs exclusively as uid:gid. */
	return 0;
}

/* Connects a Unix stream socket to path; returns the descriptor or -1 with errno. */
static int
probe_connect_socket(
	const char *path)
{
	struct sockaddr_un address;
	size_t length;
	int fd;
	int status;

	/* Validates that the socket path fits inside sockaddr_un. */
	length = strlen(path);
	if (length >= sizeof(address.sun_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, path, length + 1U);

	/* Creates and connects the stream socket. */
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	status = connect(fd, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(fd);
		return -1;
	}

	/* Succeeded: connected socket descriptor. */
	return fd;
}

/* Sends all bytes on fd within timeout_ms. */
static int
probe_send_all(
	const struct probe_state *state,
	int fd,
	const void *data,
	size_t length,
	int timeout_ms)
{
	const unsigned char *bytes;
	struct pollfd watched;
	int64_t deadline;
	size_t done;
	ssize_t sent;
	int remaining;
	int ready;

	/* Sends chunks until the whole frame has been written or time runs out. */
	bytes = (const unsigned char *)data;
	deadline = probe_clock_ms() + timeout_ms;
	done = 0U;
	while (done < length) {
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			return ETIMEDOUT;
		watched.fd = fd;
		watched.events = POLLOUT;
		watched.revents = 0;
		ready = poll(&watched, 1U, remaining);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (ready == 0)
			return ETIMEDOUT;
		sent = send(fd, bytes + done, length - done, MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (sent == 0)
			return EPIPE;
		done += (size_t)sent;
	}

	/* Succeeded: entire buffer sent. */
	return 0;
}

/* Receives and validates one complete accountd protocol frame within timeout_ms. */
static int
probe_recv_frame(
	const struct probe_state *state,
	int fd,
	unsigned char *buffer,
	size_t capacity,
	struct acp_header *header,
	int timeout_ms)
{
	struct pollfd watched;
	int64_t deadline;
	size_t have;
	size_t wanted;
	ssize_t got;
	int remaining;
	int ready;
	int error;

	/* Rejects buffers too small to hold even a protocol header. */
	if (capacity < ACP_HEADER_SIZE)
		return EINVAL;
	if (capacity > ACP_FRAME_MAX)
		capacity = ACP_FRAME_MAX;

	/* Reads the 12-byte header first, then the remaining body bytes. */
	deadline = probe_clock_ms() + timeout_ms;
	have = 0U;
	wanted = ACP_HEADER_SIZE;
	while (have < wanted) {
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			return ETIMEDOUT;
		watched.fd = fd;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1U, remaining);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (ready == 0)
			return ETIMEDOUT;
		got = read(fd, buffer + have, wanted - have);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return EPIPE;
		have += (size_t)got;

		/* Decodes the announced length as soon as the header is complete. */
		if (wanted == ACP_HEADER_SIZE && have >= ACP_HEADER_SIZE) {
			error = acp_header_read(buffer, header);
			if (error != 0)
				return error;
			if (header->length > capacity)
				return EMSGSIZE;
			wanted = header->length;
		}
	}

	/* Validates the body items against the protocol rules. */
	error = acp_check(header->op, buffer + ACP_HEADER_SIZE, header->length - ACP_HEADER_SIZE);
	if (error != 0)
		return error;

	/* Succeeded: complete valid frame is in buffer. */
	return 0;
}

/* Sends an ACP_OP_LIST request and checks for an ACP_OP_ACCOUNTS reply. */
static int
probe_list_ping(
	const struct probe_state *state,
	const char *sock_path,
	int timeout_ms)
{
	unsigned char frame[512];
	struct acp_writer writer;
	struct acp_header header;
	size_t length;
	int fd;
	int error;

	/* Connects to the daemon socket. */
	fd = probe_connect_socket(sock_path);
	if (fd < 0)
		return errno;

	/* Sends a minimal LIST request. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_LIST, 1U);
	length = acp_end(&writer);
	if (length == 0U) {
		(void)close(fd);
		return EINVAL;
	}
	error = probe_send_all(state, fd, frame, length, timeout_ms);
	if (error != 0) {
		(void)close(fd);
		return error;
	}

	/* Waits for the matching ACCOUNTS reply. */
	error = probe_recv_frame(state, fd, frame, sizeof(frame), &header, timeout_ms);
	(void)close(fd);
	if (error != 0)
		return error;
	if (header.op != ACP_OP_ACCOUNTS || header.request != 1U)
		return EPROTO;

	/* Succeeded: the daemon answered LIST. */
	return 0;
}

/* Erases the probe's named secret on sock_path as uid:gid in a short-lived child. */
static int
probe_secret_erase_as(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid,
	gid_t gid)
{
	unsigned char frame[256];
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_header header;
	struct acp_item item;
	uint32_t err_num;
	size_t length;
	pid_t child;
	int fd;
	int status;
	int error;

	/* Forks a child to drop privileges before talking to the daemon. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;

	/* Drops to uid:gid, sends SECRET_ERASE, and accepts OK or ENOENT. */
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(uid, gid);
		if (error != 0)
			_exit(1);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(2);
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET_ERASE, 99U);
		acp_put_text(&writer, ACP_TAG_LABEL, PROBE_SECRET_LABEL);
		length = acp_end(&writer);
		if (length == 0U)
			_exit(3);
		error = probe_send_all(NULL, fd, frame, length, PROBE_WAIT_MS);
		if (error != 0)
			_exit(4);
		error = probe_recv_frame(NULL, fd, frame, sizeof(frame), &header, PROBE_WAIT_MS);
		(void)close(fd);
		if (error != 0 || header.op != ACP_OP_END)
			_exit(5);
		err_num = ACP_ERR_EIO;
		acp_read(&reader, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
		while (acp_next(&reader, &item) == 1) {
			if (item.tag == ACP_TAG_ERRNO)
				(void)acp_u32(&item, &err_num);
		}
		if (err_num == ACP_ERR_OK || err_num == ACP_ERR_ENOENT)
			_exit(0);
		_exit(6);
	}

	/* Waits for the helper child within the single-wait limit. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: the named secret is absent on the daemon. */
	return 0;
}

/* Starts the probe's private accountd child and waits up to 5 seconds for it to answer. */
static int
probe_start_daemon(
	struct probe_state *state)
{
	char *argv[6];
	int64_t deadline;
	pid_t child;
	pid_t waited;
	int devnull;
	int status;
	int remaining;
	int error;

	/* Flushes output before forking the daemon child. */
	(void)fflush(stdout);
	(void)fflush(stderr);
	child = fork();
	if (child < 0)
		return errno;

	/* Executes accountd pointing at the private socket and storage directory. */
	if (child == 0) {
		probe_reset_child_signals();
		devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			(void)dup2(devnull, 0);
			(void)dup2(devnull, 1);
			(void)dup2(devnull, 2);
			if (devnull > 2)
				(void)close(devnull);
		}
		argv[0] = PROBE_ACCOUNTD_PATH;
		argv[1] = "-s";
		argv[2] = PROBE_PRIVATE_SOCK;
		argv[3] = "-D";
		argv[4] = PROBE_PRIVATE_DIR;
		argv[5] = NULL;
		(void)execv(PROBE_ACCOUNTD_PATH, argv);
		_exit(127);
	}

	/* Records the PID immediately so cleanup can always stop it by PID. */
	state->daemon_pid = child;

	/* Polls until the daemon answers a LIST request or exits early. */
	deadline = probe_clock_ms() + PROBE_WAIT_MS;
	for (;;) {
		waited = waitpid(child, &status, WNOHANG);
		if (waited == child) {
			state->daemon_pid = -1;
			return ECHILD;
		}
		error = probe_list_ping(state, PROBE_PRIVATE_SOCK, 500);
		if (error == 0)
			return 0;
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			return ETIMEDOUT;
		if (remaining > PROBE_POLL_STEP_MS)
			remaining = PROBE_POLL_STEP_MS;
		probe_sleep_ms(remaining);
	}
}

/* Stops the private accountd process by PID with SIGTERM, escalating to SIGKILL on timeout. */
static int
probe_stop_daemon(
	struct probe_state *state,
	int expect_zero,
	int *exit_code)
{
	int64_t deadline;
	pid_t pid;
	pid_t waited;
	int status;
	int exited_cleanly;

	/* Nothing to stop when no private daemon is running. */
	pid = state->daemon_pid;
	if (pid <= 0)
		return 0;

	/* Requests an orderly shutdown by PID only. */
	(void)kill(pid, SIGTERM);
	deadline = probe_clock_ms() + PROBE_WAIT_MS;
	exited_cleanly = 0;
	status = 0;
	for (;;) {
		waited = waitpid(pid, &status, WNOHANG);
		if (waited == pid) {
			exited_cleanly = 1;
			break;
		}
		if (waited < 0) {
			if (errno == EINTR)
				continue;
			if (errno == ECHILD) {
				exited_cleanly = 1;
				break;
			}
			break;
		}
		if (probe_clock_ms() >= deadline)
			break;
		probe_sleep_ms(PROBE_POLL_STEP_MS);
	}

	/* Force-kills only if SIGTERM did not finish within the 5-second limit. */
	if (!exited_cleanly) {
		(void)kill(pid, SIGKILL);
		deadline = probe_clock_ms() + PROBE_WAIT_MS;
		for (;;) {
			waited = waitpid(pid, &status, WNOHANG);
			if (waited == pid || (waited < 0 && errno != EINTR))
				break;
			if (probe_clock_ms() >= deadline)
				break;
			probe_sleep_ms(PROBE_POLL_STEP_MS);
		}
		state->daemon_pid = -1;
		return ETIMEDOUT;
	}

	/* Clears the stored PID now that the process has been reaped. */
	state->daemon_pid = -1;
	if (WIFEXITED(status)) {
		if (exit_code != NULL)
			*exit_code = WEXITSTATUS(status);
		if (expect_zero && WEXITSTATUS(status) != 0)
			return EIO;
		return 0;
	}

	/* Reports termination by a signal rather than normal exit. */
	if (expect_zero)
		return ECHILD;

	/* Succeeded for best-effort teardown. */
	return 0;
}

/* Looks up the daemon's service user IDs, falling back to the fixed defaults. */
static void
probe_resolve_service_ids(
	struct probe_state *state)
{
	struct passwd *entry;

	/* Resolves _account or falls back to UID 82. */
	state->store_uid = (uid_t)PROBE_STORE_DEFAULT_UID;
	state->store_gid = (gid_t)PROBE_STORE_DEFAULT_UID;
	entry = getpwnam("_account");
	if (entry != NULL) {
		state->store_uid = entry->pw_uid;
		state->store_gid = entry->pw_gid;
	}

	/* Resolves _accountnet or falls back to UID 83. */
	state->net_uid = (uid_t)PROBE_NET_DEFAULT_UID;
	entry = getpwnam("_accountnet");
	if (entry != NULL)
		state->net_uid = entry->pw_uid;
}

/* Sets up temporary accounts, random secrets, clean directory and private accountd. */
static int
probe_prepare(
	struct probe_state *state)
{
	static const char *const user_names[2] = { PROBE_USER1_NAME, PROBE_USER2_NAME };
	enum probe_account_state account_states[2];
	uid_t prior_uids[2];
	struct passwd *entry;
	struct stat st;
	char detail[192];
	char *del_argv[3];
	char *add_argv[8];
	int exit_code;
	int status;
	int error;
	size_t i;

	/* Resolves expected service UIDs and checks whether system accountd is present. */
	probe_resolve_service_ids(state);
	status = lstat(ACP_SOCKET_PATH, &st);
	if (status == 0 && S_ISSOCK(st.st_mode))
		state->system_sock_present = 1;

	/* Inspects both account names first so a foreign account stops us untouched. */
	for (i = 0U; i < 2U; i++) {
		prior_uids[i] = 0U;
		entry = getpwnam(user_names[i]);
		if (entry == NULL) {
			account_states[i] = probe_classify_account(0, NULL);
		} else {
			account_states[i] = probe_classify_account(1, entry->pw_gecos);
			prior_uids[i] = entry->pw_uid;
		}
		if (account_states[i] == PROBE_ACCOUNT_FOREIGN) {
			printf("account-probe: not run (account %s is not temporary)\n", user_names[i]);
			(void)fflush(stdout);
			return PROBE_EXIT_NOT_RUN;
		}
	}

	/* Removes any leftover temporary accounts from an interrupted earlier run. */
	for (i = 0U; i < 2U; i++) {
		if (account_states[i] != PROBE_ACCOUNT_OWNED)
			continue;
		probe_add_known_uid(state, prior_uids[i]);
		del_argv[0] = PROBE_USERDEL_PATH;
		del_argv[1] = (char *)user_names[i];
		del_argv[2] = NULL;
		exit_code = -1;
		error = probe_run_command(state, PROBE_USERDEL_PATH, del_argv, PROBE_WAIT_MS, &exit_code);
		if (error != 0 || exit_code != 0) {
			probe_report(state, "setup", 0, "could not remove leftover temporary account");
			return 1;
		}
	}

	/* Creates both temporary accounts with system-chosen UIDs and no home directory. */
	for (i = 0U; i < 2U; i++) {
		add_argv[0] = PROBE_USERADD_PATH;
		add_argv[1] = "-M";
		add_argv[2] = "-s";
		add_argv[3] = PROBE_USER_SHELL;
		add_argv[4] = "-c";
		add_argv[5] = PROBE_COMMENT;
		add_argv[6] = (char *)user_names[i];
		add_argv[7] = NULL;
		exit_code = -1;
		error = probe_run_command(state, PROBE_USERADD_PATH, add_argv, PROBE_WAIT_MS, &exit_code);
		if (error != 0 || exit_code != 0) {
			probe_report(state, "setup", 0, "useradd failed");
			return 1;
		}
		if (i == 0U)
			state->user1_created = 1;
		else
			state->user2_created = 1;
	}

	/* Reads the newly assigned UIDs and verifies both are ordinary user IDs >= 1000. */
	endpwent();
	entry = getpwnam(PROBE_USER1_NAME);
	if (entry == NULL) {
		probe_report(state, "setup", 0, "getpwnam failed for first temporary user");
		return 1;
	}
	state->uid1 = entry->pw_uid;
	state->gid1 = entry->pw_gid;
	probe_add_known_uid(state, state->uid1);

	entry = getpwnam(PROBE_USER2_NAME);
	if (entry == NULL) {
		probe_report(state, "setup", 0, "getpwnam failed for second temporary user");
		return 1;
	}
	state->uid2 = entry->pw_uid;
	state->gid2 = entry->pw_gid;
	probe_add_known_uid(state, state->uid2);

	if (state->uid1 < (uid_t)PROBE_PERSON_UID_MIN ||
	    state->uid2 < (uid_t)PROBE_PERSON_UID_MIN ||
	    state->uid1 == state->uid2) {
		probe_report(state, "setup", 0, "temporary UIDs must be distinct and >= 1000");
		return 1;
	}

	/* Generates two distinct random 32-character secret tokens for this run. */
	error = probe_make_secret(state->secret1);
	if (error != 0) {
		probe_report(state, "setup", 0, "could not generate first secret");
		return 1;
	}
	error = probe_make_secret(state->secret2);
	if (error != 0) {
		probe_report(state, "setup", 0, "could not generate second secret");
		return 1;
	}
	if (strcmp(state->secret1, state->secret2) == 0) {
		probe_report(state, "setup", 0, "generated duplicate secrets");
		return 1;
	}

	/* Removes only known leftover files in the private directory before starting accountd. */
	error = probe_clean_dir(PROBE_PRIVATE_DIR,
				PROBE_PRIVATE_SOCK,
				state->known_uids,
				state->known_uid_count,
				detail,
				sizeof(detail));
	if (error != 0) {
		probe_report(state, "setup", 0, detail);
		return 1;
	}

	/* Starts the private accountd instance and waits for it to accept connections. */
	error = probe_start_daemon(state);
	if (error != 0) {
		probe_report(state, "setup", 0, "private accountd did not start");
		return 1;
	}

	/* Succeeded: temporary users, secrets and private accountd are ready. */
	probe_report(state, "setup", 1, NULL);
	return 0;
}

/* Verifies directory, socket, key and unprivileged access permissions. */
static void
probe_check_permissions(
	struct probe_state *state)
{
	struct stat st;
	char reason[192];
	DIR *dir_stream;
	pid_t child;
	int fd;
	int status;
	int ok;
	int error;
	int code;

	/* Checks that /run is a root-owned directory not writable by others. */
	ok = 1;
	reason[0] = '\0';
	status = lstat(PROBE_RUN_DIR, &st);
	if (status != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "lstat %s: %s", PROBE_RUN_DIR, strerror(errno));
	} else if (!S_ISDIR(st.st_mode)) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s is not a directory", PROBE_RUN_DIR);
	} else if (st.st_uid != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s owner is %lu, not 0", PROBE_RUN_DIR, (unsigned long)st.st_uid);
	} else if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0U) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s mode %04o allows non-root writes", PROBE_RUN_DIR, (unsigned)(st.st_mode & 07777U));
	}
	probe_report(state, "perm-run", ok, reason);

	/* Checks that the private socket and system socket (if present) are root-owned sockets. */
	ok = 1;
	reason[0] = '\0';
	status = lstat(PROBE_PRIVATE_SOCK, &st);
	if (status != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "lstat %s: %s", PROBE_PRIVATE_SOCK, strerror(errno));
	} else if (!S_ISSOCK(st.st_mode)) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s is not a socket", PROBE_PRIVATE_SOCK);
	} else if (st.st_uid != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s owner is %lu, not 0", PROBE_PRIVATE_SOCK, (unsigned long)st.st_uid);
	}
	if (ok) {
		status = lstat(ACP_SOCKET_PATH, &st);
		if (status == 0) {
			if (!S_ISSOCK(st.st_mode)) {
				ok = 0;
				(void)snprintf(reason, sizeof(reason), "%s is not a socket", ACP_SOCKET_PATH);
			} else if (st.st_uid != 0) {
				ok = 0;
				(void)snprintf(reason, sizeof(reason), "%s owner is %lu, not 0", ACP_SOCKET_PATH, (unsigned long)st.st_uid);
			}
		} else if (errno != ENOENT) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "lstat %s: %s", ACP_SOCKET_PATH, strerror(errno));
		}
	}
	probe_report(state, "perm-sockets", ok, reason);

	/* Checks private storage directory (0711 root), key (0600 root) and users/ (0700 store_uid). */
	ok = 1;
	reason[0] = '\0';
	status = lstat(PROBE_PRIVATE_DIR, &st);
	if (status != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "lstat %s: %s", PROBE_PRIVATE_DIR, strerror(errno));
	} else if (!S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 07777U) != 0711U) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s is uid %lu mode %04o, expected 0 0711", PROBE_PRIVATE_DIR, (unsigned long)st.st_uid, (unsigned)(st.st_mode & 07777U));
	}
	if (ok) {
		status = lstat(PROBE_PRIVATE_KEY, &st);
		if (status != 0) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "lstat %s: %s", PROBE_PRIVATE_KEY, strerror(errno));
		} else if (!S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 07777U) != 0600U) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s is uid %lu mode %04o, expected 0 0600", PROBE_PRIVATE_KEY, (unsigned long)st.st_uid, (unsigned)(st.st_mode & 07777U));
		}
	}
	if (ok) {
		status = lstat(PROBE_PRIVATE_USERS, &st);
		if (status != 0) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "lstat %s: %s", PROBE_PRIVATE_USERS, strerror(errno));
		} else if (!S_ISDIR(st.st_mode) || st.st_uid != state->store_uid || (st.st_mode & 07777U) != 0700U) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s is uid %lu mode %04o, expected %lu 0700", PROBE_PRIVATE_USERS, (unsigned long)st.st_uid, (unsigned)(st.st_mode & 07777U), (unsigned long)state->store_uid);
		}
	}
	probe_report(state, "perm-private-dir", ok, reason);

	/* Verifies user 1 cannot open key, read users/, or create a file in /run. */
	ok = 1;
	reason[0] = '\0';
	(void)fflush(stdout);
	child = fork();
	if (child < 0) {
		probe_report(state, "perm-user-denied", 0, "fork failed");
		return;
	}
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(state->uid1, state->gid1);
		if (error != 0)
			_exit(1);

		/* Opening the machine key must fail with EACCES. */
		fd = open(PROBE_PRIVATE_KEY, O_RDONLY);
		if (fd >= 0) {
			(void)close(fd);
			_exit(2);
		}
		if (errno != EACCES)
			_exit(3);

		/* Opening the per-user vault directory must fail with EACCES. */
		dir_stream = opendir(PROBE_PRIVATE_USERS);
		if (dir_stream != NULL) {
			(void)closedir(dir_stream);
			_exit(4);
		}
		if (errno != EACCES)
			_exit(5);

		/* Creating a file inside /run must fail with EACCES. */
		fd = open(PROBE_RUN_DENIED_FILE, O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (fd >= 0) {
			(void)close(fd);
			(void)unlink(PROBE_RUN_DENIED_FILE);
			_exit(6);
		}
		if (errno != EACCES)
			_exit(7);
		_exit(0);
	}

	/* Interprets the unprivileged child's exit code. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "child wait failed: %s", strerror(error));
	} else if (!WIFEXITED(status)) {
		ok = 0;
		(void)snprintf(reason, sizeof(reason), "child terminated abnormally");
	} else {
		code = WEXITSTATUS(status);
		if (code == 1) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "privilege drop failed");
		} else if (code == 2) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "user 1 opened key");
		} else if (code == 3) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "key open did not return EACCES");
		} else if (code == 4) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "user 1 opened users directory");
		} else if (code == 5) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "users opendir did not return EACCES");
		} else if (code == 6) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "user 1 created file in /run");
		} else if (code == 7) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "/run create did not return EACCES");
		} else if (code != 0) {
			ok = 0;
			(void)snprintf(reason, sizeof(reason), "unexpected child status %d", code);
		}
	}
	probe_report(state, "perm-user-denied", ok, reason);
}

/* Tears down everything the probe created exactly once and verifies the post-cleanup state. */
static void
probe_cleanup(
	struct probe_state *state)
{
	struct passwd *entry;
	struct stat st;
	char path[PROBE_PATH_MAX];
	char detail[192];
	char reason[192];
	char *del_argv[3];
	int exit_code;
	int status;
	int error;
	int clean_ok;

	/* Guarantees cleanup runs at most once even across error and signal paths. */
	if (state->cleaned_up)
		return;
	state->cleaned_up = 1;

	/* Ignores interrupt signals so teardown runs to completion. */
	probe_ignore_signals();
	clean_ok = 1;
	reason[0] = '\0';

	/* Stops our private accountd instance by PID if it is still running. */
	if (state->daemon_pid > 0) {
		error = probe_stop_daemon(state, 0, NULL);
		if (error != 0 && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "private accountd stop failed");
		}
	}

	/* Erases any probe secrets written to the system accountd instance. */
	if (state->system_secret_written) {
		if (state->user1_created) {
			error = probe_secret_erase_as(NULL, ACP_SOCKET_PATH, state->uid1, state->gid1);
			if (error != 0 && clean_ok) {
				clean_ok = 0;
				(void)snprintf(reason, sizeof(reason), "system secret erase failed for user 1");
			}
		}
		if (state->user2_created) {
			error = probe_secret_erase_as(NULL, ACP_SOCKET_PATH, state->uid2, state->gid2);
			if (error != 0 && clean_ok) {
				clean_ok = 0;
				(void)snprintf(reason, sizeof(reason), "system secret erase failed for user 2");
			}
		}
	}

	/* Deletes the first temporary account when created by this run. */
	if (state->user1_created) {
		del_argv[0] = PROBE_USERDEL_PATH;
		del_argv[1] = PROBE_USER1_NAME;
		del_argv[2] = NULL;
		exit_code = -1;
		error = probe_run_command(NULL, PROBE_USERDEL_PATH, del_argv, PROBE_WAIT_MS, &exit_code);
		if ((error != 0 || exit_code != 0) && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "userdel failed for %s", PROBE_USER1_NAME);
		}
	}

	/* Deletes the second temporary account when created by this run. */
	if (state->user2_created) {
		del_argv[0] = PROBE_USERDEL_PATH;
		del_argv[1] = PROBE_USER2_NAME;
		del_argv[2] = NULL;
		exit_code = -1;
		error = probe_run_command(NULL, PROBE_USERDEL_PATH, del_argv, PROBE_WAIT_MS, &exit_code);
		if ((error != 0 || exit_code != 0) && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "userdel failed for %s", PROBE_USER2_NAME);
		}
	}

	/* Removes the temporary peer-credential probe socket if a signal left it behind. */
	error = probe_unlink_socket_only(PROBE_PEER_SOCK, detail, sizeof(detail));
	if (error != 0 && clean_ok) {
		clean_ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s", detail);
	}

	/* Removes the private socket and explicitly named files inside the private directory. */
	error = probe_clean_dir(PROBE_PRIVATE_DIR,
				PROBE_PRIVATE_SOCK,
				state->known_uids,
				state->known_uid_count,
				detail,
				sizeof(detail));
	if (error != 0 && clean_ok) {
		clean_ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s", detail);
	}

	/* Verifies both temporary accounts are no longer resolvable via getpwnam. */
	endpwent();
	if (state->user1_created) {
		entry = getpwnam(PROBE_USER1_NAME);
		if (entry != NULL && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s still exists", PROBE_USER1_NAME);
		}
	}
	if (state->user2_created) {
		entry = getpwnam(PROBE_USER2_NAME);
		if (entry != NULL && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s still exists", PROBE_USER2_NAME);
		}
	}

	/* Verifies the private socket and storage directory no longer exist. */
	status = lstat(PROBE_PRIVATE_SOCK, &st);
	if ((status == 0 || errno != ENOENT) && clean_ok) {
		clean_ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s still exists", PROBE_PRIVATE_SOCK);
	}
	status = lstat(PROBE_PRIVATE_DIR, &st);
	if ((status == 0 || errno != ENOENT) && clean_ok) {
		clean_ok = 0;
		(void)snprintf(reason, sizeof(reason), "%s still exists", PROBE_PRIVATE_DIR);
	}

	/* Verifies system accountd's per-user vault files for our temporary UIDs are absent. */
	if (state->user1_created && state->uid1 >= (uid_t)PROBE_PERSON_UID_MIN) {
		(void)snprintf(path, sizeof(path), "%s/%lu", PROBE_SYSTEM_USERS_DIR, (unsigned long)state->uid1);
		status = lstat(path, &st);
		if ((status == 0 || errno != ENOENT) && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s still exists", path);
		}
	}
	if (state->user2_created && state->uid2 >= (uid_t)PROBE_PERSON_UID_MIN) {
		(void)snprintf(path, sizeof(path), "%s/%lu", PROBE_SYSTEM_USERS_DIR, (unsigned long)state->uid2);
		status = lstat(path, &st);
		if ((status == 0 || errno != ENOENT) && clean_ok) {
			clean_ok = 0;
			(void)snprintf(reason, sizeof(reason), "%s still exists", path);
		}
	}

	/* Emits the single post-cleanup verification result line. */
	probe_report(state, "cleanup", clean_ok, reason);
}
