/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for terminal's settings tab identity selection (main_page_init
 * in userland/desktop/terminal/main.c): HOME, LOGNAME, USER, and fallback
 * behavior without querying the system account database.
 */

#define main terminal_app_main
#include "userland/desktop/terminal/main.c"
#undef main

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Counts of executed checks and failed checks across all test cases. */
static int test_checks;
static int test_failures;

static void check_condition(int condition, int line, const char *label);
static void check_string(const char *actual, const char *expected, int line, const char *label);
static void set_env_pair(const char *key, const char *value);
static void expected_host(char *buffer, size_t size);
static void test_all_variables_set(const char *host);
static void test_logname_missing(const char *host);
static void test_logname_empty(const char *host);
static void test_both_names_missing(const char *host);
static void test_both_names_empty(const char *host);
static void test_home_missing(void);
static void test_home_empty(void);
static void test_long_logname_truncated(void);

/*
 * Stubs for external symbols referenced by other functions in terminal/main.c.
 */
void
terminal_process_connector_init(
	struct terminal_process_connector *process,
	const char *command)
{
	/* Clears the connector and keeps the command pointer. */
	memset(process, 0, sizeof(*process));
	process->command = command;
}

/*
 * Stub for direct argv process tab launch.
 */
int
terminal_process_open_argv(
	struct kl_app *app,
	const char *const *argv,
	const char *term_name,
	int ambiguous_wide,
	unsigned columns,
	unsigned rows,
	const char *tab_title,
	char *title,
	size_t size,
	struct terminal_connection **connection)
{
	/* Reports unsupported because this test does not launch processes. */
	(void)app;
	(void)argv;
	(void)term_name;
	(void)ambiguous_wide;
	(void)columns;
	(void)rows;
	(void)tab_title;
	(void)title;
	(void)size;
	(void)connection;
	return ENOTSUP;
}

/*
 * Stub for the terminal main run loop.
 */
int
terminal_run(
	const struct terminal_run_options *options,
	struct terminal_run_result *result)
{
	/* Reports unsupported because this test does not open a window. */
	(void)options;
	(void)result;
	return -1;
}

/*
 * Stub for launching another application window.
 */
int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	/* Reports unsupported because this test does not launch programs. */
	(void)app;
	(void)options;
	return ENOTSUP;
}

/*
 * Stub for opening desktop settings.
 */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	/* Reports no settings store in this host test. */
	(void)display;
	(void)app;
	errno = ENOENT;
	return NULL;
}

/*
 * Stub for closing desktop settings.
 */
void
kl_settings_close(
	struct kl_settings *settings)
{
	/* Nothing to release. */
	(void)settings;
}

/*
 * Stub for reading a string setting.
 */
int
kl_settings_get(
	const struct kl_settings *settings,
	const char *key,
	char *value,
	size_t size,
	unsigned *flags)
{
	/* Reports no setting found. */
	(void)settings;
	(void)key;
	(void)value;
	(void)size;
	(void)flags;
	return ENOENT;
}

/*
 * Stub for reading an integer setting.
 */
int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	/* Returns the caller's fallback value. */
	(void)settings;
	(void)key;
	return fallback;
}

/*
 * Stub for writing a string setting.
 */
int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	/* Reports unsupported in this host test. */
	(void)settings;
	(void)key;
	(void)value;
	(void)request;
	return ENOTSUP;
}

/*
 * Stub for resetting a setting to its default.
 */
int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	/* Reports unsupported in this host test. */
	(void)settings;
	(void)key;
	(void)request;
	return ENOTSUP;
}

/*
 * Stub for opening a terminal font.
 */
int
terminal_font_open(
	struct terminal_font *font,
	const char *path,
	const char *companion,
	unsigned pixels)
{
	/* Reports unsupported in this host test. */
	(void)font;
	(void)path;
	(void)companion;
	(void)pixels;
	return ENOTSUP;
}

/*
 * Stub for closing a terminal font.
 */
void
terminal_font_close(
	struct terminal_font *font)
{
	/* Nothing to release. */
	(void)font;
}

/*
 * Stub for scanning Host entries in ssh_config.
 */
int
ssh_config_hosts(
	const char *text,
	size_t size,
	ssh_config_host_handler host,
	void *data,
	char *error)
{
	/* Reports no hosts found. */
	(void)text;
	(void)size;
	(void)host;
	(void)data;
	(void)error;
	return 0;
}

/*
 * Stub for initializing an ssh_config structure.
 */
void
ssh_config_init(
	struct ssh_config *config)
{
	/* Clears the structure. */
	memset(config, 0, sizeof(*config));
}

/*
 * Stub for parsing ssh_config text.
 */
int
ssh_config_parse(
	struct ssh_config *config,
	const char *text,
	size_t size,
	const char *host,
	char *error)
{
	/* Reports valid configuration. */
	(void)config;
	(void)text;
	(void)size;
	(void)host;
	(void)error;
	return 0;
}

/*
 * Runs all environment-variable test cases for terminal's settings tab identity.
 */
int
main(void)
{
	char host[256];

	/* Reads the host name expected after '@' in key comments. */
	expected_host(host, sizeof(host));

	/* Exercises all environment combinations and long-name truncation. */
	test_all_variables_set(host);
	test_logname_missing(host);
	test_logname_empty(host);
	test_both_names_missing(host);
	test_both_names_empty(host);
	test_home_missing();
	test_home_empty();
	test_long_logname_truncated();

	/* Reports the total check and failure counts. */
	printf("checks %d, failures %d\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("terminal-page-home: FAIL\n");
		return 1;
	}

	/* Succeeded: all identity cases matched. */
	printf("terminal-page-home: PASS\n");
	return 0;
}

/* Records one boolean check result and prints a failure diagnostic on mismatch. */
static void
check_condition(
	int condition,
	int line,
	const char *label)
{
	/* Tallies the check and reports any failure. */
	test_checks++;
	if (!condition) {
		test_failures++;
		fprintf(stderr, "FAIL line %d: %s\n", line, label);
	}
}

/* Records one string equality check and prints expected vs actual on mismatch. */
static void
check_string(
	const char *actual,
	const char *expected,
	int line,
	const char *label)
{
	int differs;

	/* Compares the two strings and reports both values on failure. */
	test_checks++;
	differs = strcmp(actual, expected);
	if (differs != 0) {
		test_failures++;
		fprintf(stderr, "FAIL line %d (%s): got \"%s\", want \"%s\"\n", line, label, actual, expected);
	}
}

/* Sets key to value in the process environment, or removes it when value is NULL. */
static void
set_env_pair(
	const char *key,
	const char *value)
{
	/* Updates or clears the named environment variable. */
	if (value == NULL) {
		(void)unsetenv(key);
	} else {
		(void)setenv(key, value, 1);
	}
}

/* Reads the local host name with the same fallback to localhost as main_page_init. */
static void
expected_host(
	char *buffer,
	size_t size)
{
	int error;

	/* Uses gethostname, falling back to localhost on failure. */
	error = gethostname(buffer, size);
	if (error != 0)
		(void)snprintf(buffer, size, "%s", "localhost");

	/* Guarantees NUL termination even on truncation. */
	buffer[size - 1U] = '\0';
}

/* Verifies that HOME and LOGNAME take precedence when all three variables are set. */
static void
test_all_variables_set(
	const char *host)
{
	struct terminal_process_connector connector;
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Prepares the environment with a LOGNAME distinct from any system user. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", "keiland_logname_only");
	set_env_pair("USER", "keiland_user_only");

	/* Initializes the settings page state and verifies all derived strings. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "all_set status == 0");
	check_string(main_page.ssh, "/home/keiland-test-home/.ssh", __LINE__, "all_set ssh");
	check_string(main_page.config, "/home/keiland-test-home/.ssh/config", __LINE__, "all_set config");
	check_string(main_page.keys, "/home/keiland-test-home/.ssh/", __LINE__, "all_set keys");
	check_string(main_page.known_hosts, "/home/keiland-test-home/.ssh/known_hosts", __LINE__, "all_set known_hosts");
	(void)snprintf(want_comment, sizeof(want_comment), "keiland_logname_only@%s", host);
	check_string(main_page.comment, want_comment, __LINE__, "all_set comment");
	check_condition(main_page.program.comment == main_page.comment, __LINE__, "all_set program.comment");
}

/* Verifies that USER is used when LOGNAME is unset. */
static void
test_logname_missing(
	const char *host)
{
	struct terminal_process_connector connector;
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Leaves LOGNAME unset while providing HOME and USER. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", NULL);
	set_env_pair("USER", "keiland_user_fallback");

	/* Initializes the settings page and checks that USER appears in comment. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "logname_missing status == 0");
	(void)snprintf(want_comment, sizeof(want_comment), "keiland_user_fallback@%s", host);
	check_string(main_page.comment, want_comment, __LINE__, "logname_missing comment");
}

/* Verifies that USER is used when LOGNAME is empty. */
static void
test_logname_empty(
	const char *host)
{
	struct terminal_process_connector connector;
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Sets LOGNAME to an empty string while providing HOME and USER. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", "");
	set_env_pair("USER", "keiland_user_after_empty");

	/* Initializes the settings page and checks that USER appears in comment. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "logname_empty status == 0");
	(void)snprintf(want_comment, sizeof(want_comment), "keiland_user_after_empty@%s", host);
	check_string(main_page.comment, want_comment, __LINE__, "logname_empty comment");
}

/* Verifies that the fallback "user" is used when both LOGNAME and USER are unset. */
static void
test_both_names_missing(
	const char *host)
{
	struct terminal_process_connector connector;
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Sets HOME only, leaving both LOGNAME and USER unset. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", NULL);
	set_env_pair("USER", NULL);

	/* Initializes the settings page and checks the default comment user name. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "both_missing status == 0");
	(void)snprintf(want_comment, sizeof(want_comment), "user@%s", host);
	check_string(main_page.comment, want_comment, __LINE__, "both_missing comment");
}

/* Verifies that the fallback "user" is used when both LOGNAME and USER are empty. */
static void
test_both_names_empty(
	const char *host)
{
	struct terminal_process_connector connector;
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Sets HOME and sets both LOGNAME and USER to empty strings. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", "");
	set_env_pair("USER", "");

	/* Initializes the settings page and checks the default comment user name. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "both_empty status == 0");
	(void)snprintf(want_comment, sizeof(want_comment), "user@%s", host);
	check_string(main_page.comment, want_comment, __LINE__, "both_empty comment");
}

/* Verifies that ENOENT is returned when HOME is unset. */
static void
test_home_missing(void)
{
	struct terminal_process_connector connector;
	int status;

	/* Leaves HOME unset while setting LOGNAME and USER. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", NULL);
	set_env_pair("LOGNAME", "keiland_logname_only");
	set_env_pair("USER", "keiland_user_only");

	/* Expects ENOENT without falling back to the system account database. */
	status = main_page_init(&connector);
	check_condition(status == ENOENT, __LINE__, "home_missing status == ENOENT");
}

/* Verifies that ENOENT is returned when HOME is empty. */
static void
test_home_empty(void)
{
	struct terminal_process_connector connector;
	int status;

	/* Sets HOME to an empty string while setting LOGNAME and USER. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	set_env_pair("HOME", "");
	set_env_pair("LOGNAME", "keiland_logname_only");
	set_env_pair("USER", "keiland_user_only");

	/* Expects ENOENT without falling back to the system account database. */
	status = main_page_init(&connector);
	check_condition(status == ENOENT, __LINE__, "home_empty status == ENOENT");
}

/* Verifies that an oversized LOGNAME is safely truncated to fit main_page.comment. */
static void
test_long_logname_truncated(void)
{
	struct terminal_process_connector connector;
	char long_name[MAIN_COMMENT_MAX + 64U];
	char want_comment[MAIN_COMMENT_MAX];
	int status;

	/* Builds a LOGNAME longer than the comment buffer. */
	memset(&connector, 0, sizeof(connector));
	memset(&main_page, 0, sizeof(main_page));
	memset(long_name, 'a', sizeof(long_name) - 1U);
	long_name[sizeof(long_name) - 1U] = '\0';
	set_env_pair("HOME", "/home/keiland-test-home");
	set_env_pair("LOGNAME", long_name);
	set_env_pair("USER", "keiland_user_only");

	/* Initializes the settings page and checks bounded truncation. */
	status = main_page_init(&connector);
	check_condition(status == 0, __LINE__, "long_logname status == 0");
	memset(want_comment, 'a', sizeof(want_comment) - 1U);
	want_comment[sizeof(want_comment) - 1U] = '\0';
	check_string(main_page.comment, want_comment, __LINE__, "long_logname comment");
}
