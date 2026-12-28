/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of a stream socket's receive queue: how the segments are
 * gathered in its packets, against the window TCP computes from it.
 *
 * TCP promises SOCKET_STREAM_PACKET_BYTES for each packet the queue may
 * still take, which holds only while every packet but the last has at least
 * that many bytes.  The kernel's socket.c is linked as it is; each packet's
 * storage is an allocation of its own, so the address sanitizer sees a copy
 * outside it, and each byte of the stream tells its place, so a byte lost,
 * repeated or moved is seen.
 */

#include "kern/net/packet-buf.h"
#include "kern/net/socket.h"
#include "kern/poll.h"
#include "kern/waitq.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

extern int printf(const char *format, ...);
extern void *calloc(size_t count, size_t size);
extern void *malloc(size_t size);
extern void free(void *memory);
extern void *memcpy(void *destination, const void *source, size_t count);
extern void *memmove(void *destination, const void *source, size_t count);

/* Marks a parameter a stand-in does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* What the queue of a connection of the 64-bit machines is given. */
#define QUEUE_PACKETS 128U
#define QUEUE_BYTES (QUEUE_PACKETS * SOCKET_STREAM_PACKET_BYTES)

/* Where a segment's payload starts: the headroom, Ethernet, IPv4 and TCP with timestamps. */
#define PAYLOAD_OFFSET 130U

/* A standard Ethernet segment's payload with timestamps. */
#define SEGMENT_FULL 1448U

/* Steps of the test with random reads. */
#define RANDOM_STEPS 400000U

/* The socket under test, with what the test knows of its stream. */
struct stream {
	struct socket socket;
	size_t queued;		/* bytes taken by the queue since the start */
	size_t read;		/* bytes read since the start */
	size_t promised;	/* the largest right edge the window has reached */
};

/* The bytes the kernel's code copied or moved since the count was last cleared. */
static size_t copied_bytes;

/* Packets made and not yet freed. */
static int packets_live;

/* The state of the random numbers; any start but 0 does. */
static uint32_t random_state = 2463534242U;

/* Checks that failed. */
static int failures;

static void check(int passed, const char *what, size_t first, size_t second);
static uint32_t random_below(uint32_t limit);
static uint8_t stream_byte(size_t position);
static struct packet_buf *segment_make(size_t offset, size_t position, size_t length);
static void stream_open(struct stream *stream);
static void stream_close(struct stream *stream);
static size_t stream_edge(const struct stream *stream);
static int stream_send(struct stream *stream, size_t offset, size_t length);
static size_t stream_read(struct stream *stream, size_t length);
static size_t stream_short_packets(const struct stream *stream);
static void test_unread(void);
static void test_short_tail(void);
static void test_partial_read(void);
static void test_shared_tail(void);
static void test_end_marker(void);
static void test_random(void);

/*
 * Runs every case.
 */
int
main(
	void)
{
	/* Each case opens a socket of its own. */
	test_unread();
	test_short_tail();
	test_partial_read();
	test_shared_tail();
	test_end_marker();
	test_random();

	/* Every packet was freed once. */
	check(packets_live == 0, "packets left", (size_t)packets_live, 0);

	/* Reports a failure of any case. */
	if (failures != 0) {
		printf("tcp-receive-queue: FAIL (%d checks)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("tcp-receive-queue: PASS\n");
	return 0;
}

/*
 * Counts a copy of the code under test, and does it.
 */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	/* Counted, then done by the host's. */
	copied_bytes += count;
	return memcpy(destination, source, count);
}

/*
 * Counts a move of the code under test, and does it.
 */
void *
kern_memmove(
	void *destination,
	const void *source,
	size_t count)
{
	/* Counted, then done by the host's. */
	copied_bytes += count;
	return memmove(destination, source, count);
}

/*
 * Moves a packet's data start forward, as the kernel's does.
 */
void *
packet_buf_pull(
	struct packet_buf *packet,
	size_t length)
{
	/* Rejects more than the data. */
	if (length > packet->length)
		return NULL;

	/* Moves the start. */
	packet->data += length;
	packet->length -= length;
	return packet->data;
}

/*
 * Drops one owner of a packet, and frees it with the last.
 */
void
packet_buf_free(
	struct packet_buf *packet)
{
	/* None to free. */
	if (packet == NULL)
		return;

	/* Another owner keeps it. */
	packet->refcount.value--;
	if (packet->refcount.value != 0)
		return;

	/* The last one is gone. */
	free(packet->storage);
	free(packet);
	packets_live--;
}

/*
 * Takes the socket's lock: the test runs in one thread.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	UNUSED_PARAMETER(lock);

	/* No one to keep out, and no interrupts to restore. */
	return 0;
}

/*
 * Releases the socket's lock.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(flags);
}

/*
 * Wakes a sleeper: no one sleeps.
 */
void
waitq_wake_one(
	struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
}

/*
 * Wakes the sleepers: no one sleeps.
 */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	UNUSED_PARAMETER(queue);
}

/* Reports a check that failed; the first few in words. */
static void
check(
	int passed,
	const char *what,
	size_t first,
	size_t second)
{
	/* Nothing to say of one that passed. */
	if (passed)
		return;

	/* The first ones tell enough. */
	failures++;
	if (failures <= 12)
		printf("FAIL: %s (%lu, %lu)\n", what, (unsigned long)first, (unsigned long)second);
}

/* Gives a random number below a limit. */
static uint32_t
random_below(
	uint32_t limit)
{
	/* One step of a 32-bit xorshift. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % limit;
}

/* Gives the byte the stream has at a place. */
static uint8_t
stream_byte(
	size_t position)
{
	/* The place's bytes mixed, so that neighbours and multiples of 256 differ. */
	return (uint8_t)(position * 31U + (position >> 8) * 17U + (position >> 16));
}

/* Makes a segment's packet: the stream's bytes from a place on, behind the headers. */
static struct packet_buf *
segment_make(
	size_t offset,
	size_t position,
	size_t length)
{
	struct packet_buf *packet;
	size_t index;

	/* A packet with storage of its own. */
	packet = calloc(1, sizeof(*packet));
	packet->storage = malloc(PACKET_BUF_STORAGE_SIZE);
	packet->capacity = PACKET_BUF_STORAGE_SIZE;
	packet->data = packet->storage + offset;
	packet->length = length;
	packet->refcount.value = 1;
	packets_live++;

	/* The stream's bytes. */
	for (index = 0; index < length; index++)
		packet->data[index] = stream_byte(position + index);

	/* Succeeded: the caller owns it. */
	return packet;
}

/* Opens a socket with an empty queue. */
static void
stream_open(
	struct stream *stream)
{
	size_t index;

	/* Zeroed, then what the queue reads of it. */
	for (index = 0; index < sizeof(*stream); index++)
		((uint8_t *)stream)[index] = 0;
	stream->socket.type = SOCK_STREAM;
	stream->socket.lifecycle = SOCKET_OPEN;
	stream->socket.receive_packet_limit = QUEUE_PACKETS;
	stream->socket.receive_hiwat_bytes = QUEUE_BYTES;

	/* The window offered as it opens. */
	stream->promised = stream_edge(stream);
}

/* Reads what is left and checks that all of it came. */
static void
stream_close(
	struct stream *stream)
{
	/* The rest of the stream. */
	(void)stream_read(stream, (size_t)-1);
	check(stream->read == stream->queued, "bytes read against queued", stream->read, stream->queued);
	check(stream->socket.receive_packets == 0, "packets in an empty queue", stream->socket.receive_packets, 0);
	check(stream->socket.receive_bytes == 0, "bytes in an empty queue", stream->socket.receive_bytes, 0);
}

/* The right edge of the window TCP would offer now: the bytes left, at most a packet's least for each packet left. */
static size_t
stream_edge(
	const struct stream *stream)
{
	size_t room;
	size_t packets;

	/* As TCP computes it. */
	room = QUEUE_BYTES - stream->socket.receive_bytes;
	packets = QUEUE_PACKETS - stream->socket.receive_packets;
	if (room > packets * SOCKET_STREAM_PACKET_BYTES)
		room = packets * SOCKET_STREAM_PACKET_BYTES;
	return stream->queued + room;
}

/* Queues the stream's next bytes as one segment; the result is the queue's. */
static int
stream_send(
	struct stream *stream,
	size_t offset,
	size_t length)
{
	struct packet_buf *packet;
	uint32_t next;
	size_t edge;
	size_t back;
	int error;

	/* The segment goes in, and TCP's count with it. */
	packet = segment_make(offset, stream->queued, length);
	next = (uint32_t)stream->queued;
	error = socket_enqueue_stream_advance(&stream->socket, packet, &next);
	if (error != 0) {
		check(next == (uint32_t)stream->queued, "count moved by a refused segment", next, stream->queued);
		return error;
	}

	/* Taken: all of it. */
	stream->queued += length;
	check(next == (uint32_t)stream->queued, "count of the taken bytes", next, stream->queued);

	/* The edge may fall back by the part of the last packet not used yet, which is still to be filled. */
	edge = stream_edge(stream);
	back = 0;
	if (stream->promised > edge)
		back = stream->promised - edge;
	check(back < SOCKET_STREAM_PACKET_BYTES, "right edge fell back by, at segment size", back, length);
	if (edge > stream->promised)
		stream->promised = edge;

	/* Succeeded. */
	return 0;
}

/* Reads up to so many bytes as TCP's receive does, checks them, and gives how many came. */
static size_t
stream_read(
	struct stream *stream,
	size_t length)
{
	struct packet_buf *packet;
	size_t copied;
	size_t take;
	size_t index;
	size_t edge;
	int error;

	/* Packet by packet, until the read or the queue ends. */
	copied = 0;
	while (copied < length) {
		error = socket_dequeue_packet(&stream->socket, MSG_DONTWAIT, &packet);
		if (error != 0)
			break;

		/* The part of it that fits, each byte the one its place has. */
		take = packet->length;
		if (take > length - copied)
			take = length - copied;
		for (index = 0; index < take; index++) {
			if (packet->data[index] != stream_byte(stream->read + index))
				break;
		}

		check(index == take, "wrong byte at", stream->read + index, take);
		copied += take;
		stream->read += take;

		/* An unread rest goes back to the head. */
		if (take < packet->length) {
			(void)packet_buf_pull(packet, take);
			(void)socket_requeue_packet_front(&stream->socket, packet);
			break;
		}

		packet_buf_free(packet);
	}

	/* The room the read made is offered. */
	edge = stream_edge(stream);
	if (edge > stream->promised)
		stream->promised = edge;

	/* Succeeded: the bytes that came. */
	return copied;
}

/* Counts the packets that hold too few bytes: any but the last, and but the first, which a read may have cut. */
static size_t
stream_short_packets(
	const struct stream *stream)
{
	const struct packet_buf *packet;
	size_t count;

	/* An empty queue has none. */
	count = 0;
	if (stream->socket.receive_head == NULL)
		return 0;

	/* Those between the first and the last. */
	for (packet = stream->socket.receive_head->next;
	     packet != NULL && packet->next != NULL;
	     packet = packet->next) {
		if (packet->length < SOCKET_STREAM_PACKET_BYTES)
			count++;
	}

	/* Succeeded: how many. */
	return count;
}

/* Segments of one size and no reader: all that the window promised is taken, for every size. */
static void
test_unread(
	void)
{
	struct stream stream;
	size_t size;
	size_t length;
	size_t left;
	int error;

	/* Every size a standard segment has. */
	for (size = 1; size <= SEGMENT_FULL; size++) {
		stream_open(&stream);

		/* The peer fills the window; the last segment is cut to it. */
		for (;;) {
			left = stream.promised - stream.queued;
			if (left == 0)
				break;
			length = size;
			if (length > left)
				length = left;
			error = stream_send(&stream, PAYLOAD_OFFSET, length);
			if (error != 0) {
				check(0, "refused within the window at segment size, bytes promised and not taken", size, left);
				break;
			}
		}

		check(stream_short_packets(&stream) == 0, "short packets at segment size", stream_short_packets(&stream), size);
		stream_close(&stream);
	}
}

/* Full segments after one short tail: the copying ends with the tail filled. */
static void
test_short_tail(
	void)
{
	struct stream stream;
	size_t tail;
	size_t index;
	size_t worst;
	size_t worst_tail;

	/* Every length of the tail. */
	worst = 0;
	worst_tail = 0;
	for (tail = 1; tail < SOCKET_STREAM_PACKET_BYTES; tail++) {
		stream_open(&stream);
		(void)stream_send(&stream, PAYLOAD_OFFSET, tail);

		/* The segments that one merged packet brings. */
		copied_bytes = 0;
		for (index = 0; index < 44U; index++)
			(void)stream_send(&stream, PAYLOAD_OFFSET, SEGMENT_FULL);

		if (copied_bytes > worst) {
			worst = copied_bytes;
			worst_tail = tail;
		}

		stream_close(&stream);
	}

	/* A few packets' worth, not one copy for each segment. */
	printf("full segments after a short tail: at most %lu bytes copied (tail %lu)\n",
	    (unsigned long)worst, (unsigned long)worst_tail);
	check(worst <= 4U * SOCKET_STREAM_PACKET_BYTES, "bytes copied after a tail of", worst, worst_tail);
}

/* A last packet a read has cut to a few bytes near its storage's end is still filled, and nothing is lost. */
static void
test_partial_read(
	void)
{
	struct stream stream;
	size_t left;
	size_t size;
	int error;

	/* Every rest the read leaves. */
	for (left = 1; left < SEGMENT_FULL; left += 7U) {
		for (size = 400; size <= SEGMENT_FULL; size += 131U) {
			stream_open(&stream);
			(void)stream_send(&stream, PAYLOAD_OFFSET, SEGMENT_FULL);
			(void)stream_read(&stream, SEGMENT_FULL - left);

			/* The peer fills the window again. */
			error = 0;
			while (error == 0 && stream.promised - stream.queued >= size)
				error = stream_send(&stream, PAYLOAD_OFFSET, size);
			check(error == 0, "refused after a partial read that left, at segment size", left, size);

			/* The packet the read cut is the first; it was filled as any other. */
			if (stream.socket.receive_head->next != NULL) {
				check(stream.socket.receive_head->length >= SOCKET_STREAM_PACKET_BYTES,
				    "length of the packet a read left", stream.socket.receive_head->length, left);
			}

			check(stream_short_packets(&stream) == 0, "short packets after a partial read", left, size);
			stream_close(&stream);
		}
	}
}

/* A last packet with another owner is neither moved nor written to. */
static void
test_shared_tail(
	void)
{
	struct stream stream;
	struct packet_buf *shared;
	uint8_t *data;
	size_t index;

	/* A few bytes near the storage's end, held by someone else too. */
	stream_open(&stream);
	(void)stream_send(&stream, 1500U, 300U);
	shared = stream.socket.receive_tail;
	shared->refcount.value++;
	data = shared->data;

	/* The next segment goes behind it. */
	(void)stream_send(&stream, PAYLOAD_OFFSET, 960U);
	check(shared->data == data, "shared packet moved", 0, 0);
	check(shared->length == 300U, "shared packet written to", shared->length, 300U);
	check(stream.socket.receive_packets == 2U, "packets behind a shared one", stream.socket.receive_packets, 2U);

	/* The stream is whole, and the other owner's bytes stay after the read. */
	stream_close(&stream);
	for (index = 0; index < 300U; index++) {
		if (data[index] != stream_byte(index))
			break;
	}

	check(index == 300U, "shared packet's byte", index, 300U);
	packet_buf_free(shared);
}

/* The empty packet that ends the stream stays behind the data, also when a peek puts the data back. */
static void
test_end_marker(
	void)
{
	struct stream stream;
	struct packet_buf *packet;
	int error;

	/* Data that was moved in its packet, then the end. */
	stream_open(&stream);
	(void)stream_send(&stream, 1500U, 300U);
	(void)stream_send(&stream, PAYLOAD_OFFSET, SEGMENT_FULL);
	error = socket_enqueue_packet(&stream.socket, segment_make(PAYLOAD_OFFSET, stream.queued, 0));
	check(error == 0, "end of the stream refused", (size_t)error, 0);

	/* A peek takes the first packet and puts it back. */
	error = socket_dequeue_packet(&stream.socket, MSG_DONTWAIT, &packet);
	check(error == 0, "peek", (size_t)error, 0);
	check(packet->length >= SOCKET_STREAM_PACKET_BYTES, "first packet's length", packet->length, 300U);
	(void)socket_requeue_packet_front(&stream.socket, packet);

	/* All the data, then the end. */
	(void)stream_read(&stream, 300U + SEGMENT_FULL);
	check(stream.read == 300U + SEGMENT_FULL, "bytes before the end", stream.read, 300U + SEGMENT_FULL);
	error = socket_dequeue_packet(&stream.socket, MSG_DONTWAIT, &packet);
	check(error == 0, "end of the stream missing", (size_t)error, 0);
	if (error == 0) {
		check(packet->length == 0, "bytes in the end of the stream", packet->length, 0);
		packet_buf_free(packet);
	}

	stream_close(&stream);
}

/* Segments of random sizes that keep within the window, and reads of random lengths: none is refused. */
static void
test_random(
	void)
{
	struct stream stream;
	unsigned step;
	size_t length;
	size_t left;
	uint32_t kind;
	uint32_t reads;
	int error;

	/* The reader is slow for a while, then fast, in turn. */
	stream_open(&stream);
	for (step = 0; step < RANDOM_STEPS; step++) {
		reads = 2U;
		if ((step >> 10) % 2U != 0)
			reads = 6U;

		/* A read of some bytes, often fewer than a packet's. */
		kind = random_below(10U);
		if (kind < reads) {
			(void)stream_read(&stream, 1U + random_below(3000U));
			continue;
		}

		/* A segment, of the sizes near a packet's least more often, cut to the window. */
		length = 1U + random_below(SEGMENT_FULL);
		if (kind == 9U)
			length = 900U + random_below(200U);
		left = stream.promised - stream.queued;
		if (length > left)
			length = left;
		if (length == 0)
			continue;
		error = stream_send(&stream, 64U + random_below(100U), length);
		check(error == 0, "refused within the window (random), step", step, length);
		if (error != 0)
			break;
		check(stream_short_packets(&stream) == 0, "short packets (random), step", step, length);
	}

	stream_close(&stream);
}
