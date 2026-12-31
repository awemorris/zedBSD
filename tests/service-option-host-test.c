/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks "service option": what it lists, what it saves in rc.conf, what it
 * refuses, that init is never asked, and what the definitions the system
 * ships declare.  It runs from the top of the tree; the argument is a
 * directory it may write in, which holds a directory "definitions".
 */

#include "userland/base/service/service-command.h"
#include "userland/base/service/service-option.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The definitions and the configuration the system ships. */
#define SHIPPED_DEFINITIONS "userland/base/init/services"
#define SHIPPED_RCCONF "userland/base/etc/rc.conf"
#define SHIPPED_DEFAULTS "userland/base/etc/defaults/rc.conf"

#define TEXT_CAPACITY 8192

#define TAKES_EFFECT(name) "It takes effect the next time " name " starts; \"service restart " name "\" starts it again now.\n"

static const char *work;
static char rcconf[1024];
static char defaults[1024];
static const char *directory = SHIPPED_DEFINITIONS;
static unsigned user;
static char output[TEXT_CAPACITY];
static char errors[TEXT_CAPACITY];
static char shipped[TEXT_CAPACITY];
static int init_calls;

static void check(int condition, const char *what);
static int run(const char *const *words);
static int refuse_init(void *opaque, const char *path, const struct zsv1_request *request, struct zsv1_response *response);
static void read_file(const char *path, char *text);
static void write_file(const char *path, const char *text);
static void expect(const char *const *words, int status, const char *out, const char *error, const char *what);
static void expect_line(const char *line, const char *what);
static void listing_and_setting(void);
static void refusals(void);
static void declarations(void);
static void shipped_declarations(void);

/* One command of the test, by its words. */
#define WORDS(...) (const char *const[]){ "option", __VA_ARGS__, NULL }

int
main(
	int argc,
	char **argv)
{
	check(argc == 2, "usage");
	work = argv[1];
	(void)snprintf(rcconf, sizeof(rcconf), "%s/rc.conf", work);
	(void)snprintf(defaults, sizeof(defaults), "%s", SHIPPED_DEFAULTS);
	read_file(SHIPPED_RCCONF, shipped);

	shipped_declarations();
	listing_and_setting();
	refusals();
	declarations();
	check(init_calls == 0, "init is never asked");

	printf("service-option-host-test: ok\n");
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

	printf("service-option-host-test: FAIL (%s)\n", what);
	printf("--- out\n%s--- error\n%s---\n", output, errors);
	exit(1);
}

/* Runs one command and keeps what it wrote. */
static int
run(
	const char *const *words)
{
	struct service_command_context context;
	char *arguments[32];
	int count;
	int status;
	FILE *out;
	FILE *error;

	for (count = 0; words[count] != NULL; count++)
		arguments[count] = (char *)words[count];
	arguments[count] = NULL;

	out = tmpfile();
	error = tmpfile();
	check(out != NULL && error != NULL, "temporary streams");
	service_command_context_init(&context);
	context.rcconf_path = rcconf;
	context.rcconf_defaults_path = defaults;
	context.service_directory = directory;
	context.effective_uid = user;
	context.output = out;
	context.error = error;
	context.zsv1_call = refuse_init;
	status = service_command_dispatch(&context, count, arguments);

	rewind(out);
	rewind(error);
	output[fread(output, 1, sizeof(output) - 1U, out)] = '\0';
	errors[fread(errors, 1, sizeof(errors) - 1U, error)] = '\0';
	(void)fclose(out);
	(void)fclose(error);
	return status;
}

/* Counts what "option" must never do. */
static int
refuse_init(
	void *opaque,
	const char *path,
	const struct zsv1_request *request,
	struct zsv1_response *response)
{
	(void)opaque;
	(void)path;
	(void)request;
	(void)response;
	init_calls++;
	errno = ECONNREFUSED;
	return -1;
}

/* Reads a whole file. */
static void
read_file(
	const char *path,
	char *text)
{
	FILE *stream;

	stream = fopen(path, "r");
	check(stream != NULL, path);
	text[fread(text, 1, TEXT_CAPACITY - 1U, stream)] = '\0';
	(void)fclose(stream);
}

/* Writes a whole file. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *stream;

	stream = fopen(path, "w");
	check(stream != NULL, path);
	(void)fputs(text, stream);
	(void)fclose(stream);
}

/* Runs a command and checks all of its answer. */
static void
expect(
	const char *const *words,
	int status,
	const char *out,
	const char *error,
	const char *what)
{
	int found;

	found = run(words);
	check(found == status, what);
	check(strcmp(output, out) == 0, what);
	check(strcmp(errors, error) == 0, what);
}

/* Checks that rc.conf holds these lines. */
static void
expect_line(
	const char *line,
	const char *what)
{
	char text[TEXT_CAPACITY];

	read_file(rcconf, text);
	check(strstr(text, line) != NULL, what);
}

/* What the commands list and save. */
static void
listing_and_setting(
	void)
{
	static const char unset[] =
		"OPTION          VALUE  FROM     DESCRIPTION\n"
		"swap_ctrl_caps  off    default  Swap the left Ctrl and Caps Lock keys of the text console\n"
		"swap_alt_super  off    default  Swap the Alt and Super keys of the text console\n";
	static const char one_set[] =
		"OPTION          VALUE  FROM     DESCRIPTION\n"
		"swap_ctrl_caps  on     set      Swap the left Ctrl and Caps Lock keys of the text console\n"
		"swap_alt_super  off    default  Swap the Alt and Super keys of the text console\n";
	static const char done[] = "OK set getty_console swap_ctrl_caps on\n" TAKES_EFFECT("getty_console");
	static const char *const on_words[] = { "on", "true", "1", "yes" };
	static const char *const off_words[] = { "off", "false", "0", "no" };
	char before[TEXT_CAPACITY];
	char after[TEXT_CAPACITY];
	char text[TEXT_CAPACITY];
	size_t index;

	write_file(rcconf, shipped);

	/* Anybody lists. */
	user = 1000;
	expect(WORDS("getty_console"), 0, unset, "", "list by a name alone");
	expect(WORDS("getty_console", "list"), 0, unset, "", "list");

	/* Only the superuser changes. */
	expect(WORDS("getty_console", "set", "swap_ctrl_caps", "on"), 1, "", "service: effective UID 0 is required\n", "set by a user");
	expect(WORDS("getty_console", "unset", "swap_ctrl_caps"), 1, "", "service: effective UID 0 is required\n", "unset by a user");
	read_file(rcconf, after);
	check(strcmp(after, shipped) == 0, "nothing written by a user");

	/* Every word for on and off is saved as on and off. */
	user = 0;
	for (index = 0; index < 4; index++) {
		expect(WORDS("getty_console", "set", "swap_ctrl_caps", off_words[index]), 0,
		    "OK set getty_console swap_ctrl_caps off\n" TAKES_EFFECT("getty_console"), "", off_words[index]);
		expect_line("      swap_ctrl_caps: off\n", "off is saved");
		expect(WORDS("getty_console", "set", "swap_ctrl_caps", on_words[index]), 0, done, "", on_words[index]);
		expect_line("      swap_ctrl_caps: on\n", "on is saved");
	}
	user = 1000;
	expect(WORDS("getty_console"), 0, one_set, "", "list after set");
	user = 0;

	/* A declared option with no line: unset says so and writes nothing. */
	read_file(rcconf, before);
	expect(WORDS("getty_console", "unset", "swap_alt_super"), 0, "OK unset getty_console swap_alt_super\n", "", "unset without a line");
	read_file(rcconf, after);
	check(strcmp(before, after) == 0, "not written");

	/* Unset puts the default back. */
	expect(WORDS("getty_console", "unset", "swap_ctrl_caps"), 0, "OK unset getty_console swap_ctrl_caps\n" TAKES_EFFECT("getty_console"), "", "unset");
	expect(WORDS("getty_console"), 0, unset, "", "list after unset");

	/* A switch and a text as the shipped file has them. */
	write_file(rcconf, shipped);
	expect(WORDS("networking"), 0,
	    "OPTION  VALUE  FROM  DESCRIPTION\n"
	    "wait    off    set   Wait at boot until the machine has an address it can be reached at\n", "", "networking");
	expect(WORDS("ntpdate"), 0,
	    "OPTION   VALUE  FROM  DESCRIPTION\n"
	    "servers  \"\"     set   The time servers to ask, separated by spaces or commas\n", "", "ntpdate");
	expect(WORDS("networking", "set", "wait", "1"), 0, "OK set networking wait on\n" TAKES_EFFECT("networking"), "", "wait on");
	expect_line("      wait: on\n", "wait is on");

	/* Several words make one value. */
	expect(WORDS("ntpdate", "set", "servers", "a.example", "b.example"), 0,
	    "OK set ntpdate servers \"a.example b.example\"\n" TAKES_EFFECT("ntpdate"), "", "two words");
	expect_line("      servers: \"a.example b.example\"\n", "joined");
	expect(WORDS("ntpdate"), 0,
	    "OPTION   VALUE                  FROM  DESCRIPTION\n"
	    "servers  \"a.example b.example\"  set   The time servers to ask, separated by spaces or commas\n", "", "ntpdate set");
	expect(WORDS("ntpdate", "set", "servers", ""), 0, "OK set ntpdate servers \"\"\n" TAKES_EFFECT("ntpdate"), "", "empty");
	expect_line("      servers: \"\"\n", "empty is saved");

	/* A value from the defaults is a default, and unset goes back to it. */
	(void)snprintf(defaults, sizeof(defaults), "%s/defaults", work);
	write_file(defaults, "version: 1\nservices:\n  getty_console:\n    enabled: true\n    settings:\n      swap_alt_super: true\n");
	write_file(rcconf, shipped);
	expect(WORDS("getty_console"), 0,
	    "OPTION          VALUE  FROM     DESCRIPTION\n"
	    "swap_ctrl_caps  off    default  Swap the left Ctrl and Caps Lock keys of the text console\n"
	    "swap_alt_super  on     default  Swap the Alt and Super keys of the text console\n", "", "from the defaults");
	(void)snprintf(defaults, sizeof(defaults), "%s", SHIPPED_DEFAULTS);

	/* A setting that is no option is listed, and can be taken out. */
	write_file(rcconf, "version: 1\nhostname: h\nservices:\n  getty_console:\n    enabled: true\n    settings:\n"
	    "      swap_ctl_caps: on\n      swap_alt_super: maybe\n");
	expect(WORDS("getty_console"), 0,
	    "OPTION          VALUE  FROM     DESCRIPTION\n"
	    "swap_ctrl_caps  off    default  Swap the left Ctrl and Caps Lock keys of the text console\n"
	    "swap_alt_super  maybe  set      Swap the Alt and Super keys of the text console\n"
	    "swap_ctl_caps   on     set      (not an option of this service)\n", "", "a misspelt name");
	expect(WORDS("getty_console", "unset", "swap_ctl_caps"), 0, "OK unset getty_console swap_ctl_caps\n" TAKES_EFFECT("getty_console"), "", "take it out");
	read_file(rcconf, text);
	check(strstr(text, "swap_ctl_caps") == NULL, "it is gone");

	/* A service without options. */
	expect(WORDS("syslogd"), 0, "syslogd has no options\n", "", "no options");
}

/* What the command refuses. */
static void
refusals(
	void)
{
	static const char cannot[] = "service: servers: the value cannot be written in /etc/rc.conf\n";
	char path[1024];
	char error[1200];
	char text[TEXT_CAPACITY];
	char longest[600];

	user = 0;
	write_file(rcconf, shipped);

	expect(WORDS("getty_console", "set", "nothing", "on"), 1, "",
	    "service: getty_console has no option nothing; \"service option getty_console list\" shows them\n", "an undeclared option");
	expect(WORDS("getty_console", "unset", "nothing"), 1, "",
	    "service: getty_console has no option nothing; \"service option getty_console list\" shows them\n", "unset what is nowhere");
	expect(WORDS("getty_console", "set", "swap_ctrl_caps", "maybe"), 1, "", "service: swap_ctrl_caps is on or off\n", "another word");
	expect(WORDS("getty_console", "set", "swap_ctrl_caps", "on", "off"), 1, "", "service: swap_ctrl_caps is on or off\n", "two words for a switch");
	expect(WORDS("ntpdate", "set", "servers", "'\""), 1, "", cannot, "both quotes");
	expect(WORDS("ntpdate", "set", "servers", "a\tb"), 1, "", cannot, "a tab");
	memset(longest, 'a', 512);
	longest[512] = '\0';
	expect(WORDS("ntpdate", "set", "servers", longest), 1, "", cannot, "512 bytes");
	longest[300] = '\0';
	expect(WORDS("ntpdate", "set", "servers", longest, longest), 1, "", cannot, "two that do not fit together");
	read_file(rcconf, text);
	check(strcmp(text, shipped) == 0, "nothing was written");

	expect(WORDS("nosuch"), 1, "", "service: invalid or missing definition for nosuch: No such file or directory\n", "no definition");

	/* The grammar. */
	check(run((const char *const[]){ "option", NULL }) == 2 && strstr(errors, "usage:") != NULL, "no name");
	check(run(WORDS("ntpdate", "frob")) == 2 && strstr(errors, "usage:") != NULL, "another verb");
	check(run(WORDS("ntpdate", "set", "servers")) == 2 && strstr(errors, "usage:") != NULL, "no value");
	check(run(WORDS("ntpdate", "unset")) == 2 && strstr(errors, "usage:") != NULL, "no option");
	check(run(WORDS("ntpdate", "unset", "servers", "x")) == 2, "a word too many");
	check(run(WORDS("ntpdate", "list", "x")) == 2, "a word after list");
	check(run(WORDS("../x")) == 2, "a bad service name");
	check(run(WORDS("ntpdate", "set", "a.b", "x")) == 2, "a bad option name");

	/* A configuration that cannot be read. */
	(void)snprintf(path, sizeof(path), "%s", rcconf);
	(void)snprintf(rcconf, sizeof(rcconf), "%s/none", work);
	(void)snprintf(error, sizeof(error), "service: cannot read %s: No such file or directory\n", rcconf);
	expect(WORDS("ntpdate"), 1, "", error, "cannot read");
	(void)snprintf(error, sizeof(error), "service: cannot update %s: No such file or directory\n", rcconf);
	expect(WORDS("ntpdate", "set", "servers", "x"), 1, "", error, "cannot update");
	(void)snprintf(rcconf, sizeof(rcconf), "%s", path);
}

/* Which declarations are read and which are broken. */
static void
declarations(
	void)
{
	static const struct {
		const char *text;
		int error;
	} cases[] = {
		{ "options=a\noption-a=switch on It\n", 0 },
		{ "options=a\noption-a=text It is\n", 0 },
		{ "options= a , b\noption-a=text A\noption-b=text B\n", 0 },
		{ "command=/bin/true\n", ENOENT },
		{ "options=b\noption-b=text B\n", ENOENT },
		{ "options=a\n", EINVAL },
		{ "options=a\noption-a=number 1 It\n", EINVAL },
		{ "options=a\noption-a=switch It\n", EINVAL },
		{ "options=a\noption-a=switch on\n", EINVAL },
		{ "options=a\noption-a=text\n", EINVAL },
		{ "options=a,a\noption-a=text A\n", EINVAL },
		{ "options=a,,b\noption-a=text A\noption-b=text B\n", EINVAL },
		{ "options=a.b\n", EINVAL },
		{ "options=a,b,c,d,e,f,g,h,i\n", EINVAL },
		{ "options=a234567890123456789012345678901234567890123456789012345x7\n", EINVAL },
	};
	struct service_option option;
	struct service_option options[RCCONF_SETTING_MAX];
	char path[1024];
	char folder[1000];
	size_t index;
	size_t count;
	int status;

	(void)snprintf(folder, sizeof(folder), "%s/definitions", work);
	(void)snprintf(path, sizeof(path), "%s/x", folder);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		write_file(path, cases[index].text);
		errno = 0;
		status = service_option_find(path, "a", &option);
		if (cases[index].error == 0)
			check(status == 0, cases[index].text);
		else
			check(status != 0 && errno == cases[index].error, cases[index].text);
	}

	/* The order of the list, and a switch's default. */
	write_file(path, "options=b,a\noption-a=switch on A thing\noption-b=text The b\n");
	check(service_option_list(path, options, RCCONF_SETTING_MAX, &count) == 0 && count == 2, "a list");
	check(strcmp(options[0].name, "b") == 0 && options[0].kind == SERVICE_OPTION_TEXT, "b first");
	check(strcmp(options[1].name, "a") == 0 && options[1].kind == SERVICE_OPTION_SWITCH && options[1].on == 1, "a second");
	check(strcmp(options[1].description, "A thing") == 0, "what it does");

	/* The command says that a broken declaration spoils the definition. */
	write_file(path, "command=/bin/true\noptions=a\n");
	directory = folder;
	expect(WORDS("x"), 1, "", "service: invalid or missing definition for x: Invalid argument\n", "a broken declaration");
	directory = SHIPPED_DEFINITIONS;
}

/* What the system's own definitions declare. */
static void
shipped_declarations(
	void)
{
	struct service_option options[RCCONF_SETTING_MAX];
	size_t count;

	check(service_option_list(SHIPPED_DEFINITIONS "/getty_console", options, RCCONF_SETTING_MAX, &count) == 0 && count == 2, "getty_console");
	check(strcmp(options[0].name, "swap_ctrl_caps") == 0 && options[0].kind == SERVICE_OPTION_SWITCH && options[0].on == 0, "swap_ctrl_caps");
	check(strcmp(options[0].description, "Swap the left Ctrl and Caps Lock keys of the text console") == 0, "its description");
	check(strcmp(options[1].name, "swap_alt_super") == 0 && options[1].kind == SERVICE_OPTION_SWITCH && options[1].on == 0, "swap_alt_super");
	check(strcmp(options[1].description, "Swap the Alt and Super keys of the text console") == 0, "its description");
	check(service_option_list(SHIPPED_DEFINITIONS "/networking", options, RCCONF_SETTING_MAX, &count) == 0 && count == 1, "networking");
	check(strcmp(options[0].name, "wait") == 0 && options[0].kind == SERVICE_OPTION_SWITCH && options[0].on == 0, "wait");
	check(strcmp(options[0].description, "Wait at boot until the machine has an address it can be reached at") == 0, "its description");
	check(service_option_list(SHIPPED_DEFINITIONS "/ntpdate", options, RCCONF_SETTING_MAX, &count) == 0 && count == 1, "ntpdate");
	check(strcmp(options[0].name, "servers") == 0 && options[0].kind == SERVICE_OPTION_TEXT, "servers");
	check(strcmp(options[0].description, "The time servers to ask, separated by spaces or commas") == 0, "its description");
}
