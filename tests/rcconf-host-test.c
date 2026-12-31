/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what /etc/rc.conf may say in the settings of a service: a setting
 * nobody knows does not take the rest of the file away and survives a
 * rewrite, and a switch is read the same way whatever its words are.
 */

#include "userland/base/service/rcconf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct rcconf_model model;
static const char *path;

static void check(int condition, const char *what);
static int load(const char *settings);
static int on(const char *value);

int
main(
	int argc,
	char **argv)
{
	char value[RCCONF_SETTING_VALUE_CAPACITY];
	char line[64];
	FILE *stream;
	char text[1024];
	size_t length;

	check(argc == 2, "usage");
	path = argv[1];

	/* A setting of another release, and one no service has, leave the rest as it is. */
	check(load("      swap_someday: on\n      some-other: \"a b\"\n") == 0, "an unknown setting does not spoil the file");
	check(rcconf_setting_on(&model, "getty_console", "swap_someday", 0) == 1, "the unknown setting is kept");
	check(model.service_count == 2 && model.services[1].enabled == 1, "the service after it is read");

	/* Enabling another service writes the unknown settings back. */
	check(rcconf_set_enabled(path, "cron", 0) == 0, "enable rewrites the file");
	check(rcconf_load(path, &model) == 0, "the rewritten file");
	check(rcconf_setting_get(&model, "getty_console", "some-other", value, sizeof(value)) == 0 && strcmp(value, "a b") == 0,
	    "the unknown setting survives");
	check(rcconf_setting_on(&model, "getty_console", "swap_someday", 0) == 1, "the unknown switch survives");

	/* A switch, with and without quotes, and what is no switch. */
	check(on("on") == 1 && on("yes") == 1 && on("true") == 1 && on("1") == 1 && on("\"true\"") == 1, "the words for on");
	check(on("off") == 0 && on("no") == 0 && on("false") == 0 && on("0") == 0 && on("\"false\"") == 0, "the words for off");
	check(on("On") == 7 && on("2") == 7 && on("\"\"") == 7, "other words leave the default");
	check(load("") == 0 && rcconf_setting_on(&model, "getty_console", "absent", 7) == 7, "an absent setting is the default");

	/* A value that looks like a number or a truth value is written so that it is read back the same. */
	check(rcconf_model_set_setting(&model, "getty_console", "x", "1") == 0, "set 1");
	check(rcconf_model_set_setting(&model, "getty_console", "y", "true") == 0, "set true");
	stream = fopen(path, "w");
	check(stream != NULL && rcconf_write(stream, &model) == 0 && fclose(stream) == 0, "write");
	stream = fopen(path, "r");
	length = fread(text, 1, sizeof(text) - 1U, stream);
	text[length] = '\0';
	(void)fclose(stream);
	check(strstr(text, "x: \"1\"\n") != NULL && strstr(text, "y: \"true\"\n") != NULL, "quotes, which every release reads");
	check(rcconf_load(path, &model) == 0, "read back");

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
