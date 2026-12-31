/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Date & Time page: a card with the date and the time now, and the Time
 * zone card the Welcome shares with it:
 *
 *   Now        the zone reported by the desktop (KL_MACHINE_TIME_ZONE,
 *              asked through machine.c), or "Not set (UTC)".
 *   Regions    one button a region (Asia, Europe, Americas, Oceania, Africa
 *              and UTC); the zones of the region chosen are listed below.
 *   Zones      one row a zone: the city in the language of the desktop, its
 *              standard offset from UTC, and a switch.  A row only chooses;
 *              nothing is written until Apply.
 *   Apply      for an administrator only.  The desktop asks the person at
 *              the screen in its own dialog (the system-timezone admin
 *              action, wheel consent), and account-admin, run as root after
 *              the person allowed it, updates the system time zone.
 *
 * Before the system has a zone, the zone the display language suggests is
 * the one chosen, so that a person only has to press Apply.  A person who
 * is not an administrator sees the zone now and who may change it.
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The hit indices of the card's controls: the region buttons, the zone rows' switches (by zone number), and Apply. */
#define TIMEZONE_REGION_FIRST	1
#define TIMEZONE_ROW_FIRST	10
#define TIMEZONE_APPLY		60

/* The card's margin, the space between cards, the heights of a region's row and a zone's row, the button's height, and the text sizes. */
#define TIMEZONE_PAD		18
#define TIMEZONE_GAP		14
#define TIMEZONE_REGION_ROW	40
#define TIMEZONE_ROW		48
#define TIMEZONE_BUTTON		32
#define TIMEZONE_TEXT_TITLE	15U
#define TIMEZONE_TEXT_SMALL	13U

/* Where the current value starts in the card, and the width a switch takes at the right. */
#define TIMEZONE_FIELD_X	200
#define TIMEZONE_SWITCH		44

/* The room for the zone now as text: a city, its offset, and the brackets. */
#define TIMEZONE_NOW_TEXT	128

static int clock_draw_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int timezone_draw_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int timezone_regions_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int width, int draw);
static int timezone_region_count(int region);
static const char *timezone_region_name(int region);
static void timezone_load(struct se_app *app);
static void timezone_choose(struct se_app *app);
static void timezone_now_text(const struct se_app *app, char *text, size_t size);
static int timezone_ready(const struct se_app *app);
static void timezone_apply(struct se_app *app);
static const char *timezone_saying(const char *answer);

/*
 * Draws the Date & Time page's cards from a top edge; returns the edge
 * below them.
 */
int
se_date_time_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	int bottom;

	/* The date and the time now, then the zone they are in. */
	bottom = clock_draw_card(app, canvas, x, top, width);
	bottom = se_timezone_draw(app, canvas, x, bottom + TIMEZONE_GAP, width);

	/* The edge below the cards. */
	return bottom;
}

/*
 * Carries out a click on the Date & Time page.
 */
void
se_date_time_press(
	struct se_app *app,
	int index)
{
	/* The page's only controls are the Time zone card's. */
	se_timezone_press(app, index);
}

/*
 * Draws the Time zone card from a top edge, in a column (x, width), for
 * the page and for the Welcome; returns the edge below it.  It is the
 * card an administrator changes the zone in, or the zone and who may
 * change it for anyone else.
 */
int
se_timezone_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	int bottom;

	/* Whether the user is an administrator (the users asked of the desktop, as the Users page asks them). */
	se_users_load(app);

	/* The zone now, read from the file the first time and after a change. */
	timezone_load(app);

	/* The card. */
	bottom = timezone_draw_card(app, canvas, x, top, width);

	/* The edge below the card. */
	return bottom;
}

/*
 * Carries out a click on one of the Time zone card's controls: a region's
 * button (that region's zones are listed), a zone's switch (that zone is
 * chosen), or Apply.
 */
void
se_timezone_press(
	struct se_app *app,
	int index)
{
	struct se_timezone *zone;
	int ready;
	int admin;

	/* Only an administrator changes the zone; the card shows no control to anyone else. */
	admin = se_users_admin_available(app);
	if (!admin)
		return;

	/* A region's button lists that region's zones. */
	zone = &app->zone;
	if (index >= TIMEZONE_REGION_FIRST && index < TIMEZONE_REGION_FIRST + SE_TIMEZONE_REGIONS) {
		zone->region = index - TIMEZONE_REGION_FIRST;
		app->dirty = 1;
		return;
	}

	/* A zone's switch chooses it, marks a user pick, and drops the last answer. */
	if (index >= TIMEZONE_ROW_FIRST && index < TIMEZONE_ROW_FIRST + SE_TIMEZONES) {
		zone->chosen = index - TIMEZONE_ROW_FIRST;
		zone->picked = 1;
		zone->message[0] = '\0';
		app->dirty = 1;
		return;
	}

	/* Apply, when a change is chosen. */
	if (index == TIMEZONE_APPLY) {
		ready = timezone_ready(app);
		if (ready)
			timezone_apply(app);
		app->dirty = 1;
	}
}

/*
 * Takes the output and the end of the admin action's process when it is
 * the card's, and says how the change went.
 */
void
se_timezone_process_event(
	struct se_app *app,
	struct kl_process *process,
	unsigned ready)
{
	struct se_timezone *zone;
	const char *answer;
	char line[128];
	unsigned exit_kind;
	int exit_code;
	int more;
	int same;

	/* Only the process the card started. */
	zone = &app->zone;
	if (zone->proc == NULL || process != zone->proc)
		return;

	/* The answer line account-admin wrote; the last non-empty line is the answer. */
	if ((ready & KL_PROCESS_READY_OUTPUT) != 0U) {
		more = kl_process_read_line(process, KL_PROCESS_OUTPUT, line, sizeof(line));
		while (more != 0) {
			if (line[0] != '\0')
				(void)snprintf(zone->answer, sizeof(zone->answer), "%s", line);
			more = kl_process_read_line(process, KL_PROCESS_OUTPUT, line, sizeof(line));
		}
	}

	/* The error stream is read to the end and not shown. */
	if ((ready & KL_PROCESS_READY_ERROR) != 0U) {
		more = kl_process_read_line(process, KL_PROCESS_ERROR, line, sizeof(line));
		while (more != 0)
			more = kl_process_read_line(process, KL_PROCESS_ERROR, line, sizeof(line));
	}

	/* Nothing more until the process ends. */
	if ((ready & KL_PROCESS_READY_EXIT) == 0U)
		return;

	/* The end: made when it exited normally with the answer "ok", refused or failed otherwise. */
	exit_code = 0;
	exit_kind = kl_process_exit(process, &exit_code);
	same = strcmp(zone->answer, "ok");
	if (exit_kind == KL_PROCESS_EXITED && exit_code == 0 && same == 0) {
		(void)snprintf(zone->message, sizeof(zone->message), "%s", kl_tr("The time zone was changed. Programs started from now on use it."));
		zone->message_bad = 0;
		(void)se_machine_ask_now(app, KL_MACHINE_TIME_ZONE);
		se_log("TIMEZONE result ok");
	} else {
		(void)snprintf(zone->message, sizeof(zone->message), "%s", timezone_saying(zone->answer));
		zone->message_bad = 1;
		answer = zone->answer;
		if (answer[0] == '\0')
			answer = "failed";
		se_log("TIMEZONE result %s", answer);
	}

	/* The process is done with. */
	kl_process_close(zone->proc);
	zone->proc = NULL;
	app->dirty = 1;
}

/*
 * Copies the system's time zone from the desktop's last answer.  Updates
 * the card's chosen zone and region only while the user has not picked a
 * row yet.
 */
void
se_timezone_copy(
	struct se_app *app)
{
	struct se_timezone *zone;
	char name[SE_TIMEZONE_NAME_MAX + 1];
	int error;
	int valid;

	/* The zone from the desktop; one never answered stays as it was. */
	zone = &app->zone;
	error = kl_system_machine_time_zone(app->system, name, sizeof(name));
	if (error != 0)
		return;

	/* Rejects an invalid non-empty name as unset. */
	if (name[0] != '\0') {
		valid = se_timezone_valid(name);
		if (!valid)
			name[0] = '\0';
	}

	/* Stores the current zone and initializes the selection before a user pick. */
	(void)snprintf(zone->now, sizeof(zone->now), "%s", name);
	zone->loaded = 1;
	if (!zone->picked)
		timezone_choose(app);
}
/*
 * Lets go of the admin action's process when Settings closes.
 */
void
se_timezone_close(
	struct se_app *app)
{
	struct se_timezone *zone;

	/* The process, when a change is under way. */
	zone = &app->zone;
	if (zone->proc != NULL) {
		kl_process_close(zone->proc);
		zone->proc = NULL;
	}
}

/* Draws the card of the date and the time now, in the system's zone (ui.c draws the page again each minute).  Returns the edge below it. */
static int
clock_draw_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct tm *local;
	struct tm parts;
	time_t now;
	char text[32];
	int height;
	int y;

	/* The time now, as this computer's zone tells it; a dash when it cannot be told. */
	now = time(NULL);
	(void)snprintf(text, sizeof(text), "-");
	local = localtime_r(&now, &parts);
	if (local != NULL)
		(void)strftime(text, sizeof(text), "%Y-%m-%d %H:%M", local);

	/* The card and its one row. */
	height = se_card_height(1, 0);
	y = se_card_begin(app, canvas, x, top, width, height, NULL, NULL);
	(void)se_row_value(app, canvas, x, y, width, kl_tr("Date & Time"), text, 1);

	/* The edge below the card. */
	return top + height;
}

/*
 * Draws the card: the zone now, then for an administrator the regions, the
 * zones of the region chosen, Apply and the last answer; for anyone else,
 * who may change it.  Returns the edge below it.
 */
static int
timezone_draw_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_timezone *zone;
	const struct se_timezone_zone *entry;
	struct kl_text_line line;
	char now[TIMEZONE_NOW_TEXT];
	char offset[16];
	const char *saying;
	kl_color ink;
	int administer;
	int region_rows;
	int zone_rows;
	int height;
	int apply;
	int right;
	int y;
	int i;

	/* Whether the user is an administrator, and the room the card needs. */
	zone = &app->zone;
	administer = se_users_admin_available(app);
	region_rows = 0;
	zone_rows = 0;
	if (administer) {
		region_rows = timezone_regions_draw(app, canvas, x, 0, width, 0);
		zone_rows = timezone_region_count(zone->region);
		height = se_card_height(0, 1) + 30 + region_rows * TIMEZONE_REGION_ROW + zone_rows * TIMEZONE_ROW + 60;
	} else {
		height = se_card_height(0, 1) + 30 + 40;
	}

	/* The card with its title. */
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Time zone"), kl_tr("The time zone of this computer, for everyone who uses it."));

	/* The zone now. */
	timezone_now_text(app, now, sizeof(now));
	(void)kl_text_draw_fit(app->text, canvas, x + TIMEZONE_PAD + 2, y + 18, kl_tr("Now"), TIMEZONE_TEXT_SMALL, 0, TIMEZONE_FIELD_X - 30, SE_COLOR_TEXT_SECONDARY);
	(void)kl_text_draw_fit(app->text, canvas, x + TIMEZONE_FIELD_X, y + 18, now, TIMEZONE_TEXT_SMALL, 0, width - TIMEZONE_FIELD_X - 20, SE_COLOR_TEXT);
	y += 30;

	/* Anyone else is told who may change it, and nothing more. */
	if (!administer) {
		(void)kl_text_draw_fit(app->text, canvas, x + TIMEZONE_PAD + 2, y + 18, kl_tr("Only an administrator can change the time zone."), TIMEZONE_TEXT_SMALL, 0, width - 2 * TIMEZONE_PAD, SE_COLOR_TEXT_SECONDARY);
		return top + height;
	}

	/* The region buttons. */
	(void)timezone_regions_draw(app, canvas, x, y, width, 1);
	y += region_rows * TIMEZONE_REGION_ROW;

	/* The zones of the region chosen, one row each: the city, its offset, and a switch (on for the zone chosen). */
	kl_text_metrics(app->text, TIMEZONE_TEXT_TITLE, &line);
	for (i = 0; i < SE_TIMEZONES; i++) {
		entry = &se_timezone_zones[i];
		if (entry->region != zone->region)
			continue;
		se_timezone_offset_text(entry->offset, offset, sizeof(offset));
		(void)kl_text_draw_fit(app->text, canvas, x + TIMEZONE_PAD + 2, y + 10 + line.ascent, kl_tr(entry->city), TIMEZONE_TEXT_TITLE, 1, width / 2 - TIMEZONE_PAD, SE_COLOR_TEXT);
		(void)kl_text_draw_fit(app->text, canvas, x + width / 2, y + 10 + line.ascent, offset, TIMEZONE_TEXT_SMALL, 0, width / 2 - 2 * TIMEZONE_PAD - TIMEZONE_SWITCH, SE_COLOR_TEXT_SECONDARY);
		se_toggle_draw(app, canvas, x + width - TIMEZONE_PAD - TIMEZONE_SWITCH, y + 10, zone->chosen == i, 1, TIMEZONE_ROW_FIRST + i);
		y += TIMEZONE_ROW;
	}

	/* Apply at the right, when a change is chosen. */
	right = x + width - 20;
	apply = se_button_width(app, kl_tr("Apply"));
	(void)se_button_draw(app, canvas, right - apply, y + 4, kl_tr("Apply"), 1, timezone_ready(app), TIMEZONE_APPLY);

	/* The last answer: green when the change was made, red when it was not. */
	ink = SE_COLOR_GOOD;
	if (zone->message_bad)
		ink = SE_COLOR_BAD;
	saying = zone->message;
	if (saying[0] != '\0')
		(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 22, saying, TIMEZONE_TEXT_SMALL, 0, right - apply - x - 40, ink);

	/* The edge below the card. */
	return top + height;
}

/*
 * Lays the region buttons out in rows that fit the card's width, and draws
 * them when draw is not 0, from y (the card's content top).  Returns the
 * number of rows they take.
 */
static int
timezone_regions_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	int width,
	int draw)
{
	const char *label;
	int button_width;
	int left;
	int limit;
	int rows;
	int primary;
	int i;

	/* The buttons run from the card's margin to its other margin, and wrap when the next one does not fit. */
	left = x + TIMEZONE_PAD + 2;
	limit = x + width - TIMEZONE_PAD;
	rows = 1;
	for (i = 0; i < SE_TIMEZONE_REGIONS; i++) {
		label = timezone_region_name(i);
		button_width = se_button_width(app, label);
		if (left + button_width > limit && left > x + TIMEZONE_PAD + 2) {
			left = x + TIMEZONE_PAD + 2;
			rows++;
		}
		if (draw) {
			primary = 0;
			if (app->zone.region == i)
				primary = 1;
			(void)se_button_draw(app, canvas, left, y + (rows - 1) * TIMEZONE_REGION_ROW + (TIMEZONE_REGION_ROW - TIMEZONE_BUTTON) / 2, label, primary, 1, TIMEZONE_REGION_FIRST + i);
		}
		left += button_width + 8;
	}

	/* The rows taken. */
	return rows;
}

/* Counts the zones offered in a region (a region's rows are its zones'). */
static int
timezone_region_count(
	int region)
{
	int count;
	int i;

	/* Each zone of the region. */
	count = 0;
	for (i = 0; i < SE_TIMEZONES; i++) {
		if (se_timezone_zones[i].region == region)
			count++;
	}

	/* The count. */
	return count;
}

/* Gives a region's name in the desktop's language. */
static const char *
timezone_region_name(
	int region)
{
	/* Each region has its own words. */
	switch (region) {
	case SE_TIMEZONE_ASIA:
		return kl_tr("Asia");
	case SE_TIMEZONE_EUROPE:
		return kl_tr("Europe");
	case SE_TIMEZONE_AMERICAS:
		return kl_tr("Americas");
	case SE_TIMEZONE_OCEANIA:
		return kl_tr("Oceania");
	case SE_TIMEZONE_AFRICA:
		return kl_tr("Africa");
	default:
		break;
	}

	/* Coordinated Universal Time is the same in every language. */
	return "UTC";
}

/*
 * Copies the time zone when the desktop already answered, or asks the
 * desktop for it and offers the language's suggestion until it comes.
 */
static void
timezone_load(
	struct se_app *app)
{
	struct se_timezone *zone;
	int known;

	/* Copies once when the answer is already present. */
	zone = &app->zone;
	known = se_machine_known(app, KL_MACHINE_TIME_ZONE);
	if (known) {
		if (!zone->loaded)
			se_timezone_copy(app);
		return;
	}

	/* Not known yet: asks the desktop and offers the suggestion until it arrives. */
	se_machine_want(app, KL_MACHINE_TIME_ZONE);
	if (!zone->loaded) {
		zone->loaded = 1;
		zone->now[0] = '\0';
		if (!zone->picked)
			timezone_choose(app);
	}
}

/* Sets chosen and region from zone->now, or the display language's suggestion when unset. */
static void
timezone_choose(
	struct se_app *app)
{
	struct se_timezone *zone;
	const char *suggested;
	int found;

	/* One that is offered is chosen and its region listed. */
	zone = &app->zone;
	zone->chosen = -1;
	zone->region = SE_TIMEZONE_ASIA;
	found = se_timezone_find(zone->now);
	if (found >= 0) {
		zone->chosen = found;
		zone->region = se_timezone_zones[found].region;
		return;
	}

	/* A system with no zone is offered the display language's suggestion; one with a zone not on the list is offered none. */
	if (zone->now[0] == '\0') {
		suggested = se_timezone_guess(app->look.ui_language);
		found = se_timezone_find(suggested);
		if (found >= 0) {
			zone->chosen = found;
			zone->region = se_timezone_zones[found].region;
		}
	}
}

/*
 * Writes the zone now as text: the city and its offset when it is offered,
 * the name as it is when it is not, or "Not set (UTC)".
 */
static void
timezone_now_text(
	const struct se_app *app,
	char *text,
	size_t size)
{
	const struct se_timezone_zone *entry;
	char offset[16];
	int found;

	/* A system that was never set runs on UTC. */
	if (app->zone.now[0] == '\0') {
		(void)snprintf(text, size, "%s", kl_tr("Not set (UTC)"));
		return;
	}

	/* A zone that is not offered is shown by its name. */
	found = se_timezone_find(app->zone.now);
	if (found < 0) {
		(void)snprintf(text, size, "%s", app->zone.now);
		return;
	}

	/* An offered zone by its city and offset. */
	entry = &se_timezone_zones[found];
	se_timezone_offset_text(entry->offset, offset, sizeof(offset));
	(void)snprintf(text, size, "%s (%s)", kl_tr(entry->city), offset);
}

/* Tells whether Apply can be pressed: a zone chosen that is not the one now, and no change under way. */
static int
timezone_ready(
	const struct se_app *app)
{
	const struct se_timezone *zone;
	int same;

	/* A zone must be chosen. */
	zone = &app->zone;
	if (zone->chosen < 0 || zone->chosen >= SE_TIMEZONES)
		return 0;

	/* Not the zone the system holds already. */
	same = strcmp(se_timezone_zones[zone->chosen].name, zone->now);
	if (same == 0)
		return 0;

	/* No change under way. */
	if (zone->proc != NULL)
		return 0;

	/* Ready. */
	return 1;
}

/*
 * Asks the desktop to set the zone through the system-timezone admin
 * action, which shows the dialog in which the person allows it.
 */
static void
timezone_apply(
	struct se_app *app)
{
	struct se_timezone *zone;
	struct kl_admin_options options;
	const char *name;
	char request[SE_TIMEZONE_NAME_MAX + 32];
	size_t length;
	size_t written;
	int valid;
	int error;

	/* Only when the desktop can run an admin action. */
	zone = &app->zone;
	if (zone->proc != NULL || app->kl_app == NULL || app->system == NULL)
		return;

	/* The name chosen, which the account-admin will refuse when it is not a safe name. */
	name = se_timezone_zones[zone->chosen].name;
	valid = se_timezone_valid(name);
	if (!valid)
		return;

	/* The admin action to run, with the streams the request and the answer go through. */
	memset(&options, 0, sizeof(options));
	options.action = "system-timezone";
	options.streams = KL_PROCESS_INPUT | KL_PROCESS_OUTPUT | KL_PROCESS_ERROR;
	options.window = app->kl_window;
	se_log("TIMEZONE apply zone=%s", name);

	/* The desktop asks the person, and runs account-admin as root when they allow it. */
	error = kl_process_start_admin(app->kl_app, app->system, &options, &zone->proc);
	if (error != 0) {
		(void)snprintf(zone->message, sizeof(zone->message), "%s", kl_tr("The change could not be asked."));
		zone->message_bad = 1;
		se_log("TIMEZONE system errno=%d", error);
		return;
	}

	/* The request: the operation and the zone, the two lines account-admin reads. */
	zone->answer[0] = '\0';
	length = (size_t)snprintf(request, sizeof(request), "system-timezone\n%s\n", name);
	written = 0;
	(void)kl_process_write(zone->proc, request, length, &written);
	kl_process_close_input(zone->proc);

	/* The page says the change is under way. */
	(void)snprintf(zone->message, sizeof(zone->message), "%s", kl_tr("Changing..."));
	zone->message_bad = 0;
}

/* Gives what the card says for account-admin's answer line ("error REASON", or the bare reason). */
static const char *
timezone_saying(
	const char *answer)
{
	const char *reason;
	int same;

	/* The reason without the word that marks an error. */
	reason = answer;
	same = strncmp(answer, "error ", 6U);
	if (same == 0)
		reason = answer + 6;

	/* The one refusal the card knows. */
	same = strcmp(reason, "not-administrator");
	if (same == 0)
		return kl_tr("Only an administrator can change the time zone.");

	/* Any other, and a change the person did not allow. */
	return kl_tr("The change could not be made.");
}
