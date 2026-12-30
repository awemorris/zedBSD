/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Languages page (WS154 p002, ws158-p004):
 *
 *   Input method      which input method the keyboard types through:
 *                     Japanese (the system's own), SKK, or none
 *                     (English); one is
 *                     chosen at a time, and the desktop starts the input
 *                     method again with it at once (ime.method).
 *   Display language  the language of the desktop's words (ui.language,
 *                     WS158): English or Japanese, each named in its own
 *                     language; the desktop and its programs follow at once.
 *   Login screen      for an administrator only: the language of the login
 *                     screen (the system's, which the desktop reads,
 *                     ws188-p002: libkeiland's
 *                     kl_system_machine_login_language), changed through
 *                     the compositor's dialog, in which the administrator
 *                     allows the change, and account-admin's system-language.
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The three choices' switches (hit indices), in ime.method's order plus one. */
#define LANGUAGES_NONE		1
#define LANGUAGES_JAPANESE	2
#define LANGUAGES_SKK		3
#define LANGUAGES_ZH		4

/* The display language's switches, the login screen's and its Apply button. */
#define LANGUAGES_SHOW_EN	5
#define LANGUAGES_SYSTEM_EN	11
#define LANGUAGES_APPLY		17

/* The card's margin, the space between cards, a choice's height and the text sizes. */
#define LANGUAGES_PAD		18
#define LANGUAGES_GAP		16
#define LANGUAGES_ROW		60
#define LANGUAGES_SHORT_ROW	48
#define LANGUAGES_TEXT_TITLE	15U
#define LANGUAGES_TEXT_SMALL	13U

/* The height of a row's switch, whose middle a language's name stands at. */
#define LANGUAGES_SWITCH	24

/* Where the current value starts in the card. */
#define LANGUAGES_FIELD_X	200

/* The languages, by ui.language's number: their codes, and their names in their own language (never translated). */
#define LANGUAGES_COUNT		6

/* One choice: its switch, the method it chooses, its name and what it does. */
struct languages_choice {
	int index;
	int method;
	const char *name;
	const char *line;
};

/* The choices, in the order shown. */
static const struct languages_choice languages_choices[] = {
	{ LANGUAGES_JAPANESE, 1, "Japanese", "{1}'s input method: romaji to kana, converted a phrase at a time." },
	{ LANGUAGES_SKK, 2, "SKK", "Emacs's SKK: an upper-case letter starts a word, Space converts it." },
	{ LANGUAGES_ZH, 3, "Chinese (Pinyin)", "Simple Pinyin input method: type pinyin and choose a character." },
	{ LANGUAGES_NONE, 0, "None (English)", "The keys type as they are; no input method." },
};

static const char *const languages_codes[LANGUAGES_COUNT] = { "en", "ja", "fr", "es", "de", "zh" };
static const char *const languages_names[LANGUAGES_COUNT] = {
	"English",
	"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",
	("Fran\xc3\xa7" "ais"),
	"Espa\xc3\xb1ol",
	"Deutsch",
	"\xe4\xb8\xad\xe6\x96\x87",
};

/* The words of account-admin's refusals, and what the page says for each. */
static const char *const languages_words[] = { "not-administrator", "bad-password", "busy" };

static int languages_draw_system(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int languages_ready(const struct se_app *app);
static void languages_apply(struct se_app *app);
static const char *languages_saying(const char *word);

/*
 * Draws the Languages page's cards from a top edge; returns the edge below
 * them.
 */
int
se_languages_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct kl_text_line line;
	const struct languages_choice *choice;
	char summary[SE_SUMMARY_TEXT];
	int height;
	int y;
	size_t i;

	/* The input method's card: one row a choice, a switch at each. */
	height = se_card_height(0, 1) + (int)(sizeof(languages_choices) / sizeof(languages_choices[0])) * LANGUAGES_ROW + 4;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Input method"), kl_tr("What the keyboard types through. The change applies at once."));
	kl_text_metrics(app->text, LANGUAGES_TEXT_TITLE, &line);
	for (i = 0; i < sizeof(languages_choices) / sizeof(languages_choices[0]); i++) {
		/* The name, what it does (with the system's name in it), and its switch (on for the method chosen). */
		choice = &languages_choices[i];
		(void)se_named(summary, sizeof(summary), kl_tr(choice->line));
		(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_PAD + 2, y + 10 + line.ascent, kl_tr(choice->name), LANGUAGES_TEXT_TITLE, 1, width / 2, SE_COLOR_TEXT);
		(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_PAD + 2, y + 32 + line.ascent, summary, LANGUAGES_TEXT_SMALL, 0, width - 120, SE_COLOR_TEXT_SECONDARY);
		se_toggle_draw(app, canvas, x + width - LANGUAGES_PAD - 44, y + 16, app->look.ime_method == choice->method, app->look.writable, choice->index);
		y += LANGUAGES_ROW;
	}

	/* The display language's card: one row a language, named in its own language, a switch at each. */
	top += height + LANGUAGES_GAP;
	top = se_languages_display_draw(app, canvas, x, top, width, LANGUAGES_SHOW_EN);

	/* The login screen's card, for an administrator. */
	top = languages_draw_system(app, canvas, x, top, width);

	/* The edge below the cards. */
	return top;
}

int
se_languages_display_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	int base_index)
{
	struct kl_text_line line;
	int height;
	int y;
	int i;

	/* The card, which has its title whether or not the words under it have room. */
	height = se_card_height(0, 1) + LANGUAGES_COUNT * LANGUAGES_SHORT_ROW + 4;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Display language"), width > 360 ? kl_tr("The language of the desktop's words. The change applies at once.") : NULL);
	kl_text_metrics(app->text, LANGUAGES_TEXT_TITLE, &line);
	for (i = 0; i < LANGUAGES_COUNT; i++) {
		(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_PAD + 2, y + 10 + (LANGUAGES_SWITCH - line.height) / 2 + line.ascent, languages_names[i], LANGUAGES_TEXT_TITLE, 1, width / 2, SE_COLOR_TEXT);
		se_toggle_draw(app, canvas, x + width - LANGUAGES_PAD - 44, y + 10, app->look.ui_language == i, app->look.writable, base_index + i);
		y += LANGUAGES_SHORT_ROW;
	}

	return top + height;
}

/*
 * Draws the login screen's card from the edge below the cards above, when
 * the user is an administrator of a desktop that administers the accounts;
 * returns the edge below it (the same edge without it).
 */
static int
languages_draw_system(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_languages *languages;
	struct kl_text_line line;
	const char *now;
	kl_color ink;
	int administer;
	int enabled;
	int height;
	int ready;
	int right;
	int apply;
	int y;
	int i;

	/* Whether the user is an administrator (the users asked of the desktop, as the Users page asks them). */
	se_users_load(app);
	administer = se_users_admin_available(app);
	if (!administer)
		return top;

	/* The system's language, asked of the desktop until it is known (and again after a change). */
	languages = &app->languages;
	se_machine_want(app, KL_MACHINE_LOGIN_LANGUAGE);

	/* The card: the language now, one row a language, Apply and the answer. */
	top += LANGUAGES_GAP;
	height = se_card_height(0, 1) + 30 + LANGUAGES_COUNT * LANGUAGES_SHORT_ROW + 60;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Login screen"), kl_tr("The language of the login screen, for everyone on this computer."));
	now = kl_tr("Not set (English)");
	if (languages->system >= 0 && languages->system < LANGUAGES_COUNT)
		now = languages_names[languages->system];
	(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_PAD + 2, y + 18, kl_tr("Now"), LANGUAGES_TEXT_SMALL, 0, LANGUAGES_FIELD_X - 30, SE_COLOR_TEXT_SECONDARY);
	(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_FIELD_X, y + 18, now, LANGUAGES_TEXT_SMALL, 0, width - LANGUAGES_FIELD_X - 20, SE_COLOR_TEXT);
	y += 30;

	/* The languages to choose, each named in its own language. */
	kl_text_metrics(app->text, LANGUAGES_TEXT_TITLE, &line);
	for (i = 0; i < LANGUAGES_COUNT; i++) {
		/* The name, and its switch (on for the one chosen). */
		(void)kl_text_draw_fit(app->text, canvas, x + LANGUAGES_PAD + 2, y + 10 + (LANGUAGES_SWITCH - line.height) / 2 + line.ascent, languages_names[i], LANGUAGES_TEXT_TITLE, 1, width / 2, SE_COLOR_TEXT);
		se_toggle_draw(app, canvas, x + width - LANGUAGES_PAD - 44, y + 10, languages->chosen == i, 1, LANGUAGES_SYSTEM_EN + i);
		y += LANGUAGES_SHORT_ROW;
	}

	/* Apply at the right, when a change is chosen. */
	right = x + width - 20;
	apply = se_button_width(app, kl_tr("Apply"));
	ready = languages_ready(app);
	enabled = ready;
	(void)se_button_draw(app, canvas, right - apply, y + 4, kl_tr("Apply"), 1, enabled, LANGUAGES_APPLY);

	/* The last answer: green when it was made, red when it was not. */
	ink = SE_COLOR_GOOD;
	if (languages->message_bad)
		ink = SE_COLOR_BAD;
	if (languages->message[0] != '\0')
		(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 22, languages->message, LANGUAGES_TEXT_SMALL, 0, right - apply - x - 40, ink);

	/* The edge below the card. */
	return top + height;
}

/*
 * Carries out a click on the page: an input method's switch (that method
 * is chosen; a click on the one chosen changes nothing), a display
 * language's, or the login screen's switches, field and Apply.
 */
void
se_languages_press(
	struct se_app *app,
	int index)
{
	const struct languages_choice *choice;
	struct se_languages *languages;
	int language;
	int ready;
	size_t i;

	/* The display language's switches: that language at once (a click on the one shown changes nothing). */
	languages = &app->languages;
	if (index >= LANGUAGES_SHOW_EN && index < LANGUAGES_SHOW_EN + LANGUAGES_COUNT) {
		language = index - LANGUAGES_SHOW_EN;
		if (!app->look.writable || app->look.ui_language == language)
			return;
		app->look.ui_language = language;
		se_look_set_number(app, "ui.language", language, 0);
		se_log("LANGUAGES ui language=%s", languages_codes[language]);
		app->dirty = 1;
		return;
	}

	/* The login screen's switches choose the language to set. */
	if (index >= LANGUAGES_SYSTEM_EN && index < LANGUAGES_SYSTEM_EN + LANGUAGES_COUNT) {
		languages->chosen = index - LANGUAGES_SYSTEM_EN;
		languages->message[0] = '\0';
		app->dirty = 1;
		return;
	}

	/* Apply, when a change is chosen. */
	if (index == LANGUAGES_APPLY) {
		ready = languages_ready(app);
		if (ready)
			languages_apply(app);
		app->dirty = 1;
		return;
	}

	/* The choice of the switch. */
	choice = NULL;
	for (i = 0; i < sizeof(languages_choices) / sizeof(languages_choices[0]); i++) {
		/* The switch clicked. */
		if (languages_choices[i].index == index)
			choice = &languages_choices[i];
	}

	/* Not a choice, a settings file that cannot be written, or the method chosen already. */
	if (choice == NULL || !app->look.writable || app->look.ime_method == choice->method)
		return;

	/* Chosen, and told to the desktop through the settings. */
	app->look.ime_method = choice->method;
	se_look_set_number(app, "ime.method", choice->method, 1);
	se_log("LANGUAGES ime method=%d", choice->method);

	/* The page shows it. */
	app->dirty = 1;
}

/*
 * Takes the answer of the login screen's change when it is the page's: the
 * system's language read again, or the refusal in words.  Returns 1 when
 * the request was the page's.
 */
int
se_languages_result(
	struct se_app *app,
	uint32_t request,
	int error)
{
	struct se_languages *languages;
	char word[KL_ACCOUNT_REASON_SIZE];
	const char *saying;
	int refused;

	/* Only the change the page asked. */
	languages = &app->languages;
	if (!languages->asked || request != languages->request)
		return 0;
	languages->asked = 0;
	app->dirty = 1;

	/*
	 * Made: the language is read again by the desktop, and the change's
	 * log line waits for that reading (se_languages_reloaded), so that it
	 * carries the language set (ws188-p002).
	 */
	if (error == 0) {
		(void)snprintf(languages->message, sizeof(languages->message), "%s", kl_tr("Changed. The login screen uses it from the next time it shows."));
		languages->message_bad = 0;
		languages->reload_for = request;
		languages->reload_request = se_machine_ask_now(app, KL_MACHINE_USERS | KL_MACHINE_LOGIN_LANGUAGE);
		if (languages->reload_request == 0U)
			se_languages_reloaded(app, ENOTSUP);
		return 1;
	}

	/* A refusal in words, or a failure (without any password in the log). */
	word[0] = '\0';
	refused = kl_system_account_refusal(app->system, request, word, sizeof(word));
	saying = kl_tr("The change could not be made.");
	if (refused)
		saying = languages_saying(word);
	(void)snprintf(languages->message, sizeof(languages->message), "%s", saying);
	languages->message_bad = 1;
	se_log("LANGUAGES system result request=%u errno=%d reason=%s", request, error, word);

	/* Succeeded: the answer was the page's. */
	return 1;
}

/*
 * Copies the login screen's language of the desktop's last answer ("en",
 * "ja", or not set).  The language to set starts as the system's (English
 * when it is not set) the first time it is known, and follows it when it
 * changes, but not while the administrator's choice is the only change.
 */
void
se_languages_copy(
	struct se_app *app)
{
	struct se_languages *languages;
	char text[8];
	const char *code;
	int previous;
	int error;
	int same;
	int i;

	/* The language's code; one never answered stays as it was. */
	languages = &app->languages;
	error = kl_system_machine_login_language(app->system, text, sizeof(text));
	if (error != 0)
		return;

	/* A language this page knows, else not set. */
	previous = languages->system;
	languages->system = -1;
	for (i = 0; i < LANGUAGES_COUNT; i++) {
		same = strcmp(text, languages_codes[i]);
		if (same == 0)
			languages->system = i;
	}

	/* The one to set: the system's, when first known or when the system's changed. */
	if (!languages->system_read || previous != languages->system) {
		languages->chosen = 0;
		if (languages->system >= 0)
			languages->chosen = languages->system;
	}
	languages->system_read = 1;

	/* The log line the tests read. */
	code = "none";
	if (languages->system >= 0)
		code = languages_codes[languages->system];
	se_log("LANGUAGES system language=%s", code);
}

/*
 * Reports a change of the login screen's language once the desktop read it
 * again (the reading's error; the change itself was made).
 */
void
se_languages_reloaded(
	struct se_app *app,
	int error)
{
	struct se_languages *languages;

	/* The change's line with the language read after it (-1 when it could not be read). */
	languages = &app->languages;
	se_log("LANGUAGES system result request=%u errno=0 system=%d reread=%d", languages->reload_for, languages->system, error);
	languages->reload_request = 0U;
	languages->reload_for = 0U;
	app->dirty = 1;
}

/* Tells whether the login screen's change can be asked: another language chosen, no change under way. */
static int
languages_ready(
	const struct se_app *app)
{
	const struct se_languages *languages;
	int system;

	/* A language other than the system's (not set is English). */
	languages = &app->languages;
	system = languages->system;
	if (system < 0)
		system = 0;
	if (languages->chosen == system && languages->system >= 0)
		return 0;

	/* No change under way. */
	if (languages->proc != NULL || languages->asked)
		return 0;

	/* Ready. */
	return 1;
}

/*
 * Asks the desktop to set the system's language through the system-language
 * admin action (showing the privilege escalation dialog).
 */
static void
languages_apply(
	struct se_app *app)
{
	struct se_languages *languages;
	struct kl_admin_options opts;
	char operation[64];
	size_t len;
	size_t written;
	int error;

	languages = &app->languages;
	if (languages->proc != NULL || app->kl_app == NULL || app->system == NULL)
		return;

	memset(&opts, 0, sizeof(opts));
	opts.action = "system-language";
	opts.streams = KL_PROCESS_INPUT | KL_PROCESS_OUTPUT | KL_PROCESS_ERROR;
	opts.window = app->kl_window;

	error = kl_process_start_admin(app->kl_app, app->system, &opts, &languages->proc);
	if (error != 0) {
		(void)snprintf(languages->message, sizeof(languages->message), "%s", kl_tr("The change could not be asked."));
		languages->message_bad = 1;
		se_log("LANGUAGES system errno=%d", error);
		return;
	}

	languages->answer[0] = '\0';
	len = (size_t)snprintf(operation, sizeof(operation), "system-language\n%s\n", languages_codes[languages->chosen]);
	written = 0;
	(void)kl_process_write(languages->proc, operation, len, &written);
	kl_process_close_input(languages->proc);

	(void)snprintf(languages->message, sizeof(languages->message), "%s", kl_tr("Changing..."));
	languages->message_bad = 0;
	se_log("LANGUAGES system action=system-language language=%s", languages_codes[languages->chosen]);
}

void
se_languages_process_event(
	struct se_app *app,
	struct kl_process *process,
	unsigned ready)
{
	struct se_languages *languages = &app->languages;
	char line[128];
	unsigned exit_kind;
	int exit_code = 0;

	if (languages->proc == NULL || process != languages->proc)
		return;

	if ((ready & KL_PROCESS_READY_OUTPUT) != 0U) {
		while (kl_process_read_line(process, KL_PROCESS_OUTPUT, line, sizeof(line)) != 0) {
			if (line[0] != '\0')
				(void)snprintf(languages->answer, sizeof(languages->answer), "%s", line);
		}
	}

	if ((ready & KL_PROCESS_READY_ERROR) != 0U) {
		while (kl_process_read_line(process, KL_PROCESS_ERROR, line, sizeof(line)) != 0) {
		}
	}

	if ((ready & KL_PROCESS_READY_EXIT) != 0U) {
		exit_kind = kl_process_exit(process, &exit_code);
		if (exit_kind == KL_PROCESS_EXITED && exit_code == 0 && strcmp(languages->answer, "ok") == 0) {
			(void)snprintf(languages->message, sizeof(languages->message), "%s", kl_tr("The login screen's language was changed."));
			languages->message_bad = 0;
			languages->system_read = 0;
			se_machine_want(app, KL_MACHINE_LOGIN_LANGUAGE);
		} else {
			(void)snprintf(languages->message, sizeof(languages->message), "%s", languages_saying(languages->answer));
			languages->message_bad = 1;
		}
		kl_process_close(languages->proc);
		languages->proc = NULL;
		app->dirty = 1;
	}
}

void
se_languages_close(
	struct se_app *app)
{
	struct se_languages *languages = &app->languages;

	if (languages->proc != NULL) {
		kl_process_close(languages->proc);
		languages->proc = NULL;
	}
}

/* Gives what the page says for one of account-admin's refusal words. */
static const char *
languages_saying(
	const char *word)
{
	int same;

	/* Each word the page knows. */
	same = strcmp(word, languages_words[0]);
	if (same == 0)
		return kl_tr("Only an administrator can change the login screen's language.");
	same = strcmp(word, languages_words[1]);
	if (same == 0)
		return kl_tr("Your password is wrong.");
	same = strcmp(word, languages_words[2]);
	if (same == 0)
		return kl_tr("Another change is under way. Try again in a moment.");

	/* Any other. */
	return kl_tr("The change could not be made.");
}
