/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * audiod's monitor streams and recording counts, on the host.  The host has
 * no /dev/dsp0, so audiod mixes on its own clock at 48 kHz stereo, and the
 * test registers a Bluetooth-like sink for the media so that streams play.
 *
 *   audiod-monitor-host-test mix             one period mixed in this process
 *   audiod-monitor-host-test SOCKET          against a running audiod
 *   audiod-monitor-host-test SOCKET denied   an audiod whose seat is another user
 *
 * "mix" links audiod's own parts with a fake /dev/dsp0 (the linker wraps
 * open, ioctl, mmap and munmap), so that what only a real device has is
 * reached: the volume audiod applies to it, the feedback sound, and the
 * time of a monitor's sound into the device, into a sink (with a device
 * and without one) and into the device over a call.  The other
 * modes speak the protocol: the versions, what older clients see, the
 * monitor's samples, rate, times and rest, the permission, the counts, and
 * a reader that does not read.
 *
 * The expected values follow from the rules: a monitor holds the streams'
 * mix (a stream at half volume is half its samples) whatever the device's
 * volume is, one period at 48 kHz is 1024 frames, and a sample at position
 * p is heard at time + (p - position) / rate.  What a sink has in its ring
 * once a period is written is what is heard before the period's end, so
 * the last frame mixed is heard after that much and the sink's latency,
 * and what is heard now lies that much behind what was read.
 *
 * Prints a line for each failed check and "audiod-monitor: all PASS" at the
 * end.
 */

#include "userland/base/audiod/audiod.h"

#include <uapi/audio.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define TEST_RATE		48000U
#define TEST_PERIOD		1024U
#define TEST_TONE_HZ		440.0
#define TEST_AMPLITUDE		10000.0
#define TEST_HALF_VOLUME	32768U
#define TEST_PI			3.14159265358979323846

/* The fake device: 8 fragments of 4096 bytes. */
#define FAKE_FRAGMENT		4096U
#define FAKE_FRAGMENTS		8U
#define FAKE_RING		(FAKE_FRAGMENT * FAKE_FRAGMENTS)

/* What the ring is marked with to see what is written over. */
#define FAKE_MARK		0x55U

/* The mix test's sink: its latency, and the periods played to it with a device and then without one. */
#define SINK_LATENCY_US		200000U
#define SINK_LATENCY_FRAMES	9600U
#define SINK_TARGET		2048U
#define SINK_PERIODS		24U
#define SINK_PERIODS_NO_DEVICE	8U

/* How far the played position may be from the sink's own ring (frames: the converter holds a few back). */
#define SINK_SLACK		96.0

int __real_open(const char *path, int flags, ...);
void *__real_mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset);
int __real_munmap(void *address, size_t length);
int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_open(const char *path, int flags, ...);
void *__wrap_mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset);
int __wrap_munmap(void *address, size_t length);
int __wrap_ioctl(int fd, unsigned long request, ...);

/* A connection: its socket, its bytes not yet taken, and the last descriptor received. */
struct link {
	int fd;
	uint8_t input[65536];
	size_t used;
	int received_fd;
	uint32_t serial;
};

/* One stream's ring as this side sees it. */
struct ring {
	struct audiod_shm_header *shm;
	int16_t *frames;
	uint32_t capacity;
	size_t bytes;
};

static unsigned failures;
static const char *socket_path;

/* The fake /dev/dsp0: its descriptor, its far end and its ring. */
static int fake_fd = -1;
static int fake_peer = -1;
static unsigned char fake_ring[FAKE_RING];

/* The byte the fake has played up to, and whether it refuses to say. */
static uint64_t fake_position;
static int fake_position_refused;

/* The media sink the daemon scenarios play to, its connection, and when it last played and the part of a frame left over. */
static struct link sink_link;
static struct ring sink_ring;
static double sink_time;
static double sink_part;

/* When the mix test's last period began to be mixed. */
static double mix_started;

static void check(int good, const char *what);
static double now_seconds(void);
static void sleep_seconds(double seconds);
static void sleep_pumping(double seconds);
static void sink_play(void);
static void sink_open(void);
static uint32_t link_open(struct link *link, uint32_t version, uint32_t hello_length);
static void link_send(struct link *link, void *message, uint32_t length);
static int link_find(struct link *link, uint32_t type, uint32_t serial, void *message, size_t size, int timeout_ms);
static int link_reply(struct link *link, uint32_t serial);
static void link_drain(struct link *link);
static void link_close(struct link *link);
static int stream_make(struct link *link, uint32_t id, uint32_t direction, uint32_t format, uint32_t channels, uint32_t rate, uint32_t capacity, uint32_t role, uint32_t length, struct ring *ring);
static int stream_request(struct link *link, uint32_t type, uint32_t id);
static int stream_volume(struct link *link, uint32_t id, uint32_t volume);
static int device_volume(struct link *link, uint32_t percent, uint32_t muted);
static int subscribe(struct link *link, uint32_t mask);
static void ring_close(struct ring *ring);
static uint64_t ring_written(const struct ring *ring);
static uint64_t ring_read(const struct ring *ring);
static void ring_pair(const struct ring *ring, uint64_t *position, int64_t *time_ns);
static void ring_fill_tone(struct ring *ring, uint32_t count);
static int16_t tone_sample(uint32_t index);
static int recording_is(struct link *link, uint32_t captures, uint32_t monitors);
static void test_mix(void);
static void mix_position_refused(void);
static struct audiod_stream *mix_stream(struct audiod_client *client, uint32_t id, uint32_t direction);
static void mix_expect(const struct audiod_stream *monitor, uint32_t first, const char *what);
static void mix_period(void);
static void mix_time(const struct audiod_stream *monitor, double wanted, const char *what);
static void mix_sink(struct audiod_client *client, int far);
static uint32_t mix_endpoint(struct audiod_client *client, int far, uint32_t kind, uint32_t endpoint_class, uint32_t group, const char *key, struct ring *ring);
static void mix_sink_heard(struct audiod_stream *monitor, const struct audiod_stream *player, const struct ring *sink, const char *what);
static void mix_sink_periods(struct audiod_stream *monitor, struct audiod_stream *player, uint32_t count, const char *what);
static void mix_call(struct audiod_client *client, int far, const struct audiod_stream *monitor);
static void test_versions(void);
static void test_old_client(uint32_t version);
static void test_create(void);
static void test_samples(uint32_t percent, uint32_t muted);
static void test_rate(void);
static void test_times(void);
static void test_counts(void);
static void test_slow_reader(void);
static void test_denied(void);

/* Runs the mode asked for. */
int
main(
	int argc,
	char **argv)
{
	int mix;
	int denied;

	/* The mode: the mix in this process, or a socket with what to check there. */
	if (argc < 2) {
		fprintf(stderr, "usage: audiod-monitor-host-test mix | SOCKET [denied]\n");
		return 2;
	}
	mix = strcmp(argv[1], "mix");
	denied = argc > 2;
	socket_path = argv[1];

	/* Each part. */
	if (mix == 0) {
		test_mix();
	} else if (denied) {
		test_denied();
	} else {
		test_versions();
		test_old_client(1U);
		test_old_client(2U);
		test_create();
		sink_open();
		test_samples(100U, 0U);
		test_samples(0U, 0U);
		test_samples(100U, 1U);
		test_rate();
		test_times();
		test_counts();
		test_slow_reader();
	}

	/* The result. */
	if (failures != 0U) {
		printf("audiod-monitor: %u failures\n", failures);
		return 1;
	}
	printf("audiod-monitor: all PASS\n");

	/* Succeeded. */
	return 0;
}

/* Records one check. */
static void
check(
	int good,
	const char *what)
{
	/* A failure is printed and counted. */
	if (!good) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Gives the monotonic time in seconds (audiod's clock). */
static double
now_seconds(
	void)
{
	struct timespec now;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: seconds. */
	return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
}

/* Waits. */
static void
sleep_seconds(
	double seconds)
{
	struct timespec wait;

	/* Whole seconds and the rest. */
	wait.tv_sec = (time_t)seconds;
	wait.tv_nsec = (long)((seconds - (double)wait.tv_sec) * 1000000000.0);
	nanosleep(&wait, NULL);
}

/* Waits, the sink playing what it was given meanwhile. */
static void
sleep_pumping(
	double seconds)
{
	double end;

	/* In small steps until the time is up. */
	end = now_seconds() + seconds;
	while (now_seconds() < end) {
		sink_play();
		sleep_seconds(0.0005);
	}
}

/* Lets the sink play what its ring has for the time gone since the last call, at its own rate. */
static void
sink_play(
	void)
{
	uint64_t written;
	uint64_t taken;
	uint64_t frames;
	double now;

	/* The whole frames of the time gone. */
	now = now_seconds();
	sink_part += (now - sink_time) * (double)TEST_RATE;
	sink_time = now;
	frames = (uint64_t)sink_part;
	sink_part -= (double)frames;

	/* As many of them as there are. */
	written = ring_written(&sink_ring);
	taken = ring_read(&sink_ring);
	if (frames > written - taken)
		frames = written - taken;
	audiod_position_store(&sink_ring.shm->read_position, &sink_ring.shm->read_sequence, taken + frames);

	/* What audiod says to the sink's daemon. */
	link_drain(&sink_link);
}

/* Registers the media sink of the daemon scenarios and routes the media to it. */
static void
sink_open(
	void)
{
	struct audiod_endpoint_add add;
	struct audiod_endpoint_added added;
	struct audiod_route_set route;
	void *memory;
	int error;
	int got;

	/* The sink. */
	(void)link_open(&sink_link, 3U, sizeof(struct audiod_hello));
	memset(&add, 0, sizeof(add));
	add.header.type = AUDIOD_ENDPOINT_ADD;
	add.header.length = sizeof(add);
	add.kind = AUDIOD_KIND_SINK;
	add.endpoint_class = AUDIOD_CLASS_HEADSET_MEDIA;
	add.group = 1U;
	add.format = AUDIOD_FORMAT_S16_LE;
	add.channels = 2U;
	add.rate = TEST_RATE;
	add.buffer_frames = 8192U;
	add.target_frames = 2048U;
	add.state = AUDIOD_ENDPOINT_ACTIVE;
	snprintf(add.key, sizeof(add.key), "test:sink");
	snprintf(add.name, sizeof(add.name), "sink");
	link_send(&sink_link, &add, sizeof(add));
	got = link_find(&sink_link, AUDIOD_ENDPOINT_ADDED, sink_link.serial, &added, sizeof(added), 2000);
	check(got && sink_link.received_fd >= 0, "sink: added");
	if (!got || sink_link.received_fd < 0)
		exit(1);
	memory = mmap(NULL, added.shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, sink_link.received_fd, 0);
	close(sink_link.received_fd);
	sink_link.received_fd = -1;
	if (memory == MAP_FAILED)
		exit(1);
	sink_ring.shm = memory;
	sink_ring.bytes = added.shm_bytes;

	/* The media to it. */
	memset(&route, 0, sizeof(route));
	route.header.type = AUDIOD_ROUTE_SET;
	route.header.length = sizeof(route);
	route.route = AUDIOD_ROUTE_MEDIA;
	route.output = added.id;
	link_send(&sink_link, &route, sizeof(route));
	error = link_reply(&sink_link, sink_link.serial);
	check(error == 0, "sink: routed");
}

/* Connects and says HELLO of a length with a version; returns WELCOME's version (0 without one). */
static uint32_t
link_open(
	struct link *link,
	uint32_t version,
	uint32_t hello_length)
{
	struct sockaddr_un address;
	struct audiod_hello hello;
	struct audiod_welcome welcome;
	int error;
	int got;

	/* The socket. */
	memset(link, 0, sizeof(*link));
	link->received_fd = -1;
	link->fd = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s", socket_path);
	error = connect(link->fd, (struct sockaddr *)&address, sizeof(address));
	if (error != 0)
		return 0U;

	/* HELLO and WELCOME. */
	memset(&hello, 0, sizeof(hello));
	hello.header.type = AUDIOD_HELLO;
	hello.header.length = hello_length;
	hello.version = version;
	link_send(link, &hello, hello_length);
	got = link_find(link, AUDIOD_WELCOME, 0U, &welcome, sizeof(welcome), 2000);
	if (!got)
		return 0U;

	/* Succeeded: the agreed version. */
	return welcome.version;
}

/* Sends a message with the next serial number. */
static void
link_send(
	struct link *link,
	void *message,
	uint32_t length)
{
	struct audiod_header *header;
	ssize_t sent;

	/* Numbered and sent whole. */
	header = message;
	link->serial++;
	header->serial = link->serial;
	sent = send(link->fd, message, length, 0);
	if (sent != (ssize_t)length)
		check(0, "send");
}

/*
 * Waits for a message of a type (0: any reply of the serial), and when
 * serial is not 0, that serial; takes it out of what came and leaves the
 * others for later, keeping a descriptor that came with it.  Returns 1
 * with the message, 0 when none came in time.
 */
static int
link_find(
	struct link *link,
	uint32_t type,
	uint32_t serial,
	void *message,
	size_t size,
	int timeout_ms)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct audiod_header header;
	struct msghdr received;
	struct iovec vector;
	struct cmsghdr *cmsg;
	struct pollfd wait;
	size_t offset;
	size_t copied;
	ssize_t got;
	int ready;

	/* Until one matches or the time is up. */
	for (;;) {
		/* A whole matching message anywhere in what came. */
		offset = 0U;
		while (link->used - offset >= sizeof(header)) {
			memcpy(&header, link->input + offset, sizeof(header));
			if (header.length < sizeof(header) || link->used - offset < header.length)
				break;
			if ((type == 0U || header.type == type) && (serial == 0U || header.serial == serial)) {
				copied = header.length;
				if (copied > size)
					copied = size;
				memset(message, 0, size);
				memcpy(message, link->input + offset, copied);
				memmove(link->input + offset, link->input + offset + header.length, link->used - offset - header.length);
				link->used -= header.length;
				return 1;
			}

			/* The next message. */
			offset += header.length;
		}

		/* More bytes. */
		wait.fd = link->fd;
		wait.events = POLLIN;
		ready = poll(&wait, 1, timeout_ms);
		if (ready <= 0)
			return 0;
		memset(&received, 0, sizeof(received));
		vector.iov_base = link->input + link->used;
		vector.iov_len = sizeof(link->input) - link->used;
		received.msg_iov = &vector;
		received.msg_iovlen = 1;
		received.msg_control = control.space;
		received.msg_controllen = sizeof(control.space);
		got = recvmsg(link->fd, &received, 0);
		if (got <= 0)
			return 0;
		link->used += (size_t)got;
		cmsg = CMSG_FIRSTHDR(&received);
		if (cmsg != NULL && cmsg->cmsg_type == SCM_RIGHTS)
			memcpy(&link->received_fd, CMSG_DATA(cmsg), sizeof(int));
	}
}

/* Waits for the DONE or ERROR of a request; returns the error (-1 without an answer). */
static int
link_reply(
	struct link *link,
	uint32_t serial)
{
	struct audiod_result result;
	int got;

	/* The answer. */
	got = link_find(link, 0U, serial, &result, sizeof(result), 2000);
	if (!got)
		return -1;
	if (result.header.type != AUDIOD_DONE && result.header.type != AUDIOD_ERROR)
		return -1;

	/* Succeeded: what it said. */
	return (int)result.error;
}

/* Reads what a connection has sent and throws it away. */
static void
link_drain(
	struct link *link)
{
	struct audiod_event event;
	int got;

	/* Each message there is now. */
	for (;;) {
		got = link_find(link, 0U, 0U, &event, sizeof(event), 0);
		if (!got)
			break;
	}
}

/* Closes a connection, which destroys its streams. */
static void
link_close(
	struct link *link)
{
	/* Closed, and audiod given a turn to notice. */
	close(link->fd);
	link->fd = -1;
	sleep_seconds(0.05);
}

/*
 * Makes a stream with a STREAM_CREATE of a length (40 or 48 bytes) and maps
 * its ring into ring.  Returns 0, the error audiod answered, or -1.
 */
static int
stream_make(
	struct link *link,
	uint32_t id,
	uint32_t direction,
	uint32_t format,
	uint32_t channels,
	uint32_t rate,
	uint32_t capacity,
	uint32_t role,
	uint32_t length,
	struct ring *ring)
{
	struct audiod_stream_create2 create;
	struct audiod_stream_created created;
	struct audiod_result result;
	void *memory;
	int got;

	/* The request. */
	memset(&create, 0, sizeof(create));
	create.header.type = AUDIOD_STREAM_CREATE;
	create.header.length = length;
	create.header.stream = id;
	create.direction = direction;
	create.format = format;
	create.channels = channels;
	create.rate = rate;
	create.buffer_frames = capacity;
	create.role = role;
	link_send(link, &create, length);

	/* CREATED with the memory, or ERROR. */
	got = link_find(link, 0U, link->serial, &created, sizeof(created), 2000);
	if (!got)
		return -1;
	if (created.header.type == AUDIOD_ERROR) {
		memcpy(&result, &created, sizeof(result));
		return (int)result.error;
	}
	if (created.header.type != AUDIOD_STREAM_CREATED || link->received_fd < 0)
		return -1;

	/* Mapped. */
	memory = mmap(NULL, created.shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, link->received_fd, 0);
	close(link->received_fd);
	link->received_fd = -1;
	if (memory == MAP_FAILED)
		return -1;
	ring->shm = memory;
	ring->frames = (int16_t *)(void *)((uint8_t *)memory + AUDIOD_SHM_HEADER);
	ring->capacity = created.capacity_frames;
	ring->bytes = created.shm_bytes;

	/* Succeeded. */
	return 0;
}

/* Sends a request about a stream and returns its answer. */
static int
stream_request(
	struct link *link,
	uint32_t type,
	uint32_t id)
{
	struct audiod_header header;
	int error;

	/* The request and its answer. */
	memset(&header, 0, sizeof(header));
	header.type = type;
	header.length = sizeof(header);
	header.stream = id;
	link_send(link, &header, sizeof(header));
	error = link_reply(link, link->serial);

	/* Succeeded or not. */
	return error;
}

/* Sets a stream's volume on both channels. */
static int
stream_volume(
	struct link *link,
	uint32_t id,
	uint32_t volume)
{
	struct audiod_volume message;
	int error;

	/* The request and its answer. */
	memset(&message, 0, sizeof(message));
	message.header.type = AUDIOD_STREAM_VOLUME;
	message.header.length = sizeof(message);
	message.header.stream = id;
	message.left = volume;
	message.right = volume;
	link_send(link, &message, sizeof(message));
	error = link_reply(link, link->serial);

	/* Succeeded or not. */
	return error;
}

/* Sets the device volume on both channels. */
static int
device_volume(
	struct link *link,
	uint32_t percent,
	uint32_t muted)
{
	struct audiod_volume message;
	int error;

	/* The request and its answer. */
	memset(&message, 0, sizeof(message));
	message.header.type = AUDIOD_DEVICE_VOLUME;
	message.header.length = sizeof(message);
	message.left = percent;
	message.right = percent;
	message.muted = muted;
	link_send(link, &message, sizeof(message));
	error = link_reply(link, link->serial);

	/* Succeeded or not. */
	return error;
}

/* Subscribes and returns the answer. */
static int
subscribe(
	struct link *link,
	uint32_t mask)
{
	struct audiod_subscribe message;
	int error;

	/* The request and its answer. */
	memset(&message, 0, sizeof(message));
	message.header.type = AUDIOD_SUBSCRIBE;
	message.header.length = sizeof(message);
	message.mask = mask;
	link_send(link, &message, sizeof(message));
	error = link_reply(link, link->serial);

	/* Succeeded or not. */
	return error;
}

/* Unmaps a ring. */
static void
ring_close(
	struct ring *ring)
{
	/* Mapped only when it was made. */
	if (ring->shm != NULL)
		munmap(ring->shm, ring->bytes);
	ring->shm = NULL;
}

/* Gives the frames written into a ring. */
static uint64_t
ring_written(
	const struct ring *ring)
{
	uint64_t position;

	/* The writer's position. */
	position = audiod_position_load(&ring->shm->write_position, &ring->shm->write_sequence);

	/* Succeeded. */
	return position;
}

/* Gives the frames read from a ring. */
static uint64_t
ring_read(
	const struct ring *ring)
{
	uint64_t position;

	/* The reader's position. */
	position = audiod_position_load(&ring->shm->read_position, &ring->shm->read_sequence);

	/* Succeeded. */
	return position;
}

/* Reads the pair of the played position and its time as one value. */
static void
ring_pair(
	const struct ring *ring,
	uint64_t *position,
	int64_t *time_ns)
{
	uint32_t before;
	uint32_t after;

	/* Again while audiod is writing it. */
	for (;;) {
		before = __atomic_load_n(&ring->shm->played_sequence, __ATOMIC_ACQUIRE);
		*position = ring->shm->played_position;
		*time_ns = ring->shm->played_time_ns;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		after = __atomic_load_n(&ring->shm->played_sequence, __ATOMIC_RELAXED);
		if ((before & 1U) == 0U && before == after)
			break;
	}
}

/* Writes a tone into a playback ring from its start and publishes it. */
static void
ring_fill_tone(
	struct ring *ring,
	uint32_t count)
{
	uint32_t index;
	int16_t value;

	/* The same sample on both channels. */
	for (index = 0U; index < count; index++) {
		value = tone_sample(index);
		ring->frames[index * 2U] = value;
		ring->frames[index * 2U + 1U] = value;
	}

	/* Published. */
	audiod_position_store(&ring->shm->write_position, &ring->shm->write_sequence, count);
}

/* Gives the tone's sample at an index: a cosine, so the first one is not 0. */
static int16_t
tone_sample(
	uint32_t index)
{
	double value;

	/* The wave. */
	value = TEST_AMPLITUDE * cos(2.0 * TEST_PI * TEST_TONE_HZ * (double)index / (double)TEST_RATE);

	/* Succeeded: rounded. */
	return (int16_t)lrint(value);
}

/* Waits for the next RECORDING_INFO and tells whether it has these counts. */
static int
recording_is(
	struct link *link,
	uint32_t captures,
	uint32_t monitors)
{
	struct audiod_recording_info info;
	int got;

	/* The next one. */
	got = link_find(link, AUDIOD_RECORDING_INFO, 0U, &info, sizeof(info), 1000);
	if (!got)
		return 0;
	if (info.header.length != sizeof(info) || info.header.serial != 0U || info.header.stream != 0U)
		return 0;

	/* Succeeded or not. */
	return info.captures == captures && info.monitors == monitors;
}

/*
 * Opens the fake /dev/dsp0 (one end of a socket pair, neither blocking);
 * the rest of /dev is not there.
 */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	int pair[2];
	int error;
	int mode;
	int compare;
	va_list arguments;

	/* The fake device. */
	compare = strcmp(path, "/dev/dsp0");
	if (compare == 0) {
		error = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
		if (error != 0)
			return -1;
		(void)fcntl(pair[0], F_SETFL, O_NONBLOCK);
		fake_fd = pair[0];
		fake_peer = pair[1];
		return fake_fd;
	}

	/* Nothing else of /dev. */
	compare = strncmp(path, "/dev/", 5);
	if (compare == 0) {
		errno = ENOENT;
		return -1;
	}

	/* Any other file as it is. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, int);
		va_end(arguments);
	}

	/* Succeeded or not. */
	return __real_open(path, flags, mode);
}

/* Gives the fake's ring for its mapping. */
void *
__wrap_mmap(
	void *address,
	size_t length,
	int protection,
	int flags,
	int fd,
	off_t offset)
{
	/* The fake's ring, or the real mapping. */
	if (fd >= 0 && fd == fake_fd)
		return fake_ring;
	return __real_mmap(address, length, protection, flags, fd, offset);
}

/* Leaves the fake's ring where it is. */
int
__wrap_munmap(
	void *address,
	size_t length)
{
	/* The fake's ring is the program's own. */
	if (address == (void *)fake_ring)
		return 0;
	return __real_munmap(address, length);
}

/* Answers the fake device's requests: 48 kHz S16 stereo with an mmap ring. */
int
__wrap_ioctl(
	int fd,
	unsigned long request,
	...)
{
	struct audio_format *format;
	struct audio_format_entry *entry;
	struct audio_buffer_info *info;
	struct audio_caps *caps;
	struct audio_space *space;
	struct audio_mmap_position *position;
	void *argument;
	va_list arguments;

	/* The one argument, if the request has one. */
	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);
	if (fd != fake_fd || fd < 0)
		return __real_ioctl(fd, request, argument);

	/* Each request audiod makes of a device that records nothing. */
	switch (request) {
	case KERN_AUDIO_GET_OSPACE:
		space = argument;
		memset(space, 0, sizeof(*space));
		space->fragment_bytes = FAKE_FRAGMENT;
		return 0;
	case KERN_AUDIO_GET_FORMAT:
		format = argument;
		memset(format, 0, sizeof(*format));
		format->format = KERN_AUDIO_FORMAT_S16_LE;
		format->channels = 2U;
		format->rate = TEST_RATE;
		return 0;
	case KERN_AUDIO_SET_FORMAT:
		return 0;
	case KERN_AUDIO_GET_FORMAT_ENTRY:
		entry = argument;
		if (entry->index >= 1U)
			break;
		entry->format.format = KERN_AUDIO_FORMAT_S16_LE;
		entry->format.channels = 2U;
		entry->format.rate = TEST_RATE;
		return 0;
	case KERN_AUDIO_GET_BUFFER:
		info = argument;
		memset(info, 0, sizeof(*info));
		info->fragment_bytes = FAKE_FRAGMENT;
		info->fragment_count = FAKE_FRAGMENTS;
		info->bytes_per_frame = 4U;
		return 0;
	case KERN_AUDIO_GET_CAPS:
		caps = argument;
		memset(caps, 0, sizeof(*caps));
		caps->caps = KERN_AUDIO_CAP_MMAP | KERN_AUDIO_CAP_TRIGGER;
		caps->mmap_bytes = FAKE_RING;
		return 0;
	case KERN_AUDIO_SET_TRIGGER:
	case KERN_AUDIO_FLUSH:
		return 0;
	case KERN_AUDIO_GET_OPTR:
		if (fake_position_refused) {
			errno = ENODEV;
			return -1;
		}
		position = argument;
		memset(position, 0, sizeof(*position));
		position->bytes = fake_position;
		return 0;
	default:
		break;
	}

	/* Anything else is refused. */
	errno = ENOTTY;
	return -1;
}

/*
 * One period at a time through the mix with a device: muted, then with the
 * feedback sound, then to a sink.  The monitor holds the stream's half
 * every time, with the time its last frame is heard.
 */
static void
test_mix(
	void)
{
	struct audiod_client client;
	struct audiod_stream *monitor;
	struct audiod_stream *player;
	int16_t *samples;
	uint32_t index;
	uint32_t differs;
	double ahead;
	double period;
	int pair[2];
	int error;
	int dsp;

	/* The fake device and its endpoints. */
	error = audiod_device_open(&audiod_device);
	check(error == 0 && audiod_device.map != NULL, "mix: the device opens");
	if (error != 0 || audiod_device.map == NULL)
		return;
	audiod_route_init();
	check(audiod_device.feedback != NULL, "mix: there is a feedback sound");
	mix_position_refused();

	/* One client of version 3 with a monitor and a player at half volume, whose frame i is 1000 + 2i. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	if (error != 0)
		return;
	memset(&client, 0, sizeof(client));
	client.fd = pair[0];
	client.version = AUDIOD_PROTOCOL_VERSION_3;
	client.uid = getuid();
	client.uid_known = 1;
	audiod_clients = &client;
	monitor = mix_stream(&client, 1U, AUDIOD_MONITOR);
	player = mix_stream(&client, 2U, AUDIOD_PLAYBACK);
	if (monitor == NULL || player == NULL)
		return;
	samples = (int16_t *)(void *)player->ring;
	for (index = 0U; index < player->capacity_frames; index++) {
		samples[index * 2U] = (int16_t)(1000 + 2 * (int)index);
		samples[index * 2U + 1U] = samples[index * 2U];
	}
	player->shm->write_position = player->capacity_frames;
	player->volume_left = TEST_HALF_VOLUME;
	player->volume_right = TEST_HALF_VOLUME;
	period = (double)audiod_device.period_frames / (double)TEST_RATE;

	/* Muted by audiod's own volume: the device gets silence, the monitor the sound. */
	audiod_device_set_volume(&audiod_device, 0U, 0U, 1U);
	audiod_device.written = 4U * FAKE_FRAGMENT;
	audiod_device.consumed = FAKE_FRAGMENT;
	ahead = (double)((audiod_device.written + FAKE_FRAGMENT - audiod_device.consumed + audiod_device.lead_bytes) / 4U) / (double)TEST_RATE;
	mix_period();
	differs = 0U;
	for (index = 0U; index < audiod_device.fragment_bytes; index++) {
		if (audiod_device.scratch[index] != 0U)
			differs++;
	}
	check(differs == 0U, "mix: a muted device gets silence");
	mix_expect(monitor, 0U, "mix: the monitor under a mute");
	mix_time(monitor, ahead, "mix: the time into the device");

	/* Unmuted, with the feedback sound a quarter into it: the device gets it, the monitor does not. */
	audiod_device_set_volume(&audiod_device, 100U, 100U, 0U);
	audiod_device.feedback_next = audiod_device.feedback_length / 4U;
	mix_period();
	samples = (int16_t *)(void *)audiod_device.scratch;
	differs = 0U;
	for (index = 0U; index < audiod_device.period_frames; index++) {
		if (samples[index * 2U] != (int16_t)(500 + (int)(index + audiod_device.period_frames)))
			differs++;
	}
	check(differs != 0U, "mix: the device plays the feedback sound");
	mix_expect(monitor, audiod_device.period_frames, "mix: the monitor without the feedback sound");

	/* To a sink with 200 ms of latency: the first period goes in behind the sink's target of silence. */
	mix_sink(&client, pair[1]);
	mix_period();
	mix_expect(monitor, 2U * audiod_device.period_frames, "mix: the monitor of a sink");
	mix_time(monitor, 0.2 + (double)SINK_TARGET / (double)TEST_RATE + period, "mix: the time into a sink");
	mix_sink_heard(monitor, player, &sink_ring, "mix: the first period into a sink");

	/* Period after period, the sink playing at the same rate; then the same without a device. */
	mix_sink_periods(monitor, player, SINK_PERIODS, "mix: a sink beside a device");
	dsp = audiod_device.dsp;
	audiod_device.dsp = -1;
	audiod_device.timer_next_ns = audiod_now_ns();
	mix_sink_periods(monitor, player, SINK_PERIODS_NO_DEVICE, "mix: a sink without a device");
	audiod_device.dsp = dsp;

	/* A call on the speaker, the media's route still the sink: the time is the device's. */
	mix_call(&client, pair[1], monitor);
	audiod_clients = NULL;
}

/*
 * A device that refuses once to say where it is, more than a ring after its
 * start: the positions and the ring stay as they were, and the next answer
 * silences only what was played since the last one.
 */
static void
mix_position_refused(
	void)
{
	uint64_t consumed;
	uint64_t written;
	uint64_t byte;
	uint32_t index;
	uint32_t differs;

	/* Ten fragments played, and the ring filled ahead of them. */
	fake_position = 10U * FAKE_FRAGMENT;
	audiod_device_service(&audiod_device, 0);
	consumed = audiod_device.consumed;
	written = audiod_device.written;
	check(consumed == fake_position, "position: the device's own");
	check(written > consumed + FAKE_FRAGMENT, "position: the ring is filled ahead");

	/* Refused, with a mark in every byte of the ring: nothing moves and nothing is silenced. */
	memset(fake_ring, FAKE_MARK, sizeof(fake_ring));
	fake_position_refused = 1;
	audiod_device_service(&audiod_device, 0);
	fake_position_refused = 0;
	check(audiod_device.consumed == consumed, "position: a refusal keeps what was played");
	check(audiod_device.written == written, "position: a refusal mixes nothing");
	differs = 0U;
	for (index = 0U; index < FAKE_RING; index++) {
		if (fake_ring[index] != FAKE_MARK)
			differs++;
	}
	check(differs == 0U, "position: a refusal leaves the ring");

	/* One fragment later it answers: what is still to be played is there. */
	fake_position += FAKE_FRAGMENT;
	audiod_device_service(&audiod_device, 0);
	differs = 0U;
	for (byte = fake_position; byte < written; byte++) {
		if (fake_ring[byte % FAKE_RING] != FAKE_MARK)
			differs++;
	}
	check(audiod_device.consumed == fake_position, "position: the next answer is taken");
	check(differs == 0U, "position: the sound ahead is still in the ring");

	/* From the start again. */
	fake_position = 0U;
	audiod_device.consumed = 0U;
	audiod_device.written = 0U;
	memset(fake_ring, 0, sizeof(fake_ring));
}

/* Makes a running S16 stereo stream of the mix test at 48 kHz, its ring 4 periods. */
static struct audiod_stream *
mix_stream(
	struct audiod_client *client,
	uint32_t id,
	uint32_t direction)
{
	struct audiod_stream *stream;
	struct audiod_shm_header *shm;
	size_t bytes;
	uint32_t capacity;
	int error;
	int fd;

	/* The ring and the stream on it. */
	capacity = 4U * audiod_device.period_frames;
	error = audiod_shm_make(AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, capacity, audiod_device.period_frames, &fd, &shm, &bytes);
	check(error == 0, "mix: a ring");
	if (error != 0)
		return NULL;
	close(fd);
	stream = calloc(1, sizeof(*stream));
	if (stream == NULL)
		return NULL;
	stream->client = client;
	stream->id = id;
	stream->direction = direction;
	stream->shm = shm;
	stream->ring = (uint8_t *)shm + AUDIOD_SHM_HEADER;
	stream->shm_bytes = bytes;
	stream->format = AUDIOD_FORMAT_S16_LE;
	stream->channels = 2U;
	stream->rate = TEST_RATE;
	stream->frame_bytes = 4U;
	stream->capacity_frames = capacity;
	stream->period_frames = audiod_device.period_frames;
	stream->volume_left = AUDIOD_VOLUME_UNITY;
	stream->volume_right = AUDIOD_VOLUME_UNITY;
	stream->running = 1U;
	audiod_stream_rates(stream, &audiod_device);
	stream->next = client->streams;
	client->streams = stream;

	/* Succeeded. */
	return stream;
}

/* Checks a period of the monitor's ring from a frame: half of the player's samples, 500 + i. */
static void
mix_expect(
	const struct audiod_stream *monitor,
	uint32_t first,
	const char *what)
{
	const int16_t *samples;
	uint64_t written;
	uint64_t position;
	uint32_t index;
	unsigned wrong;

	/* One period more than before. */
	written = audiod_position_load(&monitor->shm->write_position, &monitor->shm->write_sequence);
	check(written == (uint64_t)first + audiod_device.period_frames, what);
	position = monitor->shm->played_position;
	check(position == written, what);

	/* Each frame on both channels. */
	samples = (const int16_t *)(const void *)monitor->ring;
	wrong = 0U;
	for (index = first; index < first + audiod_device.period_frames && written >= (uint64_t)first + audiod_device.period_frames; index++) {
		if (samples[index * 2U] != (int16_t)(500 + (int)index) || samples[index * 2U + 1U] != samples[index * 2U])
			wrong++;
	}
	check(wrong == 0U, what);
}

/* Mixes one period, noting when. */
static void
mix_period(
	void)
{
	/* The time first: the first period into a sink makes its converter, which takes a while. */
	mix_started = now_seconds();
	audiod_mix_period(&audiod_device, audiod_device.scratch);
}

/* Checks that the monitor's time is this much later than the last period's mixing, within 10 ms. */
static void
mix_time(
	const struct audiod_stream *monitor,
	double wanted,
	const char *what)
{
	double ahead;

	/* The pair's time from then. */
	ahead = (double)monitor->shm->played_time_ns / 1000000000.0 - mix_started;
	check(fabs(ahead - wanted) <= 0.01, what);
}

/* Registers a sink with 200 ms of latency as the daemon's, its ring sink_ring, and routes the media to it. */
static void
mix_sink(
	struct audiod_client *client,
	int far)
{
	struct audiod_route_set route;
	uint32_t id;
	int handled;

	/* The sink. */
	id = mix_endpoint(client, far, AUDIOD_KIND_SINK, AUDIOD_CLASS_HEADSET_MEDIA, 1U, "test:mix", &sink_ring);
	check(sink_ring.shm != NULL, "mix: the sink's ring");
	if (sink_ring.shm == NULL)
		exit(1);

	/* The media to it. */
	memset(&route, 0, sizeof(route));
	route.header.type = AUDIOD_ROUTE_SET;
	route.header.length = sizeof(route);
	route.header.serial = 2U;
	route.route = AUDIOD_ROUTE_MEDIA;
	route.output = id;
	handled = audiod_route_request(client, (const uint8_t *)&route, sizeof(route));
	check(handled, "mix: routed");
}

/* Registers an active 48 kHz stereo endpoint of the daemon's and maps its ring; returns its id. */
static uint32_t
mix_endpoint(
	struct audiod_client *client,
	int far,
	uint32_t kind,
	uint32_t endpoint_class,
	uint32_t group,
	const char *key,
	struct ring *ring)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct audiod_endpoint_add add;
	struct audiod_endpoint_added added;
	struct msghdr received;
	struct iovec vector;
	struct cmsghdr *cmsg;
	uint8_t input[4096];
	void *memory;
	ssize_t got;
	int handled;
	int fd;

	/* The events of the periods before are taken first, so that the endpoint's answer comes next. */
	do {
		got = recv(far, input, sizeof(input), MSG_DONTWAIT);
	} while (got > 0);

	/* The endpoint. */
	memset(&add, 0, sizeof(add));
	add.header.type = AUDIOD_ENDPOINT_ADD;
	add.header.length = sizeof(add);
	add.header.serial = 1U;
	add.kind = kind;
	add.endpoint_class = endpoint_class;
	add.group = group;
	add.format = AUDIOD_FORMAT_S16_LE;
	add.channels = 2U;
	add.rate = TEST_RATE;
	add.buffer_frames = 8192U;
	add.target_frames = SINK_TARGET;
	add.state = AUDIOD_ENDPOINT_ACTIVE;
	add.latency_us = SINK_LATENCY_US;
	snprintf(add.key, sizeof(add.key), "%s", key);
	snprintf(add.name, sizeof(add.name), "mix");
	handled = audiod_route_request(client, (const uint8_t *)&add, sizeof(add));

	/* Its answer, with the ring's descriptor. */
	memset(&added, 0, sizeof(added));
	memset(&received, 0, sizeof(received));
	vector.iov_base = &added;
	vector.iov_len = sizeof(added);
	received.msg_iov = &vector;
	received.msg_iovlen = 1;
	received.msg_control = control.space;
	received.msg_controllen = sizeof(control.space);
	got = recvmsg(far, &received, MSG_DONTWAIT);
	check(handled && got == (ssize_t)sizeof(added), "mix: an endpoint");
	check(added.header.type == AUDIOD_ENDPOINT_ADDED, "mix: an endpoint added");
	cmsg = NULL;
	if (got > 0)
		cmsg = CMSG_FIRSTHDR(&received);
	if (cmsg == NULL || cmsg->cmsg_type != SCM_RIGHTS)
		return 0U;

	/* The ring. */
	memcpy(&fd, CMSG_DATA(cmsg), sizeof(fd));
	memory = mmap(NULL, added.shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (memory == MAP_FAILED)
		return 0U;
	ring->shm = memory;
	ring->bytes = added.shm_bytes;

	/* Succeeded. */
	return added.id;
}

/*
 * Checks the monitor's time and the player's played position after a period
 * against what the sink's ring holds now, which is what is heard before
 * the period's end.
 */
static void
mix_sink_heard(
	struct audiod_stream *monitor,
	const struct audiod_stream *player,
	const struct ring *sink,
	const char *what)
{
	uint64_t fill;
	uint64_t taken;
	double behind;
	double heard;
	double ahead;
	double off;

	/* The last frame mixed is heard after the ring's fill and the latency. */
	fill = ring_written(sink) - ring_read(sink);
	behind = (double)fill + (double)SINK_LATENCY_FRAMES;
	ahead = (double)monitor->shm->played_time_ns / 1000000000.0 - mix_started;
	off = ahead - behind / (double)TEST_RATE;
	check(fabs(off) <= 0.01, what);
	if (fabs(off) > 0.01)
		printf("  the monitor's time is off by %.1f ms\n", off * 1000.0);

	/* What is heard now lies as far behind what was read, or nothing is heard yet. */
	taken = audiod_position_load(&player->shm->read_position, &player->shm->read_sequence);
	heard = (double)taken - behind;
	if (heard < 0.0)
		heard = 0.0;
	off = (double)player->shm->played_position - heard;
	check(fabs(off) <= SINK_SLACK, what);
	if (fabs(off) > SINK_SLACK)
		printf("  the played position is off by %.0f frames\n", off);

	/* The monitor's reader takes the period. */
	audiod_position_store(&monitor->shm->read_position, &monitor->shm->read_sequence, monitor->shm->write_position);
}

/* Mixes periods to the sink, which plays one between each, the player always having more. */
static void
mix_sink_periods(
	struct audiod_stream *monitor,
	struct audiod_stream *player,
	uint32_t count,
	const char *what)
{
	uint64_t taken;
	uint32_t index;

	/* Each period: played by the sink, written by the player, mixed. */
	for (index = 0U; index < count; index++) {
		taken = ring_read(&sink_ring) + audiod_device.period_frames;
		audiod_position_store(&sink_ring.shm->read_position, &sink_ring.shm->read_sequence, taken);
		player->shm->write_position += audiod_device.period_frames;
		mix_period();
		mix_sink_heard(monitor, player, &sink_ring, what);
	}
}

/* Sets a call, on the speaker without a headset, and checks the monitor's time is the device's. */
static void
mix_call(
	struct audiod_client *client,
	int far,
	const struct audiod_stream *monitor)
{
	struct audiod_call call;
	struct ring sink;
	struct ring source;
	double ahead;
	int handled;
	int flows;

	/* The far side's two endpoints and the call. */
	(void)mix_endpoint(client, far, AUDIOD_KIND_SINK, AUDIOD_CLASS_PHONE_CALL, 2U, "test:far-sink", &sink);
	(void)mix_endpoint(client, far, AUDIOD_KIND_SOURCE, AUDIOD_CLASS_PHONE_CALL, 2U, "test:far-source", &source);
	memset(&call, 0, sizeof(call));
	call.header.type = AUDIOD_CALL_SET;
	call.header.length = sizeof(call);
	call.header.serial = 3U;
	call.far_group = 2U;
	handled = audiod_route_request(client, (const uint8_t *)&call, sizeof(call));
	flows = audiod_route_call_flows();
	check(handled && flows, "mix: a call");

	/* The period is heard after what waits in the device's ring. */
	audiod_device.written = 4U * FAKE_FRAGMENT;
	audiod_device.consumed = FAKE_FRAGMENT;
	ahead = (double)((audiod_device.written + FAKE_FRAGMENT - audiod_device.consumed + audiod_device.lead_bytes) / 4U) / (double)TEST_RATE;
	mix_period();
	mix_time(monitor, ahead, "mix: the time into the device over a call");
}

/* Each HELLO is answered with the lower of its version and audiod's. */
static void
test_versions(
	void)
{
	static const uint32_t asked[] = { 0U, 1U, 2U, 3U, 9U };
	static const uint32_t agreed[] = { 1U, 1U, 2U, 3U, 3U };
	struct link link;
	uint32_t version;
	uint32_t index;

	/* Whole HELLOs. */
	for (index = 0U; index < sizeof(asked) / sizeof(asked[0]); index++) {
		version = link_open(&link, asked[index], sizeof(struct audiod_hello));
		check(version == agreed[index], "versions: the lower of the two");
		link_close(&link);
	}

	/* A short HELLO (the header only). */
	version = link_open(&link, 3U, sizeof(struct audiod_header));
	check(version == 1U, "versions: a short HELLO is version 1");
	link_close(&link);
}

/* A version 1 or 2 client has no monitor and no recording counts. */
static void
test_old_client(
	uint32_t version)
{
	struct link old;
	struct link other;
	struct ring ring;
	struct ring mic;
	struct audiod_recording_info info;
	uint32_t agreed;
	int error;
	int got;

	/* No monitor stream, with either length. */
	memset(&ring, 0, sizeof(ring));
	memset(&mic, 0, sizeof(mic));
	agreed = link_open(&old, version, sizeof(struct audiod_hello));
	check(agreed == version, "old: its own version");
	error = stream_make(&old, 1U, 2U, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create), &ring);
	check(error == EINVAL, "old: direction 2 is refused");
	error = stream_make(&old, 1U, 2U, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "old: direction 2 is refused (48 bytes)");

	/* Every bit of the mask, and then a recording elsewhere: no RECORDING_INFO. */
	error = subscribe(&old, 0xffffffffU);
	check(error == 0, "old: subscribed");
	got = link_find(&old, AUDIOD_RECORDING_INFO, 0U, &info, sizeof(info), 200);
	check(!got, "old: no counts at subscribing");
	(void)link_open(&other, 3U, sizeof(struct audiod_hello));
	error = stream_make(&other, 1U, AUDIOD_CAPTURE, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &mic);
	check(error == 0, "old: another's mic");
	error = stream_request(&other, AUDIOD_STREAM_START, 1U);
	check(error == 0, "old: another's mic starts");
	got = link_find(&old, AUDIOD_RECORDING_INFO, 0U, &info, sizeof(info), 300);
	check(!got, "old: no counts when a recording starts");

	/* Done. */
	ring_close(&mic);
	link_close(&other);
	link_close(&old);
}

/* What a monitor stream may be made of, and its requests. */
static void
test_create(
	void)
{
	struct link link;
	struct ring ring;
	int error;

	/* Only S16 stereo, with the 48-byte request and role 0, at a rate audiod takes. */
	memset(&ring, 0, sizeof(ring));
	(void)link_open(&link, 3U, sizeof(struct audiod_hello));
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create), &ring);
	check(error == EINVAL, "create: 40 bytes");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, AUDIOD_ROLE_ALERT, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "create: a role");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S32_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "create: S32");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_F32_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "create: F32");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 1U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "create: mono");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, 4000U, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EINVAL, "create: 4000 Hz");
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, 96000U, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == 0, "create: 96000 Hz");

	/* Its requests: volume taken, no drain. */
	error = stream_volume(&link, 1U, TEST_HALF_VOLUME);
	check(error == 0, "create: STREAM_VOLUME");
	error = stream_request(&link, AUDIOD_STREAM_DRAIN, 1U);
	check(error == EINVAL, "create: no DRAIN");
	error = stream_request(&link, AUDIOD_STREAM_START, 1U);
	check(error == 0, "create: START");
	error = stream_request(&link, AUDIOD_STREAM_STOP, 1U);
	check(error == 0, "create: STOP");
	error = stream_request(&link, AUDIOD_STREAM_FLUSH, 1U);
	check(error == 0, "create: FLUSH");
	error = stream_request(&link, AUDIOD_STREAM_DESTROY, 1U);
	check(error == 0, "create: DESTROY");
	ring_close(&ring);
	link_close(&link);
}

/* A monitor holds a half-volume stream as half its samples, whatever the device's volume is. */
static void
test_samples(
	uint32_t percent,
	uint32_t muted)
{
	const uint32_t count = TEST_RATE / 2U;
	struct link recorder;
	struct link player;
	struct ring monitor;
	struct ring playback;
	uint64_t written;
	uint32_t first;
	uint32_t index;
	uint32_t wrong;
	int16_t want;
	int16_t got_left;
	int16_t got_right;
	int error;

	/* A monitor at the device's rate, then half a second of tone at half volume. */
	memset(&monitor, 0, sizeof(monitor));
	memset(&playback, 0, sizeof(playback));
	(void)link_open(&recorder, 3U, sizeof(struct audiod_hello));
	(void)link_open(&player, 3U, sizeof(struct audiod_hello));
	error = device_volume(&player, percent, muted);
	check(error == 0, "samples: the device volume");
	error = stream_make(&recorder, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 2U * TEST_RATE, 0U, sizeof(struct audiod_stream_create2), &monitor);
	check(error == 0, "samples: a monitor");
	error = stream_make(&player, 1U, AUDIOD_PLAYBACK, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, TEST_RATE, 0U, sizeof(struct audiod_stream_create2), &playback);
	check(error == 0, "samples: a player");
	if (monitor.shm == NULL || playback.shm == NULL)
		return;
	ring_fill_tone(&playback, count);
	error = stream_volume(&player, 1U, TEST_HALF_VOLUME);
	check(error == 0, "samples: half volume");
	error = stream_request(&recorder, AUDIOD_STREAM_START, 1U);
	check(error == 0, "samples: the monitor starts");
	error = stream_request(&player, AUDIOD_STREAM_START, 1U);
	check(error == 0, "samples: the player starts");
	sleep_pumping(1.0);

	/* From the first sound on, every frame in order. */
	written = ring_written(&monitor);
	first = 0U;
	while (first < written && first < monitor.capacity && monitor.frames[first * 2U] == 0)
		first++;
	check(written >= (uint64_t)first + count, "samples: all of it recorded");
	wrong = 0U;
	for (index = 0U; index < count && written >= (uint64_t)first + count; index++) {
		want = tone_sample(index);
		got_left = monitor.frames[(first + index) * 2U];
		got_right = monitor.frames[(first + index) * 2U + 1U];
		if (abs(got_left - want / 2) > 1 || got_right != got_left)
			wrong++;
	}
	check(wrong == 0U, "samples: half the played samples");

	/* The device volume back. */
	error = device_volume(&player, 100U, 0U);
	check(error == 0, "samples: the volume back");
	ring_close(&monitor);
	ring_close(&playback);
	link_close(&player);
	link_close(&recorder);
}

/* A monitor at 44.1 kHz gets its own rate's samples and the same pitch. */
static void
test_rate(
	void)
{
	struct link recorder;
	struct link player;
	struct ring monitor;
	struct ring playback;
	uint64_t start;
	uint64_t end;
	uint64_t before;
	uint64_t index;
	double start_time;
	double end_time;
	double count;
	double first_crossing;
	double last_crossing;
	double crossing;
	double frequency;
	unsigned crossings;
	int previous;
	int value;
	int error;

	/* Three seconds of tone, recorded at 44.1 kHz. */
	memset(&monitor, 0, sizeof(monitor));
	memset(&playback, 0, sizeof(playback));
	(void)link_open(&recorder, 3U, sizeof(struct audiod_hello));
	(void)link_open(&player, 3U, sizeof(struct audiod_hello));
	error = stream_make(&recorder, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, 44100U, 4U * 44100U, 0U, sizeof(struct audiod_stream_create2), &monitor);
	check(error == 0, "rate: a monitor");
	error = stream_make(&player, 1U, AUDIOD_PLAYBACK, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 3U * TEST_RATE, 0U, sizeof(struct audiod_stream_create2), &playback);
	check(error == 0, "rate: a player");
	if (monitor.shm == NULL || playback.shm == NULL)
		return;
	ring_fill_tone(&playback, 3U * TEST_RATE);
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 1U);
	(void)stream_request(&player, AUDIOD_STREAM_START, 1U);
	sleep_pumping(0.3);

	/* Two seconds, measured from one period's arrival to another's. */
	before = ring_written(&monitor);
	while (ring_written(&monitor) == before)
		sleep_seconds(0.0002);
	start = ring_written(&monitor);
	start_time = now_seconds();
	sleep_pumping(2.0);
	before = ring_written(&monitor);
	while (ring_written(&monitor) == before)
		sleep_seconds(0.0002);
	end = ring_written(&monitor);
	end_time = now_seconds();
	count = (double)(end - start) - 44100.0 * (end_time - start_time);
	check(fabs(count) <= 942.0, "rate: 44100 frames a second, within a period");

	/* The pitch, from the upward zero crossings of the left channel. */
	crossings = 0U;
	first_crossing = 0.0;
	last_crossing = 0.0;
	previous = monitor.frames[start * 2U];
	for (index = start + 1U; index < end; index++) {
		value = monitor.frames[index * 2U];
		if (previous < 0 && value >= 0) {
			crossing = (double)(index - 1U) + (double)(-previous) / (double)(value - previous);
			if (crossings == 0U)
				first_crossing = crossing;
			last_crossing = crossing;
			crossings++;
		}
		previous = value;
	}
	frequency = 0.0;
	if (crossings > 1U)
		frequency = (double)(crossings - 1U) * 44100.0 / (last_crossing - first_crossing);
	check(fabs(frequency - TEST_TONE_HZ) <= 1.0, "rate: 440 Hz");
	ring_close(&monitor);
	ring_close(&playback);
	link_close(&player);
	link_close(&recorder);
}

/* The times while sound plays, the monitor at rest, and the time again when sound starts after it. */
static void
test_times(
	void)
{
	struct link recorder;
	struct link player;
	struct ring monitor;
	struct ring playback;
	uint64_t position;
	uint64_t last_position;
	uint64_t rest_position;
	uint64_t still_position;
	int64_t time_ns;
	int64_t last_time_ns;
	double error_seconds;
	double start;
	double heard;
	unsigned pairs;
	unsigned wrong;
	unsigned tries;
	int error;

	/* A monitor and a player of three seconds. */
	memset(&monitor, 0, sizeof(monitor));
	memset(&playback, 0, sizeof(playback));
	(void)link_open(&recorder, 3U, sizeof(struct audiod_hello));
	(void)link_open(&player, 3U, sizeof(struct audiod_hello));
	error = stream_make(&recorder, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 1U << 19, 0U, sizeof(struct audiod_stream_create2), &monitor);
	check(error == 0, "times: a monitor");
	error = stream_make(&player, 1U, AUDIOD_PLAYBACK, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 3U * TEST_RATE, 0U, sizeof(struct audiod_stream_create2), &playback);
	check(error == 0, "times: a player");
	if (monitor.shm == NULL || playback.shm == NULL)
		return;
	ring_fill_tone(&playback, 3U * TEST_RATE);
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 1U);
	(void)stream_request(&player, AUDIOD_STREAM_START, 1U);
	sleep_pumping(0.5);

	/* The last frame recorded is heard after what the sink has in its ring (looked at between two periods, both written). */
	ring_pair(&monitor, &last_position, &last_time_ns);
	for (tries = 0U; tries < 200U; tries++) {
		sleep_pumping(0.001);
		ring_pair(&monitor, &position, &time_ns);
		if (position != last_position)
			break;
	}
	sleep_pumping(0.005);
	ring_pair(&monitor, &position, &time_ns);
	error_seconds = (double)time_ns / 1000000000.0 - now_seconds();
	error_seconds -= (double)(ring_written(&sink_ring) - ring_read(&sink_ring)) / (double)TEST_RATE;
	check(fabs(error_seconds) <= 0.01, "times: the time is the sink's");

	/* Following pairs: the time moves as the position does (the sink's steps and audiod's waking are in it). */
	ring_pair(&monitor, &last_position, &last_time_ns);
	pairs = 0U;
	wrong = 0U;
	for (tries = 0U; tries < 500U && pairs < 20U; tries++) {
		sleep_pumping(0.002);
		ring_pair(&monitor, &position, &time_ns);
		if (position == last_position)
			continue;
		error_seconds = (double)(time_ns - last_time_ns) / 1000000000.0 - (double)(position - last_position) / (double)TEST_RATE;
		if (fabs(error_seconds) > 0.004)
			wrong++;
		last_position = position;
		last_time_ns = time_ns;
		pairs++;
	}
	check(pairs == 20U, "times: pairs come");
	check(wrong == 0U, "times: time and position agree");

	/* Playback stopped: after 5 s the device rests, whatever the monitor wants. */
	error = stream_request(&player, AUDIOD_STREAM_STOP, 1U);
	check(error == 0, "times: the player stops");
	for (tries = 0U; tries < 14U; tries++) {
		/* What audiod says is taken meanwhile: it drops a client whose socket is full. */
		sleep_pumping(0.5);
		link_drain(&recorder);
		link_drain(&player);
	}
	rest_position = ring_written(&monitor);
	sleep_pumping(0.5);
	still_position = ring_written(&monitor);
	check(rest_position == still_position, "times: a resting device records nothing");

	/* Started again: the first new frame is heard at the start. */
	start = now_seconds();
	error = stream_request(&player, AUDIOD_STREAM_START, 1U);
	check(error == 0, "times: the player starts again");
	sleep_pumping(0.5);
	ring_pair(&monitor, &position, &time_ns);
	check(position >= still_position + 10U * TEST_PERIOD, "times: recording again");
	heard = (double)time_ns / 1000000000.0 - (double)(position - still_position) / (double)TEST_RATE;
	check(fabs(heard - start) <= 0.1, "times: the time after the rest");
	ring_close(&monitor);
	ring_close(&playback);
	link_close(&player);
	link_close(&recorder);
}

/* The counts of running recordings, told when they change. */
static void
test_counts(
	void)
{
	struct link watcher;
	struct link recorder;
	struct ring first;
	struct ring second;
	struct ring monitor;
	struct audiod_recording_info info;
	uint64_t position;
	uint64_t written;
	int64_t time_ns;
	double age;
	int error;
	int good;
	int got;

	/* Subscribed: the counts as they stand, after DONE. */
	memset(&first, 0, sizeof(first));
	memset(&second, 0, sizeof(second));
	memset(&monitor, 0, sizeof(monitor));
	(void)link_open(&watcher, 3U, sizeof(struct audiod_hello));
	error = subscribe(&watcher, AUDIOD_SUBSCRIBE_RECORDING);
	check(error == 0, "counts: subscribed");
	good = recording_is(&watcher, 0U, 0U);
	check(good, "counts: (0,0) at subscribing");

	/* Two microphones and a monitor, one stopped. */
	(void)link_open(&recorder, 3U, sizeof(struct audiod_hello));
	error = stream_make(&recorder, 1U, AUDIOD_CAPTURE, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &first);
	check(error == 0, "counts: a mic");
	error = stream_make(&recorder, 2U, AUDIOD_CAPTURE, AUDIOD_FORMAT_S16_LE, 1U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &second);
	check(error == 0, "counts: another mic");
	error = stream_make(&recorder, 3U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &monitor);
	check(error == 0, "counts: a monitor");
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 1U);
	good = recording_is(&watcher, 1U, 0U);
	check(good, "counts: (1,0)");
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 2U);
	good = recording_is(&watcher, 2U, 0U);
	check(good, "counts: (2,0)");
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 3U);
	good = recording_is(&watcher, 2U, 1U);
	check(good, "counts: (2,1)");

	/* The microphone's pair: its position and the time it came. */
	sleep_pumping(0.3);
	if (first.shm != NULL) {
		ring_pair(&first, &position, &time_ns);
		written = ring_written(&first);
		age = now_seconds() - (double)time_ns / 1000000000.0;
		check(position > 0U && position <= written && written - position <= TEST_PERIOD, "counts: the mic's position");
		check(age >= -0.001 && age <= 0.1, "counts: the mic's time");
	}

	/* Stopped, and changes that change no count. */
	(void)stream_request(&recorder, AUDIOD_STREAM_STOP, 1U);
	good = recording_is(&watcher, 1U, 1U);
	check(good, "counts: (1,1)");
	(void)stream_volume(&recorder, 3U, TEST_HALF_VOLUME);
	(void)stream_request(&recorder, AUDIOD_STREAM_STOP, 1U);
	got = link_find(&watcher, AUDIOD_RECORDING_INFO, 0U, &info, sizeof(info), 300);
	check(!got, "counts: nothing when unchanged");

	/* The client goes: everything stops. */
	link_close(&recorder);
	good = recording_is(&watcher, 0U, 0U);
	check(good, "counts: (0,0) when the client goes");
	got = link_find(&watcher, AUDIOD_RECORDING_INFO, 0U, &info, sizeof(info), 300);
	check(!got, "counts: nothing after it");
	ring_close(&first);
	ring_close(&second);
	ring_close(&monitor);
	link_close(&watcher);
}

/* A monitor nobody reads loses sound and holds nobody else up; broken positions end only its stream. */
static void
test_slow_reader(
	void)
{
	struct link recorder;
	struct link player;
	struct ring monitor;
	struct ring playback;
	uint32_t middle_overruns;
	uint32_t overruns;
	uint32_t underruns;
	uint64_t before;
	uint64_t after;
	uint64_t written;
	uint64_t still;
	unsigned tick;
	int error;

	/* A small monitor ring and twelve seconds of playback. */
	memset(&monitor, 0, sizeof(monitor));
	memset(&playback, 0, sizeof(playback));
	(void)link_open(&recorder, 3U, sizeof(struct audiod_hello));
	(void)link_open(&player, 3U, sizeof(struct audiod_hello));
	error = stream_make(&recorder, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 4096U, 0U, sizeof(struct audiod_stream_create2), &monitor);
	check(error == 0, "slow: a monitor");
	error = stream_make(&player, 1U, AUDIOD_PLAYBACK, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 12U * TEST_RATE, 0U, sizeof(struct audiod_stream_create2), &playback);
	check(error == 0, "slow: a player");
	if (monitor.shm == NULL || playback.shm == NULL)
		return;
	ring_fill_tone(&playback, 12U * TEST_RATE);
	(void)stream_request(&recorder, AUDIOD_STREAM_START, 1U);
	(void)stream_request(&player, AUDIOD_STREAM_START, 1U);
	sleep_pumping(1.0);

	/* Ten seconds without reading the ring (the sockets' events are taken). */
	before = ring_read(&playback);
	middle_overruns = 0U;
	for (tick = 0U; tick < 100U; tick++) {
		sleep_pumping(0.1);
		link_drain(&recorder);
		link_drain(&player);
		if (tick == 49U)
			middle_overruns = monitor.shm->overruns;
	}
	after = ring_read(&playback);
	overruns = monitor.shm->overruns;
	underruns = playback.shm->underruns;
	check(middle_overruns > 0U && overruns > middle_overruns, "slow: overruns");
	check(underruns == 0U, "slow: no underrun for the player");
	check(after - before >= 10U * TEST_RATE - 4U * TEST_PERIOD, "slow: the player went on");

	/* A read position past the write ends the monitor alone. */
	written = ring_written(&monitor);
	audiod_position_store(&monitor.shm->read_position, &monitor.shm->read_sequence, written + 100U);
	sleep_pumping(0.2);
	written = ring_written(&monitor);
	audiod_position_store(&monitor.shm->read_position, &monitor.shm->read_sequence, written);
	before = ring_read(&playback);
	sleep_pumping(0.3);
	still = ring_written(&monitor);
	after = ring_read(&playback);
	check(still == written, "slow: a broken monitor stops");
	check(after > before, "slow: and the player goes on");
	link_drain(&recorder);
	link_drain(&player);
	ring_close(&monitor);
	ring_close(&playback);
	link_close(&player);
	link_close(&recorder);
}

/* With another user's seat: no monitor, and the microphone as before. */
static void
test_denied(
	void)
{
	struct link link;
	struct ring ring;
	int error;

	/* Refused, then a microphone. */
	memset(&ring, 0, sizeof(ring));
	(void)link_open(&link, 3U, sizeof(struct audiod_hello));
	error = stream_make(&link, 1U, AUDIOD_MONITOR, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == EACCES, "denied: no monitor");
	error = stream_make(&link, 2U, AUDIOD_CAPTURE, AUDIOD_FORMAT_S16_LE, 2U, TEST_RATE, 0U, 0U, sizeof(struct audiod_stream_create2), &ring);
	check(error == 0, "denied: the microphone as before");
	ring_close(&ring);
	link_close(&link);
}
