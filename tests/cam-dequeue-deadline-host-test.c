/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs CAM_BUFFER_DEQUEUE of the camera framework on the host and checks
 * where its deadline comes from.  A system call that runs again must keep the
 * deadline of its first run, so a dequeue with a time limit takes it from
 * syscall_restart_deadline_after(), here a stand-in that records the ticks it
 * was asked for.
 *
 * It checks that a time limit asks for its ticks and passes a refusal on
 * before the camera is looked at, and that no limit asks for nothing and goes
 * on to the camera, here one that is gone.
 *
 * The kernel source src/drivers/camera/cam.c is included into this file, and
 * whatever else it names that these paths never call is left unresolved.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc -Isrc -Isrc/drivers/camera \
 *      -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/cam-dequeue-deadline-host-test.c \
 *      -o build/tmp/cam-dequeue-deadline-host-test
 *   build/tmp/cam-dequeue-deadline-host-test
 *
 * -DCAM_DEQUEUE_DEADLINE_TEST_SOURCE=\"path\" tests another copy of cam.c.
 * The last line is "cam-dequeue-deadline-host-test: PASS".
 */

#ifdef CAM_DEQUEUE_DEADLINE_TEST_SOURCE
#include CAM_DEQUEUE_DEADLINE_TEST_SOURCE
#else
#include "../src/drivers/camera/cam.c"
#endif

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* How often the stand-in was asked, and for how many ticks. */
static unsigned deadline_calls;
static uint64_t deadline_ticks;

/* A camera that is gone, so that a dequeue that goes on ends at once. */
static struct drv_cam_device camera;

static void test_dequeue_deadline(void);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	test_dequeue_deadline();

	/* Succeeded: every check held. */
	printf("cam-dequeue-deadline-host-test: PASS\n");
	return 0;
}

/* A clock that stands at one tick. */
uint64_t
clock_ticks(void)
{
	return 1000U;
}

/* Ten ticks to a millisecond, so that the ticks asked for can be told apart. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds * 10U;
}

/* Reads the user memory of the case, which is the test's own. */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	__builtin_memcpy(destination, (const void *)source, size);

	/* Succeeded: the address was the test's own. */
	return 0;
}

/* The open of every case waits. */
int
cdev_file_status_flags(
	const struct file *file)
{
	(void)file;
	return 0;
}

/* Takes a lock; nothing else runs beside the test. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/* Releases a lock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

/* Records the ticks asked for and refuses the deadline. */
int
syscall_restart_deadline_after(
	uint64_t ticks,
	uint64_t *deadline)
{
	CHECK(deadline_calls < 4U);
	deadline_calls++;
	deadline_ticks = ticks;
	*deadline = 0U;

	/* Refuses, so that the case sees the refusal come back. */
	return EOVERFLOW;
}

/* A time limit takes its deadline from the stand-in; no limit asks nothing. */
static void
test_dequeue_deadline(
	void)
{
	struct cam_buffer request;
	int error;

	camera.gone = 1U;
	__builtin_memset(&request, 0, sizeof(request));
	request.version = CAM_ABI_VERSION;
	request.size = sizeof(request);

	/* A limit of 5 ms, which is 50 ticks. */
	deadline_calls = 0;
	request.timeout_ms = 5U;
	error = cam_dequeue_buffer(&camera, NULL, (uintptr_t)&request);
	CHECK(error == EOVERFLOW);
	CHECK(deadline_calls == 1U);
	CHECK(deadline_ticks == 50U);

	/* No limit: the camera that is gone answers. */
	deadline_calls = 0;
	request.timeout_ms = 0U;
	error = cam_dequeue_buffer(&camera, NULL, (uintptr_t)&request);
	CHECK(error == ENODEV);
	CHECK(deadline_calls == 0U);
}
