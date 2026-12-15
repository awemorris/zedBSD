/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs handle_fd_install() of src/kern/vfs/handle.c on the host.
 *
 * The source file is included as it is.  What it calls outside the file --
 * the current thread and the descriptor table's reserve, commit and abort --
 * is replaced here by stubs that can be told to fail and that record the
 * order and the arguments of what they were asked.  Each case states its
 * expected result from the contract in kern/handle.h: a descriptor number
 * or a negative errno, the caller's reference moved only on success, the
 * reservation withdrawn on every failure after it was made, and the number
 * published before the handle is installed.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -fsanitize=address,undefined \
 *      -ffunction-sections -fdata-sections \
 *      tests/handle-fd-install-host-test.c -Wl,--gc-sections \
 *      -o build/tmp/handle-fd-install-host-test
 *   build/tmp/handle-fd-install-host-test
 *
 * The last line is "handle-fd-install-host-test: PASS".
 */

#include "../src/kern/vfs/handle.c"

#include <stdio.h>

/* The thread, process and table the stubbed caller runs as. */
struct process process0;
static struct process test_process;
static struct filedesc test_table;
static struct thread test_thread;
static struct thread *current_thread;

/* What the stubs are told, and what they saw. */
static int reserve_error;
static int commit_error;
static int reserved_slot;
static unsigned seen_reserve_flags;
static unsigned seen_reserve_count;
static unsigned seen_abort;
static unsigned seen_commit;
static struct fd_object seen_object;
static unsigned sequence;
static unsigned reserve_at;
static unsigned publish_at;
static unsigned commit_at;
static unsigned abort_at;

struct thread *
thread_current(void)
{
	return current_thread;
}

int
filedesc_reserve_many(struct filedesc *fd, unsigned count, unsigned flags, struct filedesc_reservation *reservation)
{
	(void)fd;
	seen_reserve_count = count;
	seen_reserve_flags = flags;
	reserve_at = ++sequence;
	if (reserve_error != 0)
		return reserve_error;
	reservation->count = count;
	reservation->slots[0] = reserved_slot;
	reservation->active = 1;
	return 0;
}

void
filedesc_abort_reserved(struct filedesc_reservation *reservation)
{
	(void)reservation;
	seen_abort++;
	abort_at = ++sequence;
}

int
filedesc_commit_objects(struct filedesc_reservation *reservation, struct fd_object *objects, int *descriptors)
{
	seen_commit++;
	commit_at = ++sequence;
	if (commit_error != 0)
		return commit_error;
	seen_object = objects[0];
	descriptors[0] = reservation->slots[0];
	return 0;
}

/* What publish was asked, and what it answers. */
static unsigned publish_calls;
static int publish_error;
static int publish_descriptor;
static void *publish_context;

static int
publish(void *context, int descriptor)
{
	publish_calls++;
	publish_at = ++sequence;
	publish_context = context;
	publish_descriptor = descriptor;
	return publish_error;
}

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Makes the caller a thread of an ordinary process with a table, and clears what was seen. */
static void
reset(void)
{
	memset(&test_process, 0, sizeof(test_process));
	memset(&test_thread, 0, sizeof(test_thread));
	test_process.fd = &test_table;
	test_thread.proc = &test_process;
	current_thread = &test_thread;
	reserve_error = 0;
	commit_error = 0;
	reserved_slot = 7;
	seen_reserve_flags = 99;
	seen_reserve_count = 99;
	seen_abort = 0;
	seen_commit = 0;
	memset(&seen_object, 0, sizeof(seen_object));
	sequence = 0;
	reserve_at = publish_at = commit_at = abort_at = 0;
	publish_calls = 0;
	publish_error = 0;
	publish_descriptor = -1;
	publish_context = NULL;
}

/* Arguments the contract refuses are -EINVAL and touch nothing. */
static void
test_invalid_arguments(void)
{
	struct kernel_handle handle;
	int token;

	reset();
	check(handle_fd_install(NULL, 0, publish, &token) == -EINVAL, "NULL handle is -EINVAL");
	check(handle_fd_install(&handle, 0, NULL, &token) == -EINVAL, "NULL publish is -EINVAL");
	check(handle_fd_install(&handle, O_APPEND, publish, &token) == -EINVAL, "an unknown flag is -EINVAL");
	check(handle_fd_install(&handle, O_CLOEXEC | O_NONBLOCK, publish, &token) == -EINVAL, "a known flag with an unknown one is -EINVAL");
	check(seen_reserve_count == 99 && publish_calls == 0, "refusals reserve and publish nothing");
}

/* Only a system call of a real process with a table may install. */
static void
test_caller_context(void)
{
	struct kernel_handle handle;

	/* No thread. */
	reset();
	current_thread = NULL;
	check(handle_fd_install(&handle, 0, publish, NULL) == -ESRCH, "no thread is -ESRCH");

	/* A thread without a process. */
	reset();
	test_thread.proc = NULL;
	check(handle_fd_install(&handle, 0, publish, NULL) == -ESRCH, "no process is -ESRCH");

	/* A thread of process0, the kernel's own. */
	reset();
	test_thread.proc = &process0;
	process0.fd = &test_table;
	check(handle_fd_install(&handle, 0, publish, NULL) == -ESRCH, "process0 is -ESRCH even with a table");
	process0.fd = NULL;

	/* A process without a table. */
	reset();
	test_process.fd = NULL;
	check(handle_fd_install(&handle, 0, publish, NULL) == -ESRCH, "no table is -ESRCH");

	check(seen_reserve_count == 99 && publish_calls == 0, "none of these reserves or publishes");
}

/* A good install reserves, publishes the number, then commits, and returns the number. */
static void
test_install(void)
{
	struct kernel_handle handle;
	int token;
	int result;

	reset();
	result = handle_fd_install(&handle, 0, publish, &token);
	check(result == 7, "the installed descriptor is returned");
	check(seen_reserve_count == 1, "one number is reserved");
	check(seen_reserve_flags == 0, "no flags give no table flags");
	check(publish_calls == 1, "publish is called once");
	check(publish_descriptor == 7, "publish is given the reserved number");
	check(publish_context == &token, "publish is given the context unchanged");
	check(seen_commit == 1, "the handle is committed once");
	check(seen_object.type == FD_OBJECT_HANDLE, "the object is a handle");
	check(seen_object.data.handle == &handle, "the handle itself is committed");
	check(seen_abort == 0, "nothing is withdrawn on success");
	check(reserve_at < publish_at && publish_at < commit_at, "reserve, publish, commit in that order");

	/* Number 0 is a valid descriptor and is returned as it is. */
	reset();
	reserved_slot = 0;
	check(handle_fd_install(&handle, 0, publish, NULL) == 0, "descriptor 0 is returned as 0");
}

/* The public close flags become the table's flags. */
static void
test_flags(void)
{
	struct kernel_handle handle;

	reset();
	handle_fd_install(&handle, O_CLOEXEC, publish, NULL);
	check(seen_reserve_flags == FILEDESC_CLOEXEC, "O_CLOEXEC is close-on-exec");

	reset();
	handle_fd_install(&handle, O_CLOFORK, publish, NULL);
	check(seen_reserve_flags == FILEDESC_CLOFORK, "O_CLOFORK is close-on-fork");

	reset();
	handle_fd_install(&handle, O_CLOEXEC | O_CLOFORK, publish, NULL);
	check(seen_reserve_flags == (FILEDESC_CLOEXEC | FILEDESC_CLOFORK), "both flags are both");
}

/* Every failure is a negative errno, and a failure after the reservation withdraws it. */
static void
test_failures(void)
{
	struct kernel_handle handle;
	int result;

	/* A table that cannot reserve is reported as it is; nothing is published or withdrawn. */
	reset();
	reserve_error = EMFILE;
	result = handle_fd_install(&handle, 0, publish, NULL);
	check(result == -EMFILE, "reserve error is negated");
	check(publish_calls == 0 && seen_commit == 0 && seen_abort == 0, "a failed reserve publishes, commits and withdraws nothing");

	/* A publication that fails (a failed copy-out) withdraws the number and does not commit. */
	reset();
	publish_error = EFAULT;
	result = handle_fd_install(&handle, 0, publish, NULL);
	check(result == -EFAULT, "publish error is negated");
	check(seen_abort == 1, "a failed publish withdraws the reservation once");
	check(seen_commit == 0, "a failed publish does not commit");

	/* A commit that fails withdraws the number after publishing it. */
	reset();
	commit_error = EBUSY;
	result = handle_fd_install(&handle, 0, publish, NULL);
	check(result == -EBUSY, "commit error is negated");
	check(publish_calls == 1, "the number was published before the commit failed");
	check(seen_abort == 1, "a failed commit withdraws the reservation once");
	check(publish_at < commit_at && commit_at < abort_at, "publish, commit, then withdraw");
}

int
main(void)
{
	test_invalid_arguments();
	test_caller_context();
	test_install();
	test_flags();
	test_failures();

	if (failures != 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}

	printf("handle-fd-install-host-test: PASS\n");
	return 0;
}
