/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * kl_input_mode_v1: a client that asks for it
 * (kl_input_mode_manager_v1.get_mode, libkeiland does) with one of its
 * zwp_text_input_v3 objects hears what the keys type in it now
 * (kwl_ime_mode, input-method.c): the characters themselves, kana, or
 * another language that composes.  The mode is told when the object is
 * made and then only when it changes, compared once a pass of the main
 * loop, after the input method has followed the focus and the requests
 * before; so every cause of a change (a focus move, a secret field, a
 * language chosen, the input method gone) needs no send of its own.
 */

#include "input-mode.h"
#include "ime.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The requests of kl_input_mode_manager_v1 and of kl_input_mode_v1, and the event. */
#define MODE_MANAGER_DESTROY		0U
#define MODE_MANAGER_GET_MODE		1U
#define MODE_DESTROY			0U
#define MODE_EVENT_MODE			0U

/*
 * One mode object: the text input it speaks of (NULL once that went, after
 * which it hears nothing) and the value it was last told.  Added by
 * get_mode, removed with its object.
 */
struct input_mode {
	struct input_mode *next;
	struct kwl_object *object;
	struct kwl_text_input *input;
	uint32_t sent;
};

/* Every live mode object, newest first; the compositor has one seat, so one list serves it. */
static struct input_mode *modes;

static int mode_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
static void mode_send(struct input_mode *mode, uint32_t value);
static uint32_t mode_word(const unsigned char *bytes, size_t offset);

/*
 * Carries out a request of kl_input_mode_manager_v1 or of a
 * text input's kl_input_mode_v1.
 */
int
kwl_input_mode_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* The manager: it goes, or it gives a text input its mode object. */
	if (object->kind == KWL_INPUT_MODE_MANAGER) {
		if (opcode == MODE_MANAGER_DESTROY && size == 0U) {
			kwl_object_destroy(object);
			return 0;
		}

		/* Only get_mode is left. */
		if (opcode != MODE_MANAGER_GET_MODE)
			return EPROTO;

		/* Makes the text input's mode object. */
		error = mode_create(object, bytes, size);
		if (error != 0)
			return error;

		/* Succeeded: the client has its mode object. */
		return 0;
	}

	/* The mode object's only request is destroy. */
	if (opcode != MODE_DESTROY || size != 0U)
		return EPROTO;

	/* Its record goes with it (kwl_input_mode_object_gone). */
	kwl_object_destroy(object);

	/* Succeeded: the text input's mode is told no more. */
	return 0;
}

/*
 * Tells whether a text input's client has a mode object for it
 * (get_mode), as libkeiland's windows do: 1, or 0.
 */
int
kwl_input_mode_listening(
	const struct kwl_text_input *input)
{
	const struct input_mode *mode;

	/* Each mode object, its text input being this one. */
	for (mode = modes; mode != NULL; mode = mode->next) {
		if (mode->input == input)
			return 1;
	}

	/* Succeeded: none asked for it. */
	return 0;
}

/*
 * Follows an object that goes: a mode object's record goes with it, and the
 * mode objects of a text input that goes speak of nothing.  Called before
 * the text input's own record is freed (input-method.c).
 */
void
kwl_input_mode_object_gone(
	struct kwl_object *object)
{
	struct input_mode **link;
	struct input_mode *mode;

	/* Each mode object. */
	link = &modes;
	while (*link != NULL) {
		mode = *link;

		/* The one whose object goes leaves the list. */
		if (mode->object == object) {
			*link = mode->next;
			free(mode);
			continue;
		}

		/* One whose text input goes keeps no name of it. */
		if (mode->input != NULL && mode->input->object == object)
			mode->input = NULL;

		/* On to the next one. */
		link = &mode->next;
	}
}

/*
 * Tells each mode object its text input's mode when it has changed, and
 * keeps the mode of the compositor's own field (input-method.c).  Called
 * once a pass of the main loop, after kwl_ime_tick.
 */
void
kwl_input_mode_tick(
	struct kwl_server *server)
{
	struct input_mode *mode;
	uint32_t value;

	/* Each mode object whose text input lives. */
	for (mode = modes; mode != NULL; mode = mode->next) {
		if (mode->input == NULL ||
		    mode->object->dead ||
		    mode->object->client->fatal)
			continue;

		/* Its mode now; an unchanged one is not told again. */
		value = kwl_ime_mode(server, mode->input);
		if (value == mode->sent)
			continue;

		/* Tells the client. */
		mode_send(mode, value);
	}

	/* The compositor's own field, which its drawing reads. */
	kwl_ime_field_mode_tick(server);
}

/*
 * Makes a text input's mode object (get_mode: the new ID and one of the
 * client's zwp_text_input_v3) and tells it the mode now.
 */
static int
mode_create(
	struct kwl_object *manager,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *text_input;
	struct kwl_object *created;
	struct kwl_text_input *input;
	struct input_mode *mode;
	uint32_t value;
	uint32_t id;
	uint32_t text_id;

	/* The new ID and one of the client's text inputs. */
	if (size != 8U)
		return EPROTO;

	/* Finds the text input named. */
	id = mode_word(bytes, 0U);
	text_id = mode_word(bytes, 4U);
	text_input = kwl_find(manager->client, text_id);
	if (text_input == NULL || text_input->kind != KWL_TEXT_INPUT)
		return EPROTO;

	/* Its record (none only when making it failed for lack of memory). */
	input = kwl_text_input_of(text_input);
	if (input == NULL)
		return ENOMEM;

	/* The record of the new object. */
	mode = calloc(1, sizeof(*mode));
	if (mode == NULL)
		return ENOMEM;

	/* The object, under the ID the client gave. */
	created = kwl_create(manager->client, id, KWL_INPUT_MODE, manager->version);
	if (created == NULL) {
		free(mode);
		return EPROTO;
	}

	/* Puts it at the head of the list. */
	mode->object = created;
	mode->input = input;
	mode->next = modes;
	modes = mode;

	/* The mode now, told even when it is direct input. */
	value = kwl_ime_mode(manager->client->server, input);
	mode_send(mode, value);

	/* Succeeded: the object hears the changes from now on. */
	return 0;
}

/* Sends a mode object a value and keeps it as the one told; a client whose queue refuses it loses its connection. */
static void
mode_send(
	struct input_mode *mode,
	uint32_t value)
{
	struct kwl_client *client;
	int error;

	/* Queues the event; the value counts as told even if the client then goes. */
	mode->sent = value;
	client = mode->object->client;
	error = kwl_emit(client, mode->object->id, MODE_EVENT_MODE, &value, sizeof(value));
	if (error != 0)
		kwl_client_fail(client);
}

/* Reads one native-endian protocol word. */
static uint32_t
mode_word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* The caller has checked the payload's size. */
	memcpy(&word, bytes + offset, sizeof(word));

	/* The word as the client wrote it. */
	return word;
}
