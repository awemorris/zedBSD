/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system bar's recording mark.
 *
 * While a microphone's stream runs, an orange microphone shows at the left of
 * the status; while the sound being played is recorded, a red dot shows left
 * of it.  The counts are the sound service's (volume.c reads them): who
 * records is not told, and nothing here stops a recording.
 *
 * A mark stays for one second after its last stream stopped, so that a short
 * recording is seen.  A service that is gone, or that does not count its
 * recordings, shows no mark.  Only the event loop's thread runs this file.
 */

#include "kwl.h"
#include "glass.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <stdio.h>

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
	unsigned before;

	/* The counts as the sound service last told them. */
	kwl_volume_audio_state(&state);

	/* Each mark follows its own count. */
	before = recording_view.shown;
	recording_follow(KWL_RECORDING_MICROPHONE, state.captures, &recording_view.microphone_gone_at, now);
	recording_follow(KWL_RECORDING_SOUND, state.monitors, &recording_view.sound_gone_at, now);

	/* A mark that came or went is drawn in the next frame. */
	if (recording_view.shown != before) {
		server->dirty = 1;
		printf("KWL RECORDING marks=%u\n", recording_view.shown);
	}

	/* The pass in which the earliest held mark goes, or none. */
	next = recording_next_time();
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
