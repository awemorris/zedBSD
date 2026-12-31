/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system bar's recording marks.
 *
 * While a microphone's stream runs, an orange microphone shows at the left of
 * the status; while the sound being played is recorded, a red dot shows left
 * of it.  The counts are the sound service's (volume.c reads them): who
 * records is not told, and nothing here stops those recordings.
 *
 * A mark stays for one second after its last stream stopped, so that a short
 * recording is seen.  A service that is gone, or that does not count its
 * recordings, shows no mark.
 *
 * Left of those, the screen recording (record.c) shows a red dot and the
 * length of the file so far, pale while the file is saved; a press on it
 * stops the recording.  The recorder's own recording of the sound is not
 * counted among the others.  Only the event loop's thread runs this file.
 */

#include "kwl.h"
#include "glass.h"
#include "plain-bar.h"
#include "plane.h"
#include "record.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <stdio.h>
#include <string.h>

/* How long a mark stays after its streams stopped, in milliseconds. */
#define RECORDING_HOLD_MS	1000ULL

/* A mark's square and its slot on the bar (the status icons' square; shell.c's BAR_SLOT and KWL_PLAIN_SLOT). */
#define RECORDING_ICON		20
#define RECORDING_SLOT		34

/* The sound's dot: its diameter. */
#define RECORDING_DOT		10.0f

/* The microphone's body, its stem under the body and its base under the stem. */
#define RECORDING_BODY_WIDTH	7.0f
#define RECORDING_BODY_HEIGHT	11.0f
#define RECORDING_STEM_WIDTH	1.6f
#define RECORDING_STEM_HEIGHT	3.0f
#define RECORDING_BASE_WIDTH	8.0f
#define RECORDING_BASE_HEIGHT	1.6f

/*
 * The screen recording's mark: the room left of the dot, the dot's diameter,
 * the room between it and the time and right of the time; how far a press
 * may be at its sides; how pale it is while the file is saved.
 */
#define RECORD_MARK_PAD		6
#define RECORD_MARK_DOT		10
#define RECORD_MARK_GAP		6
#define RECORD_MARK_REACH	4
#define RECORD_MARK_SAVING	0.45f

/* The baseline of the time on the bar (the glass look's and the plain look's bars' own). */
#define RECORD_MARK_BASELINE	(KWL_GLASS_BAR_MIDDLE + 5)

/* The longest the mark's time is (hours, minutes and seconds). */
#define RECORD_MARK_TEXT	24

/*
 * The marks that show (KWL_RECORDING_* bits), for each mark the time (on
 * kwl_milliseconds' clock) it goes after its streams stopped, 0 while they
 * run or while it does not show, and the timer that wakes the pass in which
 * a held mark goes.  It starts all zero, with nothing shown, and lives as
 * long as the compositor; only the event loop's thread touches it.
 */
static struct {
	unsigned shown;
	uint64_t microphone_gone_at;
	uint64_t sound_gone_at;
	struct kwl_timer timer;
} recording_view;

/*
 * The screen recording's mark: its width (0 while it does not show), the
 * width kept for its time (the widest time of its form, so that the mark does
 * not move as the digits change), the time it says, whether the file is
 * being saved, where it was last drawn on each output, and whether a press
 * on it is held.  It starts all zero and lives as long as the compositor.
 */
static struct {
	int width;
	int32_t time_width;
	char text[RECORD_MARK_TEXT];
	int saving;
	int pressed;
	struct kwl_plane_places places;
} recording_mark;

static uint64_t recording_mark_tick(struct kwl_server *server, uint64_t now);
static void recording_mark_damage(struct kwl_server *server);
static int recording_mark_reachable(struct kwl_server *server);
static void recording_follow(unsigned bit, unsigned running, uint64_t *gone_at, uint64_t now);
static uint64_t recording_next_time(void);
static void recording_draw_dot(struct kwl_server *server, struct kwl_list *command, float centre, float middle);
static void recording_draw_microphone(struct kwl_server *server, struct kwl_list *command, float centre, float middle);

/*
 * Follows the running recordings and decides which marks show.
 *
 * now is kwl_milliseconds' clock.  A mark that appears or goes asks for a
 * frame; a mark held after its streams stopped has a timer for its end.
 */
void
kwl_recording_bar_tick(
	struct kwl_server *server,
	uint64_t now)
{
	struct kl_backend_audio_state state;
	uint64_t next;
	uint64_t own_until;
	uint64_t mark_next;
	unsigned before;
	unsigned monitors;
	unsigned own;

	/* The counts as the sound service last told them. */
	kwl_volume_audio_state(&state);

	/* The screen recording's own recording of the sound is not another's. */
	own = kwl_record_own_monitors(now, &own_until);
	monitors = 0U;
	if (state.monitors > own)
		monitors = state.monitors - own;

	/* Each mark follows its own count. */
	before = recording_view.shown;
	recording_follow(KWL_RECORDING_MICROPHONE, state.captures, &recording_view.microphone_gone_at, now);
	recording_follow(KWL_RECORDING_SOUND, monitors, &recording_view.sound_gone_at, now);

	/* A mark that came or went is drawn in the next frame. */
	if (recording_view.shown != before) {
		server->dirty = 1;
		printf("KWL RECORDING marks=%u\n", recording_view.shown);
	}

	/* The screen recording's own mark. */
	mark_next = recording_mark_tick(server, now);

	/* The pass in which a held mark goes, the own recording stops counting or the time turns, or none. */
	next = recording_next_time();
	if (own_until != 0U && own_until < next)
		next = own_until;

	/* Or the time turns sooner. */
	if (mark_next < next)
		next = mark_next;

	/* Wakes the pass then. */
	kwl_timer_wake_at(server, &recording_view.timer, "recording-mark", next);
}

/*
 * Tells how many slots of the status the marks take: 0, 1 or 2.
 */
int
kwl_recording_bar_width(
	void)
{
	int slots;

	/* A slot for each mark that shows. */
	slots = 0;
	if ((recording_view.shown & KWL_RECORDING_MICROPHONE) != 0U)
		slots++;

	/* And one for the sound's. */
	if ((recording_view.shown & KWL_RECORDING_SOUND) != 0U)
		slots++;

	/* Succeeded: the slots the bar keeps for the marks. */
	return slots;
}

/*
 * Draws the marks that show on a bar, the first one's square at x about the
 * middle of the bar at top: the sound's dot first, then the microphone.
 */
void
kwl_recording_bar_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t top)
{
	float centre;
	float middle;

	/* The middle of the first square. */
	centre = (float)(x + RECORDING_ICON / 2);
	middle = (float)(top + KWL_GLASS_BAR_MIDDLE);

	/* The sound's recording, at the left; the microphone then takes the next slot. */
	if ((recording_view.shown & KWL_RECORDING_SOUND) != 0U) {
		recording_draw_dot(server, command, centre, middle);
		centre += (float)RECORDING_SLOT;
	}

	/* The microphone. */
	if ((recording_view.shown & KWL_RECORDING_MICROPHONE) != 0U)
		recording_draw_microphone(server, command, centre, middle);
}

/*
 * Gives the marks that show, as KWL_RECORDING_* bits (the status panel says
 * each in a row).
 */
unsigned
kwl_recording_bar_state(
	void)
{
	/* Succeeded: what shows. */
	return recording_view.shown;
}

/*
 * Gives the width the screen recording's mark takes on a bar, 0 while it does
 * not show.
 */
int
kwl_record_mark_width(
	void)
{
	/* Succeeded: the width, 0 while hidden. */
	return recording_mark.width;
}

/*
 * Draws the screen recording's mark on the bar of the output of a slot, its
 * box at x, in the bar's ink: the red dot and the time at the right of the
 * room kept for it.  The place is kept for a press.
 */
void
kwl_record_mark_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned slot,
	int32_t x,
	int32_t top,
	const float *ink)
{
	/* Red (#D93025), the same in either appearance. */
	static const float red[4] = { 0.851f, 0.188f, 0.145f, 1.0f };
	float dot[4];
	float text[4];
	float middle;
	int32_t width;
	int32_t left;

	/* Nothing while it does not show. */
	if (recording_mark.width == 0 || slot >= KWL_PLANE_SLOTS)
		return;

	/* Where it lies, for a press. */
	kwl_plane_place(&recording_mark.places, slot, x, top);

	/* Pale while the file is saved. */
	memcpy(dot, red, sizeof(dot));
	memcpy(text, ink, sizeof(text));
	if (recording_mark.saving) {
		dot[3] *= RECORD_MARK_SAVING;
		text[3] *= RECORD_MARK_SAVING;
	}

	/* The dot, at the middle of the bar. */
	middle = (float)(top + KWL_GLASS_BAR_MIDDLE);
	glass_draw_solid(server, command, (float)(x + RECORD_MARK_PAD), middle - (float)RECORD_MARK_DOT / 2.0f, (float)RECORD_MARK_DOT, (float)RECORD_MARK_DOT, (float)RECORD_MARK_DOT / 2.0f, dot);

	/* The time, its right end where it was for any digits. */
	width = glass_text_width(server, SIZE_BAR, recording_mark.text);
	left = x + RECORD_MARK_PAD + RECORD_MARK_DOT + RECORD_MARK_GAP + recording_mark.time_width - width;
	glass_draw_text(server, command, SIZE_BAR, left, top + RECORD_MARK_BASELINE, recording_mark.text, width, text);
}

/*
 * Takes a pointer button on the screen recording's mark: a left press on it
 * (the bar's whole height, a little past its sides) stops the recording, or
 * does nothing while the file is saved; its release is the mark's too.
 * Returns 1 when the button was the mark's.
 */
int
kwl_record_mark_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	unsigned phase;
	int32_t x;
	int32_t top;
	int reachable;
	int placed;

	/* The release of a press the mark took. */
	if (state == 0U) {
		if (!recording_mark.pressed || button != KWL_BUTTON_LEFT)
			return 0;

		/* Succeeded: the release is the mark's. */
		recording_mark.pressed = 0;
		return 1;
	}

	/* A left press, on a mark that shows on the bar there. */
	if (button != KWL_BUTTON_LEFT || recording_mark.width == 0)
		return 0;

	/* Not under a dialog or a hidden bar. */
	reachable = recording_mark_reachable(server);
	if (!reachable)
		return 0;

	/* Only on an output it was drawn on. */
	placed = kwl_plane_placed(&recording_mark.places, server->pointer_output, &x, &top);
	if (!placed)
		return 0;

	/* Beside the mark. */
	if (server->pointer_x < x - RECORD_MARK_REACH || server->pointer_x >= x + recording_mark.width + RECORD_MARK_REACH)
		return 0;

	/* Above or below the bar. */
	if (server->pointer_y < top || server->pointer_y >= top + KWL_GLASS_BAR)
		return 0;

	/* It is the mark's; an open popup of the bar closes, and a running recording stops. */
	recording_mark.pressed = 1;
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "recording");
	phase = kwl_record_phase();
	if (phase == KWL_RECORD_RUNNING)
		kwl_record_toggle(server, "bar");

	/* Succeeded: the press was the mark's. */
	return 1;
}

/*
 * Follows the screen recording for its mark: a change of its width draws the
 * bar again, a change of what it says only the mark.  Returns when the time
 * it says turns next, or UINT64_MAX.
 */
static uint64_t
recording_mark_tick(
	struct kwl_server *server,
	uint64_t now)
{
	char text[RECORD_MARK_TEXT];
	const char *widest;
	uint64_t milliseconds;
	uint64_t seconds;
	int32_t time_width;
	int width;
	int saving;
	int shows;
	int differs;

	/* What the recording says of itself now. */
	milliseconds = 0U;
	saving = 0;
	shows = kwl_record_elapsed(now, &milliseconds, &saving);
	width = 0;
	time_width = 0;
	text[0] = '\0';
	if (shows) {
		/* The widest time of its form keeps the room, so that the mark does not move. */
		seconds = milliseconds / 1000U;
		kwl_record_time_text(seconds, text, sizeof(text));
		widest = "00:00";
		if (seconds >= 3600U)
			widest = "0:00:00";

		/* The dot, the gap and the time, with the padding. */
		time_width = glass_text_width(server, SIZE_BAR, widest);
		width = RECORD_MARK_PAD + RECORD_MARK_DOT + RECORD_MARK_GAP + time_width + RECORD_MARK_PAD;
	}

	/* Whether it says another time than before. */
	differs = strcmp(text, recording_mark.text);

	/* A mark that came, went or changed its width moves the status; else only its own box changes. */
	if (width != recording_mark.width) {
		recording_mark.width = width;
		recording_mark.places.placed = 0U;
		server->dirty = 1;
		printf("KWL RECORDING screen width=%d\n", width);
	} else if (width != 0 &&
	           (saving != recording_mark.saving ||
	            differs != 0)) {
		recording_mark_damage(server);
	}

	/* What it says now. */
	recording_mark.time_width = time_width;
	recording_mark.saving = saving;
	memcpy(recording_mark.text, text, sizeof(recording_mark.text));

	/* The next second of the file, while it grows. */
	if (!shows || saving)
		return UINT64_MAX;

	/* Succeeded: the next second's turn. */
	return now + 1000U - milliseconds % 1000U;
}

/* Draws again the mark's box on every output it was drawn on. */
static void
recording_mark_damage(
	struct kwl_server *server)
{
	unsigned slot;
	int32_t x;
	int32_t top;
	int placed;

	/* Every output it may have been drawn on. */
	for (slot = 0U; slot < KWL_PLANE_SLOTS; slot++) {
		placed = kwl_plane_placed(&recording_mark.places, slot, &x, &top);
		if (placed)
			kwl_damage_rect(server, x, top, x + recording_mark.width, top + KWL_GLASS_BAR);
	}
}

/*
 * Tells whether the bar of the pointer's output takes a press on the mark: a
 * desktop's, not under a dialog that takes every button, the bar not put
 * away by a fullscreen window.
 */
static int
recording_mark_reachable(
	struct kwl_server *server)
{
	struct kwl_object *cover;
	int showing;

	/* Only a desktop shown in windows. */
	if (server->greeter ||
	    server->locked ||
	    server->screen_off ||
	    !server->windowed)
		return 0;

	/* A dialog that takes every button. */
	showing = kwl_power_dialog_showing(server);
	if (showing)
		return 0;

	/* The pairing's window. */
	showing = kwl_bluetooth_ask_showing();
	if (showing)
		return 0;

	/* The plain look has a bar on the anchor alone. */
	if (!server->glass) {
		if (server->pointer_output != KWL_PLANE_ANCHOR)
			return 0;

		/* The bar is there only where nothing keeps it away. */
		showing = kwl_plain_bar_shown(server);

		/* Succeeded: whether that bar is there. */
		return showing;
	}

	/* A fullscreen window keeps the anchor's bar away; a head's bar stays. */
	if (server->pointer_output == KWL_PLANE_ANCHOR) {
		cover = kwl_glass_bar_cover(server);
		if (cover != NULL)
			return 0;
	}

	/* Succeeded: the bar takes it. */
	return 1;
}

/* Shows a mark while its streams run, and keeps it for the hold after they stopped. */
static void
recording_follow(
	unsigned bit,
	unsigned running,
	uint64_t *gone_at,
	uint64_t now)
{
	/* Running: it shows, with no end set. */
	if (running != 0U) {
		recording_view.shown |= bit;
		*gone_at = 0U;
		return;
	}

	/* A mark that does not show has nothing to end. */
	if ((recording_view.shown & bit) == 0U)
		return;

	/* Just stopped: it stays for the hold. */
	if (*gone_at == 0U) {
		*gone_at = now + RECORDING_HOLD_MS;
		return;
	}

	/* The hold is not over. */
	if (now < *gone_at)
		return;

	/* The hold is over: the mark goes. */
	recording_view.shown &= ~bit;
	*gone_at = 0U;
}

/* Gives the earliest time a held mark goes, or UINT64_MAX while none is held. */
static uint64_t
recording_next_time(
	void)
{
	uint64_t next;

	/* No mark held. */
	next = UINT64_MAX;

	/* The microphone's hold. */
	if (recording_view.microphone_gone_at != 0U)
		next = recording_view.microphone_gone_at;

	/* The sound's, when it ends first. */
	if (recording_view.sound_gone_at != 0U && recording_view.sound_gone_at < next)
		next = recording_view.sound_gone_at;

	/* Succeeded: when the next pass is needed. */
	return next;
}

/* Draws the red dot of the sound's recording about a centre. */
static void
recording_draw_dot(
	struct kwl_server *server,
	struct kwl_list *command,
	float centre,
	float middle)
{
	/* Red (#D93025), the same in either appearance. */
	static const float red[4] = { 0.851f, 0.188f, 0.145f, 1.0f };

	/* A round of the diameter. */
	glass_draw_solid(server, command, centre - RECORDING_DOT / 2.0f, middle - RECORDING_DOT / 2.0f, RECORDING_DOT, RECORDING_DOT, RECORDING_DOT / 2.0f, red);
}

/* Draws the orange microphone about a centre: the body, the stem and the base, centred up and down. */
static void
recording_draw_microphone(
	struct kwl_server *server,
	struct kwl_list *command,
	float centre,
	float middle)
{
	/* Orange (#E8710A), the same in either appearance. */
	static const float orange[4] = { 0.910f, 0.443f, 0.039f, 1.0f };
	float top;
	float stem_top;
	float base_top;

	/* The three parts stacked, their whole height about the middle. */
	top = middle - (RECORDING_BODY_HEIGHT + RECORDING_STEM_HEIGHT + RECORDING_BASE_HEIGHT) / 2.0f;
	stem_top = top + RECORDING_BODY_HEIGHT;
	base_top = stem_top + RECORDING_STEM_HEIGHT;

	/* The body, rounded at both ends. */
	glass_draw_solid(server, command, centre - RECORDING_BODY_WIDTH / 2.0f, top, RECORDING_BODY_WIDTH, RECORDING_BODY_HEIGHT, RECORDING_BODY_WIDTH / 2.0f, orange);

	/* The stem under it and the base it stands on. */
	glass_draw_solid(server, command, centre - RECORDING_STEM_WIDTH / 2.0f, stem_top, RECORDING_STEM_WIDTH, RECORDING_STEM_HEIGHT, 0.0f, orange);
	glass_draw_solid(server, command, centre - RECORDING_BASE_WIDTH / 2.0f, base_top, RECORDING_BASE_WIDTH, RECORDING_BASE_HEIGHT, RECORDING_BASE_HEIGHT / 2.0f, orange);
}
