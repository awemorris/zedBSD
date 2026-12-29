/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for apps/keiland/linux-ikvf/seat-ikvf.c linked against
 * apps/keiland/linux/backend/seat-linux.c, display-zedbsd.c and
 * userland/desktop/wayland/os.c.
 *
 * Expects standard input to be a non-terminal (pipe) and argv[1] to point
 * to an existing regular file used to exercise direct input device opens.
 * Intercepts open(2) via --wrap=open to verify the seat never touches
 * /dev/dri.
 */

#include "apps/keiland/linux/backend/seat-linux.h"
#include "userland/desktop/wayland/kwl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Capacity of the intercepted open path log. */
#define OPEN_LOG_CAPACITY 32U
#define OPEN_LOG_PATH_MAX 256U

/* Recorded open() invocations since the last reset. */
static char open_log_paths[OPEN_LOG_CAPACITY][OPEN_LOG_PATH_MAX];
static unsigned open_log_count;
static unsigned open_log_dri_count;

/* Reusable compositor server state for kwl_os_open checks. */
static struct kwl_server test_server;

/* Linker-wrapped real open(2) entry point. */
extern int __real_open(const char *path, int flags, ...);

static void reset_open_log(void);
static void clear_seat_env(void);
static int test_direct_seat(const char *sample_path);
static int test_logind_explicit(void);
static int test_logind_from_xdg(void);
static int test_unknown_seat(void);
static int test_default_seat(void);
static int test_os_open_integration(void);

/*
 * Records every open() path and forwards to the real system call.
 */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list args;
	mode_t mode;
	int needs_mode;
	int matched;
	int result;

	/* Logs the requested path and flags any /dev/dri access attempt. */
	if (path != NULL) {
		if (open_log_count < OPEN_LOG_CAPACITY) {
			(void)snprintf(open_log_paths[open_log_count], OPEN_LOG_PATH_MAX, "%s", path);
			open_log_count++;
		}

		matched = strncmp(path, "/dev/dri", 8U);
		if (matched == 0)
			open_log_dri_count++;
	}

	/* Determines whether the open flags supply a third mode argument. */
	needs_mode = 0;
	if ((flags & O_CREAT) != 0)
		needs_mode = 1;
#ifdef O_TMPFILE
	if ((flags & O_TMPFILE) == O_TMPFILE)
		needs_mode = 1;
#endif

	/* Forwards the call to the real open(2) implementation. */
	if (needs_mode != 0) {
		va_start(args, flags);
		mode = (mode_t)va_arg(args, unsigned int);
		va_end(args);
		result = __real_open(path, flags, mode);
	} else {
		result = __real_open(path, flags);
	}

	/* Propagates open failures without altering errno. */
	if (result < 0)
		return result;

	/* Succeeded: returns the real opened descriptor. */
	return result;
}

/*
 * Runs all seat-ikvf and kwl_os_open host checks.
 */
int
main(
	int argc,
	char **argv)
{
	int tty;
	int status;
	int failed;

	/* Requires a regular file path on the command line for device open checks. */
	if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0') {
		(void)fprintf(stderr, "FAIL: missing sample file path argument\n");
		return 1;
	}

	/* Verifies that standard input is not a virtual terminal. */
	tty = isatty(STDIN_FILENO);
	if (tty != 0) {
		(void)fprintf(stderr, "FAIL: stdin must be a non-terminal pipe\n");
		return 1;
	}

	/* Runs every seat selection, device open and kwl_os_open check in order. */
	failed = 0;
	status = test_direct_seat(argv[1]);
	if (status != 0)
		failed++;

	status = test_logind_explicit();
	if (status != 0)
		failed++;

	status = test_logind_from_xdg();
	if (status != 0)
		failed++;

	status = test_unknown_seat();
	if (status != 0)
		failed++;

	status = test_default_seat();
	if (status != 0)
		failed++;

	status = test_os_open_integration();
	if (status != 0)
		failed++;

	/* Reports failure if any check did not pass. */
	if (failed != 0) {
		(void)printf("FAIL (%d cases)\n", failed);
		return 1;
	}

	/* Succeeded: all seat-ikvf and kwl_os_open checks passed. */
	(void)printf("PASS\n");
	return 0;
}

/* Clears the recorded open() path counters before a test case. */
static void
reset_open_log(
	void)
{
	/* Resets both total and /dev/dri counters. */
	open_log_count = 0U;
	open_log_dri_count = 0U;
}

/* Removes seat-related environment variables before each case. */
static void
clear_seat_env(
	void)
{
	/* Ensures no previous test case leaks seat selection variables. */
	(void)unsetenv("KEILAND_SEAT");
	(void)unsetenv("XDG_SESSION_TYPE");
	(void)unsetenv("XDG_SESSION_ID");
}

/* Checks KEILAND_SEAT=direct open, primary fd/path, no /dev/dri open and device open/close. */
static int
test_direct_seat(
	const char *sample_path)
{
	struct kl_backend backend;
	const char *primary_path;
	const char *display_path;
	size_t poll_count;
	int primary_fd;
	int device_fd;
	int paused;
	int fd_flags;
	int status_flags;
	int path_match;
	int error;

	/* Selects the direct seat explicitly. */
	memset(&backend, 0, sizeof(backend));
	clear_seat_env();
	error = setenv("KEILAND_SEAT", "direct", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv KEILAND_SEAT=direct\n");
		return 1;
	}

	/* Opens the seat while recording every open() call. */
	reset_open_log();
	error = kl_backend_seat_open(&backend);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: direct seat open returned %d\n", error);
		return 1;
	}

	/* Verifies that direct seat open touched neither /dev/dri nor any file. */
	if (open_log_dri_count != 0U || open_log_count != 0U) {
		(void)fprintf(stderr, "FAIL: direct seat open opened files (count=%u dri=%u)\n", open_log_count, open_log_dri_count);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Verifies that primary fd is -1, primary path is empty, and seat is unpaused. */
	primary_fd = kl_backend_seat_primary_fd(&backend);
	primary_path = kl_backend_seat_primary_path(&backend);
	paused = kl_backend_seat_paused(&backend);
	poll_count = kl_backend_seat_poll_count(&backend);
	if (primary_fd != -1 || primary_path == NULL || primary_path[0] != '\0' || paused != 0 || poll_count != 0U) {
		display_path = "(null)";
		if (primary_path != NULL)
			display_path = primary_path;
		(void)fprintf(stderr, "FAIL: direct primary fd=%d path='%s' paused=%d poll=%zu\n", primary_fd, display_path, paused, poll_count);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Opens a regular file as a direct input device. */
	device_fd = kl_backend_seat_device_open(&backend, sample_path);
	if (device_fd < 0) {
		(void)fprintf(stderr, "FAIL: direct device open failed errno=%d\n", errno);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Checks that the opened descriptor has CLOEXEC and NONBLOCK set. */
	fd_flags = fcntl(device_fd, F_GETFD);
	status_flags = fcntl(device_fd, F_GETFL);
	if (fd_flags < 0 ||
	    (fd_flags & FD_CLOEXEC) == 0 ||
	    status_flags < 0 ||
	    (status_flags & O_NONBLOCK) == 0) {
		(void)fprintf(stderr, "FAIL: direct device flags fd=%d fl=%d\n", fd_flags, status_flags);
		kl_backend_seat_device_close(&backend, device_fd);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Checks that the open log recorded the sample file and still no /dev/dri. */
	path_match = strcmp(open_log_paths[0], sample_path);
	if (open_log_dri_count != 0U || open_log_count != 1U || path_match != 0) {
		(void)fprintf(stderr, "FAIL: unexpected open log after device open\n");
		kl_backend_seat_device_close(&backend, device_fd);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Closes the device descriptor and proves it is no longer valid. */
	kl_backend_seat_device_close(&backend, device_fd);
	errno = 0;
	fd_flags = fcntl(device_fd, F_GETFD);
	if (fd_flags != -1 || errno != EBADF) {
		(void)fprintf(stderr, "FAIL: device descriptor still open after close\n");
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Closes the seat cleanly. */
	kl_backend_seat_close(&backend);

	/* Succeeded: direct seat behaves as specified without touching /dev/dri. */
	return 0;
}

/* Checks that KEILAND_SEAT=logind fails and never returns ENOTSUP/EOPNOTSUPP. */
static int
test_logind_explicit(
	void)
{
	struct kl_backend backend;
	int error;

	/* Selects the logind seat explicitly. */
	memset(&backend, 0, sizeof(backend));
	clear_seat_env();
	error = setenv("KEILAND_SEAT", "logind", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv KEILAND_SEAT=logind\n");
		return 1;
	}

	/* Opens the seat and requires a non-zero error distinct from ENOTSUP. */
	error = kl_backend_seat_open(&backend);
	if (error == 0 || error == ENOTSUP || error == EOPNOTSUPP) {
		(void)fprintf(stderr, "FAIL: KEILAND_SEAT=logind returned %d (must fail and not be ENOTSUP)\n", error);
		return 1;
	}

	/* Verifies the specific ENODEV contract. */
	if (error != ENODEV) {
		(void)fprintf(stderr, "FAIL: KEILAND_SEAT=logind expected ENODEV(%d), got %d\n", ENODEV, error);
		return 1;
	}

	/* Succeeded: explicit logind seat failed with ENODEV. */
	return 0;
}

/* Checks that XDG_SESSION_TYPE=wayland + XDG_SESSION_ID=1 selects logind and fails. */
static int
test_logind_from_xdg(
	void)
{
	struct kl_backend backend;
	int error;

	/* Leaves KEILAND_SEAT unset and supplies Wayland session variables. */
	memset(&backend, 0, sizeof(backend));
	clear_seat_env();
	error = setenv("XDG_SESSION_TYPE", "wayland", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv XDG_SESSION_TYPE\n");
		return 1;
	}

	/* Sets the session ID so seat-linux.c selects logind automatically. */
	error = setenv("XDG_SESSION_ID", "1", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv XDG_SESSION_ID\n");
		return 1;
	}

	/* Opens the seat and requires failure distinct from ENOTSUP. */
	error = kl_backend_seat_open(&backend);
	if (error == 0 || error == ENOTSUP || error == EOPNOTSUPP) {
		(void)fprintf(stderr, "FAIL: XDG wayland session returned %d (must fail and not be ENOTSUP)\n", error);
		return 1;
	}

	/* Verifies the specific ENODEV contract. */
	if (error != ENODEV) {
		(void)fprintf(stderr, "FAIL: XDG wayland session expected ENODEV(%d), got %d\n", ENODEV, error);
		return 1;
	}

	/* Succeeded: automatic logind selection failed with ENODEV. */
	return 0;
}

/* Checks that an unknown KEILAND_SEAT name returns EINVAL. */
static int
test_unknown_seat(
	void)
{
	struct kl_backend backend;
	int error;

	/* Sets an unknown seat name. */
	memset(&backend, 0, sizeof(backend));
	clear_seat_env();
	error = setenv("KEILAND_SEAT", "unknown-seat-name", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv unknown seat\n");
		return 1;
	}

	/* Opens the seat and requires EINVAL. */
	error = kl_backend_seat_open(&backend);
	if (error != EINVAL) {
		(void)fprintf(stderr, "FAIL: unknown seat expected EINVAL(%d), got %d\n", EINVAL, error);
		return 1;
	}

	/* Succeeded: unknown seat name was refused with EINVAL. */
	return 0;
}

/* Checks that with no environment variables, the direct seat is chosen and opens cleanly. */
static int
test_default_seat(
	void)
{
	struct kl_backend backend;
	int primary_fd;
	int error;

	/* Clears all seat variables so default selection applies. */
	memset(&backend, 0, sizeof(backend));
	clear_seat_env();

	/* Opens the seat and checks that direct mode succeeded without /dev/dri. */
	reset_open_log();
	error = kl_backend_seat_open(&backend);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: default seat open returned %d\n", error);
		return 1;
	}

	/* Ensures no /dev/dri node was opened on default selection. */
	if (open_log_dri_count != 0U) {
		(void)fprintf(stderr, "FAIL: default seat open touched /dev/dri\n");
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Verifies the default direct seat exposes no primary descriptor. */
	primary_fd = kl_backend_seat_primary_fd(&backend);
	if (primary_fd != -1) {
		(void)fprintf(stderr, "FAIL: default seat primary fd=%d\n", primary_fd);
		kl_backend_seat_close(&backend);
		return 1;
	}

	/* Closes the default seat cleanly. */
	kl_backend_seat_close(&backend);

	/* Succeeded: empty environment defaults to direct seat cleanly. */
	return 0;
}

/* Checks that userland/desktop/wayland/os.c kwl_os_open propagates the logind refusal. */
static int
test_os_open_integration(
	void)
{
	struct kl_backend backend;
	int error;

	/* Initializes a minimal server record bound to the test backend. */
	memset(&backend, 0, sizeof(backend));
	memset(&test_server, 0, sizeof(test_server));
	test_server.backend = &backend;
	test_server.headless = 0U;
	test_server.socket_given = 1U;

	/* Verifies kwl_os_open fails on KEILAND_SEAT=logind (would succeed if ENOTSUP). */
	clear_seat_env();
	error = setenv("KEILAND_SEAT", "logind", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv for kwl_os_open logind\n");
		return 1;
	}

	error = kwl_os_open(&test_server);
	if (error == 0) {
		(void)fprintf(stderr, "FAIL: kwl_os_open returned 0 for KEILAND_SEAT=logind\n");
		return 1;
	}

	/* Verifies kwl_os_open fails on XDG_SESSION_TYPE=wayland + XDG_SESSION_ID=1. */
	clear_seat_env();
	error = setenv("XDG_SESSION_TYPE", "wayland", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv XDG_SESSION_TYPE for kwl_os_open\n");
		return 1;
	}

	error = setenv("XDG_SESSION_ID", "1", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv XDG_SESSION_ID for kwl_os_open\n");
		return 1;
	}

	error = kwl_os_open(&test_server);
	if (error == 0) {
		(void)fprintf(stderr, "FAIL: kwl_os_open returned 0 for XDG wayland session\n");
		return 1;
	}

	/* Verifies kwl_os_open succeeds on KEILAND_SEAT=direct and closes cleanly. */
	clear_seat_env();
	error = setenv("KEILAND_SEAT", "direct", 1);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: setenv direct for kwl_os_open\n");
		return 1;
	}

	reset_open_log();
	error = kwl_os_open(&test_server);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: kwl_os_open returned %d for KEILAND_SEAT=direct\n", error);
		return 1;
	}

	/* Ensures kwl_os_open did not touch /dev/dri. */
	if (open_log_dri_count != 0U) {
		(void)fprintf(stderr, "FAIL: kwl_os_open touched /dev/dri\n");
		kwl_os_close(&test_server);
		return 1;
	}

	/* Closes the compositor OS layer cleanly. */
	kwl_os_close(&test_server);

	/* Succeeded: kwl_os_open refuses logind and accepts direct as required. */
	return 0;
}
