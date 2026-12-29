/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for apps/keiland/linux-ikvf/compat/.
 *
 * On glibc builds, verifies sysctlbyname fails with ENOENT.
 * On non-glibc builds (such as musl), additionally verifies close_range,
 * closefrom, arc4random_buf and posix_spawn_file_actions_addclosefrom_np.
 */

#include <sys/sysctl.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef __GLIBC__
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

/* Canary byte surrounding arc4random_buf test allocations. */
#define CANARY_BYTE 0xA5U

/* Medium and large buffer lengths exercised by arc4random_buf checks. */
#define RANDOM_MED_SIZE 300U
#define RANDOM_LARGE_SIZE 100000U

/* Environment passed to spawned child processes. */
extern char **environ;

static int test_close_range(void);
static int test_closefrom(void);
static int test_arc4random_buf(void);
static int test_spawn_addclosefrom(void);
static int is_nonzero_buffer(const unsigned char *buffer, size_t size);
static int verify_fd_open(int fd);
static int verify_fd_closed(int fd);
#endif

static int test_sysctlbyname(void);

/*
 * Runs the compatibility tests appropriate for the active C library.
 */
int
main(
	void)
{
	int status;
	int failed;

	/* Runs sysctlbyname on every C library. */
	failed = 0;
	status = test_sysctlbyname();
	if (status != 0)
		failed++;

#ifndef __GLIBC__
	/* Runs the non-glibc compatibility functions on musl and similar libc. */
	status = test_close_range();
	if (status != 0)
		failed++;

	status = test_closefrom();
	if (status != 0)
		failed++;

	status = test_arc4random_buf();
	if (status != 0)
		failed++;

	status = test_spawn_addclosefrom();
	if (status != 0)
		failed++;
#endif

	/* Reports overall failure when any test case fails. */
	if (failed != 0) {
		(void)printf("FAIL (%d cases)\n", failed);
		return 1;
	}

	/* Succeeded: all compatibility checks for this C library passed. */
	(void)printf("PASS\n");
	return 0;
}

/* Verifies that sysctlbyname always fails with ENOENT on Linux. */
static int
test_sysctlbyname(
	void)
{
	uint64_t value;
	size_t size;
	int status;

	/* Calls sysctlbyname with the GPU start key used by gpu-buffer-zedbsd.c. */
	value = 0U;
	size = sizeof(value);
	errno = 0;
	status = sysctlbyname("hw.gpu.start", &value, &size, NULL, 0U);
	if (status != -1 || errno != ENOENT) {
		(void)fprintf(stderr, "FAIL: sysctlbyname status=%d errno=%d\n", status, errno);
		return 1;
	}

	/* Calls sysctlbyname with null pointers to verify safe refusal. */
	errno = 0;
	status = sysctlbyname(NULL, NULL, NULL, NULL, 0U);
	if (status != -1 || errno != ENOENT) {
		(void)fprintf(stderr, "FAIL: sysctlbyname(NULL) status=%d errno=%d\n", status, errno);
		return 1;
	}

	/* Succeeded: sysctlbyname consistently reports ENOENT. */
	(void)printf("OK: sysctlbyname\n");
	return 0;
}

#ifndef __GLIBC__

/* Returns 1 if fd is open, 0 otherwise. */
static int
verify_fd_open(
	int fd)
{
	int flags;

	/* Probes descriptor validity without changing state. */
	flags = fcntl(fd, F_GETFD);
	if (flags < 0)
		return 0;

	/* Succeeded: the descriptor is open. */
	return 1;
}

/* Returns 1 if fd is closed (EBADF), 0 otherwise. */
static int
verify_fd_closed(
	int fd)
{
	int flags;

	/* Probes descriptor validity and checks for EBADF. */
	errno = 0;
	flags = fcntl(fd, F_GETFD);
	if (flags == -1 && errno == EBADF)
		return 1;

	/* The descriptor is still open or failed unexpectedly. */
	return 0;
}

/* Returns 1 if any byte in buffer is non-zero, 0 otherwise. */
static int
is_nonzero_buffer(
	const unsigned char *buffer,
	size_t size)
{
	size_t index;

	/* Scans for at least one non-zero byte. */
	for (index = 0U; index < size; index++) {
		if (buffer[index] != 0U)
			return 1;
	}

	/* Every byte was zero. */
	return 0;
}

/* Verifies close_range closes only the specified range and supports CLOSE_RANGE_CLOEXEC. */
static int
test_close_range(
	void)
{
	int base_fd;
	int fd;
	int status;
	int flags;
	int ok10;
	int ok11;
	int ok12;
	int ok13;
	int ok14;

	/* Opens /dev/null and duplicates it onto descriptors 10 through 14. */
	base_fd = open("/dev/null", O_RDONLY);
	if (base_fd < 0) {
		(void)fprintf(stderr, "FAIL: open /dev/null errno=%d\n", errno);
		return 1;
	}

	/* Duplicates the descriptor onto slots 10..14 with CLOEXEC cleared. */
	for (fd = 10; fd <= 14; fd++) {
		status = dup2(base_fd, fd);
		if (status < 0) {
			(void)fprintf(stderr, "FAIL: dup2(%d) errno=%d\n", fd, errno);
			(void)close(base_fd);
			return 1;
		}
		(void)fcntl(fd, F_SETFD, 0);
	}
	(void)close(base_fd);

	/* Closes only descriptors 11..13. */
	errno = 0;
	status = close_range(11U, 13U, 0);
	if (status != 0) {
		if (errno == ENOSYS)
			(void)fprintf(stderr, "FAIL: close_range syscall unsupported (ENOSYS)\n");
		else
			(void)fprintf(stderr, "FAIL: close_range(11, 13, 0) status=%d errno=%d\n", status, errno);
		for (fd = 10; fd <= 14; fd++)
			(void)close(fd);
		return 1;
	}

	/* Verifies 10 and 14 remained open while 11, 12 and 13 are closed. */
	ok10 = verify_fd_open(10);
	ok11 = verify_fd_closed(11);
	ok12 = verify_fd_closed(12);
	ok13 = verify_fd_closed(13);
	ok14 = verify_fd_open(14);
	if (ok10 == 0 || ok11 == 0 || ok12 == 0 || ok13 == 0 || ok14 == 0) {
		(void)fprintf(stderr, "FAIL: close_range range check failed\n");
		(void)close(10);
		(void)close(14);
		return 1;
	}

	/* Marks descriptor 14 close-on-exec via CLOSE_RANGE_CLOEXEC. */
	errno = 0;
	status = close_range(14U, 14U, (int)CLOSE_RANGE_CLOEXEC);
	if (status != 0) {
		(void)fprintf(stderr, "FAIL: close_range(CLOEXEC) status=%d errno=%d\n", status, errno);
		(void)close(10);
		(void)close(14);
		return 1;
	}

	/* Checks that descriptor 14 stays open with FD_CLOEXEC set. */
	flags = fcntl(14, F_GETFD);
	if (flags < 0 || (flags & FD_CLOEXEC) == 0) {
		(void)fprintf(stderr, "FAIL: fd 14 missing FD_CLOEXEC after close_range\n");
		(void)close(10);
		(void)close(14);
		return 1;
	}

	/* Checks that descriptor 10 outside the range kept FD_CLOEXEC clear. */
	flags = fcntl(10, F_GETFD);
	if (flags < 0 || (flags & FD_CLOEXEC) != 0) {
		(void)fprintf(stderr, "FAIL: fd 10 unexpectedly got FD_CLOEXEC\n");
		(void)close(10);
		(void)close(14);
		return 1;
	}

	/* Releases the remaining test descriptors. */
	(void)close(10);
	(void)close(14);

	/* Succeeded: close_range respected range bounds and CLOEXEC flag. */
	(void)printf("OK: close_range\n");
	return 0;
}

/* Verifies closefrom(3) leaves no descriptor >= 3 and closefrom(-5) clamps to 0. */
static int
test_closefrom(
	void)
{
	pid_t child;
	pid_t waited;
	int wait_status;
	int base_fd;
	int fd;
	int dup_status;
	int ok0;
	int ok1;
	int ok2;
	int ok3;
	int closed;
	DIR *dir;
	struct dirent *entry;
	int dir_fd;
	int parsed;
	char *end;

	/* Forks a child so closefrom(3) does not disturb parent state. */
	(void)fflush(NULL);
	child = fork();
	if (child < 0) {
		(void)fprintf(stderr, "FAIL: fork for closefrom(3) errno=%d\n", errno);
		return 1;
	}

	/* Exercises closefrom(3) inside the child process. */
	if (child == 0) {
		/* Opens /dev/null and duplicates it onto descriptors 3, 4, 7 and 19. */
		base_fd = open("/dev/null", O_RDONLY);
		if (base_fd < 0)
			_exit(10);

		dup_status = dup2(base_fd, 3);
		if (dup_status < 0)
			_exit(11);

		dup_status = dup2(base_fd, 4);
		if (dup_status < 0)
			_exit(11);

		dup_status = dup2(base_fd, 7);
		if (dup_status < 0)
			_exit(11);

		dup_status = dup2(base_fd, 19);
		if (dup_status < 0)
			_exit(11);

		if (base_fd >= 3 && base_fd != 3 && base_fd != 4 && base_fd != 7 && base_fd != 19)
			(void)close(base_fd);

		/* Closes every descriptor from 3 upward. */
		closefrom(3);

		/* Verifies standard streams stayed open. */
		ok0 = verify_fd_open(0);
		ok1 = verify_fd_open(1);
		ok2 = verify_fd_open(2);
		if (ok0 == 0 || ok1 == 0 || ok2 == 0)
			_exit(12);

		/* Verifies descriptors 3..64 are closed. */
		for (fd = 3; fd <= 64; fd++) {
			closed = verify_fd_closed(fd);
			if (closed == 0)
				_exit(13);
		}

		/* Scans /proc/self/fd when available to confirm no high fd survived. */
		dir = opendir("/proc/self/fd");
		if (dir != NULL) {
			dir_fd = dirfd(dir);
			while (1) {
				entry = readdir(dir);
				if (entry == NULL)
					break;
				if (entry->d_name[0] == '.')
					continue;
				parsed = (int)strtol(entry->d_name, &end, 10);
				if (end == entry->d_name || *end != '\0')
					continue;
				if (parsed >= 3 && parsed != dir_fd) {
					(void)closedir(dir);
					_exit(14);
				}
			}
			(void)closedir(dir);
		}

		_exit(0);
	}

	/* Collects the closefrom(3) child status. */
	waited = waitpid(child, &wait_status, 0);
	if (waited < 0) {
		(void)fprintf(stderr, "FAIL: waitpid for closefrom(3) errno=%d\n", errno);
		return 1;
	}

	if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
		(void)fprintf(stderr, "FAIL: closefrom(3) child failed (status=0x%x)\n", wait_status);
		return 1;
	}

	/* Forks a second child to check negative lowfd clamping to 0. */
	(void)fflush(NULL);
	child = fork();
	if (child < 0) {
		(void)fprintf(stderr, "FAIL: fork for closefrom(-5) errno=%d\n", errno);
		return 1;
	}

	/* Exercises closefrom(-5) inside the second child. */
	if (child == 0) {
		closefrom(-5);
		ok0 = verify_fd_closed(0);
		ok1 = verify_fd_closed(1);
		ok2 = verify_fd_closed(2);
		ok3 = verify_fd_closed(3);
		if (ok0 == 0 || ok1 == 0 || ok2 == 0 || ok3 == 0)
			_exit(20);
		_exit(0);
	}

	/* Collects the closefrom(-5) child status. */
	waited = waitpid(child, &wait_status, 0);
	if (waited < 0) {
		(void)fprintf(stderr, "FAIL: waitpid for closefrom(-5) errno=%d\n", errno);
		return 1;
	}

	if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
		(void)fprintf(stderr, "FAIL: closefrom(-5) child failed (status=0x%x)\n", wait_status);
		return 1;
	}

	/* Succeeded: closefrom closed descriptors >= 3 and clamped negative starts to 0. */
	(void)printf("OK: closefrom\n");
	return 0;
}

/* Verifies arc4random_buf for 0, 1, 300 and 100000 bytes and uniqueness across calls. */
static int
test_arc4random_buf(
	void)
{
	unsigned char guard_zero[3];
	unsigned char one_buf[3];
	unsigned char one_samples[32];
	unsigned char med_a[RANDOM_MED_SIZE + 2U];
	unsigned char med_b[RANDOM_MED_SIZE + 2U];
	unsigned char *large_a;
	unsigned char *large_b;
	unsigned index;
	int all_same;
	int nz_a;
	int nz_b;
	int nz_mid;
	int nz_tail;
	int same;

	/* Size 0 must leave surrounding memory untouched and tolerate NULL. */
	guard_zero[0] = CANARY_BYTE;
	guard_zero[1] = CANARY_BYTE;
	guard_zero[2] = CANARY_BYTE;
	arc4random_buf(&guard_zero[1], 0U);
	arc4random_buf(NULL, 0U);
	if (guard_zero[0] != CANARY_BYTE || guard_zero[1] != CANARY_BYTE || guard_zero[2] != CANARY_BYTE) {
		(void)fprintf(stderr, "FAIL: arc4random_buf(0) modified buffer\n");
		return 1;
	}

	/* Size 1 must not overrun neighbors and must vary across repeated draws. */
	all_same = 1;
	for (index = 0U; index < 32U; index++) {
		one_buf[0] = CANARY_BYTE;
		one_buf[1] = 0U;
		one_buf[2] = CANARY_BYTE;
		arc4random_buf(&one_buf[1], 1U);
		if (one_buf[0] != CANARY_BYTE || one_buf[2] != CANARY_BYTE) {
			(void)fprintf(stderr, "FAIL: arc4random_buf(1) corrupted guard byte\n");
			return 1;
		}
		one_samples[index] = one_buf[1];
		if (index > 0U && one_samples[index] != one_samples[0])
			all_same = 0;
	}

	if (all_same != 0) {
		(void)fprintf(stderr, "FAIL: arc4random_buf(1) produced 32 identical bytes\n");
		return 1;
	}

	/* Size 300 must fill both buffers with distinct non-zero data without overrun. */
	memset(med_a, 0, sizeof(med_a));
	memset(med_b, 0, sizeof(med_b));
	med_a[0] = CANARY_BYTE;
	med_a[RANDOM_MED_SIZE + 1U] = CANARY_BYTE;
	med_b[0] = CANARY_BYTE;
	med_b[RANDOM_MED_SIZE + 1U] = CANARY_BYTE;
	arc4random_buf(&med_a[1], RANDOM_MED_SIZE);
	arc4random_buf(&med_b[1], RANDOM_MED_SIZE);
	if (med_a[0] != CANARY_BYTE ||
	    med_a[RANDOM_MED_SIZE + 1U] != CANARY_BYTE ||
	    med_b[0] != CANARY_BYTE ||
	    med_b[RANDOM_MED_SIZE + 1U] != CANARY_BYTE) {
		(void)fprintf(stderr, "FAIL: arc4random_buf(300) corrupted guard byte\n");
		return 1;
	}

	nz_a = is_nonzero_buffer(&med_a[1], RANDOM_MED_SIZE);
	nz_b = is_nonzero_buffer(&med_b[1], RANDOM_MED_SIZE);
	same = memcmp(&med_a[1], &med_b[1], RANDOM_MED_SIZE);
	if (nz_a == 0 || nz_b == 0 || same == 0) {
		(void)fprintf(stderr, "FAIL: arc4random_buf(300) failed randomness check\n");
		return 1;
	}

	/* Allocates the first 100000-byte random test buffer. */
	large_a = (unsigned char *)calloc(RANDOM_LARGE_SIZE + 2U, 1U);
	if (large_a == NULL) {
		(void)fprintf(stderr, "FAIL: calloc large_a\n");
		return 1;
	}

	/* Allocates the second 100000-byte random test buffer. */
	large_b = (unsigned char *)calloc(RANDOM_LARGE_SIZE + 2U, 1U);
	if (large_b == NULL) {
		free(large_a);
		(void)fprintf(stderr, "FAIL: calloc large_b\n");
		return 1;
	}

	/* Fills both 100000-byte buffers and verifies canary integrity. */
	large_a[0] = CANARY_BYTE;
	large_a[RANDOM_LARGE_SIZE + 1U] = CANARY_BYTE;
	large_b[0] = CANARY_BYTE;
	large_b[RANDOM_LARGE_SIZE + 1U] = CANARY_BYTE;
	arc4random_buf(&large_a[1], RANDOM_LARGE_SIZE);
	arc4random_buf(&large_b[1], RANDOM_LARGE_SIZE);
	if (large_a[0] != CANARY_BYTE ||
	    large_a[RANDOM_LARGE_SIZE + 1U] != CANARY_BYTE ||
	    large_b[0] != CANARY_BYTE ||
	    large_b[RANDOM_LARGE_SIZE + 1U] != CANARY_BYTE) {
		free(large_a);
		free(large_b);
		(void)fprintf(stderr, "FAIL: arc4random_buf(100000) corrupted guard byte\n");
		return 1;
	}

	/* Checks beginning, middle and tail slices to confirm full-length fill. */
	nz_a = is_nonzero_buffer(&large_a[1], 64U);
	nz_mid = is_nonzero_buffer(&large_a[RANDOM_LARGE_SIZE / 2U], 64U);
	nz_tail = is_nonzero_buffer(&large_a[RANDOM_LARGE_SIZE - 63U], 64U);
	same = memcmp(&large_a[1], &large_b[1], RANDOM_LARGE_SIZE);
	if (nz_a == 0 || nz_mid == 0 || nz_tail == 0 || same == 0) {
		free(large_a);
		free(large_b);
		(void)fprintf(stderr, "FAIL: arc4random_buf(100000) failed randomness check\n");
		return 1;
	}

	/* Releases the large test buffers. */
	free(large_a);
	free(large_b);

	/* Succeeded: arc4random_buf passed 0, 1, 300 and 100000 byte checks. */
	(void)printf("OK: arc4random_buf\n");
	return 0;
}

/* Verifies posix_spawn_file_actions_addclosefrom_np stops non-CLOEXEC fds from leaking. */
static int
test_spawn_addclosefrom(
	void)
{
	static char sh_path[] = "/bin/sh";
	static char sh_flag[] = "-c";
	static char control_cmd[] = "test -e /proc/self/fd/20 && test -e /proc/self/fd/21";
	static char checked_cmd[] = "if [ -e /proc/self/fd/20 ] || [ -e /proc/self/fd/21 ]; then exit 2; fi; exit 0";
	posix_spawn_file_actions_t actions;
	pid_t child;
	pid_t waited;
	int base_fd;
	int dup_status;
	int error;
	int wait_status;
	char *control_argv[4];
	char *checked_argv[4];

	/* Validates error return for a null action list. */
	error = posix_spawn_file_actions_addclosefrom_np(NULL, 3);
	if (error != EINVAL) {
		(void)fprintf(stderr, "FAIL: addclosefrom_np(NULL, 3) returned %d\n", error);
		return 1;
	}

	/* Initializes the spawn file actions list. */
	error = posix_spawn_file_actions_init(&actions);
	if (error != 0) {
		(void)fprintf(stderr, "FAIL: posix_spawn_file_actions_init error=%d\n", error);
		return 1;
	}

	/* Validates error return for a negative starting descriptor. */
	error = posix_spawn_file_actions_addclosefrom_np(&actions, -1);
	if (error != EBADF) {
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: addclosefrom_np(-1) returned %d\n", error);
		return 1;
	}

	/* Opens /dev/null for non-CLOEXEC inheritance testing. */
	base_fd = open("/dev/null", O_RDONLY);
	if (base_fd < 0) {
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: open /dev/null for spawn errno=%d\n", errno);
		return 1;
	}

	/* Duplicates /dev/null onto descriptors 20 and 21 without FD_CLOEXEC. */
	dup_status = dup2(base_fd, 20);
	if (dup_status < 0) {
		(void)close(base_fd);
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: dup2 20 errno=%d\n", errno);
		return 1;
	}

	dup_status = dup2(base_fd, 21);
	if (dup_status < 0) {
		(void)close(base_fd);
		(void)close(20);
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: dup2 21 errno=%d\n", errno);
		return 1;
	}

	(void)close(base_fd);
	(void)fcntl(20, F_SETFD, 0);
	(void)fcntl(21, F_SETFD, 0);

	/* Control check: without addclosefrom_np, descriptors 20 and 21 reach the child. */
	control_argv[0] = sh_path;
	control_argv[1] = sh_flag;
	control_argv[2] = control_cmd;
	control_argv[3] = NULL;
	error = posix_spawn(&child, sh_path, &actions, NULL, control_argv, environ);
	if (error != 0) {
		(void)close(20);
		(void)close(21);
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: control posix_spawn error=%d\n", error);
		return 1;
	}

	waited = waitpid(child, &wait_status, 0);
	if (waited < 0 || !WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
		(void)close(20);
		(void)close(21);
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: control child did not inherit fd 20/21 (status=0x%x)\n", wait_status);
		return 1;
	}

	/* Applies addclosefrom_np(3) before spawning the checked child. */
	error = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
	if (error != 0) {
		(void)close(20);
		(void)close(21);
		(void)posix_spawn_file_actions_destroy(&actions);
		(void)fprintf(stderr, "FAIL: addclosefrom_np(3) returned %d\n", error);
		return 1;
	}

	/* Spawns the child and verifies neither descriptor 20 nor 21 is inherited. */
	checked_argv[0] = sh_path;
	checked_argv[1] = sh_flag;
	checked_argv[2] = checked_cmd;
	checked_argv[3] = NULL;
	error = posix_spawn(&child, sh_path, &actions, NULL, checked_argv, environ);
	(void)posix_spawn_file_actions_destroy(&actions);
	if (error != 0) {
		(void)close(20);
		(void)close(21);
		(void)fprintf(stderr, "FAIL: posix_spawn error=%d\n", error);
		return 1;
	}

	/* Waits for the child and checks that neither descriptor leaked. */
	waited = waitpid(child, &wait_status, 0);
	(void)close(20);
	(void)close(21);
	if (waited < 0 || !WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
		(void)fprintf(stderr, "FAIL: spawned child inherited fd 20 or 21 (status=0x%x)\n", wait_status);
		return 1;
	}

	/* Succeeded: non-CLOEXEC descriptors were not inherited by the spawned child. */
	(void)printf("OK: posix_spawn_file_actions_addclosefrom_np\n");
	return 0;
}

#endif
