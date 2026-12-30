/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test that the Users page's popups and administration are shown in
 * the user's language: the password's and the PIN's dialogs open with
 * Japanese words, a security key's refusals are said in Japanese, and every
 * translation of the administration and of the dialogs fits the fixed
 * buffer it is copied into.
 *
 * Run by tests/settings-users-words-host-test.sh from the top of the tree.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Control indices from page-users-password.c and page-users-pin.c. */
#define TEST_PASSWORD_CHANGE	400
#define TEST_PIN_APPLY		210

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
static const char *test_refusal;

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
	"Change your password", "Sign-in methods", "Password", "Remove the PIN",
	"Software Security Key"
};

static void check(int passed, const char *what);
static void check_fit(const char *language, const char *const *words, size_t count, size_t size);
static void case_password_dialog(void);
static void case_pin_dialog(void);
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
	case_pin_dialog();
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

/* The fake desktop: it administers the account and offers the PIN. */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;
	return KL_SYSTEM_HAS_ACCOUNT | KL_SYSTEM_HAS_PIN;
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

/* Opens the PIN's popup at the password, then its digits' step: the labels are Japanese. */
static void
case_pin_dialog(void)
{
	int used;
	int same;

	/* A desktop that offers the PIN, none set. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.system = (struct kl_system *)&test_system;

	/* Set Up PIN pressed. */
	used = se_keys_soft_press(&test_app, TEST_PIN_APPLY);
	check(used == 1, "Set Up PIN is the PIN card's");
	check(test_app.dialog.open == 1, "the PIN popup opens");
	same = strcmp(test_app.dialog.labels[0], "Password");
	check(same != 0, "the PIN popup's password label is translated");

	/* The digits' step. */
	se_keys_soft_act(&test_app, SE_DIALOG_PRIMARY);
	same = strcmp(test_app.dialog.labels[0], "New PIN");
	check(same != 0, "the new PIN's label is translated");
	same = strcmp(test_app.dialog.labels[0], kl_tr("New PIN"));
	check(same == 0, "the new PIN's label is the catalog's");
	se_keys_end(&test_app);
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
		kl_tr_close();
	}
}
