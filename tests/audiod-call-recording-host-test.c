/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of who audiod lets record while a call is set: the real main.c,
 * route.c, mix.c and device.c in one process, without a device, and clients
 * made here, each with the user it is said to be.  A recording another user
 * started before the call stops as the call is set and cannot be started
 * again until the call is over; the seat's user keeps recording; and
 * playback is left alone.
 *
 *   sh tests/audiod-call-recording-host-test.sh
 */

#define main audiod_main
#include "userland/base/audiod/main.c"
#undef main

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The users: the seat's, another one and the Bluetooth daemon's. */
#define TEST_SEAT		7001U
#define TEST_OTHER		7002U
#define TEST_BLUETOOTH		7003U

/* The streams and the call's group. */
#define TEST_CAPTURE		1U
#define TEST_PLAYBACK		2U
#define TEST_GROUP		7U

/* The clients. */
static struct audiod_client test_seat;
static struct audiod_client test_other;
static struct audiod_client test_daemon;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void check(int passed, const char *what);
static void client_make(struct audiod_client *client, unsigned uid);
static void request(struct audiod_client *client, void *message, uint32_t length, uint32_t type, uint32_t stream);
static void stream_make(struct audiod_client *client, uint32_t stream, uint32_t direction);
static void stream_ask(struct audiod_client *client, uint32_t stream, uint32_t type);
static int stream_runs(struct audiod_client *client, uint32_t stream);
static void endpoint_add(uint32_t kind);

/* Runs the scenario. */
int
main(
	void)
{
	struct audiod_call call;
	struct audiod_header clear;
	uint32_t captures;
	uint32_t monitors;

	/* The seat's and the daemon's users, before the routes are made. */
	(void)setenv("AUDIOD_TEST_SEAT_UID", "7001", 1);
	(void)setenv("AUDIOD_TEST_BLUETOOTH_UID", "7003", 1);

	/* An audiod without a device. */
	audiod_device.dsp = -1;
	audiod_device.capture_dsp = -1;
	audiod_device.rate = 48000U;
	audiod_device.capture_rate = 48000U;
	audiod_device.channels = 2U;
	audiod_device.capture_channels = 2U;
	audiod_device.period_frames = 1024U;
	audiod_device.capture_period_frames = 1024U;
	audiod_route_init();

	/* The three clients. */
	client_make(&test_seat, TEST_SEAT);
	client_make(&test_other, TEST_OTHER);
	client_make(&test_daemon, TEST_BLUETOOTH);

	/* Without a call anyone records. */
	stream_make(&test_seat, TEST_CAPTURE, AUDIOD_CAPTURE);
	stream_make(&test_other, TEST_CAPTURE, AUDIOD_CAPTURE);
	stream_make(&test_other, TEST_PLAYBACK, AUDIOD_PLAYBACK);
	stream_ask(&test_seat, TEST_CAPTURE, AUDIOD_STREAM_START);
	stream_ask(&test_other, TEST_CAPTURE, AUDIOD_STREAM_START);
	stream_ask(&test_other, TEST_PLAYBACK, AUDIOD_STREAM_START);
	check(stream_runs(&test_seat, TEST_CAPTURE), "the seat records before the call");
	check(stream_runs(&test_other, TEST_CAPTURE), "another user records before the call");

	/* The call is set by the daemon that has the phone's two ends. */
	endpoint_add(AUDIOD_KIND_SINK);
	endpoint_add(AUDIOD_KIND_SOURCE);
	memset(&call, 0, sizeof(call));
	call.far_group = TEST_GROUP;
	request(&test_daemon, &call, sizeof(call), AUDIOD_CALL_SET, 0U);
	check(!audiod_route_capture_allowed(&test_other), "the call is set");

	/* The other user's recording stopped; the seat's and the playback go on. */
	check(!stream_runs(&test_other, TEST_CAPTURE), "another user's recording stops as the call is set");
	check(stream_runs(&test_seat, TEST_CAPTURE), "the seat's recording goes on");
	check(stream_runs(&test_other, TEST_PLAYBACK), "another user's playback goes on");
	recording_count(&captures, &monitors);
	check(captures == 1U, "one recording is counted in the call");

	/* Started again, it is refused. */
	stream_ask(&test_other, TEST_CAPTURE, AUDIOD_STREAM_START);
	check(!stream_runs(&test_other, TEST_CAPTURE), "another user's recording does not start in the call");
	stream_ask(&test_seat, TEST_CAPTURE, AUDIOD_STREAM_STOP);
	stream_ask(&test_seat, TEST_CAPTURE, AUDIOD_STREAM_START);
	check(stream_runs(&test_seat, TEST_CAPTURE), "the seat's recording starts in the call");

	/* After the call it starts when its client asks. */
	memset(&clear, 0, sizeof(clear));
	request(&test_daemon, &clear, sizeof(clear), AUDIOD_CALL_CLEAR, 0U);
	check(!stream_runs(&test_other, TEST_CAPTURE), "the call's end starts nothing by itself");
	stream_ask(&test_other, TEST_CAPTURE, AUDIOD_STREAM_START);
	check(stream_runs(&test_other, TEST_CAPTURE), "another user records again after the call");

	/* The result. */
	printf("audiod-call-recording: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	/* Counted; a failure is named. */
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

/* Puts a client of a user on audiod's list, its answers into a pair of sockets nobody reads. */
static void
client_make(
	struct audiod_client *client,
	unsigned uid)
{
	int pair[2];
	int error;

	/* The pair, big enough for the few answers. */
	error = socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair);
	if (error != 0) {
		perror("socketpair");
		exit(2);
	}

	/* A version 3 client whose user is known. */
	memset(client, 0, sizeof(*client));
	client->fd = pair[0];
	client->version = AUDIOD_PROTOCOL_VERSION;
	client->uid = (uid_t)uid;
	client->uid_known = 1;
	client->next = audiod_clients;
	audiod_clients = client;
}

/* Gives audiod one request of a client, as if it had been read. */
static void
request(
	struct audiod_client *client,
	void *message,
	uint32_t length,
	uint32_t type,
	uint32_t stream)
{
	struct audiod_header *header;

	/* Its header, then the request. */
	header = message;
	header->length = length;
	header->type = type;
	header->stream = stream;
	header->serial = 1U;
	handle_message(client, message, length);
}

/* Makes a 48 kHz stereo stream of a direction. */
static void
stream_make(
	struct audiod_client *client,
	uint32_t stream,
	uint32_t direction)
{
	struct audiod_stream_create create;
	struct audiod_stream *made;

	/* The request. */
	memset(&create, 0, sizeof(create));
	create.direction = direction;
	create.format = AUDIOD_FORMAT_S16_LE;
	create.channels = 2U;
	create.rate = 48000U;
	create.buffer_frames = 4096U;
	request(client, &create, sizeof(create), AUDIOD_STREAM_CREATE, stream);

	/* It is there. */
	made = find_stream(client, stream);
	check(made != NULL, "a stream is made");
}

/* Asks for a stream's start or stop. */
static void
stream_ask(
	struct audiod_client *client,
	uint32_t stream,
	uint32_t type)
{
	struct audiod_header header;

	/* The header alone. */
	memset(&header, 0, sizeof(header));
	request(client, &header, sizeof(header), type, stream);
}

/* Tells whether a stream runs, in audiod and in what its client reads. */
static int
stream_runs(
	struct audiod_client *client,
	uint32_t stream)
{
	struct audiod_stream *found;

	/* The stream. */
	found = find_stream(client, stream);
	if (found == NULL)
		return 0;

	/* Both say the same. */
	check((found->running != 0U) == (found->shm->state == AUDIOD_STATE_RUNNING), "the ring's state is audiod's");

	/* Succeeded or not. */
	return found->running != 0U;
}

/* Registers one end of the phone's voice. */
static void
endpoint_add(
	uint32_t kind)
{
	struct audiod_endpoint_add add;

	/* A phone's end, not streaming yet. */
	memset(&add, 0, sizeof(add));
	add.kind = kind;
	add.endpoint_class = AUDIOD_CLASS_PHONE_CALL;
	add.group = TEST_GROUP;
	add.format = AUDIOD_FORMAT_S16_LE;
	add.channels = 2U;
	add.rate = 48000U;
	add.buffer_frames = 4800U;
	add.target_frames = 1920U;
	add.state = AUDIOD_ENDPOINT_DORMANT;
	snprintf(add.key, sizeof(add.key), "test:call");
	snprintf(add.name, sizeof(add.name), "test call");
	request(&test_daemon, &add, sizeof(add), AUDIOD_ENDPOINT_ADD, 0U);
}
