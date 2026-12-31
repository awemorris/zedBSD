/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Terminal's context menu: the right button's press, and a finger held
 * still and lifted, open the menu at that place with the menus' own items
 * and states, and neither they nor the press that closes the menu reach the
 * selection.  The terminal's run and its real touch screen run with a mock
 * window system and mock shells.  Each scenario runs in a process of its own
 * and is a list of steps: an input of the window, bytes a shell writes, time
 * passing, or a check.
 *
 *   sh tests/terminal-context-menu-host-test.sh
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

#define MAX_STEPS	256U
#define QUEUE_BYTES	4096U

/* The mock font's cell, the padding at the base scale, and the grid's height in rows. */
#define CELL_WIDTH	8U
#define CELL_HEIGHT	16U
#define PADDING		8U
#define ROWS		24U

/* The most items a popup is recorded with. */
#define POPUP_ITEMS	16U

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
static uint32_t mock_width = 80U * CELL_WIDTH + 2U * PADDING;

/* What a step does. */
enum step_kind {
	STEP_EVENT,
	STEP_FEED,
	STEP_WAIT,
	STEP_POINTER,
	STEP_TOUCH,
	STEP_CHECK,
	STEP_NOTHING
};

/*
 * A step: its event, the text fed to the shell, the time that passes in
 * microseconds, a pointer's or finger's place in pixels, or a check.  A
 * button press with soon follows the last input at once, so it makes a
 * double click with it; a release with soon has its press's own time, as a
 * touch pad's tap gives them.
 */
struct step {
	enum step_kind kind;
	struct kl_window_event event;
	const char *text;
	uint64_t wait;
	int soon;
	void (*check)(void);
};

static struct step script[MAX_STEPS];
static unsigned script_count;
static unsigned script_pos;
static int dispatch_budget;

/* The screen and the window as last drawn. */
static struct terminal_screen *active;
static const struct terminal_window *window_seen;

/* How often a text was dragged out. */
static unsigned drags;

/* The context menus opened: how many, where the last one was, and what it held. */
static unsigned popups;
static int popup_x;
static int popup_y;
static struct kl_menu_entry popup_items[POPUP_ITEMS];
static size_t popup_count;
static unsigned popup_copy_state;

/* The actions' states as the menus were told last, by action. */
static unsigned action_states[256];

/* The pointer inputs' time, in microseconds: each press a second after the last input unless it says soon. */
static uint64_t pointer_time = 5000000ULL;

/* The mock shell: the bytes it has still to write. */
struct mock_shell {
	struct terminal_connection base;
	char queue[QUEUE_BYTES];
	size_t length;
	size_t taken;
};

static struct mock_shell shells[2];
static unsigned shell_count;

/* ---- Mock libkeiland, display, font, page ---- */

uint64_t kl_clock_us(void) { return mock_clock_val; }
struct kl_app *kl_app_open(const struct kl_app_options *o) { (void)o; return &mock_app_obj; }
const char *kl_app_language(const struct kl_app *a) { (void)a; return "en"; }
struct kl_window *kl_app_window_create(struct kl_app *a, const struct kl_window_options *o) { (void)a; (void)o; return &mock_win_obj; }
void kl_app_close(struct kl_app *a) { (void)a; }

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

void kl_window_text_cursor(struct kl_window *w, int x, int y, int width, int height) { (void)w; (void)x; (void)y; (void)width; (void)height; }
void kl_window_select(struct kl_window *w, const char *t, size_t l) { (void)w; (void)t; (void)l; }
int kl_window_selecting(const struct kl_window *w) { (void)w; return 0; }
size_t kl_window_paste_primary(struct kl_window *w, char *t, size_t s) { (void)w; (void)t; (void)s; return 0U; }
void kl_window_set_fullscreen(struct kl_window *w, int f) { (void)w; (void)f; }
void kl_window_set_cursor_hidden(struct kl_window *w, int hidden) { (void)w; (void)hidden; }
int kl_window_fullscreen(const struct kl_window *w) { (void)w; return 0; }
int kl_window_set_menu(struct kl_window *w, const struct kl_menu_entry *e, size_t c) { (void)w; (void)e; (void)c; return 0; }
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
int kl_window_selection_own(const struct kl_window *w, unsigned wh) { (void)w; (void)wh; return 0; }
size_t kl_window_take_drop(struct kl_window *w, char *t, size_t s, unsigned *tp) { (void)w; (void)t; (void)s; (void)tp; return 0U; }

int terminal_font_open(struct terminal_font *f, const char *p, const char *c, unsigned px) { (void)p; (void)c; (void)px; memset(f, 0, sizeof(*f)); f->cell_width = 8U; f->cell_height = 16U; return 0; }
int terminal_font_fallback(struct terminal_font *f, const char *p) { (void)f; (void)p; return 0; }
void terminal_font_emoji(struct terminal_font *f, const char *p) { (void)f; (void)p; }
int terminal_font_resize(struct terminal_font *f, unsigned px) { (void)f; (void)px; return 0; }
void terminal_font_close(struct terminal_font *f) { (void)f; }
int terminal_display_open(struct terminal_display **d, struct terminal_window *w, struct terminal_font *f) { (void)w; (void)f; *d = &mock_disp_obj; return 0; }
void terminal_display_close(struct terminal_display *d) { (void)d; }

int terminal_display_page(struct terminal_display *d, const uint32_t *px, uint32_t w, uint32_t h, const struct kl_rect *parts, unsigned count) { (void)d; (void)px; (void)w; (void)h; (void)parts; (void)count; return 0; }

int terminal_display_idle(struct terminal_display *d) { (void)d; return 1; }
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
int terminal_page_text_wanted(void) { return 0; }
int terminal_page_moving(void) { return 0; }
void terminal_page_reset_scroll(void) {}

/* ---- The menus' calls, recorded ---- */

/* The words of another language: each text marked, so a menu's words show they were translated. */
const char *
kl_tr(
	const char *text)
{
	static char words[64][64];
	static unsigned used;
	unsigned index;

	for (index = 0U; index < used; index++) {
		if (strcmp(words[index] + 2, text) == 0)
			return words[index];
	}
	if (used == 64U || strlen(text) >= sizeof(words[0]) - 2U)
		return text;
	(void)snprintf(words[used], sizeof(words[0]), "t:%s", text);
	return words[used++];
}

int kl_tr_open(const char *a, const char *l) { (void)a; (void)l; return 0; }

int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	(void)window;
	assert(action < 256U);
	action_states[action] = state;
	return 0;
}

int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	size_t index;

	(void)window;
	assert(count <= POPUP_ITEMS);
	popups++;
	popup_x = x;
	popup_y = y;
	popup_count = count;
	for (index = 0U; index < count; index++)
		popup_items[index] = entries[index];
	popup_copy_state = action_states[TERMINAL_ACTION_COPY];
	return 0;
}

/* The settings' page takes every input, as the real one takes a button. */
int terminal_page_input(struct terminal_window *w, const struct kl_window_event *e) { (void)w; (void)e; return 1; }

/* ---- The window system this test drives ---- */

int
kl_app_dispatch(
	struct kl_app *a,
	int t)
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
kl_app_take(
	struct kl_app *a,
	struct kl_app_event *e)
{
	struct mock_shell *shell;
	struct step *step;
	size_t length;

	(void)a;
	if (dispatch_budget <= 0 || script_pos >= script_count)
		return 0;
	dispatch_budget--;
	step = &script[script_pos];
	script_pos++;

	switch (step->kind) {
	case STEP_FEED:
		shell = &shells[0];
		length = strlen(step->text);
		assert(shell->length + length <= sizeof(shell->queue));
		memcpy(shell->queue + shell->length, step->text, length);
		shell->length += length;
		return 0;
	case STEP_WAIT:
		mock_clock_val += step->wait;
		return 0;
	case STEP_CHECK:
		assert(active != NULL);
		step->check();
		return 0;
	case STEP_NOTHING:
		return 0;
	case STEP_POINTER:
		if (step->event.kind == KL_WINDOW_BUTTON) {
			if (step->event.pressed || !step->soon)
				pointer_time += 100000ULL;
			if (step->event.pressed && !step->soon)
				pointer_time += 1000000ULL;
		}
		step->event.time_us = pointer_time;
		break;
	case STEP_TOUCH:
		step->event.time_us = mock_clock_val;
		step->event.arrival_us = mock_clock_val;
		break;
	default:
		break;
	}

	memset(e, 0, sizeof(*e));
	e->kind = KL_APP_WINDOW;
	e->window = &mock_win_obj;
	e->input = step->event;
	return 1;
}

void
kl_window_size(
	const struct kl_window *w,
	uint32_t *pw,
	uint32_t *ph)
{
	(void)w;
	*pw = mock_width;
	*ph = ROWS * CELL_HEIGHT + 2U * PADDING;
}

void
terminal_display_size(
	const struct terminal_display *d,
	uint32_t *w,
	uint32_t *h)
{
	(void)d;
	*w = mock_width;
	*h = ROWS * CELL_HEIGHT + 2U * PADDING;
}

int
terminal_display_draw(
	struct terminal_display *d,
	struct terminal_screen *s,
	struct terminal_font *f,
	const struct terminal_window *w)
{
	(void)d;
	(void)f;
	active = s;
	window_seen = w;
	return 0;
}

int
kl_window_drag_text(
	struct kl_window *w,
	const char *t,
	size_t l,
	uint32_t s)
{
	(void)w;
	(void)t;
	(void)l;
	(void)s;
	drags++;
	return 0;
}

/* ---- Mock shells ---- */

static size_t
shell_read(struct terminal_connection *c, unsigned char *b, size_t n)
{
	struct mock_shell *shell = (struct mock_shell *)c;
	size_t count;

	count = shell->length - shell->taken;
	if (count > n)
		count = n;
	memcpy(b, shell->queue + shell->taken, count);
	shell->taken += count;
	return count;
}

static int shell_write(struct terminal_connection *c, const unsigned char *b, size_t n, size_t *w) { (void)c; (void)b; *w = n; return 0; }
static int shell_resize(struct terminal_connection *c, unsigned cols, unsigned rows, unsigned w, unsigned h) { (void)c; (void)cols; (void)rows; (void)w; (void)h; return 0; }
static int shell_mode(const struct terminal_connection *c, unsigned *m) { (void)c; *m = TERMINAL_MODE_ECHO | TERMINAL_MODE_LINES; return 0; }
static unsigned shell_event(struct terminal_connection *c, const struct kl_app_event *ev) { (void)c; (void)ev; return 0U; }
static void shell_close(struct terminal_connection *c) { (void)c; }

static unsigned
shell_pending(const struct terminal_connection *c)
{
	const struct mock_shell *shell = (const struct mock_shell *)c;

	if (shell->taken < shell->length)
		return TERMINAL_READY_OUTPUT;
	return 0U;
}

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
	shells[shell_count].base.ops = &shell_ops;
	*out = &shells[shell_count].base;
	shell_count++;
	return 0;
}

/* ---- The steps ---- */

static struct step *
add(
	enum step_kind kind)
{
	struct step *step;

	assert(script_count < MAX_STEPS);
	step = &script[script_count];
	script_count++;
	memset(step, 0, sizeof(*step));
	step->kind = kind;
	return step;
}

/* Lets the loop finish what the step before started. */
static void
settle(void)
{
	(void)add(STEP_NOTHING);
	(void)add(STEP_NOTHING);
}

static void
feed(
	const char *text)
{
	unsigned round;

	add(STEP_FEED)->text = text;
	for (round = 0U; round < 4U; round++)
		settle();
}

static void
check(
	void (*function)(void))
{
	add(STEP_CHECK)->check = function;
}

/* The middle of a column of the grid's row, in pixels. */
static double
column_x(
	unsigned column)
{
	return (double)(PADDING + column * CELL_WIDTH + CELL_WIDTH / 2U);
}

static double
row_y(
	unsigned row)
{
	return (double)(PADDING + row * CELL_HEIGHT + CELL_HEIGHT / 2U);
}

static struct step *
pointer(
	uint32_t kind,
	uint32_t code,
	int pressed,
	unsigned column,
	unsigned row)
{
	struct step *step;

	/* A button acts where the pointer last moved: a motion there first. */
	if (kind == KL_WINDOW_BUTTON) {
		step = add(STEP_POINTER);
		step->event.kind = KL_WINDOW_MOTION;
		step->event.x = column_x(column);
		step->event.y = row_y(row);
	}

	step = add(STEP_POINTER);
	step->event.kind = kind;
	step->event.code = code;
	step->event.pressed = pressed;
	step->event.x = column_x(column);
	step->event.y = row_y(row);
	settle();
	return step;
}

static void
left(
	int pressed,
	unsigned column,
	unsigned row)
{
	(void)pointer(KL_WINDOW_BUTTON, 0x110U, pressed, column, row);
}

static void
right(
	int pressed,
	unsigned column,
	unsigned row)
{
	(void)pointer(KL_WINDOW_BUTTON, 0x111U, pressed, column, row);
}

static void
motion(
	unsigned column,
	unsigned row)
{
	(void)pointer(KL_WINDOW_MOTION, 0U, 0, column, row);
}

/* A double click, which selects the word under it. */
static void
double_click(
	unsigned column,
	unsigned row)
{
	left(1, column, row);
	left(0, column, row);
	pointer(KL_WINDOW_BUTTON, 0x110U, 1, column, row)->soon = 1;
	left(0, column, row);
}

/* A finger's input at a place in pixels. */
static void
touch_at(
	uint32_t kind,
	double x,
	double y)
{
	struct step *step;

	step = add(STEP_TOUCH);
	step->event.kind = kind;
	step->event.id = 1;
	step->event.serial = 7U;
	step->event.x = x;
	step->event.y = y;
	settle();
}

static void
touch(
	uint32_t kind,
	unsigned column,
	unsigned row)
{
	touch_at(kind, column_x(column), row_y(row));
}

/* Time passing, past a long press's. */
static void
hold(void)
{
	add(STEP_WAIT)->wait = 700000ULL;
	settle();
}

static void
action(
	uint32_t code)
{
	struct step *step;

	step = add(STEP_EVENT);
	step->event.kind = KL_WINDOW_ACTION;
	step->event.code = code;
	settle();
}

/* ---- What the checks read ---- */

static const char *
selected_text(void)
{
	static char text[8192];
	size_t length;

	length = 0U;
	if (active->range)
		length = terminal_screen_text(active, text, sizeof(text) - 1U);
	text[length] = '\0';
	return text;
}

/* Where the popup was opened is the middle of a column of a row. */
static void
popup_is_at(
	unsigned column,
	unsigned row)
{
	CHECK(popup_x == (int)column_x(column));
	CHECK(popup_y == (int)row_y(row));
}

/* The popup holds Copy, Paste, a line, Select All, Find, a line, Clear Screen, as the menus show them. */
static void
popup_holds_the_items(void)
{
	static const char *const labels[] = { "t:Copy", "t:Paste", "", "t:Select All", "t:Find...", "", "t:Clear Screen" };
	static const uint32_t actions[] = { TERMINAL_ACTION_COPY, TERMINAL_ACTION_PASTE, 0U, TERMINAL_ACTION_SELECT_ALL, TERMINAL_ACTION_FIND, 0U, TERMINAL_ACTION_CLEAR };
	size_t index;

	CHECK(popup_count == 7U);
	if (popup_count != 7U)
		return;
	for (index = 0U; index < popup_count; index++) {
		CHECK(popup_items[index].parent == KL_MENU_ROOT);
		CHECK(strcmp(popup_items[index].label, labels[index]) == 0);
		CHECK(popup_items[index].action == actions[index]);
		CHECK((popup_items[index].type == KL_MENU_ITEM_SEPARATOR) == (actions[index] == 0U));
	}
	CHECK(popup_items[0].modifiers == (KL_MENU_CTRL | KL_MENU_SHIFT));
	CHECK(popup_items[0].keysym == 'c');
}

/* ---- The right button ---- */

static void
nothing_chosen(void)
{
	CHECK(popups == 1U);
	popup_is_at(20U, 3U);
	popup_holds_the_items();
	CHECK((popup_copy_state & KL_ACTION_DISABLED) != 0U);
	CHECK(!active->range);
	CHECK(!active->selected);
}

static void
all_chosen(void)
{
	CHECK(active->selected);
	CHECK(popups == 1U);
}

static void
all_still_chosen(void)
{
	CHECK(popups == 2U);
	CHECK((popup_copy_state & KL_ACTION_DISABLED) == 0U);
	CHECK(active->selected);
}

static void
word_chosen(void)
{
	CHECK(strcmp(selected_text(), "beta") == 0);
}

static void
word_kept(void)
{
	CHECK(popups == 1U);
	CHECK((popup_copy_state & KL_ACTION_DISABLED) == 0U);
	CHECK(strcmp(selected_text(), "beta") == 0);
	CHECK(drags == 0U);
}

/* The press that closes the menu goes to the compositor; only its release comes. */
static void
word_still_kept(void)
{
	CHECK(popups == 1U);
	CHECK(strcmp(selected_text(), "beta") == 0);
}

static void
dragged_selection_kept(void)
{
	CHECK(popups == 1U);
	CHECK(strcmp(selected_text(), "alpha be") == 0);
}

static void
no_popup(void)
{
	CHECK(popups == 0U);
}

/* ---- The finger ---- */

static void
held_word(void)
{
	CHECK(popups == 1U);
	popup_is_at(7U, 0U);
	popup_holds_the_items();
	CHECK((popup_copy_state & KL_ACTION_DISABLED) == 0U);
	CHECK(strcmp(selected_text(), "beta") == 0);
}

/* The drag after a hold grows the held word by whole words, as a double click's drag does. */
static void
extended_no_popup(void)
{
	CHECK(popups == 0U);
	CHECK(strcmp(selected_text(), "beta gamma") == 0);
}

/* The other way the held word stays whole. */
static void
extended_back(void)
{
	CHECK(popups == 0U);
	CHECK(strcmp(selected_text(), "alpha beta") == 0);
}

/* A touch pad's tap and drag still selects the characters from the tapped cell. */
static void
characters_chosen(void)
{
	CHECK(strcmp(selected_text(), "eta ga") == 0);
}

static void
dragged_out(void)
{
	CHECK(popups == 0U);
	CHECK(drags == 1U);
	CHECK(strcmp(selected_text(), "beta") == 0);
}

static void
cancelled_kept(void)
{
	CHECK(popups == 0U);
	CHECK(strcmp(selected_text(), "beta") == 0);
}

/* ---- The scenarios ---- */

static const char screen_text[] = "alpha beta gamma\r\nsecond line\r\n";

static void
build(
	unsigned number)
{
	feed(screen_text);
	switch (number) {
	case 0:
		/* A right click with nothing selected: the menu there, Copy off; a choice acts as the bar's. */
		right(1, 20U, 3U);
		right(0, 20U, 3U);
		check(nothing_chosen);
		action(TERMINAL_ACTION_SELECT_ALL);
		check(all_chosen);
		right(1, 2U, 5U);
		right(0, 2U, 5U);
		check(all_still_chosen);
		break;
	case 1:
		/* A right click elsewhere keeps the word; the release of the closing press does nothing. */
		double_click(7U, 0U);
		check(word_chosen);
		right(1, 30U, 4U);
		right(0, 30U, 4U);
		check(word_kept);
		left(0, 2U, 1U);
		check(word_still_kept);
		motion(5U, 1U);
		check(word_still_kept);
		break;
	case 2:
		/* A right press while the left button drags a selection ends the drag where it is. */
		left(1, 0U, 0U);
		motion(7U, 0U);
		right(1, 7U, 0U);
		motion(3U, 1U);
		check(dragged_selection_kept);
		break;
	case 3:
		/* A right press while the left button rests on the selection keeps it and drags nothing. */
		double_click(7U, 0U);
		left(1, 7U, 0U);
		right(1, 7U, 0U);
		motion(20U, 3U);
		check(word_kept);
		break;
	case 4:
		/* The settings' tab takes the right button. */
		action(TERMINAL_ACTION_SETTINGS);
		right(1, 7U, 0U);
		right(0, 7U, 0U);
		check(no_popup);
		break;
	case 5:
		/* A finger held still on a word, then lifted: the word and the menu. */
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		hold();
		check(no_popup);
		touch(KL_WINDOW_TOUCH_UP, 7U, 0U);
		check(held_word);
		break;
	case 6:
		/* A finger held still on the selection, then lifted: the selection stays, nothing is dragged. */
		double_click(7U, 0U);
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		hold();
		touch(KL_WINDOW_TOUCH_UP, 7U, 0U);
		check(word_kept);
		motion(20U, 3U);
		check(word_kept);
		break;
	case 7:
		/* A finger held, then moved on: the selection grows and no menu opens. */
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		hold();
		touch(KL_WINDOW_TOUCH_MOTION, 12U, 0U);
		touch(KL_WINDOW_TOUCH_UP, 12U, 0U);
		check(extended_no_popup);
		break;
	case 8:
		/* A finger held on the selection, then moved within the cell far enough: the text is dragged out, no menu. */
		double_click(7U, 0U);
		touch_at(KL_WINDOW_TOUCH_DOWN, column_x(7U) - 3.0, row_y(0U));
		hold();
		touch_at(KL_WINDOW_TOUCH_MOTION, column_x(7U) + 3.0, row_y(0U));
		touch_at(KL_WINDOW_TOUCH_UP, column_x(7U) + 3.0, row_y(0U));
		check(dragged_out);
		break;
	case 9:
		/* A held finger the compositor takes away: no menu, and the selection stays. */
		double_click(7U, 0U);
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		hold();
		touch(KL_WINDOW_TOUCH_CANCEL, 7U, 0U);
		check(cancelled_kept);
		break;
	case 10:
		/* A tap opens no menu. */
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		touch(KL_WINDOW_TOUCH_UP, 7U, 0U);
		hold();
		check(no_popup);
		break;
	case 11:
		/* A finger held, then moved back past the word before: both words, whole. */
		touch(KL_WINDOW_TOUCH_DOWN, 7U, 0U);
		hold();
		touch(KL_WINDOW_TOUCH_MOTION, 2U, 0U);
		check(extended_back);
		touch(KL_WINDOW_TOUCH_MOTION, 12U, 0U);
		touch(KL_WINDOW_TOUCH_UP, 12U, 0U);
		check(extended_no_popup);
		break;
	case 12:
		/* A double click held, then moved: by whole words. */
		left(1, 7U, 0U);
		left(0, 7U, 0U);
		pointer(KL_WINDOW_BUTTON, 0x110U, 1, 7U, 0U)->soon = 1;
		motion(12U, 0U);
		left(0, 12U, 0U);
		check(extended_no_popup);
		break;
	case 13:
		/* A touch pad's tap (its press and release at one time), then a held press moved: by characters. */
		left(1, 7U, 0U);
		pointer(KL_WINDOW_BUTTON, 0x110U, 0, 7U, 0U)->soon = 1;
		pointer(KL_WINDOW_BUTTON, 0x110U, 1, 7U, 0U)->soon = 1;
		motion(12U, 0U);
		left(0, 12U, 0U);
		check(characters_chosen);
		break;
	default:
		break;
	}
}

#define SCENARIOS	14U

/* Runs one scenario over its steps. */
static void
scenario(
	unsigned number)
{
	static const struct terminal_page_program page_program;
	struct terminal_run_options opts;
	struct terminal_connector conn;
	struct terminal_run_result res;
	int status;

	build(number);

	memset(&conn, 0, sizeof(conn));
	conn.open = mock_connect;
	memset(&opts, 0, sizeof(opts));
	opts.title = "test";
	opts.present = KL_PRESENT_SHM;
	opts.pixels = 16U;
	opts.columns = 80U;
	opts.rows = ROWS;
	opts.token = "context-menu";
	opts.connector = &conn;
	opts.page = &page_program;
	opts.timeout = 100U;
	status = terminal_run(&opts, &res);
	CHECK(status == 0);
	CHECK(strcmp(res.reason, "timeout") == 0);
	CHECK(script_pos == script_count);
}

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
				fprintf(stderr, "scenario %u: %d of %d checks failed\n", number, failures, checks);
				_exit(1);
			}
			_exit(0);
		}
		if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fprintf(stderr, "scenario %u failed\n", number);
			failed++;
		}
	}

	if (failed != 0U) {
		printf("terminal-context-menu-host-test: FAIL (%u of %u scenarios)\n", failed, SCENARIOS);
		return 1;
	}
	printf("terminal-context-menu-host-test: PASS (%u scenarios)\n", SCENARIOS);
	return 0;
}
