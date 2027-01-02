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
 * 2s/1s busy hysteresis, red alert ink, PAUSE/RESUME + error rollback,
 * daemon restart persistence, and opening Cloud Settings; and the panel's rows
 * of the running recordings (status-panel.c), from a fake state of the mark.
 *
 * Built and run by tests/wayland-online-bar-host-test.sh.
 */

#include "kwl.h"
#include "record.h"
#include "glass.h"
#include "icons.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/libonline/control.h"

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
static unsigned drawn_rows_count;
static int32_t cur_row_x;
static int32_t cur_row_y;
static int32_t drawn_cloud_row_x;
static int32_t drawn_cloud_row_y;
static int32_t drawn_cloud_switch_x;
static int32_t drawn_cloud_switch_y;
static unsigned saw_cloud_title;
static int last_bt_y = -1;
static int last_cloud_y = -1;
static unsigned expect_next_state_text;

/* What the fake recording mark shows (KWL_RECORDING_* bits), and where the panel drew each recording's row. */
static unsigned stub_recording;
static int32_t mic_row_x;
static int32_t mic_row_y;
static int32_t recorded_row_y;

/* The screen recording, played: where it is, its row, and the presses it got. */
static unsigned stub_record_phase;
static unsigned stub_record_toggles;
static int32_t record_row_x;
static int32_t record_row_y;
static const char *record_row_text;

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

const char *kl_tr(const char *msgid) { return msgid; }

/* English's rule, as the library has it with no catalog. */
const char *kl_trn(const char *singular, const char *plural, unsigned long count) { return count == 1UL ? singular : plural; }

size_t kl_tr_format(char *out, size_t size, const char *pattern, ...)
{
	va_list ap;
	const char *arg1;
	const char *p;
	size_t n;

	va_start(ap, pattern);
	arg1 = va_arg(ap, const char *);
	va_end(ap);

	if (out == NULL || size == 0U || pattern == NULL)
		return 0U;

	p = strstr(pattern, "{1}");
	if (p == NULL || arg1 == NULL) {
		(void)snprintf(out, size, "%s", pattern);
		return strlen(out);
	}

	n = (size_t)(p - pattern);
	if (n >= size)
		n = size - 1U;
	memcpy(out, pattern, n);
	out[n] = '\0';
	(void)snprintf(out + n, size - n, "%s%s", arg1, p + 3);
	return strlen(out);
}

int kwl_input_alt_held(const struct kwl_server *server) { (void)server; return stub_alt_held; }
int kwl_network_is_open(void) { return 0; }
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
	if ((int32_t)width == 328 &&
	    ((int32_t)height == 56 || (int32_t)height == 96 || (int32_t)height == 44)) {
		drawn_rows_count++;
		cur_row_x = (int32_t)x;
		cur_row_y = (int32_t)y;
	} else if ((int32_t)width == 52 && (int32_t)height == 32) {
		if (saw_cloud_title != 0U && drawn_cloud_switch_y == 0) {
			drawn_cloud_switch_x = (int32_t)x;
			drawn_cloud_switch_y = (int32_t)y;
		}
	}
}

int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; (void)text; return 40; }
void glass_draw_text_centred(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color) { (void)server; (void)command; (void)size; (void)centre; (void)baseline; (void)text; (void)limit; (void)color; }

void glass_draw_text(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)limit;
	if (text == NULL)
		return;
	if (size == SIZE_TITLE) {
		if (strcmp(text, "The microphone is in use") == 0) {
			mic_row_x = cur_row_x;
			mic_row_y = cur_row_y;
		}
		if (strcmp(text, "The sound of this device is being recorded") == 0)
			recorded_row_y = cur_row_y;
		if (strcmp(text, "Screen Recording") == 0 || strcmp(text, "Stop Recording") == 0 ||
		    strcmp(text, "Saving the recording\xe2\x80\xa6") == 0) {
			record_row_x = cur_row_x;
			record_row_y = cur_row_y;
			record_row_text = text;
		}
		if (strcmp(text, "Bluetooth") == 0)
			last_bt_y = baseline;
		if (strcmp(text, "Cloud Storage") == 0) {
			last_cloud_y = baseline;
			drawn_cloud_row_x = cur_row_x;
			drawn_cloud_row_y = cur_row_y;
			saw_cloud_title = 1U;
			expect_next_state_text = 1U;
		} else {
			expect_next_state_text = 0U;
		}
	} else if (size == SIZE_BAR && expect_next_state_text != 0U) {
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

static void
draw_panel_and_probe(struct kwl_server *server)
{
	struct kwl_list cmd;

	memset(&cmd, 0, sizeof(cmd));
	drawn_rows_count = 0U;
	cur_row_x = 0;
	cur_row_y = 0;
	drawn_cloud_row_x = 0;
	drawn_cloud_row_y = 0;
	drawn_cloud_switch_x = 0;
	drawn_cloud_switch_y = 0;
	saw_cloud_title = 0U;
	last_bt_y = -1;
	last_cloud_y = -1;
	drawn_cloud_state[0] = '\0';
	memset(drawn_cloud_state_color, 0, sizeof(drawn_cloud_state_color));
	kwl_status_panel_place(server, KWL_PLANE_ANCHOR, 1400, 0, 200, 1800);
	kwl_status_panel_open(server, KWL_PLANE_ANCHOR);
	kwl_status_panel_draw(server, &cmd);
}

int
main(int argc, char **argv)
{
	static const float ink[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_server server;
	struct kwl_list cmd;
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
	memset(&server, 0, sizeof(server));
	memset(&cmd, 0, sizeof(cmd));
	server.power.percent = 80;
	server.view_output = KWL_PLANE_ANCHOR;
	server.pointer_output = KWL_PLANE_ANCHOR;

	(void)snprintf(srv.sock_path, sizeof(srv.sock_path), "%s/h/.local/share/keiland/cloud/control.sock", argv[1]);
	(void)unlink(srv.sock_path);
	(void)snprintf(held_path, sizeof(held_path), "%s/h/.local/share/keiland/cloud/held", argv[1]);
	(void)unlink(held_path);
	(void)snprintf(prog_path, sizeof(prog_path), "%s/cloudsync.sh", argv[1]);
	(void)unlink(prog_path);

	srv_start();

	/* 1. Missing cloudsync executable: hidden, 6 panel rows, and no watcher connection. */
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
	check(drawn_rows_count == 8U, "missing cloudsync panel has 8 rows");
	check(saw_cloud_title == 0U, "missing cloudsync panel omits Cloud Storage");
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

	/* 4. A press on the cloud icon, on the status pill, opens the status panel (Cloud Storage after Bluetooth), not the cloud popup. */
	server.pointer_output = KWL_PLANE_ANCHOR;
	server.pointer_x = 125;
	server.pointer_y = 10;
	kwl_status_panel_place(&server, KWL_PLANE_ANCHOR, 100, 0, 200, 300);
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "left click on the cloud icon handled");
	check(kwl_status_panel_is_open() == 1 && stub_cloud_opens == 0U, "left click on the cloud icon opens the panel only");
	kwl_status_panel_dismiss(&server, "test");
	drawn_rows_count = 0U;
	cur_row_x = 0;
	cur_row_y = 0;
	drawn_cloud_row_x = 0;
	drawn_cloud_row_y = 0;
	drawn_cloud_switch_x = 0;
	drawn_cloud_switch_y = 0;
	saw_cloud_title = 0U;
	last_bt_y = -1;
	last_cloud_y = -1;
	kwl_status_panel_open(&server, KWL_PLANE_ANCHOR);
	kwl_status_panel_draw(&server, &cmd);
	check(drawn_rows_count == 9U, "status panel draws 9 rows");
	check(saw_cloud_title == 1U, "status panel draws Cloud Storage");
	check(last_bt_y >= 0 && last_cloud_y > last_bt_y, "Cloud Storage sits after Bluetooth");
	check(strcmp(drawn_cloud_state, "Sync is not running") == 0, "panel renders stopped text");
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

	/* Quick sync < 2s never shows arrows. */
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "syncing");
	status_acc.total = 10;
	status_acc.done = 6;
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, 0U, "Syncing 4 items", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(strcmp(text, "Syncing 4 items") == 0, "syncing N items text");
	fake_now_ms += 1500ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD, "under 2s still plain cloud");
	check(stub_wake_at == fake_now_ms + 500ULL, "wake armed for remaining busy delay");
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "idle");
	status_acc.total = -1;
	status_acc.done = 0;
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD, "Up to date", 1);
	fake_now_ms += 1000ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD, "short sync never showed arrows");

	/* Sustained sync >= 2s shows arrows; persists 1s after idle. */
	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "syncing");
	status_acc.total = -1;
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, 0U, "Syncing...", 1);
	kwl_online_bar_panel_state(&usable, &on, &alert, text, sizeof(text));
	check(strcmp(text, "Syncing...") == 0, "syncing without item count");
	fake_now_ms += 1999ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD, "1999ms still plain cloud");
	fake_now_ms += 1ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD_SYNC, "2000ms switches to sync arrows");

	(void)snprintf(status_acc.phase, sizeof(status_acc.phase), "idle");
	srv_set_status(&status_acc, 1U);
	wait_tick_until(&server, GLASS_ICON_CLOUD_SYNC, "Up to date", 1);
	fake_now_ms += 999ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD_SYNC, "999ms linger keeps arrows");
	fake_now_ms += 1ULL;
	kwl_online_bar_tick(&server);
	kwl_online_bar_draw_icon(&server, &cmd, 120, 0, ink);
	check(drawn_icon == GLASS_ICON_CLOUD, "1000ms linger returns to cloud");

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
	check(strcmp(drawn_cloud_state, "Sign in again") == 0, "sign_in text in panel");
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
	server.pointer_x = drawn_cloud_switch_x + 10;
	server.pointer_y = drawn_cloud_switch_y + 10;
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "click switch toggles off");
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

	/* Row body click opens the cloud popup and closes panel. */
	stub_spawn_calls = 0U;
	stub_spawn_cmd[0] = '\0';
	stub_cloud_opens = 0U;
	server.pointer_x = drawn_cloud_row_x + 20;
	server.pointer_y = drawn_cloud_row_y + 20;
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "click row body closes panel and opens the cloud popup");
	check(kwl_status_panel_is_open() == 0, "row body click closed panel");
	check(stub_cloud_opens == 1U && stub_cloud_slot == KWL_PLANE_ANCHOR && stub_spawn_calls == 0U, "opened the cloud popup");

	/* RESUME fails with EACCES -> switch rolls back to OFF. */
	(void)pthread_mutex_lock(&srv.lock);
	srv.pause_reply_error = EACCES;
	(void)pthread_mutex_unlock(&srv.lock);
	draw_panel_and_probe(&server);
	server.pointer_x = drawn_cloud_switch_x + 10;
	server.pointer_y = drawn_cloud_switch_y + 10;
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "click switch tries ON");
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

	/* 8. Recording: two rows of 44 at the top (the microphone's first), which a press does nothing on. */
	stub_recording = KWL_RECORDING_MICROPHONE | KWL_RECORDING_SOUND;
	drawn_rows_count = 0U;
	mic_row_y = -1;
	recorded_row_y = -1;
	draw_panel_and_probe(&server);
	check(drawn_rows_count == 11U, "recording panel draws 11 rows");
	check(mic_row_y >= 0 && recorded_row_y == mic_row_y + 44 + 8, "the sound's row follows the microphone's");
	server.pointer_x = mic_row_x + 20;
	server.pointer_y = mic_row_y + 20;
	stub_spawn_calls = 0U;
	stub_cloud_opens = 0U;
	check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "a press on the microphone's row is the panel's");
	check(kwl_status_panel_is_open() == 1, "a press on the microphone's row keeps the panel");
	check(stub_spawn_calls == 0U && stub_cloud_opens == 0U, "a press on the microphone's row does nothing");
	kwl_status_panel_dismiss(&server, "test");

	/* The sound alone: one row, at the top. */
	stub_recording = KWL_RECORDING_SOUND;
	drawn_rows_count = 0U;
	mic_row_y = -1;
	recorded_row_y = -1;
	draw_panel_and_probe(&server);
	check(drawn_rows_count == 10U && mic_row_y == -1 && recorded_row_y >= 0, "the sound alone has its row only");
	kwl_status_panel_dismiss(&server, "test");
	stub_recording = 0U;

	/* 9. The screen recording's row: it opens or stops through the recording, but not while a file is saved. */
	{
		static const struct {
			unsigned phase;
			const char *text;
			unsigned toggles;
		} cases[] = {
			{ KWL_RECORD_IDLE, "Screen Recording", 1U },
			{ KWL_RECORD_COUNTING, "Stop Recording", 1U },
			{ KWL_RECORD_RUNNING, "Stop Recording", 1U },
			{ KWL_RECORD_SAVING, "Saving the recording\xe2\x80\xa6", 0U },
		};
		unsigned index;

		for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
			stub_record_phase = cases[index].phase;
			stub_record_toggles = 0U;
			record_row_text = NULL;
			draw_panel_and_probe(&server);
			check(record_row_text != NULL && strcmp(record_row_text, cases[index].text) == 0, "the recording's row says what a press does");
			server.pointer_x = record_row_x + 20;
			server.pointer_y = record_row_y + 20;
			check(kwl_status_panel_button(&server, KWL_BUTTON_LEFT, 1U) == 1, "the press is the panel's");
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
