/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the network worker's empty-transition wakeups and input
 * packet accounting in core.c.
 *
 * Runs two producer pthreads calling net_input_enqueue() and one consumer
 * pthread running network_worker() with pthread-backed spinlock,
 * sched_wakeup(), and sched_sleep_locked() stubs under ThreadSanitizer.
 */

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PRODUCER_COUNT 2U
#define BURST_PACKETS_PER_PRODUCER 499900ULL
#define TRICKLE_PACKETS_PER_PRODUCER 100ULL
#define PACKETS_PER_PRODUCER \
	(BURST_PACKETS_PER_PRODUCER + TRICKLE_PACKETS_PER_PRODUCER)
#define TOTAL_PACKETS (PRODUCER_COUNT * PACKETS_PER_PRODUCER)
#define DRAIN_TIMEOUT_SECONDS 15

/* Generous scratch buffer covering struct packet_buf and struct net_device. */
#define FAKE_PACKET_BYTES 1024U
#define FAKE_DEVICE_BYTES 4096U

struct net_device;
struct packet_buf;
struct spinlock;
struct thread;

struct net_stats {
	uint64_t input_packets;
	uint64_t input_dropped;
	uint64_t input_errors;
};

struct net_route {
	struct net_device *device;
};

struct thread {
	void (*entry)(void *);
	void *argument;
	pthread_t pthread;
};

int net_init(void);
int net_input_enqueue(struct net_device *device, struct packet_buf *packet);
void net_get_stats(struct net_stats *stats);

static pthread_mutex_t input_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct spinlock *input_lock_ptr;

static pthread_mutex_t sched_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sched_cond = PTHREAD_COND_INITIALIZER;
static int worker_sleeping;
static int worker_stop;

static atomic_uint_fast64_t delivered_packets;
static atomic_uint_fast64_t wakeup_calls;
static atomic_uint_fast64_t sleep_calls;
static atomic_uint_fast64_t dropped_retries;

static struct thread worker_thread_storage;

/* Sleeps for the requested number of microseconds. */
static void
pause_us(
	unsigned microseconds)
{
	struct timespec req;

	req.tv_sec = 0;
	req.tv_nsec = (long)microseconds * 1000L;
	nanosleep(&req, NULL);
}

/* Allocates a fake packet buffer for the enqueue path. */
static struct packet_buf *
alloc_fake_packet(
	void)
{
	struct packet_buf *packet;

	packet = calloc(1U, FAKE_PACKET_BYTES);
	if (packet == NULL)
		abort();
	return packet;
}

/* Initializes the single core input spinlock wrapper. */
void
spin_init(
	struct spinlock *lock,
	int rank,
	const char *name)
{
	(void)rank;
	(void)name;
	input_lock_ptr = lock;
}

/* Acquires the pthread mutex backing core's input_lock. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	if (lock != input_lock_ptr)
		abort();
	if (pthread_mutex_lock(&input_mutex) != 0)
		abort();
	return 0UL;
}

/* Releases the pthread mutex backing core's input_lock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)flags;
	if (lock != input_lock_ptr)
		abort();
	if (pthread_mutex_unlock(&input_mutex) != 0)
		abort();
}

/* Runs the worker thread entry function inside a pthread. */
static void *
worker_pthread_trampoline(
	void *argument)
{
	struct thread *thread;

	thread = (struct thread *)argument;
	thread->entry(thread->argument);
	return NULL;
}

/* Records the network worker entry point without starting it yet. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	(void)priority;
	worker_thread_storage.entry = entry;
	worker_thread_storage.argument = argument;
	*result = &worker_thread_storage;
	return 0;
}

/* Starts the worker pthread. */
void
thread_start(
	struct thread *thread)
{
	if (pthread_create(&thread->pthread, NULL, worker_pthread_trampoline,
	    thread) != 0)
		abort();
}

/* Wakes the sleeping consumer thread and counts wakeup calls. */
void
sched_wakeup(
	struct thread *thread)
{
	(void)thread;
	atomic_fetch_add_explicit(&wakeup_calls, 1ULL, memory_order_relaxed);
	if (pthread_mutex_lock(&sched_mutex) != 0)
		abort();
	if (worker_sleeping) {
		worker_sleeping = 0;
		pthread_cond_signal(&sched_cond);
	}
	if (pthread_mutex_unlock(&sched_mutex) != 0)
		abort();
}

/*
 * Atomically marks the worker sleeping while holding condition_lock,
 * drops condition_lock, waits for sched_wakeup(), and reacquires
 * condition_lock before returning.
 */
void
sched_sleep_locked(
	uint64_t timeout_tick,
	struct spinlock *condition_lock)
{
	(void)timeout_tick;
	if (condition_lock != input_lock_ptr)
		abort();

	atomic_fetch_add_explicit(&sleep_calls, 1ULL, memory_order_relaxed);
	if (pthread_mutex_lock(&sched_mutex) != 0)
		abort();
	if (!worker_stop) {
		worker_sleeping = 1;
		spin_unlock_irqrestore(condition_lock, 0UL);
		while (worker_sleeping && !worker_stop)
			pthread_cond_wait(&sched_cond, &sched_mutex);
		worker_sleeping = 0;
	} else {
		spin_unlock_irqrestore(condition_lock, 0UL);
	}
	if (pthread_mutex_unlock(&sched_mutex) != 0)
		abort();

	(void)spin_lock_irqsave(condition_lock);
}

/* Yields the current pthread when a full work budget was spent. */
void
kern_sched_yield(
	void)
{
	(void)sched_yield();
}

/* Handles one dequeued packet on the consumer thread and frees it. */
int
ethernet_input(
	struct packet_buf *packet)
{
	free(packet);
	atomic_fetch_add_explicit(&delivered_packets, 1ULL,
	    memory_order_relaxed);
	return 0;
}

/* Frees a dropped packet buffer. */
void
packet_buf_free(
	struct packet_buf *packet)
{
	free(packet);
}

/* Exits the worker pthread cleanly once the test asks it to stop. */
void
tcp_timer_run(
	void)
{
	int stop;

	if (pthread_mutex_lock(&sched_mutex) != 0)
		abort();
	stop = worker_stop;
	if (pthread_mutex_unlock(&sched_mutex) != 0)
		abort();

	if (stop)
		pthread_exit(NULL);
}

/* Stubs required by core.c for linking. */
void packet_buf_pool_init(void) {}
void reassembly_init(void) {}
void reassembly_timer_run(uint64_t now_ms) { (void)now_ms; }
uint64_t reassembly_deadline(void) { return 0ULL; }
void net_device_registry_init(void) {}
struct net_device *net_device_alloc(void) { return calloc(1U, FAKE_DEVICE_BYTES); }
void net_device_destroy(struct net_device *d) { free(d); }
int net_device_create(struct net_device *d) { (void)d; return 0; }
void net_device_set_carrier(struct net_device *d, int up) { (void)d; (void)up; }
int net_device_open(struct net_device *d) { (void)d; return 0; }
int net_device_poll_wanted(void) { return 0; }
struct net_device *net_device_at_ref(unsigned index) { (void)index; return NULL; }
unsigned net_device_poll(struct net_device *d, unsigned budget) { (void)d; (void)budget; return 0U; }
void net_device_release(struct net_device *d) { (void)d; }
int net_device_poll_pending(struct net_device *d) { (void)d; return 0; }
int net_device_shutdown_all(void) { return 0; }
void net_device_receive(struct net_device *d, struct packet_buf *p) { (void)d; free(p); }
void packet_buf_flags_clear(struct packet_buf *p, uint32_t f) { (void)p; (void)f; }
void socket_core_init(void) {}
void ethernet_init(void) {}
void route_init(void) {}
int packet_socket_init(void) { return 0; }
int unix_socket_init(void) { return 0; }
int inet_socket_init(void) { return 0; }
int arp_init(void) { return 0; }
int ipv4_init(void) { return 0; }
int icmp_init(void) { return 0; }
int ipv6_init(void) { return 0; }
void ipv6_timer_run(void) {}
uint64_t ipv6_timer_next_deadline(void) { return 0ULL; }
int udp_init(void) { return 0; }
int tcp_init(void) { return 0; }
int tcp_timer_pass_wanted(void) { return 0; }
void tcp_ack_flush(void) {}
uint64_t tcp_timer_next_deadline(void) { return 0ULL; }
uint64_t clock_ticks(void) { return 1000ULL; }
uint64_t kern_ticks_to_ms(uint64_t ticks) { return ticks; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
void *kern_memset(void *to, int value, size_t len) { return memset(to, value, len); }
void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *ptr) { free(ptr); }
char *kern_strcpy(char *to, const char *from) { return strcpy(to, from); }
void kern_logf(const char *format, ...) { (void)format; }

/* Sends one packet, retrying if the input queue is temporarily full. */
static void
enqueue_with_retry(
	void)
{
	struct packet_buf *packet;
	int error;

	for (;;) {
		packet = alloc_fake_packet();
		error = net_input_enqueue(NULL, packet);
		if (error == 0)
			return;
		atomic_fetch_add_explicit(&dropped_retries, 1ULL,
		    memory_order_relaxed);
		pause_us(50U);
	}
}

/* Producer thread: sends a fast burst followed by spaced single packets. */
static void *
producer_main(
	void *argument)
{
	uint64_t index;

	(void)argument;

	/* Burst phase: drives batched queue additions while the worker runs. */
	for (index = 0ULL; index < BURST_PACKETS_PER_PRODUCER; index++)
		enqueue_with_retry();

	/* Trickle phase: allows the worker to drain and sleep between packets. */
	for (index = 0ULL; index < TRICKLE_PACKETS_PER_PRODUCER; index++) {
		pause_us(200U);
		enqueue_with_retry();
	}

	return NULL;
}

int
main(
	void)
{
	pthread_t producers[PRODUCER_COUNT];
	struct net_stats stats;
	struct timespec start;
	struct timespec now;
	uint64_t delivered;
	uint64_t wakeups;
	uint64_t sleeps;
	uint64_t dropped;
	unsigned index;
	int error;

	error = net_init();
	if (error != 0) {
		printf("net-worker-wake: FAIL (net_init=%d)\n", error);
		return 1;
	}

	for (index = 0U; index < PRODUCER_COUNT; index++) {
		if (pthread_create(&producers[index], NULL, producer_main,
		    NULL) != 0)
			abort();
	}

	for (index = 0U; index < PRODUCER_COUNT; index++) {
		if (pthread_join(producers[index], NULL) != 0)
			abort();
	}

	/* Waits for the consumer to drain every queued packet. */
	clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		delivered = atomic_load_explicit(&delivered_packets,
		    memory_order_relaxed);
		if (delivered == TOTAL_PACKETS)
			break;
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - start.tv_sec >= DRAIN_TIMEOUT_SECONDS) {
			printf("net-worker-wake: FAIL (stuck: delivered=%llu expected=%llu)\n",
			    (unsigned long long)delivered,
			    (unsigned long long)TOTAL_PACKETS);
			return 1;
		}
		pause_us(1000U);
	}

	/* Stops the consumer thread and verifies all invariants. */
	if (pthread_mutex_lock(&sched_mutex) != 0)
		abort();
	worker_stop = 1;
	pthread_cond_signal(&sched_cond);
	if (pthread_mutex_unlock(&sched_mutex) != 0)
		abort();

	if (pthread_join(worker_thread_storage.pthread, NULL) != 0)
		abort();

	net_get_stats(&stats);
	wakeups = atomic_load_explicit(&wakeup_calls, memory_order_relaxed);
	sleeps = atomic_load_explicit(&sleep_calls, memory_order_relaxed);
	dropped = atomic_load_explicit(&dropped_retries, memory_order_relaxed);

	if (delivered != TOTAL_PACKETS) {
		printf("net-worker-wake: FAIL (delivered=%llu != %llu)\n",
		    (unsigned long long)delivered,
		    (unsigned long long)TOTAL_PACKETS);
		return 1;
	}
	if (stats.input_packets != TOTAL_PACKETS) {
		printf("net-worker-wake: FAIL (input_packets=%llu != %llu)\n",
		    (unsigned long long)stats.input_packets,
		    (unsigned long long)TOTAL_PACKETS);
		return 1;
	}
	if (stats.input_dropped != dropped) {
		printf("net-worker-wake: FAIL (input_dropped=%llu != %llu)\n",
		    (unsigned long long)stats.input_dropped,
		    (unsigned long long)dropped);
		return 1;
	}
	if (stats.input_errors != 0ULL) {
		printf("net-worker-wake: FAIL (input_errors=%llu)\n",
		    (unsigned long long)stats.input_errors);
		return 1;
	}
	if (wakeups >= TOTAL_PACKETS) {
		printf("net-worker-wake: FAIL (wakeups=%llu >= packets=%llu)\n",
		    (unsigned long long)wakeups,
		    (unsigned long long)TOTAL_PACKETS);
		return 1;
	}

	printf("net-worker-wake: PASS (packets=%llu wakeups=%llu sleeps=%llu dropped=%llu)\n",
	    (unsigned long long)delivered,
	    (unsigned long long)wakeups,
	    (unsigned long long)sleeps,
	    (unsigned long long)dropped);
	return 0;
}
