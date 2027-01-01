/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the automatic sign-in on the Users page's administration:
 * the state row of the card (Off, or the name of the user signed in when
 * the computer starts), the button for the chosen user, the operation the
 * desktop is asked for with the administrator's password, and what the
 * card says of the answers.
 *
 * The card's drawing calls are caught at the link (--wrap) and the desktop
 * is a fake one.
 *
 * Run by tests/settings-users-automatic-host-test.sh from the top of the
 * tree.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Control indices from page-users-admin.c: the list's rows, the buttons of the changes, and the form's button. */
#define TEST_ROW_SELF		100
#define TEST_ROW_KEI		101
#define TEST_START_RESET	22
#define TEST_START_WHEEL	24
#define TEST_START_AUTOMATIC	26
#define TEST_APPLY		41
#define TEST_CANCEL		42

/* The canvas the card is drawn on, and the card's width. */
#define TEST_CANVAS_WIDTH	640
#define TEST_CANVAS_HEIGHT	900
#define TEST_CARD_WIDTH		600

/* The edge the content of a titled card starts at (libkeiland's), and a row's height. */
#define TEST_CARD_CONTENT	46
#define TEST_ROW_HEIGHT		40

/* What one drawing of the card keeps: its buttons and its lines of text. */
#define TEST_BUTTONS		12U
#define TEST_LINES		24U
#define TEST_LINE_BYTES		256U

/* The catalogs' directory, from the top of the tree. */
#define TEST_CATALOGS		"userland/desktop/locale"

/* The note under the state row, and the refusal's sentence of an account that cannot log in. */
#define TEST_NOTE		"On: whoever turns this computer on is signed in to this account."
#define TEST_LOCKED		"This account is locked, expired or not set up to sign in."

/* Application state, font handle, fake desktop system, the canvas, and check counters. */
static struct se_app test_app;
static struct kl_text test_text;
static char test_system;
static uint32_t test_pixels[TEST_CANVAS_WIDTH * TEST_CANVAS_HEIGHT];
static struct kl_canvas test_canvas;
static unsigned test_checks;
static unsigned test_failures;

/* The accounts the fake desktop tells, and how many. */
static struct kl_machine_user test_accounts[2];
static size_t test_account_count;

/* What the fake desktop was asked to administer, and the word it gives for a refusal. */
static unsigned test_asked;
static char test_password[64];
static char test_operation[KL_ACCOUNT_OPERATION_MAX + 1U];
static uint32_t test_request;
static const char *test_refusal = "";

/* What the last drawing of the card showed: its height, the state row, its buttons and its lines. */
static int test_card_height;
static char test_row_label[TEST_LINE_BYTES];
static char test_row_value[TEST_LINE_BYTES];
static char test_buttons[TEST_BUTTONS][SE_DIALOG_BUTTON_BYTES];
static unsigned test_button_count;
static char test_lines[TEST_LINES][TEST_LINE_BYTES];
static unsigned test_line_count;

static void check(int passed, const char *what);
static void accounts_set(unsigned kei_flags);
static void open_app(unsigned kei_flags);
static void draw_card(void);
static int button_shown(const char *label);
static unsigned note_count(void);
static void case_state_row(void);
static void case_buttons(void);
static void case_turn_on(void);
static void case_turn_off(void);
static void case_gone_and_refused(void);
static void case_locked_account(void);
static void case_languages(void);

/*
 * Runs all the automatic sign-in checks.
 */
int
main(void)
{
	int opened;
	int error;

	/* Opens Settings' shared widget input without a display server. */
	memset(&test_text, 0, sizeof(test_text));
	opened = se_fields_open(&test_text);
	check(opened == 0, "settings fields input opens");
	if (opened != 0)
		return 1;

	/* A canvas the fields of the form are drawn on. */
	error = kl_canvas_init(&test_canvas, test_pixels, TEST_CANVAS_WIDTH, TEST_CANVAS_WIDTH, TEST_CANVAS_HEIGHT);
	check(error == 0, "the canvas opens");
	if (error != 0)
		return 1;

	/* The card, in English, then the words in each language. */
	case_state_row();
	case_buttons();
	case_turn_on();
	case_turn_off();
	case_gone_and_refused();
	case_locked_account();
	case_languages();

	/* Releases the canvas and the shared widget input. */
	kl_canvas_release(&test_canvas);
	se_fields_close();

	/* Reports the summary and exit status. */
	fprintf(stderr, "settings-users-automatic-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* The fake desktop: it administers the accounts. */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;
	return KL_SYSTEM_HAS_ADMINISTER;
}

/* The fake desktop: it tells the accounts the case chose. */
size_t
kl_system_machine_users(
	const struct kl_system *system,
	struct kl_machine_user *list,
	size_t capacity)
{
	size_t count;

	(void)system;
	count = test_account_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, test_accounts, count * sizeof(test_accounts[0]));
	return count;
}

/* The fake desktop: it keeps the password and the operation asked, and gives a request number. */
int
kl_system_account_administer(
	struct kl_system *system,
	const char *password,
	const char *operation,
	uint32_t *request)
{
	(void)system;
	test_asked++;
	(void)snprintf(test_password, sizeof(test_password), "%s", password);
	(void)snprintf(test_operation, sizeof(test_operation), "%s", operation);
	*request = ++test_request;
	return 0;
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

/* The card's frame, caught at the link: its height kept; returns the edge its content starts at. */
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
	(void)title;
	(void)subtitle;
	test_card_height = height;
	return top + TEST_CARD_CONTENT;
}

/* The state row, caught at the link and kept; returns the edge below it. */
int __wrap_se_row_value(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *label, const char *value, int last);

int
__wrap_se_row_value(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *label,
	const char *value,
	int last)
{
	(void)app;
	(void)canvas;
	(void)x;
	(void)width;
	(void)last;
	(void)snprintf(test_row_label, sizeof(test_row_label), "%s", label);
	(void)snprintf(test_row_value, sizeof(test_row_value), "%s", value);
	return top + TEST_ROW_HEIGHT;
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
	(void)app;
	(void)canvas;
	(void)x;
	(void)y;
	(void)primary;
	(void)enabled;
	(void)index;
	if (test_button_count < TEST_BUTTONS) {
		(void)snprintf(test_buttons[test_button_count], sizeof(test_buttons[0]), "%s", label);
		test_button_count++;
	}

	/* Any width. */
	return 100;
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

/* Fills the fake desktop's accounts: awe, an administrator and the user of Settings, and kei with the flags given. */
static void
accounts_set(
	unsigned kei_flags)
{
	memset(test_accounts, 0, sizeof(test_accounts));
	(void)snprintf(test_accounts[0].name, sizeof(test_accounts[0].name), "awe");
	test_accounts[0].flags = KL_MACHINE_USER_PERSON | KL_MACHINE_USER_ADMIN | KL_MACHINE_USER_SELF;
	(void)snprintf(test_accounts[1].name, sizeof(test_accounts[1].name), "kei");
	test_accounts[1].flags = KL_MACHINE_USER_PERSON | kei_flags;
	test_account_count = 2U;
}

/* An application on a desktop that administers, its list read. */
static void
open_app(
	unsigned kei_flags)
{
	memset(&test_app, 0, sizeof(test_app));
	test_app.system = (struct kl_system *)&test_system;
	test_app.text = &test_text;
	accounts_set(kei_flags);
	se_users_copy(&test_app);
	se_users_admin_wipe(&test_app.users);
	test_asked = 0U;
	test_password[0] = '\0';
	test_operation[0] = '\0';
	test_refusal = "";
}

/* Draws the card, keeping what it shows. */
static void
draw_card(void)
{
	test_button_count = 0U;
	test_line_count = 0U;
	test_row_label[0] = '\0';
	test_row_value[0] = '\0';
	test_card_height = 0;
	(void)se_users_admin_draw(&test_app, &test_canvas, 0, 0, TEST_CARD_WIDTH);
}

/* Tells whether the last drawing had a button of a label. */
static int
button_shown(
	const char *label)
{
	unsigned index;
	int same;

	/* Each button kept. */
	for (index = 0U; index < test_button_count; index++) {
		same = strcmp(test_buttons[index], label);
		if (same == 0)
			return 1;
	}

	/* None of that label. */
	return 0;
}

/* Counts the lines of the last drawing that are the note under the state row. */
static unsigned
note_count(void)
{
	unsigned index;
	unsigned count;
	int same;

	/* Each line kept. */
	count = 0U;
	for (index = 0U; index < test_line_count; index++) {
		same = strcmp(test_lines[index], TEST_NOTE);
		if (same == 0)
			count++;
	}

	/* How many. */
	return count;
}

/* The state row: Off when no user is marked, the name of the marked one. */
static void
case_state_row(void)
{
	int same;

	/* Nobody marked. */
	open_app(0U);
	draw_card();
	same = strcmp(test_row_label, "Sign in automatically");
	check(same == 0, "the state row is Sign in automatically");
	same = strcmp(test_row_value, "Off");
	check(same == 0, "nobody marked shows Off");
	check(note_count() == 1U, "the note is drawn once without a form");

	/* kei marked. */
	open_app(KL_MACHINE_USER_AUTOMATIC);
	check(test_app.users.rows[1].automatic == 1, "the row keeps the mark");
	check(test_app.users.rows[0].automatic == 0, "the other row has no mark");
	draw_card();
	same = strcmp(test_row_value, "kei");
	check(same == 0, "the marked user's name is shown");
}

/* The buttons of the chosen user: one more for oneself, one of six for another. */
static void
case_buttons(void)
{
	/* Oneself. */
	open_app(0U);
	(void)se_users_admin_press(&test_app, TEST_ROW_SELF);
	draw_card();
	check(test_button_count == 2U, "oneself has two buttons");
	check(button_shown("Add User..."), "oneself keeps Add User...");
	check(button_shown("Sign In Automatically"), "oneself may be signed in automatically");

	/* Another user. */
	(void)se_users_admin_press(&test_app, TEST_ROW_KEI);
	draw_card();
	check(test_button_count == 6U, "another user has six buttons");
	check(button_shown("Sign In Automatically"), "another user may be signed in automatically");

	/* The marked user. */
	open_app(KL_MACHINE_USER_AUTOMATIC);
	(void)se_users_admin_press(&test_app, TEST_ROW_KEI);
	draw_card();
	check(button_shown("Stop Automatic Sign-in"), "the marked user's button stops it");
	check(!button_shown("Sign In Automatically"), "the marked user has no button to start it");

	/* Oneself still cannot reset one's own password. */
	(void)se_users_admin_press(&test_app, TEST_ROW_SELF);
	(void)se_users_admin_press(&test_app, TEST_START_RESET);
	check(test_app.users.admin_mode == SE_ADMIN_NONE, "a reset of oneself does not start");
}

/* Turning it on for oneself: the form, the password, and the operation asked. */
static void
case_turn_on(void)
{
	int form_height;
	int same;

	/* The height of a form of one field, of another change. */
	open_app(0U);
	(void)se_users_admin_press(&test_app, TEST_ROW_KEI);
	(void)se_users_admin_press(&test_app, TEST_START_WHEEL);
	draw_card();
	form_height = test_card_height;

	/* The form of the automatic sign-in of kei is as tall, and the note is drawn once. */
	(void)se_users_admin_press(&test_app, TEST_CANCEL);
	(void)se_users_admin_press(&test_app, TEST_START_AUTOMATIC);
	check(test_app.users.admin_mode == SE_ADMIN_AUTOMATIC, "the automatic change starts for another user");
	draw_card();
	check(test_card_height == form_height, "the form is as tall as another change's");
	check(note_count() == 1U, "the note is drawn once with a form");

	/* Oneself: an empty password asks nothing. */
	(void)se_users_admin_press(&test_app, TEST_ROW_SELF);
	(void)se_users_admin_press(&test_app, TEST_START_AUTOMATIC);
	check(test_app.users.admin_mode == SE_ADMIN_AUTOMATIC, "the automatic change starts for oneself");
	draw_card();
	check(test_card_height == form_height, "oneself has a form as tall as another change's");
	(void)se_users_admin_press(&test_app, TEST_APPLY);
	check(test_asked == 0U, "an empty password asks nothing");

	/* With the password it asks, and the field is wiped. */
	(void)kl_field_set(&test_app.users.admin_fields[SE_ADMIN_YOURS], "secret12");
	(void)se_users_admin_press(&test_app, TEST_APPLY);
	check(test_asked == 1U, "the change is asked");
	same = strcmp(test_password, "secret12");
	check(same == 0, "with the administrator's password");
	same = strcmp(test_operation, "automatic-login\nawe\non\n");
	check(same == 0, "the operation turns it on");
	check(test_app.users.admin_fields[SE_ADMIN_YOURS].length == 0, "the password is wiped");
}

/* Turning it off for the marked user. */
static void
case_turn_off(void)
{
	int same;

	/* kei is marked. */
	open_app(KL_MACHINE_USER_AUTOMATIC);
	(void)se_users_admin_press(&test_app, TEST_ROW_KEI);
	(void)se_users_admin_press(&test_app, TEST_START_AUTOMATIC);
	(void)kl_field_set(&test_app.users.admin_fields[SE_ADMIN_YOURS], "secret12");
	(void)se_users_admin_press(&test_app, TEST_APPLY);
	same = strcmp(test_operation, "automatic-login\nkei\noff\n");
	check(same == 0, "the operation turns it off");
}

/* The marked user gone from the list, and a wrong password. */
static void
case_gone_and_refused(void)
{
	int same;

	/* kei marked, then gone. */
	open_app(KL_MACHINE_USER_AUTOMATIC);
	test_account_count = 1U;
	se_users_copy(&test_app);
	draw_card();
	same = strcmp(test_row_value, "Off");
	check(same == 0, "a marked user that is gone leaves Off");

	/* A wrong password leaves the state as it was. */
	open_app(KL_MACHINE_USER_AUTOMATIC);
	(void)se_users_admin_press(&test_app, TEST_ROW_SELF);
	(void)se_users_admin_press(&test_app, TEST_START_AUTOMATIC);
	(void)kl_field_set(&test_app.users.admin_fields[SE_ADMIN_YOURS], "wrong");
	(void)se_users_admin_press(&test_app, TEST_APPLY);
	test_refusal = "bad-password";
	(void)se_users_admin_result(&test_app, test_request, EPERM);
	draw_card();
	same = strcmp(test_row_value, "kei");
	check(same == 0, "a refused change keeps the state");
	same = strcmp(test_app.users.admin_message, "Your password is wrong.");
	check(same == 0, "the wrong password is said");
}

/* The desktop's refusal of an account that cannot log in. */
static void
case_locked_account(void)
{
	int same;

	/* Asked for kei, refused. */
	open_app(0U);
	(void)se_users_admin_press(&test_app, TEST_ROW_KEI);
	(void)se_users_admin_press(&test_app, TEST_START_AUTOMATIC);
	(void)kl_field_set(&test_app.users.admin_fields[SE_ADMIN_YOURS], "secret12");
	(void)se_users_admin_press(&test_app, TEST_APPLY);
	test_refusal = "cannot-log-in";
	(void)se_users_admin_result(&test_app, test_request, EINVAL);
	same = strcmp(test_app.users.admin_message, TEST_LOCKED);
	check(same == 0, "the account that cannot log in is said");
	check(test_app.users.admin_bad == 1, "in red");
}

/* Each language has its words for the refusal, with room in the message. */
static void
case_languages(void)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	const char *shown;
	size_t index;
	size_t length;
	int opened;
	int same;
	char what[128];

	/* Each language's catalog. */
	for (index = 0; index < sizeof(languages) / sizeof(languages[0]); index++) {
		opened = kl_tr_open_directory(TEST_CATALOGS, "settings", languages[index]);
		(void)snprintf(what, sizeof(what), "%s: the catalog opens", languages[index]);
		check(opened == 0, what);
		shown = kl_tr(TEST_LOCKED);
		same = strcmp(shown, TEST_LOCKED);
		(void)snprintf(what, sizeof(what), "%s: the refusal is translated", languages[index]);
		check(same != 0, what);
		length = strlen(shown);
		(void)snprintf(what, sizeof(what), "%s: the refusal takes %zu bytes of %u", languages[index], length, SE_MESSAGE);
		check(length < SE_MESSAGE, what);
		kl_tr_close();
	}
}
