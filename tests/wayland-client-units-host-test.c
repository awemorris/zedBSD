/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a window's units (userland/desktop/wayland/client-units.c)
 * and of the configure and the preferred scale that tell them (protocol.c,
 * surface-outputs.c), and of the places of a window's sub-surfaces
 * (subsurface.c).
 *
 * A fullscreen window of the game content type takes the display's pixels as
 * its units; every other window keeps the logical units.  The units move with
 * a configure, its acknowledgment, the commit after it and the image taken.
 * The expected values are worked out by hand from those rules for a display
 * of 1920 by 1080 pixels, not read from the code's output.
 *
 * Built and run by tests/wayland-client-units-host-test.sh.
 */

#include "userland/desktop/wayland/protocol.c"
#include "userland/desktop/wayland/scanout-rules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most events one step sends, and the words kept of each. */
#define EMITS_MAX	8
#define EMIT_WORDS	5

/* The ids of the window's objects. */
#define ID_SURFACE	10U
#define ID_XDG		11U
#define ID_TOPLEVEL	12U
#define ID_FRACTIONAL	13U

/* The display in pixels. */
#define PIXEL_WIDTH	1920U
#define PIXEL_HEIGHT	1080U

/* One event the wire was given: the object, the event and its first words. */
struct emitted {
	uint32_t object;
	uint32_t opcode;
	uint32_t words[EMIT_WORDS];
};

/* A scale of the display and the logical size of 1920 by 1080 at it, worked out by hand. */
struct scale_case {
	unsigned scale120;
	uint32_t width;
	uint32_t height;
};

/* One window and what it hangs from. */
struct window_set {
	struct kwl_server server;
	struct kwl_client client;
	struct kwl_object surface;
	struct kwl_object role;
	struct kwl_object top;
	struct kwl_object fractional;
	struct kwl_object buffer;
};

/* The events sent since the last clear. */
static struct emitted emits[EMITS_MAX];
static int emit_count;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check_int(long long got, long long want, const char *name);
static void window_make(struct window_set *set, unsigned scale120, uint32_t width, uint32_t height);
static void configure_send(struct window_set *set);
static void check_configure(const struct window_set *set, int first, uint32_t width, uint32_t height, const char *name);
static void check_preferred(uint32_t scale, const char *name);
static void case_conversions(void);
static void case_wanted(void);
static void case_configure(const struct scale_case *scale);
static void case_orders(void);
static void case_acknowledge(void);
static void case_list(void);
static void case_commit(void);
static void case_subsurfaces(void);
static void child_make(struct window_set *set, struct kwl_object *child, struct kwl_object *buffer, struct kwl_object *parent, int32_t x, int32_t y);

/* Stub: the wire records the event. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	struct emitted *emitted;

	(void)client;

	/* An event past the room is a failure of the check. */
	if (emit_count == EMITS_MAX) {
		failures++;
		return 0;
	}

	/* Keeps the first words of the event. */
	emitted = &emits[emit_count];
	memset(emitted, 0, sizeof(*emitted));
	emitted->object = id;
	emitted->opcode = opcode;
	if (size > sizeof(emitted->words))
		size = sizeof(emitted->words);
	memcpy(emitted->words, payload, size);
	emit_count++;
	return 0;
}

/* Stub: no window is being resized. */
unsigned
kwl_toplevel_resizing(
	const struct kwl_server *server,
	const struct kwl_object *surface)
{
	(void)server;
	(void)surface;
	return 0U;
}

/* Stub: no decoration is to configure. */
int
kwl_decoration_configure(
	struct kwl_object *surface,
	uint32_t serial)
{
	(void)surface;
	(void)serial;
	return 0;
}

/* Stub: every window is on the anchor. */
unsigned
kwl_window_output(
	struct kwl_object *surface)
{
	(void)surface;
	return 0U;
}

/* Stub: a buffer's size is the one its image was imported with. */
void
kwl_buffer_size(
	const struct kwl_object *buffer,
	uint32_t *width,
	uint32_t *height)
{
	*width = buffer->gpu_width;
	*height = buffer->gpu_height;
}

/* Stubs: a commit of a surface with no image touches none of these parts. */
void
kwl_keyboard_surface_commit(
	struct kwl_object *surface)
{
	(void)surface;
}

void
kwl_content_type_commit(
	struct kwl_object *surface)
{
	(void)surface;
}

void
kwl_panels_commit(
	struct kwl_object *surface)
{
	(void)surface;
}

void
kwl_desktop_commit(
	struct kwl_object *surface)
{
	(void)surface;
}

void
kwl_decoration_commit(
	struct kwl_object *surface)
{
	(void)surface;
}

int
kwl_log_frames(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

uint64_t
kwl_microseconds(void)
{
	return 0U;
}

void
kwl_buffer_get(
	struct kwl_object *buffer)
{
	(void)buffer;
}

void
kwl_buffer_put(
	struct kwl_object *buffer)
{
	(void)buffer;
}

/* Stub: no bar takes room from the bounds a window is told. */
int32_t
kwl_plain_bar_top(
	const struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Stub: a mark that depends on each word and on their order. */
uint64_t
kwl_mark_word(
	uint64_t mark,
	uint64_t word)
{
	return mark * 1000003U + word;
}

/* Runs every case and reports the count. */
int
main(void)
{
	static const struct scale_case scales[] = {
		{ 120U, 1920U, 1080U },
		{ 150U, 1536U, 864U },
		{ 180U, 1280U, 720U },
		{ 240U, 960U, 540U }
	};
	unsigned i;

	/* The values of the units alone. */
	case_conversions();
	case_wanted();

	/* The configure and the preferred scale at each scale of the display. */
	for (i = 0U; i < sizeof(scales) / sizeof(scales[0]); i++)
		case_configure(&scales[i]);

	/* The orders of the steps, and the acknowledgment. */
	case_orders();
	case_acknowledge();
	case_list();
	case_commit();
	case_subsurfaces();

	/* Succeeded: reports what the cases found. */
	printf("wayland-client-units-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check and reports one that fails. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	/* The values of the failed check. */
	failures++;
	printf("FAIL %s: got %lld, want %lld\n", name, got, want);
}

/* Makes a window of 800 by 600, not fullscreen, on a display of the given scale. */
static void
window_make(
	struct window_set *set,
	unsigned scale120,
	uint32_t width,
	uint32_t height)
{
	/* The display: its logical size and its pixels. */
	memset(set, 0, sizeof(*set));
	set->server.scale120 = scale120;
	set->server.width = width;
	set->server.height = height;
	set->server.pixel_width = PIXEL_WIDTH;
	set->server.pixel_height = PIXEL_HEIGHT;

	/* The client and its window's objects. */
	set->client.server = &set->server;
	set->client.number = 1U;
	set->surface.client = &set->client;
	set->surface.kind = KWL_SURFACE;
	set->surface.id = ID_SURFACE;
	set->surface.role = &set->role;
	set->surface.fractional = &set->fractional;
	set->surface.window_width = 800;
	set->surface.window_height = 600;
	set->surface.configured = 1U;
	set->role.client = &set->client;
	set->role.kind = KWL_XDG_SURFACE;
	set->role.id = ID_XDG;
	set->role.surface = &set->surface;
	set->role.top = &set->top;
	set->top.client = &set->client;
	set->top.kind = KWL_TOPLEVEL;
	set->top.id = ID_TOPLEVEL;
	set->top.version = 1U;
	set->fractional.client = &set->client;
	set->fractional.kind = KWL_FRACTIONAL_SCALE;
	set->fractional.id = ID_FRACTIONAL;

	/* An image of the display's pixels. */
	set->buffer.client = &set->client;
	set->buffer.kind = KWL_BUFFER;
	set->buffer.gpu_width = PIXEL_WIDTH;
	set->buffer.gpu_height = PIXEL_HEIGHT;
}

/* Sends the window its configure, keeping only this step's events. */
static void
configure_send(
	struct window_set *set)
{
	int error;

	/* The events of this configure alone are checked. */
	emit_count = 0;
	error = kwl_window_send_configure(&set->surface);
	check_int(error, 0, "send configure");
}

/* Checks the toplevel configure at the given place among the step's events, and the xdg_surface one after it. */
static void
check_configure(
	const struct window_set *set,
	int first,
	uint32_t width,
	uint32_t height,
	const char *name)
{
	check_int(emit_count, first + 2, name);
	if (emit_count != first + 2)
		return;

	/* The toplevel's size, then the serial that commits it. */
	check_int(emits[first].object, ID_TOPLEVEL, name);
	check_int(emits[first].words[0], width, name);
	check_int(emits[first].words[1], height, name);
	check_int(emits[first + 1].object, ID_XDG, name);
	check_int(emits[first + 1].words[0], set->surface.configure_serial, name);
}

/* Checks that the step's first event tells the preferred scale. */
static void
check_preferred(
	uint32_t scale,
	const char *name)
{
	check_int(emits[0].object, ID_FRACTIONAL, name);
	check_int(emits[0].words[0], scale, name);
}

/* The conversions of values, for a window in pixels and one not. */
static void
case_conversions(void)
{
	static struct window_set set;

	/* A window whose image shown is in pixels, on a display of 125 %. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	set.surface.units_pixels = 1U;

	/* From the client's pixels to the logical units. */
	check_int(kwl_units_from_client(&set.surface, 1920), 1536, "from 1920 at 150");
	check_int(kwl_units_from_client(&set.surface, 1080), 864, "from 1080 at 150");
	check_int(kwl_units_from_client(&set.surface, -10), -8, "from -10 at 150");
	check_int(kwl_units_from_client(&set.surface, 1366), 1093, "from 1366 at 150");
	check_int(kwl_units_from_client(&set.surface, 768), 614, "from 768 at 150");

	/* To the client's pixels, places in 24.8 fixed point too. */
	check_int(kwl_units_to_client(&set.surface, 196608), 245760, "to 768 units at 150");
	check_int(kwl_units_to_client(&set.surface, 393215), 491519, "to the last of 1536 at 150");
	check_int(kwl_units_to_client(&set.surface, -8), -10, "to -8 at 150");
	check_int(kwl_units_to_client(&set.surface, 1093), 1366, "to 1093 at 150");

	/* The other scales. */
	set.server.scale120 = 180U;
	check_int(kwl_units_from_client(&set.surface, 1920), 1280, "from 1920 at 180");
	set.server.scale120 = 240U;
	check_int(kwl_units_from_client(&set.surface, 1080), 540, "from 1080 at 240");

	/* A window in logical units, and no surface, keep every value. */
	set.surface.units_pixels = 0U;
	set.server.scale120 = 150U;
	check_int(kwl_units_from_client(&set.surface, 1920), 1920, "logical from");
	check_int(kwl_units_to_client(&set.surface, 1093), 1093, "logical to");
	check_int(kwl_units_from_client(NULL, -10), -10, "no surface from");
	check_int(kwl_units_to_client(NULL, 196608), 196608, "no surface to");
}

/* Which surfaces are wanted in pixels. */
static void
case_wanted(void)
{
	static struct window_set set;
	struct kwl_object sub;
	struct kwl_object popup;
	struct kwl_object popup_role;
	struct kwl_object popup_surface;
	struct kwl_object lone;
	struct kwl_object chain[20];
	unsigned i;

	/* A fullscreen game on the anchor, and each fact that takes it away. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	check_int(kwl_units_wanted(&set.surface), 1, "fullscreen game");
	set.surface.fullscreen = 0U;
	check_int(kwl_units_wanted(&set.surface), 0, "windowed game");
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_VIDEO;
	check_int(kwl_units_wanted(&set.surface), 0, "fullscreen video");
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	set.surface.output = 1U;
	check_int(kwl_units_wanted(&set.surface), 0, "game on a head");
	set.surface.output = KWL_PLANE_ANCHOR;
	check_int(kwl_units_wanted(NULL), 0, "no surface");

	/* A sub-surface answers as its window does. */
	memset(&sub, 0, sizeof(sub));
	sub.client = &set.client;
	sub.sub_parent = &set.surface;
	check_int(kwl_units_wanted(&sub), 1, "sub-surface");

	/* So does a popup, on the window or on its sub-surface. */
	memset(&popup, 0, sizeof(popup));
	memset(&popup_role, 0, sizeof(popup_role));
	memset(&popup_surface, 0, sizeof(popup_surface));
	popup.kind = KWL_POPUP;
	popup.popup_parent = &set.surface;
	popup_role.top = &popup;
	popup_surface.client = &set.client;
	popup_surface.role = &popup_role;
	check_int(kwl_units_wanted(&popup_surface), 1, "popup");
	popup.popup_parent = &sub;
	check_int(kwl_units_wanted(&popup_surface), 1, "popup of a sub-surface");

	/* Their conversions are their window's. */
	set.surface.units_pixels = 1U;
	check_int(kwl_units_from_client(&sub, 1920), 1536, "sub-surface from");
	check_int(kwl_units_from_client(&popup_surface, 1920), 1536, "popup from");
	set.surface.units_pixels = 0U;

	/* A popup without a parent, and a surface with no role, belong to no window. */
	popup.popup_parent = NULL;
	check_int(kwl_units_wanted(&popup_surface), 0, "popup without parent");
	memset(&lone, 0, sizeof(lone));
	lone.client = &set.client;
	check_int(kwl_units_wanted(&lone), 0, "surface without role");

	/* A chain of parents longer than the limit is given up. */
	memset(chain, 0, sizeof(chain));
	for (i = 0U; i < 19U; i++)
		chain[i].sub_parent = &chain[i + 1U];
	chain[19].sub_parent = &set.surface;
	check_int(kwl_units_wanted(&chain[0]), 0, "endless chain");
	check_int(kwl_units_wanted(&chain[10]), 1, "chain within the limit");
}

/* A game's fullscreen and back, and a video's, at one scale of the display. */
static void
case_configure(
	const struct scale_case *scale)
{
	static struct window_set set;
	int first;

	/* The first configure of the window tells the scale, and its own size. */
	window_make(&set, scale->scale120, scale->width, scale->height);
	configure_send(&set);
	check_preferred(scale->scale120, "windowed scale");
	check_configure(&set, 1, 800U, 600U, "windowed size");

	/* At 100 % nothing is told twice; else the scale of one comes before the size. */
	first = 0;
	if (scale->scale120 != 120U)
		first = 1;

	/* The game's fullscreen: the display's pixels. */
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	configure_send(&set);
	if (first != 0)
		check_preferred(120U, "game fullscreen scale");
	check_configure(&set, first, 1920U, 1080U, "game fullscreen size");

	/* Out of fullscreen: the display's scale again, and the size before. */
	set.surface.fullscreen = 0U;
	configure_send(&set);
	if (first != 0)
		check_preferred(scale->scale120, "windowed again scale");
	check_configure(&set, first, 800U, 600U, "windowed again size");

	/* A video's fullscreen stays in the logical units. */
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_VIDEO;
	configure_send(&set);
	check_configure(&set, 0, scale->width, scale->height, "video fullscreen size");
}

/* The content type after fullscreen and before it, the way back, and a change of the display's scale. */
static void
case_orders(void)
{
	static struct window_set set;
	static struct window_set other;

	/* Fullscreen first, then a game. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	configure_send(&set);
	check_preferred(150U, "plain fullscreen scale");
	check_configure(&set, 1, 1536U, 864U, "plain fullscreen size");
	check_int(kwl_units_stale(&set.surface), 0, "stale of a plain fullscreen");
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	check_int(kwl_units_stale(&set.surface), 1, "stale when it became a game");
	configure_send(&set);
	check_preferred(120U, "became a game scale");
	check_configure(&set, 1, 1920U, 1080U, "became a game size");
	check_int(kwl_units_stale(&set.surface), 0, "stale after the configure");

	/* A game first, then fullscreen: the same end. */
	window_make(&other, 150U, 1536U, 864U);
	configure_send(&other);
	other.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	check_int(kwl_units_stale(&other.surface), 0, "stale of a windowed game");
	other.surface.fullscreen = 1U;
	check_int(kwl_units_stale(&other.surface), 1, "stale of a game going fullscreen");
	configure_send(&other);
	check_preferred(120U, "game then fullscreen scale");
	check_configure(&other, 1, 1920U, 1080U, "game then fullscreen size");
	check_int(kwl_units_stale(&other.surface), 0, "stale of the other after the configure");
	check_int(set.fractional.fractional_told, other.fractional.fractional_told, "same scale in both orders");
	check_int(set.surface.units_told[set.surface.units_told_count - 1U].pixels, 1, "first order told pixels");
	check_int(other.surface.units_told[other.surface.units_told_count - 1U].pixels, 1, "second order told pixels");

	/* The display at 150 % while fullscreen: the size and the units stay. */
	set.server.scale120 = 180U;
	set.server.width = 1280U;
	set.server.height = 720U;
	check_int(kwl_units_stale(&set.surface), 0, "stale after the scale changed");
	configure_send(&set);
	check_configure(&set, 0, 1920U, 1080U, "size after the scale changed");

	/* No longer a game while fullscreen. */
	set.server.scale120 = 150U;
	set.server.width = 1536U;
	set.server.height = 864U;
	set.surface.content_type = 0U;
	check_int(kwl_units_stale(&set.surface), 1, "stale when no longer a game");
	configure_send(&set);
	check_preferred(150U, "no longer a game scale");
	check_configure(&set, 1, 1536U, 864U, "no longer a game size");
	check_int(kwl_units_stale(&set.surface), 0, "stale after the way back");

	/* At 100 % nothing is ever stale. */
	window_make(&set, 120U, 1920U, 1080U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	check_int(kwl_units_stale(&set.surface), 0, "stale of a game at 100 %");
	set.surface.content_type = 0U;
	check_int(kwl_units_stale(&set.surface), 0, "stale of no game at 100 %");
}

/* The units move with the acknowledged configure and the image taken. */
static void
case_acknowledge(void)
{
	static struct window_set set;
	uint32_t width;
	uint32_t height;
	uint32_t serial;

	/* A game goes fullscreen; the image shown was drawn before. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.current = &set.buffer;
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	configure_send(&set);
	serial = set.surface.configure_serial;

	/* A commit before the acknowledgment is in the units before. */
	kwl_units_committed(&set.surface);
	kwl_units_adopted(&set.surface);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1920, "before the acknowledgment, width");
	check_int(height, 1080, "before the acknowledgment, height");
	check_int(set.server.dirty, 0, "nothing to draw again");

	/* Acknowledged alone does not move the image shown. */
	kwl_units_acknowledged(&set.surface, serial);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1920, "after the acknowledgment alone, width");
	kwl_units_committed(&set.surface);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1920, "queued and not taken, width");

	/* The image taken shows the window's pixels on the display's pixels. */
	kwl_units_adopted(&set.surface);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1536, "taken, width");
	check_int(height, 864, "taken, height");
	check_int(set.server.dirty, 1, "drawn again");

	/* Back from a game: the same steps the other way. */
	set.surface.content_type = 0U;
	configure_send(&set);
	serial = set.surface.configure_serial;
	kwl_units_committed(&set.surface);
	kwl_units_adopted(&set.surface);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1536, "way back not acknowledged, width");
	kwl_units_acknowledged(&set.surface, serial);
	kwl_units_committed(&set.surface);
	kwl_units_adopted(&set.surface);
	kwl_surface_size(&set.surface, &width, &height);
	check_int(width, 1920, "way back taken, width");
	check_int(height, 1080, "way back taken, height");
}

/* The list of configures not acknowledged. */
static void
case_list(void)
{
	static struct window_set set;
	unsigned i;

	/* One configure of pixels and one of logical units, both waiting. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	kwl_units_configured(&set.surface, 10U);
	set.surface.content_type = 0U;
	kwl_units_configured(&set.surface, 20U);
	check_int(set.surface.units_told_count, 2, "two waiting");

	/* Each acknowledgment takes up its own. */
	kwl_units_acknowledged(&set.surface, 10U);
	check_int(set.surface.units_acked, 1, "the first acknowledged");
	kwl_units_acknowledged(&set.surface, 20U);
	check_int(set.surface.units_acked, 0, "the second acknowledged");
	check_int(set.surface.units_told_count, 0, "none waiting");

	/* A configure that changes nothing is not kept. */
	kwl_units_configured(&set.surface, 21U);
	check_int(set.surface.units_told_count, 0, "unchanged not kept");

	/* Five changes within one configure each never pass the list's end. */
	for (i = 0U; i < 5U; i++) {
		set.surface.content_type = 0U;
		if ((i % 2U) == 0U)
			set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
		kwl_units_configured(&set.surface, 31U + i);
	}
	check_int(set.surface.units_told_count, 4, "the list is full");
	check_int(set.surface.units_told[0].serial, 32, "the oldest given up");
	check_int(set.surface.units_told[3].serial, 35, "the newest last");
	check_int(set.surface.units_told[3].pixels, 1, "the newest is pixels");
	kwl_units_acknowledged(&set.surface, 35U);
	check_int(set.surface.units_acked, 1, "all acknowledged");
	check_int(set.surface.units_told_count, 0, "the list is empty");
}

/* A commit tells a fullscreen game's window its units, and tells its popup nothing. */
static void
case_commit(void)
{
	static struct window_set set;
	struct kwl_object popup;
	struct kwl_object popup_role;
	struct kwl_object popup_surface;
	int error;

	/* A popup on a fullscreen game's window at 125 %, configured and acknowledged. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	memset(&popup, 0, sizeof(popup));
	memset(&popup_role, 0, sizeof(popup_role));
	memset(&popup_surface, 0, sizeof(popup_surface));
	popup.client = &set.client;
	popup.kind = KWL_POPUP;
	popup.id = 22U;
	popup.version = 6U;
	popup.popup_parent = &set.surface;
	popup_role.client = &set.client;
	popup_role.kind = KWL_XDG_SURFACE;
	popup_role.id = 21U;
	popup_role.surface = &popup_surface;
	popup_role.top = &popup;
	popup_surface.client = &set.client;
	popup_surface.kind = KWL_SURFACE;
	popup_surface.id = 20U;
	popup_surface.role = &popup_role;
	popup_surface.configured = 1U;
	popup_surface.acknowledged = 1U;

	/* The popup's commit sends no event. */
	emit_count = 0;
	error = surface_commit(&popup_surface);
	check_int(error, 0, "popup commit");
	check_int(emit_count, 0, "popup commit sends nothing");

	/* The window's own commit sends the scale and the size. */
	set.surface.acknowledged = 1U;
	emit_count = 0;
	error = surface_commit(&set.surface);
	check_int(error, 0, "window commit");
	check_preferred(120U, "window commit scale");
	check_configure(&set, 1, 1920U, 1080U, "window commit size");
}

/* Makes a sub-surface above its parent at a place in the client's units, with an image of the buffer's size. */
static void
child_make(
	struct window_set *set,
	struct kwl_object *child,
	struct kwl_object *buffer,
	struct kwl_object *parent,
	int32_t x,
	int32_t y)
{
	/* The sub-surface and the place it was given. */
	memset(child, 0, sizeof(*child));
	child->client = &set->client;
	child->kind = KWL_SURFACE;
	child->sub_parent = parent;
	child->sub_above = 1U;
	child->sub_x = x;
	child->sub_y = y;
	child->current = buffer;

	/* It is the parent's only child. */
	parent->sub_children = child;
}

/* Where the sub-surfaces of a window are drawn, hit and marked, in pixels and not. */
static void
case_subsurfaces(void)
{
	static struct window_set set;
	static struct kwl_object child;
	static struct kwl_object grand;
	static struct kwl_object child_buffer;
	static struct kwl_object grand_buffer;
	struct kwl_object *found;
	uint64_t pixels_mark;
	uint64_t logical_mark;

	/* A fullscreen game's window in pixels at 125 %, a sub-surface on it and one on that. */
	window_make(&set, 150U, 1536U, 864U);
	set.surface.fullscreen = 1U;
	set.surface.content_type = KWL_SCANOUT_CONTENT_GAME;
	set.surface.units_pixels = 1U;
	memset(&child_buffer, 0, sizeof(child_buffer));
	child_buffer.kind = KWL_BUFFER;
	child_buffer.gpu_width = 200U;
	child_buffer.gpu_height = 100U;
	memset(&grand_buffer, 0, sizeof(grand_buffer));
	grand_buffer.kind = KWL_BUFFER;
	grand_buffer.gpu_width = 50U;
	grand_buffer.gpu_height = 25U;
	child_make(&set, &child, &child_buffer, &set.surface, 1000, 500);
	child_make(&set, &grand, &grand_buffer, &child, 100, 50);

	/* Drawn: the places only, with no image to compose. */
	child.current = NULL;
	grand.current = NULL;
	kwl_subsurface_draw(&set.server, NULL, &set.surface, 0.0f, 0.0f, 1.0f, 1.0f, 1U);
	check_int(child.x, 800, "drawn sub-surface x in pixels");
	check_int(child.y, 400, "drawn sub-surface y in pixels");
	check_int(grand.x, 880, "drawn inner sub-surface x in pixels");
	check_int(grand.y, 440, "drawn inner sub-surface y in pixels");

	/* Hit at the same places, each one unit in and out. */
	set.surface.current = &set.buffer;
	child.current = &child_buffer;
	grand.current = &grand_buffer;
	child.x = 0;
	child.y = 0;
	grand.x = 0;
	grand.y = 0;
	found = kwl_subsurface_at(&set.surface, 800, 400);
	check_int(found == &child, 1, "hit the sub-surface in pixels");
	found = kwl_subsurface_at(&set.surface, 799, 400);
	check_int(found == &set.surface, 1, "left of the sub-surface in pixels");
	found = kwl_subsurface_at(&set.surface, 880, 440);
	check_int(found == &grand, 1, "hit the inner sub-surface in pixels");
	found = kwl_subsurface_at(&set.surface, 879, 440);
	check_int(found == &child, 1, "left of the inner sub-surface in pixels");

	/* Marked as a logical tree at the logical places and sizes would be. */
	pixels_mark = kwl_subsurface_mark(1U, &set.surface, 0, 0);
	set.surface.units_pixels = 0U;
	set.buffer.gpu_width = 1536U;
	set.buffer.gpu_height = 864U;
	child_buffer.gpu_width = 160U;
	child_buffer.gpu_height = 80U;
	grand_buffer.gpu_width = 40U;
	grand_buffer.gpu_height = 20U;
	child.sub_x = 800;
	child.sub_y = 400;
	grand.sub_x = 80;
	grand.sub_y = 40;
	logical_mark = kwl_subsurface_mark(1U, &set.surface, 0, 0);
	check_int(pixels_mark == logical_mark, 1, "mark of the places in pixels");

	/* A window not in pixels keeps every value. */
	set.buffer.gpu_width = PIXEL_WIDTH;
	set.buffer.gpu_height = PIXEL_HEIGHT;
	child_buffer.gpu_width = 200U;
	child_buffer.gpu_height = 100U;
	grand_buffer.gpu_width = 50U;
	grand_buffer.gpu_height = 25U;
	child.sub_x = 1000;
	child.sub_y = 500;
	grand.sub_x = 100;
	grand.sub_y = 50;
	found = kwl_subsurface_at(&set.surface, 1000, 500);
	check_int(found == &child, 1, "hit the sub-surface not in pixels");
	found = kwl_subsurface_at(&set.surface, 999, 500);
	check_int(found == &set.surface, 1, "left of the sub-surface not in pixels");
	found = kwl_subsurface_at(&set.surface, 1100, 550);
	check_int(found == &grand, 1, "hit the inner sub-surface not in pixels");
	check_int(child.x, 1000, "sub-surface x not in pixels");
	check_int(grand.y, 550, "inner sub-surface y not in pixels");
}
