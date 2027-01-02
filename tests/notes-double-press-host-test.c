/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Select tool's presses on a line of text in Notes (main.c,
 * built into this program): a click, a double click, a touch pad's tap and
 * drag (a click, then a press held at the same place and moved), a slow
 * second click, a lost release and a pen's second press.  The inputs are
 * those the window gives; the text box and the window are stand-ins that
 * only tell whether the box is open.
 */

#define main notes_main
#include "userland/desktop/notes/main.c"
#undef main

/* How long a button is down in a quick click, and up between two, in milliseconds. */
#define TEST_DOWN_MS	40U
#define TEST_UP_MS	120U

/* Where the page is in the window: two window pixels for a point. */
#define TEST_VIEW_X	20.0f
#define TEST_VIEW_Y	100.0f
#define TEST_SCALE	2.0f

int __wrap_notes_box_open(struct notes_box *box, unsigned shape, const struct kl_rect *rect, const char *text);
int __wrap_notes_box_draw(struct notes_box *box, struct notes_renderer *renderer, struct kl_window *window, uint64_t now_us);
void __wrap_notes_window_box(struct notes_window *window, int open);
void __wrap_notes_window_box_rect(struct notes_window *window, const struct kl_rect *rect);

static void check(const char *name, int condition);
static int start(void);
static void input(unsigned kind, unsigned source, float dx, float dy);
static void click(unsigned source);
static void place(float *x, float *y);
static void check_moved(const char *name, float from_x, float from_y, float dx, float dy);
static void finish(void);

static struct notes_app test_app;
static unsigned test_checks;
static unsigned test_failures;

/* The time the inputs are given at, in milliseconds, and the middle of the line of text in the window. */
static uint32_t test_now = 1000000U;
static float test_x;
static float test_y;

/* How often the text box opened since start. */
static unsigned test_opened;

/* Runs each way of pressing the line of text. */
int
main(void)
{
	float x;
	float y;
	int error;

	/* A click chooses the line; a double click opens its words when the second press ends. */
	error = start();
	if (error != 0)
		return 2;
	place(&x, &y);
	click(NOTES_SOURCE_POINTER);
	check("a click chooses the line", test_app.selected_kind == PDF_EDIT_TEXT && test_app.selected != MAIN_NONE);
	check("a click opens nothing", test_opened == 0U);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	check("the second press opens nothing yet", test_opened == 0U);
	input(NOTES_INPUT_MOTION, NOTES_SOURCE_POINTER, 2.0f, -2.0f);
	input(NOTES_INPUT_UP, NOTES_SOURCE_POINTER, 3.0f, -2.0f);
	check("a double click opens the words", test_opened == 1U && test_app.box.open);
	check_moved("a double click moves nothing", x, y, 0.0f, 0.0f);
	finish();

	/* A second press held still for long opens them too. */
	(void)start();
	click(NOTES_SOURCE_POINTER);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	test_now += 3000U;
	input(NOTES_INPUT_UP, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	check("a held second press opens the words", test_opened == 1U);
	finish();

	/* A tap and drag moves the line, also when it comes back close to where it started. */
	(void)start();
	place(&x, &y);
	click(NOTES_SOURCE_POINTER);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	input(NOTES_INPUT_MOTION, NOTES_SOURCE_POINTER, 30.0f, 20.0f);
	input(NOTES_INPUT_MOTION, NOTES_SOURCE_POINTER, 60.0f, 40.0f);
	input(NOTES_INPUT_UP, NOTES_SOURCE_POINTER, 60.0f, 40.0f);
	check("a tap and drag opens nothing", test_opened == 0U);
	check_moved("a tap and drag moves the line", x, y, 30.0f, 20.0f);
	finish();
	(void)start();
	click(NOTES_SOURCE_POINTER);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	input(NOTES_INPUT_MOTION, NOTES_SOURCE_POINTER, 40.0f, 0.0f);
	input(NOTES_INPUT_UP, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	check("a drag back to its start opens nothing", test_opened == 0U);
	finish();

	/* Two slow clicks are two clicks, and a press and a drag at once still moves the line by the first pixels. */
	(void)start();
	click(NOTES_SOURCE_POINTER);
	test_now += MAIN_DOUBLE_MS;
	click(NOTES_SOURCE_POINTER);
	check("two slow clicks open nothing", test_opened == 0U);
	test_now += MAIN_DOUBLE_MS;
	place(&x, &y);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	input(NOTES_INPUT_UP, NOTES_SOURCE_POINTER, 4.0f, 2.0f);
	check("a drag opens nothing", test_opened == 0U);
	check_moved("a short drag moves the line", x, y, 2.0f, 1.0f);
	finish();

	/* A second press whose release was lost opens nothing. */
	(void)start();
	click(NOTES_SOURCE_POINTER);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_POINTER, 0.0f, 0.0f);
	app_end_contact(&test_app, NULL);
	check("a lost release opens nothing", test_opened == 0U);
	finish();

	/* A pen's second press opens the words at once, and its way then moves nothing. */
	(void)start();
	place(&x, &y);
	click(NOTES_SOURCE_PEN);
	check("a pen's tap opens nothing", test_opened == 0U);
	input(NOTES_INPUT_DOWN, NOTES_SOURCE_PEN, 0.0f, 0.0f);
	check("a pen's second press opens the words", test_opened == 1U);
	input(NOTES_INPUT_MOTION, NOTES_SOURCE_PEN, 60.0f, 40.0f);
	input(NOTES_INPUT_UP, NOTES_SOURCE_PEN, 60.0f, 40.0f);
	check("the pen's release opens nothing more", test_opened == 1U);
	check_moved("the pen's second press moves nothing", x, y, 0.0f, 0.0f);
	finish();

	/* The verdict. */
	printf("checks=%u failures=%u\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}

/* Counts a check, and says when it does not hold. */
static void
check(
	const char *name,
	int condition)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL %s\n", name);
}

/* Makes a notebook with a line of text, shown with the Select tool.  Returns 0 or an errno value. */
static int
start(void)
{
	static char words[] = "A line of words to move";
	struct pdf_page_editor *editor;
	struct pdf_edit_object object;
	struct notes_edit state;
	int error;

	/* The program's state as it starts, without its window. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.tool = NOTES_ACTION_SELECT;
	test_app.selected = MAIN_NONE;
	test_app.select_press_object = MAIN_NONE;
	test_app.select_press_edit = MAIN_NONE;
	test_app.view.x = TEST_VIEW_X;
	test_app.view.y = TEST_VIEW_Y;
	test_app.view.scale = TEST_SCALE;
	test_app.window.width = 1300U;
	test_app.window.height = 1800U;
	test_opened = 0U;
	test_now += 10000U;
	error = notes_document_init(&test_app.document, 1000U);
	if (error != 0)
		return error;

	/* The line of text. */
	memset(&state, 0, sizeof(state));
	state.flags = NOTES_EDIT_INSERTED | NOTES_EDIT_TEXT;
	state.id = test_app.document.next_id++;
	state.transform[0] = 1.0f;
	state.transform[3] = 1.0f;
	state.transform[4] = 100.0f;
	state.transform[5] = 200.0f;
	state.text = words;
	state.font = PDF_EDIT_FONT_SANS;
	state.text_size = 24.0f;
	state.color = 0x000000ffU;
	error = notes_document_edit_object(&test_app.document, 0U, &state);
	if (error != 0)
		return error;

	/* Its middle in the window. */
	memset(&object, 0, sizeof(object));
	object.size = sizeof(object);
	error = notes_page_editor(&test_app.document, 0U, &editor);
	if (error == 0)
		error = pdf_page_editor_object(editor, 0U, &object);
	if (error != 0) {
		printf("no line of text: error=%d\n", error);
		return error;
	}

	/* Succeeded: the line is there to press. */
	test_x = TEST_VIEW_X + (float)(object.quad[0] + object.quad[4]) / 2.0f * TEST_SCALE;
	test_y = TEST_VIEW_Y + (float)(object.quad[1] + object.quad[5]) / 2.0f * TEST_SCALE;
	return 0;
}

/* Gives Notes an input at a way from the middle of the line. */
static void
input(
	unsigned kind,
	unsigned source,
	float dx,
	float dy)
{
	struct notes_input event;

	/* As the window gives it, a little later than the last one. */
	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.source = source;
	event.x = test_x + dx;
	event.y = test_y + dy;
	event.pressure = NOTES_POINTER_PRESSURE;
	test_now += 10U;
	event.time_ms = test_now;
	app_input(&test_app, &event);
}

/* Presses and releases on the line, and waits as long as a quick second click does. */
static void
click(
	unsigned source)
{
	/* Down, up, and the pause. */
	input(NOTES_INPUT_DOWN, source, 0.0f, 0.0f);
	test_now += TEST_DOWN_MS;
	input(NOTES_INPUT_UP, source, 0.0f, 0.0f);
	test_now += TEST_UP_MS;
}

/* Gives where the line is on the page, in points. */
static void
place(
	float *x,
	float *y)
{
	/* The inserted text's place. */
	*x = test_app.document.pages[0]->edits[0]->transform[4];
	*y = test_app.document.pages[0]->edits[0]->transform[5];
}

/* Checks how far the line went from a place, in points. */
static void
check_moved(
	const char *name,
	float from_x,
	float from_y,
	float dx,
	float dy)
{
	float x;
	float y;
	int there;

	/* Within the grid the edits are kept on. */
	place(&x, &y);
	there = fabsf(x - from_x - dx) < 0.05f && fabsf(y - from_y - dy) < 0.05f;
	if (!there)
		printf("moved %.2f,%.2f not %.2f,%.2f\n", (double)(x - from_x), (double)(y - from_y), (double)dx, (double)dy);
	check(name, there);
}

/* Frees what start made. */
static void
finish(void)
{
	/* The notebook; the rest holds nothing. */
	notes_document_free(&test_app.document);
}

/* Notes opens the text box: it is open, and counted, without its font or its picture. */
int
__wrap_notes_box_open(
	struct notes_box *box,
	unsigned shape,
	const struct kl_rect *rect,
	const char *text)
{
	/* Open at its place. */
	(void)text;
	box->open = 1;
	box->shape = shape;
	box->rect = *rect;
	test_opened++;
	return 0;
}

/* Notes draws the text box: nothing is shown, and its widget reports nothing. */
int
__wrap_notes_box_draw(
	struct notes_box *box,
	struct notes_renderer *renderer,
	struct kl_window *window,
	uint64_t now_us)
{
	/* Drawn. */
	(void)box;
	(void)renderer;
	(void)window;
	(void)now_us;
	return 0;
}

/* Notes tells the window that the box opened or closed: there is no window. */
void
__wrap_notes_window_box(
	struct notes_window *window,
	int open)
{
	/* Nothing takes its input. */
	(void)window;
	(void)open;
}

/* Notes tells the window where the box is: there is no window. */
void
__wrap_notes_window_box_rect(
	struct notes_window *window,
	const struct kl_rect *rect)
{
	/* Nothing takes its fingers. */
	(void)window;
	(void)rect;
}
