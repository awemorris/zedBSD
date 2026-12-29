/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of tcp_keepalive_changed() in tcp.c and SO_KEEPALIVE handling in
 * socket.c.
 *
 * Verifies that toggling SO_KEEPALIVE via socket_setsockopt_common() arms or
 * disarms tcp->keepalive_deadline on an established TCP socket, updates
 * tcp_timer_next_deadline(), and wakes the network worker via
 * net_worker_wakeup() after releasing socket->lock (matching
 * tcp_keepalive_set()).
 */

#include "kern/net/inet-socket.h"
#include "kern/net/packet-buf.h"
#include "kern/net/socket.h"
#include "kern/net/tcp-socket.h"
#include "kern/poll.h"
#include "kern/thread.h"
#include "kern/waitq.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

extern int printf(const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void free(void *memory);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memmove(void *destination, const void *source, size_t count);
extern void *memset(void *destination, int value, size_t count);

#define UNUSED_PARAMETER(parameter) ((void)(parameter))

uint64_t tcp_timer_next_deadline(void);

static uint64_t fake_ticks = 1000U;
static struct socket *tracked_socket;
static size_t total_lock_depth;
static size_t socket_lock_depth;
static size_t wakeup_calls;
static size_t wakeup_while_locked;
static int failures;

/* Records one failed test check. */
static void
check(
	int passed,
	const char *what,
	uint64_t first,
	uint64_t second)
{
	if (passed)
		return;
	failures++;
	printf("FAIL: %s (%llu, %llu)\n", what,
	    (unsigned long long)first, (unsigned long long)second);
}

/* Allocates zeroed memory for kernel objects. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Allocates memory for kernel objects. */
void *
kern_malloc(
	size_t size)
{
	return calloc(1U, size);
}

/* Frees kernel allocations. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* Copies bytes for socket option handling. */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	return memcpy(destination, source, count);
}

/* Moves memory for the kernel stand-in. */
void *
kern_memmove(
	void *destination,
	const void *source,
	size_t count)
{
	return memmove(destination, source, count);
}

/* Fills memory for the kernel stand-in. */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

/* Converts milliseconds to ticks (1 ms = 1 tick in this test). */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Returns the controllable tick clock. */
uint64_t
sched_ticks(
	void)
{
	return fake_ticks;
}

/* Initializes a spinlock. */
void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	UNUSED_PARAMETER(rank);
	UNUSED_PARAMETER(name);
	memset(lock, 0, sizeof(*lock));
}

/* Acquires a spinlock and tracks total and tracked-socket lock depth. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	total_lock_depth++;
	if (tracked_socket != NULL && lock == &tracked_socket->lock)
		socket_lock_depth++;
	return 0UL;
}

/* Releases a spinlock and updates lock depth tracking. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	UNUSED_PARAMETER(flags);
	if (tracked_socket != NULL && lock == &tracked_socket->lock) {
		check(socket_lock_depth > 0U, "socket lock underflow",
		    socket_lock_depth, 0U);
		if (socket_lock_depth > 0U)
			socket_lock_depth--;
	}
	check(total_lock_depth > 0U, "total lock underflow",
	    total_lock_depth, 0U);
	if (total_lock_depth > 0U)
		total_lock_depth--;
}

/* Initializes a mutex. */
int
mutex_init(
	struct mutex *lock,
	unsigned rank,
	const char *name)
{
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(rank);
	UNUSED_PARAMETER(name);
	return 0;
}

/* Initializes a wait queue. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	UNUSED_PARAMETER(name);
	memset(queue, 0, sizeof(*queue));
}

/* Wakes all waiters on a wait queue. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
}

/* Initializes an inet socket's generic socket object. */
void
inet_socket_object_init(
	struct inet_socket *inet,
	int type,
	int protocol,
	const struct socket_ops *ops)
{
	socket_init_object(&inet->socket, AF_INET, type, protocol, ops);
}

/* Stubs network worker wakeup and asserts no spinlock is held across it. */
void
net_worker_wakeup(
	void)
{
	wakeup_calls++;
	if (total_lock_depth != 0U || socket_lock_depth != 0U)
		wakeup_while_locked++;
}

/* Opens a TCP socket via tcp_socket_create(). */
static struct socket *
open_tcp_socket(
	enum tcp_state state)
{
	struct socket *socket;
	struct tcp_socket *tcp;
	int error;

	socket = NULL;
	error = tcp_socket_create(0, &socket);
	check(error == 0 && socket != NULL, "tcp_socket_create",
	    (uint64_t)error, 0U);
	if (socket == NULL)
		return NULL;
	tcp = (struct tcp_socket *)socket;
	tcp->state = state;
	return socket;
}

/* Verifies SO_KEEPALIVE arm/disarm and TCP_KEEPIDLE parity. */
int
main(
	void)
{
	struct socket *established;
	struct socket *closed;
	struct tcp_socket *tcp;
	uint64_t expected_deadline;
	int one = 1;
	int zero = 0;
	int idle_seconds = 15;
	int error;

	established = open_tcp_socket(TCP_ESTABLISHED);
	closed = open_tcp_socket(TCP_CLOSED);
	if (established == NULL || closed == NULL)
		return 1;

	tcp = (struct tcp_socket *)established;
	tracked_socket = established;

	/* Enabling SO_KEEPALIVE on an established socket arms the timer and wakes the worker unlocked. */
	wakeup_calls = 0U;
	wakeup_while_locked = 0U;
	fake_ticks = 1000U;
	error = socket_setsockopt_common(established, SOL_SOCKET, SO_KEEPALIVE,
	    &one, sizeof(one));
	expected_deadline = fake_ticks + tcp->keepalive_idle;
	check(error == 0, "SO_KEEPALIVE enable", (uint64_t)error, 0U);
	check(established->keepalive == 1U, "keepalive flag set",
	    established->keepalive, 1U);
	check(tcp->keepalive_deadline == expected_deadline,
	    "keepalive_deadline armed", tcp->keepalive_deadline,
	    expected_deadline);
	check(tcp_timer_next_deadline() == expected_deadline,
	    "next deadline reflects armed keepalive",
	    tcp_timer_next_deadline(), expected_deadline);
	check(wakeup_calls == 1U, "SO_KEEPALIVE enable wakes worker",
	    wakeup_calls, 1U);
	check(wakeup_while_locked == 0U, "SO_KEEPALIVE enable wakeup unlocked",
	    wakeup_while_locked, 0U);

	/* Disabling SO_KEEPALIVE disarms the deadline and wakes the worker unlocked. */
	wakeup_calls = 0U;
	wakeup_while_locked = 0U;
	fake_ticks = 2000U;
	error = socket_setsockopt_common(established, SOL_SOCKET, SO_KEEPALIVE,
	    &zero, sizeof(zero));
	check(error == 0, "SO_KEEPALIVE disable", (uint64_t)error, 0U);
	check(established->keepalive == 0U, "keepalive flag cleared",
	    established->keepalive, 0U);
	check(tcp->keepalive_deadline == 0U, "keepalive_deadline disarmed",
	    tcp->keepalive_deadline, 0U);
	check(tcp_timer_next_deadline() == 0U,
	    "next deadline cleared after disable",
	    tcp_timer_next_deadline(), 0U);
	check(wakeup_calls == 1U, "SO_KEEPALIVE disable wakes worker",
	    wakeup_calls, 1U);
	check(wakeup_while_locked == 0U, "SO_KEEPALIVE disable wakeup unlocked",
	    wakeup_while_locked, 0U);

	/* Re-arming SO_KEEPALIVE then updating TCP_KEEPIDLE wakes the worker the same way. */
	wakeup_calls = 0U;
	wakeup_while_locked = 0U;
	fake_ticks = 3000U;
	error = socket_setsockopt_common(established, SOL_SOCKET, SO_KEEPALIVE,
	    &one, sizeof(one));
	check(error == 0, "SO_KEEPALIVE re-enable", (uint64_t)error, 0U);
	check(wakeup_calls == 1U && wakeup_while_locked == 0U,
	    "SO_KEEPALIVE re-enable wake", wakeup_calls, wakeup_while_locked);

	wakeup_calls = 0U;
	wakeup_while_locked = 0U;
	fake_ticks = 4000U;
	error = established->ops->setsockopt(established, IPPROTO_TCP,
	    TCP_KEEPIDLE, &idle_seconds, sizeof(idle_seconds));
	expected_deadline = fake_ticks + (uint64_t)idle_seconds * 1000U;
	check(error == 0, "TCP_KEEPIDLE set", (uint64_t)error, 0U);
	check(tcp->keepalive_deadline == expected_deadline,
	    "TCP_KEEPIDLE deadline updated", tcp->keepalive_deadline,
	    expected_deadline);
	check(tcp_timer_next_deadline() == expected_deadline,
	    "next deadline matches TCP_KEEPIDLE",
	    tcp_timer_next_deadline(), expected_deadline);
	check(wakeup_calls == 1U && wakeup_while_locked == 0U,
	    "TCP_KEEPIDLE wake unlocked", wakeup_calls, wakeup_while_locked);

	/* Disarm established socket so only the closed socket remains. */
	error = socket_setsockopt_common(established, SOL_SOCKET, SO_KEEPALIVE,
	    &zero, sizeof(zero));
	check(error == 0, "SO_KEEPALIVE disarm cleanup", (uint64_t)error, 0U);

	/* Toggling SO_KEEPALIVE on a closed socket keeps deadline 0 and still wakes unlocked. */
	tracked_socket = closed;
	wakeup_calls = 0U;
	wakeup_while_locked = 0U;
	fake_ticks = 5000U;
	error = socket_setsockopt_common(closed, SOL_SOCKET, SO_KEEPALIVE,
	    &one, sizeof(one));
	check(error == 0, "SO_KEEPALIVE closed", (uint64_t)error, 0U);
	check(((struct tcp_socket *)closed)->keepalive_deadline == 0U,
	    "closed keepalive_deadline stays 0",
	    ((struct tcp_socket *)closed)->keepalive_deadline, 0U);
	check(tcp_timer_next_deadline() == 0U,
	    "next deadline stays 0 for closed socket",
	    tcp_timer_next_deadline(), 0U);
	check(wakeup_calls == 1U && wakeup_while_locked == 0U,
	    "closed SO_KEEPALIVE wake unlocked", wakeup_calls,
	    wakeup_while_locked);

	check(total_lock_depth == 0U && socket_lock_depth == 0U,
	    "no locks left held", total_lock_depth, socket_lock_depth);

	if (failures != 0) {
		printf("tcp-keepalive-wake: FAIL (%d checks)\n", failures);
		return 1;
	}

	printf("tcp-keepalive-wake: PASS\n");
	return 0;
}
