/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of Terminal's words: every key of terminal.keys and every
 * text of its catalogs is translated into the five languages with the same
 * number of %s places, and the menus sent in Japanese and in German carry
 * their words (but for the names that are not translated).
 *
 *   test LOCALE-DIRECTORY
 */

#include "terminal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANGUAGES	5
#define KEYS_MAX	256

static const char *const languages[LANGUAGES] = { "ja", "de", "es", "fr", "zh" };

static int failures;
static int checks;

/* The keys of terminal.keys, and the labels the menus were last sent with. */
static char keys[KEYS_MAX][256];
static int key_count;
static char sent[64][256];
static size_t sent_count;

/* Counts one check and reports it when it fails. */
static void
check(
	int ok,
	const char *what,
	const char *detail)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL: %s (%s)\n", what, detail);
}

/* The window's menu, recorded in place of the compositor's. */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	(void)window;
	sent_count = 0;
	for (index = 0; index < count && index < 64U; index++) {
		(void)snprintf(sent[index], sizeof(sent[index]), "%s", entries[index].label);
		sent_count++;
	}
	return 0;
}

/* The actions' states, which the test does not read. */
int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	(void)window;
	(void)action;
	(void)state;
	return 0;
}

/* The context menu, which the test does not open. */
int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	(void)window;
	(void)entries;
	(void)count;
	(void)x;
	(void)y;
	return 0;
}

/* Reports how many %s places a text has. */
static int
places(
	const char *text)
{
	int count;

	count = 0;
	for (;;) {
		text = strstr(text, "%s");
		if (text == NULL)
			break;
		count++;
		text += 2;
	}
	return count;
}

/* Reads terminal.keys' msg lines. */
static void
read_keys(
	const char *directory)
{
	char path[1024];
	char line[1024];
	FILE *stream;

	(void)snprintf(path, sizeof(path), "%s/terminal.keys", directory);
	stream = fopen(path, "r");
	check(stream != NULL, "terminal.keys opens", path);
	if (stream == NULL)
		return;
	while (fgets(line, sizeof(line), stream) != NULL && key_count < KEYS_MAX) {
		if (strncmp(line, "msg\t", 4) != 0)
			continue;
		line[strcspn(line, "\n")] = '\0';
		(void)snprintf(keys[key_count], sizeof(keys[0]), "%.255s", line + 4);
		key_count++;
	}
	(void)fclose(stream);
}

/* Checks one language's catalog: every key is there, and every text keeps its %s places. */
static void
check_catalog(
	const char *directory,
	const char *language)
{
	char path[1024];
	char line[2048];
	static char found[KEYS_MAX];
	char *english;
	char *translated;
	FILE *stream;
	int index;

	memset(found, 0, sizeof(found));
	(void)snprintf(path, sizeof(path), "%s/%s/terminal.tr", directory, language);
	stream = fopen(path, "r");
	check(stream != NULL, "a catalog opens", path);
	if (stream == NULL)
		return;
	while (fgets(line, sizeof(line), stream) != NULL) {
		if (strncmp(line, "msg\t", 4) != 0)
			continue;
		line[strcspn(line, "\n")] = '\0';
		english = line + 4;
		translated = strchr(english, '\t');
		check(translated != NULL, "a translation", english);
		if (translated == NULL)
			continue;
		*translated++ = '\0';
		check(translated[0] != '\0', "a translation is not empty", english);
		check(places(english) == places(translated), "the %s places", english);
		for (index = 0; index < key_count; index++) {
			if (strcmp(keys[index], english) == 0)
				found[index] = 1;
		}
	}
	(void)fclose(stream);
	for (index = 0; index < key_count; index++)
		check(found[index], "every key is translated", keys[index]);
}

/* Reports whether a label is one of letters alone that no catalog translated. */
static int
english_alone(
	const char *label)
{
	const unsigned char *at;

	if (label[0] == '\0')
		return 0;
	if (strstr(label, "DisplaySink") != NULL || strstr(label, "SFTP") != NULL || strstr(label, "vi") != NULL || strstr(label, "X11") != NULL)
		return 0;
	for (at = (const unsigned char *)label; *at != '\0'; at++) {
		if (*at >= 0x80U)
			return 0;
	}
	return 1;
}

/* The menus sent in Japanese, then sent again in German. */
static void
check_menus(
	const char *directory)
{
	static struct terminal_window window;
	struct terminal_menu_state state;
	size_t index;
	int error;
	int found;

	/* Every item the menus can show. */
	window.input_method_item = 1;
	window.forget_item = 1;
	window.new_window_item = 1;
	window.settings_item = 1;
	window.open_sftp_item = 1;
	window.open_vi_item = 1;
	window.hide_x11_keyboard_item = 1;
	memset(&state, 0, sizeof(state));

	error = kl_tr_open_directory(directory, "terminal", "ja");
	check(error == 0, "open ja", "terminal");
	error = terminal_menu_open(&window, &state);
	check(error == 0 && sent_count > 40U, "the menus are sent", "open");
	found = 0;
	for (index = 0; index < sent_count; index++) {
		check(!english_alone(sent[index]), "a Japanese label", sent[index]);
		if (strcmp(sent[index], "シェル") == 0)
			found = 1;
	}
	check(found, "the Shell menu in Japanese", "シェル");

	error = kl_tr_open_directory(directory, "terminal", "de");
	check(error == 0, "open de", "terminal");
	sent_count = 0;
	terminal_menu_language(&window);
	found = 0;
	for (index = 0; index < sent_count; index++) {
		if (strcmp(sent[index], "Sitzung") == 0)
			found = 1;
	}
	check(found, "the menus sent again in German", "Sitzung");
	kl_tr_close();
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	int language;

	if (argc != 2) {
		fprintf(stderr, "usage: %s locale-directory\n", argv[0]);
		return 2;
	}
	read_keys(argv[1]);
	check(key_count > 40, "the keys", "terminal.keys");
	for (language = 0; language < LANGUAGES; language++)
		check_catalog(argv[1], languages[language]);
	check_menus(argv[1]);

	printf("terminal-words: %d checks, %d failed\n", checks, failures);
	printf("terminal-words: %s\n", failures != 0 ? "FAIL" : "PASS");
	return failures != 0;
}
