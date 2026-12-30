/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the system bar's recording mark: the module
 * (userland/desktop/wayland/recording-bar.c) with a fake state of the sound
 * service, a fake screen recording and a fake clock, and the backend's side
 * of the counts (backend/zedbsd/audio-zedbsd.c) against a fake audiod on a
 * socket.
 *
 * The expected values are worked out by hand from the rules: a mark shows
 * while its count is above 0 and for one second after; the sound's dot is
 * left of the microphone; a slot is 34 wide and a mark's square 20; the
 * bar's middle is 22 below its top.  The screen recording's mark is 6 + a
 * dot of 10 + 6 + the widest time of its form + 6 wide, its digits 8 wide
 * here; a press is the mark's from 4 left of it to 4 right of it, over the
 * bar's height of 44.
 *
 * Built and run by tests/wayland-recording-bar-host-test.sh, with the
 * backend's socket path set to the relative name audiod.sock; the program
 * takes the directory to make it in.
 */

#include "kwl.h"
#include "glass.h"
#include "plain-bar.h"
#include "record.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/base/audiod/protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* How long the check waits for the backend's thread, in milliseconds. */
#define WAIT_MS		5000

/* The most solid shapes a drawing of the marks is kept of. */
#define SOLIDS_MAX	8U

/* One solid shape the module drew. */
struct solid {
	float x;
	float y;
	float width;
	float height;
	float radius;
	float color[4];
};

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* The fake sound service's state, which the module reads. */
static struct kl_backend_audio_state fake_state;

/* The time the module last asked a pass at. */
static uint64_t wake_at;

/* The solid shapes of the last drawing. */
static struct solid solids[SOLIDS_MAX];
static unsigned solid_count;

/* The last text drawn: what it says, its place and how pale. */
static char text_drawn[32];
static int32_t text_x;
static int32_t text_baseline;
static float text_alpha;

/* The fake screen recording: whether it says a length, the length, saving, its phase and its own monitors. */
static int record_shows;
static uint64_t record_length;
static int record_saving;
static unsigned record_phase_answer;
static unsigned record_own;
static uint64_t record_own_until;

/* What the module asked of the others: stops, popups closed, the last damage. */
static unsigned toggles;
static unsigned dismissals;
static unsigned damages;
static int32_t damaged[4];

/* The other widgets' answers: a fullscreen window over the anchor, the plain bar shown, a dialog up. */
static struct kwl_object *cover_answer;
static int plain_answer;
static int power_answer;

static void check_int(long long got, long long want, const char *name);
static void check_float(float got, float want, const char *name);
static void tick(struct kwl_server *server, unsigned captures, unsigned monitors, uint64_t now);
static void draw_marks(void);
static void case_module(void);
static void case_screen_mark(void);
static void case_screen_press(void);
static void case_own_sound(void);
static void draw_screen_mark(struct kwl_server *server);
static int press_at(struct kwl_server *server, int32_t x, int32_t y);
static void case_backend(const char *directory);
static int accept_client(int listener);
static uint32_t read_subscription(int client);
static void send_welcome(int client, uint32_t version);
static void send_recording(int client, uint32_t captures, uint32_t monitors);
static int wait_recording(struct kl_backend_audio *audio, unsigned captures, unsigned monitors);

/* The module reads the fake state. */
void
kwl_volume_audio_state(
	struct kl_backend_audio_state *state)
{
	*state = fake_state;
}

/* The module's timer is only recorded. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	wake_at = at_ms;
}

/* A shape drawn is kept for the check. */
void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct solid *solid;

	(void)server;
	(void)command;

	/* More than the marks can take is a failure of its own. */
	if (solid_count >= SOLIDS_MAX) {
		failures++;
		return;
	}

	solid = &solids[solid_count++];
	solid->x = x;
	solid->y = y;
	solid->width = width;
	solid->height = height;
	solid->radius = radius;
	memcpy(solid->color, color, sizeof(solid->color));
}

/* The screen recording says what the check set. */
int
kwl_record_elapsed(
	uint64_t now,
	uint64_t *milliseconds,
	int *saving)
{
	(void)now;
	if (!record_shows)
		return 0;
	*milliseconds = record_length;
	*saving = record_saving;
	return 1;
}

/* The recorder's own monitor, as the check set it. */
unsigned
kwl_record_own_monitors(
	uint64_t now,
	uint64_t *until)
{
	(void)now;
	*until = record_own_until;
	return record_own;
}

/* The recording's phase. */
unsigned
kwl_record_phase(void)
{
	return record_phase_answer;
}

/* A stop is counted. */
void
kwl_record_toggle(
	struct kwl_server *server,
	const char *why)
{
	(void)server;
	(void)why;
	toggles++;
}

/* A text is 8 wide a character. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)(8U * strlen(text));
}

/* The text drawn is kept. */
void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)limit;
	(void)snprintf(text_drawn, sizeof(text_drawn), "%s", text);
	text_x = x;
	text_baseline = baseline;
	text_alpha = color[3];
}

/* The last damaged rectangle is kept. */
void
kwl_damage_rect(
	struct kwl_server *server,
	int32_t left,
	int32_t top,
	int32_t right,
	int32_t bottom)
{
	(void)server;
	damages++;
	damaged[0] = left;
	damaged[1] = top;
	damaged[2] = right;
	damaged[3] = bottom;
}

/* A popup of the bar closing is counted. */
void
kwl_bar_popups_dismiss(
	struct kwl_server *server,
	unsigned keep,
	const char *via)
{
	(void)server;
	(void)keep;
	(void)via;
	dismissals++;
}

/* The fake dialogs and bars. */
int
kwl_power_dialog_showing(
	struct kwl_server *server)
{
	(void)server;
	return power_answer;
}

int
kwl_bluetooth_ask_showing(void)
{
	return 0;
}

struct kwl_object *
kwl_glass_bar_cover(
	struct kwl_server *server)
{
	(void)server;
	return cover_answer;
}

int
kwl_plain_bar_shown(
	struct kwl_server *server)
{
	(void)server;
	return plain_answer;
}

int
main(
	int argc,
	char **argv)
{
	/* The directory of the fake audiod's socket. */
	if (argc != 2) {
		printf("usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	case_module();
	case_screen_mark();
	case_screen_press();
	case_own_sound();
	case_backend(argv[1]);

	printf("recording-bar host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/* Records the check that a number is the wanted one. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/* Records the check that a place or a colour is the wanted one. */
static void
check_float(
	float got,
	float want,
	const char *name)
{
	checks++;
	if (got > want - 0.01f && got < want + 0.01f)
		return;

	failures++;
	printf("FAIL: %s: got %f, want %f\n", name, (double)got, (double)want);
}

/* Gives the module the counts and lets it tick at a time, the server clean before. */
static void
tick(
	struct kwl_server *server,
	unsigned captures,
	unsigned monitors,
	uint64_t now)
{
	fake_state.captures = captures;
	fake_state.monitors = monitors;
	server->dirty = 0;
	kwl_recording_bar_tick(server, now);
}

/* Draws the marks with the first square at x 100 on a bar at the top. */
static void
draw_marks(
	void)
{
	static struct kwl_server server;

	solid_count = 0U;
	kwl_recording_bar_draw(&server, NULL, 100, 0);
}

/* The marks show, hold for a second, and take their slots. */
static void
case_module(
	void)
{
	static struct kwl_server server;

	/* Nothing recorded: no slot, no frame asked, no timer, nothing drawn. */
	tick(&server, 0U, 0U, 1000U);
	check_int(kwl_recording_bar_width(), 0, "idle width");
	check_int(kwl_recording_bar_state(), 0, "idle state");
	check_int(server.dirty, 0, "idle dirty");
	check_int((long long)wake_at, (long long)UINT64_MAX, "idle no timer");
	draw_marks();
	check_int(solid_count, 0, "idle draws nothing");

	/* A microphone's stream: one slot at once, in the next frame. */
	tick(&server, 1U, 0U, 2000U);
	check_int(kwl_recording_bar_width(), 1, "mic width");
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE, "mic state");
	check_int(server.dirty, 1, "mic asks a frame");

	/* The orange microphone centred at x 110: the body 7 by 11 from y 22 - 15.6 / 2 = 14.2, the stem and the base under it. */
	draw_marks();
	check_int(solid_count, 3, "mic shapes");
	check_float(solids[0].x, 106.5f, "mic body x");
	check_float(solids[0].y, 14.2f, "mic body y");
	check_float(solids[0].width, 7.0f, "mic body width");
	check_float(solids[0].height, 11.0f, "mic body height");
	check_float(solids[0].radius, 3.5f, "mic body radius");
	check_float(solids[0].color[0], 232.0f / 255.0f, "mic red part of #E8710A");
	check_float(solids[0].color[1], 113.0f / 255.0f, "mic green part");
	check_float(solids[0].color[2], 10.0f / 255.0f, "mic blue part");
	check_float(solids[1].x, 109.2f, "mic stem x");
	check_float(solids[1].y, 25.2f, "mic stem y");
	check_float(solids[1].height, 3.0f, "mic stem height");
	check_float(solids[2].x, 106.0f, "mic base x");
	check_float(solids[2].y, 28.2f, "mic base y");
	check_float(solids[2].width, 8.0f, "mic base width");

	/* Still running: nothing changes. */
	tick(&server, 2U, 0U, 3000U);
	check_int(server.dirty, 0, "same marks ask no frame");

	/* Stopped at 5000: it stays until 6000, with a pass asked then. */
	tick(&server, 0U, 0U, 5000U);
	check_int(kwl_recording_bar_width(), 1, "held width");
	check_int(server.dirty, 0, "held asks no frame");
	check_int((long long)wake_at, 6000, "held timer");
	tick(&server, 0U, 0U, 5999U);
	check_int(kwl_recording_bar_width(), 1, "held just before the end");
	tick(&server, 0U, 0U, 6000U);
	check_int(kwl_recording_bar_width(), 0, "gone after the hold");
	check_int(server.dirty, 1, "going asks a frame");
	check_int((long long)wake_at, (long long)UINT64_MAX, "no timer after it went");

	/* A stream of 1 ms is seen for a second. */
	tick(&server, 1U, 0U, 10000U);
	tick(&server, 0U, 0U, 10001U);
	tick(&server, 0U, 0U, 11000U);
	check_int(kwl_recording_bar_width(), 1, "short recording held");

	/* Started again during the hold: the hold is over, a new one begins at the next stop. */
	tick(&server, 1U, 0U, 11000U);
	tick(&server, 1U, 0U, 15000U);
	check_int(kwl_recording_bar_width(), 1, "restarted shows");
	tick(&server, 0U, 0U, 20000U);
	check_int((long long)wake_at, 21000, "restarted holds anew");
	tick(&server, 0U, 0U, 21000U);
	check_int(kwl_recording_bar_width(), 0, "restarted gone");

	/* Both: two slots, the red dot left of the microphone. */
	tick(&server, 2U, 1U, 25000U);
	check_int(kwl_recording_bar_width(), 2, "both width");
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE | KWL_RECORDING_SOUND, "both state");
	draw_marks();
	check_int(solid_count, 4, "both shapes");
	check_float(solids[0].x, 105.0f, "dot x");
	check_float(solids[0].y, 17.0f, "dot y");
	check_float(solids[0].width, 10.0f, "dot width");
	check_float(solids[0].height, 10.0f, "dot height");
	check_float(solids[0].radius, 5.0f, "dot round");
	check_float(solids[0].color[0], 217.0f / 255.0f, "dot red part of #D93025");
	check_float(solids[0].color[1], 48.0f / 255.0f, "dot green part");
	check_float(solids[0].color[2], 37.0f / 255.0f, "dot blue part");
	check_float(solids[1].x, 140.5f, "mic body x in the second slot");

	/* Each holds on its own: the sound stops at 30000, the microphone at 30400. */
	tick(&server, 2U, 0U, 30000U);
	check_int((long long)wake_at, 31000, "the sound's hold");
	tick(&server, 0U, 0U, 30400U);
	check_int((long long)wake_at, 31000, "the earlier end is waited for");
	tick(&server, 0U, 0U, 31000U);
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE, "the sound went first");
	check_int(kwl_recording_bar_width(), 1, "one slot left");
	check_int((long long)wake_at, 31400, "then the microphone's end");
	tick(&server, 0U, 0U, 31400U);
	check_int(kwl_recording_bar_state(), 0, "both gone");

	/* A monitor alone: the dot takes the first square. */
	tick(&server, 0U, 3U, 40000U);
	check_int(kwl_recording_bar_width(), 1, "monitor width");
	draw_marks();
	check_int(solid_count, 1, "monitor shape");
	check_float(solids[0].x, 105.0f, "lone dot x");

	/* The service goes away: its counts are 0, and the mark goes after the hold. */
	fake_state.reachable = 0U;
	tick(&server, 0U, 0U, 50000U);
	tick(&server, 0U, 0U, 51000U);
	check_int(kwl_recording_bar_width(), 0, "gone with the service");
}

/* Draws the screen recording's mark on the anchor at x 500 on a bar at the top, in an ink of alpha 0.8. */
static void
draw_screen_mark(
	struct kwl_server *server)
{
	static const float ink[4] = { 0.1f, 0.1f, 0.1f, 0.8f };

	solid_count = 0U;
	text_drawn[0] = '\0';
	kwl_record_mark_draw(server, NULL, 0U, 500, 0, ink);
}

/* Presses the left button with the pointer there, then lets it go; gives whether the press was the mark's. */
static int
press_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	int taken;
	int released;

	server->pointer_x = x;
	server->pointer_y = y;
	taken = kwl_record_mark_button(server, KWL_BUTTON_LEFT, 1U);
	released = kwl_record_mark_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(released, taken, "the release is the press's");
	return taken;
}

/* The screen recording's mark: its width, place, time, fading and what it draws again. */
static void
case_screen_mark(void)
{
	static struct kwl_server server;

	/* No recording: no width, nothing drawn. */
	record_shows = 0;
	tick(&server, 0U, 0U, 60000U);
	check_int(kwl_record_mark_width(), 0, "screen idle width");
	draw_screen_mark(&server);
	check_int(solid_count, 0, "screen idle draws nothing");

	/* 5.25 s: 6 + 10 + 6 + "00:00" of 40 + 6, the time turning 750 ms on. */
	record_shows = 1;
	record_length = 5250U;
	tick(&server, 0U, 0U, 61000U);
	check_int(kwl_record_mark_width(), 68, "screen width");
	check_int(server.dirty, 1, "a new mark draws the bar");
	check_int((long long)wake_at, 61750, "the next second");

	/* The red dot at 506, the time right-aligned after it, on the bar's baseline. */
	draw_screen_mark(&server);
	check_int(solid_count, 1, "screen dot");
	check_float(solids[0].x, 506.0f, "screen dot x");
	check_float(solids[0].y, 17.0f, "screen dot y");
	check_float(solids[0].width, 10.0f, "screen dot width");
	check_float(solids[0].radius, 5.0f, "screen dot round");
	check_float(solids[0].color[0], 217.0f / 255.0f, "screen dot red");
	check_float(solids[0].color[3], 1.0f, "screen dot whole");
	check_int(strcmp(text_drawn, "00:05"), 0, "screen time");
	check_int(text_x, 522, "screen time x");
	check_int(text_baseline, 27, "screen time baseline");

	/* The next second changes only the mark's box. */
	damages = 0U;
	record_length = 6000U;
	tick(&server, 0U, 0U, 61750U);
	check_int(server.dirty, 0, "digits ask no whole frame");
	check_int(damages, 1, "digits damage the mark");
	check_int(damaged[0], 500, "damage left");
	check_int(damaged[1], 0, "damage top");
	check_int(damaged[2], 568, "damage right");
	check_int(damaged[3], 44, "damage bottom");

	/* The same second again: nothing. */
	damages = 0U;
	record_length = 6100U;
	tick(&server, 0U, 0U, 61850U);
	check_int(damages, 0, "same digits damage nothing");

	/* Saving: pale, drawn again, and no more seconds. */
	record_saving = 1;
	tick(&server, 0U, 0U, 62000U);
	check_int(damages, 1, "saving damages the mark");
	check_int((long long)wake_at, (long long)UINT64_MAX, "saving has no timer");
	draw_screen_mark(&server);
	check_float(solids[0].color[3], 0.45f, "saving dot pale");
	check_float(text_alpha, 0.36f, "saving ink pale");
	record_saving = 0;

	/* 59:59 keeps the room, an hour takes "0:00:00" of 56. */
	record_length = 3599999U;
	tick(&server, 0U, 0U, 70000U);
	check_int(kwl_record_mark_width(), 68, "width just before an hour");
	check_int((long long)wake_at, 70001, "turns a millisecond on");
	record_length = 3600000U;
	tick(&server, 0U, 0U, 70001U);
	check_int(kwl_record_mark_width(), 84, "width from an hour");
	check_int(server.dirty, 1, "a wider mark draws the bar");
	draw_screen_mark(&server);
	check_int(strcmp(text_drawn, "1:00:00"), 0, "an hour said");
	check_int(text_x, 522, "hour x");

	/* Gone with the recording. */
	record_shows = 0;
	tick(&server, 0U, 0U, 80000U);
	check_int(kwl_record_mark_width(), 0, "screen gone");
	check_int(server.dirty, 1, "going draws the bar");
}

/* A press on the mark stops a running recording, where the bar takes presses. */
static void
case_screen_press(void)
{
	static struct kwl_server server;
	static struct kwl_object cover;

	server.glass = 1;
	server.windowed = 1;
	record_shows = 1;
	record_length = 1000U;
	record_phase_answer = KWL_RECORD_RUNNING;
	tick(&server, 0U, 0U, 90000U);
	draw_screen_mark(&server);

	/* Just inside its sides and the bar stops it, once, and closes an open popup. */
	toggles = 0U;
	dismissals = 0U;
	check_int(press_at(&server, 496, 0), 1, "left edge");
	check_int(toggles, 1, "stopped");
	check_int(dismissals, 1, "popups closed");
	check_int(press_at(&server, 571, 43), 1, "right and bottom edge");
	check_int(toggles, 2, "stopped again (still running here)");

	/* Just outside, or another button: not the mark's. */
	check_int(press_at(&server, 495, 0), 0, "left of it");
	check_int(press_at(&server, 572, 0), 0, "right of it");
	check_int(press_at(&server, 530, 44), 0, "under the bar");
	server.pointer_x = 530;
	server.pointer_y = 10;
	check_int(kwl_record_mark_button(&server, KWL_BUTTON_LEFT + 1U, 1U), 0, "the right button");
	check_int(kwl_record_mark_button(&server, KWL_BUTTON_LEFT, 0U), 0, "a release of no press");

	/* While saved the press is the mark's but stops nothing. */
	record_phase_answer = KWL_RECORD_SAVING;
	toggles = 0U;
	check_int(press_at(&server, 530, 10), 1, "saving press");
	check_int(toggles, 0, "saving stops nothing");
	record_phase_answer = KWL_RECORD_RUNNING;

	/* A locked screen, a dialog, a fullscreen window: not the mark's. */
	server.locked = 1;
	check_int(press_at(&server, 530, 10), 0, "locked");
	server.locked = 0;
	power_answer = 1;
	check_int(press_at(&server, 530, 10), 0, "under a dialog");
	power_answer = 0;
	cover_answer = &cover;
	check_int(press_at(&server, 530, 10), 0, "bar put away");
	cover_answer = NULL;

	/* The plain look's bar, shown or not. */
	server.glass = 0;
	plain_answer = 1;
	check_int(press_at(&server, 530, 10), 1, "plain bar");
	plain_answer = 0;
	check_int(press_at(&server, 530, 10), 0, "plain bar away");
	server.glass = 1;

	/* Drawn on another output only, a press on this one is not it. */
	server.pointer_output = 1U;
	check_int(press_at(&server, 530, 10), 0, "not drawn on this output");
	server.pointer_output = 0U;

	/* Gone: not the mark's. */
	record_shows = 0;
	tick(&server, 0U, 0U, 91000U);
	check_int(press_at(&server, 530, 10), 0, "gone mark");
}

/* The recorder's own monitor is not another program's recording. */
static void
case_own_sound(void)
{
	static struct kwl_server server;

	/* Ours alone: no dot. */
	record_own = 1U;
	tick(&server, 0U, 1U, 100000U);
	check_int(kwl_recording_bar_state(), 0, "own monitor alone");

	/* Not yet opened by ours: never below 0. */
	tick(&server, 0U, 0U, 101000U);
	check_int(kwl_recording_bar_state(), 0, "nothing under 0");
	check_int(kwl_recording_bar_width(), 0, "no slot");

	/* Another program's beside ours: the dot stays. */
	tick(&server, 0U, 2U, 102000U);
	check_int(kwl_recording_bar_state(), KWL_RECORDING_SOUND, "another's monitor shows");

	/* The microphone is never taken off. */
	tick(&server, 1U, 2U, 103000U);
	check_int(kwl_recording_bar_state(), KWL_RECORDING_SOUND | KWL_RECORDING_MICROPHONE, "mic not taken off");
	tick(&server, 0U, 0U, 104000U);
	tick(&server, 0U, 0U, 105000U);
	check_int(kwl_recording_bar_state(), 0, "both gone after the hold");

	/* The count held a second after the recorder's end wakes a pass at its end. */
	record_own_until = 110700U;
	tick(&server, 0U, 0U, 110000U);
	check_int((long long)wake_at, 110700, "own count's end waited for");

	/* Over: another's shows again from the same count. */
	record_own = 0U;
	record_own_until = 0U;
	tick(&server, 0U, 1U, 111000U);
	check_int(kwl_recording_bar_state(), KWL_RECORDING_SOUND, "after ours");
	tick(&server, 0U, 0U, 112000U);
	tick(&server, 0U, 0U, 113000U);
}

/* The backend keeps the counts audiod tells, and none once audiod is gone. */
static void
case_backend(
	const char *directory)
{
	struct kl_backend_audio *audio;
	struct kl_backend_audio_state state;
	struct sockaddr_un address;
	uint32_t mask;
	int listener;
	int client;
	int error;

	/* The fake audiod's socket, the backend's relative name in the directory. */
	error = chdir(directory);
	check_int(error, 0, "chdir");
	(void)unlink("audiod.sock");
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", "audiod.sock");
	error = bind(listener, (struct sockaddr *)&address, sizeof(address));
	check_int(error, 0, "bind");
	error = listen(listener, 4);
	check_int(error, 0, "listen");

	/* The backend connects, says version 3 and asks for the recordings. */
	audio = kl_backend_audio_open();
	check_int(audio != NULL, 1, "open");
	client = accept_client(listener);
	mask = read_subscription(client);
	check_int((mask & AUDIOD_SUBSCRIBE_RECORDING) != 0U, 1, "subscribes to the recordings");
	send_welcome(client, AUDIOD_PROTOCOL_VERSION_3);

	/* The counts as audiod tells them. */
	send_recording(client, 1U, 0U);
	check_int(wait_recording(audio, 1U, 0U), 1, "one microphone stream told");
	send_recording(client, 2U, 1U);
	check_int(wait_recording(audio, 2U, 1U), 1, "both told");

	/* audiod dies: the counts are 0, and the change is said. */
	(void)close(client);
	check_int(wait_recording(audio, 0U, 0U), 1, "counts cleared with the connection");
	kl_backend_audio_get_state(audio, &state);
	check_int(state.reachable, 0, "not reachable");

	/* An older audiod (version 2) tells nothing: the counts stay 0. */
	client = accept_client(listener);
	(void)read_subscription(client);
	send_welcome(client, AUDIOD_PROTOCOL_VERSION_2);
	(void)usleep(200000U);
	check_int(wait_recording(audio, 0U, 0U), 0, "an older audiod changes no count");
	kl_backend_audio_get_state(audio, &state);
	check_int(state.captures + state.monitors, 0, "an older audiod counts nothing");

	kl_backend_audio_close(audio);
	(void)close(client);
	(void)close(listener);
	(void)unlink("audiod.sock");
}

/* Accepts the backend's connection, or -1 after the wait. */
static int
accept_client(
	int listener)
{
	struct pollfd wait;
	int ready;

	wait.fd = listener;
	wait.events = POLLIN;
	wait.revents = 0;
	ready = poll(&wait, 1U, WAIT_MS);
	if (ready <= 0) {
		check_int(ready, 1, "the backend connects");
		return -1;
	}

	return accept(listener, NULL, NULL);
}

/* Reads HELLO and SUBSCRIBE, checks the version said, and gives the mask. */
static uint32_t
read_subscription(
	int client)
{
	struct audiod_hello hello;
	struct audiod_subscribe subscribe;
	ssize_t count;

	count = recv(client, &hello, sizeof(hello), MSG_WAITALL);
	check_int(count, sizeof(hello), "HELLO read");
	check_int(hello.version, AUDIOD_PROTOCOL_VERSION_3, "HELLO says version 3");
	count = recv(client, &subscribe, sizeof(subscribe), MSG_WAITALL);
	check_int(count, sizeof(subscribe), "SUBSCRIBE read");
	check_int(subscribe.header.type, AUDIOD_SUBSCRIBE, "SUBSCRIBE type");

	return subscribe.mask;
}

/* Sends WELCOME with a version and a device. */
static void
send_welcome(
	int client,
	uint32_t version)
{
	struct audiod_welcome welcome;

	memset(&welcome, 0, sizeof(welcome));
	welcome.header.type = AUDIOD_WELCOME;
	welcome.header.length = sizeof(welcome);
	welcome.version = version;
	welcome.device = 1U;
	(void)send(client, &welcome, sizeof(welcome), MSG_NOSIGNAL);
}

/* Sends RECORDING_INFO. */
static void
send_recording(
	int client,
	uint32_t captures,
	uint32_t monitors)
{
	struct audiod_recording_info info;

	memset(&info, 0, sizeof(info));
	info.header.type = AUDIOD_RECORDING_INFO;
	info.header.length = sizeof(info);
	info.captures = captures;
	info.monitors = monitors;
	(void)send(client, &info, sizeof(info), MSG_NOSIGNAL);
}

/*
 * Updates the backend until a change of the recordings gives these counts
 * (1), or the wait ends without one (0).
 */
static int
wait_recording(
	struct kl_backend_audio *audio,
	unsigned captures,
	unsigned monitors)
{
	struct kl_backend_audio_state state;
	unsigned changed;
	int waited;

	for (waited = 0; waited < WAIT_MS; waited += 10) {
		changed = 0U;
		(void)kl_backend_audio_update(audio, &changed);
		if ((changed & KL_BACKEND_AUDIO_CHANGED_RECORDING) != 0U) {
			kl_backend_audio_get_state(audio, &state);
			if (state.captures == captures && state.monitors == monitors)
				return 1;
		}
		(void)usleep(10000U);
	}

	return 0;
}
