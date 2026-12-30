/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Settings' time zone list (userland/desktop/settings/
 * timezone.c) and time zone copy logic (page-date-time.c): the zones
 * offered, the rule of a zone's name, se_timezone_copy (picked before
 * arrival, picked after arrival, name not in the list, empty), the zone a
 * display language suggests, and the text of an offset.  The names offered
 * are also run through the test the Chromium wrapper applies, so that a
 * name Settings offers is always one that reaches Chromium.
 *
 * Build and run, from the top of the tree:
 *   sh tests/settings-timezone-host-test.sh
 *
 * The expected values are worked out by hand: the standard offsets are the
 * zones' own (Tokyo UTC+9, Kolkata UTC+5:30, New York UTC-5, Honolulu UTC-10,
 * Auckland UTC+12), and a region holds the zones the list names for it
 * (Asia 9, Europe 6, Americas 9, Oceania 3, Africa 2, UTC 1).  The last line
 * is "PASS" or "FAIL".
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of checks that failed, and of those that ran. */
static int failures;
static int checks;

/* Stand-in desktop time zone state for se_timezone_copy tests. */
static int stub_tz_error;
static char stub_tz_name[128];

static void check(int condition, const char *what);
static int wrapper_takes(const char *name);
static void test_table(void);
static void test_rule(void);
static void test_copy(void);
static void test_guess(void);
static void test_offset_text(void);
static void test_wrapper(void);

/* Minimal stubs for symbols referenced by page-date-time.c. */
static struct se_palette stub_palette;
const struct se_palette *se_palette = &stub_palette;
void se_log(const char *format, ...) { (void)format; }
void se_users_load(struct se_app *app) { (void)app; }
int se_users_admin_available(const struct se_app *app) { (void)app; return 1; }
void se_machine_want(struct se_app *app, unsigned parts) { (void)app; (void)parts; }
int se_machine_known(const struct se_app *app, unsigned part) { (void)app; (void)part; return 0; }
uint32_t se_machine_ask_now(struct se_app *app, unsigned parts) { (void)app; (void)parts; return 0U; }
int se_card_height(int rows, int has_summary) { (void)rows; (void)has_summary; return 0; }
int se_card_begin(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int height, const char *title, const char *summary) { (void)app; (void)canvas; (void)x; (void)top; (void)width; (void)height; (void)title; (void)summary; return 0; }
int se_row_value(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *label, const char *value, int last) { (void)app; (void)canvas; (void)x; (void)top; (void)width; (void)label; (void)value; (void)last; return 0; }
int se_button_width(struct se_app *app, const char *label) { (void)app; (void)label; return 0; }
int se_button_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int primary, int enabled, int index) { (void)app; (void)canvas; (void)x; (void)y; (void)label; (void)primary; (void)enabled; (void)index; return 0; }
void se_toggle_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int on, int enabled, int index) { (void)app; (void)canvas; (void)x; (void)y; (void)on; (void)enabled; (void)index; }
const char *kl_tr(const char *text) { return text; }
void kl_text_metrics(struct kl_text *text, unsigned pixels, struct kl_text_line *line) { (void)text; (void)pixels; memset(line, 0, sizeof(*line)); }
int kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int y, const char *s, unsigned pixels, int bold, int width, kl_color color) { (void)text; (void)canvas; (void)x; (void)y; (void)s; (void)pixels; (void)bold; (void)width; (void)color; return 0; }
int kl_process_start_admin(struct kl_app *app, struct kl_system *system, const struct kl_admin_options *options, struct kl_process **process) { (void)app; (void)system; (void)options; (void)process; return ENOTSUP; }
int kl_process_write(struct kl_process *process, const void *bytes, size_t size, size_t *written) { (void)process; (void)bytes; (void)size; (void)written; return ENOTSUP; }
int kl_process_close_input(struct kl_process *process) { (void)process; return 0; }
int kl_process_read_line(struct kl_process *process, unsigned stream, char *line, size_t size) { (void)process; (void)stream; (void)line; (void)size; return 0; }
unsigned kl_process_exit(const struct kl_process *process, int *code) { (void)process; if (code != NULL) *code = 0; return KL_PROCESS_RUNNING; }
void kl_process_close(struct kl_process *process) { (void)process; }

int
kl_system_machine_time_zone(
	const struct kl_system *system,
	char *name,
	size_t size)
{
	size_t length;

	(void)system;
	if (name == NULL || size == 0U)
		return EINVAL;
	if (stub_tz_error != 0) {
		name[0] = '\0';
		return stub_tz_error;
	}
	length = strlen(stub_tz_name);
	if (length + 1U > size) {
		name[0] = '\0';
		return ERANGE;
	}
	memcpy(name, stub_tz_name, length + 1U);
	return 0;
}

/* Counts one check, and reports it when it failed. */
static void
check(
	int condition,
	const char *what)
{
	/* One more check ran. */
	checks++;

	/* A failed check is printed and counted. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Reports whether the Chromium wrapper's check takes a name: the same
 * case patterns as www/chromium/files/chromium.sh.in, run by sh.
 */
static int
wrapper_takes(
	const char *name)
{
	char command[256];
	int status;

	/* The wrapper's patterns: empty, absolute, a byte outside the four marks, or "..", are refused. */
	(void)snprintf(command, sizeof(command),
		       "sh -c 'case \"$1\" in \"\" | /* | *[!A-Za-z0-9/_+-]* | *..*) exit 1 ;; *) exit 0 ;; esac' sh '%s'",
		       name);
	status = system(command);

	/* Succeeded: 1 when sh exited 0. */
	if (status == 0)
		return 1;
	return 0;
}

/* The list, by hand. */
static void
test_table(void)
{
	int counts[SE_TIMEZONE_REGIONS];
	int previous_region;
	int i;
	int j;
	int index;

	/* Every region's count, worked out from the list the design names. */
	memset(counts, 0, sizeof(counts));
	previous_region = 0;
	for (i = 0; i < SE_TIMEZONES; i++) {
		check(se_timezone_zones[i].region >= 0 && se_timezone_zones[i].region < SE_TIMEZONE_REGIONS, "a zone's region is a region");
		check(se_timezone_zones[i].region >= previous_region, "the zones are grouped in the regions' order");
		previous_region = se_timezone_zones[i].region;
		if (se_timezone_zones[i].region >= 0 && se_timezone_zones[i].region < SE_TIMEZONE_REGIONS)
			counts[se_timezone_zones[i].region]++;
	}
	check(counts[SE_TIMEZONE_ASIA] == 9, "Asia has 9 zones");
	check(counts[SE_TIMEZONE_EUROPE] == 6, "Europe has 6 zones");
	check(counts[SE_TIMEZONE_AMERICAS] == 9, "the Americas have 9 zones");
	check(counts[SE_TIMEZONE_OCEANIA] == 3, "Oceania has 3 zones");
	check(counts[SE_TIMEZONE_AFRICA] == 2, "Africa has 2 zones");
	check(counts[SE_TIMEZONE_UTC] == 1, "UTC has 1 zone");

	/* No region has more rows than a card shows. */
	for (i = 0; i < SE_TIMEZONE_REGIONS; i++)
		check(counts[i] <= SE_TIMEZONE_ROWS_MAX, "a region has at most 10 rows");

	/* Every name passes the rule, has a city, and is offered once. */
	for (i = 0; i < SE_TIMEZONES; i++) {
		check(se_timezone_valid(se_timezone_zones[i].name) == 1, "every name offered passes the rule");
		check(se_timezone_zones[i].city != NULL && se_timezone_zones[i].city[0] != '\0', "every zone has a city");
		check(se_timezone_zones[i].offset >= -720 && se_timezone_zones[i].offset <= 840, "an offset is between UTC-12 and UTC+14");
		check(se_timezone_zones[i].offset % 15 == 0, "an offset is a multiple of 15 minutes");
		for (j = i + 1; j < SE_TIMEZONES; j++)
			check(strcmp(se_timezone_zones[i].name, se_timezone_zones[j].name) != 0, "no name is offered twice");
	}

	/* Standard offsets worked out by hand. */
	index = se_timezone_find("Asia/Tokyo");
	check(index >= 0 && se_timezone_zones[index].offset == 540, "Tokyo is UTC+9");
	index = se_timezone_find("Asia/Kolkata");
	check(index >= 0 && se_timezone_zones[index].offset == 330, "Kolkata is UTC+5:30");
	index = se_timezone_find("America/New_York");
	check(index >= 0 && se_timezone_zones[index].offset == -300, "New York is UTC-5");
	index = se_timezone_find("Pacific/Honolulu");
	check(index >= 0 && se_timezone_zones[index].offset == -600, "Honolulu is UTC-10");
	index = se_timezone_find("Pacific/Auckland");
	check(index >= 0 && se_timezone_zones[index].offset == 720, "Auckland is UTC+12");
	index = se_timezone_find("UTC");
	check(index >= 0 && se_timezone_zones[index].offset == 0, "UTC is UTC+0");
	check(index >= 0 && se_timezone_zones[index].region == SE_TIMEZONE_UTC, "UTC is in the UTC region");
	check(se_timezone_find("Asia/Nowhere") == -1, "a name not offered is not found");
	check(se_timezone_find("") == -1, "an empty name is not found");
}

/* The rule of the name, by hand. */
static void
test_rule(void)
{
	char sixty_four[66];
	char sixty_five[67];

	/* Names the zone database uses. */
	check(se_timezone_valid("Asia/Tokyo") == 1, "Asia/Tokyo valid");
	check(se_timezone_valid("UTC") == 1, "UTC valid");
	check(se_timezone_valid("America/Argentina/Buenos_Aires") == 1, "three components valid");
	check(se_timezone_valid("Etc/GMT+9") == 1, "a plus sign valid");
	check(se_timezone_valid("Etc/GMT-14") == 1, "a minus sign valid");

	/* Names the rule refuses. */
	check(se_timezone_valid("") == 0, "empty refused");
	check(se_timezone_valid("/etc/passwd") == 0, "an absolute path refused");
	check(se_timezone_valid("-x") == 0, "a leading minus refused");
	check(se_timezone_valid("../x") == 0, "a parent step refused");
	check(se_timezone_valid("a..b") == 0, "two dots refused");
	check(se_timezone_valid("Asia//Tokyo") == 0, "an empty component refused");
	check(se_timezone_valid("Asia Tokyo") == 0, "a space refused");
	check(se_timezone_valid("Asia/Tokyo\n") == 0, "a line end refused");
	check(se_timezone_valid("Asia/T\xc3\xb6ky\xc3\xb6") == 0, "a byte above 127 refused");

	/* 64 bytes are taken and 65 are not. */
	memset(sixty_four, 'a', 64U);
	sixty_four[64] = '\0';
	check(se_timezone_valid(sixty_four) == 1, "64 bytes valid");
	memset(sixty_five, 'a', 65U);
	sixty_five[65] = '\0';
	check(se_timezone_valid(sixty_five) == 0, "65 bytes refused");
}

/* Copying the time zone from the desktop answer. */
static void
test_copy(void)
{
	static struct se_app app;
	int tokyo;
	int london;
	int paris;
	int new_york;
	int seoul;
	int utc;

	tokyo = se_timezone_find("Asia/Tokyo");
	london = se_timezone_find("Europe/London");
	paris = se_timezone_find("Europe/Paris");
	new_york = se_timezone_find("America/New_York");
	seoul = se_timezone_find("Asia/Seoul");
	utc = se_timezone_find("UTC");

	/* 1. Empty time zone offers the display language's suggestion. */
	memset(&app, 0, sizeof(app));
	app.look.ui_language = 1;
	stub_tz_error = 0;
	stub_tz_name[0] = '\0';
	se_timezone_copy(&app);
	check(app.zone.now[0] == '\0' && app.zone.chosen == tokyo && app.zone.region == SE_TIMEZONE_ASIA,
	      "empty zone suggests Japanese language zone");

	memset(&app, 0, sizeof(app));
	app.look.ui_language = 0;
	stub_tz_error = 0;
	stub_tz_name[0] = '\0';
	se_timezone_copy(&app);
	check(app.zone.now[0] == '\0' && app.zone.chosen == utc && app.zone.region == SE_TIMEZONE_UTC,
	      "empty zone suggests English language zone");

	/* 2. A valid zone not in the offered list keeps now and chooses none. */
	memset(&app, 0, sizeof(app));
	stub_tz_error = 0;
	(void)snprintf(stub_tz_name, sizeof(stub_tz_name), "%s", "America/Argentina/Buenos_Aires");
	se_timezone_copy(&app);
	check(strcmp(app.zone.now, "America/Argentina/Buenos_Aires") == 0 &&
	      app.zone.chosen == -1 && app.zone.region == SE_TIMEZONE_ASIA,
	      "unlisted zone sets now and leaves chosen unset");

	/* 3. Picked after arrival: initial answer selects it, later user pick stays when another answer arrives. */
	memset(&app, 0, sizeof(app));
	stub_tz_error = 0;
	(void)snprintf(stub_tz_name, sizeof(stub_tz_name), "%s", "Europe/London");
	se_timezone_copy(&app);
	check(strcmp(app.zone.now, "Europe/London") == 0 &&
	      app.zone.chosen == london && app.zone.region == SE_TIMEZONE_EUROPE &&
	      app.zone.picked == 0,
	      "initial answer selects offered zone");
	se_timezone_press(&app, 10 + new_york);
	check(app.zone.chosen == new_york && app.zone.picked == 1, "picking a row sets picked");
	(void)snprintf(stub_tz_name, sizeof(stub_tz_name), "%s", "Europe/Paris");
	se_timezone_copy(&app);
	check(strcmp(app.zone.now, "Europe/Paris") == 0 &&
	      app.zone.chosen == new_york,
	      "picked after arrival keeps user choice while updating now");

	/* 4. Picked before arrival: answer updates now without overwriting user pick. */
	memset(&app, 0, sizeof(app));
	se_timezone_press(&app, 10 + seoul);
	check(app.zone.chosen == seoul && app.zone.picked == 1, "pre-arrival pick recorded");
	stub_tz_error = 0;
	(void)snprintf(stub_tz_name, sizeof(stub_tz_name), "%s", "Europe/Paris");
	se_timezone_copy(&app);
	check(strcmp(app.zone.now, "Europe/Paris") == 0 &&
	      app.zone.chosen == seoul && app.zone.region != SE_TIMEZONE_EUROPE,
	      "picked before arrival keeps user choice when answer arrives");
	check(paris >= 0, "Paris is offered");

	/* 5. Invalid name is treated as unset, and ENOENT leaves state untouched. */
	memset(&app, 0, sizeof(app));
	app.look.ui_language = 0;
	stub_tz_error = 0;
	(void)snprintf(stub_tz_name, sizeof(stub_tz_name), "%s", "../bad");
	se_timezone_copy(&app);
	check(app.zone.now[0] == '\0' && app.zone.chosen == utc, "invalid name treated as unset");

	(void)snprintf(app.zone.now, sizeof(app.zone.now), "%s", "Asia/Tokyo");
	stub_tz_error = ENOENT;
	se_timezone_copy(&app);
	check(strcmp(app.zone.now, "Asia/Tokyo") == 0, "ENOENT leaves zone untouched");
}

/* The zone each display language suggests. */
static void
test_guess(void)
{
	/* ui.language's six: English, Japanese, French, Spanish, German, Chinese. */
	check(strcmp(se_timezone_guess(0), "UTC") == 0, "English suggests UTC");
	check(strcmp(se_timezone_guess(1), "Asia/Tokyo") == 0, "Japanese suggests Tokyo");
	check(strcmp(se_timezone_guess(2), "Europe/Paris") == 0, "French suggests Paris");
	check(strcmp(se_timezone_guess(3), "Europe/Madrid") == 0, "Spanish suggests Madrid");
	check(strcmp(se_timezone_guess(4), "Europe/Berlin") == 0, "German suggests Berlin");
	check(strcmp(se_timezone_guess(5), "Asia/Shanghai") == 0, "Chinese suggests Shanghai");

	/* Anything else is UTC. */
	check(strcmp(se_timezone_guess(-1), "UTC") == 0, "a negative number suggests UTC");
	check(strcmp(se_timezone_guess(6), "UTC") == 0, "an unknown number suggests UTC");

	/* Every suggestion is offered. */
	check(se_timezone_find(se_timezone_guess(1)) >= 0, "a suggestion is in the list");
	check(se_timezone_find(se_timezone_guess(5)) >= 0, "a suggestion is in the list (Chinese)");
}

/* The text of an offset. */
static void
test_offset_text(void)
{
	char text[16];
	char small[5];

	/* East, west, a half hour, none, and a half hour west. */
	se_timezone_offset_text(540, text, sizeof(text));
	check(strcmp(text, "UTC+09:00") == 0, "+540 is UTC+09:00");
	se_timezone_offset_text(-300, text, sizeof(text));
	check(strcmp(text, "UTC-05:00") == 0, "-300 is UTC-05:00");
	se_timezone_offset_text(330, text, sizeof(text));
	check(strcmp(text, "UTC+05:30") == 0, "+330 is UTC+05:30");
	se_timezone_offset_text(0, text, sizeof(text));
	check(strcmp(text, "UTC+00:00") == 0, "0 is UTC+00:00");
	se_timezone_offset_text(-570, text, sizeof(text));
	check(strcmp(text, "UTC-09:30") == 0, "-570 is UTC-09:30");
	se_timezone_offset_text(720, text, sizeof(text));
	check(strcmp(text, "UTC+12:00") == 0, "+720 is UTC+12:00");

	/* A room too small is cut and ended. */
	se_timezone_offset_text(540, small, sizeof(small));
	check(strcmp(small, "UTC+") == 0, "a small room is cut and ended");
}

/* The Chromium wrapper's test. */
static void
test_wrapper(void)
{
	int i;

	/* Every name offered reaches Chromium. */
	for (i = 0; i < SE_TIMEZONES; i++)
		check(wrapper_takes(se_timezone_zones[i].name) == 1, "the Chromium wrapper takes every name offered");

	/* The wrapper's test itself refuses what the rule refuses (the test is not vacuous). */
	check(wrapper_takes("../x") == 0, "the wrapper refuses a parent step");
	check(wrapper_takes("Asia Tokyo") == 0, "the wrapper refuses a space");
}

/* Runs every case. */
int
main(void)
{
	/* Every group of checks. */
	test_table();
	test_rule();
	test_copy();
	test_guess();
	test_offset_text();
	test_wrapper();

	/* The result. */
	if (failures != 0) {
		printf("settings-timezone-host-test: %d of %d checks FAILED\n", failures, checks);
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("settings-timezone-host-test: %d checks\n", checks);
	printf("PASS\n");
	return 0;
}
