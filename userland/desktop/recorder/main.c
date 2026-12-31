/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * keiland-recorder: records the screen for the compositor, which starts one
 * for each recording, in a process of its own so that the encoder and the disk
 * never hold up the desktop.
 *
 * It talks only over the socket RECORD_SOCKET names (record-wire.h).  It
 * encodes each picture the compositor puts into a slot, records the system's
 * sound and the microphone when START asks (sound.h), writes an MP4 file
 * under ~/Videos and ends the file properly when the compositor says STOP,
 * when the socket closes (the compositor gone) or on SIGTERM.  Exits 0 after a
 * recording ended as asked, 1 when it ended in an error, 2 without a socket.
 * Started with RECORD_PROBE=1 it only tries the hardware encoder and exits 0
 * or RECORD_PROBE_UNUSABLE, with no socket and no file.
 */

#include "userland/desktop/recorder/output.h"
#include "userland/desktop/recorder/record-wire.h"
#include "userland/desktop/recorder/sound.h"
#include "userland/desktop/recorder/video.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* How long the loop waits for the socket (20 ms while sound is recorded), how often it reports, and how long a full socket is waited for. */
#define RECORDER_POLL_MS	100
#define RECORDER_SOUND_POLL_MS	20
#define RECORDER_STATUS_US	1000000
#define RECORDER_SEND_MS	5000

/* The size and picture rate the probe tries the encoder at. */
#define RECORDER_PROBE_WIDTH	1280U
#define RECORDER_PROBE_HEIGHT	720U
#define RECORDER_PROBE_RATE	30U

/* The sizes and picture rates START may ask for. */
#define RECORDER_SIDE_MIN	16U
#define RECORDER_SIDE_MAX	16384U
#define RECORDER_RATE_MAX	120U

/* Where the recording is: waiting for START, taking pictures, or ending. */
enum recorder_state {
	RECORDER_WAITING,
	RECORDER_RUNNING,
	RECORDER_FINISHING
};

/*
 * The recording of this process.  gone is 1 once nothing can be sent to the
 * compositor any more; draining while the last messages are taken at a
 * SIGTERM, when no slot is given back.  owned[i] is 1 while slot i is the
 * compositor's.  first_ns is the first picture's time, the encoder's 0;
 * stop_us is STOP's time after it (-1: none).  error is why the recording
 * ends (0: as asked).
 */
struct recorder {
	int socket;
	int gone;
	int draining;
	enum recorder_state state;
	struct record_reader reader;
	struct record_video video;
	int video_open;
	struct record_output output;
	int output_open;
	struct record_sound sound;
	int owned[RECORD_SLOTS_MAX];
	int timed;
	int64_t first_ns;
	int64_t stop_us;
	int64_t status_us;
	int error;
};

/*
 * The pipe SIGTERM's handler writes a byte into, so that the loop's poll
 * wakes.  Made before the handler is set and never closed.
 */
static int recorder_signal_pipe[2];

static int recorder_probe(void);
static int recorder_socket(void);
static int recorder_signals(void);
static void recorder_terminated(int number);
static void recorder_run(struct recorder *recorder);
static void recorder_read(struct recorder *recorder);
static void recorder_drain(struct recorder *recorder);
static int recorder_take(struct recorder *recorder);
static void recorder_handle(struct recorder *recorder, const union record_message *message);
static void recorder_start(struct recorder *recorder, const struct record_start *start);
static int recorder_start_checks(const struct record_start *start);
static void recorder_picture(struct recorder *recorder, const struct record_picture *picture);
static void recorder_stop(struct recorder *recorder, const struct record_stop *stop);
static void recorder_give(struct recorder *recorder, unsigned slot);
static void recorder_status(struct recorder *recorder);
static void recorder_send(struct recorder *recorder, const union record_message *message, int descriptor);
static void recorder_end(struct recorder *recorder, struct record_result *result);
static void recorder_done(struct recorder *recorder, const struct record_result *result);
static void recorder_fail(struct recorder *recorder, int error);
static int64_t recorder_now_us(void);

/*
 * Records one recording for the compositor, or only probes the encoder.
 */
int
main(void)
{
	static struct recorder recorder;
	struct record_result result;
	const char *probe;
	int differs;
	int status;
	int failed;
	int error;

	/* Asked only whether this machine can record: no socket and no file. */
	probe = getenv(RECORD_PROBE_VARIABLE);
	if (probe != NULL) {
		differs = strcmp(probe, "1");
		if (differs == 0) {
			status = recorder_probe();
			return status;
		}
	}

	/* Only the compositor's socket is talked to. */
	recorder.socket = recorder_socket();
	if (recorder.socket < 0) {
		fprintf(stderr, "RECORDER no socket in " RECORD_SOCKET_VARIABLE "\n");
		return 2;
	}

	/* The log lines go out one by one, mixed with the compositor's. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* A closed socket or a full disk is an error of a call, not a death. */
	error = recorder_signals();
	if (error != 0) {
		fprintf(stderr, "RECORDER signals: %s\n", strerror(error));
		return 1;
	}

	/* The recording, then its end. */
	recorder.state = RECORDER_WAITING;
	recorder.stop_us = -1;
	record_reader_start(&recorder.reader);
	recorder_run(&recorder);
	recorder_end(&recorder, &result);
	recorder_done(&recorder, &result);
	record_reader_close(&recorder.reader);

	/* An error of the recording is this program's failure. */
	failed = 0;
	if (result.error != 0)
		failed = 1;

	/* An empty recording that nothing went wrong in is not. */
	if (recorder.error == 0 && result.error == ENODATA)
		failed = 0;

	/* A recording that ended in an error says so to its starter. */
	if (failed)
		return 1;

	/* Succeeded: the recording ended as asked. */
	return 0;
}

/* Opens the hardware encoder for a small picture and lets it go: 0 when it opened, RECORD_PROBE_UNUSABLE when not. */
static int
recorder_probe(void)
{
	static struct record_video video;
	struct record_start start;
	int64_t now;
	int error;

	/* As a START would ask, with no other encoder allowed. */
	memset(&start, 0, sizeof(start));
	start.width = RECORDER_PROBE_WIDTH;
	start.height = RECORDER_PROBE_HEIGHT;
	start.rate = RECORDER_PROBE_RATE;
	now = recorder_now_us();
	error = record_video_open(&video, &start, now);
	if (error != 0) {
		printf("RECORDER probe: no encoder: %s\n", strerror(error));
		return RECORD_PROBE_UNUSABLE;
	}

	/* Lets the encoder go. */
	record_video_close(&video);

	/* Succeeded: this machine can record. */
	printf("RECORDER probe: usable\n");
	return 0;
}

/* The descriptor RECORD_SOCKET names, when it is a socket; -1 otherwise. */
static int
recorder_socket(void)
{
	const char *text;
	char *end;
	long number;
	socklen_t length;
	int type;
	int status;

	/* A decimal descriptor number. */
	text = getenv(RECORD_SOCKET_VARIABLE);
	if (text == NULL || text[0] == '\0')
		return -1;

	/* Reads the number, which must be the whole text. */
	number = strtol(text, &end, 10);
	if (*end != '\0' ||
	    number < 0 ||
	    number > 65535)
		return -1;

	/* It must be a socket, which programs this one starts do not get. */
	length = sizeof(type);
	status = getsockopt((int)number, SOL_SOCKET, SO_TYPE, &type, &length);
	if (status != 0 || type != SOCK_STREAM)
		return -1;

	/* The descriptor is not handed on. */
	(void)fcntl((int)number, F_SETFD, FD_CLOEXEC);

	/* Succeeded: the compositor's socket. */
	return (int)number;
}

/* Makes SIGTERM wake the loop, and a closed socket or a full file answer errors. */
static int
recorder_signals(void)
{
	struct sigaction action;
	int status;
	int index;

	/* The pipe the handler writes; a full pipe already has its byte. */
	status = pipe(recorder_signal_pipe);
	if (status != 0)
		return errno;

	/* Neither end is handed on or makes a caller wait. */
	for (index = 0; index < 2; index++) {
		(void)fcntl(recorder_signal_pipe[index], F_SETFD, FD_CLOEXEC);
		(void)fcntl(recorder_signal_pipe[index], F_SETFL, O_NONBLOCK);
	}

	/* SIGTERM ends the recording as STOP does; only the poll is woken early, other calls go on. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = recorder_terminated;
	action.sa_flags = SA_RESTART;
	sigemptyset(&action.sa_mask);
	status = sigaction(SIGTERM, &action, NULL);
	if (status != 0)
		return errno;

	/* A write past a size limit answers EFBIG instead of killing the process, a closed socket EPIPE. */
	action.sa_handler = SIG_IGN;
	status = sigaction(SIGXFSZ, &action, NULL);
	if (status != 0)
		return errno;

	/* A write to a closed socket answers EPIPE. */
	status = sigaction(SIGPIPE, &action, NULL);
	if (status != 0)
		return errno;

	/* Succeeded: the signals are set. */
	return 0;
}

/* SIGTERM: one byte into the pipe. */
static void
recorder_terminated(
	int number)
{
	char byte;
	int saved;

	/* Which signal it was does not matter: only SIGTERM comes here. */
	(void)number;

	/* The interrupted call keeps its errno. */
	saved = errno;
	byte = 0;
	(void)!write(recorder_signal_pipe[1], &byte, 1);
	errno = saved;
}

/* Takes the compositor's messages until the recording ends. */
static void
recorder_run(
	struct recorder *recorder)
{
	struct pollfd polled[2];
	int64_t now;
	int timeout;
	int ready;
	int error;

	/* One message at a time, with the once-a-second report between them. */
	while (recorder->state != RECORDER_FINISHING) {
		polled[0].fd = recorder->socket;
		polled[0].events = POLLIN;
		polled[0].revents = 0;
		polled[1].fd = recorder_signal_pipe[0];
		polled[1].events = POLLIN;
		polled[1].revents = 0;
		timeout = RECORDER_POLL_MS;
		if (recorder->sound.encoder != NULL)
			timeout = RECORDER_SOUND_POLL_MS;

		/* Waits for the socket or the signal, at most one turn. */
		ready = poll(polled, 2, timeout);
		if (ready < 0 && errno != EINTR) {
			recorder_fail(recorder, errno);
			break;
		}

		/* SIGTERM: what already came is recorded, then the file is ended. */
		if (ready > 0 && polled[1].revents != 0) {
			recorder_drain(recorder);
			break;
		}

		/* What the compositor sent, or its end of the socket closed. */
		if (ready > 0 && polled[0].revents != 0)
			recorder_read(recorder);

		/* The sound that came, and its units that are due. */
		if (recorder->state == RECORDER_RUNNING && recorder->output_open) {
			now = recorder_now_us();
			record_sound_step(&recorder->sound, &recorder->output, now * 1000);
		}

		/* A write or a sync that failed ends the recording. */
		if (recorder->output_open) {
			error = record_output_error(&recorder->output);
			if (error != 0) {
				recorder_fail(recorder, error);
				break;
			}
		}

		/* The report and the quantizer, once a second. */
		now = recorder_now_us();
		if (recorder->state == RECORDER_RUNNING && now - recorder->status_us >= RECORDER_STATUS_US) {
			recorder->status_us = now;
			record_video_step(&recorder->video, now);
			recorder_status(recorder);
		}
	}
}

/* Reads once from the socket and takes its whole messages; a closed socket ends the recording. */
static void
recorder_read(
	struct recorder *recorder)
{
	int filled;

	/* What the socket holds now. */
	filled = record_reader_fill(&recorder->reader, recorder->socket);
	(void)recorder_take(recorder);

	/* The compositor is gone: the recording ends as if it had said STOP. */
	if (filled < 0) {
		recorder->gone = 1;
		recorder->state = RECORDER_FINISHING;
	}
}

/* Takes what the socket holds at a SIGTERM, without giving slots back, and ends. */
static void
recorder_drain(
	struct recorder *recorder)
{
	int filled;
	int taken;

	/* No slot comes back, so the compositor sends no more than it already had. */
	recorder->draining = 1;
	do {
		filled = record_reader_fill(&recorder->reader, recorder->socket);
		taken = recorder_take(recorder);
	} while (filled > 0 &&
	         taken > 0 &&
	         recorder->state != RECORDER_FINISHING);
	recorder->state = RECORDER_FINISHING;
}

/* Handles the whole messages held.  Returns how many were handled. */
static int
recorder_take(
	struct recorder *recorder)
{
	union record_message message;
	int descriptor;
	int taken;
	int count;

	/* Until no whole message is left or the recording ends. */
	count = 0;
	while (recorder->state != RECORDER_FINISHING) {
		taken = record_reader_next(&recorder->reader, 1, &message, &descriptor);
		if (taken == 0)
			break;

		/* A message out of the protocol ends the recording. */
		if (taken < 0) {
			recorder_fail(recorder, EPROTO);
			break;
		}

		/* Carries it out. */
		recorder_handle(recorder, &message);
		count++;
	}

	/* Succeeded: the count of the messages handled. */
	return count;
}

/* Carries out one message; a message out of its state is the compositor's error. */
static void
recorder_handle(
	struct recorder *recorder,
	const union record_message *message)
{
	/* The reader let only the compositor's three types through. */
	switch (message->header.type) {
	case RECORD_START:
		if (recorder->state != RECORDER_WAITING) {
			recorder_fail(recorder, EPROTO);
			return;
		}

		/* The one START of the recording. */
		recorder_start(recorder, &message->start);
		return;
	case RECORD_PICTURE:
		if (recorder->state != RECORDER_RUNNING) {
			recorder_fail(recorder, EPROTO);
			return;
		}

		/* A picture while the recording runs. */
		recorder_picture(recorder, &message->picture);
		return;
	default:
		recorder_stop(recorder, &message->stop);
		return;
	}
}

/* Opens the encoder and the file, gives the compositor the slots and says READY. */
static void
recorder_start(
	struct recorder *recorder,
	const struct record_start *start)
{
	struct media_writer_config config;
	union record_message message;
	const char *home;
	const char *backend;
	time_t wall;
	int64_t now;
	unsigned index;
	int error;

	/* A START with a size or a rate out of range is the compositor's error. */
	error = recorder_start_checks(start);
	if (error != 0) {
		recorder_fail(recorder, error);
		return;
	}

	/* The encoder first: without one, no file is made. */
	now = recorder_now_us();
	error = record_video_open(&recorder->video, start, now);
	if (error != 0) {
		printf("RECORDER no encoder: %s\n", strerror(error));
		recorder_fail(recorder, error);
		return;
	}

	/* The encoder is closed at the end. */
	recorder->video_open = 1;

	/* The sound's sources, before the file, whose header says whether it has a sound track. */
	record_sound_open(&recorder->sound, start->flags);

	/* The file, whose header carries the encoder's parameter sets, named by the time of its start. */
	wall = time(NULL);
	memset(&config, 0, sizeof(config));
	config.width = recorder->video.size.width;
	config.height = recorder->video.size.height;
	config.avcc = recorder->video.avcc;
	config.avcc_size = recorder->video.avcc_size;
	config.created = (int64_t)wall;
	record_sound_describe(&recorder->sound, &config);
	home = getenv("HOME");
	error = record_output_open(&recorder->output, home, wall, &config);
	if (error != 0) {
		printf("RECORDER no file: %s\n", strerror(error));
		recorder_fail(recorder, error);
		return;
	}

	/* The file is ended at the end. */
	recorder->output_open = 1;

	/* Logs what was opened. */
	backend = media_encoder_backend(recorder->video.encoder);
	printf("RECORDER start %ux%u recorded %ux%u coded %ux%u encoder %s slots %u file %s\n",
	       start->width,
	       start->height,
	       recorder->video.size.width,
	       recorder->video.size.height,
	       recorder->video.size.coded_width,
	       recorder->video.size.coded_height,
	       backend,
	       recorder->video.count,
	       recorder->output.path);

	/* Running before anything is sent, so that a failed send ends the recording. */
	recorder->state = RECORDER_RUNNING;
	recorder->status_us = now;

	/* The slots, each with its descriptor, all the compositor's from READY on. */
	for (index = 0U; index < recorder->video.count; index++) {
		memset(&message, 0, sizeof(message.slot));
		message.slot = recorder->video.slots[index].message;
		record_header_set(&message.header, RECORD_SLOT, sizeof(message.slot));
		recorder->owned[index] = 1;
		recorder_send(recorder, &message, recorder->video.slots[index].descriptor);
	}

	/* The encoder is ready for the first picture. */
	memset(&message, 0, sizeof(message.ready));
	record_header_set(&message.header, RECORD_READY, sizeof(message.ready));
	message.ready.slots = recorder->video.count;
	message.ready.hardware = (uint32_t)recorder->video.hardware;
	message.ready.width = recorder->video.size.width;
	message.ready.height = recorder->video.size.height;
	message.ready.coded_width = recorder->video.size.coded_width;
	message.ready.coded_height = recorder->video.size.coded_height;
	recorder_send(recorder, &message, -1);
}

/* Refuses a START whose size or rate is out of range. */
static int
recorder_start_checks(
	const struct record_start *start)
{
	/* The sides of a picture. */
	if (start->width < RECORDER_SIDE_MIN || start->width > RECORDER_SIDE_MAX)
		return EPROTO;

	/* The other side. */
	if (start->height < RECORDER_SIDE_MIN || start->height > RECORDER_SIDE_MAX)
		return EPROTO;

	/* A limit too small for any encoder. */
	if (start->longest != 0U && start->longest < RECORDER_SIDE_MIN * 4U)
		return EPROTO;

	/* The pictures a second. */
	if (start->rate == 0U || start->rate > RECORDER_RATE_MAX)
		return EPROTO;

	/* Succeeded: the recording may start. */
	return 0;
}

/* Encodes and writes the picture in a slot, and gives the slot back. */
static void
recorder_picture(
	struct recorder *recorder,
	const struct record_picture *picture)
{
	struct media_encoded packet;
	int64_t time_us;
	unsigned freed;
	int status;
	int error;

	/* Only a slot the compositor holds can come in a picture, at a time of its clock. */
	if (picture->slot >= recorder->video.count ||
	    !recorder->owned[picture->slot] ||
	    picture->time_ns < 0) {
		recorder_fail(recorder, EPROTO);
		return;
	}

	/* The slot is the recorder's until it is given back. */
	recorder->owned[picture->slot] = 0;

	/* The first picture's time is the encoder's 0. */
	if (!recorder->timed) {
		recorder->timed = 1;
		recorder->first_ns = picture->time_ns;
	}

	/* A picture not after the last one sent is left out. */
	time_us = (picture->time_ns - recorder->first_ns) / 1000;
	if (picture->time_ns < recorder->first_ns ||
	    (recorder->video.sent &&
	     time_us <= recorder->video.sent_us)) {
		recorder_give(recorder, picture->slot);
		return;
	}

	/* Encodes it; a lost encoder ends the recording with what was written. */
	status = record_video_encode(&recorder->video, picture->slot, time_us, &packet, &freed);
	if (status == EIO) {
		printf("RECORDER encoder lost\n");
		recorder_fail(recorder, EIO);
		return;
	}

	/* A picture the device failed gives no packet; the next one is a key picture. */
	if (status == 0) {
		error = record_output_picture(&recorder->output, packet.data, packet.size, packet.time_us, (packet.flags & MEDIA_ENCODED_KEY) != 0U);
		if (error != 0) {
			recorder_fail(recorder, error);
			return;
		}

		/* The sound goes as far as the pictures, its 0 the first picture in the file. */
		if (recorder->output.timed) {
			record_sound_picture(&recorder->sound,
					     recorder->first_ns + recorder->output.base_us * 1000,
					     picture->time_ns);
		}
	}

	/* The slot is the compositor's again. */
	recorder_give(recorder, freed);
}

/* Ends the recording at STOP's time. */
static void
recorder_stop(
	struct recorder *recorder,
	const struct record_stop *stop)
{
	/* The last picture lasts until then, when there was one before it. */
	if (recorder->timed && stop->time_ns > recorder->first_ns)
		recorder->stop_us = (stop->time_ns - recorder->first_ns) / 1000;

	/* STOP ends the recording. */
	recorder->state = RECORDER_FINISHING;
}

/* Gives a slot to the compositor, unless the recording is draining. */
static void
recorder_give(
	struct recorder *recorder,
	unsigned slot)
{
	union record_message message;

	/* At a SIGTERM no more pictures are wanted. */
	if (recorder->draining)
		return;

	/* FREE says which slot is writable again. */
	memset(&message, 0, sizeof(message.free));
	record_header_set(&message.header, RECORD_FREE, sizeof(message.free));
	message.free.index = slot;
	recorder->owned[slot] = 1;
	recorder_send(recorder, &message, -1);
}

/* Reports how far the recording got. */
static void
recorder_status(
	struct recorder *recorder)
{
	struct record_progress progress;
	union record_message message;

	/* The file and the encoder now. */
	record_output_progress(&recorder->output, &progress);
	memset(&message, 0, sizeof(message.status));
	record_header_set(&message.header, RECORD_STATUS, sizeof(message.status));
	message.status.bytes = progress.bytes;
	message.status.duration_us = progress.duration_us;
	message.status.pictures = progress.pictures;
	message.status.quantizer = recorder->video.quantizer;
	message.status.disk_free = progress.disk_free;
	recorder_send(recorder, &message, -1);
}

/* Sends one message, waiting a while for a full socket; a compositor that does not take it is gone. */
static void
recorder_send(
	struct recorder *recorder,
	const union record_message *message,
	int descriptor)
{
	struct pollfd polled;
	size_t sent;
	int status;
	int ready;

	/* Nothing goes to a compositor that is gone. */
	if (recorder->gone)
		return;

	/* Waits while the socket is full, at most a few seconds each time. */
	sent = 0U;
	for (;;) {
		status = record_send(recorder->socket, message, &sent, descriptor);
		if (status != EAGAIN)
			break;

		/* Waits for room. */
		polled.fd = recorder->socket;
		polled.events = POLLOUT;
		polled.revents = 0;
		ready = poll(&polled, 1, RECORDER_SEND_MS);
		if (ready < 0 && errno == EINTR)
			continue;

		/* No room in time: the compositor does not read. */
		if (ready <= 0)
			break;
	}

	/* The recording ends when the compositor cannot be told. */
	if (status != 0) {
		printf("RECORDER compositor gone\n");
		recorder->gone = 1;
		recorder->state = RECORDER_FINISHING;
	}
}

/* Ends the file of the recording, if one was made. */
static void
recorder_end(
	struct recorder *recorder,
	struct record_result *result)
{
	int64_t end_us;

	/* The sound up to where the last picture ends. */
	if (recorder->output_open && recorder->output.pictures > 0U) {
		end_us = record_output_end(&recorder->output, recorder->stop_us);
		record_sound_finish(&recorder->sound, &recorder->output, end_us);
	}

	/* The file takes its end, or goes away with no picture in it. */
	if (recorder->output_open) {
		record_output_finish(&recorder->output, recorder->stop_us, recorder->error, result);
		recorder->output_open = 0;
		return;
	}

	/* Without a file, only why there is none. */
	memset(result, 0, sizeof(*result));
	result->error = recorder->error;
	if (result->error == 0)
		result->error = ENODATA;
}

/* Says DONE, logs it and closes the encoder. */
static void
recorder_done(
	struct recorder *recorder,
	const struct record_result *result)
{
	union record_message message;
	uint32_t sound_flags;
	size_t length;

	/* DONE carries the file's path after its structure. */
	length = strlen(result->path);
	memset(&message, 0, sizeof(message));
	record_header_set(&message.header, RECORD_DONE, sizeof(message.done) + length + 1U);
	message.done.error = result->error;
	sound_flags = record_sound_flags(&recorder->sound);
	message.done.flags = sound_flags | result->flags;
	message.done.duration_us = result->duration_us;
	message.done.bytes = result->bytes;
	memcpy(message.bytes + sizeof(message.done), result->path, length + 1U);
	recorder_send(recorder, &message, -1);
	printf("RECORDER done error %d duration %lld us bytes %llu file %s\n",
	       result->error,
	       (long long)result->duration_us,
	       (unsigned long long)result->bytes,
	       result->path);

	/* The sound's streams and encoder. */
	record_sound_close(&recorder->sound);

	/* The encoder last: the compositor lets its images go after DONE. */
	if (recorder->video_open) {
		record_video_close(&recorder->video);
		recorder->video_open = 0;
	}
}

/* Ends the recording for a reason, keeping the first one. */
static void
recorder_fail(
	struct recorder *recorder,
	int error)
{
	if (recorder->error == 0)
		recorder->error = error;

	/* The loop ends at the next turn. */
	recorder->state = RECORDER_FINISHING;
}

/* CLOCK_MONOTONIC in microseconds. */
static int64_t
recorder_now_us(void)
{
	struct timespec now;

	/* Reads the clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time in microseconds. */
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
