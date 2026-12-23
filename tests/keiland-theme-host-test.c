/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the desktop's theme as it goes from the compositor to a
 * program (kl_theme_v1): the compositor's sender
 * (userland/desktop/wayland/theme.c), the Wayland client library, the watch
 * of libkeiland (libkeiland/appearance.c) and its theme (libkeiland/ui/theme.c),
 * joined by a socket.  The compositor's objects and its wire are played here.
 *
 * It checks the four pairings of an old and a new side (version 2 and 3 of
 * the protocol), and an old Wayland library; that with the colours the
 * compositor tells the theme is libkeiland's own table; that nothing changes
 * before done and all of it at once with it, the program being called once,
 * and not at all when nothing changed; that a role that is not known is
 * passed over and one not told has the table's colour; and that a colour
 * moved with the ground stops at 0 and 255 and keeps its opacity.
 *
 * W=userland/desktop/libwayland
 * cc -std=gnu17 -D_GNU_SOURCE -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -I. -Iapps/keiland/include tests/keiland-theme-host-test.c \
 *    userland/desktop/wayland/theme.c userland/desktop/libkeiland/appearance.c \
 *    userland/desktop/libkeiland/ui/theme.c userland/desktop/libkeiland/ui/globals.c \
 *    $W/client.c $W/proxy.c $W/wire.c $W/event.c $W/protocol.c $W/utility.c \
 *    $W/menu-protocol.c $W/titlebar-protocol.c $W/touch-protocol.c \
 *    -lpthread -o <out> && <out>
 */

#include <keiland/keiland.h>

#include "userland/desktop/libkeiland/ui/internal.h"
#include "userland/desktop/artwork/theme-colors.h"
#include "userland/desktop/wayland/kwl.h"

/*
 * The protocol's description under another name: the library is given a
 * copy of it that a check may make an old one.
 */
#define kl_theme_v1_interface theme_described
#include "userland/desktop/libwayland/theme-protocol.c"
#undef kl_theme_v1_interface

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The versions of the protocol before the colours and with them. */
#define OLD_VERSION		2U
#define NEW_VERSION		3U

/* The events of kl_theme_v1 by their opcode. */
#define EVENT_APPEARANCE	0U
#define EVENT_COLOR		2U
#define EVENT_DONE		3U
#define EVENTS			4U

/* The ids the player keeps, and what an id is. */
#define IDS			64U
#define ID_NONE			0U
#define ID_REGISTRY		1U
#define ID_THEME		2U

/* The longest request the player reads. */
#define REQUEST_MAX		256U

/* The compositor as played: the connection's end, the version announced, the ids and the objects, and the events sent. */
struct player {
	int fd;
	uint32_t version;
	unsigned ids[IDS];
	struct kwl_server server;
	struct kwl_client client;
	struct kwl_object objects[IDS];
	unsigned sent[EVENTS];
	pthread_t thread;
	pthread_mutex_t lock;
};

/* How often the program was called, the appearance it was last told, and the theme's text then. */
struct heard {
	unsigned calls;
	unsigned appearance;
	kl_color text;
};

/* The description the library binds with: the program's Wayland library, as new or as old as a check wants. */
struct wl_interface kl_theme_v1_interface;

/* The compositor of the check that runs. */
static struct player play;

/* How many checks ran and how many failed. */
static unsigned checks;
static unsigned failures;

/* Counts a check and reports a failed one. */
static void
check(
	int condition,
	const char *what)
{
	/* One more; a failure is named. */
	checks++;
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* The program's callback of a change. */
static void
changed(
	void *data,
	unsigned appearance)
{
	struct heard *heard;
	const struct kl_theme *theme;

	/* What it is told, and what the theme is at that moment. */
	heard = data;
	theme = kl_theme_default();
	heard->calls++;
	heard->appearance = appearance;
	heard->text = theme->text;
}

/* Writes one message to the program. */
static void
player_write(
	struct player *player,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	unsigned char bytes[REQUEST_MAX];
	uint32_t header[2];
	ssize_t written;

	/* The header and the arguments, in one write. */
	header[0] = object;
	header[1] = (uint32_t)((size + 8U) << 16) | opcode;
	memcpy(bytes, header, sizeof(header));
	if (size != 0U)
		memcpy(bytes + 8, payload, size);
	written = write(player->fd, bytes, size + 8U);
	check(written == (ssize_t)(size + 8U), "a message is sent whole");
}

/* The compositor's own sending (wire.c), played: the event is written and counted. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)client;

	/* One event of a kl_theme_v1. */
	pthread_mutex_lock(&play.lock);
	if (opcode < EVENTS)
		play.sent[opcode]++;
	player_write(&play, object, opcode, payload, size);
	pthread_mutex_unlock(&play.lock);
	return 0;
}

/* The compositor's own end of an object (objects.c), played: its id is given back. */
void
kwl_object_destroy(
	struct kwl_object *object)
{
	uint32_t id;

	/* It is told nothing more, and the program may use the id again. */
	object->dead = 1U;
	id = object->id;
	play.ids[id] = ID_NONE;
	player_write(&play, 1U, 1U, &id, sizeof(id));
}

/* Libkeiland's search in an application's registry (app.c), played: there is no application. */
struct wl_registry *
keiui_app_global(
	struct wl_display *display,
	const char *interface,
	uint32_t *name,
	uint32_t *version)
{
	(void)display;
	(void)interface;
	(void)name;
	(void)version;

	/* None. */
	return NULL;
}

/* Announces kl_theme_v1 to a registry. */
static void
player_announce(
	struct player *player,
	uint32_t registry)
{
	uint32_t words[6];

	/* The name 7, "kl_theme_v1" with its end in twelve bytes, and the version. */
	words[0] = 7U;
	words[1] = 12U;
	memcpy(&words[2], "kl_theme_v1", 12U);
	words[5] = player->version;
	player_write(player, registry, 0U, words, sizeof(words));
}

/* Binds a kl_theme_v1 for the program and has the compositor tell it. */
static void
player_bind(
	struct player *player,
	uint32_t id,
	uint32_t version)
{
	struct kwl_object *object;
	int error;

	/* The object, the first of the client's. */
	object = &player->objects[id];
	memset(object, 0, sizeof(*object));
	object->client = &player->client;
	object->id = id;
	object->kind = KWL_THEME;
	object->version = version;
	object->next = player->client.objects;
	player->client.objects = object;
	player->ids[id] = ID_THEME;

	/* The compositor's own telling. */
	error = kwl_theme_bind(object);
	check(error == 0, "the bind is told");
}

/* Carries out one request of the program. */
static void
player_request(
	struct player *player,
	uint32_t object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t words[REQUEST_MAX / 4U];
	uint32_t length;

	/* The arguments as words. */
	memcpy(words, bytes, size);

	/* The display: a sync answered at once, or a registry. */
	if (object == 1U && opcode == 0U) {
		length = 1U;
		player_write(player, words[0], 0U, &length, sizeof(length));
		player_write(player, 1U, 1U, &words[0], sizeof(words[0]));
		return;
	}
	if (object == 1U && opcode == 1U) {
		player->ids[words[0]] = ID_REGISTRY;
		player_announce(player, words[0]);
		return;
	}

	/* A bind: the name, the interface's string, the version and the new id. */
	if (player->ids[object] == ID_REGISTRY) {
		length = (words[1] + 3U) / 4U;
		player_bind(player, words[3U + length], words[2U + length]);
		return;
	}

	/* The end of a kl_theme_v1. */
	if (player->ids[object] == ID_THEME)
		(void)kwl_theme_request(&player->objects[object], opcode, bytes, size);
}

/* Reads a number of bytes whole.  Returns 1, or 0 at the connection's end. */
static int
player_read(
	struct player *player,
	void *bytes,
	size_t size)
{
	unsigned char *to;
	ssize_t got;

	/* Until all of them came. */
	to = bytes;
	while (size != 0U) {
		got = read(player->fd, to, size);
		if (got <= 0)
			return 0;
		to += got;
		size -= (size_t)got;
	}

	/* All came. */
	return 1;
}

/* The compositor's thread: the program's requests until it leaves. */
static void *
player_run(
	void *data)
{
	struct player *player;
	unsigned char bytes[REQUEST_MAX];
	uint32_t header[2];
	size_t size;
	int more;

	/* Each request: its header, then its arguments. */
	player = data;
	for (;;) {
		more = player_read(player, header, sizeof(header));
		if (!more)
			break;
		size = (header[1] >> 16) - 8U;
		more = player_read(player, bytes, size);
		if (!more)
			break;
		player_request(player, header[0], header[1] & 0xffffU, bytes, size);
	}

	/* The program left. */
	return NULL;
}

/* Starts a compositor of a version, and gives the program's display with it. */
static struct wl_display *
play_start(
	uint32_t compositor,
	uint32_t library)
{
	struct wl_display *display;
	int pair[2];
	int status;

	/* The library's description, without the new events when it is old. */
	kl_theme_v1_interface = theme_described;
	kl_theme_v1_interface.version = (int)library;
	if (library < NEW_VERSION)
		kl_theme_v1_interface.event_count = 2;

	/* The compositor, light and blue. */
	memset(&play, 0, sizeof(play));
	pthread_mutex_init(&play.lock, NULL);
	play.version = compositor;
	play.client.server = &play.server;
	play.server.clients = &play.client;

	/* The connection. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	check(status == 0, "the connection");
	play.fd = pair[0];
	pthread_create(&play.thread, NULL, player_run, &play);
	display = wl_display_connect_to_fd(pair[1]);
	check(display != NULL, "the display");
	return display;
}

/* Ends the compositor with the program's display. */
static void
play_end(
	struct wl_display *display)
{
	/* The program leaves, and the thread sees it. */
	wl_display_disconnect(display);
	pthread_join(play.thread, NULL);
	close(play.fd);
}

/* Tells whether the theme handed out is libkeiland's table of an appearance with an accent. */
static int
theme_is(
	unsigned appearance,
	unsigned accent)
{
	struct kl_theme table;
	const struct kl_theme *theme;
	int differs;

	/* Every member of it. */
	keiui_theme_with(appearance, accent, &table);
	theme = kl_theme_default();
	differs = memcmp(&table, theme, sizeof(table));
	return differs == 0;
}

/*
 * One pairing: a compositor and a library of the given versions.  With both
 * new, a change of the appearance and the accent calls the program once;
 * otherwise once for each, as before.
 */
static void
check_pairing(
	uint32_t compositor,
	uint32_t library)
{
	struct wl_display *display;
	struct kl_appearance *watch;
	struct heard heard;
	unsigned expected;
	unsigned shown;
	int same;
	int error;

	/* The watch, opened with a dark desktop: the first theme is dark already, and the program is not called. */
	display = play_start(compositor, library);
	play.server.dark = 1;
	memset(&heard, 0, sizeof(heard));
	error = kl_appearance_open(display, changed, &heard, &watch);
	check(error == 0, "the watch opens");
	shown = kl_appearance_get(watch);
	check(shown == KL_APPEARANCE_DARK, "the first appearance");
	same = theme_is(KL_APPEARANCE_DARK, KL_ACCENT_BLUE);
	check(same, "the first theme is the dark table");
	check(heard.calls == 0U, "no call while the watch opens");

	/* The colours and done are told only when both sides know them. */
	expected = 0U;
	if (compositor >= NEW_VERSION && library >= NEW_VERSION)
		expected = 1U;
	check(play.sent[EVENT_COLOR] == expected * KA_COLORS, "each colour is told to a new library alone");
	check(play.sent[EVENT_DONE] == expected, "done is told to a new library alone");

	/* The same told again calls nobody. */
	kwl_theme_changed(&play.server);
	(void)wl_display_roundtrip(display);
	check(heard.calls == 0U, "no call without a change");

	/* Light and purple at once. */
	play.server.dark = 0;
	play.server.accent = (int32_t)KL_ACCENT_PURPLE;
	kwl_theme_changed(&play.server);
	(void)wl_display_roundtrip(display);
	same = theme_is(KL_APPEARANCE_LIGHT, KL_ACCENT_PURPLE);
	check(same, "the changed theme is the light table");
	check(heard.appearance == KL_APPEARANCE_LIGHT, "the program is told the appearance");
	check(heard.calls == 2U - expected, "the program is called once when all is told at once");

	/* The accent alone, back to blue. */
	heard.calls = 0U;
	play.server.accent = (int32_t)KL_ACCENT_BLUE;
	kwl_theme_changed(&play.server);
	(void)wl_display_roundtrip(display);
	same = theme_is(KL_APPEARANCE_LIGHT, KL_ACCENT_BLUE);
	check(same, "the accent alone changes the theme");
	check(heard.calls == 1U, "one call for the accent alone");

	/* The end. */
	kl_appearance_close(watch);
	play_end(display);
}

/* Sends one colour to the program's object. */
static void
send_color(
	uint32_t id,
	uint32_t role,
	uint32_t argb)
{
	uint32_t words[2];

	/* The role and its colour. */
	words[0] = role;
	words[1] = argb;
	(void)kwl_emit(&play.client, id, EVENT_COLOR, words, sizeof(words));
}

/* What is told takes effect at done, and roles and colours of any value are taken safely. */
static void
check_done(
	void)
{
	struct wl_display *display;
	struct kl_appearance *watch;
	struct heard heard;
	const struct kl_theme *theme;
	struct kl_theme table;
	kl_color moved;
	uint32_t dark;
	uint32_t id;
	unsigned shown;
	int same;
	int error;

	/* A light desktop with both sides new. */
	display = play_start(NEW_VERSION, NEW_VERSION);
	memset(&heard, 0, sizeof(heard));
	error = kl_appearance_open(display, changed, &heard, &watch);
	check(error == 0, "the watch opens");
	id = play.client.objects->id;

	/* Dark and another ground and text, without done: nothing changes yet. */
	dark = 1U;
	(void)kwl_emit(&play.client, id, EVENT_APPEARANCE, &dark, sizeof(dark));
	send_color(id, KL_THEME_V1_COLOR_GROUND, 0xff2f333bU);
	send_color(id, KL_THEME_V1_COLOR_TEXT, 0x00ffeeddU);
	(void)wl_display_roundtrip(display);
	shown = kl_appearance_get(NULL);
	check(shown == KL_APPEARANCE_LIGHT, "the appearance waits for done");
	same = theme_is(KL_APPEARANCE_LIGHT, KL_ACCENT_BLUE);
	check(same, "the theme waits for done");
	check(heard.calls == 0U, "no call before done");

	/* All of it with done, once; what was not told is the dark table's. */
	(void)kwl_emit(&play.client, id, EVENT_DONE, NULL, 0U);
	(void)wl_display_roundtrip(display);
	theme = kl_theme_default();
	keiui_theme_with(KL_APPEARANCE_DARK, KL_ACCENT_BLUE, &table);
	check(heard.calls == 1U, "one call at done");
	check(heard.appearance == KL_APPEARANCE_DARK, "the appearance at done");
	check(heard.text == 0xffffeeddU, "the program is called with the whole theme");
	check(theme->ground_top == 0xff2f333bU, "the ground told");
	check(theme->text == 0xffffeeddU, "the text told is opaque");
	check(theme->card == table.card, "a role not told is the table's");
	check(theme->text_secondary == table.text_secondary, "the quieter text not told is the table's");

	/* The other grounds move by 0x10 as the ground did; the opacity, the glass and the accent stay. */
	check(theme->ground_bottom == table.ground_bottom + 0x101010U, "the lower ground moves");
	check(theme->panel == table.panel + 0x101010U, "the panel moves");
	check(theme->control == table.control + 0x101010U, "a control moves and keeps its opacity");
	check(theme->glass_sidebar == table.glass_sidebar, "the veil on the glass stays");
	check(theme->accent == table.accent, "the accent stays");
	check(theme->danger == table.danger, "danger stays");

	/* A program's own ground: moved, stopped at the top, and its opacity as it is. */
	moved = kl_theme_follow(0xff000000U, 0x40102030U);
	check(moved == 0x40203040U, "a ground of the program's moves");
	moved = kl_theme_follow(0xff000000U, 0x00f0ffeeU);
	check(moved == 0x00fffffeU, "it stops at 255");
	moved = kl_theme_choose(0xff000000U, 0x40102030U);
	check(moved == 0x40102030U, "a colour with a meaning does not move");

	/* A role that is not known changes nothing and calls nobody: the appearance and the accent stay, the rest is told again. */
	send_color(id, KL_THEME_V1_COLOR_GROUND, 0xff2f333bU);
	send_color(id, KL_THEME_V1_COLOR_TEXT, 0x00ffeeddU);
	send_color(id, KA_COLORS, 0xffff0000U);
	send_color(id, 31U, 0xffff0000U);
	send_color(id, 0x80000000U, 0xffff0000U);
	send_color(id, 0xffffffffU, 0xffff0000U);
	(void)kwl_emit(&play.client, id, EVENT_DONE, NULL, 0U);
	(void)wl_display_roundtrip(display);
	check(heard.calls == 1U, "roles not known are passed over");
	check(theme->ground_top == 0xff2f333bU, "the ground is as it was");

	/* A black ground with nothing of its own: the grounds stop at 0. */
	send_color(id, KL_THEME_V1_COLOR_GROUND, 0U);
	(void)kwl_emit(&play.client, id, EVENT_DONE, NULL, 0U);
	(void)wl_display_roundtrip(display);
	check(theme->ground_top == 0xff000000U, "the ground is opaque whatever is told");
	check(theme->ground_bottom == 0xff000000U, "a ground stops at 0");
	moved = kl_theme_follow(0xffffffffU, 0xff1f232bU);
	check(moved == 0xff000000U, "the table's ground moves onto the ground told");
	moved = kl_theme_follow(0xffffffffU, 0x7f000000U);
	check(moved == 0x7f000000U, "black stops at 0 and keeps its opacity");

	/* The compositor's own telling brings the light table back, and nothing moves. */
	kwl_theme_changed(&play.server);
	(void)wl_display_roundtrip(display);
	same = theme_is(KL_APPEARANCE_LIGHT, KL_ACCENT_BLUE);
	check(same, "the light table is back");
	moved = kl_theme_follow(0x12345678U, 0xff000000U);
	check(moved == 0x12345678U, "nothing moves with the table's ground");

	/* The end. */
	kl_appearance_close(watch);
	play_end(display);
}

/* The two sides' tables and numbers are the same. */
static void
check_table(
	void)
{
	uint32_t colors[KA_COLORS];
	const struct kl_theme *table;
	unsigned appearance;
	int same;

	/* The roles' numbers. */
	check(KA_COLOR_GROUND == KL_THEME_V1_COLOR_GROUND, "the ground's number");
	check(KA_COLOR_CARD == KL_THEME_V1_COLOR_CARD, "the card's number");
	check(KA_COLOR_EDGE == KL_THEME_V1_COLOR_EDGE, "the edge's number");
	check(KA_COLOR_TEXT == KL_THEME_V1_COLOR_TEXT, "the text's number");
	check(KA_COLOR_TEXT_SECONDARY == KL_THEME_V1_COLOR_TEXT_SECONDARY, "the quieter text's number");

	/* The colours, and the theme of a system that tells none. */
	for (appearance = KL_APPEARANCE_LIGHT; appearance <= KL_APPEARANCE_DARK; appearance++) {
		ka_theme_colors(appearance, colors);
		table = keiui_theme_of(appearance);
		check(colors[KA_COLOR_GROUND] == table->ground_top, "the ground's colour");
		check(colors[KA_COLOR_CARD] == table->card, "the card's colour");
		check(colors[KA_COLOR_EDGE] == table->card_edge, "the edge's colour");
		check(colors[KA_COLOR_TEXT] == table->text, "the text's colour");
		check(colors[KA_COLOR_TEXT_SECONDARY] == table->text_secondary, "the quieter text's colour");
		keiui_theme_set(appearance, KL_ACCENT_GREEN);
		same = theme_is(appearance, KL_ACCENT_GREEN);
		check(same, "the theme set without a compositor is the table");
	}

	/* Back to where a program begins. */
	keiui_theme_set(KL_APPEARANCE_LIGHT, KL_ACCENT_BLUE);
}

int
main(void)
{
	/* The table, then the pairings: both new, one old on either side, both old. */
	check_table();
	check_pairing(NEW_VERSION, NEW_VERSION);
	check_pairing(OLD_VERSION, NEW_VERSION);
	check_pairing(NEW_VERSION, OLD_VERSION);
	check_pairing(OLD_VERSION, OLD_VERSION);

	/* What done holds together. */
	check_done();

	/* The result. */
	printf("keiland-theme: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
