/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * audiod: mixes the sound of its clients and hands out what the device
 * records.
 *
 * One thread, one poll loop: the listening socket, each client, and the
 * sound device.  Sound is exchanged in shared memory; the socket carries
 * requests, their answers and a few events.
 */

#include "userland/base/audiod/audiod.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define AUDIOD_POLL_MAX		68U
#define AUDIOD_CLIENT_MAX	64U

/* The most streams one client has at a time. */
#define AUDIOD_STREAMS_MAX	32U

/* The connections kept for root and the Bluetooth daemon: others take at most the rest. */
#define AUDIOD_CLIENT_RESERVED	8U

struct audiod_client *audiod_clients;
struct audiod_device audiod_device;
sigjmp_buf audiod_bus_jump;
volatile int audiod_bus_armed;

static int listener = -1;
static unsigned client_count;
static unsigned shm_counter;

/* The shared memory whose first page takes the place of a stream's lost one, or -1 without it. */
static int spare_fd = -1;

static void bus_error(int signal_number, siginfo_t *info, void *context);
static int stream_page_replace(uintptr_t address);
static int listen_socket(void);
static void accept_client(void);
static void read_client(struct audiod_client *client);
static void handle_message(struct audiod_client *client, const uint8_t *bytes, uint32_t length);
static void send_message(struct audiod_client *client, void *message, uint32_t length, int fd);
static void send_result(struct audiod_client *client, const struct audiod_header *request, int error);
static struct audiod_stream *find_stream(struct audiod_client *client, uint32_t id);
static int create_stream(struct audiod_client *client, const struct audiod_stream_create *request, int *fd);
static void destroy_stream(struct audiod_client *client, struct audiod_stream *stream);
static void drop_client(struct audiod_client *client);
static void reap_clients(void);
static void broadcast_volume(void);
static void recording_count(uint32_t *captures, uint32_t *monitors);
static void recording_send(struct audiod_client *client, uint32_t captures, uint32_t monitors);
static int peer_uid(int fd, uid_t *uid);

/* Sends one message to a client (route.c's way to send_message). */
void
audiod_send(
	struct audiod_client *client,
	void *message,
	uint32_t length,
	int fd)
{
	/* The same sending. */
	send_message(client, message, length, fd);
}

/* Answers a request with DONE or ERROR (route.c's way to send_result). */
void
audiod_send_result(
	struct audiod_client *client,
	const struct audiod_header *request,
	int error)
{
	/* The same answer. */
	send_result(client, request, error);
}

/* Reports the monotonic time in nanoseconds. */
int64_t
audiod_now_ns(
	void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/* Sends an event about a stream to its client. */
void
audiod_send_event(
	struct audiod_stream *stream,
	uint32_t type,
	uint32_t count)
{
	struct audiod_event event;

	memset(&event, 0, sizeof(event));
	event.header.type = type;
	event.header.length = sizeof(event);
	event.header.stream = stream->id;
	event.header.serial = type == AUDIOD_DRAINED ? count : 0U;
	event.count = count;
	send_message(stream->client, &event, sizeof(event), -1);
}

int
main(
	void)
{
	struct pollfd fds[AUDIOD_POLL_MAX];
	struct audiod_client *clients[AUDIOD_POLL_MAX];
	struct audiod_client *client;
	struct sigaction action;
	struct audiod_shm_header *spare;
	size_t spare_bytes;
	unsigned count;
	unsigned index;
	short events;
	int device_slot;
	int device_fd;
	int capture_slot;
	int capture_fd;
	int events_slot;
	int events_fd;
	int timeout;
	int route_timeout;
	int lost_error;
	int error;

	/* A client that goes away must not end audiod with SIGPIPE. */
	signal(SIGPIPE, SIG_IGN);

	/* The page for a stream's lost one, made while there is memory for it. */
	error = audiod_shm_make(AUDIOD_FORMAT_S16_LE, 1U, 8000U, 1U, 0U, &spare_fd, &spare, &spare_bytes);
	if (error != 0)
		spare_fd = -1;

	/* A fault in a stream's shared memory ends the stream, not audiod. */
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = bus_error;
	action.sa_flags = SA_SIGINFO;
	sigemptyset(&action.sa_mask);
	sigaction(SIGBUS, &action, NULL);

	if (audiod_device_open(&audiod_device) != 0) {
		fprintf(stderr, "audiod: cannot allocate the device buffers\n");
		return 1;
	}
	audiod_route_init();
	if (listen_socket() != 0)
		return 1;

	/*
	 * The system log says what the device is, with the format, which tells
	 * how often the device wakes audiod.  The console does not: the device
	 * may take longer to open than the login prompt to come.
	 */
	openlog("audiod", LOG_PID, LOG_DAEMON);
	syslog(LOG_INFO, "%s, format 0x%x, %u channels, %u Hz, %u frames a period, %s",
	    audiod_device.dsp >= 0 ? "/dev/dsp0" : "no device",
	    (unsigned)audiod_device.format, (unsigned)audiod_device.channels,
	    audiod_device.rate, audiod_device.period_frames,
	    audiod_device.map != NULL ? "mmap" : "write");

	for (;;) {
		/* Waits on the listener, the device and every client. */
		count = 0;
		fds[count].fd = listener;
		fds[count].events = POLLIN;
		clients[count++] = NULL;
		device_slot = -1;
		device_fd = audiod_device_fd(&audiod_device, &events);
		if (device_fd >= 0) {
			device_slot = (int)count;
			fds[count].fd = device_fd;
			fds[count].events = events;
			clients[count++] = NULL;
		}
		capture_slot = -1;
		capture_fd = audiod_device_capture_fd(&audiod_device, &events);
		if (capture_fd >= 0) {
			capture_slot = (int)count;
			fds[count].fd = capture_fd;
			fds[count].events = events;
			clients[count++] = NULL;
		}
		events_slot = -1;
		events_fd = audiod_route_events_fd();
		if (events_fd >= 0) {
			events_slot = (int)count;
			fds[count].fd = events_fd;
			fds[count].events = POLLIN;
			clients[count++] = NULL;
		}
		for (client = audiod_clients; client != NULL && count < AUDIOD_POLL_MAX;
		     client = client->next) {
			fds[count].fd = client->fd;
			fds[count].events = POLLIN;
			clients[count++] = client;
		}
		for (index = 0; index < count; index++)
			fds[index].revents = 0;

		/* The device's next period, or an endpoint's deadline, whichever is first. */
		timeout = audiod_device_timeout_ms(&audiod_device);
		route_timeout = audiod_route_timeout_ms(audiod_now_ns());
		if (route_timeout >= 0 && (timeout < 0 || route_timeout < timeout))
			timeout = route_timeout;
		if (poll(fds, count, timeout) < 0 &&
		    errno != EINTR)
			return 1;

		/* A device whose hardware went away (pulled out) is let go of first. */
		lost_error = 0;
		if (device_slot >= 0 && (fds[device_slot].revents & (POLLHUP | POLLERR)) != 0) {
			fds[device_slot].revents = 0;
			lost_error = audiod_route_device_lost(audiod_device.unit);
		}
		if (lost_error == 0 && capture_slot >= 0 && (fds[capture_slot].revents & (POLLHUP | POLLERR)) != 0) {
			fds[capture_slot].revents = 0;
			lost_error = audiod_route_device_lost(audiod_device.capture_unit);
		}
		if (lost_error != 0) {
			fprintf(stderr, "audiod: cannot allocate the device buffers\n");
			return 1;
		}

		/* A sound device plugged in or pulled out. */
		if (events_slot >= 0 && fds[events_slot].revents != 0)
			audiod_route_events();

		/* The device first, so that a client's new request sees current positions. */
		audiod_device_service(&audiod_device,
		    (device_slot >= 0 ? fds[device_slot].revents : 0) |
		    (capture_slot >= 0 ? fds[capture_slot].revents : 0));
		if ((fds[0].revents & POLLIN) != 0)
			accept_client();
		for (index = 0; index < count; index++) {
			if (clients[index] != NULL && fds[index].revents != 0)
				read_client(clients[index]);
		}
		reap_clients();

		/* Who subscribed to the recordings hears of a change once a turn. */
		audiod_recording_tell();

		/* The endpoints the routes use, opened and closed. */
		audiod_route_tick(audiod_now_ns());
	}
}

/* Ends the stream whose shared memory faults: left at once where its sound is moved, its access done again elsewhere. */
static void
bus_error(
	int signal_number,
	siginfo_t *info,
	void *context)
{
	int error;

	/* Only for an access of audiod's own (a sent signal's code is not above 0). */
	(void)signal_number;
	(void)context;
	if (info->si_code > 0) {
		if (audiod_bus_armed)
			siglongjmp(audiod_bus_jump, 1);

		/* A stream's memory has a page there now. */
		error = stream_page_replace((uintptr_t)info->si_addr);
		if (error == 0)
			return;
	}

	/* Anything else ends audiod. */
	signal(SIGBUS, SIG_DFL);
	raise(SIGBUS);
}

/*
 * Ends the stream whose shared memory holds an address, with a page of
 * audiod's own there until the stream is unmapped: the spare one, which
 * needs no more memory, or else a new one.  Returns 0, or -1 when no stream
 * has the address or there is no page.
 */
static int
stream_page_replace(
	uintptr_t address)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	uintptr_t page_bytes;
	void *page;

	/* The stream that has the address. */
	stream = NULL;
	for (client = audiod_clients; client != NULL && stream == NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (address - (uintptr_t)stream->shm < stream->shm_bytes)
				break;
		}
	}

	/* None has it. */
	if (stream == NULL)
		return -1;

	/* No longer played or recorded, and the page. */
	stream->broken = 1;
	page_bytes = (uintptr_t)sysconf(_SC_PAGESIZE);
	address &= ~(page_bytes - 1U);
	page = MAP_FAILED;
	if (spare_fd >= 0)
		page = mmap((void *)address, page_bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, spare_fd, 0);
	if (page == MAP_FAILED)
		page = mmap((void *)address, page_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (page == MAP_FAILED)
		return -1;

	/* Succeeded: the access can be done again. */
	return 0;
}

/* Listens on /run/audiod.sock, which everyone may use. */
static int
listen_socket(
	void)
{
	struct sockaddr_un address;
	const char *path;
#ifdef AUDIOD_HOST_TEST
	const char *test_path;
#endif

	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	if (listener < 0) {
		perror("audiod: socket");
		return -1;
	}
	path = AUDIOD_SOCKET_PATH;
#ifdef AUDIOD_HOST_TEST
	/* A host test's own socket (compiled in only there). */
	test_path = getenv("AUDIOD_TEST_SOCKET");
	if (test_path != NULL)
		path = test_path;
#endif
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	unlink(path);
	if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    listen(listener, 16) != 0) {
		perror("audiod: socket");
		return -1;
	}
	(void)chmod(path, 0666);
	(void)fcntl(listener, F_SETFL, O_NONBLOCK);
	return 0;
}

/* Accepts one client. */
static void
accept_client(
	void)
{
	struct audiod_client *client;
	unsigned limit;
	uid_t uid;
	int known;
	int error;
	int fd;

	fd = accept(listener, NULL, NULL);
	if (fd < 0)
		return;

	/* Who it is: the routes' permissions, and the connections kept for root and the daemon. */
	uid = (uid_t)-1;
	error = peer_uid(fd, &uid);
	known = error == 0;
	limit = AUDIOD_CLIENT_MAX - AUDIOD_CLIENT_RESERVED;
	if (known && uid == 0)
		limit = AUDIOD_CLIENT_MAX;
	if (client_count >= limit) {
		close(fd);
		return;
	}
	client = calloc(1, sizeof(*client));
	if (client == NULL) {
		close(fd);
		return;
	}
	(void)fcntl(fd, F_SETFL, O_NONBLOCK);
	client->fd = fd;
	client->version = AUDIOD_PROTOCOL_VERSION_1;
	client->uid = uid;
	client->uid_known = known;
	client->next = audiod_clients;
	audiod_clients = client;
	client_count++;
}

/* Reads what a client sent and handles each whole message. */
static void
read_client(
	struct audiod_client *client)
{
	struct audiod_header header;
	ssize_t count;
	size_t offset;

	count = recv(client->fd, client->input + client->input_used,
	    sizeof(client->input) - client->input_used, 0);
	if (count <= 0) {
		if (count == 0 || (errno != EAGAIN && errno != EINTR))
			client->dead = 1;
		return;
	}
	client->input_used += (size_t)count;

	/* A message that claims an impossible length ends the client. */
	offset = 0;
	while (client->input_used - offset >= sizeof(header)) {
		memcpy(&header, client->input + offset, sizeof(header));
		if (header.length < sizeof(header) ||
		    header.length > AUDIOD_MESSAGE_MAX) {
			client->dead = 1;
			return;
		}
		if (client->input_used - offset < header.length)
			break;
		handle_message(client, client->input + offset, header.length);
		offset += header.length;
	}
	memmove(client->input, client->input + offset, client->input_used - offset);
	client->input_used -= offset;
}

/* Carries out one request. */
static void
handle_message(
	struct audiod_client *client,
	const uint8_t *bytes,
	uint32_t length)
{
	union {
		struct audiod_header header;
		struct audiod_hello hello;
		struct audiod_stream_create create;
		struct audiod_stream_create2 create2;
		struct audiod_volume volume;
		struct audiod_subscribe subscribe;
		struct audiod_format_set format_set;
	} request;
	uint32_t role;
	int endpoint;
	int handled;
	int allowed;
	struct audiod_welcome welcome;
	struct audiod_stream_created created;
	struct audiod_stream *stream;
	uint32_t captures;
	uint32_t monitors;
	int error;
	int fd;

	memset(&request, 0, sizeof(request));
	memcpy(&request, bytes, length < sizeof(request) ? length : sizeof(request));
	stream = find_stream(client, request.header.stream);
	error = 0;

	/* Version 2's endpoints and routes. */
	handled = audiod_route_request(client, bytes, length);
	if (handled)
		return;

	/* The streams' and the device's requests. */

	switch (request.header.type) {
	case AUDIOD_HELLO:
		/* The version both speak: the client's, at most audiod's; a short HELLO or 0 is version 1. */
		client->version = AUDIOD_PROTOCOL_VERSION_1;
		if (length >= sizeof(request.hello) && request.hello.version >= AUDIOD_PROTOCOL_VERSION_2)
			client->version = request.hello.version;

		/* Never more than audiod's. */
		if (client->version > AUDIOD_PROTOCOL_VERSION)
			client->version = AUDIOD_PROTOCOL_VERSION;
		memset(&welcome, 0, sizeof(welcome));
		welcome.header.type = AUDIOD_WELCOME;
		welcome.header.length = sizeof(welcome);
		welcome.header.serial = request.header.serial;
		welcome.version = client->version;
		welcome.device = audiod_route_output_exists();
		welcome.format = audiod_device.format;
		welcome.channels = audiod_device.channels;
		welcome.rate = audiod_device.rate;
		welcome.period_frames = audiod_device.period_frames;
		send_message(client, &welcome, sizeof(welcome), -1);
		return;

	case AUDIOD_STREAM_CREATE:
		/* Version 1's request (media), or version 2's with its role. */
		role = AUDIOD_ROLE_MEDIA;
		if (length == sizeof(request.create2) && client->version >= AUDIOD_PROTOCOL_VERSION_2) {
			role = request.create2.role;
			if (role > AUDIOD_ROLE_ALERT || request.create2.reserved != 0U) {
				error = EINVAL;
				break;
			}
		} else if (length != sizeof(request.create)) {
			error = EINVAL;
			break;
		}
		if (stream != NULL) {
			error = EEXIST;
			break;
		}

		/* A monitor records what everyone plays: version 3's 48-byte request without a role, from the seat's user or root. */
		if (request.create.direction == AUDIOD_MONITOR) {
			if (client->version < AUDIOD_PROTOCOL_VERSION_3 ||
			    length != sizeof(request.create2) || role != AUDIOD_ROLE_MEDIA) {
				error = EINVAL;
				break;
			}

			/* The seat's user or root alone. */
			allowed = audiod_route_monitor_allowed(client);
			if (!allowed) {
				error = EACCES;
				break;
			}
		}

		/* While a call is set, recording is the seat's. */
		if (request.create.direction == AUDIOD_CAPTURE) {
			allowed = audiod_route_capture_allowed(client);
			if (!allowed) {
				error = EACCES;
				break;
			}
		}
		error = create_stream(client, &request.create, &fd);
		if (error != 0)
			break;
		stream = find_stream(client, request.header.stream);
		stream->role = role;
		memset(&created, 0, sizeof(created));
		created.header.type = AUDIOD_STREAM_CREATED;
		created.header.length = sizeof(created);
		created.header.serial = request.header.serial;
		created.header.stream = request.header.stream;
		created.shm_bytes = (uint32_t)stream->shm_bytes;
		created.capacity_frames = stream->capacity_frames;
		send_message(client, &created, sizeof(created), fd);
		close(fd);
		return;

	case AUDIOD_STREAM_START:
		if (stream == NULL) {
			error = ENOENT;
			break;
		}

		/* A stream made before the call may not record the call's microphone either. */
		if (stream->direction == AUDIOD_CAPTURE) {
			allowed = audiod_route_capture_allowed(client);
			if (!allowed) {
				error = EACCES;
				break;
			}
		}

		/* Starts from where its ring is. */
		if (!stream->running) {
			audiod_stream_rates(stream, &audiod_device);
			stream->last_request = stream->direction == AUDIOD_PLAYBACK ?
			    stream->shm->read_position : stream->shm->write_position;

			/* Started again after a stop: a hold since its output was lost ends. */
			audiod_route_stream_started(stream);
		}
		stream->running = 1;
		stream->draining = 0;
		stream->shm->state = AUDIOD_STATE_RUNNING;
		if (stream->direction == AUDIOD_CAPTURE)
			audiod_device_start_capture(&audiod_device);
		break;

	case AUDIOD_STREAM_STOP:
		if (stream == NULL) {
			error = ENOENT;
			break;
		}
		stream->running = 0;
		stream->draining = 0;
		stream->shm->state = AUDIOD_STATE_STOPPED;
		break;

	case AUDIOD_STREAM_DRAIN:
		if (stream == NULL || stream->direction != AUDIOD_PLAYBACK) {
			error = stream == NULL ? ENOENT : EINVAL;
			break;
		}

		/* Answered with DRAINED once the device has played everything. */
		if (!stream->running) {
			audiod_stream_rates(stream, &audiod_device);
			stream->running = 1;
		}
		stream->draining = 1;
		stream->drain_target = 0;
		stream->drain_serial = request.header.serial;
		stream->shm->state = AUDIOD_STATE_DRAINING;
		return;

	case AUDIOD_STREAM_FLUSH:
		if (stream == NULL) {
			error = ENOENT;
			break;
		}
		/*
		 * Playback drops what is queued.  The read position of a capture
		 * stream belongs to the client, which drops what it has not read
		 * by moving it; audiod only starts its conversion afresh.
		 */
		if (stream->direction == AUDIOD_PLAYBACK) {
			audiod_position_store(&stream->shm->read_position,
			    &stream->shm->read_sequence,
			    audiod_position_load(&stream->shm->write_position,
			    &stream->shm->write_sequence));
			stream->last_request = stream->shm->read_position;
		}
		audiod_stream_rates(stream, &audiod_device);
		break;

	case AUDIOD_STREAM_VOLUME:
		if (stream == NULL || length != sizeof(request.volume)) {
			error = stream == NULL ? ENOENT : EINVAL;
			break;
		}
		if (request.volume.left > AUDIOD_VOLUME_UNITY * 4U ||
		    request.volume.right > AUDIOD_VOLUME_UNITY * 4U) {
			error = EINVAL;
			break;
		}
		stream->volume_left = request.volume.left;
		stream->volume_right = request.volume.right;
		stream->muted = request.volume.muted != 0;
		break;

	case AUDIOD_STREAM_DESTROY:
		if (stream == NULL) {
			error = ENOENT;
			break;
		}
		destroy_stream(client, stream);
		break;

	case AUDIOD_DEVICE_VOLUME:
		/* A whole request, 0..100 on each channel. */
		if (length != sizeof(request.volume) ||
		    request.volume.left > 100U || request.volume.right > 100U) {
			error = EINVAL;
			break;
		}

		/* The volume of the output the keys act on (a call's, a headset's), or the device's; told to every subscriber. */
		endpoint = audiod_route_volume_set(request.volume.left,
		    request.volume.right, request.volume.muted != 0);
		if (!endpoint) {
			audiod_device_set_volume(&audiod_device, request.volume.left,
			    request.volume.right, request.volume.muted != 0);
		}

		/* Told. */
		broadcast_volume();
		break;

	case AUDIOD_FEEDBACK:
		/* The short feedback sound, from its start; the header only. */
		if (length != sizeof(request.header)) {
			error = EINVAL;
			break;
		}

		/* Played by the mix from the next period. */
		audiod_device_feedback(&audiod_device);
		break;

	case AUDIOD_SUBSCRIBE:
		/* Others are told of a change in the recordings first, so that this subscriber hears each count once. */
		audiod_recording_tell();

		/*
		 * A new subscriber is told the volume and the recordings as they
		 * stand; version 1 has only the volume's bit, and only version 3
		 * the recordings'.
		 */
		client->subscribed = request.subscribe.mask;
		if (client->version < AUDIOD_PROTOCOL_VERSION_2)
			client->subscribed &= AUDIOD_SUBSCRIBE_VOLUME;

		/* The recordings' bit is version 3's. */
		if (client->version < AUDIOD_PROTOCOL_VERSION_3)
			client->subscribed &= ~AUDIOD_SUBSCRIBE_RECORDING;

		/* Taken, then what stands is told. */
		send_result(client, &request.header, 0);
		if ((client->subscribed & AUDIOD_SUBSCRIBE_VOLUME) != 0U)
			audiod_route_send_volume(client);

		/* And the recordings as they are counted now. */
		if ((client->subscribed & AUDIOD_SUBSCRIBE_RECORDING) != 0U) {
			recording_count(&captures, &monitors);
			recording_send(client, captures, monitors);
		}
		return;

	case AUDIOD_FORMAT_LIST:
		{
			struct audiod_format_info info;
			uint32_t i;

			if (length != sizeof(request.header)) {
				error = EINVAL;
				break;
			}

			/* The output's playback formats, while one is open. */
			for (i = 0U; audiod_device.dsp >= 0 && i < audiod_device.format_count; i++) {
				memset(&info, 0, sizeof(info));
				info.header.type = AUDIOD_FORMAT_INFO;
				info.header.length = sizeof(info);
				info.header.serial = request.header.serial;
				info.format = audiod_device.formats[i].format;
				info.channels = audiod_device.formats[i].channels;
				info.rate = audiod_device.formats[i].rate;
				info.active = (info.format == audiod_device.format &&
				    info.channels == audiod_device.channels &&
				    info.rate == audiod_device.rate) ? 1U : 0U;
				info.direction = AUDIOD_PLAYBACK;
				send_message(client, &info, sizeof(info), -1);
			}

			/* The input's capture formats, while one is open. */
			for (i = 0U; audiod_device.capture_dsp >= 0 && i < audiod_device.capture_format_count; i++) {
				memset(&info, 0, sizeof(info));
				info.header.type = AUDIOD_FORMAT_INFO;
				info.header.length = sizeof(info);
				info.header.serial = request.header.serial;
				info.format = audiod_device.capture_formats[i].format;
				info.channels = audiod_device.capture_formats[i].channels;
				info.rate = audiod_device.capture_formats[i].rate;
				info.active = (info.format == audiod_device.capture_format &&
				    info.channels == audiod_device.capture_channels &&
				    info.rate == audiod_device.capture_rate) ? 1U : 0U;
				info.direction = AUDIOD_CAPTURE;
				send_message(client, &info, sizeof(info), -1);
			}
			send_result(client, &request.header, 0);
			return;
		}

	case AUDIOD_FORMAT_SET:
		if (length != sizeof(request.format_set)) {
			error = EINVAL;
			break;
		}
		error = audiod_device_set_format(&audiod_device,
		    request.format_set.format,
		    request.format_set.channels,
		    request.format_set.rate);
		if (error == 0) {
			struct audiod_format_info info;
			struct audiod_client *sub;

			memset(&info, 0, sizeof(info));
			info.header.type = AUDIOD_FORMAT_INFO;
			info.header.length = sizeof(info);
			info.format = audiod_device.format;
			info.channels = audiod_device.channels;
			info.rate = audiod_device.rate;
			info.active = 1U;
			info.direction = AUDIOD_PLAYBACK;
			for (sub = audiod_clients; sub != NULL; sub = sub->next) {
				if (sub->version >= AUDIOD_PROTOCOL_VERSION_2 &&
				    (sub->subscribed & AUDIOD_SUBSCRIBE_ROUTES) != 0U)
					send_message(sub, &info, sizeof(info), -1);
			}
		}
		break;

	default:
		error = EINVAL;
		break;
	}

	send_result(client, &request.header, error);
}

/*
 * Creates a stream and its shared memory.  The memory object is unlinked
 * the moment it exists, so only this process and the client it is sent to
 * can reach it.
 */
static int
create_stream(
	struct audiod_client *client,
	const struct audiod_stream_create *request,
	int *fd)
{
	struct audiod_stream *stream;
	struct audiod_shm_header *shm;
	uint32_t capacity;
	uint32_t period;
	unsigned count;
	size_t bytes;
	void *memory;
	int error;

	/* Refuses one more than a client has. */
	count = 0U;
	for (stream = client->streams; stream != NULL; stream = stream->next)
		count++;

	/* No more streams than a client may hold. */
	if (count >= AUDIOD_STREAMS_MAX)
		return ENOMEM;

	/* Refuses what audiod cannot convert. */
	if (request->direction > AUDIOD_MONITOR ||
	    request->format < AUDIOD_FORMAT_S16_LE ||
	    request->format > AUDIOD_FORMAT_F32_LE ||
	    request->channels < 1U || request->channels > 2U ||
	    request->rate < 8000U || request->rate > 192000U)
		return EINVAL;

	/* A monitor records S16 stereo only. */
	if (request->direction == AUDIOD_MONITOR &&
	    (request->format != AUDIOD_FORMAT_S16_LE || request->channels != 2U))
		return EINVAL;
	capacity = request->buffer_frames != 0U ? request->buffer_frames :
	    4U * audiod_device.period_frames;
	if (capacity > AUDIOD_BUFFER_MAX || request->period_frames > capacity)
		return EINVAL;

	/* The shared memory and its header. */
	period = audiod_device.period_frames;
	if (request->period_frames != 0U)
		period = request->period_frames;
	error = audiod_shm_make(request->format, request->channels, request->rate, capacity, period, fd, &shm, &bytes);
	if (error != 0)
		return error;

	stream = calloc(1, sizeof(*stream));
	if (stream == NULL) {
		munmap(shm, bytes);
		close(*fd);
		return ENOMEM;
	}

	/* The stream on its ring. */
	memory = shm;

	stream->client = client;
	stream->id = request->header.stream;
	stream->direction = request->direction;
	stream->shm = shm;
	stream->ring = (uint8_t *)memory + AUDIOD_SHM_HEADER;
	stream->shm_bytes = bytes;
	stream->format = request->format;
	stream->channels = request->channels;
	stream->rate = request->rate;
	stream->frame_bytes = audiod_stream_frame_bytes(request->format, request->channels);
	stream->capacity_frames = capacity;
	stream->period_frames = period;
	stream->volume_left = AUDIOD_VOLUME_UNITY;
	stream->volume_right = AUDIOD_VOLUME_UNITY;
	audiod_stream_rates(stream, &audiod_device);
	stream->next = client->streams;
	client->streams = stream;
	return 0;
}

/* Unlinks and frees a stream; the memory goes when the client unmaps it too. */
static void
destroy_stream(
	struct audiod_client *client,
	struct audiod_stream *stream)
{
	struct audiod_stream **link;

	for (link = &client->streams; *link != NULL; link = &(*link)->next) {
		if (*link == stream) {
			*link = stream->next;
			break;
		}
	}
	munmap(stream->shm, stream->shm_bytes);
	audiod_stream_converter_free(stream);
	free(stream);
}

/* Finds a client's stream by its id. */
static struct audiod_stream *
find_stream(
	struct audiod_client *client,
	uint32_t id)
{
	struct audiod_stream *stream;

	for (stream = client->streams; stream != NULL; stream = stream->next) {
		if (stream->id == id)
			return stream;
	}
	return NULL;
}

/* Answers a request with DONE, or ERROR and the error number. */
static void
send_result(
	struct audiod_client *client,
	const struct audiod_header *request,
	int error)
{
	struct audiod_result result;

	memset(&result, 0, sizeof(result));
	result.header.type = error != 0 ? AUDIOD_ERROR : AUDIOD_DONE;
	result.header.length = sizeof(result);
	result.header.serial = request->serial;
	result.header.stream = request->stream;
	result.error = (uint32_t)error;
	send_message(client, &result, sizeof(result), -1);
}

/*
 * Sends one message, with a descriptor when fd is not -1.  A client that
 * cannot take a message now is too slow to keep, and is dropped.
 */
static void
send_message(
	struct audiod_client *client,
	void *message,
	uint32_t length,
	int fd)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr header;
	struct iovec vector;
	struct cmsghdr *cmsg;

	if (client->dead)
		return;
	memset(&header, 0, sizeof(header));
	vector.iov_base = message;
	vector.iov_len = length;
	header.msg_iov = &vector;
	header.msg_iovlen = 1;
	if (fd >= 0) {
		memset(&control, 0, sizeof(control));
		header.msg_control = control.space;
		header.msg_controllen = sizeof(control.space);
		cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
	}
	if (sendmsg(client->fd, &header, MSG_DONTWAIT) != (ssize_t)length)
		client->dead = 1;
}

/* Tells every subscribed client the volume of the output the keys act on. */
static void
broadcast_volume(
	void)
{
	struct audiod_client *client;

	/* Each client that subscribed to the volume. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		if ((client->subscribed & AUDIOD_SUBSCRIBE_VOLUME) != 0U)
			audiod_route_send_volume(client);
	}
}

/*
 * Tells the subscribers of the recordings how many capture and monitor
 * streams run, when either count has changed since they were last told.
 */
void
audiod_recording_tell(
	void)
{
	static uint32_t told_captures;
	static uint32_t told_monitors;
	struct audiod_client *client;
	uint32_t captures;
	uint32_t monitors;

	/* Nothing new to say. */
	recording_count(&captures, &monitors);
	if (captures == told_captures && monitors == told_monitors)
		return;

	/* What the subscribers now know. */
	told_captures = captures;
	told_monitors = monitors;

	/* A client that cannot take it is only marked dead, and the list stays as it is. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		if ((client->subscribed & AUDIOD_SUBSCRIBE_RECORDING) != 0U)
			recording_send(client, captures, monitors);
	}
}

/*
 * Stops the recordings of every client that may not record now.
 *
 * route.c calls it as a call is set: the microphone carries the user's side
 * of the call from then on.  A stream stopped here stays stopped after the
 * call until its client starts it again, as after the client's own stop.
 */
void
audiod_recording_recheck(
	void)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	int allowed;

	/* Each client that may not record. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		allowed = audiod_route_capture_allowed(client);
		if (allowed)
			continue;

		/* Its running recordings of the microphone stop. */
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction != AUDIOD_CAPTURE || !stream->running)
				continue;
			stream->running = 0;
			stream->shm->state = AUDIOD_STATE_STOPPED;
		}
	}
}

/* Counts the running capture and monitor streams of every client, the broken ones left out. */
static void
recording_count(
	uint32_t *captures,
	uint32_t *monitors)
{
	struct audiod_client *client;
	struct audiod_stream *stream;

	/* From none. */
	*captures = 0U;
	*monitors = 0U;

	/* Each running stream that records. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (!stream->running || stream->broken)
				continue;

			/* One of the microphone's or of the mix's. */
			if (stream->direction == AUDIOD_CAPTURE)
				(*captures)++;

			/* A monitor records the mix. */
			if (stream->direction == AUDIOD_MONITOR)
				(*monitors)++;
		}
	}
}

/* Sends one client the counts of the recordings. */
static void
recording_send(
	struct audiod_client *client,
	uint32_t captures,
	uint32_t monitors)
{
	struct audiod_recording_info info;

	/* The event, about no request and no stream. */
	memset(&info, 0, sizeof(info));
	info.header.type = AUDIOD_RECORDING_INFO;
	info.header.length = sizeof(info);
	info.captures = captures;
	info.monitors = monitors;
	send_message(client, &info, sizeof(info), -1);
}

/* Frees a client and its streams. */
static void
drop_client(
	struct audiod_client *client)
{
	audiod_route_client_gone(client);
	while (client->streams != NULL)
		destroy_stream(client, client->streams);
	close(client->fd);
	free(client);
	client_count--;
}

/* Frees every client that went away or fell too far behind. */
static void
reap_clients(
	void)
{
	struct audiod_client **link;
	struct audiod_client *client;

	link = &audiod_clients;
	while (*link != NULL) {
		client = *link;
		if (client->dead) {
			*link = client->next;
			drop_client(client);
		} else {
			link = &client->next;
		}
	}
}

/*
 * Makes a ring's shared memory: anonymous (unlinked the moment it exists,
 * so only audiod and the client it is sent to reach it), its header set.
 * Returns 0 with the descriptor, the mapping and its size, or an errno.
 */
int
audiod_shm_make(
	uint32_t format,
	uint32_t channels,
	uint32_t rate,
	uint32_t capacity,
	uint32_t period,
	int *fd,
	struct audiod_shm_header **shm,
	size_t *bytes)
{
	struct audiod_shm_header *header;
	uint32_t frame_bytes;
	size_t ring_bytes;
	size_t size;
	char name[64];
	void *memory;
	int error;

	/* The size: the header's page and the ring in whole pages. */
	frame_bytes = audiod_stream_frame_bytes(format, channels);
	ring_bytes = ((size_t)capacity * frame_bytes + 4095U) & ~(size_t)4095U;
	size = AUDIOD_SHM_HEADER + ring_bytes;

	/* The memory object, unlinked at once. */
	snprintf(name, sizeof(name), "/audiod-%d-%u", (int)getpid(), shm_counter++);
	*fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	if (*fd < 0) {
		error = errno;
		return error;
	}

	/* Its size. */
	(void)shm_unlink(name);
	error = ftruncate(*fd, (off_t)size);
	if (error != 0) {
		error = errno;
		close(*fd);
		return error;
	}

	/* Mapped. */
	memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
	if (memory == MAP_FAILED) {
		error = errno;
		close(*fd);
		return error;
	}

	/* The header. */
	header = memory;
	memset(header, 0, sizeof(*header));
	header->magic = AUDIOD_SHM_MAGIC;
	header->version = AUDIOD_SHM_VERSION;
	header->format = format;
	header->channels = channels;
	header->rate = rate;
	header->frame_bytes = frame_bytes;
	header->capacity_frames = capacity;
	header->period_frames = period;
	header->state = AUDIOD_STATE_STOPPED;

	/* Succeeded: the ring. */
	*shm = header;
	*bytes = size;
	return 0;
}

/* Tells who is at the other end of a connection; 0 or an errno. */
static int
peer_uid(
	int fd,
	uid_t *uid)
{
#ifdef __linux__
	struct ucred credentials;
	socklen_t size;
	int error;

	/* Linux (the host test): SO_PEERCRED. */
	size = sizeof(credentials);
	error = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size);
	if (error != 0)
		return errno;
	*uid = credentials.uid;
	return 0;
#else
	gid_t gid;
	int error;

	/* The peer's effective ids. */
	error = getpeereid(fd, uid, &gid);
	if (error != 0)
		return errno;

	/* Succeeded: the uid. */
	return 0;
#endif
}
