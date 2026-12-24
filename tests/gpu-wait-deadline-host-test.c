/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the GPU core's waits on the host and checks where their deadlines come
 * from.  A system call that runs again must keep the deadline of its first
 * run, so a finite wait of gpu_completion_deadline() and the wait of
 * GPU_DEVICE_RESET take it from syscall_restart_deadline_after(), here a
 * stand-in that records the ticks it was asked for.
 *
 * It checks that a finite wait asks for the ticks of its timeout and takes the
 * deadline given back; that a zero and an unbounded timeout ask for nothing
 * and give a zero deadline; that the stand-in's refusal is passed on; and that
 * a reset asks for the ticks of its wait, the default one for zero, and does
 * not begin when it is refused.
 *
 * The kernel source src/drivers/gpu/gpu.c is included into this file, and
 * whatever else it names that these paths never call is left unresolved.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc -Isrc -Isrc/drivers/gpu \
 *      -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/gpu-wait-deadline-host-test.c \
 *      -o build/tmp/gpu-wait-deadline-host-test
 *   build/tmp/gpu-wait-deadline-host-test
 *
 * -DGPU_WAIT_DEADLINE_TEST_SOURCE=\"path\" tests another copy of gpu.c.
 * The last line is "gpu-wait-deadline-host-test: PASS".
 */

#ifdef GPU_WAIT_DEADLINE_TEST_SOURCE
#include GPU_WAIT_DEADLINE_TEST_SOURCE
#else
#include "../src/drivers/gpu/gpu.c"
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

/* The deadline the stand-in gives back, which no clock of the test reaches. */
#define GIVEN_DEADLINE 777U

/* How often the stand-in was asked, for how many ticks, and what it answers. */
static unsigned deadline_calls;
static uint64_t deadline_ticks;
static int deadline_answer;

/* A device that can reset, and the open that asks for it. */
static struct drv_gpu_recovery_ops recovery_ops;
static struct drv_gpu_ops device_ops;
static struct drv_gpu_device reset_device;
static struct gpu_session reset_session;

static void test_completion_deadline(void);
static void test_reset_deadline(void);
static int reset_stand_in(void *private_data);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	test_completion_deadline();
	test_reset_deadline();

	/* Succeeded: every check held. */
	printf("gpu-wait-deadline-host-test: PASS\n");
	return 0;
}

/* A clock that stands at one tick. */
uint64_t
clock_ticks(void)
{
	return 1000U;
}

/* A tick is a microsecond, so that the ticks asked for can be told apart. */
uint64_t
kern_ns_to_ticks(
	uint64_t nanoseconds)
{
	return nanoseconds / 1000U;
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

/* The caller of every reset is root. */
int
kern_caller_is_superuser(void)
{
	return 1;
}

/* A reset that goes on takes the registry lock; no case lets one begin. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	printf("FAIL %s:%d: a reset began\n", __FILE__, __LINE__);
	fflush(NULL);
	__builtin_trap();
}

/* Records the ticks asked for and answers what the case says. */
int
syscall_restart_deadline_after(
	uint64_t ticks,
	uint64_t *deadline)
{
	CHECK(deadline_calls < 4U);
	deadline_calls++;
	deadline_ticks = ticks;
	if (deadline_answer != 0)
		return deadline_answer;

	/* Succeeded: gives the deadline the case looks for. */
	*deadline = GIVEN_DEADLINE;
	return 0;
}

/* A finite wait takes its deadline from the stand-in; the others ask nothing. */
static void
test_completion_deadline(
	void)
{
	uint64_t deadline;
	int error;

	/* A finite timeout of 5000 ns, which is 5 ticks. */
	deadline_calls = 0;
	deadline_answer = 0;
	error = gpu_completion_deadline(5000U, &deadline);
	CHECK(error == 0);
	CHECK(deadline == GIVEN_DEADLINE);
	CHECK(deadline_calls == 1U);
	CHECK(deadline_ticks == 5U);

	/* A query only, and an unbounded observation, take no deadline. */
	deadline_calls = 0;
	deadline = GIVEN_DEADLINE;
	error = gpu_completion_deadline(0U, &deadline);
	CHECK(error == 0);
	CHECK(deadline == 0U);
	deadline = GIVEN_DEADLINE;
	error = gpu_completion_deadline(UINT64_MAX, &deadline);
	CHECK(error == 0);
	CHECK(deadline == 0U);
	CHECK(deadline_calls == 0U);

	/* A deadline the stand-in refuses is refused. */
	deadline_answer = EOVERFLOW;
	error = gpu_completion_deadline(5000U, &deadline);
	CHECK(error == EOVERFLOW);
}

/* A reset asks for the ticks of its wait and does not begin when refused. */
static void
test_reset_deadline(
	void)
{
	struct gpu_device_reset request;
	int error;

	/* The device can reset through its recovery operations. */
	recovery_ops.reset = reset_stand_in;
	device_ops.recovery = &recovery_ops;
	reset_device.ops = &device_ops;
	reset_session.device = &reset_device;
	__builtin_memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);

	/* A wait of 7 ms, which is 70 ticks. */
	deadline_calls = 0;
	deadline_answer = EOVERFLOW;
	request.wait_ms = 7U;
	error = gpu_reset_ioctl(&reset_session, (uintptr_t)&request);
	CHECK(error == EOVERFLOW);
	CHECK(deadline_calls == 1U);
	CHECK(deadline_ticks == 70U);

	/* No wait named means the default one. */
	deadline_calls = 0;
	request.wait_ms = 0U;
	error = gpu_reset_ioctl(&reset_session, (uintptr_t)&request);
	CHECK(error == EOVERFLOW);
	CHECK(deadline_calls == 1U);
	CHECK(deadline_ticks == GPU_DEVICE_RESET_WAIT_MS * 10U);
}

/* Stands for the driver's reset, which no case reaches. */
static int
reset_stand_in(
	void *private_data)
{
	(void)private_data;
	return 0;
}
