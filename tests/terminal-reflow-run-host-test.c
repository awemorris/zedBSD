/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cells run.c remembers across a change of the window's width (the
 * selection's anchor, the last click, the word held and the search's match)
 * go with their characters when the long lines are laid out again: the
 * terminal's run with a mock window system and mock shells.  Each scenario
 * runs in a process of its own and is a list of steps: an input of the
 * window, bytes a shell writes, a new width, or a check of the screen.
 *
 *   sh tests/terminal-reflow-run-host-test.sh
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
#define QUEUE_BYTES	(512U * 1024U)

/* The mock font's cell, the padding at the base scale, and the grid's height in rows. */
#define CELL_WIDTH	8U
#define CELL_HEIGHT	16U
#define PADDING		8U
#define ROWS		24U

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
	STEP_WIDTH,
	STEP_POINTER,
	STEP_CHECK,
	STEP_NOTHING
};

/*
 * A step: its event, the shell and text fed, the new width in columns, a
 * pointer input on a cell, or a check.  The pointer's line is a line of the
 * screen, turned into a row when the step is taken (with by_row, the row
 * itself); a press with soon follows the last input at once, so it makes a
 * double click with it.
 */
struct step {
	enum step_kind kind;
	struct kl_window_event event;
	unsigned shell;
	const char *text;
	unsigned columns;
	unsigned column;
	unsigned long line;
	int by_row;
	int soon;
	void (*check)(void);
};

static struct step script[MAX_STEPS];
static unsigned script_count;
static unsigned script_pos;
static int dispatch_budget;

/* The screen and the window as last drawn (the active tab's). */
static struct terminal_screen *active;
static const struct terminal_window *window_seen;

/* How often a text was dragged out. */
static unsigned drags;

/* The pointer inputs' time, in microseconds: each press a second after the last input unless it says soon. */
static uint64_t pointer_time = 5000000ULL;

/* The mock shells: the bytes each has still to write. */
struct mock_shell {
	struct terminal_connection base;
	char queue[QUEUE_BYTES];
	size_t length;
	size_t taken;
};

static struct mock_shell shells[2];
static unsigned shell_count;

/* ---- Mock libkeiland, display, font, page, touch ---- */

uint64_t kl_monotonic_us(void) { return mock_clock_val; }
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


/* ---- The window system this test drives ---- */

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
	struct mock_shell *shell;
	struct step *step;
	unsigned long top;
	unsigned long row;
	size_t length;

	(void)a;
	if (dispatch_budget <= 0 || script_pos >= script_count)
		return 0;
	dispatch_budget--;
	step = &script[script_pos];
	script_pos++;

	switch (step->kind) {
	case STEP_FEED:
		shell = &shells[step->shell];
		length = strlen(step->text);
		assert(shell->length + length <= sizeof(shell->queue));
		memcpy(shell->queue + shell->length, step->text, length);
		shell->length += length;
		return 0;
	case STEP_CHECK:
		assert(active != NULL);
		step->check();
		return 0;
	case STEP_NOTHING:
		return 0;
	case STEP_WIDTH:
		mock_width = step->columns * CELL_WIDTH + 2U * PADDING;
		break;
	case STEP_POINTER:
		assert(active != NULL);
		row = step->line;
		if (!step->by_row) {
			top = terminal_screen_view_line(active, 0U);
			CHECK(step->line >= top && step->line < top + active->rows);
			row = step->line - top;
		}
		step->event.x = (double)(PADDING + step->column * CELL_WIDTH + CELL_WIDTH / 2U);
		step->event.y = (double)(PADDING + row * CELL_HEIGHT + CELL_HEIGHT / 2U);
		if (step->event.kind == KL_WINDOW_BUTTON) {
			pointer_time += 100000ULL;
			if (step->event.pressed && !step->soon)
				pointer_time += 1000000ULL;
		}
		step->event.time_us = pointer_time;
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
kl_window_size(const struct kl_window *w, uint32_t *pw, uint32_t *ph)
{
	(void)w;
	*pw = mock_width;
	*ph = ROWS * CELL_HEIGHT + 2U * PADDING;
}

void
terminal_display_size(const struct terminal_display *d, uint32_t *w, uint32_t *h)
{
	(void)d;
	*w = mock_width;
	*h = ROWS * CELL_HEIGHT + 2U * PADDING;
}

int
terminal_display_draw(struct terminal_display *d, struct terminal_screen *s, struct terminal_font *f, const struct terminal_window *w)
{
	(void)d;
	(void)f;
	active = s;
	window_seen = w;
	return 0;
}

int
kl_window_drag_text(struct kl_window *w, const char *t, size_t l, uint32_t s)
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
add(enum step_kind kind)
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
feed(unsigned shell, const char *text)
{
	struct step *step;
	unsigned round;

	step = add(STEP_FEED);
	step->shell = shell;
	step->text = text;

	/* A large output is read over several rounds. */
	for (round = 0U; round < 4U; round++)
		settle();
}

static void
check(void (*function)(void))
{
	add(STEP_CHECK)->check = function;
}

static void
width(unsigned columns)
{
	struct step *step;

	step = add(STEP_WIDTH);
	step->columns = columns;
	step->event.kind = KL_WINDOW_RESIZE;
	settle();
}

static struct step *
pointer(uint32_t kind, int pressed, unsigned column, unsigned long line, uint32_t modifiers)
{
	struct step *step;

	/* A button acts where the pointer last moved: a motion there first. */
	if (kind == KL_WINDOW_BUTTON) {
		step = add(STEP_POINTER);
		step->column = column;
		step->line = line;
		step->event.kind = KL_WINDOW_MOTION;
		step->event.modifiers = modifiers;
	}

	step = add(STEP_POINTER);
	step->column = column;
	step->line = line;
	step->event.kind = kind;
	step->event.pressed = pressed;
	step->event.modifiers = modifiers;
	if (kind == KL_WINDOW_BUTTON)
		step->event.code = 0x110U;
	settle();
	return step;
}

static void
press(unsigned column, unsigned long line)
{
	(void)pointer(KL_WINDOW_BUTTON, 1, column, line, 0U);
}

static void
release(unsigned column, unsigned long line)
{
	(void)pointer(KL_WINDOW_BUTTON, 0, column, line, 0U);
}

static void
click(unsigned column, unsigned long line, uint32_t modifiers)
{
	(void)pointer(KL_WINDOW_BUTTON, 1, column, line, modifiers);
	release(column, line);
}

/* A click on a row of the view, whatever line it shows. */
static void
click_row(unsigned column, unsigned row, uint32_t modifiers)
{
	unsigned first;
	unsigned index;

	first = script_count;
	pointer(KL_WINDOW_BUTTON, 1, column, row, modifiers);
	pointer(KL_WINDOW_BUTTON, 0, column, row, 0U);
	for (index = first; index < script_count; index++)
		script[index].by_row = 1;
}

static void
motion(unsigned column, unsigned long line)
{
	(void)pointer(KL_WINDOW_MOTION, 0, column, line, 0U);
}

/* A double click whose second press stays held. */
static void
double_press(unsigned column, unsigned long line)
{
	click(column, line, 0U);
	pointer(KL_WINDOW_BUTTON, 1, column, line, 0U)->soon = 1;
}

static void
action(uint32_t code)
{
	struct step *step;

	step = add(STEP_EVENT);
	step->event.kind = KL_WINDOW_ACTION;
	step->event.code = code;
	settle();
}

static void
typed(const char *text)
{
	struct step *step;

	step = add(STEP_EVENT);
	step->event.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(step->event.text, sizeof(step->event.text), "%s", text);
	settle();
}

/* A wheel turned far toward the live screen. */
static void
wheel_down(void)
{
	struct step *step;

	step = add(STEP_EVENT);
	step->event.kind = KL_WINDOW_AXIS;
	step->event.dy = 1000000.0;
	settle();
}

static void
tab_chosen(int32_t id)
{
	struct step *step;

	step = add(STEP_EVENT);
	step->event.kind = KL_WINDOW_TAB;
	step->event.code = KL_WINDOW_TAB_CHOSEN;
	step->event.id = id;
	settle();
}

/* ---- What the checks read ---- */

/* The characters of the search's match, as ASCII. */
static const char *
match_text(void)
{
	static char text[64];
	const struct terminal_cell *cell;
	unsigned index;

	for (index = 0U; index < window_seen->search_cells && index + 1U < sizeof(text); index++) {
		cell = terminal_screen_line_cell(active, window_seen->search_column + index, window_seen->search_line);
		if (cell == NULL)
			break;
		text[index] = (char)cell->codepoint;
	}
	text[index] = '\0';
	return text;
}

static const char *
selected_text(void)
{
	static char text[8192];
	size_t length;

	/* The copied length leaves the last line's break out. */
	length = 0U;
	if (active->range)
		length = terminal_screen_text(active, text, sizeof(text) - 1U);
	text[length] = '\0';
	return text;
}

/* ---- The texts fed ---- */

/* 47 letters, the word, ten letters: the word is across the fold at 50 columns. */
static char needle_line[128];

/* A line of 120 characters "w00 w01 ... w29 ". */
static char words_line[160];

/* A first line with the word to select and to find, many lines of 75 characters, and the word again. */
static char long_history[256U * 1024U];

static void
make_texts(void)
{
	size_t used;
	unsigned index;

	(void)snprintf(needle_line, sizeof(needle_line), "%.47sneedle%s", "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstu", "bbbbbbbbbb");

	used = 0U;
	for (index = 0U; index < 30U; index++)
		used += (size_t)snprintf(words_line + used, sizeof(words_line) - used, "w%02u ", index);

	used = (size_t)snprintf(long_history, sizeof(long_history), "anchorword needle\r\n");
	for (index = 0U; index < 2950U; index++)
		used += (size_t)snprintf(long_history + used, sizeof(long_history) - used, "%075u\r\n", index);
	(void)snprintf(long_history + used, sizeof(long_history) - used, "the last needle\r\n$ ");
}

/* ---- E1: the search's match ---- */

static void
e1_found(void)
{
	CHECK(window_seen->search_found);
	CHECK(window_seen->search_column == 47U);
	CHECK(window_seen->search_cells == 6U);
	CHECK(strcmp(match_text(), "needle") == 0);
}

static void
e1_at_30(void)
{
	CHECK(window_seen->search_found);
	CHECK(window_seen->search_column == 17U);
	CHECK(window_seen->search_cells == 6U);
	CHECK(strcmp(match_text(), "needle") == 0);
}

static void
e1_across_the_fold(void)
{
	CHECK(window_seen->search_found);
	CHECK(window_seen->search_column == 47U);
	CHECK(window_seen->search_cells == 3U);
	CHECK(strcmp(match_text(), "nee") == 0);
}

static void
e1_back(void)
{
	CHECK(window_seen->search_found);
	CHECK(window_seen->search_column == 47U);
	CHECK(window_seen->search_cells >= 3U);
	CHECK(strncmp(match_text(), "nee", 3U) == 0);
}

/* ---- E2: the anchor of a Shift click ---- */

/* From the character clicked (the 71st) to the one Shift clicked (the 81st). */
static void
e2_selected(void)
{
	char expected[16];

	(void)snprintf(expected, sizeof(expected), "%.11s", words_line + 70);
	CHECK(active->columns == 50U);
	CHECK(strcmp(selected_text(), expected) == 0);
}

/* ---- E3: a word held while the width changes ---- */

/* From w17, the word held, to the end of w26. */
static void
e3_after(void)
{
	char expected[64];

	(void)snprintf(expected, sizeof(expected), "%.39s", words_line + 68);
	CHECK(active->columns == 50U);
	CHECK(strcmp(selected_text(), expected) == 0);
}

/* From w00 to the end of w17. */
static void
e3_before(void)
{
	char expected[96];

	(void)snprintf(expected, sizeof(expected), "%.71s", words_line);
	CHECK(strcmp(selected_text(), expected) == 0);
}

/* ---- E4: what a full scrollback drops ---- */

static void
e4_old_match(void)
{
	CHECK(window_seen->search_found);
	CHECK(window_seen->search_line == 0UL);
	CHECK(strcmp(match_text(), "needle") == 0);
}

static void
e4_selected(void)
{
	CHECK(strcmp(selected_text(), "anchorword") == 0);
}

static void
e4_dropped(void)
{
	CHECK(active->columns == 20U);
	CHECK(terminal_screen_line_cell(active, 0U, active->scrolled - active->history_count)->codepoint != 'a');
	CHECK(!active->range);
	CHECK(!window_seen->search_found);
}

/* A Shift click is the first click again: nothing runs from the anchor that went. */
static void
e4_first_click(void)
{
	CHECK(!active->range);
}

static void
e4_at_the_bottom(void)
{
	CHECK(active->view == 0U);
}

/* The next search starts below the window again, as a changed text does. */
static void
e4_found_again(void)
{
	CHECK(window_seen->search_found);
	CHECK(strcmp(match_text(), "needle") == 0);
}

static void
e4_no_drag(void)
{
	CHECK(drags == 0U);
	CHECK(!active->range);
}

/* ---- E4: two tabs ---- */

/* The second tab, shown: its own anchor, followed. */
static void
tabs_second_selected(void)
{
	e2_selected();
}

/* The first tab, not shown when the width changed: its long line is folded anew. */
static void
tabs_first_folded(void)
{
	CHECK(active->columns == 50U);
	CHECK(terminal_screen_line_wrap(active, 0UL) == TERMINAL_WRAP_FULL);
	CHECK(terminal_screen_line_wrap(active, 1UL) == TERMINAL_WRAP_NONE);
	CHECK(terminal_screen_line_cell(active, 0U, 1UL)->codepoint == 'x');
}

/* ---- The scenarios ---- */

static void
build(unsigned number)
{
	switch (number) {
	case 0:
		/* E1: the word found at 80, then narrower, wider, across a fold and back. */
		feed(0U, needle_line);
		action(TERMINAL_ACTION_FIND);
		typed("needle");
		check(e1_found);
		width(30U);
		check(e1_at_30);
		width(100U);
		check(e1_found);
		width(50U);
		check(e1_across_the_fold);
		width(80U);
		check(e1_back);
		break;
	case 1:
		/* E2: a click, a narrower window, a Shift click. */
		feed(0U, words_line);
		click(70U, 0UL, 0U);
		width(50U);
		click(30U, 1UL, KL_MOD_SHIFT);
		check(e2_selected);
		break;
	case 2:
		/* E3: a double click held on w17, the width changes, the drag goes on after it and before it. */
		feed(0U, words_line);
		double_press(69U, 0UL);
		width(50U);
		motion(5U, 2UL);
		check(e3_after);
		motion(1U, 0UL);
		check(e3_before);
		release(1U, 0UL);
		break;
	case 3:
		/* E4: the old match and the selection fall off the scrollback; the next search works. */
		feed(0U, long_history);
		action(TERMINAL_ACTION_FIND);
		typed("needle");
		action(TERMINAL_ACTION_FIND_NEXT);
		check(e4_old_match);
		double_press(2U, 0UL);
		check(e4_selected);
		release(2U, 0UL);
		width(20U);
		check(e4_dropped);
		wheel_down();
		check(e4_at_the_bottom);
		action(TERMINAL_ACTION_FIND_NEXT);
		check(e4_found_again);
		break;
	case 4:
		/* E4: the next click after the anchor fell off is the first. */
		feed(0U, long_history);
		action(TERMINAL_ACTION_FIND);
		typed("needle");
		action(TERMINAL_ACTION_FIND_NEXT);
		click(2U, 0UL, 0U);
		width(20U);
		click_row(5U, 3U, KL_MOD_SHIFT);
		check(e4_first_click);
		break;
	case 5:
		/* E4: a press on a range waits to drag it, and the range falls off: nothing is dragged. */
		feed(0U, long_history);
		action(TERMINAL_ACTION_FIND);
		typed("needle");
		action(TERMINAL_ACTION_FIND_NEXT);
		double_press(2U, 0UL);
		release(2U, 0UL);
		press(3U, 0UL);
		width(20U);
		pointer(KL_WINDOW_MOTION, 0, 15U, 10UL, 0U)->by_row = 1;
		check(e4_no_drag);
		break;
	case 6:
		/* E4: two tabs; the shown one's places hold, the other's rows are folded anew. */
		feed(0U, "01234567890123456789012345678901234567890123456789xxxxxxxx");
		action(TERMINAL_ACTION_NEW_TAB);
		feed(1U, words_line);
		click(70U, 0UL, 0U);
		width(50U);
		click(30U, 1UL, KL_MOD_SHIFT);
		check(tabs_second_selected);
		tab_chosen(1);
		check(tabs_first_folded);
		break;
	default:
		break;
	}
}

#define SCENARIOS	7U

/* Runs one scenario over its steps. */
static void
scenario(unsigned number)
{
	struct terminal_run_options opts;
	struct terminal_connector conn;
	struct terminal_run_result res;
	int status;

	make_texts();
	build(number);

	memset(&conn, 0, sizeof(conn));
	conn.open = mock_connect;
	memset(&opts, 0, sizeof(opts));
	opts.title = "test";
	opts.present = KL_PRESENT_SHM;
	opts.pixels = 16U;
	opts.columns = 80U;
	opts.rows = ROWS;
	opts.token = "reflow-run";
	opts.connector = &conn;
	opts.timeout = 1U;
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
		printf("terminal-reflow-run-host-test: FAIL (%u of %u scenarios)\n", failed, SCENARIOS);
		return 1;
	}
	printf("terminal-reflow-run-host-test: PASS (%u scenarios)\n", SCENARIOS);
	return 0;
}
