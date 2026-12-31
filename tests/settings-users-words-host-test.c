/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test that the Users page's popups and administration are shown in
 * the user's language: the password's dialog opens with Japanese words, a
 * security key's refusals are said in Japanese, and every translation of
 * the administration and of the dialogs fits the fixed buffer it is copied
 * into.
 *
 * It also checks the PIN card of the Sign-in page: what it shows for each
 * state the desktop tells (one row, or a row each for the Secure PIN and
 * the PIN), that its buttons ask the desktop for the change without any
 * window or secret of Settings' own, what each answer of the desktop says,
 * and that the two rows' words and buttons do not overlap in any language.
 * The card's drawing calls are caught at the link (--wrap), so that no
 * canvas is needed; the last check alone measures with the tree's fonts.
 *
 * Run by tests/settings-users-words-host-test.sh from the top of the tree.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Control indices from page-users-password.c and page-users-pin.c. */
#define TEST_PASSWORD_CHANGE	400
#define TEST_PIN_APPLY		210
#define TEST_SECURE_APPLY	211

/* The lines and the buttons of one drawing of a card that are kept, and the bytes of a line. */
#define TEST_LINES		16U
#define TEST_DRAWN_BUTTONS	4U
#define TEST_LINE_BYTES		512U

/* The card's width the drawing is asked at, and the one of a small window. */
#define TEST_CARD_WIDTH		600
#define TEST_NARROW_WIDTH	396

/* The room a card keeps at each side, the edge its content starts at under a title, and a button's height (libkeiland's). */
#define TEST_CARD_SIDE		18
#define TEST_CARD_CONTENT	46
#define TEST_BUTTON_HEIGHT	32

/* The fonts the layout is measured with. */
#define TEST_FONT		"userland/desktop/fonts/mahora/Mahora-Regular.ttf"
#define TEST_FALLBACK		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"

/* The bytes each kind of text may take, its end included. */
#define TEST_MESSAGE		SE_MESSAGE
#define TEST_LABEL		48U
#define TEST_PLACEHOLDER	64U
#define TEST_BUTTON		SE_DIALOG_BUTTON_BYTES
#define TEST_TITLE		SE_DIALOG_TITLE_BYTES

/* The catalogs' directory, from the top of the tree. */
#define TEST_CATALOGS		"userland/desktop/locale"

/* Application state, font handle, fake desktop system, and check counters. */
static struct se_app test_app;
static struct kl_text test_text;
static char test_system;
static unsigned test_checks;
static unsigned test_failures;

/* The word the fake desktop gives for a refusal. */
static const char *test_refusal = "";

/* What the fake desktop offers, and what it says of the PIN. */
static unsigned test_capabilities = KL_SYSTEM_HAS_ACCOUNT | KL_SYSTEM_HAS_PIN | KL_SYSTEM_HAS_SIGN_IN;
static int test_pin_error;
static unsigned test_pin_state;
static int test_pin_secure;

/* The font the layout is measured with, and whether a button takes the library's width (else 100). */
static struct kl_text test_font;
static int test_real_width;

/* The changes asked of the fake desktop, the last one's window and kind, and what it answers when asked. */
static unsigned test_changes;
static const struct kl_window *test_change_window;
static uint32_t test_change_what;
static uint32_t test_change_request;
static int test_change_error;

/* The PINs set by the old call, which carries a password and a PIN. */
static unsigned test_set_pins;

/* The window the person uses. */
static char test_window;

/*
 * What the last drawing of a card showed: its title, its frame, its lines
 * (each with the width it was cut to, or -1 for none) and its buttons.
 */
struct test_button {
	char label[SE_DIALOG_BUTTON_BYTES];
	int enabled;
	int index;
	int x;
	int y;
	int width;
};
struct test_line {
	char text[TEST_LINE_BYTES];
	int x;
	int baseline;
	int width;
	unsigned pixels;
};
static char test_card_title[SE_DIALOG_TITLE_BYTES];
static int test_card_x;
static int test_card_top;
static int test_card_width;
static int test_card_height;
static struct test_line test_lines[TEST_LINES];
static unsigned test_line_count;
static struct test_button test_drawn[TEST_DRAWN_BUTTONS];
static unsigned test_drawn_count;

/*
 * The card with a row each for the Secure PIN and the PIN: the state the
 * desktop tells, and what each row says and its button asks.
 */
struct test_form {
	unsigned state;
	int secure;
	const char *secure_text;
	const char *secure_button;
	uint32_t secure_what;
	const char *pin_text;
	const char *pin_button;
};

/* The two rows' words. */
#define TEST_SUBTITLE		"The digits that sign in and unlock on this computer's screen. One of the two is used."
#define TEST_CHIP_KEPT		"Kept by this computer's security chip."
#define TEST_FILE_KEPT		"Kept in a file on this computer."
#define TEST_IN_USE		"In use."
#define TEST_NOT_USED		"Not used, since you have a Secure PIN."
#define TEST_CHIP_CHANGED	"The security chip is not the one used before. Setting it up again replaces the old Secure PIN."
#define TEST_CHIP_SILENT	"The security chip did not answer. Nothing was changed."
#define TEST_CHIP_OWNED		"Another system has locked the security chip, so the Secure PIN cannot be used."
#define TEST_CHIP_UNFIT		"This security chip cannot hold a Secure PIN."
#define TEST_CHIP_LOCKED	"The security chip takes no new PIN for now, after too many wrong tries. Leave the computer on and try again later."

/* The states that show two rows. */
static const struct test_form test_forms[] = {
	{ KL_ACCOUNT_PIN_NONE, 1, TEST_CHIP_KEPT, "Set Up", KL_ACCOUNT_CHANGE_SET_SECURE_PIN, TEST_FILE_KEPT, "Set Up" },
	{ KL_ACCOUNT_PIN_SET, 1, TEST_CHIP_KEPT, "Use This", KL_ACCOUNT_CHANGE_SET_SECURE_PIN, TEST_IN_USE, "Change PIN" },
	{ KL_ACCOUNT_PIN_SECURE, 1, TEST_IN_USE, "Change Secure PIN", KL_ACCOUNT_CHANGE_SET_SECURE_PIN, TEST_NOT_USED, "Use This" },
	{ KL_ACCOUNT_PIN_AGAIN, 1, TEST_CHIP_CHANGED, "Set Up", KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, TEST_NOT_USED, "Use This" },
	{ KL_ACCOUNT_PIN_SECURE, 0, TEST_IN_USE, "Change Secure PIN", KL_ACCOUNT_CHANGE_SET_SECURE_PIN, TEST_NOT_USED, "Use This" },
	{ KL_ACCOUNT_PIN_AGAIN, 0, TEST_CHIP_CHANGED, "Set Up", KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, TEST_NOT_USED, "Use This" }
};

/* The words the two rows add to a popup's body, and the buttons' words that are new. */
static const char *const test_chip_words[] = {
	TEST_SUBTITLE, TEST_CHIP_KEPT, TEST_FILE_KEPT, TEST_IN_USE, TEST_NOT_USED, TEST_CHIP_CHANGED,
	TEST_CHIP_SILENT, TEST_CHIP_OWNED, TEST_CHIP_UNFIT, TEST_CHIP_LOCKED
};
static const char *const test_row_buttons[] = { "Set Up", "Use This", "Change Secure PIN" };

/* The security keys' refusal words. */
static const char *const test_refusals[] = {
	"bad-secret", "bad-key-pin", "locked", "no-key", "many-keys", "key-locked", "key-replug", "no-pin",
	"pin-set", "pin-policy", "not-allowed", "timeout", "canceled", "locked-account", "not-enrolled", "device"
};

/* The English words a Japanese line may keep: names and a command. */
static const char *const test_kept_words[] = { "PIN", "USB", "NFC", "fidoctl", "set", "pin" };

/* The administration's messages (the refusals' sayings and the page's own). */
static const char *const test_messages[] = {
	"Only an administrator can change the users.",
	"Your password is wrong.",
	"That user no longer exists.",
	"That user name is already taken.",
	"Use a user name of lower-case letters, digits, - and _, starting with a letter; no : in the full name.",
	"The new password is not accepted: use at least 8 characters.",
	"The computer must keep at least one administrator.",
	"You cannot do that to your own account here.",
	"System accounts cannot be changed here.",
	"That user is logged in or has programs running. Log them out first.",
	"A home folder of that name is already there. It must be moved away first.",
	"The request was not understood.",
	"Done.",
	"The change could not be made.",
	"This desktop cannot change the users.",
	"Another change is under way. Try again in a moment.",
	"The names or the password are too long.",
	"The change could not be asked ({1}).",
	"Changing..."
};

/* The fields' labels of the administration and of the dialogs. */
static const char *const test_labels[] = {
	"User name", "Full name", "New password", "Your password",
	"Current password", "New password again", "Password", "New PIN", "New PIN again"
};

/* The fields' placeholders. */
static const char *const test_placeholders[] = {
	"Lower-case letters and digits", "The name shown", "At least 8 characters",
	"To confirm the change", "Your password now", "The same again", "Four to six digits"
};

/* The dialogs' buttons. */
static const char *const test_buttons[] = {
	"Next", "Change Password", "Continue", "Change", "Remove", "Set PIN", "Done"
};

/* The dialogs' titles. */
static const char *const test_titles[] = {
	"Change your password", "Sign-in methods", "Password"
};

/* The Sign-in page's words: its name and summary, the PIN card's and what points to the page. */
static const char *const test_sign_in[] = {
	"Sign-in",
	"How you sign in to this computer and unlock it.",
	"They are set on the Sign-in page.",
	"Not set up: set a PIN on the Sign-in page.",
	"No key registered: add one on the Sign-in page.",
	"Your account is locked: it cannot have a PIN.",
	"Another check is under way. Try again in a moment.",
	"This desktop cannot set a PIN.",
	"The PIN could not be changed."
};

static void check(int passed, const char *what);
static void check_fit(const char *language, const char *const *words, size_t count, size_t size);
static void case_password_dialog(void);
static void open_pin_app(void);
static void draw_pin_card(void);
static int drawn_line(const char *english);
static int drawn_text(const char *shown);
static void check_button(const char *english, int enabled, const char *what);
static void check_row_button(int index, const char *english, int enabled, const char *what);
static void check_message(const char *english, const char *what);
static void check_message_titled(const char *title, const char *english, const char *what);
static void case_pin_card(void);
static void case_pin_asked(void);
static void case_pin_answers(void);
static void case_pin_rows(void);
static void case_pin_words(void);
static void case_pin_chip_changed(void);
static void check_no_overlap(const struct kl_rect *rects, unsigned count, const char *what);
static void check_layout(const char *what, int whole);
static void case_pin_layout(void);
static void case_sign_in_page(void);
static void case_key_refusals(void);
static int english_left(const char *text);
static void case_fit(void);

/*
 * Runs the checks of the Users page's words.
 */
int
main(void)
{
	int opened;

	/* Opens Settings' shared widget input without a display server. */
	memset(&test_text, 0, sizeof(test_text));
	opened = se_fields_open(&test_text);
	check(opened == 0, "settings fields input opens");
	if (opened != 0)
		return 1;

	/* The Japanese popups. */
	opened = kl_tr_open_directory(TEST_CATALOGS, "settings", "ja");
	check(opened == 0, "the Japanese catalog opens");
	case_password_dialog();
	case_pin_card();
	case_pin_asked();
	case_pin_answers();
	case_pin_rows();
	case_pin_words();
	case_pin_chip_changed();
	case_sign_in_page();
	case_key_refusals();
	kl_tr_close();

	/* Every language's words fit, and the two rows of the PIN card. */
	case_fit();
	case_pin_layout();

	/* Releases the shared widget input. */
	se_fields_close();

	/* Reports the summary and exit status. */
	fprintf(stderr, "settings-users-words-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* The fake desktop: it offers what the case chose. */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;
	return test_capabilities;
}

/* The fake desktop: it tells of the PIN what the case chose; nothing without the change, as the library. */
int
kl_system_account_pin_state(
	const struct kl_system *system,
	unsigned *state,
	int *secure,
	int *password)
{
	(void)system;
	if ((test_capabilities & KL_SYSTEM_HAS_SIGN_IN) == 0U)
		return ENOTSUP;
	*state = test_pin_state;
	*secure = test_pin_secure;
	*password = 1;
	return test_pin_error;
}

/* The fake desktop: it keeps what was asked, and answers as the case chose. */
int
kl_system_account_change(
	struct kl_system *system,
	struct kl_window *window,
	uint32_t what,
	uint32_t *request)
{
	(void)system;
	test_changes++;
	test_change_window = window;
	test_change_what = what;
	if (test_change_error != 0)
		return test_change_error;
	*request = ++test_change_request;
	return 0;
}

/* The fake desktop: the old call, which the card no longer makes. */
int
kl_system_account_set_pin(
	struct kl_system *system,
	const char *current,
	const char *pin,
	uint32_t *request)
{
	(void)system;
	(void)current;
	(void)pin;
	(void)request;
	test_set_pins++;
	return 0;
}

/* The card's frame, caught at the link: its title and place kept; returns the edge its content starts at. */
int __wrap_se_card_begin(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int height, const char *title, const char *subtitle);

int
__wrap_se_card_begin(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	int height,
	const char *title,
	const char *subtitle)
{
	(void)app;
	(void)canvas;
	(void)subtitle;
	(void)snprintf(test_card_title, sizeof(test_card_title), "%s", title);
	test_card_x = x;
	test_card_top = top;
	test_card_width = width;
	test_card_height = height;
	return top + TEST_CARD_CONTENT;
}

/* A line of text cut to a width, caught at the link and kept. */
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	struct test_line *line;

	(void)text;
	(void)canvas;
	(void)bold;
	(void)color;
	if (test_line_count < TEST_LINES) {
		line = &test_lines[test_line_count];
		(void)snprintf(line->text, sizeof(line->text), "%s", string);
		line->x = x;
		line->baseline = baseline;
		line->width = width;
		line->pixels = pixels;
		test_line_count++;
	}

	/* No width is asked of it. */
	return 0;
}

/* The first line of a sentence broken in two, caught at the link and kept. */
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);

int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	struct test_line *line;

	(void)text;
	(void)canvas;
	(void)bold;
	(void)color;
	if (test_line_count < TEST_LINES) {
		line = &test_lines[test_line_count];
		(void)snprintf(line->text, sizeof(line->text), "%.*s", (int)length, string);
		line->x = x;
		line->baseline = baseline;
		line->width = -1;
		line->pixels = pixels;
		test_line_count++;
	}

	/* No width is asked of it. */
	return 0;
}

/* A row's dot and the line between rows, caught at the link: nothing is drawn. */
void __wrap_se_dot_draw(struct kl_canvas *canvas, float cx, float cy, kl_color color);
void __wrap_kl_canvas_line(struct kl_canvas *canvas, float x0, float y0, float x1, float y1, float thickness, kl_color color);

void
__wrap_se_dot_draw(
	struct kl_canvas *canvas,
	float cx,
	float cy,
	kl_color color)
{
	(void)canvas;
	(void)cx;
	(void)cy;
	(void)color;
}

void
__wrap_kl_canvas_line(
	struct kl_canvas *canvas,
	float x0,
	float y0,
	float x1,
	float y1,
	float thickness,
	kl_color color)
{
	(void)canvas;
	(void)x0;
	(void)y0;
	(void)x1;
	(void)y1;
	(void)thickness;
	(void)color;
}

/* A button's width, caught at the link: any width does, the library's when the layout is measured. */
int __wrap_se_button_width(struct se_app *app, const char *label);
int __real_se_button_width(struct se_app *app, const char *label);

int
__wrap_se_button_width(
	struct se_app *app,
	const char *label)
{
	int width;

	/* The library's measure, or any width. */
	width = 100;
	if (test_real_width)
		width = __real_se_button_width(app, label);
	return width;
}

/* A button, caught at the link and kept. */
int __wrap_se_button_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int primary, int enabled, int index);

int
__wrap_se_button_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	const char *label,
	int primary,
	int enabled,
	int index)
{
	struct test_button *button;
	int width;

	(void)canvas;
	(void)primary;
	width = __wrap_se_button_width(app, label);
	if (test_drawn_count < TEST_DRAWN_BUTTONS) {
		button = &test_drawn[test_drawn_count];
		(void)snprintf(button->label, sizeof(button->label), "%s", label);
		button->enabled = enabled;
		button->index = index;
		button->x = x;
		button->y = y;
		button->width = width;
		test_drawn_count++;
	}

	/* The width drawn. */
	return width;
}

/* The fake desktop: it has told that no PIN is set. */
int
kl_system_account_enrolled(
	const struct kl_system *system,
	unsigned *pin,
	unsigned *keys)
{
	(void)system;
	*pin = 0U;
	*keys = 0U;
	return 1;
}

/* The fake desktop: it refuses with the word the case chose. */
int
kl_system_account_refusal(
	const struct kl_system *system,
	uint32_t request,
	char *reason,
	size_t size)
{
	(void)system;
	(void)request;
	(void)snprintf(reason, size, "%s", test_refusal);
	return 1;
}

/* Counts a check and prints a failure line when it does not hold. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;

	/* Records a failed assertion. */
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Checks the words of one kind in one language: known to Japanese, and each with room in its buffer. */
static void
check_fit(
	const char *language,
	const char *const *words,
	size_t count,
	size_t size)
{
	const char *shown;
	size_t index;
	size_t length;
	int same;
	int japanese;
	char what[256];

	/* Each word. */
	japanese = strcmp(language, "ja") == 0;
	for (index = 0; index < count; index++) {
		shown = kl_tr(words[index]);
		length = strlen(shown);
		(void)snprintf(what, sizeof(what), "%s: \"%.80s\" takes %zu bytes of %zu", language, words[index], length, size);
		check(length < size, what);

		/* Japanese has its own words for all of them. */
		if (!japanese)
			continue;
		same = strcmp(shown, words[index]);
		(void)snprintf(what, sizeof(what), "ja: \"%.80s\" is translated", words[index]);
		check(same != 0, what);
	}
}

/* Opens the password's popup: its title, label, placeholder and button are Japanese. */
static void
case_password_dialog(void)
{
	int used;
	int same;

	/* A desktop that changes the password. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.system = (struct kl_system *)&test_system;

	/* Change Password pressed. */
	used = se_password_press(&test_app, TEST_PASSWORD_CHANGE);
	check(used == 1, "Change Password is the password card's");
	check(test_app.dialog.open == 1, "the password popup opens");
	same = strcmp(test_app.dialog.title, "Change your password");
	check(same != 0, "the password popup's title is translated");
	same = strcmp(test_app.dialog.title, kl_tr("Change your password"));
	check(same == 0, "the password popup's title is the catalog's");
	same = strcmp(test_app.dialog.labels[0], "Current password");
	check(same != 0, "the password popup's label is translated");
	se_password_end(&test_app);
}

/* An application on a desktop that signs in with a PIN, none set yet, with a window the person uses. */
static void
open_pin_app(void)
{
	memset(&test_app, 0, sizeof(test_app));
	test_app.system = (struct kl_system *)&test_system;
	test_app.kl_window = (struct kl_window *)&test_window;
	test_app.text = &test_text;
	test_capabilities = KL_SYSTEM_HAS_ACCOUNT | KL_SYSTEM_HAS_PIN | KL_SYSTEM_HAS_SIGN_IN;
	test_pin_error = 0;
	test_pin_state = KL_ACCOUNT_PIN_NONE;
	test_pin_secure = 0;
	test_change_error = 0;
	test_changes = 0U;
}

/* Draws the PIN card, keeping what it showed. */
static void
draw_pin_card(void)
{
	test_card_title[0] = '\0';
	test_line_count = 0U;
	test_drawn_count = 0U;
	(void)se_keys_soft_draw(&test_app, NULL, 0, 0, TEST_CARD_WIDTH);
}

/* Tells whether the card showed a line with the catalog's Japanese for an English text. */
static int
drawn_line(
	const char *english)
{
	const char *shown;
	unsigned index;
	int same;

	/* The catalog must have its own words. */
	shown = kl_tr(english);
	same = strcmp(shown, english);
	if (same == 0)
		return 0;

	/* One of the lines. */
	index = (unsigned)drawn_text(shown);
	if (index != 0U)
		return 1;

	/* Not shown. */
	return 0;
}

/* Tells whether the card showed a line of exactly these words. */
static int
drawn_text(
	const char *shown)
{
	unsigned index;
	int same;

	/* One of the lines. */
	for (index = 0U; index < test_line_count; index++) {
		same = strcmp(test_lines[index].text, shown);
		if (same == 0)
			return 1;
	}

	/* Not shown. */
	return 0;
}

/* Checks that the card drew its one button, with its words and whether it may be pressed. */
static void
check_button(
	const char *english,
	int enabled,
	const char *what)
{
	int same;

	check(test_drawn_count == 1U, what);
	if (test_drawn_count != 1U)
		return;
	same = strcmp(test_drawn[0].label, kl_tr(english));
	check(same == 0, what);
	check((test_drawn[0].enabled != 0) == enabled, what);
	check(test_drawn[0].index == TEST_PIN_APPLY, what);
}

/* Checks that the card drew a row's button by its control, with its words and whether it may be pressed. */
static void
check_row_button(
	int index,
	const char *english,
	int enabled,
	const char *what)
{
	const struct test_button *button;
	unsigned at;
	int same;

	/* The button of the control. */
	button = NULL;
	for (at = 0U; at < test_drawn_count; at++) {
		if (test_drawn[at].index == index)
			button = &test_drawn[at];
	}

	/* Drawn, with its words and state. */
	check(button != NULL, what);
	if (button == NULL)
		return;
	same = strcmp(button->label, kl_tr(english));
	check(same == 0, what);
	check((button->enabled != 0) == enabled, what);
}

/* Checks that the popup of the PIN says a text, with Done alone to close it; Done and Cancel both close it. */
static void
check_message(
	const char *english,
	const char *what)
{
	check_message_titled("PIN", english, what);
}

/* Checks the popup's title and text, with Done alone to close it; Done closes it. */
static void
check_message_titled(
	const char *title,
	const char *english,
	const char *what)
{
	int same;

	check(test_app.dialog.open == 1, what);
	if (test_app.dialog.open != 1)
		return;
	same = strcmp(test_app.dialog.title, kl_tr(title));
	check(same == 0, what);
	same = strcmp(test_app.dialog.body, kl_tr(english));
	check(same == 0, what);
	same = strcmp(test_app.dialog.body, english);
	check(same != 0, what);
	same = strcmp(test_app.dialog.primary, kl_tr("Done"));
	check(same == 0, what);
	check(test_app.dialog.final == 1, what);
	check(test_app.dialog.field_count == 0U, what);
	check(test_app.dialog.ready == NULL || test_app.dialog.ready(&test_app) == 1, what);
	check(test_app.dialog.act == se_keys_soft_act, what);

	/* Done closes it, and so does Cancel (Esc). */
	se_keys_soft_act(&test_app, SE_DIALOG_PRIMARY);
	check(test_app.dialog.open == 0, what);
}

/* The card in each state the desktop tells: what it says, its button, and no Remove. */
static void
case_pin_card(void)
{
	int same;

	/* A desktop without the change (the PIN of another kind alone): said so, with no button. */
	open_pin_app();
	test_capabilities = KL_SYSTEM_HAS_ACCOUNT | KL_SYSTEM_HAS_PIN;
	draw_pin_card();
	same = strcmp(test_card_title, kl_tr("PIN"));
	check(same == 0, "the card is named PIN");
	check(drawn_line("This desktop cannot set a PIN here."), "a desktop without the change says so");
	check(test_drawn_count == 0U, "a desktop without the change has no button");
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	check(test_changes == 0U, "a desktop without the change is not asked");

	/* Not told yet: looked for, the button not pressable. */
	open_pin_app();
	test_pin_error = EAGAIN;
	draw_pin_card();
	check(drawn_line("Looking for your PIN..."), "an untold state is looked for");
	check_button("Set Up PIN", 0, "an untold state leaves the button grey");
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	check(test_changes == 0U, "an untold state is not asked to change");

	/* No PIN. */
	open_pin_app();
	draw_pin_card();
	check(drawn_line("No PIN is set. The login and locked screens take your password."), "no PIN is said");
	check_button("Set Up PIN", 1, "no PIN offers Set Up PIN");

	/* A PIN on a computer that cannot hold a Secure PIN. */
	open_pin_app();
	test_pin_state = KL_ACCOUNT_PIN_SET;
	draw_pin_card();
	check(drawn_line("A PIN is set. The login and locked screens ask for it first."), "a PIN is said");
	check_button("Change PIN", 1, "a PIN offers Change PIN alone");

	/* Without a chip, the one row has no Secure PIN to press. */
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_changes == 0U, "one row asks no Secure PIN");

	/* A popup open: the button waits. */
	open_pin_app();
	se_dialog_open(&test_app, NULL, NULL);
	draw_pin_card();
	check_button("Set Up PIN", 0, "a popup leaves the button grey");
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	check(test_changes == 0U, "a popup lets no change be asked");
	se_dialog_close(&test_app);
}

/* The button asks the desktop for the change, with no popup, and its answers that need no words. */
static void
case_pin_asked(void)
{
	static const int quiet[] = { 0, ECANCELED };
	size_t index;
	int used;
	int taken;

	/* Each answer that says nothing. */
	for (index = 0U; index < sizeof(quiet) / sizeof(quiet[0]); index++) {
		open_pin_app();
		used = se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		check(used == 1, "Set Up PIN is the PIN card's");
		check(test_changes == 1U, "the change is asked once");
		check(test_change_window == (const struct kl_window *)&test_window, "the change names the person's window");
		check(test_change_what == KL_ACCOUNT_CHANGE_SET_PIN, "the change asked is a PIN's");
		check(test_app.dialog.open == 0, "no popup asks for a secret");
		check(test_app.keys.asked == 1, "the change is awaited");
		check(test_app.keys.request == test_change_request, "the change awaited is the one asked");
		check(test_app.keys.flow == SE_KEYS_FLOW_PIN_SET, "the change awaited is the PIN's");

		/* Awaited: the button waits, and another press asks nothing. */
		draw_pin_card();
		check_button("Set Up PIN", 0, "an awaited change leaves the button grey");
		(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		check(test_changes == 1U, "one change at a time");

		/* The answer, on whatever page is shown then: nothing said, the button back. */
		test_app.page = SE_PAGE_HOME;
		taken = se_keys_result(&test_app, test_change_request, quiet[index]);
		check(taken == 1, "the answer is the page's");
		check(test_app.keys.asked == 0, "the change is no longer awaited");
		check(test_app.dialog.open == 0, "a change made or left says nothing");
		draw_pin_card();
		check_button("Set Up PIN", 1, "the button is back");
	}

	/* A control that is not the card's. */
	open_pin_app();
	used = se_keys_soft_press(&test_app, TEST_PASSWORD_CHANGE);
	check(used == 0, "another card's control is left alone");
}

/* What each answer and each refusal to ask says. */
static void
case_pin_answers(void)
{
	static const struct {
		int error;
		const char *word;
		const char *english;
	} answers[] = {
		{ EPERM, "locked-account", "Your account is locked: it cannot have a PIN." },
		{ EPERM, "failed", "The PIN could not be changed." },
		{ EBUSY, "", "Another check is under way. Try again in a moment." },
		{ ENOTSUP, "", "This desktop cannot set a PIN." },
		{ EIO, "", "The PIN could not be changed." },
		{ EINVAL, "", "The PIN could not be changed." }
	};
	static const struct {
		int error;
		const char *english;
	} refused[] = {
		{ ENOTSUP, "This desktop cannot set a PIN." },
		{ EINVAL, "The PIN could not be changed." }
	};
	size_t index;
	int same;
	char what[128];

	/* Each answer. */
	for (index = 0U; index < sizeof(answers) / sizeof(answers[0]); index++) {
		open_pin_app();
		test_refusal = answers[index].word;
		(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		(void)se_keys_result(&test_app, test_change_request, answers[index].error);
		(void)snprintf(what, sizeof(what), "answer %d \"%s\" says \"%.60s\"", answers[index].error, answers[index].word, answers[index].english);
		check(test_app.keys.asked == 0, what);
		check_message(answers[index].english, what);
	}

	/* Cancel closes the words too. */
	open_pin_app();
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	(void)se_keys_result(&test_app, test_change_request, EIO);
	se_keys_soft_act(&test_app, SE_DIALOG_CANCEL);
	check(test_app.dialog.open == 0, "Cancel closes the words");

	/* The desktop not asked: said at once. */
	for (index = 0U; index < sizeof(refused) / sizeof(refused[0]); index++) {
		open_pin_app();
		test_change_error = refused[index].error;
		(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		(void)snprintf(what, sizeof(what), "a change not asked (%d) says \"%.60s\"", refused[index].error, refused[index].english);
		check(test_app.keys.asked == 0, what);
		check_message(refused[index].english, what);
	}

	/* An answer while another popup is open (not to be expected) is only logged. */
	open_pin_app();
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	se_dialog_open(&test_app, NULL, NULL);
	se_dialog_step(&test_app, "Other", 0U, 0U, "Other", "Done", 0);
	(void)se_keys_result(&test_app, test_change_request, EIO);
	check(test_app.keys.asked == 0, "an answer under another popup ends the wait");
	same = strcmp(test_app.dialog.title, "Other");
	check(same == 0, "an answer under another popup leaves it");
	se_dialog_close(&test_app);

	/* No password and no PIN ever left by the old call. */
	check(test_set_pins == 0U, "Settings sends no PIN of its own");
}

/* The two rows: what each says, its button, and the change each asks. */
static void
case_pin_rows(void)
{
	const struct test_form *form;
	size_t index;
	char what[128];
	int used;

	/* Each state that shows two rows. */
	for (index = 0U; index < sizeof(test_forms) / sizeof(test_forms[0]); index++) {
		form = &test_forms[index];
		(void)snprintf(what, sizeof(what), "two rows: state %u secure %d", form->state, form->secure);
		open_pin_app();
		test_pin_state = form->state;
		test_pin_secure = form->secure;
		draw_pin_card();
		check(drawn_line(TEST_SUBTITLE), what);
		check(drawn_text("Secure PIN"), what);
		check(drawn_text(kl_tr("PIN")), what);
		check(drawn_line(form->secure_text), what);
		check(drawn_line(form->pin_text), what);
		check(test_drawn_count == 2U, what);
		check_row_button(TEST_SECURE_APPLY, form->secure_button, 1, what);
		check_row_button(TEST_PIN_APPLY, form->pin_button, 1, what);

		/* The Secure PIN's button: its kind asked, with no popup, and both wait. */
		used = se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
		check(used == 1, what);
		check(test_changes == 1U, what);
		check(test_change_what == form->secure_what, what);
		check(test_change_window == (const struct kl_window *)&test_window, what);
		check(test_app.dialog.open == 0, what);
		check(test_app.keys.asked == 1, what);
		check(test_app.keys.flow == SE_KEYS_FLOW_PIN_SET, what);
		draw_pin_card();
		check_row_button(TEST_SECURE_APPLY, form->secure_button, 0, what);
		check_row_button(TEST_PIN_APPLY, form->pin_button, 0, what);
		(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		check(test_changes == 1U, what);
		(void)se_keys_result(&test_app, test_change_request, ECANCELED);
		check(test_app.dialog.open == 0, what);

		/* The PIN's button asks for a PIN. */
		(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
		check(test_changes == 2U, what);
		check(test_change_what == KL_ACCOUNT_CHANGE_SET_PIN, what);
		(void)se_keys_result(&test_app, test_change_request, 0);

		/* A popup open: both wait. */
		se_dialog_open(&test_app, NULL, NULL);
		draw_pin_card();
		check_row_button(TEST_SECURE_APPLY, form->secure_button, 0, what);
		check_row_button(TEST_PIN_APPLY, form->pin_button, 0, what);
		(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
		check(test_changes == 2U, what);
		se_dialog_close(&test_app);
	}

	/* A state not told yet: one row looked for, and no Secure PIN asked. */
	open_pin_app();
	test_pin_error = EAGAIN;
	test_pin_secure = 1;
	draw_pin_card();
	check(drawn_line("Looking for your PIN..."), "an untold state of a computer with a chip is looked for");
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_changes == 0U, "an untold state asks no Secure PIN");
}

/* What each refusal's word says, under the name of what was being changed. */
static void
case_pin_words(void)
{
	static const struct {
		const char *word;
		const char *english;
	} answers[] = {
		{ "device", TEST_CHIP_SILENT },
		{ "chip-gone", TEST_CHIP_SILENT },
		{ "chip-owned", TEST_CHIP_OWNED },
		{ "chip-unfit", TEST_CHIP_UNFIT },
		{ "chip-none", TEST_CHIP_UNFIT },
		{ "chip-locked", TEST_CHIP_LOCKED },
		{ "busy", "Another check is under way. Try again in a moment." },
		{ "locked-account", "Your account is locked: it cannot have a PIN." },
		{ "changed-meanwhile", "The PIN could not be changed." },
		{ "failed", "The PIN could not be changed." }
	};
	static const struct {
		int control;
		const char *title;
	} changes[] = {
		{ TEST_PIN_APPLY, "PIN" },
		{ TEST_SECURE_APPLY, "Secure PIN" }
	};
	size_t index;
	size_t change;
	char what[128];

	/* Each word, for each of the two changes. */
	for (index = 0U; index < sizeof(answers) / sizeof(answers[0]); index++) {
		for (change = 0U; change < sizeof(changes) / sizeof(changes[0]); change++) {
			open_pin_app();
			test_pin_state = KL_ACCOUNT_PIN_SECURE;
			test_pin_secure = 1;
			test_refusal = answers[index].word;
			(void)se_keys_soft_press(&test_app, changes[change].control);
			(void)se_keys_result(&test_app, test_change_request, EPERM);
			(void)snprintf(what, sizeof(what), "%s: \"%s\" says \"%.60s\"", changes[change].title, answers[index].word, answers[index].english);
			check(test_app.keys.asked == 0, what);
			check_message_titled(changes[change].title, answers[index].english, what);
		}
	}

	/* A change of the Secure PIN the desktop could not be asked. */
	open_pin_app();
	test_pin_state = KL_ACCOUNT_PIN_SECURE;
	test_pin_secure = 1;
	test_change_error = ENOTSUP;
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check_message_titled("Secure PIN", "This desktop cannot set a PIN.", "a Secure PIN not asked is said");
}

/* A chip that is not the one before: said in the row, the next press renews, and a change that goes through forgets it. */
static void
case_pin_chip_changed(void)
{
	/* The Secure PIN's change refused for the chip. */
	open_pin_app();
	test_pin_state = KL_ACCOUNT_PIN_SECURE;
	test_pin_secure = 1;
	test_refusal = "chip-changed";
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_change_what == KL_ACCOUNT_CHANGE_SET_SECURE_PIN, "a Secure PIN in use is changed");
	(void)se_keys_result(&test_app, test_change_request, EPERM);
	check(test_app.dialog.open == 0, "a changed chip opens no popup");
	check(test_app.keys.asked == 0, "a changed chip ends the wait");

	/* The row says it, and Set Up makes the Secure PIN anew. */
	draw_pin_card();
	check(drawn_line(TEST_CHIP_CHANGED), "a changed chip is said in the row");
	check(drawn_line(TEST_NOT_USED), "the PIN's row stays beside a changed chip");
	check_row_button(TEST_SECURE_APPLY, "Set Up", 1, "a changed chip offers Set Up");
	check_row_button(TEST_PIN_APPLY, "Use This", 1, "the PIN's row offers Use This");
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_change_what == KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, "a changed chip is renewed");

	/* Not gone on with: still remembered. */
	(void)se_keys_result(&test_app, test_change_request, ECANCELED);
	draw_pin_card();
	check(drawn_line(TEST_CHIP_CHANGED), "a change left keeps the word of the chip");
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_change_what == KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, "it is still renewed");

	/* Gone through: forgotten. */
	(void)se_keys_result(&test_app, test_change_request, 0);
	draw_pin_card();
	check(drawn_line(TEST_IN_USE), "a change that went through forgets the chip");
	check_row_button(TEST_SECURE_APPLY, "Change Secure PIN", 1, "Change Secure PIN is back");
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_change_what == KL_ACCOUNT_CHANGE_SET_SECURE_PIN, "a forgotten chip is not renewed");
	(void)se_keys_result(&test_app, test_change_request, ECANCELED);

	/* A PIN's change that goes through forgets it too. */
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	(void)se_keys_result(&test_app, test_change_request, EPERM);
	(void)se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	(void)se_keys_result(&test_app, test_change_request, 0);
	draw_pin_card();
	check(drawn_line(TEST_IN_USE), "a PIN's change forgets the chip");

	/* Refused when the PIN was in use: the Secure PIN's row says it, the PIN's row stays. */
	open_pin_app();
	test_pin_state = KL_ACCOUNT_PIN_SET;
	test_pin_secure = 1;
	test_refusal = "chip-changed";
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	(void)se_keys_result(&test_app, test_change_request, EPERM);
	draw_pin_card();
	check(drawn_line(TEST_CHIP_CHANGED), "with a PIN in use, the chip's word is in the Secure PIN's row");
	check(drawn_line(TEST_IN_USE), "with a PIN in use, the PIN's row says so");
	check_row_button(TEST_SECURE_APPLY, "Set Up", 1, "with a PIN in use, Set Up");
	check_row_button(TEST_PIN_APPLY, "Change PIN", 1, "with a PIN in use, Change PIN");
	(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
	check(test_change_what == KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN, "with a PIN in use, renewed");
}

/* The page's name, summary and words, and the word that opens it unchanged. */
static void
case_sign_in_page(void)
{
	const struct se_page *page;
	int same;

	page = &se_pages[SE_PAGE_SECURITY_KEYS];
	same = strcmp(page->name, "Sign-in");
	check(same == 0, "the page is named Sign-in");
	same = strcmp(page->summary, "How you sign in to this computer and unlock it.");
	check(same == 0, "the page's summary");
	same = strcmp(page->word, "security-keys");
	check(same == 0, "the word that opens the page is unchanged");
	check(strstr(page->keywords, "sign-in") != NULL, "a search finds the page by sign-in");
	check(strstr(page->keywords, "security keys") != NULL, "a search still finds the page by security keys");
}

/* Tells whether a line holds an English word of three or more letters that Japanese does not keep. */
static int
english_left(
	const char *text)
{
	char word[64];
	size_t length;
	size_t index;
	size_t kept;
	int known;
	int same;

	/* Each run of ASCII letters. */
	length = 0U;
	for (index = 0U; ; index++) {
		if (isascii((unsigned char)text[index]) && isalpha((unsigned char)text[index])) {
			if (length + 1U < sizeof(word))
				word[length++] = text[index];
			continue;
		}

		/* A word that ends. */
		word[length] = '\0';
		known = length < 3U;
		for (kept = 0U; kept < sizeof(test_kept_words) / sizeof(test_kept_words[0]); kept++) {
			same = strcmp(word, test_kept_words[kept]);
			if (same == 0)
				known = 1;
		}

		/* An English word left. */
		if (!known)
			return 1;
		length = 0U;
		if (text[index] == '\0')
			return 0;
	}
}

/* Asks the line of each of the security keys' refusals: each is Japanese. */
static void
case_key_refusals(void)
{
	const char *line;
	size_t index;
	int left;
	char what[256];

	/* A desktop with keys. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.system = (struct kl_system *)&test_system;

	/* Each word the desktop may give. */
	for (index = 0U; index < sizeof(test_refusals) / sizeof(test_refusals[0]); index++) {
		test_refusal = test_refusals[index];
		line = se_keys_refusal(&test_app, 1U);
		left = english_left(line);
		(void)snprintf(what, sizeof(what), "ja: the refusal \"%s\" says \"%.120s\"", test_refusal, line);
		check(left == 0, what);
	}
}

/* Checks in each language that each translation fits where it goes. */
static void
case_fit(void)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	size_t index;
	int opened;

	/* Each language's catalog. */
	for (index = 0; index < sizeof(languages) / sizeof(languages[0]); index++) {
		opened = kl_tr_open_directory(TEST_CATALOGS, "settings", languages[index]);
		check(opened == 0, "a catalog opens");
		check_fit(languages[index], test_messages, sizeof(test_messages) / sizeof(test_messages[0]), TEST_MESSAGE);
		check_fit(languages[index], test_labels, sizeof(test_labels) / sizeof(test_labels[0]), TEST_LABEL);
		check_fit(languages[index], test_placeholders, sizeof(test_placeholders) / sizeof(test_placeholders[0]), TEST_PLACEHOLDER);
		check_fit(languages[index], test_buttons, sizeof(test_buttons) / sizeof(test_buttons[0]), TEST_BUTTON);
		check_fit(languages[index], test_titles, sizeof(test_titles) / sizeof(test_titles[0]), TEST_TITLE);
		check_fit(languages[index], test_sign_in, sizeof(test_sign_in) / sizeof(test_sign_in[0]), TEST_MESSAGE);
		check_fit(languages[index], test_chip_words, sizeof(test_chip_words) / sizeof(test_chip_words[0]), TEST_LINE_BYTES);
		check_fit(languages[index], test_row_buttons, sizeof(test_row_buttons) / sizeof(test_row_buttons[0]), TEST_BUTTON);
		kl_tr_close();
	}
}

/* Checks that no two of the boxes overlap. */
static void
check_no_overlap(
	const struct kl_rect *rects,
	unsigned count,
	const char *what)
{
	unsigned first;
	unsigned second;
	int apart;

	/* Each pair. */
	for (first = 0U; first < count; first++) {
		for (second = first + 1U; second < count; second++) {
			apart = 0;
			if (rects[first].x + rects[first].width <= rects[second].x)
				apart = 1;
			else if (rects[second].x + rects[second].width <= rects[first].x)
				apart = 1;
			else if (rects[first].y + rects[first].height <= rects[second].y)
				apart = 1;
			else if (rects[second].y + rects[second].height <= rects[first].y)
				apart = 1;
			check(apart, what);
		}
	}
}

/* Checks the card drawn: every line and button inside it and none over another, and with whole no line cut. */
static void
check_layout(
	const char *what,
	int whole)
{
	struct kl_rect rects[TEST_LINES + TEST_DRAWN_BUTTONS];
	struct kl_text_line metrics;
	const struct test_line *line;
	const struct test_button *button;
	char place[384];
	unsigned count;
	unsigned index;
	int width;
	int inside;

	/* The lines: whole, between the card's sides, above its foot. */
	count = 0U;
	for (index = 0U; index < test_line_count; index++) {
		line = &test_lines[index];
		width = kl_text_width(&test_font, line->text, strlen(line->text), line->pixels, 0);
		(void)snprintf(place, sizeof(place), "%s: the line \"%.100s\" (%d of %d)", what, line->text, width, line->width);
		if (whole)
			check(line->width < 0 || width <= line->width, place);

		/* A line cut to its width takes that at most. */
		if (line->width >= 0 && width > line->width)
			width = line->width;
		kl_text_metrics(&test_font, line->pixels, &metrics);
		rects[count].x = line->x;
		rects[count].y = line->baseline - metrics.ascent;
		rects[count].width = width;
		rects[count].height = metrics.ascent + metrics.descent;
		inside = line->x >= test_card_x + TEST_CARD_SIDE && line->x + width <= test_card_x + test_card_width - TEST_CARD_SIDE;
		check(inside, place);
		check(rects[count].y + rects[count].height <= test_card_top + test_card_height, place);
		count++;
	}

	/* The buttons, inside the card. */
	for (index = 0U; index < test_drawn_count; index++) {
		button = &test_drawn[index];
		rects[count].x = button->x;
		rects[count].y = button->y;
		rects[count].width = button->width;
		rects[count].height = TEST_BUTTON_HEIGHT;
		(void)snprintf(place, sizeof(place), "%s: the button \"%s\"", what, button->label);
		inside = button->x >= test_card_x + TEST_CARD_SIDE && button->x + button->width <= test_card_x + test_card_width - TEST_CARD_SIDE;
		check(inside, place);
		check(button->y + TEST_BUTTON_HEIGHT <= test_card_top + test_card_height, place);
		count++;
	}

	/* None over another. */
	(void)snprintf(place, sizeof(place), "%s: nothing overlaps", what);
	check_no_overlap(rects, count, place);
}

/* The two rows in each language, in each state and after a changed chip, at the card's widths. */
static void
case_pin_layout(void)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	static const int widths[] = { TEST_CARD_WIDTH, TEST_NARROW_WIDTH };
	const struct test_form *form;
	char what[160];
	size_t language;
	size_t width;
	size_t index;
	int changed;
	int error;

	/* The fonts Settings shows with. */
	error = kl_text_open(&test_font, TEST_FONT, TEST_FALLBACK);
	check(error == 0, "the fonts open");
	if (error != 0)
		return;
	test_real_width = 1;

	/* Each language, width and state; the last one a chip refused as changed. */
	for (language = 0U; language < sizeof(languages) / sizeof(languages[0]); language++) {
		error = kl_tr_open_directory(TEST_CATALOGS, "settings", languages[language]);
		check(error == 0, "a catalog opens");
		for (width = 0U; width < sizeof(widths) / sizeof(widths[0]); width++) {
			for (index = 0U; index <= sizeof(test_forms) / sizeof(test_forms[0]); index++) {
				open_pin_app();
				test_app.text = &test_font;
				form = &test_forms[0];
				if (index < sizeof(test_forms) / sizeof(test_forms[0]))
					form = &test_forms[index];
				test_pin_state = form->state;
				test_pin_secure = form->secure;
				changed = index == sizeof(test_forms) / sizeof(test_forms[0]);
				if (changed) {
					test_pin_state = KL_ACCOUNT_PIN_SECURE;
					test_refusal = "chip-changed";
					(void)se_keys_soft_press(&test_app, TEST_SECURE_APPLY);
					(void)se_keys_result(&test_app, test_change_request, EPERM);
				}

				/* The card drawn and checked. */
				(void)snprintf(what, sizeof(what), "%s: card %d state %u secure %d changed %d", languages[language], widths[width], test_pin_state, form->secure, changed);
				test_line_count = 0U;
				test_drawn_count = 0U;
				(void)se_keys_soft_draw(&test_app, NULL, 0, 0, widths[width]);
				check(test_drawn_count == 2U, what);
				/* A card narrower than a full page's may cut a long sentence, as the page's other cards do. */
				check_layout(what, widths[width] == TEST_CARD_WIDTH);
			}
		}

		/* The next language. */
		kl_tr_close();
	}

	/* Back to the fake drawing. */
	test_real_width = 0;
	kl_text_close(&test_font);
}
