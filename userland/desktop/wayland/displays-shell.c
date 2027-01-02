/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The displays on the wire (ws113-p005; the design is
 * plan/ws113/phase005/phase.md): kl_system_displays_v1, made by the system
 * manager's get_displays (since its version 18) for a client of the
 * compositor's own user, and the built-in panel's light.
 *
 * Every displays object hears a snapshot when it is made and after every
 * change: an output event for each display connected (the desktop's
 * anchor, the heads of heads.c, and those shown nowhere: held back by the
 * limit of the displays shown at once, or kept off under a closed lid),
 * then done with the snapshot's serial and the mode.  An apply names the
 * serial it was made against; one that is not the last is stale and
 * changes nothing.  The choice itself is heads.c's kwl_displays_apply.
 *
 * The light of the built-in panel is libkeiland-backend's backlight (WS113
 * p013), opened the first time it is needed and shared with the lid's
 * (backend-host.c): while the lid holds the panel out, a light set is kept
 * for the opening instead.  The light chosen is kept in displays.conf
 * (D-STORE) and set again when a session starts (D-BRIGHT-BOOT); the
 * light keys move it by DISPLAYS_KEY_STEP (D-BRIGHT-KEY).  A session that
 * is not active (the login screen, a lock) may not change anything
 * (D-AUTH2).
 *
 * The system indicator's popup (status-display.c), which is the
 * compositor's own and closes on a lock, asks the same without an object:
 * the displays that show something, the panel's light and a display's
 * scale.  Its list of the displays is kept and made again only when what it
 * says may have changed, since a display's scale is read from the driver.
 *
 * A request's result says whether its choice was written to displays.conf;
 * the file I/O thread writes it (heads.c), so the result is held until the
 * writing that holds the choice is over, and, for a move of the output to
 * another display, until the move's first frame proves it.
 */

#include "kwl.h"
#include "compose.h"
#include "displays.h"
#include "netdisp.h"

#include "userland/desktop/libkeiland/system/kl-system-protocol.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The light keys (the evdev KEY_BRIGHTNESSDOWN and KEY_BRIGHTNESSUP), and how far one moves the light. */
#define DISPLAYS_KEY_DOWN	224U
#define DISPLAYS_KEY_UP		225U
#define DISPLAYS_KEY_STEP	5U

/* How long a result waits for the output's move to be proven (ms) before it is answered as applied. */
#define DISPLAYS_PENDING_MS	5000U

/*
 * How often the light kept is set at the start while the panel is being
 * lit, and how long after a busy answer (ms) it is set again.  A setting
 * that comes while the driver lights the panel waits there until it is lit.
 */
#define DISPLAYS_BOOT_LIGHT_TRIES	5U
#define DISPLAYS_BOOT_LIGHT_MS		500U

/* The longest output event: seven words, two strings and their lengths. */
#define DISPLAYS_EVENT_MAX	(7U * 4U + 4U + KL_SYSTEM_DISPLAY_KEY_MAX + 4U + KL_SYSTEM_DISPLAY_LABEL_MAX + 8U)

/*
 * The displays' own state: the snapshot's serial (moved at every change),
 * whether the light of the start was asked for, and how many times it was
 * set without its result being final (0: nothing of it is waited for).
 */
static struct {
	uint32_t serial;
	unsigned boot_light_done;
	unsigned boot_light_tries;
} displays_state;

/*
 * The popup's list of the displays and what it was made from: the
 * snapshot's serial, the output's scale, the anchor and whether its output
 * is open, the mode, the state of a trial of a resolution and whether a
 * game is shown.  The event loop's thread's alone.
 */
static struct {
	unsigned made;
	uint32_t serial;
	unsigned scale120;
	VkDisplayKHR anchor;
	unsigned open;
	unsigned mode;
	unsigned resolution;
	unsigned game;
	size_t count;
	struct kwl_display_brief list[KWL_COMPOSE_DISPLAYS];
} displays_briefs;

/*
 * A result held back (in the order held): the object (its going forgets
 * the result), its request, how it ended (applied), and whether the
 * choice was written; ticket is the writing of displays.conf it waits for
 * (0: none, written is final), moving says it waits for the first frame
 * of the output's move, since when.  Only the latest move is waited for:
 * a newer one answers the older as applied.
 */
struct displays_held {
	struct displays_held *next;
	struct kwl_object *object;
	uint32_t request;
	uint32_t applied;
	uint32_t written;
	uint64_t ticket;
	unsigned moving;
	uint64_t since_ms;
};

/* The results held back (struct displays_held), the event loop's thread's alone. */
static struct displays_held *displays_held_list;

/*
 * The timer of the result held for a move: armed for DISPLAYS_PENDING_MS
 * after it was held (the move's first frame never came: nothing was drawn,
 * or the output was moved again), disarmed when the move settles.  Readied
 * by the first hold; the event loop's thread's alone.
 */
static struct kwl_timer displays_pending_timer;

/* The timer of the start's light: armed after a busy answer, for its next setting; the event loop's thread's alone. */
static struct kwl_timer displays_boot_light_timer;

static void displays_snapshot(struct kwl_object *object);
static void displays_output(struct kwl_object *object, struct kwl_server *server, unsigned index);
static void displays_label(const char *key, char *label, size_t size);
static int displays_light_get(struct kwl_server *server, unsigned *percent);
static int displays_light_set(struct kwl_server *server, unsigned percent, int *saved);
static void displays_boot_light_set(void *context, struct kwl_timer *timer);
static int displays_apply_request(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int displays_brightness_request(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int displays_shown_request(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int displays_rotation_request(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int displays_touch_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static void displays_rotation(struct kwl_object *object, struct kwl_server *server, const char *key, unsigned anchor);
static int displays_resolution_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static void displays_modes(struct kwl_object *object, struct kwl_server *server, VkDisplayKHR display, const char *key);
static uint32_t displays_resolution_applied(int error);
static int displays_scale_request(struct kwl_object *object, const unsigned char *bytes, size_t size);
static void displays_scale(struct kwl_object *object, struct kwl_server *server, VkDisplayKHR display, const char *key);
static int displays_places(const char *text, struct kwl_display_config *wanted);
static void displays_result(struct kwl_object *object, uint32_t request, uint32_t applied, uint32_t saved);
static void displays_answer(struct kwl_object *object, VkDisplayKHR before, uint32_t request, uint32_t applied, int saved);
static void displays_hold(struct kwl_object *object, uint32_t request, uint32_t applied, int saved, unsigned moving);
static void displays_held_settle(void);
static int displays_active(struct kwl_server *server);
static int displays_string(const unsigned char *bytes, size_t size, size_t offset, size_t bound, const char **text, size_t *next);
static size_t displays_put_word(unsigned char *payload, size_t offset, uint32_t word);
static size_t displays_put_string(unsigned char *payload, size_t offset, const char *text);
static uint32_t displays_word(const unsigned char *bytes, size_t offset);
static void displays_pending_fired(void *context, struct kwl_timer *timer);
static int displays_briefs_stale(struct kwl_server *server);
static void displays_briefs_make(struct kwl_server *server);
static struct kwl_display_brief *displays_brief_add(const char *key, unsigned slot);

/*
 * Makes a displays object for a manager's get_displays (new id), and sends
 * it the snapshot.  Returns 0, or EPROTO.
 */
int
kwl_displays_create(
	struct kwl_object *manager,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *created;
	uint32_t id;

	/* The new object's ID. */
	if (size != 4U)
		return EPROTO;
	id = displays_word(bytes, 0U);

	/* The object, under the ID the client chose. */
	created = kwl_create(manager->client, id, KWL_SYSTEM_DISPLAYS, manager->version);
	if (created == NULL)
		return EPROTO;

	/* Its first snapshot. */
	displays_snapshot(created);
	printf("KWL DISPLAYS object client=%llu id=%u\n", (unsigned long long)manager->client->number, id);
	return 0;
}

/* Carries out a request of a displays object.  Returns 0, or EPROTO for a malformed one. */
int
kwl_displays_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_DISPLAYS_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	/* A choice applied. */
	if (opcode == KL_SYSTEM_DISPLAYS_APPLY) {
		error = displays_apply_request(object, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A light set. */
	if (opcode == KL_SYSTEM_DISPLAYS_SET_BRIGHTNESS) {
		error = displays_brightness_request(object, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A display turned off or on (since 19, ws113-p014). */
	if (opcode == KL_SYSTEM_DISPLAYS_SET_SHOWN && object->version >= KL_SYSTEM_SINCE_SHOWN) {
		error = displays_shown_request(object, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A display's angle chosen (since 34, ws217-p004). */
	if (opcode == KL_SYSTEM_DISPLAYS_SET_ROTATION && object->version >= KL_SYSTEM_SINCE_ROTATION) {
		error = displays_rotation_request(object, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A display's mode chosen, kept, put back or reset to its default (since 36). */
	if (opcode >= KL_SYSTEM_DISPLAYS_SET_RESOLUTION && opcode <= KL_SYSTEM_DISPLAYS_RESET_RESOLUTION) {
		if (object->version < KL_SYSTEM_SINCE_RESOLUTION)
			return EPROTO;
		error = displays_resolution_request(object, opcode, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A display's scale chosen (since 38). */
	if (opcode == KL_SYSTEM_DISPLAYS_SET_SCALE) {
		if (object->version < KL_SYSTEM_SINCE_SCALE)
			return EPROTO;
		error = displays_scale_request(object, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* A touch or pen device bound to a display, or the next touch listened for (since 34; ws217-p006 carries them out). */
	if (opcode == KL_SYSTEM_DISPLAYS_BIND_TOUCH || opcode == KL_SYSTEM_DISPLAYS_LISTEN_TOUCH) {
		if (object->version < KL_SYSTEM_SINCE_ROTATION)
			return EPROTO;
		error = displays_touch_request(object, opcode, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Network Display connect/disconnect requests (since 39). */
	if (opcode == KL_SYSTEM_DISPLAYS_CONNECT_NETWORK ||
	    opcode == KL_SYSTEM_DISPLAYS_DISCONNECT_NETWORK) {
		uint32_t request = 0U;
		const char *device_id = NULL;
		size_t next = 0U;
		int rc;
		if (object->version < KL_SYSTEM_SINCE_NETWORK_DISPLAY)
			return EPROTO;
		if (size < 8U)
			return EPROTO;
		request = displays_word(bytes, 0U);
		if (displays_string(bytes, size, 4U, 64U, &device_id, &next) != 0 ||
		    next != size)
			return EPROTO;
		if (opcode == KL_SYSTEM_DISPLAYS_CONNECT_NETWORK)
			rc = kwl_netdisp_connect(object->client->server, device_id);
		else
			rc = kwl_netdisp_disconnect(object->client->server, device_id);
		displays_result(object, request, rc == 0 ? 0U : 1U, 0U);
		return 0;
	}

	/* No other request. */
	return EPROTO;
}

/*
 * Settles the result held back for a move of the output, once the move
 * was proven or refused: a refused one is FAILED, the
 * choice not holding.  It is answered once its writing is over too.
 */
void
kwl_displays_move_settled(
	struct kwl_server *server,
	int failed)
{
	struct displays_held *held;

	/* Nothing waits for the move's time any more. */
	kwl_timer_disarm(&server->timers, &displays_pending_timer);

	/* Each result that waits for the move (one at most). */
	for (held = displays_held_list; held != NULL; held = held->next) {
		if (!held->moving)
			continue;

		/* How the move ended. */
		held->moving = 0U;
		if (failed)
			held->applied = KL_SYSTEM_RESULT_FAILED;
		printf("KWL DISPLAYS result held request=%u applied=%u\n", held->request, held->applied);
	}

	/* What waits for nothing more is answered. */
	displays_held_settle();
}

/*
 * Settles the results that waited for the writings of displays.conf up to
 * a ticket (heads.c, once the file I/O thread wrote it): written, or not
 * when the writing failed.
 */
void
kwl_displays_written(
	struct kwl_server *server,
	uint64_t ticket,
	int error)
{
	struct displays_held *held;

	UNUSED_PARAMETER(server);

	/* Each result whose choice this writing holds. */
	for (held = displays_held_list; held != NULL; held = held->next) {
		if (held->ticket == 0U || held->ticket > ticket)
			continue;

		/* Its writing is over. */
		held->ticket = 0U;
		held->written = 0U;
		if (error == 0)
			held->written = 1U;
	}

	/* What waits for nothing more is answered. */
	displays_held_settle();
}

/*
 * Answers a set_resolution or reset_resolution once its switch ended (0:
 * the new mode shows, in its trial; EIO: it could not be shown, the old
 * mode back), or at once with why it was refused.
 */
void
kwl_displays_resolution_answer(
	struct kwl_object *object,
	uint32_t request,
	int error)
{
	uint32_t applied;

	/* How it ended; nothing written (only a keep writes). */
	applied = displays_resolution_applied(error);
	printf("KWL DISPLAYS resolution answer client=%llu request=%u errno=%d applied=%u\n", (unsigned long long)object->client->number, request, error,
	    applied);
	displays_hold(object, request, applied, -1, 0U);
}

/*
 * Forgets the held results of a displays object that goes.
 */
void
kwl_displays_object_gone(
	struct kwl_object *object)
{
	struct displays_held **link;
	struct displays_held *held;

	/* Its trial of a mode, and an answer owed to it (output-resolution.c). */
	kwl_output_resolution_object_gone(object);

	/* Each result of the object leaves the list. */
	link = &displays_held_list;
	while (*link != NULL) {
		held = *link;
		if (held->object != object) {
			link = &held->next;
			continue;
		}

		/* Nobody to answer. */
		*link = held->next;
		free(held);
	}
}

/* Sends every displays object a new snapshot: the displays changed. */
void
kwl_displays_tell(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;

	/* A new serial for the new snapshot. */
	displays_state.serial++;

	/* Each displays object of every live client. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (object = client->objects; object != NULL; object = object->next) {
			if (object->kind != KWL_SYSTEM_DISPLAYS || object->dead)
				continue;
			displays_snapshot(object);
		}
	}
}

/*
 * Takes a light key (D-BRIGHT-KEY): the built-in panel's light down or up
 * by a step, kept in displays.conf, and every displays object told.
 * Returns 1 when the key was a light key, 0 otherwise.
 */
int
kwl_displays_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	unsigned percent;
	int saved;
	int error;

	/* Only the light keys, on their press. */
	if (key != DISPLAYS_KEY_DOWN && key != DISPLAYS_KEY_UP)
		return 0;
	if (state == 0U)
		return 1;

	/* The light now (or the one kept while the lid holds it out). */
	error = displays_light_get(server, &percent);
	if (error != 0) {
		printf("KWL DISPLAYS key light none error=%d\n", error);
		return 1;
	}

	/* A step down or up, within 0 to 100. */
	if (key == DISPLAYS_KEY_DOWN) {
		if (percent < DISPLAYS_KEY_STEP) {
			percent = 0U;
		} else {
			percent -= DISPLAYS_KEY_STEP;
		}
	} else {
		percent += DISPLAYS_KEY_STEP;
		if (percent > 100U)
			percent = 100U;
	}

	/* Set, kept and told. */
	error = displays_light_set(server, percent, &saved);
	printf("KWL DISPLAYS key light percent=%u error=%d saved=%d\n", percent, error, saved);
	if (error == 0)
		kwl_displays_tell(server);
	return 1;
}

/*
 * Sets the light displays.conf keeps once a session's first frame was
 * given (the panel is not lit by the driver before it, and is still being
 * lit after it: kwl_displays_light_done sets a refused light again); a
 * light not kept stays as the firmware left it.  A displays result held
 * back too long is answered by its timer.
 */
void
kwl_displays_tick(
	struct kwl_server *server)
{
	struct kwl_compose *compose;

	/* Once, in a session, after its first frame. */
	if (displays_state.boot_light_done || server->greeter)
		return;
	compose = server->compose;
	if (compose == NULL || !compose->config_loaded || server->frame == 0U)
		return;
	displays_state.boot_light_done = 1U;

	/* Only a light that was chosen. */
	if (!compose->config.has_brightness)
		return;

	/* Succeeded: the panel's light is asked for, and its result comes later. */
	displays_boot_light_set(server, NULL);
}

/*
 * Takes the result of a setting of the panel's light from the display
 * thread, and logs a failure.  While the start's light is waited for, a
 * panel not lit yet (EBUSY) has the light chosen last set again a moment
 * later, a few times at most; any other result ends that, also the one of
 * a light the user set meanwhile.
 */
void
kwl_displays_light_done(
	struct kwl_server *server,
	unsigned percent,
	int error)
{
	unsigned tries;

	/* A panel still being lit at the start: set again, unless the lid put it out meanwhile. */
	tries = displays_state.boot_light_tries;
	if (error == EBUSY && tries != 0U && tries < DISPLAYS_BOOT_LIGHT_TRIES && !server->backlight_out) {
		if (displays_boot_light_timer.fire == NULL)
			kwl_timer_init(&displays_boot_light_timer, "displays-boot-light", displays_boot_light_set);
		kwl_timer_set(server, &displays_boot_light_timer, kwl_milliseconds() + DISPLAYS_BOOT_LIGHT_MS);
		return;
	}

	/* The start's light ends with this result. */
	if (tries != 0U) {
		displays_state.boot_light_tries = 0U;
		kwl_timer_disarm(&server->timers, &displays_boot_light_timer);
		printf("KWL DISPLAYS boot light percent=%u error=%d tries=%u\n", percent, error, tries);
		return;
	}

	/* Another setting says only a failure. */
	if (error != 0)
		printf("KWL DISPLAYS light error=%d percent=%u\n", error, percent);
}

/*
 * Lists the displays that show something now for the system indicator's
 * popup, at most capacity of them, and returns how many: the connected
 * ones on the anchor's output or a head (not one turned off, unless the
 * anchor shows it), then the network's.  Nothing without the device.
 */
size_t
kwl_displays_briefs(
	struct kwl_server *server,
	struct kwl_display_brief *briefs,
	size_t capacity)
{
	size_t count;
	int stale;

	/* Without the device there is nothing to list. */
	if (server->compose == NULL)
		return 0U;

	/* Made again only when what it says may have changed. */
	stale = displays_briefs_stale(server);
	if (stale)
		displays_briefs_make(server);

	/* As many as the caller has room for. */
	count = displays_briefs.count;
	if (count > capacity)
		count = capacity;
	memcpy(briefs, displays_briefs.list, count * sizeof(briefs[0]));

	/* Succeeded: how many were written. */
	return count;
}

/*
 * Gives the built-in panel's light: the display thread's last reading, or
 * the one kept while the lid holds the panel out.  Returns 0, EAGAIN while
 * it is opened, or the error of having none.
 */
int
kwl_displays_light(
	struct kwl_server *server,
	unsigned *percent)
{
	int error;

	/* As the snapshot reads it. */
	error = displays_light_get(server, percent);
	return error;
}

/*
 * Sets the built-in panel's light as it is dragged (final 0: set, not
 * written) and at its end (final: set, written to displays.conf and told to
 * the displays objects).  Returns 0 or the error of having no light.
 */
int
kwl_displays_light_slide(
	struct kwl_server *server,
	unsigned percent,
	unsigned final)
{
	int saved;
	int error;

	/* Within the whole range. */
	if (percent > 100U)
		percent = 100U;

	/* On the way it is only set, or kept for the opening while the lid holds the panel out. */
	if (final == 0U) {
		if (server->backlight_out) {
			if (server->backlight_state == KWL_BACKLIGHT_NONE)
				return server->backlight_error;
			server->backlight_saved = percent;
			return 0;
		}

		/* Set by the display thread. */
		error = kwl_backlight_set(server, percent);
		return error;
	}

	/* At the end it is set and kept. */
	error = displays_light_set(server, percent, &saved);
	printf("KWL DISPLAYS popup light percent=%u error=%d saved=%d\n", percent, error, saved);
	if (error != 0)
		return error;
	kwl_displays_tell(server);

	/* Succeeded: the light is set and told. */
	return 0;
}

/*
 * Chooses a display's scale (in 120ths) by its key, as set_scale does: shown
 * at once, written for the monitor and told to the displays objects.
 * Returns 0 or kwl_output_scale_set's error.
 */
int
kwl_displays_choose_scale(
	struct kwl_server *server,
	const char *key,
	unsigned scale120)
{
	int saved;
	int error;

	/* The choice's writing goes on by itself. */
	error = kwl_output_scale_set(server, key, scale120, &saved);
	return error;
}

/* Sends an object the snapshot: an output event for each display connected, then done. */
static void
displays_snapshot(
	struct kwl_object *object)
{
	struct kwl_server *server;
	struct kwl_compose *compose;
	uint32_t words[2];
	unsigned index;

	/* Each display of the last enumeration. */
	server = object->client->server;
	compose = server->compose;
	if (compose != NULL) {
		for (index = 0U; index < compose->display_count; index++)
			displays_output(object, server, index);
		for (index = 0U; index < KWL_HEADS; index++) {
			const struct kwl_head *vh = &compose->heads[index];
			unsigned char vpayload[DISPLAYS_EVENT_MAX];
			size_t voff = 0U;
			if (!vh->open || !vh->virtual_rdp)
				continue;
			voff = displays_put_string(vpayload, voff, vh->name);
			voff = displays_put_string(vpayload, voff, "Network Display");
			voff = displays_put_word(vpayload, voff, (uint32_t)vh->x);
			voff = displays_put_word(vpayload, voff, (uint32_t)vh->y);
			voff = displays_put_word(vpayload, voff, vh->width);
			voff = displays_put_word(vpayload, voff, vh->height);
			voff = displays_put_word(vpayload, voff, vh->refresh);
			voff = displays_put_word(vpayload, voff, KL_SYSTEM_DISPLAY_SHOWN);
			voff = displays_put_word(vpayload, voff, 0U);
			(void)kwl_emit(object->client, object->id,
				       KL_SYSTEM_DISPLAYS_EVENT_OUTPUT, vpayload, voff);
		}
	}
	if (object->version >= KL_SYSTEM_SINCE_NETWORK_DISPLAY) {
		struct kwl_netdisp_info list[KWL_NETDISP_MAX];
		size_t ncount = kwl_netdisp_snapshot(server, list, KWL_NETDISP_MAX);
		size_t ni;
		for (ni = 0U; ni < ncount && ni < KWL_NETDISP_MAX; ni++) {
			unsigned char npayload[512];
			size_t noff = 0U;
			noff = displays_put_string(npayload, noff, list[ni].device_id);
			noff = displays_put_string(npayload, noff, list[ni].name);
			noff = displays_put_string(npayload, noff, list[ni].ip);
			noff = displays_put_string(npayload, noff, list[ni].fingerprint);
			noff = displays_put_word(npayload, noff, list[ni].width);
			noff = displays_put_word(npayload, noff, list[ni].height);
			noff = displays_put_word(npayload, noff, list[ni].scale120);
			noff = displays_put_word(npayload, noff, list[ni].state);
			(void)kwl_emit(object->client, object->id,
				       KL_SYSTEM_DISPLAYS_EVENT_NETWORK_DISPLAY,
				       npayload, noff);
		}
	}

	/* The serial and the mode close the snapshot. */
	words[0] = displays_state.serial;
	words[1] = KL_SYSTEM_DISPLAYS_EXTENDED;
	if (compose != NULL && compose->display_mode == KWL_DISPLAYS_MIRROR)
		words[1] = KL_SYSTEM_DISPLAYS_MIRROR;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_DONE, words, sizeof(words));
}

/* Sends an object one display's output event. */
static void
displays_output(
	struct kwl_object *object,
	struct kwl_server *server,
	unsigned index)
{
	struct kwl_compose *compose;
	const struct kwl_head *head;
	unsigned char payload[DISPLAYS_EVENT_MAX];
	char label[KL_SYSTEM_DISPLAY_LABEL_MAX];
	const char *key;
	VkDisplayKHR display;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	uint32_t flags;
	unsigned percent;
	unsigned slot;
	int32_t x;
	int32_t y;
	size_t offset;
	unsigned anchor;
	int internal;
	int place;
	int off;
	int error;

	/* The display, its key and its label. */
	compose = server->compose;
	display = compose->displays[index];
	key = compose->display_names[index];
	displays_label(key, label, sizeof(label));
	flags = 0U;
	internal = kwl_output_display_internal(server, display);
	if (internal)
		flags |= KL_SYSTEM_DISPLAY_INTERNAL;
	if ((compose->limited & ((uint32_t)1U << index)) != 0U)
		flags |= KL_SYSTEM_DISPLAY_LIMITED;
	off = kwl_displays_is_off(&compose->config, key);
	if (off)
		flags |= KL_SYSTEM_DISPLAY_OFF;

	/* Where it is and what it shows: the anchor's, a head's, or its own mode and the place kept for it. */
	x = 0;
	y = 0;
	width = 0U;
	height = 0U;
	refresh = 0U;
	head = NULL;
	for (slot = 0U; slot < KWL_HEADS; slot++) {
		if (compose->heads[slot].open && compose->heads[slot].display == display)
			head = &compose->heads[slot];
	}

	/* The anchor, a head, or a display shown nowhere. */
	if (display == compose->display && compose->output_open) {
		flags |= KL_SYSTEM_DISPLAY_ANCHOR | KL_SYSTEM_DISPLAY_SHOWN;
		x = compose->output_x;
		y = compose->output_y;
		width = server->pixel_width;
		height = server->pixel_height;
		refresh = server->refresh;
	} else if (head != NULL) {
		flags |= KL_SYSTEM_DISPLAY_SHOWN;
		x = head->x;
		y = head->y;
		width = head->pixel_width;
		height = head->pixel_height;
		refresh = head->refresh;
	} else {
		/* Shown nowhere: its own mode, at the place kept for it. */
		(void)kwl_compose_display_read(server, display, &width, &height, &refresh, NULL, 0U);
		place = kwl_displays_find(&compose->config, key);
		if (place >= 0) {
			x = compose->config.places[place].x;
			y = compose->config.places[place].y;
		}
	}

	/* The built-in panel's light, where the compositor can set it. */
	percent = 0U;
	if (internal) {
		error = displays_light_get(server, &percent);
		if (error == 0) {
			flags |= KL_SYSTEM_DISPLAY_BACKLIGHT;
		} else {
			percent = 0U;
		}
	}

	/* The event: key, label, place, size, refresh, flags and light. */
	offset = displays_put_string(payload, 0U, key);
	offset = displays_put_string(payload, offset, label);
	offset = displays_put_word(payload, offset, (uint32_t)x);
	offset = displays_put_word(payload, offset, (uint32_t)y);
	offset = displays_put_word(payload, offset, width);
	offset = displays_put_word(payload, offset, height);
	offset = displays_put_word(payload, offset, refresh);
	offset = displays_put_word(payload, offset, flags);
	offset = displays_put_word(payload, offset, percent);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_OUTPUT, payload, offset);

	/* Its angle after it, for an object that hears the angles (since 34, ws217-p004). */
	anchor = 0U;
	if ((flags & KL_SYSTEM_DISPLAY_ANCHOR) != 0U)
		anchor = 1U;
	if (object->version >= KL_SYSTEM_SINCE_ROTATION)
		displays_rotation(object, server, key, anchor);

	/* Its modes and its trial after them, for an object that hears them (since 36). */
	if (object->version >= KL_SYSTEM_SINCE_RESOLUTION)
		displays_modes(object, server, display, key);

	/* Its scale after them, for an object that hears it (since 38). */
	if (object->version >= KL_SYSTEM_SINCE_SCALE)
		displays_scale(object, server, display, key);
}

/*
 * Sends an object a display's mode events (the modes it offers) and its
 * resolution event (its trial, and why its mode cannot be chosen now).
 */
static void
displays_modes(
	struct kwl_object *object,
	struct kwl_server *server,
	VkDisplayKHR display,
	const char *key)
{
	struct kwl_resolution_mode offered[KL_SYSTEM_DISPLAY_MODES_MAX];
	unsigned char payload[DISPLAYS_EVENT_MAX];
	uint32_t remaining;
	unsigned count;
	unsigned index;
	unsigned state;
	unsigned why;
	size_t offset;

	/* The modes it offers, and why none can be chosen now. */
	count = kwl_output_resolution_offered(server, display, key, offered, KL_SYSTEM_DISPLAY_MODES_MAX, &why);

	/* Each mode, the larger first. */
	for (index = 0U; index < count; index++) {
		offset = displays_put_string(payload, 0U, key);
		offset = displays_put_word(payload, offset, offered[index].width);
		offset = displays_put_word(payload, offset, offered[index].height);
		offset = displays_put_word(payload, offset, offered[index].refresh_mhz);
		offset = displays_put_word(payload, offset, offered[index].flags);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_MODE, payload, offset);
	}

	/* Its trial, and why not. */
	kwl_output_resolution_report(server, key, &state, &remaining);
	offset = displays_put_string(payload, 0U, key);
	offset = displays_put_word(payload, offset, state);
	offset = displays_put_word(payload, offset, remaining);
	offset = displays_put_word(payload, offset, why);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_RESOLUTION, payload, offset);
}

/*
 * Sends an object a display's scale event: the scale it is shown at, the
 * user's choice, the default, its logical size, why its scale cannot be
 * chosen now, and the steps it offers (an array of words).
 */
static void
displays_scale(
	struct kwl_object *object,
	struct kwl_server *server,
	VkDisplayKHR display,
	const char *key)
{
	struct kwl_output_scale_state state;
	unsigned char payload[DISPLAYS_EVENT_MAX];
	unsigned index;
	size_t offset;

	/* What the display's scale is now. */
	kwl_output_scale_report(server, display, key, &state);

	/* The event: key, the scales, the logical size, why not, and the steps offered. */
	offset = displays_put_string(payload, 0U, key);
	offset = displays_put_word(payload, offset, state.current);
	offset = displays_put_word(payload, offset, state.chosen);
	offset = displays_put_word(payload, offset, state.recommended);
	offset = displays_put_word(payload, offset, state.width);
	offset = displays_put_word(payload, offset, state.height);
	offset = displays_put_word(payload, offset, state.why);
	offset = displays_put_word(payload, offset, (uint32_t)(state.offered_count * 4U));
	for (index = 0U; index < state.offered_count; index++)
		offset = displays_put_word(payload, offset, state.offered[index]);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_SCALE, payload, offset);
}

/*
 * Sends an object a display's rotation event (the angle the user chose)
 * and its rotations event (the angles it may take now, and why not).
 */
static void
displays_rotation(
	struct kwl_object *object,
	struct kwl_server *server,
	const char *key,
	unsigned anchor)
{
	unsigned char payload[DISPLAYS_EVENT_MAX];
	unsigned rotation;
	unsigned mask;
	unsigned why;
	size_t offset;

	/* What the compositor tells of the display's angle. */
	kwl_output_rotation_report(server, anchor, &rotation, &mask, &why);

	/* The angle chosen. */
	offset = displays_put_string(payload, 0U, key);
	offset = displays_put_word(payload, offset, rotation);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_ROTATION, payload, offset);

	/* The angles it may take, and why not. */
	offset = displays_put_string(payload, 0U, key);
	offset = displays_put_word(payload, offset, mask);
	offset = displays_put_word(payload, offset, why);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_ROTATIONS, payload, offset);
}

/*
 * Makes a display's label from its key (D-ID A2, "...:hdmi:B"): its
 * connector's kind and port ("HDMI B", "DisplayPort D"), "Built-in
 * display" for the panel, or the key itself (a virtual adapter's name).
 */
static void
displays_label(
	const char *key,
	char *label,
	size_t size)
{
	const char *port;
	const char *found;

	/* The port: the key's last part. */
	port = strrchr(key, ':');
	if (port == NULL) {
		(void)snprintf(label, size, "%s", key);
		return;
	}

	/* After its colon. */
	port++;

	/* The built-in panel. */
	found = strstr(key, ":edp:");
	if (found != NULL) {
		(void)snprintf(label, size, "Built-in display");
		return;
	}

	/* An HDMI or a DisplayPort connector. */
	found = strstr(key, ":hdmi:");
	if (found != NULL) {
		(void)snprintf(label, size, "HDMI %s", port);
		return;
	}

	/* A DisplayPort connector. */
	found = strstr(key, ":dp:");
	if (found != NULL) {
		(void)snprintf(label, size, "DisplayPort %s", port);
		return;
	}

	/* Succeeded: the key itself. */
	(void)snprintf(label, size, "%s", key);
}

/* Tells whether the popup's list of the displays may say something else by now. */
static int
displays_briefs_stale(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	unsigned game;

	/* Never made, or the displays or their snapshot changed. */
	compose = server->compose;
	if (!displays_briefs.made || displays_briefs.serial != displays_state.serial)
		return 1;

	/* The anchor's output, its scale or the mode changed. */
	if (displays_briefs.scale120 != server->scale120 ||
	    displays_briefs.anchor != compose->display ||
	    displays_briefs.open != compose->output_open ||
	    displays_briefs.mode != compose->display_mode)
		return 1;

	/* A trial of a resolution or a game came or went, which keep a scale from being chosen. */
	game = server->scanout != NULL;
	if (displays_briefs.resolution != (unsigned)compose->resolution.state ||
	    displays_briefs.game != game)
		return 1;

	/* Succeeded: it stands. */
	return 0;
}

/* Makes the popup's list of the displays, asking the scale of each that shows something. */
static void
displays_briefs_make(
	struct kwl_server *server)
{
	struct kwl_output_scale_state state;
	struct kwl_display_brief *brief;
	struct kwl_compose *compose;
	const struct kwl_head *head;
	const char *panel;
	const char *key;
	VkDisplayKHR display;
	unsigned index;
	unsigned slot;
	unsigned step;
	int anchor;
	int off;

	/* What the list is made from. */
	compose = server->compose;
	displays_briefs.made = 1U;
	displays_briefs.serial = displays_state.serial;
	displays_briefs.scale120 = server->scale120;
	displays_briefs.anchor = compose->display;
	displays_briefs.open = compose->output_open;
	displays_briefs.mode = compose->display_mode;
	displays_briefs.resolution = (unsigned)compose->resolution.state;
	displays_briefs.game = server->scanout != NULL;
	displays_briefs.count = 0U;

	/* Each connected display that the anchor's output or a head shows. */
	for (index = 0U; index < compose->display_count; index++) {
		display = compose->displays[index];
		key = compose->display_names[index];

		/* The anchor's output, or the head that shows it. */
		anchor = display == compose->display && compose->output_open;
		slot = KWL_PLANE_SLOTS;
		if (anchor)
			slot = KWL_PLANE_ANCHOR;
		for (step = 0U; step < KWL_HEADS && slot == KWL_PLANE_SLOTS; step++) {
			head = &compose->heads[step];
			if (head->open && !head->lost && !head->virtual_rdp && head->display == display)
				slot = step + 1U;
		}
		if (slot == KWL_PLANE_SLOTS)
			continue;

		/* One turned off is left out, unless the desktop is on it still. */
		off = kwl_displays_is_off(&compose->config, key);
		if (off && !anchor)
			continue;

		/* Its label: the built-in panel's in the user's language. */
		brief = displays_brief_add(key, slot);
		if (brief == NULL)
			break;
		panel = strstr(key, ":edp:");
		if (panel != NULL) {
			(void)snprintf(brief->label, sizeof(brief->label), "%s", kl_tr("Built-in display"));
		} else {
			displays_label(key, brief->label, sizeof(brief->label));
		}
		brief->internal = (unsigned)kwl_output_display_internal(server, display);

		/* Its scale, the steps it offers and why they cannot be chosen. */
		kwl_output_scale_report(server, display, key, &state);
		brief->why = state.why;
		brief->current = state.current;
		brief->scale = kwl_scale_percent(state.current);
		brief->offered_count = state.offered_count;
		for (step = 0U; step < state.offered_count && step < KWL_SCALE_STEPS; step++)
			brief->offered[step] = state.offered[step];
	}

	/* Then the network's displays, whose scale is not chosen here. */
	for (index = 0U; index < KWL_HEADS; index++) {
		head = &compose->heads[index];
		if (!head->open || !head->virtual_rdp)
			continue;
		brief = displays_brief_add(head->name, index + 1U);
		if (brief == NULL)
			break;
		(void)snprintf(brief->label, sizeof(brief->label), "%s", kl_tr("Network Display"));
		brief->why = KWL_SCALE_WHY_FIXED;
		brief->current = head->scale120;
		brief->scale = kwl_scale_percent(head->scale120);
	}
}

/* Adds an empty entry of a key and a slot to the popup's list; NULL when it is full. */
static struct kwl_display_brief *
displays_brief_add(
	const char *key,
	unsigned slot)
{
	struct kwl_display_brief *brief;

	/* No room past the displays there can be. */
	if (displays_briefs.count >= KWL_COMPOSE_DISPLAYS)
		return NULL;

	/* The next entry, empty but for what it is. */
	brief = &displays_briefs.list[displays_briefs.count++];
	memset(brief, 0, sizeof(*brief));
	brief->key = key;
	brief->slot = slot;

	/* Succeeded: the entry. */
	return brief;
}

/* Reads the panel's light (the display thread's last reading): the one kept for the opening while the lid holds the panel out. */
static int
displays_light_get(
	struct kwl_server *server,
	unsigned *percent)
{
	unsigned now;
	int error;

	/* The light, as the display thread last read it. */
	error = kwl_backlight_get(server, &now);
	if (error != 0)
		return error;

	/* Kept while the lid holds it out. */
	if (server->backlight_out) {
		*percent = server->backlight_saved;
		return 0;
	}

	/* Succeeded: the light. */
	*percent = now;
	return 0;
}

/*
 * Sets the panel's light (kept for the opening while the lid holds it
 * out; else set by the display thread, whose failure is logged) and keeps
 * it in displays.conf; *saved is 0 or the error of writing it.  Returns 0
 * or the error of the light's open (none).
 */
static int
displays_light_set(
	struct kwl_server *server,
	unsigned percent,
	int *saved)
{
	struct kwl_display_config wanted;
	int error;

	/* Kept for the opening, or set by the display thread (a failure is logged there). */
	*saved = 0;
	if (server->backlight_out) {
		if (server->backlight_state == KWL_BACKLIGHT_NONE)
			return server->backlight_error;
		server->backlight_saved = percent;
	} else {
		error = kwl_backlight_set(server, percent);
		if (error != 0)
			return error;
	}

	/* Kept in the choice and written, with the rest of the choice unchanged. */
	if (server->compose != NULL) {
		wanted = server->compose->config;
		wanted.mode = server->compose->display_mode;
		wanted.has_brightness = 1U;
		wanted.brightness = percent;
		server->compose->config.has_brightness = 1U;
		server->compose->config.brightness = percent;
		error = kwl_displays_apply(server, &wanted, saved);
		if (error != 0)
			*saved = error;
	}

	/* Succeeded: the light is set. */
	return 0;
}

/*
 * Asks the display thread to set the start's light: the one chosen last,
 * as displays.conf keeps it.  Called with the server, at the start and by
 * the timer (timer, not used) after a busy answer.
 */
static void
displays_boot_light_set(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;
	unsigned percent;
	int error;

	UNUSED_PARAMETER(timer);

	/* The choice it is read from. */
	server = context;
	if (server->compose == NULL)
		return;
	percent = server->compose->config.brightness;

	/* While the lid holds the panel out, it is kept for the opening. */
	if (server->backlight_out) {
		displays_state.boot_light_tries = 0U;
		server->backlight_saved = percent;
		return;
	}

	/* Set; a machine without a light the compositor may set ends it. */
	displays_state.boot_light_tries++;
	error = kwl_backlight_set(server, percent);
	if (error != 0)
		kwl_displays_light_done(server, percent, error);
}

/* Carries out an apply(request, serial, mode, places). */
static int
displays_apply_request(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	VkDisplayKHR before;
	struct kwl_display_config wanted;
	const char *places;
	uint32_t request;
	uint32_t serial;
	uint32_t mode;
	size_t next;
	int active;
	int saved;
	int error;

	/* The request's words and places. */
	if (size < 16U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	serial = displays_word(bytes, 4U);
	mode = displays_word(bytes, 8U);
	error = displays_string(bytes, size, 12U, KL_SYSTEM_DISPLAY_PLACES_MAX, &places, &next);
	if (error != 0 || next != size)
		return EPROTO;

	/* Only an active session changes the displays (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* A choice made against the last snapshot. */
	if (server->compose == NULL) {
		displays_result(object, request, KL_SYSTEM_RESULT_UNAVAILABLE, 0U);
		return 0;
	}

	/* A snapshot that is no longer the last changes nothing. */
	if (serial != displays_state.serial) {
		printf("KWL DISPLAYS apply stale serial=%u now=%u\n", serial, displays_state.serial);
		displays_result(object, request, KL_SYSTEM_RESULT_STALE, 0U);
		return 0;
	}

	/* The mode of the two, and the places it names. */
	if (mode != KL_SYSTEM_DISPLAYS_EXTENDED && mode != KL_SYSTEM_DISPLAYS_MIRROR) {
		displays_result(object, request, KL_SYSTEM_RESULT_INVALID, 0U);
		return 0;
	}

	/* The choice now, with the mode and the places asked for. */
	wanted = server->compose->config;
	wanted.mode = KWL_DISPLAYS_EXTENDED;
	if (mode == KL_SYSTEM_DISPLAYS_MIRROR)
		wanted.mode = KWL_DISPLAYS_MIRROR;
	error = displays_places(places, &wanted);
	if (error != 0) {
		displays_result(object, request, KL_SYSTEM_RESULT_INVALID, 0U);
		return 0;
	}

	/* Applied (heads.c tells every object the new snapshot), or refused with nothing changed. */
	before = server->compose->display;
	error = kwl_displays_apply(server, &wanted, &saved);
	printf("KWL DISPLAYS apply client=%llu mode=%u error=%d saved=%d\n", (unsigned long long)object->client->number, mode, error, saved);
	if (error != 0) {
		displays_result(object, request, KL_SYSTEM_RESULT_INVALID, 0U);
		return 0;
	}

	/* Succeeded: applied, answered once written (and once the output's move is proven). */
	displays_answer(object, before, request, KL_SYSTEM_RESULT_OK, saved);
	return 0;
}

/* Carries out a set_brightness(request, key, percent). */
static int
displays_brightness_request(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	struct kwl_compose *compose;
	const char *key;
	uint32_t request;
	uint32_t percent;
	unsigned index;
	size_t next;
	int internal;
	int active;
	int differs;
	int saved;
	int error;

	/* The request's words and key. */
	if (size < 12U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	error = displays_string(bytes, size, 4U, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0 || next + 4U != size)
		return EPROTO;
	percent = displays_word(bytes, next);

	/* Only an active session changes the light (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* A light within 0 to 100. */
	if (percent > 100U) {
		displays_result(object, request, KL_SYSTEM_RESULT_INVALID, 0U);
		return 0;
	}

	/* The display named must be the built-in panel. */
	compose = server->compose;
	internal = 0;
	if (compose != NULL) {
		for (index = 0U; index < compose->display_count; index++) {
			differs = strcmp(compose->display_names[index], key);
			if (differs != 0)
				continue;
			internal = kwl_output_display_internal(server, compose->displays[index]);
			break;
		}
	}

	/* Another display has no light the compositor sets. */
	if (!internal) {
		displays_result(object, request, KL_SYSTEM_RESULT_UNSUPPORTED, 0U);
		return 0;
	}

	/* Set and kept; a machine without a light the compositor may set does not have it. */
	error = displays_light_set(server, percent, &saved);
	printf("KWL DISPLAYS light client=%llu percent=%u error=%d saved=%d\n", (unsigned long long)object->client->number, percent, error, saved);
	if (error != 0) {
		displays_result(object, request, KL_SYSTEM_RESULT_UNSUPPORTED, 0U);
		return 0;
	}

	/* Succeeded: set, answered once written (the snapshot went with the apply). */
	displays_hold(object, request, KL_SYSTEM_RESULT_OK, saved, 0U);
	return 0;
}

/* Carries out a set_shown(request, key, shown) (ws113-p014). */
static int
displays_shown_request(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	VkDisplayKHR before;
	const char *key;
	uint32_t request;
	uint32_t shown;
	uint32_t applied;
	size_t next;
	int active;
	int saved;
	int error;

	/* The request's words and key. */
	if (size < 12U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	error = displays_string(bytes, size, 4U, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0 || next + 4U != size)
		return EPROTO;
	shown = displays_word(bytes, next);

	/* Only an active session turns a display off or on (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* Turned off or on (heads.c), and the answer. */
	before = VK_NULL_HANDLE;
	if (server->compose != NULL)
		before = server->compose->display;
	error = kwl_displays_set_shown(server, key, shown != 0U, &saved);
	printf("KWL DISPLAYS shown client=%llu key=%s shown=%u error=%d saved=%d\n", (unsigned long long)object->client->number, key, shown, error, saved);
	switch (error) {
	case 0:
		applied = KL_SYSTEM_RESULT_OK;
		break;
	case EINVAL:
		applied = KL_SYSTEM_RESULT_INVALID;
		break;
	case ENOENT:
		applied = KL_SYSTEM_RESULT_UNAVAILABLE;
		break;
	default:
		applied = KL_SYSTEM_RESULT_FAILED;
		break;
	}

	/* Succeeded: answered, once written when it changed the choice. */
	if (error != 0)
		saved = error;
	displays_answer(object, before, request, applied, saved);
	return 0;
}

/*
 * Carries out a set_rotation(request, key, rotation) (ws217-p004): the
 * angle of the desktop's anchor chosen, shown at once and kept
 * (output-rotate.c); another display connected is not turned until a
 * head's angle (ws217-p005).
 */
static int
displays_rotation_request(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	struct kwl_compose *compose;
	const char *key;
	uint32_t request;
	uint32_t rotation;
	uint32_t applied;
	unsigned shown;
	unsigned index;
	size_t next;
	int connected;
	int differs;
	int active;
	int saved;
	int error;

	/* The request's words and key. */
	if (size < 12U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	error = displays_string(bytes, size, 4U, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0 || next + 4U != size)
		return EPROTO;
	rotation = displays_word(bytes, next);

	/* Only an active session turns a display (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* Whether the key names a display connected. */
	compose = server->compose;
	connected = 0;
	if (compose != NULL) {
		for (index = 0U; index < compose->display_count; index++) {
			differs = strcmp(compose->display_names[index], key);
			if (differs == 0)
				connected = 1;
		}
	}

	/* The anchor's angle chosen; another display connected cannot be turned yet; a key not connected is not found. */
	saved = -1;
	shown = 0U;
	error = ENOENT;
	if (connected) {
		error = ENOTSUP;
		differs = strcmp(compose->display_name, key);
		if (differs == 0)
			error = kwl_output_select_rotation(server, KWL_PLANE_ANCHOR, rotation, &shown, &saved);
	}
	printf("KWL DISPLAYS rotation client=%llu key=%s rotation=%u error=%d applied=%u saved=%d\n", (unsigned long long)object->client->number, key,
	    rotation, error, shown, saved);

	/* The answer for each outcome. */
	switch (error) {
	case 0:
		applied = KL_SYSTEM_RESULT_OK;
		break;
	case EINVAL:
		applied = KL_SYSTEM_RESULT_INVALID;
		break;
	case ENOTSUP:
		applied = KL_SYSTEM_RESULT_UNSUPPORTED;
		break;
	case ENOENT:
		applied = KL_SYSTEM_RESULT_UNAVAILABLE;
		break;
	default:
		applied = KL_SYSTEM_RESULT_FAILED;
		break;
	}

	/* Succeeded: answered, once written when the choice was given to the file. */
	if (error != 0)
		saved = error;
	displays_hold(object, request, applied, saved, 0U);
	return 0;
}

/*
 * Carries out a set_resolution(request, key, width, height, refresh_mhz),
 * keep_resolution(request, key), revert_resolution(request, key) or
 * reset_resolution(request, key): the trial of a mode (output-resolution.c).
 * A set or a reset is answered when its switch ends; the others at once.
 * Returns 0, or EPROTO for a malformed one.
 */
static int
displays_resolution_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	const char *key;
	uint32_t request;
	uint32_t width;
	uint32_t height;
	uint32_t refresh;
	size_t next;
	int active;
	int saved;
	int error;

	/* The request's number and key, and a set's mode. */
	if (size < 8U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	error = displays_string(bytes, size, 4U, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0)
		return EPROTO;
	width = 0U;
	height = 0U;
	refresh = 0U;
	if (opcode == KL_SYSTEM_DISPLAYS_SET_RESOLUTION) {
		if (next + 12U != size)
			return EPROTO;
		width = displays_word(bytes, next);
		height = displays_word(bytes, next + 4U);
		refresh = displays_word(bytes, next + 8U);
	} else if (next != size) {
		return EPROTO;
	}

	/* Only an active session changes a display (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* What is asked. */
	saved = -1;
	switch (opcode) {
	case KL_SYSTEM_DISPLAYS_SET_RESOLUTION:
		error = kwl_output_resolution_set(server, object, request, key, width, height, refresh, 0U);
		break;
	case KL_SYSTEM_DISPLAYS_RESET_RESOLUTION:
		error = kwl_output_resolution_set(server, object, request, key, 0U, 0U, 0U, 1U);
		break;
	case KL_SYSTEM_DISPLAYS_KEEP_RESOLUTION:
		error = kwl_output_resolution_keep(server, key, &saved);
		break;
	default:
		error = kwl_output_resolution_revert(server, key);
		break;
	}
	printf("KWL DISPLAYS resolution client=%llu opcode=%u key=%s mode=%ux%u@%u errno=%d saved=%d\n", (unsigned long long)object->client->number,
	    opcode, key, width, height, refresh, error, saved);

	/* A set or a reset under way is answered when its switch ends. */
	if (error == 0 && (opcode == KL_SYSTEM_DISPLAYS_SET_RESOLUTION || opcode == KL_SYSTEM_DISPLAYS_RESET_RESOLUTION))
		return 0;

	/* Succeeded: answered now, a keep once its writing is over. */
	if (error != 0)
		saved = error;
	displays_hold(object, request, displays_resolution_applied(error), saved, 0U);
	return 0;
}

/* Gives the result of a mode's request for its errno. */
static uint32_t
displays_resolution_applied(
	int error)
{
	/* Each outcome. */
	switch (error) {
	case 0:
		return KL_SYSTEM_RESULT_OK;
	case ENOTSUP:
		return KL_SYSTEM_RESULT_UNSUPPORTED;
	case EBUSY:
		return KL_SYSTEM_RESULT_BUSY;
	case ENOSPC:
		return KL_SYSTEM_RESULT_NO_ROOM;
	case ENODEV:
		return KL_SYSTEM_RESULT_UNAVAILABLE;
	case EINVAL:
	case ENOENT:
		return KL_SYSTEM_RESULT_INVALID;
	default:
		break;
	}

	/* Succeeded: any other is a failure (the old mode is back). */
	return KL_SYSTEM_RESULT_FAILED;
}

/*
 * Carries out a set_scale(request, key, scale): the display's scale in
 * 120ths (0: the default), applied at once and written for its monitor
 * (output-scale.c).  The answer waits for the writing.  Returns 0, or
 * EPROTO for a malformed one.
 */
static int
displays_scale_request(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	const char *key;
	uint32_t request;
	uint32_t scale;
	size_t next;
	int active;
	int saved;
	int error;

	/* The request's words and key. */
	if (size < 12U)
		return EPROTO;
	request = displays_word(bytes, 0U);
	error = displays_string(bytes, size, 4U, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0 || next + 4U != size)
		return EPROTO;
	scale = displays_word(bytes, next);

	/* Only an active session changes a display (D-AUTH2). */
	server = object->client->server;
	active = displays_active(server);
	if (!active) {
		displays_result(object, request, KL_SYSTEM_RESULT_DENIED, 0U);
		return 0;
	}

	/* The scale chosen, and shown. */
	error = kwl_output_scale_set(server, key, scale, &saved);
	printf("KWL DISPLAYS scale client=%llu key=%s scale=%u errno=%d saved=%d\n", (unsigned long long)object->client->number, key, scale, error,
	    saved);

	/* Succeeded: answered, once written when the choice was given to the file. */
	if (error != 0)
		saved = error;
	displays_hold(object, request, displays_resolution_applied(error), saved, 0U);
	return 0;
}

/*
 * Answers a bind_touch(request, identity, key) or a listen_touch(request,
 * key) as unsupported: the binding of the touch and pen devices to the
 * displays is ws217-p006's.
 */
static int
displays_touch_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	const char *identity;
	const char *key;
	uint32_t request;
	size_t next;
	int error;

	/* The request's number. */
	if (size < 8U)
		return EPROTO;
	request = displays_word(bytes, 0U);

	/* A bind's identity, then the key both name. */
	next = 4U;
	identity = "";
	if (opcode == KL_SYSTEM_DISPLAYS_BIND_TOUCH) {
		error = displays_string(bytes, size, next, KL_SYSTEM_TOUCH_IDENTITY_MAX, &identity, &next);
		if (error != 0)
			return EPROTO;
	}
	error = displays_string(bytes, size, next, KL_SYSTEM_DISPLAY_KEY_MAX, &key, &next);
	if (error != 0 || next != size)
		return EPROTO;

	/* Succeeded: not in this compositor yet. */
	printf("KWL DISPLAYS touch client=%llu opcode=%u identity=%s key=%s unsupported\n", (unsigned long long)object->client->number, opcode, identity,
	    key);
	displays_result(object, request, KL_SYSTEM_RESULT_UNSUPPORTED, 0U);
	return 0;
}

/* Reads an apply's places ("KEY X Y" lines) into the choice; returns 0, or EINVAL for a line that is not one. */
static int
displays_places(
	const char *text,
	struct kwl_display_config *wanted)
{
	char line[KL_SYSTEM_DISPLAY_KEY_MAX + 32U];
	char key[KWL_DISPLAYS_KEY];
	const char *end;
	size_t length;
	int32_t x;
	int32_t y;
	int error;

	/* Each line in turn. */
	while (*text != '\0') {
		/* The line, without its end. */
		end = strchr(text, '\n');
		if (end == NULL)
			end = text + strlen(text);
		length = (size_t)(end - text);

		/* An empty line says nothing; a line too long is not a place. */
		if (length != 0U) {
			if (length >= sizeof(line))
				return EINVAL;
			memcpy(line, text, length);
			line[length] = '\0';
			error = kwl_displays_parse_place(line, key, sizeof(key), &x, &y);
			if (error != 0)
				return error;
			error = kwl_displays_set(wanted, key, x, y);
			if (error != 0)
				return error;
		}

		/* The next line. */
		text = end;
		if (*text == '\n')
			text++;
	}

	/* Succeeded: the places are in the choice. */
	return 0;
}

/*
 * Answers a request that changed the displays (saved: 0 when its choice
 * was given to displays.conf, else why not): once its writing is over,
 * and, when it moved the output to another display (from `before`), once
 * the move's first frame tells whether the move holds.
 */
static void
displays_answer(
	struct kwl_object *object,
	VkDisplayKHR before,
	uint32_t request,
	uint32_t applied,
	int saved)
{
	struct kwl_compose *compose;
	struct kwl_server *server;
	unsigned moving;

	/* Only an applied change that moved the output waits for the move's first frame. */
	server = object->client->server;
	compose = server->compose;
	moving = 0U;
	if (applied == KL_SYSTEM_RESULT_OK && compose != NULL && compose->switch_proving && compose->display != before)
		moving = 1U;

	/* Answered, or held back. */
	displays_hold(object, request, applied, saved, moving);
}

/*
 * Holds a result back until what it waits for is over: the writing of
 * displays.conf that holds its choice (saved 0; any other saved is not
 * written) and the output's move (moving).  A result that waits for
 * neither is answered at once.
 */
static void
displays_hold(
	struct kwl_object *object,
	uint32_t request,
	uint32_t applied,
	int saved,
	unsigned moving)
{
	struct displays_held **link;
	struct displays_held *held;
	uint64_t ticket;
	uint32_t written;
	int settled;
	int error;

	/* The writing it waits for, unless it is over already or none was given. */
	ticket = 0U;
	written = 0U;
	if (saved == 0) {
		ticket = kwl_heads_config_ticket();
		settled = kwl_heads_config_settled(ticket, &error);
		if (settled) {
			ticket = 0U;
			if (error == 0)
				written = 1U;
		}
	}

	/* Waiting for nothing: answered now. */
	if (ticket == 0U && !moving) {
		displays_result(object, request, applied, written);
		return;
	}

	/* An older result held for a move is settled first, as applied. */
	if (moving)
		kwl_displays_move_settled(object->client->server, 0);

	/* The record; without memory the result is answered now, not written yet. */
	held = calloc(1U, sizeof(*held));
	if (held == NULL) {
		printf("KWL DISPLAYS result request=%u answered unheld errno=%d\n", request, ENOMEM);
		displays_result(object, request, applied, written);
		return;
	}

	/* What it waits for. */
	held->object = object;
	held->request = request;
	held->applied = applied;
	held->written = written;
	held->ticket = ticket;
	held->moving = moving;
	held->since_ms = kwl_milliseconds();

	/* A move's result is settled as applied when its first frame does not come in time. */
	if (moving) {
		if (displays_pending_timer.fire == NULL)
			kwl_timer_init(&displays_pending_timer, "displays-pending", displays_pending_fired);
		kwl_timer_set(object->client->server, &displays_pending_timer, held->since_ms + DISPLAYS_PENDING_MS);
	}

	/* Kept after the results held before. */
	link = &displays_held_list;
	while (*link != NULL)
		link = &(*link)->next;
	*link = held;

	/* Logged for the tests. */
	printf("KWL DISPLAYS result held request=%u ticket=%llu move=%u\n", request, (unsigned long long)ticket, moving);
}

/* Answers, in the order held, every held result that waits for nothing more. */
static void
displays_held_settle(void)
{
	struct displays_held **link;
	struct displays_held *held;

	/* Each held result in its order. */
	link = &displays_held_list;
	while (*link != NULL) {
		held = *link;
		if (held->ticket != 0U || held->moving) {
			link = &held->next;
			continue;
		}

		/* Answered, and gone from the list. */
		*link = held->next;
		displays_result(held->object, held->request, held->applied, held->written);
		free(held);
	}
}

/* Sends an object a request's result. */
static void
displays_result(
	struct kwl_object *object,
	uint32_t request,
	uint32_t applied,
	uint32_t saved)
{
	uint32_t words[3];

	/* The request's number, how it ended, whether it was written. */
	words[0] = request;
	words[1] = applied;
	words[2] = saved;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_DISPLAYS_EVENT_RESULT, words, sizeof(words));
}

/* Tells whether the session is active: not the login screen, not locked (D-AUTH2). */
static int
displays_active(
	struct kwl_server *server)
{
	/* The login screen and a lock change nothing. */
	if (server->greeter)
		return 0;
	if (server->locked)
		return 0;

	/* Succeeded: the session is active. */
	return 1;
}

/* Reads a string argument of at most `bound` bytes with its NUL at `offset`; returns 0 or EPROTO. */
static int
displays_string(
	const unsigned char *bytes,
	size_t size,
	size_t offset,
	size_t bound,
	const char **text,
	size_t *next)
{
	uint32_t length;
	size_t padded;
	size_t actual;

	/* Its length word. */
	if (offset + 4U > size)
		return EPROTO;
	length = displays_word(bytes, offset);
	if (length == 0U || length > bound)
		return EPROTO;

	/* Its bytes, padded to a word, ending with its NUL. */
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	if (offset + 4U + padded > size)
		return EPROTO;
	if (bytes[offset + 4U + length - 1U] != '\0')
		return EPROTO;
	*text = (const char *)bytes + offset + 4U;
	actual = strlen(*text);
	if (actual + 1U != length)
		return EPROTO;

	/* Succeeded: the text and what follows it. */
	*next = offset + 4U + padded;
	return 0;
}

/* Puts a word in a payload; returns the offset after it. */
static size_t
displays_put_word(
	unsigned char *payload,
	size_t offset,
	uint32_t word)
{
	/* The word, as the wire carries it. */
	memcpy(payload + offset, &word, sizeof(word));
	return offset + sizeof(word);
}

/* Puts a string (its length, its bytes and NUL, padded to a word) in a payload; returns the offset after it. */
static size_t
displays_put_string(
	unsigned char *payload,
	size_t offset,
	const char *text)
{
	uint32_t length;
	size_t padded;

	/* The length with the NUL, the bytes, and zeros to the word. */
	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(payload + offset, &length, sizeof(length));
	memset(payload + offset + 4U, 0, padded);
	memcpy(payload + offset + 4U, text, length);
	return offset + 4U + padded;
}

/* Reads a word of a request. */
static uint32_t
displays_word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* The bytes may not be aligned. */
	memcpy(&word, bytes + offset, sizeof(word));
	return word;
}

/*
 * A move's result waited too long (its first frame never came: nothing was
 * drawn, or the output was moved again): it is settled as the choice
 * applied.
 */
static void
displays_pending_fired(
	void *context,
	struct kwl_timer *timer)
{
	UNUSED_PARAMETER(timer);

	/* Settled as applied (nothing when the move settled meanwhile). */
	kwl_displays_move_settled(context, 0);
}
