/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the Sound page of the system indicator's popup
 * (userland/desktop/wayland/volume.c): where its places stand, what it draws
 * on each side, what a press, the head's slider and mute button and the wheel
 * ask of the sound service, what is said without sound and after a refused
 * request, that a press on an endpoint that went does nothing, and that its
 * lines in the log name no device.  The popup's frame is the real one; the
 * sound service, the glass and the rest of the desktop are stubs.
 *
 * The expected places are worked out by hand from the measures of the popup
 * (the comments show the arithmetic), not taken from what the code prints.
 * The stub text is eight units a byte wide, and the accent's stub writes the
 * part it was asked for into the colour.
 *
 * The output is 1920x1080, the bar 44 high and the status pill ends at 1900,
 * so the popup is 600x292 at 1300,50; the two panes' contents are 266 wide at
 * 1322,118 and 1612,118, both 202 high.  The head is at 1316,66, 568 wide and
 * 38 high.
 */

#include "userland/desktop/wayland/volume.c"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/record.h"
#include "userland/desktop/wayland/status-frame.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most drawing calls one case keeps. */
#define TEST_DRAWN	128U

/* The contents' width of each pane. */
#define TEST_WIDTH	266

/* A text drawn: its words, place, limit and colour. */
struct test_text {
	char words[200];
	int32_t x;
	int32_t baseline;
	int32_t limit;
	float colour[4];
};

/* An icon drawn: which, and its place. */
struct test_icon {
	unsigned icon;
	int32_t x;
	int32_t y;
};

/* A solid drawn: its place, size and colour. */
struct test_solid {
	float x;
	float y;
	float width;
	float height;
	float colour[4];
};

/* A glyph drawn: its place. */
struct test_glyph {
	int32_t x;
	int32_t y;
};

/* What was drawn since the last draw began. */
static struct test_text test_texts[TEST_DRAWN];
static unsigned test_text_count;
static struct test_icon test_icons[TEST_DRAWN];
static unsigned test_icon_count;
static struct test_solid test_solids[TEST_DRAWN];
static unsigned test_solid_count;
static struct test_glyph test_glyphs[TEST_DRAWN];
static unsigned test_glyph_count;

/* What the sound service was asked, and what it answers. */
static unsigned stub_routes;
static uint32_t stub_route_output;
static uint32_t stub_route_input;
static int stub_route_error;
static unsigned stub_volumes;
static unsigned stub_volume_left;
static unsigned stub_volume_muted;
static unsigned stub_feedbacks;

/* What the next update reports: the bits, the state and the endpoints. */
static unsigned stub_changed;
static struct kl_backend_audio_state stub_state;
static struct kl_backend_audio_endpoint stub_endpoints[KL_BACKEND_AUDIO_ENDPOINTS_MAX];
static size_t stub_endpoint_count;
static int32_t stub_damage_bottom;
static uint32_t stub_output_width = 1920U;

/* The command last started. */
static char stub_command[256];
static unsigned stub_spawns;

/* The time, the link's address, the gpu's record the frame cuts in, and the server. */
static uint64_t stub_now = 5000U;
static int stub_audio;
static struct kwl_compose stub_compose;
static struct kwl_notify_model stub_model;
static struct kwl_server server;

/* The log the frame and the page write, and the checks' own output. */
static int test_output = -1;
static FILE *test_log;
static unsigned test_failures;

static void check(int good, const char *what);

/* The words are as the source has them. */
const char *kl_tr(const char *msgid) { return msgid; }
const char *kl_trc(const char *context, const char *msgid) { (void)context; return msgid; }
const char *kl_trn(const char *singular, const char *plural, unsigned long count) { return count == 1UL ? singular : plural; }

/* The glass: widths of eight a byte, and what is drawn is kept. */
int32_t glass_text_width(struct kwl_server *s, enum glass_size size, const char *text) { (void)s; (void)size; return 8 * (int32_t)strlen(text); }
int32_t glass_glyph_advance(struct kwl_server *s, enum glass_size size, unsigned index) { (void)s; (void)size; (void)index; return 8; }

void
glass_draw_glyph(
	struct kwl_server *s,
	struct kwl_list *c,
	enum glass_size size,
	unsigned index,
	int32_t x,
	int32_t y,
	const float *color)
{
	(void)s;
	(void)c;
	(void)size;
	(void)index;
	(void)color;
	if (test_glyph_count >= TEST_DRAWN)
		return;
	test_glyphs[test_glyph_count].x = x;
	test_glyphs[test_glyph_count].y = y;
	test_glyph_count++;
}

void
glass_draw_text(
	struct kwl_server *s,
	struct kwl_list *c,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_text *drawn;

	(void)s;
	(void)c;
	(void)size;
	if (test_text_count >= TEST_DRAWN)
		return;
	drawn = &test_texts[test_text_count++];
	(void)snprintf(drawn->words, sizeof(drawn->words), "%s", text);
	drawn->x = x;
	drawn->baseline = baseline;
	drawn->limit = limit;
	memcpy(drawn->colour, color, sizeof(drawn->colour));
}

void
glass_draw_text_centred(
	struct kwl_server *s,
	struct kwl_list *c,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	glass_draw_text(s, c, size, centre, baseline, text, limit, color);
}

void
glass_draw_icon(
	struct kwl_server *s,
	struct kwl_list *c,
	unsigned icon,
	int32_t x,
	int32_t y,
	unsigned pixels,
	const float *color)
{
	(void)s;
	(void)c;
	(void)pixels;
	(void)color;
	if (test_icon_count >= TEST_DRAWN)
		return;
	test_icons[test_icon_count].icon = icon;
	test_icons[test_icon_count].x = x;
	test_icons[test_icon_count].y = y;
	test_icon_count++;
}

void
glass_draw_solid(
	struct kwl_server *s,
	struct kwl_list *c,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct test_solid *drawn;

	(void)s;
	(void)c;
	(void)radius;
	if (test_solid_count >= TEST_DRAWN)
		return;
	drawn = &test_solids[test_solid_count++];
	drawn->x = x;
	drawn->y = y;
	drawn->width = width;
	drawn->height = height;
	memcpy(drawn->colour, color, sizeof(drawn->colour));
}

void glass_draw_battery(struct kwl_server *s, struct kwl_list *c, int32_t x, int32_t middle, int percent, unsigned plugged, const float *ink) { (void)s; (void)c; (void)x; (void)middle; (void)percent; (void)plugged; (void)ink; }
void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height) { memset(shape, 0, sizeof(*shape)); shape->quad[0] = x; shape->quad[1] = y; shape->quad[2] = width; shape->quad[3] = height; }
void glass_shape_draw(struct kwl_server *s, struct kwl_list *c, const struct glass_shape *shape) { (void)s; (void)c; (void)shape; }
void kwl_batch_flush(struct kwl_server *s, struct kwl_list *c) { (void)s; (void)c; }
int32_t kwl_compose_pass_pixel(const struct kwl_server *s, int32_t plane) { (void)s; return plane; }
void kwl_list_set_scissor(struct kwl_list *list, uint32_t first, uint32_t count, const VkRect2D *scissors) { (void)list; (void)first; (void)count; (void)scissors; }
void kwl_accent_colour(const struct kwl_server *s, int dark, unsigned part, float alpha, float *out) { (void)s; (void)dark; out[0] = (float)part; out[1] = 0.0f; out[2] = 0.0f; out[3] = alpha; }
unsigned kwl_accent_as_is(struct kwl_server *s) { (void)s; return 0U; }
void kwl_accent_done(struct kwl_server *s, unsigned previous) { (void)s; (void)previous; }
void kwl_hover_probe(struct kwl_server *s, int32_t x, int32_t y, int32_t w, int32_t h) { (void)s; (void)x; (void)y; (void)w; (void)h; }
unsigned kwl_shell_battery_plugged(const struct kwl_server *s) { (void)s; return 0U; }

/* The sound service. */
int
kl_backend_audio_set_route(
	struct kl_backend_audio *audio,
	uint32_t output_id,
	uint32_t input_id)
{
	(void)audio;
	stub_routes++;
	stub_route_output = output_id;
	stub_route_input = input_id;
	return stub_route_error;
}

int
kl_backend_audio_set_volume(
	struct kl_backend_audio *audio,
	unsigned left,
	unsigned right,
	unsigned muted)
{
	(void)audio;
	(void)right;
	stub_volumes++;
	stub_volume_left = left;
	stub_volume_muted = muted;
	return 0;
}

int kl_backend_audio_feedback(struct kl_backend_audio *audio) { (void)audio; stub_feedbacks++; return 0; }

int
kl_backend_audio_update(
	struct kl_backend_audio *audio,
	unsigned *changed)
{
	(void)audio;
	*changed = stub_changed;
	stub_changed = 0U;
	return 0;
}

void
kl_backend_audio_get_state(
	const struct kl_backend_audio *audio,
	struct kl_backend_audio_state *state)
{
	(void)audio;
	*state = stub_state;
}

size_t
kl_backend_audio_get_endpoints(
	const struct kl_backend_audio *audio,
	struct kl_backend_audio_endpoint *endpoints,
	size_t capacity)
{
	size_t count;

	(void)audio;
	count = stub_endpoint_count;
	if (count > capacity)
		count = capacity;
	memcpy(endpoints, stub_endpoints, count * sizeof(endpoints[0]));
	return count;
}

/* The timers, the time, and what the desktop around asks. */
void kwl_timer_init(struct kwl_timer *timer, const char *name, kwl_timer_fire_fn *fire) { memset(timer, 0, sizeof(*timer)); timer->name = name; timer->fire = fire; timer->due_ms = UINT64_MAX; }
void kwl_timer_set(struct kwl_server *s, struct kwl_timer *timer, uint64_t at_ms) { (void)s; timer->due_ms = at_ms; }
uint64_t kwl_milliseconds(void) { return stub_now; }
int kwl_input_secret(struct kwl_server *s) { (void)s; return 0; }
int kwl_input_alt_held(const struct kwl_server *s) { (void)s; return 0; }
int kwl_output_rect(struct kwl_server *s, unsigned slot, struct kwl_plane_rect *rect) { (void)s; (void)slot; rect->x = 0; rect->y = 0; rect->width = stub_output_width; rect->height = 1080U; return 1; }
/* The lowest edge any damage reached, since it was last set to 0. */
void kwl_damage_rect(struct kwl_server *s, int32_t left, int32_t top, int32_t right, int32_t bottom) { (void)s; (void)left; (void)top; (void)right; if (bottom > stub_damage_bottom) stub_damage_bottom = bottom; }
void kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin) { (void)box; (void)x; (void)y; (void)width; (void)height; (void)drop; (void)margin; }
void kwl_glass_raise(struct kwl_server *s, struct kwl_object *surface) { (void)s; (void)surface; }

int
kwl_spawn(
	struct kwl_server *s,
	const char *command,
	kwl_spawn_fn *then,
	void *context)
{
	(void)s;
	(void)then;
	(void)context;
	stub_spawns++;
	(void)snprintf(stub_command, sizeof(stub_command), "%s", command);
	return 0;
}

/* The other popups and what the top pages read. */
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "Off"); }
int kwl_bluetooth_bar_width(void) { return 0; }
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 0U; *on = 0U; (void)snprintf(text, size, "Off"); }
int kwl_cloud_is_open(void) { return 0; }
unsigned kwl_cloud_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_cloud_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
int kwl_online_bar_width(struct kwl_server *s) { (void)s; return 0; }
void kwl_online_bar_panel_brief(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
const char *kwl_power_menu_strategy_label(void) { return "Balanced"; }
int32_t kwl_ime_indicator_width(struct kwl_server *s) { (void)s; return 0; }
unsigned kwl_record_phase(void) { return KWL_RECORD_IDLE; }
int kwl_record_panel_is_open(void) { return 0; }
unsigned kwl_record_panel_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_record_panel_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_recording_bar_state(void) { return 0U; }
void kwl_notify_log_show(struct kwl_server *s) { (void)s; }
size_t kwl_notify_log_length(void) { return 0U; }
int kwl_notify_log_showing(void) { return 0; }
void kwl_notify_log_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
struct kwl_notify_model *kwl_notify_model(void) { return &stub_model; }
size_t kwl_notify_log(const struct kwl_notify_model *model, const struct kwl_notification **log, size_t capacity) { (void)model; (void)log; (void)capacity; return 0U; }
void kwl_arrange_menu_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_arrange_menu_open_output(void) { return KWL_PLANE_SLOTS; }

/* Checks one thing, said on the test's own output. */
static void
check(
	int good,
	const char *what)
{
	if (!good)
		test_failures++;
	(void)dprintf(test_output, "%s: %s\n", good ? "ok" : "FAIL", what);
}

/* Reads the log written since a mark into a static buffer. */
static const char *
log_since(
	long mark)
{
	static char text[65536];
	size_t got;

	(void)fflush(stdout);
	(void)fseek(test_log, mark, SEEK_SET);
	got = fread(text, 1U, sizeof(text) - 1U, test_log);
	text[got] = '\0';
	(void)fseek(test_log, 0L, SEEK_END);
	return text;
}

/* Marks the log's end. */
static long
log_mark(void)
{
	(void)fflush(stdout);
	(void)fseek(test_log, 0L, SEEK_END);
	return ftell(test_log);
}

/* Tells whether the log since a mark has a piece of text. */
static int
logged(
	long mark,
	const char *piece)
{
	return strstr(log_since(mark), piece) != NULL;
}

/* Finds the text with these words, or NULL. */
static const struct test_text *
text_of(
	const char *words)
{
	unsigned index;

	for (index = 0U; index < test_text_count; index++) {
		if (strcmp(test_texts[index].words, words) == 0)
			return &test_texts[index];
	}
	return NULL;
}

/* Tells whether a text is drawn with these words and place, and this colour when one is given. */
static int
text_at(
	const char *words,
	int32_t x,
	int32_t baseline,
	const float *colour)
{
	const struct test_text *drawn;

	drawn = text_of(words);
	if (drawn == NULL || drawn->x != x || drawn->baseline != baseline)
		return 0;
	if (colour != NULL && memcmp(drawn->colour, colour, sizeof(drawn->colour)) != 0)
		return 0;
	return 1;
}

/* Tells whether an icon is drawn at a place. */
static int
icon_at(
	unsigned icon,
	int32_t x,
	int32_t y)
{
	unsigned index;

	for (index = 0U; index < test_icon_count; index++) {
		if (test_icons[index].icon == icon && test_icons[index].x == x && test_icons[index].y == y)
			return 1;
	}
	return 0;
}

/* Tells whether a solid of the accent's fill is drawn at a place and size. */
static int
fill_at(
	float x,
	float y,
	float width,
	float height)
{
	const struct test_solid *drawn;
	unsigned index;

	for (index = 0U; index < test_solid_count; index++) {
		drawn = &test_solids[index];
		if (drawn->x == x && drawn->y == y && drawn->width == width && drawn->height == height && drawn->colour[0] == (float)KWL_ACCENT_FILL)
			return 1;
	}
	return 0;
}

/* Adds an endpoint to what the service lists, here and in the view. */
static void
add_endpoint(
	uint32_t id,
	unsigned kind,
	const char *name,
	const char *key)
{
	struct kl_backend_audio_endpoint *endpoint;

	endpoint = &stub_endpoints[stub_endpoint_count++];
	memset(endpoint, 0, sizeof(*endpoint));
	endpoint->id = id;
	endpoint->kind = kind;
	if (strcmp(name, "Headphones") == 0)
		endpoint->endpoint_class = KL_BACKEND_AUDIO_CLASS_HEADSET_MEDIA;
	(void)snprintf(endpoint->name, sizeof(endpoint->name), "%s", name);
	(void)snprintf(endpoint->key, sizeof(endpoint->key), "%s", key);
	memcpy(volume_view.endpoints, stub_endpoints, sizeof(volume_view.endpoints));
	volume_view.endpoint_count = stub_endpoint_count;
}

/* No endpoint listed. */
static void
clear_endpoints(void)
{
	stub_endpoint_count = 0U;
	volume_view.endpoint_count = 0U;
}

/* Reports the state as the service would, through the tick. */
static void
report(
	unsigned changed)
{
	stub_changed = changed;
	kwl_volume_tick(&server);
}

/* A reached service with a device: three outputs, two microphones (one shares a number with an output), the first of each chosen. */
static void
set_sound(void)
{
	memset(&stub_state, 0, sizeof(stub_state));
	stub_state.reachable = 1U;
	stub_state.device = 1U;
	stub_state.left = 50U;
	stub_state.right = 50U;
	stub_state.output_id = 1U;
	stub_state.input_id = 1U;
	volume_view.state = stub_state;
	volume_view.opened = 1U;
	volume_view.audio = (struct kl_backend_audio *)(void *)&stub_audio;
	volume_view.value = 50U;
	volume_view.muted = 0U;
	volume_view.sent_ms = 0U;
	volume_view.send_waiting = 0U;
	volume_view.applied = 1U;
	volume_view.restored = 1U;
	volume_view.route_restored = 1U;
	volume_view.format_restored = 1U;
	clear_endpoints();
	add_endpoint(1U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Built-in Speaker", "dev:dsp0:out");
	add_endpoint(2U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Headphones", "bt:one");
	add_endpoint(1U, KL_BACKEND_AUDIO_KIND_INPUT, "Built-in Mic", "dev:dsp0:in");
	add_endpoint(3U, KL_BACKEND_AUDIO_KIND_OUTPUT, "HDMI", "dev:dsp1:out");
	add_endpoint(4U, KL_BACKEND_AUDIO_KIND_INPUT, "USB Mic", "dev:dsp2:in");
	stub_routes = 0U;
	stub_volumes = 0U;
	stub_feedbacks = 0U;
	stub_route_error = 0;
}

/* Lays out one pane of the page. */
static void
layout(
	unsigned pane,
	struct kwl_status_list *list)
{
	list->count = 0U;
	list->height = 0;
	kwl_status_sound_page.layout(&server, pane, TEST_WIDTH, list);
}

/* Draws one pane of the page at its contents' place, keeping what is drawn. */
static void
draw(
	unsigned pane)
{
	static struct kwl_status_list list;
	struct kwl_status_area area;
	struct kwl_list command;

	layout(pane, &list);
	memset(&command, 0, sizeof(command));
	area.x = 1322;
	if (pane == 1U)
		area.x = 1612;
	area.width = TEST_WIDTH;
	area.y = 118;
	area.top = 118;
	area.height = 202;
	test_text_count = 0U;
	test_icon_count = 0U;
	test_solid_count = 0U;
	test_glyph_count = 0U;
	kwl_status_sound_page.draw(&server, &command, pane, &area, &list);
}

/* Finds an item of a list by its number, or NULL. */
static const struct kwl_status_item *
item_of(
	const struct kwl_status_list *list,
	unsigned index)
{
	unsigned at;

	for (at = 0U; at < list->count; at++) {
		if (list->items[at].index == index)
			return &list->items[at];
	}
	return NULL;
}

/* Tells whether an item stands at a height, the pane wide and a row high, with its name. */
static int
row_is(
	const struct kwl_status_list *list,
	unsigned at,
	unsigned index,
	const char *name,
	int32_t y)
{
	const struct kwl_status_item *item;

	if (at >= list->count)
		return 0;
	item = &list->items[at];
	if (item->index != index || strcmp(item->name, name) != 0 || item->action == 0U)
		return 0;
	return item->rect.x == 0 && item->rect.y == y && item->rect.width == TEST_WIDTH && item->rect.height == 36;
}

/* Presses a pane's row as the frame does after a press let go on it. */
static void
press_row(
	unsigned pane,
	unsigned index)
{
	static struct kwl_status_list list;
	const struct kwl_status_item *item;

	layout(pane, &list);
	item = item_of(&list, index);
	if (item == NULL) {
		check(0, "a row to press is there");
		return;
	}
	kwl_status_sound_page.act(&server, item, 10);
}

/* Tells whether the left pane says the request failed, and the rows start under it. */
static int
failure_said(void)
{
	static struct kwl_status_list list;

	layout(0U, &list);
	draw(0U);
	/* The heading 28, then the failure's line of 36: the first row at 64. */
	return text_at("The request failed.", 1332, 118 + 28 + 23, kwl_status_warning) && list.count > 0U && list.items[0].rect.y == 64;
}

/* The left button at a point. */
static void
click(
	int32_t x,
	int32_t y)
{
	server.pointer_x = x;
	server.pointer_y = y;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
}

/* Closes everything, sets the sound and opens the popup on the Sound page. */
static void
reopen(void)
{
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	set_sound();
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, KWL_STATUS_SOUND, "test");
}

/* The page's words and shape, and the head's control. */
static void
test_page_and_head(void)
{
	struct kwl_status_head head;

	set_sound();
	check(kwl_status_sound_page.split == KWL_STATUS_HALF && kwl_status_sound_page.cards == 1U, "page: two halves with cards");
	check(strcmp(kwl_status_sound_page.word, "sound") == 0 && strcmp(kwl_status_sound_page.settings, "sound") == 0, "page: its words");
	check(strcmp(kwl_status_sound_page.title(), "Sound") == 0, "page: its title");
	memset(&head, 0, sizeof(head));
	kwl_status_sound_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SLIDER && head.usable == 1U && head.value == 50U && head.muted == 0U, "head: the volume's slider");

	/* Mute, then a drag's step and its end. */
	kwl_status_sound_page.head_act(&server);
	check(stub_volumes == 1U && stub_volume_muted == 1U && stub_volume_left == 50U, "head: the button mutes");
	kwl_status_sound_page.head_act(&server);
	check(stub_volume_muted == 0U, "head: and unmutes");
	stub_feedbacks = 0U;
	stub_now += 1000U;
	kwl_status_sound_page.head_slide(&server, 70U, 0U);
	check(stub_volume_left == 70U && stub_feedbacks == 0U, "head: a step sends the volume without a sound");
	kwl_status_sound_page.head_slide(&server, 70U, 1U);
	check(stub_volume_left == 70U && stub_feedbacks == 1U, "head: the end plays the sound");

	/* No device, and no service: the slider cannot be used. */
	volume_view.state.device = 0U;
	memset(&head, 0, sizeof(head));
	kwl_status_sound_page.head(&server, &head);
	check(head.kind == KWL_STATUS_HEAD_SLIDER && head.usable == 0U, "head: unusable without a device");
	volume_view.state.reachable = 0U;
	memset(&head, 0, sizeof(head));
	kwl_status_sound_page.head(&server, &head);
	check(head.usable == 0U, "head: unusable without the service");
}

/* Where the places of each side stand, with none, one, several and eight endpoints. */
static void
test_layout(void)
{
	static struct kwl_status_list list;
	unsigned index;
	char name[32];

	/* The heading 28, then rows of 36 in the service's order, each kind on its side. */
	set_sound();
	layout(0U, &list);
	check(list.count == 3U && row_is(&list, 0U, 1U, "output", 28) && row_is(&list, 1U, 2U, "output", 64) && row_is(&list, 2U, 3U, "output", 100), "left: the three outputs");
	check(list.height == 136, "left: 136 high");
	layout(1U, &list);
	check(list.count == 2U && row_is(&list, 0U, 1U, "microphone", 28) && row_is(&list, 1U, 4U, "microphone", 64), "right: the two microphones");
	check(list.height == 100, "right: 100 high");

	/* None: a line of 36 under the heading. */
	clear_endpoints();
	layout(0U, &list);
	check(list.count == 0U && list.height == 64, "left: none, 64 high");
	layout(1U, &list);
	check(list.count == 0U && list.height == 64, "right: none, 64 high");

	/* One. */
	add_endpoint(5U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Only", "dev:only");
	layout(0U, &list);
	check(list.count == 1U && row_is(&list, 0U, 5U, "output", 28) && list.height == 64, "left: one");

	/* Eight: 28 + 8 * 36. */
	clear_endpoints();
	for (index = 0U; index < 8U; index++) {
		(void)snprintf(name, sizeof(name), "Out %u", index);
		add_endpoint(10U + index, KL_BACKEND_AUDIO_KIND_OUTPUT, name, name);
	}
	layout(0U, &list);
	check(list.count == 8U && row_is(&list, 7U, 17U, "output", 280) && list.height == 316, "left: eight, 316 high");

	/* Silent: the reason's line on the left alone, and no second line for an empty list. */
	set_sound();
	volume_view.state.device = 0U;
	layout(0U, &list);
	check(list.count == 3U && row_is(&list, 0U, 1U, "output", 64) && list.height == 172, "left: the rows under the reason");
	layout(1U, &list);
	check(row_is(&list, 0U, 1U, "microphone", 28) && list.height == 100, "right: no reason there");
	clear_endpoints();
	layout(0U, &list);
	check(list.count == 0U && list.height == 64, "left: the reason alone, 64 high");
}

/* What each side draws. */
static void
test_draw(void)
{
	/* Headings 10 from the contents' left, baseline 19; a row's icon 10 from its left and 8 from its top, its name 40 and 23. */
	set_sound();
	volume_view.state.output_id = 2U;
	draw(0U);
	check(text_at("Output Device", 1332, 137, kwl_status_soft), "left: the heading");
	check(text_at("Built-in Speaker", 1362, 169, NULL) && text_at("Headphones", 1362, 205, NULL) && text_at("HDMI", 1362, 241, NULL), "left: the outputs' names");
	check(icon_at(GLASS_ICON_VOLUME_2, 1332, 154) && icon_at(GLASS_ICON_HEADPHONES, 1332, 190) && icon_at(GLASS_ICON_VOLUME_2, 1332, 226), "left: the outputs' icons, a headset's its own");
	check(text_of("Built-in Mic") == NULL, "left: no microphone there");
	/* The chosen row alone has the accent's ground (2 in from its edges) and the check. */
	check(fill_at(1324.0f, 184.0f, 262.0f, 32.0f) && !fill_at(1324.0f, 148.0f, 262.0f, 32.0f), "left: the chosen output's ground");
	check(test_glyph_count == 1U && test_glyphs[0].y == 205, "left: one check, on the chosen output");

	volume_view.state.input_id = 4U;
	draw(1U);
	check(text_at("Microphone", 1622, 137, kwl_status_soft), "right: the heading");
	check(text_at("Built-in Mic", 1652, 169, NULL) && text_at("USB Mic", 1652, 205, NULL), "right: the microphones' names");
	check(icon_at(GLASS_ICON_MICROPHONE, 1622, 154) && icon_at(GLASS_ICON_MICROPHONE, 1622, 190), "right: the microphones' icons");
	check(test_glyph_count == 1U && test_glyphs[0].y == 205, "right: one check, on the chosen microphone");
	check(text_of("Headphones") == NULL, "right: no output there");

	/* Nothing chosen. */
	volume_view.state.output_id = 0U;
	draw(0U);
	check(test_glyph_count == 0U, "left: no check without a chosen output");

	/* None listed. */
	set_sound();
	clear_endpoints();
	draw(0U);
	check(text_at("No output", 1332, 169, kwl_status_soft), "left: no output");
	draw(1U);
	check(text_at("No microphone", 1622, 169, kwl_status_soft), "right: no microphone");

	/* A service without a device says it once. */
	volume_view.state.device = 0U;
	draw(0U);
	check(text_at("No sound output", 1332, 169, kwl_status_soft) && text_of("No output") == NULL, "left: no sound, said once");
	draw(1U);
	check(text_of("No sound output") == NULL && text_of("No microphone") != NULL, "right: only its own line");

	/* A service without a device whose endpoints are listed shows them under the reason. */
	set_sound();
	volume_view.state.device = 0U;
	draw(0U);
	check(text_at("No sound output", 1332, 169, kwl_status_soft) && text_at("Built-in Speaker", 1362, 205, NULL), "left: the outputs under the reason");

	/* No service. */
	set_sound();
	clear_endpoints();
	volume_view.state.reachable = 0U;
	volume_view.state.device = 0U;
	draw(0U);
	check(text_at("Sound service is not running", 1332, 169, kwl_status_soft) && text_of("No sound output") == NULL && text_of("No output") == NULL, "left: no service");

	/* An endpoint without a name shows its key. */
	set_sound();
	clear_endpoints();
	add_endpoint(6U, KL_BACKEND_AUDIO_KIND_OUTPUT, "", "dev:dsp9:out");
	draw(0U);
	check(text_at("dev:dsp9:out", 1362, 169, NULL), "left: the key of an unnamed output");
}

/* What a press on a row asks of the service. */
static void
test_act(void)
{
	static struct kwl_status_list list;
	struct kwl_status_item item;

	set_sound();
	press_row(0U, 3U);
	check(stub_routes == 1U && stub_route_output == 3U && stub_route_input == 1U, "act: an output, the microphone kept");
	check(volume_view.state.output_id == 1U, "act: the mark waits for the service");

	set_sound();
	volume_view.state.output_id = 2U;
	press_row(1U, 4U);
	check(stub_routes == 1U && stub_route_output == 2U && stub_route_input == 4U, "act: a microphone, the output kept");

	/* Without a device the choice is still made. */
	set_sound();
	volume_view.state.device = 0U;
	press_row(0U, 2U);
	check(stub_routes == 1U && stub_route_output == 2U, "act: chosen without a device");

	/* Without the link nothing is asked. */
	set_sound();
	layout(0U, &list);
	item = list.items[1];
	volume_view.audio = NULL;
	kwl_status_sound_page.act(&server, &item, 10);
	check(stub_routes == 0U, "act: nothing without the link");

	/* The endpoint went between the press and its release. */
	set_sound();
	layout(0U, &list);
	item = *item_of(&list, 3U);
	clear_endpoints();
	add_endpoint(1U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Built-in Speaker", "dev:dsp0:out");
	add_endpoint(3U, KL_BACKEND_AUDIO_KIND_INPUT, "Another Mic", "dev:dsp3:in");
	kwl_status_sound_page.act(&server, &item, 10);
	check(stub_routes == 0U, "act: an output that went does nothing, though a microphone has its number");
}

/* What is said after a request that could not be sent, and what ends it. */
static void
test_failure(void)
{
	static struct kwl_status_list list;

	set_sound();
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	check(stub_routes == 1U && volume_view.state.output_id == 1U, "failure: nothing changes");
	check(failure_said(), "failure: said on the left, the rows under it");

	/* A microphone's failure is said there too. */
	set_sound();
	stub_route_error = EBUSY;
	press_row(1U, 4U);
	check(failure_said(), "failure: a microphone's, on the left");

	/* The volume's report alone leaves it. */
	report(KL_BACKEND_AUDIO_CHANGED_VOLUME);
	check(failure_said(), "failure: a volume report leaves it");

	/* A change of the list or of the route ends it. */
	report(KL_BACKEND_AUDIO_CHANGED_ENDPOINTS);
	layout(0U, &list);
	draw(0U);
	check(text_of("The request failed.") == NULL && list.items[0].rect.y == 28, "failure: gone with a new list");
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	report(KL_BACKEND_AUDIO_CHANGED_ROUTE);
	check(!failure_said(), "failure: gone with a new route");

	/* The next thing asked of the page ends it. */
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	stub_route_error = 0;
	press_row(0U, 2U);
	check(!failure_said(), "failure: gone with the next choice");
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	kwl_status_sound_page.head_act(&server);
	check(!failure_said(), "failure: gone with the mute button");
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	kwl_status_sound_page.head_slide(&server, 60U, 1U);
	check(!failure_said(), "failure: gone with the slider");

	/* A page that comes again starts without it. */
	stub_route_error = EBUSY;
	press_row(0U, 2U);
	kwl_status_sound_page.opened(&server);
	check(!failure_said(), "failure: gone when the page comes");
}

/* The page in the popup's frame: its places, presses, the wheel, Settings and the log. */
static void
test_popup(void)
{
	long mark;

	mark = log_mark();
	reopen();
	check(kwl_status_panel_showing(KWL_STATUS_SOUND), "popup: the Sound page opens");
	check(logged(mark, "page=sound via=test"), "popup: logged as sound");
	/* The rows of 36 from 146 on, on each side; the mute button 34 square at 1500,68 and the slider 238 wide at 1542,71. */
	check(logged(mark, "name=output x=1322 y=146 width=266 height=36"), "popup: an output's place");
	check(logged(mark, "name=microphone x=1612 y=146 width=266 height=36"), "popup: a microphone's place");
	check(logged(mark, "name=head-mute x=1500 y=68 width=34 height=34"), "popup: the mute button's place");
	check(logged(mark, "name=head-slider x=1542 y=71 width=238 height=28"), "popup: the slider's place");

	click(1450, 200);
	check(stub_routes == 1U && stub_route_output == 2U && stub_route_input == 1U, "popup: the second output");
	click(1750, 200);
	check(stub_routes == 2U && stub_route_output == 1U && stub_route_input == 4U, "popup: the second microphone");

	click(1517, 85);
	check(stub_volumes == 1U && stub_volume_muted == 1U, "popup: the mute button");
	volume_view.muted = 0U;

	/* The knob's middle at 1542 + 14 + 70 * 210 / 100. */
	click(1703, 85);
	check(stub_volume_left == 70U && volume_view.value == 70U, "popup: the slider");

	/* The wheel over the slider turns it by 5 a notch; over a list it does not. */
	server.pointer_x = 1661;
	server.pointer_y = 85;
	(void)kwl_status_panel_axis(&server, -1, 0, -2560, 0, 0U);
	check(volume_view.value == 75U, "popup: the wheel up over the slider");
	(void)kwl_status_panel_axis(&server, 1, 0, 2560, 0, 0U);
	check(volume_view.value == 70U, "popup: the wheel down over the slider");
	stub_volumes = 0U;
	server.pointer_x = 1450;
	server.pointer_y = 200;
	(void)kwl_status_panel_axis(&server, -1, 0, -2560, 0, 0U);
	check(stub_volumes == 0U && volume_view.value == 70U, "popup: the wheel over a list leaves the volume");

	/* The endpoint goes while its row is held. */
	reopen();
	server.pointer_x = 1450;
	server.pointer_y = 236;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	clear_endpoints();
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
	check(stub_routes == 0U, "popup: nothing for an output that went while held");

	/* The head's Settings opens Settings' sound page. */
	reopen();
	stub_spawns = 0U;
	click(1838, 85);
	check(stub_spawns == 1U && strstr(stub_command, "/settings sound") != NULL, "popup: Settings' sound page");
	check(!kwl_status_panel_is_open(), "popup: closed for Settings");

	/* No device's name or key is in any line. */
	check(!logged(0L, "Built-in") && !logged(0L, "Headphones") && !logged(0L, "USB") && !logged(0L, "dev:") && !logged(0L, "bt:one"), "log: no device's name");
}

/*
 * A list that changes while its page shows lays the popup out again, and what
 * is drawn again reaches the lower edge of the box, old or new, with its
 * shadow (46 below it); the bar, whose icon did not change, is not.  A narrow
 * output, where the popup grows with its contents.
 */
static void
test_damage(void)
{
	struct kwl_status_rect before;
	struct kwl_status_rect after;

	/* Two more outputs: the popup grows, and the damage reaches its new lower edge. */
	stub_output_width = 400U;
	reopen();
	before = kwl_status_panel_view.frame.box;
	add_endpoint(5U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Dock", "dev:dsp3:out");
	add_endpoint(6U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Monitor", "dev:dsp4:out");
	stub_damage_bottom = 0;
	server.dirty = 0;
	report(KL_BACKEND_AUDIO_CHANGED_ENDPOINTS);
	after = kwl_status_panel_view.frame.box;
	check(after.height > before.height, "damage: the popup grows with its list");
	check(stub_damage_bottom >= after.y + after.height + 46, "damage: to the new box's lower edge");
	check(server.dirty == 0, "damage: the bar is not drawn again");

	/* They go: the popup shrinks, and the damage reaches the old lower edge. */
	before = after;
	stub_endpoint_count -= 2U;
	stub_damage_bottom = 0;
	report(KL_BACKEND_AUDIO_CHANGED_ENDPOINTS);
	after = kwl_status_panel_view.frame.box;
	check(after.height < before.height, "damage: the popup shrinks with its list");
	check(stub_damage_bottom >= before.y + before.height + 46, "damage: to the old box's lower edge");

	/* A list that grows under a held press is laid out when the press ends. */
	before = after;
	server.pointer_x = before.x + 4;
	server.pointer_y = before.y + 4;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U);
	add_endpoint(5U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Dock", "dev:dsp3:out");
	add_endpoint(6U, KL_BACKEND_AUDIO_KIND_OUTPUT, "Monitor", "dev:dsp4:out");
	report(KL_BACKEND_AUDIO_CHANGED_ENDPOINTS);
	check(kwl_status_panel_view.frame.box.height == before.height, "damage: a held press keeps the popup");
	stub_damage_bottom = 0;
	(void)kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 0U);
	after = kwl_status_panel_view.frame.box;
	check(after.height > before.height, "damage: laid out at the press's end");
	check(stub_damage_bottom >= after.y + after.height + 46, "damage: and drawn to its lower edge");
	stub_output_width = 1920U;
}

/* Runs each part, the log into the file named and the checks to the real output. */
int
main(
	int argc,
	char **argv)
{
	if (argc < 2)
		return 2;
	test_output = dup(1);
	if (test_output < 0)
		return 2;
	if (freopen(argv[1], "w", stdout) == NULL)
		return 2;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	test_log = fopen(argv[1], "r");
	if (test_log == NULL)
		return 2;

	stub_compose.scissor_now.extent.width = 1920U;
	stub_compose.scissor_now.extent.height = 1080U;
	server.compose = &stub_compose;
	server.power.percent = -1;
	server.glass = 1U;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 1700, 0, 200, 1900);

	test_page_and_head();
	test_layout();
	test_draw();
	test_act();
	test_failure();
	test_popup();
	test_damage();

	if (test_failures != 0U) {
		(void)dprintf(test_output, "FAIL: %u checks\n", test_failures);
		return 1;
	}
	(void)dprintf(test_output, "PASS\n");
	return 0;
}
