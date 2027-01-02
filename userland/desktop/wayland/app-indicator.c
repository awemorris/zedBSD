/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The application indicators (kl_app_indicator_manager_v1 and
 * kl_app_indicator_v1, kl-app-indicator-protocol.h): a program's own small
 * picture in the system bar, with a title and a menu.  This file carries out
 * their requests and keeps their records; the bar reads the shown ones with
 * kwl_app_indicators.
 *
 * A record holds what is shown, what the set_* requests gave since the
 * object was made (pending), and what a commit held back by the rate took
 * (held), which the tick copies into what is shown at its time.  One client
 * may have 4 indicators and all clients together 32: a further one is told
 * it is refused, and everything asked of it is thrown away.  A commit is
 * taken into what is shown at most once every KWL_APP_INDICATOR_COMMIT_MS.
 * A title is the user's own matter and is never logged.
 */

#include "app-indicator.h"
#include "notify.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a request's word. */
#define INDICATOR_WORD		4U

/*
 * The values a commit takes.  The set_* requests fill one of these, and a
 * commit that must wait for its time keeps a copy of it, so that a set_*
 * after that commit does not come with it.  The menu is named, not owned:
 * it is forgotten when its object goes.
 */
struct indicator_values {
	char title[KL_APP_INDICATOR_WIRE_TITLE_MAX + 1U];
	uint8_t shape[KL_APP_INDICATOR_WIRE_SHAPE_BYTES];
	struct kwl_object *menu;
	unsigned attention;
};

/*
 * One indicator of a client, from create until its object goes.  visible is
 * 1 once a commit was taken (it is listed then), waiting is 1 while a commit
 * waits for its time, and refused marks one that found no room.
 */
struct indicator {
	struct indicator *next;
	struct kwl_app_indicator shown;
	struct indicator_values pending;
	struct indicator_values held;
	uint64_t applied_ms;
	unsigned titled;
	unsigned shaped;
	unsigned visible;
	unsigned waiting;
	unsigned refused;
};

/*
 * Every indicator, oldest first.  Added by create, removed with its object;
 * the compositor has one bar, so one list serves it.  Only the main thread
 * touches it.
 */
static struct indicator *indicators;

/* The serial the shape of the latest change was given; 0 is never given. */
static uint32_t indicator_shape_serial;

/* Wakes the loop when a commit that waits may be taken. */
static struct kwl_timer indicator_timer;

static int indicator_manager_request(struct kwl_object *manager, uint32_t opcode, const unsigned char *bytes, size_t size);
static int indicator_create(struct kwl_object *manager, const unsigned char *bytes, size_t size);
static int indicator_set_title(struct indicator *record, const unsigned char *bytes, size_t size);
static int indicator_set_shape(struct indicator *record, const unsigned char *bytes, size_t size);
static int indicator_set_menu(struct indicator *record, const unsigned char *bytes, size_t size);
static int indicator_set_attention(struct indicator *record, const unsigned char *bytes, size_t size);
static int indicator_commit(struct indicator *record, size_t size);
static void indicator_apply(struct indicator *record, uint64_t now);
static struct indicator *indicator_find(const struct kwl_object *object);
static unsigned indicator_shown_count(void);
static int indicator_app_id_usable(const char *app_id, size_t length);
static int indicator_string(const unsigned char *bytes, size_t size, size_t offset, const char **text, size_t *length, size_t *next);
static uint32_t indicator_word(const unsigned char *bytes, size_t offset);

/*
 * Carries out a request of kl_app_indicator_manager_v1 or of an
 * indicator's kl_app_indicator_v1.  Returns 0, EPROTO (with the protocol
 * error already sent where the interface has one) or ENOMEM.
 */
int
kwl_app_indicator_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct indicator *record;
	int error;

	/* The manager: it goes, or it makes an indicator. */
	if (object->kind == KWL_APP_INDICATOR_MANAGER) {
		error = indicator_manager_request(object, opcode, bytes, size);
		if (error != 0)
			return error;

		/* Succeeded: the manager's request is done. */
		return 0;
	}

	/* The indicator's record. */
	record = indicator_find(object);
	if (record == NULL)
		return EPROTO;

	/* Each request of an indicator; a refused one's are checked and thrown away. */
	switch (opcode) {
	case KL_APP_INDICATOR_WIRE_DESTROY:
		if (size != 0U)
			return EPROTO;

		/* Its record goes with it (kwl_app_indicator_object_gone). */
		kwl_object_destroy(object);
		error = 0;
		break;
	case KL_APP_INDICATOR_WIRE_SET_TITLE:
		error = indicator_set_title(record, bytes, size);
		break;
	case KL_APP_INDICATOR_WIRE_SET_SHAPE:
		error = indicator_set_shape(record, bytes, size);
		break;
	case KL_APP_INDICATOR_WIRE_SET_MENU:
		error = indicator_set_menu(record, bytes, size);
		break;
	case KL_APP_INDICATOR_WIRE_SET_ATTENTION:
		error = indicator_set_attention(record, bytes, size);
		break;
	case KL_APP_INDICATOR_WIRE_COMMIT:
		error = indicator_commit(record, size);
		break;
	default:
		error = EPROTO;
		break;
	}

	/* The request's refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the indicator's request is done. */
	return 0;
}

/*
 * Follows an object that goes: an indicator's record goes with it, and a
 * menu that goes is named by no indicator, shown, pending or waiting.  The
 * client is told nothing.
 */
void
kwl_app_indicator_object_gone(
	struct kwl_object *object)
{
	struct indicator **link;
	struct indicator *record;
	unsigned count;

	/* Each indicator. */
	link = &indicators;
	while (*link != NULL) {
		record = *link;

		/* The one whose object goes leaves the list, and the bar is drawn without it. */
		if (record->shown.object == object) {
			*link = record->next;
			if (record->visible) {
				object->client->server->dirty = 1;
				count = indicator_shown_count();
				printf("KWL INDICATOR gone client=%llu id=%u app=%s count=%u\n", (unsigned long long)object->client->number, object->id, record->shown.app_id, count);
			}

			/* Its record ends with it. */
			free(record);
			continue;
		}

		/* A menu that goes is no longer shown. */
		if (record->shown.menu == object)
			record->shown.menu = NULL;

		/* Nor set for the next commit. */
		if (record->pending.menu == object)
			record->pending.menu = NULL;

		/* Nor kept by a commit that waits. */
		if (record->held.menu == object)
			record->held.menu = NULL;

		/* On to the next one. */
		link = &record->next;
	}
}

/*
 * Takes each commit that waited for its time, and arms the timer for the
 * next one still waiting.  Called once a pass of the main loop.
 */
void
kwl_app_indicator_tick(
	struct kwl_server *server,
	uint64_t now)
{
	struct indicator *record;
	uint64_t due;
	uint64_t at;

	/* Each indicator whose commit waits; a failed client's is not taken. */
	due = UINT64_MAX;
	for (record = indicators; record != NULL; record = record->next) {
		if (!record->waiting || record->shown.object->client->fatal)
			continue;

		/* Its time has come. */
		at = record->applied_ms + KWL_APP_INDICATOR_COMMIT_MS;
		if (now >= at) {
			indicator_apply(record, now);
			continue;
		}

		/* The earliest of those still waiting. */
		if (at < due)
			due = at;
	}

	/* The pass at that time, or none. */
	kwl_timer_wake_at(server, &indicator_timer, "app-indicator", due);
}

/*
 * Lists the shown indicators in the order they were made, no more than
 * capacity of them, and returns how many were listed.
 */
unsigned
kwl_app_indicators(
	const struct kwl_app_indicator **list,
	unsigned capacity)
{
	const struct indicator *record;
	unsigned count;

	/* Each shown one while there is room. */
	count = 0U;
	for (record = indicators; record != NULL && count < capacity; record = record->next) {
		if (record->visible) {
			list[count] = &record->shown;
			count++;
		}
	}

	/* Succeeded: the entries written. */
	return count;
}

/*
 * Finds what is shown of an indicator's object, or NULL when nothing is.
 */
const struct kwl_app_indicator *
kwl_app_indicator_of(
	const struct kwl_object *object)
{
	const struct indicator *record;

	/* Its record, once it is shown. */
	record = indicator_find(object);
	if (record == NULL || !record->visible)
		return NULL;

	/* Succeeded: what the bar draws of it. */
	return &record->shown;
}

/*
 * Tells an indicator's client that it was pressed with no menu to show,
 * with the server's next serial.
 */
void
kwl_app_indicator_pressed(
	struct kwl_object *object)
{
	struct kwl_client *client;
	uint32_t serial;
	int error;

	/* A failed connection is told nothing more. */
	client = object->client;
	if (client->fatal)
		return;

	/* Queues the event; a client whose queue refuses it loses its connection. */
	serial = kwl_next_serial(client->server);
	error = kwl_emit(client, object->id, KL_APP_INDICATOR_WIRE_EVENT_PRESSED, &serial, sizeof(serial));
	if (error != 0)
		kwl_client_fail(client);
}

/* Carries out a request of the manager: destroy, or create. */
static int
indicator_manager_request(
	struct kwl_object *manager,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* The manager goes; its indicators live on. */
	if (opcode == KL_APP_INDICATOR_WIRE_MANAGER_DESTROY && size == 0U) {
		kwl_object_destroy(manager);
		return 0;
	}

	/* Only create is left. */
	if (opcode != KL_APP_INDICATOR_WIRE_MANAGER_CREATE)
		return EPROTO;

	/* Makes the indicator. */
	error = indicator_create(manager, bytes, size);
	if (error != 0)
		return error;

	/* Succeeded: the client has its indicator. */
	return 0;
}

/*
 * Makes an indicator (create: the new ID and the application's ID).  One
 * past the room of all clients is made and told it is refused.
 */
static int
indicator_create(
	struct kwl_object *manager,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_client *client;
	struct kwl_object *created;
	struct indicator **link;
	struct indicator *record;
	const char *app_id;
	size_t length;
	size_t next;
	unsigned own;
	unsigned accepted;
	uint32_t id;
	uint32_t reason;
	unsigned count;
	int usable;
	int error;

	/* The new ID and the application's ID. */
	if (size < INDICATOR_WORD)
		return EPROTO;
	id = indicator_word(bytes, 0U);
	error = indicator_string(bytes, size, INDICATOR_WORD, &app_id, &length, &next);
	if (error != 0)
		return error;
	if (next != size)
		return EPROTO;

	/* The ID is a name the log and the menu write: a short one of plain characters. */
	client = manager->client;
	usable = indicator_app_id_usable(app_id, length);
	if (!usable) {
		error = kwl_error_code(client, manager->id, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "an app indicator's application ID is not usable");
		return error;
	}

	/* The client's own indicators, and those with room among all. */
	own = 0U;
	accepted = 0U;
	for (link = &indicators; *link != NULL; link = &(*link)->next) {
		if ((*link)->shown.object->client == client)
			own++;
		if (!(*link)->refused)
			accepted++;
	}

	/* A client may have only a few. */
	if (own >= KWL_APP_INDICATORS_CLIENT) {
		error = kwl_error_code(client, manager->id, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_TOO_MANY, "too many app indicators");
		return error;
	}

	/* The record of the new object. */
	record = calloc(1, sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/* The object, under the ID the client gave. */
	created = kwl_create(client, id, KWL_APP_INDICATOR, manager->version);
	if (created == NULL) {
		free(record);
		return EPROTO;
	}

	/* Names it and puts it at the end of the list, where the walk above stopped. */
	record->shown.object = created;
	memcpy(record->shown.app_id, app_id, length + 1U);
	*link = record;

	/* Succeeded: one with room among all is done. */
	if (accepted < KWL_APP_INDICATORS)
		return 0;

	/* One without room is told so, and shows nothing. */
	record->refused = 1U;
	count = indicator_shown_count();
	printf("KWL INDICATOR refused client=%llu id=%u app=%s count=%u\n", (unsigned long long)client->number, id, record->shown.app_id, count);
	reason = KL_APP_INDICATOR_WIRE_REASON_FULL;
	error = kwl_emit(client, id, KL_APP_INDICATOR_WIRE_EVENT_REFUSED, &reason, sizeof(reason));
	if (error != 0)
		kwl_client_fail(client);

	/* Succeeded: the object is there, refused. */
	return 0;
}

/* Remembers a title (set_title), its control characters made spaces. */
static int
indicator_set_title(
	struct indicator *record,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *object;
	const char *title;
	size_t length;
	size_t next;
	int error;

	/* One string. */
	error = indicator_string(bytes, size, 0U, &title, &length, &next);
	if (error != 0)
		return error;
	if (next != size)
		return EPROTO;

	/* A title past the limit is refused; an empty one is refused by the commit. */
	object = record->shown.object;
	if (length > KL_APP_INDICATOR_WIRE_TITLE_MAX) {
		error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "an app indicator's title is too long");
		return error;
	}

	/* A refused one keeps nothing. */
	if (record->refused)
		return 0;

	/* Keeps it for the commit. */
	(void)kwl_notify_clean(record->pending.title, sizeof(record->pending.title), title, 0);
	record->titled = 1U;

	/* Succeeded: the title waits for the commit. */
	return 0;
}

/* Remembers a shape (set_shape): exactly 48 x 48 bytes of coverage. */
static int
indicator_set_shape(
	struct indicator *record,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *object;
	uint32_t length;
	int error;

	/* The array's length comes first. */
	if (size < INDICATOR_WORD)
		return EPROTO;
	length = indicator_word(bytes, 0U);

	/* A shape of another size is refused. */
	object = record->shown.object;
	if (length != KL_APP_INDICATOR_WIRE_SHAPE_BYTES) {
		error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "an app indicator's shape is not 48 x 48 bytes");
		return error;
	}

	/* The bytes the length told, and no more (2304 needs no padding). */
	if (size != INDICATOR_WORD + KL_APP_INDICATOR_WIRE_SHAPE_BYTES)
		return EPROTO;

	/* A refused one keeps nothing. */
	if (record->refused)
		return 0;

	/* Keeps it for the commit. */
	memcpy(record->pending.shape, bytes + INDICATOR_WORD, KL_APP_INDICATOR_WIRE_SHAPE_BYTES);
	record->shaped = 1U;

	/* Succeeded: the shape waits for the commit. */
	return 0;
}

/* Remembers a menu (set_menu): one of the client's xdg_menu_v1, or none. */
static int
indicator_set_menu(
	struct indicator *record,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *object;
	struct kwl_object *menu;
	uint32_t id;
	int error;

	/* One object ID, 0 for none. */
	if (size != INDICATOR_WORD)
		return EPROTO;
	id = indicator_word(bytes, 0U);

	/* A menu named must be one of the client's. */
	object = record->shown.object;
	menu = NULL;
	if (id != 0U) {
		menu = kwl_find(object->client, id);
		if (menu == NULL || menu->kind != KWL_MENU) {
			error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INVALID_MENU, "not a menu of this client");
			return error;
		}
	}

	/* A refused one keeps nothing. */
	if (record->refused)
		return 0;

	/* Keeps it for the commit. */
	record->pending.menu = menu;

	/* Succeeded: the menu waits for the commit. */
	return 0;
}

/* Remembers the attention mark (set_attention): 0 or 1. */
static int
indicator_set_attention(
	struct indicator *record,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *object;
	uint32_t on;
	int error;

	/* One word. */
	if (size != INDICATOR_WORD)
		return EPROTO;
	on = indicator_word(bytes, 0U);

	/* Only the two values there are. */
	object = record->shown.object;
	if (on > 1U) {
		error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "an app indicator's attention is 0 or 1");
		return error;
	}

	/* A refused one keeps nothing. */
	if (record->refused)
		return 0;

	/* Keeps it for the commit. */
	record->pending.attention = on;

	/* Succeeded: the mark waits for the commit. */
	return 0;
}

/*
 * Takes the values given so far (commit): at once when the rate allows it,
 * otherwise a copy of them waits for its time (the tick).  A later commit
 * while it waits replaces the copy.
 */
static int
indicator_commit(
	struct indicator *record,
	size_t size)
{
	struct kwl_object *object;
	uint64_t now;
	int error;

	/* commit has no argument. */
	if (size != 0U)
		return EPROTO;

	/* A refused one shows nothing. */
	if (record->refused)
		return 0;

	/* Nothing can be shown without a title and a shape. */
	object = record->shown.object;
	if (!record->titled || !record->shaped) {
		error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INCOMPLETE, "an app indicator needs a title and a shape");
		return error;
	}

	/* Nor with an empty title. */
	if (record->pending.title[0] == '\0') {
		error = kwl_error_code(object->client, object->id, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "an app indicator's title is empty");
		return error;
	}

	/* The values of this commit, kept apart from later set_* requests. */
	record->held = record->pending;
	record->waiting = 1U;

	/* The first one, or one past the time since the last, is shown now. */
	now = kwl_milliseconds();
	if (!record->visible || now >= record->applied_ms + KWL_APP_INDICATOR_COMMIT_MS)
		indicator_apply(record, now);

	/* Succeeded: shown, or waiting for its time. */
	return 0;
}

/*
 * Copies the values a commit held into what is shown, and asks for a redraw
 * when any of them differs.  The shape's serial changes only with the shape,
 * so that a new title does not send the picture to the GPU again.
 */
static void
indicator_apply(
	struct indicator *record,
	uint64_t now)
{
	struct kwl_object *object;
	unsigned first;
	unsigned reshaped;
	unsigned changed;
	unsigned count;
	int differs;

	/* The first one shows the indicator, whatever the values. */
	first = !record->visible;
	reshaped = first;
	differs = memcmp(record->shown.shape, record->held.shape, sizeof(record->shown.shape));
	if (differs != 0)
		reshaped = 1U;

	/* Whether anything the bar shows or uses changes. */
	changed = reshaped;
	differs = strcmp(record->shown.title, record->held.title);
	if (differs != 0) {
		/* The title. */
		changed = 1U;
	} else if (record->shown.menu != record->held.menu) {
		/* The menu a press opens. */
		changed = 1U;
	} else if (record->shown.attention != record->held.attention) {
		/* The mark. */
		changed = 1U;
	}

	/* Takes the values. */
	memcpy(record->shown.title, record->held.title, sizeof(record->shown.title));
	record->shown.menu = record->held.menu;
	record->shown.attention = record->held.attention;

	/* A new shape gets the next serial, which is never 0. */
	if (reshaped) {
		memcpy(record->shown.shape, record->held.shape, sizeof(record->shown.shape));
		indicator_shape_serial++;
		if (indicator_shape_serial == 0U)
			indicator_shape_serial++;

		/* The picture is known by it. */
		record->shown.serial = indicator_shape_serial;
	}

	/* The commit is done; the next one is taken after the time from now. */
	record->applied_ms = now;
	record->waiting = 0U;

	/* It is listed from now on. */
	object = record->shown.object;
	if (first) {
		record->visible = 1U;
		count = indicator_shown_count();
		printf("KWL INDICATOR shown client=%llu id=%u app=%s count=%u\n", (unsigned long long)object->client->number, object->id, record->shown.app_id, count);
	}

	/* The bar is drawn again. */
	if (changed)
		object->client->server->dirty = 1;
}

/* Finds an indicator's record by its object, or NULL. */
static struct indicator *
indicator_find(
	const struct kwl_object *object)
{
	struct indicator *record;

	/* Each record, its object being this one. */
	for (record = indicators; record != NULL; record = record->next) {
		if (record->shown.object == object)
			return record;
	}

	/* Succeeded: none is this object's. */
	return NULL;
}

/* Counts the indicators shown, for the log. */
static unsigned
indicator_shown_count(
	void)
{
	const struct indicator *record;
	unsigned count;

	/* Each shown record. */
	count = 0U;
	for (record = indicators; record != NULL; record = record->next) {
		if (record->visible)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/* Tells whether an application ID is 1 to 63 of A-Z, a-z, 0-9, '.', '_' and '-'. */
static int
indicator_app_id_usable(
	const char *app_id,
	size_t length)
{
	size_t index;
	char byte;

	/* Its length. */
	if (length == 0U || length > KL_APP_INDICATOR_WIRE_APP_ID_MAX)
		return 0;

	/* Each character, by itself so that no locale takes part. */
	for (index = 0; index < length; index++) {
		byte = app_id[index];
		if (byte >= 'a' && byte <= 'z') {
			/* A small letter. */
			continue;
		} else if (byte >= 'A' && byte <= 'Z') {
			/* A capital letter. */
			continue;
		} else if (byte >= '0' && byte <= '9') {
			/* A digit. */
			continue;
		} else if (byte == '.' || byte == '_' || byte == '-') {
			/* The punctuation an application's ID may have. */
			continue;
		}

		/* Anything else is refused. */
		return 0;
	}

	/* Succeeded: a usable name. */
	return 1;
}

/*
 * Reads a string argument at offset: its length with the NUL, its bytes
 * padded to a word.  Gives the text where it is, its length without the NUL
 * and the offset after it.  EPROTO for a null string, one that runs past the
 * request, one without its NUL or one with a NUL within.
 */
static int
indicator_string(
	const unsigned char *bytes,
	size_t size,
	size_t offset,
	const char **text,
	size_t *length,
	size_t *next)
{
	const void *inner;
	uint32_t wire_length;
	size_t padded;

	/* The length's word. */
	if (size < offset || size - offset < INDICATOR_WORD)
		return EPROTO;
	wire_length = indicator_word(bytes, offset);
	offset += INDICATOR_WORD;

	/* A null string, or one longer than what is left. */
	if (wire_length == 0U || wire_length > size - offset)
		return EPROTO;
	padded = ((size_t)wire_length + 3U) & ~(size_t)3U;
	if (padded > size - offset)
		return EPROTO;

	/* Its last byte is the NUL, and there is no other. */
	if (bytes[offset + wire_length - 1U] != '\0')
		return EPROTO;
	inner = memchr(bytes + offset, '\0', wire_length - 1U);
	if (inner != NULL)
		return EPROTO;

	/* Succeeded: the text where it is. */
	*text = (const char *)(bytes + offset);
	*length = wire_length - 1U;
	*next = offset + padded;
	return 0;
}

/* Reads one native-endian protocol word. */
static uint32_t
indicator_word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* The caller has checked that the word is within the request. */
	memcpy(&word, bytes + offset, sizeof(word));

	/* The word as the client wrote it. */
	return word;
}
