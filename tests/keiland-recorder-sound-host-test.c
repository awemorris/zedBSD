/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recorder's sound
 * (userland/desktop/recorder): audio-source.c against a host build of
 * audiod, then the recorder itself driven as the compositor drives it while
 * audiod runs.
 *
 *   keiland-recorder-sound-host-test AUDIOD RECORDER WORKDIR
 *
 * audiod is started and stopped by the test (only its own child, by its
 * process id), on TEST_SOCKET, with this user as the seat's and as the
 * Bluetooth daemon's.  The test is also the speaker: it registers a sink for
 * the media, plays what audiod puts there at its own rate, and plays a 1 kHz
 * tone of 20 ms once a second.  The moment the sink comes to a tone is when
 * it is heard; the test then sends a white picture of that time.  In the recording
 * the tone's start and the white picture must be within 40 ms of each other,
 * and the sound and the pictures of one length within 30 ms.
 */

#include "userland/base/audiod/protocol.h"
#include "userland/desktop/recorder/audio-source.h"
#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition, name) check((condition) != 0, (name), __LINE__)

#define TEST_PI			3.14159265358979323846

/* The tone: 1 kHz for 20 ms once a second, and where it starts to be told from quiet (the sink's own volume makes it quieter there). */
#define TONE_FRAMES		960U
#define TONE_AMPLITUDE		16000.0
#define TONE_THRESHOLD		3000
#define SINK_THRESHOLD		500
#define TONE_QUIET		4800

/* The pictures: their size, their step and their two greys. */
#define PICTURE_WIDTH		320U
#define PICTURE_HEIGHT		240U
#define PICTURE_STEP_NS		33333333LL
#define LUMA_DARK		40
#define LUMA_WHITE		235

/* The most tones and pictures one recording of the test has. */
#define TONES_MAX		64
#define PICTURES_MAX		1024

/* How long the recorder's and audiod's answers are waited for (milliseconds). */
#define WAIT_MS			20000

/* A connection to audiod: its socket, bytes not yet taken, the last descriptor and serial. */
struct link {
	int fd;
	uint8_t input[65536];
	size_t used;
	int received;
	uint32_t serial;
};

/* One ring of audiod's as this side sees it. */
struct ring {
	struct audiod_shm_header *shm;
	int16_t *frames;
	uint32_t capacity;
	size_t bytes;
};

/*
 * The test as the machine's speaker and player: a sink that plays the media
 * at its own rate (from base_ns on, base_position being the sample then) and
 * a stream that plays the tones.  playing is 0 while audiod is not there.
 * heard are the times the tones were played.
 */
struct speaker {
	int playing;
	struct link sink;
	struct link player;
	struct ring sink_ring;
	struct ring play_ring;
	uint64_t play_position;
	int64_t base_ns;
	uint64_t base_position;
	int quiet;
	int64_t heard[TONES_MAX];
	int count;
};

/* One recorder process as the compositor sees it, and the pictures it was sent. */
struct run {
	pid_t pid;
	int socket;
	struct record_reader reader;
	struct record_slot slot[RECORD_SLOTS_MAX];
	uint8_t *map[RECORD_SLOTS_MAX];
	int free[RECORD_SLOTS_MAX];
	int readied;
	struct record_ready ready;
	int finished;
	int closed;
	struct record_done done;
	char path[RECORD_MESSAGE_MAX];
	int64_t first_ns;
	int64_t last_ns;
	int shown;
};

/* What a recording holds: its streams and, decoded, the tones' and white pictures' starts (seconds). */
struct analysis {
	int video;
	int audio;
	double video_duration;
	double audio_duration;
	double tone[TONES_MAX];
	int tones;
	double white[TONES_MAX];
	int whites;
	int16_t *sound;
	size_t sound_count;
};

static unsigned checks;
static unsigned failures;
static const char *audiod_path;
static const char *recorder_path;
static const char *work;
static pid_t audiod_pid;
static struct speaker speaker;

static void check(int passed, const char *name, int line);
static int64_t now_ns(void);
static void sleep_ms(int milliseconds);
static void audiod_start(int seat_is_me);
static void audiod_stop(void);
static int link_open(struct link *link);
static void link_send(struct link *link, void *message, uint32_t length);
static int link_find(struct link *link, uint32_t type, uint32_t serial, void *message, size_t size, int timeout_ms);
static void link_close(struct link *link);
static void speaker_open(void);
static void speaker_close(void);
static void speaker_pump(void);
static void speaker_hear(void);
static void speaker_play(void);
static void test_sources(void);
static void source_listen(struct audio_source *source, double seconds, uint64_t *frames, int *steady, int64_t *last_end);
static void test_sync(void);
static void test_restart(void);
static void test_kinds(void);
static void test_refused(void);
static void record(struct run *run, const char *name, uint32_t flags, double seconds);
static void run_open(struct run *run, const char *name, uint32_t flags);
static void run_pump(struct run *run, int timeout_ms);
static void run_take(struct run *run);
static void run_picture(struct run *run, int64_t time_ns, int luma, int wait);
static void run_record(struct run *run, double seconds);
static void run_stop(struct run *run);
static void analyse(const struct run *run, struct analysis *analysis);
static void analyse_streams(const char *path, struct analysis *analysis);
static void analyse_sound(const char *path, struct analysis *analysis);
static void analyse_pictures(const char *path, struct analysis *analysis);
static double nearest(const double *values, int count, double value);
static void pairs_check(const struct run *run, const struct analysis *analysis, int64_t from_ns, int64_t to_ns, int least, const char *name);
static void lengths_check(const struct analysis *analysis, const char *name);

/* Runs audio-source's checks, then the recordings. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 4)
		return 2;

	/* The paths the script hands over. */
	audiod_path = argv[1];
	recorder_path = argv[2];
	work = argv[3];
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* The parts, from the sources alone to the whole recorder. */
	test_sources();
	test_sync();
	test_restart();
	test_kinds();
	test_refused();

	/* audiod is stopped before the result is told. */
	audiod_stop();
	printf("keiland-recorder-sound-host-test: %s (%u checks, %u failed)\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
	return failures == 0 ? 0 : 1;
}

/* Counts one check and names a failed one. */
static void
check(
	int passed,
	const char *name,
	int line)
{
	checks++;
	if (passed)
		return;

	/* A failed check is counted and told. */
	failures++;
	printf("FAIL line %d: %s\n", line, name);
}

/* CLOCK_MONOTONIC in nanoseconds. */
static int64_t
now_ns(
	void)
{
	struct timespec now;

	/* Seconds and nanoseconds as one count of nanoseconds. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/* Waits. */
static void
sleep_ms(
	int milliseconds)
{
	struct timespec wait;

	/* Whole seconds and the rest. */
	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000;
	nanosleep(&wait, NULL);
}

/* Starts audiod as a child, the seat being this user or another one, and waits until it listens. */
static void
audiod_start(
	int seat_is_me)
{
	char me[32];
	char other[32];
	char log[1200];
	struct link link;
	int64_t until;
	int status;
	int descriptor;
	int64_t now;

	/* The test's own user, and another one. */
	(void)snprintf(me, sizeof(me), "%u", (unsigned)getuid());
	(void)snprintf(other, sizeof(other), "%u", (unsigned)getuid() + 12345U);
	(void)snprintf(log, sizeof(log), "%s/audiod.log", work);
	audiod_pid = fork();
	if (audiod_pid == 0) {
		(void)setenv("AUDIOD_TEST_SOCKET", TEST_SOCKET, 1);
		(void)setenv("AUDIOD_TEST_BLUETOOTH_UID", seat_is_me ? me : other, 1);
		(void)setenv("AUDIOD_TEST_SEAT_UID", seat_is_me ? me : other, 1);
		descriptor = open(log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (descriptor >= 0)
			(void)dup2(descriptor, 2);

		/* audiod takes this place. */
		execl(audiod_path, audiod_path, (char *)NULL);
		_exit(127);
	}

	/* Listening once a connection is taken. */
	until = now_ns() + (int64_t)WAIT_MS * 1000000;
	for (;;) {
		/* One try every 20 ms. */
		sleep_ms(20);
		status = link_open(&link);
		if (status == 0)
			break;

		/* Gives up once the time is up. */
		now = now_ns();
		if (now >= until)
			break;
	}

	/* The connection only asked; it is closed again. */
	CHECK(status == 0, "audiod listens");
	if (status == 0)
		link_close(&link);
}

/* Kills the audiod this test started. */
static void
audiod_stop(
	void)
{
	int waited;

	/* Only an audiod that was started. */
	if (audiod_pid <= 0)
		return;

	/* Killed, and waited for. */
	(void)kill(audiod_pid, SIGKILL);
	(void)waitpid(audiod_pid, &waited, 0);
	audiod_pid = 0;
}

/* Connects and greets audiod as version 3; 0 on success. */
static int
link_open(
	struct link *link)
{
	struct sockaddr_un address;
	struct audiod_hello hello;
	struct audiod_welcome welcome;
	int status;

	/* No descriptor has come yet. */
	memset(link, 0, sizeof(*link));
	link->received = -1;
	link->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", TEST_SOCKET);
	status = connect(link->fd, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(link->fd);
		link->fd = -1;
		return -1;
	}

	/* HELLO opens the conversation. */
	memset(&hello, 0, sizeof(hello));
	hello.header.type = AUDIOD_HELLO;
	hello.header.length = sizeof(hello);
	hello.version = AUDIOD_PROTOCOL_VERSION_3;
	link_send(link, &hello, sizeof(hello));
	status = link_find(link, AUDIOD_WELCOME, 0U, &welcome, sizeof(welcome), 2000);
	return status == 1 ? 0 : -1;
}

/* Sends a message with the next serial. */
static void
link_send(
	struct link *link,
	void *message,
	uint32_t length)
{
	struct audiod_header *header;

	/* Each request has its own serial. */
	header = message;
	link->serial++;
	header->serial = link->serial;
	(void)send(link->fd, message, length, MSG_NOSIGNAL);
}

/* Takes the first message of a type (0: any) and a serial (0: any); 1 with it, 0 none in time, -1 the end. */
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
	struct cmsghdr *item;
	struct pollfd wait;
	size_t offset;
	ssize_t got;
	int ready;

	/* Reads until the message asked for is there. */
	for (;;) {
		offset = 0U;
		while (link->used - offset >= sizeof(header)) {
			memcpy(&header, link->input + offset, sizeof(header));
			if (header.length < sizeof(header) || link->used - offset < header.length)
				break;

			/* The one asked for is handed back. */
			if ((type == 0U || header.type == type) && (serial == 0U || header.serial == serial)) {
				memset(message, 0, size);
				memcpy(message, link->input + offset, header.length < size ? header.length : size);
				memmove(link->input + offset, link->input + offset + header.length, link->used - offset - header.length);
				link->used -= header.length;
				return 1;
			}

			/* Others are passed over. */
			offset += header.length;
		}

		/* Waits for more bytes. */
		wait.fd = link->fd;
		wait.events = POLLIN;
		ready = poll(&wait, 1, timeout_ms);
		if (ready <= 0)
			return 0;

		/* Reads them with any descriptor that comes along. */
		memset(&received, 0, sizeof(received));
		vector.iov_base = link->input + link->used;
		vector.iov_len = sizeof(link->input) - link->used;
		received.msg_iov = &vector;
		received.msg_iovlen = 1;
		received.msg_control = control.space;
		received.msg_controllen = sizeof(control.space);
		got = recvmsg(link->fd, &received, MSG_DONTWAIT);
		if (got <= 0)
			return -1;

		/* A descriptor is kept for the caller. */
		link->used += (size_t)got;
		item = CMSG_FIRSTHDR(&received);
		if (item != NULL && item->cmsg_type == SCM_RIGHTS)
			memcpy(&link->received, CMSG_DATA(item), sizeof(int));
	}
}

/* Closes a connection. */
static void
link_close(
	struct link *link)
{
	if (link->fd >= 0)
		(void)close(link->fd);

	/* The socket is closed. */
	link->fd = -1;
}

/* Registers the sink for the media and starts a stream that plays the tones. */
static void
speaker_open(
	void)
{
	struct audiod_endpoint_add add;
	struct audiod_endpoint_added added;
	struct audiod_route_set route;
	struct audiod_stream_create2 create;
	struct audiod_stream_created created;
	struct audiod_header start;
	struct audiod_result result;
	void *memory;
	int status;
	int got;

	/* A new speaker has heard nothing. */
	speaker.playing = 0;
	speaker.base_ns = 0;
	status = link_open(&speaker.sink);
	CHECK(status == 0, "sink connects");

	/* Adds a sink of the test's own to audiod. */
	memset(&add, 0, sizeof(add));
	add.header.type = AUDIOD_ENDPOINT_ADD;
	add.header.length = sizeof(add);
	add.kind = AUDIOD_KIND_SINK;
	add.endpoint_class = AUDIOD_CLASS_HEADSET_MEDIA;
	add.group = 1U;
	add.format = AUDIOD_FORMAT_S16_LE;
	add.channels = 2U;
	add.rate = 48000U;
	add.buffer_frames = 16384U;
	/*
	 * Almost no delay: an audiod without a sound device gives the system's
	 * sound a time on its own clock, without a sink's delay, so this
	 * speaker plays what it is given about at once.
	 */
	add.target_frames = 256U;
	add.state = AUDIOD_ENDPOINT_ACTIVE;
	(void)snprintf(add.key, sizeof(add.key), "test:sink");
	(void)snprintf(add.name, sizeof(add.name), "sink");
	link_send(&speaker.sink, &add, sizeof(add));
	got = link_find(&speaker.sink, AUDIOD_ENDPOINT_ADDED, speaker.sink.serial, &added, sizeof(added), 2000);
	CHECK(got == 1 && speaker.sink.received >= 0, "sink added");
	if (got != 1 || speaker.sink.received < 0)
		return;

	/* Maps the ring the sink is read from. */
	memory = mmap(NULL, added.shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, speaker.sink.received, 0);
	(void)close(speaker.sink.received);
	speaker.sink.received = -1;
	if (memory == MAP_FAILED)
		return;

	/* The ring's header and then its frames. */
	speaker.sink_ring.shm = memory;
	speaker.sink_ring.frames = (int16_t *)(void *)((uint8_t *)memory + AUDIOD_SHM_HEADER);
	speaker.sink_ring.capacity = added.capacity_frames;
	speaker.sink_ring.bytes = added.shm_bytes;

	/* Sounds are routed to it. */
	memset(&route, 0, sizeof(route));
	route.header.type = AUDIOD_ROUTE_SET;
	route.header.length = sizeof(route);
	route.route = AUDIOD_ROUTE_MEDIA;
	route.output = added.id;
	link_send(&speaker.sink, &route, sizeof(route));
	got = link_find(&speaker.sink, 0U, speaker.sink.serial, &result, sizeof(result), 2000);
	CHECK(got == 1 && result.header.type == AUDIOD_DONE, "sink routed");

	/* A second connection plays the tones. */
	status = link_open(&speaker.player);
	CHECK(status == 0, "player connects");
	memset(&create, 0, sizeof(create));
	create.header.type = AUDIOD_STREAM_CREATE;
	create.header.length = sizeof(create);
	create.header.stream = 1U;
	create.direction = AUDIOD_PLAYBACK;
	create.format = AUDIOD_FORMAT_S16_LE;
	create.channels = 2U;
	create.rate = 48000U;
	create.buffer_frames = 16384U;
	link_send(&speaker.player, &create, sizeof(create));
	got = link_find(&speaker.player, 0U, speaker.player.serial, &created, sizeof(created), 2000);
	CHECK(got == 1 && created.header.type == AUDIOD_STREAM_CREATED && speaker.player.received >= 0, "player's stream");
	if (got != 1 || speaker.player.received < 0)
		return;

	/* Maps the ring the player writes to. */
	memory = mmap(NULL, created.shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, speaker.player.received, 0);
	(void)close(speaker.player.received);
	speaker.player.received = -1;
	if (memory == MAP_FAILED)
		return;

	/* The ring's header and then its frames. */
	speaker.play_ring.shm = memory;
	speaker.play_ring.frames = (int16_t *)(void *)((uint8_t *)memory + AUDIOD_SHM_HEADER);
	speaker.play_ring.capacity = created.capacity_frames;
	speaker.play_ring.bytes = created.shm_bytes;
	speaker.play_position = 0U;
	speaker.quiet = TONE_QUIET;
	speaker_play();

	/* Starts the player's stream. */
	memset(&start, 0, sizeof(start));
	start.type = AUDIOD_STREAM_START;
	start.length = sizeof(start);
	start.stream = 1U;
	link_send(&speaker.player, &start, sizeof(start));
	got = link_find(&speaker.player, 0U, speaker.player.serial, &result, sizeof(result), 2000);
	CHECK(got == 1 && result.header.type == AUDIOD_DONE, "player started");
	speaker.playing = 1;
}

/* Closes the speaker's connections and rings. */
static void
speaker_close(
	void)
{
	link_close(&speaker.sink);
	link_close(&speaker.player);
	if (speaker.sink_ring.shm != NULL)
		(void)munmap(speaker.sink_ring.shm, speaker.sink_ring.bytes);

	/* The player's map too. */
	if (speaker.play_ring.shm != NULL)
		(void)munmap(speaker.play_ring.shm, speaker.play_ring.bytes);

	/* Nothing of either ring is left. */
	memset(&speaker.sink_ring, 0, sizeof(speaker.sink_ring));
	memset(&speaker.play_ring, 0, sizeof(speaker.play_ring));
	speaker.playing = 0;
}

/* Takes what reached the sink, keeps the player fed and empties both sockets. */
static void
speaker_pump(
	void)
{
	uint8_t bytes[4096];
	ssize_t got;

	/* Only a speaker that plays. */
	if (!speaker.playing)
		return;

	/* It takes what is due, then feeds the player. */
	speaker_hear();
	speaker_play();
	do {
		got = recv(speaker.sink.fd, bytes, sizeof(bytes), MSG_DONTWAIT);
	} while (got > 0);
	do {
		got = recv(speaker.player.fd, bytes, sizeof(bytes), MSG_DONTWAIT);
	} while (got > 0);
}

/*
 * Plays the sink at its own rate, as a device does: from its first samples,
 * 48000 a second.  A sample is heard when the sink comes to it; where a tone
 * starts there, that moment is kept.
 */
static void
speaker_hear(
	void)
{
	struct ring *ring;
	uint64_t written;
	uint64_t read;
	uint64_t upto;
	uint64_t at;
	int64_t now;
	int value;
	int level;

	/* What was written to the sink and what was taken. */
	ring = &speaker.sink_ring;
	written = audiod_position_load(&ring->shm->write_position, &ring->shm->write_sequence);
	read = audiod_position_load(&ring->shm->read_position, &ring->shm->read_sequence);
	now = now_ns();
	if (speaker.base_ns == 0) {
		if (written == read)
			return;

		/* The clock starts with the first frames. */
		speaker.base_ns = now;
		speaker.base_position = read;
	}

	/* The frames due by now. */
	upto = speaker.base_position + (uint64_t)((now - speaker.base_ns) * 48 / 1000000);

	/* A sink with nothing to play waits, its clock with it. */
	if (upto > written) {
		speaker.base_ns += (int64_t)(upto - written) * 1000000 / 48;
		upto = written;
	}

	/* Notes where each tone starts. */
	for (at = read; at < upto; at++) {
		value = ring->frames[(at % ring->capacity) * 2U];
		level = abs(value);
		if (level > SINK_THRESHOLD) {
			if (speaker.quiet >= TONE_QUIET && speaker.count < TONES_MAX) {
				speaker.heard[speaker.count] = speaker.base_ns + (int64_t)(at - speaker.base_position) * 1000000 / 48;
				speaker.count++;
			}

			/* Sound ends the quiet. */
			speaker.quiet = 0;
		} else {
			speaker.quiet++;
		}
	}

	/* What was heard is taken from the ring. */
	audiod_position_store(&ring->shm->read_position, &ring->shm->read_sequence, upto);
}

/* Keeps the player a few periods ahead: a tone of 20 ms once a second of its samples, the rest quiet. */
static void
speaker_play(
	void)
{
	struct ring *ring;
	uint64_t read;
	uint64_t at;
	int16_t value;

	/* What the mixer has taken of the player's stream. */
	ring = &speaker.play_ring;
	read = audiod_position_load(&ring->shm->read_position, &ring->shm->read_sequence);
	while (speaker.play_position < read + 4096U) {
		at = speaker.play_position;
		value = 0;
		if (at % 48000U < TONE_FRAMES)
			value = (int16_t)(TONE_AMPLITUDE * sin(2.0 * TEST_PI * 1000.0 * (double)(at % 48000U) / 48000.0));

		/* The same sample on both channels. */
		ring->frames[(at % ring->capacity) * 2U] = value;
		ring->frames[(at % ring->capacity) * 2U + 1U] = value;
		speaker.play_position++;
	}

	/* Tells the mixer how far it was written. */
	audiod_position_store(&ring->shm->write_position, &ring->shm->write_sequence, speaker.play_position);
}

/* audio-source: the streams and their times, the refusals and audiod going away. */
static void
test_sources(
	void)
{
	struct audio_source *monitor;
	struct audio_source *capture;
	uint64_t frames;
	int64_t last_end;
	int64_t time_ns;
	int16_t samples[2048];
	uint32_t count;
	int steady;
	int status;
	int64_t until;
	int64_t now;

	/* The sources without audiod. */
	printf("sources\n");
	status = audio_source_open(AUDIOD_MONITOR, &monitor);
	CHECK(status != 0 && monitor == NULL, "no audiod: not opened");

	/* With audiod both open. */
	audiod_start(1);
	status = audio_source_open(AUDIOD_MONITOR, &monitor);
	CHECK(status == 0, "monitor opened");
	status = audio_source_open(AUDIOD_CAPTURE, &capture);
	CHECK(status == 0, "capture opened");
	if (monitor == NULL || capture == NULL)
		return;

	/* A second of each: about 48000 frames, one time after another, ending about now. */
	source_listen(monitor, 1.0, &frames, &steady, &last_end);
	CHECK(frames > 40000 && frames < 56000, "a second of the monitor");
	CHECK(steady, "monitor times follow each other");
	CHECK(llabs(last_end - now_ns()) < 200000000, "monitor times are now");
	CHECK(audio_source_overruns(monitor) == 0U, "nothing of the monitor dropped");
	source_listen(capture, 1.0, &frames, &steady, &last_end);
	CHECK(frames > 40000, "a second of the microphone");
	CHECK(last_end <= now_ns() + 50000000, "microphone times are past");

	/* audiod goes: the reading says so. */
	audiod_stop();
	until = now_ns() + 2000000000LL;
	for (;;) {
		/* Reads on until the reading fails. */
		status = audio_source_read(monitor, samples, 1024U, &count, &time_ns);
		sleep_ms(10);
		if (status != 0)
			break;

		/* Gives up once the time is up. */
		now = now_ns();
		if (now >= until)
			break;
	}

	/* It failed, and both are let go of. */
	CHECK(status != 0, "monitor lost");
	audio_source_close(monitor);
	audio_source_close(capture);

	/* Another user's seat: the monitor is refused, the microphone is not. */
	audiod_start(0);
	status = audio_source_open(AUDIOD_MONITOR, &monitor);
	CHECK(status == EACCES, "monitor refused");
	status = audio_source_open(AUDIOD_CAPTURE, &capture);
	CHECK(status == 0, "microphone allowed");
	audio_source_close(capture);
	audiod_stop();
}

/* Reads a source for seconds: the frames, whether each run began where the last ended (20 ms), and the last end. */
static void
source_listen(
	struct audio_source *source,
	double seconds,
	uint64_t *frames,
	int *steady,
	int64_t *last_end)
{
	int16_t samples[2048];
	uint32_t count;
	int64_t time_ns;
	int64_t until;
	int status;
	int64_t now;
	long long apart;

	/* Nothing read yet, and no hole. */
	*frames = 0;
	*steady = 1;
	*last_end = 0;
	until = now_ns() + (int64_t)(seconds * 1e9);
	for (;;) {
		/* Listens until the time is up. */
		now = now_ns();
		if (now >= until)
			break;

		/* What the source has now. */
		status = audio_source_read(source, samples, 1024U, &count, &time_ns);
		if (status != 0)
			break;

		/* Waits when nothing is there. */
		if (count == 0U) {
			sleep_ms(5);
			continue;
		}

		/* More than 20 ms between two readings is a hole. */
		apart = llabs(time_ns - *last_end);
		if (*last_end != 0 && apart > 20000000)
			*steady = 0;

		/* Where this reading ends. */
		*last_end = time_ns + (int64_t)count * 1000000000 / 48000;
		*frames += count;
	}
}

/* Twenty seconds of tones and white pictures, the system's sound and the microphone. */
static void
test_sync(
	void)
{
	struct run run;
	struct analysis analysis;

	/* Twenty seconds with audiod up all along. */
	printf("sync: 20 s\n");
	audiod_start(1);
	speaker.count = 0;
	speaker_open();
	record(&run, "sync", RECORD_SYSTEM_SOUND | RECORD_MICROPHONE, 20.0);
	CHECK(run.done.error == 0 && run.path[0] != '\0', "a file kept");
	CHECK(run.done.flags == 0U, "no sound missing");
	analyse(&run, &analysis);
	CHECK(analysis.video == 1 && analysis.audio == 1, "a picture and a sound track");
	pairs_check(&run, &analysis, run.first_ns + 100000000, run.last_ns - 500000000, 17, "sync pairs");
	lengths_check(&analysis, "sync lengths");
	free(analysis.sound);
	speaker_close();
	audiod_stop();
}

/* audiod killed for three seconds in the middle: the recording goes on, silent meanwhile, then in step again. */
static void
test_restart(
	void)
{
	struct run run;
	struct analysis analysis;
	int64_t killed;
	int64_t restarted;
	int64_t until;
	size_t at;
	size_t first;
	size_t last;
	int loudest;
	int64_t now;
	int level;

	/* audiod goes and comes back in the middle of a recording. */
	printf("restart: audiod killed and started again\n");
	audiod_start(1);
	speaker.count = 0;
	speaker_open();
	run_open(&run, "restart", RECORD_SYSTEM_SOUND | RECORD_MICROPHONE);
	run_record(&run, 6.0);
	killed = now_ns();
	audiod_stop();
	speaker_close();
	until = now_ns() + 3000000000LL;
	for (;;) {
		/* Records on until the time is up. */
		now = now_ns();
		if (now >= until)
			break;

		/* A fifth of a second at a time. */
		run_record(&run, 0.2);
	}

	/* audiod comes back. */
	audiod_start(1);
	restarted = now_ns();
	speaker_open();
	run_record(&run, 10.0);
	run_stop(&run);

	/* The file is kept and marked. */
	CHECK(run.done.error == 0 && run.path[0] != '\0', "a file kept");
	CHECK(run.done.flags == 3U, "both marked as partial");
	analyse(&run, &analysis);
	CHECK(analysis.video == 1 && analysis.audio == 1, "a picture and a sound track");
	pairs_check(&run, &analysis, run.first_ns + 100000000, killed - 500000000, 4, "pairs before");
	pairs_check(&run, &analysis, restarted + 2000000000, run.last_ns - 500000000, 6, "pairs after");
	lengths_check(&analysis, "restart lengths");

	/* Nothing while audiod was gone. */
	first = (size_t)((double)(killed + 500000000 - run.first_ns) / 1e9 * 48000.0);
	last = (size_t)((double)(restarted - 100000000 - run.first_ns) / 1e9 * 48000.0);
	loudest = 0;
	for (at = first; at < last && at < analysis.sound_count; at++) {
		/* The loudest sample of the gap. */
		level = abs(analysis.sound[at]);
		if (level > loudest)
			loudest = level;
	}

	/* The gap was recorded, and quietly. */
	CHECK(last > first && loudest < 300, "silent while audiod was gone");
	free(analysis.sound);
	speaker_close();
	audiod_stop();
}

/* Nothing playing, the microphone only, both, neither, and no audiod at all. */
static void
test_kinds(
	void)
{
	static const struct {
		const char *name;
		uint32_t flags;
		int audiod;
		int audio;
		uint32_t done_flags;
	} kinds[] = {
		{ "silent", RECORD_SYSTEM_SOUND, 1, 1, 0U },
		{ "microphone", RECORD_MICROPHONE, 1, 1, 0U },
		{ "both", RECORD_SYSTEM_SOUND | RECORD_MICROPHONE, 1, 1, 0U },
		{ "neither", 0U, 1, 0, 0U },
		{ "no-audiod", RECORD_SYSTEM_SOUND | RECORD_MICROPHONE, 0, 0, 3U }
	};
	struct run run;
	struct analysis analysis;
	size_t index;
	size_t at;
	int loudest;
	int level;

	/* Each choice of sounds, with and without audiod. */
	for (index = 0U; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		printf("kind: %s\n", kinds[index].name);
		if (kinds[index].audiod)
			audiod_start(1);

		/* Five seconds of this kind. */
		record(&run, kinds[index].name, kinds[index].flags, 5.0);
		CHECK(run.done.error == 0 && run.path[0] != '\0', "a file kept");
		CHECK(run.done.flags == kinds[index].done_flags, "what is missing");
		analyse(&run, &analysis);
		CHECK(analysis.video == 1 && analysis.audio == kinds[index].audio, "tracks");
		if (analysis.audio == 1) {
			lengths_check(&analysis, kinds[index].name);
			loudest = 0;
			for (at = 0U; at < analysis.sound_count; at++) {
				/* The loudest sample of the track. */
				level = abs(analysis.sound[at]);
				if (level > loudest)
					loudest = level;
			}

			/* Long enough, and quiet. */
			CHECK(analysis.sound_count > 200000U && loudest < 300, "five seconds of silence");
		}

		/* The samples are done with. */
		free(analysis.sound);
		audiod_stop();
	}
}

/* Another user's seat: the system's sound is refused, the microphone is recorded. */
static void
test_refused(
	void)
{
	struct run run;
	struct analysis analysis;

	/* Another user's seat is refused the monitor. */
	printf("refused: the monitor\n");
	audiod_start(0);
	record(&run, "refused", RECORD_SYSTEM_SOUND | RECORD_MICROPHONE, 3.0);
	CHECK(run.done.error == 0 && run.path[0] != '\0', "a file kept");
	CHECK(run.done.flags == 1U, "the system's sound is missing");
	analyse(&run, &analysis);
	CHECK(analysis.video == 1 && analysis.audio == 1, "the microphone's track");
	lengths_check(&analysis, "refused lengths");
	free(analysis.sound);
	audiod_stop();
}

/* A whole recording of a length. */
static void
record(
	struct run *run,
	const char *name,
	uint32_t flags,
	double seconds)
{
	run_open(run, name, flags);
	run_record(run, seconds);
	run_stop(run);
}

/* Starts the recorder with a home of its own, sends START and waits for READY. */
static void
run_open(
	struct run *run,
	const char *name,
	uint32_t flags)
{
	struct record_start start;
	char home[1024];
	char number[16];
	size_t sent;
	int pair[2];
	int status;
	int64_t until;
	int64_t now;

	/* The messages start from an empty reader. */
	memset(run, 0, sizeof(*run));
	record_reader_start(&run->reader);

	/* Only the tones heard from now get their white picture. */
	run->shown = speaker.count;
	(void)snprintf(home, sizeof(home), "%s/%s", work, name);
	(void)mkdir(home, 0755);
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	CHECK(status == 0, "socketpair");
	(void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
	run->pid = fork();
	if (run->pid == 0) {
		(void)snprintf(number, sizeof(number), "%d", pair[1]);
		(void)setenv(RECORD_SOCKET_VARIABLE, number, 1);
		(void)setenv("HOME", home, 1);
		execl(recorder_path, recorder_path, (char *)NULL);
		_exit(127);
	}

	/* The other end is the recorder's now. */
	(void)close(pair[1]);
	run->socket = pair[0];

	/* START for the test's picture size. */
	memset(&start, 0, sizeof(start));
	record_header_set(&start.header, RECORD_START, sizeof(start));
	start.width = PICTURE_WIDTH;
	start.height = PICTURE_HEIGHT;
	start.longest = 1920;
	start.rate = 30;
	start.flags = RECORD_ALLOW_SOFTWARE | flags;
	sent = 0U;
	(void)record_send(run->socket, &start, &sent, -1);
	until = now_ns() + (int64_t)WAIT_MS * 1000000;
	while (!run->readied && !run->finished) {
		/* Gives up once the time is up. */
		now = now_ns();
		if (now >= until)
			break;

		/* The speaker plays on while the recorder gets ready. */
		speaker_pump();
		run_pump(run, 2);
	}

	/* The recorder said it is ready. */
	CHECK(run->readied, "ready");
}

/* Reads what the recorder sent, waiting a little. */
static void
run_pump(
	struct run *run,
	int timeout_ms)
{
	struct pollfd polled;
	int ready;
	int filled;

	/* A closed socket only lets the time pass. */
	if (run->socket < 0 || run->closed) {
		sleep_ms(timeout_ms);
		return;
	}

	/* Waits a little for bytes. */
	polled.fd = run->socket;
	polled.events = POLLIN;
	polled.revents = 0;
	ready = poll(&polled, 1, timeout_ms);
	if (ready <= 0)
		return;

	/* What came is read and taken. */
	filled = record_reader_fill(&run->reader, run->socket);
	run_take(run);
	if (filled < 0)
		run->closed = 1;
}

/* Handles the recorder's messages. */
static void
run_take(
	struct run *run)
{
	union record_message message;
	int descriptor;
	int taken;
	void *map;
	unsigned index;

	/* Takes every whole message there is. */
	for (;;) {
		taken = record_reader_next(&run->reader, 0, &message, &descriptor);
		if (taken != 1)
			break;

		/* Each kind is noted in the run. */
		switch (message.header.type) {
		case RECORD_SLOT:
			index = message.slot.index;
			run->slot[index] = message.slot;
			map = mmap(NULL, (size_t)message.slot.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
			run->map[index] = map == MAP_FAILED ? NULL : map;
			(void)close(descriptor);
			break;
		case RECORD_READY:
			run->ready = message.ready;
			run->readied = 1;
			for (index = 0U; index < run->ready.slots; index++)
				run->free[index] = 1;

			/* Every slot is the test's from here. */
			break;
		case RECORD_FREE:
			run->free[message.free.index] = 1;
			break;
		case RECORD_DONE:
			run->done = message.done;
			(void)snprintf(run->path, sizeof(run->path), "%s", (const char *)message.bytes + sizeof(message.done));
			run->finished = 1;
			break;
		default:
			break;
		}
	}
}

/* Sends a flat picture shown at time_ns; a dark one is dropped when no slot is free, as the compositor drops. */
static void
run_picture(
	struct run *run,
	int64_t time_ns,
	int luma,
	int wait)
{
	struct record_picture picture;
	uint32_t coded_width;
	uint32_t coded_height;
	unsigned index;
	size_t sent;
	int64_t until;
	int64_t now;

	/* A slot must come free in time. */
	until = now_ns() + (int64_t)WAIT_MS * 1000000;
	for (;;) {
		for (index = 0U; index < run->ready.slots; index++) {
			if (run->free[index])
				break;
		}

		/* One was found. */
		if (index < run->ready.slots)
			break;

		/* A picture nobody waits for is dropped. */
		if (!wait || run->finished)
			return;

		/* So is one whose slot does not come in time. */
		now = now_ns();
		if (now > until)
			return;

		/* The speaker plays on while a slot comes back. */
		speaker_pump();
		run_pump(run, 2);
	}

	/* A slot with no memory is left alone. */
	if (run->map[index] == NULL)
		return;

	/* The coded size of the picture. */
	coded_width = run->ready.coded_width;
	coded_height = run->ready.coded_height;
	memset(run->map[index] + run->slot[index].offset[0], luma, (size_t)coded_width * coded_height);
	memset(run->map[index] + run->slot[index].offset[1], 128, (size_t)coded_width * coded_height / 2U);
	run->free[index] = 0;
	memset(&picture, 0, sizeof(picture));
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	picture.slot = index;
	picture.time_ns = time_ns;
	sent = 0U;
	(void)record_send(run->socket, &picture, &sent, -1);
	if (run->first_ns == 0)
		run->first_ns = time_ns;

	/* The file's times are counted from the first picture. */
	run->last_ns = time_ns;
}

/* Sends 30 pictures a second for seconds, a white one for each tone the speaker hears. */
static void
run_record(
	struct run *run,
	double seconds)
{
	int64_t until;
	int64_t next;
	int64_t heard;
	int64_t now;

	/* A new speaker counts its tones again. */
	if (run->shown > speaker.count)
		run->shown = speaker.count;

	/* From now for the time asked. */
	until = now_ns() + (int64_t)(seconds * 1e9);
	next = now_ns();
	for (;;) {
		/* Ends with the time or with the recorder. */
		now = now_ns();
		if (now >= until || run->finished)
			break;

		/* The speaker plays on. */
		speaker_pump();
		if (run->shown < speaker.count) {
			heard = speaker.heard[run->shown];
			run->shown++;
			if (heard <= run->last_ns)
				heard = run->last_ns + 1000000;

			/* The white picture carries the time the tone was heard. */
			run_picture(run, heard, LUMA_WHITE, 1);
			next = heard + PICTURE_STEP_NS;
		}

		/* A dark picture at its step, never at or before the last one. */
		now = now_ns();
		if (now >= next) {
			if (now <= run->last_ns)
				now = run->last_ns + 1000000;

			/* Dropped rather than waited for. */
			run_picture(run, now, LUMA_DARK, 0);
			next += PICTURE_STEP_NS;
		}

		/* Takes what the recorder sends. */
		run_pump(run, 2);
	}
}

/* Says STOP and waits for DONE and the recorder's end. */
static void
run_stop(
	struct run *run)
{
	struct record_stop stop;
	size_t sent;
	int64_t until;
	int waited;
	pid_t child;
	int64_t now;

	/* STOP, after the last picture's time. */
	memset(&stop, 0, sizeof(stop));
	record_header_set(&stop.header, RECORD_STOP, sizeof(stop));
	stop.time_ns = now_ns();
	if (stop.time_ns <= run->last_ns)
		stop.time_ns = run->last_ns + 1000000;

	/* Sends it. */
	sent = 0U;
	(void)record_send(run->socket, &stop, &sent, -1);
	until = now_ns() + (int64_t)WAIT_MS * 1000000;
	while (!run->closed) {
		/* Gives up once the time is up. */
		now = now_ns();
		if (now >= until)
			break;

		/* The speaker plays on while the file is finished. */
		speaker_pump();
		run_pump(run, 2);
	}

	/* DONE came; then the recorder's end. */
	CHECK(run->finished, "DONE");
	for (;;) {
		child = waitpid(run->pid, &waited, WNOHANG);
		if (child == run->pid)
			break;

		/* A recorder still running past the time is killed. */
		now = now_ns();
		if (now > until) {
			(void)kill(run->pid, SIGKILL);
			(void)waitpid(run->pid, &waited, 0);
			CHECK(0, "the recorder ended");
			break;
		}

		/* Looks again in 10 ms. */
		sleep_ms(10);
	}

	/* It ended by itself and well. */
	CHECK(WIFEXITED(waited) && WEXITSTATUS(waited) == 0, "exit 0");
	(void)close(run->socket);
}

/* Reads a recording back with ffprobe and ffmpeg. */
static void
analyse(
	const struct run *run,
	struct analysis *analysis)
{
	char command[2400];
	int status;

	/* No file, nothing to read. */
	memset(analysis, 0, sizeof(*analysis));
	if (run->path[0] == '\0')
		return;

	/* The tracks, the pictures and the sound. */
	analyse_streams(run->path, analysis);
	analyse_pictures(run->path, analysis);
	if (analysis->audio == 1)
		analyse_sound(run->path, analysis);

	/* The whole file must decode without a word. */
	(void)snprintf(command, sizeof(command), "test -z \"$(ffmpeg -v error -i '%s' -fps_mode passthrough -enc_time_base:v 1/90000 -f null - 2>&1)\"", run->path);
	status = system(command);
	CHECK(status == 0, "decodes without errors");
}

/* The streams and their lengths. */
static void
analyse_streams(
	const char *path,
	struct analysis *analysis)
{
	char command[2400];
	char line[256];
	char type[32];
	double duration;
	FILE *pipe;
	char *got;
	int fields;
	int video;
	int audio;

	/* Asks ffprobe for each track's kind and length. */
	(void)snprintf(command, sizeof(command), "ffprobe -v error -show_entries stream=codec_type,duration -of csv=p=0 '%s'", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return;

	/* Reads them in order. */
	for (;;) {
		/* One track a line. */
		got = fgets(line, sizeof(line), pipe);
		if (got == NULL)
			break;

		/* A line without a duration is passed over. */
		fields = sscanf(line, "%31[^,],%lf", type, &duration);
		if (fields != 2)
			continue;

		/* Counted and timed by its kind. */
		video = strcmp(type, "video");
		audio = strcmp(type, "audio");
		if (video == 0) {
			analysis->video++;
			analysis->video_duration = duration;
		} else if (audio == 0) {
			analysis->audio++;
			analysis->audio_duration = duration;
		}
	}

	/* The list is read. */
	(void)pclose(pipe);
}

/* The sound, decoded to mono, and where each tone starts in it. */
static void
analyse_sound(
	const char *path,
	struct analysis *analysis)
{
	char command[2400];
	int16_t buffer[4096];
	size_t got;
	size_t room;
	size_t at;
	int quiet;
	FILE *pipe;
	int level;

	/* Decodes the sound to mono samples. */
	(void)snprintf(command, sizeof(command), "ffmpeg -v error -i '%s' -map 0:a -ac 1 -ar 48000 -f s16le -", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return;

	/* Reads it all into one buffer. */
	room = 0U;
	for (;;) {
		got = fread(buffer, sizeof(buffer[0]), 4096U, pipe);
		if (got == 0U)
			break;

		/* The buffer grows as needed. */
		if (analysis->sound_count + got > room) {
			room = (analysis->sound_count + got) * 2U;
			analysis->sound = realloc(analysis->sound, room * sizeof(buffer[0]));
			if (analysis->sound == NULL)
				exit(2);
		}

		/* Appends what came. */
		memcpy(analysis->sound + analysis->sound_count, buffer, got * sizeof(buffer[0]));
		analysis->sound_count += got;
	}

	/* The sound is read. */
	(void)pclose(pipe);

	/* A tone starts where sound follows enough quiet. */
	quiet = TONE_QUIET;
	for (at = 0U; at < analysis->sound_count; at++) {
		level = abs(analysis->sound[at]);
		if (level > TONE_THRESHOLD) {
			if (quiet >= TONE_QUIET && analysis->tones < TONES_MAX) {
				analysis->tone[analysis->tones] = (double)at / 48000.0;
				analysis->tones++;
			}

			/* Sound ends the quiet. */
			quiet = 0;
		} else {
			quiet++;
		}
	}
}

/* The times of the pictures that turn white. */
static void
analyse_pictures(
	const char *path,
	struct analysis *analysis)
{
	static double times[PICTURES_MAX];
	static uint8_t frame[PICTURE_WIDTH * PICTURE_HEIGHT];
	char command[2400];
	char line[256];
	size_t each;
	unsigned long sum;
	FILE *pipe;
	int count;
	int index;
	int white;
	int before;
	char *got;
	int fields;
	size_t taken;

	/* Asks ffprobe for each picture's time. */
	(void)snprintf(command, sizeof(command), "ffprobe -v error -select_streams v:0 -show_entries packet=pts_time -of csv=p=0 '%s'", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return;

	/* Reads them in order. */
	count = 0;
	while (count < PICTURES_MAX) {
		/* One picture's time a line. */
		got = fgets(line, sizeof(line), pipe);
		if (got == NULL)
			break;

		/* Kept when it reads as a time. */
		fields = sscanf(line, "%lf", &times[count]);
		if (fields == 1)
			count++;
	}

	/* The times are read. */
	(void)pclose(pipe);

	/* Decodes the pictures to grey. */
	(void)snprintf(command, sizeof(command), "ffmpeg -v error -i '%s' -map 0:v -fps_mode passthrough -enc_time_base:v 1/90000 -f rawvideo -pix_fmt gray -", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return;

	/* Notes each picture that turns white. */
	before = 0;
	for (index = 0; index < count; index++) {
		/* One grey picture. */
		taken = fread(frame, 1U, sizeof(frame), pipe);
		if (taken != sizeof(frame))
			break;

		/* White when its mean is past the middle. */
		sum = 0U;
		for (each = 0U; each < sizeof(frame); each++)
			sum += frame[each];

		/* The mean against the middle. */
		white = sum / sizeof(frame) > 128U;
		if (white && !before && analysis->whites < TONES_MAX) {
			analysis->white[analysis->whites] = times[index];
			analysis->whites++;
		}

		/* Remembered for the next one. */
		before = white;
	}

	/* As many as ffprobe listed. */
	CHECK(index == count, "every picture decoded");
	(void)pclose(pipe);
}

/* The value of a list nearest to value (a large one when the list is empty). */
static double
nearest(
	const double *values,
	int count,
	double value)
{
	double best;
	int index;
	double apart;
	double kept;

	/* A far value until one is met. */
	best = 1e9;
	for (index = 0; index < count; index++) {
		/* Kept when nearer than the best so far. */
		apart = fabs(values[index] - value);
		kept = fabs(best - value);
		if (apart < kept)
			best = values[index];
	}

	/* The nearest one. */
	return best;
}

/*
 * Each tone heard between two times has its sound and its white picture
 * within 40 ms of each other.  A tone heard just as the recording begins
 * was mixed before its sound was opened, so a caller starts a little after.
 */
static void
pairs_check(
	const struct run *run,
	const struct analysis *analysis,
	int64_t from_ns,
	int64_t to_ns,
	int least,
	const char *name)
{
	double at;
	double tone;
	double white;
	double worst;
	int index;
	int pairs;
	double apart;

	/* No pair yet. */
	pairs = 0;
	worst = 0.0;
	for (index = 0; index < speaker.count; index++) {
		if (speaker.heard[index] < from_ns || speaker.heard[index] > to_ns)
			continue;

		/* Its sound and its picture, from the start of the file. */
		at = (double)(speaker.heard[index] - run->first_ns) / 1e9;
		tone = nearest(analysis->tone, analysis->tones, at);
		white = nearest(analysis->white, analysis->whites, at);
		/* The worst pair, and each one too far apart. */
		apart = fabs(tone - white);
		if (apart > worst)
			worst = apart;

		/* Too far apart is told. */
		if (apart > 0.040)
			printf("  pair at %.3f s: sound %.3f, picture %.3f\n", at, tone, white);

		/* One more pair. */
		pairs++;
	}

	/* The result of this span. */
	printf("  %s: %d pairs of %d tones heard, %d in the sound, %d white pictures, at most %.1f ms apart\n",
	       name, pairs, speaker.count, analysis->tones, analysis->whites, worst * 1000.0);
	CHECK(pairs >= least, "enough pairs");
	CHECK(worst <= 0.040, "sound and picture within 40 ms");
}

/* The sound and the pictures are of one length within 30 ms. */
static void
lengths_check(
	const struct analysis *analysis,
	const char *name)
{
	printf("  %s: picture %.3f s, sound %.3f s\n", name, analysis->video_duration, analysis->audio_duration);
	CHECK(fabs(analysis->video_duration - analysis->audio_duration) <= 0.030, "one length");
}
