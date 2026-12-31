/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what /etc/rc.conf may say in the settings of a service: a setting
 * nobody knows does not take the rest of the file away and survives a
 * write, and a switch is read the same way whatever its words are.  Checks
 * too that the writers change one line of the file and leave every other
 * byte of it as it was.
 *
 * The arguments are a directory the test may write in, the shipped rc.conf
 * and the shipped defaults.
 */

#include "userland/base/service/rcconf.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The most a file of this test holds. */
#define TEXT_CAPACITY 8192

static struct rcconf_model model;
static char path[1024];
static char directory[1000];

static void check(int condition, const char *what);
static int load(const char *settings);
static int on(const char *value);
static void write_text(const char *text);
static void read_text(const char *name, char *text);
static void expect_text(const char *expected, const char *what);
static void replaced(const char *original, const char *old, const char *new, char *result);
static void followed(const char *original, const char *added, char *result);
static void shipped_cases(const char *shipped, const char *defaults);
static void other_cases(void);
static void no_temporary(void);

int
main(
	int argc,
	char **argv)
{
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	char line[64];
	char text[1024];
	char written[TEXT_CAPACITY];
	size_t length;

	check(argc == 4, "usage");
	(void)snprintf(directory, sizeof(directory), "%s", argv[1]);
	(void)snprintf(path, sizeof(path), "%s/rc.conf", directory);

	/* A setting of another release, and one no service has, leave the rest as it is. */
	check(load("      swap_someday: on\n      some-other: \"a b\"\n") == 0, "an unknown setting does not spoil the file");
	check(rcconf_setting_on(&model, "getty_console", "swap_someday", 0) == 1, "the unknown setting is kept");
	check(model.service_count == 2 && model.services[1].enabled == 1, "the service after it is read");

	/* Enabling another service keeps the unknown settings. */
	check(rcconf_set_enabled(path, "cron", 0) == 0, "disable writes the file");
	check(rcconf_load(path, &model) == 0, "the written file");
	check(rcconf_setting_get(&model, "getty_console", "some-other", value, sizeof(value)) == 0 && strcmp(value, "a b") == 0,
	    "the unknown setting survives");
	check(rcconf_setting_on(&model, "getty_console", "swap_someday", 0) == 1, "the unknown switch survives");

	/* A switch, with and without quotes, and what is no switch. */
	check(on("on") == 1 && on("yes") == 1 && on("true") == 1 && on("1") == 1 && on("\"true\"") == 1, "the words for on");
	check(on("off") == 0 && on("no") == 0 && on("false") == 0 && on("0") == 0 && on("\"false\"") == 0, "the words for off");
	check(on("On") == 7 && on("2") == 7 && on("\"\"") == 7, "other words leave the default");
	check(load("") == 0 && rcconf_setting_on(&model, "getty_console", "absent", 7) == 7, "an absent setting is the default");

	/* A value that looks like a number or a truth value is written so that it is read back the same. */
	check(load("") == 0, "an empty settings block");
	check(rcconf_set_setting(argv[3], path, "getty_console", "x", "1") == 0, "set 1");
	check(rcconf_set_setting(argv[3], path, "getty_console", "y", "true") == 0, "set true");
	read_text(path, written);
	check(strstr(written, "x: \"1\"\n") != NULL && strstr(written, "y: \"true\"\n") != NULL, "quotes, which every release reads");
	check(rcconf_load(path, &model) == 0, "read back");
	check(rcconf_setting_get(&model, "getty_console", "y", value, sizeof(value)) == 0 && strcmp(value, "true") == 0, "the text true");

	/* The form is as strict as it was. */
	check(load("      bad name: on\n") != 0, "a bad name");
	check(load("      a: b c\n") != 0, "a value that needs quotes");
	check(load("      a: on\n      a: off\n") != 0, "a name twice");
	check(load("      a:\n") != 0, "no value");

	/* Eight settings fit and nine do not. */
	text[0] = '\0';
	for (length = 0; length < 8U; length++) {
		(void)snprintf(line, sizeof(line), "      s%u: on\n", (unsigned)length);
		strcat(text, line);
	}
	check(load(text) == 0, "eight settings");
	strcat(text, "      s8: on\n");
	check(load(text) != 0, "nine settings");

	shipped_cases(argv[2], argv[3]);
	other_cases();
	no_temporary();

	printf("rcconf-host-test: ok\n");
	return 0;
}

/* Stops the test at a condition that does not hold. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;

	printf("rcconf-host-test: FAIL (%s)\n", what);
	exit(1);
}

/* Reads a file whose first service has these settings. */
static int
load(
	const char *settings)
{
	FILE *stream;

	stream = fopen(path, "w");
	check(stream != NULL, "the test's file");
	(void)fprintf(stream, "version: 1\nhostname: h\nservices:\n  getty_console:\n    enabled: true\n    settings:\n%s"
	    "  cron:\n    enabled: true\n", settings);
	(void)fclose(stream);
	return rcconf_load(path, &model);
}

/* Reads one value as a switch, with 7 for what is none. */
static int
on(
	const char *value)
{
	char line[64];

	(void)snprintf(line, sizeof(line), "      s: %s\n", value);
	check(load(line) == 0, value);
	return rcconf_setting_on(&model, "getty_console", "s", 7);
}

/* Writes the file under test. */
static void
write_text(
	const char *text)
{
	FILE *stream;

	stream = fopen(path, "w");
	check(stream != NULL, "the test's file");
	(void)fputs(text, stream);
	(void)fclose(stream);
}

/* Reads a whole file. */
static void
read_text(
	const char *name,
	char *text)
{
	FILE *stream;
	size_t length;

	stream = fopen(name, "r");
	check(stream != NULL, name);
	length = fread(text, 1, TEXT_CAPACITY - 1U, stream);
	text[length] = '\0';
	(void)fclose(stream);
}

/* Checks that the file under test holds exactly this. */
static void
expect_text(
	const char *expected,
	const char *what)
{
	char text[TEXT_CAPACITY];

	read_text(path, text);
	if (strcmp(text, expected) != 0) {
		printf("--- expected\n%s--- found\n%s---\n", expected, text);
		check(0, what);
	}
}

/* Copies original into result with the one place that holds old saying new. */
static void
replaced(
	const char *original,
	const char *old,
	const char *new,
	char *result)
{
	const char *place;

	place = strstr(original, old);
	check(place != NULL, old);
	check(strstr(place + 1, old) == NULL, old);
	result[0] = '\0';
	strncat(result, original, (size_t)(place - original));
	strcat(result, new);
	strcat(result, place + strlen(old));
}

/* Copies original into result with the lines added after it. */
static void
followed(
	const char *original,
	const char *added,
	char *result)
{
	check(strlen(original) + strlen(added) < TEXT_CAPACITY, "the text fits");
	strcpy(result, original);
	strcat(result, added);
}

/* The writers on the rc.conf the system ships: each change is one place. */
static void
shipped_cases(
	const char *shipped,
	const char *defaults)
{
	static char original[TEXT_CAPACITY];
	static char expected[TEXT_CAPACITY];
	static char middle[TEXT_CAPACITY];
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	int enabled;

	read_text(shipped, original);

	/* A line that is there is replaced. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "networking", "wait", "on") == 0, "replace a line");
	replaced(original, "      wait: \"false\"\n", "      wait: on\n", expected);
	expect_text(expected, "only the wait line differs");

	/* A new line joins the settings, after their last line. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "ntpdate", "x", "a b") == 0, "add to settings");
	replaced(original, "      servers: \"\"\n", "      servers: \"\"\n      x: \"a b\"\n", expected);
	expect_text(expected, "after the last setting");

	/* A service without settings gets the block, above the comment of the next service. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "getty_console", "swap_ctrl_caps", "on") == 0, "add the block");
	replaced(original, "  getty_console:\n    enabled: true\n",
	    "  getty_console:\n    enabled: true\n    settings:\n      swap_ctrl_caps: on\n", expected);
	expect_text(expected, "the block stands with its service");

	/* The same service after the comment of the one before, with two keys. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "bluetoothd", "k", "v") == 0, "after optional");
	replaced(original, "  bluetoothd:\n    enabled: true\n    optional: true\n",
	    "  bluetoothd:\n    enabled: true\n    optional: true\n    settings:\n      k: v\n", expected);
	expect_text(expected, "after the service's last key");

	/* A setting taken away leaves the block, which is read. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "getty_console", "swap_ctrl_caps", "on") == 0, "set");
	check(rcconf_set_setting(defaults, path, "getty_console", "swap_ctrl_caps", NULL) == 0, "remove");
	replaced(original, "  getty_console:\n    enabled: true\n", "  getty_console:\n    enabled: true\n    settings:\n", expected);
	expect_text(expected, "only the setting's line is gone");
	check(rcconf_load(path, &model) == 0, "an empty settings block is read");

	/* Removing what is not there writes nothing. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "getty_console", "nothing", NULL) == 0, "remove nothing");
	check(rcconf_set_setting(defaults, path, "no_such", "nothing", NULL) == 0, "remove from nothing");
	expect_text(original, "nothing changed");

	/* A service the file does not name is added with the defaults' state. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "accountd", "k", "v") == 0, "a service of the defaults");
	followed(original, "  accountd:\n    enabled: true\n    settings:\n      k: v\n", expected);
	expect_text(expected, "enabled as the defaults have it");
	check(rcconf_load_merged(defaults, path, &model) == 0, "merged");
	check(rcconf_service_enabled(&model, "accountd", &enabled) == 0 && enabled == 1, "still enabled");
	write_text(original);
	check(rcconf_set_setting(defaults, path, "newd", "k", "v") == 0, "a service nobody names");
	followed(original, "  newd:\n    enabled: false\n    settings:\n      k: v\n", expected);
	expect_text(expected, "not enabled");

	/* Enable and disable change one line, and add a service that is not named. */
	write_text(original);
	check(rcconf_set_enabled(path, "cron", 0) == 0, "disable");
	replaced(original, "  cron:\n    enabled: true\n", "  cron:\n    enabled: false\n", expected);
	expect_text(expected, "only the state differs");
	check(rcconf_set_enabled(path, "cron", 1) == 0, "enable");
	expect_text(original, "and back");
	check(rcconf_set_enabled(path, "newd", 1) == 0, "enable a new one");
	followed(original, "  newd:\n    enabled: true\n", expected);
	expect_text(expected, "added");

	/* A value with a quote of one kind is enclosed in the other. */
	write_text(original);
	check(rcconf_set_setting(defaults, path, "ntpdate", "servers", "say \"hi\" # now") == 0, "double quotes");
	replaced(original, "      servers: \"\"\n", "      servers: 'say \"hi\" # now'\n", expected);
	expect_text(expected, "single quotes around them");
	check(rcconf_load(path, &model) == 0, "read");
	check(rcconf_setting_get(&model, "ntpdate", "servers", value, sizeof(value)) == 0 && strcmp(value, "say \"hi\" # now") == 0, "the value");

	/* What no line can hold is refused and nothing changes. */
	write_text(original);
	errno = 0;
	check(rcconf_set_setting(defaults, path, "ntpdate", "servers", "'\"") != 0 && errno == EILSEQ, "both quotes");
	errno = 0;
	check(rcconf_set_setting(defaults, path, "ntpdate", "servers", "a\tb") != 0 && errno == EILSEQ, "a tab");
	memset(middle, 'a', 512);
	middle[512] = '\0';
	errno = 0;
	check(rcconf_set_setting(defaults, path, "ntpdate", "servers", middle) != 0 && errno == EILSEQ, "512 bytes");
	expect_text(original, "the file is as it was");
	middle[511] = '\0';
	check(rcconf_set_setting(defaults, path, "ntpdate", "servers", middle) == 0, "511 bytes");
}

/* Files the shipped one does not stand for. */
static void
other_cases(
	void)
{
	static const char split[] =
		"version: 1\nservices:\n  a:\n    enabled: true\n    settings:\n      s: on\n"
		"      # about t\n    optional: true\n# the end of the services\nhostname: h\n";
	static const char crlf[] = "version: 1\r\nhostname: h\r\nservices:\r\n  a:\r\n    enabled: true\r\n    settings:\r\n      s: on\r\n";
	static const char unended[] = "version: 1\nhostname: h\nservices:\n  a:\n    enabled: true";
	static const char broken[] = "version: 1\nhostname: h\nservices:\n  a:\n   enabled: true\n";
	static const char bare[] = "version: 1\nhostname: h\nservices:\n";
	static char expected[TEXT_CAPACITY];
	struct stat information;
	char setting[32];
	unsigned count;

	/* A setting goes before the comments and keys that follow the settings. */
	write_text(split);
	check(rcconf_set_setting("/nonexistent", path, "a", "t", "off") == 0, "add before optional");
	replaced(split, "      s: on\n", "      s: on\n      t: off\n", expected);
	expect_text(expected, "in the settings block");

	/* A service goes after the services' last line, before the next top-level key. */
	write_text(split);
	check(rcconf_set_enabled(path, "b", 0) == 0, "add a service");
	replaced(split, "    optional: true\n", "    optional: true\n  b:\n    enabled: false\n", expected);
	expect_text(expected, "inside services");

	/* A services block with nothing in it. */
	write_text(bare);
	check(rcconf_set_enabled(path, "b", 1) == 0, "the first service");
	followed(bare, "  b:\n    enabled: true\n", expected);
	expect_text(expected, "after services:");

	/* Carriage returns stay, on the lines kept and on the line replaced. */
	write_text(crlf);
	check(rcconf_set_setting("/nonexistent", path, "a", "s", "off") == 0, "replace a CR LF line");
	replaced(crlf, "s: on", "s: off", expected);
	expect_text(expected, "only the value differs");

	/* The new file has the mode of the old one. */
	write_text(split);
	check(chmod(path, 0600) == 0, "chmod");
	check(rcconf_set_enabled(path, "a", 0) == 0, "disable");
	check(stat(path, &information) == 0 && (information.st_mode & 0777) == 0600, "the mode stays");
	check(chmod(path, 0644) == 0, "chmod back");

	/* A file without its last newline gets one before the line that is added. */
	write_text(unended);
	check(rcconf_set_setting("/nonexistent", path, "a", "s", "on") == 0, "add to an unended file");
	followed(unended, "\n    settings:\n      s: on\n", expected);
	expect_text(expected, "a newline, then the block");
	write_text(unended);
	check(rcconf_set_enabled(path, "a", 0) == 0, "replace the unended line");
	replaced(unended, "enabled: true", "enabled: false", expected);
	expect_text(expected, "still unended");

	/* A broken file is not touched, and a missing one is not made. */
	write_text(broken);
	check(rcconf_set_setting("/nonexistent", path, "a", "s", "on") != 0, "a broken file");
	check(rcconf_set_enabled(path, "a", 0) != 0, "a broken file, enable");
	expect_text(broken, "as it was");
	(void)remove(path);
	errno = 0;
	check(rcconf_set_enabled(path, "a", 0) != 0 && errno == ENOENT, "no file");
	check(fopen(path, "r") == NULL, "no file is made");

	/* A change the file could not hold is found before it takes the file's place. */
	write_text(split);
	for (count = 0; count < 7U; count++) {
		(void)snprintf(setting, sizeof(setting), "n%u", count);
		check(rcconf_set_setting("/nonexistent", path, "a", setting, "on") == 0, "up to eight");
	}
	read_text(path, expected);
	errno = 0;
	check(rcconf_set_setting("/nonexistent", path, "a", "n7", "on") != 0 && errno == EINVAL, "a ninth setting");
	expect_text(expected, "the eight stay");
}

/* Checks that no half-written file was left behind. */
static void
no_temporary(
	void)
{
	DIR *stream;
	struct dirent *entry;

	stream = opendir(directory);
	check(stream != NULL, "the directory");
	while ((entry = readdir(stream)) != NULL)
		check(strstr(entry->d_name, ".tmp.") == NULL, "no temporary file");
	(void)closedir(stream);
}
