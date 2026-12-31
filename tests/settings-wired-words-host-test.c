/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the messages of the wired interface's editor (wired.c): each
 * one, brought about by the fields that cause it, reads in every language the
 * desktop has a catalog of, and is not cut.  English is the text itself.
 */

#include "settings.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* What the editor asked of the network answers. */
static int test_answer;

/* The checks that failed. */
static int test_failures;

/* The languages; English is the first. */
static const char *const test_languages[] = { "en", "ja", "de", "es", "fr", "zh" };

/* The fields of a case, in the order of the editor's, and the part of the English message it gives. */
static const struct {
	const char *fields[SE_WIRED_FIELDS];
	const char *english;
} test_cases[] = {
	{ { "1.2.3", "255.255.255.0", "", "", "" }, "Type an IPv4 address such as 192.168.1.20." },
	{ { "192.168.7.5", "255.0.255.0", "", "", "" }, "Type a subnet mask such as 255.255.255.0." },
	{ { "192.168.7.255", "255.255.255.0", "", "", "" }, "The address is the subnet's own or its broadcast; choose another." },
	{ { "192.168.7.5", "255.255.255.0", "192.168.8.1", "", "" }, "The router must be another address of the same subnet." },
	{ { "192.168.7.5", "255.255.255.0", "", "0.0.0.0", "" }, "The first DNS server is not an IPv4 address that can be reached." },
	{ { "192.168.7.5", "255.255.255.0", "", "192.168.7.1", "9" }, "The second DNS server is not an IPv4 address that can be reached." },
	{ { "192.168.7.5", "255.255.255.0", "", "", "192.168.7.1" }, "Type the first DNS server before the second." },
	{ { "192.168.7.5", "255.255.255.0", "", "", "" }, "Applying the settings of eth0..." }
};

static void test_message(const char *language, const char *message, const char *english);

/* The program's log, not looked at. */
void
se_log(
	const char *format,
	...)
{
	(void)format;
}

/* Asks nothing of a network. */
int
se_network_configure_wired(
	struct se_app *app,
	const struct kl_network_wired_config *config)
{
	(void)app;
	(void)config;
	return test_answer;
}

/* The keyboard is not used. */
uint32_t
kl_key_character(
	uint32_t key,
	unsigned modifiers)
{
	(void)key;
	(void)modifiers;
	return 0U;
}

void
se_field_clear(
	struct kl_field *field)
{
	memset(field, 0, sizeof(*field));
}

int
se_field_key(
	struct kl_field *field,
	const struct se_event *event)
{
	(void)field;
	(void)event;
	return 0;
}

int
main(
	void)
{
	static struct se_app app;
	size_t language;
	size_t index;
	int field;
	int error;

	for (language = 0; language < sizeof(test_languages) / sizeof(test_languages[0]); language++) {
		error = kl_tr_open_directory("userland/desktop/locale", "settings", test_languages[language]);
		if (error != 0) {
			printf("no catalog of %s\n", test_languages[language]);
			return 1;
		}

		/* What each case's fields say when they are applied. */
		for (index = 0; index < sizeof(test_cases) / sizeof(test_cases[0]); index++) {
			memset(&app.wired, 0, sizeof(app.wired));
			(void)snprintf(app.wired.interface, sizeof(app.wired.interface), "eth0");
			app.wired.mode = KL_WIRED_STATIC;
			for (field = 0; field < SE_WIRED_FIELDS; field++) {
				(void)snprintf(app.wired.fields[field].text, sizeof(app.wired.fields[field].text), "%s", test_cases[index].fields[field]);
				app.wired.fields[field].length = strlen(test_cases[index].fields[field]);
			}

			se_wired_apply(&app);
			test_message(test_languages[language], app.wired.message, test_cases[index].english);
		}

		/* The good answer of the last case, which was asked. */
		se_wired_outcome(&app, 0);
		test_message(test_languages[language], app.wired.message, "The settings of eth0 are applied and kept.");
	}

	kl_tr_close();
	printf("settings-wired-words-host-test: %s\n", test_failures == 0 ? "PASS" : "FAIL");
	return test_failures != 0;
}

/* Checks one message: the text itself in English, else another one, whole. */
static void
test_message(
	const char *language,
	const char *message,
	const char *english)
{
	int same;
	int wanted;

	same = strcmp(message, english) == 0;
	wanted = strcmp(language, "en") == 0;
	if (same == wanted && message[0] != '\0' && strlen(message) < SE_MESSAGE - 1U)
		return;

	printf("FAIL %s: \"%s\" for \"%s\"\n", language, message, english);
	test_failures++;
}
