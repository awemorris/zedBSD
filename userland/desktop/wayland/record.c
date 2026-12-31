/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen's recording (record.h): the recorder's process, the messages
 * with it, its states and time limits, when a frame's picture is taken, and
 * the notification at the end.
 *
 * OFF, then COUNTING from the begin until READY came and three seconds
 * passed (a count of three shows meanwhile), ON while pictures are taken,
 * and STOPPING from the stop until the recorder's DONE and its end (the
 * socket's end or its collection).  While a game shown straight on the
 * display, or a change of the display, is in the way of a start, it is
 * WAITING first: the frames are composed again and the start goes on once the
 * output is open, for three seconds at most, and the count begins then.  A
 * notification always says how a recording ended, once, but that a count the
 * person, the lock or a sleep gave up ends without a word.  A stop by the key
 * first takes the change still owed, and the STOP waits for the picture that
 * waits for a slot, both for half a second at most.
 *
 * Besides the person, the lock, a sleep, a change of the output, a lost GPU
 * and a disk with little room end a recording (enum kwl_record_end); the
 * first of these reasons is kept and said.  The disk's free room is what the
 * recorder's STATUS tells: the person is warned once below
 * RECORD_DISK_LOW_BYTES and the recording stops below
 * RECORD_DISK_STOP_BYTES.  Neither the lock nor a sleep waits for the file.
 * The pictures (record-pictures.c) are closed once no frame and no lane
 * holds a grab; a recording whose recorder ended before that stays CLOSING,
 * without a socket, until then.
 *
 * The recording's own notifications are kept by number, so that they show
 * while others wait in the log (notify-popup.c).  A recording that drops half
 * of its pictures or more for five seconds in a row says so once.
 *
 * A picture is taken from a frame at most 30 times a second; a change that
 * came too soon, or while no grab was free, is owed: a frame is asked for
 * when it may be taken, so the last change is always in the file.  While
 * nothing changes the last picture is sent again once a second.  While the
 * picture stands still (kwl_record_holds) no new picture is taken and the one
 * before stays.
 *
 * A window's picture is taken only when it changed (kwl_record_window_mark):
 * the frames are drawn for the whole desktop, and a picture for each of them
 * would keep in the file's times what was typed into a dialog or elsewhere.
 */

#include "record.h"
#include "record-pictures.h"
#include "record-window.h"
#include "compose.h"
#include "ime.h"
#include "key-ask.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The recorder, and the player a click on a saved recording's notification opens. */
#define RECORD_PROGRAM		KEILAND_LIBEXECDIR "/keiland-recorder"
#define RECORD_PLAYER		KEILAND_BINDIR "/videoplayer"

/* The longest a click's command may be (a system action's). */
#define RECORD_COMMAND		256U

/* What is asked of the recorder: the longer side at most, and pictures a second at most. */
#define RECORD_LONGEST		1920U
#define RECORD_RATE		30U

/* The least time between two pictures taken: a thirtieth of a second less a margin, in nanoseconds. */
#define RECORD_INTERVAL_NS	29333333LL

/* How often the last picture is sent again while nothing changes, and how soon it is tried again with no slot, in milliseconds. */
#define RECORD_RESEND_MS	1000ULL
#define RECORD_RETRY_MS		100ULL

/* The longest waits for READY after the start and for DONE after the stop, in milliseconds. */
#define RECORD_READY_MS		10000ULL
#define RECORD_DONE_MS		60000ULL

/* The longest the last pictures are waited for at a stop, in milliseconds. */
#define RECORD_FLUSH_MS		500ULL

/* The count before the first picture, in milliseconds, and its numbers. */
#define RECORD_COUNT_MS		3000ULL
#define RECORD_COUNT_FROM	3U

/* The longest a start waits for the output, in milliseconds. */
#define RECORD_WAIT_MS		3000ULL

/* How long the recorder's own recording of the sound is still counted after it ended, in milliseconds. */
#define RECORD_SOUND_HOLD_MS	1000ULL

/* The least time between two pictures counted as missed, in milliseconds (the pictures' interval). */
#define RECORD_MISS_MS		29ULL

/* How long a second of pictures is, and how many bad ones in a row are told. */
#define RECORD_SECOND_MS	1000ULL
#define RECORD_SLOW_SECONDS	5U

/* The recording's own notifications remembered. */
#define RECORD_NOTICES		4U

/* The longest a saved recording's notification body may be. */
#define RECORD_BODY		1024U

/* The longest the probe is waited for, in milliseconds. */
#define RECORD_PROBE_MS		3000ULL

/* The probe: the recorder, asked whether this machine can record. */
#define RECORD_PROBE_COMMAND	RECORD_PROBE_VARIABLE "=1; export " RECORD_PROBE_VARIABLE "; exec " RECORD_PROGRAM

/* The collected children kept while the probe's ID is not known yet. */
#define RECORD_PROBE_STRAYS	4U

/* The messages that may wait for the socket; more means the recorder is stuck. */
#define RECORD_QUEUE		16U

/* The recording's states. */
enum record_state {
	RECORD_STATE_OFF = 0,
	RECORD_STATE_WAITING,
	RECORD_STATE_COUNTING,
	RECORD_STATE_ON,
	RECORD_STATE_STOPPING,
	RECORD_STATE_CLOSING
};

/* One message of the compositor's waiting for the socket: the START, a PICTURE or the STOP. */
union record_sent {
	struct record_header header;
	struct record_start start;
	struct record_picture picture;
	struct record_stop stop;
};

/* How a recording the recorder said DONE of ended, as its notification is made of it. */
struct record_ending {
	enum kwl_record_end end;
	const char *failure;
	int ready;
	int error;
	uint32_t flags;
	int64_t duration_us;
	const char *shown;
};

/*
 * The one recording at a time.  choice is what it was begun with; width and
 * height are the desktop's size then and source the rectangle of it that is
 * taken (the whole of it, or the choice's area); count_ms
 * is when the count began, ready says READY came, quiet that the person gave
 * the count up, and shown is the number last drawn.  socket is -1 and child 0
 * when there is none;
 * child may be unknown (0) while the file I/O thread still starts it, and
 * kill_wanted then ends it once its ID comes.  queue holds what waits for
 * the socket, the first sent up to offset.  slots keeps the SLOT messages
 * until READY gives the size the pictures are made at.  done, done_error
 * and done_path are what DONE said.  failure is the reason told when the
 * compositor ended the recording itself.  owed says a change not yet taken,
 * owed_ns when it may be; owed_ms and resend_ms are when the loop is to come
 * back for them (0: no time).  flush_ms is until when the last pictures are
 * waited for (0: no stop asked).  stuck says the queue had no room for a
 * picture, which is answered outside the lane's results.  window_mark is the
 * mark of the last picture taken of a window (0: none).  first_ms is when
 * the first picture was taken (0: none) and stopped_ms when the stop came,
 * both of the loop's clock, for the bar's time.  sounding says the START
 * asked for the sound and the recording has not ended; sound_until_ms is
 * until when the recorder's own recording of it is still counted after that.
 * done_flags and done_us are DONE's.  end is the first reason other than the
 * person's that stopped it, and disk_told that the disk's little room was
 * said.  taken and missed are the pictures due
 * in the current second (second_ms) that a grab held or none could,
 * missed_ms when the last one was missed, bad_seconds how many seconds in a
 * row lost half or more, slow_told that it was said.  notices are the numbers
 * of the recording's own notifications, the next one written at notice_next.
 */
static struct record_view {
	enum record_state state;
	unsigned generation;
	int socket;
	pid_t child;
	pid_t last_child;
	int kill_wanted;
	unsigned kill_generation;
	struct record_reader reader;
	union record_sent queue[RECORD_QUEUE];
	unsigned queued;
	unsigned first;
	size_t offset;
	struct record_slot slots[RECORD_SLOTS_MAX];
	int descriptors[RECORD_SLOTS_MAX];
	unsigned slot_count;
	struct kwl_record_pictures *pictures;
	uint32_t width;
	uint32_t height;
	VkRect2D source;
	unsigned rotation;
	struct kwl_record_choice choice;
	uint64_t count_ms;
	int ready;
	int quiet;
	unsigned shown;
	uint64_t deadline_ms;
	int stop_pending;
	int gone;
	int done;
	int done_error;
	char done_path[512];
	const char *failure;
	int owed;
	int64_t owed_ns;
	int64_t drawn_ns;
	int64_t sent_ns;
	uint64_t sent_ms;
	uint64_t resend_ms;
	uint64_t owed_ms;
	uint64_t flush_ms;
	int stuck;
	uint64_t window_mark;
	uint64_t first_ms;
	uint64_t stopped_ms;
	int sounding;
	uint64_t sound_until_ms;
	uint32_t done_flags;
	int64_t done_us;
	enum kwl_record_end end;
	int disk_told;
	unsigned taken;
	unsigned missed;
	uint64_t missed_ms;
	uint64_t second_ms;
	unsigned bad_seconds;
	int slow_told;
	uint32_t notices[RECORD_NOTICES];
	unsigned notice_next;
	struct kwl_timer timer;
} record_view;

/*
 * The session's question whether this machine can record.  answer is -1 while
 * not known; expired is 1 when the last probe did not answer in time, which
 * reads as 0 until the next one.  running is 1 from the start of a probe to
 * its collection or its time limit; child is 0 until the start told its ID.
 * The strays are children collected while the ID is not known yet, which may
 * be the probe's.
 */
static struct record_probe {
	int answer;
	int expired;
	int running;
	unsigned generation;
	pid_t child;
	pid_t killed;
	uint64_t deadline_ms;
	pid_t strays[RECORD_PROBE_STRAYS];
	int stray_status[RECORD_PROBE_STRAYS];
	unsigned stray_next;
	struct kwl_timer timer;
} record_probe = { -1, 0, 0, 0U, 0, 0, 0U, { 0 }, { 0 }, 0U, { 0 } };

static void record_probe_started(struct kwl_server *server, pid_t pid, int error, void *context);
static void record_probe_answered(struct kwl_server *server, int status);
static void record_probe_tick(struct kwl_server *server, uint64_t now);
static int record_probe_collect(struct kwl_server *server, pid_t child, int status);
static void record_start(struct kwl_server *server, const char *why);
static void record_begin(struct kwl_server *server, const char *why);
static int record_area_fits(const struct kwl_compose *compose, const VkRect2D *area);
static void record_go_on(struct kwl_server *server);
static void record_count_tick(struct kwl_server *server, uint64_t now);
static uint64_t record_count_wake(uint64_t now);
static void record_wait_tick(struct kwl_server *server, uint64_t now);
static void record_wait_end(struct kwl_server *server);
static int record_output_ready(const struct kwl_server *server);
static int record_output_coming(const struct kwl_server *server);
static void record_started(struct kwl_server *server, pid_t pid, int error, void *context);
static void record_uuids(struct kwl_compose *compose, struct record_start *start);
static int record_output_same(const struct kwl_server *server);
static void record_stop_asked(struct kwl_server *server, const char *why);
static void record_stop_now(struct kwl_server *server, const char *why);
static int record_queue_message(const union record_sent *message, size_t size);
static void record_queue_stop(struct kwl_server *server);
static void record_flush(struct kwl_server *server);
static void record_read(struct kwl_server *server);
static void record_message_take(struct kwl_server *server, const union record_message *message, int descriptor);
static void record_ready_take(struct kwl_server *server, const struct record_ready *ready);
static void record_done_take(struct kwl_server *server, const union record_message *message);
static void record_picture_send(void *context, uint32_t slot, int64_t time_ns);
static void record_lane_take(struct kwl_server *server);
static void record_pace(struct kwl_server *server, uint64_t now);
static void record_gone(struct kwl_server *server);
static void record_broken(struct kwl_server *server, const char *what);
static void record_protocol_broken(struct kwl_server *server, const char *what);
static void record_end(struct kwl_server *server);
static void record_close_tick(struct kwl_server *server);
static void record_pictures_drop(struct kwl_server *server);
static int record_due(struct kwl_server *server, int64_t *now);
static int record_take(struct kwl_server *server, struct kwl_list *command, VkImage source, VkImageLayout layout, int64_t now);
static void record_slots_drop(void);
static void record_tell_end(struct kwl_server *server);
static void record_tell_ended(struct kwl_server *server);
static const char *record_words(const struct record_ending *ending, char *body, size_t size);
static const char *record_end_words(enum kwl_record_end end);
static const char *record_end_name(enum kwl_record_end end);
static void record_disk_take(struct kwl_server *server, uint64_t free_bytes);
static void record_notice_keep(uint32_t id);
static void record_sound_ended(void);
static void record_missed(void);
static void record_second(struct kwl_server *server, uint64_t now);
static void record_tell(struct kwl_server *server, const char *title, const char *body);
static const char *record_reason(int error);
static int64_t record_now_ns(void);

/*
 * The person's Shift+Super+R or the status panel's row: opens or closes the
 * recording's panel, gives a waiting or counting recording up, or stops the
 * running one.  Nothing happens while one ends, nor on the login and lock
 * screens.
 */
void
kwl_record_toggle(
	struct kwl_server *server,
	const char *why)
{
	int open;

	/* The login and lock screens record nothing. */
	if (server->greeter || server->locked)
		return;

	/* An open panel closes. */
	open = kwl_record_panel_is_open();
	if (open) {
		kwl_record_panel_dismiss(server, why);
		return;
	}

	/* It opens the panel, gives a waiting or counting one up, or stops a running one. */
	if (record_view.state == RECORD_STATE_OFF) {
		kwl_record_panel_open(server, why);
		return;
	}

	/* A count not yet over is given up. */
	if (record_view.state == RECORD_STATE_WAITING || record_view.state == RECORD_STATE_COUNTING) {
		kwl_record_cancel(server, why);
		return;
	}

	/* A running one stops. */
	if (record_view.state == RECORD_STATE_ON)
		record_stop_asked(server, why);
}

/*
 * Stops a recording that starts or runs for a reason other than the person's
 * stop, and saves what it holds; nothing here waits for the file.
 */
void
kwl_record_stop(
	struct kwl_server *server,
	enum kwl_record_end end)
{
	const char *why;

	/* A start still waiting is given up; a chosen window that closed meanwhile is told. */
	if (record_view.state == RECORD_STATE_WAITING) {
		record_wait_end(server);
		if (end == KWL_RECORD_CLOSED)
			record_tell(server, kl_tr("Recording not started"), kl_tr("The window was closed."));

		/* The start was given up: nothing else to stop. */
		return;
	}

	/* Only one that is not ending already. */
	if (record_view.state != RECORD_STATE_COUNTING && record_view.state != RECORD_STATE_ON)
		return;

	/* The first reason stays; the person's stop, waiting for its last picture, came first. */
	if (record_view.flush_ms == 0U && record_view.end == KWL_RECORD_BY_USER)
		record_view.end = end;

	/* A count the lock or a sleep ends is given up without a word. */
	if (record_view.state == RECORD_STATE_COUNTING &&
	    (end == KWL_RECORD_LOCKED ||
	     end == KWL_RECORD_SLEEP))
		record_view.quiet = 1;

	/* The stop, the log naming the reason. */
	why = record_end_name(end);
	record_stop_now(server, why);
}

/*
 * Tells whether the recorded picture stands still now (the sound goes on): on
 * the login and lock screens, while a dialog asks for a password or a
 * security key (and the rest of that typing), and while a password or a
 * passphrase is typed on the on-screen keyboard, whose lit keys would tell
 * it.  A password typed on a keyboard shows only as dots, and is taken.  A
 * recording of one window has neither the dialogs nor the keyboard in its
 * picture, so of those only a password field of that window holds it.
 */
int
kwl_record_holds(
	struct kwl_server *server)
{
	int showing;
	int keyboard;
	int secret;
	int window;

	/* The login and lock screens. */
	if (server->greeter || server->locked)
		return 1;

	/* The admin and security key dialogs, and what is left of a PIN's typing after one. */
	window = 0;
	if (record_view.choice.range == KWL_RECORD_WINDOW)
		window = 1;

	/* A security key's typing may go on after its dialog closed. */
	showing = kwl_system_dialog_showing();
	if (showing && !window)
		return 1;

	/* The same hold for what is left of it. */
	showing = kwl_key_view_draining(server);
	if (showing && !window)
		return 1;

	/* Without the on-screen keyboard no key lights up. */
	keyboard = kwl_keyboard_showing();
	if (!keyboard)
		return 0;

	/* A password field (for a window's recording, its own), or the network's passphrase field. */
	secret = kwl_text_input_secret(server);
	if (secret && window)
		secret = kwl_record_window_owns(server->focus);

	/* A password field holds the picture. */
	if (secret)
		return 1;

	/* The network's passphrase field, which no window's recording shows. */
	secret = kwl_network_secret();
	if (secret && !window)
		return 1;

	/* Succeeded: the picture is taken. */
	return 0;
}

/*
 * Says the machine woke from a sleep: a recording still being saved gets its
 * whole time to end again, the sleep having been none of the recorder's.
 */
void
kwl_record_woke(
	struct kwl_server *server)
{
	/* Only one that waits for DONE has a time limit running. */
	if (record_view.state != RECORD_STATE_STOPPING)
		return;

	/* The time limit for DONE starts again. */
	record_view.deadline_ms = kwl_milliseconds() + RECORD_DONE_MS;
	kwl_soon(server);
}

/*
 * Begins a recording of what was chosen.  Returns 0 when it starts (or waits
 * for the output), EPERM on the login and lock screens, EBUSY while one is
 * there, or ENODEV when this display or system cannot record (told).
 */
int
kwl_record_begin(
	struct kwl_server *server,
	const struct kwl_record_choice *choice)
{
	/* The login and lock screens record nothing, and one recording is made at a time. */
	if (server->greeter || server->locked)
		return EPERM;

	/* One recording at a time. */
	if (record_view.state != RECORD_STATE_OFF)
		return EBUSY;

	/* The choice is kept, a waiting start takes it too; its window is record-window.c's to hold. */
	record_view.choice = *choice;
	record_view.choice.window = NULL;
	kwl_record_window_keep(NULL);
	if (choice->range == KWL_RECORD_WINDOW)
		kwl_record_window_keep(choice->window);

	/* Starts it, or has it wait. */
	record_start(server, "panel");
	if (record_view.state == RECORD_STATE_OFF)
		return ENODEV;

	/* Succeeded: it starts or waits. */
	return 0;
}

/*
 * Gives a count up: nothing is recorded and nothing is said.
 */
void
kwl_record_cancel(
	struct kwl_server *server,
	const char *why)
{
	/* A start that waits has nothing started. */
	if (record_view.state == RECORD_STATE_WAITING) {
		record_wait_end(server);
		return;
	}

	/* A counting one is stopped; its empty file is removed by the recorder. */
	if (record_view.state != RECORD_STATE_COUNTING)
		return;

	/* Nothing is said of a count given up. */
	record_view.quiet = 1;
	record_stop_now(server, why);
}

/*
 * Gives the number the count shows: 3, 2, 1 (it stays at 1 while the recorder
 * is awaited), or 0 when nothing counts.
 */
unsigned
kwl_record_count(void)
{
	uint64_t passed;

	/* Only while counting. */
	if (record_view.state != RECORD_STATE_COUNTING)
		return 0U;

	/* One less for each second gone. */
	passed = (kwl_milliseconds() - record_view.count_ms) / 1000ULL;
	if (passed >= RECORD_COUNT_FROM)
		return 1U;

	/* Succeeded: the number. */
	return RECORD_COUNT_FROM - (unsigned)passed;
}

/*
 * Tells where the recording is, as the person sees it.
 */
unsigned
kwl_record_phase(void)
{
	switch (record_view.state) {
	case RECORD_STATE_OFF:
		return KWL_RECORD_IDLE;
	case RECORD_STATE_WAITING:
	case RECORD_STATE_COUNTING:
		return KWL_RECORD_COUNTING;
	case RECORD_STATE_ON:
		return KWL_RECORD_RUNNING;
	default:
		return KWL_RECORD_SAVING;
	}
}

/*
 * Gives the rectangle of a recording of a part of the display, from its start
 * until the last picture is taken: returns 1 with *area filled, else 0.
 */
int
kwl_record_area(
	VkRect2D *area)
{
	/* Only a recording of an area, and not one that ends. */
	if (record_view.state != RECORD_STATE_WAITING &&
	    record_view.state != RECORD_STATE_COUNTING &&
	    record_view.state != RECORD_STATE_ON)
		return 0;
	if (record_view.choice.range != KWL_RECORD_AREA)
		return 0;

	/* Succeeded: the rectangle chosen. */
	*area = record_view.choice.area;
	return 1;
}

/*
 * Tells whether the bar's mark shows: while pictures are taken and while the
 * file of some is saved.  *milliseconds is the file's length so far (it stops
 * at the stop) and *saving is 1 while it is saved.
 */
int
kwl_record_elapsed(
	uint64_t now,
	uint64_t *milliseconds,
	int *saving)
{
	uint64_t end;
	int stopping;

	/* Nothing before the pictures, and nothing of a count given up. */
	stopping = 0;
	if (record_view.state == RECORD_STATE_STOPPING)
		stopping = 1;

	/* It shows while pictures are taken, and while a stopped one with some is saved. */
	if (record_view.state != RECORD_STATE_ON &&
	    (!stopping ||
	     record_view.first_ms == 0U ||
	     record_view.quiet))
		return 0;

	/* The time from the first picture, to the stop once it came. */
	end = now;
	if (stopping)
		end = record_view.stopped_ms;

	/* No time before the first picture. */
	*milliseconds = 0U;
	if (record_view.first_ms != 0U && end > record_view.first_ms)
		*milliseconds = end - record_view.first_ms;

	/* Succeeded: the mark shows, and says whether the file is being saved. */
	*saving = stopping;
	return 1;
}

/*
 * Tells how many of the sound service's recordings of what is played are the
 * recorder's: one from the START that asked for the sound until a second
 * after the recording ended, its stream opening before READY and closing
 * after DONE and the service saying so later.
 */
unsigned
kwl_record_own_monitors(
	uint64_t now,
	uint64_t *until)
{
	/* The recorder is at work. */
	*until = 0U;
	if (record_view.sounding)
		return 1U;

	/* It ended a moment ago. */
	if (now < record_view.sound_until_ms) {
		*until = record_view.sound_until_ms;
		return 1U;
	}

	/* Succeeded: none is the recorder's. */
	return 0U;
}

/*
 * Tells whether a notification is one of the recording's own.
 */
int
kwl_record_notice(
	uint32_t id)
{
	unsigned index;

	/* No notification has the number 0. */
	if (id == 0U)
		return 0;

	/* One of the last ones posted. */
	for (index = 0U; index < RECORD_NOTICES; index++) {
		if (record_view.notices[index] == id)
			return 1;
	}

	/* Succeeded: not one of the recording's. */
	return 0;
}

/*
 * Tells whether pictures are taken now (from READY to the stop).
 */
int
kwl_record_active(void)
{
	/* Only between READY and the stop. */
	if (record_view.state != RECORD_STATE_ON)
		return 0;

	/* Succeeded: pictures are taken. */
	return 1;
}

/*
 * Tells whether a recording is anywhere between its start and its end.
 */
int
kwl_record_busy(void)
{
	/* No recording at all. */
	if (record_view.state == RECORD_STATE_OFF)
		return 0;

	/* Succeeded: one is somewhere on its way. */
	return 1;
}

/*
 * Tells whether the screen is to be composed into frames: a recording is
 * waiting for the output, counting or taking pictures (a game is not shown
 * straight on the display, nor a video on its plane).
 */
int
kwl_record_wants_frames(void)
{
	/* A start waiting for the output, a count, or pictures being taken. */
	if (record_view.state == RECORD_STATE_WAITING ||
	    record_view.state == RECORD_STATE_COUNTING ||
	    record_view.state == RECORD_STATE_ON)
		return 1;

	/* Succeeded: the screen is free to be shown as it likes. */
	return 0;
}

/*
 * Tells what the probe said: 1, 0, or -1 while it has not answered.
 */
int
kwl_record_available(
	struct kwl_server *server)
{
	(void)server;

	/* One that did not answer in time reads as no. */
	if (record_probe.answer < 0 && record_probe.expired)
		return 0;

	/* Succeeded: the answer, -1 while not known. */
	return record_probe.answer;
}

/*
 * Starts the probe unless the answer is known or one runs.
 */
void
kwl_record_probe(
	struct kwl_server *server)
{
	int error;

	/* A probe that expired is tried again. */
	record_probe.expired = 0;
	if (record_probe.answer >= 0 || record_probe.running)
		return;

	/* A system without the recorder. */
	error = access(RECORD_PROGRAM, X_OK);
	if (error != 0) {
		record_probe.answer = 0;
		return;
	}

	/* The recorder, asked and answering with its exit status. */
	record_probe.generation++;
	record_probe.running = 1;
	record_probe.child = 0;
	record_probe.stray_next = 0U;
	memset(record_probe.strays, 0, sizeof(record_probe.strays));
	record_probe.deadline_ms = kwl_milliseconds() + RECORD_PROBE_MS;
	printf("KWL RECORD probe\n");
	error = kwl_spawn(server, RECORD_PROBE_COMMAND, record_probe_started, (void *)(uintptr_t)record_probe.generation);
	if (error != 0) {
		printf("KWL RECORD probe spawn errno=%d\n", error);
		record_probe.running = 0;
		record_probe.expired = 1;
		return;
	}

	/* The probe still runs: its time limit wakes the loop. */
	if (record_probe.running)
		kwl_timer_wake_at(server, &record_probe.timer, "record-probe", record_probe.deadline_ms);
}

/*
 * Copies the finished picture of the display (or of an area of it) into a
 * grab, after the frame's pass.
 */
void
kwl_record_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	VkImage source,
	VkImageLayout layout)
{
	int64_t now;
	int due;

	/* A window's picture is drawn and taken before the frame's pass (kwl_record_draw_window). */
	if (record_view.choice.range == KWL_RECORD_WINDOW)
		return;

	/* A picture due now is copied. */
	due = record_due(server, &now);
	if (due)
		record_take(server, command, source, layout, now);
}

/*
 * Draws the recorded window into its own picture and copies that into a
 * grab, before the frame's pass: nothing for a recording of the display, and
 * nothing while the window's picture is what the last one taken was.
 */
void
kwl_record_draw_window(
	struct kwl_server *server,
	struct kwl_list *command)
{
	VkImage image;
	unsigned drawable;
	uint64_t mark;
	int64_t now;
	int due;
	int taken;

	/* Only a window's recording. */
	if (record_view.choice.range != KWL_RECORD_WINDOW)
		return;

	/* A frame that changed nothing of the window owes no picture, and a stop asked waits for none. */
	mark = 0U;
	if (record_view.state == RECORD_STATE_ON) {
		mark = kwl_record_window_mark(server);
		if (mark == record_view.window_mark) {
			record_view.owed = 0;
			if (record_view.flush_ms != 0U)
				record_stop_now(server, "key");

			/* Nothing of the window changed. */
			return;
		}
	}

	/* Only with a picture due. */
	due = record_due(server, &now);
	if (!due)
		return;

	/* The window is drawn only with a grab free to take it. */
	drawable = kwl_record_pictures_drawable(record_view.pictures);
	if (!drawable) {
		record_view.owed = 1;
		record_view.owed_ns = now;
		record_missed();
		return;
	}

	/* One that cannot be drawn now (or has ended the recording) is tried again after the interval. */
	image = kwl_record_window_draw(server, command);
	if (image == VK_NULL_HANDLE) {
		if (record_view.state == RECORD_STATE_ON) {
			record_view.owed = 1;
			record_view.owed_ns = now + RECORD_INTERVAL_NS;
		}

		/* Nothing was drawn. */
		return;
	}

	/* Copies the drawn window into a grab. */
	taken = record_take(server, command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, now);
	if (taken)
		record_view.window_mark = mark;
}

/*
 * Says the frame that copied into a grab completed, or failed; its picture is
 * as old as the display shows it: a refresh after the completion.
 */
void
kwl_record_frame_done(
	struct kwl_server *server,
	unsigned grab,
	int failed)
{
	int64_t period;
	int64_t now;

	/* No pictures, no grab. */
	if (record_view.pictures == NULL || grab == 0U)
		return;

	/* The output's period, from its refresh in millihertz. */
	period = 0;
	if (server->refresh != 0U)
		period = 1000000000000LL / (int64_t)server->refresh;

	/* The picture is as old as a refresh after now. */
	now = record_now_ns();
	kwl_record_pictures_drawn(record_view.pictures, grab, failed, now + period);

	/* A window's picture whose frame failed is owed again, as if never taken. */
	if (failed &&
	    record_view.choice.range == KWL_RECORD_WINDOW &&
	    record_view.state == RECORD_STATE_ON) {
		record_view.window_mark = 0U;
		record_view.owed = 1;
		record_view.owed_ns = record_now_ns();
		kwl_soon(server);
	}

	/* The STOP or the close waits for the frames' grabs: the loop looks again. */
	if (record_view.state == RECORD_STATE_STOPPING || record_view.state == RECORD_STATE_CLOSING)
		kwl_soon(server);
}

/*
 * The recording's part of each pass of the event loop: the recorder's
 * messages, the lane's pictures, what is owed and resent, the time limits
 * and the socket's wait.
 */
void
kwl_record_tick(
	struct kwl_server *server,
	uint64_t now)
{
	uint64_t wake;
	short events;
	unsigned flying;
	unsigned waiting;
	int same;

	/* The probe's time limit. */
	record_probe_tick(server, now);

	/* Without a recording there is nothing to do. */
	if (record_view.state == RECORD_STATE_OFF)
		return;

	/* A start waiting for the output goes on once it is open. */
	if (record_view.state == RECORD_STATE_WAITING) {
		record_wait_tick(server, now);
		if (record_view.state != RECORD_STATE_COUNTING)
			return;
	}

	/* A recording that is over only lets its pictures go. */
	if (record_view.state == RECORD_STATE_CLOSING) {
		record_close_tick(server);
		return;
	}

	/* What the recorder said. */
	record_read(server);
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
		return;

	/* A desktop that changed under the recording ends it. */
	if (record_view.state == RECORD_STATE_ON || record_view.state == RECORD_STATE_COUNTING) {
		same = record_output_same(server);
		if (!same)
			kwl_record_stop(server, KWL_RECORD_DISPLAY);
	}

	/* The count's numbers, and its end. */
	record_count_tick(server, now);

	/* A stop asked waits for the change owed only so long. */
	if (record_view.state == RECORD_STATE_ON &&
	    record_view.flush_ms != 0U &&
	    now >= record_view.flush_ms)
		record_stop_now(server, "key");

	/* The lane's pictures go to the recorder. */
	record_lane_take(server);
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
		return;

	/* The pictures owed and the last one sent again. */
	record_pace(server, now);

	/* Once no frame and no lane holds a grab, and no picture waits for a slot (for a while), the STOP goes and the pictures go. */
	waiting = 0U;
	if (record_view.state == RECORD_STATE_STOPPING) {
		flying = 0U;
		if (record_view.pictures != NULL)
			flying = kwl_record_pictures_in_flight(record_view.pictures);

		/* Looks for pictures still to come while the STOP has time. */
		if (record_view.pictures != NULL &&
		    record_view.stop_pending &&
		    now < record_view.flush_ms)
			waiting = kwl_record_pictures_waiting(record_view.pictures);
		if (flying == 0U && waiting == 0U) {
			if (record_view.stop_pending)
				record_queue_stop(server);

			/* No grab is held any more. */
			record_pictures_drop(server);
		}
	}

	/* A recorder that keeps silent is killed. */
	if ((record_view.state == RECORD_STATE_COUNTING &&
	     !record_view.ready) ||
	    record_view.state == RECORD_STATE_STOPPING) {
		if (now >= record_view.deadline_ms) {
			record_broken(server, "timeout");
			return;
		}
	}

	/* What waits for the socket goes. */
	record_flush(server);
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
		return;

	/* The loop comes back for the recorder's words, for room to send, and at the next time due. */
	events = POLLIN;
	if (record_view.queued != 0U)
		events |= POLLOUT;

	/* Has the loop wake on the socket. */
	kwl_watch(server, record_view.socket, events);
	wake = UINT64_MAX;
	if (record_view.state == RECORD_STATE_COUNTING) {
		wake = record_count_wake(now);
	} else if (record_view.state != RECORD_STATE_ON) {
		wake = record_view.deadline_ms;
		if (waiting != 0U && record_view.flush_ms < wake)
			wake = record_view.flush_ms;
	} else {
		if (record_view.resend_ms != 0U)
			wake = record_view.resend_ms;

		/* An owed picture's time comes first. */
		if (record_view.owed_ms != 0U && record_view.owed_ms < wake)
			wake = record_view.owed_ms;

		/* So does the end of the wait for the last pictures. */
		if (record_view.flush_ms != 0U && record_view.flush_ms < wake)
			wake = record_view.flush_ms;
	}

	/* Wakes the loop then. */
	kwl_timer_wake_at(server, &record_view.timer, "record", wake);
}

/*
 * Takes the collected recorder: a DONE already in the socket still counts;
 * without one the recording stopped.  Returns 1 when the child was the
 * recorder.
 */
int
kwl_record_child_ended(
	struct kwl_server *server,
	long child,
	int status)
{
	int probed;

	/* The probe's answer. */
	probed = record_probe_collect(server, (pid_t)child, status);
	if (probed)
		return 1;

	/* A recorder ended after its recording did. */
	if (record_view.last_child != 0 && (pid_t)child == record_view.last_child) {
		record_view.last_child = 0;
		return 1;
	}

	/* Only the running recorder's end is taken here. */
	if (record_view.state == RECORD_STATE_OFF ||
	    record_view.child == 0 ||
	    (pid_t)child != record_view.child)
		return 0;

	/* Its last words first. */
	printf("KWL RECORD child ended status=%d\n", status);
	record_view.child = 0;
	record_read(server);
	if (record_view.state != RECORD_STATE_OFF && record_view.state != RECORD_STATE_CLOSING)
		record_gone(server);

	/* Succeeded: it was the recorder. */
	return 1;
}

/*
 * Lets go of the GPU the recording used after the device was lost (the frames
 * are done): the recording stops.
 */
void
kwl_record_gpu_gone(
	struct kwl_server *server)
{
	/* The answer of the lost device is asked again. */
	if (!record_probe.running) {
		record_probe.answer = -1;
		record_probe.expired = 0;
	}

	/* Without a recording there is nothing to let go; a waiting start holds nothing either. */
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_WAITING)
		return;

	/* The pictures wait for the lane, then go. */
	record_pictures_drop(server);
	record_slots_drop();
	if (record_view.state == RECORD_STATE_CLOSING) {
		record_view.state = RECORD_STATE_OFF;
		return;
	}

	/* A recording not yet stopping is stopped for the lost device. */
	if (record_view.state != RECORD_STATE_STOPPING) {
		kwl_record_stop(server, KWL_RECORD_GPU);
	} else if (record_view.failure != NULL && record_view.end == KWL_RECORD_BY_USER) {
		/* The compositor's own failure before this came of the lost device. */
		record_view.end = KWL_RECORD_GPU;
		record_view.failure = NULL;
	}

	/* The STOP goes now when it was waiting for pictures. */
	if (record_view.stop_pending)
		record_queue_stop(server);

	/* Sends what the socket takes. */
	record_flush(server);
}

/*
 * Ends the recording because the output goes or changes.
 */
void
kwl_record_output_changed(
	struct kwl_server *server)
{
	/* The panel's place is gone with the display's arrangement. */
	kwl_record_panel_dismiss(server, "output");

	/* A waiting start takes the output as it is once it is open. */
	if (record_view.state == RECORD_STATE_WAITING)
		return;

	/* A change of the output ends the recording. */
	kwl_record_stop(server, KWL_RECORD_DISPLAY);
}

/*
 * The session's end: the STOP, the socket closed and the GPU's objects let
 * go; the recorder writes its file on its own and is not waited for.
 */
void
kwl_record_finish(
	struct kwl_server *server)
{
	/* Without a recording there is nothing to end; a waiting start is only given up. */
	if (record_view.state == RECORD_STATE_OFF)
		return;

	/* A start still waiting has only its timer. */
	if (record_view.state == RECORD_STATE_WAITING) {
		record_wait_end(server);
		return;
	}

	/* The pictures wait for the lane, then go; the STOP is the last word. */
	record_pictures_drop(server);
	record_slots_drop();
	if (record_view.state == RECORD_STATE_CLOSING) {
		record_view.state = RECORD_STATE_OFF;
		return;
	}

	/* A recording not yet stopping is stopped. */
	if (record_view.state != RECORD_STATE_STOPPING)
		record_stop_now(server, "session end");

	/* The STOP goes now when it was waiting for pictures. */
	if (record_view.stop_pending)
		record_queue_stop(server);

	/* Sends what the socket takes before the session ends. */
	record_flush(server);
	if (record_view.state != RECORD_STATE_OFF)
		record_end(server);
}

/* Hears the probe's start: its ID, or that it did not start. */
static void
record_probe_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	unsigned generation;
	unsigned index;

	/* One given up meanwhile is ended now and collected. */
	generation = (unsigned)(uintptr_t)context;
	if (generation != record_probe.generation || !record_probe.running) {
		if (error == 0) {
			record_probe.killed = pid;
			(void)kill(pid, SIGKILL);
		}

		/* The answer of a probe given up is not used. */
		return;
	}

	/* A probe that did not start answers nothing. */
	if (error != 0) {
		printf("KWL RECORD probe spawn errno=%d\n", error);
		record_probe.running = 0;
		record_probe.expired = 1;
		kwl_timer_wake_at(server, &record_probe.timer, "record-probe", UINT64_MAX);
		server->dirty = 1;
		return;
	}

	/* Succeeded: its ID, which may have been collected already. */
	record_probe.child = pid;
	for (index = 0U; index < RECORD_PROBE_STRAYS; index++) {
		if (record_probe.strays[index] == pid) {
			record_probe_answered(server, record_probe.stray_status[index]);
			return;
		}
	}
}

/* Keeps the answer of a probe that ended: 0 for a machine that can record. */
static void
record_probe_answered(
	struct kwl_server *server,
	int status)
{
	int exited;
	int code;

	/* No, until the status says otherwise. */
	record_probe.answer = 0;

	/* The status the recorder exited with, -1 when it did not exit. */
	code = -1;
	exited = WIFEXITED(status);
	if (exited)
		code = WEXITSTATUS(status);

	/* The recorder says it can record by exiting with 0. */
	if (code == 0)
		record_probe.answer = 1;

	/* The probe is over. */
	record_probe.running = 0;
	record_probe.child = 0;
	kwl_timer_wake_at(server, &record_probe.timer, "record-probe", UINT64_MAX);
	printf("KWL RECORD probe answer=%d status=%d\n", record_probe.answer, status);
	server->dirty = 1;
}

/* Kills a probe that did not answer in time; the next panel asks again. */
static void
record_probe_tick(
	struct kwl_server *server,
	uint64_t now)
{
	if (!record_probe.running)
		return;

	/* Still within its time: the loop comes back at the limit. */
	if (now < record_probe.deadline_ms) {
		kwl_timer_wake_at(server, &record_probe.timer, "record-probe", record_probe.deadline_ms);
		return;
	}

	/* Its time is over. */
	printf("KWL RECORD probe timeout\n");
	if (record_probe.child != 0) {
		record_probe.killed = record_probe.child;
		(void)kill(record_probe.child, SIGKILL);
		record_probe.child = 0;
	}

	/* A start still under way is not the probe's any more. */
	record_probe.generation++;
	record_probe.running = 0;
	record_probe.expired = 1;
	kwl_timer_wake_at(server, &record_probe.timer, "record-probe", UINT64_MAX);
	server->dirty = 1;
}

/* Takes a collected child when it is the probe's: 1 then, else 0. */
static int
record_probe_collect(
	struct kwl_server *server,
	pid_t child,
	int status)
{
	/* A probe killed for its time. */
	if (record_probe.killed != 0 && child == record_probe.killed) {
		record_probe.killed = 0;
		return 1;
	}

	/* The running one, once its ID is known. */
	if (record_probe.running &&
	    record_probe.child != 0 &&
	    child == record_probe.child) {
		record_probe_answered(server, status);
		return 1;
	}

	/* One collected before the ID is known may be it: kept, and left for the others to claim. */
	if (record_probe.running && record_probe.child == 0) {
		record_probe.strays[record_probe.stray_next] = child;
		record_probe.stray_status[record_probe.stray_next] = status;
		record_probe.stray_next = (record_probe.stray_next + 1U) % RECORD_PROBE_STRAYS;
	}

	/* Succeeded: not the probe's child. */
	return 0;
}

/*
 * Starts a recording unless the display or the device cannot be recorded; with
 * a game shown straight on the display, or a change of the display on the way,
 * the start waits for the output.
 */
static void
record_start(
	struct kwl_server *server,
	const char *why)
{
	struct kwl_compose *compose;
	int ready;
	int coming;
	int error;

	/* A desktop that is drawn and whose frames can be copied, its output open or on its way. */
	compose = server->compose;
	ready = 0;
	coming = 0;
	if (compose != NULL && compose->readback) {
		ready = record_output_ready(server);
		coming = record_output_coming(server);
	}

	/* Neither now nor soon. */
	if (!ready && !coming) {
		record_tell(server, kl_tr("Recording not started"), kl_tr("This display cannot be captured."));
		return;
	}

	/* A system without the recorder. */
	error = access(RECORD_PROGRAM, X_OK);
	if (error != 0) {
		record_tell(server, kl_tr("Recording not started"), kl_tr("Screen recording is not available on this device yet."));
		return;
	}

	/* The output as it is. */
	if (ready) {
		record_begin(server, why);
		return;
	}

	/* Waits: the frames are composed again, and the output opens. */
	record_view.state = RECORD_STATE_WAITING;
	record_view.deadline_ms = kwl_milliseconds() + RECORD_WAIT_MS;
	printf("KWL RECORD waiting why=%s\n", why);
	kwl_timer_wake_at(server, &record_view.timer, "record", record_view.deadline_ms);
	server->dirty = 1;
	kwl_soon(server);
}

/* Tells whether a chosen rectangle lies inside the desktop's picture, with sides to record. */
static int
record_area_fits(
	const struct kwl_compose *compose,
	const VkRect2D *area)
{
	/* A place before the picture, or nothing to take. */
	if (area->offset.x < 0 ||
	    area->offset.y < 0 ||
	    area->extent.width < 2U ||
	    area->extent.height < 2U)
		return 0;

	/* The far sides inside the picture. */
	if ((uint32_t)area->offset.x + area->extent.width > compose->target_width)
		return 0;

	/* The bottom side. */
	if ((uint32_t)area->offset.y + area->extent.height > compose->target_height)
		return 0;

	/* Succeeded: it can be taken. */
	return 1;
}

/* Starts the recorder for the output as it is now, and sends it the START. */
static void
record_begin(
	struct kwl_server *server,
	const char *why)
{
	struct kwl_compose *compose;
	struct kl_backend_audio_state audio;
	union record_sent start;
	int pair[2];
	int error;
	int flags;
	int inside;
	struct kwl_object *window;
	VkExtent2D extent;

	/* An area chosen on a display of another size than now cannot be taken. */
	compose = server->compose;
	if (record_view.choice.range == KWL_RECORD_AREA) {
		inside = record_area_fits(compose, &record_view.choice.area);
		if (!inside) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("This display cannot be captured."));
			return;
		}
	}

	/* A window's picture is made at its size now; one gone or too small records nothing. */
	memset(&extent, 0, sizeof(extent));
	if (record_view.choice.range == KWL_RECORD_WINDOW) {
		window = kwl_record_window_shown();
		if (window == NULL) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("The window was closed."));
			return;
		}

		/* Makes the picture and reads its size. */
		error = kwl_record_window_open(server, window);
		if (error == 0)
			error = kwl_record_window_ready(server, window, &extent);

		/* A window that cannot be recorded is not kept. */
		if (error != 0)
			kwl_record_window_keep(NULL);

		/* Too small. */
		if (error == ERANGE) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("This window is too small to record."));
			return;
		}

		/* Too large. */
		if (error == E2BIG) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("This window is too large to record."));
			return;
		}

		/* Any other failure. */
		if (error != 0) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("This display cannot be captured."));
			return;
		}
	}

	/* The compositor keeps one end of a pair, without waiting; the recorder gets the other. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	if (error != 0) {
		printf("KWL RECORD socketpair errno=%d\n", errno);
		record_tell(server, kl_tr("Recording not started"), strerror(errno));
		kwl_record_window_keep(NULL);
		kwl_record_window_close(server);
		return;
	}

	/* Neither end is handed to another program, and the compositor's end never waits. */
	(void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(pair[1], F_SETFD, FD_CLOEXEC);
	flags = fcntl(pair[0], F_GETFL);
	(void)fcntl(pair[0], F_SETFL, flags | O_NONBLOCK);

	/* A new recording's state. */
	record_view.generation++;
	record_view.state = RECORD_STATE_COUNTING;
	record_view.count_ms = kwl_milliseconds();
	record_view.ready = 0;
	record_view.quiet = 0;
	record_view.shown = RECORD_COUNT_FROM;
	server->dirty = 1;
	record_view.socket = pair[0];
	record_view.child = 0;
	record_view.queued = 0U;
	record_view.first = 0U;
	record_view.offset = 0U;
	record_view.slot_count = 0U;
	record_view.width = compose->target_width;
	record_view.height = compose->target_height;
	record_view.rotation = compose->rotation;
	record_view.source.offset.x = 0;
	record_view.source.offset.y = 0;
	record_view.source.extent.width = compose->target_width;
	record_view.source.extent.height = compose->target_height;
	if (record_view.choice.range == KWL_RECORD_AREA)
		record_view.source = record_view.choice.area;

	/* The area chosen is what is taken of the desktop. */
	if (record_view.choice.range == KWL_RECORD_WINDOW)
		record_view.source.extent = extent;

	/* Or the window's own size. */
	record_view.deadline_ms = kwl_milliseconds() + RECORD_READY_MS;
	record_view.stop_pending = 0;
	record_view.gone = 0;
	record_view.done = 0;
	record_view.done_error = 0;
	record_view.done_path[0] = '\0';
	record_view.failure = NULL;
	record_view.owed = 0;
	record_view.drawn_ns = 0;
	record_view.sent_ns = 0;
	record_view.sent_ms = 0U;
	record_view.resend_ms = 0U;
	record_view.owed_ms = 0U;
	record_view.flush_ms = 0U;
	record_view.stuck = 0;
	record_view.first_ms = 0U;
	record_view.stopped_ms = 0U;
	record_view.sounding = 0;
	record_view.done_flags = 0U;
	record_view.done_us = 0;
	record_view.end = KWL_RECORD_BY_USER;
	record_view.disk_told = 0;
	record_view.taken = 0U;
	record_view.missed = 0U;
	record_view.missed_ms = 0U;
	record_view.second_ms = 0U;
	record_view.bad_seconds = 0U;
	record_view.slow_told = 0;
	record_reader_start(&record_view.reader);

	/* What is asked: the desktop's picture, its chosen rectangle's or a window's, on this device. */
	memset(&start, 0, sizeof(start));
	record_header_set(&start.header, RECORD_START, sizeof(start.start));
	start.start.width = record_view.source.extent.width;
	start.start.height = record_view.source.extent.height;
	start.start.longest = RECORD_LONGEST;
	if (record_view.choice.full)
		start.start.longest = 0U;

	/* The recorder keeps to this many pictures a second. */
	start.start.rate = RECORD_RATE;

	/* The sound chosen, as long as there is a sound service to give it. */
	kwl_volume_audio_state(&audio);
	if (audio.reachable && record_view.choice.sound)
		start.start.flags |= RECORD_SYSTEM_SOUND;

	/* The microphone, when chosen. */
	if (audio.reachable && record_view.choice.microphone)
		start.start.flags |= RECORD_MICROPHONE;

	/* The recorder's own recording of the sound is not one the bar's mark tells of. */
	if ((start.start.flags & RECORD_SYSTEM_SOUND) != 0U)
		record_view.sounding = 1;

	/* The device the pictures are made on. */
	record_uuids(compose, &start.start);
	(void)record_queue_message(&start, sizeof(start.start));

	/* The program on the other end (the start closes that end here). */
	error = kwl_spawn_lent(server, RECORD_PROGRAM, NULL, RECORD_SOCKET_VARIABLE, pair[1], record_started, (void *)(uintptr_t)record_view.generation);
	if (error != 0) {
		printf("KWL RECORD spawn errno=%d\n", error);
		record_tell(server, kl_tr("Recording not started"), strerror(error));
		record_view.sounding = 0;
		record_end(server);
		return;
	}

	/* Logs what was started. */
	printf("KWL RECORD start why=%s width=%u height=%u\n", why, record_view.width, record_view.height);
	if (record_view.choice.range == KWL_RECORD_AREA)

		/* The rectangle of an area. */
		printf("KWL RECORD area x=%d y=%d width=%u height=%u\n", record_view.source.offset.x, record_view.source.offset.y,
		    record_view.source.extent.width, record_view.source.extent.height);
	if (record_view.choice.range == KWL_RECORD_WINDOW)
		printf("KWL RECORD window width=%u height=%u\n", record_view.source.extent.width, record_view.source.extent.height);
}

/* Looks whether the output a waiting start needs is open; gives up after a while. */
static void
record_wait_tick(
	struct kwl_server *server,
	uint64_t now)
{
	int ready;

	/* Open: the start goes on, as long as its frames can be copied. */
	ready = record_output_ready(server);
	if (ready) {
		record_wait_end(server);
		if (!server->compose->readback) {
			record_tell(server, kl_tr("Recording not started"), kl_tr("This display cannot be captured."));
			return;
		}

		/* Starts it on the output that opened. */
		record_begin(server, "output");
		return;
	}

	/* Not open in time. */
	if (now >= record_view.deadline_ms) {
		record_wait_end(server);
		record_tell(server, kl_tr("Recording not started"), kl_tr("This display cannot be captured."));
		return;
	}

	/* Looks again at the end of the wait. */
	kwl_timer_wake_at(server, &record_view.timer, "record", record_view.deadline_ms);
}

/* Ends a waiting start: OFF, its timer gone. */
static void
record_wait_end(
	struct kwl_server *server)
{
	record_view.state = RECORD_STATE_OFF;
	kwl_timer_wake_at(server, &record_view.timer, "record", UINT64_MAX);
}

/* Draws the next number when its second came, and starts taking pictures once READY came and the count is over. */
static void
record_count_tick(
	struct kwl_server *server,
	uint64_t now)
{
	unsigned count;

	/* Only while counting. */
	if (record_view.state != RECORD_STATE_COUNTING)
		return;

	/* A new number is drawn. */
	count = kwl_record_count();
	if (count != record_view.shown) {
		record_view.shown = count;
		server->dirty = 1;
	}

	/* The count over and the recorder ready. */
	if (record_view.ready && now >= record_view.count_ms + RECORD_COUNT_MS)
		record_go_on(server);
}

/* Gives when the loop is to come back while counting: the next second, or the end of the wait for READY. */
static uint64_t
record_count_wake(
	uint64_t now)
{
	uint64_t step;
	uint64_t wake;

	/* The next second of the count. */
	wake = UINT64_MAX;
	step = (now - record_view.count_ms) / 1000ULL + 1ULL;
	if (step <= RECORD_COUNT_FROM)
		wake = record_view.count_ms + step * 1000ULL;

	/* READY is not waited for for ever. */
	if (!record_view.ready && record_view.deadline_ms < wake)
		wake = record_view.deadline_ms;

	/* Succeeded: when to come back. */
	return wake;
}

/* Takes pictures from now on: the next frame, drawn whole and without the count, is the first. */
static void
record_go_on(
	struct kwl_server *server)
{
	printf("KWL RECORD on\n");
	record_view.state = RECORD_STATE_ON;
	record_view.window_mark = 0U;
	record_view.owed = 1;
	record_view.owed_ns = record_now_ns();
	server->dirty = 1;
}

/* Tells whether the desktop's output can be recorded now: open, and neither a game shown straight nor a change on the way. */
static int
record_output_ready(
	const struct kwl_server *server)
{
	const struct kwl_compose *compose;

	/* The output of the compositor's drawing. */
	compose = server->compose;
	if (compose == NULL ||
	    !compose->output_open ||
	    compose->display_busy)
		return 0;
	if (server->scanout != NULL || server->scanout_entering != NULL)
		return 0;

	/* Succeeded: ready. */
	return 1;
}

/* Tells whether an output that is not ready is coming: a game shown straight (or being), or a change of the display. */
static int
record_output_coming(
	const struct kwl_server *server)
{
	if (server->scanout != NULL || server->scanout_entering != NULL)
		return 1;

	/* No change of the display is on the way. */
	if (server->compose == NULL || !server->compose->display_busy)
		return 0;

	/* Succeeded: one is. */
	return 1;
}

/* Hears the recorder's start: its ID, an end asked meanwhile, or that it did not start. */
static void
record_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	unsigned generation;

	/* A recording given up before the program was there is ended now. */
	generation = (unsigned)(uintptr_t)context;
	if (error == 0 &&
	    record_view.kill_wanted &&
	    generation == record_view.kill_generation) {
		record_view.kill_wanted = 0;
		record_view.last_child = pid;
		(void)kill(pid, SIGKILL);
		return;
	}

	/* Nothing of a recording that ended or was followed by another. */
	if (record_view.state == RECORD_STATE_OFF ||
	    record_view.state == RECORD_STATE_WAITING ||
	    generation != record_view.generation)
		return;

	/* Succeeded: its ID. */
	if (error == 0) {
		record_view.child = pid;
		return;
	}

	/* The program did not start. */
	printf("KWL RECORD spawn errno=%d\n", error);
	record_view.failure = kl_tr("Screen recording is not available on this device yet.");
	record_view.sounding = 0;
	record_gone(server);
}

/* Writes the compositor's device's and driver's identities into the START (all zero where the device gives none). */
static void
record_uuids(
	struct kwl_compose *compose,
	struct record_start *start)
{
	PFN_vkGetPhysicalDeviceProperties2 get;
	VkPhysicalDeviceIDProperties identity;
	VkPhysicalDeviceProperties2 properties;

	/* The extension's entry point the instance enabled. */
	get = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(compose->instance, "vkGetPhysicalDeviceProperties2KHR");
	if (get == NULL)
		return;

	/* Asks the device for both identities. */
	memset(&identity, 0, sizeof(identity));
	identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &identity;
	get(compose->physical, &properties);
	memcpy(start->device_uuid, identity.deviceUUID, sizeof(start->device_uuid));
	memcpy(start->driver_uuid, identity.driverUUID, sizeof(start->driver_uuid));
}

/*
 * Tells whether this frame's picture is to be taken: a running recording of
 * the desktop as it started, not standing still and not too soon after the
 * one before.  One put off is owed.  *now is when it was asked.
 */
static int
record_due(
	struct kwl_server *server,
	int64_t *now)
{
	int held;
	int same;

	/* Without a running recording the frame is as ever. */
	if (record_view.state != RECORD_STATE_ON)
		return 0;

	/* A desktop of another size or angle ends the recording. */
	same = record_output_same(server);
	if (!same) {
		kwl_record_stop(server, KWL_RECORD_DISPLAY);
		return 0;
	}

	/* A picture that stands still takes no new one; the change is owed for after it. */
	*now = record_now_ns();
	held = kwl_record_holds(server);
	if (held) {
		record_view.owed = 1;
		record_view.owed_ns = *now;
		return 0;
	}

	/* Too soon after the picture before: owed until the interval passed. */
	if (record_view.drawn_ns != 0 && *now - record_view.drawn_ns < RECORD_INTERVAL_NS) {
		record_view.owed = 1;
		record_view.owed_ns = record_view.drawn_ns + RECORD_INTERVAL_NS;
		return 0;
	}

	/* Succeeded: it is taken. */
	return 1;
}

/* Records the copy of a picture into a free grab and returns 1, or owes it until one is free and returns 0. */
static int
record_take(
	struct kwl_server *server,
	struct kwl_list *command,
	VkImage source,
	VkImageLayout layout,
	int64_t now)
{
	struct kwl_compose *compose;
	unsigned grab;

	/* The copy, or owed until a grab is free. */
	compose = server->compose;
	grab = kwl_record_pictures_draw(record_view.pictures, command, source, layout, &record_view.source);
	if (grab == 0U) {
		record_view.owed = 1;
		record_view.owed_ns = now;
		record_missed();
		return 0;
	}

	/* The file's time starts at its first picture. */
	if (record_view.first_ms == 0U)
		record_view.first_ms = kwl_milliseconds();

	/* A picture of this second was taken. */
	record_view.taken++;
	record_view.missed_ms = 0U;

	/* Succeeded: this frame's picture is taken. */
	compose->recorded = grab;
	record_view.drawn_ns = now;
	record_view.owed = 0;

	/* A stop asked waited for this change: it goes now. */
	if (record_view.flush_ms != 0U)
		record_stop_now(server, "key");

	/* Succeeded: taken. */
	return 1;
}

/* Tells whether the desktop is still the one the recording started on: open, of the same size and angle. */
static int
record_output_same(
	const struct kwl_server *server)
{
	const struct kwl_compose *compose;

	/* The output of the compositor's drawing. */
	compose = server->compose;
	if (compose == NULL || !compose->output_open)
		return 0;

	/* Another size. */
	if (compose->target_width != record_view.width || compose->target_height != record_view.height)
		return 0;

	/* Another angle. */
	if (compose->rotation != record_view.rotation)
		return 0;

	/* Succeeded: the same desktop. */
	return 1;
}

/*
 * The person's stop: a change still owed is taken first, for half a second at
 * most; a press while it is waited for is ignored.
 */
static void
record_stop_asked(
	struct kwl_server *server,
	const char *why)
{
	int held;

	/* The stop already asked. */
	if (record_view.flush_ms != 0U)
		return;

	/* Nothing owed, no picture yet, or one that stands still: at once. */
	held = kwl_record_holds(server);
	if (!record_view.owed ||
	    record_view.drawn_ns == 0 ||
	    held) {
		record_stop_now(server, why);
		return;
	}

	/* The next picture taken stops the recording (kwl_record_draw). */
	record_view.flush_ms = kwl_milliseconds() + RECORD_FLUSH_MS;
	printf("KWL RECORD stop-asked why=%s\n", why);
	kwl_soon(server);
}

/*
 * Goes to STOPPING: the STOP is sent once the pictures on their way arrived,
 * and DONE is waited for.
 */
static void
record_stop_now(
	struct kwl_server *server,
	const char *why)
{
	printf("KWL RECORD stop why=%s\n", why);
	server->dirty = 1;
	record_view.state = RECORD_STATE_STOPPING;
	record_view.stopped_ms = kwl_milliseconds();
	record_view.stop_pending = 1;
	record_view.owed = 0;
	record_view.deadline_ms = kwl_milliseconds() + RECORD_DONE_MS;
	if (record_view.flush_ms == 0U)
		record_view.flush_ms = kwl_milliseconds() + RECORD_FLUSH_MS;

	/* The loop's next pass sends it, or this one's end. */
	kwl_soon(server);
}

/* Puts one message at the end of the queue: 0, or ENOBUFS with no room (the recorder is stuck). */
static int
record_queue_message(
	const union record_sent *message,
	size_t size)
{
	unsigned at;

	/* No room. */
	if (record_view.queued >= RECORD_QUEUE)
		return ENOBUFS;

	/* The message joins the end. */
	at = (record_view.first + record_view.queued) % RECORD_QUEUE;
	memcpy(&record_view.queue[at], message, size);
	record_view.queued++;
	return 0;
}

/* Queues the STOP, at this time. */
static void
record_queue_stop(
	struct kwl_server *server)
{
	union record_sent stop;
	int error;

	/* The STOP goes once. */
	record_view.stop_pending = 0;
	memset(&stop, 0, sizeof(stop));
	record_header_set(&stop.header, RECORD_STOP, sizeof(stop.stop));
	stop.stop.time_ns = record_now_ns();
	error = record_queue_message(&stop, sizeof(stop.stop));
	if (error != 0)
		record_broken(server, "queue");
}

/* Sends what the socket takes of the queue now. */
static void
record_flush(
	struct kwl_server *server)
{
	const union record_sent *message;
	int error;

	/* The first message of the queue, then the next, until the socket is full. */
	while (record_view.state != RECORD_STATE_OFF && record_view.queued != 0U) {
		message = &record_view.queue[record_view.first];
		error = record_send(record_view.socket, message, &record_view.offset, -1);
		if (error == EAGAIN)
			return;

		/* A recorder gone is heard of by the socket's end. */
		if (error == EPIPE || error == ECONNRESET) {
			record_view.queued = 0U;
			record_view.offset = 0U;
			return;
		}

		/* Any other failure ends the recording. */
		if (error != 0) {
			printf("KWL RECORD send errno=%d\n", error);
			record_broken(server, "send");
			return;
		}

		/* The message went whole: the next one. */
		record_view.offset = 0U;
		record_view.first = (record_view.first + 1U) % RECORD_QUEUE;
		record_view.queued--;
	}
}

/* Reads and applies the recorder's messages; its socket's end ends the recording. */
static void
record_read(
	struct kwl_server *server)
{
	union record_message message;
	unsigned generation;
	int descriptor;
	int filled;
	int taken;

	/* A recording that is over has no socket to hear. */
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
		return;

	/* Each fill, then each whole message it held. */
	generation = record_view.generation;
	for (;;) {
		filled = record_reader_fill(&record_view.reader, record_view.socket);
		for (;;) {
			taken = record_reader_next(&record_view.reader, 0, &message, &descriptor);
			if (taken <= 0)
				break;

			/* Applies it. */
			record_message_take(server, &message, descriptor);
			if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
				return;

			/* A message that ended the recording and began none is the last one read. */
			if (record_view.generation != generation)
				return;
		}

		/* A recorder that breaks the protocol is ended. */
		if (taken < 0) {
			record_protocol_broken(server, "protocol");
			return;
		}

		/* Nothing more waits. */
		if (filled <= 0)
			break;
	}

	/* The end of its socket: it is gone (or going). */
	if (filled < 0)
		record_gone(server);
}

/* Applies one message of the recorder's. */
static void
record_message_take(
	struct kwl_server *server,
	const union record_message *message,
	int descriptor)
{
	int error;

	/* Each type of the recorder's messages. */
	switch (message->header.type) {
	case RECORD_SLOT:
		/* A slot waits for READY, which gives the pictures' size. */
		if (record_view.state == RECORD_STATE_COUNTING &&
		    !record_view.ready &&
		    record_view.slot_count < RECORD_SLOTS_MAX &&
		    descriptor >= 0) {
			record_view.slots[record_view.slot_count] = message->slot;
			record_view.descriptors[record_view.slot_count] = descriptor;
			record_view.slot_count++;
			return;
		}

		/* A slot of a recording already stopping is not taken. */
		if (descriptor >= 0)
			(void)close(descriptor);

		/* A slot that came in another state breaks the protocol. */
		if (record_view.state != RECORD_STATE_STOPPING)
			record_protocol_broken(server, "slot");

		/* The slot was not taken. */
		return;
	case RECORD_READY:
		if (record_view.state == RECORD_STATE_COUNTING && !record_view.ready)
			record_ready_take(server, &message->ready);

		/* READY is done with. */
		return;
	case RECORD_FREE:
		/* A slot comes back; once the pictures are gone nothing does. */
		if (record_view.pictures == NULL)
			return;

		/* Gives the slot back to the pictures. */
		error = kwl_record_pictures_release(record_view.pictures, message->free.index);
		if (error != 0)
			record_protocol_broken(server, "free");

		/* The slot is free. */
		return;
	case RECORD_STATUS:
		record_disk_take(server, message->status.disk_free);
		return;
	case RECORD_DONE:
		record_done_take(server, message);
		return;
	default:
		return;
	}
}

/* Opens the pictures at READY's size with the slots received; pictures are taken once the count is over too. */
static void
record_ready_take(
	struct kwl_server *server,
	const struct record_ready *ready)
{
	struct kwl_compose *compose;
	struct kwl_record_device device;
	struct kwl_nv12_size size;
	uint64_t now;
	unsigned index;
	int error;

	/* Even visible sides inside what is taken, coded sides multiples of 16 holding them, and every slot sent. */
	compose = server->compose;
	if (compose == NULL ||
	    ready->slots == 0U ||
	    ready->slots != record_view.slot_count ||
	    ready->width < 2U ||
	    ready->height < 2U ||
	    (ready->width % 2U) != 0U ||
	    (ready->height % 2U) != 0U ||
	    ready->width > record_view.source.extent.width ||
	    ready->height > record_view.source.extent.height ||
	    (ready->coded_width % 16U) != 0U ||
	    (ready->coded_height % 16U) != 0U ||
	    ready->coded_width < ready->width ||
	    ready->coded_height < ready->height ||
	    ready->coded_width - ready->width >= 16U ||
	    ready->coded_height - ready->height >= 16U) {
		record_protocol_broken(server, "ready");
		return;
	}

	/* The pictures on the compositor's device, its queue under its lock. */
	memset(&device, 0, sizeof(device));
	device.physical = compose->physical;
	device.device = compose->device;
	device.queue = compose->queue;
	device.family = compose->family;
	device.queue_lock = &compose->queue_lock;
	size.width = ready->width;
	size.height = ready->height;
	size.coded_width = ready->coded_width;
	size.coded_height = ready->coded_height;
	error = kwl_record_pictures_open(&device, &size, compose->format, server->wake[1], &record_view.pictures);

	/* The slots' memory; the descriptors are done with either way. */
	for (index = 0U; index < record_view.slot_count && error == 0; index++)
		error = kwl_record_pictures_slot(record_view.pictures, &record_view.slots[index], record_view.descriptors[index]);

	/* The descriptors are done with either way. */
	record_slots_drop();
	if (error != 0) {
		printf("KWL RECORD pictures errno=%d\n", error);
		record_stop_now(server, "pictures");
		record_view.failure = kl_tr("The recording stopped.");
		if (error == ENOTSUP)
			record_view.failure = kl_tr("This display cannot be captured.");

		/* Without the pictures the recording stops. */
		return;
	}

	/* Succeeded: the recorder is ready; a count already over starts the pictures now. */
	printf("KWL RECORD ready width=%u height=%u hardware=%u slots=%u\n", ready->width, ready->height, ready->hardware, ready->slots);
	record_view.ready = 1;
	now = kwl_milliseconds();
	record_count_tick(server, now);
}

/* Keeps what DONE said; the recorder's end then finishes the recording. */
static void
record_done_take(
	struct kwl_server *server,
	const union record_message *message)
{
	size_t length;

	/* The path follows the message and ends with its NUL inside it. */
	length = message->header.size - sizeof(message->done);
	if (length == 0U || message->bytes[message->header.size - 1U] != '\0') {
		record_protocol_broken(server, "done");
		return;
	}

	/* Keeps what DONE said. */
	(void)snprintf(record_view.done_path, sizeof(record_view.done_path), "%s", (const char *)&message->bytes[sizeof(message->done)]);
	record_view.done = 1;
	record_view.done_error = message->done.error;
	record_view.done_flags = message->done.flags;
	record_view.done_us = message->done.duration_us;
	record_sound_ended();
	printf("KWL RECORD done error=%d bytes=%llu duration_us=%lld\n", message->done.error,
	    (unsigned long long)message->done.bytes, (long long)message->done.duration_us);

	/* A recorder that ended on its own: the pictures stop; its socket's end comes next. */
	if (record_view.state != RECORD_STATE_STOPPING) {
		record_stop_now(server, "recorder");
		record_view.stop_pending = 0;
	}
}

/* Queues the PICTURE of a slot the lane filled, its time after the one before. */
static void
record_picture_send(
	void *context,
	uint32_t slot,
	int64_t time_ns)
{
	union record_sent picture;
	int error;

	/* The recorder takes only a later time than before. */
	(void)context;
	if (time_ns <= record_view.sent_ns)
		time_ns = record_view.sent_ns + 1000;

	/* Keeps the time, and when it is to be sent again. */
	record_view.sent_ns = time_ns;
	record_view.sent_ms = kwl_milliseconds();
	record_view.resend_ms = record_view.sent_ms + RECORD_RESEND_MS;

	/* After the STOP went the recorder takes no more, nor after it ended. */
	if (record_view.state == RECORD_STATE_CLOSING ||
	    (record_view.state == RECORD_STATE_STOPPING &&
	     !record_view.stop_pending))
		return;
	memset(&picture, 0, sizeof(picture));
	record_header_set(&picture.header, RECORD_PICTURE, sizeof(picture.picture));
	picture.picture.slot = slot;
	picture.picture.time_ns = time_ns;
	error = record_queue_message(&picture, sizeof(picture.picture));
	if (error != 0)
		record_view.stuck = 1;
}

/* Takes what the lane finished; a failed conversion ends the recording. */
static void
record_lane_take(
	struct kwl_server *server)
{
	int error;

	/* No pictures, nothing to take. */
	if (record_view.pictures == NULL)
		return;

	/* Sends the pictures the lane finished. */
	kwl_record_pictures_take(record_view.pictures, record_picture_send, NULL);
	if (record_view.stuck && record_view.state != RECORD_STATE_CLOSING) {
		record_broken(server, "queue");
		return;
	}

	/* Pictures are of no use outside ON. */
	if (record_view.state != RECORD_STATE_ON)
		return;

	/* A conversion that failed. */
	error = kwl_record_pictures_error(record_view.pictures);
	if (error != 0) {
		printf("KWL RECORD convert errno=%d\n", error);
		record_stop_now(server, "convert");
		record_view.failure = kl_tr("The recording stopped.");
	}
}

/*
 * Asks for a frame when a change is owed and may be taken, and sends the last
 * picture again when nothing was sent for a second.
 */
static void
record_pace(
	struct kwl_server *server,
	uint64_t now)
{
	int64_t now_ns;
	unsigned drawable;
	int held;
	int again;

	/* Only while pictures are taken. */
	if (record_view.state != RECORD_STATE_ON || record_view.pictures == NULL)
		return;

	/* What this second lost. */
	record_second(server, now);

	/* The owed change: a small damage draws a frame, which takes the whole picture. */
	record_view.owed_ms = 0U;
	now_ns = record_now_ns();
	drawable = kwl_record_pictures_drawable(record_view.pictures);
	held = kwl_record_holds(server);
	if (record_view.owed &&
	    !held &&
	    drawable) {
		if (now_ns >= record_view.owed_ns) {
			kwl_damage_rect(server, 0, 0, 1, 1);
		} else {
			record_view.owed_ms = now + (uint64_t)((record_view.owed_ns - now_ns) / 1000000LL) + 1U;
		}
	}

	/* The last picture again, so that the file's time goes on. */
	if (record_view.resend_ms == 0U || now < record_view.resend_ms)
		return;

	/* Sends the last picture again. */
	again = kwl_record_pictures_resend(record_view.pictures, now_ns);
	record_view.resend_ms = now + RECORD_RETRY_MS;
	if (again)
		record_view.resend_ms = now + RECORD_RESEND_MS;
}

/* The recorder's socket ended or it was collected: the recording is over, told by what DONE said, if it did. */
static void
record_gone(
	struct kwl_server *server)
{
	/* A recording already over was told. */
	if (record_view.state == RECORD_STATE_OFF || record_view.state == RECORD_STATE_CLOSING)
		return;

	/* Nothing more is heard of the recorder. */
	record_view.gone = 1;
	record_tell_end(server);
	record_end(server);
}

/* Ends a recording whose recorder cannot be relied on: it is killed, and the person told. */
static void
record_broken(
	struct kwl_server *server,
	const char *what)
{
	printf("KWL RECORD broken what=%s\n", what);
	record_view.stuck = 0;

	/* The child now, or once its ID comes. */
	if (record_view.child != 0) {
		record_view.last_child = record_view.child;
		(void)kill(record_view.child, SIGKILL);
		record_view.child = 0;
	} else {
		record_view.kill_wanted = 1;
		record_view.kill_generation = record_view.generation;
	}

	/* Ends the recording as one whose recorder is gone. */
	record_gone(server);
}

/* Ends a recording whose recorder broke the protocol: what its DONE said is not trusted either. */
static void
record_protocol_broken(
	struct kwl_server *server,
	const char *what)
{
	record_view.done = 0;
	record_broken(server, what);
}

/*
 * Lets go of everything of the recording: OFF, or CLOSING while a frame or
 * the lane still holds a grab of its pictures.
 */
static void
record_end(
	struct kwl_server *server)
{
	unsigned flying;

	/* The screen is drawn without the recording's parts. */
	server->dirty = 1;
	kwl_record_window_keep(NULL);
	record_slots_drop();
	record_reader_close(&record_view.reader);
	record_reader_start(&record_view.reader);
	if (record_view.socket >= 0)
		(void)close(record_view.socket);

	/* No socket is left. */
	record_view.socket = -1;
	record_view.queued = 0U;
	record_view.resend_ms = 0U;
	record_view.owed = 0;
	record_view.owed_ms = 0U;

	/* A child not yet collected is still ours to take. */
	if (record_view.child != 0)
		record_view.last_child = record_view.child;

	/* No child is waited for. */
	record_view.child = 0;
	record_sound_ended();
	kwl_timer_wake_at(server, &record_view.timer, "record", UINT64_MAX);

	/* The loop's next pass takes the mark off the bar. */
	kwl_soon(server);

	/* The pictures go now, or once the frames and the lane are done with them. */
	flying = 0U;
	if (record_view.pictures != NULL)
		flying = kwl_record_pictures_in_flight(record_view.pictures);

	/* A frame or the lane still holds a grab: the close waits. */
	if (flying != 0U) {
		record_view.state = RECORD_STATE_CLOSING;
		return;
	}

	/* Nothing holds them: they go now. */
	record_pictures_drop(server);
	record_view.state = RECORD_STATE_OFF;
}

/* A recording that is over: takes what the lane finished, and lets the pictures go once no grab is held. */
static void
record_close_tick(
	struct kwl_server *server)
{
	unsigned flying;

	/* The lane's finished pictures are taken first. */
	record_lane_take(server);
	if (record_view.state != RECORD_STATE_CLOSING || record_view.pictures == NULL)
		return;

	/* What the frames and the lane still hold. */
	flying = kwl_record_pictures_in_flight(record_view.pictures);
	if (flying != 0U)
		return;

	/* Succeeded: nothing of the recording is left. */
	record_pictures_drop(server);
	record_view.state = RECORD_STATE_OFF;
}

/* Destroys the pictures (no frame holds a grab; the lane's last job is waited for). */
static void
record_pictures_drop(
	struct kwl_server *server)
{
	/* The window's picture goes with them: no frame holds either. */
	kwl_record_window_close(server);
	if (record_view.pictures == NULL)
		return;

	/* Lets the grabs and the lane go. */
	kwl_record_pictures_close(record_view.pictures);
	record_view.pictures = NULL;
}

/* Closes the descriptors of the slots not taken. */
static void
record_slots_drop(void)
{
	unsigned index;

	/* Each descriptor is this process's to close. */
	for (index = 0U; index < record_view.slot_count; index++)
		(void)close(record_view.descriptors[index]);

	/* No slot is left. */
	record_view.slot_count = 0U;
}

/* Tells how the recording ended. */
static void
record_tell_end(
	struct kwl_server *server)
{
	const char *reason;

	/* Without a DONE nothing is known of the file. */
	if (!record_view.done) {
		reason = record_view.failure;
		if (reason == NULL)
			reason = kl_tr("The recording stopped.");

		/* Says why nothing was saved. */
		record_tell(server, kl_tr("Recording not saved"), reason);
		return;
	}

	/* A count the person gave up left no file, and needs no word. */
	if (record_view.quiet &&
	    record_view.done_error == ENODATA &&
	    record_view.done_path[0] == '\0')
		return;

	/* What the recorder said of it, in words. */
	record_tell_ended(server);
}

/*
 * Posts the notification of a recording the recorder said DONE of; a click
 * on one that kept a file under its name plays it.
 */
static void
record_tell_ended(
	struct kwl_server *server)
{
	struct record_ending ending;
	char command[RECORD_COMMAND];
	char shown[sizeof(record_view.done_path) + 2U];
	char body[RECORD_BODY];
	const char *title;
	const char *opens;
	const char *home;
	size_t home_length;
	const char *quote;
	uint32_t notice;
	int length;
	int below;
	int differs;

	/* The path as a person writes it, from the home directory. */
	home = getenv("HOME");
	home_length = 0U;
	if (home != NULL)
		home_length = strlen(home);

	/* The home directory is written as ~. */
	below = 0;
	if (home_length != 0U) {
		differs = strncmp(record_view.done_path, home, home_length);
		if (differs == 0 && record_view.done_path[home_length] == '/')
			below = 1;
	}

	/* A file under the home directory. */
	if (below)
		(void)snprintf(shown, sizeof(shown), "~%s", record_view.done_path + home_length);
	else
		(void)snprintf(shown, sizeof(shown), "%s", record_view.done_path);

	/* The words, of everything known of the end. */
	ending.end = record_view.end;
	ending.failure = record_view.failure;
	ending.ready = record_view.ready;
	ending.error = record_view.done_error;
	ending.flags = record_view.done_flags;
	ending.duration_us = record_view.done_us;
	ending.shown = shown;
	title = record_words(&ending, body, sizeof(body));

	/* A file without a name, or a path the shell's quotes cannot hold, or too long a one, has no click. */
	opens = command;
	length = snprintf(command, sizeof(command), "%s '%s'", RECORD_PLAYER, record_view.done_path);

	/* A quote in the path cannot stand between the shell's quotes. */
	quote = strchr(record_view.done_path, '\'');
	if (record_view.done_path[0] == '\0' ||
	    quote != NULL ||
	    length < 0 ||
	    (size_t)length >= sizeof(command))
		opens = NULL;
	notice = kwl_notify_system_post(server, title, body, 0U, opens);
	record_notice_keep(notice);
}

/*
 * Words the end of a recording the recorder said DONE of: gives the
 * notification's title and writes its body.  A file kept says where it is,
 * why the recording stopped and what of the sound it lacks; one cut short by
 * an error says why and how much was saved; one moved or removed while it was
 * written, or none kept, says so.
 */
static const char *
record_words(
	const struct record_ending *ending,
	char *body,
	size_t size)
{
	const char *cause;
	const char *reason;
	char length_text[32];
	char first[128];
	uint64_t seconds;
	size_t used;
	int cut;

	/* The words of the end's reason. */
	cause = record_end_words(ending->end);

	/* A file the person removed while it was written is not saved. */
	if ((ending->flags & RECORD_DONE_DELETED) != 0U) {
		(void)snprintf(body, size, "%s", kl_tr("The file was deleted while it was recorded."));
		return kl_tr("Recording not saved");
	}

	/* One moved while it was written is saved, but not where it could be opened from here. */
	if ((ending->flags & RECORD_DONE_MOVED) != 0U) {
		if (ending->error == 0) {
			(void)snprintf(body, size, "%s", kl_tr("The file was moved or renamed while it was recorded."));
			return kl_tr("Recording saved");
		}

		/* The error first, then that the file was moved. */
		reason = record_reason(ending->error);
		(void)snprintf(body, size, "%s\n%s", reason, kl_tr("The file was moved or renamed while it was recorded."));
		return kl_tr("The recording stopped");
	}

	/*
	 * No file kept: a start the disk had no room for, the compositor's own
	 * failure, why it stopped before a picture, or the recorder's error.
	 */
	if (ending->shown[0] == '\0') {
		if (!ending->ready && ending->error == ENOSPC) {
			reason = kl_tr("The disk is almost full.");
		} else if (ending->failure != NULL) {
			reason = ending->failure;
		} else if (ending->error == ENODATA && cause != NULL) {
			reason = cause;
		} else {
			reason = record_reason(ending->error);
		}

		/* Says why no file was kept. */
		(void)snprintf(body, size, "%s", reason);
		return kl_tr("Recording not saved");
	}

	/* A file cut short, by an error or by the compositor's own failure. */
	cut = 0;
	if (ending->error != 0 ||
	    (ending->failure != NULL &&
	     ending->end == KWL_RECORD_BY_USER))
		cut = 1;
	if (cut) {
		seconds = 0U;
		if (ending->duration_us > 0)
			seconds = (uint64_t)ending->duration_us / 1000000U;

		/* The length saved, as a person reads time. */
		kwl_record_time_text(seconds, length_text, sizeof(length_text));
		(void)kl_tr_format(first, sizeof(first), kl_tr("The first {1} was saved."), length_text, (const char *)NULL);
		reason = ending->shown;
		if (ending->error != 0)
			reason = record_reason(ending->error);

		/* The reason, then how much was saved. */
		(void)snprintf(body, size, "%s\n%s", reason, first);
		return kl_tr("The recording stopped");
	}

	/* Where it is, why it stopped, then what of the sound it lacks. */
	(void)snprintf(body, size, "%s", ending->shown);
	used = strlen(body);
	if (cause != NULL) {
		(void)snprintf(body + used, size - used, "\n%s", cause);
		used = strlen(body);
	}

	/* The device's sound is missing. */
	if ((ending->flags & RECORD_DONE_SYSTEM_PARTIAL) != 0U) {
		(void)snprintf(body + used, size - used, "\n%s", kl_tr("The sound of this device is missing or incomplete."));
		used = strlen(body);
	}

	/* So is the microphone's. */
	if ((ending->flags & RECORD_DONE_MICROPHONE_PARTIAL) != 0U)
		(void)snprintf(body + used, size - used, "\n%s", kl_tr("The microphone is missing or incomplete."));

	/* Succeeded: the whole recording was kept. */
	return kl_tr("Recording saved");
}

/* Words why a recording stopped (NULL: the person stopped it). */
static const char *
record_end_words(
	enum kwl_record_end end)
{
	switch (end) {
	case KWL_RECORD_LOCKED:
		return kl_tr("The screen was locked.");
	case KWL_RECORD_SLEEP:
		return kl_tr("The computer went to sleep.");
	case KWL_RECORD_DISPLAY:
		return kl_tr("The display changed.");
	case KWL_RECORD_GPU:
		return kl_tr("The graphics device was reset.");
	case KWL_RECORD_DISK:
		return kl_tr("The disk is almost full.");
	case KWL_RECORD_RESIZED:
		return kl_tr("The window changed its size.");
	case KWL_RECORD_CLOSED:
		return kl_tr("The window was closed.");
	default:
		return NULL;
	}
}

/* Names a reason of a stop for the log. */
static const char *
record_end_name(
	enum kwl_record_end end)
{
	switch (end) {
	case KWL_RECORD_LOCKED:
		return "lock";
	case KWL_RECORD_SLEEP:
		return "sleep";
	case KWL_RECORD_DISPLAY:
		return "output";
	case KWL_RECORD_GPU:
		return "gpu lost";
	case KWL_RECORD_DISK:
		return "disk";
	case KWL_RECORD_RESIZED:
		return "window resized";
	case KWL_RECORD_CLOSED:
		return "window closed";
	default:
		return "user";
	}
}

/* Warns once when the file's disk has little room, and stops the recording before it is full. */
static void
record_disk_take(
	struct kwl_server *server,
	uint64_t free_bytes)
{
	/* Only a recording that takes pictures; one not yet on was checked at its start. */
	if (record_view.state != RECORD_STATE_ON)
		return;

	/* Too little: it stops while there is room to end the file. */
	if (free_bytes < RECORD_DISK_STOP_BYTES) {
		printf("KWL RECORD disk free=%llu\n", (unsigned long long)free_bytes);
		kwl_record_stop(server, KWL_RECORD_DISK);
		return;
	}

	/* Little: said once a recording, which goes on. */
	if (free_bytes >= RECORD_DISK_LOW_BYTES || record_view.disk_told)
		return;

	/* The warning is given once. */
	record_view.disk_told = 1;
	record_tell(server, kl_tr("The disk is almost full"), kl_tr("The recording stops when 300 MB are left."));
}

/* Posts a notification of the recording without a click. */
static void
record_tell(
	struct kwl_server *server,
	const char *title,
	const char *body)
{
	uint32_t notice;

	/* Posts it and keeps its number. */
	notice = kwl_notify_post_system(server, title, body, 0U);
	record_notice_keep(notice);
}

/* Remembers a notification as the recording's own (0: it was not kept). */
static void
record_notice_keep(
	uint32_t id)
{
	if (id == 0U)
		return;

	/* Keeps the number in the oldest place. */
	record_view.notices[record_view.notice_next] = id;
	record_view.notice_next = (record_view.notice_next + 1U) % RECORD_NOTICES;
}

/* The recording of the sound ends: its stream is still counted for a moment. */
static void
record_sound_ended(void)
{
	if (!record_view.sounding)
		return;

	/* The stream closes a moment later. */
	record_view.sounding = 0;
	record_view.sound_until_ms = kwl_milliseconds() + RECORD_SOUND_HOLD_MS;
}

/* Counts a picture no grab could take, once for each picture due. */
static void
record_missed(void)
{
	uint64_t now;

	/* The same picture due again. */
	now = kwl_milliseconds();
	if (record_view.missed_ms != 0U && now < record_view.missed_ms + RECORD_MISS_MS)
		return;

	/* Counts it in this second. */
	record_view.missed++;
	record_view.missed_ms = now;
}

/*
 * Ends each second of pictures: one that lost half of those due or more
 * counts, and after five in a row the person is told, once a recording.
 */
static void
record_second(
	struct kwl_server *server,
	uint64_t now)
{
	unsigned replaced;
	unsigned wanted;
	unsigned lost;

	/* The first second starts here. */
	if (record_view.second_ms == 0U) {
		record_view.second_ms = now;
		return;
	}

	/* The second is not over yet. */
	if (now < record_view.second_ms + RECORD_SECOND_MS)
		return;

	/* Those no grab held, and those a newer one pushed out before a slot came. */
	replaced = kwl_record_pictures_replaced(record_view.pictures);
	wanted = record_view.taken + record_view.missed;
	lost = record_view.missed + replaced;
	record_view.taken = 0U;
	record_view.missed = 0U;
	record_view.second_ms = now;

	/* A second with nothing due, or with most of it kept, ends a row of bad ones. */
	if (wanted == 0U || lost * 2U < wanted) {
		record_view.bad_seconds = 0U;
		return;
	}

	/* One more bad second in a row. */
	record_view.bad_seconds++;
	if (record_view.bad_seconds < RECORD_SLOW_SECONDS || record_view.slow_told)
		return;

	/* Said once: the recording goes on. */
	record_view.slow_told = 1;
	printf("KWL RECORD slow lost=%u wanted=%u\n", lost, wanted);
	record_tell(server, kl_tr("The recording is not smooth"), kl_tr("This device cannot keep up with the screen."));
}

/* Words why a recording was not saved. */
static const char *
record_reason(
	int error)
{
	switch (error) {
	case ENODEV:
		return kl_tr("Screen recording is not available on this device yet.");
	case ENODATA:
		return kl_tr("Nothing was recorded.");
	case ENOSPC:
	case EDQUOT:
		return kl_tr("The disk is full.");
	case EROFS:
		return kl_tr("The disk is read-only.");
	case ENOMEM:
		return kl_tr("There is not enough memory.");
	case EFBIG:
		return kl_tr("The file reached the largest size this disk allows.");
	default:
		return strerror(error);
	}
}

/* Gives the monotonic time in nanoseconds. */
static int64_t
record_now_ns(void)
{
	struct timespec now;

	/* Reads the clock that does not jump. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time in nanoseconds. */
	return (int64_t)now.tv_sec * 1000000000LL + (int64_t)now.tv_nsec;
}
