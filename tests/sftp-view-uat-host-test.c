/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for SFTP view UAT fixes:
 * 1. Single wheel event keeps view->dirty=1 while scroll glide animates.
 * 2. Context menu card background uses ~95% opacity (alpha 0xf2).
 * 3. Pointer motion outside view bounds during drag triggers external OLE drag.
 * 4. Download transfer bar displays the local destination path.
 * 5. The view is drawn only when what it shows changes, and never keeps the
 *    main loop from waiting (at rest, under a pointer that moves within a
 *    row, while a transfer goes on, and in a tab that is not shown).
 */

#include "sftp-view.h"
#include "sftp-local.h"
#include "sftp-transfer.h"
#include "userland/desktop/terminal/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
static int failures;
static uint64_t g_now_us = 1000000ULL;
static char g_navigated_path[256];
static unsigned g_download_btn_flags;
static int g_upload_clicked;
static int g_more_opened;
static char g_captured_texts[32][512];
static size_t g_captured_count;
static int g_dummy_gesture;
static int g_dummy_scroller;
static int g_dummy_worker;
static int g_change_download_dir_calls;
static int g_enqueue_download_calls;
static char g_last_download_remote[512];
static char g_last_download_local[512];

/* Whether sftp_worker_start succeeds, and the callback of the worker it then stands for. */
static int g_worker_starts;
static void (*g_worker_notify)(void *data);
static void *g_worker_notify_data;

/* The transfer the worker reports while there is one. */
static struct sftp_transfer_snapshot g_worker_transfer;
static int g_worker_transferring;

/* The wakeup posted to the application and not yet delivered. */
static struct kl_app_event g_post;
static int g_post_waits;

/* The button the next dialog drawn is told was pressed (-1: none). */
static int g_dialog_choice = -1;

/*
 * The main loop's side of a view tab (run_loop's rounds and frames),
 * played on the test's clock: whether the tab is the one shown, whether it
 * is to be drawn, when it was drawn last, and how often each happened.
 */
struct loop {
	struct terminal_connection *connection;
	struct terminal_view_state state;
	uint32_t *pixels;
	int shown;
	int changed;
	uint64_t drawn_us;
	uint64_t notify_us;
	unsigned rounds;
	unsigned draws;
};

/* The frame's time, the longest wait, and what a round costs. */
#define LOOP_FRAME_US	16000ULL
#define LOOP_WAIT_US	1000000ULL
#define LOOP_ROUND_US	100ULL

/* The size the played window is drawn at. */
#define LOOP_WIDTH	800U
#define LOOP_HEIGHT	600U

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

/* ---- Minimal mocks for libkeiland & sftp-view dependencies ---- */

uint64_t kl_clock_us(void) { return g_now_us; }
uint64_t kl_monotonic_us(void) { return g_now_us; }
int kl_mutex_init(struct kl_mutex *m) { (void)m; return 0; }
void kl_mutex_destroy(struct kl_mutex *m) { (void)m; }
void kl_mutex_lock(struct kl_mutex *m) { (void)m; }
void kl_mutex_unlock(struct kl_mutex *m) { (void)m; }
int kl_app_post(struct kl_app *a, unsigned c, void *d) { (void)a; g_post.kind = KL_APP_POST; g_post.code = c; g_post.data = d; g_post_waits = 1; return 0; }
int kl_text_open(struct kl_text *t, const char *p, const char *f) { (void)t; (void)p; (void)f; return 0; }
void kl_text_close(struct kl_text *t) { (void)t; }

int
kl_text_center(unsigned pixels, int y, int height)
{
	(void)pixels;
	return y + height / 2;
}

int
kl_text_draw(
	struct kl_text *t,
	struct kl_canvas *c,
	int x,
	int y,
	const char *s,
	size_t len,
	unsigned px,
	int bold,
	kl_color col)
{
	size_t n;

	/* Captures text drawn by the view. */
	(void)t;
	(void)c;
	(void)x;
	(void)y;
	(void)px;
	(void)bold;
	(void)col;
	if (s != NULL && g_captured_count < 32U) {
		n = len;
		if (n > 511U)
			n = 511U;
		memcpy(g_captured_texts[g_captured_count], s, n);
		g_captured_texts[g_captured_count][n] = '\0';
		g_captured_count++;
	}

	/* Returns success. */
	return 0;
}

int
kl_text_draw_fit(
	struct kl_text *t,
	struct kl_canvas *c,
	int x,
	int y,
	const char *s,
	unsigned px,
	int bold,
	int w,
	kl_color col)
{
	(void)t;
	(void)c;
	(void)x;
	(void)y;
	(void)px;
	(void)bold;
	(void)w;
	(void)col;
	if (s != NULL && g_captured_count < 32U) {
		(void)snprintf(g_captured_texts[g_captured_count], 512U, "%s", s);
		g_captured_count++;
	}

	/* Returns success. */
	return 0;
}

int kl_text_width(struct kl_text *t, const char *s, size_t len, unsigned px, int bold)
{
	(void)t;
	(void)s;
	(void)px;
	(void)bold;
	return (int)len * 7;
}

void kl_text_metrics(struct kl_text *text, unsigned pixels, struct kl_text_line *line)
{
	(void)text;
	if (line != NULL) {
		memset(line, 0, sizeof(*line));
		line->height = (int)pixels;
		line->ascent = (int)pixels;
	}
}

size_t
kl_text_break(struct kl_text *text, const char *string, unsigned pixels, int bold, int width)
{
	(void)text;
	(void)pixels;
	(void)bold;
	(void)width;
	if (string == NULL)
		return 0U;

	/* Returns full string length. */
	return strlen(string);
}

unsigned kl_appearance_get(const struct kl_appearance *appearance) { (void)appearance; return 0U; }
int kl_window_receive_drop(struct kl_window *w, char **d, size_t *l, unsigned *t) { (void)w; (void)d; (void)l; (void)t; return -1; }
void kl_window_finish_drop(struct kl_window *w, unsigned a) { (void)w; (void)a; }
int kl_window_can_paste(const struct kl_window *w) { (void)w; return 0; }
uint32_t kl_key_character(uint32_t key, unsigned modifiers) { (void)key; (void)modifiers; return 0U; }

struct kl_gesture *kl_gesture_create(void) { return (struct kl_gesture *)&g_dummy_gesture; }
void kl_gesture_destroy(struct kl_gesture *g) { (void)g; }
int kl_gesture_down(struct kl_gesture *g, int32_t id, uint64_t t, uint64_t a, double x, double y) { (void)g; (void)id; (void)t; (void)a; (void)x; (void)y; return 0; }
int kl_gesture_motion(struct kl_gesture *g, int32_t id, uint64_t t, uint64_t a, double x, double y) { (void)g; (void)id; (void)t; (void)a; (void)x; (void)y; return 0; }
int kl_gesture_up(struct kl_gesture *g, int32_t id, uint64_t t) { (void)g; (void)id; (void)t; return 0; }
void kl_gesture_cancel(struct kl_gesture *g) { (void)g; }
int kl_gesture_next(struct kl_gesture *g, uint64_t now_us, struct kl_gesture_event *ev) { (void)g; (void)now_us; (void)ev; return 0; }
int kl_gesture_drag_offset(struct kl_gesture *g, uint64_t t, double *dx, double *dy) { (void)g; (void)t; (void)dx; (void)dy; return -1; }

struct kl_scroller *kl_scroller_create(void) { return (struct kl_scroller *)&g_dummy_scroller; }
void kl_scroller_destroy(struct kl_scroller *s) { (void)s; }
int kl_scroller_set_bounds(struct kl_scroller *s, double a, double b, double c, double d, double e, double f) { (void)s; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return 0; }
void kl_scroller_set_position(struct kl_scroller *s, double x, double y) { (void)s; (void)x; (void)y; }
int kl_scroller_press(struct kl_scroller *s, uint64_t t) { (void)s; (void)t; return 0; }
void kl_scroller_drag(struct kl_scroller *s, double dx, double dy) { (void)s; (void)dx; (void)dy; }
void kl_scroller_cancel(struct kl_scroller *s, uint64_t t) { (void)s; (void)t; }
int kl_scroller_release(struct kl_scroller *s, uint64_t now_us, double vx, double vy) { (void)s; (void)now_us; (void)vx; (void)vy; return 0; }
int kl_scroller_tick(struct kl_scroller *s, uint64_t t, double *y, double *v) { (void)s; (void)t; (void)y; (void)v; return 0; }
int kl_scroller_axis(struct kl_scroller *s, double dx, double dy, uint64_t eu, uint64_t nu) { (void)s; (void)dx; (void)dy; (void)eu; (void)nu; return 0; }
int kl_scroller_axis_holding(const struct kl_scroller *s) { (void)s; return 0; }
int kl_scroller_axis_stop(struct kl_scroller *s, uint64_t eu, uint64_t nu, double *vx, double *vy) { (void)s; (void)eu; (void)nu; (void)vx; (void)vy; return 0; }
int kl_scroller_step(struct kl_scroller *s, uint64_t nu, double *x, double *y) { (void)s; (void)nu; (void)x; (void)y; return 0; }

struct kl_edit *kl_edit_create(struct wl_display *d, struct xdg_toplevel *t, kl_edit_fn cb, void *data) { (void)d; (void)t; (void)cb; (void)data; return NULL; }
void kl_edit_destroy(struct kl_edit *e) { (void)e; }
void kl_edit_set_state(struct kl_edit *e, uint32_t ops, uint32_t st) { (void)e; (void)ops; (void)st; }
void keiui_window_push(struct kl_ui *u, unsigned k, uint32_t c) { (void)u; (void)k; (void)c; }
const void *keiui_text_bar_calls = NULL;

void kl_text_touch_init(struct kl_text_touch *t, const struct kl_text_view *v, void *d) { (void)t; (void)v; (void)d; }
void kl_text_touch_tap(struct kl_text_touch *t, double x, double y, int tw) { (void)t; (void)x; (void)y; (void)tw; }
void kl_text_touch_long_press(struct kl_text_touch *t, double x, double y) { (void)t; (void)x; (void)y; }
int keiui_text_touch_hold(struct kl_text_touch *t, double x, double y) { (void)t; (void)x; (void)y; return 0; }
void keiui_text_touch_long_press(struct kl_text_touch *t, double x, double y, double wx, double wy) { (void)t; (void)x; (void)y; (void)wx; (void)wy; }
int keiui_text_touch_drag_begin(struct kl_text_touch *t, double x, double y) { (void)t; (void)x; (void)y; return 0; }
void kl_text_touch_drag(struct kl_text_touch *t, double x, double y) { (void)t; (void)x; (void)y; }
void kl_text_touch_drag_end(struct kl_text_touch *t) { (void)t; }
int keiui_text_touch_edge(struct kl_text_touch *t, uint64_t now, double *dx, double *dy) { (void)t; (void)now; (void)dx; (void)dy; return 0; }
void kl_text_touch_draw_handles(const struct kl_text_touch *t, struct kl_canvas *c, double ox, double oy, const struct kl_theme *th) { (void)t; (void)c; (void)ox; (void)oy; (void)th; }

void kl_list_header(const struct kl_style *s, const struct kl_rect *r, const struct kl_column *c, size_t n) { (void)s; (void)r; (void)c; (void)n; }
void kl_list_item(const struct kl_style *s, const struct kl_rect *r, unsigned st, kl_color *ink, kl_color *faint) { (void)s; (void)r; (void)st; if (ink) *ink = 0xff000000U; if (faint) *faint = 0xff666666U; }
void kl_list_cell(const struct kl_style *s, int x, int w, int b, const char *t, unsigned px, unsigned f, kl_color ink) { (void)s; (void)x; (void)w; (void)b; (void)t; (void)px; (void)f; (void)ink; }
void kl_band(const struct kl_style *s, const struct kl_rect *r) { (void)s; (void)r; }
void kl_panel(const struct kl_style *s, const struct kl_rect *r, int sb) { (void)s; (void)r; (void)sb; }
int kl_dialog(struct kl_ui *u, const struct kl_style *s, uint32_t id, const struct kl_rect *a, const char *t, const char *b, const char *const *l, int c) { (void)u; (void)s; (void)id; (void)a; (void)t; (void)b; (void)l; (void)c; return g_dialog_choice; }
int kl_icon_button(struct kl_ui *u, const struct kl_style *s, uint32_t id, uint32_t idx, const struct kl_rect *r, enum kl_icon i, int px, unsigned f) { (void)u; (void)s; (void)id; (void)idx; (void)r; (void)i; (void)px; (void)f; return 0; }
int kl_button_width(const struct kl_style *s, const char *l) { (void)s; if (l == NULL) return 40; return (int)strlen(l) * 8 + 16; }
void kl_icon_draw(struct kl_canvas *c, enum kl_icon i, float x, float y, float sz, kl_color col) { (void)c; (void)i; (void)x; (void)y; (void)sz; (void)col; }
void kl_icon_folder(struct kl_canvas *c, float x, float y, float sz, kl_color t) { (void)c; (void)x; (void)y; (void)sz; (void)t; }
void kl_icon_file(struct kl_canvas *c, struct kl_text *t, float x, float y, float sz, kl_color b, const char *l) { (void)c; (void)t; (void)x; (void)y; (void)sz; (void)b; (void)l; }
void kl_progress(const struct kl_style *s, const struct kl_rect *r, double f, uint64_t n) { (void)s; (void)r; (void)f; (void)n; }
int kl_button(struct kl_ui *u, const struct kl_style *s, uint32_t id, const struct kl_rect *r, const char *l, unsigned f) { (void)u; (void)s; (void)r; (void)l; if (id == SFTP_UI_DOWNLOAD) g_download_btn_flags = f; return 0; }
unsigned kl_field(struct kl_ui *u, const struct kl_style *s, uint32_t id, const struct kl_rect *r, struct kl_field *f, const char *p) { (void)u; (void)s; (void)id; (void)r; (void)f; (void)p; return 0U; }
void kl_field_set(struct kl_field *f, const char *t) { (void)f; (void)t; }
void kl_breadcrumb(struct kl_ui *u, const struct kl_style *s, uint32_t id, const struct kl_rect *r, const char *p, void *cb, void *d) { (void)u; (void)s; (void)id; (void)r; (void)p; (void)cb; (void)d; }

int sftp_view_platform_confirm_close(size_t active_transfers) { (void)active_transfers; return 1; }
int sftp_link_is_ended(struct sftp_link *l) { (void)l; return 0; }
void sftp_link_retain(struct sftp_link *l) { (void)l; }
void sftp_link_release(struct sftp_link *l) { (void)l; }
void sftp_dir_listing_free(struct sftp_dir_listing *l) { (void)l; }
int sftp_local_downloads_dir(char *p, size_t s) { (void)snprintf(p, s, "/tmp/downloads"); return 0; }
int sftp_local_stat(const char *p, struct sftp_local_entry *e) { (void)p; (void)e; return -1; }
int mikuterm_path(char *p, size_t s, const char *r) { (void)p; (void)s; (void)r; return -1; }
int mikuterm_file_read(const char *p, size_t m, char **o, size_t *s) { (void)p; (void)m; (void)o; (void)s; return -1; }
int mikuterm_file_replace(const char *p, const void *d, size_t s) { (void)p; (void)d; (void)s; return -1; }
int mikuterm_conf_set(const char *t, size_t ts, const char *k, const char *v, char **o, size_t *os) { (void)t; (void)ts; (void)k; (void)v; (void)o; (void)os; return -1; }
void mikuterm_session_detach_sftp(struct mikuterm_session *s, const struct terminal_connection *vc) { (void)s; (void)vc; }
void terminal_clipboard_set(struct terminal_window *w, const char *s, size_t l) { (void)w; (void)s; (void)l; }
int sftp_worker_start(struct sftp_link *l, int p, void (*cb)(void *), void *d, struct sftp_worker **out)
{
	(void)l;
	(void)p;
	g_worker_notify = cb;
	g_worker_notify_data = d;
	*out = NULL;
	if (!g_worker_starts)
		return -1;
	*out = (struct sftp_worker *)&g_dummy_worker;
	return 0;
}
void sftp_worker_stop(struct sftp_worker *w) { (void)w; }
void sftp_worker_status(struct sftp_worker *w, enum sftp_worker_state *st, char *h, size_t hc, char *e, size_t ec) { (void)w; if (st) *st = SFTP_WORKER_READY; (void)h; (void)hc; (void)e; (void)ec; }
int sftp_worker_list_dir(struct sftp_worker *w, const char *p, int f, struct sftp_dir_listing **o) { (void)w; (void)f; (void)o; if (p != NULL) (void)snprintf(g_navigated_path, sizeof(g_navigated_path), "%s", p); return -1; }
int sftp_worker_rename(struct sftp_worker *w, const char *o, const char *n, char *e, size_t c) { (void)w; (void)o; (void)n; (void)e; (void)c; return 0; }
int sftp_worker_delete_count(struct sftp_worker *w, const char *p, size_t *items, size_t *folders, int *is_sym) { (void)w; (void)p; (void)items; (void)folders; (void)is_sym; return 0; }
int sftp_worker_enqueue_download(struct sftp_worker *w, const char *r, const char *l, int d, uint64_t *id) {
	(void)w;
	(void)d;
	(void)id;
	g_enqueue_download_calls++;
	if (r != NULL)
		(void)snprintf(g_last_download_remote, sizeof(g_last_download_remote), "%s", r);
	if (l != NULL)
		(void)snprintf(g_last_download_local, sizeof(g_last_download_local), "%s", l);
	return 0;
}
int sftp_worker_transfers(struct sftp_worker *w, struct sftp_transfer_snapshot **o, size_t *c, size_t *a)
{
	(void)w;
	*o = NULL;
	*c = 0U;
	*a = 0U;
	if (!g_worker_transferring)
		return 0;
	*o = &g_worker_transfer;
	*c = 1U;
	*a = 1U;
	return 0;
}
void sftp_worker_transfers_free(struct sftp_transfer_snapshot *t) { (void)t; }
void sftp_worker_retry(struct sftp_worker *w) { (void)w; }
void sftp_worker_resolve_conflict(struct sftp_worker *w, uint64_t id, enum sftp_conflict_action a) { (void)w; (void)id; (void)a; }
int sftp_worker_delete(struct sftp_worker *w, const char *p, char *e, size_t c) { (void)w; (void)p; (void)e; (void)c; return 0; }
int sftp_worker_mkdir(struct sftp_worker *w, const char *p, char *e, size_t c) { (void)w; (void)p; (void)e; (void)c; return 0; }
int sftp_worker_enqueue_upload(struct sftp_worker *w, const char *l, const char *r, int d, uint64_t *id) { (void)w; (void)l; (void)r; (void)d; (void)id; return 0; }
void sftp_worker_cancel_transfer(struct sftp_worker *w, uint64_t id) { (void)w; (void)id; }
void sftp_worker_cancel_all(struct sftp_worker *w) { (void)w; }

static void
mock_on_change_download_dir(void *data, struct sftp_view *view)
{
	(void)data;
	(void)view;
	g_change_download_dir_calls++;
}

int
sftp_transfer_join_remote(char *out, size_t cap, const char *dir, const char *name)
{
	int w;

	/* Formats dir/name into out. */
	w = snprintf(out, cap, "%s/%s", dir, name);
	if (w < 0 || (size_t)w >= cap)
		return -1;
	return 0;
}

static int
has_captured_substring(const char *needle)
{
	const char *hit;
	size_t i;

	/* Scans captured text strings for needle. */
	for (i = 0U; i < g_captured_count; i++) {
		hit = strstr(g_captured_texts[i], needle);
		if (hit != NULL)
			return 1;
	}

	/* Not found. */
	return 0;
}

/* Plays the main loop for a time; the worker has news every notify_every microseconds (0: none). */
static void
loop_run(
	struct loop *loop,
	uint64_t duration_us,
	uint64_t notify_every)
{
	const struct terminal_connection_ops *ops;
	unsigned char buffer[16];
	uint64_t end;
	uint64_t next;
	uint64_t due;
	unsigned pending;
	unsigned ready;

	/* Counts from here. */
	ops = loop->connection->ops;
	loop->rounds = 0U;
	loop->draws = 0U;
	loop->notify_us = g_now_us + notify_every;

	/* A round at a time: the wait, what was told, and the frame. */
	end = g_now_us + duration_us;
	while (g_now_us < end) {
		loop->rounds++;

		/* The wait ends with the next frame's turn, or at once for a connection that has something. */
		next = g_now_us + LOOP_WAIT_US;
		due = loop->drawn_us + LOOP_FRAME_US;
		if (loop->shown && loop->changed && due < next)
			next = due;
		pending = ops->pending(loop->connection);
		if (pending != 0U)
			next = g_now_us;
		if (notify_every != 0U && loop->notify_us < next)
			next = loop->notify_us;
		if (next > g_now_us)
			g_now_us = next;
		g_now_us += LOOP_ROUND_US;

		/* The worker's news wake the loop. */
		if (notify_every != 0U && g_now_us >= loop->notify_us) {
			loop->notify_us += notify_every;
			g_worker_transfer.bytes_done += 4096ULL;
			g_worker_notify(g_worker_notify_data);
		}

		/* What the tab told, and its news taken. */
		ready = pending;
		if (g_post_waits) {
			g_post_waits = 0;
			ready |= ops->event(loop->connection, &g_post);
		}
		if ((ready & TERMINAL_READY_OUTPUT) != 0U) {
			loop->changed = 1;
			(void)ops->read(loop->connection, buffer, sizeof(buffer));
		}

		/* The frame, of the tab shown, when the window takes one. */
		if (!loop->shown || !loop->changed || g_now_us < loop->drawn_us + LOOP_FRAME_US)
			continue;
		loop->drawn_us = g_now_us;
		loop->changed = 0;
		loop->draws++;
		CHECK(ops->view->draw(loop->connection, &loop->state, loop->pixels, LOOP_WIDTH, LOOP_HEIGHT) == 0);
	}
}

/* Gives the view one of the window's inputs at a place, as the main loop does. */
static void
loop_input(
	struct loop *loop,
	unsigned kind,
	uint32_t code,
	int pressed,
	int x,
	int y)
{
	struct terminal_picture_event event;
	unsigned pending;

	/* The input. */
	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.code = code;
	event.pressed = pressed;
	event.x = x;
	event.y = y;
	if (kind == TERMINAL_PICTURE_AXIS)
		event.dy = 60.0;
	loop->connection->ops->view->input(loop->connection, &event);

	/* A view that changed is drawn. */
	pending = loop->connection->ops->pending(loop->connection);
	if ((pending & TERMINAL_READY_OUTPUT) != 0U)
		loop->changed = 1;
}

/* Counts the frames and the rounds of a view tab in each state. */
static void
test_redraws(void)
{
	struct terminal_connection *connection;
	struct sftp_view *view;
	struct loop loop;
	unsigned draws;
	uint32_t ground;
	size_t i;
	int x;
	int y;
	int error;

	/* A view tab with a worker, shown, with a directory's rows. */
	g_worker_starts = 1;
	connection = NULL;
	error = sftp_view_create((struct kl_app *)&g_dummy_worker, NULL, (struct sftp_link *)&g_dummy_worker, "host", 1, 1, NULL, NULL, &connection);
	CHECK(error == 0 && connection != NULL);
	if (error != 0 || connection == NULL)
		return;
	view = (struct sftp_view *)connection;
	view->rows = calloc(60U, sizeof(view->rows[0]));
	CHECK(view->rows != NULL);
	if (view->rows == NULL)
		return;
	view->row_count = 60U;
	for (i = 0U; i < view->row_count; i++)
		(void)snprintf(view->rows[i].entry.name, sizeof(view->rows[i].entry.name), "file_%02zu.txt", i);
	memset(&loop, 0, sizeof(loop));
	loop.connection = connection;
	loop.state.scale = KL_SCALE_BASE;
	loop.pixels = calloc((size_t)LOOP_WIDTH * LOOP_HEIGHT, sizeof(uint32_t));
	CHECK(loop.pixels != NULL);
	if (loop.pixels == NULL)
		return;
	loop.shown = 1;
	connection->ops->view->shown(connection, NULL, 1);
	loop_run(&loop, 2000000ULL, 0ULL);
	CHECK(loop.draws >= 1U);

	/* At rest. */
	loop_run(&loop, 10000000ULL, 0ULL);
	printf("at rest, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(loop.draws == 0U);
	CHECK(loop.rounds <= 12U);

	/* The pointer comes onto a row, which is lit once, and rests there. */
	x = view->rect_list.x + 40;
	y = view->rect_list.y + 3 * SFTP_ROW_HEIGHT + 10;
	loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, x, y);
	loop_run(&loop, 10000000ULL, 0ULL);
	printf("pointer on a row, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(loop.draws >= 1U && loop.draws <= 2U);
	CHECK(loop.rounds <= 16U);

	/* Moves within the row, and moves to the same place, draw nothing. */
	draws = 0U;
	for (i = 0U; i < 1000U; i++) {
		loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, x + (int)((i / 2U) % 5U), y);
		loop_run(&loop, 10000ULL, 0ULL);
		draws += loop.draws;
	}
	printf("pointer moved within a row, 1000 moves: draws %u\n", draws);
	CHECK(draws == 0U);

	/* The next row is lit. */
	loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, x, y + SFTP_ROW_HEIGHT);
	loop_run(&loop, 100000ULL, 0ULL);
	CHECK(loop.draws >= 1U && loop.draws <= 2U);

	/* A held divider follows each move, and stops with it. */
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x110U, 1, view->rect_splitter.x + 1, y);
	draws = 0U;
	for (i = 1U; i <= 20U; i++) {
		loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, view->split_drag_start_x + (int)i, y);
		loop_run(&loop, 20000ULL, 0ULL);
		draws += loop.draws;
	}
	CHECK(draws >= 20U);
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x110U, 0, view->split_drag_start_x + 20, y);
	loop_run(&loop, 1000000ULL, 0ULL);
	loop_run(&loop, 10000000ULL, 0ULL);
	CHECK(loop.draws == 0U);

	/* The context menu lights the item under the pointer. */
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x111U, 1, x + 100, y);
	loop_run(&loop, 100000ULL, 0ULL);
	CHECK(view->ctx_open);
	loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, view->rect_ctx.x + 20, view->rect_ctx.y + 4 + 26 + 10);
	loop_run(&loop, 100000ULL, 0ULL);
	CHECK(view->ctx_hover == 1);
	CHECK(loop.draws >= 1U);
	view->ctx_open = 0;

	/* The wheel's glide and its bar draw each frame, the loop waiting between them, and end. */
	loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, view->rect_list.x + 40, y);
	loop_input(&loop, TERMINAL_PICTURE_AXIS, 0U, 0, view->rect_list.x + 40, y);
	loop_run(&loop, 10000000ULL, 0ULL);
	printf("the wheel, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(view->file_list.scroll.y > 0.0);
	CHECK(loop.draws >= 10U);
	CHECK(loop.rounds <= 2U * loop.draws + 16U);
	loop_run(&loop, 10000000ULL, 0ULL);
	CHECK(loop.draws == 0U);

	/* A transfer is drawn once for each news of the worker's. */
	memset(&g_worker_transfer, 0, sizeof(g_worker_transfer));
	g_worker_transfer.id = 1U;
	g_worker_transfer.direction = SFTP_TRANSFER_DOWNLOAD;
	g_worker_transfer.state = SFTP_TRANSFER_ACTIVE;
	g_worker_transfer.bytes_total = 1048576ULL;
	g_worker_transferring = 1;
	loop_run(&loop, 10000000ULL, 100000ULL);
	printf("a transfer, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(loop.draws >= 90U && loop.draws <= 110U);
	CHECK(loop.rounds <= 400U);

	/* A tab that is not shown (it loses the keyboard, then the window) draws nothing and lets the loop wait. */
	loop_input(&loop, TERMINAL_PICTURE_FOCUS, 0U, 0, 0, 0);
	connection->ops->view->shown(connection, NULL, 0);
	loop.shown = 0;
	loop_run(&loop, 10000000ULL, 100000ULL);
	printf("a transfer in a tab not shown, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(loop.rounds <= 400U);
	g_worker_transferring = 0;
	loop_run(&loop, 1000000ULL, 0ULL);
	loop_input(&loop, TERMINAL_PICTURE_FOCUS, 0U, 0, 0, 0);
	loop_run(&loop, 10000000ULL, 0ULL);
	printf("a tab not shown, 10 s: draws %u rounds %u\n", loop.draws, loop.rounds);
	CHECK(loop.draws == 0U);
	CHECK(loop.rounds <= 14U);

	/* Shown again, it is drawn. */
	loop.shown = 1;
	connection->ops->view->shown(connection, NULL, 1);
	loop_run(&loop, 1000000ULL, 0ULL);
	CHECK(loop.draws >= 1U);

	/* A dialog the frame's click closes is gone in a frame of its own, without another input. */
	sftp_view_show_error(view, "title", "body");
	loop_run(&loop, 1000000ULL, 0ULL);
	CHECK(view->dialog == SFTP_DIALOG_ERROR);
	g_dialog_choice = 0;
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x110U, 0, 400, 300);
	loop_run(&loop, 1000000ULL, 0ULL);
	g_dialog_choice = -1;
	CHECK(view->dialog == SFTP_DIALOG_NONE);
	CHECK(loop.draws >= 2U);

	/* The list's own selection draws no ground under a row the view has not selected, and is kept for the keys. */
	for (i = 0U; i < view->row_count; i++)
		view->rows[i].selected = 0;
	view->rows[1].selected = 1;
	view->file_list.selected = -1;
	view->dirty = 1;
	kl_scroll_move_to(&view->file_list.scroll, 0.0, 0.0, 0, 0ULL);
	loop_input(&loop, TERMINAL_PICTURE_LEAVE, 0U, 0, 0, 0);
	loop_run(&loop, 1000000ULL, 0ULL);
	x = view->rect_list.x + view->rect_list.width - 20;
	y = view->rect_list.y + SFTP_ROW_HEIGHT / 2;
	ground = loop.pixels[(size_t)y * LOOP_WIDTH + (size_t)x];
	view->file_list.selected = 0;
	view->dirty = 1;
	loop_run(&loop, 1000000ULL, 0ULL);
	CHECK(loop.draws >= 1U);
	CHECK(loop.pixels[(size_t)y * LOOP_WIDTH + (size_t)x] == ground);
	CHECK(view->file_list.selected == 0);

	/* A held row's drag draws at each motion, also one to the same place (the list may have scrolled under it). */
	x = view->rect_list.x + 40;
	y = view->rect_list.y + 5 * SFTP_ROW_HEIGHT + 10;
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x110U, 1, x, y);
	loop_run(&loop, 1000000ULL, 0ULL);
	loop_input(&loop, TERMINAL_PICTURE_MOTION, 0U, 0, x, y);
	loop_run(&loop, 100000ULL, 0ULL);
	CHECK(loop.draws >= 1U);

	/* The click's release selects the row in the list too, and a frame without its ground follows. */
	loop_input(&loop, TERMINAL_PICTURE_BUTTON, 0x110U, 0, x, y);
	loop_run(&loop, 1000000ULL, 0ULL);
	CHECK(view->file_list.selected == 5);
	CHECK(loop.draws >= 2U);

	/* The tab closes. */
	connection->ops->close(connection);
	free(loop.pixels);
	g_worker_starts = 0;
}

int
main(void)
{
	struct sftp_view view;
	struct terminal_view_state state;
	struct terminal_picture_event pev;
	struct sftp_list_row *rows;
	struct sftp_transfer_snapshot xfer;
	uint32_t *pixels;
	uint32_t w = 800U;
	uint32_t h = 600U;
	uint32_t px;
	uint32_t bg;
	size_t i;
	int mx;
	int my;
	int r_px;
	int r_bg;
	int found_menu_pixel;

	/* Allocates framebuffer and mock file rows. */
	pixels = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
	rows = calloc(60U, sizeof(*rows));
	CHECK(pixels != NULL && rows != NULL);
	if (pixels == NULL || rows == NULL)
		return 1;

	/* Initializes the SFTP view state. */
	memset(&view, 0, sizeof(view));
	view.ui = kl_ui_create();
	CHECK(view.ui != NULL);
	view.scale = KL_SCALE_BASE;
	view.split_width = 200;
	view.worker_state = SFTP_WORKER_READY;
	(void)snprintf(view.current_path, sizeof(view.current_path), "/home/user");
	view.rows = rows;
	view.row_count = 60U;
	for (i = 0U; i < 60U; i++) {
		(void)snprintf(rows[i].entry.name, sizeof(rows[i].entry.name), "file_%02zu.txt", i);
		(void)snprintf(rows[i].display_name, sizeof(rows[i].display_name), "file_%02zu.txt", i);
		rows[i].entry.size = 1024ULL;
	}

	/* Initializes list widgets. */
	(void)kl_list_init(&view.tree_list);
	(void)kl_list_init(&view.file_list);
	(void)kl_list_init(&view.transfer_list);

	/* Draws initial frame so UI scroll regions and rect_list are populated. */
	memset(&state, 0, sizeof(state));
	state.scale = KL_SCALE_BASE;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK(view.dirty == 0);

	/* 1. Single wheel event over file list keeps view->dirty=1 while scroll glides. */
	/* Sends a single wheel event over the file list. */
	memset(&pev, 0, sizeof(pev));
	pev.kind = TERMINAL_PICTURE_MOTION;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 20;
	sftp_view_handle_input(&view, &pev);
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);

	/* Sends a single wheel event over the file list. */
	memset(&pev, 0, sizeof(pev));
	pev.kind = TERMINAL_PICTURE_AXIS;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 20;
	pev.dy = 60.0;
	sftp_view_handle_input(&view, &pev);
	CHECK(view.dirty == 1);
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK(view.dirty == 1);

	/* Advances clock past scroll glide and scrollbar fade: dirty clears to 0. */
	g_now_us += 2000000ULL;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	g_now_us += 2000000ULL;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK(view.dirty == 0);

	/* 2. Context menu opacity (~95% / 0xf2): verifies menu card pixel is near-opaque. */
	view.ctx_open = 1;
	view.ctx_x = 300;
	view.ctx_y = 200;
	view.ctx_items[0].id = SFTP_CTX_DOWNLOAD;
	view.ctx_items[0].label = "Download";
	view.ctx_items[0].enabled = 1;
	view.ctx_count = 1U;
	view.ctx_hover = -1;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	found_menu_pixel = 0;
	mx = view.rect_ctx.x + view.rect_ctx.width - 10;
	my = view.rect_ctx.y + view.rect_ctx.height - 6;
	px = pixels[(size_t)my * w + (size_t)mx];
	bg = pixels[(size_t)my * w + (size_t)(view.rect_ctx.x - 10)];
	r_px = (int)((px >> 16) & 0xffU);
	r_bg = (int)((bg >> 16) & 0xffU);
	if (r_px >= 240 && r_px > r_bg)
		found_menu_pixel = 1;
	CHECK(found_menu_pixel);
	view.ctx_open = 0;

	/* 3. Drag-and-drop trigger on motion outside view bounds. */
	/* Sends a single wheel event over the file list. */
	memset(&pev, 0, sizeof(pev));
	pev.kind = TERMINAL_PICTURE_BUTTON;
	pev.code = 0x110U;
	pev.pressed = 1;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 10;
	sftp_view_handle_input(&view, &pev);
	CHECK(view.drag_pending == 1);

	/* Moves past drag threshold to activate drag. */
	pev.kind = TERMINAL_PICTURE_MOTION;
	pev.x = view.rect_list.x + 40;
	pev.y = view.rect_list.y + 10;
	sftp_view_handle_input(&view, &pev);
	CHECK(view.drag_active == 1);

	/* Moves outside view bounds to trigger external OLE drag. */
	pev.kind = TERMINAL_PICTURE_MOTION;
	pev.x = -10;
	pev.y = view.rect_list.y + 10;
	sftp_view_handle_input(&view, &pev);
	CHECK(view.drag_active == 0);
	CHECK(view.drag_pending == 0);

	/* 4. Download destination path shown in transfer bar (active and done). */
	view.text_ready = 1;
	memset(&xfer, 0, sizeof(xfer));
	xfer.id = 1U;
	xfer.direction = SFTP_TRANSFER_DOWNLOAD;
	xfer.state = SFTP_TRANSFER_ACTIVE;
	(void)snprintf(xfer.remote_path, sizeof(xfer.remote_path), "/home/user/alpha.txt");
	(void)snprintf(xfer.local_path, sizeof(xfer.local_path), "C:\\Users\\test\\Downloads\\alpha.txt");
	xfer.bytes_done = 512ULL;
	xfer.bytes_total = 1024ULL;
	view.transfers = &xfer;
	view.transfer_count = 1U;
	view.active_transfers = 1U;
	view.transfer_speed = 100.0;
	g_captured_count = 0U;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK(has_captured_substring("C:\\Users\\test\\Downloads\\alpha.txt"));

	/* Verifies completed download shows Saved to <path>. */
	xfer.state = SFTP_TRANSFER_DONE;
	view.active_transfers = 0U;
	g_captured_count = 0U;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK(has_captured_substring("Saved to C:\\Users\\test\\Downloads\\alpha.txt"));

	/* 5. Touch UX: swipe scroll direction, exclusive tap selection, folder nav, long-press. */
	view.worker = (struct sftp_worker *)&g_dummy_worker;
	view.worker_state = SFTP_WORKER_READY;
	view.file_list.scroll.y = 0.0;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	{
		double scroll_before = view.file_list.scroll.y;

		/* Touch swipe up (uy < start_y) scrolls down (scroll.y increases). */
		memset(&pev, 0, sizeof(pev));
		pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
		pev.code = 1U;
		pev.x = view.rect_list.x + 20;
		pev.y = view.rect_list.y + 120;
		sftp_view_handle_input(&view, &pev);
		pev.kind = TERMINAL_PICTURE_TOUCH_MOVE;
		pev.y = view.rect_list.y + 120 - SFTP_TOUCH_SLOP - 40;
		sftp_view_handle_input(&view, &pev);
		pev.kind = TERMINAL_PICTURE_TOUCH_UP;
		sftp_view_handle_input(&view, &pev);
		g_now_us += 100000ULL;
		CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
		CHECK(view.file_list.scroll.y > scroll_before);
	}

	view.row_count = 3U;
	rows[0].entry.is_dir = 0;
	(void)snprintf(rows[0].entry.name, sizeof(rows[0].entry.name), "file.txt");
	rows[0].selected = 0;
	rows[1].entry.is_dir = 0;
	(void)snprintf(rows[1].entry.name, sizeof(rows[1].entry.name), "other.txt");
	rows[1].selected = 0;
	rows[2].entry.is_dir = 1;
	(void)snprintf(rows[2].entry.name, sizeof(rows[2].entry.name), "docs");
	rows[2].selected = 0;
	view.file_list.scroll.y = 0.0;
	view.transfers = NULL;
	view.transfer_count = 0U;
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK((g_download_btn_flags & KL_BUTTON_DISABLED) != 0U);

	/* Single-tap file row 0: selects row 0 and enables Download button. */
	memset(&pev, 0, sizeof(pev));
	pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
	pev.code = 1U;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 8;
	sftp_view_handle_input(&view, &pev);
	pev.kind = TERMINAL_PICTURE_TOUCH_UP;
	sftp_view_handle_input(&view, &pev);
	CHECK(rows[0].selected == 1);
	CHECK(rows[1].selected == 0);
	CHECK(sftp_view_draw_frame(&view, &state, pixels, w, h) == 0);
	CHECK((g_download_btn_flags & KL_BUTTON_DISABLED) == 0U);

	/* Single-tap file row 1: exclusive selection moves to row 1 (deselects row 0). */
	pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
	pev.y = view.rect_list.y + SFTP_ROW_HEIGHT + 8;
	sftp_view_handle_input(&view, &pev);
	pev.kind = TERMINAL_PICTURE_TOUCH_UP;
	sftp_view_handle_input(&view, &pev);
	CHECK(rows[0].selected == 0);
	CHECK(rows[1].selected == 1);

	/* 6. First download with mediastore://downloads prompts SAF picker and completes after set_download_dir. */
	(void)snprintf(view.download_dir, sizeof(view.download_dir), "mediastore://downloads");
	view.on_change_download_dir = mock_on_change_download_dir;
	g_change_download_dir_calls = 0;
	g_enqueue_download_calls = 0;
	sftp_view_download_selected(&view);
	CHECK(g_change_download_dir_calls == 1);
	CHECK(view.pending_download == 1);
	CHECK(g_enqueue_download_calls == 0);

	/* Completing the SAF picker sets download_dir and enqueues the pending download. */
	sftp_view_set_download_dir(&view, "saf-tree://1");
	CHECK(view.pending_download == 0);
	CHECK(strcmp(view.download_dir, "saf-tree://1") == 0);
	CHECK(g_enqueue_download_calls == 1);
	CHECK(strcmp(g_last_download_remote, "/home/user/other.txt") == 0);
	CHECK(strcmp(g_last_download_local, "saf-tree://1") == 0);

	/* Cancelling the SAF picker clears pending_download without enqueuing. */
	(void)snprintf(view.download_dir, sizeof(view.download_dir), "mediastore://downloads");
	sftp_view_download_selected(&view);
	CHECK(view.pending_download == 1);
	sftp_view_set_download_dir(&view, NULL);
	CHECK(view.pending_download == 0);
	CHECK(g_enqueue_download_calls == 1);

	/* Single-tap on folder row 2: navigates into folder. */
	g_navigated_path[0] = '\0';
	pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 2 * SFTP_ROW_HEIGHT + 8;
	sftp_view_handle_input(&view, &pev);
	pev.kind = TERMINAL_PICTURE_TOUCH_UP;
	sftp_view_handle_input(&view, &pev);
	CHECK(strcmp(g_navigated_path, "/home/user/docs") == 0);

	/* Touch move past slop cancels long-press. */
	view.ctx_open = 0;
	pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 8;
	sftp_view_handle_input(&view, &pev);
	pev.kind = TERMINAL_PICTURE_TOUCH_MOVE;
	pev.y = view.rect_list.y + 8 + SFTP_TOUCH_SLOP + 4;
	sftp_view_handle_input(&view, &pev);
	g_now_us += SFTP_TOUCH_LONG_PRESS_US + 10000ULL;
	sftp_view_poll_touch(&view, g_now_us);
	CHECK(view.ctx_open == 0);
	pev.kind = TERMINAL_PICTURE_TOUCH_UP;
	sftp_view_handle_input(&view, &pev);

	/* Long-press within slop opens 7-item context menu. */
	pev.kind = TERMINAL_PICTURE_TOUCH_DOWN;
	pev.x = view.rect_list.x + 20;
	pev.y = view.rect_list.y + 8;
	sftp_view_handle_input(&view, &pev);
	g_now_us += SFTP_TOUCH_LONG_PRESS_US + 10000ULL;
	sftp_view_poll_touch(&view, g_now_us);
	CHECK(view.ctx_open == 1);
	CHECK(view.ctx_count == 7U);
	pev.kind = TERMINAL_PICTURE_TOUCH_UP;
	sftp_view_handle_input(&view, &pev);
	view.ctx_open = 0;
	(void)g_upload_clicked;
	(void)g_more_opened;

	/* Releases resources. */
	if (view.canvas_ready)
		kl_canvas_release(&view.canvas);
	kl_list_release(&view.tree_list);
	kl_list_release(&view.file_list);
	kl_list_release(&view.transfer_list);
	kl_ui_destroy(view.ui);
	free(rows);
	free(pixels);

	/* The frames and the main loop's rounds. */
	test_redraws();

	/* Reports test summary. */
	printf("checks %d, failures %d\n", checks, failures);
	if (failures == 0) {
		printf("sftp-view-uat-host-test: PASS\n");
		return 0;
	}

	/* Reports failure. */
	printf("sftp-view-uat-host-test: FAIL\n");
	return 1;
}
