/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Cloud page's popup: adding an online account, signing one in again,
 * its details and its removal (libkeiland's kl_online_accounts_*, the
 * popup of dialog.c).
 *
 *   step      shows                                   goes on to
 *   USES      a switch for each use, all on           Apple: PASSWORD, else WAIT
 *   WAIT      the sign-in in the browser, the         the sign-in's end; "Ask an
 *             minutes left                            administrator": ADMIN beside
 *   ADMIN     the administrator's link                "Sign in again": WAIT
 *   POLICY    the organization's code                 closed
 *   PASSWORD  an address and an app's password        the sign-in's end
 *   RESULT    what did not happen                     closed, or "Try again"
 *   DETAILS   the account and what it is used for     CONFIRM
 *   CONFIRM   whether to remove the account           removed: closed
 *   MORE      a use the service must be asked for     WAIT or PASSWORD
 *
 * A sign-in's end OK asks for the list again: a use asked for and not
 * given is told in RESULT, otherwise the popup closes.  A closed popup, a
 * page left and the window's end cancel a sign-in that waits; answers of
 * requests no longer waited for are dropped.  A password goes from its
 * field straight to the library, and the field is wiped at once.  No
 * address, password, link or code is logged.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The program that opens a page, found on PATH. */
#define CLOUD_BROWSER		"browser"

/* The page that tells how to make an app-specific password, and Apple's account page. */
#define CLOUD_APPLE_HELP	"https://support.apple.com/102654"
#define CLOUD_APPLE_PAGE	"https://account.apple.com"

/* The most bytes of a page the browser is given. */
#define CLOUD_URL_MOST		16384U

/* How long a sign-in may take (the service gives it up then), a minute, and how long a link says it was copied. */
#define CLOUD_SIGN_IN_MS	900000U
#define CLOUD_MINUTE_MS		60000U
#define CLOUD_COPIED_MS		2000U

/* The limits of the address and the password fields. */
#define CLOUD_PASSWORD_MOST	128U

/* The number in a policy's code that means the application is not assigned to the user. */
#define CLOUD_NOT_ASSIGNED	"50105"

static void popup_open(struct se_app *app);
static void popup_close(struct se_app *app);
static void popup_act(struct se_app *app, unsigned action);
static int popup_ready(const struct se_app *app);
static void popup_primary(struct se_app *app);
static void popup_link(struct se_app *app);
static void popup_alarm(struct se_app *app);
static void uses_step(struct se_app *app);
static void uses_primary(struct se_app *app);
static void sign_in_go(struct se_app *app);
static void sign_in_again(struct se_app *app);
static void wait_start(struct se_app *app);
static void wait_step(struct se_app *app);
static void wait_body(struct se_app *app, char *body, size_t size);
static unsigned wait_minutes(const struct se_app *app);
static void wait_alarm(struct se_app *app);
static void admin_step(struct se_app *app, int beside);
static void policy_step(struct se_app *app);
static void password_step(struct se_app *app, const char *error);
static void password_primary(struct se_app *app);
static void result_step(struct se_app *app, unsigned result);
static void result_words(const struct se_cloud_popup *popup, unsigned result, char *words, size_t size);
static void missing_step(struct se_app *app, unsigned missing);
static void details_step(struct se_app *app);
static void details_body(const struct se_cloud_account *account, char *body, size_t size);
static void details_when(int64_t used, char *words, size_t size);
static void confirm_step(struct se_app *app);
static void confirm_body(unsigned service, char *body, size_t size);
static void confirm_primary(struct se_app *app);
static void more_step(struct se_app *app);
static void answer_open(struct se_app *app, const struct kl_online_answer *answer);
static void answer_end(struct se_app *app, const struct kl_online_answer *answer);
static void answer_listed(struct se_app *app, const struct kl_online_answer *answer);
static void answer_removed(struct se_app *app, const struct kl_online_answer *answer);
static int url_valid(const char *url);
static void url_keep(char *to, size_t size, const char *url);
static void browser_open(struct se_app *app, const char *url);
static void copy_text(struct se_app *app, const char *text);
static void link_restore(struct se_app *app);
static const struct se_cloud_account *popup_account(const struct se_app *app);
static void popup_take(struct se_app *app, const struct se_cloud_account *account);
static const char *vendor_name(unsigned service);
static const char *vendor_page(unsigned service);
static const char *use_sentence(unsigned use);
static const char *off_sentence(unsigned use);
static void text_line_add(char *body, size_t size, const char *line);

/*
 * Starts adding an account of a service: its uses are asked first.
 */
void
se_cloud_dialog_add(
	struct se_app *app,
	unsigned service)
{
	struct se_cloud_popup *popup;

	/* Only with a connection to ask. */
	if (app->cloud.handle == NULL)
		return;

	/* A new account: every use its service has (the mail of an Apple account is added in Mail). */
	popup_open(app);
	popup = &app->cloud.popup;
	popup->service = service;
	popup->uses = KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE;
	if (service == KL_ONLINE_SERVICE_APPLE)
		popup->uses = KL_ONLINE_USE_CALENDAR;
	uses_step(app);
}

/*
 * Signs an account of the list in again, with the uses it has.
 */
void
se_cloud_dialog_sign_in(
	struct se_app *app,
	unsigned index)
{
	/* An account of the list, with a connection. */
	if (app->cloud.handle == NULL || index >= app->cloud.count)
		return;

	/* The account, then the browser or the password. */
	popup_open(app);
	popup_take(app, &app->cloud.accounts[index]);
	sign_in_go(app);
}

/*
 * Shows an account's details, from which it can be removed.
 */
void
se_cloud_dialog_details(
	struct se_app *app,
	unsigned index)
{
	/* An account of the list, with a connection. */
	if (app->cloud.handle == NULL || index >= app->cloud.count)
		return;

	/* The account. */
	popup_open(app);
	popup_take(app, &app->cloud.accounts[index]);
	details_step(app);
}

/*
 * Asks the user for a use of an account the service has to agree to,
 * unless another popup is open or the page was left.
 */
void
se_cloud_dialog_more(
	struct se_app *app,
	unsigned index,
	unsigned uses)
{
	/* Only over the page itself. */
	if (app->cloud.handle == NULL || index >= app->cloud.count)
		return;
	if (app->dialog.open != 0 || app->page != SE_PAGE_CLOUD)
		return;

	/* The account with the uses asked. */
	popup_open(app);
	popup_take(app, &app->cloud.accounts[index]);
	app->cloud.popup.uses = uses;
	more_step(app);
}

/*
 * Takes an answer of the library that the popup may be waiting for.
 */
void
se_cloud_dialog_answer(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	const struct se_cloud_popup *popup;

	/* Nothing waited for, or an answer of its own accord. */
	popup = &app->cloud.popup;
	if (popup->step == SE_CLOUD_STEP_NONE || answer->request == 0U)
		return;

	/* The sign-in's page, or its end. */
	if (answer->request == popup->request) {
		if (answer->kind == KL_ONLINE_ANSWER_OPEN) {
			answer_open(app, answer);
			return;
		}
		if (answer->kind == KL_ONLINE_ANSWER_END)
			answer_end(app, answer);
		return;
	}

	/* The list after a sign-in, or the end of a removal. */
	if (answer->request == popup->listing && answer->kind == KL_ONLINE_ANSWER_ACCOUNTS) {
		answer_listed(app, answer);
		return;
	}
	if (answer->request == popup->removing && answer->kind == KL_ONLINE_ANSWER_END)
		answer_removed(app, answer);
}

/*
 * Forgets what the popup waited for: a lost connection answers nothing
 * more.
 */
void
se_cloud_dialog_lost(
	struct se_app *app)
{
	struct se_cloud_popup *popup;

	/* No popup, or nothing waiting. */
	popup = &app->cloud.popup;
	if (popup->step == SE_CLOUD_STEP_NONE)
		return;

	/* A sign-in that was lost failed. */
	if (popup->request != 0U) {
		popup->request = 0U;
		result_step(app, KL_ONLINE_FAILED);
		return;
	}

	/* The list after a sign-in: the page asks again when it is back. */
	if (popup->listing != 0U) {
		popup_close(app);
		return;
	}

	/* A removal that was lost is said, and may be tried again. */
	if (popup->removing != 0U) {
		popup->removing = 0U;
		confirm_step(app);
		se_dialog_error(app, kl_tr("The account could not be removed."));
	}
}

/*
 * Closes the popup when it is open (before the connection goes).
 */
void
se_cloud_dialog_end(
	struct se_app *app)
{
	/* Only the popup of the page. */
	if (app->cloud.popup.step != SE_CLOUD_STEP_NONE)
		popup_close(app);
}

/* Opens the popup, its state of the Cloud page's cleared. */
static void
popup_open(
	struct se_app *app)
{
	/* What an earlier popup waited for goes first. */
	se_cloud_dialog_end(app);
	memset(&app->cloud.popup, 0, sizeof(app->cloud.popup));

	/* The popup, the page's. */
	se_dialog_open(app, popup_act, popup_ready);
}

/* Cancels a sign-in that waits, and closes the popup. */
static void
popup_close(
	struct se_app *app)
{
	struct se_cloud_popup *popup;

	/* The sign-in given up. */
	popup = &app->cloud.popup;
	if (popup->request != 0U && app->cloud.handle != NULL)
		(void)kl_online_accounts_cancel(app->cloud.handle, popup->request);

	/* Nothing kept, nothing waited for. */
	memset(popup, 0, sizeof(*popup));
	se_dialog_close(app);
}

/* Hears the popup's buttons, Enter, Esc, the idle time and the alarm. */
static void
popup_act(
	struct se_app *app,
	unsigned action)
{
	const struct se_cloud_popup *popup;

	/* What was done. */
	popup = &app->cloud.popup;
	switch (action) {
	case SE_DIALOG_PRIMARY:
		popup_primary(app);
		break;
	case SE_DIALOG_CANCEL:
		popup_close(app);
		break;
	case SE_DIALOG_BACK:
		if (popup->step == SE_CLOUD_STEP_ADMIN && popup->request != 0U)
			wait_step(app);
		break;
	case SE_DIALOG_LINK:
		popup_link(app);
		break;
	case SE_DIALOG_OTHER:
		if (popup->step == SE_CLOUD_STEP_DETAILS)
			confirm_step(app);
		break;
	case SE_DIALOG_IDLE:
		/* A password left alone is not kept. */
		if (popup->step == SE_CLOUD_STEP_PASSWORD)
			popup_close(app);
		break;
	case SE_DIALOG_ALARM:
		popup_alarm(app);
		break;
	default:
		break;
	}
}

/* Tells whether the step's button may be pressed. */
static int
popup_ready(
	const struct se_app *app)
{
	const struct se_cloud_popup *popup;
	size_t address;
	size_t password;
	unsigned index;
	int on;

	/* By the step. */
	popup = &app->cloud.popup;
	switch (popup->step) {
	case SE_CLOUD_STEP_USES:
		/* One use at least. */
		for (index = 0U; index < app->dialog.switch_count; index++) {
			on = se_dialog_switched(app, index);
			if (on != 0)
				return 1;
		}
		return 0;
	case SE_CLOUD_STEP_WAIT:
		/* A page to open again. */
		return popup->url[0] != '\0';
	case SE_CLOUD_STEP_PASSWORD:
		/* Both fields filled. */
		address = se_dialog_length(app, 0U);
		password = se_dialog_length(app, 1U);
		return address != 0U && password != 0U;
	default:
		break;
	}

	/* The others may always be pressed. */
	return 1;
}

/* Carries out the step's button. */
static void
popup_primary(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	int ready;

	/* A button the step does not take yet does nothing. */
	popup = &app->cloud.popup;
	ready = popup_ready(app);
	if (ready == 0)
		return;

	/* By the step. */
	switch (popup->step) {
	case SE_CLOUD_STEP_USES:
		uses_primary(app);
		break;
	case SE_CLOUD_STEP_WAIT:
		browser_open(app, popup->url);
		break;
	case SE_CLOUD_STEP_ADMIN:
		/* The sign-in given up, and started again. */
		sign_in_again(app);
		break;
	case SE_CLOUD_STEP_PASSWORD:
		password_primary(app);
		break;
	case SE_CLOUD_STEP_RESULT:
		sign_in_go(app);
		break;
	case SE_CLOUD_STEP_MORE:
		sign_in_go(app);
		break;
	case SE_CLOUD_STEP_CONFIRM:
		confirm_primary(app);
		break;
	default:
		/* POLICY's and DETAILS's Close. */
		popup_close(app);
		break;
	}
}

/* Carries out the step's link. */
static void
popup_link(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	const char *page;

	/* By the step. */
	popup = &app->cloud.popup;
	switch (popup->step) {
	case SE_CLOUD_STEP_WAIT:
		/* The administrator's page, the sign-in left waiting. */
		admin_step(app, 1);
		break;
	case SE_CLOUD_STEP_ADMIN:
		copy_text(app, popup->admin_url);
		break;
	case SE_CLOUD_STEP_POLICY:
		copy_text(app, app->dialog.shown);
		break;
	case SE_CLOUD_STEP_PASSWORD:
		browser_open(app, CLOUD_APPLE_HELP);
		break;
	case SE_CLOUD_STEP_DETAILS:
		page = vendor_page(popup->service);
		browser_open(app, page);
		break;
	default:
		break;
	}
}

/* The time asked for has come: the minutes left, or a link that said Copied. */
static void
popup_alarm(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	char body[SE_DIALOG_BODY_BYTES];

	/* A link that said it was copied says its own words again. */
	popup = &app->cloud.popup;
	if (popup->copied != 0U && app->now >= popup->copied) {
		popup->copied = 0U;
		link_restore(app);
	}

	/* The minutes left of the sign-in. */
	if (popup->step == SE_CLOUD_STEP_WAIT) {
		wait_body(app, body, sizeof(body));
		se_dialog_text_set(app, body);
		wait_alarm(app);
		return;
	}

	/* A link still to say its own words again. */
	if (popup->copied != 0U)
		se_dialog_alarm(app, popup->copied);
}

/* Asks which uses a new account is for. */
static void
uses_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	const char *note;

	/* An Apple account: the calendar, and where its mail is added. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_USES;
	if (popup->service == KL_ONLINE_SERVICE_APPLE) {
		se_dialog_step(app, se_cloud_service_name(popup->service), 0U, 0U,
		    kl_tr("Choose what to use on this computer. To use iCloud Mail, add it in Mail with Other (IMAP)."), kl_tr("Next"), 0);
		se_dialog_switch(app, kl_tr("Calendar"), NULL, (popup->uses & KL_ONLINE_USE_CALENDAR) != 0U);
		return;
	}

	/* The service's name over what the page asks. */
	se_dialog_step(app, se_cloud_service_name(popup->service), 0U, 0U,
	    kl_tr("Choose what to use on this computer. Only the permissions for the chosen things are asked for."), kl_tr("Sign in with a browser"), 0);

	/* A switch for each use the service has. */
	se_dialog_switch(app, kl_tr("Mail"), NULL, (popup->uses & KL_ONLINE_USE_MAIL) != 0U);
	se_dialog_switch(app, kl_tr("Calendar"), NULL, (popup->uses & KL_ONLINE_USE_CALENDAR) != 0U);

	/* The storage, with the service's name for it. */
	note = "Google Drive";
	if (popup->service == KL_ONLINE_SERVICE_MICROSOFT_WORK)
		note = "OneDrive for Business";
	if (popup->service == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL)
		note = "OneDrive";
	se_dialog_switch(app, kl_tr("Storage"), note, (popup->uses & KL_ONLINE_USE_STORAGE) != 0U);
}

/* Takes the uses chosen and goes on to sign in. */
static void
uses_primary(
	struct se_app *app)
{
	static const unsigned uses[SE_DIALOG_SWITCHES] = {
		KL_ONLINE_USE_MAIL,
		KL_ONLINE_USE_CALENDAR,
		KL_ONLINE_USE_STORAGE
	};
	struct se_cloud_popup *popup;
	unsigned first;
	unsigned index;
	int on;

	/* The switches that are on; an Apple account's only one is the calendar's. */
	popup = &app->cloud.popup;
	popup->uses = 0U;
	first = 0U;
	if (popup->service == KL_ONLINE_SERVICE_APPLE)
		first = 1U;
	for (index = 0U; index + first < SE_DIALOG_SWITCHES; index++) {
		on = se_dialog_switched(app, index);
		if (on != 0)
			popup->uses |= uses[index + first];
	}

	/* The browser or the password. */
	sign_in_go(app);
}

/* Goes on to sign in: a password for Apple, the browser for the others. */
static void
sign_in_go(
	struct se_app *app)
{
	/* Apple takes an app's password. */
	if (app->cloud.popup.service == KL_ONLINE_SERVICE_APPLE) {
		password_step(app, NULL);
		return;
	}

	/* The others open the browser. */
	wait_start(app);
}

/* Gives up the sign-in that waits and starts it again. */
static void
sign_in_again(
	struct se_app *app)
{
	struct se_cloud_popup *popup;

	/* The old one cancelled. */
	popup = &app->cloud.popup;
	if (popup->request != 0U) {
		(void)kl_online_accounts_cancel(app->cloud.handle, popup->request);
		popup->request = 0U;
	}

	/* A new one. */
	sign_in_go(app);
}

/* Asks the library to sign in through the browser, and waits for its page. */
static void
wait_start(
	struct se_app *app)
{
	struct kl_online_sign_in sign_in;
	struct se_cloud_popup *popup;
	int error;

	/* The account (none for a new one), the uses and what the browser's last page says. */
	popup = &app->cloud.popup;
	popup->url[0] = '\0';
	popup->admin_url[0] = '\0';
	popup->detail[0] = '\0';
	popup->copied = 0U;
	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = popup->service;
	if (popup->id[0] != '\0')
		sign_in.id = popup->id;
	sign_in.uses = popup->uses;
	sign_in.page = kl_tr("You are done in the browser. Close this page and go back to Settings.");
	error = kl_online_accounts_sign_in(app->cloud.handle, &sign_in, &popup->request);
	if (error != 0) {
		se_log("CLOUD sign-in error=%d", error);
		popup->request = 0U;
		result_step(app, KL_ONLINE_FAILED);
		return;
	}

	/* A ring until the page comes. */
	se_log("CLOUD sign-in service=%u uses=0x%x", popup->service, popup->uses);
	popup->started = app->now;
	popup->step = SE_CLOUD_STEP_WAIT;
	se_dialog_step(app, kl_tr("Sign in with the browser"), 0U, 0U, "", NULL, 0);
	se_dialog_cancel_word(app, kl_tr("Cancel"));
	se_dialog_busy(app, kl_tr("Getting ready..."), 1);
}

/* Shows the sign-in waiting in the browser. */
static void
wait_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	char body[SE_DIALOG_BODY_BYTES];

	/* What to do, and how long is left. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_WAIT;
	popup->copied = 0U;
	wait_body(app, body, sizeof(body));
	se_dialog_step(app, kl_tr("Sign in with the browser"), 0U, 0U, body, kl_tr("Open the browser again"), 0);

	/* An administrator's page, where the service has one. */
	if (popup->admin_url[0] != '\0')
		se_dialog_link(app, kl_tr("Ask an administrator"));
	wait_alarm(app);
}

/* Writes the text of the sign-in waiting. */
static void
wait_body(
	struct se_app *app,
	char *body,
	size_t size)
{
	char left[128];
	char number[16];
	unsigned minutes;

	/* The browser is open, and the administrator's way when there is one. */
	body[0] = '\0';
	text_line_add(body, size, kl_tr("The browser is open. This window goes on by itself when you have signed in."));
	if (app->cloud.popup.admin_url[0] != '\0')
		text_line_add(body, size, kl_tr("If the browser says that you need an administrator's approval, press \"Ask an administrator\"."));

	/* The minutes left. */
	minutes = wait_minutes(app);
	(void)snprintf(number, sizeof(number), "%u", minutes);
	(void)kl_tr_format(left, sizeof(left), kl_trn("{1} minute left", "{1} minutes left", (unsigned long)minutes), number, (const char *)NULL);
	text_line_add(body, size, left);
}

/* Reports the whole minutes left of the sign-in, the started one counted. */
static unsigned
wait_minutes(
	const struct se_app *app)
{
	uint64_t passed;
	uint64_t left;

	/* Nothing left after the time. */
	passed = app->now - app->cloud.popup.started;
	if (passed >= CLOUD_SIGN_IN_MS)
		return 0U;

	/* Rounded up. */
	left = CLOUD_SIGN_IN_MS - passed;
	return (unsigned)((left + CLOUD_MINUTE_MS - 1U) / CLOUD_MINUTE_MS);
}

/* Asks to be woken when the minutes left change. */
static void
wait_alarm(
	struct se_app *app)
{
	unsigned minutes;
	uint64_t at;

	/* None after the last. */
	minutes = wait_minutes(app);
	if (minutes == 0U)
		return;

	/* When one minute less is left. */
	at = app->cloud.popup.started + CLOUD_SIGN_IN_MS - (uint64_t)(minutes - 1U) * CLOUD_MINUTE_MS;
	se_dialog_alarm(app, at);
}

/* Shows the page an administrator approves on; beside a sign-in that waits, with Back to it. */
static void
admin_step(
	struct se_app *app,
	int beside)
{
	struct se_cloud_popup *popup;
	char body[SE_DIALOG_BODY_BYTES];

	/* What the organization asks, and what to do. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_ADMIN;
	popup->copied = 0U;
	body[0] = '\0';
	text_line_add(body, sizeof(body),
	    kl_tr("Your organization asks for an administrator's approval before an application may use mail, calendars or files."));
	if (popup->admin_url[0] != '\0')
		text_line_add(body, sizeof(body),
		    kl_tr("Send this link to your administrator, and sign in again after they have approved. The approval is for everyone in the organization. The browser may say that it cannot connect to localhost afterwards; the approval is done all the same."));
	se_dialog_step(app, kl_tr("An administrator has to approve this"), 0U, 0U, body, kl_tr("Sign in again"), beside);
	se_dialog_cancel_word(app, kl_tr("Close"));

	/* The link, to read and to copy. */
	if (popup->admin_url[0] == '\0')
		return;
	se_dialog_show(app, popup->admin_url);
	se_dialog_link(app, kl_tr("Copy the link"));
}

/* Shows that the organization's rules refused this computer, with the code to tell the administrator. */
static void
policy_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	char body[SE_DIALOG_BODY_BYTES];
	char code[SE_CLOUD_DETAIL + 32U];
	char when[32];
	const char *not_assigned;
	const struct tm *local;
	struct tm parts;
	time_t now;

	/* Why. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_POLICY;
	popup->copied = 0U;
	body[0] = '\0';
	not_assigned = strstr(popup->detail, CLOUD_NOT_ASSIGNED);
	if (not_assigned != NULL) {
		text_line_add(body, sizeof(body),
		    kl_tr("Your organization has not given you access to this application. Ask your administrator to assign it to you."));
	} else {
		text_line_add(body, sizeof(body),
		    kl_tr("Your organization's rules, such as allowing only managed devices, refused the sign-in from this computer."));
		text_line_add(body, sizeof(body),
		    kl_tr("Your password is not wrong, and nothing on this computer can change this. Tell your administrator the code below."));
	}
	se_dialog_step(app, kl_tr("Your organization does not allow this sign-in"), 0U, 0U, body, kl_tr("Close"), 0);
	se_dialog_final(app);

	/* The code and the time of it. */
	when[0] = '\0';
	now = time(NULL);
	local = localtime_r(&now, &parts);
	if (local != NULL)
		(void)strftime(when, sizeof(when), "%Y-%m-%d %H:%M", local);
	(void)snprintf(code, sizeof(code), "%s  %s", popup->detail, when);
	se_dialog_show(app, code);
	se_dialog_link(app, kl_tr("Copy the code"));
}

/* Asks for an Apple account's address and app-specific password. */
static void
password_step(
	struct se_app *app,
	const char *error)
{
	struct se_cloud_popup *popup;
	const char *primary;

	/* The words, and the button for a new account or an old one. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_PASSWORD;
	primary = kl_tr("Add");
	if (popup->id[0] != '\0')
		primary = kl_tr("Sign in");
	se_dialog_step(app, se_cloud_service_name(popup->service), 0U, 0U,
	    kl_tr("Enter an app-specific password made at account.apple.com. Your Apple Account's password cannot be used."), primary, 0);

	/* The address (kept from before) and the password, typed again. */
	se_dialog_field(app, kl_tr("iCloud Mail address"), "name@icloud.com", SE_FIELD_PLAIN, SE_CLOUD_ADDRESS - 1U);
	se_dialog_field(app, kl_tr("App-specific password"), "", SE_FIELD_SECRET, CLOUD_PASSWORD_MOST);
	se_dialog_set_text(app, 0U, popup->address);
	if (popup->address[0] != '\0')
		se_dialog_focus(app, 1U);
	se_dialog_link(app, kl_tr("Open the page that explains how"));
	se_dialog_error(app, error);
}

/* Sends the address and the password, which the popup forgets at once. */
static void
password_primary(
	struct se_app *app)
{
	struct kl_online_sign_in sign_in;
	struct se_cloud_popup *popup;
	int error;

	/* The address is kept for another try; the password only goes to the library. */
	popup = &app->cloud.popup;
	(void)snprintf(popup->address, sizeof(popup->address), "%s", se_dialog_text(app, 0U));
	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = popup->service;
	if (popup->id[0] != '\0')
		sign_in.id = popup->id;
	sign_in.uses = popup->uses;
	sign_in.address = popup->address;
	sign_in.password = se_dialog_text(app, 1U);
	error = kl_online_accounts_sign_in(app->cloud.handle, &sign_in, &popup->request);

	/* Not sent: said, the fields wiped by the step. */
	if (error != 0) {
		se_log("CLOUD sign-in error=%d", error);
		popup->request = 0U;
		result_step(app, KL_ONLINE_FAILED);
		return;
	}

	/* Busy, the fields wiped. */
	se_log("CLOUD sign-in service=%u uses=0x%x", popup->service, popup->uses);
	se_dialog_busy(app, kl_tr("Checking the account..."), 1);
}

/* Says what a sign-in did not do, offering another try where one may help. */
static void
result_step(
	struct se_app *app,
	unsigned result)
{
	struct se_cloud_popup *popup;
	char words[SE_DIALOG_BODY_BYTES];
	const char *primary;

	/* The words. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_RESULT;
	popup->copied = 0U;
	result_words(popup, result, words, sizeof(words));

	/* Another try, except where the same would come again. */
	primary = kl_tr("Try again");
	if (result == KL_ONLINE_NOT_SET_UP || result == KL_ONLINE_FULL || result == KL_ONLINE_GONE)
		primary = NULL;
	se_dialog_step(app, se_cloud_service_name(popup->service), 0U, 0U, words, primary, 0);
	se_dialog_cancel_word(app, kl_tr("Close"));
}

/* Writes the words of a sign-in's result. */
static void
result_words(
	const struct se_cloud_popup *popup,
	unsigned result,
	char *words,
	size_t size)
{
	const char *service;
	const char *plain;
	const char *named;
	const char *name;

	/* The words that name the service or the account. */
	service = se_cloud_service_name(popup->service);
	named = NULL;
	name = service;
	plain = kl_tr("The sign-in could not be completed.");
	switch (result) {
	case KL_ONLINE_DECLINED:
		plain = kl_tr("You did not allow the access, so the account was not added.");
		break;
	case KL_ONLINE_OTHER_ACCOUNT:
		/* Only an account signed in again has an address to name. */
		if (popup->address[0] != '\0')
			named = kl_tr("You signed in with another account. Sign in as {1}.");
		name = popup->address;
		break;
	case KL_ONLINE_NOT_SET_UP:
		named = kl_tr("This version is not set up for {1}.");
		break;
	case KL_ONLINE_EXPIRED:
		plain = kl_tr("The sign-in was not finished in time.");
		break;
	case KL_ONLINE_OFFLINE:
		named = kl_tr("{1} could not be reached. Check the network connection, and that this computer's clock is right.");
		break;
	case KL_ONLINE_SERVER:
		named = kl_tr("{1} is having trouble. Try again later.");
		break;
	case KL_ONLINE_GONE:
		plain = kl_tr("The account is no longer there.");
		break;
	case KL_ONLINE_FULL:
		plain = kl_tr("There is no room for another account.");
		break;
	case KL_ONLINE_CANCELLED:
		plain = kl_tr("The sign-in was cancelled.");
		break;
	default:
		break;
	}

	/* With the name in its place, or as it is. */
	if (named != NULL) {
		(void)kl_tr_format(words, size, named, name, (const char *)NULL);
		return;
	}
	(void)snprintf(words, size, "%s", plain);
}

/* Says which uses asked for were not allowed, one sentence each. */
static void
missing_step(
	struct se_app *app,
	unsigned missing)
{
	struct se_cloud_popup *popup;
	char body[SE_DIALOG_BODY_BYTES];
	unsigned use;

	/* A sentence for each. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_RESULT;
	body[0] = '\0';
	for (use = KL_ONLINE_USE_MAIL; use <= KL_ONLINE_USE_STORAGE; use <<= 1) {
		if ((missing & use) != 0U)
			text_line_add(body, sizeof(body), off_sentence(use));
	}

	/* Close alone. */
	se_dialog_step(app, se_cloud_service_name(popup->service), 0U, 0U, body, NULL, 0);
}

/* Shows an account: its service, when it was last checked, its uses, and how to remove it. */
static void
details_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	const struct se_cloud_account *account;
	char body[SE_DIALOG_BODY_BYTES];
	char link[SE_DIALOG_BUTTON_BYTES];

	/* The account as last listed. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_DETAILS;
	account = popup_account(app);
	if (account == NULL) {
		popup_close(app);
		return;
	}

	/* The text, Close, and Remove Account apart. */
	details_body(account, body, sizeof(body));
	se_dialog_step(app, account->address, 0U, 0U, body, kl_tr("Close"), 0);
	se_dialog_apart(app, kl_tr("Remove Account"));

	/* The service's page of what it allowed. */
	(void)kl_tr_format(link, sizeof(link), kl_tr("Open {1}'s page"), vendor_name(popup->service), (const char *)NULL);
	se_dialog_link(app, link);
}

/* Writes the details of an account. */
static void
details_body(
	const struct se_cloud_account *account,
	char *body,
	size_t size)
{
	char words[256];
	char removing[512];
	const char *vendor;
	unsigned use;

	/* The service and when it last accepted the account. */
	body[0] = '\0';
	text_line_add(body, size, se_cloud_service_name(account->service));
	details_when(account->used, words, sizeof(words));
	text_line_add(body, size, words);

	/* What it is used for, a sentence each. */
	if (account->uses != 0U)
		text_line_add(body, size, kl_tr("Used for"));
	for (use = KL_ONLINE_USE_MAIL; use <= KL_ONLINE_USE_STORAGE; use <<= 1) {
		if ((account->uses & use) != 0U)
			text_line_add(body, size, use_sentence(use));
	}

	/* What removing does. */
	vendor = vendor_name(account->service);
	(void)kl_tr_format(removing, sizeof(removing),
	    kl_tr("Removing the account erases the sign-in information from this computer. The permission on {1}'s side can be withdrawn on {1}'s page."),
	    vendor, (const char *)NULL);
	text_line_add(body, size, removing);
}

/* Writes when an account was last checked: today at a time, a date, or not yet. */
static void
details_when(
	int64_t used,
	char *words,
	size_t size)
{
	char when[32];
	const struct tm *local;
	struct tm then_parts;
	struct tm now_parts;
	const struct tm *now_local;
	time_t then;
	time_t now;
	int today;

	/* Never. */
	then = (time_t)used;
	local = NULL;
	if (used != 0)
		local = localtime_r(&then, &then_parts);
	if (local == NULL) {
		(void)snprintf(words, size, "%s", kl_tr("Not checked yet"));
		return;
	}

	/* Today's by the time alone. */
	now = time(NULL);
	now_local = localtime_r(&now, &now_parts);
	today = now_local != NULL && now_local->tm_year == local->tm_year && now_local->tm_yday == local->tm_yday;
	if (today != 0) {
		(void)strftime(when, sizeof(when), "%H:%M", local);
		(void)kl_tr_format(words, size, kl_tr("Last checked: today at {1}"), when, (const char *)NULL);
		return;
	}

	/* Another day's by the date too. */
	(void)strftime(when, sizeof(when), "%Y-%m-%d %H:%M", local);
	(void)kl_tr_format(words, size, kl_tr("Last checked: {1}"), when, (const char *)NULL);
}

/* Asks whether to remove the account. */
static void
confirm_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	char title[SE_CLOUD_ADDRESS + 64U];
	char body[SE_DIALOG_BODY_BYTES];
	unsigned parts;

	/* Copies the daemons keep are asked about by a flow of its own (cloud-leave.c). */
	popup = &app->cloud.popup;
	parts = se_cloud_leave_found(popup->id);
	if (parts != 0U) {
		se_cloud_leave_begin(app, SE_CLOUD_LEAVE_REMOVE, popup->id, popup->address, popup->service, parts, 0U);
		return;
	}

	/* The account by its address, and what removing does. */
	popup->step = SE_CLOUD_STEP_CONFIRM;
	(void)kl_tr_format(title, sizeof(title), kl_tr("Remove {1}?"), popup->address, (const char *)NULL);
	confirm_body(popup->service, body, sizeof(body));
	se_dialog_step(app, title, 0U, 0U, body, kl_tr("Remove Account"), 0);
}

/* Writes what removing an account of a service does to the sign-in and the permission. */
static void
confirm_body(
	unsigned service,
	char *body,
	size_t size)
{
	const char *vendor;

	/* The company by its name. */
	vendor = vendor_name(service);
	(void)kl_tr_format(body, size,
	    kl_tr("Removing the account erases the sign-in information from this computer. The permission on {1}'s side can be withdrawn on {1}'s page."),
	    vendor, (const char *)NULL);
}

/*
 * Writes the sentence of what removing an account does, for the popup that
 * removes it with its copies.
 */
void
se_cloud_dialog_vendor_text(
	unsigned service,
	char *text,
	size_t size)
{
	/* The same words as the confirmation. */
	confirm_body(service, text, size);
}

/* Asks the library to remove the account. */
static void
confirm_primary(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	int error;

	/* The removal. */
	popup = &app->cloud.popup;
	error = kl_online_accounts_remove(app->cloud.handle, popup->id, &popup->removing);
	if (error != 0) {
		se_log("CLOUD remove error=%d", error);
		popup->removing = 0U;
		se_dialog_error(app, kl_tr("The account could not be removed."));
		return;
	}

	/* Busy until it ends. */
	se_log("CLOUD remove");
	se_dialog_busy(app, kl_tr("Removing the account..."), 0);
}

/* Asks to sign in again for a use that was turned on. */
static void
more_step(
	struct se_app *app)
{
	struct se_cloud_popup *popup;
	const char *primary;

	/* What is needed. */
	popup = &app->cloud.popup;
	popup->step = SE_CLOUD_STEP_MORE;
	primary = kl_tr("Sign in with a browser");
	if (popup->service == KL_ONLINE_SERVICE_APPLE)
		primary = kl_tr("Next");
	se_dialog_step(app, kl_tr("Permission in the browser is needed"), 0U, 0U,
	    kl_tr("To turn this on, sign in again in the browser and allow it."), primary, 0);
}

/* Takes the sign-in's page: the browser opens it, and the popup waits. */
static void
answer_open(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud_popup *popup;

	/* The pages, the browser's only when it is one to open. */
	popup = &app->cloud.popup;
	url_keep(popup->admin_url, sizeof(popup->admin_url), answer->admin_url);
	url_keep(popup->url, sizeof(popup->url), answer->url);

	/* Waiting, and the browser. */
	wait_step(app);
	browser_open(app, popup->url);
}

/* Takes the end of the sign-in. */
static void
answer_end(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud_popup *popup;
	int error;

	/* No longer waited for. */
	popup = &app->cloud.popup;
	popup->request = 0U;
	se_log("CLOUD sign-in result=%u", answer->result);

	/* Each end. */
	switch (answer->result) {
	case KL_ONLINE_OK:
		/* The list again, to see what was allowed. */
		if (answer->id != NULL)
			(void)snprintf(popup->id, sizeof(popup->id), "%s", answer->id);
		error = kl_online_accounts_list(app->cloud.handle, 0U, &popup->listing);
		if (error != 0) {
			popup_close(app);
			return;
		}
		se_dialog_alarm(app, 0U);
		se_dialog_busy(app, kl_tr("Reading the accounts..."), 1);
		break;
	case KL_ONLINE_ADMIN:
		if (answer->admin_url != NULL)
			url_keep(popup->admin_url, sizeof(popup->admin_url), answer->admin_url);
		admin_step(app, 0);
		break;
	case KL_ONLINE_POLICY:
		popup->detail[0] = '\0';
		if (answer->detail != NULL)
			(void)snprintf(popup->detail, sizeof(popup->detail), "%s", answer->detail);
		policy_step(app);
		break;
	case KL_ONLINE_BAD_PASSWORD:
		password_step(app, kl_tr("Apple did not accept the address or the password. Use an app-specific password, not your Apple Account's."));
		break;
	default:
		result_step(app, answer->result);
		break;
	}
}

/* Takes the list after a sign-in: what was asked and not given is said. */
static void
answer_listed(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud_popup *popup;
	const struct kl_online_account *account;
	unsigned missing;
	size_t index;
	int differs;

	/* No longer waited for. */
	popup = &app->cloud.popup;
	popup->listing = 0U;

	/* The account signed in, in the list. */
	missing = 0U;
	for (index = 0U; answer->result == KL_ONLINE_OK && index < answer->account_count; index++) {
		account = answer->accounts[index];
		differs = strcmp(account->id, popup->id);
		if (differs != 0)
			continue;
		missing = popup->uses & ~account->uses;
		break;
	}

	/* All given (or not known): the list shows the account. */
	if (missing == 0U) {
		popup_close(app);
		return;
	}
	missing_step(app, missing);
}

/* Takes the end of a removal. */
static void
answer_removed(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud_popup *popup;

	/* No longer waited for. */
	popup = &app->cloud.popup;
	popup->removing = 0U;
	se_log("CLOUD remove result=%u", answer->result);

	/* Removed (or gone already). */
	if (answer->result == KL_ONLINE_OK || answer->result == KL_ONLINE_GONE) {
		popup_close(app);
		return;
	}

	/* Said, to try again. */
	confirm_step(app);
	se_dialog_error(app, kl_tr("The account could not be removed."));
}

/* Tells whether a page may be given to the browser: https, not too long, no control character. */
static int
url_valid(
	const char *url)
{
	const unsigned char *byte;
	size_t length;
	int differs;

	/* An https page of a length the browser takes. */
	if (url == NULL)
		return 0;
	differs = strncmp(url, "https://", 8U);
	if (differs != 0)
		return 0;
	length = strlen(url);
	if (length > CLOUD_URL_MOST)
		return 0;

	/* No control character. */
	for (byte = (const unsigned char *)url; *byte != '\0'; byte++) {
		if (*byte < 0x20U || *byte == 0x7fU)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/* Keeps a page that may be opened, or nothing. */
static void
url_keep(
	char *to,
	size_t size,
	const char *url)
{
	int valid;

	/* Only a page that may be opened. */
	to[0] = '\0';
	valid = url_valid(url);
	if (valid != 0)
		(void)snprintf(to, size, "%s", url);
}

/* Opens a page in the browser, or says it could not be started. */
static void
browser_open(
	struct se_app *app,
	const char *url)
{
	const char *arguments[3];
	struct kl_launch_options options;
	int error;
	int valid;

	/* A page that may be opened. */
	valid = url_valid(url);
	error = -1;
	if (valid != 0) {
		/* The browser on its own, the page its one argument. */
		arguments[0] = CLOUD_BROWSER;
		arguments[1] = url;
		arguments[2] = NULL;
		memset(&options, 0, sizeof(options));
		options.argv = arguments;
		error = kl_launch(app->kl_app, &options);
		se_log("CLOUD browser error=%d", error);
	}

	/* Said under the step. */
	if (error != 0)
		se_dialog_error(app, kl_tr("The browser could not be started."));
}

/* Copies a text to the clipboard, the link saying so for a moment. */
static void
copy_text(
	struct se_app *app,
	const char *text)
{
	size_t length;

	/* The window's clipboard. */
	length = strlen(text);
	if (app->kl_window != NULL && length != 0U)
		kl_window_copy(app->kl_window, text, length);

	/* The link says so, then its own words again. */
	app->cloud.popup.copied = app->now + CLOUD_COPIED_MS;
	se_dialog_link(app, kl_tr("Copied."));
	se_dialog_alarm(app, app->cloud.popup.copied);
}

/* Gives a step's link its own words again. */
static void
link_restore(
	struct se_app *app)
{
	/* By the step. */
	if (app->cloud.popup.step == SE_CLOUD_STEP_ADMIN) {
		se_dialog_link(app, kl_tr("Copy the link"));
		return;
	}
	if (app->cloud.popup.step == SE_CLOUD_STEP_POLICY)
		se_dialog_link(app, kl_tr("Copy the code"));
}

/* Gives the account of the popup in the page's list, or NULL. */
static const struct se_cloud_account *
popup_account(
	const struct se_app *app)
{
	unsigned index;
	int differs;

	/* By its identity. */
	for (index = 0U; index < app->cloud.count; index++) {
		differs = strcmp(app->cloud.accounts[index].id, app->cloud.popup.id);
		if (differs == 0)
			return &app->cloud.accounts[index];
	}

	/* Not listed. */
	return NULL;
}

/* Takes an account of the list into the popup. */
static void
popup_take(
	struct se_app *app,
	const struct se_cloud_account *account)
{
	struct se_cloud_popup *popup;

	/* Who, of which service, with which uses. */
	popup = &app->cloud.popup;
	popup->service = account->service;
	popup->uses = account->uses;
	(void)snprintf(popup->id, sizeof(popup->id), "%s", account->id);
	(void)snprintf(popup->address, sizeof(popup->address), "%s", account->address);
}

/* Gives the company of a service (a name, not translated). */
static const char *
vendor_name(
	unsigned service)
{
	/* By the service. */
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return "Google";
	if (service == KL_ONLINE_SERVICE_APPLE)
		return "Apple";
	return "Microsoft";
}

/* Gives the page where a service's permission is withdrawn. */
static const char *
vendor_page(
	unsigned service)
{
	/* By the service. */
	switch (service) {
	case KL_ONLINE_SERVICE_MICROSOFT_WORK:
		return "https://myapps.microsoft.com";
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		return "https://account.live.com/consent/Manage";
	case KL_ONLINE_SERVICE_GOOGLE:
		return "https://myaccount.google.com/connections";
	default:
		break;
	}

	/* Apple's. */
	return CLOUD_APPLE_PAGE;
}

/* Gives the sentence of what a use does. */
static const char *
use_sentence(
	unsigned use)
{
	/* By the use. */
	if (use == KL_ONLINE_USE_MAIL)
		return kl_tr("Reading, writing and sending mail");
	if (use == KL_ONLINE_USE_CALENDAR)
		return kl_tr("Reading and changing calendars");
	return kl_tr("Reading and changing files");
}

/* Gives the sentence of a use that was not allowed. */
static const char *
off_sentence(
	unsigned use)
{
	/* By the use. */
	if (use == KL_ONLINE_USE_MAIL)
		return kl_tr("Mail was not allowed, so it is off.");
	if (use == KL_ONLINE_USE_CALENDAR)
		return kl_tr("Calendar was not allowed, so it is off.");
	return kl_tr("Storage was not allowed, so it is off.");
}

/* Adds a paragraph to a popup's text. */
static void
text_line_add(
	char *body,
	size_t size,
	const char *line)
{
	size_t length;
	size_t whole;
	size_t end;

	/* After a newline when not the first. */
	length = strlen(body);
	if (length >= size - 1U)
		return;
	if (length != 0U) {
		body[length] = '\n';
		length++;
		body[length] = '\0';
	}

	/* The line, as much as fits. */
	(void)snprintf(body + length, size - length, "%s", line);
	whole = strlen(line);
	if (whole < size - length)
		return;

	/* Cut before the character that did not fit whole. */
	end = size - 1U - length;
	while (end > 0U && ((unsigned char)line[end] & 0xc0U) == 0x80U)
		end--;
	body[length + end] = '\0';
}
