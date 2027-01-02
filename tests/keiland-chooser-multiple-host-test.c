/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of choosing more than one file in the file chooser
 * (KL_FILE_CHOOSER_MULTIPLE): the clicks, taps and keys a user makes through
 * kl_ui over a folder of one folder and four files, the marks they leave,
 * the answers they lead to, and the pixels of the main button.
 *
 *   keiland-chooser-multiple-host-test FONT FALLBACK WORK-FOLDER
 */

#include <keiland/keiland.h>
#include "chooser.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's size (the chooser's own). */
#define TEST_WIDTH	760
#define TEST_HEIGHT	480

/* A second, in microseconds. */
#define SECOND		1000000U

/* The parts' places at the chooser's size (chooser-view.c's layout). */
#define LIST_X		212
#define LIST_Y		84
#define ROW		28
#define BUTTON_Y	448
#define ACCEPT_X	694
#define ACCEPT_LEFT	648
#define ACCEPT_TOP	432
#define ACCEPT_WIDTH	92
#define ACCEPT_HEIGHT	32

/* The evdev codes of the letters of the commands. */
#define KEY_A		30U
#define KEY_H		35U
#define KEY_L		38U

/* The items in the list's order: the folder, then the four files. */
#define ROW_SUB		0L
#define ROW_A		1L
#define ROW_B		2L
#define ROW_C		3L
#define ROW_D		4L

/*
 * One chooser under test: its model, its input, the frame it draws into,
 * and the style.
 */
struct tester {
	struct keiui_chooser chooser;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	struct kl_style style;
	uint32_t *pixels;
};

/* The checks run and failed so far. */
static int test_count;
static int test_failed;

/* The folder listed (a real path), the text every frame draws with, and the tests' clock. */
static char test_folder[1024];
static struct kl_text test_text;
static uint64_t test_now;

static void check(int condition, const char *what);
static void make_tree(const char *work);
static int start(struct tester *tester, unsigned mode);
static void finish(struct tester *tester);
static void frame(struct tester *tester);
static void click(struct tester *tester, long row, unsigned modifiers);
static void click_again(struct tester *tester, long row, unsigned modifiers);
static void press_accept(struct tester *tester);
static void tap(struct tester *tester, long row);
static void tap_again(struct tester *tester, long row);
static void key(struct tester *tester, uint32_t code, unsigned modifiers);
static unsigned marks(const struct keiui_chooser *chooser);
static int answer_is(const struct keiui_chooser *chooser, const char *answer, const char *name);
static int answers_are(const struct keiui_chooser *chooser, const char *names);
static void test_click(void);
static void test_range(void);
static void test_touch(void);
static void test_all(void);
static void test_answers(void);
static void test_button(void);
static void test_clear(void);
static void test_single(void);
static void test_modes(void);
static void test_places(void);
static void write_dirs(const char *path, const char *text);
static int button_differs(const struct tester *left, const struct tester *right);

/*
 * Runs the tests.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts and where the test's folder is made. */
	if (argc != 4) {
		fprintf(stderr, "usage: keiland-chooser-multiple-host-test FONT FALLBACK WORK-FOLDER\n");
		return 2;
	}

	/* The text every frame draws with. */
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "font %s: %s\n", argv[1], strerror(error));
		return 2;
	}

	/* The folder listed, and a home of its own. */
	make_tree(argv[3]);

	/* The tests. */
	test_now = 10U * SECOND;
	test_click();
	test_range();
	test_touch();
	test_all();
	test_answers();
	test_button();
	test_clear();
	test_single();
	test_modes();
	test_places();
	kl_text_close(&test_text);

	/* The outcome. */
	if (test_failed != 0) {
		printf("keiland-chooser-multiple-host-test: FAIL (%d)\n", test_failed);
		return 1;
	}

	/* Every check held. */
	printf("%d checks passed\n", test_count);
	printf("keiland-chooser-multiple-host-test: PASS\n");
	return 0;
}

/* Records one check. */
static void
check(
	int condition,
	const char *what)
{
	/* Counted, and a failure said. */
	test_count++;
	if (condition)
		return;
	test_failed++;
	printf("FAIL: %s\n", what);
}

/* Makes a home of its own under the work folder, with the folder the tests list. */
static void
make_tree(
	const char *work)
{
	static const char *const files[] = { "a.txt", "b.txt", "c.txt", "d.txt" };
	char home[1024];
	char folder[1100];
	char path[1200];
	char *made;
	char *found;
	FILE *file;
	size_t index;

	/* A home no other run uses. */
	snprintf(home, sizeof(home), "%s/home-XXXXXX", work);
	made = mkdtemp(home);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}

	/* It is the home. */
	setenv("HOME", home, 1);
	unsetenv("XDG_DATA_HOME");
	unsetenv("XDG_CONFIG_HOME");

	/* The folder listed, and the folder in it. */
	snprintf(folder, sizeof(folder), "%s/list", home);
	mkdir(folder, 0755);
	snprintf(path, sizeof(path), "%s/sub", folder);
	mkdir(path, 0755);

	/* The four files. */
	for (index = 0; index < sizeof(files) / sizeof(files[0]); index++) {
		snprintf(path, sizeof(path), "%s/%s", folder, files[index]);
		file = fopen(path, "w");
		if (file == NULL) {
			perror(path);
			exit(2);
		}

		/* A few bytes. */
		fputs(files[index], file);
		fclose(file);
	}

	/* The path the chooser shows. */
	found = realpath(folder, path);
	if (found == NULL) {
		perror(folder);
		exit(2);
	}

	/* Kept for the answers. */
	snprintf(test_folder, sizeof(test_folder), "%.1023s", path);
}

/* Makes a chooser of a mode at the test's folder and draws its first frame; 0 or the model's error. */
static int
start(
	struct tester *tester,
	unsigned mode)
{
	struct kl_file_chooser_options options;
	int error;

	/* The model. */
	memset(tester, 0, sizeof(*tester));
	memset(&options, 0, sizeof(options));
	options.mode = mode;
	options.folder = test_folder;
	error = keiui_chooser_init(&tester->chooser, &options);
	if (error != 0) {
		keiui_chooser_fini(&tester->chooser);
		return error;
	}

	/* The input, the frame and the style. */
	tester->ui = kl_ui_create();
	tester->pixels = calloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, sizeof(tester->pixels[0]));
	(void)kl_canvas_init(&tester->canvas, tester->pixels, (size_t)TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	tester->style.canvas = &tester->canvas;
	tester->style.text = &test_text;
	tester->style.theme = kl_theme_default();
	tester->style.glass = 0;

	/* The first frame, which records the widgets. */
	test_now += SECOND;
	frame(tester);
	return 0;
}

/* Frees a chooser under test. */
static void
finish(
	struct tester *tester)
{
	/* Everything it holds. */
	keiui_chooser_fini(&tester->chooser);
	kl_ui_destroy(tester->ui);
	kl_canvas_release(&tester->canvas);
	free(tester->pixels);
}

/* Draws one frame, and the frames a change or a glide asks for, a sixtieth of a second apart. */
static void
frame(
	struct tester *tester)
{
	int again;
	int count;

	/* Until nothing moves, within reason. */
	for (count = 0; count < 120; count++) {
		again = keiui_chooser_frame(&tester->chooser, tester->ui, &tester->style, TEST_WIDTH, TEST_HEIGHT, test_now);
		if (!again)
			break;
		test_now += 16667U;
	}
}

/* A click on a row with modifiers held, a second after the last input. */
static void
click(
	struct tester *tester,
	long row,
	unsigned modifiers)
{
	/* A click of its own, not the second of a double one. */
	test_now += SECOND;
	click_again(tester, row, modifiers);
}

/* A click on a row at once after the last input (the second of a double click). */
static void
click_again(
	struct tester *tester,
	long row,
	unsigned modifiers)
{
	double x;
	double y;

	/* Over it, down and up with the modifiers the window would report, and a frame. */
	x = (double)(LIST_X + 50);
	y = (double)(LIST_Y + (int)row * ROW + ROW / 2);
	tester->chooser.modifiers = modifiers;
	(void)kl_ui_pointer_motion(tester->ui, x, y);
	(void)kl_ui_pointer_button(tester->ui, 1, test_now);
	(void)kl_ui_pointer_button(tester->ui, 0, test_now);
	frame(tester);
	tester->chooser.modifiers = 0U;
}

/* A click on the main button. */
static void
press_accept(
	struct tester *tester)
{
	/* Over it, down and up, and a frame. */
	test_now += SECOND;
	(void)kl_ui_pointer_motion(tester->ui, (double)ACCEPT_X, (double)BUTTON_Y);
	(void)kl_ui_pointer_button(tester->ui, 1, test_now);
	(void)kl_ui_pointer_button(tester->ui, 0, test_now);
	frame(tester);
}

/* A finger's tap on a row, a second after the last input. */
static void
tap(
	struct tester *tester,
	long row)
{
	/* A tap of its own, not the second of a double one. */
	test_now += SECOND;
	tap_again(tester, row);
}

/* A finger's tap on a row at once after the last input (the second of a double tap). */
static void
tap_again(
	struct tester *tester,
	long row)
{
	double x;
	double y;

	/* Down, and up a moment later. */
	x = (double)(LIST_X + 50);
	y = (double)(LIST_Y + (int)row * ROW + ROW / 2);
	(void)kl_ui_touch_down(tester->ui, 1, test_now, test_now, x, y);
	test_now += 60000U;
	(void)kl_ui_touch_up(tester->ui, 1, test_now, test_now);
	frame(tester);
}

/* A key pressed with modifiers, and a frame. */
static void
key(
	struct tester *tester,
	uint32_t code,
	unsigned modifiers)
{
	/* Down and up, the modifiers reported as the window would. */
	test_now += SECOND;
	tester->chooser.modifiers = modifiers;
	(void)kl_ui_key(tester->ui, code, 1, modifiers);
	(void)kl_ui_key(tester->ui, code, 0, modifiers);
	frame(tester);
	tester->chooser.modifiers = 0U;
}

/* The marked items as bits, by their place in the list; bit 31 when the count of marks disagrees. */
static unsigned
marks(
	const struct keiui_chooser *chooser)
{
	unsigned bits;
	size_t marked;
	size_t index;

	/* Each item's mark. */
	bits = 0U;
	marked = 0;
	for (index = 0; index < chooser->count && index < 31U; index++) {
		if (chooser->entries[index].marked) {
			bits |= 1U << index;
			marked++;
		}
	}

	/* The count the model keeps says the same. */
	if (marked != chooser->marked_count)
		bits |= 1U << 31;
	return bits;
}

/* Tells whether an answer is the path of a name in the test's folder. */
static int
answer_is(
	const struct keiui_chooser *chooser,
	const char *answer,
	const char *name)
{
	char path[1200];
	int same;

	/* Answered with a path. */
	if (!chooser->answered || chooser->result != KL_FILE_CHOOSER_CHOSEN || answer == NULL)
		return 0;

	/* That path. */
	snprintf(path, sizeof(path), "%s/%s", test_folder, name);
	same = strcmp(answer, path);
	if (same != 0)
		return 0;
	return 1;
}

/* Tells whether the answers are the files whose first letters are given, in that order. */
static int
answers_are(
	const struct keiui_chooser *chooser,
	const char *names)
{
	char name[16];
	size_t count;
	size_t index;
	int same;

	/* As many as the letters. */
	count = strlen(names);
	if (chooser->answer_count != count || chooser->answers == NULL)
		return 0;

	/* Each in its place. */
	for (index = 0; index < count; index++) {
		snprintf(name, sizeof(name), "%c.txt", names[index]);
		same = answer_is(chooser, chooser->answers[index], name);
		if (!same)
			return 0;
	}

	/* All of them. */
	return 1;
}

/* A click chooses one file; with Ctrl it adds or takes away. */
static void
test_click(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	int error;

	/* A chooser of more than one file. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "click: init");
	check(chooser->count == 5U, "click: five items listed");

	/* C1: a plain click leaves only its file chosen. */
	click(&tester, ROW_B, 0U);
	click(&tester, ROW_C, 0U);
	check(marks(chooser) == 1U << ROW_C, "C1: only c is marked");
	check(chooser->marked_count == 1U, "C1: one mark");

	/* C2: Ctrl adds a, takes it away, and adds it again. */
	click(&tester, ROW_A, KL_MOD_CTRL);
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_C), "C2: a added");
	click(&tester, ROW_A, KL_MOD_CTRL);
	check(marks(chooser) == 1U << ROW_C, "C2: a taken away");
	click(&tester, ROW_A, KL_MOD_CTRL);
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_C), "C2: a added again");

	/* A double click with Ctrl is two Ctrl clicks, not an answer. */
	click(&tester, ROW_D, KL_MOD_CTRL);
	click_again(&tester, ROW_D, KL_MOD_CTRL);
	check(!chooser->answered, "C2: a Ctrl double click does not answer");
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_C), "C2: a Ctrl double click adds and takes away");
	finish(&tester);
}

/* Shift chooses the files from the last one pointed at. */
static void
test_range(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	int error;

	/* C3: from b to d, then from b back to a. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "range: init");
	click(&tester, ROW_B, 0U);
	click(&tester, ROW_D, KL_MOD_SHIFT);
	check(marks(chooser) == (1U << ROW_B | 1U << ROW_C | 1U << ROW_D), "C3: b c d");
	click(&tester, ROW_A, KL_MOD_SHIFT);
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_B), "C3: a b");
	finish(&tester);

	/* C4: Shift+Down twice from a. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "range: init for the keys");
	click(&tester, ROW_A, 0U);
	key(&tester, KL_KEY_DOWN, KL_MOD_SHIFT);
	key(&tester, KL_KEY_DOWN, KL_MOD_SHIFT);
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_B | 1U << ROW_C), "C4: a b c");
	finish(&tester);
}

/* A finger's tap adds or takes away a file and goes into a folder. */
static void
test_touch(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	char path[1200];
	int error;
	int same;

	/* C5: a, then c, then a again. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "touch: init");
	tap(&tester, ROW_A);
	check(marks(chooser) == 1U << ROW_A, "C5: a");
	tap(&tester, ROW_C);
	check(marks(chooser) == (1U << ROW_A | 1U << ROW_C), "C5: a c");
	tap(&tester, ROW_A);
	check(marks(chooser) == 1U << ROW_C, "C5: c");

	/* The folder is gone into, and the marks are left behind. */
	tap(&tester, ROW_SUB);
	snprintf(path, sizeof(path), "%s/sub", test_folder);
	same = strcmp(chooser->folder, path);
	check(same == 0, "C5: the folder is gone into");
	check(chooser->marked_count == 0U, "C5: no mark in it");
	finish(&tester);
}

/* Ctrl+A chooses every file, and a folder pointed at with Ctrl changes nothing. */
static void
test_all(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	unsigned every;
	long selected;
	int error;

	/* C6: every file and no folder. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "all: init");
	key(&tester, KEY_A, KL_MOD_CTRL);
	every = 1U << ROW_A | 1U << ROW_B | 1U << ROW_C | 1U << ROW_D;
	check(marks(chooser) == every, "C6: every file");

	/* A Ctrl click and a Shift click on the folder leave all as it was. */
	selected = chooser->list.selected;
	click(&tester, ROW_SUB, KL_MOD_CTRL);
	check(marks(chooser) == every, "C6: the marks stay with Ctrl on the folder");
	check(chooser->list.selected == selected, "C6: the selection stays with Ctrl on the folder");
	click(&tester, ROW_SUB, KL_MOD_SHIFT);
	check(marks(chooser) == every, "C6: the marks stay with Shift on the folder");
	check(chooser->list.selected == selected, "C6: the selection stays with Shift on the folder");
	finish(&tester);
}

/* What Enter, the button, a double click, a double tap and a typed path answer. */
static void
test_answers(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	uint32_t code;
	const char *typed;
	int error;
	int same;

	/* C7: Enter answers every file chosen, in the list's order. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "answers: init for Enter");
	key(&tester, KEY_A, KL_MOD_CTRL);
	key(&tester, KL_KEY_ENTER, 0U);
	check(chooser->answered, "C7: answered");
	check(answers_are(chooser, "abcd"), "C7: a b c d");
	same = answer_is(chooser, chooser->answer, "a.txt");
	check(same, "C7: the answer is a");
	finish(&tester);

	/* C8: the button answers in the list's order, not the order chosen. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "answers: init for the button");
	click(&tester, ROW_D, KL_MOD_CTRL);
	click(&tester, ROW_B, KL_MOD_CTRL);
	press_accept(&tester);
	check(answers_are(chooser, "bd"), "C8: b d");
	finish(&tester);

	/* C9: a plain double click answers its file alone. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "answers: init for a double click");
	click(&tester, ROW_A, KL_MOD_CTRL);
	click(&tester, ROW_C, 0U);
	click_again(&tester, ROW_C, 0U);
	check(answers_are(chooser, "c"), "C9: c alone");
	finish(&tester);

	/* C10: a double tap answers the file with those already chosen. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "answers: init for a double tap");
	tap(&tester, ROW_A);
	tap(&tester, ROW_C);
	tap_again(&tester, ROW_C);
	check(answers_are(chooser, "ac"), "C10: a c");
	finish(&tester);

	/* C11: nothing chosen, nothing to answer. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "answers: init for nothing chosen");
	click(&tester, ROW_A, 0U);
	click(&tester, ROW_A, KL_MOD_CTRL);
	check(chooser->marked_count == 0U, "C11: no mark");
	check(keiui_chooser_can_accept(chooser) == 0, "C11: the button cannot be pressed");
	key(&tester, KL_KEY_ENTER, 0U);
	check(!chooser->answered, "C11: Enter does not answer");
	finish(&tester);

	/* C14: a path typed answers that file alone. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "answers: init for a typed path");
	key(&tester, KEY_L, KL_MOD_CTRL);
	for (typed = "a.txt"; *typed != '\0'; typed++) {
		for (code = 1U; code < 58U; code++) {
			if (kl_key_character(code, 0U) == (uint32_t)(unsigned char)*typed)
				break;
		}

		/* The key that types it. */
		(void)kl_ui_key(tester.ui, code, 1, 0U);
		(void)kl_ui_key(tester.ui, code, 0, 0U);
	}

	/* Enter goes to it. */
	frame(&tester);
	key(&tester, KL_KEY_ENTER, 0U);
	same = answer_is(chooser, chooser->answer, "a.txt");
	check(same, "C14: a");
	check(chooser->answer_count == 0U, "C14: no list of answers");
	finish(&tester);
}

/* Tells whether two frames differ inside the main button. */
static int
button_differs(
	const struct tester *left,
	const struct tester *right)
{
	size_t offset;
	int same;
	int row;

	/* Each row of the button. */
	for (row = ACCEPT_TOP; row < ACCEPT_TOP + ACCEPT_HEIGHT; row++) {
		offset = (size_t)row * (size_t)TEST_WIDTH + (size_t)ACCEPT_LEFT;
		same = memcmp(left->pixels + offset, right->pixels + offset, (size_t)ACCEPT_WIDTH * sizeof(left->pixels[0]));
		if (same != 0)
			return 1;
	}

	/* The same pixels. */
	return 0;
}

/* The main button tells how many files are chosen. */
static void
test_button(void)
{
	struct tester one;
	struct tester two;
	struct tester single;
	int differs;
	int error;
	int same;

	/* C12: one file chosen and two. */
	error = start(&one, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "button: init for one");
	click(&one, ROW_A, 0U);
	error = start(&two, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "button: init for two");
	click(&two, ROW_B, 0U);
	click(&two, ROW_A, KL_MOD_CTRL);
	differs = button_differs(&one, &two);
	check(differs, "C12: the button shows the count");

	/* A window of one file looks as one of more with one chosen. */
	error = start(&single, KL_FILE_CHOOSER_OPEN);
	check(error == 0, "button: init without the flag");
	click(&single, ROW_A, 0U);
	same = memcmp(one.pixels, single.pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(one.pixels[0]));
	check(same == 0, "C12: the same picture with one chosen");
	finish(&one);
	finish(&two);
	finish(&single);
}

/* Listing the folder again leaves nothing chosen. */
static void
test_clear(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	int error;

	/* C13: Ctrl+H lists again. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE);
	chooser = &tester.chooser;
	check(error == 0, "clear: init");
	click(&tester, ROW_A, 0U);
	click(&tester, ROW_B, KL_MOD_CTRL);
	check(chooser->marked_count == 2U, "C13: two marks before");
	key(&tester, KEY_H, KL_MOD_CTRL);
	check(chooser->marked_count == 0U, "C13: no mark after");
	finish(&tester);
}

/* A chooser without the flag chooses one file whatever is held. */
static void
test_single(void)
{
	struct tester tester;
	struct keiui_chooser *chooser;
	int error;
	int same;

	/* C15: Ctrl on a and b answers b alone. */
	error = start(&tester, KL_FILE_CHOOSER_OPEN);
	chooser = &tester.chooser;
	check(error == 0, "single: init");
	click(&tester, ROW_A, KL_MOD_CTRL);
	click(&tester, ROW_B, KL_MOD_CTRL);
	key(&tester, KL_KEY_ENTER, 0U);
	same = answer_is(chooser, chooser->answer, "b.txt");
	check(same, "C15: b");
	check(chooser->answer_count == 0U, "C15: no list of answers");
	finish(&tester);
}

/* The modes the flag can be added to. */
static void
test_modes(void)
{
	struct tester tester;
	int error;

	/* C16: not to Save or a folder's choice; to the media library. */
	error = start(&tester, KL_FILE_CHOOSER_SAVE | KL_FILE_CHOOSER_MULTIPLE);
	check(error == EINVAL, "C16: Save refuses the flag");
	if (error == 0)
		finish(&tester);
	error = start(&tester, KL_FILE_CHOOSER_FOLDER | KL_FILE_CHOOSER_MULTIPLE);
	check(error == EINVAL, "C16: a folder's choice refuses the flag");
	if (error == 0)
		finish(&tester);
	error = start(&tester, KL_FILE_CHOOSER_MEDIA | KL_FILE_CHOOSER_MULTIPLE);
	check(error == 0, "C16: the media library takes the flag");
	if (error == 0)
		finish(&tester);
}

/* The appearance the theme asks for: the light one (there is no compositor to ask here). */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The light appearance. */
	return KL_APPEARANCE_LIGHT;
}

/* The sidebar has every usual folder of the home that is there, and the computer after them. */
static void
test_places(void)
{
	static const char *const names[] = { "Desktop", "Documents", "Downloads", "Pictures", "Music", "Movies" };
	struct tester tester;
	const struct keiui_chooser *chooser;
	char path[1200];
	char dirs_file[1200];
	size_t index;
	int error;

	/* The usual folders, but one that is not there. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]) - 1U; index++) {
		snprintf(path, sizeof(path), "%s/%s", getenv("HOME"), names[index]);
		mkdir(path, 0755);
	}
	error = start(&tester, KL_FILE_CHOOSER_OPEN);
	check(error == 0, "places: init");
	chooser = &tester.chooser;
	check(chooser->place_count == 8U, "places: Recent, Home, the five there, Computer");
	check(strcmp(chooser->places[5].label, "Pictures") == 0, "places: Pictures");
	check(strcmp(chooser->places[7].label, "Computer") == 0, "places: Computer last");
	finish(&tester);

	/* All of them. */
	snprintf(path, sizeof(path), "%s/Movies", getenv("HOME"));
	mkdir(path, 0755);
	error = start(&tester, KL_FILE_CHOOSER_OPEN);
	check(error == 0, "places: init with every folder");
	check(chooser->place_count == 9U, "places: every folder has room");
	check(strcmp(chooser->places[8].label, "Computer") == 0, "places: Computer is still there");
	finish(&tester);

	/* The Desktop is the folder the user's directories' file names, under the same name. */
	snprintf(dirs_file, sizeof(dirs_file), "%s/.config", getenv("HOME"));
	mkdir(dirs_file, 0755);
	snprintf(dirs_file, sizeof(dirs_file), "%s/.config/user-dirs.dirs", getenv("HOME"));
	write_dirs(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/list\"\n");
	error = start(&tester, KL_FILE_CHOOSER_OPEN);
	check(error == 0, "places: init with a desktop folder named");
	check(chooser->place_count == 9U, "places: as many with a desktop folder named");
	snprintf(path, sizeof(path), "%s/list", getenv("HOME"));
	check(strcmp(chooser->places[2].label, "Desktop") == 0, "places: the named folder is the Desktop");
	check(strcmp(chooser->places[2].path, path) == 0, "places: the Desktop leads to the named folder");
	finish(&tester);

	/* A named folder that is not there has no Desktop. */
	write_dirs(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/nowhere\"\n");
	error = start(&tester, KL_FILE_CHOOSER_OPEN);
	check(error == 0, "places: init with a desktop folder not there");
	check(chooser->place_count == 8U, "places: one fewer without the named folder");
	for (index = 0; index < chooser->place_count; index++)
		check(strcmp(chooser->places[index].label, "Desktop") != 0, "places: no Desktop without its folder");
	finish(&tester);

	/* The default again. */
	write_dirs(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n");
}

/* Writes the user's directories' file anew with a text. */
static void
write_dirs(
	const char *path,
	const char *text)
{
	FILE *file;

	/* A file that cannot be written stops the test. */
	file = fopen(path, "w");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* The text. */
	fputs(text, file);
	fclose(file);
}
