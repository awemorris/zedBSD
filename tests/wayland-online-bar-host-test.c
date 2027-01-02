/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the Cloud Storage bar indicator and status panel row
 * (online-bar.c, status-panel.c, online-daemons.c, online-zedbsd.c, icons.c):
 * visibility rules, lazy watcher opening, icon & status text priorities,
 * the words of the work under way in English and Japanese with their shorter
 * forms, 2s/1s busy hysteresis, redraws only when what is shown changes, red
 * alert ink, PAUSE/RESUME + error rollback,
 * daemon restart persistence, and opening Cloud Settings; and the panel's rows
 * of the running recordings (status-panel.c), from a fake state of the mark.
 *
 * Built and run by tests/wayland-online-bar-host-test.sh.
 */

#include "kwl.h"
#include "record.h"
#include "glass.h"
#include "icons.h"
#include "compose.h"
#include "notify.h"
#include "status-page.h"
#include "status-rules.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TEST_WAIT_MS	8000U
#define TEST_CATALOG	"userland/desktop/locale/ja/wayland.tr"
#define TEST_MESSAGES	2048U

/*
 * One account's work and the row's words that the design gives for it, in
 * English and Japanese, with the shorter words for a narrow row ("" for none).
 */
struct test_row {
	const char *phase;
	int64_t up_files;
	int64_t up_all;
	int up_percent;
	int64_t down_files;
	int64_t down_all;
	int down_percent;
	int percent;
	int64_t list_done;
	int64_t list_total;
	const char *english;
	const char *english_brief;
	const char *japanese;
	const char *japanese_brief;
};

static unsigned test_checks;
static unsigned test_failures;

static uint64_t fake_now_ms = 10000ULL;
static int stub_alt_held;
static uint64_t stub_wake_at = UINT64_MAX;
static char stub_wake_name[32];
static char stub_spawn_cmd[256];
static unsigned stub_spawn_calls;
static unsigned stub_cloud_opens;
static unsigned stub_cloud_slot;

static unsigned drawn_icon;
static float drawn_icon_color[4];
static unsigned drawn_icon_count;

static char drawn_cloud_state[160];
static float drawn_cloud_state_color[4];
static unsigned drawn_tiles_count;
static int32_t cur_tile_x;
static int32_t cur_tile_y;
static int32_t cur_tile_width;
static int32_t drawn_cloud_tile_x;
static int32_t drawn_cloud_tile_y;
static int32_t drawn_cloud_tile_width;
static unsigned saw_cloud_title;
static int32_t bt_tile_x = -1;
static unsigned expect_next_state_text;
/* Where the foot's second and third titles were drawn. */
static int32_t tab_news_x;
static int32_t tab_more_x;
static int32_t tab_baseline;

/* The Japanese catalog as read, and whether kl_tr answers from it. */
static char catalog_text[256 * 1024];
static const char *catalog_english[TEST_MESSAGES];
static const char *catalog_japanese[TEST_MESSAGES];
static unsigned catalog_count;
static unsigned stub_japanese;

/* The width of one byte of text, 0 for a fixed narrow text of 40 pixels. */
static int32_t stub_char_width;

/* What the fake recording mark shows (KWL_RECORDING_* bits), and where the panel drew each recording's row. */
static unsigned stub_recording;
static char drawn_band[256];
static unsigned drawn_microphones;
static unsigned drawn_dots;

/* The screen recording, played: where it is, its row, and the presses it got. */
static unsigned stub_record_phase;
static unsigned stub_record_toggles;
static int32_t record_tile_x;
static int32_t record_tile_y;
static unsigned expect_record_words;
static char record_row_text[64];

static struct {
	pthread_mutex_t lock;
	pthread_t thread;
	int running;
	int stop;
	char sock_path[256];
	char *status_json;
	size_t status_len;
	int pause_reply_error;
	unsigned saw_pause;
	unsigned saw_resume;
	unsigned client_connected;
	unsigned status_dirty;
	int ready;
} srv;

static void check(int ok, const char *what);
static uint64_t real_ms(void);
static void catalog_load(void);
static void account_work(struct ol_status_account *account, char id, const char *phase, const struct test_row *row);
static void wait_accounts(struct kwl_server *server, const struct ol_status_account *accounts, size_t count);
static void check_words(const char *english, const char *english_brief, const char *japanese, const char *japanese_brief);
static unsigned bar_icon(struct kwl_server *server);
static void test_work(struct kwl_server *server);
static void draw_panel_and_probe(struct kwl_server *server);
static void draw_and_probe(struct kwl_server *server);
static int click(struct kwl_server *server, int32_t x, int32_t y);

/*
 * Stubs for compositor/glass helpers linked by online-bar.c, online-daemons.c,
 * and status-panel.c.
 */
uint64_t kwl_milliseconds(void) { return fake_now_ms; }

void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms)
{
	(void)server;
	(void)timer;
	if (name != NULL && strcmp(name, "online-bar") == 0) {
		stub_wake_at = at_ms;
		(void)snprintf(stub_wake_name, sizeof(stub_wake_name), "%s", name);
	}
}

/* No daemon is started here: a connection cannot be lent. */
struct kwl_client *kwl_client_lend(struct kwl_server *server, int descriptor)
{
	(void)server;
	(void)close(descriptor);
	errno = EMFILE;
	return NULL;
}

/* So the start is never reached; it closes what it is given, as the real one. */
int kwl_spawn_connected(struct kwl_server *server, const char *path, const char *argument, int descriptor, kwl_spawn_fn *then, void *context)
{
	(void)server;
	(void)path;
	(void)argument;
	(void)then;
	(void)context;
	(void)close(descriptor);
	return ENOTSUP;
}

int kwl_spawn(struct kwl_server *server, const char *command, kwl_spawn_fn *then, void *context)
{
	(void)server;
	(void)then;
	(void)context;
	stub_spawn_calls++;
	if (command != NULL)
		(void)snprintf(stub_spawn_cmd, sizeof(stub_spawn_cmd), "%s", command);
	return 0;
}

const char *
kl_tr(const char *msgid)
{
	unsigned index;

	if (stub_japanese == 0U)
		return msgid;
	for (index = 0U; index < catalog_count; index++) {
		if (strcmp(catalog_english[index], msgid) == 0)
			return catalog_japanese[index];
	}

	return msgid;
}

/* English's rule, as the library has it with no catalog. */
const char *kl_trn(const char *singular, const char *plural, unsigned long count) { return count == 1UL ? singular : plural; }

int
kl_tr_format(char *out, size_t size, const char *pattern, ...)
{
	const char *args[8];
	const char *arg;
	const char *at;
	unsigned count;
	unsigned number;
	size_t used;
	va_list ap;

	count = 0U;
	va_start(ap, pattern);
	for (arg = va_arg(ap, const char *); arg != NULL && count < 8U; arg = va_arg(ap, const char *))
		args[count++] = arg;
	va_end(ap);

	used = 0U;
	for (at = pattern; *at != '\0' && used + 1U < size; at++) {
		if (at[0] == '{' && at[1] >= '1' && at[1] <= '8' && at[2] == '}') {
			number = (unsigned)(at[1] - '1');
			if (number < count) {
				(void)snprintf(out + used, size - used, "%s", args[number]);
				used = strlen(out);
				at += 2;
				continue;
			}
		}

		out[used++] = *at;
		out[used] = '\0';
	}

	out[used] = '\0';
	return 0;
}

int kwl_input_alt_held(const struct kwl_server *server) { (void)server; return stub_alt_held; }
int kwl_network_is_open(void) { return 0; }

/* The Wi-Fi page is the network's and the Sound page the volume's; neither is opened here. */
const struct kwl_status_page_ops kwl_status_wifi_page;
const struct kwl_status_page_ops kwl_status_bluetooth_page;
const struct kwl_status_page_ops kwl_status_power_page;
const struct kwl_status_page_ops kwl_status_sound_page;

/* The display's parts of the popup (status-display.c) are not part of this check: no page, no tile and no light box. */
const struct kwl_status_page_ops kwl_status_display_page;
unsigned kwl_status_display_words(struct kwl_server *s, char *label, size_t label_size, char *words, size_t words_size) { (void)s; (void)label; (void)label_size; (void)words; (void)words_size; return 0U; }
int32_t kwl_status_display_boxes(struct kwl_server *s, int32_t width, int32_t top, struct kwl_status_rect *light) { (void)s; memset(light, 0, sizeof(*light)); light->y = top; light->height = KWL_STATUS_SLIDER_HEIGHT; return width; }
void kwl_status_display_light_layout(struct kwl_status_list *list, const struct kwl_status_rect *light) { (void)list; (void)light; }
void kwl_status_display_light_draw(struct kwl_server *s, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *light) { (void)s; (void)command; (void)area; (void)light; }
void kwl_status_display_light_act(struct kwl_server *s, const struct kwl_status_item *item) { (void)s; (void)item; }
void kwl_status_display_light_slide(struct kwl_server *s, const struct kwl_status_item *item, int32_t x, unsigned final) { (void)s; (void)item; (void)x; (void)final; }
void kwl_status_display_light_wheel(struct kwl_server *s, const struct kwl_status_item *item, int32_t steps) { (void)s; (void)item; (void)steps; }
int kwl_bluetooth_is_open(void) { return 0; }
int kwl_volume_is_open(void) { return 0; }
int kwl_power_menu_is_open(void) { return 0; }
int kwl_cloud_is_open(void) { return 0; }
unsigned kwl_cloud_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_cloud_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_cloud_bar_changed(struct kwl_server *server, unsigned changed) { (void)server; (void)changed; }
void kwl_cloud_open(struct kwl_server *server, unsigned slot) { (void)server; stub_cloud_opens++; stub_cloud_slot = slot; }
int kwl_arrange_is_open(void) { return 0; }
int kwl_notify_log_is_open(void) { return 0; }
void kwl_notify_log_show(struct kwl_server *server) { (void)server; }
size_t kwl_notify_log_length(void) { return 0U; }
void kwl_network_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_bluetooth_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_volume_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_power_menu_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_arrange_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_arrange_menu_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
unsigned kwl_arrange_menu_open_output(void) { return KWL_PLANE_SLOTS; }
int kwl_notify_log_showing(void) { return 0; }
int kwl_settings_number(struct kwl_server *server, const char *name, int *number) { (void)server; (void)name; if (number != NULL) *number = 0; return -1; }
void kwl_notify_log_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
unsigned kwl_network_open_output(void) { return KWL_PLANE_SLOTS; }
unsigned kwl_bluetooth_open_output(void) { return KWL_PLANE_SLOTS; }
unsigned kwl_volume_open_output(void) { return KWL_PLANE_SLOTS; }
unsigned kwl_power_menu_open_output(void) { return KWL_PLANE_SLOTS; }
unsigned kwl_arrange_open_output(void) { return KWL_PLANE_SLOTS; }
unsigned kwl_notify_log_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_network_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 1U; *on = 1U; (void)snprintf(text, size, "Connected"); }
void kwl_network_panel_switch(struct kwl_server *server) { (void)server; }
void kwl_network_panel_open(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; }
void kwl_bluetooth_panel_state(unsigned *usable, unsigned *on, char *text, size_t size) { *usable = 1U; *on = 1U; (void)snprintf(text, size, "On"); }
void kwl_bluetooth_panel_switch(struct kwl_server *server) { (void)server; }
void kwl_bluetooth_panel_open(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; }
int kwl_bluetooth_bar_width(void) { return 20; }
unsigned kwl_recording_bar_state(void) { return stub_recording; }
int kwl_record_panel_is_open(void) { return 0; }
unsigned kwl_record_panel_open_output(void) { return KWL_PLANE_SLOTS; }
void kwl_record_panel_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
unsigned kwl_record_phase(void) { return stub_record_phase; }
void kwl_record_toggle(struct kwl_server *server, const char *why) { (void)server; (void)why; stub_record_toggles++; }
int kwl_ime_indicator_width(struct kwl_server *server) { (void)server; return 24; }
int kwl_ime_panel_label(struct kwl_server *server, char *text, size_t size) { (void)server; (void)snprintf(text, size, "EN"); return 1; }
void kwl_ime_panel_next(struct kwl_server *server) { (void)server; }
void kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound) { *value = 50U; *muted = 0U; *sound = 1; }
void kwl_volume_panel_mute(struct kwl_server *server) { (void)server; }
void kwl_volume_panel_slide(struct kwl_server *server, unsigned value, unsigned done) { (void)server; (void)value; (void)done; }
void kwl_volume_panel_open(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; }
void kwl_power_menu_open(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; }
int kwl_output_rect(struct kwl_server *server, unsigned slot, struct kwl_plane_rect *rect) { (void)server; (void)slot; rect->x = 0; rect->y = 0; rect->width = 1920U; rect->height = 1080U; return 1; }
void kwl_overlay_box_add_shadowed(struct kwl_overlay_box *box, int32_t x, int32_t y, uint32_t width, uint32_t height, int32_t drop, int32_t margin) { (void)box; (void)x; (void)y; (void)width; (void)height; (void)drop; (void)margin; }
void kwl_glass_raise(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_accent_colour(const struct kwl_server *server, int dark_ground, unsigned part, float alpha, float *out) { (void)server; (void)dark_ground; (void)part; out[0] = 0.2f; out[1] = 0.4f; out[2] = 0.9f; out[3] = alpha; }
unsigned kwl_accent_as_is(struct kwl_server *server) { (void)server; return 0U; }
void kwl_accent_done(struct kwl_server *server, unsigned previous) { (void)server; (void)previous; }
void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height) { memset(shape, 0, sizeof(*shape)); shape->quad[0] = x; shape->quad[1] = y; shape->quad[2] = width; shape->quad[3] = height; }
void glass_shape_draw(struct kwl_server *server, struct kwl_list *command, const struct glass_shape *shape) { (void)server; (void)command; (void)shape; }

void glass_draw_solid(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height, float radius, const float *color)
{
	(void)server;
	(void)command;
	(void)radius;
	(void)color;
	if ((int32_t)height == KWL_STATUS_TILE_HEIGHT) {
		drawn_tiles_count++;
		cur_tile_x = (int32_t)x;
		cur_tile_y = (int32_t)y;
		cur_tile_width = (int32_t)width;
	}
}

int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; if (stub_char_width != 0) return (int32_t)strlen(text) * stub_char_width; return 40; }
void glass_draw_text_centred(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color) { (void)server; (void)command; (void)size; (void)centre; (void)baseline; (void)text; (void)limit; (void)color; }

void glass_draw_text(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color)
{
	(void)server;
	(void)command;
	(void)limit;
	if (text == NULL)
		return;
	if (size == SIZE_TITLE) {
		if (strcmp(text, "Screen Recording") == 0) {
			record_tile_x = cur_tile_x;
			record_tile_y = cur_tile_y;
			expect_record_words = 1U;
		}
		if (strcmp(text, "Bluetooth") == 0)
			bt_tile_x = cur_tile_x;
		if (strcmp(text, "Cloud") == 0) {
			drawn_cloud_tile_x = cur_tile_x;
			drawn_cloud_tile_y = cur_tile_y;
			drawn_cloud_tile_width = cur_tile_width;
			saw_cloud_title = 1U;
			expect_next_state_text = 1U;
		} else {
			expect_next_state_text = 0U;
		}
		return;
	}
	if (size != SIZE_BAR)
		return;
	if (strstr(text, "microphone") != NULL || strstr(text, "is being recorded") != NULL)
		(void)snprintf(drawn_band, sizeof(drawn_band), "%s", text);
	if (strcmp(text, "Cloud and Notifications") == 0) {
		tab_news_x = x;
		tab_baseline = baseline;
	}
	if (strcmp(text, "More") == 0)
		tab_more_x = x;
	if (expect_record_words != 0U) {
		expect_record_words = 0U;
		(void)snprintf(record_row_text, sizeof(record_row_text), "%s", text);
	}
	if (expect_next_state_text != 0U) {
		expect_next_state_text = 0U;
		(void)snprintf(drawn_cloud_state, sizeof(drawn_cloud_state), "%s", text);
		if (color != NULL)
			memcpy(drawn_cloud_state_color, color, sizeof(drawn_cloud_state_color));
	}
}

void glass_draw_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, unsigned pixels, const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)pixels;
	if (icon == GLASS_ICON_CLOUD || icon == GLASS_ICON_CLOUD_SYNC || icon == GLASS_ICON_CLOUD_ALERT) {
		drawn_icon = icon;
		drawn_icon_count++;
		if (color != NULL)
			memcpy(drawn_icon_color, color, sizeof(drawn_icon_color));
	}
}

void kwl_plane_place(struct kwl_plane_places *places, unsigned slot, int32_t x, int32_t top)
{
	if (places == NULL || slot >= KWL_PLANE_SLOTS)
		return;
	places->placed |= 1U << slot;
	places->x[slot] = x;
	places->top[slot] = top;
}

int kwl_plane_placed(const struct kwl_plane_places *places, unsigned slot, int32_t *x, int32_t *top)
{
	if (places == NULL || slot >= KWL_PLANE_SLOTS || (places->placed & (1U << slot)) == 0U)
		return 0;
	if (x != NULL)
		*x = places->x[slot];
	if (top != NULL)
		*top = places->top[slot];
	return 1;
}

/* The rest of what the popup's pages and drawing ask for. */
static struct kwl_notify_model stub_model;
struct kwl_notify_model *kwl_notify_model(void) { return &stub_model; }
size_t kwl_notify_log(const struct kwl_notify_model *model, const struct kwl_notification **log, size_t capacity) { (void)model; (void)log; (void)capacity; return 0U; }
int32_t glass_glyph_advance(struct kwl_server *server, enum glass_size size, unsigned index) { (void)server; (void)size; (void)index; return 8; }
void glass_draw_glyph(struct kwl_server *server, struct kwl_list *command, enum glass_size size, unsigned index, int32_t x, int32_t baseline, const float *color) { (void)server; (void)command; (void)size; (void)index; (void)x; (void)baseline; (void)color; }
void glass_draw_battery(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t middle, int percent, unsigned plugged, const float *ink) { (void)server; (void)command; (void)x; (void)middle; (void)percent; (void)plugged; (void)ink; }
unsigned kwl_shell_battery_plugged(const struct kwl_server *server) { (void)server; return 0U; }
void kwl_hover_probe(struct kwl_server *server, int32_t x, int32_t y, int32_t width, int32_t height) { (void)server; (void)x; (void)y; (void)width; (void)height; }
void kwl_record_draw_dot(struct kwl_server *server, struct kwl_list *command, float centre, float middle) { (void)server; (void)command; (void)centre; (void)middle; drawn_dots++; }
void kwl_record_draw_microphone(struct kwl_server *server, struct kwl_list *command, float centre, float middle) { (void)server; (void)command; (void)centre; (void)middle; drawn_microphones++; }
void kwl_network_tile_words(char *text, size_t size) { (void)text; (void)size; }
int kwl_volume_output_name(char *text, size_t size) { (void)snprintf(text, size, "Speaker"); return 0; }
const char *kwl_power_menu_strategy_label(void) { return "Balanced"; }
void kwl_damage_rect(struct kwl_server *server, int32_t left, int32_t top, int32_t right, int32_t bottom) { (void)server; (void)left; (void)top; (void)right; (void)bottom; }
void kwl_batch_flush(struct kwl_server *server, struct kwl_list *command) { (void)server; (void)command; }
int32_t kwl_compose_pass_pixel(const struct kwl_server *server, int32_t plane) { (void)server; return plane; }
void kwl_list_set_scissor(struct kwl_list *list, uint32_t first, uint32_t count, const VkRect2D *scissors) { (void)list; (void)first; (void)count; (void)scissors; }

/* Fake cloud control server thread. */
static void
srv_set_status(const struct ol_status_account *accounts, size_t count)
{
	char *json;
	size_t len;

	json = NULL;
	len = 0U;
	if (ol_status_to_json("cloud", accounts, count, &json, &len) != 0)
		return;

	(void)pthread_mutex_lock(&srv.lock);
	free(srv.status_json);
	srv.status_json = json;
	srv.status_len = len;
	srv.status_dirty = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
}

static void *
srv_thread_fn(void *arg)
{
	struct ol_control_server *server;
	struct pollfd pfds[64];
	struct ol_control_request req;
	char *status_copy;
	size_t status_len;
	size_t nfds;
	int stop_now;
	int dirty;
	int pause_err;
	int error;

	(void)arg;
	server = NULL;
	error = ol_control_server_open(srv.sock_path, "cloud", &server);
	if (error != 0)
		return NULL;

	(void)pthread_mutex_lock(&srv.lock);
	srv.ready = 1;
	(void)pthread_mutex_unlock(&srv.lock);

	for (;;) {
		(void)pthread_mutex_lock(&srv.lock);
		stop_now = srv.stop;
		dirty = (int)srv.status_dirty;
		srv.status_dirty = 0U;
		status_len = srv.status_len;
		status_copy = NULL;
		if (srv.status_json != NULL) {
			status_copy = malloc(status_len + 1U);
			if (status_copy != NULL)
				memcpy(status_copy, srv.status_json, status_len + 1U);
		}
		(void)pthread_mutex_unlock(&srv.lock);

		if (stop_now != 0) {
			free(status_copy);
			break;
		}
		if (dirty != 0)
			ol_control_server_notify_status(server);

		nfds = ol_control_server_fill_poll(server, pfds, 64U);
		if (nfds > 1U) {
			(void)pthread_mutex_lock(&srv.lock);
			srv.client_connected = 1U;
			(void)pthread_mutex_unlock(&srv.lock);
		}
		if (nfds > 0U)
			(void)poll(pfds, (nfds_t)nfds, 20);
		else
			(void)usleep(20000U);

		(void)ol_control_server_step(server, pfds, nfds, (int64_t)real_ms(), status_copy, status_len);
		while (ol_control_server_take(server, &req) != 0) {
			if (req.op == OL_OP_PAUSE) {
				(void)pthread_mutex_lock(&srv.lock);
				srv.saw_pause++;
				pause_err = srv.pause_reply_error;
				(void)pthread_mutex_unlock(&srv.lock);
				(void)ol_control_server_reply_error(server, req.client_id, req.request, pause_err);
			} else if (req.op == OL_OP_RESUME) {
				(void)pthread_mutex_lock(&srv.lock);
				srv.saw_resume++;
				pause_err = srv.pause_reply_error;
				(void)pthread_mutex_unlock(&srv.lock);
				(void)ol_control_server_reply_error(server, req.client_id, req.request, pause_err);
			} else {
				(void)ol_control_server_reply_error(server, req.client_id, req.request, ENOTSUP);
			}
			free(req.json);
		}
		(void)ol_control_server_flush_watches(server, (int64_t)real_ms(), status_copy, status_len);
		free(status_copy);
	}

	ol_control_server_close(server);
	return NULL;
}

static void
srv_start(void)
{
	uint64_t deadline;
	int ready;

	(void)pthread_mutex_init(&srv.lock, NULL);
	srv.stop = 0;
	srv.ready = 0;
	srv.running = 1;
	(void)pthread_create(&srv.thread, NULL, srv_thread_fn, NULL);
	deadline = real_ms() + TEST_WAIT_MS;
	for (;;) {
		(void)pthread_mutex_lock(&srv.lock);
		ready = srv.ready;
		(void)pthread_mutex_unlock(&srv.lock);
		if (ready != 0 || real_ms() >= deadline)
			break;
		(void)usleep(5000U);
	}
	check(ready != 0, "fake cloud control server started");
}

static void
srv_stop(void)
{
	if (srv.running == 0)
		return;
	(void)pthread_mutex_lock(&srv.lock);
	srv.stop = 1;
	(void)pthread_mutex_unlock(&srv.lock);
	(void)pthread_join(srv.thread, NULL);
	srv.running = 0;
	(void)pthread_mutex_destroy(&srv.lock);
}

static void
wait_tick_until(struct kwl_server *server, unsigned want_icon, const char *want_text, int want_usable)
{
	static const float ink[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_list cmd;
	uint64_t deadline;
	unsigned usable;
	unsigned on;
	unsigned alert;
	char text[160];

	memset(&cmd, 0, sizeof(cmd));
	deadline = real_ms() + TEST_WAIT_MS;
	for (;;) {
		kwl_online_bar_tick(server);
		drawn_icon = 0U;
		kwl_online_bar_draw_icon(server, &cmd, 100, 0, ink);
		kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
		if ((want_icon == 0U || drawn_icon == want_icon) &&
		    (want_text == NULL || strcmp(text, want_text) == 0) &&
		    (want_usable < 0 || (int)usable == want_usable))
			return;
		if (real_ms() >= deadline) {
			printf("TIMEOUT waiting for icon=%u text=%s usable=%d; got icon=%u text=%s usable=%u\n", want_icon, want_text != NULL ? want_text : "-", want_usable, drawn_icon, text, usable);
			check(0, "bar reached the awaited state");
			return;
		}

		(void)usleep(10000U);
	}
}

/* Reads the Japanese catalog's "msg" lines, which are the words kl_tr gives in Japanese. */
static void
catalog_load(void)
{
	char *line;
	char *next;
	char *english;
	char *japanese;
	FILE *file;
	size_t got;

	file = fopen(TEST_CATALOG, "r");
	check(file != NULL, "the Japanese catalog opens");
	if (file == NULL)
		return;
	got = fread(catalog_text, 1U, sizeof(catalog_text) - 1U, file);
	(void)fclose(file);
	catalog_text[got] = '\0';

	for (line = catalog_text; line != NULL && catalog_count < TEST_MESSAGES; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		if (strncmp(line, "msg\t", 4U) != 0)
			continue;
		english = line + 4;
		japanese = strchr(english, '\t');
		if (japanese == NULL)
			continue;
		*japanese++ = '\0';
		catalog_english[catalog_count] = english;
		catalog_japanese[catalog_count] = japanese;
		catalog_count++;
	}
}

/* Makes one account of a phase with a row's work; id is the letter its identifier repeats. */
static void
account_work(struct ol_status_account *account, char id, const char *phase, const struct test_row *row)
{
	memset(account, 0, sizeof(*account));
	memset(account->id, id, 32U);
	(void)snprintf(account->phase, sizeof(account->phase), "%s", phase);
	account->total = -1;
	account->last = 100;
	ol_work_clear(&account->work);
	if (row == NULL)
		return;

	account->work.up_files = row->up_files;
	account->work.up_all = row->up_all;
	account->work.up_percent = row->up_percent;
	account->work.down_files = row->down_files;
	account->work.down_all = row->down_all;
	account->work.down_percent = row->down_percent;
	account->work.percent = row->percent;
	if (row->list_done != 0) {
		account->work.listing = 1;
		account->work.list_done = row->list_done;
		account->work.list_total = row->list_total;
	}
}

/* Publishes the accounts and ticks the bar until it has taken them. */
static void
wait_accounts(struct kwl_server *server, const struct ol_status_account *accounts, size_t count)
{
	struct kl_backend_online_account_info infos[4];
	struct kl_backend_online_status_watch *watch;
	uint64_t deadline;
	size_t got;
	size_t index;
	int same;

	srv_set_status(accounts, count);
	deadline = real_ms() + TEST_WAIT_MS;
	for (;;) {
		kwl_online_bar_tick(server);
		watch = kwl_online_bar_watch();
		got = kl_backend_online_status_accounts(watch, infos, 4U);
		same = got == count;
		for (index = 0U; same != 0 && index < count; index++) {
			if (strcmp(infos[index].id, accounts[index].id) != 0 ||
			    strcmp(infos[index].phase, accounts[index].phase) != 0 ||
			    strcmp(infos[index].error, accounts[index].error) != 0 ||
			    infos[index].last != accounts[index].last ||
			    infos[index].work.up_files != accounts[index].work.up_files ||
			    infos[index].work.up_all != accounts[index].work.up_all ||
			    infos[index].work.up_percent != accounts[index].work.up_percent ||
			    infos[index].work.down_all != accounts[index].work.down_all ||
			    infos[index].work.down_percent != accounts[index].work.down_percent ||
			    infos[index].work.percent != accounts[index].work.percent ||
			    infos[index].work.list_done != accounts[index].work.list_done ||
			    infos[index].work.list_total != accounts[index].work.list_total)
				same = 0;
		}

		if (same != 0)
			return;
		if (real_ms() >= deadline) {
			check(0, "the bar takes the accounts");
			return;
		}

		(void)usleep(10000U);
	}
}

/* Checks the row's words and shorter words, in English and in Japanese. */
static void
check_words(const char *english, const char *english_brief, const char *japanese, const char *japanese_brief)
{
	char text[160];
	char brief[160];
	unsigned usable;
	unsigned on;
	unsigned alert;

	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	kwl_online_bar_panel_brief(brief, sizeof(brief));
	if (strcmp(text, english) != 0 || strcmp(brief, english_brief) != 0)
		fprintf(stderr, "got \"%s\" / \"%s\", want \"%s\" / \"%s\"\n", text, brief, english, english_brief);
	check(strcmp(text, english) == 0, "the row's words");
	check(strcmp(brief, english_brief) == 0, "the row's shorter words");

	stub_japanese = 1U;
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	kwl_online_bar_panel_brief(brief, sizeof(brief));
	stub_japanese = 0U;
	if (strcmp(text, japanese) != 0 || strcmp(brief, japanese_brief) != 0)
		fprintf(stderr, "got \"%s\" / \"%s\", want \"%s\" / \"%s\"\n", text, brief, japanese, japanese_brief);
	check(strcmp(text, japanese) == 0, "the row's words in Japanese");
	check(strcmp(brief, japanese_brief) == 0, "the row's shorter words in Japanese");
}

/* Gives the icon the bar draws now. */
static unsigned
bar_icon(struct kwl_server *server)
{
	static const float ink[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_list cmd;

	memset(&cmd, 0, sizeof(cmd));
	drawn_icon = 0U;
	kwl_online_bar_draw_icon(server, &cmd, 120, 0, ink);
	return drawn_icon;
}

/*
 * The row and the icon while work goes on: nothing changes in the first 2
 * seconds, every kind of work has its words, the end keeps them for 1 second,
 * and the frame is drawn again only when what is shown changes.
 */
static void
test_work(struct kwl_server *server)
{
	static const struct test_row sending = {
		"idle", 3, 12, 45, 0, 0, -1, 45, 0, -1,
		"Uploading 3 of 12 (45%)", "Uploading 45%",
		"アップロード中 3 / 12 件（45%）", "アップロード中 45%" };
	static const struct test_row rows[] = {
		{ "idle", 3, 12, -1, 0, 0, -1, -1, 0, -1,
		  "Uploading 3 of 12", "Uploading", "アップロード中 3 / 12 件", "アップロード中" },
		{ "idle", 0, 0, -1, 2, 8, 30, 30, 0, -1,
		  "Downloading 2 of 8 (30%)", "Downloading 30%", "ダウンロード中 2 / 8 件（30%）", "ダウンロード中 30%" },
		{ "idle", 0, 0, -1, 2, 8, -1, -1, 0, -1,
		  "Downloading 2 of 8", "Downloading", "ダウンロード中 2 / 8 件", "ダウンロード中" },
		{ "idle", 3, 12, 45, 2, 8, 30, 38, 0, -1,
		  "Syncing 5 of 20 (38%)", "Syncing 38%", "同期中 5 / 20 件（38%）", "同期中 38%" },
		{ "idle", 3, 12, -1, 2, 8, -1, -1, 0, -1,
		  "Syncing 5 of 20", "Syncing...", "同期中 5 / 20 件", "同期しています" },
		{ "syncing", 0, 0, -1, 0, 0, -1, -1, 0, -1,
		  "Syncing...", "", "同期しています", "" },
		{ "syncing", 0, 0, -1, 0, 0, -1, -1, 120500, -1,
		  "Listing 120,500 items", "Listing items", "一覧を取得中 120,500 件", "一覧を取得中" },
		{ "syncing", 0, 0, -1, 0, 0, -1, -1, 120500, 249300,
		  "Listing items (48%)", "Listing items", "一覧を取得中 48%", "一覧を取得中" },
		{ "syncing", 3, 12, 45, 0, 0, -1, 45, 1234567, -1,
		  "Listing 1,234,567 items", "Listing items", "一覧を取得中 1,234,567 件", "一覧を取得中" },
		{ "syncing", 0, 0, -1, 0, 0, -1, -1, 500, -1,
		  "Listing 500 items", "Listing items", "一覧を取得中 500 件", "一覧を取得中" }
	};
	struct ol_status_account accounts[2];
	struct test_row second;
	unsigned index;

	/* A check of 60 ms changes neither the words nor the frame. */
	account_work(&accounts[0], '1', "idle", NULL);
	wait_accounts(server, accounts, 1U);
	server->dirty = 0;
	account_work(&accounts[0], '1', "syncing", NULL);
	accounts[0].total = 10;
	accounts[0].done = 6;
	wait_accounts(server, accounts, 1U);
	check_words("Up to date", "", "同期済み", "");
	check(bar_icon(server) == GLASS_ICON_CLOUD, "a check just started draws a plain cloud");
	fake_now_ms += 60ULL;
	account_work(&accounts[0], '1', "idle", NULL);
	wait_accounts(server, accounts, 1U);
	fake_now_ms += 2000ULL;
	kwl_online_bar_tick(server);
	check_words("Up to date", "", "同期済み", "");
	check(server->dirty == 0, "a 60 ms check draws no frame again");

	/* Nor does a STATUS that says the same words. */
	accounts[0].last = 200;
	wait_accounts(server, accounts, 1U);
	check(server->dirty == 0, "only the time of the last round draws no frame again");

	/* Sending shows from 2 seconds on. */
	account_work(&accounts[0], '1', sending.phase, &sending);
	wait_accounts(server, accounts, 1U);
	check_words("Up to date", "", "同期済み", "");
	check(stub_wake_at == fake_now_ms + 2000ULL, "a wake is set for the 2 seconds");
	fake_now_ms += 1900ULL;
	kwl_online_bar_tick(server);
	check_words("Up to date", "", "同期済み", "");
	check(bar_icon(server) == GLASS_ICON_CLOUD, "1.9 s is still a plain cloud");
	server->dirty = 0;
	fake_now_ms += 100ULL;
	kwl_online_bar_tick(server);
	check_words(sending.english, sending.english_brief, sending.japanese, sending.japanese_brief);
	check(bar_icon(server) == GLASS_ICON_CLOUD_SYNC, "2 s shows the syncing cloud");
	check(server->dirty != 0, "the new words draw the frame");
	check(kwl_online_bar_shown_busy() == 1U, "the sync is shown");

	/* The panel draws the long words, and the short ones on a row too narrow for them. */
	draw_panel_and_probe(server);
	check(strcmp(drawn_cloud_state, "Uploading 3 of 12 (45%)") == 0, "the panel draws the long words");
	kwl_status_panel_dismiss(server, "test");
	stub_char_width = 15;
	draw_panel_and_probe(server);
	check(strcmp(drawn_cloud_state, "Uploading 45%") == 0, "a narrow row draws the short words");
	kwl_status_panel_dismiss(server, "test");
	stub_char_width = 0;

	server->dirty = 0;
	accounts[0].last = 300;
	wait_accounts(server, accounts, 1U);
	check(server->dirty == 0, "the same work draws no frame again");

	/* Each kind of work, once it is shown. */
	for (index = 0U; index < sizeof(rows) / sizeof(rows[0]); index++) {
		account_work(&accounts[0], '1', rows[index].phase, &rows[index]);
		wait_accounts(server, accounts, 1U);
		check_words(rows[index].english, rows[index].english_brief, rows[index].japanese, rows[index].japanese_brief);
		check(bar_icon(server) == GLASS_ICON_CLOUD_SYNC, "work shows the syncing cloud");
	}

	/* Two accounts sending add their counts and say no percent. */
	second = sending;
	second.up_files = 1;
	second.up_all = 4;
	second.up_percent = 20;
	account_work(&accounts[0], '1', "idle", &sending);
	account_work(&accounts[1], '2', "idle", &second);
	wait_accounts(server, accounts, 2U);
	check_words("Uploading 4 of 16", "Uploading", "アップロード中 4 / 16 件", "アップロード中");

	/* The end keeps the last words and the syncing cloud for 1 second. */
	account_work(&accounts[0], '1', "idle", &sending);
	wait_accounts(server, accounts, 1U);
	account_work(&accounts[0], '1', "idle", NULL);
	wait_accounts(server, accounts, 1U);
	fake_now_ms += 900ULL;
	kwl_online_bar_tick(server);
	check_words(sending.english, sending.english_brief, sending.japanese, sending.japanese_brief);
	check(bar_icon(server) == GLASS_ICON_CLOUD_SYNC, "0.9 s after the end keeps the syncing cloud");
	fake_now_ms += 100ULL;
	kwl_online_bar_tick(server);
	check_words("Up to date", "", "同期済み", "");
	check(bar_icon(server) == GLASS_ICON_CLOUD, "1 s after the end is a plain cloud");
	check(kwl_online_bar_shown_busy() == 0U, "the sync is no longer shown");

	/* No answer of the service, and a new account, are said at once. */
	account_work(&accounts[0], '1', "waiting", NULL);
	(void)snprintf(accounts[0].error, sizeof(accounts[0].error), "service");
	wait_accounts(server, accounts, 1U);
	check_words("Trying again", "", "再試行しています", "");
	check(bar_icon(server) == GLASS_ICON_CLOUD, "trying again is a plain cloud");
	account_work(&accounts[0], '1', "waiting", NULL);
	accounts[0].last = 0;
	wait_accounts(server, accounts, 1U);
	check_words("Getting ready", "", "準備しています", "");
	account_work(&accounts[0], '1', "idle", NULL);
	wait_accounts(server, accounts, 1U);
	check_words("Up to date", "", "同期済み", "");
}

static void
draw_and_probe(struct kwl_server *server)
{
	struct kwl_list cmd;

	memset(&cmd, 0, sizeof(cmd));
	drawn_tiles_count = 0U;
	cur_tile_x = 0;
	cur_tile_y = 0;
	drawn_cloud_tile_x = 0;
	drawn_cloud_tile_y = 0;
	drawn_cloud_tile_width = 0;
	saw_cloud_title = 0U;
	bt_tile_x = -1;
	drawn_cloud_state[0] = '\0';
	memset(drawn_cloud_state_color, 0, sizeof(drawn_cloud_state_color));
	drawn_band[0] = '\0';
	drawn_microphones = 0U;
	drawn_dots = 0U;
	record_row_text[0] = '\0';
	expect_record_words = 0U;
	expect_next_state_text = 0U;
	kwl_status_panel_draw(server, &cmd);
}

static void
draw_panel_and_probe(struct kwl_server *server)
{
	kwl_status_panel_place(server, KWL_PLANE_ANCHOR, 1400, 0, 200, 1800);
	kwl_status_panel_open(server, KWL_PLANE_ANCHOR);
	draw_and_probe(server);
}

/* A left press and release at a point; the press's answer. */
static int
click(struct kwl_server *server, int32_t x, int32_t y)
{
	int taken;

	server->pointer_x = x;
	server->pointer_y = y;
	taken = kwl_status_panel_button(server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_status_panel_button(server, KWL_BUTTON_LEFT, 0U);
	return taken;
}

int
main(int argc, char **argv)
{
	static const float ink[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_server server;
	struct kwl_list cmd;
	static struct kwl_compose stub_compose;
	struct kl_backend_online_account acct[2];
	struct ol_status_account status_acc;
	char prog_path[256];
	char held_path[256];
	unsigned usable;
	unsigned on;
	unsigned alert;
	char text[160];
	unsigned connected;
	unsigned saw_p;
	unsigned saw_r;
	FILE *fp;

	if (argc < 2)
		return 2;

	(void)signal(SIGPIPE, SIG_IGN);
	catalog_load();
	memset(&server, 0, sizeof(server));
	memset(&cmd, 0, sizeof(cmd));
	server.power.percent = 80;
	stub_compose.scissor_now.extent.width = 1920U;
	stub_compose.scissor_now.extent.height = 1080U;
	server.compose = &stub_compose;
	server.view_output = KWL_PLANE_ANCHOR;
	server.pointer_output = KWL_PLANE_ANCHOR;

	(void)snprintf(srv.sock_path, sizeof(srv.sock_path), "%s/h/.local/share/keiland/cloud/control.sock", argv[1]);
	(void)unlink(srv.sock_path);
	(void)snprintf(held_path, sizeof(held_path), "%s/h/.local/share/keiland/cloud/held", argv[1]);
	(void)unlink(held_path);
	(void)snprintf(prog_path, sizeof(prog_path), "%s/cloudsync.sh", argv[1]);
	(void)unlink(prog_path);

	srv_start();

	/* 1. Missing cloudsync executable: hidden, two tiles on the controls, and no watcher connection. */
	kwl_online_bar_set_program(prog_path);
	memset(acct, 0, sizeof(acct));
	acct[0].uses = KL_ONLINE_USE_STORAGE;
	kwl_online_daemons_accounts(&server, acct, 1U);
	kwl_online_bar_tick(&server);
	check(kwl_online_bar_width(&server) == 0, "missing cloudsync hides icon");
	(void)usleep(60000U);
	(void)pthread_mutex_lock(&srv.lock);
	connected = srv.client_connected;
	(void)pthread_mutex_unlock(&srv.lock);
	check(connected == 0U, "missing cloudsync opens no status watcher");
	draw_panel_and_probe(&server);
	check(drawn_tiles_count == 2U, "missing cloudsync popup has the network's and Bluetooth's tiles");
	check(saw_cloud_title == 0U, "missing cloudsync popup omits the cloud");
	kwl_status_panel_dismiss(&server, "test");

	/* 2. Create executable cloudsync, test held-only / mail-only / locked / greeter. */
	fp = fopen(prog_path, "w");
	check(fp != NULL, "created fake cloudsync");
	if (fp != NULL) {
		fputs("#!/bin/sh\nexit 0\n", fp);
		fclose(fp);
		(void)chmod(prog_path, 0755);
	}
	fp = fopen(held_path, "w");
	if (fp != NULL)
		fclose(fp);

	acct[0].uses = KL_ONLINE_USE_MAIL;
	acct[0].sign_in = 1;
	kwl_online_daemons_accounts(&server, acct, 1U);
	kwl_online_bar_tick(&server);
	check(kwl_online_bar_width(&server) == 0, "mail-only + held hides cloud icon");

	kwl_online_daemons_accounts(&server, NULL, 0U);
	kwl_online_bar_tick(&server);
	check(kwl_online_bar_width(&server) == 0, "unreadable account list hides cloud icon");

	acct[0].uses = KL_ONLINE_USE_STORAGE;
	acct[0].sign_in = 0;
	acct[1].uses = KL_ONLINE_USE_MAIL;
	acct[1].sign_in = 1;
	kwl_online_daemons_accounts(&server, acct, 2U);
	check(kwl_online_bar_width(&server) == 1, "storage + cloudsync shows cloud icon");

	server.locked = 1U;
	check(kwl_online_bar_width(&server) == 0, "locked session hides cloud icon");
	server.locked = 0U;
	server.greeter = 1U;
	check(kwl_online_bar_width(&server) == 0, "greeter hides cloud icon");
	server.greeter = 0U;

	/* 3. Daemon not running (server closed temporarily): "Sync is not running" + pale icon. */
	srv_stop();
	(void)unlink(srv.sock_path);
	kwl_online_bar_tick(&server);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(usable == 0U, "stopped daemon switch unusable");
	check(alert == 0U, "stopped daemon not red alert");
	check(strcmp(text, "Sync is not running") == 0, "stopped daemon text");
	drawn_icon = 0U;
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD, "stopped daemon draws cloud icon");
	check(drawn_icon_color[3] < 0.5f, "stopped daemon icon is pale");

	/* 4. A press on the cloud icon, on the status pill, opens the status popup (the cloud's tile after Bluetooth's), not the cloud popup. */
	server.pointer_output = KWL_PLANE_ANCHOR;
	server.pointer_x = 125;
	server.pointer_y = 10;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 100, 0, 200, 300);
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "left click on the cloud icon handled");
	check(kwl_status_panel_is_open() == 1 && stub_cloud_opens == 0U, "left click on the cloud icon opens the panel only");
	kwl_status_panel_dismiss(&server, "test");
	kwl_status_panel_open(&server, KWL_PLANE_ANCHOR);
	draw_and_probe(&server);
	check(drawn_tiles_count == 3U, "status popup draws three tiles");
	check(saw_cloud_title == 1U, "status popup draws the cloud");
	check(bt_tile_x >= 0 && drawn_cloud_tile_x > bt_tile_x, "the cloud sits after Bluetooth");
	check(strcmp(drawn_cloud_state, "Sync is not running") == 0, "popup renders stopped text");
	kwl_status_panel_dismiss(&server, "test");

	/* 5. Start server: Up to date, then busy hysteresis (2s start / 1s linger). */
	memset(&status_acc, 0, sizeof(status_acc));
	(void)snprintf(status_acc.id, sizeof(status_acc.id), "a1");
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "idle");
	status_acc.total = -1;
	srv_set_status(&status_acc, 1U);
	srv_start();
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Up to date", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(usable == 1U && on == 1U && alert == 0U, "up-to-date usable/on/no-alert");
	check(strcmp(text, "Up to date") == 0, "up-to-date text");
	check(drawn_icon == GLASS_ICON_CLOUD && drawn_icon_color[3] > 0.9f, "up-to-date solid cloud");

	/* The words of the work, the 2 s start and the 1 s end, and the redraws. */
	test_work(&server);

	/* 6. Offline, attention (sign_in, full, denied), and blocked priorities. */
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "offline");
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Offline", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(alert == 0U && drawn_icon_color[3] < 0.5f, "offline draws pale cloud without red alert");

	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "sign_in");
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD_ALERT, "Sign in again", 1);
	draw_panel_and_probe(&server);
	check(strcmp(drawn_cloud_state, "Sign in again") == 0, "sign_in text in popup");
	check(drawn_icon == GLASS_ICON_CLOUD_ALERT, "sign_in shows the alert cloud on its tile");
	check(click(&server, tab_news_x + 2, tab_baseline - 8) == 1, "the news title is pressed");
	{
		struct kwl_list news;

		memset(&news, 0, sizeof(news));
		drawn_cloud_state[0] = '\0';
		expect_next_state_text = 0U;
		kwl_status_panel_draw(&server, &news);
	}
	check(strcmp(drawn_cloud_state, "Sign in again") == 0, "sign_in text on the news page");
	check(drawn_cloud_state_color[0] > 0.6f && drawn_cloud_state_color[1] < 0.2f, "sign_in draws red warning color");
	kwl_status_panel_dismiss(&server, "test");

	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "full");
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD_ALERT, "The cloud storage is full", 1);

	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "denied");
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD_ALERT, "Needs your attention", 1);

	status_acc.blocked = 3U;
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD_ALERT, "3 items could not be synced", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(alert == 1U, "blocked triggers red alert");

	/* 7. Switch PAUSE/RESUME + daemon restart keeps OFF + error rollback. */
	draw_panel_and_probe(&server);
	check(click(&server, drawn_cloud_tile_x + 20, drawn_cloud_tile_y + 60) == 1, "click the cloud's tile toggles off");
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(on == 0U && strcmp(text, "Off") == 0 && alert == 0U, "optimistic OFF state");
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD && drawn_icon_color[3] < 0.5f, "OFF draws pale cloud over alert");

	/* Wait for PAUSE request delivery and simulate daemon reporting paused + pending. */
	(void)usleep(100000U);
	(void)pthread_mutex_lock(&srv.lock);
	saw_p = srv.saw_pause;
	(void)pthread_mutex_unlock(&srv.lock);
	check(saw_p == 1U, "server received PAUSE");
	status_acc.blocked = 0U;
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "paused");
	status_acc.paused = 1;
	status_acc.pending = 2U;
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Off - 2 changes waiting", 1);

	/* Daemon restarts and reloads persisted paused=1. */
	srv_stop();
	(void)unlink(srv.sock_path);
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Sync is not running", 0);
	srv_start();
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Off - 2 changes waiting", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(on == 0U, "paused OFF persists across daemon restart");

	/* The tile's corner opens the cloud popup and closes the status popup. */
	stub_spawn_calls = 0U;
	stub_spawn_cmd[0] = '\0';
	stub_cloud_opens = 0U;
	draw_and_probe(&server);
	check(click(&server, drawn_cloud_tile_x + drawn_cloud_tile_width - 20, drawn_cloud_tile_y + 20) == 1, "click the tile's corner");
	check(kwl_status_panel_is_open() == 0, "the corner closed the popup");
	check(stub_cloud_opens == 1U && stub_cloud_slot == KWL_PLANE_ANCHOR && stub_spawn_calls == 0U, "opened the cloud popup");

	/* RESUME fails with EACCES -> switch rolls back to OFF. */
	(void)pthread_mutex_lock(&srv.lock);
	srv.pause_reply_error = EACCES;
	(void)pthread_mutex_unlock(&srv.lock);
	draw_panel_and_probe(&server);
	check(click(&server, drawn_cloud_tile_x + 20, drawn_cloud_tile_y + 60) == 1, "click the tile tries ON");
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(on == 1U, "optimistically switches ON before reply");
	{
		uint64_t deadline = real_ms() + TEST_WAIT_MS;
		for (;;) {
			kwl_online_bar_tick(&server);
			kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
			if (on == 0U || real_ms() >= deadline)
				break;
			(void)usleep(10000U);
		}
	}
	(void)pthread_mutex_lock(&srv.lock);
	saw_r = srv.saw_resume;
	(void)pthread_mutex_unlock(&srv.lock);
	check(saw_r == 1U, "server received RESUME");
	check(on == 0U, "failed RESUME rolled switch back to OFF");
	kwl_status_panel_dismiss(&server, "test");

	/* 8. Recording: one band at the top, which a press does nothing on; both are said in one line. */
	stub_recording = KWL_RECORDING_MICROPHONE | KWL_RECORDING_SOUND;
	draw_panel_and_probe(&server);
	check(strcmp(drawn_band, "The microphone is in use \xc2\xb7 The sound of this device is being recorded") == 0, "both recordings in one line");
	check(drawn_microphones == 1U && drawn_dots == 0U, "with the microphone's picture");
	stub_spawn_calls = 0U;
	stub_cloud_opens = 0U;
	/* The band is inside the popup's padding: x 1200 + 16, y 50 + 16. */
	check(click(&server, 1300, 75) == 1, "a press on the band is the popup's");
	check(kwl_status_panel_is_open() == 1, "a press on the band keeps the popup");
	check(stub_spawn_calls == 0U && stub_cloud_opens == 0U, "a press on the band does nothing");
	kwl_status_panel_dismiss(&server, "test");

	/* The sound alone, with the red dot. */
	stub_recording = KWL_RECORDING_SOUND;
	draw_panel_and_probe(&server);
	check(strcmp(drawn_band, "The sound of this device is being recorded") == 0 && drawn_dots == 1U && drawn_microphones == 0U, "the sound alone has its line and dot");
	kwl_status_panel_dismiss(&server, "test");
	stub_recording = 0U;

	/* 9. The screen recording's tile (the third page): it starts or stops through the recording, but not while a file is saved. */
	{
		static const struct {
			unsigned phase;
			const char *text;
			unsigned toggles;
		} cases[] = {
			{ KWL_RECORD_IDLE, "Press to start", 1U },
			{ KWL_RECORD_COUNTING, "Press to stop", 1U },
			{ KWL_RECORD_RUNNING, "Press to stop", 1U },
			{ KWL_RECORD_SAVING, "Saving the recording\xe2\x80\xa6", 0U },
		};
		unsigned index;

		for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
			stub_record_phase = cases[index].phase;
			stub_record_toggles = 0U;
			draw_panel_and_probe(&server);
			check(click(&server, tab_more_x + 2, tab_baseline - 8) == 1, "the third title is pressed");
			draw_and_probe(&server);
			check(strcmp(record_row_text, cases[index].text) == 0, "the recording's tile says what a press does");
			check(click(&server, record_tile_x + 20, record_tile_y + 60) == 1, "the press is the popup's");
			check(stub_record_toggles == cases[index].toggles, "the recording is asked only when it can act");
			check(kwl_status_panel_is_open() == (cases[index].toggles == 0U), "the panel closes when it acts");
			kwl_status_panel_dismiss(&server, "test");
		}
		stub_record_phase = KWL_RECORD_IDLE;
	}

	kwl_online_bar_close();
	kwl_online_daemons_close(&server);
	srv_stop();
	free(srv.status_json);
	(void)unlink(srv.sock_path);
	(void)unlink(held_path);
	(void)unlink(prog_path);

	printf("online-bar: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

static void
check(int ok, const char *what)
{
	test_checks++;
	if (ok != 0)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s\n", what);
}

static uint64_t
real_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}
