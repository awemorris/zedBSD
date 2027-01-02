/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the bar's popups and of the frame of the system indicator's
 * popup (userland/desktop/wayland/status-panel.c): the popups' mutual
 * exclusion, the pill's toggle, the bar presses, the retreat of an output and
 * Esc's release; the frame's places, presses, pages, the ways to the pages
 * under the top ones and to the other popups, Settings, head, recording band,
 * damage and closing; drags and
 * swipes, scrolling by a finger, the wheel and the touch pad, the keys and
 * the keyboard's focus with its ring.
 *
 * The rules, the drawn parts and the top pages are the compositor's own; the
 * widgets that own the states and their pages, the other popups and the glass
 * are stubs that record what they are asked.  The places are read from the frame's log and
 * compared with the ones worked out by hand from the popup's measures (the
 * comments show the sums).  The stub text is eight units a byte wide.
 *
 * Built and run by tests/bar-popups-host-test.sh.
 */

#include "status-panel-under-test.c"

#include "compose.h"
#include "glass.h"
#include "notify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The other popups: open, on which output, and how often opened. */
static int stub_cloud_open;
static unsigned stub_cloud_output;
static unsigned stub_cloud_opens;
static int stub_record_open;
static unsigned stub_record_output;
static int stub_notify_log_open;

/* The states the pages are made from. */
static int stub_bluetooth_width = 20;
static int stub_cloud_width = 20;
static unsigned stub_recording;
static unsigned stub_wifi_switches;
static unsigned stub_bluetooth_switches;
static unsigned stub_cloud_switches;
static unsigned stub_mutes;
static unsigned stub_records;
static unsigned stub_record_phase_now;
static unsigned stub_alt;

/* The volume the slider was asked for, each time. */
static unsigned stub_slides;
static unsigned stub_slide_values[16];
static unsigned stub_slide_finals[16];

/* The commands started, the window raised and the damage asked for. */
static unsigned stub_spawns;
static char stub_spawned[256];
static unsigned stub_raises;
static unsigned stub_damages;
static int32_t stub_damage[4];
static int32_t stub_box[4];

/* What was drawn: the words, the battery, the recording marks and the scissor. */
static char stub_words[64][96];
static unsigned stub_word_count;
static int stub_battery_percent;
static unsigned stub_dots;
static unsigned stub_microphones;
static VkRect2D stub_scissors[32];
static unsigned stub_scissor_count;

/* The output's size, the time, the last ring and scroll mark drawn, and what the page under the top ones holds. */
static unsigned stub_output_width = 1920U;
static unsigned stub_output_height = 1080U;
static uint64_t stub_now = 1000U;
static unsigned stub_rings;
static float stub_ring[4];
static float stub_ring_radius;
static float stub_ring_soft;
static unsigned stub_marks;
static int32_t stub_mark[4];
static float stub_mark_alpha;
static unsigned stub_page_rows;
static unsigned stub_page_danger;
static uint32_t stub_page_takes;
static unsigned stub_page_keys;

/* The gpu's record the frame cuts in, and the log the frame writes. */
static struct kwl_compose stub_compose;
static struct kwl_notify_model stub_model;
static struct kwl_server server;
static int test_output = -1;
static FILE *test_log;
static const char *test_log_path;
static unsigned test_failures;

/* The opened and closed calls, and the act and slide calls, of the page put in the table. */
static unsigned stub_opened;
static unsigned stub_closed;
static unsigned stub_acts;
static unsigned stub_act_index;
static unsigned stub_page_slides;
static unsigned stub_page_slide_final;
static unsigned stub_head_acts;
static unsigned stub_head_slides;
static unsigned stub_head_value;
static unsigned stub_head_final;
static enum kwl_status_head_kind stub_head_kind;
static unsigned stub_head_usable = 1U;

/* The pages under the top ones: nothing listed or drawn, only named. */
static const char *stub_page_title(void) { return "Page"; }
const struct kwl_status_page_ops kwl_status_wifi_page = { .word = "wifi", .settings = "wifi", .split = KWL_STATUS_SIDE, .cards = 1U, .title = stub_page_title };
const struct kwl_status_page_ops kwl_status_bluetooth_page = { .word = "bluetooth", .settings = "bluetooth", .split = KWL_STATUS_HALF, .cards = 1U, .title = stub_page_title };
const struct kwl_status_page_ops kwl_status_sound_page = { .word = "sound", .settings = "sound", .split = KWL_STATUS_HALF, .cards = 1U, .title = stub_page_title };
const struct kwl_status_page_ops kwl_status_power_page = { .word = "power", .settings = "power", .split = KWL_STATUS_SIDE, .cards = 1U, .title = stub_page_title };

/* Network. */
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 1U; *on = 1U; (void)snprintf(text, size, "Connected"); }
void kwl_network_panel_switch(struct kwl_server *s) { (void)s; stub_wifi_switches++; }
void kwl_network_tile_words(char *text, size_t size) { (void)snprintf(text, size, "home"); }

/* Bluetooth. */
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 1U; *on = 0U; (void)snprintf(text, size, "Off"); }
void kwl_bluetooth_panel_switch(struct kwl_server *s) { (void)s; stub_bluetooth_switches++; }
int kwl_bluetooth_bar_width(void) { return stub_bluetooth_width; }

/* Cloud. */
int kwl_cloud_is_open(void) { return stub_cloud_open; }
unsigned kwl_cloud_open_output(void) { return stub_cloud_open ? stub_cloud_output : KWL_PLANE_SLOTS; }
void kwl_cloud_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; stub_cloud_open = 0; }
int kwl_online_bar_width(struct kwl_server *s) { (void)s; return stub_cloud_width; }
void kwl_online_bar_panel_state(unsigned *usable, unsigned *on, unsigned *alert, char *text, size_t size) { *usable = 1U; *on = 1U; *alert = 0U; (void)snprintf(text, size, "Up to date"); }
void kwl_online_bar_panel_brief(char *text, size_t size) { (void)snprintf(text, size, "%s", ""); }
void kwl_online_bar_panel_switch(struct kwl_server *s) { (void)s; stub_cloud_switches++; }
void kwl_online_bar_panel_open(struct kwl_server *s, unsigned slot) { (void)s; (void)slot; stub_cloud_opens++; }

/* Sound. */
void kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound) { *value = 50U; *muted = 0U; *sound = 1; }
void kwl_volume_panel_mute(struct kwl_server *s) { (void)s; stub_mutes++; }
int kwl_volume_output_name(char *text, size_t size) { (void)snprintf(text, size, "Speaker"); return 0; }
void
kwl_volume_panel_slide(struct kwl_server *s, unsigned value, unsigned final)
{
	(void)s;
	if (stub_slides < 16U) {
		stub_slide_values[stub_slides] = value;
		stub_slide_finals[stub_slides] = final;
	}
	stub_slides++;
}

/* Power, input, recording and notifications. */
const char *kwl_power_menu_strategy_label(void) { return "Balanced"; }

/* The display's parts of the popup (status-display.c) are not part of this check: no page, no tile and no light box. */
const struct kwl_status_page_ops kwl_status_display_page;
unsigned kwl_status_display_words(struct kwl_server *s, char *label, size_t label_size, char *words, size_t words_size) { (void)s; (void)label; (void)label_size; (void)words; (void)words_size; return 0U; }
int32_t kwl_status_display_boxes(struct kwl_server *s, int32_t width, int32_t top, struct kwl_status_rect *light) { (void)s; memset(light, 0, sizeof(*light)); light->y = top; light->height = KWL_STATUS_SLIDER_HEIGHT; return width; }
void kwl_status_display_light_layout(struct kwl_status_list *list, const struct kwl_status_rect *light) { (void)list; (void)light; }
void kwl_status_display_light_draw(struct kwl_server *s, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *light) { (void)s; (void)command; (void)area; (void)light; }
void kwl_status_display_light_act(struct kwl_server *s, const struct kwl_status_item *item) { (void)s; (void)item; }
void kwl_status_display_light_slide(struct kwl_server *s, const struct kwl_status_item *item, int32_t x, unsigned final) { (void)s; (void)item; (void)x; (void)final; }
void kwl_status_display_light_wheel(struct kwl_server *s, const struct kwl_status_item *item, int32_t steps) { (void)s; (void)item; (void)steps; }
int32_t kwl_ime_indicator_width(struct kwl_server *s) { (void)s; return 24; }
int kwl_ime_panel_label(struct kwl_server *s, char *text, size_t size) { (void)s; (void)snprintf(text, size, "EN"); return 1; }
void kwl_ime_panel_next(struct kwl_server *s) { (void)s; }
unsigned kwl_record_phase(void) { return stub_record_phase_now; }
void kwl_record_toggle(struct kwl_server *s, const char *why) { (void)s; (void)why; stub_records++; }
int kwl_record_panel_is_open(void) { return stub_record_open; }
unsigned kwl_record_panel_open_output(void) { return stub_record_open ? stub_record_output : KWL_PLANE_SLOTS; }
void kwl_record_panel_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; stub_record_open = 0; }
unsigned kwl_recording_bar_state(void) { return stub_recording; }
void kwl_record_draw_dot(struct kwl_server *s, struct kwl_list *c, float x, float y) { (void)s; (void)c; (void)x; (void)y; stub_dots++; }
void kwl_record_draw_microphone(struct kwl_server *s, struct kwl_list *c, float x, float y) { (void)s; (void)c; (void)x; (void)y; stub_microphones++; }
void kwl_notify_log_show(struct kwl_server *s) { (void)s; stub_notify_log_open = 1; }
size_t kwl_notify_log_length(void) { return 0U; }
int kwl_notify_log_showing(void) { return stub_notify_log_open; }
void kwl_notify_log_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; stub_notify_log_open = 0; }
struct kwl_notify_model *kwl_notify_model(void) { return &stub_model; }
size_t kwl_notify_log(const struct kwl_notify_model *model, const struct kwl_notification **log, size_t capacity) { (void)model; (void)log; (void)capacity; return 0U; }

/* The arrangement menu, Alt, the outputs, the spawns, windows and damage. */
void kwl_arrange_menu_dismiss(struct kwl_server *s, const char *via) { (void)s; (void)via; }
unsigned kwl_arrange_menu_open_output(void) { return KWL_PLANE_SLOTS; }
int kwl_input_alt_held(const struct kwl_server *s) { (void)s; return (int)stub_alt; }
int kwl_output_rect(struct kwl_server *s, unsigned slot, struct kwl_plane_rect *rect) { (void)s; (void)slot; rect->x = 0; rect->y = 0; rect->width = stub_output_width; rect->height = stub_output_height; return 1; }
uint64_t kwl_milliseconds(void) { return stub_now; }
int kwl_spawn(struct kwl_server *s, const char *command, kwl_spawn_fn *then, void *context) { (void)s; (void)then; (void)context; stub_spawns++; (void)snprintf(stub_spawned, sizeof(stub_spawned), "%s", command); return 0; }
void kwl_glass_raise(struct kwl_server *s, struct kwl_object *surface) { (void)s; (void)surface; stub_raises++; }
void kwl_damage_rect(struct kwl_server *s, int32_t left, int32_t top, int32_t right, int32_t bottom) { (void)s; stub_damages++; stub_damage[0] = left; stub_damage[1] = top; stub_damage[2] = right; stub_damage[3] = bottom; }
void kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin) { (void)box; (void)drop; (void)margin; stub_box[0] = x; stub_box[1] = y; stub_box[2] = (int32_t)width; stub_box[3] = (int32_t)height; }

/* The words. */
const char *kl_tr(const char *msgid) { return msgid; }
const char *kl_trn(const char *singular, const char *plural, unsigned long count) { return count == 1UL ? singular : plural; }
int kl_tr_format(char *out, size_t size, const char *pattern, ...) { (void)snprintf(out, size, "%s", pattern); return 0; }

/* The accent, the glass and the gpu's scissor. */
void kwl_accent_colour(const struct kwl_server *s, int dark, unsigned part, float alpha, float *out) { (void)s; (void)dark; out[0] = (float)part; out[1] = 0.0f; out[2] = 0.0f; out[3] = alpha; }
unsigned kwl_accent_as_is(struct kwl_server *s) { (void)s; return 0U; }
void kwl_accent_done(struct kwl_server *s, unsigned previous) { (void)s; (void)previous; }
unsigned kwl_shell_battery_plugged(const struct kwl_server *s) { (void)s; return 0U; }
void kwl_hover_probe(struct kwl_server *s, int32_t x, int32_t y, int32_t w, int32_t h) { (void)s; (void)x; (void)y; (void)w; (void)h; }
void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height) { memset(shape, 0, sizeof(*shape)); shape->quad[0] = x; shape->quad[1] = y; shape->quad[2] = width; shape->quad[3] = height; }
void
glass_shape_draw(struct kwl_server *s, struct kwl_list *c, const struct glass_shape *shape)
{
	(void)s;
	(void)c;
	if (shape->mode != MODE_RING)
		return;
	stub_rings++;
	memcpy(stub_ring, shape->quad, sizeof(stub_ring));
	stub_ring_radius = shape->radius;
	stub_ring_soft = shape->soft;
}
void
glass_draw_solid(struct kwl_server *s, struct kwl_list *c, float x, float y, float w, float h, float r, const float *color)
{
	(void)s;
	(void)c;

	/* The scroll mark is the only solid 4 wide with corners of 2. */
	if (w != 4.0f || r != 2.0f)
		return;
	stub_marks++;
	stub_mark[0] = (int32_t)x;
	stub_mark[1] = (int32_t)y;
	stub_mark[2] = (int32_t)w;
	stub_mark[3] = (int32_t)h;
	stub_mark_alpha = color[3];
}
int32_t glass_text_width(struct kwl_server *s, enum glass_size size, const char *text) { (void)s; (void)size; return 8 * (int32_t)strlen(text); }
int32_t glass_glyph_advance(struct kwl_server *s, enum glass_size size, unsigned index) { (void)s; (void)size; (void)index; return 8; }
void glass_draw_glyph(struct kwl_server *s, struct kwl_list *c, enum glass_size size, unsigned index, int32_t x, int32_t y, const float *color) { (void)s; (void)c; (void)size; (void)index; (void)x; (void)y; (void)color; }
void glass_draw_icon(struct kwl_server *s, struct kwl_list *c, unsigned icon, int32_t x, int32_t y, unsigned pixels, const float *color) { (void)s; (void)c; (void)icon; (void)x; (void)y; (void)pixels; (void)color; }
void glass_draw_battery(struct kwl_server *s, struct kwl_list *c, int32_t x, int32_t middle, int percent, unsigned plugged, const float *ink) { (void)s; (void)c; (void)x; (void)middle; (void)plugged; (void)ink; stub_battery_percent = percent; }
static void
stub_word(const char *text)
{
	if (stub_word_count < 64U)
		(void)snprintf(stub_words[stub_word_count], sizeof(stub_words[0]), "%s", text);
	stub_word_count++;
}
void glass_draw_text(struct kwl_server *s, struct kwl_list *c, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color) { (void)s; (void)c; (void)size; (void)x; (void)baseline; (void)limit; (void)color; stub_word(text); }
void glass_draw_text_centred(struct kwl_server *s, struct kwl_list *c, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color) { (void)s; (void)c; (void)size; (void)centre; (void)baseline; (void)limit; (void)color; stub_word(text); }
void kwl_batch_flush(struct kwl_server *s, struct kwl_list *c) { (void)s; (void)c; }
int32_t kwl_compose_pass_pixel(const struct kwl_server *s, int32_t plane) { (void)s; return plane; }
void
kwl_list_set_scissor(struct kwl_list *list, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
	(void)list;
	(void)first;
	(void)count;
	if (stub_scissor_count < 32U)
		stub_scissors[stub_scissor_count] = *scissors;
	stub_scissor_count++;
}

/* The page put under the top ones for the checks of the head and the way back. */
static const char *test_page_title(void) { return "Fake"; }
static void
test_page_layout(struct kwl_server *s, unsigned pane, int32_t width, struct kwl_status_list *list)
{
	int error;

	unsigned row;

	(void)s;

	/* A row at the left, a slider at the right. */
	if (pane == 0U) {
		error = kwl_status_list_add(list, 1U, 7U, "fake-row", 0, 0, width, 36);
		if (error == 0 && stub_page_danger != 0U)
			list->items[list->count - 1U].flags = KWL_STATUS_ITEM_DANGER;
		list->height = 36;
		return;
	}
	error = kwl_status_list_add(list, 2U, 0U, "fake-slider", 0, 0, width, 28);
	if (error == 0)
		list->items[list->count - 1U].flags = KWL_STATUS_ITEM_SLIDER;
	list->height = 28;

	/* Rows under the slider, for a pane taller than its card. */
	for (row = 1U; row <= stub_page_rows; row++) {
		(void)kwl_status_list_add(list, 3U, row, "fake-long", 0, (int32_t)row * 36, width, 36);
		list->height = (int32_t)(row + 1U) * 36;
	}
}
static void test_page_draw(struct kwl_server *s, struct kwl_list *c, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list) { (void)s; (void)c; (void)pane; (void)area; (void)list; }
static void test_page_act(struct kwl_server *s, const struct kwl_status_item *item, int32_t x) { (void)s; (void)x; stub_acts++; stub_act_index = item->index; }
static void test_page_slide(struct kwl_server *s, const struct kwl_status_item *item, int32_t x, unsigned final) { (void)s; (void)item; (void)x; stub_page_slides++; stub_page_slide_final = final; }
static void test_page_opened(struct kwl_server *s) { (void)s; stub_opened++; }
static void test_page_closed(struct kwl_server *s) { (void)s; stub_closed++; }
static void
test_page_head(struct kwl_server *s, struct kwl_status_head *head)
{
	(void)s;
	head->kind = stub_head_kind;
	head->usable = stub_head_usable;
	head->on = 1U;
	head->value = 40U;
	head->muted = 0U;
	head->word = "Clear All";
}
static void test_page_head_act(struct kwl_server *s) { (void)s; stub_head_acts++; }
static void test_page_head_slide(struct kwl_server *s, unsigned value, unsigned final) { (void)s; stub_head_slides++; stub_head_value = value; stub_head_final = final; }
static int
test_page_key(struct kwl_server *s, uint32_t key, uint32_t state)
{
	(void)s;
	(void)state;
	if (key != stub_page_takes)
		return 0;
	stub_page_keys++;
	return 1;
}

static struct kwl_status_page_ops test_page = {
	"wifi", "wifi", KWL_STATUS_SIDE, 1U,
	test_page_title, test_page_layout, test_page_draw, test_page_act,
	test_page_slide, NULL, test_page_key, test_page_opened, test_page_closed,
	test_page_head, test_page_head_act, test_page_head_slide
};

/* Checks one thing, said on the test's own output. */
static void
check(int good, const char *what)
{
	if (!good)
		test_failures++;
	(void)dprintf(test_output, "%s: %s\n", good ? "ok" : "FAIL", what);
}

/* Reads the log written since a mark into a static buffer. */
static const char *
log_since(long mark)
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

/* Tells whether the log since a mark has a line. */
static int
logged(long mark, const char *line)
{
	return strstr(log_since(mark), line) != NULL;
}

/* Finds the last place of an item logged since a mark. */
static int
item_at(long mark, const char *name, struct kwl_status_rect *rect)
{
	const char *at;
	const char *found;
	char key[96];
	int x, y, w, h;

	(void)snprintf(key, sizeof(key), "KWL STATUS item name=%s x=", name);
	at = log_since(mark);
	found = NULL;
	while ((at = strstr(at, key)) != NULL) {
		found = at;
		at++;
	}
	if (found == NULL)
		return 0;
	if (sscanf(found + strlen(key), "%d y=%d width=%d height=%d", &x, &y, &w, &h) != 4)
		return 0;
	rect->x = x;
	rect->y = y;
	rect->width = w;
	rect->height = h;
	return 1;
}

/* Checks an item's place against the one worked out by hand. */
static void
check_item(long mark, const char *name, int32_t x, int32_t y, int32_t width, int32_t height)
{
	struct kwl_status_rect rect;
	char what[128];
	int found;

	memset(&rect, 0, sizeof(rect));
	found = item_at(mark, name, &rect);
	(void)snprintf(what, sizeof(what), "item %s at %d,%d %dx%d (got %d,%d %dx%d)", name, x, y, width, height, rect.x, rect.y, rect.width, rect.height);
	check(found && rect.x == x && rect.y == y && rect.width == width && rect.height == height, what);
}

/* Moves the pointer and gives a button there. */
static int
button_at(int32_t x, int32_t y, uint32_t button, uint32_t state)
{
	server.pointer_x = x;
	server.pointer_y = y;
	return kwl_status_panel_button(&server, button, state);
}

/* A left press and release at one point. */
static void
click(int32_t x, int32_t y)
{
	(void)button_at(x, y, KWL_BUTTON_LEFT, 1U);
	(void)button_at(x, y, KWL_BUTTON_LEFT, 0U);
}

/* Closes everything and forgets what the stubs saw; opens on the anchor at the page. */
static long
reopen(enum kwl_status_page page)
{
	long mark;

	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_NONE, "test");
	stub_cloud_open = 0;
	stub_record_open = 0;
	stub_notify_log_open = 0;
	stub_cloud_opens = 0U;
	stub_spawns = 0U;
	stub_raises = 0U;
	stub_slides = 0U;
	stub_acts = 0U;
	stub_page_slides = 0U;
	stub_head_acts = 0U;
	stub_head_slides = 0U;
	stub_wifi_switches = 0U;
	stub_bluetooth_switches = 0U;
	stub_cloud_switches = 0U;
	stub_mutes = 0U;
	mark = log_mark();
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_open_page(&server, KWL_PLANE_ANCHOR, page, "test");
	return mark;
}

/* Draws the open popup once and keeps its words. */
static void
draw(void)
{
	struct kwl_list command;

	memset(&command, 0, sizeof(command));
	stub_word_count = 0U;
	stub_dots = 0U;
	stub_microphones = 0U;
	stub_scissor_count = 0U;
	stub_battery_percent = -1;
	kwl_status_panel_draw(&server, &command);
}

/* Tells whether the words were drawn. */
static int
drawn(const char *text)
{
	unsigned index;

	for (index = 0U; index < stub_word_count && index < 64U; index++) {
		if (strcmp(stub_words[index], text) == 0)
			return 1;
	}
	return 0;
}

/* The popups' exclusion, the pill and the Esc release. */
static void
test_popups(void)
{
	int taken;

	/* (a) Cloud Storage's popup is open: a press on the pill closes it and opens nothing. */
	stub_cloud_open = 1;
	stub_cloud_output = 0U;
	server.pointer_output = 0U;
	taken = button_at(1750, 10, KWL_BUTTON_LEFT, 1U);
	check(taken == 1 && stub_cloud_open == 0 && !kwl_status_panel_is_open(), "the pill closes an open popup and opens nothing");

	/* (b) Keeping the recording's panel dismisses Cloud Storage's popup, not the panel. */
	stub_cloud_open = 1;
	stub_record_open = 1;
	kwl_bar_popups_dismiss(&server, KWL_BAR_POPUP_RECORD, "other");
	check(stub_cloud_open == 0 && stub_record_open == 1, "keeping the recording's panel dismisses Cloud Storage");

	/* (c) An output's popups close on its retreat; another output's stay. */
	stub_cloud_open = 1;
	stub_cloud_output = 0U;
	stub_record_output = 1U;
	kwl_bar_popups_dismiss_output(&server, 1U, "retreat");
	check(stub_record_open == 0 && stub_cloud_open == 1, "a retreat closes only its output's popups");

	/* (d) A press elsewhere on the bar closes an open popup and goes on. */
	server.pointer_x = 100;
	server.pointer_y = 10;
	taken = kwl_bar_popups_bar_press(&server, KWL_BUTTON_LEFT, 1U);
	check(taken == 0 && stub_cloud_open == 0, "a press on the bar closes the popup and goes on");

	/* (e) The release of an Esc that closed the popup is taken once. */
	(void)button_at(1750, 10, KWL_BUTTON_LEFT, 1U);
	check(kwl_status_panel_is_open() == 1, "the pill opens the popup");
	taken = kwl_status_panel_key(&server, 1U, 1U);
	check(taken == 1 && !kwl_status_panel_is_open(), "Esc closes it");
	check(kwl_bar_popups_take_esc_release(1U, 0U) == 1 && kwl_bar_popups_take_esc_release(1U, 0U) == 0, "its release is taken once");
}

/* Opening by the pill, closing, and the Alt press. */
static void
test_pill(void)
{
	long mark;
	int taken;

	/* A left press on the pill opens the controls. */
	mark = log_mark();
	server.pointer_output = 0U;
	taken = button_at(1750, 10, KWL_BUTTON_LEFT, 1U);
	(void)button_at(1750, 10, KWL_BUTTON_LEFT, 0U);
	check(taken == 1 && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "the pill opens the controls");
	check(kwl_status_panel_open_output() == 0U, "on that output");

	/* Right edge 1900 (the island's), width 600: x 1300; under the bar (44 + 6); 292 high. */
	(void)kwl_status_panel_box(&server, &(struct kwl_overlay_box){ 0, 0, 0U, 0U });
	check(stub_box[0] == 1300 && stub_box[1] == 50 && stub_box[2] == 600 && stub_box[3] == 292, "the popup is 600x292 at 1300,50");
	check(logged(mark, "KWL STATUS panel open output=0 x=1300 y=50 width=600 height=292 sound=1 page=controls via=island\n"), "the open line");

	/* The pill again closes it. */
	mark = log_mark();
	click(1750, 10);
	check(!kwl_status_panel_is_open() && logged(mark, "KWL STATUS panel close via=island\n"), "the pill closes it");

	/* A press outside closes it; the release of that press goes on. */
	click(1750, 10);
	mark = log_mark();
	taken = button_at(100, 900, KWL_BUTTON_LEFT, 1U);
	check(taken == 1 && !kwl_status_panel_is_open() && logged(mark, "KWL STATUS panel close via=outside\n"), "a press outside closes it and goes no further");

	/* Another button inside does nothing and is the popup's. */
	click(1750, 10);
	taken = button_at(1400, 100, 0x111U, 1U);
	check(taken == 1 && kwl_status_panel_is_open() && stub_wifi_switches == 0U, "a right press inside is the popup's and does nothing");
	taken = button_at(1400, 100, 0x111U, 0U);
	check(taken == 1, "its release is the popup's");

	/* Alt on the pill with the popup open closes it like any press. */
	stub_alt = 1U;
	click(1750, 10);
	check(!kwl_status_panel_is_open(), "Alt and the pill close the open popup");

	/* Alt on the pill with nothing open opens the popup like any press, and a second closes it. */
	mark = log_mark();
	taken = button_at(1750, 10, KWL_BUTTON_LEFT, 1U);
	(void)button_at(1750, 10, KWL_BUTTON_LEFT, 0U);
	check(taken == 1 && kwl_status_panel_showing(KWL_STATUS_CONTROLS) && logged(mark, "page=controls via=island\n"), "Alt and the pill open the popup");
	click(1750, 10);
	check(!kwl_status_panel_is_open(), "and close it again");

	/* Alt on the pill with another popup open closes that one alone. */
	stub_cloud_open = 1;
	taken = button_at(1750, 10, KWL_BUTTON_LEFT, 1U);
	check(taken == 1 && stub_cloud_open == 0 && !kwl_status_panel_is_open(), "Alt and the pill close an open popup");
	(void)button_at(1750, 10, KWL_BUTTON_LEFT, 0U);
	stub_alt = 0U;
}

/* The places of the controls page and of the foot, and what a press does on them. */
static void
test_controls(void)
{
	long mark;

	mark = reopen(KWL_STATUS_CONTROLS);
	check(logged(mark, "page=controls via=test"), "opened by the page call");

	/*
	 * Contents 568 wide from 1316, 66: three tiles (568 - 2*10) / 3 = 182, the
	 * last to 568; 106 high.  Corners 44x44 at their top right.
	 */
	check_item(mark, "wifi", 1316, 66, 182, 106);
	check_item(mark, "wifi-more", 1454, 66, 44, 44);
	check_item(mark, "bluetooth", 1508, 66, 182, 106);
	check_item(mark, "bluetooth-more", 1646, 66, 44, 44);
	check_item(mark, "cloud", 1700, 66, 184, 106);
	check_item(mark, "cloud-more", 1840, 66, 44, 44);

	/* The sound's box under the tiles at 66 + 116: mute, the rest of the line, the track. */
	check_item(mark, "mute", 1316, 182, 44, 44);
	check_item(mark, "sound-more", 1360, 182, 524, 44);
	check_item(mark, "volume", 1330, 236, 540, 28);

	/*
	 * The foot at 66 + 210 + 16 = 292: the battery 104 wide, Settings 104 wide
	 * at the right (1884 - 104); the titles 64, 184 and 32 with gaps of 26 in
	 * 1420..1780 start at 1420 + (360 - 332) / 2 = 1434; each takes half a gap
	 * on each side.
	 */
	check_item(mark, "battery-more", 1316, 292, 104, 34);
	check_item(mark, "settings", 1780, 292, 104, 34);
	check_item(mark, "tab-controls", 1421, 292, 90, 34);
	check_item(mark, "tab-news", 1511, 292, 210, 34);
	check_item(mark, "tab-more", 1721, 292, 58, 34);

	/* A press and a release on Wi-Fi's tile switch it, and log it. */
	mark = log_mark();
	click(1400, 150);
	check(stub_wifi_switches == 1U && logged(mark, "KWL STATUS act name=wifi\n"), "the Wi-Fi tile switches");
	check(kwl_status_panel_is_open() == 1, "and the popup stays");

	/* Nothing on the press alone, nor when let go on another place. */
	(void)button_at(1400, 150, KWL_BUTTON_LEFT, 1U);
	check(stub_wifi_switches == 1U, "nothing on the press");
	(void)button_at(1600, 150, KWL_BUTTON_LEFT, 0U);
	check(stub_wifi_switches == 1U && stub_bluetooth_switches == 0U, "nothing when let go elsewhere");
	click(1600, 150);
	check(stub_bluetooth_switches == 1U, "Bluetooth's tile switches");

	/* A tile that has gone by the release does nothing: Bluetooth goes, the cloud takes its place. */
	(void)button_at(1600, 150, KWL_BUTTON_LEFT, 1U);
	stub_bluetooth_width = 0;
	(void)button_at(1600, 150, KWL_BUTTON_LEFT, 0U);
	check(stub_bluetooth_switches == 1U && stub_cloud_switches == 0U, "a tile moved under the release does nothing");
	stub_bluetooth_width = 20;

	/* The mute button. */
	click(1338, 204);
	check(stub_mutes == 1U, "the mute button mutes");

	/* The track: the press sets the value (x 1600: (1600 - 1330 - 14) * 100 / 512 = 50), a move follows, the release ends it. */
	mark = reopen(KWL_STATUS_CONTROLS);
	(void)button_at(1600, 250, KWL_BUTTON_LEFT, 1U);
	check(stub_slides == 1U && stub_slide_values[0] == 50U && stub_slide_finals[0] == 0U, "the press on the track sets 50, not final");
	check(logged(mark, "KWL STATUS act name=volume\n"), "and logs the act");
	stub_damages = 0U;
	server.dirty = 0;
	server.pointer_x = 1856;
	check(kwl_status_panel_motion(&server) == 1 && stub_slides == 2U && stub_slide_values[1] == 100U && stub_slide_finals[1] == 0U, "a move sets 100");
	check(stub_damages == 1U && server.dirty == 0, "and damages the popup alone");
	(void)button_at(1330, 400, KWL_BUTTON_LEFT, 0U);
	check(stub_slides == 3U && stub_slide_values[2] == 0U && stub_slide_finals[2] == 1U, "the release ends at the pointer, final");
	stub_slides = 0U;
	server.pointer_x = 1600;
	(void)kwl_status_panel_motion(&server);
	check(stub_slides == 0U, "after the release a move sets nothing");

	/* A drag held when the popup closes ends with its value. */
	(void)button_at(1600, 250, KWL_BUTTON_LEFT, 1U);
	stub_slides = 0U;
	(void)kwl_status_panel_key(&server, 1U, 1U);
	check(stub_slides == 1U && stub_slide_finals[0] == 1U, "closing during a drag ends it");
	(void)kwl_bar_popups_take_esc_release(1U, 0U);

	/* While a press is held the places do not move: the recording's band waits. */
	mark = reopen(KWL_STATUS_CONTROLS);
	(void)button_at(1600, 250, KWL_BUTTON_LEFT, 1U);
	stub_recording = KWL_RECORDING_MICROPHONE;
	kwl_status_panel_place(&server, 0U, 1700, 0, 120, 1900);
	draw();
	(void)kwl_status_panel_box(&server, &(struct kwl_overlay_box){ 0, 0, 0U, 0U });
	check(stub_box[3] == 292, "no relayout while a press is held");
	(void)button_at(1600, 250, KWL_BUTTON_LEFT, 0U);
	draw();
	(void)kwl_status_panel_box(&server, &(struct kwl_overlay_box){ 0, 0, 0U, 0U });
	check(stub_box[3] == 330, "the band comes after it (292 + 38)");
	stub_recording = 0U;

	/* A place logged anew when the places moved. */
	mark = log_mark();
	kwl_status_panel_place(&server, 0U, 1700, 0, 120, 1900);
	check(logged(mark, "KWL STATUS item name=wifi x=1316 y=66 "), "moved places are logged again");
	mark = log_mark();
	kwl_status_panel_place(&server, 0U, 1700, 0, 120, 1900);
	check(!logged(mark, "KWL STATUS item"), "unmoved places are not");
}

/* The pages, the ways to the pages under them, and Settings. */
static void
test_pages(void)
{
	long mark;

	/* A tab moves to its page; released elsewhere it does not. */
	mark = reopen(KWL_STATUS_CONTROLS);
	(void)button_at(1718, 300, KWL_BUTTON_LEFT, 1U);
	(void)button_at(1724, 300, KWL_BUTTON_LEFT, 0U);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "a tab let go on the next one does nothing");
	mark = log_mark();
	click(1750, 300);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "the third tab opens More");
	check(logged(mark, "KWL STATUS act name=tab-more\n") && logged(mark, "KWL STATUS page name=more via=tab\n"), "and logs it");

	/* More's tiles: the input method, the recording, the power mode (no corners). */
	check_item(mark, "input", 1316, 66, 182, 106);
	check_item(mark, "record", 1508, 66, 182, 106);
	check_item(mark, "battery", 1700, 66, 184, 106);

	/* The recording's tile closes the popup and starts it. */
	mark = log_mark();
	click(1600, 120);
	check(!kwl_status_panel_is_open() && stub_records == 1U && logged(mark, "KWL STATUS panel close via=item\n"), "the recording's tile closes and starts");

	/* The power mode's tile opens its page. */
	mark = reopen(KWL_STATUS_MORE);
	click(1780, 120);
	check(kwl_status_panel_showing(KWL_STATUS_POWER), "the power mode's tile opens its page");

	/* The corners of the tiles open their pages; Cloud Storage's opens its popup. */
	mark = reopen(KWL_STATUS_CONTROLS);
	click(1476, 88);
	check(kwl_status_panel_showing(KWL_STATUS_WIFI), "Wi-Fi's corner opens its page");
	check(logged(mark, "KWL STATUS act name=wifi-more\n") && logged(mark, "KWL STATUS page name=wifi via=item\n"), "the lines say so");
	(void)reopen(KWL_STATUS_CONTROLS);
	click(1668, 88);
	check(kwl_status_panel_showing(KWL_STATUS_BLUETOOTH), "Bluetooth's corner opens its page");
	(void)reopen(KWL_STATUS_CONTROLS);
	click(1862, 88);
	check(!kwl_status_panel_is_open() && stub_cloud_opens == 1U, "the cloud's corner opens its popup");
	(void)reopen(KWL_STATUS_CONTROLS);
	click(1600, 204);
	check(kwl_status_panel_showing(KWL_STATUS_SOUND), "the sound's line opens the sound's page");

	/* The foot's battery. */
	(void)reopen(KWL_STATUS_CONTROLS);
	click(1360, 308);
	check(kwl_status_panel_showing(KWL_STATUS_POWER), "the battery opens the power mode's page");

	/* The news page: the cloud's pane and the notifications'. */
	mark = reopen(KWL_STATUS_CONTROLS);
	mark = log_mark();
	click(1616, 300);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "the second tab opens news");
	/* Panes of 278 with cards, their contents 6 in: 266 wide from 1322 and 1612. */
	check_item(mark, "cloud-more", 1322, 72, 266, 86);
	check_item(mark, "notifications", 1612, 72, 266, 38);
	click(1700, 90);
	check(!kwl_status_panel_is_open() && stub_notify_log_open == 1, "the notifications open their log");

	/* Settings on a top page: no window yet, so it is started. */
	mark = reopen(KWL_STATUS_CONTROLS);
	click(1830, 308);
	check(!kwl_status_panel_is_open() && stub_spawns == 1U && strcmp(stub_spawned, KEILAND_BINDIR "/settings") == 0, "Settings is started");
	check(logged(mark, "KWL STATUS panel close via=settings\n") && logged(mark, "KWL STATUS act name=settings\n"), "the lines say so");

	/* Settings already open is brought to the front. */
	{
		struct kwl_client client;
		struct kwl_object window;
		struct kwl_object role;

		memset(&client, 0, sizeof(client));
		memset(&window, 0, sizeof(window));
		memset(&role, 0, sizeof(role));
		role.top = &window;
		window.kind = KWL_SURFACE;
		window.mapped = 1U;
		window.minimized = 1U;
		window.role = &role;
		(void)snprintf(window.app_id, sizeof(window.app_id), "settings");
		client.objects = &window;
		server.clients = &client;
		server.desktop = 2U;
		(void)reopen(KWL_STATUS_CONTROLS);
		click(1830, 308);
		check(stub_raises == 1U && stub_spawns == 0U && window.minimized == 0U && window.desktop == 2U, "an open Settings is raised");
		server.clients = NULL;
	}

	/* Without the cloud the second page is the notifications alone. */
	stub_cloud_width = 0;
	mark = reopen(KWL_STATUS_CONTROLS);
	/* Titles 64, 104 and 32 with gaps of 26: 252 in 1420..1780 from 1420 + 54 = 1474. */
	check_item(mark, "tab-news", 1551, 292, 130, 34);
	mark = log_mark();
	click(1610, 308);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS) && logged(mark, "KWL STATUS page name=news via=tab\n"), "the second tab opens it");
	check_item(mark, "notifications", 1322, 72, 556, 38);
	draw();
	check(drawn("Notifications") && !drawn("Cloud and Notifications") && !drawn("Cloud"), "it is named Notifications, without the cloud");
	stub_cloud_width = 20;
}

/* A page under the top ones: its head, its way back and its Settings. */
static void
test_lower(void)
{
	long mark;

	status_pages[KWL_STATUS_WIFI] = &test_page;

	/* Directly: the head and no foot; back leads to the controls. */
	stub_head_kind = KWL_STATUS_HEAD_SWITCH;
	stub_opened = 0U;
	stub_closed = 0U;
	mark = reopen(KWL_STATUS_WIFI);
	check(stub_opened == 1U && kwl_status_panel_showing(KWL_STATUS_WIFI), "a lower page opens directly");
	check_item(mark, "back", 1316, 66, 38, 38);
	check_item(mark, "settings", 1792, 68, 92, 34);
	/* The switch 12 left of Settings (1780 - 52). */
	check_item(mark, "head", 1728, 69, 52, 32);
	/* Panes: 236 and the rest (568 - 236 - 12 = 320), cards inset 6, from 66 + 38 + 8 = 112. */
	check_item(mark, "fake-row", 1322, 118, 224, 36);
	check_item(mark, "fake-slider", 1570, 118, 308, 28);
	check(!logged(mark, "name=tab-") && !logged(mark, "name=battery-more"), "no foot on a lower page");

	/* The head's switch. */
	click(1754, 85);
	check(stub_head_acts == 1U, "the switch asks the page");
	stub_head_usable = 0U;
	click(1754, 85);
	check(stub_head_acts == 1U, "one that cannot be used does nothing");
	stub_head_usable = 1U;

	/* Its row and its slider. */
	click(1400, 130);
	check(stub_acts == 1U && stub_act_index == 7U, "the row acts with its index");
	(void)button_at(1700, 130, KWL_BUTTON_LEFT, 1U);
	check(stub_page_slides == 1U && stub_page_slide_final == 0U, "the page's slider follows from the press");
	(void)kwl_status_panel_motion(&server);
	(void)button_at(1700, 130, KWL_BUTTON_LEFT, 0U);
	check(stub_page_slides == 3U && stub_page_slide_final == 1U, "to its final");

	/* Back from a page opened directly leads to the controls. */
	mark = log_mark();
	click(1335, 85);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS) && stub_closed == 1U, "back leads to the controls, closing the page");
	check(logged(mark, "KWL STATUS act name=back\n") && logged(mark, "KWL STATUS page name=controls via=back\n"), "and says so");

	/* From a top page, back leads to that page. */
	(void)reopen(KWL_STATUS_MORE);
	kwl_status_panel_go(&server, KWL_STATUS_WIFI);
	click(1335, 85);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "back leads to the page it came from");

	/* Settings of a lower page opens its page. */
	(void)reopen(KWL_STATUS_WIFI);
	click(1838, 85);
	check(!kwl_status_panel_is_open() && strcmp(stub_spawned, KEILAND_BINDIR "/settings wifi") == 0, "a lower page's Settings opens its page");
	test_page.settings = NULL;
	(void)reopen(KWL_STATUS_WIFI);
	click(1838, 85);
	check(strcmp(stub_spawned, KEILAND_BINDIR "/settings") == 0, "one without a page opens Settings as a top page does");
	test_page.settings = "wifi";

	/* A word in the head. */
	stub_head_kind = KWL_STATUS_HEAD_WORD;
	mark = reopen(KWL_STATUS_WIFI);
	/* "Clear All" is 72 wide, the box 84, ending at 1780. */
	check_item(mark, "head", 1696, 68, 84, 34);
	click(1738, 85);
	check(stub_head_acts == 1U, "the word asks the page");

	/* A slider in the head: 280 wide ending at 1780, the mute button then the track after a gap of 8. */
	stub_head_kind = KWL_STATUS_HEAD_SLIDER;
	mark = reopen(KWL_STATUS_WIFI);
	check_item(mark, "head-mute", 1500, 68, 34, 34);
	check_item(mark, "head-slider", 1542, 71, 238, 28);
	click(1517, 85);
	check(stub_head_acts == 1U, "the mute asks the page");
	(void)button_at(1542 + 14 + 105, 85, KWL_BUTTON_LEFT, 1U);
	check(stub_head_slides == 1U && stub_head_value == 50U && stub_head_final == 0U, "the press on the track sets 50");
	check(logged(mark, "KWL STATUS act name=head-slider\n"), "and logs it");
	(void)button_at(1790, 85, KWL_BUTTON_LEFT, 0U);
	check(stub_head_slides == 2U && stub_head_value == 100U && stub_head_final == 1U, "the release ends it at the pointer");

	/* The draw calls both the head and the panes. */
	draw();
	check(drawn("Fake") && drawn("Settings"), "the head is drawn");

	/* Every way of closing calls closed once. */
	kwl_status_panel_dismiss(&server, "test");
	stub_closed = 0U;
	(void)reopen(KWL_STATUS_WIFI);
	click(100, 900);
	check(stub_closed == 1U, "a press outside");
	(void)reopen(KWL_STATUS_WIFI);
	(void)kwl_status_panel_key(&server, 1U, 1U);
	(void)kwl_bar_popups_take_esc_release(1U, 0U);
	check(stub_closed == 2U, "Esc");
	(void)reopen(KWL_STATUS_WIFI);
	kwl_status_panel_dismiss(&server, "lock");
	check(stub_closed == 3U, "a dismiss");
	(void)reopen(KWL_STATUS_WIFI);
	kwl_bar_popups_dismiss_output(&server, 0U, "retreat");
	check(stub_closed == 4U, "the output's retreat");
	(void)reopen(KWL_STATUS_WIFI);
	kwl_status_panel_go(&server, KWL_STATUS_MORE);
	check(stub_closed == 5U, "a move to another page");
	(void)reopen(KWL_STATUS_WIFI);
	kwl_status_panel_go(&server, KWL_STATUS_BLUETOOTH);
	check(stub_closed == 6U && kwl_status_panel_showing(KWL_STATUS_BLUETOOTH), "a move to a page under another");
	kwl_status_panel_dismiss(&server, "test");
	check(stub_closed == 6U, "closed only once");

	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;
}

/* The page calls: toggle, has, showing, and slots without a pill. */
static void
test_calls(void)
{
	long mark;

	check(kwl_status_panel_has(KWL_STATUS_CONTROLS) && kwl_status_panel_has(KWL_STATUS_MORE) &&
	    kwl_status_panel_has(KWL_STATUS_WIFI) && kwl_status_panel_has(KWL_STATUS_BLUETOOTH) &&
	    kwl_status_panel_has(KWL_STATUS_SOUND) && kwl_status_panel_has(KWL_STATUS_DISPLAY) &&
	    kwl_status_panel_has(KWL_STATUS_POWER), "the pages are there");
	check(!kwl_status_panel_has(KWL_STATUS_CLOUD) && !kwl_status_panel_has(KWL_STATUS_NOTIFICATIONS), "Cloud Storage and the notifications have popups of their own");

	/* Those two open their own popups, not this one. */
	stub_cloud_opens = 0U;
	stub_notify_log_open = 0;
	kwl_status_panel_open_page(&server, 0U, KWL_STATUS_CLOUD, "key");
	check(stub_cloud_opens == 1U && !kwl_status_panel_is_open(), "Cloud Storage's popup");
	kwl_status_panel_open_page(&server, 0U, KWL_STATUS_NOTIFICATIONS, "key");
	check(stub_notify_log_open == 1 && !kwl_status_panel_is_open(), "the notifications' log");
	stub_notify_log_open = 0;

	/* Toggle: controls closes any page; another page moves, the same closes. */
	kwl_status_panel_dismiss(&server, "test");
	server.pointer_output = 0U;
	kwl_status_panel_toggle(&server, KWL_STATUS_CONTROLS, "key");
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "toggle opens");
	mark = log_mark();
	kwl_status_panel_toggle(&server, KWL_STATUS_MORE, "key");
	check(kwl_status_panel_showing(KWL_STATUS_MORE) && logged(mark, "KWL STATUS page name=more via=key\n"), "toggle of another page moves");
	kwl_status_panel_toggle(&server, KWL_STATUS_MORE, "key");
	check(!kwl_status_panel_is_open(), "toggle of the same page closes");
	kwl_status_panel_toggle(&server, KWL_STATUS_MORE, "key");
	kwl_status_panel_toggle(&server, KWL_STATUS_CONTROLS, "key");
	check(!kwl_status_panel_is_open(), "toggle of the controls closes any page");
	check(!kwl_status_panel_showing(KWL_STATUS_CONTROLS), "nothing shows closed");

	/* A slot without a pill uses the anchor's. */
	kwl_status_panel_open_page(&server, 3U, KWL_STATUS_CONTROLS, "key");
	check(kwl_status_panel_open_output() == 0U, "a slot without a pill opens on the anchor");
	kwl_status_panel_dismiss(&server, "test");

	/* Opening dismisses the other popups. */
	stub_cloud_open = 1;
	stub_record_open = 1;
	kwl_status_panel_open_page(&server, 0U, KWL_STATUS_CONTROLS, "key");
	check(!stub_cloud_open && !stub_record_open, "opening dismisses the other popups");
	kwl_status_panel_dismiss(&server, "test");
}

/* The damage, the drawing and the recording's band. */
static void
test_draw(void)
{
	(void)reopen(KWL_STATUS_CONTROLS);
	stub_damages = 0U;
	server.dirty = 0;
	kwl_status_panel_damage(&server);
	/* The box with its shadow: 40 at the sides, 34 above, 46 below. */
	check(stub_damages == 1U && stub_damage[0] == 1260 && stub_damage[1] == 16 && stub_damage[2] == 1940 && stub_damage[3] == 388 && server.dirty == 0, "the damage is the box and its shadow");
	kwl_status_panel_damage_page(&server, KWL_STATUS_MORE);
	check(stub_damages == 1U, "no damage for a page not shown");
	kwl_status_panel_damage_page(&server, KWL_STATUS_CONTROLS);
	/* The page shown is laid out again: the old box and the new one (here the same). */
	check(stub_damages == 3U && stub_damage[0] == 1260 && stub_damage[1] == 16 && stub_damage[2] == 1940 && stub_damage[3] == 388, "damage for the page shown");
	kwl_status_panel_dismiss(&server, "test");
	kwl_status_panel_damage(&server);
	check(stub_damages == 3U, "none when closed");

	/* The controls drawn: the tiles, the foot's words and battery, and one cut for the pane. */
	(void)reopen(KWL_STATUS_CONTROLS);
	draw();
	check(drawn("Wi-Fi") && drawn("Bluetooth") && drawn("Volume") && drawn("Controls") && drawn("Cloud and Notifications") && drawn("More") && drawn("Settings") && drawn("82%"), "the controls are drawn");
	check(stub_battery_percent == 82, "with the battery");
	/* The pane without a card is cut 2 wider than itself: 1314, 64, 572 x 214. */
	check(stub_scissor_count == 2U && stub_scissors[0].offset.x == 1314 && stub_scissors[0].offset.y == 64 && stub_scissors[0].extent.width == 572U && stub_scissors[0].extent.height == 214U, "the pane is cut");
	check(stub_scissors[1].offset.x == 0 && stub_scissors[1].extent.width == 1920U, "and the scissor is given back");
	check(server.compose->scissor_now.extent.width == 1920U, "the record of it too");

	/* Not on another output. */
	server.view_output = 1U;
	draw();
	check(stub_word_count == 0U, "not drawn on another output");
	server.view_output = 0U;

	/* The recording's band: both make one line with the microphone's mark; the sound alone has the dot. */
	stub_recording = KWL_RECORDING_MICROPHONE | KWL_RECORDING_SOUND;
	draw();
	check(drawn("The microphone is in use \xc2\xb7 The sound of this device is being recorded"), "both recordings are said in one line");
	check(stub_microphones == 1U && stub_dots == 0U, "with the microphone");
	(void)kwl_status_panel_box(&server, &(struct kwl_overlay_box){ 0, 0, 0U, 0U });
	check(stub_box[3] == 330, "the popup grows by the band");
	stub_recording = KWL_RECORDING_SOUND;
	draw();
	check(drawn("The sound of this device is being recorded") && stub_dots == 1U && stub_microphones == 0U, "the sound alone has the dot");
	stub_recording = KWL_RECORDING_MICROPHONE;
	draw();
	check(drawn("The microphone is in use") && stub_microphones == 1U, "the microphone alone");
	stub_recording = 0U;

	/* Without a battery there is no battery at the foot nor a power tile. */
	server.power.percent = -1;
	{
		long mark;
		struct kwl_status_rect rect;

		mark = reopen(KWL_STATUS_CONTROLS);
		check(!item_at(mark, "battery-more", &rect), "no battery, no battery place");
		draw();
		check(stub_battery_percent == -1 && !drawn("82%"), "nor its words");
		mark = reopen(KWL_STATUS_MORE);
		check(!item_at(mark, "battery", &rect) && item_at(mark, "record", &rect), "no power mode without one");
	}
	server.power.percent = 82;
	kwl_status_panel_dismiss(&server, "test");
}

/* A left press, a move to each point in turn, and the release at the last. */
static void
drag(int32_t x, int32_t y, int32_t to_x, int32_t to_y)
{
	(void)button_at(x, y, KWL_BUTTON_LEFT, 1U);
	server.pointer_x = to_x;
	server.pointer_y = to_y;
	(void)kwl_status_panel_motion(&server);
	(void)button_at(to_x, to_y, KWL_BUTTON_LEFT, 0U);
}

/* A key pressed and let go; returns what the press returned. */
static int
key(uint32_t code)
{
	int taken;

	taken = kwl_status_panel_key(&server, code, 1U);
	(void)kwl_status_panel_key(&server, code, 0U);
	return taken;
}

/* A wheel's notches, or a touch pad's fingers, at a point of the anchor. */
static int
axis_at(int32_t x, int32_t y, int32_t vertical, int32_t horizontal, int32_t vertical_fixed, int32_t horizontal_fixed, uint32_t source)
{
	server.pointer_x = x;
	server.pointer_y = y;
	return kwl_status_panel_axis(&server, vertical, horizontal, vertical_fixed, horizontal_fixed, source);
}

/* A wheel's notches down (positive) or up at a point. */
static int
wheel_at(int32_t x, int32_t y, int32_t notches)
{
	return axis_at(x, y, notches, 0, notches * 15 * 256, 0, 0U);
}

/* A touch pad's move in whole units at a point and a time. */
static void
pad_at(uint64_t now, int32_t across, int32_t down)
{
	stub_now = now;
	(void)axis_at(1600, 150, 0, 0, down * 256, across * 256, 1U);
}

/* Draws and tells whether the ring is around a rectangle with an item's corners. */
static int
ring_at(int32_t x, int32_t y, int32_t width, int32_t height, int32_t radius)
{
	stub_rings = 0U;
	draw();
	if (stub_rings != 1U)
		return 0;
	if (stub_ring[0] != (float)(x - 2) || stub_ring[1] != (float)(y - 2) ||
	    stub_ring[2] != (float)(width + 4) || stub_ring[3] != (float)(height + 4)) {
		(void)dprintf(test_output, "ring at %g,%g %gx%g\n", stub_ring[0], stub_ring[1], stub_ring[2], stub_ring[3]);
		return 0;
	}
	return stub_ring_radius == (float)(radius + 2) && stub_ring_soft == 2.0f;
}

/* Tells whether no ring is drawn. */
static int
no_ring(void)
{
	stub_rings = 0U;
	draw();
	return stub_rings == 0U;
}

/* Draws and tells whether the scroll mark is where it should be. */
static int
mark_at(int32_t x, int32_t y, int32_t height)
{
	stub_marks = 0U;
	draw();
	if (stub_marks != 1U)
		return 0;
	if (stub_mark[0] != x || stub_mark[1] != y || stub_mark[3] != height) {
		(void)dprintf(test_output, "mark at %d,%d height %d\n", stub_mark[0], stub_mark[1], stub_mark[3]);
		return 0;
	}
	return stub_mark_alpha == 0.5f;
}

/* A press that moves: a press no more, a swipe to another page, or a slider's drag. */
static void
test_drag(void)
{
	long mark;
	int taken;

	/* A press at the popup's right edge, by the screen's, is the popup's. */
	(void)reopen(KWL_STATUS_CONTROLS);
	taken = button_at(kwl_status_panel_view.frame.box.x + kwl_status_panel_view.frame.box.width - 1, kwl_status_panel_view.frame.box.y + kwl_status_panel_view.frame.box.height / 2, KWL_BUTTON_LEFT, 1U);
	check(taken == 1, "a press at the popup's edge is the popup's, not the screen edge's");
	(void)button_at(server.pointer_x, server.pointer_y, KWL_BUTTON_LEFT, 0U);

	/* Under 10 it is still a press. */
	(void)reopen(KWL_STATUS_CONTROLS);
	drag(1400, 150, 1409, 141);
	check(stub_wifi_switches == 1U, "a move of 9 still presses");

	/* From 10 it presses nothing, even let go back where it began. */
	(void)reopen(KWL_STATUS_CONTROLS);
	(void)button_at(1400, 150, KWL_BUTTON_LEFT, 1U);
	server.pointer_y = 160;
	(void)kwl_status_panel_motion(&server);
	(void)button_at(1400, 150, KWL_BUTTON_LEFT, 0U);
	check(stub_wifi_switches == 0U && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "a move of 10 presses nothing");

	/* A swipe of 60 to the left is the next page, one of 59 nothing. */
	(void)reopen(KWL_STATUS_CONTROLS);
	drag(1600, 150, 1541, 150);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS) && stub_bluetooth_switches == 0U, "a swipe of 59 turns no page and presses nothing");
	mark = log_mark();
	drag(1600, 150, 1540, 150);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS) && logged(mark, "KWL STATUS page name=news via=swipe\n"), "a swipe to the left is the next page");
	drag(1500, 150, 1600, 150);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "one to the right the one before");
	drag(1500, 150, 1600, 150);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "nothing before the first");
	(void)reopen(KWL_STATUS_MORE);
	drag(1600, 150, 1500, 150);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "nothing after the last");

	/* From a blank part between the tiles and the sound's box. */
	(void)reopen(KWL_STATUS_CONTROLS);
	drag(1600, 177, 1500, 177);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "a swipe from a blank part");

	/* A slider is never a swipe. */
	(void)reopen(KWL_STATUS_CONTROLS);
	drag(1600, 250, 1400, 250);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS) && stub_slides == 3U, "a slider's drag stays its own");

	/* A press at the popup's edge is the popup's, before any gesture of the screen's edge. */
	(void)reopen(KWL_STATUS_CONTROLS);
	taken = button_at(1301, 150, KWL_BUTTON_LEFT, 1U);
	check(taken == 1 && kwl_status_panel_is_open(), "a press at the edge is the popup's");
	(void)button_at(1301, 150, KWL_BUTTON_LEFT, 0U);

	/* A lower page: rightwards is back, only to where it came from. */
	status_pages[KWL_STATUS_WIFI] = &test_page;
	stub_head_kind = KWL_STATUS_HEAD_SWITCH;
	(void)reopen(KWL_STATUS_MORE);
	kwl_status_panel_go(&server, KWL_STATUS_WIFI);
	drag(1600, 200, 1500, 200);
	check(kwl_status_panel_showing(KWL_STATUS_WIFI), "leftwards on a lower page does nothing");
	drag(1500, 200, 1600, 200);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "rightwards goes back");
	(void)reopen(KWL_STATUS_WIFI);
	drag(1500, 200, 1600, 200);
	check(kwl_status_panel_showing(KWL_STATUS_WIFI), "a page opened directly has nowhere to go back to");
	kwl_status_panel_dismiss(&server, "test");
	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;
}

/* A finger's drag, the wheel and the touch pad on a low screen. */
static void
test_scroll(void)
{
	long mark;
	struct kwl_status_rect rect;
	int taken;

	/* 300 high leaves a view of 160 for the controls' 210. */
	stub_output_height = 300U;
	mark = reopen(KWL_STATUS_CONTROLS);
	(void)kwl_status_panel_box(&server, &(struct kwl_overlay_box){ 0, 0, 0U, 0U });
	check(stub_box[3] == 242, "the popup of a low screen");
	check(!item_at(mark, "volume", &rect), "the track is below the view");
	/* The mark: 160 * 160 / 210 = 121, 3 in from the right of the view (1884). */
	check(mark_at(1877, 66, 121), "the scroll mark at the top");

	/* A drag up scrolls by what it moved and presses nothing. */
	mark = log_mark();
	drag(1600, 100, 1600, 70);
	draw();
	check_item(mark, "wifi", 1316, 36, 182, 106);
	check(stub_bluetooth_switches == 0U, "and presses nothing");

	/* It stops at the end: 50. */
	mark = log_mark();
	drag(1600, 190, 1600, 70);
	draw();
	check_item(mark, "volume", 1330, 186, 540, 28);
	check(mark_at(1877, 105, 121), "the scroll mark at the end");
	mark = log_mark();
	drag(1600, 70, 1600, 220);
	draw();
	check_item(mark, "wifi", 1316, 66, 182, 106);

	/* What a move became stays: sideways first, then up, is still a swipe, here too short to turn. */
	(void)reopen(KWL_STATUS_CONTROLS);
	(void)button_at(1600, 100, KWL_BUTTON_LEFT, 1U);
	server.pointer_x = 1570;
	(void)kwl_status_panel_motion(&server);
	mark = log_mark();
	server.pointer_y = 40;
	(void)kwl_status_panel_motion(&server);
	(void)button_at(1590, 40, KWL_BUTTON_LEFT, 0U);
	draw();
	check(!logged(mark, "KWL STATUS item") && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "a swipe does not scroll");

	/* The wheel: 72 a notch, kept within the end. */
	(void)reopen(KWL_STATUS_CONTROLS);
	mark = log_mark();
	taken = wheel_at(1400, 100, 1);
	draw();
	check(taken == 1 && stub_slides == 0U, "the wheel over a tile is the popup's");
	check_item(mark, "volume", 1330, 186, 540, 28);
	mark = log_mark();
	(void)wheel_at(1400, 100, -1);
	draw();
	check_item(mark, "wifi", 1316, 66, 182, 106);

	/* Over the sound's box it turns the volume (50) and scrolls nothing. */
	mark = log_mark();
	(void)wheel_at(1338, 204, -1);
	check(stub_slides == 1U && stub_slide_values[0] == 55U && stub_slide_finals[0] == 1U, "the wheel up over the sound's box is louder");
	(void)wheel_at(1600, 204, 1);
	check(stub_slides == 2U && stub_slide_values[1] == 45U, "down quieter");
	draw();
	check(!logged(mark, "KWL STATUS item"), "and scrolls nothing");

	/* The touch pad scrolls over the sound's box too, by the distance. */
	mark = log_mark();
	(void)axis_at(1338, 204, 0, 0, 20 * 256, 0, 1U);
	draw();
	check(stub_slides == 2U, "a touch pad turns no volume");
	check_item(mark, "wifi", 1316, 46, 182, 106);

	/* Parts of a unit gather: 100/256 three times is one unit. */
	(void)reopen(KWL_STATUS_CONTROLS);
	mark = log_mark();
	(void)axis_at(1400, 100, 0, 0, 100, 0, 1U);
	(void)axis_at(1400, 100, 0, 0, 100, 0, 1U);
	draw();
	check(!logged(mark, "KWL STATUS item"), "two parts of a unit move nothing");
	(void)axis_at(1400, 100, 0, 0, 100, 0, 1U);
	draw();
	check_item(mark, "wifi", 1316, 65, 182, 106);

	/* Nothing to scroll: the wheel does nothing and goes no further, outside the popup too. */
	stub_output_height = 1080U;
	(void)reopen(KWL_STATUS_CONTROLS);
	mark = log_mark();
	taken = wheel_at(1400, 100, 1);
	check(taken == 1 && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "a wheel with nothing to scroll");
	taken = wheel_at(100, 900, 1);
	check(taken == 1 && kwl_status_panel_is_open(), "outside the popup too");
	draw();
	check(!logged(mark, "KWL STATUS item"), "nothing moved");
	stub_marks = 0U;
	draw();
	check(stub_marks == 0U, "no scroll mark");
	server.pointer_output = 1U;
	taken = wheel_at(100, 100, 1);
	check(taken == 0, "the wheel on another output goes on");
	server.pointer_output = KWL_PLANE_ANCHOR;
	kwl_status_panel_dismiss(&server, "test");
	taken = wheel_at(1400, 100, 1);
	check(taken == 0, "and with the popup closed");

	/*
	 * Stacked, 400 wide: the popup 384 at 8, the news' cards 98 each and 12
	 * apart in a view of 160 scroll as one by 48.
	 */
	stub_output_width = 400U;
	stub_output_height = 300U;
	mark = reopen(KWL_STATUS_NEWS);
	check_item(mark, "notifications", 30, 182, 340, 38);
	mark = log_mark();
	(void)wheel_at(100, 100, 1);
	draw();
	check_item(mark, "notifications", 30, 134, 340, 38);
	check(mark_at(369, 66 + (160 - 123) * 48 / 48, 123), "one mark for the stack");
	mark = log_mark();
	drag(100, 140, 100, 200);
	draw();
	check_item(mark, "notifications", 30, 182, 340, 38);
	stub_output_width = 1920U;
	stub_output_height = 1080U;

	/* A lower page's panes scroll each by itself, the one under the pointer. */
	status_pages[KWL_STATUS_WIFI] = &test_page;
	stub_head_kind = KWL_STATUS_HEAD_SLIDER;
	stub_page_rows = 9U;
	(void)reopen(KWL_STATUS_WIFI);
	/* 9 rows under the slider: 360 in a pane of 202 scroll by 158; the mark 202 * 202 / 360 = 113. */
	check(mark_at(1877, 118, 113), "the right pane's mark");
	mark = log_mark();
	(void)wheel_at(1400, 200, 1);
	draw();
	check(!logged(mark, "KWL STATUS item"), "the left pane has nothing to scroll");
	(void)wheel_at(1700, 200, 1);
	draw();
	/* The seventh row is the last one seen. */
	check_item(mark, "fake-long", 1570, 118 + 7 * 36 - 72, 308, 36);
	check_item(mark, "fake-row", 1322, 118, 224, 36);

	/* The head's slider (40) turns by 5; one that cannot be used does nothing. */
	stub_head_slides = 0U;
	(void)wheel_at(1600, 85, -1);
	check(stub_head_slides == 1U && stub_head_value == 45U && stub_head_final == 1U, "the wheel over the head's slider");
	stub_head_usable = 0U;
	(void)wheel_at(1600, 85, -1);
	check(stub_head_slides == 1U, "nothing on one that cannot be used");
	stub_head_usable = 1U;

	/* At least 24 long. */
	stub_page_rows = 100U;
	(void)reopen(KWL_STATUS_WIFI);
	check(mark_at(1877, 118, 24), "a mark at least 24 long");
	stub_page_rows = 0U;
	kwl_status_panel_dismiss(&server, "test");
	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;
}

/* The touch pad's sideways way: one page a gesture. */
static void
test_pad(void)
{
	long mark;

	(void)reopen(KWL_STATUS_CONTROLS);
	pad_at(5000U, 40, 0);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "40 is not far enough");
	mark = log_mark();
	pad_at(5050U, 30, 0);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS) && logged(mark, "KWL STATUS page name=news via=pad\n"), "70 to one side is the next page");
	pad_at(5100U, 100, 0);
	pad_at(5250U, 100, 0);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "the same gesture turns no more");
	pad_at(5500U, 61, 0);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "after a rest the next one does");
	pad_at(5800U, -61, 0);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "the other way goes back");
	pad_at(6100U, 100, 200);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "a way mostly down turns no page");

	/* A lower page: the way back only. */
	status_pages[KWL_STATUS_WIFI] = &test_page;
	(void)reopen(KWL_STATUS_MORE);
	kwl_status_panel_go(&server, KWL_STATUS_WIFI);
	pad_at(7000U, 61, 0);
	check(kwl_status_panel_showing(KWL_STATUS_WIFI), "onwards from a lower page is nothing");
	pad_at(7300U, -61, 0);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "back is where it came from");
	kwl_status_panel_dismiss(&server, "test");
	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;
	stub_now = 1000U;
}

/* The popup's keys. */
static void
test_keys(void)
{
	long mark;
	int taken;

	/* Left, Right, PageUp and PageDown move along the top pages. */
	(void)reopen(KWL_STATUS_CONTROLS);
	stub_damages = 0U;
	server.dirty = 0;
	mark = log_mark();
	(void)key(106U);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS) && logged(mark, "KWL STATUS page name=news via=key\n"), "Right is the next page");
	check(stub_damages >= 1U && server.dirty == 0, "a page of the same size damages the popup alone");
	(void)key(106U);
	(void)key(106U);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "nothing after the last");
	(void)key(105U);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS), "Left the one before");
	(void)key(109U);
	check(kwl_status_panel_showing(KWL_STATUS_MORE), "PageDown the next");
	(void)key(104U);
	(void)key(104U);
	(void)key(104U);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "PageUp the one before, none before the first");

	/* A key of no use is the popup's all the same. */
	taken = kwl_status_panel_key(&server, 30U, 1U);
	check(taken == 1, "another key is the popup's");
	taken = kwl_status_panel_key(&server, 30U, 0U);
	check(taken == 1 && kwl_status_panel_is_open(), "and its release");

	/* A page's key comes first. */
	status_pages[KWL_STATUS_WIFI] = &test_page;
	stub_page_takes = 1U;
	stub_page_keys = 0U;
	(void)reopen(KWL_STATUS_WIFI);
	(void)key(1U);
	check(stub_page_keys == 2U && kwl_status_panel_showing(KWL_STATUS_WIFI), "a page's key, press and release");
	stub_page_takes = 0U;

	/* Esc: back to where it came from, then closed; a page opened directly closes at once. */
	(void)reopen(KWL_STATUS_MORE);
	kwl_status_panel_go(&server, KWL_STATUS_WIFI);
	taken = kwl_status_panel_key(&server, 1U, 1U);
	check(taken == 1 && kwl_status_panel_showing(KWL_STATUS_MORE), "Esc goes back");
	check(kwl_bar_popups_take_esc_release(1U, 0U) == 1, "and its release is the popup's");
	(void)kwl_status_panel_key(&server, 1U, 1U);
	(void)kwl_bar_popups_take_esc_release(1U, 0U);
	check(!kwl_status_panel_is_open(), "Esc on a top page closes");
	(void)reopen(KWL_STATUS_WIFI);
	(void)kwl_status_panel_key(&server, 1U, 1U);
	check(!kwl_status_panel_is_open() && kwl_bar_popups_take_esc_release(1U, 0U) == 1, "a page opened directly closes at once");
	kwl_status_panel_dismiss(&server, "test");
	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;

	/* Super+N, while there is no page of notifications, closes the popup and goes on. */
	(void)reopen(KWL_STATUS_CONTROLS);
	server.modifiers = 0x40U;
	taken = kwl_status_panel_key(&server, 49U, 1U);
	check(taken == 0 && !kwl_status_panel_is_open(), "Super+N closes the popup and goes on");
	server.modifiers = 0U;

	/* A page of another height draws the screen again. */
	stub_output_width = 400U;
	(void)reopen(KWL_STATUS_CONTROLS);
	server.dirty = 0;
	(void)key(109U);
	(void)key(109U);
	check(kwl_status_panel_showing(KWL_STATUS_MORE) && server.dirty != 0, "a page of another size draws again");
	stub_output_width = 1920U;
	kwl_status_panel_dismiss(&server, "test");
}

/* The keyboard's focus: its order, its ring, what Enter and Space press. */
static void
test_focus(void)
{
	static const int32_t order[14][5] = {
		{ 1316, 66, 182, 106, 14 }, { 1454, 66, 44, 44, 9 }, { 1508, 66, 182, 106, 14 }, { 1646, 66, 44, 44, 9 },
		{ 1700, 66, 184, 106, 14 }, { 1840, 66, 44, 44, 9 }, { 1316, 182, 44, 44, 9 }, { 1360, 182, 524, 44, 9 },
		{ 1330, 236, 540, 28, 9 }, { 1316, 292, 104, 34, 9 }, { 1421, 292, 90, 34, 9 }, { 1511, 292, 210, 34, 9 },
		{ 1721, 292, 58, 34, 9 }, { 1780, 292, 104, 34, 11 }
	};
	char what[64];
	long mark;
	unsigned index;

	/* No ring until a key. */
	(void)reopen(KWL_STATUS_CONTROLS);
	check(no_ring(), "no ring on opening");
	for (index = 0U; index < 14U; index++) {
		(void)key(15U);
		(void)snprintf(what, sizeof(what), "Tab's place %u", index + 1U);
		check(ring_at(order[index][0], order[index][1], order[index][2], order[index][3], order[index][4]), what);
	}
	(void)key(15U);
	check(ring_at(1316, 66, 182, 106, 14), "Tab goes round");
	(void)key(103U);
	check(ring_at(1780, 292, 104, 34, 11), "Up goes back");
	(void)key(108U);
	check(ring_at(1316, 66, 182, 106, 14), "Down goes on");
	server.modifiers = 0x01U;
	(void)key(15U);
	server.modifiers = 0U;
	check(ring_at(1780, 292, 104, 34, 11), "Shift+Tab goes back");

	/* A pointer's press takes the ring away. */
	(void)button_at(1600, 177, KWL_BUTTON_LEFT, 1U);
	(void)button_at(1600, 177, KWL_BUTTON_LEFT, 0U);
	check(no_ring(), "a press takes the ring away");

	/* Enter, Space and the keypad's Enter press the place in focus. */
	(void)reopen(KWL_STATUS_CONTROLS);
	(void)key(15U);
	mark = log_mark();
	(void)key(28U);
	check(stub_wifi_switches == 1U && logged(mark, "KWL STATUS act name=wifi\n"), "Enter presses");
	(void)key(57U);
	check(stub_wifi_switches == 2U, "Space too");
	(void)key(96U);
	check(stub_wifi_switches == 3U, "and the keypad's Enter");
	(void)key(106U);
	check(ring_at(1454, 66, 44, 44, 9) && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "Right moves the focus on");
	(void)key(105U);
	check(ring_at(1316, 66, 182, 106, 14), "Left back");

	/* The focus follows its place, not its number: Bluetooth goes, mute stays. */
	(void)reopen(KWL_STATUS_CONTROLS);
	for (index = 0U; index < 7U; index++)
		(void)key(15U);
	stub_bluetooth_width = 0;
	draw();
	(void)key(28U);
	check(stub_mutes == 1U, "the focus stays on mute");

	/* A place that goes takes the focus with it. */
	stub_bluetooth_width = 20;
	(void)reopen(KWL_STATUS_CONTROLS);
	for (index = 0U; index < 5U; index++)
		(void)key(15U);
	stub_cloud_width = 0;
	check(no_ring(), "a place gone takes the focus with it");
	(void)key(28U);
	check(stub_cloud_switches == 0U, "Enter presses nothing then");
	(void)key(15U);
	check(ring_at(1316, 66, 279, 106, 14), "and Tab starts over");
	stub_cloud_width = 20;

	/* A slider in focus: Left and Right turn it (50) by 5; Enter does nothing. */
	(void)reopen(KWL_STATUS_CONTROLS);
	for (index = 0U; index < 9U; index++)
		(void)key(15U);
	(void)key(106U);
	check(stub_slides == 1U && stub_slide_values[0] == 55U && stub_slide_finals[0] == 1U, "Right is louder");
	(void)key(105U);
	check(stub_slides == 2U && stub_slide_values[1] == 45U && kwl_status_panel_showing(KWL_STATUS_CONTROLS), "Left quieter, on the same page");
	(void)key(28U);
	check(stub_slides == 2U && stub_mutes == 0U, "Enter leaves the slider");

	/* A title in focus takes its page, and the focus goes. */
	(void)reopen(KWL_STATUS_CONTROLS);
	for (index = 0U; index < 12U; index++)
		(void)key(15U);
	(void)key(28U);
	check(kwl_status_panel_showing(KWL_STATUS_NEWS) && no_ring(), "Enter on a title");

	/* On a low screen the focus scrolls its place into view: 170 + 28 - 160 = 38. */
	stub_output_height = 300U;
	(void)reopen(KWL_STATUS_CONTROLS);
	for (index = 0U; index < 8U; index++)
		(void)key(15U);
	mark = log_mark();
	(void)key(15U);
	draw();
	check_item(mark, "volume", 1330, 198, 540, 28);
	check(ring_at(1330, 198, 540, 28, 9), "the ring follows the scroll");
	stub_output_height = 1080U;

	/* A lower page: the panes, the head's control, Settings, back. */
	status_pages[KWL_STATUS_WIFI] = &test_page;
	stub_head_kind = KWL_STATUS_HEAD_SWITCH;
	(void)reopen(KWL_STATUS_WIFI);
	(void)key(15U);
	check(ring_at(1322, 118, 224, 36, 9), "the left pane's row");
	(void)key(15U);
	check(ring_at(1570, 118, 308, 28, 9), "the right pane's slider");
	(void)key(15U);
	check(ring_at(1728, 69, 52, 32, 16), "the head's switch");
	(void)key(28U);
	check(stub_head_acts == 1U, "Enter on the switch");
	stub_head_usable = 0U;
	(void)key(28U);
	check(stub_head_acts == 1U, "nothing on one that cannot be used");
	stub_head_usable = 1U;
	(void)key(15U);
	check(ring_at(1792, 68, 92, 34, 11), "Settings");
	(void)key(15U);
	check(ring_at(1316, 66, 38, 38, 12), "back");
	(void)key(28U);
	check(kwl_status_panel_showing(KWL_STATUS_CONTROLS), "Enter on back");

	/* With no focus, Left and Right move the focus on a lower page. */
	(void)reopen(KWL_STATUS_WIFI);
	(void)key(106U);
	check(ring_at(1322, 118, 224, 36, 9) && kwl_status_panel_showing(KWL_STATUS_WIFI), "Right focuses on a lower page");

	/* A danger row: Space presses it, Enter does not. */
	stub_page_danger = 1U;
	(void)reopen(KWL_STATUS_WIFI);
	(void)key(15U);
	(void)key(28U);
	check(stub_acts == 0U, "Enter leaves what cannot be undone");
	(void)key(57U);
	check(stub_acts == 1U, "Space presses it");
	stub_page_danger = 0U;

	/* The head's slider (40): its mute button is pressed, Right turns the track. */
	stub_head_kind = KWL_STATUS_HEAD_SLIDER;
	(void)reopen(KWL_STATUS_WIFI);
	(void)key(15U);
	(void)key(15U);
	(void)key(15U);
	(void)key(28U);
	check(stub_head_acts == 1U, "Enter on the head's mute");
	(void)key(15U);
	(void)key(106U);
	check(stub_head_slides == 1U && stub_head_value == 45U && stub_head_final == 1U, "Right on the head's slider");

	/* PageDown scrolls a lower page's pane that can by what is seen, to its end (158). */
	stub_page_rows = 9U;
	(void)reopen(KWL_STATUS_WIFI);
	mark = log_mark();
	(void)key(109U);
	draw();
	check_item(mark, "fake-long", 1570, 118 + 9 * 36 - 158, 308, 36);
	check(mark_at(1877, 207, 113), "the mark at the end");
	mark = log_mark();
	(void)key(104U);
	draw();
	check_item(mark, "fake-slider", 1570, 118, 308, 28);
	stub_page_rows = 0U;
	kwl_status_panel_dismiss(&server, "test");
	status_pages[KWL_STATUS_WIFI] = &kwl_status_wifi_page;
	kwl_status_panel_dismiss(&server, "test");
}

int
main(int argc, char **argv)
{
	if (argc < 2)
		return 2;

	/* The frame's log goes to a file, the checks to the terminal. */
	test_log_path = argv[1];
	test_output = dup(1);
	if (freopen(test_log_path, "w", stdout) == NULL)
		return 2;
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	test_log = fopen(test_log_path, "r");
	if (test_log == NULL)
		return 2;

	memset(&server, 0, sizeof(server));
	stub_compose.scissor_now.extent.width = 1920U;
	stub_compose.scissor_now.extent.height = 1080U;
	server.compose = &stub_compose;
	server.power.percent = 82;
	kwl_status_panel_place(&server, 0U, 1700, 0, 120, 1900);

	test_popups();
	test_pill();
	test_controls();
	test_pages();
	test_lower();
	test_calls();
	test_draw();
	test_drag();
	test_scroll();
	test_pad();
	test_keys();
	test_focus();

	if (test_failures != 0U) {
		(void)dprintf(test_output, "bar-popups-host-test: %u FAIL\n", test_failures);
		return 1;
	}
	(void)dprintf(test_output, "PASS\n");
	return 0;
}
