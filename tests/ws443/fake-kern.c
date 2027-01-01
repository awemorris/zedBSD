/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host implementation of the kernel interface the ACE driver uses.
 * See fake-kern.h for the rules it enforces.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#include <kern/clock.h>
#include <kern/firmware-file.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/thread.h>
#include <kern/vfs.h>
#include <kern/waitq.h>

#include "fake-kern.h"

#define LOCKS_MAX	2048U
#define HELD_MAX	16U
#define BINDS_MAX	256U
#define FILES_MAX	32U
#define LOG_MAX		65536U

struct fake_lock {
	void *key;
	int spin;
	int rank;
	const char *name;
	pthread_mutex_t mutex;
	/* The token of the thread that holds it, 0 when free. */
	uintptr_t owner;
};

struct fake_held {
	struct fake_lock *lock;
};

struct fake_bind {
	struct wait_queue *queue;
	void *lock;
};

struct fake_file {
	char path[128];
	const void *data;
	size_t size;
};

struct kern_firmware_file {
	const struct fake_file *file;
};

struct thread {
	pthread_t pt;
	int started;
	int exited;
	int detached;
	int reaped;
	unsigned refs;
	void (*entry)(void *);
	void *arg;
};

static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct fake_lock locks[LOCKS_MAX];
static unsigned lock_count;

static __thread struct fake_held held[HELD_MAX];
static __thread unsigned held_count;
static __thread struct thread *self_thread;

static pthread_mutex_t wait_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;

/* The queues the threads in waitq_sleep wait on, one entry each; under wait_mutex. */
#define SLEEPERS_MAX	16U
static struct wait_queue *sleepers[SLEEPERS_MAX];

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned failure_count;
static unsigned expected_count;
static int expecting;
static char log_buffer[LOG_MAX];
static size_t log_length;
static unsigned alloc_countdown;
static unsigned alloc_live;
static struct fake_bind binds[BINDS_MAX];
static unsigned bind_count;
static struct fake_file files[FILES_MAX];
static unsigned file_count;
static int root_mode;
static uint64_t root_arrive_us;
static uint64_t clock_us_value;
static unsigned threads_live_count;
static unsigned thread_extra_refs;

/*
 * Records a failure and prints it.
 */
void
fake_fail(
	const char *file,
	int line,
	const char *format,
	...)
{
	va_list ap;
	char text[256];

	va_start(ap, format);
	vsnprintf(text, sizeof(text), format, ap);
	va_end(ap);
	pthread_mutex_lock(&state_mutex);
	if (expecting) {
		expected_count++;
	} else {
		failure_count++;
		fprintf(stderr, "FAIL %s:%d: %s\n", file, line, text);
	}
	pthread_mutex_unlock(&state_mutex);
}

unsigned
fake_failures(void)
{
	return failure_count;
}

void
fake_expect_begin(void)
{
	pthread_mutex_lock(&state_mutex);
	expecting = 1;
	expected_count = 0;
	pthread_mutex_unlock(&state_mutex);
}

unsigned
fake_expect_end(void)
{
	unsigned count;

	pthread_mutex_lock(&state_mutex);
	expecting = 0;
	count = expected_count;
	pthread_mutex_unlock(&state_mutex);
	return count;
}

/*
 * The thread object of the calling thread; the test's main thread gets one on
 * first use.
 */
struct thread *
thread_current(void)
{
	static struct thread main_thread;

	if (self_thread == NULL) {
		self_thread = &main_thread;
		main_thread.pt = pthread_self();
		main_thread.started = 1;
	}
	return self_thread;
}

void
fake_kern_reset(void)
{
	pthread_mutex_lock(&registry_mutex);
	memset(locks, 0, sizeof(locks));
	lock_count = 0;
	memset(binds, 0, sizeof(binds));
	bind_count = 0;
	pthread_mutex_unlock(&registry_mutex);
	held_count = 0;
	pthread_mutex_lock(&state_mutex);
	failure_count = 0;
	expected_count = 0;
	expecting = 0;
	log_length = 0;
	log_buffer[0] = '\0';
	alloc_countdown = 0;
	alloc_live = 0;
	memset(files, 0, sizeof(files));
	file_count = 0;
	root_mode = 0;
	root_arrive_us = 0;
	clock_us_value = 0;
	threads_live_count = 0;
	thread_extra_refs = 0;
	pthread_mutex_unlock(&state_mutex);
	(void)thread_current();
}

int
fake_kern_finish(void)
{
	if (held_count != 0)
		fake_fail(__FILE__, __LINE__,
			  "the main thread ends holding %u locks", held_count);
	if (threads_live_count != 0)
		fake_fail(__FILE__, __LINE__,
			  "%u threads were not reaped", threads_live_count);
	if (thread_extra_refs != 0)
		fake_fail(__FILE__, __LINE__,
			  "%u thread references were not released",
			  thread_extra_refs);
	if (failure_count != 0)
		fprintf(stderr, "%u failures\n", failure_count);
	return (int)failure_count;
}

/*
 * The log.
 */
static void
log_keep(
	const char *format,
	va_list ap)
{
	char text[512];
	size_t length;
	int dropped;

	vsnprintf(text, sizeof(text), format, ap);
	length = strlen(text);
	pthread_mutex_lock(&state_mutex);
	dropped = 0;
	if (log_length + length < LOG_MAX) {
		memcpy(log_buffer + log_length, text, length + 1);
		log_length += length;
	} else {
		dropped = 1;
	}
	pthread_mutex_unlock(&state_mutex);

	/* A line that does not fit would vanish from every test that counts the lines. */
	if (dropped != 0)
		fake_fail(__FILE__, __LINE__, "the log is full: dropped %s", text);
	if (strncmp(text, "ace: assert", 11) == 0)
		fake_fail(__FILE__, __LINE__, "%s", text);
}

void
kern_logf(
	const char *format,
	...)
{
	va_list ap;

	va_start(ap, format);
	log_keep(format, ap);
	va_end(ap);
}

/* A diagnostic line is kept as every line is, so a test still counts it. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list ap;

	(void)log_class;
	va_start(ap, format);
	log_keep(format, ap);
	va_end(ap);
}

const char *
fake_log_text(void)
{
	return log_buffer;
}

void
fake_log_clear(void)
{
	pthread_mutex_lock(&state_mutex);
	log_length = 0;
	log_buffer[0] = '\0';
	pthread_mutex_unlock(&state_mutex);
}

unsigned
fake_log_count(
	const char *text)
{
	unsigned count;
	const char *at;

	count = 0;
	pthread_mutex_lock(&state_mutex);
	at = log_buffer;
	while ((at = strstr(at, text)) != NULL) {
		count++;
		at += strlen(text);
	}
	pthread_mutex_unlock(&state_mutex);
	return count;
}

/*
 * The allocator.
 */
void
fake_alloc_fail_nth(
	unsigned nth)
{
	pthread_mutex_lock(&state_mutex);
	alloc_countdown = nth;
	pthread_mutex_unlock(&state_mutex);
}

unsigned
fake_alloc_count(void)
{
	return alloc_live;
}

static int
alloc_should_fail(void)
{
	int fail;

	fail = 0;
	pthread_mutex_lock(&state_mutex);
	if (alloc_countdown != 0 && --alloc_countdown == 0)
		fail = 1;
	pthread_mutex_unlock(&state_mutex);
	return fail;
}

void *
kern_malloc(
	size_t size)
{
	void *pointer;

	if (alloc_should_fail())
		return NULL;
	pointer = malloc(size == 0 ? 1 : size);
	if (pointer != NULL) {
		pthread_mutex_lock(&state_mutex);
		alloc_live++;
		pthread_mutex_unlock(&state_mutex);
	}
	return pointer;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	if (alloc_should_fail())
		return NULL;
	pointer = calloc(count == 0 ? 1 : count, size == 0 ? 1 : size);
	if (pointer != NULL) {
		pthread_mutex_lock(&state_mutex);
		alloc_live++;
		pthread_mutex_unlock(&state_mutex);
	}
	return pointer;
}

void
kern_free(
	void *pointer)
{
	if (pointer == NULL)
		return;
	pthread_mutex_lock(&state_mutex);
	if (alloc_live != 0)
		alloc_live--;
	pthread_mutex_unlock(&state_mutex);
	free(pointer);
}

/*
 * The clock: one tick is one millisecond of virtual time.
 */
uint64_t
fake_clock_us(void)
{
	return __atomic_load_n(&clock_us_value, __ATOMIC_ACQUIRE);
}

void
fake_clock_advance_us(
	uint64_t microseconds)
{
	(void)__atomic_fetch_add(&clock_us_value, microseconds,
				 __ATOMIC_ACQ_REL);
}

uint64_t
clock_ticks(void)
{
	return fake_clock_us() / 1000U;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_us_to_ticks(
	uint64_t microseconds)
{
	return (microseconds + 999U) / 1000U;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

uint64_t
kern_ticks_to_us(
	uint64_t ticks)
{
	return ticks * 1000U;
}

/*
 * The free-running counter: one tick is one microsecond of the virtual clock,
 * and each read moves the clock on by one tick so that a busy wait ends.
 */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-extensions"
#endif
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	if (counter == NULL || frequency_hz == NULL)
		return 0;
	fake_clock_advance_us(1U);
	*counter = fake_clock_us();
	*frequency_hz = 1000000U;
	return 1;
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif

void (*fake_usleep_hook)(void);
void (*fake_mutex_unlock_hook)(struct mutex *mutex);

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)max_us;
	if (held_count != 0 && held[held_count - 1].lock->spin)
		fake_fail(__FILE__, __LINE__,
			  "sleep with a spinlock held");
	if (fake_usleep_hook != NULL)
		fake_usleep_hook();
	fake_clock_advance_us(min_us);
}

/*
 * The lock registry, keyed by the address of the kernel's lock object.
 */
static struct fake_lock *
lock_find(
	void *key,
	int create)
{
	unsigned index;
	struct fake_lock *lock;

	pthread_mutex_lock(&registry_mutex);
	for (index = 0; index < lock_count; index++) {
		if (locks[index].key == key) {
			pthread_mutex_unlock(&registry_mutex);
			return &locks[index];
		}
	}
	if (!create || lock_count == LOCKS_MAX) {
		pthread_mutex_unlock(&registry_mutex);
		return NULL;
	}
	lock = &locks[lock_count++];
	memset(lock, 0, sizeof(*lock));
	lock->key = key;
	pthread_mutex_init(&lock->mutex, NULL);
	pthread_mutex_unlock(&registry_mutex);
	return lock;
}

static struct fake_lock *
lock_get(
	void *key)
{
	struct fake_lock *lock;

	lock = lock_find(key, 0);
	if (lock == NULL)
		fake_fail(__FILE__, __LINE__, "lock %p was never initialised",
			  key);
	return lock;
}

static uintptr_t
self_token(void)
{
	static __thread char marker;

	return (uintptr_t)&marker;
}

static int
lock_is_mine(
	const struct fake_lock *lock)
{
	return __atomic_load_n(&lock->owner, __ATOMIC_ACQUIRE) ==
	    self_token();
}

static void
owner_set(
	struct fake_lock *lock,
	uintptr_t token)
{
	__atomic_store_n(&lock->owner, token, __ATOMIC_RELEASE);
}

static void
held_push(
	struct fake_lock *lock)
{
	if (held_count == HELD_MAX) {
		fake_fail(__FILE__, __LINE__, "more than %u locks held",
			  HELD_MAX);
		return;
	}
	held[held_count++].lock = lock;
}

static void
held_remove(
	struct fake_lock *lock)
{
	unsigned index;

	for (index = 0; index < held_count; index++) {
		if (held[index].lock == lock) {
			for (; index + 1 < held_count; index++)
				held[index] = held[index + 1];
			held_count--;
			return;
		}
	}
}

/*
 * Checks that taking a lock follows the order and the spinlock rule.
 */
/*
 * The driver's locks that have a fixed order (the order of the design's lock
 * table, with the audio framework's device lock after the last).  They all
 * share one rank in the kernel, which does not check the order, so the fake
 * knows them by name.  Any other lock follows the rank rule.
 */
static const char *const order_table[] = {
	"ctl_mutex",
	"amp_mutex",
	"codec_mutex",
	"spi_mutex",
	"sdw_mutex",
	"irq_lock",
	"audio-device"
};

#define ORDER_COUNT (sizeof(order_table) / sizeof(order_table[0]))

/* Returns the place of the lock in the table, or -1 when it is not there. */
static int
order_index(
	const struct fake_lock *lock)
{
	unsigned index;

	if (lock->name == NULL)
		return -1;
	for (index = 0; index < ORDER_COUNT; index++) {
		if (strcmp(lock->name, order_table[index]) == 0)
			return (int)index;
	}
	return -1;
}

/*
 * Tells whether taking the lock while the other is held breaks the order.
 */
static int
order_broken(
	const struct fake_lock *lock,
	const struct fake_lock *held_lock)
{
	int taking;
	int holding;

	taking = order_index(lock);
	holding = order_index(held_lock);
	if (taking >= 0 && holding >= 0)
		return taking <= holding;
	return lock->rank <= held_lock->rank;
}

static void
lock_check_take(
	const struct fake_lock *lock,
	int is_spin)
{
	unsigned index;

	if (lock_is_mine(lock)) {
		fake_fail(__FILE__, __LINE__, "%s taken twice", lock->name);
		return;
	}
	for (index = 0; index < held_count; index++) {
		if (held[index].lock->spin && !is_spin)
			fake_fail(__FILE__, __LINE__,
				  "mutex %s taken with spinlock %s held",
				  lock->name, held[index].lock->name);
		if (order_broken(lock, held[index].lock))
			fake_fail(__FILE__, __LINE__,
				  "lock order: %s (rank %d) taken after %s "
				  "(rank %d)", lock->name, lock->rank,
				  held[index].lock->name,
				  held[index].lock->rank);
	}
}

static void
lock_enter(
	struct fake_lock *lock)
{
	pthread_mutex_lock(&lock->mutex);
	owner_set(lock, self_token());
	held_push(lock);
}

static void
lock_leave(
	struct fake_lock *lock)
{
	held_remove(lock);
	owner_set(lock, 0);
	pthread_mutex_unlock(&lock->mutex);
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	struct fake_lock *fake;

	fake = lock_find(lock, 1);
	if (fake == NULL) {
		fake_fail(__FILE__, __LINE__, "too many locks");
		return;
	}
	fake->spin = 1;
	fake->rank = (int)rank;
	fake->name = name;
}

void
spin_lock(
	struct spinlock *lock)
{
	struct fake_lock *fake;

	fake = lock_get(lock);
	if (fake == NULL)
		return;
	lock_check_take(fake, 1);
	lock_enter(fake);
}

int
spin_trylock(
	struct spinlock *lock)
{
	struct fake_lock *fake;

	fake = lock_get(lock);
	if (fake == NULL || pthread_mutex_trylock(&fake->mutex) != 0)
		return 0;
	owner_set(fake, self_token());
	held_push(fake);
	return 1;
}

void
spin_unlock(
	struct spinlock *lock)
{
	struct fake_lock *fake;

	fake = lock_get(lock);
	if (fake == NULL)
		return;
	if (!lock_is_mine(fake)) {
		fake_fail(__FILE__, __LINE__, "%s released by a thread that "
			  "does not hold it", fake->name);
		return;
	}
	lock_leave(fake);
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	spin_lock(lock);
	return 1;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)enabled;
	spin_unlock(lock);
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	struct fake_lock *fake;

	fake = lock_find(mutex, 1);
	if (fake == NULL) {
		fake_fail(__FILE__, __LINE__, "too many locks");
		return ENOMEM;
	}
	fake->spin = 0;
	fake->rank = (int)rank;
	fake->name = name;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	struct fake_lock *fake;

	fake = lock_get(mutex);
	if (fake == NULL)
		return;
	lock_check_take(fake, 0);
	if (lock_is_mine(fake))
		return;
	lock_enter(fake);
}

int
mutex_lock_interruptible(
	struct mutex *mutex)
{
	mutex_lock(mutex);
	return 0;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	struct fake_lock *fake;

	fake = lock_get(mutex);
	if (fake == NULL || lock_is_mine(fake) ||
	    pthread_mutex_trylock(&fake->mutex) != 0)
		return 0;
	owner_set(fake, self_token());
	held_push(fake);
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	void (*hook)(struct mutex *);
	struct fake_lock *fake;

	fake = lock_get(mutex);
	if (fake == NULL)
		return;
	if (!lock_is_mine(fake)) {
		fake_fail(__FILE__, __LINE__, "%s released by a thread that "
			  "does not hold it", fake->name);
		return;
	}
	lock_leave(fake);

	/* The test may change the hook while another thread unlocks. */
	hook = __atomic_load_n(&fake_mutex_unlock_hook, __ATOMIC_ACQUIRE);
	if (hook != NULL)
		hook(mutex);
}

int
mutex_owned(
	struct mutex *mutex)
{
	struct fake_lock *fake;

	fake = lock_find(mutex, 0);
	return fake != NULL && lock_is_mine(fake);
}

void
fake_mutex_assert_held(
	struct mutex *mutex)
{
	if (!mutex_owned(mutex))
		fake_fail(__FILE__, __LINE__, "mutex %p is not held", (void *)mutex);
}

int
fake_lock_held_by_me(
	void *lock)
{
	struct fake_lock *fake;

	fake = lock_find(lock, 0);
	return fake != NULL && lock_is_mine(fake);
}

unsigned
fake_locks_held(void)
{
	return held_count;
}

unsigned
fake_spinlocks_held(void)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < held_count; index++) {
		if (held[index].lock->spin)
			count++;
	}
	return count;
}

/*
 * The wait queues.  One condition variable serves every queue: a wake
 * advances the queue's sequence and wakes every sleeper, and a sleeper
 * returns when its queue's sequence moved, which the callers treat like any
 * spurious wake.  The sleeper reads the sequence under the global mutex
 * before it gives up its condition lock, so a wake cannot be lost.
 */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	memset(queue, 0, sizeof(*queue));
	queue->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return __atomic_load_n(&queue->sequence, __ATOMIC_ACQUIRE);
}

void
ace_test_waitq_bind(
	struct wait_queue *queue,
	void *lock)
{
	unsigned index;

	pthread_mutex_lock(&registry_mutex);
	for (index = 0; index < bind_count; index++) {
		if (binds[index].queue == queue) {
			binds[index].lock = lock;
			pthread_mutex_unlock(&registry_mutex);
			return;
		}
	}
	if (bind_count != BINDS_MAX) {
		binds[bind_count].queue = queue;
		binds[bind_count].lock = lock;
		bind_count++;
	}
	pthread_mutex_unlock(&registry_mutex);
}

static void *
bound_lock(
	struct wait_queue *queue)
{
	unsigned index;
	void *lock;

	lock = NULL;
	pthread_mutex_lock(&registry_mutex);
	for (index = 0; index < bind_count; index++) {
		if (binds[index].queue == queue)
			lock = binds[index].lock;
	}
	pthread_mutex_unlock(&registry_mutex);
	return lock;
}

static void
waitq_wake(
	struct wait_queue *queue)
{
	void *lock;
	struct fake_lock *fake;

	if (queue == NULL)
		return;
	lock = bound_lock(queue);
	if (lock != NULL) {
		fake = lock_find(lock, 0);
		if (fake == NULL || !lock_is_mine(fake))
			fake_fail(__FILE__, __LINE__,
				  "wait queue %s woken without its condition "
				  "lock", queue->name != NULL ? queue->name :
				  "?");
	}
	pthread_mutex_lock(&wait_mutex);
	(void)__atomic_fetch_add(&queue->sequence, 1U, __ATOMIC_ACQ_REL);
	pthread_cond_broadcast(&wait_cond);
	pthread_mutex_unlock(&wait_mutex);
}

void
waitq_wake_one(
	struct wait_queue *queue)
{
	waitq_wake(queue);
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	waitq_wake(queue);
}

/*
 * Waits on the global condition until the queue's sequence moves or the
 * virtual deadline passes.  The caller holds wait_mutex.
 */
static int
wait_sequence(
	struct wait_queue *queue,
	uint64_t observed,
	uint64_t deadline)
{
	struct timespec limit;

	while (waitq_sequence(queue) == observed) {
		if (deadline != 0 && clock_ticks() >= deadline)
			return ETIMEDOUT;
		if (deadline == 0) {
			pthread_cond_wait(&wait_cond, &wait_mutex);
			continue;
		}
		clock_gettime(CLOCK_REALTIME, &limit);
		limit.tv_nsec += 1000000;
		if (limit.tv_nsec >= 1000000000) {
			limit.tv_nsec -= 1000000000;
			limit.tv_sec++;
		}
		if (pthread_cond_timedwait(&wait_cond, &wait_mutex, &limit) ==
		    ETIMEDOUT)
			fake_clock_advance_us(1000U);
	}
	return 0;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct fake_lock *fake;
	unsigned index;
	int result;

	(void)flags;
	fake = lock_get(condition_lock);
	if (fake == NULL || queue == NULL)
		return EINVAL;
	if (!lock_is_mine(fake)) {
		fake_fail(__FILE__, __LINE__, "waitq_sleep without the "
			  "condition lock");
		return EINVAL;
	}
	for (index = 0; index < held_count; index++) {
		if (held[index].lock != fake && held[index].lock->spin)
			fake_fail(__FILE__, __LINE__, "sleep with spinlock %s "
				  "held", held[index].lock->name);
	}
	pthread_mutex_lock(&wait_mutex);
	if (waitq_sequence(queue) != observed) {
		pthread_mutex_unlock(&wait_mutex);
		return EAGAIN;
	}
	lock_leave(fake);
	for (index = 0; index < SLEEPERS_MAX; index++) {
		if (sleepers[index] == NULL) {
			sleepers[index] = queue;
			break;
		}
	}
	result = wait_sequence(queue, observed, deadline);
	if (index < SLEEPERS_MAX)
		sleepers[index] = NULL;
	pthread_mutex_unlock(&wait_mutex);
	lock_enter(fake);
	return result;
}

unsigned
fake_waitq_sleepers(
	struct wait_queue *queue)
{
	unsigned index;
	unsigned count;

	count = 0;
	pthread_mutex_lock(&wait_mutex);
	for (index = 0; index < SLEEPERS_MAX; index++) {
		if (sleepers[index] == queue)
			count++;
	}
	pthread_mutex_unlock(&wait_mutex);
	return count;
}

int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *condition,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct fake_lock *fake;
	unsigned index;
	int result;

	(void)flags;
	fake = lock_get(mutex);
	if (fake == NULL || condition == NULL)
		return EINVAL;
	if (!lock_is_mine(fake)) {
		fake_fail(__FILE__, __LINE__, "mutex_wait without the mutex");
		return EINVAL;
	}
	for (index = 0; index < held_count; index++) {
		if (held[index].lock->spin)
			fake_fail(__FILE__, __LINE__, "mutex_wait with "
				  "spinlock %s held", held[index].lock->name);
	}
	pthread_mutex_lock(&wait_mutex);
	if (waitq_sequence(condition) != observed) {
		pthread_mutex_unlock(&wait_mutex);
		return EAGAIN;
	}
	lock_leave(fake);
	result = wait_sequence(condition, observed, deadline);
	pthread_mutex_unlock(&wait_mutex);
	lock_enter(fake);
	return result;
}

/*
 * Threads.
 */
static void *
thread_main(
	void *argument)
{
	struct thread *thread;

	thread = argument;
	self_thread = thread;
	held_count = 0;
	thread->entry(thread->arg);
	if (held_count != 0)
		fake_fail(__FILE__, __LINE__, "a thread ends holding %u locks",
			  held_count);
	pthread_mutex_lock(&wait_mutex);
	thread->exited = 1;
	pthread_cond_broadcast(&wait_cond);
	pthread_mutex_unlock(&wait_mutex);
	return NULL;
}

int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result)
{
	struct thread *thread;

	(void)priority;
	if (entry == NULL || result == NULL)
		return EINVAL;
	thread = kern_calloc(1, sizeof(*thread));
	if (thread == NULL)
		return ENOMEM;
	thread->entry = entry;
	thread->arg = arg;
	pthread_mutex_lock(&state_mutex);
	threads_live_count++;
	pthread_mutex_unlock(&state_mutex);
	*result = thread;
	return 0;
}

void
thread_start(
	struct thread *thread)
{
	if (thread == NULL || thread->started)
		return;
	thread->started = 1;
	pthread_create(&thread->pt, NULL, thread_main, thread);
}

static void
thread_free_if_done(
	struct thread *thread)
{
	if (thread->reaped && thread->refs == 0)
		kern_free(thread);
}

void
thread_ref(
	struct thread *thread)
{
	if (thread == NULL)
		return;
	pthread_mutex_lock(&state_mutex);
	thread->refs++;
	thread_extra_refs++;
	pthread_mutex_unlock(&state_mutex);
}

void
thread_release(
	struct thread *thread)
{
	if (thread == NULL)
		return;
	pthread_mutex_lock(&state_mutex);
	if (thread->refs == 0) {
		pthread_mutex_unlock(&state_mutex);
		fake_fail(__FILE__, __LINE__, "thread released more often "
			  "than referenced");
		return;
	}
	thread->refs--;
	thread_extra_refs--;
	pthread_mutex_unlock(&state_mutex);
	thread_free_if_done(thread);
}

int
thread_wait(
	struct thread *thread,
	int *status)
{
	if (thread == NULL)
		return EINVAL;
	if (thread->reaped) {
		fake_fail(__FILE__, __LINE__, "thread reaped twice");
		return EBUSY;
	}
	if (thread->started)
		pthread_join(thread->pt, NULL);
	if (status != NULL)
		*status = 0;
	pthread_mutex_lock(&state_mutex);
	thread->reaped = 1;
	threads_live_count--;
	pthread_mutex_unlock(&state_mutex);
	thread_free_if_done(thread);
	return 0;
}

int
kern_thread_wait_exit_until(
	struct thread *thread,
	uint64_t deadline)
{
	int result;

	if (thread == NULL || thread == thread_current())
		return 0;
	pthread_mutex_lock(&wait_mutex);
	result = 0;
	while (!thread->exited) {
		if (deadline != 0 && clock_ticks() >= deadline) {
			result = ETIMEDOUT;
			break;
		}
		if (deadline == 0) {
			pthread_cond_wait(&wait_cond, &wait_mutex);
		} else {
			struct timespec limit;

			clock_gettime(CLOCK_REALTIME, &limit);
			limit.tv_nsec += 1000000;
			if (limit.tv_nsec >= 1000000000) {
				limit.tv_nsec -= 1000000000;
				limit.tv_sec++;
			}
			if (pthread_cond_timedwait(&wait_cond, &wait_mutex,
						   &limit) == ETIMEDOUT)
				fake_clock_advance_us(1000U);
		}
	}
	pthread_mutex_unlock(&wait_mutex);
	return result;
}

void
kern_thread_start_detached(
	struct thread *thread)
{
	if (thread == NULL)
		return;
	thread->detached = 1;
	thread_start(thread);
	pthread_join(thread->pt, NULL);
	pthread_mutex_lock(&state_mutex);
	thread->reaped = 1;
	threads_live_count--;
	pthread_mutex_unlock(&state_mutex);
	thread_free_if_done(thread);
}

unsigned
fake_threads_live(void)
{
	return threads_live_count;
}

/*
 * The root file system and the firmware files.
 */
void
fake_root_config(
	int mode,
	unsigned arrive_ms)
{
	root_mode = mode;
	root_arrive_us = fake_clock_us() + (uint64_t)arrive_ms * 1000U;
}

int
kern_root_wait(
	uint64_t deadline)
{
	if (root_mode == 0)
		return 0;
	if (root_mode == 1 && fake_clock_us() >= root_arrive_us)
		return 0;
	if (deadline == 0)
		return ETIMEDOUT;
	if (root_mode == 1 && deadline * 1000U >= root_arrive_us) {
		fake_clock_advance_us(root_arrive_us - fake_clock_us());
		return 0;
	}
	if (deadline * 1000U > fake_clock_us())
		fake_clock_advance_us(deadline * 1000U - fake_clock_us());
	return ETIMEDOUT;
}

void
fake_firmware_add(
	const char *path,
	const void *data,
	size_t size)
{
	struct fake_file *file;

	if (file_count == FILES_MAX) {
		fake_fail(__FILE__, __LINE__, "too many firmware files");
		return;
	}
	file = &files[file_count++];
	snprintf(file->path, sizeof(file->path), "%s", path);
	file->data = data;
	file->size = size;
}

void
fake_firmware_clear(void)
{
	memset(files, 0, sizeof(files));
	file_count = 0;
}

int
kern_firmware_file_open(
	const char *path,
	unsigned flags,
	struct kern_firmware_file **result,
	uint64_t *size)
{
	unsigned index;
	struct kern_firmware_file *handle;

	(void)flags;
	if (path == NULL || result == NULL || size == NULL)
		return EINVAL;
	for (index = 0; index < file_count; index++) {
		if (strcmp(files[index].path, path) != 0)
			continue;
		handle = kern_calloc(1, sizeof(*handle));
		if (handle == NULL)
			return ENOMEM;
		handle->file = &files[index];
		*result = handle;
		*size = files[index].size;
		return 0;
	}
	return ENOENT;
}

ssize_t
kern_firmware_file_pread(
	struct kern_firmware_file *file,
	void *buffer,
	size_t length,
	uint64_t offset)
{
	size_t count;

	if (file == NULL || buffer == NULL)
		return -EINVAL;
	if (offset >= file->file->size || length == 0)
		return 0;
	count = file->file->size - (size_t)offset;
	if (count > length)
		count = length;
	memcpy(buffer, (const char *)file->file->data + offset, count);
	return (ssize_t)count;
}

void
kern_firmware_file_close(
	struct kern_firmware_file *file)
{
	kern_free(file);
}
