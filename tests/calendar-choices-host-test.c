/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what the user chose for the calendars (calendar/choices.[ch]).
 *
 *   calendar-choices-host-test DIRECTORY
 *
 * DIRECTORY must be empty; each case writes its own files in it.
 */

#include "userland/desktop/calendar/choices.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The room a test file is read into. */
#define TEXT_ROOM	16384

/* The two keys the cases use. */
#define KEY_ONE		"0123456789abcdef/89ab"
#define KEY_TWO		"local/Work"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		failures++; \
	} \
} while (0)

/*
 * How many checks have failed so far; the last line reports it.  It is only
 * touched by the one thread of the test.
 */
static int failures;

static void make_path(char *path, size_t room, const char *base, const char *name, const char *file);
static void write_text(const char *path, const char *text);
static size_t read_text(const char *path, char *text, size_t room);
static int count_of(const char *text, const char *part);
static struct cal_choices *open_choices(const char *path);
static void test_fresh(const char *base);
static void test_shown_again(const char *base);
static void test_unknown(const char *base);
static void test_unreadable(const char *base);
static void test_two(const char *base);
static void test_links(const char *base);
static void test_types(const char *base);
static void test_home(const char *base);
static void test_looked(const char *base);
static void test_rename(const char *base);

/*
 * Runs every case in its own directory and reports the failures.
 */
int
main(
	int argc,
	char **argv)
{
	/* Refuses a run without the directory to work in. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	test_fresh(argv[1]);
	test_shown_again(argv[1]);
	test_unknown(argv[1]);
	test_unreadable(argv[1]);
	test_two(argv[1]);
	test_links(argv[1]);
	test_types(argv[1]);
	test_looked(argv[1]);
	test_rename(argv[1]);
	test_home(argv[1]);

	if (failures != 0) {
		printf("calendar-choices: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("calendar-choices: PASS\n");
	return 0;
}

/* Makes the case's directory and names a file in it. */
static void
make_path(
	char *path,
	size_t room,
	const char *base,
	const char *name,
	const char *file)
{
	(void)snprintf(path, room, "%s/%s", base, name);
	(void)mkdir(path, 0700);
	(void)snprintf(path, room, "%s/%s/%s", base, name, file);
}

/* Creates a file holding the text. */
static void
write_text(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Reads a file whole into text; a missing one is empty. */
static size_t
read_text(
	const char *path,
	char *text,
	size_t room)
{
	FILE *file;
	size_t length;

	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return 0U;
	length = fread(text, 1U, room - 1U, file);
	text[length] = '\0';
	(void)fclose(file);
	return length;
}

/* Counts how often part occurs in text. */
static int
count_of(
	const char *text,
	const char *part)
{
	const char *found;
	int count;

	count = 0;
	found = strstr(text, part);
	while (found != NULL) {
		count++;
		found = strstr(found + 1, part);
	}

	return count;
}

/* Opens the choices of a file; the case cannot go on without them. */
static struct cal_choices *
open_choices(
	const char *path)
{
	struct cal_choices *choices;
	int error;

	error = cal_choices_open(path, &choices);
	CHECK(error == 0);
	if (error != 0)
		exit(1);

	return choices;
}

/* No file: nothing chosen; what is chosen is read again, in a private file. */
static void
test_fresh(
	const char *base)
{
	struct cal_choices *choices;
	struct stat status;
	char path[1200];
	char directory[1024];
	const char *first;
	uint32_t color;
	int chosen;
	int result;

	(void)snprintf(directory, sizeof(directory), "%s/fresh/config/keiland", base);
	(void)snprintf(path, sizeof(path), "%s/fresh", base);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/calendar.json", directory);

	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 1);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 0);
	CHECK(cal_choices_quiet(choices, KEY_ONE) == 0);
	CHECK(cal_choices_first(choices) == NULL);
	CHECK(cal_choices_color(choices, KEY_ONE, &color) == 0);

	color = 0x3366ccU;
	CHECK(cal_choices_show(choices, KEY_ONE, 0) == 0);
	CHECK(cal_choices_set_color(choices, KEY_ONE, &color) == 0);
	CHECK(cal_choices_set_quiet(choices, KEY_ONE, 1) == 0);
	CHECK(cal_choices_set_first(choices, KEY_ONE) == 0);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 0);
	cal_choices_close(choices);

	/* The directory it had to make is private, and so is the file. */
	result = stat(directory, &status);
	CHECK(result == 0);
	CHECK((status.st_mode & 0777) == 0700);
	result = stat(path, &status);
	CHECK(result == 0);
	CHECK((status.st_mode & 0777) == 0600);

	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 0);
	chosen = cal_choices_color(choices, KEY_ONE, &color);
	CHECK(chosen == 1);
	CHECK(color == 0x3366ccU);
	CHECK(cal_choices_quiet(choices, KEY_ONE) == 1);
	first = cal_choices_first(choices);
	CHECK(first != NULL && strcmp(first, KEY_ONE) == 0);
	CHECK(cal_choices_shown(choices, KEY_TWO, 1) == 1);

	/* Arguments that cannot be kept are refused. */
	CHECK(cal_choices_show(choices, "", 1) == EINVAL);
	CHECK(cal_choices_show(choices, NULL, 1) == EINVAL);
	CHECK(cal_choices_set_first(choices, "\xff") == EINVAL);
	CHECK(cal_choices_set_quiet(choices, KEY_ONE, 0) == 0);
	CHECK(cal_choices_quiet(choices, KEY_ONE) == 0);
	cal_choices_close(choices);
}

/* A calendar that starts hidden stays shown; a color goes back to none. */
static void
test_shown_again(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	uint32_t color;

	make_path(path, sizeof(path), base, "again", "calendar.json");

	choices = open_choices(path);
	CHECK(cal_choices_show(choices, KEY_ONE, 1) == 0);
	color = 0xff0000U;
	CHECK(cal_choices_set_color(choices, KEY_ONE, &color) == 0);
	cal_choices_close(choices);

	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 1);
	CHECK(cal_choices_set_color(choices, KEY_ONE, NULL) == 0);
	CHECK(cal_choices_color(choices, KEY_ONE, &color) == 0);
	cal_choices_close(choices);

	choices = open_choices(path);
	CHECK(cal_choices_color(choices, KEY_ONE, &color) == 0);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 1);
	cal_choices_close(choices);
}

/* Members a later version added are kept, and a member is never doubled. */
static void
test_unknown(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	char text[TEXT_ROOM];
	int index;

	make_path(path, sizeof(path), base, "unknown", "calendar.json");
	write_text(path, "{\"v\":1,\"later\":[1,{\"a\":2}],\"calendars\":{\"" KEY_ONE "\":{\"note\":\"x\",\"hidden\":0}}}");

	choices = open_choices(path);
	for (index = 0; index < 100; index++)
		CHECK(cal_choices_show(choices, KEY_ONE, index % 2) == 0);
	cal_choices_close(choices);

	(void)read_text(path, text, sizeof(text));
	CHECK(strstr(text, "\"later\"") != NULL);
	CHECK(strstr(text, "\"a\"") != NULL);
	CHECK(strstr(text, "\"note\"") != NULL);
	CHECK(count_of(text, "\"hidden\"") == 1);

	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 1);
	cal_choices_close(choices);
}

/* Whether the folders were seen once is kept beside what else the file says. */
static void
test_looked(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	char text[TEXT_ROOM];

	/* Nothing yet: not seen; kept once, seen, also when read again. */
	make_path(path, sizeof(path), base, "looked", "calendar.json");
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 0);
	CHECK(cal_choices_set_looked(choices) == 0);
	CHECK(cal_choices_looked(choices) == 1);
	cal_choices_close(choices);
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 1);
	cal_choices_close(choices);

	/* What this version does not know stays. */
	make_path(path, sizeof(path), base, "looked-unknown", "calendar.json");
	write_text(path, "{\"v\":1,\"calendars\":{},\"other\":7,\"looked\":0}");
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 0);
	CHECK(cal_choices_set_looked(choices) == 0);
	cal_choices_close(choices);
	(void)read_text(path, text, sizeof(text));
	CHECK(strstr(text, "\"other\"") != NULL && strstr(text, "\"looked\"") != NULL);
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 1);
	cal_choices_close(choices);

	/* A file that cannot be read, or of a later version, counts as seen. */
	make_path(path, sizeof(path), base, "looked-broken", "calendar.json");
	write_text(path, "{\"v\":1,");
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 1);
	cal_choices_close(choices);
	make_path(path, sizeof(path), base, "looked-newer", "calendar.json");
	write_text(path, "{\"v\":2}");
	choices = open_choices(path);
	CHECK(cal_choices_looked(choices) == 1);
	cal_choices_close(choices);
}

/* A broken file is copied before it is replaced; a newer one is not written. */
static void
test_unreadable(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	char kept[1100];
	char text[TEXT_ROOM];
	const char *broken = "{\"v\":1,";
	const char *newer = "{\"v\":2,\"calendars\":{\"" KEY_ONE "\":{\"hidden\":1}}}";

	make_path(path, sizeof(path), base, "broken", "calendar.json");
	(void)snprintf(kept, sizeof(kept), "%s.bad", path);
	write_text(path, broken);

	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 1);
	CHECK(cal_choices_first(choices) == NULL);
	CHECK(cal_choices_show(choices, KEY_ONE, 0) == 0);
	cal_choices_close(choices);

	(void)read_text(kept, text, sizeof(text));
	CHECK(strcmp(text, broken) == 0);
	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 0);
	cal_choices_close(choices);

	/* A file of a later version is read, and left exactly as it is. */
	make_path(path, sizeof(path), base, "newer", "calendar.json");
	write_text(path, newer);
	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, KEY_ONE, 1) == 0);
	CHECK(cal_choices_show(choices, KEY_ONE, 1) == ENOTSUP);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 1);
	cal_choices_close(choices);
	(void)read_text(path, text, sizeof(text));
	CHECK(strcmp(text, newer) == 0);
}

/* Two programs write different calendars: both stay, and refresh tells it. */
static void
test_two(
	const char *base)
{
	struct cal_choices *one;
	struct cal_choices *two;
	char path[1024];
	int changed;

	make_path(path, sizeof(path), base, "two", "calendar.json");
	one = open_choices(path);
	two = open_choices(path);

	CHECK(cal_choices_show(one, KEY_ONE, 0) == 0);
	CHECK(cal_choices_show(two, KEY_TWO, 0) == 0);
	CHECK(cal_choices_shown(two, KEY_ONE, 1) == 0);

	changed = cal_choices_refresh(one);
	CHECK(changed == 1);
	CHECK(cal_choices_shown(one, KEY_TWO, 1) == 0);
	CHECK(cal_choices_shown(one, KEY_ONE, 1) == 0);
	changed = cal_choices_refresh(one);
	CHECK(changed == 0);
	changed = cal_choices_refresh(two);
	CHECK(changed == 0);
	cal_choices_close(one);
	cal_choices_close(two);

	one = open_choices(path);
	CHECK(cal_choices_shown(one, KEY_ONE, 1) == 0);
	CHECK(cal_choices_shown(one, KEY_TWO, 1) == 0);
	cal_choices_close(one);
}

/* A link stays a link, and a file that cannot be replaced stays as it was. */
static void
test_links(
	const char *base)
{
	struct cal_choices *choices;
	struct stat status;
	char real[1024];
	char link_path[1024];
	char dangling[1024];
	char target[1024];
	char before[TEXT_ROOM];
	char after[TEXT_ROOM];
	int result;
	int made;

	make_path(real, sizeof(real), base, "target", "real.json");
	make_path(link_path, sizeof(link_path), base, "linked", "calendar.json");
	write_text(real, "{\"v\":1,\"calendars\":{}}");
	made = symlink(real, link_path);
	CHECK(made == 0);

	choices = open_choices(link_path);
	CHECK(cal_choices_show(choices, KEY_ONE, 0) == 0);
	cal_choices_close(choices);
	result = lstat(link_path, &status);
	CHECK(result == 0 && S_ISLNK(status.st_mode));
	(void)read_text(real, after, sizeof(after));
	CHECK(strstr(after, "\"hidden\"") != NULL);

	/* A link to a file that is not there yet makes that file. */
	make_path(dangling, sizeof(dangling), base, "dangling", "calendar.json");
	(void)snprintf(target, sizeof(target), "%s/target/new.json", base);
	made = symlink("../target/new.json", dangling);
	CHECK(made == 0);
	choices = open_choices(dangling);
	CHECK(cal_choices_show(choices, KEY_ONE, 0) == 0);
	cal_choices_close(choices);
	result = lstat(dangling, &status);
	CHECK(result == 0 && S_ISLNK(status.st_mode));
	(void)read_text(target, after, sizeof(after));
	CHECK(strstr(after, "\"hidden\"") != NULL);

	/* A directory that cannot be written keeps the old file. */
	if (geteuid() == 0) {
		printf("calendar-choices: skipped the unwritable directory (root)\n");
		return;
	}
	make_path(real, sizeof(real), base, "locked", "calendar.json");
	choices = open_choices(real);
	CHECK(cal_choices_show(choices, KEY_ONE, 0) == 0);
	(void)read_text(real, before, sizeof(before));
	(void)snprintf(target, sizeof(target), "%s/locked", base);
	result = chmod(target, 0500);
	CHECK(result == 0);
	result = cal_choices_show(choices, KEY_ONE, 1);
	CHECK(result != 0);
	CHECK(cal_choices_shown(choices, KEY_ONE, 0) == 1);
	(void)read_text(real, after, sizeof(after));
	CHECK(strcmp(before, after) == 0);
	result = chmod(target, 0700);
	CHECK(result == 0);
	cal_choices_close(choices);
}

/* Members of the wrong kind count as not chosen. */
static void
test_types(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	uint32_t color;

	make_path(path, sizeof(path), base, "types", "calendar.json");
	write_text(path, "{\"v\":1,\"calendars\":{\"k\":{\"color\":\"red\",\"hidden\":\"yes\",\"quiet\":\"x\"}},\"first\":5}");
	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, "k", 1) == 1);
	CHECK(cal_choices_shown(choices, "k", 0) == 0);
	CHECK(cal_choices_color(choices, "k", &color) == 0);
	CHECK(cal_choices_quiet(choices, "k") == 0);
	CHECK(cal_choices_first(choices) == NULL);
	cal_choices_close(choices);

	make_path(path, sizeof(path), base, "array", "calendar.json");
	write_text(path, "{\"v\":1,\"calendars\":[1]}");
	choices = open_choices(path);
	CHECK(cal_choices_shown(choices, "k", 1) == 1);
	CHECK(cal_choices_show(choices, "k", 0) == 0);
	CHECK(cal_choices_shown(choices, "k", 1) == 0);
	cal_choices_close(choices);
}

/* Without a path the user's own file is used. */
static void
test_home(
	const char *base)
{
	struct cal_choices *choices;
	struct stat status;
	char home[1024];
	char path[1100];
	int result;

	(void)snprintf(home, sizeof(home), "%s/home", base);
	(void)mkdir(home, 0700);
	result = setenv("HOME", home, 1);
	CHECK(result == 0);

	choices = open_choices(NULL);
	CHECK(cal_choices_show(choices, KEY_TWO, 0) == 0);
	cal_choices_close(choices);

	(void)snprintf(path, sizeof(path), "%s/.config/keiland/calendar.json", home);
	result = stat(path, &status);
	CHECK(result == 0);
}

/* A renamed calendar takes its choices, unknown ones too, and the first. */
static void
test_rename(
	const char *base)
{
	struct cal_choices *choices;
	char path[1024];
	char text[TEXT_ROOM];
	uint32_t color;

	make_path(path, sizeof(path), base, "rename", "calendar.json");
	write_text(path, "{\"v\":1,\"first\":\"local/Old\",\"calendars\":{\"local/Old\":{\"hidden\":1,\"color\":\"#102030\",\"quiet\":1,\"later\":5},\"local/New\":{\"hidden\":0,\"stale\":9},\"local/Other\":{\"quiet\":1}}}");
	choices = open_choices(path);
	CHECK(cal_choices_rename(choices, "local/Old", "local/New") == 0);
	CHECK(cal_choices_shown(choices, "local/New", 1) == 0);
	color = 0U;
	CHECK(cal_choices_color(choices, "local/New", &color) == 1 && color == 0x102030U);
	CHECK(cal_choices_quiet(choices, "local/New") == 1);
	CHECK(cal_choices_shown(choices, "local/Old", 1) == 1);
	CHECK(cal_choices_quiet(choices, "local/Other") == 1);
	CHECK(cal_choices_first(choices) != NULL && strcmp(cal_choices_first(choices), "local/New") == 0);
	cal_choices_close(choices);
	(void)read_text(path, text, sizeof(text));
	CHECK(strstr(text, "\"later\"") != NULL);
	CHECK(strstr(text, "local/Old") == NULL);
	CHECK(strstr(text, "\"stale\"") == NULL);
	CHECK(count_of(text, "local/New") == 2);

	/* One without choices leaves none under the new name. */
	make_path(path, sizeof(path), base, "rename-none", "calendar.json");
	write_text(path, "{\"v\":1,\"first\":\"local/Kept\",\"calendars\":{\"local/New\":{\"hidden\":1}}}");
	choices = open_choices(path);
	CHECK(cal_choices_rename(choices, "local/Old", "local/New") == 0);
	CHECK(cal_choices_shown(choices, "local/New", 1) == 1);
	CHECK(cal_choices_first(choices) != NULL && strcmp(cal_choices_first(choices), "local/Kept") == 0);
	cal_choices_close(choices);

	/* A removed calendar's entry goes, and "first" when it was that one. */
	make_path(path, sizeof(path), base, "forget", "calendar.json");
	write_text(path, "{\"v\":1,\"first\":\"local/Gone\",\"calendars\":{\"local/Gone\":{\"hidden\":1,\"color\":\"#102030\",\"quiet\":1},\"local/Other\":{\"quiet\":1}}}");
	choices = open_choices(path);
	CHECK(cal_choices_forget(choices, "local/Gone") == 0);
	color = 0U;
	CHECK(cal_choices_color(choices, "local/Gone", &color) == 0);
	CHECK(cal_choices_shown(choices, "local/Gone", 1) == 1);
	CHECK(cal_choices_quiet(choices, "local/Gone") == 0);
	CHECK(cal_choices_first(choices) == NULL);
	CHECK(cal_choices_quiet(choices, "local/Other") == 1);
	cal_choices_close(choices);
	(void)read_text(path, text, sizeof(text));
	CHECK(strstr(text, "local/Gone") == NULL);
	CHECK(strstr(text, "\"first\"") == NULL);

	/* Another "first" stays. */
	write_text(path, "{\"v\":1,\"first\":\"local/Kept\",\"calendars\":{}}");
	choices = open_choices(path);
	CHECK(cal_choices_forget(choices, "local/Gone") == 0);
	CHECK(cal_choices_first(choices) != NULL && strcmp(cal_choices_first(choices), "local/Kept") == 0);
	cal_choices_close(choices);
}
