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
 * state the desktop tells, that its button asks the desktop for the change
 * without any window or secret of Settings' own, and what each answer of
 * the desktop says.  The card's drawing calls are caught at the link
 * (--wrap), so that no font or canvas is needed.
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

/* The lines and the buttons of one drawing of a card that are kept. */
#define TEST_LINES		8U
#define TEST_DRAWN_BUTTONS	4U

/* The card's width the drawing is asked at. */
#define TEST_CARD_WIDTH		600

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

/* What the last drawing of a card showed: its title, its lines and its buttons. */
struct test_button {
	char label[SE_DIALOG_BUTTON_BYTES];
	int enabled;
	int index;
};
static char test_card_title[SE_DIALOG_TITLE_BYTES];
static char test_lines[TEST_LINES][SE_MESSAGE];
static unsigned test_line_count;
static struct test_button test_drawn[TEST_DRAWN_BUTTONS];
static unsigned test_drawn_count;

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
static void check_button(const char *english, int enabled, const char *what);
static void check_message(const char *english, const char *what);
static void case_pin_card(void);
static void case_pin_asked(void);
static void case_pin_answers(void);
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
	case_sign_in_page();
	case_key_refusals();
	kl_tr_close();

	/* Every language's words fit. */
	case_fit();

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
	*secure = 0;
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

/* The card's frame, caught at the link: its title kept; returns the edge its content starts at. */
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
	(void)x;
	(void)width;
	(void)height;
	(void)subtitle;
	(void)snprintf(test_card_title, sizeof(test_card_title), "%s", title);
	return top + 64;
}

/* A line of text, caught at the link and kept. */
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
	(void)text;
	(void)canvas;
	(void)x;
	(void)baseline;
	(void)pixels;
	(void)bold;
	(void)width;
	(void)color;
	if (test_line_count < TEST_LINES) {
		(void)snprintf(test_lines[test_line_count], sizeof(test_lines[0]), "%s", string);
		test_line_count++;
	}

	/* No width is asked of it. */
	return 0;
}

/* A button's width, caught at the link: any width does. */
int __wrap_se_button_width(struct se_app *app, const char *label);

int
__wrap_se_button_width(
	struct se_app *app,
	const char *label)
{
	(void)app;
	(void)label;
	return 100;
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

	(void)app;
	(void)canvas;
	(void)x;
	(void)y;
	(void)primary;
	if (test_drawn_count < TEST_DRAWN_BUTTONS) {
		button = &test_drawn[test_drawn_count];
		(void)snprintf(button->label, sizeof(button->label), "%s", label);
		button->enabled = enabled;
		button->index = index;
		test_drawn_count++;
	}

	/* The width drawn. */
	return 100;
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
	test_capabilities = KL_SYSTEM_HAS_ACCOUNT | KL_SYSTEM_HAS_PIN | KL_SYSTEM_HAS_SIGN_IN;
	test_pin_error = 0;
	test_pin_state = KL_ACCOUNT_PIN_NONE;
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
	for (index = 0U; index < test_line_count; index++) {
		same = strcmp(test_lines[index], shown);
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

/* Checks that the popup says a text, with Done alone to close it; Done and Cancel both close it. */
static void
check_message(
	const char *english,
	const char *what)
{
	int same;

	check(test_app.dialog.open == 1, what);
	if (test_app.dialog.open != 1)
		return;
	same = strcmp(test_app.dialog.title, kl_tr("PIN"));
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

	/* A PIN, a Secure PIN and one whose chip was reset all count as set. */
	open_pin_app();
	test_pin_state = KL_ACCOUNT_PIN_SET;
	draw_pin_card();
	check(drawn_line("A PIN is set. The login and locked screens ask for it first."), "a PIN is said");
	check_button("Change PIN", 1, "a PIN offers Change PIN alone");
	test_pin_state = KL_ACCOUNT_PIN_SECURE;
	draw_pin_card();
	check_button("Change PIN", 1, "a Secure PIN is set");
	test_pin_state = KL_ACCOUNT_PIN_AGAIN;
	draw_pin_card();
	check_button("Change PIN", 1, "a Secure PIN to make again is set");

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
		kl_tr_close();
	}
}
