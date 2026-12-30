/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recording's states (userland/desktop/wayland/
 * record.c) with a recorder played by the test on the other end of the
 * socket, and the pictures (record-pictures.c) played by counters: the
 * start and its refusals, the count of three and READY in either order, a
 * count given up, what was chosen, the pictures and their times, the owed
 * and resent ones, when the picture stands still, the stop and DONE, every
 * way a recording can end, the reason kept and what the person is told, the
 * disk's little room; and the probe that says whether the machine can
 * record.  The clock of the time limits is the test's own.
 */

#include "record.h"
#include "record-window.h"
#include "record-pictures.h"
#include "compose.h"
#include "ime.h"
#include "key-ask.h"

#include "userland/desktop/recorder/record-wire.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* The desktop the recording starts on. */
#define TEST_WIDTH	1280U
#define TEST_HEIGHT	800U

/* The most messages one drain of the recorder's end keeps. */
#define TEST_MESSAGES	64U

/* What kill and access are renamed to in record.c. */
int test_kill(pid_t pid, int signal_number);
int test_access(const char *path, int mode);

/* The checks made and failed. */
static unsigned checks;
static unsigned failed;

/* The compositor's clock of the time limits. */
static uint64_t clock_ms = 100000U;

/*
 * What the screen shows that may be secret: a password field of the focused
 * window, a system dialog, the rest of a PIN after one, the network's
 * passphrase field, and the on-screen keyboard.
 */
static int secret_field;
static int secret_dialog;
static int secret_drain;
static int secret_network;
static int keyboard_shows;

/* What kill was asked, and access answers. */
static pid_t killed_pid;
static unsigned kills;
static int recorder_missing;

/* The spawn that waits to be told, and the recorder's end of the socket. */
static kwl_spawn_fn *spawn_then;
static void *spawn_context;
static unsigned spawns;

/* The probe's spawn that waits to be told, and how many probes were asked. */
static kwl_spawn_fn *probe_then;
static void *probe_context;
static unsigned probes;
static int probe_refused;

/* Whether the sound service is played as reached. */
static unsigned sound_reachable = 1U;

/* The panel, played: whether it is open and how often it was opened. */
static int panel_open;
static unsigned panel_opens;

/* The last recorder's process ID; each spawn has its own, as processes do. */
static pid_t last_pid = 4000;
static int spawn_refused;
static int recorder_socket = -1;
static int recorder_ended;
static struct record_reader recorder_reader;

/* The messages read from the compositor. */
static union record_message messages[TEST_MESSAGES];
static unsigned message_count;

/* The last notification and how many came. */
static char told_title[128];
static char told_body[512];
static char told_command[512];
static unsigned told;
static uint32_t told_id;

/* The damage asked, the loop asked to come back, and the timer's time. */
static unsigned damaged;
static unsigned soons;
static uint64_t timer_at;

/* The pictures' counters, what they answer, and the slots they send when taken. */
struct kwl_record_pictures {
	int unused;
};
static struct kwl_record_pictures fake_pictures;
static unsigned opens;
static unsigned closes;
static unsigned slots_given;
static unsigned releases;
static unsigned draws;
static unsigned drawns;
static unsigned resends;
static int drawn_failed;
static VkRect2D drawn_area;
static int64_t drawn_time;
static int open_error;
static unsigned draw_answer = 1U;
static unsigned drawable_answer = 1U;
static unsigned in_flight_answer;
static unsigned waiting_answer;
static int error_answer;
static unsigned replaced_answer;
static int release_answer;
static unsigned sends_waiting;
static uint32_t send_slot[32];
static int64_t send_time[32];

/*
 * The recorded window, played (record-window.c): the pointer kept, what its
 * picture's size answers, the surfaces that are its own, and the calls made.
 */
static struct kwl_object *window_kept;
static struct kwl_object *window_owned;
static int window_ready_error;
static VkExtent2D window_extent;
static unsigned window_opens;
static unsigned window_closes;
static unsigned window_draws;
static int window_draw_fails;
static uint64_t window_serial;
static int window_still;
static VkImage drawn_source;
static VkImageLayout drawn_layout;

/* The desktop and its compositor. */
static struct kwl_server *server;
static struct kwl_compose *compose;

static void expect(int true_, const char *what);
static void reset(void);
static void recorder_drain(void);
static unsigned recorder_count(unsigned type);
static const union record_message *recorder_last(unsigned type);
static void recorder_send(const void *message, int descriptor);
static void recorder_slots_ready(uint32_t width);
static void recorder_done(int error, const char *path);
static void recorder_close(void);
static void spawn_deliver(int error);
static void tick(void);
static void start_on(void);
static int begin(unsigned sound, unsigned microphone, unsigned full);
static void check_count(void);
static void check_choice(void);
static void check_refusals(void);
static void check_normal(void);
static void check_pictures(void);
static void check_secret(void);
static void check_reasons(void);
static void check_disk(void);
static void check_file_words(void);
static void check_area(void);
static void check_window(void);
static void check_window_still(void);
static void recorder_ready_sized(uint32_t width, uint32_t height);
static void send_status(uint64_t disk_free);
static void end_told(int error, uint32_t flags, const char *path);
static void check_endings(void);
static void check_ready_wrong(void);
static void check_time_limits(void);
static void check_outside(void);
static void check_faults(void);
static void check_last_pictures(void);
static void check_waiting(void);
static void check_probe(void);
static void check_saved_words(void);
static void check_elapsed(void);
static void check_own_sound(void);
static void check_slow(void);
static void done_with(int error, uint32_t flags, int64_t duration_us, const char *path);
static void slow_second(void);
static void probe_deliver(int error);
static void send_free(uint32_t index);
static int picture_before_stop(void);

/* Runs every check; 0 when all passed. */
int
main(void)
{
	/* The desktop the recordings start on. */
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL)
		return 1;
	server->compose = compose;
	server->refresh = 60000U;
	server->wake[0] = -1;
	server->wake[1] = -1;
	compose->output_open = 1U;
	compose->readback = 1U;
	compose->target_width = TEST_WIDTH;
	compose->target_height = TEST_HEIGHT;
	compose->format = VK_FORMAT_B8G8R8A8_UNORM;
	(void)setenv("HOME", "/home/someone", 1);

	check_refusals();
	check_normal();
	check_count();
	check_choice();
	check_pictures();
	check_secret();
	check_endings();
	check_ready_wrong();
	check_time_limits();
	check_outside();
	check_faults();
	check_last_pictures();
	check_waiting();
	check_probe();
	check_saved_words();
	check_elapsed();
	check_own_sound();
	check_slow();
	check_reasons();
	check_disk();
	check_file_words();
	check_area();
	check_window();
	check_window_still();

	printf("wayland-record-host-test: %s (%u checks, %u failed)\n", failed == 0U ? "PASS" : "FAIL", checks, failed);
	free(compose);
	free(server);
	return failed == 0U ? 0 : 1;
}

/* Counts one check and names a failed one. */
static void
expect(
	int true_,
	const char *what)
{
	checks++;
	if (true_)
		return;
	failed++;
	printf("FAILED: %s\n", what);
}

/* Puts the desktop and the fakes back as before a recording; the recording must be off. */
static void
reset(void)
{
	expect(!kwl_record_busy(), "the recording is off before the next check");
	if (recorder_socket >= 0)
		recorder_close();
	server->greeter = 0U;
	server->locked = 0U;
	server->dirty = 0U;
	compose->output_open = 1U;
	compose->readback = 1U;
	compose->target_width = TEST_WIDTH;
	compose->target_height = TEST_HEIGHT;
	compose->rotation = 0U;
	compose->recorded = 0U;
	compose->display_busy = 0U;
	server->scanout = NULL;
	server->scanout_entering = NULL;
	secret_field = 0;
	secret_dialog = 0;
	secret_drain = 0;
	secret_network = 0;
	keyboard_shows = 0;
	killed_pid = 0;
	kills = 0U;
	recorder_missing = 0;
	spawns = 0U;
	spawn_refused = 0;
	spawn_then = NULL;
	recorder_ended = 0;
	message_count = 0U;
	told_title[0] = '\0';
	told_body[0] = '\0';
	told_command[0] = '\0';
	told = 0U;
	damaged = 0U;
	soons = 0U;
	opens = 0U;
	closes = 0U;
	slots_given = 0U;
	releases = 0U;
	draws = 0U;
	drawns = 0U;
	resends = 0U;
	open_error = 0;
	draw_answer = 1U;
	drawable_answer = 1U;
	in_flight_answer = 0U;
	waiting_answer = 0U;
	error_answer = 0;
	replaced_answer = 0U;
	release_answer = 0;
	sends_waiting = 0U;
	sound_reachable = 1U;
	panel_open = 0;
	panel_opens = 0U;
	window_kept = NULL;
	window_owned = NULL;
	window_ready_error = 0;
	window_extent.width = 400U;
	window_extent.height = 300U;
	window_opens = 0U;
	window_closes = 0U;
	window_draws = 0U;
	window_draw_fails = 0;
	window_still = 0;
	drawn_source = VK_NULL_HANDLE;
	memset(&drawn_area, 0, sizeof(drawn_area));
}

/* Reads every message the compositor sent, and notices its end of the socket. */
static void
recorder_drain(void)
{
	union record_message message;
	int descriptor;
	int filled;
	int taken;

	if (recorder_socket < 0)
		return;
	for (;;) {
		filled = record_reader_fill(&recorder_reader, recorder_socket);
		for (;;) {
			taken = record_reader_next(&recorder_reader, 1, &message, &descriptor);
			if (taken <= 0)
				break;
			if (message_count < TEST_MESSAGES)
				messages[message_count++] = message;
		}
		expect(taken >= 0, "the compositor's messages are whole and of this build");
		if (filled <= 0)
			break;
	}
	if (filled < 0)
		recorder_ended = 1;
}

/* Counts the messages of a type read so far. */
static unsigned
recorder_count(
	unsigned type)
{
	unsigned count;
	unsigned index;

	count = 0U;
	for (index = 0U; index < message_count; index++) {
		if (messages[index].header.type == type)
			count++;
	}
	return count;
}

/* Gives the last message of a type, or NULL. */
static const union record_message *
recorder_last(
	unsigned type)
{
	unsigned index;

	for (index = message_count; index > 0U; index--) {
		if (messages[index - 1U].header.type == type)
			return &messages[index - 1U];
	}
	return NULL;
}

/* Sends one message of the recorder's. */
static void
recorder_send(
	const void *message,
	int descriptor)
{
	size_t sent;
	int error;

	sent = 0U;
	error = record_send(recorder_socket, message, &sent, descriptor);
	expect(error == 0, "the recorder's message is sent");
}

/* Sends four slots and a READY of the given width. */
static void
recorder_slots_ready(
	uint32_t width)
{
	recorder_ready_sized(width, TEST_HEIGHT);
}

/* Sends four slots and a READY of a size. */
static void
recorder_ready_sized(
	uint32_t width,
	uint32_t height)
{
	struct record_slot slot;
	struct record_ready ready;
	unsigned index;
	int memory;

	for (index = 0U; index < 4U; index++) {
		memory = memfd_create("slot", 0);
		expect(memory >= 0, "a slot's memory is made");
		memset(&slot, 0, sizeof(slot));
		record_header_set(&slot.header, RECORD_SLOT, sizeof(slot));
		slot.index = index;
		slot.kind = RECORD_SLOT_SHARED;
		slot.bytes = (uint64_t)TEST_WIDTH * TEST_HEIGHT * 3U / 2U;
		recorder_send(&slot, memory);
		(void)close(memory);
	}
	memset(&ready, 0, sizeof(ready));
	record_header_set(&ready.header, RECORD_READY, sizeof(ready));
	ready.slots = 4U;
	ready.width = width;
	ready.height = height;
	ready.coded_width = (width + 15U) / 16U * 16U;
	ready.coded_height = (height + 15U) / 16U * 16U;
	recorder_send(&ready, -1);
}

/* Sends DONE with its path. */
static void
recorder_done(
	int error,
	const char *path)
{
	union record_message message;
	size_t length;

	length = strlen(path) + 1U;
	memset(&message, 0, sizeof(message));
	record_header_set(&message.header, RECORD_DONE, sizeof(message.done) + length);
	message.done.error = error;
	message.done.bytes = 1000U;
	message.done.duration_us = 2000000;
	memcpy(&message.bytes[sizeof(message.done)], path, length);
	recorder_send(&message, -1);
}

/* Closes the recorder's end, as its exit does. */
static void
recorder_close(void)
{
	record_reader_close(&recorder_reader);
	(void)close(recorder_socket);
	recorder_socket = -1;
}

/* Tells the compositor how the spawn went. */
static void
spawn_deliver(
	int error)
{
	kwl_spawn_fn *then;

	then = spawn_then;
	spawn_then = NULL;
	expect(then != NULL, "a spawn waits to be told");
	last_pid++;
	if (then != NULL)
		then(server, last_pid, error, spawn_context);
}

/* One pass of the event loop, then what the recorder was sent. */
static void
tick(void)
{
	kwl_record_tick(server, clock_ms);
	recorder_drain();
}

/* Starts a recording, lets its count pass and brings it to ON. */
static void
start_on(void)
{
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_slots_ready(TEST_WIDTH);
	tick();
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active(), "READY and the count's end turn the recording on");
}

/* Begins a recording of what is chosen, and gives what was answered. */
static int
begin(
	unsigned sound,
	unsigned microphone,
	unsigned full)
{
	struct kwl_record_choice choice;

	memset(&choice, 0, sizeof(choice));
	choice.sound = sound;
	choice.microphone = microphone;
	choice.full = full;
	return kwl_record_begin(server, &choice);
}

/* The starts that are refused, and the screens that record nothing. */
static void
check_refusals(void)
{
	/* With no recording a frame gets nothing: no list is touched (there is none here) and no grab is held. */
	reset();
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_frame_done(server, 1U, 0);
	tick();
	expect(draws == 0U && drawns == 0U && damaged == 0U && compose->recorded == 0U, "nothing is added without a recording");

	/* The login and lock screens do nothing. */
	reset();
	server->greeter = 1U;
	kwl_record_toggle(server, "test");
	server->greeter = 0U;
	server->locked = 1U;
	kwl_record_toggle(server, "test");
	expect(spawns == 0U && told == 0U && !kwl_record_busy() && panel_opens == 0U, "the greeter and the lock screen record nothing");

	/* The key with nothing recorded opens the panel, and pressed again closes it. */
	reset();
	kwl_record_toggle(server, "test");
	expect(panel_opens == 1U && panel_open != 0 && spawns == 0U, "the key opens the panel");
	kwl_record_toggle(server, "test");
	expect(panel_open == 0 && panel_opens == 1U && !kwl_record_busy(), "and closes it");

	/* A change of the output closes the panel. */
	panel_open = 1;
	kwl_record_output_changed(server);
	expect(panel_open == 0, "a change of the output closes the panel");

	/* A display whose frames cannot be copied. */
	reset();
	compose->readback = 0U;
	(void)begin(0U, 0U, 0U);
	expect(spawns == 0U && !kwl_record_busy(), "no start without readback");
	expect(strcmp(told_title, "Recording not started") == 0 && strcmp(told_body, "This display cannot be captured.") == 0,
	    "the display is told as not captured");

	/* A system without the recorder. */
	reset();
	recorder_missing = 1;
	(void)begin(0U, 0U, 0U);
	expect(spawns == 0U && !kwl_record_busy(), "no start without the recorder");
	expect(strcmp(told_body, "Screen recording is not available on this device yet.") == 0, "the missing recorder is told");

	/* A spawn refused at once. */
	reset();
	spawn_refused = EAGAIN;
	(void)begin(0U, 0U, 0U);
	expect(!kwl_record_busy() && told == 1U && strcmp(told_title, "Recording not started") == 0, "a refused spawn ends the start");

	/* The panel's begin says why nothing starts. */
	reset();
	server->locked = 1U;
	expect(begin(1U, 0U, 0U) == EPERM && spawns == 0U, "no begin on the lock screen");
	server->locked = 0U;
	compose->readback = 0U;
	expect(begin(1U, 0U, 0U) == ENODEV && !kwl_record_busy() && told == 1U, "a begin the display refuses is told");

	/* A spawn that fails later. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(ENOENT);
	expect(!kwl_record_busy() && strcmp(told_body, "Screen recording is not available on this device yet.") == 0,
	    "a failed start is told");
}

/* The start, the stop and DONE as they go when nothing is wrong. */
static void
check_normal(void)
{
	const union record_message *message;
	const struct record_start *start;

	reset();
	expect(begin(0U, 0U, 0U) == 0, "the begin is taken");
	expect(kwl_record_busy() && !kwl_record_active(), "starting is busy but not active");
	expect(spawns == 1U, "the recorder is started once");
	expect(begin(0U, 0U, 0U) == EBUSY && spawns == 1U, "one recording at a time");
	expect(kwl_record_count() == 3U && kwl_record_phase() == KWL_RECORD_COUNTING, "the count starts at three");

	/* Nothing is added to a frame before READY: no command list is touched. */
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 0U, "a starting recording takes no picture");

	/* START goes once the recorder runs. */
	spawn_deliver(0);
	tick();
	message = recorder_last(RECORD_START);
	expect(message != NULL, "START is sent");
	if (message != NULL) {
		start = &message->start;
		expect(start->width == TEST_WIDTH && start->height == TEST_HEIGHT, "START has the desktop's size");
		expect(start->longest == 1920U && start->rate == 30U && start->flags == 0U, "START asks for 1920, 30, hardware only");
	}
	expect(timer_at == clock_ms + 1000U, "the loop comes back for the next number");

	/* READY opens the pictures with every slot; the count goes on. */
	recorder_slots_ready(TEST_WIDTH);
	tick();
	expect(!kwl_record_active() && opens == 1U && slots_given == 4U, "READY opens the pictures with the slots");
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 0U, "no picture before the count ends");

	/* The count's end takes pictures and asks for a whole frame. */
	server->dirty = 0U;
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active() && kwl_record_count() == 0U && kwl_record_phase() == KWL_RECORD_RUNNING, "the count's end turns it on");
	expect(server->dirty != 0U, "the first picture is of a whole frame");

	/* The stop waits for the pictures on their way, then sends STOP once. */
	in_flight_answer = 1U;
	kwl_record_toggle(server, "test");
	tick();
	expect(!kwl_record_active() && kwl_record_busy() && recorder_count(RECORD_STOP) == 0U, "STOP waits for the pictures");
	expect(timer_at == clock_ms + 60000U, "DONE is waited for a minute");
	expect(kwl_record_phase() == KWL_RECORD_SAVING, "it is saving");
	kwl_record_toggle(server, "test");
	in_flight_answer = 0U;
	tick();
	tick();
	expect(recorder_count(RECORD_STOP) == 1U && closes == 1U, "STOP goes once and the pictures go");

	/* DONE and the recorder's end. */
	recorder_done(0, "/home/someone/Videos/one.mp4");
	tick();
	expect(kwl_record_busy() && told == 0U, "DONE waits for the recorder's end");
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "the end after DONE is off");
	expect(told == 1U && strcmp(told_title, "Recording saved") == 0, "a saved recording is told");
	expect(strcmp(told_body, "~/Videos/one.mp4") == 0, "the path is told from the home directory");
	expect(strstr(told_command, "videoplayer '/home/someone/Videos/one.mp4'") != NULL, "a click plays it");
	expect(timer_at == UINT64_MAX, "no timer is left");
	expect(kills == 0U, "a recorder that ends on its own is not killed");
	expect(kwl_record_child_ended(server, last_pid, 0) == 1, "the recorder's collection is claimed");
	expect(kwl_record_child_ended(server, last_pid, 0) == 0, "once");

	/* After the recording a frame gets nothing again. */
	draws = 0U;
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 0U, "nothing is added after a recording");
}

/* The count of three and READY, in either order, and a count given up. */
static void
check_count(void)
{
	/* The numbers go down each second; READY came first. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_slots_ready(TEST_WIDTH);
	tick();
	expect(kwl_record_count() == 3U && !kwl_record_active(), "READY alone does not start the pictures");
	server->dirty = 0U;
	clock_ms += 1000U;
	tick();
	expect(kwl_record_count() == 2U && server->dirty != 0U, "two, drawn");
	expect(timer_at == clock_ms + 1000U, "the next second");
	clock_ms += 1000U;
	tick();
	expect(kwl_record_count() == 1U && !kwl_record_active(), "one");
	clock_ms += 1000U;
	tick();
	expect(kwl_record_active(), "three seconds start the pictures");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/f.mp4");
	recorder_close();
	tick();

	/* The count ends first: it stays at one until READY, which starts at once. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	clock_ms += 5000U;
	tick();
	expect(kwl_record_count() == 1U && !kwl_record_active() && kills == 0U, "one stays while the recorder is awaited");
	expect(timer_at == clock_ms + 5000U, "until the wait for READY ends");
	recorder_slots_ready(TEST_WIDTH);
	tick();
	expect(kwl_record_active(), "READY starts the pictures at once");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/g.mp4");
	recorder_close();
	tick();

	/* A count given up sends STOP, and its empty file is not spoken of. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	server->dirty = 0U;
	kwl_record_cancel(server, "test");
	tick();
	expect(recorder_count(RECORD_STOP) == 1U && kwl_record_count() == 0U && server->dirty != 0U, "the count goes and STOP is sent");
	expect(!kwl_record_wants_frames(), "no more frames");
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && told == 0U, "nothing is said");

	/* The key gives a count up too; another error is still told. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	kwl_record_toggle(server, "test");
	tick();
	expect(recorder_count(RECORD_STOP) == 1U, "the key cancels");
	recorder_done(EROFS, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && told == 1U && strcmp(told_body, "The disk is read-only.") == 0, "an error is told");

	/* DONE during the count ends it and tells why. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_done(ENOSPC, "");
	tick();
	expect(kwl_record_count() == 0U && !kwl_record_active() && recorder_count(RECORD_STOP) == 0U, "the recorder's own end stops the count");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && told == 1U && strcmp(told_body, "The disk is almost full.") == 0, "and is told: a start without room");

	/* A cancel only counts while there is a count. */
	reset();
	start_on();
	kwl_record_cancel(server, "test");
	expect(kwl_record_active(), "a running recording is not cancelled");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(told == 1U, "a stopped recording with nothing is told");
}

/* What was chosen reaches START. */
static void
check_choice(void)
{
	static const struct {
		unsigned sound;
		unsigned microphone;
		unsigned full;
		unsigned reachable;
		unsigned flags;
		unsigned longest;
	} cases[] = {
		{ 1U, 0U, 0U, 1U, RECORD_SYSTEM_SOUND, 1920U },
		{ 0U, 1U, 0U, 1U, RECORD_MICROPHONE, 1920U },
		{ 1U, 1U, 1U, 1U, RECORD_SYSTEM_SOUND | RECORD_MICROPHONE, 0U },
		{ 1U, 1U, 0U, 0U, 0U, 1920U },
	};
	const union record_message *message;
	unsigned index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reset();
		sound_reachable = cases[index].reachable;
		(void)begin(cases[index].sound, cases[index].microphone, cases[index].full);
		spawn_deliver(0);
		tick();
		message = recorder_last(RECORD_START);
		expect(message != NULL && message->start.flags == cases[index].flags && message->start.longest == cases[index].longest,
		    "START asks for what was chosen");
		kwl_record_cancel(server, "test");
		tick();
		recorder_done(ENODATA, "");
		recorder_close();
		tick();
		expect(!kwl_record_busy() && told == 0U, "off");
	}
}

/* The pictures: drawn, their times, the slots, the resends and the interval. */
static void
check_pictures(void)
{
	const union record_message *message;
	int64_t earlier;
	unsigned index;
	unsigned seen;
	int increasing;

	reset();
	start_on();
	damaged = 0U;

	/* A frame takes a picture and says when the display shows it. */
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 1U && compose->recorded == 1U, "the frame takes a picture");
	expect(drawn_area.offset.x == 0 && drawn_area.offset.y == 0 && drawn_area.extent.width == TEST_WIDTH &&
	    drawn_area.extent.height == TEST_HEIGHT, "the whole desktop is taken");
	kwl_record_frame_done(server, compose->recorded, 0);
	expect(drawns == 1U && drawn_failed == 0 && drawn_time > 0, "the frame's completion reaches the picture");

	/* A change too soon is owed and asked for once its time came. */
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 1U, "a picture is taken at most 30 times a second");
	tick();
	expect(damaged == 0U, "the owed picture waits its interval");
	(void)usleep(40000);
	tick();
	expect(damaged == 1U, "the owed picture asks for a frame");
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 2U, "and is taken");

	/* No grab free: owed, and asked for when one is. */
	(void)usleep(40000);
	draw_answer = 0U;
	compose->recorded = 0U;
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(compose->recorded == 0U, "without a grab nothing is held");
	drawable_answer = 0U;
	damaged = 0U;
	tick();
	expect(damaged == 0U, "no frame is asked for while no grab can be drawn");
	drawable_answer = 1U;
	draw_answer = 1U;
	tick();
	expect(damaged == 1U, "then one is");

	/* The pictures' times only go forward. */
	send_slot[0] = 0U;
	send_time[0] = 5000000000LL;
	send_slot[1] = 1U;
	send_time[1] = 4000000000LL;
	send_slot[2] = 2U;
	send_time[2] = 4000000000LL;
	sends_waiting = 3U;
	tick();
	tick();
	earlier = 0;
	increasing = 1;
	seen = 0U;
	for (index = 0U; index < message_count; index++) {
		if (messages[index].header.type != RECORD_PICTURE)
			continue;
		if (messages[index].picture.time_ns <= earlier)
			increasing = 0;
		earlier = messages[index].picture.time_ns;
		seen++;
	}
	expect(seen == 3U && increasing, "every PICTURE's time is after the one before");
	message = recorder_last(RECORD_PICTURE);
	expect(message != NULL && message->picture.slot == 2U, "the slot is named");

	/* FREE gives a slot back. */
	{
		struct record_free freed;

		memset(&freed, 0, sizeof(freed));
		record_header_set(&freed.header, RECORD_FREE, sizeof(freed));
		freed.index = 0U;
		recorder_send(&freed, -1);
	}
	tick();
	expect(releases == 1U && kwl_record_active(), "FREE releases the slot");

	/* With nothing sent for a second, the last picture goes again. */
	expect(timer_at != UINT64_MAX && timer_at <= clock_ms + 1000U, "the loop comes back within a second");
	clock_ms += 999U;
	tick();
	expect(resends == 0U, "not before a second");
	clock_ms += 1U;
	tick();
	expect(resends == 1U, "after a second it is sent again");

	/* A frame that failed gives its grab back. */
	kwl_record_frame_done(server, 2U, 1);
	expect(drawn_failed == 1, "a failed frame is told");

	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/two.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_body, "/srv/two.mp4") == 0, "a path outside the home is told whole");
}

/* When the picture stands still, and only then. */
static void
check_secret(void)
{
	static const struct {
		unsigned locked;
		unsigned greeter;
		int dialog;
		int drain;
		int field;
		int network;
		int keyboard;
		int held;
		const char *what;
	} cases[] = {
		{ 1U, 0U, 0, 0, 0, 0, 0, 1, "the lock screen holds" },
		{ 0U, 1U, 0, 0, 0, 0, 0, 1, "the login screen holds" },
		{ 0U, 0U, 1, 0, 0, 0, 0, 1, "a password or security key dialog holds" },
		{ 0U, 0U, 0, 1, 0, 0, 0, 1, "the rest of a PIN holds" },
		{ 0U, 0U, 0, 0, 1, 0, 1, 1, "a password typed on the on-screen keyboard holds" },
		{ 0U, 0U, 0, 0, 0, 1, 1, 1, "a passphrase typed on the on-screen keyboard holds" },
		{ 0U, 0U, 0, 0, 1, 0, 0, 0, "a password typed on a keyboard is taken" },
		{ 0U, 0U, 0, 0, 0, 1, 0, 0, "a passphrase typed on a keyboard is taken" },
		{ 0U, 0U, 0, 0, 0, 0, 1, 0, "an ordinary field with the on-screen keyboard is taken" },
	};
	unsigned index;
	unsigned before;
	int held;

	reset();
	start_on();
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)usleep(40000);
		server->locked = cases[index].locked;
		server->greeter = cases[index].greeter;
		secret_dialog = cases[index].dialog;
		secret_drain = cases[index].drain;
		secret_field = cases[index].field;
		secret_network = cases[index].network;
		keyboard_shows = cases[index].keyboard;
		held = kwl_record_holds(server);
		expect(held == cases[index].held, cases[index].what);
		before = draws;
		kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
		expect((draws == before) == (cases[index].held != 0), cases[index].what);
		damaged = 0U;
		tick();
		if (cases[index].held)
			expect(damaged == 0U, "no frame is asked for while the picture stands still");
	}
	server->locked = 0U;
	server->greeter = 0U;
	secret_dialog = 0;
	secret_drain = 0;
	secret_field = 0;
	secret_network = 0;
	keyboard_shows = 0;

	/* The change owed while it stood is asked for afterwards, as a whole frame. */
	(void)usleep(40000);
	secret_field = 1;
	keyboard_shows = 1;
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	secret_field = 0;
	keyboard_shows = 0;
	damaged = 0U;
	tick();
	expect(damaged == 1U, "afterwards the change is asked for");

	/* The picture before goes on while it stands. */
	send_slot[0] = 0U;
	send_time[0] = 6000000000000LL;
	sends_waiting = 1U;
	secret_field = 1;
	keyboard_shows = 1;
	tick();
	clock_ms += 1000U;
	tick();
	expect(resends == 1U, "the last picture is sent again while it stands");

	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/three.mp4");
	recorder_close();
	tick();
}

/* The endings that are not the person's stop. */
static void
check_endings(void)
{
	static const char wrong[8] = { 17, 0, 8, 0, 9, 0, 0, 0 };
	ssize_t written;
	unsigned index;

	/* The recorder is collected before DONE. */
	reset();
	start_on();
	expect(kwl_record_child_ended(server, last_pid, 256) == 1, "the recorder's collection is claimed");
	expect(!kwl_record_busy() && told == 1U, "an early death ends the recording");
	expect(strcmp(told_title, "Recording not saved") == 0 && strcmp(told_body, "The recording stopped.") == 0,
	    "and is told");
	expect(closes == 1U, "the pictures go");

	/* Its socket ends before DONE. */
	reset();
	start_on();
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_body, "The recording stopped.") == 0, "a closed socket ends the recording");

	/* The pictures a frame or the lane still holds are not destroyed until they come back. */
	reset();
	start_on();
	in_flight_answer = 1U;
	recorder_close();
	tick();
	expect(told == 1U && kwl_record_busy() && !kwl_record_active() && closes == 0U, "a held grab keeps the pictures");
	kwl_record_toggle(server, "test");
	expect(spawns == 1U, "no new recording while closing");
	soons = 0U;
	kwl_record_frame_done(server, 1U, 0);
	expect(drawns == 1U && soons == 1U, "the frame's end wakes the loop");
	tick();
	expect(closes == 0U, "still held by the lane");
	send_slot[0] = 0U;
	send_time[0] = 8000000000000LL;
	sends_waiting = 1U;
	in_flight_answer = 0U;
	tick();
	expect(!kwl_record_busy() && closes == 1U && recorder_count(RECORD_PICTURE) == 0U, "then they go");

	/* A lost GPU and the session's end let a closing recording go at once. */
	for (index = 0U; index < 2U; index++) {
		reset();
		start_on();
		in_flight_answer = 1U;
		recorder_close();
		tick();
		if (index == 0U)
			kwl_record_gpu_gone(server);
		else
			kwl_record_finish(server);
		expect(!kwl_record_busy() && closes == 1U, "a closing recording is let go");
	}

	/* DONE already in the socket when it is collected still counts. */
	reset();
	start_on();
	recorder_done(ENOSPC, "/home/someone/Videos/full.mp4");
	recorder_close();
	expect(kwl_record_child_ended(server, last_pid, 0) == 1, "collected");
	expect(!kwl_record_busy() && strcmp(told_title, "The recording stopped") == 0 &&
	    strcmp(told_body, "The disk is full.\nThe first 00:02 was saved.") == 0,
	    "DONE before the end counts, with its reason and length");

	/* A message of another version. */
	reset();
	start_on();
	written = write(recorder_socket, wrong, sizeof(wrong));
	expect(written == (ssize_t)sizeof(wrong), "a wrong message is written");
	tick();
	expect(!kwl_record_busy() && kills == 1U && killed_pid == last_pid, "a wrong message ends and kills the recorder");
	expect(strcmp(told_body, "The recording stopped.") == 0, "and is told");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* A slot the pictures do not know. */
	reset();
	start_on();
	release_answer = EINVAL;
	{
		struct record_free freed;

		memset(&freed, 0, sizeof(freed));
		record_header_set(&freed.header, RECORD_FREE, sizeof(freed));
		freed.index = 7U;
		recorder_send(&freed, -1);
	}
	tick();
	expect(!kwl_record_busy() && kills == 1U, "a wrong FREE ends and kills the recorder");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* More pictures than the queue holds. */
	reset();
	start_on();
	for (index = 0U; index < 20U; index++) {
		send_slot[index] = index % 4U;
		send_time[index] = 7000000000000LL + (int64_t)index;
	}
	sends_waiting = 20U;
	tick();
	expect(!kwl_record_busy() && kills == 1U, "a queue that overflows ends and kills the recorder");
	expect(strcmp(told_body, "The recording stopped.") == 0, "and is told");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* A failed conversion stops and keeps what DONE says, with the compositor's reason when no file is kept. */
	reset();
	start_on();
	error_answer = EIO;
	tick();
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "a failed conversion stops");
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(strcmp(told_body, "The recording stopped.") == 0, "and is told with its reason");

	/* No hardware encoder: DONE comes before READY. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_done(ENODEV, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_title, "Recording not saved") == 0 &&
	    strcmp(told_body, "Screen recording is not available on this device yet.") == 0, "no encoder is told");

	/* Nothing recorded. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(strcmp(told_body, "Nothing was recorded.") == 0, "an empty recording is told");

	/* A DONE nobody asked for stops the recording; no STOP follows. */
	reset();
	start_on();
	recorder_done(EROFS, "");
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 0U, "the recorder's own end stops");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_body, "The disk is read-only.") == 0, "and is told");
}

/* A READY or pictures the compositor cannot use. */
static void
check_ready_wrong(void)
{
	/* An odd width. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_slots_ready(1279U);
	tick();
	expect(!kwl_record_busy() && opens == 0U && kills == 1U, "a wrong READY ends and kills the recorder");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* A display whose format the pictures cannot take. */
	reset();
	open_error = ENOTSUP;
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_slots_ready(TEST_WIDTH);
	tick();
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "pictures that do not open stop");
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(strcmp(told_body, "This display cannot be captured.") == 0, "and the display is told as not captured");
}

/* READY within ten seconds and DONE within sixty, or the recorder is killed. */
static void
check_time_limits(void)
{
	/* READY never comes. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	clock_ms += 9999U;
	tick();
	expect(kwl_record_busy() && kills == 0U, "READY is waited for");
	clock_ms += 1U;
	tick();
	expect(!kwl_record_busy() && kills == 1U && killed_pid == last_pid, "no READY in ten seconds kills");
	expect(strcmp(told_body, "The recording stopped.") == 0, "and is told");
	expect(kwl_record_child_ended(server, last_pid, 9) == 1, "the killed recorder's collection is claimed");

	/* The same with the spawn still not told: killed once its ID comes. */
	reset();
	(void)begin(0U, 0U, 0U);
	clock_ms += 10000U;
	tick();
	expect(!kwl_record_busy() && kills == 0U, "no ID to kill yet");
	spawn_deliver(0);
	expect(kills == 1U && killed_pid == last_pid, "killed once the ID comes");
	(void)kwl_record_child_ended(server, last_pid, 9);

	/* DONE never comes. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	clock_ms += 59999U;
	tick();
	expect(kwl_record_busy() && kills == 0U, "DONE is waited for");
	clock_ms += 1U;
	tick();
	expect(!kwl_record_busy() && kills == 1U, "no DONE in a minute kills");
	expect(strcmp(told_title, "Recording not saved") == 0, "and is told");
	(void)kwl_record_child_ended(server, last_pid, 9);

	/* A stop while starting. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	expect(recorder_count(RECORD_START) == 1U && recorder_count(RECORD_STOP) == 1U, "a stop while starting sends STOP after START");
	recorder_slots_ready(TEST_WIDTH);
	tick();
	expect(!kwl_record_active() && opens == 0U && kills == 0U, "a late READY and its slots are passed by");
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "off");
}

/* What the rest of the compositor does to a recording. */
static void
check_outside(void)
{
	/* The desktop changes its size under a frame. */
	reset();
	start_on();
	compose->target_width = 1920U;
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 0U && !kwl_record_active(), "another size stops");
	tick();
	recorder_done(0, "/srv/four.mp4");
	recorder_close();
	tick();
	expect(strcmp(told_title, "Recording saved") == 0 && strcmp(told_body, "/srv/four.mp4\nThe display changed.") == 0, "and saves, saying why");

	/* It turns. */
	reset();
	start_on();
	compose->rotation = 1U;
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "a turn stops");
	recorder_done(0, "/srv/five.mp4");
	recorder_close();
	tick();

	/* The output is let go. */
	reset();
	start_on();
	kwl_record_output_changed(server);
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "a closing output stops");
	recorder_done(0, "/srv/six.mp4");
	recorder_close();
	tick();

	/* The GPU is lost. */
	reset();
	start_on();
	kwl_record_gpu_gone(server);
	recorder_drain();
	expect(closes == 1U && recorder_count(RECORD_STOP) == 1U && !kwl_record_active(), "a lost GPU lets the pictures go and stops");
	recorder_done(0, "/srv/seven.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_title, "Recording saved") == 0 &&
	    strcmp(told_body, "/srv/seven.mp4\nThe graphics device was reset.") == 0, "and saves, saying why");

	/* The session ends: STOP, the socket closed, nothing waited for. */
	reset();
	start_on();
	kwl_record_finish(server);
	recorder_drain();
	expect(!kwl_record_busy() && closes == 1U && recorder_count(RECORD_STOP) == 1U, "the end of the session stops");
	expect(recorder_ended != 0 && kills == 0U, "and closes the socket without killing");
}

/* What a recorder that dies, stalls or writes wrong things does: told once, and a DONE is kept. */
static void
check_faults(void)
{
	static const char wrong[8] = { 17, 0, 8, 0, 9, 0, 0, 0 };
	ssize_t written;
	unsigned index;

	/* The recorder dies while a grab is on its way. */
	reset();
	start_on();
	in_flight_answer = 1U;
	recorder_close();
	expect(kwl_record_child_ended(server, last_pid, 256) == 1, "collected with a grab on its way");
	tick();
	tick();
	expect(told == 1U, "a recorder that dies with a grab on its way is told once");
	in_flight_answer = 0U;
	tick();
	expect(!kwl_record_busy() && closes == 1U && told == 1U, "and the pictures go");

	/* The queue overflows while a grab is on its way. */
	reset();
	start_on();
	in_flight_answer = 1U;
	for (index = 0U; index < 20U; index++) {
		send_slot[index] = index % 4U;
		send_time[index] = 9000000000000LL + (int64_t)index;
	}
	sends_waiting = 20U;
	tick();
	tick();
	tick();
	expect(told == 1U && kills == 1U && closes == 0U, "an overflow with a grab on its way is told once");
	in_flight_answer = 0U;
	tick();
	tick();
	expect(!kwl_record_busy() && closes == 1U && told == 1U, "and ends once");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* A DONE behind what broke the recording changes nothing. */
	reset();
	start_on();
	in_flight_answer = 1U;
	release_answer = EINVAL;
	send_free(7U);
	recorder_done(0, "/srv/late.mp4");
	tick();
	tick();
	expect(told == 1U && !kwl_record_active() && kwl_record_busy(), "a DONE after the recording broke changes nothing");
	in_flight_answer = 0U;
	tick();
	expect(!kwl_record_busy() && told == 1U, "and ends once");
	(void)kwl_record_child_ended(server, last_pid, 0);

	/* DONE said the file is kept, then the recorder stalls: told as DONE said. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/kept.mp4");
	tick();
	clock_ms += 60000U;
	tick();
	expect(!kwl_record_busy() && kills == 1U && killed_pid == last_pid, "a recorder that stalls after DONE is killed");
	expect(told == 1U && strcmp(told_title, "Recording saved") == 0 && strcmp(told_body, "/srv/kept.mp4") == 0,
	    "and the file kept is told");
	(void)kwl_record_child_ended(server, last_pid, 9);

	/* A protocol error after DONE: the DONE is not trusted. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/srv/doubtful.mp4");
	tick();
	written = write(recorder_socket, wrong, sizeof(wrong));
	expect(written == (ssize_t)sizeof(wrong), "a wrong message is written");
	tick();
	expect(!kwl_record_busy() && strcmp(told_title, "Recording not saved") == 0, "a wrong message after DONE drops it");
	(void)kwl_record_child_ended(server, last_pid, 0);
}

/* The stop takes the picture waiting for a slot, and the change owed, with it, for half a second at most. */
static void
check_last_pictures(void)
{
	/* A picture waits for a slot: it goes before the STOP. */
	reset();
	start_on();
	waiting_answer = 1U;
	kwl_record_toggle(server, "test");
	tick();
	tick();
	expect(recorder_count(RECORD_STOP) == 0U && closes == 0U, "a picture waiting for a slot holds the STOP");
	expect(timer_at == clock_ms + 500U, "for half a second at most");
	send_free(0U);
	waiting_answer = 0U;
	send_slot[0] = 0U;
	send_time[0] = 9500000000000LL;
	sends_waiting = 1U;
	tick();
	expect(recorder_count(RECORD_PICTURE) == 1U && recorder_count(RECORD_STOP) == 1U && closes == 1U, "then the picture and the STOP go");
	expect(picture_before_stop(), "the picture before the STOP");
	recorder_done(0, "/srv/a.mp4");
	recorder_close();
	tick();

	/* No slot comes: the STOP goes after half a second. */
	reset();
	start_on();
	waiting_answer = 1U;
	kwl_record_toggle(server, "test");
	tick();
	clock_ms += 499U;
	tick();
	expect(recorder_count(RECORD_STOP) == 0U, "the slot is waited for");
	clock_ms += 1U;
	tick();
	expect(recorder_count(RECORD_STOP) == 1U && closes == 1U, "half a second ends the wait");
	recorder_done(0, "/srv/b.mp4");
	recorder_close();
	tick();

	/* A change owed for the interval is taken before the stop. */
	reset();
	start_on();
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 1U, "the second change is owed");
	kwl_record_toggle(server, "test");
	tick();
	expect(kwl_record_active() && recorder_count(RECORD_STOP) == 0U, "the owed change is taken before the stop");
	kwl_record_toggle(server, "test");
	tick();
	expect(kwl_record_active() && recorder_count(RECORD_STOP) == 0U, "another press while it waits is ignored");
	(void)usleep(40000);
	damaged = 0U;
	tick();
	expect(damaged == 1U, "a frame is asked for");
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 2U && !kwl_record_active(), "the last picture is taken and the recording stops");
	tick();
	expect(recorder_count(RECORD_STOP) == 1U, "the STOP goes");
	recorder_done(0, "/srv/c.mp4");
	recorder_close();
	tick();

	/* No frame comes: the stop after half a second. */
	reset();
	start_on();
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_toggle(server, "test");
	clock_ms += 499U;
	tick();
	expect(kwl_record_active(), "the frame is waited for");
	clock_ms += 1U;
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "half a second ends the wait");
	recorder_done(0, "/srv/d.mp4");
	recorder_close();
	tick();

	/* A secret on the screen: nothing more is taken, and nothing waited for. */
	reset();
	start_on();
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	secret_field = 1;
	keyboard_shows = 1;
	kwl_record_toggle(server, "test");
	expect(!kwl_record_active(), "a picture that stands still is not waited for");
	secret_field = 0;
	keyboard_shows = 0;
	tick();
	recorder_done(0, "/srv/e.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "off");
}

/*
 * A start in the game mode, or while the display changes: it waits for the
 * output, for three seconds at most, and the frames are wanted meanwhile.
 */
static void
check_waiting(void)
{
	static char game;
	const union record_message *message;

	/* The output opens: the start goes on, at the size the output has then. */
	reset();
	server->scanout = (struct kwl_game_chain *)&game;
	compose->output_open = 0U;
	(void)begin(0U, 0U, 0U);
	expect(kwl_record_busy() && !kwl_record_active() && spawns == 0U && told == 0U, "a start in the game mode waits");
	expect(kwl_record_wants_frames(), "and wants the frames composed");
	expect(timer_at == clock_ms + 3000U, "for three seconds");
	kwl_record_output_changed(server);
	tick();
	expect(kwl_record_busy() && spawns == 0U, "a change of the output does not end the wait");
	server->scanout = NULL;
	compose->display_busy = 1U;
	tick();
	expect(spawns == 0U, "still waited for while the display changes");
	compose->display_busy = 0U;
	compose->output_open = 1U;
	compose->target_width = 1600U;
	tick();
	expect(spawns == 1U && kwl_record_wants_frames() && !kwl_record_active(), "the start goes when the output opens");
	spawn_deliver(0);
	tick();
	message = recorder_last(RECORD_START);
	expect(message != NULL && message->start.width == 1600U, "START has the output's size then");
	expect(kwl_record_count() == 3U, "the count starts once the output opens");
	recorder_slots_ready(TEST_WIDTH);
	tick();
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active() && kwl_record_wants_frames(), "recording wants the frames composed");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	expect(!kwl_record_wants_frames(), "not after the stop");
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && !kwl_record_wants_frames(), "off");

	/* The output never opens (a window on its way into the game mode). */
	reset();
	server->scanout_entering = (struct kwl_object *)&game;
	(void)begin(0U, 0U, 0U);
	expect(kwl_record_busy() && spawns == 0U, "a start as the game mode is entered waits");
	clock_ms += 2999U;
	tick();
	expect(kwl_record_busy() && told == 0U, "waited for");
	clock_ms += 1U;
	tick();
	expect(!kwl_record_busy() && spawns == 0U && told == 1U && strcmp(told_body, "This display cannot be captured.") == 0,
	    "given up after three seconds");
	expect(timer_at == UINT64_MAX && !kwl_record_wants_frames(), "nothing left");

	/* The key again gives the wait up without a word. */
	reset();
	server->scanout = (struct kwl_game_chain *)&game;
	compose->output_open = 0U;
	(void)begin(0U, 0U, 0U);
	kwl_record_toggle(server, "test");
	expect(!kwl_record_busy() && told == 0U && spawns == 0U && timer_at == UINT64_MAX, "the key again cancels the wait");

	/* So does a stop; the session's end too, and a lost GPU leaves it waiting. */
	(void)begin(0U, 0U, 0U);
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	expect(!kwl_record_busy() && told == 0U, "a stop cancels the wait");
	(void)begin(0U, 0U, 0U);
	kwl_record_gpu_gone(server);
	expect(kwl_record_busy() && kills == 0U, "a lost GPU does not end the wait");
	kwl_record_finish(server);
	expect(!kwl_record_busy() && told == 0U, "the session's end ends it");

	/* No output and nothing on its way: refused at once. */
	reset();
	compose->output_open = 0U;
	(void)begin(0U, 0U, 0U);
	expect(!kwl_record_busy() && told == 1U && strcmp(told_body, "This display cannot be captured.") == 0, "no output is refused");
}

/* The probe: asked once, answered by its exit status, tried again when it did not answer. */
static void
check_probe(void)
{
	/* Asked once; a status of 0 is yes. */
	reset();
	expect(kwl_record_available(server) == -1, "not known before a probe");
	kwl_record_probe(server);
	expect(probes == 1U && kwl_record_available(server) == -1, "one probe runs, without an answer");
	kwl_record_probe(server);
	expect(probes == 1U, "not started twice");
	probe_deliver(0);
	expect(kwl_record_child_ended(server, last_pid, 0) == 1, "its collection is claimed");
	expect(kwl_record_available(server) == 1, "exit 0 is yes");
	kwl_record_probe(server);
	expect(probes == 1U, "a known answer is kept");

	/* A lost GPU asks again; the unusable exit is no. */
	kwl_record_gpu_gone(server);
	expect(kwl_record_available(server) == -1, "a lost GPU forgets the answer");
	kwl_record_probe(server);
	probe_deliver(0);
	expect(kwl_record_child_ended(server, last_pid, RECORD_PROBE_UNUSABLE << 8) == 1, "collected");
	expect(kwl_record_available(server) == 0, "the unusable exit is no");
	kwl_record_probe(server);
	expect(probes == 2U, "and it is kept");

	/* No answer in three seconds: killed, no until the next one. */
	kwl_record_gpu_gone(server);
	kwl_record_probe(server);
	probe_deliver(0);
	tick();
	clock_ms += 2999U;
	tick();
	expect(kills == 0U && kwl_record_available(server) == -1, "the probe is waited for");
	clock_ms += 1U;
	tick();
	expect(kills == 1U && killed_pid == last_pid, "a silent probe is killed");
	expect(kwl_record_available(server) == 0, "and reads as no");
	expect(kwl_record_child_ended(server, last_pid, 9) == 1, "the killed probe is claimed");
	kwl_record_probe(server);
	expect(probes == 4U && kwl_record_available(server) == -1, "the next open asks again");

	/* One collected before its ID was told still answers. */
	expect(kwl_record_child_ended(server, last_pid + 1, 0) == 0, "an unknown child is left to others");
	probe_deliver(0);
	expect(kwl_record_available(server) == 1, "the early collection answers");

	/* A spawn that fails reads as no, and is tried again. */
	kwl_record_gpu_gone(server);
	probe_refused = EAGAIN;
	kwl_record_probe(server);
	expect(kwl_record_available(server) == 0, "a refused spawn reads as no");
	probe_refused = 0;
	kwl_record_probe(server);
	expect(kwl_record_available(server) == -1, "and is asked again");
	probe_deliver(ENOENT);
	expect(kwl_record_available(server) == 0, "a failed start reads as no");

	/* A system without the recorder is no, without a spawn. */
	reset();
	kwl_record_gpu_gone(server);
	recorder_missing = 1;
	probes = 0U;
	kwl_record_probe(server);
	expect(probes == 0U && kwl_record_available(server) == 0, "without the recorder the answer is no");
}

/* Tells the compositor how the probe's spawn went. */
static void
probe_deliver(
	int error)
{
	kwl_spawn_fn *then;

	then = probe_then;
	probe_then = NULL;
	expect(then != NULL, "a probe waits to be told");
	last_pid++;
	if (then != NULL)
		then(server, last_pid, error, probe_context);
}

/* Sends FREE of a slot. */
static void
send_free(
	uint32_t index)
{
	struct record_free freed;

	memset(&freed, 0, sizeof(freed));
	record_header_set(&freed.header, RECORD_FREE, sizeof(freed));
	freed.index = index;
	recorder_send(&freed, -1);
}

/* Tells whether every PICTURE read came before the STOP. */
static int
picture_before_stop(void)
{
	unsigned index;
	int stopped;

	stopped = 0;
	for (index = 0U; index < message_count; index++) {
		if (messages[index].header.type == RECORD_STOP)
			stopped = 1;
		if (messages[index].header.type == RECORD_PICTURE && stopped)
			return 0;
	}
	return 1;
}

/* DONE with the sound's flags and a length. */
static void
done_with(
	int error,
	uint32_t flags,
	int64_t duration_us,
	const char *path)
{
	union record_message message;
	size_t length;

	length = strlen(path) + 1U;
	memset(&message, 0, sizeof(message));
	record_header_set(&message.header, RECORD_DONE, sizeof(message.done) + length);
	message.done.error = error;
	message.done.flags = flags;
	message.done.bytes = 1000U;
	message.done.duration_us = duration_us;
	memcpy(&message.bytes[sizeof(message.done)], path, length);
	recorder_send(&message, -1);
}

/* The notification of a kept file: what sound it lacks, or why and how much was saved. */
static void
check_saved_words(void)
{
	/* Both sounds partly missing: two lines after the path. */
	reset();
	start_on();
	done_with(0, RECORD_DONE_SYSTEM_PARTIAL | RECORD_DONE_MICROPHONE_PARTIAL, 2000000, "/home/someone/Videos/a.mp4");
	recorder_close();
	tick();
	expect(strcmp(told_title, "Recording saved") == 0 &&
	    strcmp(told_body, "~/Videos/a.mp4\nThe sound of this device is missing or incomplete.\nThe microphone is missing or incomplete.") == 0,
	    "both missing sounds are said");
	expect(strstr(told_command, "videoplayer '/home/someone/Videos/a.mp4'") != NULL, "a click plays it");
	expect(kwl_record_notice(told_id) && !kwl_record_notice(told_id + 50U) && !kwl_record_notice(0U),
	    "its notification is the recording's own");

	/* The microphone alone. */
	reset();
	start_on();
	done_with(0, RECORD_DONE_MICROPHONE_PARTIAL, 2000000, "/home/someone/Videos/a.mp4");
	recorder_close();
	tick();
	expect(strcmp(told_body, "~/Videos/a.mp4\nThe microphone is missing or incomplete.") == 0, "the microphone alone");

	/* Cut short after 2 minutes 14 seconds, and after an hour more. */
	reset();
	start_on();
	done_with(ENOSPC, 0U, 134900000, "/home/someone/Videos/b.mp4");
	recorder_close();
	tick();
	expect(strcmp(told_title, "The recording stopped") == 0 &&
	    strcmp(told_body, "The disk is full.\nThe first 02:14 was saved.") == 0 &&
	    strstr(told_command, "videoplayer") != NULL,
	    "a cut recording says why and its length, and plays");
	reset();
	start_on();
	done_with(EROFS, RECORD_DONE_SYSTEM_PARTIAL, 3734000000LL, "/home/someone/Videos/c.mp4");
	recorder_close();
	tick();
	expect(strcmp(told_body, "The disk is read-only.\nThe first 1:02:14 was saved.") == 0, "hours from an hour");
}

/* The mark's time: from the first picture, stopping at the stop. */
static void
check_elapsed(void)
{
	uint64_t milliseconds;
	int saving;

	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	expect(!kwl_record_elapsed(clock_ms, &milliseconds, &saving), "no mark while counting");
	recorder_slots_ready(TEST_WIDTH);
	tick();
	clock_ms += 3000U;
	tick();
	expect(kwl_record_elapsed(clock_ms, &milliseconds, &saving) && milliseconds == 0U && !saving, "on, before a picture: 0");

	/* The first picture starts the time. */
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	clock_ms += 134000U;
	expect(kwl_record_elapsed(clock_ms, &milliseconds, &saving) && milliseconds == 134000U && !saving, "134 s from the first picture");

	/* It stops at the stop. */
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	clock_ms += 5000U;
	expect(kwl_record_elapsed(clock_ms, &milliseconds, &saving) && milliseconds == 134000U && saving, "held while saved");
	recorder_done(0, "/home/someone/Videos/d.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_elapsed(clock_ms, &milliseconds, &saving), "no mark after the end");

	/* A count given up shows nothing while it ends. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	kwl_record_cancel(server, "test");
	tick();
	expect(!kwl_record_elapsed(clock_ms, &milliseconds, &saving), "no mark for a count given up");
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
}

/* The recorder's own recording of the sound, counted from the START to a second after the end. */
static void
check_own_sound(void)
{
	uint64_t until;
	uint64_t ended;

	/* With the sound: from the START, before READY, until a second after DONE. */
	reset();
	clock_ms += 2000U;
	(void)begin(1U, 0U, 0U);
	expect(kwl_record_own_monitors(clock_ms, &until) == 1U && until == 0U, "counted from the START");
	spawn_deliver(0);
	tick();
	recorder_slots_ready(TEST_WIDTH);
	tick();
	clock_ms += 3000U;
	tick();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	expect(kwl_record_own_monitors(clock_ms, &until) == 1U, "counted while saved");
	recorder_done(0, "/home/someone/Videos/e.mp4");
	tick();
	ended = clock_ms;
	expect(kwl_record_own_monitors(ended, &until) == 1U && until == ended + 1000U, "a second more after DONE");
	recorder_close();
	tick();
	expect(kwl_record_own_monitors(ended + 999U, &until) == 1U && kwl_record_own_monitors(ended + 1000U, &until) == 0U,
	    "then none");

	/* Without the system's sound, or without a sound service: never. */
	reset();
	clock_ms += 2000U;
	(void)begin(0U, 1U, 0U);
	expect(kwl_record_own_monitors(clock_ms, &until) == 0U, "the microphone alone is not counted");
	spawn_deliver(EIO);
	reset();
	clock_ms += 2000U;
	sound_reachable = 0U;
	(void)begin(1U, 1U, 0U);
	expect(kwl_record_own_monitors(clock_ms, &until) == 0U, "no sound service, nothing counted");
	spawn_deliver(EIO);

	/* A start that fails gives it back at once. */
	reset();
	clock_ms += 2000U;
	spawn_refused = EAGAIN;
	(void)begin(1U, 0U, 0U);
	expect(!kwl_record_busy() && kwl_record_own_monitors(clock_ms, &until) == 0U, "a refused spawn counts none");
	reset();
	clock_ms += 2000U;
	(void)begin(1U, 0U, 0U);
	spawn_deliver(EIO);
	expect(!kwl_record_busy() && kwl_record_own_monitors(clock_ms, &until) == 0U, "a failed start counts none");

	/* A count given up: until a second after its DONE. */
	reset();
	clock_ms += 2000U;
	(void)begin(1U, 0U, 0U);
	spawn_deliver(0);
	tick();
	kwl_record_cancel(server, "test");
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(kwl_record_own_monitors(clock_ms, &until) == 1U && kwl_record_own_monitors(clock_ms + 1000U, &until) == 0U,
	    "a given-up count gives it back");

	/* A recorder collected without DONE. */
	reset();
	clock_ms += 2000U;
	(void)begin(1U, 0U, 0U);
	spawn_deliver(0);
	tick();
	(void)kwl_record_child_ended(server, last_pid, 256);
	expect(!kwl_record_busy() && kwl_record_own_monitors(clock_ms, &until) == 1U && until == clock_ms + 1000U &&
	    kwl_record_own_monitors(clock_ms + 1000U, &until) == 0U, "a dead recorder gives it back");
	clock_ms += 2000U;
}

/* One second in which a picture was due and no grab took it. */
static void
slow_second(void)
{
	draw_answer = 0U;
	(void)usleep(40000);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	clock_ms += 1000U;
	tick();
}

/* Five bad seconds in a row are told once. */
static void
check_slow(void)
{
	unsigned index;

	reset();
	start_on();
	for (index = 0U; index < 4U; index++)
		slow_second();
	expect(told == 0U, "four bad seconds say nothing");

	/* Two pictures kept and one missed (asked thrice in the same moment) is a good second. */
	draw_answer = 1U;
	(void)usleep(40000);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	(void)usleep(40000);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	(void)usleep(40000);
	draw_answer = 0U;
	for (index = 0U; index < 3U; index++)
		kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	clock_ms += 1000U;
	tick();
	for (index = 0U; index < 4U; index++)
		slow_second();
	expect(told == 0U, "the row starts again after a good second");

	/* The fifth: a picture pushed out before a slot came. */
	draw_answer = 1U;
	(void)usleep(40000);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	replaced_answer = 1U;
	clock_ms += 1000U;
	tick();
	expect(told == 1U && strcmp(told_title, "The recording is not smooth") == 0 &&
	    strcmp(told_body, "This device cannot keep up with the screen.") == 0 && kwl_record_notice(told_id),
	    "five bad seconds are told");
	for (index = 0U; index < 7U; index++)
		slow_second();
	expect(told == 1U, "once a recording");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	tick();
	recorder_done(0, "/home/someone/Videos/f.mp4");
	recorder_close();
	tick();
}

/* The recorder says how much of the disk is free. */
static void
send_status(
	uint64_t disk_free)
{
	struct record_status status;

	memset(&status, 0, sizeof(status));
	record_header_set(&status.header, RECORD_STATUS, sizeof(status));
	status.disk_free = disk_free;
	recorder_send(&status, -1);
}

/* The recorder's DONE and its end, after a running recording stopped. */
static void
end_told(
	int error,
	uint32_t flags,
	const char *path)
{
	tick();
	done_with(error, flags, 2000000, path);
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "the recording is over");
}

/* Why a recording stopped, the first reason kept, and what is told of each. */
static void
check_reasons(void)
{
	static const struct {
		enum kwl_record_end first;
		enum kwl_record_end second;
		const char *body;
	} cases[] = {
		{ KWL_RECORD_LOCKED, KWL_RECORD_LOCKED, "~/Videos/r.mp4\nThe screen was locked." },
		{ KWL_RECORD_SLEEP, KWL_RECORD_LOCKED, "~/Videos/r.mp4\nThe computer went to sleep." },
		{ KWL_RECORD_LOCKED, KWL_RECORD_SLEEP, "~/Videos/r.mp4\nThe screen was locked." },
		{ KWL_RECORD_DISPLAY, KWL_RECORD_GPU, "~/Videos/r.mp4\nThe display changed." },
		{ KWL_RECORD_GPU, KWL_RECORD_DISPLAY, "~/Videos/r.mp4\nThe graphics device was reset." },
		{ KWL_RECORD_DISK, KWL_RECORD_LOCKED, "~/Videos/r.mp4\nThe disk is almost full." },
		{ KWL_RECORD_BY_USER, KWL_RECORD_LOCKED, "~/Videos/r.mp4" },
	};
	unsigned index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reset();
		start_on();
		kwl_record_stop(server, cases[index].first);
		kwl_record_stop(server, cases[index].second);
		end_told(0, 0U, "/home/someone/Videos/r.mp4");
		expect(told == 1U && strcmp(told_title, "Recording saved") == 0 && strcmp(told_body, cases[index].body) == 0, "the first reason is told");
		expect(strstr(told_command, "videoplayer") != NULL, "and it plays");
	}

	/* The reason stands before the sound that is missing. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_LOCKED);
	end_told(0, RECORD_DONE_MICROPHONE_PARTIAL, "/home/someone/Videos/r.mp4");
	expect(strcmp(told_body, "~/Videos/r.mp4\nThe screen was locked.\nThe microphone is missing or incomplete.") == 0, "file, reason, sound");

	/* The person's stop, waiting for its last picture, came first. */
	reset();
	start_on();
	waiting_answer = 1U;
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	kwl_record_toggle(server, "test");
	kwl_record_stop(server, KWL_RECORD_LOCKED);
	waiting_answer = 0U;
	end_told(0, 0U, "/home/someone/Videos/r.mp4");
	expect(strcmp(told_body, "~/Videos/r.mp4") == 0, "the person's stop is not the lock's");

	/* The lock or a sleep during the count gives it up without a word. */
	for (index = 0U; index < 2U; index++) {
		reset();
		(void)begin(0U, 0U, 0U);
		spawn_deliver(0);
		tick();
		kwl_record_stop(server, index == 0U ? KWL_RECORD_LOCKED : KWL_RECORD_SLEEP);
		tick();
		expect(recorder_count(RECORD_STOP) == 1U && kwl_record_count() == 0U, "the count goes");
		recorder_done(ENODATA, "");
		recorder_close();
		tick();
		expect(!kwl_record_busy() && told == 0U, "and nothing is said");
	}

	/* A display that changes during the count is said. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	kwl_record_output_changed(server);
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(told == 1U && strcmp(told_title, "Recording not saved") == 0 && strcmp(told_body, "The display changed.") == 0, "why nothing was saved");

	/* A conversion that failed leaves a file cut short. */
	reset();
	start_on();
	error_answer = EIO;
	tick();
	expect(!kwl_record_active(), "the conversion stops it");
	end_told(0, 0U, "/home/someone/Videos/r.mp4");
	expect(strcmp(told_title, "The recording stopped") == 0 && strcmp(told_body, "~/Videos/r.mp4\nThe first 00:02 was saved.") == 0, "a failed conversion is told");

	/* A conversion that failed for a lost device is told as the device's. */
	reset();
	start_on();
	error_answer = EIO;
	tick();
	kwl_record_gpu_gone(server);
	end_told(0, 0U, "/home/someone/Videos/r.mp4");
	expect(strcmp(told_title, "Recording saved") == 0 && strcmp(told_body, "~/Videos/r.mp4\nThe graphics device was reset.") == 0, "the lost device is the reason");

	/* A sleep gives a recording being saved its whole time again. */
	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_SLEEP);
	tick();
	clock_ms += 59999U;
	kwl_record_woke(server);
	clock_ms += 59999U;
	tick();
	expect(kwl_record_busy() && kills == 0U, "after a wake DONE is waited for again");
	clock_ms += 1U;
	tick();
	expect(!kwl_record_busy() && kills == 1U, "but not for ever");
	(void)kwl_record_child_ended(server, last_pid, 9);
}

/* The disk's little room: a warning once below 1 GB, the stop below 300 MB, and a start without it. */
static void
check_disk(void)
{
	reset();
	start_on();
	send_status(UINT64_MAX);
	send_status(1000000000ULL);
	tick();
	expect(told == 0U && kwl_record_active(), "1 GB and an unknown room say nothing");
	send_status(999999999ULL);
	tick();
	expect(told == 1U && strcmp(told_title, "The disk is almost full") == 0 &&
	    strcmp(told_body, "The recording stops when 300 MB are left.") == 0 && kwl_record_notice(told_id) && kwl_record_active(),
	    "below 1 GB it warns and goes on");
	send_status(300000000ULL);
	tick();
	expect(told == 1U && kwl_record_active(), "once, and 300 MB still goes on");
	send_status(299999999ULL);
	tick();
	expect(!kwl_record_active() && recorder_count(RECORD_STOP) == 1U, "below 300 MB it stops");
	end_told(0, 0U, "/home/someone/Videos/s.mp4");
	expect(told == 2U && strcmp(told_title, "Recording saved") == 0 && strcmp(told_body, "~/Videos/s.mp4\nThe disk is almost full.") == 0, "and says why");

	/* The next recording warns again. */
	reset();
	start_on();
	send_status(500000000ULL);
	tick();
	expect(told == 1U, "a new recording warns again");
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	end_told(0, 0U, "/home/someone/Videos/t.mp4");

	/* No room at the start: the recorder says so before READY. */
	reset();
	(void)begin(0U, 0U, 0U);
	spawn_deliver(0);
	tick();
	recorder_done(ENOSPC, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && told == 1U && strcmp(told_title, "Recording not saved") == 0 &&
	    strcmp(told_body, "The disk is almost full.") == 0, "a start without room");

	/* Full later, with nothing kept. */
	reset();
	start_on();
	recorder_done(ENOSPC, "");
	recorder_close();
	tick();
	expect(strcmp(told_body, "The disk is full.") == 0, "a disk that fills up");
}

/* A file that cannot be written further, or moved or removed while it was written. */
static void
check_file_words(void)
{
	reset();
	start_on();
	end_told(EFBIG, 0U, "/home/someone/Videos/u.mp4");
	expect(strcmp(told_title, "The recording stopped") == 0 &&
	    strcmp(told_body, "The file reached the largest size this disk allows.\nThe first 00:02 was saved.") == 0, "the largest file");

	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_LOCKED);
	end_told(0, RECORD_DONE_MOVED, "");
	expect(strcmp(told_title, "Recording saved") == 0 &&
	    strcmp(told_body, "The file was moved or renamed while it was recorded.") == 0 && told_command[0] == '\0', "a moved file");

	reset();
	start_on();
	end_told(EIO, RECORD_DONE_MOVED, "");
	expect(strcmp(told_title, "The recording stopped") == 0 &&
	    strstr(told_body, "\nThe file was moved or renamed while it was recorded.") != NULL && told_command[0] == '\0', "a moved file cut short");

	reset();
	start_on();
	kwl_record_stop(server, KWL_RECORD_BY_USER);
	end_told(0, RECORD_DONE_DELETED, "");
	expect(strcmp(told_title, "Recording not saved") == 0 &&
	    strcmp(told_body, "The file was deleted while it was recorded.") == 0 && told_command[0] == '\0', "a removed file");
}

/* The pictures, played by counters. */
int
kwl_record_pictures_open(
	const struct kwl_record_device *device,
	const struct kwl_nv12_size *size,
	VkFormat format,
	int wake_main,
	struct kwl_record_pictures **out)
{
	(void)device;
	(void)wake_main;
	expect(size->width <= TEST_WIDTH && size->coded_width >= size->width && format == VK_FORMAT_B8G8R8A8_UNORM, "the pictures' size and format");
	*out = NULL;
	if (open_error != 0)
		return open_error;
	opens++;
	*out = &fake_pictures;
	return 0;
}

int
kwl_record_pictures_slot(
	struct kwl_record_pictures *pictures,
	const struct record_slot *slot,
	int descriptor)
{
	(void)pictures;
	expect(slot->index == slots_given && descriptor >= 0, "the slots are given in order with their memory");
	slots_given++;
	return 0;
}

int
kwl_record_pictures_release(
	struct kwl_record_pictures *pictures,
	uint32_t index)
{
	(void)pictures;
	(void)index;
	releases++;
	return release_answer;
}

unsigned
kwl_record_pictures_draw(
	struct kwl_record_pictures *pictures,
	struct kwl_list *command,
	VkImage source,
	VkImageLayout layout,
	const VkRect2D *area)
{
	(void)pictures;
	(void)command;
	drawn_source = source;
	drawn_layout = layout;
	drawn_area = *area;
	if (draw_answer != 0U)
		draws++;
	return draw_answer;
}

void
kwl_record_pictures_drawn(
	struct kwl_record_pictures *pictures,
	unsigned grab,
	int failed_,
	int64_t time_ns)
{
	(void)pictures;
	(void)grab;
	drawns++;
	drawn_failed = failed_;
	drawn_time = time_ns;
}

void
kwl_record_pictures_take(
	struct kwl_record_pictures *pictures,
	kwl_record_send_fn *send,
	void *context)
{
	unsigned index;

	(void)pictures;
	for (index = 0U; index < sends_waiting; index++)
		send(context, send_slot[index], send_time[index]);
	sends_waiting = 0U;
}

int
kwl_record_pictures_resend(
	struct kwl_record_pictures *pictures,
	int64_t time_ns)
{
	(void)pictures;
	(void)time_ns;
	resends++;
	return 1;
}

unsigned
kwl_record_pictures_drawable(
	const struct kwl_record_pictures *pictures)
{
	(void)pictures;
	return drawable_answer;
}

unsigned
kwl_record_pictures_in_flight(
	const struct kwl_record_pictures *pictures)
{
	expect(pictures != NULL, "the pictures asked about are there");
	return in_flight_answer;
}

unsigned
kwl_record_pictures_replaced(
	struct kwl_record_pictures *pictures)
{
	unsigned replaced;

	(void)pictures;
	replaced = replaced_answer;
	replaced_answer = 0U;
	return replaced;
}

unsigned
kwl_record_pictures_waiting(
	const struct kwl_record_pictures *pictures)
{
	expect(pictures != NULL, "the pictures asked about are there");
	return waiting_answer;
}

int
kwl_record_pictures_error(
	const struct kwl_record_pictures *pictures)
{
	(void)pictures;
	return error_answer;
}

void
kwl_record_pictures_close(
	struct kwl_record_pictures *pictures)
{
	(void)pictures;
	closes++;
}

/* The rest of the compositor, as far as the recording asks it. */
int
kwl_spawn_lent(
	struct kwl_server *desktop,
	const char *path,
	const char *argument,
	const char *variable,
	int descriptor,
	kwl_spawn_fn *then,
	void *context)
{
	(void)desktop;
	(void)argument;
	expect(strstr(path, "keiland-recorder") != NULL && strcmp(variable, RECORD_SOCKET_VARIABLE) == 0, "the recorder and its variable");
	if (spawn_refused != 0) {
		(void)close(descriptor);
		return spawn_refused;
	}
	recorder_socket = dup(descriptor);
	(void)close(descriptor);
	record_reader_start(&recorder_reader);
	spawns++;
	spawn_then = then;
	spawn_context = context;
	return 0;
}

int
kwl_spawn(
	struct kwl_server *desktop,
	const char *command,
	kwl_spawn_fn *then,
	void *context)
{
	(void)desktop;
	expect(strstr(command, "RECORD_PROBE=1") != NULL && strstr(command, "keiland-recorder") != NULL, "the probe's command");
	if (probe_refused != 0)
		return probe_refused;
	probes++;
	probe_then = then;
	probe_context = context;
	return 0;
}

int
test_kill(
	pid_t pid,
	int signal_number)
{
	expect(signal_number == SIGKILL, "the recorder is killed outright");
	killed_pid = pid;
	kills++;
	return 0;
}

int
test_access(
	const char *path,
	int mode)
{
	(void)path;
	(void)mode;
	if (recorder_missing) {
		errno = ENOENT;
		return -1;
	}
	return 0;
}

uint32_t
kwl_notify_system_post(
	struct kwl_server *desktop,
	const char *title,
	const char *body,
	unsigned flags,
	const char *command)
{
	(void)desktop;
	(void)flags;
	(void)snprintf(told_title, sizeof(told_title), "%s", title);
	(void)snprintf(told_body, sizeof(told_body), "%s", body);
	(void)snprintf(told_command, sizeof(told_command), "%s", command != NULL ? command : "");
	told++;
	told_id = 100U + told;
	return told_id;
}

uint32_t
kwl_notify_post_system(
	struct kwl_server *desktop,
	const char *title,
	const char *body,
	unsigned flags)
{
	return kwl_notify_system_post(desktop, title, body, flags, NULL);
}

void
kwl_record_panel_open(
	struct kwl_server *desktop,
	const char *via)
{
	(void)desktop;
	(void)via;
	panel_open = 1;
	panel_opens++;
}

void
kwl_record_panel_dismiss(
	struct kwl_server *desktop,
	const char *via)
{
	(void)desktop;
	(void)via;
	panel_open = 0;
}

int
kwl_record_panel_is_open(void)
{
	return panel_open;
}

void
kwl_volume_audio_state(
	struct kl_backend_audio_state *state)
{
	memset(state, 0, sizeof(*state));
	state->reachable = sound_reachable;
}

uint64_t
kwl_milliseconds(void)
{
	return clock_ms;
}

void
kwl_timer_wake_at(
	struct kwl_server *desktop,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)desktop;
	(void)timer;
	(void)name;
	timer_at = at_ms;
}

void
kwl_soon(
	struct kwl_server *desktop)
{
	(void)desktop;
	soons++;
}

void
kwl_watch(
	struct kwl_server *desktop,
	int descriptor,
	short events)
{
	(void)desktop;
	(void)descriptor;
	(void)events;
}

void
kwl_damage_rect(
	struct kwl_server *desktop,
	int32_t left,
	int32_t top,
	int32_t right,
	int32_t bottom)
{
	(void)left;
	(void)top;
	(void)right;
	(void)bottom;
	desktop->dirty = 1U;
	damaged++;
}

int
kwl_text_input_secret(
	struct kwl_server *desktop)
{
	(void)desktop;
	return secret_field;
}

int
kwl_system_dialog_showing(void)
{
	return secret_dialog;
}

int
kwl_key_view_draining(
	struct kwl_server *desktop)
{
	(void)desktop;
	return secret_drain;
}

int
kwl_network_secret(void)
{
	return secret_network;
}

int
kwl_keyboard_showing(void)
{
	return keyboard_shows;
}

const char *
kl_tr(
	const char *english)
{
	return english;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *pattern,
	...)
{
	va_list arguments;
	const char *first;
	const char *place;

	va_start(arguments, pattern);
	first = va_arg(arguments, const char *);
	va_end(arguments);
	place = strstr(pattern, "{1}");
	if (place == NULL)
		return snprintf(out, size, "%s", pattern);
	return snprintf(out, size, "%.*s%s%s", (int)(place - pattern), pattern, first, place + 3);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(
	VkInstance instance,
	const char *name)
{
	(void)instance;
	(void)name;
	return NULL;
}

/*
 * A recording of an area: START and the copy take the rectangle, READY is
 * checked against it, its place is told while it counts and runs, and one
 * that lies outside the display does not start.
 */
static void
check_area(void)
{
	const union record_message *message;
	struct kwl_record_choice choice;
	VkRect2D area;

	memset(&choice, 0, sizeof(choice));
	choice.range = KWL_RECORD_AREA;
	choice.area.offset.x = 320;
	choice.area.offset.y = 200;
	choice.area.extent.width = 640U;
	choice.area.extent.height = 360U;

	/* The START has the area's size; the copy takes it; kwl_record_area tells it until the end. */
	reset();
	expect(kwl_record_area(&area) == 0, "no area with nothing recorded");
	expect(kwl_record_begin(server, &choice) == 0, "the area is taken");
	expect(kwl_record_area(&area) == 1 && area.offset.x == 320 && area.offset.y == 200 && area.extent.width == 640U, "told while counting");
	spawn_deliver(0);
	tick();
	message = recorder_last(RECORD_START);
	expect(message != NULL && message->start.width == 640U && message->start.height == 360U, "START has the area's size");
	recorder_ready_sized(640U, 360U);
	tick();
	expect(opens == 1U, "READY of the area's size opens the pictures");
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active() && kwl_record_area(&area) == 1, "told while running");
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 1U && drawn_area.offset.x == 320 && drawn_area.offset.y == 200 && drawn_area.extent.width == 640U &&
	    drawn_area.extent.height == 360U, "the frame's copy takes the area");
	kwl_record_frame_done(server, compose->recorded, 0);
	kwl_record_toggle(server, "test");
	tick();
	tick();
	expect(kwl_record_area(&area) == 0, "not told while it saves");
	recorder_done(0, "/home/someone/Videos/area.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "off");

	/* A READY larger than the area is not this recording's. */
	reset();
	(void)kwl_record_begin(server, &choice);
	spawn_deliver(0);
	tick();
	recorder_ready_sized(660U, 360U);
	tick();
	expect(opens == 0U && !kwl_record_busy(), "a READY wider than the area ends it");

	/* An area that lies outside the display starts nothing. */
	reset();
	choice.area.offset.x = 1000;
	expect(kwl_record_begin(server, &choice) == ENODEV && spawns == 0U && !kwl_record_busy(), "an area past the display");
	expect(strcmp(told_body, "This display cannot be captured.") == 0, "and it is told");

	/* The whole screen tells no area. */
	reset();
	(void)begin(0U, 0U, 0U);
	expect(kwl_record_area(&area) == 0, "a screen recording has no area");
	kwl_record_cancel(server, "test");
	spawn_deliver(0);
	tick();
}

void
kwl_record_window_keep(
	struct kwl_object *window)
{
	window_kept = window;
}

struct kwl_object *
kwl_record_window_shown(void)
{
	return window_kept;
}

int
kwl_record_window_owns(
	struct kwl_object *surface)
{
	return surface != NULL && surface == window_owned;
}

int
kwl_record_window_ready(
	struct kwl_server *desktop,
	struct kwl_object *window,
	VkExtent2D *extent)
{
	(void)desktop;
	(void)window;
	*extent = window_extent;
	return window_ready_error;
}

int
kwl_record_window_open(
	struct kwl_server *desktop,
	struct kwl_object *window)
{
	(void)desktop;
	window_opens++;
	window_kept = window;
	return window_ready_error;
}

VkImage
kwl_record_window_draw(
	struct kwl_server *desktop,
	struct kwl_list *command)
{
	(void)desktop;
	(void)command;
	if (window_draw_fails)
		return VK_NULL_HANDLE;
	window_draws++;
	return (VkImage)(uintptr_t)0x1234U;
}

void
kwl_record_window_close(
	struct kwl_server *desktop)
{
	(void)desktop;
	window_closes++;
}

/* The window changes between two looks unless a test holds it still. */
uint64_t
kwl_record_window_mark(
	struct kwl_server *desktop)
{
	(void)desktop;
	if (!window_still)
		window_serial++;
	return window_serial + 1U;
}

/*
 * A window that does not change takes no new picture, however many frames are
 * drawn for something else: their times would tell what drew them.
 */
static void
check_window_still(void)
{
	struct kwl_record_choice choice;
	struct kwl_object *window;
	unsigned before;
	unsigned sent;
	unsigned index;

	window = calloc(1U, sizeof(*window));
	if (window == NULL) {
		expect(0, "memory for the window");
		return;
	}
	memset(&choice, 0, sizeof(choice));
	choice.range = KWL_RECORD_WINDOW;
	choice.window = window;

	/* The first picture is taken of a window that never changes. */
	reset();
	window_still = 1;
	(void)kwl_record_begin(server, &choice);
	spawn_deliver(0);
	tick();
	recorder_ready_sized(400U, 300U);
	tick();
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active(), "on");
	before = draws;
	kwl_record_draw_window(server, NULL);
	expect(draws == before + 1U, "the first picture of a still window");
	kwl_record_frame_done(server, compose->recorded, 0);
	send_slot[0] = 0U;
	send_time[0] = 7000000000000LL;
	sends_waiting = 1U;
	tick();

	/* Frames drawn for something else take none, and none is owed. */
	damaged = 0U;
	sent = window_draws;
	for (index = 0U; index < 3U; index++) {
		(void)usleep(40000);
		kwl_record_draw_window(server, NULL);
		tick();
	}
	expect(draws == before + 1U && window_draws == sent, "no picture of a window that did not change");
	expect(damaged == 0U, "none is owed");

	/* The last picture is still sent again once a second. */
	sent = resends;
	clock_ms += 1100U;
	tick();
	expect(resends == sent + 1U, "the last picture again");

	/* A change is taken. */
	window_still = 0;
	(void)usleep(40000);
	kwl_record_draw_window(server, NULL);
	window_still = 1;
	expect(draws == before + 2U, "the change is taken");

	/* One whose frame failed is taken again. */
	kwl_record_frame_done(server, compose->recorded, 1);
	(void)usleep(40000);
	damaged = 0U;
	tick();
	expect(damaged == 1U, "a frame is asked for after one that failed");
	kwl_record_draw_window(server, NULL);
	expect(draws == before + 3U, "the picture of the failed frame is taken again");
	kwl_record_frame_done(server, compose->recorded, 0);

	/* A change too soon after a picture is owed and taken after the interval. */
	window_still = 0;
	kwl_record_draw_window(server, NULL);
	window_still = 1;
	expect(draws == before + 3U, "too soon");
	(void)usleep(40000);
	damaged = 0U;
	tick();
	expect(damaged == 1U, "it is asked for");
	kwl_record_draw_window(server, NULL);
	expect(draws == before + 4U, "then taken");
	kwl_record_frame_done(server, compose->recorded, 0);

	/* The key's stop of a still window stops at once. */
	kwl_record_toggle(server, "test");
	expect(!kwl_record_active(), "stopped at once");
	tick();
	recorder_done(0, "/home/someone/Videos/still.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy(), "off");
	free(window);
}

/* A recording of one window: its size, its own picture drawn and taken, what holds it, and the ends. */
static void
check_window(void)
{
	static const struct {
		unsigned locked;
		int dialog;
		int drain;
		int field;
		int owned;
		int network;
		int held;
		const char *what;
	} cases[] = {
		{ 1U, 0, 0, 0, 0, 0, 1, "the lock screen holds a window's recording" },
		{ 0U, 1, 0, 0, 0, 0, 0, "a dialog is not in a window's picture" },
		{ 0U, 0, 1, 0, 0, 0, 0, "the rest of a PIN is not in a window's picture" },
		{ 0U, 0, 0, 0, 0, 1, 0, "the network's passphrase is not in a window's picture" },
		{ 0U, 0, 0, 1, 1, 0, 1, "a password of the recorded window on the on-screen keyboard holds" },
		{ 0U, 0, 0, 1, 0, 0, 0, "a password of another window does not hold the recorded one" },
	};
	const union record_message *message;
	struct kwl_record_choice choice;
	struct kwl_object *window;
	struct kwl_object *other;
	unsigned index;
	unsigned before;
	int held;

	window = calloc(1U, sizeof(*window));
	other = calloc(1U, sizeof(*other));
	if (window == NULL || other == NULL) {
		expect(0, "memory for the windows");
		free(window);
		free(other);
		return;
	}
	memset(&choice, 0, sizeof(choice));
	choice.range = KWL_RECORD_WINDOW;

	/* The recording the last check gave up ends. */
	recorder_done(ENODATA, "");
	recorder_close();
	tick();

	/* A window gone before the start records nothing. */
	reset();
	expect(kwl_record_begin(server, &choice) == ENODEV && spawns == 0U && !kwl_record_busy(), "no window, no recording");
	expect(strcmp(told_body, "The window was closed.") == 0, "and it is told");

	/* A window too small records nothing. */
	reset();
	choice.window = window;
	window_ready_error = ERANGE;
	expect(kwl_record_begin(server, &choice) == ENODEV && spawns == 0U && !kwl_record_busy(), "too small a window");
	expect(strcmp(told_body, "This window is too small to record.") == 0, "and it is told");
	expect(window_kept == NULL, "nothing of it is left");

	/* A window too large for the GPU or the recorder records nothing. */
	reset();
	window_ready_error = E2BIG;
	expect(kwl_record_begin(server, &choice) == ENODEV && spawns == 0U && !kwl_record_busy(), "too large a window");
	expect(strcmp(told_body, "This window is too large to record.") == 0, "and it is told");

	/* A window closed while its start waits for the output says why nothing is recorded. */
	reset();
	server->scanout = (struct kwl_game_chain *)other;
	compose->output_open = 0U;
	expect(kwl_record_begin(server, &choice) == 0 && kwl_record_busy() && spawns == 0U, "the start waits");
	kwl_record_stop(server, KWL_RECORD_CLOSED);
	expect(!kwl_record_busy() && strcmp(told_title, "Recording not started") == 0 &&
	    strcmp(told_body, "The window was closed.") == 0, "a window closed while waited for is told");
	server->scanout = NULL;
	compose->output_open = 1U;

	/* The START has the window's picture's size; the frame's copy takes its picture, not the desktop's. */
	reset();
	expect(kwl_record_begin(server, &choice) == 0, "the window is taken");
	expect(window_kept == window && window_opens == 1U, "its picture is made");
	spawn_deliver(0);
	tick();
	message = recorder_last(RECORD_START);
	expect(message != NULL && message->start.width == 400U && message->start.height == 300U, "START has the window's size");
	recorder_ready_sized(400U, 300U);
	tick();
	expect(opens == 1U, "READY of the window's size opens the pictures");
	clock_ms += 3000U;
	tick();
	expect(kwl_record_active(), "on");
	kwl_record_draw(server, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	expect(draws == 0U, "the desktop's picture is not taken");
	kwl_record_draw_window(server, NULL);
	expect(window_draws == 1U && draws == 1U && drawn_source == (VkImage)(uintptr_t)0x1234U &&
	    drawn_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, "the window's picture is drawn and taken");
	expect(drawn_area.offset.x == 0 && drawn_area.offset.y == 0 && drawn_area.extent.width == 400U &&
	    drawn_area.extent.height == 300U, "the whole of it");
	kwl_record_frame_done(server, compose->recorded, 0);

	/* Without a free grab the window is not drawn. */
	(void)usleep(40000);
	drawable_answer = 0U;
	before = window_draws;
	kwl_record_draw_window(server, NULL);
	expect(window_draws == before, "no drawing without a grab");
	drawable_answer = 1U;

	/* One that cannot be drawn now is tried again. */
	(void)usleep(40000);
	window_draw_fails = 1;
	kwl_record_draw_window(server, NULL);
	window_draw_fails = 0;
	damaged = 0U;
	(void)usleep(40000);
	tick();
	expect(damaged == 1U, "it is asked for again");
	(void)usleep(40000);
	kwl_record_draw_window(server, NULL);

	/* What holds a window's recording. */
	server->focus = window;
	window_owned = window;
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)usleep(40000);
		server->locked = cases[index].locked;
		secret_dialog = cases[index].dialog;
		secret_drain = cases[index].drain;
		secret_field = cases[index].field;
		secret_network = cases[index].network;
		server->focus = other;
		if (cases[index].owned)
			server->focus = window;
		keyboard_shows = 1;
		held = kwl_record_holds(server);
		expect(held == cases[index].held, cases[index].what);
		before = draws;
		kwl_record_draw_window(server, NULL);
		expect((draws == before) == (cases[index].held != 0), cases[index].what);
		kwl_record_frame_done(server, compose->recorded, 0);
	}
	server->locked = 0U;
	server->focus = NULL;
	secret_dialog = 0;
	secret_drain = 0;
	secret_field = 0;
	secret_network = 0;
	keyboard_shows = 0;

	/* A window of another size ends it, told so; the window is let go. */
	kwl_record_stop(server, KWL_RECORD_RESIZED);
	tick();
	tick();
	recorder_done(0, "/home/someone/Videos/window.mp4");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && window_kept == NULL && window_closes != 0U, "ended and let go");
	expect(strstr(told_body, "The window changed its size.") != NULL, "the size is told");

	/* A window gone while frames are in flight is stopped and saved; its picture goes once they are done. */
	reset();
	(void)kwl_record_begin(server, &choice);
	spawn_deliver(0);
	tick();
	recorder_ready_sized(400U, 300U);
	tick();
	clock_ms += 3000U;
	tick();
	(void)usleep(40000);
	kwl_record_draw_window(server, NULL);
	in_flight_answer = 2U;
	window_closes = 0U;
	kwl_record_stop(server, KWL_RECORD_CLOSED);
	tick();
	tick();
	recorder_done(0, "/home/someone/Videos/closed.mp4");
	recorder_close();
	tick();
	expect(kwl_record_busy() && window_closes == 0U, "its picture stays while a frame holds a grab");
	expect(strstr(told_body, "The window was closed.") != NULL, "saved and told");
	in_flight_answer = 0U;
	tick();
	expect(!kwl_record_busy() && window_closes != 0U, "then it goes");

	/* A window that closed before a picture saves nothing and says why. */
	reset();
	(void)kwl_record_begin(server, &choice);
	spawn_deliver(0);
	tick();
	kwl_record_stop(server, KWL_RECORD_CLOSED);
	tick();
	recorder_done(ENODATA, "");
	recorder_close();
	tick();
	expect(!kwl_record_busy() && strcmp(told_title, "Recording not saved") == 0 &&
	    strcmp(told_body, "The window was closed.") == 0, "a closed window is told");

	free(window);
	free(other);
}
