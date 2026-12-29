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
#define PROBE_SYSTEM_DEV	"/dev/system"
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
#define PROBE_SERVICE_POLL_MS	200

/* Buffer limits for paths, messages, known user IDs and log tail scans. */
#define PROBE_PATH_MAX		256U
#define PROBE_LINE_MAX		512U
#define PROBE_KNOWN_UID_MAX	4U
#define PROBE_LOG_TAIL_MAX	(4U * 1024U * 1024U)
#define PROBE_LOG_CHUNK_SIZE	8192U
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
 * One process entry copied from /dev/system for locating accountd processes.
 */
struct probe_proc {
	pid_t pid;
	pid_t ppid;
	uid_t uid;
	char command[KERN_SYSTEM_PROCESS_COMMAND_MAX];
};

/*
 * Dynamically sized process table snapshot returned by /dev/system.
 */
struct probe_proc_list {
	struct probe_proc *items;
	size_t count;
	size_t capacity;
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
	pid_t store_pid;
	pid_t net_pid;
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
static int probe_fd_secret_save(const struct probe_state *state, int fd, uint32_t request, const char *label, const void *secret, size_t secret_len, uint32_t *proto_err);
static int probe_fd_secret_load(const struct probe_state *state, int fd, uint32_t request, const char *label, uint32_t *proto_err, unsigned char *out, size_t out_cap, size_t *out_len);
static int probe_fd_secret_erase(const struct probe_state *state, int fd, uint32_t request, const char *label, uint32_t *proto_err);
static int probe_secret_erase_as(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid);
static int probe_run_as_save(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid, const char *secret);
static int probe_run_as_load(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid, uint32_t expected_err, const char *expected_secret);
static int probe_run_as_erase(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid);
static int probe_run_euid_load(const struct probe_state *state, const char *sock_path, uid_t ruid, gid_t rgid, uid_t euid, gid_t egid, const char *expected_secret);
static int probe_run_fd_after_uid_change(const struct probe_state *state, const char *sock_path, uid_t uid1, gid_t gid1, uid_t uid2, gid_t gid2, const char *expected_secret);
static int probe_run_refused(const struct probe_state *state, const char *sock_path, uid_t uid, gid_t gid);
static int probe_poll_read_byte(const struct probe_state *state, int fd, unsigned char *out, int timeout_ms);
static int probe_peer_case(const struct probe_state *state, int listen_fd, uid_t uid, gid_t gid, int switch_uid, uid_t next_uid, gid_t next_gid, char *reason, size_t reason_size);
static void probe_check_daemon_isolation(struct probe_state *state, const char *sock_path, const char *prefix, int is_system);
static void probe_check_kernel_getpeereid(struct probe_state *state);
static void probe_check_user_separation(struct probe_state *state);
static void probe_proc_list_free(struct probe_proc_list *list);
static int probe_proc_list_take(struct probe_proc_list *list);
static int probe_find_private_children(const struct probe_proc_list *list, pid_t daemon_pid, uid_t store_uid, uid_t net_uid, pid_t *store_pid, pid_t *net_pid);
static int probe_wait_stopped(pid_t pid, int timeout_ms);
static int probe_try_attach_denied(const struct probe_state *state, uid_t as_uid, gid_t as_gid, pid_t target_pid, char *reason, size_t reason_size);
static int probe_try_attach_control(const struct probe_state *state, char *reason, size_t reason_size);
static void probe_check_trace(struct probe_state *state);
static int probe_open_active_client(const struct probe_state *state, const char *sock_path, int *fd_out);
static int probe_bytes_contain(const unsigned char *haystack, size_t haystack_len, const char *needle);
static int probe_stream_has_secret(int fd, size_t tail_max, const char *secret1, const char *secret2, int *found);
static void probe_check_private_restart(struct probe_state *state);
static int probe_find_service_store(const struct probe_proc_list *list, pid_t own_daemon_pid, uid_t store_uid, pid_t *store_pid, pid_t *parent_pid, size_t *match_count);
static void probe_check_service_restart(struct probe_state *state);
static void probe_check_log_clean(struct probe_state *state);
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
	uid_t real_uid;
	uid_t eff_uid;
	int arg_diff;
	int prep_result;
	int stat_result;
	int aborted;

	/* Initializes the run state before inspecting arguments or environment. */
	memset(&state, 0, sizeof(state));
	state.daemon_pid = -1;
	state.store_pid = -1;
	state.net_pid = -1;

	/* Parses the optional --service flag and rejects unknown arguments. */
	if (argc == 2) {
		arg_diff = strcmp(argv[1], "--service");
		if (arg_diff == 0) {
			state.service_mode = 1;
		} else {
			fprintf(stderr, "usage: account-probe [--service]\n");
			printf("account-probe: FAIL (1)\n");
			(void)fflush(stdout);
			return 1;
		}
	} else if (argc != 1) {
		fprintf(stderr, "usage: account-probe [--service]\n");
		printf("account-probe: FAIL (1)\n");
		(void)fflush(stdout);
		return 1;
	}

	/* Refuses to run without root privileges. */
	real_uid = getuid();
	eff_uid = geteuid();
	if (real_uid != 0 || eff_uid != 0) {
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
	if (prep_result == 0) {
		aborted = probe_aborted(&state);
		if (!aborted)
			probe_check_permissions(&state);
		aborted = probe_aborted(&state);
		if (!aborted)
			probe_check_user_separation(&state);
		aborted = probe_aborted(&state);
		if (!aborted)
			probe_check_trace(&state);
		aborted = probe_aborted(&state);
		if (!aborted)
			probe_check_private_restart(&state);
		aborted = probe_aborted(&state);
		if (!aborted && state.service_mode)
			probe_check_service_restart(&state);
		aborted = probe_aborted(&state);
		if (!aborted)
			probe_check_log_clean(&state);

		/* Records a timeout or signal interruption that ended the run early. */
		aborted = probe_aborted(&state);
		if (aborted)
			probe_report(&state, "run", 0, "interrupted or timed out");
	}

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
	/* Clears the alarm, ignores interrupt signals and resets the flag for cleanup waits. */
	(void)alarm(0U);
	(void)signal(SIGINT, SIG_IGN);
	(void)signal(SIGTERM, SIG_IGN);
	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGALRM, SIG_IGN);
	probe_caught_signal = 0;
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
	int is_dot;
	int is_dotdot;
	int is_known;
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
			is_dot = strcmp(entry->d_name, ".") == 0;
			is_dotdot = strcmp(entry->d_name, "..") == 0;
			if (is_dot || is_dotdot)
				continue;
			is_known = probe_is_known_user_file(entry->d_name, uids, uid_count);
			if (is_known)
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
		is_dot = strcmp(entry->d_name, ".") == 0;
		is_dotdot = strcmp(entry->d_name, "..") == 0;
		if (is_dot || is_dotdot)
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
	int64_t now;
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
		now = probe_clock_ms();
		if (now >= deadline)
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

/* Sends ACP_OP_SECRET_SAVE over fd and extracts the protocol error number. */
static int
probe_fd_secret_save(
	const struct probe_state *state,
	int fd,
	uint32_t request,
	const char *label,
	const void *secret,
	size_t secret_len,
	uint32_t *proto_err)
{
	unsigned char frame[512];
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_header header;
	struct acp_item item;
	uint32_t err_num;
	size_t length;
	int found_err;
	int next_item;
	int error;

	/* Encodes the SECRET_SAVE request frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET_SAVE, request);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secret, secret_len);
	length = acp_end(&writer);
	if (length == 0U) {
		probe_wipe(frame, sizeof(frame));
		return EINVAL;
	}

	/* Sends the request and receives the END reply. */
	error = probe_send_all(state, fd, frame, length, PROBE_WAIT_MS);
	probe_wipe(frame, sizeof(frame));
	if (error != 0)
		return error;
	error = probe_recv_frame(state, fd, frame, sizeof(frame), &header, PROBE_WAIT_MS);
	if (error != 0) {
		probe_wipe(frame, sizeof(frame));
		return error;
	}
	if (header.op != ACP_OP_END || header.request != request) {
		probe_wipe(frame, sizeof(frame));
		return EPROTO;
	}

	/* Extracts the protocol error number from the END items. */
	err_num = ACP_ERR_EIO;
	found_err = 0;
	acp_read(&reader, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	for (;;) {
		next_item = acp_next(&reader, &item);
		if (next_item != 1)
			break;
		if (item.tag == ACP_TAG_ERRNO) {
			error = acp_u32(&item, &err_num);
			if (error == 0)
				found_err = 1;
		}
	}
	probe_wipe(frame, sizeof(frame));
	if (!found_err)
		return EPROTO;
	*proto_err = err_num;

	/* Succeeded: reply decoded. */
	return 0;
}

/* Sends ACP_OP_SECRET_LOAD over fd and returns either the protocol error or secret bytes. */
static int
probe_fd_secret_load(
	const struct probe_state *state,
	int fd,
	uint32_t request,
	const char *label,
	uint32_t *proto_err,
	unsigned char *out,
	size_t out_cap,
	size_t *out_len)
{
	unsigned char frame[512];
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_header header;
	struct acp_item item;
	uint32_t err_num;
	size_t length;
	int found_err;
	int found_secret;
	int next_item;
	int error;

	/* Clears outputs before issuing the request. */
	*proto_err = ACP_ERR_EIO;
	*out_len = 0U;

	/* Encodes and sends the SECRET_LOAD request frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET_LOAD, request);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	length = acp_end(&writer);
	if (length == 0U)
		return EINVAL;
	error = probe_send_all(state, fd, frame, length, PROBE_WAIT_MS);
	if (error != 0)
		return error;

	/* Receives either ACP_OP_SECRET (found) or ACP_OP_END (not found / error). */
	error = probe_recv_frame(state, fd, frame, sizeof(frame), &header, PROBE_WAIT_MS);
	if (error != 0) {
		probe_wipe(frame, sizeof(frame));
		return error;
	}
	if (header.request != request || (header.op != ACP_OP_SECRET && header.op != ACP_OP_END)) {
		probe_wipe(frame, sizeof(frame));
		return EPROTO;
	}

	/* Parses ERRNO and optional SECRET items from the reply body. */
	err_num = ACP_ERR_EIO;
	found_err = 0;
	found_secret = 0;
	acp_read(&reader, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	for (;;) {
		next_item = acp_next(&reader, &item);
		if (next_item != 1)
			break;
		if (item.tag == ACP_TAG_ERRNO) {
			error = acp_u32(&item, &err_num);
			if (error == 0)
				found_err = 1;
		} else if (item.tag == ACP_TAG_SECRET) {
			if (item.length > out_cap) {
				probe_wipe(frame, sizeof(frame));
				return EMSGSIZE;
			}
			memcpy(out, item.data, item.length);
			*out_len = item.length;
			found_secret = 1;
		}
	}
	probe_wipe(frame, sizeof(frame));
	if (!found_err)
		return EPROTO;
	if (header.op == ACP_OP_SECRET && (err_num != ACP_ERR_OK || !found_secret))
		return EPROTO;
	*proto_err = err_num;

	/* Succeeded: load reply decoded. */
	return 0;
}

/* Sends ACP_OP_SECRET_ERASE over fd and extracts the protocol error number. */
static int
probe_fd_secret_erase(
	const struct probe_state *state,
	int fd,
	uint32_t request,
	const char *label,
	uint32_t *proto_err)
{
	unsigned char frame[256];
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_header header;
	struct acp_item item;
	uint32_t err_num;
	size_t length;
	int found_err;
	int next_item;
	int error;

	/* Encodes and sends the SECRET_ERASE request frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET_ERASE, request);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	length = acp_end(&writer);
	if (length == 0U)
		return EINVAL;
	error = probe_send_all(state, fd, frame, length, PROBE_WAIT_MS);
	if (error != 0)
		return error;

	/* Receives and validates the END reply frame. */
	error = probe_recv_frame(state, fd, frame, sizeof(frame), &header, PROBE_WAIT_MS);
	if (error != 0)
		return error;
	if (header.op != ACP_OP_END || header.request != request)
		return EPROTO;

	/* Extracts the protocol error number from the END items. */
	err_num = ACP_ERR_EIO;
	found_err = 0;
	acp_read(&reader, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	for (;;) {
		next_item = acp_next(&reader, &item);
		if (next_item != 1)
			break;
		if (item.tag == ACP_TAG_ERRNO) {
			error = acp_u32(&item, &err_num);
			if (error == 0)
				found_err = 1;
		}
	}
	if (!found_err)
		return EPROTO;
	*proto_err = err_num;

	/* Succeeded: erase reply decoded. */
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
	uint32_t err_num;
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
		err_num = ACP_ERR_EIO;
		error = probe_fd_secret_erase(NULL, fd, 99U, PROBE_SECRET_LABEL, &err_num);
		(void)close(fd);
		if (error != 0)
			_exit(3);
		if (err_num == ACP_ERR_OK || err_num == ACP_ERR_ENOENT)
			_exit(0);
		_exit(4);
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

/* Saves secret under PROBE_SECRET_LABEL as uid:gid in a child process. */
static int
probe_run_as_save(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid,
	gid_t gid,
	const char *secret)
{
	uint32_t proto_err;
	pid_t child;
	int fd;
	int status;
	int error;

	/* Forks a child to connect after permanently dropping to uid:gid. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(uid, gid);
		if (error != 0)
			_exit(1);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(2);
		proto_err = ACP_ERR_EIO;
		error = probe_fd_secret_save(NULL, fd, 10U, PROBE_SECRET_LABEL, secret, PROBE_SECRET_LEN, &proto_err);
		(void)close(fd);
		if (error != 0 || proto_err != ACP_ERR_OK)
			_exit(3);
		_exit(0);
	}

	/* Waits for the save helper to exit with status 0. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: the daemon stored the secret. */
	return 0;
}

/* Loads PROBE_SECRET_LABEL as uid:gid and verifies protocol error and optional value. */
static int
probe_run_as_load(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid,
	gid_t gid,
	uint32_t expected_err,
	const char *expected_secret)
{
	unsigned char got[PROBE_SECRET_LEN + 16U];
	size_t got_len;
	uint32_t proto_err;
	pid_t child;
	int fd;
	int status;
	int error;
	int differs;

	/* Forks a child to connect after permanently dropping to uid:gid. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(uid, gid);
		if (error != 0)
			_exit(1);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(2);
		proto_err = ACP_ERR_EIO;
		got_len = 0U;
		error = probe_fd_secret_load(NULL, fd, 11U, PROBE_SECRET_LABEL, &proto_err, got, sizeof(got), &got_len);
		(void)close(fd);
		if (error != 0) {
			probe_wipe(got, sizeof(got));
			_exit(3);
		}
		if (proto_err != expected_err) {
			probe_wipe(got, sizeof(got));
			_exit(4);
		}
		if (expected_err == ACP_ERR_OK) {
			differs = 1;
			if (got_len == PROBE_SECRET_LEN)
				differs = memcmp(got, expected_secret, PROBE_SECRET_LEN);
			probe_wipe(got, sizeof(got));
			if (differs != 0)
				_exit(5);
		} else {
			probe_wipe(got, sizeof(got));
		}
		_exit(0);
	}

	/* Waits for the load helper to exit with status 0. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: reply matched the expected error and secret bytes. */
	return 0;
}

/* Erases PROBE_SECRET_LABEL as uid:gid and expects ACP_ERR_OK. */
static int
probe_run_as_erase(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid,
	gid_t gid)
{
	uint32_t proto_err;
	pid_t child;
	int fd;
	int status;
	int error;

	/* Forks a child to erase the label as uid:gid. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(uid, gid);
		if (error != 0)
			_exit(1);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(2);
		proto_err = ACP_ERR_EIO;
		error = probe_fd_secret_erase(NULL, fd, 12U, PROBE_SECRET_LABEL, &proto_err);
		(void)close(fd);
		if (error != 0 || proto_err != ACP_ERR_OK)
			_exit(3);
		_exit(0);
	}

	/* Waits for the erase helper to succeed. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: the secret was erased. */
	return 0;
}

/* Connects with real=ruid and effective=euid and checks accountd serves euid's secret. */
static int
probe_run_euid_load(
	const struct probe_state *state,
	const char *sock_path,
	uid_t ruid,
	gid_t rgid,
	uid_t euid,
	gid_t egid,
	const char *expected_secret)
{
	unsigned char got[PROBE_SECRET_LEN + 16U];
	size_t got_len;
	uint32_t proto_err;
	uid_t cur_uid;
	uid_t cur_euid;
	pid_t child;
	int fd;
	int status;
	int error;
	int differs;

	/* Forks a child that splits its real and effective UIDs before connecting. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		status = setgroups(0U, NULL);
		if (status != 0)
			_exit(1);
		status = setregid(rgid, egid);
		if (status != 0)
			_exit(2);
		status = setreuid(ruid, euid);
		if (status != 0)
			_exit(3);
		cur_uid = getuid();
		cur_euid = geteuid();
		if (cur_uid != ruid || cur_euid != euid)
			_exit(4);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(5);
		proto_err = ACP_ERR_EIO;
		got_len = 0U;
		error = probe_fd_secret_load(NULL, fd, 13U, PROBE_SECRET_LABEL, &proto_err, got, sizeof(got), &got_len);
		(void)close(fd);
		if (error != 0 || proto_err != ACP_ERR_OK) {
			probe_wipe(got, sizeof(got));
			_exit(6);
		}
		differs = 1;
		if (got_len == PROBE_SECRET_LEN)
			differs = memcmp(got, expected_secret, PROBE_SECRET_LEN);
		probe_wipe(got, sizeof(got));
		if (differs != 0)
			_exit(7);
		_exit(0);
	}

	/* Waits for the effective-UID helper to finish. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: accountd served the effective user. */
	return 0;
}

/* Connects as user 1, switches permanently to user 2, and checks the fd stays user 1. */
static int
probe_run_fd_after_uid_change(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid1,
	gid_t gid1,
	uid_t uid2,
	gid_t gid2,
	const char *expected_secret)
{
	unsigned char got[PROBE_SECRET_LEN + 16U];
	size_t got_len;
	uint32_t proto_err;
	uid_t cur_uid;
	uid_t cur_euid;
	pid_t child;
	int fd;
	int status;
	int error;
	int differs;

	/* Forks a root child so it can connect with euid=uid1 and later switch to uid2. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		status = setgroups(0U, NULL);
		if (status != 0)
			_exit(1);
		status = setegid(gid1);
		if (status != 0)
			_exit(2);
		status = seteuid(uid1);
		if (status != 0)
			_exit(3);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(4);

		/* Regains root briefly, then permanently switches to user 2 while holding fd. */
		status = seteuid(0);
		if (status != 0)
			_exit(5);
		status = setegid(0);
		if (status != 0)
			_exit(6);
		error = probe_drop_ids(uid2, gid2);
		if (error != 0)
			_exit(7);
		cur_uid = getuid();
		cur_euid = geteuid();
		if (cur_uid != uid2 || cur_euid != uid2)
			_exit(8);

		/* Uses the pre-connected fd and expects user 1's secret. */
		proto_err = ACP_ERR_EIO;
		got_len = 0U;
		error = probe_fd_secret_load(NULL, fd, 14U, PROBE_SECRET_LABEL, &proto_err, got, sizeof(got), &got_len);
		(void)close(fd);
		if (error != 0 || proto_err != ACP_ERR_OK) {
			probe_wipe(got, sizeof(got));
			_exit(9);
		}
		differs = 1;
		if (got_len == PROBE_SECRET_LEN)
			differs = memcmp(got, expected_secret, PROBE_SECRET_LEN);
		probe_wipe(got, sizeof(got));
		if (differs != 0)
			_exit(10);
		_exit(0);
	}

	/* Waits for the post-connect UID switch helper. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: connection identity stayed bound to connect time. */
	return 0;
}

/* Verifies that connecting as uid:gid causes the daemon to close the socket immediately. */
static int
probe_run_refused(
	const struct probe_state *state,
	const char *sock_path,
	uid_t uid,
	gid_t gid)
{
	struct pollfd watched;
	unsigned char byte;
	pid_t child;
	ssize_t got;
	int fd;
	int ready;
	int status;
	int error;

	/* Forks a child that drops to the non-person UID and connects. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return errno;
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(uid, gid);
		if (error != 0)
			_exit(1);
		fd = probe_connect_socket(sock_path);
		if (fd < 0)
			_exit(2);

		/* Expects immediate EOF without sending any frame. */
		watched.fd = fd;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1U, PROBE_WAIT_MS);
		if (ready <= 0) {
			(void)close(fd);
			_exit(3);
		}
		got = read(fd, &byte, 1U);
		(void)close(fd);
		if (got != 0)
			_exit(4);
		_exit(0);
	}

	/* Waits for the refusal helper to confirm EOF. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0)
		return error;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: service UID was immediately closed. */
	return 0;
}

/* Waits for and reads a single synchronization byte from fd within timeout_ms. */
static int
probe_poll_read_byte(
	const struct probe_state *state,
	int fd,
	unsigned char *out,
	int timeout_ms)
{
	struct pollfd watched;
	int64_t deadline;
	ssize_t got;
	int remaining;
	int ready;

	/* Loops over EINTR until one byte arrives or the deadline expires. */
	deadline = probe_clock_ms() + timeout_ms;
	for (;;) {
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
		got = read(fd, out, 1U);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return EPIPE;
		return 0;
	}
}

/* Runs one direct kernel getpeereid handshake against listen_fd, optionally changing UID after connect. */
static int
probe_peer_case(
	const struct probe_state *state,
	int listen_fd,
	uid_t uid,
	gid_t gid,
	int switch_uid,
	uid_t next_uid,
	gid_t next_gid,
	char *reason,
	size_t reason_size)
{
	struct pollfd watched;
	unsigned char marker;
	uid_t peer_uid;
	gid_t peer_gid;
	uid_t cur_uid;
	uid_t cur_euid;
	pid_t child;
	int accepted_fd;
	int client_fd;
	int ready;
	int status;
	int error;

	/* Forks a child that connects under the chosen UID/GID and checks the server's peer ID. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0) {
		(void)snprintf(reason, reason_size, "fork failed");
		return errno;
	}
	if (child == 0) {
		probe_reset_child_signals();
		(void)close(listen_fd);
		if (switch_uid) {
			status = setgroups(0U, NULL);
			if (status != 0)
				_exit(1);
			status = setegid(gid);
			if (status != 0)
				_exit(2);
			status = seteuid(uid);
			if (status != 0)
				_exit(3);
		} else if (uid != 0 || gid != 0) {
			error = probe_drop_ids(uid, gid);
			if (error != 0)
				_exit(4);
		}
		client_fd = probe_connect_socket(PROBE_PEER_SOCK);
		if (client_fd < 0)
			_exit(5);

		/* Changes UID permanently after connect when testing credential immutability. */
		if (switch_uid) {
			status = seteuid(0);
			if (status != 0)
				_exit(6);
			status = setegid(0);
			if (status != 0)
				_exit(7);
			error = probe_drop_ids(next_uid, next_gid);
			if (error != 0)
				_exit(8);
			cur_uid = getuid();
			cur_euid = geteuid();
			if (cur_uid != next_uid || cur_euid != next_uid)
				_exit(9);
		}

		/* Verifies the client side sees the listening root process (0, 0). */
		peer_uid = (uid_t)-1;
		peer_gid = (gid_t)-1;
		status = getpeereid(client_fd, &peer_uid, &peer_gid);
		if (status != 0 || peer_uid != 0 || peer_gid != 0) {
			(void)close(client_fd);
			_exit(10);
		}

		/* Signals parent that connect (and any UID change) has completed, then waits for ack. */
		marker = 'S';
		error = probe_send_all(NULL, client_fd, &marker, 1U, PROBE_WAIT_MS);
		if (error != 0) {
			(void)close(client_fd);
			_exit(11);
		}
		error = probe_poll_read_byte(NULL, client_fd, &marker, PROBE_WAIT_MS);
		(void)close(client_fd);
		if (error != 0 || marker != 'D')
			_exit(12);
		_exit(0);
	}

	/* Waits for the incoming connection on the listening socket. */
	watched.fd = listen_fd;
	watched.events = POLLIN;
	watched.revents = 0;
	ready = poll(&watched, 1U, PROBE_WAIT_MS);
	if (ready <= 0) {
		(void)probe_wait_child(state, child, 100, NULL);
		(void)snprintf(reason, reason_size, "accept timed out");
		return ETIMEDOUT;
	}
	accepted_fd = accept(listen_fd, NULL, NULL);
	if (accepted_fd < 0) {
		error = errno;
		(void)probe_wait_child(state, child, 100, NULL);
		(void)snprintf(reason, reason_size, "accept failed: %s", strerror(error));
		return error;
	}

	/* Waits until the child confirms connect and any post-connect UID switch finished. */
	marker = 0U;
	error = probe_poll_read_byte(state, accepted_fd, &marker, PROBE_WAIT_MS);
	if (error != 0 || marker != 'S') {
		(void)close(accepted_fd);
		(void)probe_wait_child(state, child, PROBE_WAIT_MS, NULL);
		(void)snprintf(reason, reason_size, "handshake marker missing");
		return EIO;
	}

	/* Checks that the server sees the child's connect-time UID and GID. */
	peer_uid = (uid_t)-1;
	peer_gid = (gid_t)-1;
	status = getpeereid(accepted_fd, &peer_uid, &peer_gid);
	marker = 'D';
	(void)probe_send_all(state, accepted_fd, &marker, 1U, PROBE_WAIT_MS);
	(void)close(accepted_fd);
	if (status != 0) {
		error = errno;
		(void)probe_wait_child(state, child, PROBE_WAIT_MS, NULL);
		(void)snprintf(reason, reason_size, "server getpeereid failed: %s", strerror(error));
		return error;
	}
	if (peer_uid != uid || peer_gid != gid) {
		(void)probe_wait_child(state, child, PROBE_WAIT_MS, NULL);
		(void)snprintf(reason, reason_size, "server getpeereid got %lu:%lu, expected %lu:%lu", (unsigned long)peer_uid, (unsigned long)peer_gid, (unsigned long)uid, (unsigned long)gid);
		return EPROTO;
	}

	/* Confirms the child verified root (0:0) as the listener peer identity. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0) {
		(void)snprintf(reason, reason_size, "child wait failed: %s", strerror(error));
		return error;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		(void)snprintf(reason, reason_size, "client getpeereid check failed (status %d)", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return EIO;
	}

	/* Succeeded: both ends observed the expected connect-time credentials. */
	return 0;
}

/* Exercises secret isolation, effective UID, post-connect UID change and service-UID refusal on one daemon. */
static void
probe_check_daemon_isolation(
	struct probe_state *state,
	const char *sock_path,
	const char *prefix,
	int is_system)
{
	char check_name[64];
	int aborted;
	int error;
	int ok;

	/* User 1 saves a secret and reads it back. */
	(void)snprintf(check_name, sizeof(check_name), "%s-save-load", prefix);
	error = probe_run_as_save(state, sock_path, state->uid1, state->gid1, state->secret1);
	if (error == 0 && is_system)
		state->system_secret_written = 1;
	if (error == 0)
		error = probe_run_as_load(state, sock_path, state->uid1, state->gid1, ACP_ERR_OK, state->secret1);
	probe_report(state, check_name, error == 0, "user 1 save or load failed");
	aborted = probe_aborted(state);
	if (aborted)
		return;

	/* User 2 sees ENOENT initially; both users hold independent values under the same label. */
	(void)snprintf(check_name, sizeof(check_name), "%s-isolation", prefix);
	ok = 1;
	error = probe_run_as_load(state, sock_path, state->uid2, state->gid2, ACP_ERR_ENOENT, NULL);
	if (error != 0)
		ok = 0;
	if (ok) {
		error = probe_run_as_save(state, sock_path, state->uid2, state->gid2, state->secret2);
		if (error == 0 && is_system)
			state->system_secret_written = 1;
		if (error != 0)
			ok = 0;
	}
	if (ok) {
		error = probe_run_as_load(state, sock_path, state->uid1, state->gid1, ACP_ERR_OK, state->secret1);
		if (error != 0)
			ok = 0;
	}
	if (ok) {
		error = probe_run_as_load(state, sock_path, state->uid2, state->gid2, ACP_ERR_OK, state->secret2);
		if (error != 0)
			ok = 0;
	}
	if (ok) {
		error = probe_run_as_save(state, sock_path, state->uid1, state->gid1, state->secret1);
		if (error != 0)
			ok = 0;
	}
	if (ok) {
		error = probe_run_as_load(state, sock_path, state->uid2, state->gid2, ACP_ERR_OK, state->secret2);
		if (error != 0)
			ok = 0;
	}
	probe_report(state, check_name, ok, "users did not stay isolated");
	aborted = probe_aborted(state);
	if (aborted)
		return;

	/* Process with real=user 1 and effective=user 2 is treated as user 2. */
	(void)snprintf(check_name, sizeof(check_name), "%s-euid", prefix);
	error = probe_run_euid_load(state, sock_path, state->uid1, state->gid1, state->uid2, state->gid2, state->secret2);
	probe_report(state, check_name, error == 0, "effective UID was not used for peer identity");
	aborted = probe_aborted(state);
	if (aborted)
		return;

	/* User 2 erasing the label removes only user 2's secret while user 1's stays intact. */
	(void)snprintf(check_name, sizeof(check_name), "%s-erase", prefix);
	ok = 1;
	error = probe_run_as_erase(state, sock_path, state->uid2, state->gid2);
	if (error != 0)
		ok = 0;
	if (ok) {
		error = probe_run_as_load(state, sock_path, state->uid2, state->gid2, ACP_ERR_ENOENT, NULL);
		if (error != 0)
			ok = 0;
	}
	if (ok) {
		error = probe_run_as_load(state, sock_path, state->uid1, state->gid1, ACP_ERR_OK, state->secret1);
		if (error != 0)
			ok = 0;
	}
	probe_report(state, check_name, ok, "user 2 erase affected user 1 or failed");
	aborted = probe_aborted(state);
	if (aborted)
		return;

	/* An fd connected as user 1 stays user 1 even after the process changes UID to user 2. */
	(void)snprintf(check_name, sizeof(check_name), "%s-fd-after-uid", prefix);
	error = probe_run_fd_after_uid_change(state, sock_path, state->uid1, state->gid1, state->uid2, state->gid2, state->secret1);
	probe_report(state, check_name, error == 0, "connected fd did not preserve connect-time UID");
	aborted = probe_aborted(state);
	if (aborted)
		return;

	/* Greeter (78) and store (82) UIDs are closed immediately upon connecting. */
	(void)snprintf(check_name, sizeof(check_name), "%s-service-refused", prefix);
	ok = 1;
	error = probe_run_refused(state, sock_path, (uid_t)PROBE_GREETER_UID, (gid_t)PROBE_GREETER_UID);
	if (error != 0)
		ok = 0;
	if (ok) {
		error = probe_run_refused(state, sock_path, (uid_t)PROBE_STORE_DEFAULT_UID, (gid_t)PROBE_STORE_DEFAULT_UID);
		if (error != 0)
			ok = 0;
	}
	probe_report(state, check_name, ok, "UID 78 or 82 was not immediately closed");
}

/* Verifies kernel getpeereid directly on a local listening socket owned by root. */
static void
probe_check_kernel_getpeereid(
	struct probe_state *state)
{
	struct sockaddr_un address;
	char detail[192];
	char reason[192];
	mode_t old_mask;
	size_t length;
	int listen_fd;
	int status;
	int aborted;
	int error;
	int ok;

	/* Removes any stale temporary peer socket before binding. */
	ok = 1;
	reason[0] = '\0';
	error = probe_unlink_socket_only(PROBE_PEER_SOCK, detail, sizeof(detail));
	if (error != 0) {
		probe_report(state, "kernel-getpeereid", 0, detail);
		return;
	}

	/* Opens, binds and publishes the temporary listening socket for all users. */
	listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (listen_fd < 0) {
		probe_report(state, "kernel-getpeereid", 0, "socket creation failed");
		return;
	}
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	length = strlen(PROBE_PEER_SOCK);
	memcpy(address.sun_path, PROBE_PEER_SOCK, length + 1U);
	old_mask = umask(0177);
	status = bind(listen_fd, (const struct sockaddr *)&address, sizeof(address));
	(void)umask(old_mask);
	if (status == 0)
		status = chmod(PROBE_PEER_SOCK, 0666);
	if (status == 0)
		status = listen(listen_fd, 8);
	if (status != 0) {
		(void)snprintf(reason, sizeof(reason), "listen socket setup failed: %s", strerror(errno));
		(void)close(listen_fd);
		(void)probe_unlink_socket_only(PROBE_PEER_SOCK, detail, sizeof(detail));
		probe_report(state, "kernel-getpeereid", 0, reason);
		return;
	}

	/* Checks user 1, user 2, root and post-connect UID switch in turn. */
	error = probe_peer_case(state, listen_fd, state->uid1, state->gid1, 0, 0, 0, reason, sizeof(reason));
	if (error != 0)
		ok = 0;
	aborted = probe_aborted(state);
	if (ok && !aborted) {
		error = probe_peer_case(state, listen_fd, state->uid2, state->gid2, 0, 0, 0, reason, sizeof(reason));
		if (error != 0)
			ok = 0;
	}
	aborted = probe_aborted(state);
	if (ok && !aborted) {
		error = probe_peer_case(state, listen_fd, 0, 0, 0, 0, 0, reason, sizeof(reason));
		if (error != 0)
			ok = 0;
	}
	aborted = probe_aborted(state);
	if (ok && !aborted) {
		error = probe_peer_case(state, listen_fd, state->uid1, state->gid1, 1, state->uid2, state->gid2, reason, sizeof(reason));
		if (error != 0)
			ok = 0;
	}

	/* Closes and removes the temporary listening socket immediately. */
	(void)close(listen_fd);
	(void)probe_unlink_socket_only(PROBE_PEER_SOCK, detail, sizeof(detail));
	probe_report(state, "kernel-getpeereid", ok, reason);
}

/* Runs user separation checks against private accountd, system accountd (if present) and kernel directly. */
static void
probe_check_user_separation(
	struct probe_state *state)
{
	int aborted;

	/* Checks our private accountd instance first. */
	probe_check_daemon_isolation(state, PROBE_PRIVATE_SOCK, "private", 0);

	/* Runs the same isolation checks against system accountd when its socket exists. */
	aborted = probe_aborted(state);
	if (state->system_sock_present && !aborted)
		probe_check_daemon_isolation(state, ACP_SOCKET_PATH, "system", 1);

	/* Verifies kernel getpeereid semantics independently of accountd. */
	aborted = probe_aborted(state);
	if (!aborted)
		probe_check_kernel_getpeereid(state);
}

/* Releases storage held by a process table snapshot. */
static void
probe_proc_list_free(
	struct probe_proc_list *list)
{
	/* Frees the item array and clears counts. */
	free(list->items);
	list->items = NULL;
	list->count = 0U;
	list->capacity = 0U;
}

/* Takes a complete snapshot of running processes via /dev/system. */
static int
probe_proc_list_take(
	struct probe_proc_list *list)
{
	struct process_info info;
	struct probe_proc *grown;
	struct probe_proc *slot;
	size_t next_cap;
	int32_t cursor;
	int fd;
	int status;
	int error;

	/* Starts with an empty snapshot. */
	list->items = NULL;
	list->count = 0U;
	list->capacity = 0U;

	/* Opens /dev/system to enumerate kernel process records. */
	fd = open(PROBE_SYSTEM_DEV, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* Walks every process in ascending PID order until ENOENT. */
	cursor = -1;
	for (;;) {
		memset(&info, 0, sizeof(info));
		info.pid = cursor;
		status = ioctl(fd, KERN_SYSTEM_GET_PROCESS, &info);
		if (status != 0) {
			error = errno;
			if (error == ENOENT)
				break;
			(void)close(fd);
			probe_proc_list_free(list);
			return error;
		}
		if (info.version != KERN_SYSTEM_PROCESS_INFO_VERSION ||
		    info.struct_size != sizeof(info)) {
			(void)close(fd);
			probe_proc_list_free(list);
			return EINVAL;
		}

		/* Grows the snapshot array when full. */
		if (list->count == list->capacity) {
			if (list->capacity == 0U) {
				next_cap = 256U;
			} else {
				if (list->capacity > SIZE_MAX / 2U) {
					(void)close(fd);
					probe_proc_list_free(list);
					return EOVERFLOW;
				}
				next_cap = list->capacity * 2U;
			}
			if (next_cap > SIZE_MAX / sizeof(*grown)) {
				(void)close(fd);
				probe_proc_list_free(list);
				return EOVERFLOW;
			}
			grown = realloc(list->items, next_cap * sizeof(*grown));
			if (grown == NULL) {
				(void)close(fd);
				probe_proc_list_free(list);
				return ENOMEM;
			}
			list->items = grown;
			list->capacity = next_cap;
		}

		/* Stores the process identity and command name. */
		slot = &list->items[list->count];
		slot->pid = (pid_t)info.pid;
		slot->ppid = (pid_t)info.ppid;
		slot->uid = (uid_t)info.uid;
		memcpy(slot->command, info.command, sizeof(slot->command));
		slot->command[sizeof(slot->command) - 1U] = '\0';
		list->count++;
		cursor = info.pid;
	}

	/* Closes /dev/system after capturing the whole table. */
	(void)close(fd);

	/* Succeeded: snapshot holds all processes. */
	return 0;
}

/* Finds the private daemon's store and network-parent children and verifies all three UIDs. */
static int
probe_find_private_children(
	const struct probe_proc_list *list,
	pid_t daemon_pid,
	uid_t store_uid,
	uid_t net_uid,
	pid_t *store_pid,
	pid_t *net_pid)
{
	const struct probe_proc *proc;
	pid_t found_store;
	pid_t found_net;
	int daemon_ok;
	int store_count;
	int net_count;
	size_t i;

	/* Scans the snapshot for the supervisor and its two separated children. */
	daemon_ok = 0;
	found_store = -1;
	found_net = -1;
	store_count = 0;
	net_count = 0;
	for (i = 0U; i < list->count; i++) {
		proc = &list->items[i];
		if (proc->pid == daemon_pid && proc->uid == 0)
			daemon_ok = 1;
		if (proc->ppid != daemon_pid)
			continue;
		if (proc->uid == store_uid) {
			found_store = proc->pid;
			store_count++;
		} else if (proc->uid == net_uid) {
			found_net = proc->pid;
			net_count++;
		}
	}

	/* Requires the root supervisor plus exactly one store and one network parent. */
	if (!daemon_ok || store_count != 1 || net_count != 1)
		return ENOENT;
	*store_pid = found_store;
	*net_pid = found_net;

	/* Succeeded: all three processes matched expected UIDs. */
	return 0;
}

/* Polls waitpid until a traced process stops for SIGSTOP or timeout_ms expires. */
static int
probe_wait_stopped(
	pid_t pid,
	int timeout_ms)
{
	int64_t deadline;
	int64_t now;
	pid_t waited;
	int status;

	/* Waits in short non-blocking steps for a ptrace stop. */
	deadline = probe_clock_ms() + timeout_ms;
	for (;;) {
		status = 0;
		waited = waitpid(pid, &status, WUNTRACED | WNOHANG);
		if (waited == pid) {
			if (WIFSTOPPED(status))
				return 0;
			return ECHILD;
		}
		if (waited < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		now = probe_clock_ms();
		if (now >= deadline)
			return ETIMEDOUT;
		probe_sleep_ms(PROBE_POLL_STEP_MS);
	}
}

/* Attempts PT_ATTACH to target_pid as as_uid:as_gid and expects EPERM; detaches immediately if attached. */
static int
probe_try_attach_denied(
	const struct probe_state *state,
	uid_t as_uid,
	gid_t as_gid,
	pid_t target_pid,
	char *reason,
	size_t reason_size)
{
	pid_t child;
	int ptrace_result;
	int saved_errno;
	int status;
	int error;
	int code;

	/* Forks a child to drop to as_uid:as_gid before attempting PT_ATTACH. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0) {
		(void)snprintf(reason, reason_size, "fork failed");
		return errno;
	}
	if (child == 0) {
		probe_reset_child_signals();
		error = probe_drop_ids(as_uid, as_gid);
		if (error != 0)
			_exit(1);

		/* Attempts to attach; if attach unexpectedly succeeds, immediately detaches. */
		errno = 0;
		ptrace_result = ptrace(PT_ATTACH, target_pid, NULL, 0);
		if (ptrace_result == 0) {
			(void)probe_wait_stopped(target_pid, 2000);
			(void)ptrace(PT_DETACH, target_pid, NULL, 0);
			_exit(2);
		}
		saved_errno = errno;
		if (saved_errno == EPERM)
			_exit(0);
		_exit(3);
	}

	/* Evaluates the child's report within the 5-second wait limit. */
	status = 0;
	error = probe_wait_child(state, child, PROBE_WAIT_MS, &status);
	if (error != 0) {
		(void)snprintf(reason, reason_size, "wait failed: %s", strerror(error));
		return error;
	}
	if (!WIFEXITED(status)) {
		(void)snprintf(reason, reason_size, "child terminated abnormally");
		return ECHILD;
	}
	code = WEXITSTATUS(status);
	if (code == 0)
		return 0;
	if (code == 1)
		(void)snprintf(reason, reason_size, "privilege drop failed");
	else if (code == 2)
		(void)snprintf(reason, reason_size, "PT_ATTACH succeeded unexpectedly (detached)");
	else if (code == 3)
		(void)snprintf(reason, reason_size, "PT_ATTACH failed with errno other than EPERM");
	else
		(void)snprintf(reason, reason_size, "unexpected child status %d", code);

	/* Reports that the attach was not refused with EPERM. */
	return EPERM;
}

/* Verifies as a positive control that user 1 can PT_ATTACH and PT_DETACH its own sleeping child. */
static int
probe_try_attach_control(
	const struct probe_state *state,
	char *reason,
	size_t reason_size)
{
	char *sleep_argv[3];
	unsigned char pid_bytes[sizeof(pid_t)];
	unsigned char byte;
	size_t need;
	int pid_pipe[2];
	int ready_pipe[2];
	pid_t tracer;
	pid_t sleeper;
	pid_t reported_sleeper;
	ssize_t got;
	int devnull;
	int status;
	int alive;
	int ptrace_result;
	int poll_err;
	int error;
	int code;

	/* Creates a pipe so the parent learns sleeper's PID in case tracer times out. */
	status = pipe(pid_pipe);
	if (status != 0) {
		(void)snprintf(reason, reason_size, "pipe failed");
		return errno;
	}
	(void)fcntl(pid_pipe[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(pid_pipe[1], F_SETFD, FD_CLOEXEC);

	/* Forks the user-1 tracer process. */
	(void)fflush(stdout);
	tracer = fork();
	if (tracer < 0) {
		error = errno;
		(void)close(pid_pipe[0]);
		(void)close(pid_pipe[1]);
		(void)snprintf(reason, reason_size, "fork failed");
		return error;
	}
	if (tracer == 0) {
		probe_reset_child_signals();
		(void)close(pid_pipe[0]);
		error = probe_drop_ids(state->uid1, state->gid1);
		if (error != 0)
			_exit(1);

		/* Creates a close-on-exec pipe to observe completion of exec("/bin/sleep"). */
		status = pipe(ready_pipe);
		if (status != 0)
			_exit(2);
		(void)fcntl(ready_pipe[0], F_SETFD, FD_CLOEXEC);
		(void)fcntl(ready_pipe[1], F_SETFD, FD_CLOEXEC);

		/* Forks the sleeper grandchild, which execs /bin/sleep to clear set_id. */
		sleeper = fork();
		if (sleeper < 0)
			_exit(3);
		if (sleeper == 0) {
			probe_reset_child_signals();
			(void)close(pid_pipe[1]);
			(void)close(ready_pipe[0]);
			devnull = open("/dev/null", O_RDWR);
			if (devnull >= 0) {
				(void)dup2(devnull, 0);
				(void)dup2(devnull, 1);
				(void)dup2(devnull, 2);
				if (devnull > 2)
					(void)close(devnull);
			}
			sleep_argv[0] = PROBE_SLEEP_PATH;
			sleep_argv[1] = "30";
			sleep_argv[2] = NULL;
			(void)execv(PROBE_SLEEP_PATH, sleep_argv);
			byte = 'E';
			(void)write(ready_pipe[1], &byte, 1U);
			_exit(127);
		}

		/* Reports sleeper's PID to parent, then waits for sleeper's exec to complete. */
		(void)write(pid_pipe[1], &sleeper, sizeof(sleeper));
		(void)close(pid_pipe[1]);
		(void)close(ready_pipe[1]);
		error = probe_poll_read_byte(NULL, ready_pipe[0], &byte, PROBE_WAIT_MS);
		(void)close(ready_pipe[0]);
		if (error != EPIPE) {
			(void)kill(sleeper, SIGKILL);
			(void)probe_wait_child(NULL, sleeper, PROBE_WAIT_MS, NULL);
			_exit(4);
		}

		/* Attaches to the sleeping child, waits for SIGSTOP, then detaches. */
		ptrace_result = ptrace(PT_ATTACH, sleeper, NULL, 0);
		if (ptrace_result != 0) {
			(void)kill(sleeper, SIGKILL);
			(void)probe_wait_child(NULL, sleeper, PROBE_WAIT_MS, NULL);
			_exit(5);
		}
		error = probe_wait_stopped(sleeper, PROBE_WAIT_MS);
		if (error != 0) {
			(void)ptrace(PT_DETACH, sleeper, NULL, 0);
			(void)kill(sleeper, SIGKILL);
			(void)probe_wait_child(NULL, sleeper, PROBE_WAIT_MS, NULL);
			_exit(6);
		}
		ptrace_result = ptrace(PT_DETACH, sleeper, NULL, 0);
		(void)kill(sleeper, SIGKILL);
		(void)probe_wait_child(NULL, sleeper, PROBE_WAIT_MS, NULL);
		if (ptrace_result != 0)
			_exit(7);
		_exit(0);
	}

	/* Reads sleeper's PID with a bounded poll and waits for tracer to finish. */
	(void)close(pid_pipe[1]);
	reported_sleeper = -1;
	poll_err = probe_poll_read_byte(state, pid_pipe[0], &byte, PROBE_WAIT_MS);
	if (poll_err == 0) {
		pid_bytes[0] = byte;
		need = sizeof(pid_bytes) - 1U;
		got = (ssize_t)sizeof(pid_bytes);
		if (need > 0U) {
			got = read(pid_pipe[0], pid_bytes + 1U, need);
			if (got == (ssize_t)need)
				got = (ssize_t)sizeof(pid_bytes);
		}
		if (got == (ssize_t)sizeof(pid_bytes))
			memcpy(&reported_sleeper, pid_bytes, sizeof(reported_sleeper));
	}
	(void)close(pid_pipe[0]);
	status = 0;
	error = probe_wait_child(state, tracer, PROBE_WAIT_MS, &status);

	/* Ensures no grandchild sleeper can outlive a timed-out tracer before userdel. */
	if (reported_sleeper > 0) {
		alive = kill(reported_sleeper, 0);
		if (alive == 0) {
			(void)kill(reported_sleeper, SIGKILL);
			probe_sleep_ms(50);
		}
	}
	if (error != 0) {
		(void)snprintf(reason, reason_size, "control tracer wait failed: %s", strerror(error));
		return error;
	}
	if (!WIFEXITED(status)) {
		(void)snprintf(reason, reason_size, "control tracer terminated abnormally");
		return ECHILD;
	}
	code = WEXITSTATUS(status);
	if (code == 0)
		return 0;
	if (code == 4)
		(void)snprintf(reason, reason_size, "sleeper exec failed");
	else if (code == 5)
		(void)snprintf(reason, reason_size, "user 1 PT_ATTACH to own child failed");
	else if (code == 6)
		(void)snprintf(reason, reason_size, "attached child did not stop");
	else if (code == 7)
		(void)snprintf(reason, reason_size, "user 1 PT_DETACH failed");
	else
		(void)snprintf(reason, reason_size, "control tracer failed with status %d", code);

	/* Reports control attach failure. */
	return EIO;
}

/* Verifies ptrace isolation for all three private accountd processes plus a positive control. */
static void
probe_check_trace(
	struct probe_state *state)
{
	struct probe_proc_list list;
	char reason[192];
	int64_t deadline;
	pid_t store_pid;
	pid_t net_pid;
	int remaining;
	int found;
	int aborted;
	int error;

	/* Polls /dev/system until store (uid 82/_account) and net (uid 83/_accountnet) appear. */
	found = 0;
	store_pid = -1;
	net_pid = -1;
	deadline = probe_clock_ms() + PROBE_WAIT_MS;
	for (;;) {
		error = probe_proc_list_take(&list);
		if (error == 0) {
			error = probe_find_private_children(&list,
							    state->daemon_pid,
							    state->store_uid,
							    state->net_uid,
							    &store_pid,
							    &net_pid);
			probe_proc_list_free(&list);
			if (error == 0) {
				found = 1;
				break;
			}
		}
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			break;
		if (remaining > PROBE_POLL_STEP_MS)
			remaining = PROBE_POLL_STEP_MS;
		probe_sleep_ms(remaining);
	}
	if (!found) {
		probe_report(state, "trace-pids", 0, "could not locate store and net children with expected UIDs");
		return;
	}
	state->store_pid = store_pid;
	state->net_pid = net_pid;
	probe_report(state, "trace-pids", 1, NULL);

	/* Checks user 1 cannot PT_ATTACH to the starting daemon, store or network parent. */
	aborted = probe_aborted(state);
	if (aborted)
		return;
	reason[0] = '\0';
	error = probe_try_attach_denied(state, state->uid1, state->gid1, state->daemon_pid, reason, sizeof(reason));
	probe_report(state, "trace-deny-daemon", error == 0, reason);

	aborted = probe_aborted(state);
	if (aborted)
		return;
	reason[0] = '\0';
	error = probe_try_attach_denied(state, state->uid1, state->gid1, state->store_pid, reason, sizeof(reason));
	probe_report(state, "trace-deny-store", error == 0, reason);

	aborted = probe_aborted(state);
	if (aborted)
		return;
	reason[0] = '\0';
	error = probe_try_attach_denied(state, state->uid1, state->gid1, state->net_pid, reason, sizeof(reason));
	probe_report(state, "trace-deny-net", error == 0, reason);

	/* Checks another process of store's UID (82) also gets EPERM attaching to store. */
	aborted = probe_aborted(state);
	if (aborted)
		return;
	reason[0] = '\0';
	error = probe_try_attach_denied(state, state->store_uid, state->store_gid, state->store_pid, reason, sizeof(reason));
	probe_report(state, "trace-deny-same-uid", error == 0, reason);

	/* Checks as a positive control that user 1 can attach and detach its own child. */
	aborted = probe_aborted(state);
	if (aborted)
		return;
	reason[0] = '\0';
	error = probe_try_attach_control(state, reason, sizeof(reason));
	probe_report(state, "trace-control", error == 0, reason);
}

/* Connects to sock_path, completes one LIST round-trip and leaves the active fd open. */
static int
probe_open_active_client(
	const struct probe_state *state,
	const char *sock_path,
	int *fd_out)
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

	/* Sends LIST and waits for ACCOUNTS so the store holds this client open. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_LIST, 42U);
	length = acp_end(&writer);
	if (length == 0U) {
		(void)close(fd);
		return EINVAL;
	}
	error = probe_send_all(state, fd, frame, length, PROBE_WAIT_MS);
	if (error != 0) {
		(void)close(fd);
		return error;
	}
	error = probe_recv_frame(state, fd, frame, sizeof(frame), &header, PROBE_WAIT_MS);
	if (error != 0) {
		(void)close(fd);
		return error;
	}
	if (header.op != ACP_OP_ACCOUNTS || header.request != 42U) {
		(void)close(fd);
		return EPROTO;
	}
	*fd_out = fd;

	/* Succeeded: caller owns the open active client descriptor. */
	return 0;
}

/* Searches raw bytes (which may contain NULs) for a non-empty C-string token. */
static int
probe_bytes_contain(
	const unsigned char *haystack,
	size_t haystack_len,
	const char *needle)
{
	size_t needle_len;
	size_t limit;
	size_t i;
	int differs;

	/* Ignores empty or missing needles and buffers shorter than the needle. */
	if (needle == NULL || needle[0] == '\0')
		return 0;
	needle_len = strlen(needle);
	if (haystack_len < needle_len)
		return 0;

	/* Scans every candidate starting offset inside the buffer. */
	limit = haystack_len - needle_len;
	for (i = 0U; i <= limit; i++) {
		if (haystack[i] != (unsigned char)needle[0])
			continue;
		differs = memcmp(haystack + i, needle, needle_len);
		if (differs == 0)
			return 1;
	}

	/* Succeeded: needle was not found. */
	return 0;
}

/* Scans up to the last tail_max bytes of fd for secret1 or secret2, handling chunk boundaries. */
static int
probe_stream_has_secret(
	int fd,
	size_t tail_max,
	const char *secret1,
	const char *secret2,
	int *found)
{
	unsigned char buffer[PROBE_LOG_CHUNK_SIZE + PROBE_SECRET_LEN];
	struct stat st;
	off_t start_offset;
	off_t moved;
	size_t carry;
	size_t remaining;
	size_t want;
	size_t total;
	size_t overlap;
	ssize_t got;
	int status;
	int hit;

	/* Starts with no match reported. */
	*found = 0;

	/* Seeks to the last tail_max bytes when the file is larger than tail_max. */
	status = fstat(fd, &st);
	if (status != 0)
		return errno;
	start_offset = 0;
	if (st.st_size > (off_t)tail_max)
		start_offset = st.st_size - (off_t)tail_max;
	moved = lseek(fd, start_offset, SEEK_SET);
	if (moved < 0)
		return errno;

	/* Reads in overlapping chunks so tokens spanning a read boundary are still caught. */
	carry = 0U;
	remaining = tail_max;
	overlap = PROBE_SECRET_LEN - 1U;
	while (remaining > 0U) {
		want = PROBE_LOG_CHUNK_SIZE;
		if (want > remaining)
			want = remaining;
		got = read(fd, buffer + carry, want);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			break;
		remaining -= (size_t)got;
		total = carry + (size_t)got;

		/* Checks both secret tokens across the combined overlap and new bytes. */
		hit = probe_bytes_contain(buffer, total, secret1);
		if (hit == 0)
			hit = probe_bytes_contain(buffer, total, secret2);
		if (hit != 0) {
			*found = 1;
			return 0;
		}

		/* Keeps the trailing overlap bytes for the next chunk. */
		if (total > overlap) {
			memmove(buffer, buffer + (total - overlap), overlap);
			carry = overlap;
		} else {
			carry = total;
		}
	}

	/* Succeeded: tail scan finished with zero matches. */
	return 0;
}

/* Kills private store by PID, checks all three exit and client EOF, restarts, checks secret and TERM exit 0. */
static void
probe_check_private_restart(
	struct probe_state *state)
{
	struct probe_proc_list list;
	struct pollfd watched;
	unsigned char byte;
	char reason[192];
	int64_t deadline;
	pid_t store_pid;
	pid_t net_pid;
	pid_t waited;
	ssize_t got;
	int holder_fd;
	int daemon_gone;
	int store_gone;
	int net_gone;
	int eof_seen;
	int ready;
	int remaining;
	int status;
	int exit_code;
	int aborted;
	int error;

	/* Looks up store and net PIDs if Stage 4 did not already record them. */
	if (state->store_pid <= 0 || state->net_pid <= 0) {
		error = probe_proc_list_take(&list);
		if (error == 0) {
			error = probe_find_private_children(&list,
							    state->daemon_pid,
							    state->store_uid,
							    state->net_uid,
							    &state->store_pid,
							    &state->net_pid);
			probe_proc_list_free(&list);
		}
	}
	if (state->store_pid <= 0 || state->net_pid <= 0) {
		probe_report(state, "private-kill", 0, "private store or net PID unknown");
		return;
	}

	/* Opens an active client connection before killing store. */
	holder_fd = -1;
	error = probe_open_active_client(state, PROBE_PRIVATE_SOCK, &holder_fd);
	if (error != 0) {
		probe_report(state, "private-kill", 0, "could not open active client before SIGKILL");
		return;
	}

	/* Sends SIGKILL to the private store process by PID. */
	store_pid = state->store_pid;
	net_pid = state->net_pid;
	status = kill(store_pid, SIGKILL);
	if (status != 0) {
		(void)snprintf(reason, sizeof(reason), "kill store failed: %s", strerror(errno));
		(void)close(holder_fd);
		probe_report(state, "private-kill", 0, reason);
		return;
	}

	/* Waits up to 5 seconds for all three processes to vanish and the client to see EOF. */
	daemon_gone = 0;
	store_gone = 0;
	net_gone = 0;
	eof_seen = 0;
	deadline = probe_clock_ms() + PROBE_WAIT_MS;
	for (;;) {
		if (!daemon_gone && state->daemon_pid > 0) {
			status = 0;
			waited = waitpid(state->daemon_pid, &status, WNOHANG);
			if (waited == state->daemon_pid || (waited < 0 && errno == ECHILD)) {
				state->daemon_pid = -1;
				daemon_gone = 1;
			}
		}
		if (!store_gone) {
			status = kill(store_pid, 0);
			if (status != 0 && errno == ESRCH)
				store_gone = 1;
		}
		if (!net_gone) {
			status = kill(net_pid, 0);
			if (status != 0 && errno == ESRCH)
				net_gone = 1;
		}
		if (!eof_seen) {
			watched.fd = holder_fd;
			watched.events = POLLIN;
			watched.revents = 0;
			ready = poll(&watched, 1U, 0);
			if (ready > 0) {
				got = read(holder_fd, &byte, 1U);
				if (got == 0)
					eof_seen = 1;
			}
		}
		if (daemon_gone && store_gone && net_gone && eof_seen)
			break;
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			break;
		if (remaining > PROBE_POLL_STEP_MS)
			remaining = PROBE_POLL_STEP_MS;
		probe_sleep_ms(remaining);
	}
	(void)close(holder_fd);
	state->store_pid = -1;
	state->net_pid = -1;

	/* Reports whether all three processes ended and the connected client saw EOF. */
	if (daemon_gone && store_gone && net_gone && eof_seen) {
		probe_report(state, "private-kill", 1, NULL);
	} else {
		(void)snprintf(reason,
			       sizeof(reason),
			       "incomplete teardown (daemon=%d store=%d net=%d eof=%d)",
			       daemon_gone,
			       store_gone,
			       net_gone,
			       eof_seen);
		probe_report(state, "private-kill", 0, reason);
		if (state->daemon_pid > 0)
			(void)probe_stop_daemon(state, 0, NULL);
	}

	/* Restarts private accountd on the same directory and checks user 1's secret persists. */
	aborted = probe_aborted(state);
	if (aborted)
		return;
	error = probe_start_daemon(state);
	if (error != 0) {
		probe_report(state, "private-restart", 0, "private accountd failed to restart");
		return;
	}
	error = probe_run_as_load(state, PROBE_PRIVATE_SOCK, state->uid1, state->gid1, ACP_ERR_OK, state->secret1);
	probe_report(state, "private-restart", error == 0, "user 1 secret missing after restart");

	/* Stops the restarted private accountd with SIGTERM and verifies exit code 0. */
	aborted = probe_aborted(state);
	if (aborted)
		return;
	exit_code = -1;
	error = probe_stop_daemon(state, 1, &exit_code);
	if (error == 0) {
		probe_report(state, "private-term", 1, NULL);
	} else {
		(void)snprintf(reason, sizeof(reason), "SIGTERM did not exit 0 (error=%d exit=%d)", error, exit_code);
		probe_report(state, "private-term", 0, reason);
	}
}

/*
 * Finds the unique system accountd store process (UID store_uid whose root
 * parent runs /usr/sbin/accountd, excluding our own private daemon).
 *
 * Sets store_pid and parent_pid only when exactly one candidate matches;
 * otherwise sets both to -1 and returns ENOENT (0 matches) or EEXIST (>1).
 */
static int
probe_find_service_store(
	const struct probe_proc_list *list,
	pid_t own_daemon_pid,
	uid_t store_uid,
	pid_t *store_pid,
	pid_t *parent_pid,
	size_t *match_count)
{
	const struct probe_proc *child;
	const struct probe_proc *parent;
	pid_t found_store;
	pid_t found_parent;
	size_t matches;
	size_t i;
	size_t j;
	int differs;

	/* Clears outputs before scanning the snapshot. */
	*store_pid = -1;
	*parent_pid = -1;
	if (match_count != NULL)
		*match_count = 0U;

	/* Searches for every store_uid child whose root parent is /usr/sbin/accountd. */
	matches = 0U;
	found_store = -1;
	found_parent = -1;
	for (i = 0U; i < list->count; i++) {
		child = &list->items[i];
		if (child->uid != store_uid)
			continue;
		if (child->ppid <= 0 || child->ppid == own_daemon_pid)
			continue;

		/* Locates the parent entry in the same snapshot. */
		parent = NULL;
		for (j = 0U; j < list->count; j++) {
			if (list->items[j].pid == child->ppid) {
				parent = &list->items[j];
				break;
			}
		}
		if (parent == NULL || parent->pid == own_daemon_pid || parent->uid != 0)
			continue;
		differs = strcmp(parent->command, PROBE_ACCOUNTD_PATH);
		if (differs != 0)
			continue;
		found_store = child->pid;
		found_parent = parent->pid;
		matches++;
	}

	/* Reports match count and refuses to pick unless uniquely determined. */
	if (match_count != NULL)
		*match_count = matches;
	if (matches == 0U)
		return ENOENT;
	if (matches != 1U)
		return EEXIST;
	*store_pid = found_store;
	*parent_pid = found_parent;

	/* Succeeded: unique system accountd store identified. */
	return 0;
}

/* Kills system accountd's store by PID and checks that service restart restores user 1's secret within 60s. */
static void
probe_check_service_restart(
	struct probe_state *state)
{
	struct probe_proc_list list;
	struct stat st;
	char reason[192];
	int64_t deadline;
	pid_t old_store_pid;
	pid_t old_parent_pid;
	size_t match_count;
	int old_store_gone;
	int old_parent_gone;
	int remaining;
	int status;
	int error;

	/* Requires the system accountd socket to exist before probing restart. */
	status = lstat(ACP_SOCKET_PATH, &st);
	if (status != 0 || !S_ISSOCK(st.st_mode)) {
		probe_report(state, "service-restart", 0, "/run/accountd.sock is absent");
		return;
	}

	/* Captures the process list and refuses to touch anything unless exactly one store matches. */
	error = probe_proc_list_take(&list);
	if (error != 0) {
		(void)snprintf(reason, sizeof(reason), "process snapshot failed: %s", strerror(error));
		probe_report(state, "service-restart", 0, reason);
		return;
	}
	old_store_pid = -1;
	old_parent_pid = -1;
	match_count = 0U;
	error = probe_find_service_store(&list,
					 state->daemon_pid,
					 state->store_uid,
					 &old_store_pid,
					 &old_parent_pid,
					 &match_count);
	probe_proc_list_free(&list);
	if (error != 0) {
		(void)snprintf(reason, sizeof(reason), "expected 1 system accountd store, found %lu", (unsigned long)match_count);
		probe_report(state, "service-restart", 0, reason);
		return;
	}

	/* Sends SIGKILL to the uniquely identified system store PID. */
	status = kill(old_store_pid, SIGKILL);
	if (status != 0) {
		(void)snprintf(reason, sizeof(reason), "kill system store failed: %s", strerror(errno));
		probe_report(state, "service-restart", 0, reason);
		return;
	}

	/* Waits up to 60 seconds for the old instance to exit and the restarted service to serve user 1's secret. */
	old_store_gone = 0;
	old_parent_gone = 0;
	deadline = probe_clock_ms() + PROBE_SERVICE_WAIT_MS;
	for (;;) {
		if (!old_store_gone) {
			status = kill(old_store_pid, 0);
			if (status != 0 && errno == ESRCH)
				old_store_gone = 1;
		}
		if (!old_parent_gone) {
			status = kill(old_parent_pid, 0);
			if (status != 0 && errno == ESRCH)
				old_parent_gone = 1;
		}
		if (old_store_gone && old_parent_gone) {
			error = probe_run_as_load(state,
						  ACP_SOCKET_PATH,
						  state->uid1,
						  state->gid1,
						  ACP_ERR_OK,
						  state->secret1);
			if (error == 0) {
				probe_report(state, "service-restart", 1, NULL);
				return;
			}
		}
		remaining = probe_time_left_ms(state, deadline);
		if (remaining <= 0)
			break;
		if (remaining > PROBE_SERVICE_POLL_MS)
			remaining = PROBE_SERVICE_POLL_MS;
		probe_sleep_ms(remaining);
	}

	/* Reports whether the old daemon failed to exit or the restarted service failed to answer. */
	if (!old_store_gone || !old_parent_gone)
		(void)snprintf(reason, sizeof(reason), "old system accountd did not exit within 60s");
	else
		(void)snprintf(reason, sizeof(reason), "restarted system accountd did not serve user 1 secret within 60s");
	probe_report(state, "service-restart", 0, reason);
}

/* Scans the last 4 MiB of /var/log/messages and verifies zero occurrences of the probe secrets. */
static void
probe_check_log_clean(
	struct probe_state *state)
{
	char reason[192];
	int fd;
	int found;
	int error;

	/* Opens the system log for read-only scanning. */
	fd = open(PROBE_LOG_PATH, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		(void)snprintf(reason, sizeof(reason), "open %s: %s", PROBE_LOG_PATH, strerror(errno));
		probe_report(state, "log-clean", 0, reason);
		return;
	}

	/* Scans up to the last 4 MiB for either random secret token. */
	found = 0;
	error = probe_stream_has_secret(fd, PROBE_LOG_TAIL_MAX, state->secret1, state->secret2, &found);
	(void)close(fd);
	if (error != 0) {
		(void)snprintf(reason, sizeof(reason), "read %s: %s", PROBE_LOG_PATH, strerror(error));
		probe_report(state, "log-clean", 0, reason);
		return;
	}
	if (found != 0) {
		probe_report(state, "log-clean", 0, "probe secret appeared in system log");
		return;
	}

	/* Succeeded: zero occurrences in the log tail. */
	probe_report(state, "log-clean", 1, NULL);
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
	int64_t now;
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
		now = probe_clock_ms();
		if (now >= deadline)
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
			now = probe_clock_ms();
			if (now >= deadline)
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

/* Looks up the daemon's service user and group IDs, falling back to the fixed defaults. */
static void
probe_resolve_service_ids(
	struct probe_state *state)
{
	struct passwd *entry;
	struct group *grp;

	/* Resolves _account user and group, falling back to 82. */
	state->store_uid = (uid_t)PROBE_STORE_DEFAULT_UID;
	state->store_gid = (gid_t)PROBE_STORE_DEFAULT_UID;
	entry = getpwnam("_account");
	if (entry != NULL)
		state->store_uid = entry->pw_uid;
	grp = getgrnam("_account");
	if (grp != NULL)
		state->store_gid = grp->gr_gid;

	/* Resolves _accountnet user, falling back to 83. */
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
	int differs;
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

	/* Creates both temporary accounts with system-chosen UIDs and records each UID immediately. */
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
		endpwent();
		entry = getpwnam(user_names[i]);
		if (entry == NULL) {
			probe_report(state, "setup", 0, "getpwnam failed after useradd");
			return 1;
		}
		if (i == 0U) {
			state->uid1 = entry->pw_uid;
			state->gid1 = entry->pw_gid;
			probe_add_known_uid(state, state->uid1);
		} else {
			state->uid2 = entry->pw_uid;
			state->gid2 = entry->pw_gid;
			probe_add_known_uid(state, state->uid2);
		}
	}

	/* Verifies both assigned UIDs are distinct ordinary user IDs >= 1000. */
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
	differs = strcmp(state->secret1, state->secret2);
	if (differs == 0) {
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
	char reason[PROBE_PATH_MAX + 64U];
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
