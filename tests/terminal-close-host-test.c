/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The question the Terminal asks before closing a tab or the window while a
 * program runs in it (run.c, window.c): the terminal's run with a mock
 * window system and mock shells whose BUSY mode the scenarios set.  Each
 * scenario runs in a process of its own.  What it checks: how the run ends
 * (closed, or still open at the timeout), when the question's bar is shown,
 * and that no key or text reaches the shell while it is.  The same run tells
 * an input method where its candidates open, which the last scenario checks.
 *
 * cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I. -Iapps/keiland/include -Iuserland/desktop/terminal tests/terminal-close-host-test.c userland/desktop/terminal/run.c userland/desktop/terminal/window.c userland/desktop/terminal/screen.c userland/desktop/terminal/search.c userland/desktop/terminal/tabs.c userland/desktop/terminal/clipboard.c userland/desktop/terminal/primary.c userland/desktop/terminal/menu.c userland/desktop/terminal/keys.c userland/desktop/terminal/width.c userland/desktop/terminal/marks.c userland/desktop/libkeiland/translate.c -o <out> && <out>
 */

#include "run.h"
#include "connection.h"
#include "display.h"
#include "settings-page.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks;
static int failures;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

/* The Linux key codes the question answers to, and one it does not. */
#define KEY_ESC		1U
#define KEY_A		30U
#define KEY_ENTER	28U
#define KEY_KPENTER	96U

#define MAX_SCRIPT_EVENTS 32U

struct kl_app {
	int dummy;
};

struct kl_window {
	int dummy;
};

struct terminal_display {
	int dummy;
};

static struct kl_app mock_app_obj;
static struct kl_window mock_win_obj;
static struct terminal_display mock_disp_obj;
static uint64_t mock_clock_val = 1000000ULL;

/*
 * A step of a scenario: an input of the window, or (busy 0 or 1) the first
 * connection's program ending or starting.
 */
struct step {
	struct kl_window_event event;
	int busy;
};

static struct step script[MAX_SCRIPT_EVENTS];
static void scenario_step(const struct step *step);
static void scenario_drawn(const struct terminal_window *window);
static unsigned script_count;
static unsigned script_pos;
static int dispatch_budget;

/* Where the input method was told its candidates open, in cells, and the last place in pixels. */
static char places[256];
static int place_told = -1;

/* ---- Mock libkeiland, display, font, page, touch ---- */

uint64_t kl_monotonic_us(void) { return mock_clock_val; }
uint64_t kl_clock_us(void) { return mock_clock_val; }
struct kl_app *kl_app_open(const struct kl_app_options *o) { (void)o; return &mock_app_obj; }
const char *kl_app_language(const struct kl_app *a) { (void)a; return "en"; }
struct kl_window *kl_app_window_create(struct kl_app *a, const struct kl_window_options *o) { (void)a; (void)o; return &mock_win_obj; }
void kl_app_close(struct kl_app *a) { (void)a; }

int
kl_app_dispatch(struct kl_app *a, int t)
{
	(void)a;
	(void)t;
	if (script_pos < script_count)
		dispatch_budget = 1;
	else
		mock_clock_val += 500000ULL;
	return 0;
}

int
kl_app_take(struct kl_app *a, struct kl_app_event *e)
{
	(void)a;
	if (dispatch_budget <= 0 || script_pos >= script_count)
		return 0;
	dispatch_budget--;
	if (script[script_pos].busy >= 0) {
		scenario_step(&script[script_pos]);
		script_pos++;
		return 0;
	}
	memset(e, 0, sizeof(*e));
	e->kind = KL_APP_WINDOW;
	e->window = &mock_win_obj;
	e->input = script[script_pos].event;
	script_pos++;
	return 1;
}

int kl_app_post(struct kl_app *a, uint32_t c, void *d) { (void)a; (void)c; (void)d; return 0; }
void kl_app_wake(struct kl_app *a) { (void)a; }
int kl_app_process_poll(struct kl_app *a) { (void)a; return 0; }
int kl_app_has_timers(const struct kl_app *a) { (void)a; return 0; }
int kl_app_timer_wait(const struct kl_app *a, uint64_t n) { (void)a; (void)n; return -1; }
int kl_app_run_timers(struct kl_app *a, uint64_t n) { (void)a; (void)n; return 0; }
int kl_app_open_socket(struct kl_app *a, int f, int t, int p) { (void)a; (void)f; (void)t; (void)p; return -1; }
struct kl_window *kl_window_open(const struct kl_window_options *o) { (void)o; return &mock_win_obj; }
void kl_window_close(struct kl_window *w) { (void)w; }
int kl_window_dispatch(struct kl_window *w, int t) { (void)w; (void)t; return 0; }
int kl_window_take(struct kl_window *w, struct kl_window_event *e) { (void)w; (void)e; return 0; }
void kl_window_set_title(struct kl_window *w, const char *t) { (void)w; (void)t; }
void kl_window_size(const struct kl_window *w, uint32_t *pw, uint32_t *ph) { (void)w; *pw = 800U; *ph = 600U; }
unsigned kl_window_scale(const struct kl_window *w) { (void)w; return 96U; }
int kl_window_follow_scale(struct kl_window *w) { (void)w; return 0; }
int kl_window_present_resize(struct kl_window *w, uint32_t *pw, uint32_t *ph) { (void)w; (void)pw; (void)ph; return 0; }
int kl_window_present(struct kl_window *w, const uint32_t *p, size_t s) { (void)w; (void)p; (void)s; return 0; }
int kl_window_present_part(struct kl_window *w, const uint32_t *p, size_t s, const struct kl_rect *r) { (void)w; (void)p; (void)s; (void)r; return 0; }
int kl_window_present_parts(struct kl_window *w, const uint32_t *p, size_t s, const struct kl_rect *r, unsigned c) { (void)w; (void)p; (void)s; (void)r; (void)c; return 0; }
int kl_window_set_pacing(struct kl_window *w, unsigned f, unsigned m) { (void)w; (void)f; (void)m; return 0; }
int kl_window_frame_wait(const struct kl_window *w, uint64_t n) { (void)w; (void)n; return 0; }
int kl_window_set_configure_deferred(struct kl_window *w, int d) { (void)w; (void)d; return 0; }
void kl_window_copy(struct kl_window *w, const char *t, size_t l) { (void)w; (void)t; (void)l; }
size_t kl_window_paste(struct kl_window *w, char *t, size_t s) { (void)w; (void)t; (void)s; return 0U; }
int kl_window_can_paste(const struct kl_window *w) { (void)w; return 0; }
void kl_window_suppress_keyboard(struct kl_window *w, int e) { (void)w; (void)e; }
unsigned terminal_page_wants(void) { return 0U; }
int terminal_window_frame_wait(const struct terminal_window *w, uint64_t n) { (void)w; (void)n; return 0; }
int terminal_window_frame_ask(struct terminal_window *w, uint64_t n) { (void)w; (void)n; return 0; }
void terminal_window_frame_shown(struct terminal_window *w, int a, int e) { (void)w; (void)a; (void)e; }
void terminal_window_frame_forget(struct terminal_window *w) { (void)w; }
void kl_window_text_input(struct kl_window *w, int e) { (void)w; (void)e; }
unsigned kl_window_text_mode(const struct kl_window *w) { (void)w; return KL_TEXT_MODE_DIRECT; }

void kl_window_text_context(struct kl_window *w, const char *t, size_t c, size_t a, unsigned h, unsigned p) { (void)w; (void)t; (void)c; (void)a; (void)h; (void)p; }

/* The composed texts here all fit their input. */
const char *kl_window_preedit_text(const struct kl_window *w, const struct kl_window_event *e) { (void)w; return e->text; }


/* Keeps the cells from the grid's left the input method was told, each change of them. */
void
kl_window_text_cursor(struct kl_window *w, int x, int y, int width, int height)
{
	size_t used = strlen(places);

	(void)w;
	(void)y;
	(void)height;
	if (x == place_told)
		return;
	place_told = x;
	(void)snprintf(places + used, sizeof(places) - used, "%d ", x / width);
}

void kl_window_select(struct kl_window *w, const char *t, size_t l) { (void)w; (void)t; (void)l; }
int kl_window_selecting(const struct kl_window *w) { (void)w; return 0; }
size_t kl_window_paste_primary(struct kl_window *w, char *t, size_t s) { (void)w; (void)t; (void)s; return 0U; }
void kl_window_set_fullscreen(struct kl_window *w, int f) { (void)w; (void)f; }
void kl_window_set_cursor_hidden(struct kl_window *w, int hidden) { (void)w; (void)hidden; }
int kl_window_fullscreen(const struct kl_window *w) { (void)w; return 0; }
int kl_window_set_menu(struct kl_window *w, const struct kl_menu_entry *e, size_t c) { (void)w; (void)e; (void)c; return 0; }
int kl_window_set_action_state(struct kl_window *w, uint32_t a, unsigned s) { (void)w; (void)a; (void)s; return 0; }
int kl_window_popup_menu(struct kl_window *w, const struct kl_menu_entry *e, size_t c, int x, int y) { (void)w; (void)e; (void)c; (void)x; (void)y; return 0; }
int kl_window_set_tabs(struct kl_window *w, const struct kl_tab_entry *t, size_t c, unsigned o) { (void)w; (void)t; (void)c; (void)o; return 0; }
int kl_window_set_repeat(struct kl_window *w, int e) { (void)w; (void)e; return 0; }
void kl_window_answer_drop(struct kl_window *w, unsigned a, unsigned p) { (void)w; (void)a; (void)p; }
int kl_window_receive_drop(struct kl_window *w, char **d, size_t *l, unsigned *t) { (void)w; (void)d; (void)l; (void)t; return 0; }
void kl_window_finish_drop(struct kl_window *w, unsigned a) { (void)w; (void)a; }
int kl_window_accept_drops(struct kl_window *w, unsigned t) { (void)w; (void)t; return 0; }
int kl_window_repeat(struct kl_window *w, uint64_t n) { (void)w; (void)n; return 0; }
int kl_window_repeat_wait(const struct kl_window *w, uint64_t n) { (void)w; (void)n; return -1; }
void kl_window_edit_by_keys(struct kl_window *w) { (void)w; }
int kl_window_set_opaque(struct kl_window *w, int o) { (void)w; (void)o; return 0; }
int kl_window_drag_text(struct kl_window *w, const char *t, size_t l, uint32_t s) { (void)w; (void)t; (void)l; (void)s; return 0; }
int kl_window_selection_own(const struct kl_window *w, unsigned wh) { (void)w; (void)wh; return 0; }
size_t kl_window_take_drop(struct kl_window *w, char *t, size_t s, unsigned *tp) { (void)w; (void)t; (void)s; (void)tp; return 0U; }

int terminal_font_open(struct terminal_font *f, const char *p, const char *c, unsigned px) { (void)p; (void)c; (void)px; memset(f, 0, sizeof(*f)); f->cell_width = 8U; f->cell_height = 16U; return 0; }
int terminal_font_fallback(struct terminal_font *f, const char *p) { (void)f; (void)p; return 0; }
void terminal_font_emoji(struct terminal_font *f, const char *p) { (void)f; (void)p; }
int terminal_font_resize(struct terminal_font *f, unsigned px) { (void)f; (void)px; return 0; }
void terminal_font_close(struct terminal_font *f) { (void)f; }
int terminal_display_open(struct terminal_display **d, struct terminal_window *w, struct terminal_font *f) { (void)w; (void)f; *d = &mock_disp_obj; return 0; }
void terminal_display_close(struct terminal_display *d) { (void)d; }
int terminal_display_draw(struct terminal_display *d, struct terminal_screen *s, struct terminal_font *f, const struct terminal_window *w) { (void)d; (void)s; (void)f; scenario_drawn(w); return 0; }

int terminal_display_page(struct terminal_display *d, const uint32_t *px, uint32_t w, uint32_t h, const struct kl_rect *parts, unsigned count) { (void)d; (void)px; (void)w; (void)h; (void)parts; (void)count; return 0; }

int terminal_display_idle(struct terminal_display *d) { (void)d; return 1; }
void terminal_display_size(const struct terminal_display *d, uint32_t *w, uint32_t *h) { (void)d; *w = 800U; *h = 600U; }
const char *terminal_display_operation(const struct terminal_display *d, int *r) { (void)d; if (r != NULL) *r = 0; return "ok"; }
int terminal_display_resize(struct terminal_display *d, uint32_t w, uint32_t h) { (void)d; (void)w; (void)h; return 0; }
int terminal_display_present_wait(struct terminal_display *d) { (void)d; return 0; }
void terminal_settings_load(struct terminal_settings *s) { memset(s, 0, sizeof(*s)); }
int terminal_settings_save(const struct terminal_settings *s) { (void)s; return 0; }
int terminal_page_open(const struct terminal_page_program *p, const char *f, const char *fb) { (void)p; (void)f; (void)fb; return 0; }
void terminal_page_close(void) {}
void terminal_page_shown(struct terminal_window *w) { (void)w; }
void terminal_page_paste(const char *t, size_t l) { (void)t; (void)l; }
size_t terminal_page_copy_text(char *t, size_t s) { (void)t; (void)s; return 0U; }
int terminal_page_copy_emptied(void) { return 0; }
int terminal_page_draw(struct terminal_window *w, const struct terminal_page_state *st, uint32_t width, uint32_t height, const uint32_t **px, struct terminal_page_parts *parts) { (void)parts; (void)w; (void)st; (void)width; (void)height; (void)px; return 0; }
int terminal_page_input(struct terminal_window *w, const struct kl_window_event *e) { (void)w; (void)e; return 0; }
int terminal_page_text_wanted(void) { return 0; }
int terminal_page_moving(void) { return 0; }
void terminal_page_reset_scroll(void) {}
int terminal_touch_open(struct terminal_touch *t) { (void)t; return 0; }
void terminal_touch_close(struct terminal_touch *t) { (void)t; }
void terminal_touch_layout(struct terminal_touch *t, const void *s, unsigned ch, unsigned h, unsigned gh, unsigned v, int o) { (void)t; (void)s; (void)ch; (void)h; (void)gh; (void)v; (void)o; }
void terminal_touch_event(struct terminal_touch *t, const struct terminal_touch_event *e) { (void)t; (void)e; }
int terminal_touch_tick(struct terminal_touch *t, uint64_t n) { (void)t; (void)n; return 0; }
int terminal_touch_view(struct terminal_touch *t, unsigned *v, int *o) { (void)t; (void)v; (void)o; return 0; }
int terminal_touch_take_pointer(struct terminal_touch *t, struct terminal_touch_pointer *p) { (void)t; (void)p; return 0; }
uint64_t terminal_touch_clock(void) { return mock_clock_val; }

/* ---- Mock shells ---- */

struct mock_shell {
	struct terminal_connection base;
	int busy;
	int mode_error;
	char written[64];
	size_t written_length;
};

static struct mock_shell shells[2];
static unsigned shell_count;

/* Every draw: the question as the window had it, when it changed. */
static char seen[256];
static int seen_open;

static size_t
shell_read(struct terminal_connection *c, unsigned char *b, size_t n)
{
	(void)c;
	(void)b;
	(void)n;
	return 0U;
}

static int
shell_write(struct terminal_connection *c, const unsigned char *b, size_t n, size_t *w)
{
	struct mock_shell *shell = (struct mock_shell *)c;

	if (shell->written_length + n < sizeof(shell->written)) {
		memcpy(shell->written + shell->written_length, b, n);
		shell->written_length += n;
	}
	*w = n;
	return 0;
}

static int shell_resize(struct terminal_connection *c, unsigned cols, unsigned rows, unsigned w, unsigned h) { (void)c; (void)cols; (void)rows; (void)w; (void)h; return 0; }

static int
shell_mode(const struct terminal_connection *c, unsigned *m)
{
	const struct mock_shell *shell = (const struct mock_shell *)c;

	if (shell->mode_error)
		return ENOTSUP;
	*m = TERMINAL_MODE_ECHO | TERMINAL_MODE_LINES;
	if (shell->busy)
		*m |= TERMINAL_MODE_BUSY;
	return 0;
}

static unsigned shell_event(struct terminal_connection *c, const struct kl_app_event *ev) { (void)c; (void)ev; return 0U; }
static unsigned shell_pending(const struct terminal_connection *c) { (void)c; return 0U; }
static void shell_close(struct terminal_connection *c) { (void)c; }

static const struct terminal_connection_ops shell_ops = {
	shell_read,
	shell_write,
	shell_resize,
	shell_mode,
	shell_event,
	shell_pending,
	shell_close,
	NULL,
	NULL,
	NULL
};

static int
mock_connect(void *data, struct kl_app *app, uint32_t id, unsigned cols, unsigned rows,
    unsigned w, unsigned h, char *title, size_t size, struct terminal_connection **out)
{
	(void)data;
	(void)app;
	(void)id;
	(void)cols;
	(void)rows;
	(void)w;
	(void)h;
	assert(shell_count < 2U);
	(void)snprintf(title, size, "Shell");
	*out = &shells[shell_count].base;
	shell_count++;
	return 0;
}

static void
scenario_step(const struct step *step)
{
	shells[0].busy = step->busy;
}

static void
scenario_drawn(const struct terminal_window *window)
{
	size_t used = strlen(seen);

	if (window->close_open && !seen_open)
		(void)snprintf(seen + used, sizeof(seen) - used, "ask%s%u ", window->close_whole ? "-window-" : "-tab-", window->close_tab);
	else if (!window->close_open && seen_open)
		(void)snprintf(seen + used, sizeof(seen) - used, "gone ");
	seen_open = window->close_open;
}

/* ---- The steps of the scenarios ---- */

static void
push(const struct kl_window_event *ev, int busy)
{
	assert(script_count < MAX_SCRIPT_EVENTS);
	memset(&script[script_count], 0, sizeof(script[0]));
	if (ev != NULL)
		script[script_count].event = *ev;
	script[script_count].busy = busy;
	script_count++;
}

static void
push_close(void)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_CLOSE;
	push(&ev, -1);
}

static void
push_key(uint32_t code, int repeated)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_KEY;
	ev.code = code;
	ev.pressed = 1;
	ev.repeated = repeated;
	push(&ev, -1);
}

static void
push_text(const char *text)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(ev.text, sizeof(ev.text), "%s", text);
	push(&ev, -1);
}

static void
push_preedit(const char *text, int32_t begin, int32_t end)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TEXT_PREEDIT;
	(void)snprintf(ev.text, sizeof(ev.text), "%s", text);
	ev.begin = begin;
	ev.end = end;
	push(&ev, -1);
}

static void
push_action(uint32_t action)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_ACTION;
	ev.code = action;
	push(&ev, -1);
}

static void
push_tab(uint32_t code, int32_t id)
{
	struct kl_window_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TAB;
	ev.code = code;
	ev.id = id;
	push(&ev, -1);
}

/* Runs the terminal over the scenario's steps; the reason it ended goes to reason. */
static void
run(char *reason, size_t size)
{
	struct terminal_run_options opts;
	struct terminal_connector conn;
	struct terminal_run_result res;
	int status;

	memset(&conn, 0, sizeof(conn));
	conn.open = mock_connect;
	memset(&opts, 0, sizeof(opts));
	opts.title = "test";
	opts.present = KL_PRESENT_SHM;
	opts.pixels = 16U;
	opts.columns = 80U;
	opts.rows = 24U;
	opts.token = "close";
	opts.connector = &conn;
	opts.timeout = 1U;
	status = terminal_run(&opts, &res);
	CHECK(status == 0);
	(void)snprintf(reason, size, "%s", res.reason);
}

/* One scenario, by its number. */
static void
scenario(unsigned number)
{
	char reason[32];

	shells[0].base.ops = &shell_ops;
	shells[1].base.ops = &shell_ops;
	shells[0].busy = 1;

	switch (number) {
	case 0:
		/* A shell at its prompt closes at once. */
		shells[0].busy = 0;
		push_close();
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "closed") == 0);
		CHECK(seen[0] == '\0');
		break;
	case 1:
		/* A shell that cannot tell closes at once. */
		shells[0].mode_error = 1;
		push_close();
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "closed") == 0);
		break;
	case 2:
		/* A running program: asked; other keys and text go nowhere; Escape keeps it. */
		push_close();
		push_key(KEY_A, 0);
		push_text("abc");
		push_key(KEY_ENTER, 1);
		push_key(KEY_ESC, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "timeout") == 0);
		CHECK(strcmp(seen, "ask-window-1 gone ") == 0);
		CHECK(shells[0].written_length == 0U);
		break;
	case 3:
		/* The close again is the answer. */
		push_close();
		push_close();
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "closed") == 0);
		break;
	case 4:
		/* Enter closes. */
		push_close();
		push_key(KEY_ENTER, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "closed") == 0);
		CHECK(shells[0].written_length == 0U);
		break;
	case 5:
		/* So does KP Enter. */
		push_close();
		push_key(KEY_KPENTER, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "closed") == 0);
		break;
	case 6:
		/* The program ends: the question goes, the window stays. */
		push_close();
		push(NULL, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "timeout") == 0);
		CHECK(strcmp(seen, "ask-window-1 gone ") == 0);
		break;
	case 7:
		/* Close Window from the menu asks, and again closes. */
		push_action(TERMINAL_ACTION_CLOSE);
		push_action(TERMINAL_ACTION_CLOSE);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "menu-close") == 0);
		CHECK(strcmp(seen, "ask-window-1 ") == 0);
		break;
	case 8:
		/* Close Tab asks for the tab, and Enter closes it (the last one ends the terminal). */
		push_action(TERMINAL_ACTION_CLOSE_TAB);
		push_key(KEY_ENTER, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "tabs-closed") == 0);
		CHECK(strcmp(seen, "ask-tab-1 ") == 0);
		break;
	case 9:
		/* The window closed with a program in a tab not shown: that tab is shown and asked about. */
		push_action(TERMINAL_ACTION_NEW_TAB);
		push_close();
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "timeout") == 0);
		CHECK(strcmp(seen, "ask-window-1 ") == 0);
		break;
	case 10:
		/* The x of a tab not shown, with a program: shown and asked; the x again closes that tab only. */
		push_action(TERMINAL_ACTION_NEW_TAB);
		push_tab(KL_WINDOW_TAB_CLOSE, 1);
		push_tab(KL_WINDOW_TAB_CLOSE, 1);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "timeout") == 0);
		CHECK(strcmp(seen, "ask-tab-1 gone ") == 0);
		break;
	case 11:
		/* Moving to another tab takes the question away: the next close asks again. */
		push_action(TERMINAL_ACTION_NEW_TAB);
		push_tab(KL_WINDOW_TAB_CLOSE, 1);
		push_tab(KL_WINDOW_TAB_CHOSEN, 2);
		push_tab(KL_WINDOW_TAB_CHOSEN, 1);
		push_tab(KL_WINDOW_TAB_CLOSE, 1);
		run(reason, sizeof(reason));
		CHECK(strcmp(reason, "timeout") == 0);
		CHECK(strcmp(seen, "ask-tab-1 gone ask-tab-1 ") == 0);
		break;
	case 12:
		/* A reading and its first part's candidates stay at the cursor (after the shell's one character); the second part's open at its start, past the wide character before it, and the next one's at its own. */
		push_preedit("\xe3\x81\x82\xe3\x81\x84", 6, 6);
		push_preedit("\xe4\xba\x9c" "b", 0, 3);
		push_preedit("\xe4\xba\x9c\xe4\xba\x9c" "b", 0, 6);
		push_preedit("\xe4\xba\x9c" "bcd", 4, 5);
		push_preedit("\xe4\xba\x9c" "bcccd", 4, 7);
		push_preedit("\xe4\xba\x9c" "bcccd", 7, 8);
		push_preedit("", 0, 0);
		run(reason, sizeof(reason));
		CHECK(strcmp(places, "1 4 7 1 ") == 0);
		if (failures != 0)
			fprintf(stderr, "places: %s\n", places);
		break;
	default:
		break;
	}
}

#define SCENARIOS	13U

int
main(void)
{
	unsigned number;
	unsigned failed = 0U;
	int status;
	pid_t child;

	for (number = 0U; number < SCENARIOS; number++) {
		fflush(stdout);
		child = fork();
		if (child == 0) {
			scenario(number);
			if (failures != 0) {
				fprintf(stderr, "scenario %u saw: %s\n", number, seen);
				_exit(1);
			}
			_exit(0);
		}
		if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			failed++;
	}

	if (failed != 0U) {
		printf("terminal-close-host-test: FAIL (%u of %u scenarios)\n", failed, SCENARIOS);
		return 1;
	}
	printf("terminal-close-host-test: PASS (%u scenarios)\n", SCENARIOS);
	return 0;
}
