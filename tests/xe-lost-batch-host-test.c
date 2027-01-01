/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the xe executor writes after a batch that failed on the GPU, on the
 * host.
 *
 * Runs vk-session.c and vk-batch.c over stand-ins of the session's memory
 * and of the run of a batch.  A run that fails the session's context may
 * leave the GPU reading the batch, the slots and the kernel windows: it is
 * checked that none of the three is written again, that every later
 * operation is a lost device (EIO), and that a batch refused before it
 * reached the GPU leaves the session usable.
 *
 * Build and run through tests/xe-lost-batch-host-test.sh.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk/vk-session.h"
#include "vk/vk-heap.h"
#include "vk/vk-gen.h"
#include "vk/vk-internal.h"
#include "session.h"

#include <kern/klog.h>
#include <uapi/errno.h>

/* The objects a session makes for its operations: the state, the batch and the kernels. */
#define OBJECTS		3U

/* The checks made and the ones that failed. */
static unsigned checks;
static unsigned failures;

/* The objects made, in order, and what they held when the run failed. */
static struct xe_user_object *made[OBJECTS];
static void *held[OBJECTS];
static unsigned made_count;
static unsigned destroyed;

/* The runs asked for, what the next answers and whether it fails the context. */
static unsigned runs;
static int run_answer;
static int run_fails_context;

/* The session under test. */
static struct xe_device device;
static struct xe_session gpu;
static struct xe_context context;
static struct xe_vk_device vk;
static struct xe_vk_gen commands_gen;
static struct xe_vk_session session;

/* Counts one check and reports it when it fails. */
static void
expect(
	int right,
	const char *what)
{
	checks++;
	if (right)
		return;

	/* Says which. */
	failures++;
	printf("FAIL: %s\n", what);
}

/* The driver's log is not read. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* The kernel's zeroed memory. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Gives it back. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* The kernel's fill. */
void *
kern_memset(
	void *memory,
	int value,
	size_t bytes)
{
	return memset(memory, value, bytes);
}

/* The kernel's copy. */
void *
kern_memcpy(
	void *to,
	const void *from,
	size_t bytes)
{
	return memcpy(to, from, bytes);
}

/* One thread runs here, so the locks hold nothing back. */
void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

/* The same. */
void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
}

/* Makes an object of the session in the host's memory. */
int
drv_xe_user_object_create(
	struct xe_session *owner,
	uint64_t bytes,
	unsigned low,
	unsigned write_combine,
	struct xe_user_object **result)
{
	struct xe_user_object *object;

	(void)owner;
	(void)low;
	(void)write_combine;
	object = calloc(1U, sizeof(*object));
	if (object == NULL)
		return ENOMEM;
	object->address = calloc(1U, (size_t)bytes);
	object->bytes = bytes;
	object->gpu_address = 0x1000000U * (made_count + 1U);

	/* Kept in the order they are made. */
	if (made_count < OBJECTS)
		made[made_count] = object;
	made_count++;
	*result = object;
	return 0;
}

/* Gives it back. */
void
drv_xe_user_object_destroy(
	struct xe_user_object *object)
{
	destroyed++;
	free((void *)object->address);
	free(object);
}

/* The run of a batch: answers as the case asks, failing the context when it does. */
int
drv_xe_gfx_batch_run(
	struct xe_vk_session *owner,
	uint64_t batch_address)
{
	(void)owner;
	(void)batch_address;
	runs++;
	if (run_fails_context)
		context.error = EIO;
	return run_answer;
}

/* Starts a session whose next run answers so. */
static void
start(
	int answer,
	int fails_context)
{
	memset(&gpu, 0, sizeof(gpu));
	memset(&context, 0, sizeof(context));
	memset(&session, 0, sizeof(session));
	gpu.device = &device;
	gpu.contexts[XE_SESSION_RENDER] = &context;
	session.gpu = &gpu;
	session.vk = &vk;
	made_count = 0U;
	destroyed = 0U;
	runs = 0U;
	run_answer = answer;
	run_fails_context = fails_context;
}

/* Records one operation of a kernel and some commands; returns the error that kept it from the batch. */
static int
record(
	uint32_t *window,
	uint32_t *generation)
{
	static const uint32_t kernel[16] = { 0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U };
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	int error;

	work = drv_xe_gfx_session_get(&session);
	if (work == NULL)
		return ENOSPC;
	error = drv_xe_gfx_window(&session, work, NULL, window, generation, kernel, sizeof(kernel), NULL, 0U, NULL, 0U, &space);
	if (error != 0)
		return error;
	error = drv_xe_gfx_op_begin(&session, work, &space);
	if (error != 0)
		return error;
	memset(space.slot, 0x5a, 64U);
	drv_xe_batch_emit(space.batch, 0xabcdef01U);
	return drv_xe_gfx_op_end(&session, work, 0);
}

/* Keeps what the objects hold. */
static void
hold(
	void)
{
	unsigned index;

	for (index = 0U; index < OBJECTS; index++) {
		held[index] = malloc((size_t)made[index]->bytes);
		if (held[index] == NULL)
			exit(2);
		memcpy(held[index], (const void *)made[index]->address, (size_t)made[index]->bytes);
	}
}

/* Checks that the objects hold the same, and forgets what they held. */
static void
expect_held(
	const char *const *what)
{
	unsigned index;
	int differs;

	for (index = 0U; index < OBJECTS; index++) {
		differs = memcmp(held[index], (const void *)made[index]->address, (size_t)made[index]->bytes);
		expect(differs == 0, what[index]);
		free(held[index]);
	}
}

/* A submission whose run fails its context: nothing is written again, and all that follows is a lost device. */
static void
test_lost(
	int answer)
{
	static const char *const what[OBJECTS] = { "the slots are as the GPU may read them", "the batch is as the GPU may read it", "the kernels are as the GPU may run them" };
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	uint32_t window;
	uint32_t generation;
	int error;

	/* One operation, whose run fails. */
	start(answer, 1);
	window = 0U;
	generation = 0U;
	error = drv_xe_gfx_submit_begin(&session);
	expect(error == 0, "the first submission opens");
	error = record(&window, &generation);
	expect(error == 0, "the operation is recorded");
	error = drv_xe_gfx_submit_end(&session);
	expect(error == answer, "the submission reports the run's error");
	expect(runs == 1U, "the batch ran once");
	hold();

	/* The next submission, and operations a caller records all the same. */
	error = drv_xe_gfx_submit_begin(&session);
	expect(error == EIO, "the next submission is a lost device");
	window = 0U;
	generation = 0U;
	error = record(&window, &generation);
	expect(error == EIO, "a kernel finds no window in a lost session");
	work = session.gfx;
	error = drv_xe_gfx_op_begin(&session, work, &space);
	expect(error == EIO, "an operation gets no slot in a lost session");
	error = drv_xe_gfx_submit_end(&session);
	expect(error == 0, "a submission that recorded nothing ends");
	expect(runs == 1U, "nothing more is run");
	expect_held(what);

	/* The close lets the objects go; what the GPU may still read is for their destroy to keep. */
	drv_xe_gfx_session_close(&session);
	expect(destroyed == OBJECTS, "the objects are let go at the close");
}

/* A batch run early, the slots being full, that fails: the operation that caused it writes nothing. */
static void
test_lost_early(
	void)
{
	static const char *const what[OBJECTS] = { "full: the slots are left", "full: the batch is left", "full: the kernels are left" };
	uint32_t window;
	uint32_t generation;
	unsigned index;
	int error;

	/* Every slot taken. */
	start(ETIMEDOUT, 1);
	window = 0U;
	generation = 0U;
	(void)drv_xe_gfx_submit_begin(&session);
	for (index = 0U; index < XE_GFX_SLOTS; index++) {
		error = record(&window, &generation);
		if (error != 0)
			break;
	}
	expect(index == XE_GFX_SLOTS && runs == 0U, "full: the slots are taken without a run");
	hold();

	/* One more runs the batch, which fails; another after it is refused. */
	error = record(&window, &generation);
	expect(error == ETIMEDOUT && runs == 1U, "full: the next operation reports the run");

	/* The batch's own end was written before the run, past its commands. */
	free(held[1]);
	held[1] = malloc((size_t)made[1]->bytes);
	if (held[1] == NULL)
		exit(2);
	memcpy(held[1], (const void *)made[1]->address, (size_t)made[1]->bytes);
	error = record(&window, &generation);
	expect(error == EIO && runs == 1U, "full: the one after is a lost device");
	(void)drv_xe_gfx_submit_end(&session);
	expect_held(what);
	drv_xe_gfx_session_close(&session);
}

/* A batch refused before the context took it: the next submission runs. */
static void
test_refused(
	void)
{
	uint32_t window;
	uint32_t generation;
	int error;

	/* Refused once. */
	start(EAGAIN, 0);
	window = 0U;
	generation = 0U;
	(void)drv_xe_gfx_submit_begin(&session);
	(void)record(&window, &generation);
	error = drv_xe_gfx_submit_end(&session);
	expect(error == EAGAIN, "refused: the submission reports it");

	/* Taken the next time. */
	run_answer = 0;
	error = drv_xe_gfx_submit_begin(&session);
	expect(error == 0, "refused: the next submission opens");
	error = record(&window, &generation);
	expect(error == 0, "refused: the next operation is recorded");
	error = drv_xe_gfx_submit_end(&session);
	expect(error == 0 && runs == 2U, "refused: the next batch runs");
	drv_xe_gfx_session_close(&session);

	/* A session that could make no context at all. */
	start(ENOMEM, 0);
	gpu.contexts[XE_SESSION_RENDER] = NULL;
	(void)drv_xe_gfx_submit_begin(&session);
	(void)record(&window, &generation);
	(void)drv_xe_gfx_submit_end(&session);
	error = drv_xe_gfx_submit_begin(&session);
	expect(error == 0, "no context: the next submission opens");
	drv_xe_gfx_session_close(&session);
}

/* Runs every case. */
int
main(
	void)
{
	/* A generation whose commands are written as given. */
	vk.gen = &commands_gen;
	test_lost(ETIMEDOUT);
	test_lost(EIO);
	test_lost_early();
	test_refused();

	/* The result. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
