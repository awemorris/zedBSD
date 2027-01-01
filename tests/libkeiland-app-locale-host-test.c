/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of an application's language on a desktop that does not
 * tell one (userland/desktop/libkeiland/ui/app.c): the language of the
 * environment's locale, English for a locale the desktop has no language
 * of; and the desktop's own language wins where it tells one.
 *
 *   sh tests/libkeiland-app-locale-host-test.sh
 */

#include "userland/desktop/libkeiland/ui/app.c"

/* The checks done and failed, and the desktop's settings: none, or a place of the language. */
static unsigned test_checks;
static unsigned test_failures;
static int test_setting = -1;

static void test_language(const char *all, const char *messages, const char *lang, const char *expected);
static void test_environment(const char *name, const char *value);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	/* A desktop without settings: the locale's language. */
	test_language(NULL, NULL, "ja_JP.UTF-8", "ja");
	test_language(NULL, NULL, "de", "de");
	test_language(NULL, NULL, "fr.UTF-8", "fr");
	test_language(NULL, NULL, "es@euro", "es");
	test_language(NULL, NULL, "en_US.UTF-8", "en");

	/* The variables' order, an empty one passed over. */
	test_language(NULL, "fr_FR.UTF-8", "ja_JP.UTF-8", "fr");
	test_language("de_DE.UTF-8", "fr_FR.UTF-8", "ja_JP.UTF-8", "de");
	test_language("", "", "ja_JP.UTF-8", "ja");
	test_language("C", NULL, "ja_JP.UTF-8", "en");

	/* No language of the desktop's. */
	test_language(NULL, NULL, NULL, "en");
	test_language(NULL, NULL, "C.UTF-8", "en");
	test_language(NULL, NULL, "POSIX", "en");
	test_language(NULL, NULL, "jam_JM", "en");
	test_language(NULL, NULL, "_JP", "en");

	/* The desktop's own language is kept whatever the locale. */
	test_setting = 1;
	test_language(NULL, NULL, "de_DE.UTF-8", "ja");

	/* The count. */
	printf("libkeiland-app-locale: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}

/*
 * The desktop's settings: none unless a case says a language.
 */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *application)
{
	(void)display;
	(void)application;

	/* No settings of a desktop that is not Keiland. */
	if (test_setting < 0)
		return NULL;

	/* A record nothing looks into. */
	return (struct kl_settings *)&test_setting;
}

/*
 * The setting of the language.
 */
int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	(void)settings;
	(void)key;
	(void)fallback;

	/* The case's. */
	return test_setting;
}

/*
 * No change comes.
 */
int
kl_settings_watch(
	struct kl_settings *settings,
	const char *prefix,
	kl_settings_watch_fn fn,
	void *data,
	unsigned *watch)
{
	(void)settings;
	(void)prefix;
	(void)fn;
	(void)data;
	(void)watch;
	return 0;
}

/* Checks the language an application opens with in an environment. */
static void
test_language(
	const char *all,
	const char *messages,
	const char *lang,
	const char *expected)
{
	struct kl_app app;
	int differs;

	/* The environment. */
	test_environment("LC_ALL", all);
	test_environment("LC_MESSAGES", messages);
	test_environment("LANG", lang);

	/* The language. */
	memset(&app, 0, sizeof(app));
	app_language_open(&app);
	test_checks++;
	differs = strcmp(app.language, expected);
	if (differs != 0) {
		printf("FAIL check %u: %s, not %s\n", test_checks, app.language, expected);
		test_failures++;
	}
}

/* Sets a variable of the environment, or takes it away. */
static void
test_environment(
	const char *name,
	const char *value)
{
	if (value == NULL)
		(void)unsetenv(name);
	else
		(void)setenv(name, value, 1);
}
