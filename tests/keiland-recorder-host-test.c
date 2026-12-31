/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recorder (userland/desktop/recorder): the
 * messages, the quantizer rule and the size rule, then the program itself
 * driven as the compositor drives it, with pictures in its shared slots.
 *
 *   keiland-recorder-host-test RECORDER WORKDIR FULL-RECORDER
 *
 * FULL-RECORDER is the recorder built with a disk that is nearly full
 * (tests/keiland-recorder-host-full.h).
 *
 * Each scenario has a home of its own under WORKDIR, where its recording is
 * left.  Every recording kept is checked with ffprobe (the pictures, their
 * times, the key pictures and the colour) and decoded with ffmpeg.
 */

#include "userland/desktop/recorder/rate.h"
#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition, name) check((condition) != 0, (name), __LINE__)

/* The longest the test waits for the recorder to say something. */
#define WAIT_MS		60000

/* A picture's step at 30 pictures a second, and the times of the recording start. */
#define STEP_US		33333
#define BASE_NS		1000000000000LL

/* The most pictures one recording of the test has. */
#define PICTURES_MAX	400

/* What a picture shows: a flat grey, a moving box, or noise. */
enum paint {
	PAINT_FLAT,
	PAINT_BOX,
	PAINT_NOISE
};

/* One recorder process as the compositor sees it. */
struct run {
	pid_t pid;
	int socket;
	struct record_reader reader;
	struct record_slot slot[RECORD_SLOTS_MAX];
	uint8_t *map[RECORD_SLOTS_MAX];
	int descriptor[RECORD_SLOTS_MAX];
	int free[RECORD_SLOTS_MAX];
	unsigned slots;
	struct record_ready ready;
	int readied;
	struct record_done done;
	char path[RECORD_MESSAGE_MAX];
	int finished;
	int closed;
	struct record_status status;
	unsigned statuses;
	unsigned seed;
};

/* What ffprobe said of a file's pictures. */
struct probe {
	int count;
	double time[PICTURES_MAX];
	int key[PICTURES_MAX];
};

static unsigned checks;
static unsigned failures;
static const char *recorder_path;
static const char *full_path;
static const char *work;

static void check(int passed, const char *name, int line);
static void test_fit(void);
static void test_rate(void);
static void test_wire(void);
static void test_plain(void);
static void test_keys(void);
static void test_closed(void);
static void test_terminated(void);
static void test_empty(void);
static void test_names(void);
static void test_full(void);
static void test_killed(void);
static void test_moved(void);
static void test_removed(void);
static void test_disk_full(void);
static void test_broken(void);
static void test_environment(void);
static void home_make(const char *name, char *home, size_t size);
static int run_open(struct run *run, const char *home, rlim_t file_limit);
static void run_start(struct run *run, uint32_t width, uint32_t height);
static int run_pump(struct run *run, int timeout_ms);
static void run_take(struct run *run);
static int run_ready(struct run *run);
static int run_picture(struct run *run, int64_t time_us, enum paint paint);
static int run_all_free(struct run *run);
static void run_stop(struct run *run, int64_t time_us);
static int run_wait(struct run *run);
static void run_end(struct run *run);
static void run_send(struct run *run, const void *message);
static void paint_slot(struct run *run, unsigned index, enum paint paint);
static int videos_count(const char *home, char *first, size_t size);
static void probe_file(const char *path, struct probe *probe);
static int probe_stream(const char *path, const char *expected);
static int decodes_cleanly(const char *path);
static int64_t now_ms(void);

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

/* The sizes pictures are recorded in. */
static void
test_fit(void)
{
	struct record_size size;

	/* A screen inside the limit keeps its size; the coded width rounds up to 16. */
	record_fit(1366, 768, 1920, &size);
	CHECK(size.width == 1366 && size.height == 768, "1366x768 visible");
	CHECK(size.coded_width == 1376 && size.coded_height == 768, "1366x768 coded");

	/* A wide screen shrinks its width to the limit and keeps its ratio. */
	record_fit(2880, 1800, 1920, &size);
	CHECK(size.width == 1920 && size.height == 1200, "2880x1800 visible");
	CHECK(size.coded_width == 1920 && size.coded_height == 1200, "2880x1800 coded");

	/* 1080 rows are not a whole number of macroblocks. */
	record_fit(1920, 1080, 1920, &size);
	CHECK(size.height == 1080 && size.coded_height == 1088, "1920x1080 coded");

	/* A tall screen shrinks its height. */
	record_fit(1080, 2400, 1920, &size);
	CHECK(size.width == 864 && size.height == 1920, "1080x2400 visible");

	/* No limit: only cut to even. */
	record_fit(2560, 1440, 0, &size);
	CHECK(size.width == 2560 && size.height == 1440, "2560x1440 kept");
	record_fit(1001, 601, 0, &size);
	CHECK(size.width == 1000 && size.height == 600, "1001x601 cut to even");
	CHECK(size.coded_width == 1008 && size.coded_height == 608, "1001x601 coded");
}

/* The quantizer rule, second by second. */
static void
test_rate(void)
{
	struct record_rate rate;
	unsigned quantizer;
	int second;

	/* It starts at 26 and does not move inside a second. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 5000000);
	quantizer = record_rate_step(&rate, 999999);
	CHECK(quantizer == 26, "no move inside a second");

	/* A still screen (0.8 Mbit/s) lowers it one a second down to 22. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 100000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 25, "low rate lowers by 1");
	for (second = 2; second <= 8; second++) {
		record_rate_add(&rate, 100000);
		quantizer = record_rate_step(&rate, (int64_t)second * 1000000);
	}

	/* The rate settled at its floor. */
	CHECK(quantizer == 22, "floor 22");

	/* A second of 32 Mbit/s raises it by 4. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 4000000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 30, "peak raises by 4");

	/* Then 16 Mbit/s: the average is 24, above 12, so it rises by 2, up to 34. */
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 2000000);
	CHECK(quantizer == 32, "high average raises by 2");
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 3000000);
	CHECK(quantizer == 34, "up to 34");
	record_rate_add(&rate, 2000000);
	quantizer = record_rate_step(&rate, 4000000);
	CHECK(quantizer == 34, "ceiling 34");

	/* An average between 6 and 12 Mbit/s keeps it. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 1100000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 26, "middle keeps");

	/* The average looks back four seconds only: the peak leaves it in the fifth. */
	record_rate_start(&rate, 0);
	record_rate_add(&rate, 3500000);
	quantizer = record_rate_step(&rate, 1000000);
	CHECK(quantizer == 30, "28 Mbit/s is a peak");
	for (second = 2; second <= 4; second++) {
		record_rate_add(&rate, 100000);
		quantizer = record_rate_step(&rate, (int64_t)second * 1000000);
	}

	/*
	 * Second 2 averages 3.6 MB over 2 s (14.4 Mbit/s) and raises it to 32;
	 * seconds 3 and 4 average 9.9 and 7.6 Mbit/s and keep it.
	 */
	CHECK(quantizer == 32, "middle average of four seconds keeps");
	record_rate_add(&rate, 100000);
	quantizer = record_rate_step(&rate, 5000000);
	CHECK(quantizer == 31, "the peak left the average");
}

/* The framing: whole messages out of pieces, and broken ones refused. */
static void
test_wire(void)
{
	union record_message message;
	struct record_reader reader;
	struct record_picture picture;
	struct record_slot slot;
	int pair[2];
	int descriptor;
	int taken;
	int status;
	int state;
	size_t sent;

	/* A pair of sockets as the compositor and the recorder have. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	CHECK(status == 0, "socketpair");

	/* A message sent in two pieces comes out once, whole. */
	memset(&picture, 0, sizeof(picture));
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	picture.slot = 2;
	picture.time_ns = 1234567890123;
	record_reader_start(&reader);
	CHECK(write(pair[0], &picture, 10) == 10, "first piece");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 1, "bytes came");
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == 0, "not whole yet");
	CHECK(write(pair[0], (unsigned char *)&picture + 10, sizeof(picture) - 10) == (ssize_t)(sizeof(picture) - 10), "rest");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 1, "rest came");
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == 1 && message.picture.slot == 2 && message.picture.time_ns == 1234567890123, "picture whole");
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == 0, "nothing waiting");

	/* Another version is refused. */
	picture.header.version = 2;
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "version 2 sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == -1, "version 2 refused");

	/* A wrong size is refused. */
	record_reader_start(&reader);
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture) + 4);
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "long sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 1, &message, &descriptor);
	CHECK(taken == -1, "wrong size refused");

	/* A message of the other direction is refused. */
	record_reader_start(&reader);
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	CHECK(write(pair[0], &picture, sizeof(picture)) == (ssize_t)sizeof(picture), "picture sent");
	(void)record_reader_fill(&reader, pair[1]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == -1, "wrong direction refused");

	/* SLOT carries its descriptor. */
	record_reader_start(&reader);
	memset(&slot, 0, sizeof(slot));
	record_header_set(&slot.header, RECORD_SLOT, sizeof(slot));
	slot.index = 1;
	sent = 0;
	status = record_send(pair[1], &slot, &sent, pair[1]);
	CHECK(status == 0 && sent == sizeof(slot), "slot sent");
	(void)record_reader_fill(&reader, pair[0]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == 1 && message.slot.index == 1 && descriptor >= 0, "slot with descriptor");
	if (descriptor >= 0)
		(void)close(descriptor);

	/* A SLOT without a descriptor is broken. */
	sent = 0;
	status = record_send(pair[1], &slot, &sent, -1);
	CHECK(status == 0, "slot without descriptor sent");
	(void)record_reader_fill(&reader, pair[0]);
	taken = record_reader_next(&reader, 0, &message, &descriptor);
	CHECK(taken == -1, "slot without descriptor refused");
	record_reader_close(&reader);

	/* A closed peer ends the reading. */
	record_reader_start(&reader);
	(void)close(pair[0]);
	state = record_reader_fill(&reader, pair[1]);
	CHECK(state == -1, "closed peer");
	(void)close(pair[1]);
}

int
main(
	int argc,
	char **argv)
{
	/* The recorder under test and the folder of the homes. */
	if (argc != 4)
		return 2;

	/* The paths the script hands over. */
	recorder_path = argv[1];
	work = argv[2];
	full_path = argv[3];
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* The parts that need no program. */
	test_fit();
	test_rate();
	test_wire();

	/* The program, one scenario at a time. */
	test_plain();
	test_keys();
	test_closed();
	test_terminated();
	test_empty();
	test_names();
	test_full();
	test_killed();
	test_moved();
	test_removed();
	test_disk_full();
	test_broken();
	test_environment();

	/* The last line the script reads. */
	printf("keiland-recorder-host-test: %s (%u checks, %u failed)\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
	return failures == 0 ? 0 : 1;
}

/* 90 pictures of a 1366x768 screen, a second without one in the middle, then STOP. */
static void
test_plain(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	int64_t time_us;
	int64_t times[90];
	int index;
	int status;
	int correct;
	double wanted;

	/* Ninety pictures at their pace, with a second's gap, then STOP. */
	printf("plain: 90 pictures, a gap, STOP\n");
	home_make("plain", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 1366, 768);
	CHECK(run_ready(&run), "ready");
	CHECK(run.ready.width == 1366 && run.ready.height == 768, "visible 1366x768");
	CHECK(run.ready.coded_width == 1376 && run.ready.coded_height == 768, "coded 1376x768");
	CHECK(run.ready.hardware == 0 && run.ready.slots == 3, "software, 3 slots");
	CHECK(run.slot[0].bytes == 1376U * 768U * 3U / 2U && run.slot[0].pitch[0] == 1376 && run.slot[0].offset[1] == 1376U * 768U, "shared layout");

	/* A second passes without pictures after the 45th. */
	time_us = 0;
	for (index = 0; index < 90; index++) {
		if (index == 45)
			time_us += 1000000;

		/* The time asked for is kept to compare with the file's. */
		times[index] = time_us;
		status = run_picture(&run, time_us, PAINT_BOX);
		if (status != 0)
			break;

		/* The next picture is a step later. */
		time_us += STEP_US;
	}

	/* Stops a little after the last picture. */
	CHECK(index == 90, "all pictures sent");
	run_stop(&run, times[89] + 100000);
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(run.finished && run.done.error == 0, "DONE no error");
	CHECK(run.path[0] != '\0', "a file kept");

	/* The last picture lasts until STOP. */
	CHECK(run.done.duration_us == times[89] + 100000, "duration to STOP");

	/* Every picture at its time. */
	probe_file(run.path, &probe);
	CHECK(probe.count == 90, "90 pictures in the file");
	correct = probe.count == 90;
	for (index = 0; correct && index < 90; index++) {
		wanted = (double)times[index] / 1000000.0;
		if (probe.time[index] < wanted - 0.0001 || probe.time[index] > wanted + 0.0001)
			correct = 0;
	}

	/* The file starts with a key and keeps the times. */
	CHECK(correct, "times kept");
	CHECK(probe.count > 0 && probe.key[0], "first is a key");
	CHECK(probe_stream(run.path, "h264,1366,768,bt709"), "H.264 1366x768 bt709");
	CHECK(decodes_cleanly(run.path), "decodes");
	run_end(&run);
}

/* A still screen, a picture a second: a key every four seconds, and STATUS once a second. */
static void
test_keys(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	int index;
	int status;
	int keys;
	int64_t until;
	int64_t now;

	/* A still screen: one picture a second for eleven seconds. */
	printf("keys: a picture a second\n");
	home_make("keys", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index <= 10; index++) {
		status = run_picture(&run, (int64_t)index * 1000000, PAINT_FLAT);
		if (status != 0)
			break;
	}

	/* What the eleven seconds left behind. */
	CHECK(index == 11, "pictures sent");

	/*
	 * A STATUS comes each second of the recorder's own clock.  The eleven
	 * seconds also take the file past its ten-second sync.
	 */
	until = now_ms() + 11000;
	for (;;) {
		/* Takes what comes until the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* A tenth of a second of it at most. */
		(void)run_pump(&run, 100);
	}

	/* At least one report a second, with sane figures. */
	CHECK(run.statuses >= 9, "STATUS once a second");
	CHECK(run.status.pictures == 11 && run.status.disk_free > 0 && run.status.quantizer == 0, "STATUS says 11 pictures");

	/* Stops at the last picture's time and takes the exit. */
	run_stop(&run, 11000000);
	status = run_wait(&run);
	CHECK(status == 0 && run.done.error == 0, "DONE no error");

	/* Keys at 0, 4 and 8 seconds only. */
	probe_file(run.path, &probe);
	CHECK(probe.count == 11, "11 pictures in the file");
	keys = 0;
	for (index = 0; index < probe.count; index++) {
		if (!probe.key[index])
			continue;

		/* Keys fall every four seconds. */
		keys++;
		CHECK(index == 0 || index == 4 || index == 8, "key every four seconds");
	}

	/* Three keys, and a file that decodes. */
	CHECK(keys == 3, "three keys");
	CHECK(decodes_cleanly(run.path), "decodes");
	run_end(&run);
}

/* The compositor goes away: the file is ended. */
static void
test_closed(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	char path[1024];
	int index;
	int status;
	int count;

	/* The socket closes without STOP. */
	printf("closed: the socket closes\n");
	home_make("closed", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < 10; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* Every slot came back before the socket closes. */
	CHECK(run_all_free(&run), "all slots back");
	(void)close(run.socket);
	run.socket = -1;
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	count = videos_count(home, path, sizeof(path));
	CHECK(count == 1, "one file");

	/* The last picture lasts 1/30 s. */
	probe_file(path, &probe);
	CHECK(probe.count == 10, "10 pictures in the file");
	CHECK(probe_stream(path, "h264,640,360,bt709"), "H.264 640x360");
	CHECK(decodes_cleanly(path), "decodes");
	run_end(&run);
}

/* SIGTERM ends the recording as STOP does. */
static void
test_terminated(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	int index;
	int status;

	/* SIGTERM ends a recording as STOP does. */
	printf("terminated: SIGTERM\n");
	home_make("terminated", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < 10; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* Every slot came back before the signal. */
	CHECK(run_all_free(&run), "all slots back");
	(void)kill(run.pid, SIGTERM);
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(run.finished && run.done.error == 0, "DONE no error");
	probe_file(run.path, &probe);
	CHECK(probe.count == 10, "10 pictures in the file");
	CHECK(run.done.duration_us == 9 * STEP_US + 33333, "last picture 1/30 s");
	CHECK(decodes_cleanly(run.path), "decodes");
	run_end(&run);
}

/* No picture: no file, ENODATA. */
static void
test_empty(void)
{
	struct run run;
	char home[1024];
	char path[1024];
	int status;

	/* STOP before any picture leaves no file. */
	printf("empty: STOP without a picture\n");
	home_make("empty", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	CHECK(videos_count(home, path, sizeof(path)) == 1, "file made at START");
	run_stop(&run, 1000000);
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(run.finished && run.done.error == ENODATA && run.path[0] == '\0', "DONE ENODATA, no path");
	CHECK(videos_count(home, path, sizeof(path)) == 0, "file removed");
	run_end(&run);

	/* The compositor gone before a picture: no file either. */
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	(void)close(run.socket);
	run.socket = -1;
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(videos_count(home, path, sizeof(path)) == 0, "no file");
	run_end(&run);
}

/* A taken name is left alone and the next one used. */
static void
test_names(void)
{
	struct run run;
	char home[1024];
	char videos[1100];
	char name[1200];
	struct tm local;
	struct stat state;
	time_t now;
	time_t stamp;
	size_t length;
	int status;
	int second;
	int descriptor;
	int round;

	/* The name the time gives is taken already. */
	printf("names: the time's name is taken\n");
	home_make("names", home, sizeof(home));
	(void)snprintf(videos, sizeof(videos), "%s/Videos", home);
	(void)mkdir(videos, 0755);

	/* The names of the next seconds are taken. */
	now = time(NULL);
	for (second = 0; second < 30; second++) {
		stamp = now + second;
		(void)localtime_r(&stamp, &local);
		(void)strftime(name, sizeof(name), "recording-%Y%m%d-%H%M%S.mp4", &local);
		length = strlen(videos);
		memmove(name + length + 1, name, strlen(name) + 1);
		memcpy(name, videos, length);
		name[length] = '/';
		descriptor = open(name, O_WRONLY | O_CREAT, 0600);
		if (descriptor >= 0)
			(void)close(descriptor);
	}

	/* Two recordings take the next names and keep the taken files as they were. */
	for (round = 0; round < 2; round++) {
		status = run_open(&run, home, RLIM_INFINITY);
		CHECK(status == 0, "started");
		run_start(&run, 640, 360);
		CHECK(run_ready(&run), "ready");
		(void)run_picture(&run, 0, PAINT_BOX);
		run_stop(&run, STEP_US);
		status = run_wait(&run);
		CHECK(status == 0 && run.done.error == 0, "DONE no error");
		length = strlen(run.path);
		CHECK(length > 6 && (strcmp(run.path + length - 6, "-2.mp4") == 0 || strcmp(run.path + length - 6, "-3.mp4") == 0), "numbered name");
		status = stat(run.path, &state);
		CHECK(status == 0 && (state.st_mode & 0777) == 0600, "mode 0600");
		CHECK(decodes_cleanly(run.path), "decodes");
		run_end(&run);
	}
}

/* A file that may grow to 300 KB only: the recording stops with EFBIG and the file plays. */
static void
test_full(void)
{
	struct run run;
	struct probe probe;
	struct stat state;
	char home[1024];
	char path[1024];
	int index;
	int status;

	/* A file size limit stands in for a full disk. */
	printf("full: a file of at most 300 KB\n");
	home_make("full", home, sizeof(home));
	status = run_open(&run, home, 300 * 1024);
	CHECK(status == 0, "started");
	run_start(&run, 320, 180);
	CHECK(run_ready(&run), "ready");

	/* A still screen for over two seconds, then noise until the write fails. */
	for (index = 0; index < PICTURES_MAX && !run.finished; index++) {
		status = run_picture(&run, (int64_t)index * STEP_US, index < 75 ? PAINT_FLAT : PAINT_NOISE);
		if (status != 0)
			break;
	}

	/* The recorder ends with a failure once a write fails. */
	status = run_wait(&run);
	CHECK(status == 1, "exit 1");
	CHECK(run.finished && run.done.error == EFBIG, "DONE EFBIG");
	CHECK(run.path[0] != '\0', "the file kept");
	status = stat(run.path, &state);
	CHECK(status == 0 && (uint64_t)state.st_size == run.done.bytes && run.done.bytes <= 300U * 1024U, "cut to its whole fragments");
	probe_file(run.path, &probe);
	CHECK(probe.count >= 60, "the first fragment plays");
	CHECK(run.done.duration_us > 0 && run.done.duration_us <= (int64_t)probe.count * STEP_US + STEP_US, "its length");
	CHECK(decodes_cleanly(run.path), "decodes");
	run_end(&run);

	/* Noise from the start fails the first fragment: nothing is kept. */
	home_make("full-first", home, sizeof(home));
	status = run_open(&run, home, 100 * 1024);
	CHECK(status == 0, "started");
	run_start(&run, 320, 180);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < PICTURES_MAX && !run.finished; index++) {
		status = run_picture(&run, (int64_t)index * STEP_US, PAINT_NOISE);
		if (status != 0)
			break;
	}

	/* The recorder ends with a failure. */
	status = run_wait(&run);
	CHECK(status == 1, "exit 1");
	CHECK(run.finished && run.done.error == EFBIG && run.path[0] == '\0' && run.done.bytes == 0, "DONE EFBIG, no file");
	CHECK(videos_count(home, path, sizeof(path)) == 0, "removed");
	run_end(&run);
}

/* SIGKILL: the fragments written play. */
static void
test_killed(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	char path[1024];
	int index;
	int status;
	int count;

	/* SIGKILL leaves no chance to finish the file. */
	printf("killed: SIGKILL\n");
	home_make("killed", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 320, 180);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < 150; index++) {
		status = run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);
		if (status != 0)
			break;
	}

	/* Killed only once the pictures were taken. */
	CHECK(run_all_free(&run), "all slots back");
	(void)kill(run.pid, SIGKILL);
	status = run_wait(&run);
	CHECK(status == -SIGKILL, "killed");
	count = videos_count(home, path, sizeof(path));
	CHECK(count == 1, "one file");

	/* Two fragments of two seconds were written before. */
	probe_file(path, &probe);
	CHECK(probe.count >= 120, "two fragments play");
	CHECK(decodes_cleanly(path), "decodes");
	run_end(&run);
}

/* A file moved while it is written is written to its end, and DONE says so without a path. */
static void
test_moved(void)
{
	struct run run;
	struct probe probe;
	char home[1024];
	char path[1024];
	char moved[1100];
	int64_t until;
	int index;
	int status;
	int64_t now;

	/* The file is renamed under the recorder's feet. */
	printf("moved: the file renamed while recorded\n");
	home_make("moved", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < 5; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* The file is there before it is moved. */
	CHECK(videos_count(home, path, sizeof(path)) == 1, "one file");
	(void)snprintf(moved, sizeof(moved), "%s/elsewhere.mp4", home);
	status = rename(path, moved);
	CHECK(status == 0, "renamed");

	/* The recording goes on, and its disk is still told of. */
	for (index = 5; index < 10; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* Waits for a STATUS after the move. */
	until = now_ms() + WAIT_MS;
	while (run.statuses == 0U) {
		/* Gives up once the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* A tenth of a second of it at most. */
		(void)run_pump(&run, 100);
	}

	/* The disk is still known, and the slots go on coming back. */
	CHECK(run.statuses != 0U && run.status.disk_free > 0U && run.status.disk_free != UINT64_MAX, "STATUS tells the disk of the moved file");
	CHECK(run_all_free(&run), "all slots back");
	run_stop(&run, 10 * STEP_US);
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(run.finished && run.done.error == 0, "DONE no error");
	CHECK(run.done.flags == RECORD_DONE_MOVED && run.path[0] == '\0' && run.done.bytes > 0U, "DONE moved, no path");
	probe_file(moved, &probe);
	CHECK(probe.count == 10, "10 pictures in the moved file");
	CHECK(decodes_cleanly(moved), "decodes");
	run_end(&run);
}

/* A file removed while it is written: the recording goes on, and DONE says so without a path. */
static void
test_removed(void)
{
	struct run run;
	char home[1024];
	char path[1024];
	int index;
	int status;

	/* The file is removed under the recorder's feet. */
	printf("removed: the file removed while recorded\n");
	home_make("removed", home, sizeof(home));
	status = run_open(&run, home, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	CHECK(run_ready(&run), "ready");
	for (index = 0; index < 5; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* The file is there before it is removed. */
	CHECK(videos_count(home, path, sizeof(path)) == 1, "one file");
	status = unlink(path);
	CHECK(status == 0, "removed by the person");
	for (index = 5; index < 10; index++)
		(void)run_picture(&run, (int64_t)index * STEP_US, PAINT_BOX);

	/* The slots go on coming back. */
	CHECK(run_all_free(&run), "all slots back");
	run_stop(&run, 10 * STEP_US);
	status = run_wait(&run);
	CHECK(status == 0, "exit 0");
	CHECK(run.finished && run.done.error == 0, "DONE no error");
	CHECK(run.done.flags == RECORD_DONE_DELETED && run.path[0] == '\0', "DONE removed, no path");
	CHECK(videos_count(home, path, sizeof(path)) == 0, "no file");
	run_end(&run);
}

/* A disk with less than 300 MB free: no file is made and DONE is ENOSPC. */
static void
test_disk_full(void)
{
	const char *usual;
	struct run run;
	char home[1024];
	char path[1024];
	int status;

	/* A disk with too little room is refused at the start. */
	printf("disk full: less than 300 MB free at the start\n");
	home_make("disk-full", home, sizeof(home));
	usual = recorder_path;
	recorder_path = full_path;
	status = run_open(&run, home, RLIM_INFINITY);
	recorder_path = usual;
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	status = run_wait(&run);
	CHECK(status == 1, "exit 1");
	CHECK(run.finished && run.done.error == ENOSPC && run.path[0] == '\0' && !run.readied, "DONE ENOSPC before READY, no path");
	CHECK(videos_count(home, path, sizeof(path)) == 0, "no file");
	run_end(&run);
}

/* Messages out of the protocol end the recording with EPROTO, without a crash. */
static void
test_broken(void)
{
	static const char *const names[] = { "slot 99", "version 2", "wrong size", "picture before START", "START twice", "width 0", "slot the recorder did not give" };
	struct record_picture picture;
	struct record_start start;
	struct run run;
	char home[1024];
	char path[1024];
	unsigned which;
	int status;

	/* Each broken message ends the recorder. */
	printf("broken: messages out of the protocol\n");
	home_make("broken", home, sizeof(home));
	for (which = 0; which < sizeof(names) / sizeof(names[0]); which++) {
		status = run_open(&run, home, RLIM_INFINITY);
		CHECK(status == 0, "started");
		memset(&picture, 0, sizeof(picture));
		record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));

		/* The START the recorder accepts, except for the cases without one. */
		if (which != 3 && which != 5) {
			run_start(&run, 640, 360);
			CHECK(run_ready(&run), "ready");
		}

		/* The next broken thing. */
		switch (which) {
		case 0:
			picture.slot = 99;
			run_send(&run, &picture);
			break;
		case 1:
			picture.header.version = 2;
			run_send(&run, &picture);
			break;
		case 2:
			picture.header.size = (uint16_t)(sizeof(picture) - 4);
			run_send(&run, &picture);
			break;
		case 3:
			run_send(&run, &picture);
			break;
		case 4:
			memset(&start, 0, sizeof(start));
			record_header_set(&start.header, RECORD_START, sizeof(start));
			start.width = 640;
			start.height = 360;
			start.rate = 30;
			run_send(&run, &start);
			break;
		case 5:
			run_start(&run, 0, 360);
			break;
		default:
			/* One past the three slots given. */
			picture.slot = run.ready.slots;
			run_send(&run, &picture);
			break;
		}

		/* The recorder must end with a failure. */
		status = run_wait(&run);
		CHECK(status == 1, names[which]);
		CHECK(run.finished && run.done.error == EPROTO, names[which]);
		run_end(&run);
	}

	/* No picture was recorded, so no file was left. */
	CHECK(videos_count(home, path, sizeof(path)) == 0, "no files");
}

/* No socket, and no home. */
static void
test_environment(void)
{
	struct run run;
	pid_t child;
	int status;
	int waited;

	/* Started by hand with what it needs missing. */
	printf("environment: no socket, no home\n");
	child = fork();
	if (child == 0) {
		(void)unsetenv(RECORD_SOCKET_VARIABLE);
		execl(recorder_path, recorder_path, (char *)NULL);
		_exit(127);
	}

	/* The first child ends by itself. */
	waited = 0;
	(void)waitpid(child, &waited, 0);
	CHECK(WIFEXITED(waited) && WEXITSTATUS(waited) == 2, "no socket: exit 2");

	/* The probe needs no socket; this host has no hardware encoder. */
	child = fork();
	if (child == 0) {
		(void)unsetenv(RECORD_SOCKET_VARIABLE);
		(void)setenv(RECORD_PROBE_VARIABLE, "1", 1);
		execl(recorder_path, recorder_path, (char *)NULL);
		_exit(127);
	}

	/* The probe's exit says the encoder cannot be used. */
	waited = 0;
	(void)waitpid(child, &waited, 0);
	CHECK(WIFEXITED(waited) && WEXITSTATUS(waited) == RECORD_PROBE_UNUSABLE, "probe without a hardware encoder: unusable");

	/* A recorder that is told something other than START. */
	status = run_open(&run, NULL, RLIM_INFINITY);
	CHECK(status == 0, "started");
	run_start(&run, 640, 360);
	status = run_wait(&run);
	CHECK(status == 1, "no home: exit 1");
	CHECK(run.finished && run.done.error == ENOENT, "DONE ENOENT");
	run_end(&run);
}

/* Makes an empty home for a scenario. */
static void
home_make(
	const char *name,
	char *home,
	size_t size)
{
	(void)snprintf(home, size, "%s/%s", work, name);
	(void)mkdir(home, 0755);
}

/* Starts a recorder with a socket, a home (NULL: none) and a file size limit. */
static int
run_open(
	struct run *run,
	const char *home,
	rlim_t file_limit)
{
	struct rlimit limit;
	char number[16];
	int pair[2];
	int status;
	unsigned index;

	/* A new run holds no descriptor yet. */
	memset(run, 0, sizeof(*run));
	for (index = 0; index < RECORD_SLOTS_MAX; index++)
		run->descriptor[index] = -1;

	/* The messages start from an empty reader. */
	record_reader_start(&run->reader);
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	if (status != 0)
		return errno;

	/* This end stays in the test. */
	(void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
	run->pid = fork();
	if (run->pid == 0) {
		(void)snprintf(number, sizeof(number), "%d", pair[1]);
		(void)setenv(RECORD_SOCKET_VARIABLE, number, 1);
		if (home != NULL) {
			(void)setenv("HOME", home, 1);
		} else {
			(void)unsetenv("HOME");
		}

		/* The limit that stands in for a full disk. */
		if (file_limit != RLIM_INFINITY) {
			limit.rlim_cur = file_limit;
			limit.rlim_max = file_limit;
			(void)setrlimit(RLIMIT_FSIZE, &limit);
		}

		/* The recorder takes the socket as its standard input. */
		execl(recorder_path, recorder_path, (char *)NULL);
		_exit(127);
	}

	/* The other end is the recorder's now. */
	(void)close(pair[1]);
	run->socket = pair[0];
	run->seed = 1;
	/* A fork that failed is told. */
	if (run->pid < 0)
		return errno;

	/* Running. */
	return 0;
}

/* Sends START for a screen of a size, software encoding allowed. */
static void
run_start(
	struct run *run,
	uint32_t width,
	uint32_t height)
{
	struct record_start start;

	/* START for the test's picture size. */
	memset(&start, 0, sizeof(start));
	record_header_set(&start.header, RECORD_START, sizeof(start));
	start.width = width;
	start.height = height;
	start.longest = 1920;
	start.rate = 30;
	start.flags = RECORD_ALLOW_SOFTWARE;
	start.device_uuid[0] = 0x5a;
	run_send(run, &start);
}

/* Reads from the recorder once and takes its messages.  Returns 0, or -1 once its end of the socket closed. */
static int
run_pump(
	struct run *run,
	int timeout_ms)
{
	struct pollfd polled;
	int ready;
	int filled;

	/* A closed socket has nothing more. */
	if (run->socket < 0 || run->closed)
		return -1;

	/* Waits a little for bytes. */
	polled.fd = run->socket;
	polled.events = POLLIN;
	polled.revents = 0;
	ready = poll(&polled, 1, timeout_ms);
	if (ready <= 0)
		return 0;

	/* What came is read and taken. */
	filled = record_reader_fill(&run->reader, run->socket);
	run_take(run);
	if (filled < 0) {
		run->closed = 1;
		return -1;
	}

	/* Something was taken or nothing was whole yet. */
	return 0;
}

/* Handles every whole message. */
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
		if (taken == 0)
			break;

		/* A broken message fails the test. */
		CHECK(taken == 1, "recorder's message");
		if (taken < 0)
			break;

		/* Each kind is noted in the run. */
		switch (message.header.type) {
		case RECORD_SLOT:
			index = message.slot.index;
			CHECK(index < RECORD_SLOTS_MAX && descriptor >= 0, "SLOT");
			if (index >= RECORD_SLOTS_MAX)
				break;

			/* A slot's size and its memory's descriptor. */
			run->slot[index] = message.slot;
			run->descriptor[index] = descriptor;
			map = mmap(NULL, (size_t)message.slot.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
			CHECK(map != MAP_FAILED, "slot mapped");
			run->map[index] = map == MAP_FAILED ? NULL : map;
			run->slots++;
			break;
		case RECORD_READY:
			run->ready = message.ready;
			run->readied = 1;
			for (index = 0; index < run->ready.slots && index < RECORD_SLOTS_MAX; index++)
				run->free[index] = 1;

			/* Every slot is the test's from here. */
			break;
		case RECORD_FREE:
			index = message.free.index;
			CHECK(index < RECORD_SLOTS_MAX && !run->free[index], "FREE of a slot sent");
			if (index < RECORD_SLOTS_MAX)
				run->free[index] = 1;

			/* A freed slot is the test's to fill again. */
			break;
		case RECORD_STATUS:
			run->status = message.status;
			run->statuses++;
			break;
		default:
			run->done = message.done;
			(void)snprintf(run->path, sizeof(run->path), "%s", (const char *)message.bytes + sizeof(message.done));
			run->finished = 1;
			break;
		}
	}
}

/* Waits for READY. */
static int
run_ready(
	struct run *run)
{
	int64_t until;
	int64_t now;
	int status;

	/* Waits for READY or the end. */
	until = now_ms() + WAIT_MS;
	while (!run->readied && !run->finished) {
		/* Gives up once the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Nothing more comes of a closed socket. */
		status = run_pump(run, 100);
		if (status != 0)
			break;
	}

	/* Whether READY came. */
	return run->readied;
}

/* Waits for a free slot, paints it and sends it as the picture at time_us.  Returns 0 when sent. */
static int
run_picture(
	struct run *run,
	int64_t time_us,
	enum paint paint)
{
	struct record_picture picture;
	int64_t until;
	unsigned index;
	int64_t now;
	int status;

	/* A slot must come free in time. */
	until = now_ms() + WAIT_MS;
	for (;;) {
		if (run->finished)
			return -1;

		/* The first free slot. */
		for (index = 0; index < run->ready.slots; index++) {
			if (run->free[index])
				break;
		}

		/* One was found. */
		if (index < run->ready.slots)
			break;

		/* Gives up once the time is up. */
		now = now_ms();
		if (now >= until)
			return -1;

		/* Waits for a slot to come back. */
		status = run_pump(run, 100);
		if (status != 0)
			return -1;
	}

	/* The slot is the recorder's until FREE comes. */
	run->free[index] = 0;
	paint_slot(run, index, paint);
	memset(&picture, 0, sizeof(picture));
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture));
	picture.slot = index;
	picture.time_ns = BASE_NS + time_us * 1000;
	run_send(run, &picture);
	return 0;
}

/* Waits until every slot came back. */
static int
run_all_free(
	struct run *run)
{
	int64_t until;
	unsigned index;
	int64_t now;
	int status;

	/* Every slot must come back in time. */
	until = now_ms() + WAIT_MS;
	for (;;) {
		for (index = 0; index < run->ready.slots; index++) {
			if (!run->free[index])
				break;
		}

		/* None is still out. */
		if (index == run->ready.slots)
			return 1;

		/* Gives up once the time is up. */
		now = now_ms();
		if (now >= until)
			return 0;

		/* Waits for the rest to come back. */
		status = run_pump(run, 100);
		if (status != 0)
			return 0;
	}
}

/* Sends STOP at time_us. */
static void
run_stop(
	struct run *run,
	int64_t time_us)
{
	struct record_stop stop;

	/* STOP carries the recording's last time. */
	memset(&stop, 0, sizeof(stop));
	record_header_set(&stop.header, RECORD_STOP, sizeof(stop));
	stop.time_ns = BASE_NS + time_us * 1000;
	run_send(run, &stop);
}

/*
 * Takes what is left until the recorder closed its end, then its exit.
 * Returns the exit status, or the negated signal that killed it.
 */
static int
run_wait(
	struct run *run)
{
	int64_t until;
	int waited;
	pid_t child;
	int64_t now;

	/* First takes what the recorder still sends. */
	until = now_ms() + WAIT_MS;
	while (run->socket >= 0 && !run->closed) {
		/* Gives up once the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* A tenth of a second of it at most. */
		(void)run_pump(run, 100);
	}

	/* The exit, or a kill of a recorder that does not end. */
	for (;;) {
		child = waitpid(run->pid, &waited, WNOHANG);
		if (child == run->pid)
			break;

		/* A recorder still running past the time is killed. */
		now = now_ms();
		if (now >= until) {
			(void)kill(run->pid, SIGKILL);
			(void)waitpid(run->pid, &waited, 0);
			return -1000;
		}

		/* Looks again in 10 ms. */
		(void)usleep(10000);
	}

	/* How it ended. */
	run->pid = 0;
	if (WIFSIGNALED(waited))
		return -WTERMSIG(waited);

	/* Its own exit status. */
	return WEXITSTATUS(waited);
}

/* Lets go of a run's socket, maps and descriptors. */
static void
run_end(
	struct run *run)
{
	unsigned index;

	/* Every slot's map and descriptor. */
	for (index = 0; index < RECORD_SLOTS_MAX; index++) {
		if (run->map[index] != NULL)
			(void)munmap(run->map[index], (size_t)run->slot[index].bytes);

		/* The descriptor of the slot. */
		if (run->descriptor[index] >= 0)
			(void)close(run->descriptor[index]);
	}

	/* The reader and the socket last. */
	record_reader_close(&run->reader);
	if (run->socket >= 0)
		(void)close(run->socket);
}

/* Sends one message, waiting for room. */
static void
run_send(
	struct run *run,
	const void *message)
{
	const struct record_header *header;
	size_t sent;
	ssize_t count;

	/* A broken size is sent as the bytes it claims. */
	header = message;
	sent = 0;
	while (sent < header->size) {
		count = send(run->socket, (const unsigned char *)message + sent, header->size - sent, MSG_NOSIGNAL);
		if (count <= 0)
			break;

		/* The count so far. */
		sent += (size_t)count;
	}
}

/* Paints a slot's NV12 picture. */
static void
paint_slot(
	struct run *run,
	unsigned index,
	enum paint paint)
{
	uint8_t *luma;
	uint8_t *chroma;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	static unsigned frame;

	/* A slot with no memory is left alone. */
	if (run->map[index] == NULL)
		return;

	/* The coded size of the picture. */
	width = run->ready.coded_width;
	height = run->ready.coded_height;
	luma = run->map[index] + run->slot[index].offset[0];
	chroma = run->map[index] + run->slot[index].offset[1];
	frame++;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (paint == PAINT_NOISE) {
				run->seed = run->seed * 1103515245U + 12345U;
				luma[(size_t)y * width + x] = (uint8_t)(run->seed >> 16);
			} else if (paint == PAINT_BOX && x >= frame % (width / 2) && x < frame % (width / 2) + 64 && y >= 32 && y < 96) {
				luma[(size_t)y * width + x] = 200;
			} else {
				luma[(size_t)y * width + x] = 80;
			}
		}
	}

	/* No colour: both chroma samples in the middle. */
	memset(chroma, 128, (size_t)width * height / 2);
}

/* The number of files in home/Videos, and the first one's path. */
static int
videos_count(
	const char *home,
	char *first,
	size_t size)
{
	char command[1200];
	FILE *pipe;
	char line[1024];
	int count;
	char *got;

	/* Lists the folder of videos. */
	(void)snprintf(command, sizeof(command), "ls -1 '%s/Videos' 2>/dev/null", home);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return -1;

	/* Counts the names. */
	count = 0;
	first[0] = '\0';
	for (;;) {
		/* One name a line. */
		got = fgets(line, sizeof(line), pipe);
		if (got == NULL)
			break;

		/* The first is the one told. */
		line[strcspn(line, "\n")] = '\0';
		if (count == 0)
			(void)snprintf(first, size, "%s/Videos/%s", home, line);

		/* One more file. */
		count++;
	}

	/* The count of files. */
	(void)pclose(pipe);
	return count;
}

/* The pictures of a file as ffprobe reads them. */
static void
probe_file(
	const char *path,
	struct probe *probe)
{
	char command[1200];
	FILE *pipe;
	char line[256];
	char flags[16];
	char *got;
	int fields;

	/* Asks ffprobe for each picture's time and flags. */
	memset(probe, 0, sizeof(*probe));
	(void)snprintf(command, sizeof(command), "ffprobe -v error -select_streams v:0 -show_entries packet=pts_time,flags -of csv=p=0 '%s'", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return;

	/* Reads them in order. */
	while (probe->count < PICTURES_MAX) {
		/* One picture a line. */
		got = fgets(line, sizeof(line), pipe);
		if (got == NULL)
			break;

		/* A line of another shape is passed over. */
		fields = sscanf(line, "%lf,%15s", &probe->time[probe->count], flags);
		if (fields != 2)
			continue;

		/* Its time is taken; now whether it is a key. */
		probe->key[probe->count] = flags[0] == 'K';
		probe->count++;
	}

	/* The list is read. */
	(void)pclose(pipe);
}

/* Whether the stream's codec, size and colour space read as expected. */
static int
probe_stream(
	const char *path,
	const char *expected)
{
	char command[1200];
	FILE *pipe;
	char line[256];
	char *got;
	int differs;

	/* Asks ffprobe for the stream's properties. */
	(void)snprintf(command, sizeof(command), "ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,width,height,color_space -of csv=p=0 '%s'", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return 0;

	/* One line says it all. */
	got = fgets(line, sizeof(line), pipe);
	(void)pclose(pipe);
	if (got == NULL)
		return 0;

	/* Compared without its newline. */
	line[strcspn(line, "\n")] = '\0';
	differs = strcmp(line, expected);
	if (differs != 0) {
		printf("ffprobe says %s\n", line);
		return 0;
	}

	/* As expected. */
	return 1;
}

/* Whether ffmpeg decodes the whole file without a word. */
static int
decodes_cleanly(
	const char *path)
{
	char command[1200];
	FILE *pipe;
	char line[512];
	int silent;
	int status;
	char *got;

	/* Decodes the whole file and keeps only the errors. */
	(void)snprintf(command, sizeof(command), "ffmpeg -v error -nostdin -i '%s' -f null - 2>&1", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		return 0;

	/* Silent until a line comes. */
	silent = 1;
	for (;;) {
		/* Whatever it says counts against the file. */
		got = fgets(line, sizeof(line), pipe);
		if (got == NULL)
			break;

		/* Shown, so a failure can be read. */
		printf("ffmpeg: %s", line);
		silent = 0;
	}

	/* Nothing said and a clean exit. */
	status = pclose(pipe);
	return silent && status == 0;
}

/* The monotonic clock in milliseconds. */
static int64_t
now_ms(void)
{
	struct timespec now;

	/* Seconds and nanoseconds as milliseconds. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
