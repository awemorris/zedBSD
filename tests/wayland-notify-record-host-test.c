/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the notifications' popup while the screen is recorded:
 * the popup (userland/desktop/wayland/notify-popup.c) over the real model
 * (notify.c) and movement (notify-flow.c), with a fake recording, clock and
 * drawing.
 *
 * The expected results are worked out by hand from the rules: while the
 * screen is recorded a notification goes straight to the log, but the
 * recording's own and urgent ones; one on the screen when the recording
 * begins goes to the log too; none is shown again after the recording.  A
 * body's line end that fits breaks the card's lines there; a later line end
 * is a space on the second line.  A window's recording keeps none off the
 * screen.  A text is 8 wide a character, so on a card 640 wide the body has
 * 544.
 *
 * Built and run by tests/wayland-notify-record-host-test.sh.
 */

#include "userland/desktop/wayland/notify-popup.c"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* The model, made fresh for each case, and how many went to the log unseen. */
static struct kwl_notify_model model;
static unsigned logged_arrivals;

/* The fake clock, whether pictures are taken, and the recording's own notification. */
static uint64_t clock_ms;
static int recording;
static uint32_t own_id;
static struct kwl_object *recorded_window;
static struct kwl_object window_stand_in;

/* The last two lines of a card's body drawn. */
static char drawn[4][600];
static unsigned drawn_count;

/* One server, the popup's. */
static struct kwl_server server;

static void expect(int condition, const char *what);
static void reset(void);
static uint32_t post(const char *title, const char *body, unsigned flags);
static void tick(void);
static uint32_t shown_id(void);
static size_t logged(uint32_t id);
static void check_recording(void);
static void check_card(void);

/* The popup's model. */
struct kwl_notify_model *
kwl_notify_model(void)
{
	return &model;
}

/* The shown one goes to the log, as the shell does it. */
void
kwl_notify_hide_shown(
	struct kwl_server *unused)
{
	struct kwl_notify_closed closed[2];
	size_t count;

	(void)unused;
	(void)kwl_notify_hide(&model, closed, &count);
}

/* The log's board is closed: only counted. */
void
kwl_notify_log_arrived(
	struct kwl_server *unused)
{
	(void)unused;
	logged_arrivals++;
}

int
kwl_notify_log_showing(void)
{
	return 0;
}

void
kwl_notify_log_tick(
	struct kwl_server *unused)
{
	(void)unused;
}

uint64_t
kwl_milliseconds(void)
{
	return clock_ms;
}

/* The fake recording. */
int
kwl_record_active(void)
{
	return recording;
}

int
kwl_record_notice(
	uint32_t id)
{
	return id != 0U && id == own_id;
}

struct kwl_object *
kwl_record_window_shown(void)
{
	return recorded_window;
}

struct kwl_object *
kwl_top_window(
	struct kwl_server *unused)
{
	(void)unused;
	return NULL;
}

/* The drawing: the texts of the body are kept, the rest is nothing. */
int32_t
glass_text_width(
	struct kwl_server *unused,
	enum glass_size size,
	const char *text)
{
	(void)unused;
	(void)size;
	return (int32_t)(8U * strlen(text));
}

void
glass_draw_text(
	struct kwl_server *unused,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)unused;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)limit;
	(void)color;
	if (drawn_count < 4U)
		(void)snprintf(drawn[drawn_count++], sizeof(drawn[0]), "%s", text);
}

void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	memset(shape, 0, sizeof(*shape));
}

void
glass_shape_draw(
	struct kwl_server *unused,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)unused;
	(void)command;
	(void)shape;
}

void
glass_draw_glyph(
	struct kwl_server *unused,
	struct kwl_list *command,
	enum glass_size size,
	unsigned index,
	int32_t x,
	int32_t baseline,
	const float *color)
{
	(void)unused;
	(void)command;
	(void)size;
	(void)index;
	(void)x;
	(void)baseline;
	(void)color;
}

void
glass_draw_mark(
	struct kwl_server *unused,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	unsigned pixels,
	enum glass_mark_look look,
	float opacity)
{
	(void)unused;
	(void)command;
	(void)x;
	(void)y;
	(void)pixels;
	(void)look;
	(void)opacity;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *unused)
{
	(void)unused;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *unused,
	unsigned kept)
{
	(void)unused;
	(void)kept;
}

const char *
kwl_notify_app_id(
	const struct kwl_server *unused,
	uint64_t client)
{
	(void)unused;
	(void)client;
	return "";
}

int
main(void)
{
	check_recording();
	check_card();

	printf("wayland-notify-record host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

/* Records a check. */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* A fresh model and popup, not recording. */
static void
reset(void)
{
	static int made;

	if (made)
		kwl_notify_model_free(&model);
	kwl_notify_model_init(&model);
	made = 1;
	memset(&popup, 0, sizeof(popup));
	logged_arrivals = 0U;
	recording = 0;
	own_id = 0U;
	clock_ms += 100000U;
	server.width = 1920U;
	server.height = 1080U;
	server.dirty = 0;
}

/* Posts one of the compositor's notifications. */
static uint32_t
post(
	const char *title,
	const char *body,
	unsigned flags)
{
	struct kwl_notify_closed closed[2];
	size_t count;
	uint32_t id;
	int error;

	id = 0U;
	error = kwl_notify_post(&model, 0U, 0U, 0U, "zedBSD", title, body, flags, 0, &id, closed, &count);
	expect(error == 0, "posted");
	return id;
}

/* One pass of the popup, a little later. */
static void
tick(void)
{
	clock_ms += 16U;
	kwl_notify_popup_tick(&server);
}

/* The one shown, or 0. */
static uint32_t
shown_id(void)
{
	const struct kwl_notification *item;

	item = kwl_notify_shown(&model);
	if (item == NULL)
		return 0U;
	return item->id;
}

/* Whether a notification is in the log. */
static size_t
logged(
	uint32_t id)
{
	const struct kwl_notification *log[8];
	size_t count;
	size_t index;

	count = kwl_notify_log(&model, log, 8U);
	for (index = 0U; index < count && index < 8U; index++) {
		if (log[index]->id == id)
			return 1U;
	}
	return 0U;
}

/* Who is shown while the screen is recorded. */
static void
check_recording(void)
{
	uint32_t first;
	uint32_t second;
	unsigned index;

	/* Not recording: shown. */
	reset();
	first = post("Mail", "New message", 0U);
	tick();
	expect(shown_id() == first && popup.flow.current.id == first, "shown when not recording");

	/* A recording that begins takes it off the screen into the log. */
	recording = 1;
	tick();
	expect(shown_id() == 0U && popup.flow.current.id == 0U && logged(first) && logged_arrivals == 1U,
	    "the one on the screen goes to the log");

	/* While recorded, one more goes straight to the log. */
	reset();
	recording = 1;
	first = post("Mail", "New message", 0U);
	second = post("Calendar", "Meeting", 0U);
	tick();
	expect(shown_id() == 0U && logged(first) && logged(second) && logged_arrivals == 2U, "both to the log unseen");

	/* None of them comes back after the recording. */
	recording = 0;
	for (index = 0U; index < 3U; index++)
		tick();
	expect(shown_id() == 0U && popup.flow.current.id == 0U, "not shown again");

	/* An urgent one is shown. */
	reset();
	recording = 1;
	first = post("Battery", "Low", KWL_NOTIFY_URGENT);
	tick();
	expect(shown_id() == first && popup.flow.current.id == first, "urgent shown");
	tick();
	expect(shown_id() == first, "urgent stays");

	/* The recording's own is shown, also while it stays. */
	reset();
	recording = 1;
	first = post("The recording is not smooth", "This device cannot keep up with the screen.", 0U);
	own_id = first;
	second = post("Mail", "New message", 0U);
	tick();
	expect(shown_id() == first && popup.flow.current.id == first, "own shown");
	tick();
	expect(shown_id() == first && !logged(first) && !logged(second), "own stays, the other waits");

	/* A window's recording shows them all: they are not in its pictures. */
	reset();
	recording = 1;
	recorded_window = &window_stand_in;
	first = post("Mail", "New message", 0U);
	tick();
	expect(shown_id() == first && popup.flow.current.id == first && !logged(first), "shown while a window is recorded");
	recorded_window = NULL;
}

/* The card's two lines of a body with line ends. */
static void
check_card(void)
{
	const struct kwl_notification *item;
	uint32_t id;

	/* The path on the first line, the two sentences on the second, the second line end a space. */
	reset();
	id = post("Recording saved",
	    "~/Videos/a.mp4\nThe sound of this device is missing or incomplete.\nThe microphone is missing or incomplete.", 0U);
	item = kwl_notify_find(&model, id);
	drawn_count = 0U;
	kwl_notify_draw_card(&server, NULL, item, 0, 0, 640, 1.0f);
	expect(drawn_count == 4U && strcmp(drawn[2], "~/Videos/a.mp4") == 0, "the path alone on the first line");
	expect(strcmp(drawn[3], "The sound of this device is missing or incomplete. The microphone is missing or incomplete.") == 0,
	    "the sentences on the second");

	/* A body with no line end that fits is one line. */
	reset();
	id = post("Mail", "Short body", 0U);
	item = kwl_notify_find(&model, id);
	drawn_count = 0U;
	kwl_notify_draw_card(&server, NULL, item, 0, 0, 640, 1.0f);
	expect(drawn_count == 3U && strcmp(drawn[2], "Short body") == 0, "one line");
}
