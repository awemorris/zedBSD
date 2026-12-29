/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of direct TCP receives into user pages (tcp_recv_user) and
 * the split stream queue helpers (socket_wait_stream, socket_take_stream,
 * socket_return_stream).
 *
 * The kernel's socket.c and tcp.c are linked as they are, while uaccess,
 * allocator, lock, waitq, and packet helpers are instrumented stand-ins so
 * the test counts pin length, pin calls, copyout calls, socket->lock holds,
 * and kern_malloc allocations directly.
 */

#include "kern/net/inet-socket.h"
#include "kern/net/packet-buf.h"
#include "kern/net/socket.h"
#include "kern/net/tcp-socket.h"
#include "kern/poll.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/waitq.h"
#include <kern/kcrt.h>

#include <hal/hal.h>
#include <uapi/errno.h>

extern int printf(const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void *malloc(size_t size);
extern void free(void *memory);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memmove(void *destination, const void *source, size_t count);
extern void *memset(void *destination, int value, size_t count);

#define UNUSED_PARAMETER(parameter) ((void)(parameter))

#define SEGMENT_FULL 1448U
#define SYSCALL_BUFFER_MAX (64U * 1024U)
#define RANDOM_ROUNDS 10000U
#define TEST_USER_BASE 0x10000000UL
#define TEST_USER_SIZE (256U * 1024U)

/* Measured resource counts for one simulated receive call. */
struct call_metrics {
	size_t pin_calls;
	size_t pin_bytes;
	size_t unpin_calls;
	size_t range_checks;
	size_t copyout_calls;
	size_t copyin_calls;
	size_t malloc_calls;
	size_t memcpy_calls;
	size_t socket_locks;
	size_t active_pins;
};

/* Fake user buffer backing the simulated user address range. */
static uint8_t user_backing[TEST_USER_SIZE];
static uintptr_t user_mapped_end = TEST_USER_BASE + TEST_USER_SIZE;
static struct thread dummy_thread;

/* Live instrumentation counters and fault-injection controls. */
static struct call_metrics metrics;
static int packets_live;
static int pin_error_next;
static int copyout_fail_at;
static int copyout_error_value;
static int copyout_seen;
static int waitq_sleep_error;
static struct socket *pin_race_socket;
static int pin_race_remaining;
static int sleep_enqueue_once;
static struct socket *sleep_enqueue_socket;
static size_t sleep_enqueue_pos;
static size_t sleep_enqueue_len;

/* Random generator state and failure count. */
static uint32_t random_state = 2463534242U;
static int failures;

static void check(int passed, const char *what, size_t first, size_t second);
static void metrics_reset(void);
static uint32_t random_below(uint32_t limit);
static uint8_t stream_byte(size_t position);
static struct packet_buf *make_packet(size_t position, size_t length, int jumbo);
static struct socket *open_tcp_socket(void);
static void close_tcp_socket(struct socket *socket);
static void enqueue_stream_bytes(struct socket *socket, size_t position, size_t length, int jumbo);
static void enqueue_eof(struct socket *socket);
static ssize_t call_direct_syscall(struct socket *socket, uintptr_t address, size_t length, int flags);
static ssize_t call_old_syscall(struct socket *socket, uintptr_t address, size_t length, int flags);
static void verify_user_bytes(size_t offset, size_t start_pos, size_t length, const char *tag);
static void test_two_packets_vs_old(void);
static void test_forty_four_packets(void);
static void test_partial_and_jumbo(void);
static void test_eof_marker(void);
static void test_pin_faults(void);
static void test_copyout_fault(void);
static void test_empty_and_errors(void);
static void test_concurrent_drain_during_pin(void);
static void test_random_mixed(void);

/*
 * Runs every direct TCP receive test case.
 */
int
main(
	void)
{
	test_two_packets_vs_old();
	test_forty_four_packets();
	test_partial_and_jumbo();
	test_eof_marker();
	test_pin_faults();
	test_copyout_fault();
	test_empty_and_errors();
	test_concurrent_drain_during_pin();
	test_random_mixed();

	check(packets_live == 0, "packets leaked", (size_t)packets_live, 0);
	check(metrics.active_pins == 0, "pins leaked", metrics.active_pins, 0);

	if (failures != 0) {
		printf("tcp-receive-direct: FAIL (%d checks)\n", failures);
		return 1;
	}

	/* Succeeded: every scenario matched expectations. */
	printf("tcp-receive-direct: PASS\n");
	return 0;
}

/* Counts and executes kern_malloc for test allocations. */
void *
kern_malloc(
	size_t size)
{
	metrics.malloc_calls++;
	return malloc(size);
}

/* Counts and executes kern_calloc. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Releases memory allocated by kern_malloc or kern_calloc. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* Counts and copies memory in the kernel stand-in. */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	metrics.memcpy_calls++;
	return memcpy(destination, source, count);
}

/* Moves memory in the kernel stand-in. */
void *
kern_memmove(
	void *destination,
	const void *source,
	size_t count)
{
	return memmove(destination, source, count);
}

/* Fills memory in the kernel stand-in. */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	return memset(destination, value, count);
}

/* Converts milliseconds to ticks. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Reports the current tick count for timeout tests. */
uint64_t
sched_ticks(
	void)
{
	return 100U;
}

/* Reports a non-NULL current thread so blocking waits reach waitq_sleep. */
struct thread *
thread_current(
	void)
{
	return &dummy_thread;
}

/* Computes a wait deadline from relative ticks. */
int
syscall_restart_deadline_after(
	uint64_t ticks,
	uint64_t *deadline)
{
	*deadline = sched_ticks() + ticks;
	return 0;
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

/* Acquires a spinlock, counting acquisitions on socket locks. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	UNUSED_PARAMETER(lock);
	metrics.socket_locks++;
	return 0;
}

/* Releases a spinlock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(flags);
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

/* Acquires a mutex. */
void
mutex_lock(
	struct mutex *lock)
{
	UNUSED_PARAMETER(lock);
}

/* Releases a mutex. */
void
mutex_unlock(
	struct mutex *lock)
{
	UNUSED_PARAMETER(lock);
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

/* Samples a wait queue sequence. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
	return 1U;
}

/* Simulates waitq_sleep, either failing as configured or delivering a queued packet. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t sequence,
	uint64_t deadline,
	unsigned flags)
{
	UNUSED_PARAMETER(queue);
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(sequence);
	UNUSED_PARAMETER(deadline);
	UNUSED_PARAMETER(flags);

	if (sleep_enqueue_once != 0 && sleep_enqueue_socket != NULL) {
		sleep_enqueue_once = 0;
		enqueue_stream_bytes(sleep_enqueue_socket, sleep_enqueue_pos, sleep_enqueue_len, 0);
		return 0;
	}

	if (waitq_sleep_error != 0)
		return waitq_sleep_error;

	return ETIMEDOUT;
}

/* Wakes one waiter. */
void
waitq_wake_one(
	struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
}

/* Wakes all waiters. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
}

/* Notifies pollers. */
void
poll_notify_object(
	const void *object)
{
	UNUSED_PARAMETER(object);
}

/* Reports that test sockets use IPv4. */
int
inet_socket_speaks_ipv6(
	const struct inet_socket *inet)
{
	UNUSED_PARAMETER(inet);
	return 0;
}

/* Initializes an inet socket's generic socket fields. */
void
inet_socket_object_init(
	struct inet_socket *inet,
	int type,
	int protocol,
	const struct socket_ops *ops)
{
	socket_init_object(&inet->socket, AF_INET, type, protocol, ops);
}

/* Advances a packet buffer's start pointer. */
void *
packet_buf_pull(
	struct packet_buf *packet,
	size_t length)
{
	if (length > packet->length)
		return NULL;
	packet->data += length;
	packet->length -= length;
	return packet->data;
}

/* Releases a packet buffer when its last reference drops. */
void
packet_buf_free(
	struct packet_buf *packet)
{
	if (packet == NULL)
		return;
	packet->refcount.value--;
	if (packet->refcount.value != 0)
		return;
	free(packet->storage);
	free(packet);
	packets_live--;
}

/* Checks the simulated user address range. */
int
user_range_check(
	uintptr_t address,
	size_t size,
	uint32_t prot)
{
	UNUSED_PARAMETER(prot);
	metrics.range_checks++;
	if (address < TEST_USER_BASE ||
	    size > user_mapped_end - TEST_USER_BASE ||
	    address > user_mapped_end - size)
		return EFAULT;
	return 0;
}

/* Pins a simulated user range, recording pin count and bytes, and optionally simulating a race or fault. */
int
uaccess_pin(
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct uaccess_pin *pin)
{
	struct packet_buf *stolen;
	struct packet_buf *next;
	int partial;
	int error;

	metrics.pin_calls++;
	metrics.pin_bytes += size;

	if (pin_error_next != 0) {
		error = pin_error_next;
		pin_error_next = 0;
		return error;
	}

	if (address < TEST_USER_BASE ||
	    size > user_mapped_end - TEST_USER_BASE ||
	    address > user_mapped_end - size)
		return EFAULT;

	if (pin_race_remaining > 0 && pin_race_socket != NULL) {
		pin_race_remaining--;
		stolen = socket_take_stream(pin_race_socket, (size_t)-1, &partial);
		while (stolen != NULL) {
			next = stolen->next;
			stolen->next = NULL;
			packet_buf_free(stolen);
			stolen = next;
		}
	}

	memset(pin, 0, sizeof(*pin));
	pin->address = address;
	pin->size = size;
	pin->prot = prot;
	pin->active = 1;
	metrics.active_pins++;
	return 0;
}

/* Unpins a simulated user range. */
void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	if (pin == NULL || pin->active == 0)
		return;
	pin->active = 0;
	metrics.active_pins--;
	metrics.unpin_calls++;
}

/* Copies bytes into the simulated pinned user range, counting calls and honoring fault injection. */
int
copyout_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	const void *source,
	size_t size)
{
	size_t base_offset;

	metrics.copyout_calls++;
	copyout_seen++;
	if (copyout_fail_at > 0 && copyout_seen == copyout_fail_at) {
		copyout_fail_at = 0;
		return copyout_error_value;
	}

	if (pin == NULL || pin->active == 0)
		return EINVAL;
	if (offset > pin->size || size > pin->size - offset)
		return EFAULT;
	if (size == 0)
		return 0;

	base_offset = (size_t)(pin->address - TEST_USER_BASE) + offset;
	memcpy(user_backing + base_offset, source, size);
	return 0;
}

/* Copies bytes out of a simulated pinned user range. */
int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	size_t base_offset;

	metrics.copyin_calls++;
	if (pin == NULL || pin->active == 0)
		return EINVAL;
	if (offset > pin->size || size > pin->size - offset)
		return EFAULT;
	if (size == 0)
		return 0;

	base_offset = (size_t)(pin->address - TEST_USER_BASE) + offset;
	memcpy(destination, user_backing + base_offset, size);
	return 0;
}

/* Records a failed assertion. */
static void
check(
	int passed,
	const char *what,
	size_t first,
	size_t second)
{
	if (passed)
		return;
	failures++;
	if (failures <= 16)
		printf("FAIL: %s (%lu, %lu)\n", what, (unsigned long)first, (unsigned long)second);
}

/* Clears all per-call counters and fault hooks. */
static void
metrics_reset(
	void)
{
	size_t active;

	active = metrics.active_pins;
	memset(&metrics, 0, sizeof(metrics));
	metrics.active_pins = active;
	copyout_seen = 0;
}

/* Generates a bounded pseudo-random integer. */
static uint32_t
random_below(
	uint32_t limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % limit;
}

/* Produces the deterministic byte expected at a stream offset. */
static uint8_t
stream_byte(
	size_t position)
{
	return (uint8_t)(position * 31U + (position >> 8) * 17U + (position >> 16));
}

/* Allocates one stream data packet populated from stream_byte(). */
static struct packet_buf *
make_packet(
	size_t position,
	size_t length,
	int jumbo)
{
	struct packet_buf *packet;
	size_t capacity;
	size_t index;

	capacity = jumbo ? PACKET_BUF_STORAGE_SIZE * 2U : PACKET_BUF_STORAGE_SIZE;
	packet = calloc(1, sizeof(*packet));
	packet->storage = malloc(capacity);
	packet->capacity = capacity;
	packet->data = packet->storage;
	packet->length = length;
	packet->refcount.value = 1;
	packets_live++;

	for (index = 0; index < length; index++)
		packet->data[index] = stream_byte(position + index);

	return packet;
}

/* Creates an established TCP socket whose initial receive window is already advertised. */
static struct socket *
open_tcp_socket(
	void)
{
	struct socket *socket;
	struct tcp_socket *tcp;
	int error;

	socket = NULL;
	error = tcp_socket_create(0, &socket);
	check(error == 0 && socket != NULL, "tcp_socket_create", (size_t)error, 0);
	tcp = (struct tcp_socket *)socket;
	tcp->state = TCP_ESTABLISHED;
	tcp->inet.inet_flags |= INET_SOCKET_CONNECTED;
	tcp->receive_mss = 1460U;
	tcp->receive_segment = 1460U;
	tcp->receive_next = 1000U;
	tcp->receive_edge = 1000U + (uint32_t)socket->receive_hiwat_bytes;
	tcp->receive_edge_set = 1U;
	return socket;
}

/* Frees a test TCP socket after draining any remaining queued packets. */
static void
close_tcp_socket(
	struct socket *socket)
{
	struct tcp_socket *tcp;
	struct packet_buf *packet;
	struct packet_buf *next;
	int partial;

	packet = socket_take_stream(socket, (size_t)-1, &partial);
	while (packet != NULL) {
		next = packet->next;
		packet->next = NULL;
		packet_buf_free(packet);
		packet = next;
	}
	tcp = (struct tcp_socket *)socket;
	free(tcp->send_queue);
	free(socket);
}

/* Enqueues a single packet with stream bytes directly at the tail of the socket queue. */
static void
enqueue_stream_bytes(
	struct socket *socket,
	size_t position,
	size_t length,
	int jumbo)
{
	struct packet_buf *packet;
	int error;

	packet = make_packet(position, length, jumbo);
	error = socket_enqueue_packet(socket, packet);
	check(error == 0, "socket_enqueue_packet", (size_t)error, length);
}

/* Enqueues an empty end-of-stream marker packet. */
static void
enqueue_eof(
	struct socket *socket)
{
	struct packet_buf *packet;
	int error;

	packet = make_packet(0, 0, 0);
	error = socket_enqueue_packet(socket, packet);
	check(error == 0, "socket_enqueue_packet EOF", (size_t)error, 0);
}

/* Simulates the new direct syscall entry (bounded range check + recv_user). */
static ssize_t
call_direct_syscall(
	struct socket *socket,
	uintptr_t address,
	size_t length,
	int flags)
{
	size_t capped;
	int error;

	if (length == 0)
		return 0;
	capped = length > SYSCALL_BUFFER_MAX ? SYSCALL_BUFFER_MAX : length;
	error = user_range_check(address, capped, HAL_SPACE_WRITE);
	if (error != 0)
		return -error;
	return socket->ops->recv_user(socket, address, capped, flags);
}

/* Simulates the old buffered syscall entry (full pin + kern_malloc + recvfrom + copyout). */
static ssize_t
call_old_syscall(
	struct socket *socket,
	uintptr_t address,
	size_t length,
	int flags)
{
	struct uaccess_pin pin;
	size_t capacity;
	void *buffer;
	ssize_t result;
	int error;

	if (length == 0)
		return 0;
	capacity = length > SYSCALL_BUFFER_MAX ? SYSCALL_BUFFER_MAX : length;
	error = uaccess_pin(address, capacity, HAL_SPACE_WRITE, &pin);
	if (error != 0)
		return -error;
	buffer = kern_malloc(capacity);
	if (buffer == NULL) {
		uaccess_unpin(&pin);
		return -ENOMEM;
	}
	result = socket->ops->recvfrom(socket, buffer, capacity, flags, NULL, NULL);
	if (result >= 0) {
		error = copyout_pinned(&pin, 0, buffer, (size_t)result);
		if (error != 0)
			result = -error;
	}
	kern_free(buffer);
	uaccess_unpin(&pin);
	return result;
}

/* Verifies that user_backing[offset..] matches stream_byte(start_pos..). */
static void
verify_user_bytes(
	size_t offset,
	size_t start_pos,
	size_t length,
	const char *tag)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (user_backing[offset + index] != stream_byte(start_pos + index)) {
			check(0, tag, start_pos + index, user_backing[offset + index]);
			return;
		}
	}
}

/* Case 1: Two 1448-byte packets with 64 KiB request: direct path vs old buffered path. */
static void
test_two_packets_vs_old(
	void)
{
	struct socket *direct_sock;
	struct socket *old_sock;
	ssize_t got;

	direct_sock = open_tcp_socket();
	enqueue_stream_bytes(direct_sock, 0, SEGMENT_FULL, 0);
	enqueue_stream_bytes(direct_sock, SEGMENT_FULL, SEGMENT_FULL, 0);

	metrics_reset();
	got = call_direct_syscall(direct_sock, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == (ssize_t)(2U * SEGMENT_FULL), "direct 2pkts bytes", (size_t)got, 2U * SEGMENT_FULL);
	check(metrics.pin_bytes == 2U * SEGMENT_FULL, "direct pin bytes", metrics.pin_bytes, 2U * SEGMENT_FULL);
	check(metrics.copyout_calls == 2U, "direct copyout calls", metrics.copyout_calls, 2U);
	check(metrics.malloc_calls == 0U, "direct malloc calls", metrics.malloc_calls, 0U);
	check(metrics.socket_locks <= 5U, "direct socket locks", metrics.socket_locks, 5U);
	printf("two-packets direct: pin_bytes=%lu pin_calls=%lu copyout=%lu malloc=%lu locks=%lu\n",
	    (unsigned long)metrics.pin_bytes, (unsigned long)metrics.pin_calls,
	    (unsigned long)metrics.copyout_calls, (unsigned long)metrics.malloc_calls,
	    (unsigned long)metrics.socket_locks);
	verify_user_bytes(0, 0, 2U * SEGMENT_FULL, "direct 2pkts content");

	/* Also verify >64 KiB read when bytes above 64 KiB are unmapped succeeds for first 64 KiB. */
	enqueue_stream_bytes(direct_sock, 2U * SEGMENT_FULL, SEGMENT_FULL, 0);
	user_mapped_end = TEST_USER_BASE + SYSCALL_BUFFER_MAX;
	metrics_reset();
	got = call_direct_syscall(direct_sock, TEST_USER_BASE, SYSCALL_BUFFER_MAX * 2U, 0);
	check(got == (ssize_t)SEGMENT_FULL, "direct >64KiB unmapped tail succeeds", (size_t)got, SEGMENT_FULL);
	user_mapped_end = TEST_USER_BASE + TEST_USER_SIZE;
	close_tcp_socket(direct_sock);

	/* Old buffered path on identical input must fail the efficiency criteria. */
	old_sock = open_tcp_socket();
	enqueue_stream_bytes(old_sock, 0, SEGMENT_FULL, 0);
	enqueue_stream_bytes(old_sock, SEGMENT_FULL, SEGMENT_FULL, 0);
	metrics_reset();
	got = call_old_syscall(old_sock, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == (ssize_t)(2U * SEGMENT_FULL), "old 2pkts bytes", (size_t)got, 2U * SEGMENT_FULL);
	check(metrics.pin_bytes == SYSCALL_BUFFER_MAX, "old pins full 64 KiB", metrics.pin_bytes, SYSCALL_BUFFER_MAX);
	check(metrics.malloc_calls == 1U, "old allocates bounce buffer", metrics.malloc_calls, 1U);
	check(metrics.memcpy_calls == 2U && metrics.copyout_calls == 1U, "old copies twice", metrics.memcpy_calls, metrics.copyout_calls);
	printf("two-packets old:    pin_bytes=%lu pin_calls=%lu memcpy=%lu copyout=%lu malloc=%lu locks=%lu\n",
	    (unsigned long)metrics.pin_bytes, (unsigned long)metrics.pin_calls,
	    (unsigned long)metrics.memcpy_calls, (unsigned long)metrics.copyout_calls,
	    (unsigned long)metrics.malloc_calls, (unsigned long)metrics.socket_locks);
	close_tcp_socket(old_sock);
}

/* Case 2: 44 packets totaling under 64 KiB are delivered in order in a single batch. */
static void
test_forty_four_packets(
	void)
{
	struct socket *socket;
	size_t index;
	size_t total;
	ssize_t got;

	socket = open_tcp_socket();
	total = 0;
	for (index = 0; index < 44U; index++) {
		enqueue_stream_bytes(socket, total, SEGMENT_FULL, 0);
		total += SEGMENT_FULL;
	}

	metrics_reset();
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == (ssize_t)total, "44 packets length", (size_t)got, total);
	check(metrics.pin_calls == 1U, "44 packets single pin", metrics.pin_calls, 1U);
	check(metrics.pin_bytes == total, "44 packets exact pin bytes", metrics.pin_bytes, total);
	check(metrics.socket_locks <= 5U, "44 packets lock count", metrics.socket_locks, 5U);
	check(socket->receive_packets == 0U && socket->receive_bytes == 0U, "44 packets drained", socket->receive_packets, socket->receive_bytes);
	verify_user_bytes(0, 0, total, "44 packets data");
	close_tcp_socket(socket);
}

/* Case 3: Partial packet read and jumbo counter preservation. */
static void
test_partial_and_jumbo(
	void)
{
	struct socket *socket;
	ssize_t got;

	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, SEGMENT_FULL, 0);

	metrics_reset();
	got = call_direct_syscall(socket, TEST_USER_BASE, 1000U, 0);
	check(got == 1000, "partial first read", (size_t)got, 1000U);
	check(socket->receive_packets == 1U, "partial remaining packets", socket->receive_packets, 1U);
	check(socket->receive_bytes == SEGMENT_FULL - 1000U, "partial remaining bytes", socket->receive_bytes, SEGMENT_FULL - 1000U);
	verify_user_bytes(0, 0, 1000U, "partial first bytes");

	got = call_direct_syscall(socket, TEST_USER_BASE + 1000U, 1000U, 0);
	check(got == (ssize_t)(SEGMENT_FULL - 1000U), "partial second read", (size_t)got, SEGMENT_FULL - 1000U);
	check(socket->receive_packets == 0U && socket->receive_bytes == 0U, "partial drained", socket->receive_packets, socket->receive_bytes);
	verify_user_bytes(1000U, 1000U, SEGMENT_FULL - 1000U, "partial second bytes");

	/* Jumbo packet partial read preserves receive_jumbo until fully consumed. */
	enqueue_stream_bytes(socket, 0, 3000U, 1);
	check(socket->receive_jumbo == 1U, "jumbo queued", socket->receive_jumbo, 1U);
	got = call_direct_syscall(socket, TEST_USER_BASE, 1000U, 0);
	check(got == 1000, "jumbo partial first", (size_t)got, 1000U);
	check(socket->receive_jumbo == 1U && socket->receive_bytes == 2000U, "jumbo kept on partial", socket->receive_jumbo, socket->receive_bytes);
	got = call_direct_syscall(socket, TEST_USER_BASE + 1000U, 2000U, 0);
	check(got == 2000, "jumbo partial rest", (size_t)got, 2000U);
	check(socket->receive_jumbo == 0U && socket->receive_bytes == 0U, "jumbo cleared", socket->receive_jumbo, socket->receive_bytes);
	verify_user_bytes(0, 0, 3000U, "jumbo full stream");
	close_tcp_socket(socket);
}

/* Case 4: Data followed by EOF marker returns data, then 0, then 0. */
static void
test_eof_marker(
	void)
{
	struct socket *socket;
	struct tcp_socket *tcp;
	ssize_t got;

	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, SEGMENT_FULL, 0);
	enqueue_eof(socket);

	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == (ssize_t)SEGMENT_FULL, "eof data first", (size_t)got, SEGMENT_FULL);
	check(socket->receive_packets == 1U && socket->receive_bytes == 0U, "eof marker kept", socket->receive_packets, socket->receive_bytes);
	verify_user_bytes(0, 0, SEGMENT_FULL, "eof data bytes");

	tcp = (struct tcp_socket *)socket;
	tcp->state = TCP_CLOSE_WAIT;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == 0, "eof second returns 0", (size_t)got, 0);
	check(socket->receive_packets == 0U, "eof marker consumed", socket->receive_packets, 0);

	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == 0, "eof third returns 0", (size_t)got, 0);
	close_tcp_socket(socket);
}

/* Case 5: uaccess_pin EFAULT and ENOMEM leave queued packets intact. */
static void
test_pin_faults(
	void)
{
	struct socket *socket;
	ssize_t got;

	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, SEGMENT_FULL, 0);
	enqueue_stream_bytes(socket, SEGMENT_FULL, SEGMENT_FULL, 0);

	pin_error_next = EFAULT;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == -EFAULT, "pin EFAULT", (size_t)got, (size_t)(-EFAULT));
	check(socket->receive_packets == 2U && socket->receive_bytes == 2U * SEGMENT_FULL, "pin EFAULT keeps data", socket->receive_packets, socket->receive_bytes);

	pin_error_next = ENOMEM;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == -ENOMEM, "pin ENOMEM", (size_t)got, (size_t)(-ENOMEM));
	check(socket->receive_packets == 2U && socket->receive_bytes == 2U * SEGMENT_FULL, "pin ENOMEM keeps data", socket->receive_packets, socket->receive_bytes);

	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == (ssize_t)(2U * SEGMENT_FULL), "pin recovery reads all", (size_t)got, 2U * SEGMENT_FULL);
	verify_user_bytes(0, 0, 2U * SEGMENT_FULL, "pin recovery data");
	close_tcp_socket(socket);
}

/* Case 6: copyout_pinned failure on 2nd packet returns 1st length and keeps tail in order. */
static void
test_copyout_fault(
	void)
{
	struct socket *socket;
	ssize_t got;

	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, 1000U, 0);
	enqueue_stream_bytes(socket, 1000U, 1000U, 0);
	enqueue_stream_bytes(socket, 2000U, 1000U, 0);

	metrics_reset();
	copyout_fail_at = 2;
	copyout_error_value = EFAULT;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == 1000, "copyout 2nd fails returns 1st", (size_t)got, 1000U);
	check(socket->receive_packets == 2U && socket->receive_bytes == 2000U, "copyout 2nd keeps 2000", socket->receive_packets, socket->receive_bytes);
	verify_user_bytes(0, 0, 1000U, "copyout 1st packet");

	/* Failure on the very first packet returns -EFAULT and preserves order. */
	metrics_reset();
	copyout_fail_at = 1;
	copyout_error_value = EFAULT;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == -EFAULT, "copyout 1st fails returns -EFAULT", (size_t)got, (size_t)(-EFAULT));
	check(socket->receive_packets == 2U && socket->receive_bytes == 2000U, "copyout 1st keeps 2000", socket->receive_packets, socket->receive_bytes);

	got = call_direct_syscall(socket, TEST_USER_BASE + 1000U, SYSCALL_BUFFER_MAX, 0);
	check(got == 2000, "copyout remaining reads 2000", (size_t)got, 2000U);
	verify_user_bytes(1000U, 1000U, 2000U, "copyout remaining bytes");
	close_tcp_socket(socket);
}

/* Case 7: Empty queue error, timeout, EINTR, and shutdown match tcp_recvfrom. */
static void
test_empty_and_errors(
	void)
{
	struct socket *direct_sock;
	struct socket *old_sock;
	struct tcp_socket *tcp;
	ssize_t got_direct;
	ssize_t got_old;
	uint8_t old_buf[64];

	direct_sock = open_tcp_socket();
	old_sock = open_tcp_socket();

	/* MSG_DONTWAIT on empty queue. */
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, MSG_DONTWAIT);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, MSG_DONTWAIT, NULL, NULL);
	check(got_direct == got_old && got_direct == -EAGAIN, "empty DONTWAIT", (size_t)got_direct, (size_t)got_old);

	/* Pending socket->error is returned once. */
	direct_sock->error = ECONNRESET;
	old_sock->error = ECONNRESET;
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, 0);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, 0, NULL, NULL);
	check(got_direct == got_old && got_direct == -ECONNRESET, "socket error", (size_t)got_direct, (size_t)got_old);
	check(direct_sock->error == 0 && old_sock->error == 0, "socket error cleared", (size_t)direct_sock->error, (size_t)old_sock->error);

	/* Timeout (ETIMEDOUT -> EAGAIN). */
	direct_sock->receive_timeout_ticks = 5U;
	old_sock->receive_timeout_ticks = 5U;
	waitq_sleep_error = ETIMEDOUT;
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, 0);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, 0, NULL, NULL);
	check(got_direct == got_old && got_direct == -EAGAIN, "timeout EAGAIN", (size_t)got_direct, (size_t)got_old);

	/* Interrupted wait (EINTR). */
	waitq_sleep_error = EINTR;
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, 0);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, 0, NULL, NULL);
	check(got_direct == got_old && got_direct == -EINTR, "EINTR", (size_t)got_direct, (size_t)got_old);
	waitq_sleep_error = 0;

	/* Shutdown and TIME_WAIT return 0. */
	direct_sock->read_shutdown = 1;
	old_sock->read_shutdown = 1;
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, 0);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, 0, NULL, NULL);
	check(got_direct == got_old && got_direct == 0, "read_shutdown 0", (size_t)got_direct, (size_t)got_old);

	direct_sock->read_shutdown = 0;
	old_sock->read_shutdown = 0;
	tcp = (struct tcp_socket *)direct_sock;
	tcp->state = TCP_TIME_WAIT;
	tcp = (struct tcp_socket *)old_sock;
	tcp->state = TCP_TIME_WAIT;
	got_direct = direct_sock->ops->recv_user(direct_sock, TEST_USER_BASE, 64U, 0);
	got_old = old_sock->ops->recvfrom(old_sock, old_buf, 64U, 0, NULL, NULL);
	check(got_direct == got_old && got_direct == 0, "TIME_WAIT 0", (size_t)got_direct, (size_t)got_old);

	close_tcp_socket(direct_sock);
	close_tcp_socket(old_sock);
}

/* Case 8: Concurrent reader drains queue between wait and pin. */
static void
test_concurrent_drain_during_pin(
	void)
{
	struct socket *socket;
	ssize_t got;

	/* With MSG_DONTWAIT, retry observes empty queue and returns -EAGAIN. */
	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, SEGMENT_FULL, 0);
	pin_race_socket = socket;
	pin_race_remaining = 1;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, MSG_DONTWAIT);
	check(got == -EAGAIN, "race DONTWAIT returns EAGAIN", (size_t)got, (size_t)(-EAGAIN));
	pin_race_socket = NULL;
	pin_race_remaining = 0;
	close_tcp_socket(socket);

	/* Without MSG_DONTWAIT, retry goes back to waiting and reads the next packet. */
	socket = open_tcp_socket();
	enqueue_stream_bytes(socket, 0, SEGMENT_FULL, 0);
	pin_race_socket = socket;
	pin_race_remaining = 1;
	sleep_enqueue_socket = socket;
	sleep_enqueue_pos = SEGMENT_FULL;
	sleep_enqueue_len = 500U;
	sleep_enqueue_once = 1;
	got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, 0);
	check(got == 500, "race blocking waits for next packet", (size_t)got, 500U);
	verify_user_bytes(0, SEGMENT_FULL, 500U, "race blocking data");
	pin_race_socket = NULL;
	pin_race_remaining = 0;
	sleep_enqueue_socket = NULL;
	sleep_enqueue_once = 0;
	close_tcp_socket(socket);
}

/* Case 9: 10,000-round random stream mixing direct and buffered receives. */
static void
test_random_mixed(
	void)
{
	struct socket *socket;
	size_t sent_pos;
	size_t read_pos;
	size_t seg_len;
	size_t req_len;
	unsigned round;
	int jumbo;
	ssize_t got;

	socket = open_tcp_socket();
	sent_pos = 0;
	read_pos = 0;

	for (round = 0; round < RANDOM_ROUNDS; round++) {
		if (socket->receive_bytes < 64U * 1024U && random_below(10U) < 6U) {
			jumbo = random_below(20U) == 0 ? 1 : 0;
			seg_len = 1U + random_below(jumbo ? 3200U : SEGMENT_FULL);
			enqueue_stream_bytes(socket, sent_pos, seg_len, jumbo);
			sent_pos += seg_len;
			continue;
		}

		req_len = 1U + random_below(8192U);
		if (random_below(4U) == 0)
			got = call_old_syscall(socket, TEST_USER_BASE, req_len, MSG_DONTWAIT);
		else
			got = call_direct_syscall(socket, TEST_USER_BASE, req_len, MSG_DONTWAIT);

		if (socket->receive_bytes == 0U && got == -EAGAIN)
			continue;
		if (got <= 0) {
			check(0, "random unexpected return", (size_t)got, socket->receive_bytes);
			break;
		}

		verify_user_bytes(0, read_pos, (size_t)got, "random stream byte");
		read_pos += (size_t)got;
		check(socket->receive_bytes == sent_pos - read_pos, "random receive_bytes", socket->receive_bytes, sent_pos - read_pos);
	}

	/* Drains any remaining bytes with direct reads. */
	while (read_pos < sent_pos) {
		got = call_direct_syscall(socket, TEST_USER_BASE, SYSCALL_BUFFER_MAX, MSG_DONTWAIT);
		if (got <= 0) {
			check(0, "random drain", (size_t)got, sent_pos - read_pos);
			break;
		}
		verify_user_bytes(0, read_pos, (size_t)got, "random drain byte");
		read_pos += (size_t)got;
	}

	check(read_pos == sent_pos, "random total matched", read_pos, sent_pos);
	check(socket->receive_packets == 0U && socket->receive_bytes == 0U && socket->receive_jumbo == 0U,
	    "random queue empty", socket->receive_packets, socket->receive_jumbo);
	close_tcp_socket(socket);
}
