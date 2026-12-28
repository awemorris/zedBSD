/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Cloud page: the online accounts the user's mail, calendars and files
 * use.
 *
 *   Accounts     one block for each account: its address, its service and
 *                state, Sign in when the service wants it again, Details,
 *                and a switch for each use (Mail, Calendar, Storage).
 *   Add account  one tile for each service that can be added, and where
 *                other mail is added (Mail).
 *
 * The Welcome's Accounts step draws the same accounts card without Details,
 * and under it a card with a row for each service in place of the tiles
 * (se_cloud_welcome_draw); without a network no service can be added there.
 *
 * A switch moves at once and the system is asked to change it; the row
 * waits for the answer (cloud.c).  Tab gives the keyboard to the page's
 * controls, Tab, Shift+Tab and the arrows move among them, Enter and Space
 * press one, and Esc (or Tab past the last) gives the keyboard back.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The page's controls: an account's (CLOUD_ACCOUNT_PARTS each from CLOUD_ACCOUNT_FIRST), the tiles (by service) and the link to Mail. */
#define CLOUD_ACCOUNT_FIRST	100
#define CLOUD_ACCOUNT_PARTS	8
#define CLOUD_PART_DETAILS	3
#define CLOUD_PART_SIGN_IN	4
#define CLOUD_ADD_FIRST		300
#define CLOUD_MAIL		310

/* The most controls the page has. */
#define CLOUD_CONTROLS		(SE_CLOUD_ACCOUNTS * 5U + 5U)

/* The uses a switch stands for (bits 0 to 2). */
#define CLOUD_USES		3U

/* The program that adds other mail. */
#define CLOUD_MAILER		KEILAND_BINDIR "/mailer"

/* A card's margin and title, the space between cards, and an account's parts. */
#define CLOUD_PAD		18
#define CLOUD_TITLE		46
#define CLOUD_GAP		16
#define CLOUD_BADGE		36
#define CLOUD_TEXT_LEFT		(CLOUD_PAD + CLOUD_BADGE + 14)
#define CLOUD_HEAD		62
#define CLOUD_LINE		18
#define CLOUD_SWITCHES		38
#define CLOUD_SWITCH_STEP	30
#define CLOUD_NOTE		22
#define CLOUD_ROW_END		6

/* A row of the Welcome's services, and the room between its words and the button. */
#define CLOUD_ROW		62
#define CLOUD_ROW_GAP		12

/* A switch's size (widgets.c), and the space between the switches. */
#define CLOUD_TOGGLE_WIDTH	44
#define CLOUD_TOGGLE_HEIGHT	24
#define CLOUD_TOGGLE_GAP	28

/* The colours of the services' badges (their initials stand for them; no logos). */
#define CLOUD_MICROSOFT		KL_RGB(0x4a6fa5)
#define CLOUD_GOOGLE		KL_RGB(0x5a8f6a)
#define CLOUD_APPLE		KL_RGB(0x6c7a90)

/* A button's height (widgets.c) and the space between two. */
#define CLOUD_BUTTON_HEIGHT	32
#define CLOUD_BUTTON_GAP	8

/* A tile's badge and its margin, and where its words start. */
#define CLOUD_TILE_BADGE	32
#define CLOUD_TILE_LEFT		56

/* The tiles of the services: their height, the space between them, and the width below which they stand in one column. */
#define CLOUD_TILE		60
#define CLOUD_TILE_GAP		10
#define CLOUD_TWO_COLUMNS	520

/* The most lines a long sentence wraps to. */
#define CLOUD_WRAP		3

/* The text sizes. */
#define CLOUD_TEXT_BIG		15U
#define CLOUD_TEXT		14U
#define CLOUD_TEXT_SMALL	13U

static int cloud_message_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *message);
static int cloud_accounts_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *title);
static void cloud_account(struct se_app *app, struct kl_canvas *canvas, unsigned index, int x, int top, int width);
static int cloud_account_height(struct se_app *app, const struct se_cloud_account *account, int width);
static int cloud_state_text(const struct se_cloud_account *account, char *text, size_t size);
static int cloud_state_wraps(struct se_app *app, const struct se_cloud_account *account, int width);
static int cloud_buttons_width(struct se_app *app, const struct se_cloud_account *account);
static int cloud_switches_fit(struct se_app *app, const struct se_cloud_account *account, int width);
static void cloud_switches(struct se_app *app, struct kl_canvas *canvas, unsigned index, int x, int top, int width);
static int cloud_add_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int cloud_choose_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static void cloud_choose_row(struct se_app *app, struct kl_canvas *canvas, unsigned service, int x, int top, int width, int height);
static const char *cloud_row_about(const struct se_app *app, unsigned service, char *words, size_t size);
static int cloud_row_room(struct se_app *app, int width);
static int cloud_addable(const struct se_app *app, unsigned service);
static const char *cloud_about(const struct se_app *app, unsigned service, char *words, size_t size);
static void cloud_tile(struct se_app *app, struct kl_canvas *canvas, unsigned service, const struct kl_rect *rect);
static int cloud_lines(struct se_app *app, struct kl_canvas *canvas, const char *text, int x, int top, int width, kl_color color);
static void cloud_badge(struct se_app *app, struct kl_canvas *canvas, unsigned service, int x, int y, int side);
static void cloud_ring(struct se_app *app, struct kl_canvas *canvas, int index, int x, int y, int width, int height, float radius);
static const char *cloud_use_name(unsigned part);
static const char *cloud_use_words(const struct se_cloud_account *account, unsigned part);
static unsigned cloud_controls(const struct se_app *app, int *controls);
static int cloud_focus_step(struct se_app *app, int direction);
static void cloud_mail(struct se_app *app);

/*
 * Draws the Cloud page's cards from a top edge (opening the connection the
 * first time); returns the edge below them.
 */
int
se_cloud_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_cloud *cloud;
	int bottom;

	/* The connection, from the first time the page is shown. */
	se_cloud_open(app);
	cloud = &app->cloud;

	/* Until there is a list, one line says why. */
	if (cloud->listing == SE_CLOUD_UNSUPPORTED) {
		bottom = cloud_message_card(app, canvas, x, top, width, kl_tr("This version cannot use online accounts."));
		return bottom;
	}
	if (cloud->listing == SE_CLOUD_UNREADABLE) {
		bottom = cloud_message_card(app, canvas, x, top, width, kl_tr("The accounts cannot be read."));
		return bottom;
	}
	if (cloud->listing != SE_CLOUD_LISTED) {
		bottom = cloud_message_card(app, canvas, x, top, width, kl_tr("Reading the accounts..."));
		return bottom;
	}

	/* The accounts, when there are any, and adding one. */
	bottom = top;
	if (cloud->count != 0U) {
		bottom = cloud_accounts_card(app, canvas, x, bottom, width, kl_tr("Accounts"));
		bottom += CLOUD_GAP;
	}
	bottom = cloud_add_card(app, canvas, x, bottom, width);

	/* The edge below the cards. */
	return bottom;
}

/*
 * Draws the Welcome's cards of the accounts from a top edge: the accounts
 * added, when there are any, and the services to add one of.  Returns the
 * edge below them.
 */
int
se_cloud_welcome_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	int bottom;

	/* The accounts added, when there are any. */
	bottom = top;
	if (app->cloud.count != 0U) {
		bottom = cloud_accounts_card(app, canvas, x, bottom, width, kl_tr("Added accounts"));
		bottom += CLOUD_GAP;
	}

	/* The services. */
	bottom = cloud_choose_card(app, canvas, x, bottom, width);

	/* The edge below the cards. */
	return bottom;
}

/*
 * Carries out a click on one of the page's controls.
 */
void
se_cloud_press(
	struct se_app *app,
	int index)
{
	unsigned account;
	unsigned part;
	unsigned service;
	int addable;

	/* The link to Mail. */
	if (index == CLOUD_MAIL) {
		cloud_mail(app);
		return;
	}

	/* A tile of a service that can be added. */
	if (index > CLOUD_ADD_FIRST && index <= CLOUD_ADD_FIRST + (int)KL_ONLINE_SERVICE_APPLE) {
		service = (unsigned)(index - CLOUD_ADD_FIRST);
		se_log("CLOUD add service=%u", service);
		addable = cloud_addable(app, service);
		if (addable != 0)
			se_cloud_dialog_add(app, service);
		return;
	}

	/* Otherwise a control of an account. */
	if (index < CLOUD_ACCOUNT_FIRST || index >= CLOUD_ACCOUNT_FIRST + (int)SE_CLOUD_ACCOUNTS * CLOUD_ACCOUNT_PARTS)
		return;
	account = (unsigned)(index - CLOUD_ACCOUNT_FIRST) / CLOUD_ACCOUNT_PARTS;
	part = (unsigned)(index - CLOUD_ACCOUNT_FIRST) % CLOUD_ACCOUNT_PARTS;
	if (account >= app->cloud.count)
		return;

	/* A switch turns its use over; Details and Sign in open the popup. */
	if (part < CLOUD_USES) {
		se_cloud_set_use(app, account, 1U << part);
		return;
	}
	if (part == CLOUD_PART_DETAILS) {
		se_cloud_dialog_details(app, account);
		return;
	}
	if (part == CLOUD_PART_SIGN_IN)
		se_cloud_dialog_sign_in(app, account);
}

/*
 * Takes a key: Tab gives the keyboard to the page's controls; while one has
 * it, Tab, Shift+Tab and the arrows move, Enter and Space press it, and Esc
 * gives the keyboard back.  Returns 1 when the key was taken.
 */
int
se_cloud_key(
	struct se_app *app,
	const struct se_event *event)
{
	int direction;
	int taken;

	/* In the Welcome, Alt with the arrows walks its steps. */
	if (app->welcome != 0 && (event->modifiers & SE_MOD_ALT) != 0U)
		return 0;

	/* Tab moves on, Shift+Tab back. */
	if (event->key == SE_KEY_TAB) {
		direction = 1;
		if ((event->modifiers & SE_MOD_SHIFT) != 0U)
			direction = -1;
		taken = cloud_focus_step(app, direction);
		return taken;
	}

	/* The other keys are the controls' only while one has the keyboard. */
	if (app->cloud.focus == 0)
		return 0;

	/* Each key the controls take. */
	switch (event->key) {
	case SE_KEY_LEFT:
	case SE_KEY_UP:
		(void)cloud_focus_step(app, -1);
		return 1;
	case SE_KEY_RIGHT:
	case SE_KEY_DOWN:
		(void)cloud_focus_step(app, 1);
		return 1;
	case SE_KEY_SPACE:
	case SE_KEY_ENTER:
		se_cloud_press(app, app->cloud.focus);
		return 1;
	case SE_KEY_ESC:
		app->cloud.focus = 0;
		se_log("CLOUD focus=0");
		return 1;
	default:
		break;
	}

	/* Another key is not the controls'. */
	return 0;
}

/*
 * Reports the page's header: the table's page under its longer name, its
 * summary in the language.
 */
const struct se_page *
se_cloud_header(void)
{
	/* One, made again for each frame in its language. */
	static struct se_page header;

	/* The table's page, with the header's name. */
	header = se_pages[SE_PAGE_CLOUD];
	header.name = "Online Accounts";
	header.summary = kl_tr(se_pages[SE_PAGE_CLOUD].summary);
	return &header;
}

/* Draws a card of one line, for a list that is not there; returns the edge below it. */
static int
cloud_message_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *message)
{
	struct kl_text_line line;
	int height;
	int y;

	/* The card and its line. */
	height = 2 * CLOUD_PAD + CLOUD_LINE + 4;
	y = se_card_begin(app, canvas, x, top, width, height, NULL, NULL);
	kl_text_metrics(app->text, CLOUD_TEXT, &line);
	(void)kl_text_draw_fit(app->text, canvas, x + CLOUD_PAD + 2, y + 2 + line.ascent, message, CLOUD_TEXT, 0, width - 2 * CLOUD_PAD, SE_COLOR_TEXT_SECONDARY);

	/* The edge below the card. */
	return top + height;
}

/* Draws the card of the accounts under a title; returns the edge below it. */
static int
cloud_accounts_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *title)
{
	const struct se_cloud *cloud;
	struct kl_rect rule;
	unsigned index;
	int height;
	int block;
	int y;

	/* As tall as its blocks. */
	cloud = &app->cloud;
	height = CLOUD_TITLE + CLOUD_PAD - CLOUD_ROW_END;
	for (index = 0U; index < cloud->count; index++)
		height += cloud_account_height(app, &cloud->accounts[index], width);
	y = se_card_begin(app, canvas, x, top, width, height, title, NULL);

	/* Each block, under a line. */
	for (index = 0U; index < cloud->count; index++) {
		block = cloud_account_height(app, &cloud->accounts[index], width);
		rule.x = x + CLOUD_PAD;
		rule.y = y;
		rule.width = width - 2 * CLOUD_PAD;
		rule.height = 1;
		kl_canvas_fill(canvas, &rule, SE_COLOR_SEPARATOR);
		cloud_account(app, canvas, index, x, y, width);
		y += block;
	}

	/* The edge below the card. */
	return top + height;
}

/* Draws one account's block from a top edge. */
static void
cloud_account(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned index,
	int x,
	int top,
	int width)
{
	const struct se_cloud_account *account;
	struct kl_text_line line;
	char state[256];
	const char *note;
	kl_color dot;
	kl_color ink;
	int first;
	int buttons;
	int right;
	int room;
	int left;
	int details;
	int sign_in;
	int button_x;
	int y;
	int wraps;
	int wrong;

	/* The account, its controls' numbers and where its words start. */
	account = &app->cloud.accounts[index];
	first = CLOUD_ACCOUNT_FIRST + (int)index * CLOUD_ACCOUNT_PARTS;
	left = x + CLOUD_TEXT_LEFT;

	/* The service's badge. */
	cloud_badge(app, canvas, account->service, x + CLOUD_PAD, top + 10, CLOUD_BADGE);

	/* The buttons at the right: Sign in when the service wants it, and Details (not in the Welcome). */
	right = x + width - CLOUD_PAD;
	buttons = cloud_buttons_width(app, account);
	button_x = right;
	if (app->welcome == 0) {
		details = se_button_width(app, kl_tr("Details"));
		button_x = right - details;
		cloud_ring(app, canvas, first + CLOUD_PART_DETAILS, button_x, top + 12, details, CLOUD_BUTTON_HEIGHT, 8.0f);
		(void)se_button_draw(app, canvas, button_x, top + 12, kl_tr("Details"), 0, 1, first + CLOUD_PART_DETAILS);
		button_x -= CLOUD_BUTTON_GAP;
	}
	wrong = account->state == KL_ONLINE_SIGN_IN;
	if (wrong != 0) {
		sign_in = se_button_width(app, kl_tr("Sign in"));
		button_x -= sign_in;
		cloud_ring(app, canvas, first + CLOUD_PART_SIGN_IN, button_x, top + 12, sign_in, CLOUD_BUTTON_HEIGHT, 8.0f);
		(void)se_button_draw(app, canvas, button_x, top + 12, kl_tr("Sign in"), 1, 1, first + CLOUD_PART_SIGN_IN);
	}

	/* The address, cut with an ellipsis where the buttons begin. */
	room = right - buttons - 12 - left;
	kl_text_metrics(app->text, CLOUD_TEXT_BIG, &line);
	(void)kl_text_draw_fit(app->text, canvas, left, top + 10 + line.ascent, account->address, CLOUD_TEXT_BIG, 1, room, SE_COLOR_TEXT);

	/* The dot and the state: the service, and in red what a sign-in asks. */
	dot = SE_COLOR_GOOD;
	ink = SE_COLOR_TEXT_SECONDARY;
	if (wrong != 0) {
		dot = SE_COLOR_BAD;
		ink = SE_COLOR_BAD;
	}
	se_dot_draw(canvas, (float)left + 4.5f, (float)top + 40.0f, dot);
	wraps = cloud_state_wraps(app, account, width);
	if (wraps != 0) {
		(void)snprintf(state, sizeof(state), "%s", se_cloud_service_name(account->service));
	} else {
		(void)cloud_state_text(account, state, sizeof(state));
	}
	kl_text_metrics(app->text, CLOUD_TEXT_SMALL, &line);
	(void)kl_text_draw_fit(app->text, canvas, left + 16, top + 35 + line.ascent, state, CLOUD_TEXT_SMALL, 0, room - 16, ink);
	y = top + CLOUD_HEAD;

	/* What a sign-in asks on a line of its own when both do not fit on one. */
	if (wraps != 0) {
		(void)kl_text_draw_fit(app->text, canvas, left + 16, y - 4 + line.ascent, kl_tr("Sign in again. Syncing has stopped."), CLOUD_TEXT_SMALL, 0, right - left - 16, SE_COLOR_BAD);
		y += CLOUD_LINE;
	}

	/* The switches. */
	cloud_switches(app, canvas, index, left, y, width);

	/* Why the last change did not happen. */
	if (account->note == 0U)
		return;
	note = kl_tr("The change could not be made.");
	if (account->note == KL_ONLINE_OFFLINE)
		note = kl_tr("The service cannot be reached.");
	y = top + cloud_account_height(app, account, width) - CLOUD_NOTE - CLOUD_ROW_END;
	(void)kl_text_draw_fit(app->text, canvas, left, y + 2 + line.ascent, note, CLOUD_TEXT_SMALL, 0, right - left, SE_COLOR_BAD);
}

/* Reports how tall an account's block is. */
static int
cloud_account_height(
	struct se_app *app,
	const struct se_cloud_account *account,
	int width)
{
	int height;
	int fit;
	int wraps;

	/* The address and the state. */
	height = CLOUD_HEAD;
	wraps = cloud_state_wraps(app, account, width);
	if (wraps != 0)
		height += CLOUD_LINE;

	/* The switches, in a row or one under another. */
	fit = cloud_switches_fit(app, account, width);
	height += CLOUD_SWITCHES;
	if (fit == 0)
		height += (int)(CLOUD_USES - 1U) * CLOUD_SWITCH_STEP;

	/* A note, and the block's end. */
	if (account->note != 0U)
		height += CLOUD_NOTE;

	/* The block's height. */
	return height + CLOUD_ROW_END;
}

/* Writes an account's state on one line: its service, and what a sign-in asks; returns whether it asks. */
static int
cloud_state_text(
	const struct se_cloud_account *account,
	char *text,
	size_t size)
{
	/* The service alone, when all is well. */
	if (account->state != KL_ONLINE_SIGN_IN) {
		(void)snprintf(text, size, "%s", se_cloud_service_name(account->service));
		return 0;
	}

	/* The service, a dash, and what is wanted. */
	(void)snprintf(text, size, "%s \xe2\x80\x94 %s", se_cloud_service_name(account->service), kl_tr("Sign in again. Syncing has stopped."));

	/* Succeeded: it asks. */
	return 1;
}

/* Tells whether a sign-in's words need a line of their own, beside the buttons. */
static int
cloud_state_wraps(
	struct se_app *app,
	const struct se_cloud_account *account,
	int width)
{
	char state[256];
	int buttons;
	int room;
	int length;
	int asks;

	/* Only an account that asks for a sign-in has words to wrap. */
	asks = cloud_state_text(account, state, sizeof(state));
	if (asks == 0)
		return 0;

	/* The room between the dot and the buttons. */
	buttons = cloud_buttons_width(app, account);
	room = width - CLOUD_PAD - buttons - 12 - CLOUD_TEXT_LEFT - 16;
	length = kl_text_width(app->text, state, strlen(state), CLOUD_TEXT_SMALL, 0);

	/* Wraps when longer than the room. */
	return length > room;
}

/* Reports how wide an account's buttons are together. */
static int
cloud_buttons_width(
	struct se_app *app,
	const struct se_cloud_account *account)
{
	int width;
	int sign_in;

	/* Details (not in the Welcome), and Sign in when the account asks for it. */
	width = 0;
	if (app->welcome == 0)
		width = se_button_width(app, kl_tr("Details"));
	if (account->state == KL_ONLINE_SIGN_IN) {
		sign_in = se_button_width(app, kl_tr("Sign in"));
		if (width != 0)
			width += CLOUD_BUTTON_GAP;
		width += sign_in;
	}

	/* The width of none, one or two. */
	return width;
}

/* Tells whether an account's switches fit side by side. */
static int
cloud_switches_fit(
	struct se_app *app,
	const struct se_cloud_account *account,
	int width)
{
	const char *name;
	unsigned part;
	int total;
	int label;

	/* Each use's words, and the switch of one the service has. */
	total = 0;
	for (part = 0U; part < CLOUD_USES; part++) {
		name = cloud_use_words(account, part);
		label = kl_text_width(app->text, name, strlen(name), CLOUD_TEXT_SMALL, 0);
		total += label;
		if ((account->offered & (1U << part)) != 0U)
			total += 8 + CLOUD_TOGGLE_WIDTH;
		if (part != 0U)
			total += CLOUD_TOGGLE_GAP;
	}

	/* Fits when the row ends within the card. */
	return CLOUD_TEXT_LEFT + total + CLOUD_PAD <= width;
}

/* Draws an account's switches from a top edge, side by side or one under another. */
static void
cloud_switches(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned index,
	int x,
	int top,
	int width)
{
	const struct se_cloud_account *account;
	struct kl_text_line line;
	const char *name;
	unsigned part;
	unsigned shown;
	unsigned use;
	int fit;
	int first;
	int at;
	int y;
	int label;
	int widest;
	int toggle;

	/* The account, its controls' numbers and whether the switches stand side by side. */
	account = &app->cloud.accounts[index];
	first = CLOUD_ACCOUNT_FIRST + (int)index * CLOUD_ACCOUNT_PARTS;
	fit = cloud_switches_fit(app, account, width);

	/* A change that waits shows the uses asked. */
	shown = account->uses;
	if (account->request != 0U)
		shown = account->wanted;

	/* Stacked switches stand in one column, after the widest name. */
	widest = 0;
	for (part = 0U; part < CLOUD_USES; part++) {
		if ((account->offered & (1U << part)) == 0U)
			continue;
		name = cloud_use_name(part);
		label = kl_text_width(app->text, name, strlen(name), CLOUD_TEXT_SMALL, 0);
		if (label > widest)
			widest = label;
	}

	/* Each use: its name and its switch, or that the service cannot do it. */
	kl_text_metrics(app->text, CLOUD_TEXT_SMALL, &line);
	at = x;
	y = top;
	for (part = 0U; part < CLOUD_USES; part++) {
		use = 1U << part;
		name = cloud_use_words(account, part);
		label = kl_text_width(app->text, name, strlen(name), CLOUD_TEXT_SMALL, 0);
		if ((account->offered & use) == 0U) {
			(void)kl_text_draw(app->text, canvas, at, y + 7 + line.ascent, name, strlen(name), CLOUD_TEXT_SMALL, 0, SE_COLOR_TEXT_FAINT);
		} else {
			(void)kl_text_draw(app->text, canvas, at, y + 7 + line.ascent, name, strlen(name), CLOUD_TEXT_SMALL, 0, SE_COLOR_TEXT);
			if (fit == 0)
				label = widest;
			toggle = at + label + 8;
			cloud_ring(app, canvas, first + (int)part, toggle, y + 4, CLOUD_TOGGLE_WIDTH, CLOUD_TOGGLE_HEIGHT, 12.0f);
			se_toggle_draw(app, canvas, toggle, y + 4, (shown & use) != 0U, 1, first + (int)part);
			label += 8 + CLOUD_TOGGLE_WIDTH;
		}

		/* The next: beside it, or under it. */
		if (fit != 0) {
			at += label + CLOUD_TOGGLE_GAP;
		} else {
			y += CLOUD_SWITCH_STEP;
		}
	}
}

/* Draws the card of the services that can be added; returns the edge below it. */
static int
cloud_add_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct kl_text_line line;
	struct kl_rect tile;
	struct kl_rect link;
	const char *open;
	const char *other;
	const char *password;
	char words[SE_MESSAGE];
	const char *about;
	unsigned service;
	int columns;
	int rows;
	int tile_width;
	int tile_height;
	int longest;
	int height;
	int column;
	int row;
	int lines;
	int open_width;
	int y;

	/* Two columns of tiles where there is room. */
	columns = 1;
	if (width >= CLOUD_TWO_COLUMNS)
		columns = 2;
	rows = (int)(KL_ONLINE_SERVICE_APPLE + (unsigned)columns - 1U) / columns;
	tile_width = (width - 2 * CLOUD_PAD - (columns - 1) * CLOUD_TILE_GAP) / columns;

	/* Every tile as tall as the one whose words take the most lines. */
	longest = 1;
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= KL_ONLINE_SERVICE_APPLE; service++) {
		about = cloud_about(app, service, words, sizeof(words));
		lines = cloud_lines(app, NULL, about, 0, 0, tile_width - CLOUD_TILE_LEFT - 8, 0U);
		if (lines > longest)
			longest = lines;
	}
	tile_height = CLOUD_TILE + (longest - 1) * CLOUD_LINE;

	/* The card: its title, the words about the password, the tiles and the link to Mail. */
	password = kl_tr("Microsoft and Google sign in with your browser. The password is not kept on this computer.");
	lines = cloud_lines(app, NULL, password, 0, 0, width - 2 * CLOUD_PAD, 0U);
	height = CLOUD_TITLE + lines * CLOUD_LINE + 8 + rows * (tile_height + CLOUD_TILE_GAP) + CLOUD_LINE + 4 + CLOUD_PAD;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Add account"), NULL);
	(void)cloud_lines(app, canvas, password, x + CLOUD_PAD + 2, y - 4, width - 2 * CLOUD_PAD, SE_COLOR_TEXT_SECONDARY);
	kl_text_metrics(app->text, CLOUD_TEXT_SMALL, &line);
	y += lines * CLOUD_LINE + 4;

	/* The tiles, in the services' order. */
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= KL_ONLINE_SERVICE_APPLE; service++) {
		column = (int)(service - 1U) % columns;
		row = (int)(service - 1U) / columns;
		tile.x = x + CLOUD_PAD + column * (tile_width + CLOUD_TILE_GAP);
		tile.y = y + row * (tile_height + CLOUD_TILE_GAP);
		tile.width = tile_width;
		tile.height = tile_height;
		cloud_tile(app, canvas, service, &tile);
	}
	y += rows * (tile_height + CLOUD_TILE_GAP);

	/* Other mail is added in Mail. */
	open = kl_tr("Open Mail");
	open_width = kl_text_width(app->text, open, strlen(open), CLOUD_TEXT_SMALL, 0);
	other = kl_tr("Other mail (IMAP) is added in Mail.");
	(void)kl_text_draw_fit(app->text, canvas, x + CLOUD_PAD + 2, y + 2 + line.ascent, other, CLOUD_TEXT_SMALL, 0, width - 2 * CLOUD_PAD - open_width - 16, SE_COLOR_TEXT_SECONDARY);
	link.x = x + width - CLOUD_PAD - open_width - 6;
	link.y = y - 2;
	link.width = open_width + 12;
	link.height = CLOUD_LINE + 6;
	cloud_ring(app, canvas, CLOUD_MAIL, link.x, link.y, link.width, link.height, 6.0f);
	(void)kl_text_draw(app->text, canvas, link.x + 6, y + 2 + line.ascent, open, strlen(open), CLOUD_TEXT_SMALL, 0, SE_COLOR_ACCENT);
	se_ui_hit(app, &link, SE_HIT_CONTROL, CLOUD_MAIL);

	/* The edge below the card. */
	return top + height;
}

/*
 * Draws the Welcome's card of the services: a line on the password, then a
 * row for each service with its Add button.  Returns the edge below it.
 */
static int
cloud_choose_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const char *password;
	const char *about;
	char words[SE_MESSAGE];
	int rows[KL_ONLINE_SERVICE_APPLE + 1U];
	unsigned service;
	int height;
	int about_lines;
	int lines;
	int room;
	int y;

	/* Each row as tall as its words need. */
	room = cloud_row_room(app, width);
	password = kl_tr("Microsoft and Google sign in with your browser. The password is not kept on this computer.");
	lines = cloud_lines(app, NULL, password, 0, 0, width - 2 * CLOUD_PAD, 0U);
	height = CLOUD_TITLE + lines * CLOUD_LINE + 4 + CLOUD_PAD / 2;
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= KL_ONLINE_SERVICE_APPLE; service++) {
		about = cloud_row_about(app, service, words, sizeof(words));
		about_lines = cloud_lines(app, NULL, about, 0, 0, room, 0U);
		rows[service] = CLOUD_ROW + (about_lines - 1) * CLOUD_LINE;
		height += rows[service];
	}

	/* The card, its title and the words about the password. */
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Choose a service"), NULL);
	(void)cloud_lines(app, canvas, password, x + CLOUD_PAD + 2, y - 4, width - 2 * CLOUD_PAD, SE_COLOR_TEXT_SECONDARY);
	y += lines * CLOUD_LINE + 4;

	/* The rows, in the services' order. */
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= KL_ONLINE_SERVICE_APPLE; service++) {
		cloud_choose_row(app, canvas, service, x, y, width, rows[service]);
		y += rows[service];
	}

	/* The edge below the card. */
	return top + height;
}

/* Draws one service's row under a line: its badge, name, what it gives and its Add button. */
static void
cloud_choose_row(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned service,
	int x,
	int top,
	int width,
	int height)
{
	struct kl_text_line line;
	struct kl_rect rule;
	char words[SE_MESSAGE];
	const char *name;
	const char *about;
	kl_color ink;
	kl_color faint;
	int addable;
	int add_width;
	int button_x;
	int button_y;
	int left;
	int room;

	/* The line over the row. */
	rule.x = x + CLOUD_PAD;
	rule.y = top;
	rule.width = width - 2 * CLOUD_PAD;
	rule.height = 1;
	kl_canvas_fill(canvas, &rule, SE_COLOR_SEPARATOR);

	/* The words are faint for a service this system cannot add. */
	ink = SE_COLOR_TEXT;
	faint = SE_COLOR_TEXT_SECONDARY;
	if ((app->cloud.services & (1U << service)) == 0U) {
		ink = SE_COLOR_TEXT_FAINT;
		faint = SE_COLOR_TEXT_FAINT;
	}

	/* The badge, the name and what it gives. */
	cloud_badge(app, canvas, service, x + CLOUD_PAD, top + (height - CLOUD_BADGE) / 2, CLOUD_BADGE);
	left = x + CLOUD_TEXT_LEFT;
	room = cloud_row_room(app, width);
	name = se_cloud_service_name(service);
	kl_text_metrics(app->text, CLOUD_TEXT, &line);
	(void)kl_text_draw_fit(app->text, canvas, left, top + 12 + line.ascent, name, CLOUD_TEXT, 1, room, ink);
	about = cloud_row_about(app, service, words, sizeof(words));
	(void)cloud_lines(app, canvas, about, left, top + 34, room, faint);

	/* Add, greyed when the service cannot be added now. */
	addable = cloud_addable(app, service);
	add_width = se_button_width(app, kl_tr("Add"));
	button_x = x + width - CLOUD_PAD - add_width;
	button_y = top + (height - CLOUD_BUTTON_HEIGHT) / 2;
	cloud_ring(app, canvas, CLOUD_ADD_FIRST + (int)service, button_x, button_y, add_width, CLOUD_BUTTON_HEIGHT, 8.0f);
	(void)se_button_draw(app, canvas, button_x, button_y, kl_tr("Add"), 0, addable, CLOUD_ADD_FIRST + (int)service);
}

/* Gives the words of a service's row: a tile's, and for Apple how it signs in. */
static const char *
cloud_row_about(
	const struct se_app *app,
	unsigned service,
	char *words,
	size_t size)
{
	const char *about;

	/* Apple's takes a password of its own, said on the row. */
	if (service == KL_ONLINE_SERVICE_APPLE && (app->cloud.services & (1U << service)) != 0U)
		return kl_tr("iCloud Mail and Calendar (with an app-specific password)");

	/* The others say what a tile says. */
	about = cloud_about(app, service, words, size);
	return about;
}

/* Reports the room of a row's words, between its badge and its button. */
static int
cloud_row_room(
	struct se_app *app,
	int width)
{
	int add_width;

	/* What the badge and the button leave. */
	add_width = se_button_width(app, kl_tr("Add"));
	return width - CLOUD_TEXT_LEFT - CLOUD_PAD - add_width - CLOUD_ROW_GAP;
}

/* Tells whether an account of a service can be added now: this system can, and the Welcome has a network. */
static int
cloud_addable(
	const struct se_app *app,
	unsigned service)
{
	int offline;

	/* A service this system has no way to add. */
	if ((app->cloud.services & (1U << service)) == 0U)
		return 0;

	/* The Welcome offers none without a network. */
	offline = 0;
	if (app->welcome != 0)
		offline = se_welcome_offline(app);

	/* Succeeded: with one, or on the page. */
	return offline == 0;
}

/*
 * Draws a sentence from a top edge, wrapped to a width in at most
 * CLOUD_WRAP lines (the last one cut); without a canvas only counts the
 * lines.  Returns how many there are.
 */
static int
cloud_lines(
	struct se_app *app,
	struct kl_canvas *canvas,
	const char *text,
	int x,
	int top,
	int width,
	kl_color color)
{
	struct kl_text_line line;
	size_t done;
	size_t length;
	int lines;
	int y;

	/* Each line as far as it breaks; the last one takes the rest. */
	kl_text_metrics(app->text, CLOUD_TEXT_SMALL, &line);
	done = 0U;
	lines = 0;
	while (text[done] != '\0') {
		y = top + lines * CLOUD_LINE + line.ascent;
		length = kl_text_break(app->text, text + done, CLOUD_TEXT_SMALL, 0, width);
		lines++;
		if (lines == CLOUD_WRAP || length == 0U) {
			if (canvas != NULL)
				(void)kl_text_draw_fit(app->text, canvas, x, y, text + done, CLOUD_TEXT_SMALL, 0, width, color);
			break;
		}
		if (canvas != NULL)
			(void)kl_text_draw(app->text, canvas, x, y, text + done, length, CLOUD_TEXT_SMALL, 0, color);

		/* The next line starts after the spaces the break left. */
		done += length;
		while (text[done] == ' ')
			done++;
	}

	/* How many lines there are. */
	return lines;
}

/* Gives the words under a service's name: what it gives, or (into words) that this system cannot add it. */
static const char *
cloud_about(
	const struct se_app *app,
	unsigned service,
	char *words,
	size_t size)
{
	const char *name;

	/* A service this system has no way to add. */
	if ((app->cloud.services & (1U << service)) == 0U) {
		name = se_cloud_service_name(service);
		(void)kl_tr_format(words, size, kl_tr("This version is not set up for {1}."), name, (const char *)NULL);
		return words;
	}

	/* What each gives. */
	switch (service) {
	case KL_ONLINE_SERVICE_MICROSOFT_WORK:
		return kl_tr("Work or school account");
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		return kl_tr("Personal Microsoft account");
	case KL_ONLINE_SERVICE_GOOGLE:
		return kl_tr("Gmail, Google Calendar, Google Drive");
	default:
		break;
	}

	/* Apple's. */
	return kl_tr("iCloud Mail and Calendar");
}

/* Draws one service's tile: its badge, its name, and what it gives or that this system cannot add it. */
static void
cloud_tile(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned service,
	const struct kl_rect *rect)
{
	struct kl_text_line line;
	char words[SE_MESSAGE];
	const char *name;
	const char *about;
	kl_color ground;
	kl_color ink;
	kl_color faint;
	int offered;
	int index;
	int lit;
	int left;
	int room;

	/* Only a service this system can add is pressed. */
	offered = (app->cloud.services & (1U << service)) != 0U;
	index = CLOUD_ADD_FIRST + (int)service;
	ground = SE_COLOR_TILE;
	lit = se_ui_lit(app, SE_HIT_CONTROL, index);
	if (offered != 0 && lit != 0)
		ground = SE_COLOR_TILE_HOVER;
	kl_canvas_round(canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 10.0f, ground);

	/* The words are faint for one that cannot be added. */
	ink = SE_COLOR_TEXT;
	faint = SE_COLOR_TEXT_SECONDARY;
	if (offered == 0) {
		ink = SE_COLOR_TEXT_FAINT;
		faint = SE_COLOR_TEXT_FAINT;
	}

	/* The badge, the name and what it gives. */
	cloud_badge(app, canvas, service, rect->x + 12, rect->y + 14, CLOUD_TILE_BADGE);
	left = rect->x + CLOUD_TILE_LEFT;
	room = rect->x + rect->width - 8 - left;
	name = se_cloud_service_name(service);
	kl_text_metrics(app->text, CLOUD_TEXT, &line);
	(void)kl_text_draw_fit(app->text, canvas, left, rect->y + 11 + line.ascent, name, CLOUD_TEXT, 1, room, ink);
	about = cloud_about(app, service, words, sizeof(words));
	(void)cloud_lines(app, canvas, about, left, rect->y + 33, room, faint);

	/* The click. */
	cloud_ring(app, canvas, index, rect->x, rect->y, rect->width, rect->height, 10.0f);
	if (offered != 0)
		se_ui_hit(app, rect, SE_HIT_CONTROL, index);
}

/* Draws a service's badge: its initial on a tint of its colour (no logos). */
static void
cloud_badge(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned service,
	int x,
	int y,
	int side)
{
	struct kl_text_line line;
	const char *letter;
	kl_color color;
	int width;

	/* The letter and colour of each service. */
	switch (service) {
	case KL_ONLINE_SERVICE_GOOGLE:
		letter = "G";
		color = CLOUD_GOOGLE;
		break;
	case KL_ONLINE_SERVICE_APPLE:
		letter = "A";
		color = CLOUD_APPLE;
		break;
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		letter = "O";
		color = CLOUD_MICROSOFT;
		break;
	default:
		letter = "M";
		color = CLOUD_MICROSOFT;
		break;
	}

	/* The colour and the white letter in its middle. */
	kl_canvas_round(canvas, (float)x, (float)y, (float)side, (float)side, 10.0f, color);
	width = kl_text_width(app->text, letter, 1U, CLOUD_TEXT_BIG, 1);
	kl_text_metrics(app->text, CLOUD_TEXT_BIG, &line);
	(void)kl_text_draw(app->text, canvas, x + (side - width) / 2, y + (side - line.ascent - line.descent) / 2 + line.ascent, letter, 1U, CLOUD_TEXT_BIG, 1, KL_RGB(0xffffff));
}

/* Draws the ring of the control that has the keyboard, around its rectangle. */
static void
cloud_ring(
	struct se_app *app,
	struct kl_canvas *canvas,
	int index,
	int x,
	int y,
	int width,
	int height,
	float radius)
{
	/* Only the focused control has one. */
	if (app->cloud.focus != index)
		return;
	kl_canvas_round_border(canvas, (float)x - 3.0f, (float)y - 3.0f, (float)width + 6.0f, (float)height + 6.0f, radius + 3.0f, 2.0f, SE_COLOR_ACCENT);
}

/* Gives a service's name. */
const char *
se_cloud_service_name(
	unsigned service)
{
	/* Each service this version knows. */
	switch (service) {
	case KL_ONLINE_SERVICE_MICROSOFT_WORK:
		return kl_tr("Microsoft 365 · Exchange Online");
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		return kl_tr("Outlook.com · OneDrive");
	case KL_ONLINE_SERVICE_GOOGLE:
		return kl_tr("Google");
	case KL_ONLINE_SERVICE_APPLE:
		return kl_tr("Apple Account");
	default:
		break;
	}

	/* A service a later system knows. */
	return "";
}

/* Gives the name of a use (bit 0, 1 or 2). */
static const char *
cloud_use_name(
	unsigned part)
{
	/* The uses in their bits' order. */
	switch (part) {
	case 0U:
		return kl_tr("Mail");
	case 1U:
		return kl_tr("Calendar");
	default:
		break;
	}

	/* The third. */
	return kl_tr("Storage");
}

/* Gives what stands for a use beside its switch: its name, or that storage cannot be used. */
static const char *
cloud_use_words(
	const struct se_cloud_account *account,
	unsigned part)
{
	const char *name;

	/* Storage a service does not have is said in words. */
	if (part == 2U && (account->offered & KL_ONLINE_USE_STORAGE) == 0U)
		return kl_tr("Storage is not available");

	/* The use's name. */
	name = cloud_use_name(part);
	return name;
}

/* Lists the page's controls in the order the keyboard goes through them; returns how many there are. */
static unsigned
cloud_controls(
	const struct se_app *app,
	int *controls)
{
	const struct se_cloud *cloud;
	const struct se_cloud_account *account;
	unsigned count;
	unsigned index;
	unsigned part;
	unsigned service;
	int addable;
	int first;

	/* A page without a list has none. */
	cloud = &app->cloud;
	count = 0U;
	if (cloud->listing != SE_CLOUD_LISTED)
		return count;

	/* Each account's Sign in and Details (not in the Welcome), then its switches. */
	for (index = 0U; index < cloud->count; index++) {
		account = &cloud->accounts[index];
		first = CLOUD_ACCOUNT_FIRST + (int)index * CLOUD_ACCOUNT_PARTS;
		if (account->state == KL_ONLINE_SIGN_IN)
			controls[count++] = first + CLOUD_PART_SIGN_IN;
		if (app->welcome == 0)
			controls[count++] = first + CLOUD_PART_DETAILS;
		for (part = 0U; part < CLOUD_USES; part++) {
			if ((account->offered & (1U << part)) != 0U)
				controls[count++] = first + (int)part;
		}
	}

	/* The services that can be added, and Mail (not in the Welcome). */
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= KL_ONLINE_SERVICE_APPLE; service++) {
		addable = cloud_addable(app, service);
		if (addable != 0)
			controls[count++] = CLOUD_ADD_FIRST + (int)service;
	}
	if (app->welcome == 0)
		controls[count++] = CLOUD_MAIL;
	return count;
}

/*
 * Moves the keyboard to the next control (or the one before), entering at
 * the first (or last) and leaving past the other end.  Returns 0 when the
 * page has no control to take it.
 */
static int
cloud_focus_step(
	struct se_app *app,
	int direction)
{
	int controls[CLOUD_CONTROLS];
	unsigned count;
	unsigned at;

	/* Nothing to move among. */
	count = cloud_controls(app, controls);
	if (count == 0U) {
		app->cloud.focus = 0;
		return 0;
	}

	/* Where the keyboard is now. */
	for (at = 0U; at < count; at++) {
		if (controls[at] == app->cloud.focus)
			break;
	}

	/* The next: into the list from outside it, out of it past an end. */
	if (at == count) {
		app->cloud.focus = controls[0];
		if (direction < 0)
			app->cloud.focus = controls[count - 1U];
	} else if ((direction < 0 && at == 0U) || (direction > 0 && at + 1U == count)) {
		app->cloud.focus = 0;
	} else {
		app->cloud.focus = controls[(int)at + direction];
	}

	/* Logged for the tests. */
	se_log("CLOUD focus=%d", app->cloud.focus);
	return 1;
}

/* Opens Mail, where other mail accounts are added. */
static void
cloud_mail(
	struct se_app *app)
{
	static const char *const arguments[] = { CLOUD_MAILER, NULL };
	struct kl_launch_options options;
	int error;

	/* On its own (its window is the compositor's to place). */
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	error = kl_launch(app->kl_app, &options);
	se_log("CLOUD mail error=%d", error);
}
