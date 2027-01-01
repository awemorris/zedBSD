/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Cloud page's popup (settings/cloud-dialog.c and
 * settings/dialog.c) on the fake online accounts of
 * tests/settings-host-stubs.c: every step and end in five languages and two
 * widths without a text cut short, the order of presses, cancels, answers
 * after the popup closed, pages the browser must not open, long texts cut
 * between characters, and a password gone from the popup once it was sent
 * or the popup closed.  Also the Welcome's Accounts step (welcome.c): its
 * controls, its dot, the popup over it and leaving it.  Run by
 * settings-cloud-dialog-host-test.sh.
 */

#include "settings.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void host_network_fake(struct se_app *app, const char *scenario);
void host_cloud_fake(const char *scene, const char *result);
void host_cloud_event(const char *name);
void host_cloud_sign_in_last(unsigned *service, char *id, unsigned *uses, char *address, char *password);
int host_cloud_cancels(void);
const char *host_cloud_copied(void);
const char *host_cloud_launched(void);

/* The popup's controls (settings/dialog.c) and the page's (settings/page-cloud.c). */
#define FIELD_FIRST	9000
#define BACK		9010
#define CANCEL		9011
#define PRIMARY		9012
#define LINK		9013
#define SWITCH_FIRST	9020
#define ADD_FIRST	300
#define ACCOUNT_FIRST	100
#define ACCOUNT_PARTS	8
#define PART_DETAILS	3
#define PART_SIGN_IN	4
#define MAIL_LINK	310

/* The Welcome's steps (settings/welcome.c). */
#define STEP_NETWORK	1
#define STEP_LOOK	2
#define STEP_CLOUD	8

/* The most controls a walk of the keyboard meets. */
#define WALK		32

/* The keys typed as a password, and what they give. */
#define KEY_A		30U
#define KEY_B		48U
#define KEY_C		46U

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

static struct se_app app;
static struct kl_text text;
static struct kl_canvas canvas;
static uint32_t *pixels;
static int width;
static int height;
static int failures;
static int checks;
static const char *context = "";

/* Counts a check and prints one that failed. */
static void
check(
	int passed,
	const char *what,
	int line)
{
	checks++;
	if (!passed) {
		failures++;
		printf("CHECK FAILED line %d (%s): %s\n", line, context, what);
	}
}

/* Draws a frame after taking what the fake answered. */
static void
draw(void)
{
	se_cloud_poll(&app);
	se_ui_draw(&app, &canvas);
	if (app.dirty != 0)
		se_ui_draw(&app, &canvas);
}

/* Sends one input event. */
static void
event(
	unsigned type,
	int x,
	int y,
	int pressed,
	uint32_t key,
	uint32_t modifiers)
{
	struct se_event input;

	memset(&input, 0, sizeof(input));
	input.type = type;
	input.x = x;
	input.y = y;
	if (type == SE_EVENT_BUTTON)
		input.button = SE_BUTTON_LEFT;
	input.pressed = pressed;
	input.key = key;
	input.modifiers = modifiers;
	input.time = app.now;
	se_ui_event(&app, &input);
}

/* Presses a key and draws. */
static void
key(
	uint32_t code,
	uint32_t modifiers)
{
	event(SE_EVENT_KEY, 0, 0, 1, code, modifiers);
	event(SE_EVENT_KEY, 0, 0, 0, code, modifiers);
	draw();
}

/* Clicks a control of the last frame; 0 when no control of that number can be clicked. */
static int
click(
	int control)
{
	int index;
	int x;
	int y;

	draw();
	for (index = app.hit_count - 1; index >= 0; index--) {
		if (app.hits[index].kind == SE_HIT_CONTROL && app.hits[index].index == control)
			break;
	}
	if (index < 0)
		return 0;
	x = app.hits[index].rect.x + app.hits[index].rect.width / 2;
	y = app.hits[index].rect.y + app.hits[index].rect.height / 2;
	event(SE_EVENT_MOTION, x, y, 0, 0, 0);
	event(SE_EVENT_BUTTON, x, y, 1, 0, 0);
	event(SE_EVENT_BUTTON, x, y, 0, 0, 0);
	draw();
	return 1;
}

/* Lets the fake answer and draws. */
static void
answer(
	const char *name)
{
	host_cloud_event(name);
	draw();
}

/* Passes time: the popup hears its alarm or idle time. */
static void
pass(
	uint64_t milliseconds)
{
	app.now += milliseconds;
	se_dialog_tick(&app, app.now);
	draw();
}

/* Starts the page over on a scene: the old popup and connection go. */
static void
fresh(
	const char *scene,
	const char *result)
{
	se_cloud_poll(&app);
	se_dialog_close(&app);
	se_cloud_close(&app);
	se_cloud_poll(&app);
	memset(&app.cloud, 0, sizeof(app.cloud));
	host_cloud_fake(scene, result);
	se_ui_go(&app, SE_PAGE_HOME);
	se_ui_go(&app, SE_PAGE_CLOUD);
	app.now += 1000U;
	draw();
	draw();
}

/* Tells whether a text is whole UTF-8 (no character cut). */
static int
utf8_whole(
	const char *string)
{
	const unsigned char *byte;
	int follow;

	for (byte = (const unsigned char *)string; *byte != '\0'; byte++) {
		if (*byte < 0x80U)
			continue;
		follow = 0;
		if ((*byte & 0xe0U) == 0xc0U)
			follow = 1;
		else if ((*byte & 0xf0U) == 0xe0U)
			follow = 2;
		else if ((*byte & 0xf8U) == 0xf0U)
			follow = 3;
		else
			return 0;
		while (follow > 0) {
			byte++;
			if ((*byte & 0xc0U) != 0x80U)
				return 0;
			follow--;
		}
	}
	return 1;
}

/* Counts the lines a text takes at a size in the popup's width, a paragraph at each newline. */
static int
lines_of(
	const char *string,
	unsigned size)
{
	char paragraph[SE_DIALOG_BODY_BYTES];
	const char *from;
	const char *end;
	size_t done;
	size_t length;
	int inner;
	int lines;

	inner = app.layout.page.width - 48;
	if (inner > 460)
		inner = 460;
	inner -= 48;
	lines = 0;
	for (from = string; *from != '\0'; from = end) {
		end = strchr(from, '\n');
		if (end == NULL)
			end = from + strlen(from);
		memcpy(paragraph, from, (size_t)(end - from));
		paragraph[end - from] = '\0';
		for (done = 0; paragraph[done] != '\0';) {
			length = kl_text_break(&text, paragraph + done, size, 0, inner);
			if (length == 0U)
				return 99;
			lines++;
			done += length;
			while (paragraph[done] == ' ')
				done++;
		}
		if (*end == '\n')
			end++;
	}
	return lines;
}

/* The popup's texts are whole and all of them shown. */
static void
texts_fit(void)
{
	const struct se_dialog *dialog;

	dialog = &app.dialog;
	CHECK(dialog->open);
	CHECK(utf8_whole(dialog->title));
	CHECK(utf8_whole(dialog->body));
	CHECK(utf8_whole(dialog->error));
	CHECK(utf8_whole(dialog->link));
	CHECK(utf8_whole(dialog->primary));
	CHECK(strlen(dialog->body) < sizeof(dialog->body) - 4U);
	CHECK(lines_of(dialog->body, 14U) <= 10);
	CHECK(lines_of(dialog->error, 13U) <= 4);
}

/* Adds an account of a service up to the browser's wait. */
static void
add_to_wait(
	unsigned service)
{
	CHECK(click(ADD_FIRST + (int)service));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_USES);
	CHECK(click(PRIMARY));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
}

/* Every step and end, with its texts fitting. */
static void
test_steps(void)
{
	static const struct {
		const char *event;
		unsigned step;
		int again;
	} ends[] = {
		{ "declined", SE_CLOUD_STEP_RESULT, 1 },
		{ "expired", SE_CLOUD_STEP_RESULT, 1 },
		{ "offline", SE_CLOUD_STEP_RESULT, 1 },
		{ "server", SE_CLOUD_STEP_RESULT, 1 },
		{ "other", SE_CLOUD_STEP_RESULT, 1 },
		{ "failed", SE_CLOUD_STEP_RESULT, 1 },
		{ "cancelled", SE_CLOUD_STEP_RESULT, 1 },
		{ "lost", SE_CLOUD_STEP_RESULT, 1 },
		{ "notsetup", SE_CLOUD_STEP_RESULT, 0 },
		{ "full", SE_CLOUD_STEP_RESULT, 0 },
		{ "gone", SE_CLOUD_STEP_RESULT, 0 },
		{ "admin", SE_CLOUD_STEP_ADMIN, 1 },
		{ "policy", SE_CLOUD_STEP_POLICY, 1 },
		{ "policy50105", SE_CLOUD_STEP_POLICY, 1 },
		{ "partial", SE_CLOUD_STEP_RESULT, 0 }
	};
	size_t index;
	int before;

	/* The first steps. */
	fresh("three", "ok");
	CHECK(click(ADD_FIRST + (int)KL_ONLINE_SERVICE_MICROSOFT_WORK));
	CHECK(app.dialog.switch_count == 3U);
	texts_fit();
	CHECK(click(PRIMARY));
	CHECK(app.dialog.busy);
	texts_fit();
	answer("open");
	CHECK(app.dialog.link[0] != '\0');
	texts_fit();
	CHECK(click(LINK));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_ADMIN);
	CHECK(app.dialog.can_back);
	CHECK(app.dialog.shown[0] != '\0');
	texts_fit();
	CHECK(click(BACK));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);

	/* Every end of a sign-in; "Try again" starts another. */
	for (index = 0; index < sizeof(ends) / sizeof(ends[0]); index++) {
		context = ends[index].event;
		fresh("three", "ok");
		add_to_wait(KL_ONLINE_SERVICE_MICROSOFT_WORK);
		answer("open");
		answer(ends[index].event);
		CHECK(app.cloud.popup.step == ends[index].step);
		CHECK(app.cloud.popup.request == 0U);
		texts_fit();
		if (ends[index].step == SE_CLOUD_STEP_POLICY) {
			CHECK(app.dialog.final);
			CHECK(strstr(app.dialog.shown, "AADSTS") != NULL);
			CHECK(click(PRIMARY));
			CHECK(!app.dialog.open);
			continue;
		}
		if (strcmp(ends[index].event, "partial") == 0) {
			CHECK(app.dialog.primary[0] == '\0');
			CHECK(click(CANCEL));
			CHECK(!app.dialog.open);
			continue;
		}
		if (!ends[index].again) {
			CHECK(app.dialog.primary[0] == '\0');
			CHECK(!click(PRIMARY));
			CHECK(click(CANCEL));
			CHECK(!app.dialog.open);
			continue;
		}
		before = host_cloud_cancels();
		CHECK(click(PRIMARY));
		CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
		CHECK(app.cloud.popup.request != 0U);
		CHECK(host_cloud_cancels() == before);
		CHECK(click(CANCEL));
		CHECK(host_cloud_cancels() == before + 1);
	}
	context = "";
}

/* Details, the confirmation, the removal and its failure; a use needing consent. */
static void
test_account(void)
{
	unsigned uses;
	unsigned count;

	context = "details";
	fresh("three", "ok");
	CHECK(click(ACCOUNT_FIRST + PART_DETAILS));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_DETAILS);
	texts_fit();
	key(SE_KEY_ESC, 0);
	CHECK(!app.dialog.open);
	CHECK(app.cloud.count == 3U);
	CHECK(click(ACCOUNT_FIRST + PART_DETAILS));
	CHECK(click(LINK));
	CHECK(strstr(host_cloud_launched(), "browser https://myapps.microsoft.com") != NULL);
	CHECK(click(CANCEL));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_CONFIRM);
	texts_fit();
	CHECK(click(PRIMARY));
	CHECK(app.dialog.busy);
	CHECK(!click(PRIMARY));
	CHECK(!click(CANCEL));
	texts_fit();
	answer("remove-failed");
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_CONFIRM);
	CHECK(app.dialog.error[0] != '\0');
	texts_fit();
	CHECK(click(PRIMARY));
	answer("removed");
	CHECK(!app.dialog.open);
	CHECK(app.cloud.count == 2U);

	/* A switch the service wants consent for: asked, and Cancel leaves it. */
	context = "more";
	fresh("three", "sign-in");
	uses = app.cloud.accounts[0].uses;
	count = app.cloud.count;
	CHECK(click(ACCOUNT_FIRST + 2));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_MORE);
	texts_fit();
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);
	draw();
	CHECK(app.cloud.accounts[0].uses == uses);
	CHECK(app.cloud.accounts[0].request == 0U);
	CHECK(app.cloud.count == count);
	CHECK(click(ACCOUNT_FIRST + 2));
	CHECK(click(PRIMARY));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
	CHECK(click(CANCEL));

	/* Sign in again: the account's id and uses, no switches. */
	context = "again";
	fresh("three", "ok");
	CHECK(click(ACCOUNT_FIRST + ACCOUNT_PARTS + PART_SIGN_IN));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
	{
		unsigned service;
		unsigned asked;
		char id[33];
		char address[256];
		char password[256];

		host_cloud_sign_in_last(&service, id, &asked, address, password);
		CHECK(service == KL_ONLINE_SERVICE_GOOGLE);
		CHECK(strcmp(id, app.cloud.accounts[1].id) == 0);
		CHECK(asked == app.cloud.accounts[1].uses);
	}
	answer("other");
	CHECK(strstr(app.dialog.body, "hanako@example.com") != NULL);
	CHECK(click(CANCEL));
	context = "";
}

/* Cancels, late answers, a closed window, a page left, and pages not to open. */
static void
test_order(void)
{
	int before;
	unsigned count;

	context = "cancel";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	before = host_cloud_cancels();
	CHECK(click(CANCEL));
	CHECK(host_cloud_cancels() == before + 1);
	count = app.cloud.count;
	answer("ok");
	CHECK(!app.dialog.open);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_NONE);
	CHECK(app.cloud.count == count + 1U);

	context = "end before open";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	answer("ok");
	draw();
	CHECK(!app.dialog.open);
	CHECK(app.cloud.count == 4U);

	context = "double press";
	fresh("three", "ok");
	CHECK(click(ADD_FIRST + (int)KL_ONLINE_SERVICE_GOOGLE));
	CHECK(click(PRIMARY));
	CHECK(!click(PRIMARY));
	CHECK(click(CANCEL));

	context = "window closed";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	before = host_cloud_cancels();
	se_cloud_close(&app);
	CHECK(host_cloud_cancels() == before + 1);
	CHECK(!app.dialog.open);

	context = "page left";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	before = host_cloud_cancels();
	se_ui_go(&app, SE_PAGE_HOME);
	CHECK(host_cloud_cancels() == before + 1);
	CHECK(!app.dialog.open);

	context = "http page";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	{
		char last[20000];

		(void)snprintf(last, sizeof(last), "%s", host_cloud_launched());
		answer("open-http");
		CHECK(strcmp(last, host_cloud_launched()) == 0);
	}
	CHECK(app.dialog.error[0] != '\0');
	CHECK(!click(PRIMARY));
	CHECK(click(CANCEL));

	context = "browser";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	answer("open");
	CHECK(strncmp(host_cloud_launched(), "browser https://login.microsoftonline.com/", 42) == 0);
	CHECK(click(PRIMARY));
	CHECK(strncmp(host_cloud_launched(), "browser https://", 16) == 0);

	/* The minutes left, and the link's "Copied." for a moment. */
	context = "minutes";
	CHECK(strstr(app.dialog.body, "15 ") != NULL);
	CHECK(se_dialog_wait(&app) <= 60000);
	pass(60000U);
	CHECK(strstr(app.dialog.body, "14 ") != NULL);
	context = "copy";
	CHECK(click(LINK));
	CHECK(click(LINK));
	CHECK(strstr(host_cloud_copied(), "adminconsent") != NULL);
	CHECK(strcmp(app.dialog.link, "Copied.") == 0);
	CHECK(se_dialog_wait(&app) <= 2000);
	pass(2000U);
	CHECK(strcmp(app.dialog.link, "Copy the link") == 0);
	CHECK(click(CANCEL));
	context = "";
}

/* Tells whether bytes of the typed password are anywhere in the popup or the page. */
static int
password_kept(
	const char *secret)
{
	size_t length;
	const unsigned char *bytes;
	size_t index;

	length = strlen(secret);
	bytes = (const unsigned char *)&app.dialog;
	for (index = 0; index + length <= sizeof(app.dialog); index++) {
		if (memcmp(bytes + index, secret, length) == 0)
			return 1;
	}
	bytes = (const unsigned char *)&app.cloud;
	for (index = 0; index + length <= sizeof(app.cloud); index++) {
		if (memcmp(bytes + index, secret, length) == 0)
			return 1;
	}
	return 0;
}

/* Tells whether every byte of the popup's fields is 0. */
static int
fields_wiped(void)
{
	size_t index;
	int field;

	for (field = 0; field < SE_DIALOG_FIELDS; field++) {
		for (index = 0; index < sizeof(app.dialog.fields[field].text); index++) {
			if (app.dialog.fields[field].text[index] != '\0')
				return 0;
		}
	}
	return 1;
}

/* Types an address (when empty) and the password "abcabc". */
static void
type_password(
	int with_address)
{
	int round;

	if (with_address) {
		key(KEY_A, 0);
		key(KEY_B, 0);
		key(SE_KEY_TAB, 0);
	}
	for (round = 0; round < 2; round++) {
		key(KEY_A, 0);
		key(KEY_B, 0);
		key(KEY_C, 0);
	}
}

/* The mail of an Apple account, which nothing keeps: one that is on can be turned off, and not on again. */
static void
test_apple_mail(void)
{
	const struct se_cloud_account *account;

	/* On, as an earlier version left it. */
	context = "apple mail";
	fresh("apple", "ok");
	account = &app.cloud.accounts[0];
	CHECK(app.cloud.count == 1U);
	CHECK((account->uses & KL_ONLINE_USE_MAIL) != 0U && (account->offered & KL_ONLINE_USE_MAIL) != 0U);

	/* Turned off. */
	CHECK(click(ACCOUNT_FIRST));
	draw();
	CHECK((account->uses & KL_ONLINE_USE_MAIL) == 0U);
	CHECK((account->offered & KL_ONLINE_USE_MAIL) == 0U && (account->offered & KL_ONLINE_USE_CALENDAR) != 0U);

	/* No switch to turn it on with; the calendar's still works. */
	CHECK(!click(ACCOUNT_FIRST));
	CHECK(click(ACCOUNT_FIRST + 1));
	CHECK(account->uses == KL_ONLINE_USE_CALENDAR);
	context = "";
}

/* The Apple account: its password goes to the library and nowhere else. */
static void
test_password(void)
{
	unsigned service;
	unsigned uses;
	char id[33];
	char address[256];
	char password[256];

	context = "password";
	fresh("three", "ok");
	CHECK(click(ADD_FIRST + (int)KL_ONLINE_SERVICE_APPLE));
	CHECK(app.dialog.switch_count == 1U);
	CHECK(strcmp(app.dialog.switch_labels[0], "Calendar") == 0);
	texts_fit();
	CHECK(click(PRIMARY));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_PASSWORD);
	CHECK(!click(PRIMARY));
	texts_fit();
	type_password(1);
	CHECK(strcmp(se_dialog_text(&app, 1U), "abcabc") == 0);
	CHECK(click(PRIMARY));
	CHECK(app.dialog.busy);
	CHECK(fields_wiped());
	CHECK(!password_kept("abcabc"));
	host_cloud_sign_in_last(&service, id, &uses, address, password);
	CHECK(service == KL_ONLINE_SERVICE_APPLE);
	CHECK(uses == KL_ONLINE_USE_CALENDAR);
	CHECK(strcmp(address, "ab") == 0);
	CHECK(strcmp(password, "abcabc") == 0);
	texts_fit();

	/* Refused: the address stays, the password is gone. */
	answer("bad");
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_PASSWORD);
	CHECK(app.dialog.error[0] != '\0');
	CHECK(strcmp(se_dialog_text(&app, 0U), "ab") == 0);
	CHECK(se_dialog_length(&app, 1U) == 0U);
	CHECK(!password_kept("abcabc"));
	texts_fit();

	/* Closed: gone. */
	type_password(0);
	key(SE_KEY_ESC, 0);
	CHECK(!app.dialog.open);
	CHECK(fields_wiped());
	CHECK(!password_kept("abcabc"));

	/* Left alone: closed and gone. */
	context = "idle";
	CHECK(click(ADD_FIRST + (int)KL_ONLINE_SERVICE_APPLE));
	CHECK(click(PRIMARY));
	type_password(1);
	pass(120001U);
	CHECK(!app.dialog.open);
	CHECK(fields_wiped());
	CHECK(!password_kept("abcabc"));

	/* The window's end: gone. */
	context = "window";
	CHECK(click(ADD_FIRST + (int)KL_ONLINE_SERVICE_APPLE));
	CHECK(click(PRIMARY));
	type_password(1);
	se_cloud_close(&app);
	CHECK(!app.dialog.open);
	CHECK(fields_wiped());
	CHECK(!password_kept("abcabc"));
	context = "";
}

/* Long texts and newlines: cut between characters, never longer than their room. */
static void
test_texts(void)
{
	static char body[SE_DIALOG_BODY_BYTES + 1];
	size_t index;
	size_t length;

	context = "long text";
	fresh("three", "ok");
	se_dialog_open(&app, NULL, NULL);
	for (length = 0; length + 3U <= SE_DIALOG_BODY_BYTES - 1U; length += 3U)
		memcpy(body + length, "\xe3\x81\x82", 3U);
	body[length] = '\0';
	CHECK(length == SE_DIALOG_BODY_BYTES - 1U);
	se_dialog_step(&app, "t", 0U, 0U, body, NULL, 0);
	CHECK(strlen(app.dialog.body) == SE_DIALOG_BODY_BYTES - 1U);
	CHECK(utf8_whole(app.dialog.body));

	/* One byte more at the front: the last character no longer fits whole. */
	memmove(body + 1, body, length + 1U);
	body[0] = 'x';
	se_dialog_step(&app, "t", 0U, 0U, body, NULL, 0);
	CHECK(strlen(app.dialog.body) == SE_DIALOG_BODY_BYTES - 3U);
	CHECK(utf8_whole(app.dialog.body));

	/* The other texts cut the same way. */
	for (index = 0; index < 600U; index += 3U)
		memcpy(body + index, "\xe3\x81\x82", 3U);
	body[600] = '\0';
	se_dialog_error(&app, body);
	CHECK(strlen(app.dialog.error) == 510U);
	CHECK(utf8_whole(app.dialog.error));
	se_dialog_link(&app, body);
	CHECK(strlen(app.dialog.link) == 63U);
	CHECK(utf8_whole(app.dialog.link));
	se_dialog_step(&app, body, 0U, 0U, "one\ntwo\n\nthree", body, 0);
	CHECK(strlen(app.dialog.title) == 318U);
	CHECK(utf8_whole(app.dialog.title));
	CHECK(strlen(app.dialog.primary) == 63U);
	CHECK(utf8_whole(app.dialog.primary));
	CHECK(lines_of(app.dialog.body, 14U) == 3);
	draw();
	se_dialog_close(&app);
	context = "";
}

/* Starts the Welcome on a scene and goes Next to the Accounts step, or to Look where it is left out. */
static void
welcome(
	const char *scene)
{
	int presses;

	fresh(scene, "ok");
	se_welcome_start(&app);
	draw();
	for (presses = 0; presses < 6; presses++) {
		if (app.welcome_step == STEP_CLOUD || app.welcome_step == STEP_LOOK)
			break;
		(void)se_welcome_press(&app, SE_WELCOME_NEXT);
		draw();
	}
}

/* Counts the dots of the Welcome's bar: the runs across its middle that are not its ground. */
static int
dots(void)
{
	const struct kl_rect *panel;
	uint32_t ground;
	int inside;
	int count;
	int middle;
	int x;
	int y;

	panel = &app.layout.page;
	y = panel->y + panel->height - se_welcome_bar_height() / 2;
	middle = panel->x + panel->width / 2;
	ground = pixels[(size_t)y * (size_t)width + (size_t)(middle - 120)];
	inside = 0;
	count = 0;
	for (x = middle - 110; x < middle + 110; x++) {
		if (pixels[(size_t)y * (size_t)width + (size_t)x] == ground) {
			inside = 0;
			continue;
		}
		if (!inside)
			count++;
		inside = 1;
	}
	return count;
}

/* Walks the page's controls with Tab until the keyboard leaves them; returns how many there were. */
static unsigned
walk(
	int *controls)
{
	unsigned count;

	for (count = 0U; count < WALK; count++) {
		key(SE_KEY_TAB, 0U);
		if (app.cloud.focus == 0)
			break;
		controls[count] = app.cloud.focus;
	}
	return count;
}

/* Starts over on a scene with the Cloud page never shown: no connection and no list yet. */
static void
unopened(
	const char *scene)
{
	fresh(scene, "ok");
	se_dialog_close(&app);
	se_cloud_close(&app);
	se_cloud_poll(&app);
	memset(&app.cloud, 0, sizeof(app.cloud));
	se_ui_go(&app, SE_PAGE_HOME);
}

/* "cloud add SERVICE": the popup of the service opens once the list is in, and only over an idle page. */
static void
test_add_word(void)
{
	unsigned service;
	uint32_t request;
	int cancels;

	/* The page was never shown: the popup opens after the list came. */
	context = "add-first";
	unopened("three");
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_GOOGLE);
	CHECK(app.page == SE_PAGE_CLOUD);
	CHECK(!app.dialog.open);
	draw();
	draw();
	CHECK(app.dialog.open);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_USES);
	CHECK(app.cloud.popup.service == KL_ONLINE_SERVICE_GOOGLE);

	/* The list is already there: at once, and again after a cancel. */
	context = "add-listed";
	fresh("three", "ok");
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_APPLE);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_USES);
	CHECK(app.cloud.popup.service == KL_ONLINE_SERVICE_APPLE);
	CHECK(click(CANCEL));
	CHECK(!app.dialog.open);
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_APPLE);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_USES);
	CHECK(click(CANCEL));

	/* A sign-in under way is left as it is, and nothing opens after it. */
	context = "add-busy";
	fresh("three", "ok");
	add_to_wait(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	service = app.cloud.popup.service;
	request = app.cloud.popup.request;
	cancels = host_cloud_cancels();
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_GOOGLE);
	draw();
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
	CHECK(app.cloud.popup.service == service);
	CHECK(app.cloud.popup.request == request);
	CHECK(host_cloud_cancels() == cancels);
	CHECK(click(CANCEL));
	draw();
	CHECK(!app.dialog.open);

	/* A popup of another page keeps the page it is on. */
	context = "add-other-page";
	fresh("three", "ok");
	se_ui_go(&app, SE_PAGE_USERS);
	se_dialog_open(&app, NULL, NULL);
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_GOOGLE);
	CHECK(app.dialog.open);
	CHECK(app.page == SE_PAGE_USERS);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_NONE);
	se_dialog_close(&app);

	/* A service this system cannot add gets no popup. */
	context = "add-unoffered";
	unopened("apple");
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_GOOGLE);
	draw();
	draw();
	CHECK(app.page == SE_PAGE_CLOUD);
	CHECK(!app.dialog.open);

	/* The page was left before the list came: the request is gone. */
	context = "add-left";
	unopened("three");
	se_cloud_add_show(&app, KL_ONLINE_SERVICE_GOOGLE);
	se_ui_go(&app, SE_PAGE_HOME);
	draw();
	draw();
	se_ui_go(&app, SE_PAGE_CLOUD);
	draw();
	draw();
	CHECK(!app.dialog.open);

	/* The words of the request. */
	context = "add-words";
	CHECK(se_cloud_add_word("cloud add microsoft-work") == KL_ONLINE_SERVICE_MICROSOFT_WORK);
	CHECK(se_cloud_add_word("cloud add microsoft-personal") == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	CHECK(se_cloud_add_word("cloud add google") == KL_ONLINE_SERVICE_GOOGLE);
	CHECK(se_cloud_add_word("cloud add apple") == KL_ONLINE_SERVICE_APPLE);
	CHECK(se_cloud_add_word("cloud add") == 0U);
	CHECK(se_cloud_add_word("cloud add ") == 0U);
	CHECK(se_cloud_add_word("cloud add googles") == 0U);
	CHECK(se_cloud_add_word("cloud address google") == 0U);
	CHECK(se_cloud_add_word("") == 0U);
	context = "";
}

/* The Welcome's Accounts step. */
static void
test_welcome(void)
{
	static const int offered[] = { 100, 101, 102, 301, 302, 303, 304 };
	static const int offline[] = { 100, 101, 102 };
	int controls[WALK];
	unsigned count;
	unsigned at;
	int cancels;
	int service;

	context = "welcome";
	welcome("work");
	CHECK(app.welcome_step == STEP_CLOUD);
	CHECK(dots() == 7);
	CHECK(!click(ACCOUNT_FIRST + PART_DETAILS));
	CHECK(!click(MAIL_LINK));

	/* The keyboard goes through the switches and the Add buttons alone. */
	count = walk(controls);
	CHECK(count == sizeof(offered) / sizeof(offered[0]));
	for (at = 0U; at < count && at < sizeof(offered) / sizeof(offered[0]); at++)
		CHECK(controls[at] == offered[at]);

	/* Alt+Left goes Back even while a control has the keyboard, and the ring does not follow. */
	key(SE_KEY_TAB, 0U);
	key(SE_KEY_LEFT, SE_MOD_ALT);
	CHECK(app.welcome_step == STEP_NETWORK);
	CHECK(app.cloud.focus == 0);

	/* Add opens the Cloud page's popup, and leaving the step gives the sign-in up. */
	context = "welcome popup";
	welcome("work");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	texts_fit();
	cancels = host_cloud_cancels();
	(void)se_welcome_press(&app, SE_WELCOME_NEXT);
	draw();
	CHECK(app.welcome_step == STEP_LOOK);
	CHECK(!app.dialog.open);
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_NONE);
	CHECK(host_cloud_cancels() == cancels + 1);

	/* The Welcome started again over a sign-in gives it up too. */
	welcome("work");
	add_to_wait(KL_ONLINE_SERVICE_GOOGLE);
	cancels = host_cloud_cancels();
	se_welcome_start(&app);
	draw();
	CHECK(!app.dialog.open);
	CHECK(host_cloud_cancels() == cancels + 1);

	/* A sign-in the account asks for is offered on its row. */
	welcome("three");
	CHECK(click(ACCOUNT_FIRST + ACCOUNT_PARTS + PART_SIGN_IN));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_WAIT);
	se_dialog_dismiss(&app);
	draw();

	/* Without a network no Add is pressed, by the pointer or the keyboard. */
	context = "welcome offline";
	welcome("work");
	host_network_fake(&app, "down");
	app.dirty = 1;
	draw();
	for (service = KL_ONLINE_SERVICE_MICROSOFT_WORK; service <= (int)KL_ONLINE_SERVICE_APPLE; service++)
		CHECK(!click(ADD_FIRST + service));
	se_cloud_press(&app, ADD_FIRST + KL_ONLINE_SERVICE_GOOGLE);
	CHECK(!app.dialog.open);
	count = walk(controls);
	CHECK(count == sizeof(offline) / sizeof(offline[0]));
	for (at = 0U; at < count && at < sizeof(offline) / sizeof(offline[0]); at++)
		CHECK(controls[at] == offline[at]);
	host_network_fake(&app, "wifi");

	/* Without the accounts the step and its dot are not there. */
	context = "welcome unsupported";
	welcome("unsupported");
	CHECK(app.welcome_step == STEP_LOOK);
	CHECK(dots() == 6);

	/* The page has its controls again after the Welcome. */
	context = "after welcome";
	fresh("work", "ok");
	CHECK(app.welcome == 0);
	CHECK(click(ACCOUNT_FIRST + PART_DETAILS));
	CHECK(app.cloud.popup.step == SE_CLOUD_STEP_DETAILS);
	se_dialog_dismiss(&app);
	draw();
	context = "";
}

/* Opens the window at a size and a language. */
static void
start(
	int new_width,
	const char *language)
{
	int error;

	width = new_width;
	height = 1000;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL)
		exit(1);
	error = kl_canvas_init(&canvas, pixels, (size_t)width, width, height);
	if (error != 0)
		exit(1);
	memset(&app, 0, sizeof(app));
	app.now = 3723000U;
	host_network_fake(&app, "wifi");
	host_cloud_fake("three", "ok");
	se_palette_set();
	se_look_open(&app, NULL);
	se_ui_init(&app, &text, SE_PAGE_HOME);
	if (language != NULL)
		(void)kl_tr_open_directory("userland/desktop/locale", "settings", language);
	app.kl_app = (struct kl_app *)&app;
	app.kl_window = (struct kl_window *)&app;
	se_ui_draw(&app, &canvas);
}

/* Closes the window of start. */
static void
stop(void)
{
	se_dialog_close(&app);
	se_cloud_close(&app);
	se_look_close(&app);
	se_storage_close(&app);
	kl_scroller_destroy(app.kinetic.scroller);
	kl_canvas_release(&canvas);
	free(pixels);
}

int
main(void)
{
	static const char *const languages[] = { NULL, "ja", "de", "fr", "es", "zh" };
	static const int widths[] = { 1180, 760 };
	const char *font;
	const char *fallback;
	char home[1024];
	size_t language;
	size_t size;
	int found;
	int error;

	/* A home of its own, and the fonts (a CJK one of the host for ja and zh, where there is one). */
	if (getcwd(home, sizeof(home) - 64) == NULL)
		return 1;
	strcat(home, "/build/tmp/settings-cloud-dialog-home");
	(void)mkdir(home, 0700);
	setenv("HOME", home, 1);
	font = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fallback = "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf";
	found = access(fallback, R_OK);
	if (found != 0)
		fallback = NULL;
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&text, font, fallback);
	if (error != 0) {
		printf("FAIL (font %d)\n", error);
		return 1;
	}

	/* Everything in English; the steps and ends again in each language at each width. */
	start(1180, NULL);
	test_steps();
	test_account();
	test_order();
	test_apple_mail();
	test_password();
	test_texts();
	test_welcome();
	test_add_word();
	stop();
	for (language = 1; language < sizeof(languages) / sizeof(languages[0]); language++) {
		for (size = 0; size < sizeof(widths) / sizeof(widths[0]); size++) {
			printf("LANGUAGE %s width %d\n", languages[language], widths[size]);
			start(widths[size], languages[language]);
			test_steps();
			test_account();
			test_welcome();
			stop();
		}
	}
	kl_text_close(&text);

	printf("checks %d, failed %d\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		(void)fflush(stdout);
		return 1;
	}
	printf("PASS\n");
	(void)fflush(stdout);
	return 0;
}
