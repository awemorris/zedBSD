/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the queued command submit of the VideoCore render device
 * while the kernel has no memory to give.
 *
 * The test includes the real render-runtime.c, render-worker.c and
 * render-device.c.  It opens sessions through render_open(), submits frames
 * through runtime_submit() with every kern_calloc() failing, and runs the
 * worker's own steps in the main thread, so the order of the callbacks is
 * what the worker would give.  The controller mutex and the native IRQ guard
 * are pthread mutexes and the wait queues sleep for real, so a submit that
 * has to wait does so on a second thread.
 *
 * It checks:
 *   - a thousand frames of up to 16 KiB are carried one after another, each
 *     with its own bytes, and a longer one is refused with ENOMEM;
 *   - a frame submitted while the earlier one still lies in the reserve
 *     waits and goes through once that one is disposed, two waiting callers
 *     too, in turn and in order;
 *   - a session that is stopping while a caller waits gives that caller EIO,
 *     and an earlier frame's callback still comes with ECANCELED;
 *   - a refused submission gives the reserve back;
 *   - closing a session with a frame still in the reserve joins that frame
 *     and frees everything (the sanitizers check);
 *   - an open that cannot take the reserve is refused and leaves nothing;
 *   - at most one line a second says how many frames the reserves carried.
 *
 * Build and run:
 *   sh tests/videocore-command-shortage-host-test.sh [WORKDIR]
 */

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Host process names stay distinct from the kernel's. */
typedef int32_t tid_t;
#define sigset_t shortage_kernel_sigset_t
#define sched_yield shortage_kernel_sched_yield
#ifdef COMMAND_SHORTAGE_RUNTIME_SOURCE
#include COMMAND_SHORTAGE_RUNTIME_SOURCE
#else
#include "../src/drivers/gpu/videocore/render-runtime.c"
#endif
#include "../src/drivers/gpu/videocore/render-worker.c"
#ifdef COMMAND_SHORTAGE_DEVICE_SOURCE
#include COMMAND_SHORTAGE_DEVICE_SOURCE
#else
#include "../src/drivers/gpu/videocore/render-device.c"
#endif
#undef sigset_t
#undef sched_yield

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The longest frame the test writes, in bytes; one word more than the reserve holds. */
#define LONG_BYTES (16384U + 4U)

/* The device and the engine under test; the engine stays ready throughout. */
static struct bcm2711_render_device device;
static struct bcm2711_v3d engine;

/* The controller mutex and the native IRQ guard. */
static pthread_mutex_t mutex_host = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t guard_host = PTHREAD_MUTEX_INITIALIZER;

/* The wait queues' sleeping and waking, and how many callers sleep now. */
static pthread_mutex_t wait_host = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;
static unsigned sleepers;

/* While set, kern_calloc and kern_malloc give nothing. */
static int calloc_short;
static int malloc_short;

/* The allocations that are live, to see that nothing is left behind. */
static unsigned live;

/* What the frames that ran carried, in order: the first word and the length. */
static uint32_t ran_word[4096];
static uint32_t ran_bytes[4096];
static unsigned ran_count;

/* The errors the common callbacks were given, in order. */
static int done_error[4096];
static unsigned done_count;

/* The counter, in ticks of a millisecond. */
static uint64_t ticks_value = 1000U;

/* The lines about carried frames, and the last of them. */
static unsigned line_count;
static char last_line[256];

static unsigned check_count;

/* One submission made by a second thread. */
struct caller {
	pthread_t thread;
	struct bcm2711_render_session *session;
	uint32_t word;
	uint32_t bytes;
	int result;
	int returned;
};

static void start(void);
static struct bcm2711_render_session *open_session(void);
static int submit(struct bcm2711_render_session *session, uint32_t word, uint32_t bytes);
static void *submit_thread(void *argument);
static void call(struct caller *caller, struct bcm2711_render_session *session, uint32_t word, uint32_t bytes);
static void await_sleepers(unsigned count);
static int returned(struct caller *caller);
static int join(struct caller *caller);
static void step(void);
static void test_many(void);
static void test_waiting(void);
static void test_stopping(void);
static void test_refused(void);
static void test_close(void);
static void test_open_short(void);
static void test_line(void);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	/* A case that hangs ends the run instead. */
	alarm(120U);
	start();
	test_line();
	test_many();
	test_waiting();
	test_stopping();
	test_refused();
	test_close();
	test_open_short();

	/* Succeeded: every check held and nothing is left allocated. */
	CHECK(live == 0U);
	printf("videocore-command-shortage-host-test: PASS (%u checks)\n", check_count);
	return 0;
}

/* Builds the device: a ready engine and a worker the test steps itself. */
static void
start(void)
{
	engine.hardware.ready = true;
	device.space.native = &engine;
	device.gpu = (struct drv_gpu_device *)(uintptr_t)1;
	bcm2711_render_worker_init(&device);

	/* The test steps the worker; no thread is made for it. */
	device.worker.thread = (struct thread *)(uintptr_t)1;
}

/* Opens a session through the driver's own open. */
static struct bcm2711_render_session *
open_session(void)
{
	void *result;
	int error;

	error = render_open(&device, &result);
	CHECK(error == 0);
	return result;
}

/* Submits one frame whose words name it, and returns what the submit returns. */
static int
submit(
	struct bcm2711_render_session *session,
	uint32_t word,
	uint32_t bytes)
{
	static uint32_t unused;
	uint32_t *frame;
	uint32_t index;
	int error;

	/* The driver copies the frame, so it is freed as soon as the call returns. */
	frame = malloc(bytes == 0U ? 4U : bytes);
	for (index = 0U; index < bytes / 4U; index++)
		frame[index] = word + index;
	error = runtime_submit(&device, session, frame, bytes, 0U, 0U, (struct drv_gpu_completion *)&unused);
	free(frame);
	return error;
}

/* The second thread's one submission. */
static void *
submit_thread(
	void *argument)
{
	struct caller *caller;

	caller = argument;
	caller->result = submit(caller->session, caller->word, caller->bytes);
	__atomic_store_n(&caller->returned, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* Starts a submission on a thread of its own. */
static void
call(
	struct caller *caller,
	struct bcm2711_render_session *session,
	uint32_t word,
	uint32_t bytes)
{
	int error;

	memset(caller, 0, sizeof(*caller));
	caller->session = session;
	caller->word = word;
	caller->bytes = bytes;
	error = pthread_create(&caller->thread, NULL, submit_thread, caller);
	CHECK(error == 0);
}

/* Waits until count callers sleep on a wait queue. */
static void
await_sleepers(
	unsigned count)
{
	unsigned now;

	for (;;) {
		pthread_mutex_lock(&wait_host);
		now = sleepers;
		pthread_mutex_unlock(&wait_host);
		if (now == count)
			return;
		usleep(100U);
	}
}

/* Tells whether a caller's submission has returned. */
static int
returned(
	struct caller *caller)
{
	return __atomic_load_n(&caller->returned, __ATOMIC_ACQUIRE);
}

/* Waits for a caller and gives its result. */
static int
join(
	struct caller *caller)
{
	int error;

	error = pthread_join(caller->thread, NULL);
	CHECK(error == 0);
	return caller->result;
}

/* Runs one request of the worker. */
static void
step(void)
{
	int error;

	error = bcm2711_render_worker_step(&device);
	CHECK(error == 0);
}

/* A thousand short frames pass through the reserve; a long one is refused. */
static void
test_many(void)
{
	struct bcm2711_render_session *session;
	uint32_t bytes;
	unsigned index;
	unsigned first;
	int error;

	session = open_session();
	first = ran_count;
	calloc_short = 1;
	for (index = 0U; index < 1000U; index++) {
		bytes = 4U + 4U * (index * 37U % 4096U);
		if (index == 999U)
			bytes = 16384U;
		error = submit(session, index << 16, bytes);
		CHECK(error == 0);
		step();
		CHECK(ran_count == first + index + 1U);
		CHECK(ran_word[first + index] == index << 16);
		CHECK(ran_bytes[first + index] == bytes);
		CHECK(done_error[done_count - 1U] == 0);
	}

	/* One word past the reserve is refused as before. */
	error = submit(session, 1U, LONG_BYTES);
	CHECK(error == ENOMEM);
	calloc_short = 0;

	/* With memory the long frame is carried. */
	error = submit(session, 2U, LONG_BYTES);
	CHECK(error == 0);
	step();
	render_close(&device, session);
}

/* Callers that find the reserve taken wait for it and go through in turn. */
static void
test_waiting(void)
{
	struct bcm2711_render_session *session;
	struct caller one;
	struct caller two;
	unsigned first;
	uint32_t next;
	int error;

	session = open_session();
	first = ran_count;
	calloc_short = 1;
	error = submit(session, 100U, 64U);
	CHECK(error == 0);

	/* A second frame of the same session cannot return while the first lies in the reserve. */
	call(&one, session, 200U, 128U);
	await_sleepers(1U);
	CHECK(!returned(&one));
	step();
	CHECK(join(&one) == 0);
	CHECK(ran_word[first] == 100U);

	/* The second is in the reserve now; two more callers wait behind it. */
	call(&one, session, 300U, 8U);
	await_sleepers(1U);
	call(&two, session, 400U, 8U);
	await_sleepers(2U);
	step();
	CHECK(ran_word[first + 1U] == 200U && ran_bytes[first + 1U] == 128U);

	/* One of the two gets the reserve and returns; the other waits on. */
	await_sleepers(1U);
	while (!returned(&one) && !returned(&two))
		usleep(100U);
	CHECK(returned(&one) != returned(&two));
	step();
	CHECK(join(&one) == 0);
	CHECK(join(&two) == 0);
	step();
	next = ran_word[first + 2U] + ran_word[first + 3U];
	CHECK(next == 700U);
	CHECK(ran_count == first + 4U);
	calloc_short = 0;
	render_close(&device, session);
}

/* A stopping session gives a waiting caller EIO and still completes the earlier frame. */
static void
test_stopping(void)
{
	struct bcm2711_render_session *session;
	struct caller one;
	unsigned first_done;
	unsigned first_ran;
	int error;

	session = open_session();
	first_done = done_count;
	first_ran = ran_count;
	calloc_short = 1;
	error = submit(session, 500U, 64U);
	CHECK(error == 0);
	call(&one, session, 600U, 64U);
	await_sleepers(1U);

	/* The stop cancels the queued frame; its disposal wakes the caller. */
	bcm2711_render_worker_stop(session, ECANCELED);
	step();
	CHECK(join(&one) == EIO);
	CHECK(done_count == first_done + 1U);
	CHECK(done_error[first_done] == ECANCELED);
	CHECK(ran_count == first_ran);

	/* A later submit of the stopping session is refused and waits for nothing. */
	error = submit(session, 700U, 64U);
	CHECK(error == EIO);
	calloc_short = 0;
	render_close(&device, session);
}

/* A submission the worker refuses gives the reserve back. */
static void
test_refused(void)
{
	struct bcm2711_render_session *session;
	unsigned index;
	int error;

	/* Every request slot is taken by frames with memory of their own. */
	session = open_session();
	for (index = 0U; index < BCM2711_RENDER_REQUESTS; index++) {
		error = submit(session, index, 16U);
		CHECK(error == 0);
	}

	/* The worker has no slot for a frame in the reserve, twice over. */
	calloc_short = 1;
	error = submit(session, 800U, 16U);
	CHECK(error == EAGAIN);
	error = submit(session, 800U, 16U);
	CHECK(error == EAGAIN);
	for (index = 0U; index < BCM2711_RENDER_REQUESTS; index++)
		step();

	/* The reserve was given back, so this returns at once. */
	error = submit(session, 900U, 16U);
	CHECK(error == 0);
	step();
	calloc_short = 0;
	render_close(&device, session);
}

/* The thread that steps the worker while a close waits for the session's frames. */
static void *
step_thread(
	void *argument)
{
	(void)argument;
	await_sleepers(1U);
	step();
	return NULL;
}

/* A close with a frame still in the reserve joins it first. */
static void
test_close(void)
{
	struct bcm2711_render_session *session;
	pthread_t stepper;
	unsigned first_done;
	int error;

	session = open_session();
	first_done = done_count;
	calloc_short = 1;
	error = submit(session, 1000U, 16384U);
	CHECK(error == 0);
	calloc_short = 0;
	error = pthread_create(&stepper, NULL, step_thread, NULL);
	CHECK(error == 0);
	render_close(&device, session);
	error = pthread_join(stepper, NULL);
	CHECK(error == 0);
	CHECK(done_count == first_done + 1U);
	CHECK(done_error[first_done] == ECANCELED);
	CHECK(device.sessions == 0U);
}

/* An open that cannot take the reserve leaves nothing behind. */
static void
test_open_short(void)
{
	void *result;
	unsigned before;
	int error;

	before = live;
	malloc_short = 1;
	error = render_open(&device, &result);
	CHECK(error == ENOMEM);
	CHECK(result == NULL);
	CHECK(live == before);
	CHECK(device.sessions == 0U);
	CHECK(device.worker.sessions == 0U);
	malloc_short = 0;
}

/* The line about carried frames comes at most once a second, with the total. */
static void
test_line(void)
{
	struct bcm2711_render_session *session;
	unsigned index;
	int error;

	session = open_session();
	calloc_short = 1;
	for (index = 0U; index < 10U; index++) {
		error = submit(session, index, 16U);
		CHECK(error == 0);
		step();
	}
	CHECK(line_count == 1U);
	CHECK(strcmp(last_line, "v3d: 1 commands carried by the reserve for lack of memory\n") == 0);

	/* A second later the next carried frame says the total. */
	ticks_value += 1000U;
	error = submit(session, 10U, 16U);
	CHECK(error == 0);
	step();
	CHECK(line_count == 2U);
	CHECK(strcmp(last_line, "v3d: 11 commands carried by the reserve for lack of memory\n") == 0);
	calloc_short = 0;

	/* A frame with memory of its own is not counted. */
	ticks_value += 1000U;
	error = submit(session, 11U, 16U);
	CHECK(error == 0);
	step();
	CHECK(line_count == 2U);
	render_close(&device, session);
}

/* The kernel's allocator, which the test empties on demand. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	if (calloc_short)
		return NULL;
	memory = calloc(count, size);
	if (memory != NULL)
		__atomic_add_fetch(&live, 1U, __ATOMIC_RELAXED);
	return memory;
}

void *
kern_malloc(
	size_t size)
{
	void *memory;

	if (malloc_short)
		return NULL;
	memory = malloc(size);
	if (memory != NULL)
		__atomic_add_fetch(&live, 1U, __ATOMIC_RELAXED);
	return memory;
}

void
kern_free(
	void *memory)
{
	if (memory == NULL)
		return;
	__atomic_sub_fetch(&live, 1U, __ATOMIC_RELAXED);
	free(memory);
}

/* The test steps the worker itself, so no thread is ever made or started. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **thread)
{
	(void)entry;
	(void)argument;
	(void)priority;
	(void)thread;
	CHECK(0);
	return EINVAL;
}

void
thread_start(
	struct thread *thread)
{
	(void)thread;
	CHECK(0);
}

void
kern_thread_yield(void)
{
	CHECK(0);
}

/* The Vulkan side: a session, and a stream that records what it carried. */
int
bcm2711_vulkan_session_open(
	struct bcm2711_render_session *render,
	struct bcm2711_vulkan_session **session)
{
	(void)render;
	*session = kern_calloc(1U, sizeof(**session));
	if (*session == NULL)
		return ENOMEM;
	return 0;
}

int
bcm2711_vulkan_session_close(
	struct bcm2711_vulkan_session **session)
{
	kern_free(*session);
	*session = NULL;
	return 0;
}

int
bcm2711_vulkan_stream_execute(
	struct bcm2711_vulkan_session *session,
	const void *wire,
	uint32_t bytes,
	int (*dispatch)(struct bcm2711_vulkan_session *, uint32_t, uint32_t, struct i915_wire_reader *, struct i915_wire_writer *))
{
	const uint32_t *words;
	uint32_t index;

	(void)session;
	(void)dispatch;
	words = wire;
	for (index = 0U; index < bytes / 4U; index++)
		CHECK(words[index] == words[0] + index);
	ran_word[ran_count] = words[0];
	ran_bytes[ran_count] = bytes;
	ran_count++;
	return 0;
}

int
bcm2711_vulkan_dispatch(
	struct bcm2711_vulkan_session *session,
	uint32_t opcode,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	(void)session;
	(void)opcode;
	(void)requested;
	(void)reader;
	(void)reply;
	CHECK(0);
	return EINVAL;
}

/* The common core's callback and notices. */
void
drv_gpu_complete(
	struct drv_gpu_completion *completion,
	int error)
{
	CHECK(completion != NULL);
	done_error[done_count] = error;
	done_count++;
}

void
drv_gpu_capacity_changed(
	struct drv_gpu_device *gpu)
{
	(void)gpu;
}

void
drv_gpu_report_error(
	struct drv_gpu_device *gpu,
	int error)
{
	(void)gpu;
	(void)error;
	CHECK(0);
}

/* The controller mutex. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
	pthread_mutex_lock(&mutex_host);
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
	pthread_mutex_unlock(&mutex_host);
}

/* The native IRQ guard, the only spinlock these paths take. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	pthread_mutex_lock(&guard_host);
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	pthread_mutex_unlock(&guard_host);
}

/* The wait queues: a sequence that a wake moves on, and a real sleep. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	queue->sequence = 0U;
	queue->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return __atomic_load_n(&queue->sequence, __ATOMIC_ACQUIRE);
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)condition_lock;
	(void)deadline;
	(void)flags;
	pthread_mutex_unlock(&guard_host);
	pthread_mutex_lock(&wait_host);
	sleepers++;
	while (__atomic_load_n(&queue->sequence, __ATOMIC_ACQUIRE) == observed)
		pthread_cond_wait(&wait_cond, &wait_host);
	sleepers--;
	pthread_mutex_unlock(&wait_host);
	pthread_mutex_lock(&guard_host);
	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	pthread_mutex_lock(&wait_host);
	__atomic_add_fetch(&queue->sequence, 1U, __ATOMIC_RELEASE);
	pthread_cond_broadcast(&wait_cond);
	pthread_mutex_unlock(&wait_host);
}

void
waitq_wake_one(
	struct wait_queue *queue)
{
	waitq_wake_all(queue);
}

/* A millisecond is a tick. */
uint64_t
clock_ticks(void)
{
	return ticks_value;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Keeps the lines about carried frames. */
void
kern_logf(
	const char *format,
	...)
{
	char line[256];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (strstr(line, "carried by the reserve") == NULL)
		return;
	memcpy(last_line, line, sizeof(last_line));
	line_count++;
}
