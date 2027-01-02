/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of making a folder in the file chooser (Save and a folder's
 * choice): the button, its field's names and refusals, Enter, Esc,
 * Ctrl+Shift+N, and the folder gone into and saved in, through kl_ui over
 * the model and the view.
 *
 *   keiland-chooser-new-folder-host-test FONT FALLBACK WORK-FOLDER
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

/* The content card's inner right edge, and the middle of the location's row. */
#define RIGHT_EDGE	740
#define LOCATION_Y	32

/* The button to the folder above, and the main button. */
#define UP_X		226
#define ACCEPT_X	694
#define BUTTON_Y	448

/* The evdev codes of the letters of the commands. */
#define KEY_A		30U
#define KEY_L		38U
#define KEY_N		49U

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

/* The folder of the tests' home (a real path), the text every frame draws with, and the tests' clock. */
static char test_home[1024];
static struct kl_text test_text;
static uint64_t test_now;

static void check(int condition, const char *what);
static void make_home(const char *work);
static void make_folder(const char *name, mode_t mode, char *out, size_t size);
static void start(struct tester *tester, unsigned mode, const char *folder);
static void finish(struct tester *tester);
static void frame(struct tester *tester);
static void press(struct tester *tester, int x, int y);
static void press_new(struct tester *tester);
static void key(struct tester *tester, uint32_t code, unsigned modifiers);
static void type(struct tester *tester, const char *text);
static void name_and_enter(struct tester *tester, const char *name);
static int new_button_x(const struct tester *tester);
static int is_folder(const char *path);
static void test_modes(void);
static void test_disabled(void);
static void test_names(void);
static void test_refusals(void);
static void test_typed_over(void);
static void test_make(void);
static void test_close(void);

/*
 * Runs the tests.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts and where the test's folders are made. */
	if (argc != 4) {
		fprintf(stderr, "usage: keiland-chooser-new-folder-host-test FONT FALLBACK WORK-FOLDER\n");
		return 2;
	}

	/* The text every frame draws with. */
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "font %s: %s\n", argv[1], strerror(error));
		return 2;
	}

	/* A home of its own, then the tests. */
	make_home(argv[3]);
	test_now = 10U * SECOND;
	test_modes();
	test_disabled();
	test_names();
	test_refusals();
	test_typed_over();
	test_make();
	test_close();
	kl_text_close(&test_text);

	/* The outcome. */
	if (test_failed != 0) {
		printf("keiland-chooser-new-folder-host-test: FAIL (%d)\n", test_failed);
		return 1;
	}

	/* Every check held. */
	printf("%d checks passed\n", test_count);
	printf("keiland-chooser-new-folder-host-test: PASS\n");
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

/* Makes a home of its own under the work folder. */
static void
make_home(
	const char *work)
{
	char home[1024];
	char path[1100];
	char *made;
	char *found;

	/* A home no other run uses. */
	snprintf(home, sizeof(home), "%s/home-XXXXXX", work);
	made = mkdtemp(home);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}

	/* The path the chooser shows. */
	found = realpath(home, path);
	if (found == NULL) {
		perror(home);
		exit(2);
	}

	/* It is the home. */
	snprintf(test_home, sizeof(test_home), "%.1023s", path);
	setenv("HOME", test_home, 1);
	unsetenv("XDG_DATA_HOME");
	unsetenv("XDG_CONFIG_HOME");
}

/* Makes a folder under the home with a mode and gives its path. */
static void
make_folder(
	const char *name,
	mode_t mode,
	char *out,
	size_t size)
{
	int made;

	/* Made, then given its mode whatever the mask. */
	snprintf(out, size, "%s/%s", test_home, name);
	made = mkdir(out, 0755);
	if (made != 0) {
		perror(out);
		exit(2);
	}
	(void)chmod(out, mode);
}

/* Makes a chooser of a mode at a folder and draws its first frame. */
static void
start(
	struct tester *tester,
	unsigned mode,
	const char *folder)
{
	struct kl_file_chooser_options options;
	int error;

	/* The model. */
	memset(tester, 0, sizeof(*tester));
	memset(&options, 0, sizeof(options));
	options.mode = mode;
	options.folder = folder;
	error = keiui_chooser_init(&tester->chooser, &options);
	if (error != 0) {
		fprintf(stderr, "init: %s\n", strerror(error));
		exit(2);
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

/* A click at a place, a second after the last input. */
static void
press(
	struct tester *tester,
	int x,
	int y)
{
	/* Over it, down and up, and a frame. */
	test_now += SECOND;
	(void)kl_ui_pointer_motion(tester->ui, (double)x, (double)y);
	(void)kl_ui_pointer_button(tester->ui, 1, test_now);
	(void)kl_ui_pointer_button(tester->ui, 0, test_now);
	frame(tester);
}

/* The middle of the New Folder button. */
static int
new_button_x(
	const struct tester *tester)
{
	int width;

	/* At the right of the location's row. */
	width = kl_button_width(&tester->style, "New Folder");
	return RIGHT_EDGE - width / 2;
}

/* A click on the New Folder button. */
static void
press_new(
	struct tester *tester)
{
	/* Where the button is when there is one. */
	press(tester, new_button_x(tester), LOCATION_Y);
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

/* Types a text key by key, shifted for a capital. */
static void
type(
	struct tester *tester,
	const char *text)
{
	uint32_t code;
	unsigned modifiers;

	/* Each character's key. */
	for (; *text != '\0'; text++) {
		for (modifiers = 0U; modifiers <= KL_MOD_SHIFT; modifiers += KL_MOD_SHIFT) {
			for (code = 1U; code < 58U; code++) {
				if (kl_key_character(code, modifiers) == (uint32_t)(unsigned char)*text)
					break;
			}

			/* Found. */
			if (code < 58U)
				break;
		}

		/* The key that types it. */
		(void)kl_ui_key(tester->ui, code, 1, modifiers);
		(void)kl_ui_key(tester->ui, code, 0, modifiers);
		frame(tester);
	}
}

/* Puts a name in the open folder field and presses Enter. */
static void
name_and_enter(
	struct tester *tester,
	const char *name)
{
	/* The name as typed, then Enter. */
	kl_field_set(&tester->chooser.new_name, name);
	frame(tester);
	key(tester, KL_KEY_ENTER, 0U);
}

/* Tells whether a path is a folder. */
static int
is_folder(
	const char *path)
{
	struct stat status;
	int error;

	/* What is there. */
	error = stat(path, &status);
	if (error != 0)
		return 0;
	if (!S_ISDIR(status.st_mode))
		return 0;
	return 1;
}

/* Save and a folder's choice have the button; Open and the media library do not. */
static void
test_modes(void)
{
	struct tester tester;
	char folder[1100];

	make_folder("modes", 0755, folder, sizeof(folder));

	start(&tester, KL_FILE_CHOOSER_SAVE, folder);
	press_new(&tester);
	check(tester.chooser.naming_folder == 1, "modes: Save has the button");
	finish(&tester);

	start(&tester, KL_FILE_CHOOSER_FOLDER, folder);
	press_new(&tester);
	check(tester.chooser.naming_folder == 1, "modes: a folder's choice has the button");
	finish(&tester);

	/* In Open the location reaches the card's edge, so a click there types a path. */
	start(&tester, KL_FILE_CHOOSER_OPEN, folder);
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "modes: Open has no button");
	check(tester.chooser.typing_path == 1, "modes: Open keeps the location's width");
	key(&tester, KEY_N, KL_MOD_CTRL | KL_MOD_SHIFT);
	check(tester.chooser.naming_folder == 0, "modes: Ctrl+Shift+N does nothing in Open");
	finish(&tester);

	start(&tester, KL_FILE_CHOOSER_MEDIA, folder);
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "modes: the media library has no button");
	finish(&tester);
}

/* The button does nothing where no folder can be made. */
static void
test_disabled(void)
{
	struct tester tester;
	char closed[1100];
	char locked[1100];
	uid_t user;

	make_folder("locked", 0755, locked, sizeof(locked));

	/* Recent. */
	start(&tester, KL_FILE_CHOOSER_SAVE, locked);
	keiui_chooser_go_recent(&tester.chooser);
	frame(&tester);
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "disabled: Recent");
	finish(&tester);

	/* Root can write anywhere, so the next two cannot be seen by it. */
	user = geteuid();
	if (user == 0) {
		printf("skipped: the unreadable and unwritable folders (running as root)\n");
		return;
	}

	/* A folder that cannot be written. */
	make_folder("readonly", 0555, closed, sizeof(closed));
	start(&tester, KL_FILE_CHOOSER_SAVE, closed);
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "disabled: a folder that cannot be written");
	key(&tester, KEY_N, KL_MOD_CTRL | KL_MOD_SHIFT);
	check(tester.chooser.naming_folder == 0, "disabled: nor by the keys");
	finish(&tester);

	/* A folder that cannot be listed (the one before is given back its mode). */
	(void)chmod(closed, 0755);
	make_folder("unlisted", 0300, closed, sizeof(closed));
	start(&tester, KL_FILE_CHOOSER_SAVE, closed);
	check(tester.chooser.list_error != 0, "disabled: the folder is not listed");
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "disabled: a folder that cannot be listed");
	finish(&tester);

	/* The folders are given back their modes, so that the tree can be cleared. */
	(void)chmod(closed, 0755);
}

/* The name the field starts with. */
static void
test_names(void)
{
	struct tester tester;
	char folder[1100];
	char path[1300];
	int number;
	int same;

	make_folder("names", 0755, folder, sizeof(folder));
	start(&tester, KL_FILE_CHOOSER_SAVE, folder);
	press_new(&tester);
	same = strcmp(tester.chooser.new_name.text, "New Folder");
	check(same == 0, "names: the plain name");
	key(&tester, KL_KEY_ESC, 0U);

	/* A link counts as taken too. */
	snprintf(path, sizeof(path), "%s/New Folder", folder);
	(void)symlink("nowhere", path);
	press_new(&tester);
	same = strcmp(tester.chooser.new_name.text, "New Folder 2");
	check(same == 0, "names: the second name");
	key(&tester, KL_KEY_ESC, 0U);
	snprintf(path, sizeof(path), "%s/New Folder 2", folder);
	(void)mkdir(path, 0755);
	press_new(&tester);
	same = strcmp(tester.chooser.new_name.text, "New Folder 3");
	check(same == 0, "names: the third name");
	key(&tester, KL_KEY_ESC, 0U);

	/* Every name to 99 taken: the plain one. */
	for (number = 3; number <= 99; number++) {
		snprintf(path, sizeof(path), "%s/New Folder %d", folder, number);
		(void)mkdir(path, 0755);
	}
	press_new(&tester);
	same = strcmp(tester.chooser.new_name.text, "New Folder");
	check(same == 0, "names: all taken");
	finish(&tester);
}

/* What Enter refuses, and that the field stays. */
static void
test_refusals(void)
{
	struct tester tester;
	char folder[1100];
	char path[1300];
	char longer[301];
	int same;

	make_folder("refusals", 0755, folder, sizeof(folder));
	snprintf(path, sizeof(path), "%s/taken", folder);
	(void)mkdir(path, 0755);
	start(&tester, KL_FILE_CHOOSER_SAVE, folder);

	/* An empty name makes nothing and closes the field. */
	press_new(&tester);
	name_and_enter(&tester, "");
	check(tester.chooser.naming_folder == 0, "refusals: an empty name closes the field");
	check(tester.chooser.message[0] == '\0', "refusals: with no message");

	press_new(&tester);
	name_and_enter(&tester, "a/b");
	same = strcmp(tester.chooser.message, "A name can't contain \"/\".");
	check(same == 0 && tester.chooser.naming_folder, "refusals: a slash");
	name_and_enter(&tester, ".");
	same = strcmp(tester.chooser.message, "\".\" can't be used as a name.");
	check(same == 0 && tester.chooser.naming_folder, "refusals: a dot");
	name_and_enter(&tester, "..");
	same = strcmp(tester.chooser.message, "\"..\" can't be used as a name.");
	check(same == 0 && tester.chooser.naming_folder, "refusals: two dots");
	name_and_enter(&tester, "taken");
	same = strcmp(tester.chooser.message, "\"taken\" already exists.");
	check(same == 0 && tester.chooser.naming_folder, "refusals: a name that exists");

	/* A name too long for the file system. */
	memset(longer, 'x', sizeof(longer) - 1U);
	longer[sizeof(longer) - 1U] = '\0';
	name_and_enter(&tester, longer);
	same = strncmp(tester.chooser.message, "The folder can't be made: ", 26);
	check(same == 0 && tester.chooser.naming_folder, "refusals: another failure");
	same = strcmp(tester.chooser.folder, folder);
	check(same == 0, "refusals: the folder shown stays");
	finish(&tester);
}

/* The name the field starts with is selected: typing goes in its place, and a move of the caret keeps it. */
static void
test_typed_over(void)
{
	struct tester tester;
	char folder[1100];
	char made[1300];
	int same;

	/* Typed at once after the button, the name replaces the one shown. */
	make_folder("typed", 0755, folder, sizeof(folder));
	start(&tester, KL_FILE_CHOOSER_SAVE, folder);
	press_new(&tester);
	type(&tester, "Pictures");
	same = strcmp(tester.chooser.new_name.text, "Pictures");
	check(same == 0, "typed over: the plain name");
	key(&tester, KL_KEY_ENTER, 0U);
	snprintf(made, sizeof(made), "%s/Pictures", folder);
	check(is_folder(made), "typed over: the folder is made under it");
	keiui_chooser_go(&tester.chooser, folder);
	frame(&tester);

	/* So does one with a number, opened by the keys. */
	snprintf(made, sizeof(made), "%s/New Folder", folder);
	(void)mkdir(made, 0755);
	key(&tester, KEY_N, KL_MOD_CTRL | KL_MOD_SHIFT);
	same = strcmp(tester.chooser.new_name.text, "New Folder 2");
	check(same == 0, "typed over: the second name is offered");
	type(&tester, "b");
	same = strcmp(tester.chooser.new_name.text, "b");
	check(same == 0, "typed over: the second name");
	key(&tester, KL_KEY_ESC, 0U);

	/* End lets go of the selection, and what is typed follows the name. */
	press_new(&tester);
	key(&tester, KL_KEY_END, 0U);
	type(&tester, "b");
	same = strcmp(tester.chooser.new_name.text, "New Folder 2b");
	check(same == 0, "typed over: the name is kept after End");
	finish(&tester);
}

/* A folder made is gone into, and a file is saved in it. */
static void
test_make(void)
{
	struct tester tester;
	char folder[1100];
	char made[1300];
	char file[1400];
	int same;

	make_folder("make", 0755, folder, sizeof(folder));
	start(&tester, KL_FILE_CHOOSER_SAVE, folder);
	press_new(&tester);
	key(&tester, KEY_A, KL_MOD_CTRL);
	type(&tester, "Letters");
	key(&tester, KL_KEY_ENTER, 0U);
	snprintf(made, sizeof(made), "%s/Letters", folder);
	check(is_folder(made), "make: the folder is made");
	same = strcmp(tester.chooser.folder, made);
	check(same == 0, "make: it is shown");
	check(tester.chooser.naming_folder == 0, "make: the field is closed");
	check(tester.chooser.message[0] == '\0', "make: no message");
	check(!tester.chooser.answered, "make: Enter does not save");

	/* The keyboard is back in the name's field: typing goes there, and Save puts the file in the folder. */
	kl_field_set(&tester.chooser.name, "");
	frame(&tester);
	type(&tester, "a.txt");
	press(&tester, ACCEPT_X, BUTTON_Y);
	snprintf(file, sizeof(file), "%s/a.txt", made);
	same = strcmp(tester.chooser.answer, file);
	check(tester.chooser.answered && same == 0, "make: saved in the new folder");
	finish(&tester);

	/* A folder's choice gives the keyboard to the list, and the keys do what the button does. */
	start(&tester, KL_FILE_CHOOSER_FOLDER, folder);
	key(&tester, KEY_N, KL_MOD_CTRL | KL_MOD_SHIFT);
	check(tester.chooser.naming_folder == 1, "make: Ctrl+Shift+N opens the field");
	name_and_enter(&tester, "Chosen");
	snprintf(made, sizeof(made), "%s/Chosen", folder);
	same = strcmp(tester.chooser.folder, made);
	check(same == 0 && is_folder(made), "make: made in a folder's choice");
	finish(&tester);
}

/* What closes the field, and what the question holds back. */
static void
test_close(void)
{
	struct tester tester;
	char folder[1100];
	char inner[1300];
	char file[1400];
	FILE *stream;
	int same;

	make_folder("close", 0755, folder, sizeof(folder));
	snprintf(inner, sizeof(inner), "%s/inner", folder);
	(void)mkdir(inner, 0755);
	start(&tester, KL_FILE_CHOOSER_SAVE, inner);

	/* Esc closes the field, not the window. */
	press_new(&tester);
	key(&tester, KL_KEY_ESC, 0U);
	check(tester.chooser.naming_folder == 0, "close: Esc closes the field");
	check(!tester.chooser.answered, "close: and not the window");

	/* Ctrl+L takes the field's place. */
	press_new(&tester);
	key(&tester, KEY_L, KL_MOD_CTRL);
	check(tester.chooser.typing_path == 1 && tester.chooser.naming_folder == 0, "close: Ctrl+L");
	key(&tester, KL_KEY_ESC, 0U);

	/* The button to the folder above goes there. */
	press_new(&tester);
	press(&tester, UP_X, LOCATION_Y);
	same = strcmp(tester.chooser.folder, folder);
	check(same == 0 && tester.chooser.naming_folder == 0, "close: the folder above");

	/* A place of the sidebar. */
	press_new(&tester);
	keiui_chooser_go_place(&tester.chooser, 1U);
	frame(&tester);
	check(tester.chooser.naming_folder == 0, "close: a place of the sidebar");

	/* While the question before a file is replaced, neither the button nor the field work. */
	keiui_chooser_go(&tester.chooser, inner);
	snprintf(file, sizeof(file), "%s/old.txt", inner);
	stream = fopen(file, "w");
	if (stream != NULL)
		fclose(stream);
	kl_field_set(&tester.chooser.name, "old.txt");
	frame(&tester);
	press(&tester, ACCEPT_X, BUTTON_Y);
	check(tester.chooser.confirm == 1, "close: the question is up");
	press_new(&tester);
	check(tester.chooser.naming_folder == 0, "close: the button waits for the question");
	key(&tester, KEY_N, KL_MOD_CTRL | KL_MOD_SHIFT);
	check(tester.chooser.naming_folder == 0, "close: and the keys");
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
