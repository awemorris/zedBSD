/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A recording stream of audiod's (audio-source.h).
 *
 * The connection says HELLO, makes one stream, starts it and then only
 * reads: the samples from the shared ring, each run timed by the ring's pair
 * of position and time (userland/base/audiod/protocol.h), and the socket only
 * to see audiod go.  A full second of ring lets the recorder be late without
 * losing sound.
 */

#include "userland/desktop/recorder/audio-source.h"

#include "userland/base/audiod/protocol.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <poll.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* audiod's socket (a host test builds with another path). */
#ifndef AUDIO_SOURCE_SOCKET_PATH
#define AUDIO_SOURCE_SOCKET_PATH AUDIOD_SOCKET_PATH
#endif

/* The stream's number on its own connection, the longest the open waits, and the pair's tries. */
#define SOURCE_STREAM		1U
#define SOURCE_OPEN_MS		200
#define SOURCE_PAIR_TRIES	100U

/*
 * One stream and its connection.  input holds the bytes of messages not
 * taken yet, received the ring's descriptor that came with them (-1: none).
 * read is this side's position in the ring.
 */
struct audio_source {
	int socket;
	uint32_t serial;
	unsigned char input[AUDIOD_MESSAGE_MAX * 4U];
	size_t used;
	int received;
	struct audiod_shm_header *shm;
	const int16_t *ring;
	size_t bytes;
	uint32_t capacity;
	uint64_t read;
};

static int source_connect(struct audio_source *source);
static int source_greet(struct audio_source *source, int64_t deadline_ms, uint32_t *version);
static int source_create(struct audio_source *source, unsigned direction, uint32_t version, int64_t deadline_ms);
static int source_map(struct audio_source *source, const struct audiod_stream_created *created);
static int source_start(struct audio_source *source, int64_t deadline_ms);
static int source_send(struct audio_source *source, void *message, uint32_t length);
static int source_answer(struct audio_source *source, void *message, size_t size, int64_t deadline_ms);
static int source_take(struct audio_source *source, uint32_t serial, void *message, size_t size);
static int source_receive(struct audio_source *source);
static int source_drain(struct audio_source *source);
static int source_pair(const struct audiod_shm_header *shm, uint64_t *position, int64_t *time_ns);
static int64_t source_now_ms(void);

/*
 * Makes and starts a stream.
 */
int
audio_source_open(
	unsigned direction,
	struct audio_source **source)
{
	struct audio_source *made;
	int64_t deadline_ms;
	uint32_t version;
	int error;

	/* The record. */
	*source = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* No descriptor is held yet, so that a failed opening closes nothing of another's. */
	made->socket = -1;
	made->received = -1;

	/* The whole of the opening ends by this time. */
	deadline_ms = source_now_ms() + SOURCE_OPEN_MS;

	/* audiod, the greeting, the stream and its start, one after another. */
	error = source_connect(made);
	if (error == 0)
		error = source_greet(made, deadline_ms, &version);

	/* The stream, at the version audiod agreed to. */
	if (error == 0)
		error = source_create(made, direction, version, deadline_ms);

	/* Starts it. */
	if (error == 0)
		error = source_start(made, deadline_ms);

	/* A failed step undoes what the ones before made. */
	if (error != 0) {
		audio_source_close(made);
		return error;
	}

	/* Succeeded: the stream records. */
	*source = made;
	return 0;
}

/*
 * Takes the samples that have come.
 */
int
audio_source_read(
	struct audio_source *source,
	int16_t *frames,
	uint32_t capacity,
	uint32_t *count,
	int64_t *time_ns)
{
	uint64_t written;
	uint64_t position;
	uint64_t available;
	uint64_t offset;
	int64_t pair_ns;
	int64_t distance;
	int error;

	/* Nothing until it is shown. */
	*count = 0U;
	*time_ns = 0;

	/* What audiod has said since the last look, mainly whether it is still there. */
	error = source_drain(source);
	if (error != 0)
		return error;

	/* How far audiod has written; a position out of the ring means the ring is broken. */
	written = audiod_position_load(&source->shm->write_position, &source->shm->write_sequence);
	if (written < source->read)
		return EIO;

	/* The frames audiod has written and this side has not taken. */
	available = written - source->read;
	if (available > source->capacity)
		return EIO;

	/* Nothing has come since the last look. */
	if (available == 0U)
		return 0;

	/* The time of one position of the ring; without a steady pair, the samples wait for the next look. */
	error = source_pair(source->shm, &position, &pair_ns);
	if (error != 0)
		return 0;

	/* A run that does not wrap, as much as the caller takes. */
	offset = source->read % source->capacity;
	if (available > source->capacity - offset)
		available = source->capacity - offset;

	/* No more than the caller's room. */
	if (available > capacity)
		available = capacity;

	/* Copies the run out of the ring. */
	memcpy(frames, source->ring + offset * 2U, (size_t)available * 2U * sizeof(*frames));

	/* Its first sample's time, before or after the pair's position. */
	if (source->read >= position) {
		distance = (int64_t)(source->read - position);
	} else {
		distance = -(int64_t)(position - source->read);
	}

	/* The position's distance from the pair's, at the stream's rate, is its time's. */
	*time_ns = pair_ns + distance * 1000000000 / (int64_t)AUDIO_SOURCE_RATE;
	*count = (uint32_t)available;

	/* The room is audiod's again. */
	source->read += available;
	audiod_position_store(&source->shm->read_position, &source->shm->read_sequence, source->read);

	/* Succeeded: *count frames. */
	return 0;
}

/*
 * Answers the periods dropped for a full ring.
 */
uint32_t
audio_source_overruns(
	const struct audio_source *source)
{
	uint32_t overruns;

	/* audiod's own count in the ring. */
	overruns = portable_atomic_load(&source->shm->overruns, PORTABLE_RELAXED);

	/* Succeeded: the count. */
	return overruns;
}

/*
 * Closes the stream; audiod destroys it with its connection.
 */
void
audio_source_close(
	struct audio_source *source)
{
	/* Nothing to close. */
	if (source == NULL)
		return;

	/* The ring, the connection and a descriptor not taken. */
	if (source->shm != NULL)
		(void)munmap(source->shm, source->bytes);

	/* Closes the connection. */
	if (source->socket >= 0)
		(void)close(source->socket);

	/* Closes a descriptor no ring took. */
	if (source->received >= 0)
		(void)close(source->received);

	/* The record goes last. */
	free(source);
}

/* Connects to audiod without waiting; its socket answers at once or not at all. */
static int
source_connect(
	struct audio_source *source)
{
	struct sockaddr_un address;
	int status;

	/* A socket that never blocks and that no program this one starts gets. */
	source->socket = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (source->socket < 0)
		return errno;

	/* audiod's socket. */
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", AUDIO_SOURCE_SOCKET_PATH);
	status = connect(source->socket, (struct sockaddr *)&address, sizeof(address));
	if (status != 0)
		return errno;

	/* Succeeded: connected. */
	return 0;
}

/* Says HELLO and reads the version audiod agrees to. */
static int
source_greet(
	struct audio_source *source,
	int64_t deadline_ms,
	uint32_t *version)
{
	struct audiod_hello hello;
	struct audiod_welcome welcome;
	int error;

	/* HELLO with this program's version. */
	memset(&hello, 0, sizeof(hello));
	hello.header.type = AUDIOD_HELLO;
	hello.header.length = sizeof(hello);
	hello.version = AUDIOD_PROTOCOL_VERSION_3;
	error = source_send(source, &hello, sizeof(hello));
	if (error != 0)
		return error;

	/* WELCOME. */
	error = source_answer(source, &welcome, sizeof(welcome), deadline_ms);
	if (error != 0)
		return error;

	/* audiod answers HELLO with nothing else. */
	if (welcome.header.type != AUDIOD_WELCOME)
		return EPROTO;

	/* Succeeded: the version both speak. */
	*version = welcome.version;
	return 0;
}

/* Makes the stream and maps its ring. */
static int
source_create(
	struct audio_source *source,
	unsigned direction,
	uint32_t version,
	int64_t deadline_ms)
{
	union {
		struct audiod_header header;
		struct audiod_stream_created created;
		struct audiod_result result;
	} answer;
	struct audiod_stream_create2 create;
	uint32_t length;
	int error;

	/* Only version 3 records the system's sound. */
	if (direction == AUDIOD_MONITOR && version < AUDIOD_PROTOCOL_VERSION_3)
		return ENOTSUP;

	/* Version 2's request carries a role; version 1's is shorter. */
	length = sizeof(struct audiod_stream_create);
	if (version >= AUDIOD_PROTOCOL_VERSION_2)
		length = sizeof(struct audiod_stream_create2);

	/* The request, at the length of audiod's version. */
	memset(&create, 0, sizeof(create));
	create.header.type = AUDIOD_STREAM_CREATE;
	create.header.length = length;
	create.header.stream = SOURCE_STREAM;
	create.direction = direction;
	create.format = AUDIOD_FORMAT_S16_LE;
	create.channels = 2U;
	create.rate = AUDIO_SOURCE_RATE;
	create.buffer_frames = AUDIO_SOURCE_BUFFER;
	create.period_frames = AUDIO_SOURCE_PERIOD;
	create.role = AUDIOD_ROLE_MEDIA;
	error = source_send(source, &create, length);
	if (error != 0)
		return error;

	/* The ring, or why not. */
	memset(&answer, 0, sizeof(answer));
	error = source_answer(source, &answer, sizeof(answer), deadline_ms);
	if (error != 0)
		return error;

	/* audiod refused: its error is the answer. */
	if (answer.header.type == AUDIOD_ERROR) {
		error = (int)answer.result.error;
		if (error == 0)
			error = EPROTO;

		/* The caller learns why. */
		return error;
	}

	/* The ring's descriptor must have come with the answer. */
	if (answer.header.type != AUDIOD_STREAM_CREATED || source->received < 0)
		return EPROTO;

	/* Maps it. */
	error = source_map(source, &answer.created);
	if (error != 0)
		return error;

	/* Succeeded: the stream is made. */
	return 0;
}

/* Maps the ring that came with STREAM_CREATED and checks its sizes. */
static int
source_map(
	struct audio_source *source,
	const struct audiod_stream_created *created)
{
	const struct audiod_shm_header *shm;
	size_t needed;
	void *memory;

	/* The ring must hold its page and its samples. */
	needed = AUDIOD_SHM_HEADER + (size_t)created->capacity_frames * 2U * sizeof(int16_t);
	if (created->capacity_frames == 0U || (size_t)created->shm_bytes < needed)
		return EPROTO;

	/* The mapping; the descriptor is not needed after it. */
	memory = mmap(NULL, created->shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, source->received, 0);
	(void)close(source->received);
	source->received = -1;
	if (memory == MAP_FAILED)
		return errno;

	/* Where the header, the samples and the size of the ring are. */
	source->shm = memory;
	source->bytes = created->shm_bytes;
	source->ring = (const int16_t *)(const void *)((const unsigned char *)memory + AUDIOD_SHM_HEADER);
	source->capacity = created->capacity_frames;

	/* A ring of another layout is not read. */
	shm = source->shm;
	if (shm->magic != AUDIOD_SHM_MAGIC || shm->version != AUDIOD_SHM_VERSION)
		return EPROTO;

	/* Succeeded: the ring is mapped. */
	return 0;
}

/* Starts the stream. */
static int
source_start(
	struct audio_source *source,
	int64_t deadline_ms)
{
	struct audiod_header start;
	struct audiod_result result;
	int error;

	/* START. */
	memset(&start, 0, sizeof(start));
	start.type = AUDIOD_STREAM_START;
	start.length = sizeof(start);
	start.stream = SOURCE_STREAM;
	error = source_send(source, &start, sizeof(start));
	if (error != 0)
		return error;

	/* DONE. */
	error = source_answer(source, &result, sizeof(result), deadline_ms);
	if (error != 0)
		return error;

	/* audiod refused the start. */
	if (result.header.type != AUDIOD_DONE) {
		error = (int)result.error;
		if (error == 0)
			error = EPROTO;

		/* The caller learns why. */
		return error;
	}

	/* Succeeded: audiod writes the ring. */
	return 0;
}

/* Numbers and sends one small message whole. */
static int
source_send(
	struct audio_source *source,
	void *message,
	uint32_t length)
{
	struct audiod_header *header;
	ssize_t sent;

	/* The next serial. */
	header = message;
	source->serial++;
	header->serial = source->serial;

	/* A socket that cannot take it is as good as gone. */
	sent = send(source->socket, message, length, MSG_NOSIGNAL);
	if (sent < 0)
		return errno;

	/* A message sent in part cannot be finished. */
	if (sent != (ssize_t)length)
		return EPIPE;

	/* Succeeded: it went. */
	return 0;
}

/* Waits for the answer to the last message sent, until the deadline. */
static int
source_answer(
	struct audio_source *source,
	void *message,
	size_t size,
	int64_t deadline_ms)
{
	struct pollfd polled;
	int64_t left;
	int taken;
	int ready;
	int error;

	/* Until a message with that serial is whole. */
	for (;;) {
		taken = source_take(source, source->serial, message, size);
		if (taken < 0)
			return EPROTO;

		/* The answer is here. */
		if (taken > 0)
			return 0;

		/* More bytes, within what is left of the time. */
		left = deadline_ms - source_now_ms();
		if (left <= 0)
			return ETIMEDOUT;

		/* Waits until the socket has bytes, at most for the time left. */
		polled.fd = source->socket;
		polled.events = POLLIN;
		polled.revents = 0;
		ready = poll(&polled, 1, (int)left);
		if (ready < 0 && errno != EINTR)
			return errno;

		/* A look that found nothing comes back to the deadline. */
		if (ready <= 0)
			continue;

		/* Takes what came. */
		error = source_receive(source);
		if (error != 0)
			return error;
	}
}

/* Takes the whole message of a serial out of the input, dropping the others.  1 with it, 0 none yet, -1 a broken stream of bytes. */
static int
source_take(
	struct audio_source *source,
	uint32_t serial,
	void *message,
	size_t size)
{
	struct audiod_header header;
	size_t copied;
	int found;

	/* Each whole message in turn. */
	found = 0;
	while (!found && source->used >= sizeof(header)) {
		memcpy(&header, source->input, sizeof(header));
		if (header.length < sizeof(header) || header.length > AUDIOD_MESSAGE_MAX)
			return -1;

		/* The rest of the message has not come yet. */
		if (source->used < header.length)
			break;

		/* The one asked for is copied, as far as it fits. */
		if (header.serial == serial) {
			copied = header.length;
			if (copied > size)
				copied = size;

			/* Gives the caller the message, the rest of its room zeroed. */
			memset(message, 0, size);
			memcpy(message, source->input, copied);
			found = 1;
		}

		/* It leaves the input either way. */
		source->used -= header.length;
		memmove(source->input, source->input + header.length, source->used);
	}

	/* Succeeded: whether it came. */
	return found;
}

/* Reads what the socket holds, keeping a descriptor that comes with it. */
static int
source_receive(
	struct audio_source *source)
{
	union {
		struct cmsghdr header;
		unsigned char bytes[CMSG_SPACE(sizeof(int))];
	} control;
	struct cmsghdr *item;
	struct msghdr message;
	struct iovec vector;
	ssize_t count;
	int descriptor;

	/* The bytes after those held, and room for one descriptor. */
	memset(&message, 0, sizeof(message));
	memset(&control, 0, sizeof(control));
	vector.iov_base = source->input + source->used;
	vector.iov_len = sizeof(source->input) - source->used;
	if (vector.iov_len == 0U)
		return EPROTO;

	/* Room for bytes and for one descriptor. */
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	message.msg_control = control.bytes;
	message.msg_controllen = sizeof(control.bytes);
	count = recvmsg(source->socket, &message, MSG_CMSG_CLOEXEC);
	if (count < 0 &&
	    (errno == EAGAIN ||
	     errno == EINTR))
		return 0;
	if (count < 0)
		return errno;

	/* audiod closed its end. */
	if (count == 0)
		return EPIPE;

	/* The bytes are held until they make whole messages. */
	source->used += (size_t)count;

	/* The ring's descriptor, if it came. */
	for (item = CMSG_FIRSTHDR(&message); item != NULL; item = CMSG_NXTHDR(&message, item)) {
		if (item->cmsg_level != SOL_SOCKET || item->cmsg_type != SCM_RIGHTS)
			continue;

		/* Takes the descriptor this control message carries. */
		memcpy(&descriptor, CMSG_DATA(item), sizeof(descriptor));
		if (source->received >= 0)
			(void)close(source->received);

		/* The newest descriptor is kept and any older one closed. */
		source->received = descriptor;
	}

	/* Succeeded: bytes came. */
	return 0;
}

/* Throws away what audiod has sent (its requests); 0, or EPIPE and the like once its end is closed. */
static int
source_drain(
	struct audio_source *source)
{
	unsigned char bytes[512];
	ssize_t count;

	/* Until nothing more waits. */
	for (;;) {
		count = recv(source->socket, bytes, sizeof(bytes), MSG_DONTWAIT);
		if (count < 0 && errno == EINTR)
			continue;

		/* Nothing waits. */
		if (count < 0 &&
		    (errno == EAGAIN ||
		     errno == EWOULDBLOCK))
			break;
		if (count < 0)
			return errno;

		/* audiod closed its end. */
		if (count == 0)
			return EPIPE;
	}

	/* Succeeded: audiod is still there. */
	return 0;
}

/* Reads the ring's pair of position and time whole; EAGAIN when audiod is in the middle of writing it each time. */
static int
source_pair(
	const struct audiod_shm_header *shm,
	uint64_t *position,
	int64_t *time_ns)
{
	uint32_t before;
	uint32_t after;
	uint64_t time_bits;
	unsigned tries;

	/* The two values between the same even sequence. */
	for (tries = 0U; tries < SOURCE_PAIR_TRIES; tries++) {
		before = portable_atomic_load(&shm->played_sequence, PORTABLE_ACQUIRE);
		if ((before & 1U) == 0U) {
			*position = audiod_position_load(&shm->played_position, &shm->played_sequence);
			time_bits = audiod_position_load((const uint64_t *)(const void *)&shm->played_time_ns, &shm->played_sequence);
			after = portable_atomic_load(&shm->played_sequence, PORTABLE_ACQUIRE);
			if (before == after) {
				*time_ns = (int64_t)time_bits;
				break;
			}
		}

		/* audiod is writing the pair: gives it the processor and looks again. */
		(void)sched_yield();
	}

	/* audiod did not finish writing it. */
	if (tries == SOURCE_PAIR_TRIES)
		return EAGAIN;

	/* Succeeded: *position and *time_ns are of one moment. */
	return 0;
}

/* CLOCK_MONOTONIC in milliseconds. */
static int64_t
source_now_ms(
	void)
{
	struct timespec now;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: milliseconds. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
