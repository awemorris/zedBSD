/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail's window (WS169 p000, p004; mailer.h): a libkeiland application
 * with one window that shows the view (view.c), its menu (File: New
 * Message, Get Mail, Add Account, Quit; Message: Send, Reply, Reply All,
 * Forward, Archive, Delete), and the view's input.  Ctrl+N writes a new
 * message, Ctrl+Q quits.
 *
 * The accounts are read at the start; the thread of sync.c gets their mail
 * (a new account's right after its sign-in) and waits for new mail, and the window carries out what the view asks
 * (send, get mail, archive, delete, read, a new account).  A new message
 * is told as a notification, and its sign-in code to the compositor
 * (kl_system_mail_arrived, ws169-p002), which tells the readers the user
 * allows (the browser, with the desktop's mail.codes.browser).  What
 * happens is logged on standard error as "MAIL" lines for the tests, the
 * words of a message never.
 *
 * ws177-p015: a message of the trash is deleted for good; Edit Account
 * changes or removes an account (its new settings tried first; the thread
 * is started again with the accounts as they are then); a server whose
 * certificate does not verify is named with its fingerprint, and the
 * user may trust it (kept with the account); the dates' words follow
 * the day; and a question over the window takes the input while it is
 * asked.
 *
 *   mailer [--width=N] [--height=N] [--timeout-s=N]
 */

#include "mailer.h"
#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/libonline/words.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* The fonts, the window's first size, and the longest wait for input. */
#define ML_FONT			KEILAND_DATADIR "/fonts/keiland.ttf"
#define ML_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"
#define ML_WIDTH		1180U
#define ML_HEIGHT		740U
#define ML_IDLE_MS		1000
#define ML_MOVING_MS		10

/* The menu's action that opens the online accounts in Settings (the window's own: the view does not know it). */
#define ML_ACTION_ONLINE_ACCOUNT	100U

/* How long, with no account by hand, the form waits for the resident's accounts to be listed, in us. */
#define ML_LOOK_US		1000000ULL

/* How long the end waits for what is being written to be stored. */
#define ML_QUIT_WAIT_US		(5ULL * 1000000ULL)

/* The most glass panels of a frame. */
#define ML_PANELS_MAX		4U

/* The key Q, which quits with Ctrl. */
#define ML_KEY_Q		16U

/* How long after Check Sent Mail its end is waited for. */
#ifndef ML_CHECK_MS
#define ML_CHECK_MS		30000
#endif

/* How long after the start an Outbox never seen is opened, while nothing was pressed. */
#define ML_STARTUP_US		(5ULL * 1000000ULL)

/* The desktop's setting that lets the browser hear the sign-in codes (ws169-p002). */
#define ML_CODES_SETTING	"mail.codes.browser"

/* First and subsequent delays before retrying unreadable saved passwords, in us. */
#define ML_PASSWORD_RETRY_FIRST_US	(30ULL * 1000000ULL)
#define ML_PASSWORD_RETRY_NEXT_US	(5ULL * 60ULL * 1000000ULL)

/* Notice shown when an account's password could not be saved. */
#define ML_PASSWORD_SAVE_FAILED_TEXT	"The password could not be saved. Mail will ask for it again after it is closed."

/* Notice shown when the settings file could not be written after a change. */
#define ML_SETTINGS_SAVE_FAILED_TEXT	"The change could not be saved. Mail will go back to the settings before it when it is opened again."

/* Notice shown when an account could not be removed for the settings file; the reason follows. */
#define ML_REMOVE_FAILED_TEXT		"The account could not be removed. ({1})"

/* Notice shown when removing an account failed to erase its saved password. */
#define ML_PASSWORD_ERASE_FAILED_TEXT	"The account is removed, but its saved password could not be erased."

/*
 * The window's state: the application, the window and its input, the
 * frame (its pixels, size and canvas), the text and the style, the view,
 * whether a frame is due, the window changed size, or something moves, and
 * whether the glass was decided.
 */
struct ml_window {
	struct kl_app *app;
	struct kl_window *window;
	struct kl_ui *ui;

	/* The input of the question asked over the window (ws177-p015): it takes the pointer and the keys while one is asked. */
	struct kl_ui *dialog_ui;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_text text;
	struct kl_style style;
	struct ml_view view;
	int dirty;

	/* Whether input came that may press a widget, so that the frame after the one that takes it is drawn too. */
	int pressed;

	/*
	 * The status line: what the mail's work last said, the accounts (a bit
	 * each) whose saved password could not be read and those with none as
	 * the line last knew them, and whether a change of those is still to be
	 * told (until the work says something new).
	 */
	char status[512];
	unsigned status_unread;
	unsigned status_missing;
	int status_told;

	/*
	 * Only the lit widget changed since the last frame (BUG-226): the next
	 * frame is drawn within the parts kl_ui_take_frame gives, when nothing
	 * else changed (dirty draws the whole window).
	 */
	int lit_changed;

	/* The pointer's buttons held now: while one is, every motion is drawn (a drag); otherwise only one that lights another widget (BUG-226). */
	unsigned buttons_held;
	int resized;
	/* Whether the last frame was not shown for the compositor still reading every buffer (it is drawn again after the next dispatch). */
	int present_busy;
	int moving;
	int glass_decided;

	/*
	 * The servers: the thread (NULL when it could not start), the folder
	 * the accounts are kept in, the account a Sign In tried (taken when it
	 * works), the next monotonic time (kl_clock_us) to retry unreadable
	 * saved passwords (0 when none is scheduled), and the desktop's
	 * settings (NULL without them).
	 */
	struct ml_sync *sync;
	char folder[ML_PATH_MAX];
	struct ml_account_config pending;
	uint64_t password_retry_at;
	struct kl_settings *settings;

	/*
	 * The addresses whose saved passwords are to be erased: an address an
	 * account no longer has, or a removed account's.  Each is kept in this
	 * run until a save of the settings and the passwords goes through; no
	 * entry is empty.
	 */
	char forget[ML_ACCOUNTS_MAX][ML_TEXT_MAX];
	size_t forget_count;

	/*
	 * The certificate the user is asked to trust (ws177-p015): the account
	 * (-1 for the form's), whether it is the SMTP server's, and its
	 * fingerprint (empty while nothing is asked); and the last one the
	 * user did not trust, which is not asked again in the run.
	 */
	int trust_account;
	int trust_smtp;
	char trust_fingerprint[ML_PIN_MAX];
	char declined[ML_PIN_MAX];

	/*
	 * Attach...: the file chooser while it is open, and
	 * whether it answered (its files are read from it before it goes).
	 */
	struct kl_file_chooser *chooser;
	int chooser_answered;

	/*
	 * The accounts the resident keeps: the feed that reads them (NULL
	 * when it could not start), their ids in order, the folder it was
	 * last told is shown, the body of the message last chosen (shown again
	 * after its account is read again), and what the resident last said
	 * of its work (nothing until said_known).
	 */
	struct ml_feed *feed;
	char (*listed)[33];
	size_t listed_count;
	char told_id[33];
	char told_stream[17];
	char body_key[MB_KEY_ROOM];

	/* A draft that could not be kept: since the end was last asked, and whether the end was held for one. */
	int save_failed;
	int quit_held;
	struct mr_body body;
	struct ol_status said;
	int said_known;

	/*
	 * With no account by hand: when the form is shown if the resident's
	 * accounts are not known by then (while view.looking), and whether the
	 * form shows only for there being no account (it closes when one of
	 * the resident's comes and nothing was written in it).
	 */
	uint64_t look_until;
	int form_for_none;

	/*
	 * While the page of a new account shows: the id of the account the
	 * resident listed that it did not list before ("" for none), shown once
	 * it was read; and whether the resident has listed its accounts yet.
	 */
	char arrived[33];
	int listed_known;

	/*
	 * The system's online accounts, for the rows of the page of a new
	 * account: the connection, made when the page first shows, and whether
	 * it was tried.
	 */
	struct ml_offers_link *offers_link;
	int offers_tried;

	/*
	 * The Outbox: the message whose Check Sent Mail is awaited ("" for
	 * none) and its account, whether the resident's answer came, and when
	 * the wait ends; the directory of the mail and the messages of the
	 * Outbox seen; and until when an Outbox never seen is opened at the
	 * start (0: no more).
	 */
	char check_uuid[37];
	char check_id[33];
	int check_answered;
	uint64_t check_until;
	/* The account whose message moved into Drafts is shown there once its drafts folder is known ("" for none). */
	char moving_id[33];
	char online_directory[ML_PATH_MAX];
	struct ml_seen seen;
	uint64_t startup_until;
};

/* The window's menu. */
static const struct kl_menu_entry ml_menu[] = {
	{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 2U, 1U, KL_MENU_ITEM_NORMAL, "New Message", ML_ACTION_NEW, KL_MENU_ROLE_NONE, KL_MENU_CTRL, 'n' },
	{ 3U, 1U, KL_MENU_ITEM_NORMAL, "Get Mail", ML_ACTION_GET, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 14U, 1U, KL_MENU_ITEM_NORMAL, "Add Account", ML_ACTION_ADD_ACCOUNT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 15U, 1U, KL_MENU_ITEM_NORMAL, "Edit Account", ML_ACTION_EDIT_ACCOUNT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 4U, 1U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 5U, 1U, KL_MENU_ITEM_NORMAL, "Quit Mail", ML_ACTION_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q' },
	{ 6U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Message", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 7U, 6U, KL_MENU_ITEM_NORMAL, "Send", ML_ACTION_SEND, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 8U, 6U, KL_MENU_ITEM_NORMAL, "Reply", ML_ACTION_REPLY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 9U, 6U, KL_MENU_ITEM_NORMAL, "Reply All", ML_ACTION_REPLY_ALL, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 10U, 6U, KL_MENU_ITEM_NORMAL, "Forward", ML_ACTION_FORWARD, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 11U, 6U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 12U, 6U, KL_MENU_ITEM_NORMAL, "Archive", ML_ACTION_ARCHIVE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 13U, 6U, KL_MENU_ITEM_NORMAL, "Delete", ML_ACTION_DELETE, KL_MENU_ROLE_NONE, 0U, 0U }
};

int main(int argc, char **argv);
static int ml_parse(int argc, char **argv, unsigned *width, unsigned *height, unsigned *timeout);
static void ml_menu_set(struct ml_window *mailer);
static void ml_language(struct ml_window *mailer, const char *language);
static void ml_failed_reason(int error, const char *said, char *reason, size_t size);
static int ml_loop(struct ml_window *mailer, unsigned timeout);
static void ml_action(struct ml_window *mailer, unsigned action);
static int ml_settings_open(struct ml_window *mailer, const char *word);
static void ml_add_service(struct ml_window *mailer, unsigned service);
static void ml_input(struct ml_window *mailer, const struct kl_window_event *event);
static int ml_resize(struct ml_window *mailer);
static double ml_units(unsigned scale, double pixels);
static int ml_pixel(int units, unsigned scale);
static void ml_logical_size(struct ml_window *mailer);
static void ml_part_pixels(const struct ml_window *mailer, const struct kl_rect *logical, unsigned count, struct kl_rect *pixels);
static void ml_panes_report(struct ml_window *mailer);
static void ml_panes_save(struct ml_window *mailer, uint64_t now_us, int all);
static void ml_draw(struct ml_window *mailer, uint64_t now_us);
static int ml_wait(const struct ml_window *mailer, uint64_t now_us);
static void ml_servers_start(struct ml_window *mailer);
static void ml_results(struct ml_window *mailer);
static void ml_result_message(struct ml_window *mailer, const struct ml_result *result);
static void ml_requests(struct ml_window *mailer);
static void ml_request_send(struct ml_window *mailer);
static void ml_request_move(struct ml_window *mailer, long index, enum ml_folder to_folder);
static void ml_request_sign_in(struct ml_window *mailer);
static void ml_refresh_all(struct ml_window *mailer);
static int ml_retry_passwords(struct ml_window *mailer, int *recovered_accounts);
static void ml_password_sets(unsigned *unread, unsigned *missing);
static int ml_any_password_unread(void);
static int ml_any_password_ready(void);
static void ml_status_set(struct ml_window *mailer, const char *text);
static void ml_status_show(struct ml_window *mailer);
static void ml_password_text(char *text, size_t size, unsigned set, int first, int unread);
static void ml_status_time(struct ml_window *mailer);
static void ml_codes_changed(void *data, const char *key, const char *value, unsigned flags);
static void ml_sync_begin(struct ml_window *mailer);
static int ml_sync_ready(void *context);
static void ml_servers_restart(struct ml_window *mailer);
static int ml_form_config(struct ml_window *mailer, struct ml_account_config *config);
static int ml_icloud_domain(const char *domain);
static void ml_request_check(struct ml_window *mailer);
static const char *ml_accounts_keep(struct ml_window *mailer);
static void ml_forget_add(struct ml_window *mailer, const char *address);
static void ml_forget_passwords(struct ml_window *mailer);
static void ml_edited(struct ml_window *mailer, int index);
static void ml_remove_account(struct ml_window *mailer, int index);
static void ml_ask_trust(struct ml_window *mailer, const struct ml_result *result);
static void ml_trust(struct ml_window *mailer, int trusted);
static void ml_draw_question(struct ml_window *mailer, uint64_t now_us);
static void ml_attach_choose(struct ml_window *mailer);
static void ml_attach_chooser_done(void *data, struct kl_file_chooser *chooser, unsigned result, const char *path, size_t filter);
static void ml_attach_chosen(struct ml_window *mailer);
static int ml_attach_file(struct ml_window *mailer, const char *path);
static void ml_drop(struct ml_window *mailer, const struct kl_window_event *event);
static void ml_drop_take(struct ml_window *mailer);
static const char *ml_attach_type(const char *name);
static int ml_uri_path(const char *line, size_t length, char *path, size_t size);
static int ml_hex_digit(char character);
static void ml_feed_start(struct ml_window *mailer);
static int ml_feed_ready(void *context);
static void ml_feed_news(struct ml_window *mailer);
static void ml_kept_hand(struct ml_window *mailer);
static void ml_draft_news(struct ml_window *mailer, struct ml_feed_news *news);
static void ml_draft_back(struct ml_window *mailer, struct ml_kept *kept, int current, uint64_t now);
static void ml_draft_failed(struct ml_window *mailer, int error);
static void ml_online_send(struct ml_window *mailer);
static void ml_sent_news(struct ml_window *mailer, struct ml_feed_news *news);
static void ml_send_asked(struct ml_window *mailer, const struct ml_request *request);
static void ml_send_done(struct ml_window *mailer, const struct ml_feed_news *news);
static void ml_moving_shown(struct ml_window *mailer, const char *id);
static void ml_moved_news(struct ml_window *mailer, const struct ml_feed_news *news);
static void ml_check_conclude(struct ml_window *mailer, const struct ml_shown *account);
static void ml_check_end(struct ml_window *mailer, const char *note);
static void ml_outbox_shown(struct ml_window *mailer, const char *id);
static void ml_outbox_drawn(struct ml_window *mailer);
static const char *ml_online_address(const char *id);
static void ml_draft_opened(struct ml_window *mailer, struct ml_feed_news *news);
static int ml_quit_hold(struct ml_window *mailer);
static void ml_list_news(struct ml_window *mailer, char (*ids)[33], size_t count);
static void ml_shown_news(struct ml_window *mailer, struct ml_shown *shown);
static void ml_arrived_find(struct ml_window *mailer, char (*ids)[33], size_t count);
static void ml_arrived_show(struct ml_window *mailer);
static void ml_offers_begin(struct ml_window *mailer);
static void ml_offers_news(struct ml_window *mailer);
static void ml_body_news(struct ml_window *mailer, const char *key, struct mr_body *body);
static void ml_body_show(struct ml_window *mailer, const char *key);
static void ml_body_wanted(struct ml_window *mailer, const struct ml_request *request);
static void ml_online_change(struct ml_window *mailer, const struct ml_request *request);
static void ml_online_shown(struct ml_window *mailer, const struct ml_request *request, unsigned change, const char *to);
static const struct ml_shown *ml_online_of(const char *id);
static void ml_change_failed(struct ml_window *mailer, int error);
static void ml_ask_refused(struct ml_window *mailer);
static void ml_feed_place(struct ml_window *mailer);
static void ml_show_hand(struct ml_window *mailer);
static void ml_look_end(struct ml_window *mailer);
static void ml_form_if_none(struct ml_window *mailer);
static int ml_form_untouched(const struct ml_view *view);
static const struct ol_status_account *ml_online_account(const struct ml_window *mailer);
static void ml_online_status(const struct ml_window *mailer, char *words, size_t size);
static void ml_online_progress(const struct ol_status_account *account, char *words, size_t size);
static void ml_thousands(int64_t number, char *text, size_t size);

/*
 * Runs Mail.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_window_options window_options;
	struct kl_app_options app_options;
	static struct ml_window mailer;
	unsigned timeout;
	unsigned width;
	unsigned height;
	int status;
	int error;

	/* The command line. */
	status = ml_parse(argc, argv, &width, &height, &timeout);
	if (status != 0) {
		fprintf(stderr, "usage: mailer [--width=N] [--height=N] [--timeout-s=N]\n");
		return 2;
	}

	/* The fonts; without them the view shows no words. */
	error = kl_text_open(&mailer.text, ML_FONT, ML_FALLBACK_FONT);
	if (error != 0)
		ml_log("FONT missing error=%d", error);

	/* The view's state. */
	error = ml_view_init(&mailer.view);
	if (error != 0) {
		ml_log("FAILED operation=view error=%d", error);
		return 1;
	}

	/* The application. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "mailer";
	mailer.app = kl_app_open(&app_options);
	if (mailer.app == NULL) {
		ml_log("FAILED operation=app error=%d", errno);
		ml_view_release(&mailer.view);
		return 1;
	}

	/* The words of the desktop's language. */
	error = kl_tr_open("mailer", kl_app_language(mailer.app));
	if (error != 0)
		ml_log("LANGUAGE error=%d", error);

	/* Its window. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = kl_tr("Mail");
	window_options.width = width;
	window_options.height = height;
	window_options.present = KL_PRESENT_VULKAN;
	mailer.window = kl_app_window_create(mailer.app, &window_options);
	if (mailer.window == NULL) {
		ml_log("FAILED operation=window error=%d", errno);
		kl_app_close(mailer.app);
		ml_view_release(&mailer.view);
		return 1;
	}

	/* Follow the compositor's scale. */
	error = kl_window_follow_scale(mailer.window);
	if (error != 0)
		ml_log("SCALE follow=refused errno=%d", error);
	mailer.scale = kl_window_scale(mailer.window);
	if (mailer.scale == 0U)
		mailer.scale = KL_SCALE_BASE;

	/*
	 * The pointer's motions merged, and each frame drawn once the
	 * compositor took the last one (ws210-p014 F2): the pointer crossing
	 * the view while a frame is on its way draws its latest place once,
	 * not a frame queued for every widget it crossed (2026-10-12, the Pi 4).
	 */
	error = kl_window_set_pacing(mailer.window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);
	ml_log("PACING motion=1 frame=1 errno=%d", error);

	/* The input of its frames. */
	mailer.ui = kl_ui_create();
	if (mailer.ui == NULL) {
		ml_log("FAILED operation=ui error=%d", errno);
		kl_app_close(mailer.app);
		ml_view_release(&mailer.view);
		return 1;
	}
	kl_ui_set_scale(mailer.ui, mailer.scale);

	/* The input of its questions. */
	mailer.dialog_ui = kl_ui_create();
	if (mailer.dialog_ui == NULL) {
		ml_log("FAILED operation=ui error=%d", errno);
		kl_ui_destroy(mailer.ui);
		kl_app_close(mailer.app);
		ml_view_release(&mailer.view);
		return 1;
	}
	kl_ui_set_scale(mailer.dialog_ui, mailer.scale);

	/* Files and pictures dragged from other windows are attached to the message being written (ws189-p004). */
	error = kl_window_accept_drops(mailer.window, KL_DROP_URIS | KL_DROP_IMAGE);
	if (error != 0)
		ml_log("DND none errno=%d", error);

	/* The menu and the style (opaque until the first frame finds whether the window can stand on glass). */
	ml_menu_set(&mailer);
	mailer.style.text = &mailer.text;
	mailer.style.theme = kl_theme_default();
	mailer.style.glass = 0;
	mailer.view.glass = 0;

	/* The accounts, the desktop's settings and the thread that gets the mail. */
	ml_servers_start(&mailer);

	/* The accounts the resident keeps, read by a thread of their own. */
	ml_feed_start(&mailer);

	/* Loads saved pane widths before the first frame is drawn. */
	pn_keep_load(&mailer.view.panes, "mailer");

	/* The loop until the window closes. */
	status = ml_loop(&mailer, timeout);

	/* Logs any remaining drag report and saves pending pane widths before exit. */
	ml_panes_report(&mailer);
	ml_panes_save(&mailer, kl_clock_us(), 1);

	/* What is being written is kept, however the loop ended. */
	(void)ml_view_writing_leave(&mailer.view);
	ml_kept_hand(&mailer);

	/* Everything goes: the threads first (the feed posts no more, the thread ends its sessions), the chooser, then the window. */
	ml_feed_close(mailer.feed);
	mailer.feed = NULL;
	ml_sync_stop(mailer.sync);
	ml_offers_close(mailer.offers_link);
	mailer.offers_link = NULL;
	if (mailer.chooser != NULL)
		kl_file_chooser_destroy(mailer.chooser);
	if (mailer.settings != NULL)
		kl_settings_close(mailer.settings);
	kl_ui_destroy(mailer.dialog_ui);
	kl_ui_destroy(mailer.ui);
	if (mailer.canvas_made)
		kl_canvas_release(&mailer.canvas);
	free(mailer.pixels);
	kl_app_close(mailer.app);
	ml_view_release(&mailer.view);
	kl_text_close(&mailer.text);
	explicit_bzero(&mailer.pending, sizeof(mailer.pending));
	mr_body_clear(&mailer.body);
	free(mailer.listed);
	ml_store_release();

	/* Reports how the loop ended. */
	if (status != 0)
		return 1;

	/* Succeeded: the window closed. */
	return 0;
}

/*
 * Writes a log line for the tests on standard error.
 */
void
ml_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line. */
	va_start(arguments, format);
	fputs("MAIL ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/*
 * Reads the command line; nonzero when it cannot be read.
 */
static int
ml_parse(
	int argc,
	char **argv,
	unsigned *width,
	unsigned *height,
	unsigned *timeout)
{
	int index;
	int same;

	/* The defaults. */
	*width = ML_WIDTH;
	*height = ML_HEIGHT;
	*timeout = 0U;

	/* Each argument. */
	for (index = 1; index < argc; index++) {
		/* The width. */
		same = strncmp(argv[index], "--width=", 8U);
		if (same == 0) {
			*width = (unsigned)strtoul(argv[index] + 8, NULL, 10);
			continue;
		}

		/* The height. */
		same = strncmp(argv[index], "--height=", 9U);
		if (same == 0) {
			*height = (unsigned)strtoul(argv[index] + 9, NULL, 10);
			continue;
		}

		/* The timeout. */
		same = strncmp(argv[index], "--timeout-s=", 12U);
		if (same == 0) {
			*timeout = (unsigned)strtoul(argv[index] + 12, NULL, 10);
			continue;
		}

		/* An argument not known. */
		return -1;
	}

	/* A window needs a size. */
	if (*width == 0U || *height == 0U)
		return -1;

	/* Succeeded: the command line is read. */
	return 0;
}

/* Gives the window its menu, with the words of the language. */
static void
ml_menu_set(
	struct ml_window *mailer)
{
	struct kl_menu_entry entries[sizeof(ml_menu) / sizeof(ml_menu[0])];
	size_t index;
	size_t count;

	/* The entries, their words translated. */
	memcpy(entries, ml_menu, sizeof(entries));
	count = sizeof(entries) / sizeof(entries[0]);
	for (index = 0; index < count; index++) {
		if (entries[index].label[0] != '\0')
			entries[index].label = kl_tr(ml_menu[index].label);
	}
	(void)kl_window_set_menu(mailer->window, entries, count);
}

/* Writes the window's words again in the language the desktop changed to. */
static void
ml_language(
	struct ml_window *mailer,
	const char *language)
{
	int error;

	/* The catalogs of the language; without them the words are English. */
	error = kl_tr_open("mailer", language);
	if (error != 0)
		ml_log("LANGUAGE error=%d", error);

	/* The title, the menu, the dates and the status line; the rest is drawn again. */
	kl_window_set_title(mailer->window, kl_tr("Mail"));
	ml_menu_set(mailer);
	ml_store_words(time(NULL));
	ml_status_show(mailer);
	mailer->dirty = 1;
}

/*
 * Runs the window until it closes, Quit or the timeout; nonzero when
 * something failed.
 */
static int
ml_loop(
	struct ml_window *mailer,
	unsigned timeout)
{
	struct kl_app_event event;
	uint64_t started;
	uint64_t now;
	unsigned pane_flags;
	unsigned cursor;
	int redated;
	int held;
	int status;
	int taken;
	int wait;

	/* The first frame. */
	status = ml_resize(mailer);
	if (status != 0)
		return -1;
	ml_log("READY width=%u height=%u", mailer->width, mailer->height);

	/* Each round: the input, then a frame when something changed. */
	started = kl_clock_us();
	for (;;) {
		/* Waits for the compositor, or for the time something moves. */
		now = kl_clock_us();
		wait = ml_wait(mailer, now);
		status = kl_app_dispatch(mailer->app, wait);
		if (status != 0) {
			ml_log("DONE reason=disconnected");
			return 0;
		}

		/* The window's input and the actions of its menu. */
		for (;;) {
			taken = kl_app_take(mailer->app, &event);
			if (!taken)
				break;

			/* The desktop's appearance changed: the theme's colours are new, the window is drawn again (ws089-p017). */
			if (event.kind == KL_APP_THEME) {
				mailer->dirty = 1;
				continue;
			}

			/* The desktop's language changed: the words are written again in it. */
			if (event.kind == KL_APP_LANGUAGE) {
				ml_language(mailer, event.language);
				continue;
			}

			/* The thread's results (a thread stopped since may have posted for none). */
			if (event.kind == KL_APP_POST && event.code == ML_POST_RESULTS) {
				if (mailer->sync != NULL)
					ml_results(mailer);
				continue;
			}

			/* What the feed read of the resident's accounts. */
			if (event.kind == KL_APP_POST && event.code == ML_POST_FEED) {
				ml_feed_news(mailer);
				continue;
			}

			/* The online accounts answered. */
			if (event.kind == KL_APP_POST && event.code == ML_POST_OFFERS) {
				ml_offers_news(mailer);
				continue;
			}

			/* Another window's event is not this one's. */
			if (event.kind != KL_APP_WINDOW || event.window != mailer->window)
				continue;

			/* An action of the menu, or input. */
			if (event.input.kind == KL_WINDOW_ACTION) {
				ml_action(mailer, event.input.code);
				mailer->dirty = 1;
			} else {
				ml_input(mailer, &event.input);
			}
		}

		/* The desktop's settings: a change of the sign-in codes' setting comes to ml_codes_changed. */
		if (mailer->settings != NULL)
			(void)kl_settings_dispatch(mailer->settings);

		/* What is being written is kept a while after it changed. */
		(void)ml_view_writing_due(&mailer->view, kl_clock_us(), 0);

		/* What the view asked of the servers. */
		ml_requests(mailer);

		/* Attach... asked, and the file it chose (ws189-p004). */
		if (mailer->view.attach_asked) {
			mailer->view.attach_asked = 0;
			ml_attach_choose(mailer);
		}

		/* The file the chooser chose, attached. */
		ml_attach_chosen(mailer);

		/* The end: the window closed or Quit. */
		now = kl_clock_us();
		if (mailer->view.quit) {
			held = ml_quit_hold(mailer);
			if (!held) {
				ml_log("DONE reason=close");
				return 0;
			}
		}

		/* The timeout, when one was given. */
		if (timeout != 0U && now - started >= (uint64_t)timeout * 1000000U) {
			ml_log("DONE reason=timeout");
			return 0;
		}

		/* A new size. */
		if (mailer->resized) {
			mailer->resized = 0;
			status = ml_resize(mailer);
			if (status != 0)
				return -1;
		}

		/* Check Sent Mail not ended in time. */
		if (mailer->check_answered && now >= mailer->check_until) {
			ml_check_end(mailer, "Could not check now.");
			mailer->dirty = 1;
		}

		/* The resident's accounts not listed in time: the form, when there is none by hand. */
		if (mailer->view.looking && now >= mailer->look_until)
			ml_look_end(mailer);

		/* Another day: the dates' words from today ("Yesterday" for what was today). */
		redated = ml_store_redate(time(NULL));
		if (redated)
			mailer->dirty = 1;

		/* The view's notice gone: drawn without it. */
		if (mailer->view.notice[0] != '\0' && now >= mailer->view.notice_until) {
			mailer->view.notice[0] = '\0';
			mailer->dirty = 1;
		}

		/* Advances pane timers (delayed saves, watch timeout, Enter/Space redraw). */
		pane_flags = pn_tick(&mailer->view.panes, mailer->ui, now);
		if ((pane_flags & PN_WHOLE) != 0U)
			mailer->dirty = 1;
		if ((pane_flags & PN_PART) != 0U)
			mailer->lit_changed = 1;

		/* The pointer's shape follows the gap under it; the same shape again sends nothing. */
		cursor = pn_cursor(&mailer->view.panes);
		(void)kl_window_set_cursor(mailer->window, cursor);

		/* Retries unreadable saved passwords once the scheduled delay elapses. */
		if (mailer->password_retry_at != 0U && now >= mailer->password_retry_at)
			(void)ml_retry_passwords(mailer, NULL);

		/* The status line as the selected account and the passwords now ask. */
		ml_status_show(mailer);

		/* The page of a new account asks the system which services it can add. */
		ml_offers_begin(mailer);

		/* A frame. */
		ml_draw(mailer, now);

		/* Logs any completed drag report and saves due pane widths. */
		ml_panes_report(mailer);
		ml_panes_save(mailer, kl_clock_us(), 0);

		/* What the frame's buttons asked. */
		ml_requests(mailer);
	}
}

/* Carries out an action of the menu: Edit Account of an account of the resident and the online accounts open Settings, every other is the view's. */
static void
ml_action(
	struct ml_window *mailer,
	unsigned action)
{
	/* A choice of the menu ends the start. */
	mailer->startup_until = 0U;

	/* An account of the resident is changed in Settings. */
	if (action == ML_ACTION_ONLINE_ACCOUNT ||
	    (action == ML_ACTION_EDIT_ACCOUNT && mailer->view.online[0] != '\0')) {
		(void)ml_settings_open(mailer, NULL);
		return;
	}

	/* The view's own. */
	ml_view_action(&mailer->view, action, kl_clock_us());
}

/*
 * Starts Settings on the page of the online accounts, adding the service of a
 * word there when one is given; returns 0, or the launch's error (which the
 * window tells).
 */
static int
ml_settings_open(
	struct ml_window *mailer,
	const char *word)
{
	struct kl_launch_options options;
	const char *arguments[5];
	int error;

	/* The page of the accounts, and the service to add there. */
	arguments[0] = KEILAND_BINDIR "/settings";
	arguments[1] = "cloud";
	arguments[2] = NULL;
	arguments[3] = NULL;
	arguments[4] = NULL;
	if (word != NULL) {
		arguments[2] = "add";
		arguments[3] = word;
	}
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = mailer->window;
	error = kl_launch(mailer->app, &options);
	ml_log("SETTINGS cloud add=%d error=%d", word != NULL, error);
	if (error != 0) {
		ml_view_notice(&mailer->view, "Settings could not be opened.", kl_clock_us());
		return error;
	}

	/* Succeeded: Settings was started. */
	return 0;
}

/* Starts Settings to add an account of a service, and says on the page that it did. */
static void
ml_add_service(
	struct ml_window *mailer,
	unsigned service)
{
	const char *word;
	int error;

	/* An account of it already signed in with its mail off is turned on there. */
	if (service <= KL_ONLINE_SERVICE_APPLE && mailer->view.offers.off[service][0] != '\0') {
		(void)ml_settings_open(mailer, NULL);
		return;
	}

	/* The word Settings takes for the service. */
	switch (service) {
	case KL_ONLINE_SERVICE_MICROSOFT_WORK:
		word = "microsoft-work";
		break;
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		word = "microsoft-personal";
		break;
	case KL_ONLINE_SERVICE_GOOGLE:
		word = "google";
		break;
	case KL_ONLINE_SERVICE_APPLE:
		word = "apple";
		break;
	default:
		return;
	}

	/* Settings, on that service. */
	error = ml_settings_open(mailer, word);
	if (error == 0)
		mailer->view.asked = 1;
}

/*
 * Gives one input of the window to the view's widgets, or takes it as a
 * key of the window.
 */
static void
ml_input(
	struct ml_window *mailer,
	const struct kl_window_event *event)
{
	struct kl_ui *ui;
	struct kl_window_event axis;
	unsigned pane_flags;
	int redraw;
	int taken;

	/* What the user presses ends the start: nothing is opened over what they do. */
	if (event->kind == KL_WINDOW_TOUCH_DOWN || ((event->kind == KL_WINDOW_KEY || event->kind == KL_WINDOW_BUTTON) && event->pressed))
		mailer->startup_until = 0U;

	/* A question not to be answered with Enter never sees it; Esc closes the details. */
	if (event->kind == KL_WINDOW_KEY && event->pressed && mailer->view.question != ML_QUESTION_NONE) {
		if (mailer->view.question_deliberate && (event->code == KL_KEY_ENTER || event->code == KL_KEY_KPENTER))
			return;
		if (mailer->view.question == ML_QUESTION_DETAILS && event->code == KL_KEY_ESC) {
			mailer->view.question = ML_QUESTION_NONE;
			mailer->dirty = 1;
			return;
		}
	}

	/* Lets the panes handle gap input first; ends any active drag while a question shows. */
	if (mailer->view.question != ML_QUESTION_NONE) {
		pane_flags = pn_let_go(&mailer->view.panes, mailer->ui);
	} else {
		pane_flags = pn_input(&mailer->view.panes, mailer->ui, event, mailer->scale);
	}

	/* Applies pane redraw requests and stops early if the panes consumed the event. */
	if ((pane_flags & PN_WHOLE) != 0U)
		mailer->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		mailer->lit_changed = 1;
	if ((pane_flags & PN_TOOK) != 0U)
		return;

	/* A release or a key may press a widget, which acts while the next frame is drawn. */
	if (event->kind == KL_WINDOW_KEY ||
	    event->kind == KL_WINDOW_TOUCH_UP ||
	    (event->kind == KL_WINDOW_BUTTON && !event->pressed))
		mailer->pressed = 1;

	/*
	 * Any input may change the view, but a motion of the pointer only when
	 * it lights another widget or drags (BUG-226: a frame for every motion
	 * left the pointer behind).
	 */
	if (event->kind != KL_WINDOW_MOTION)
		mailer->dirty = 1;

	/* A question asked takes the input, and every input draws it again (ws177-p015). */
	ui = mailer->ui;
	if (mailer->view.question != ML_QUESTION_NONE) {
		ui = mailer->dialog_ui;
		mailer->dirty = 1;
	}

	/* Each kind of input. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		/* A drag draws the whole window; another lit widget only its part (BUG-226). */
		redraw = kl_ui_pointer_motion(ui, ml_units(mailer->scale, event->x), ml_units(mailer->scale, event->y));
		if (mailer->buttons_held != 0U)
			mailer->dirty = 1;
		else if (redraw)
			mailer->lit_changed = 1;
		break;
	case KL_WINDOW_LEAVE:
		(void)kl_ui_pointer_leave(ui);
		break;
	case KL_WINDOW_BUTTON:
		/* The buttons held, for the motions of a drag. */
		if (event->pressed)
			mailer->buttons_held++;
		else if (mailer->buttons_held != 0U)
			mailer->buttons_held--;

		/* The left button presses the widgets. */
		(void)kl_ui_pointer_motion(ui, ml_units(mailer->scale, event->x), ml_units(mailer->scale, event->y));
		if (event->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(ui, event->pressed, event->arrival_us);
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		/* The wheel glides; a touch pad's fingers hold the content, and it flies on when they lift (BUG-211). */
		/* A touch pad's distances are the window's pixels, which kl_ui takes in logical ones; a wheel's are as they were. */
		axis = *event;
		if (axis.axis_source == KL_AXIS_SOURCE_FINGER) {
			axis.dx = ml_units(mailer->scale, axis.dx);
			axis.dy = ml_units(mailer->scale, axis.dy);
		}
		taken = kl_ui_axis(ui, &axis);
		if (taken == KL_UI_AXIS_FLUNG)
			ml_log("KINETIC fling source=finger");
		break;
	case KL_WINDOW_TOUCH_DOWN:
		(void)kl_ui_touch_down(ui, event->id, event->time_us, event->arrival_us, ml_units(mailer->scale, event->x), ml_units(mailer->scale, event->y));
		break;
	case KL_WINDOW_TOUCH_MOTION:
		(void)kl_ui_touch_motion(ui, event->id, event->time_us, event->arrival_us, ml_units(mailer->scale, event->x), ml_units(mailer->scale, event->y));
		break;
	case KL_WINDOW_TOUCH_UP:
		(void)kl_ui_touch_up(ui, event->id, event->time_us, event->arrival_us);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		(void)kl_ui_touch_cancel(ui, event->arrival_us);
		break;
	case KL_WINDOW_KEY:
		/* Ctrl+Q quits; the other keys go to the widgets, and those no widget takes to the view. */
		if (event->pressed &&
		    (event->modifiers & KL_MOD_CTRL) != 0U &&
		    event->code == ML_KEY_Q)
			mailer->view.quit = 1;
		else
			(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);
		break;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		/* Text from an input method or the on-screen keyboard, for the field with the keyboard (BUG-203, BUG-204). */
		(void)kl_ui_text(ui, event);
		break;
	case KL_WINDOW_RESIZE:
		mailer->resized = 1;
		break;
	case KL_WINDOW_FOCUS:
		/* While the window is in front, the resident keeps the folder shown fresh. */
		ml_feed_front(mailer->feed, event->pressed);
		break;
	case KL_WINDOW_SCALE:
		mailer->scale = kl_window_scale(mailer->window);
		if (mailer->scale == 0U)
			mailer->scale = KL_SCALE_BASE;
		kl_ui_set_scale(mailer->ui, mailer->scale);
		kl_ui_set_scale(mailer->dialog_ui, mailer->scale);
		if (mailer->canvas_made) {
			kl_canvas_set_scale(&mailer->canvas, mailer->scale);
			ml_logical_size(mailer);
		}
		mailer->dirty = 1;
		break;
	case KL_WINDOW_CLOSE:
		mailer->view.quit = 1;
		break;
	case KL_WINDOW_DROP_ENTER:
	case KL_WINDOW_DROP_MOTION:
	case KL_WINDOW_DROP_LEAVE:
	case KL_WINDOW_DROP:
		/* Files or a picture dragged over the window (ws189-p004). */
		ml_drop(mailer, event);
		break;
	default:
		break;
	}
}

/*
 * Remakes the presenter and the canvas at the window's size; nonzero when
 * it cannot.
 */
static int
ml_resize(
	struct ml_window *mailer)
{
	uint32_t *pixels;
	int see_through;
	int status;

	/* The presenter at the window's size. */
	status = kl_window_present_resize(mailer->window, &mailer->width, &mailer->height);
	if (status != 0) {
		ml_log("FAILED operation=present error=%d", status);
		return -1;
	}

	/* The compositor's glass, when the frames are blended by their alpha (decided at the first size). */
	if (!mailer->glass_decided) {
		mailer->glass_decided = 1;
		see_through = kl_window_see_through(mailer->window);
		if (see_through) {
			mailer->style.glass = 1;
			mailer->view.glass = 1;
		}

		/* The log line the tests read. */
		ml_log("GLASS see_through=%d", see_through);
	}

	/* A frame's pixels of its size. */
	pixels = malloc((size_t)mailer->width * (size_t)mailer->height * sizeof(pixels[0]));
	if (pixels == NULL)
		return -1;

	/* The canvas on them, in place of the old one. */
	if (mailer->canvas_made)
		kl_canvas_release(&mailer->canvas);
	mailer->canvas_made = 0;
	free(mailer->pixels);
	mailer->pixels = pixels;
	status = kl_canvas_init(&mailer->canvas, mailer->pixels, (size_t)mailer->width, (int)mailer->width, (int)mailer->height);
	if (status != 0)
		return -1;
	kl_canvas_set_scale(&mailer->canvas, mailer->scale);
	ml_logical_size(mailer);

	/* Succeeded: drawn again at the new size. */
	mailer->canvas_made = 1;
	mailer->style.canvas = &mailer->canvas;
	mailer->dirty = 1;
	return 0;
}

/*
 * Draws and shows a frame when something changed or moves, then takes the
 * keys no widget took.
 */
static void
ml_draw(
	struct ml_window *mailer,
	uint64_t now_us)
{
	struct kl_glass_panel panels[ML_PANELS_MAX];
	struct kl_event event;
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	uint64_t draw_started;
	uint64_t draw_ended;
	unsigned pane_flags;
	unsigned part_count;
	unsigned index;
	size_t count;
	int whole;
	int status;
	int error;
	int taken;
	int need;
	int pace;
	int pressed;

	/* Nothing changed and nothing moves: no frame. */
	if (!mailer->dirty && !mailer->moving && !mailer->lit_changed)
		return;

	/*
	 * A frame once the compositor took the last one (ws210-p014 F2.2):
	 * until then nothing is consumed, so what changes meanwhile is drawn
	 * as one frame in its latest state.
	 */
	pace = kl_window_frame_wait(mailer->window, now_us);
	if (pace != 0)
		return;

	/*
	 * Only another widget lit: the frame is drawn within the parts the
	 * widgets tell alone, the rest keeping its pixels (BUG-226,
	 * ws210-p014: the widget lit when the last frame was drawn and the one
	 * lit now; none when the pointer came back; the whole window when the
	 * parts cannot be told).
	 */
	part_count = 0;
	if (!mailer->dirty && !mailer->moving && mailer->lit_changed && mailer->view.question == ML_QUESTION_NONE) {
		need = kl_ui_take_frame(mailer->ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		if (need == KL_FRAME_NONE) {
			mailer->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			part_count = 0;
	}
	mailer->lit_changed = 0;

	/* Records when drawing begins and whether this frame draws the whole window. */
	draw_started = kl_clock_us();
	whole = 0;
	if (part_count == 0U)
		whole = 1;

	/* The view, all of it. */
	mailer->dirty = 0;
	pressed = mailer->pressed;
	mailer->pressed = 0;
	if (part_count == 0U) {
		kl_ui_begin(mailer->ui, now_us);
		ml_view_draw(&mailer->view, mailer->ui, &mailer->style, (int)mailer->logical_width, (int)mailer->logical_height, now_us);
		mailer->moving = kl_ui_end(mailer->ui, now_us);
	}

	/* Or within each part in turn, the rest keeping the last frame's pixels. */
	for (index = 0; index < part_count; index++) {
		kl_canvas_clip_push(&mailer->canvas, &parts[index]);
		kl_ui_begin(mailer->ui, now_us);
		ml_view_draw(&mailer->view, mailer->ui, &mailer->style, (int)mailer->logical_width, (int)mailer->logical_height, now_us);
		mailer->moving = kl_ui_end(mailer->ui, now_us);
		kl_canvas_clip_pop(&mailer->canvas);
	}

	/* The Outbox drawn is seen. */
	ml_outbox_drawn(mailer);

	/* The question over it. */
	ml_draw_question(mailer, now_us);

	/* A widget pressed acts while the view is drawn, which may still show what was before: it is drawn once more. */
	if (pressed)
		mailer->dirty = 1;

	/*
	 * The text input is asked for while a field has the keyboard, and told
	 * where its caret is, so that an input method's candidates and the
	 * on-screen keyboard stay out of its way; the widgets' Cut, Copy and
	 * Paste use the window's clipboard (ws190-p002: the bar of the fingers'
	 * selection too).
	 */
	kl_ui_window_text(mailer->ui, mailer->window);

	/* The glass's panels for the frame; a compositor without glass leaves the window opaque from the next one. */
	if (mailer->view.glass) {
		count = ml_view_panels(&mailer->view, (int)mailer->logical_width, (int)mailer->logical_height, panels, ML_PANELS_MAX);
		for (index = 0U; index < (unsigned)count; index++) {
			panels[index].x = ml_pixel(panels[index].x, mailer->scale);
			panels[index].y = ml_pixel(panels[index].y, mailer->scale);
			panels[index].width = ml_pixel(panels[index].width, mailer->scale);
			panels[index].height = ml_pixel(panels[index].height, mailer->scale);
			panels[index].radius = (float)ml_pixel((int)(panels[index].radius + 0.5f), mailer->scale);
		}
		error = kl_window_set_glass(mailer->window, panels, count);
		if (error != 0) {
			ml_log("GLASS failed error=%d", error);
			mailer->view.glass = 0;
			mailer->style.glass = 0;
			mailer->dirty = 1;
		}
	}

	/* The frame shown, by its parts alone when it was drawn so (BUG-221). */
	if (part_count != 0U && mailer->scale != KL_SCALE_BASE) {
		struct kl_rect pixel_parts[KL_FRAME_PARTS_MAX];

		ml_part_pixels(mailer, parts, part_count, pixel_parts);
		status = kl_window_present_parts(mailer->window, mailer->pixels, (size_t)mailer->width, pixel_parts, part_count);
	} else {
		status = kl_window_present_parts(mailer->window, mailer->pixels, (size_t)mailer->width, parts, part_count);
	}
	if (status == EAGAIN)
		mailer->resized = 1;
	mailer->present_busy = (status == EBUSY);
	if (mailer->present_busy)
		mailer->dirty = 1;

	/* Reports frame duration from before drawing through present for drag pacing. */
	draw_ended = kl_clock_us();
	pn_drawn(&mailer->view.panes, draw_started, draw_ended, whole);

	/* The keys no widget took, and the input that met no widget. */
	for (;;) {
		taken = kl_ui_take(mailer->ui, &event);
		if (!taken)
			break;

		/* Lets a focused pane gap take navigation and reset keys before the view. */
		pane_flags = pn_key(&mailer->view.panes, mailer->ui, &event, draw_ended);
		if ((pane_flags & PN_WHOLE) != 0U)
			mailer->dirty = 1;
		if ((pane_flags & PN_PART) != 0U)
			mailer->lit_changed = 1;
		if ((pane_flags & PN_TOOK) != 0U)
			continue;

		/* A key is the view's; it draws again. */
		if (event.kind == KL_EVENT_KEY) {
			ml_view_key(&mailer->view, event.code, event.modifiers, now_us);
			mailer->dirty = 1;
		}
	}
}

/*
 * Reports how long the loop may wait for input (ms): no time while a frame
 * is due, a frame's time while something moves, until the view's notice
 * goes, or a second.
 */
static int
ml_wait(
	const struct ml_window *mailer,
	uint64_t now_us)
{
	uint64_t retry_left;
	uint64_t look_left;
	uint64_t check_left;
	int pace;
	int pane_wait;
	int wait;

	/* A frame wanted: whether it may be drawn now, or how long the compositor's answer is waited for at most (-1: until it comes, ws210-p014 F2.6). */
	pace = -1;
	if (mailer->dirty || mailer->lit_changed || mailer->moving)
		pace = kl_window_frame_wait(mailer->window, now_us);

	/* A frame due now (or its lit part), or requests to carry out (which do not wait for the compositor). */
	if (pace == 0 && !mailer->present_busy && (mailer->dirty || mailer->lit_changed))
		return 0;
	if (mailer->view.request_count != 0U)
		return 0;

	/* Something moving, or a frame the compositor could not take yet (it waits for a buffer it gives back, which arrives as an event). */
	if (pace == 0 && (mailer->moving || mailer->present_busy))
		return ML_MOVING_MS;

	/* The view's notice, or a second. */
	wait = ml_view_wait(&mailer->view, now_us);
	if (wait < 0 || wait > ML_IDLE_MS)
		wait = ML_IDLE_MS;

	/* Wakes when the wait for Check Sent Mail ends. */
	if (mailer->check_answered) {
		if (now_us >= mailer->check_until)
			return 0;
		check_left = (mailer->check_until - now_us + 999U) / 1000U;
		if (check_left < (uint64_t)wait)
			wait = (int)check_left;
	}

	/* Wakes when the look for the resident's accounts ends. */
	if (mailer->view.looking) {
		if (now_us >= mailer->look_until)
			return 0;
		look_left = (mailer->look_until - now_us + 999U) / 1000U;
		if (look_left < (uint64_t)wait)
			wait = (int)look_left;
	}

	/* Wakes in time for a pending pane redraw or delayed keyboard save. */
	pane_wait = pn_wait(&mailer->view.panes, now_us);
	if (pane_wait >= 0 && pane_wait < wait)
		wait = pane_wait;

	/* Wakes promptly when a scheduled password retry is due. */
	if (mailer->password_retry_at != 0U) {
		if (now_us >= mailer->password_retry_at)
			return 0;
		retry_left = (mailer->password_retry_at - now_us + 999U) / 1000U;
		if (retry_left < (uint64_t)wait)
			wait = (int)retry_left;
	}

	/* The compositor's answer, waited for at most so long. */
	if (pace > 0 && pace < wait)
		wait = pace;

	/* The time to wait. */
	return wait;
}

/*
 * Reads the accounts, opens the desktop's settings and starts the thread
 * that gets the mail, then asks it for every account's mail.  Without an
 * account the view shows the form of a new one.
 */
static void
ml_servers_start(
	struct ml_window *mailer)
{
	struct ml_account_config accounts[ML_ACCOUNTS_MAX];
	size_t count;
	size_t index;
	int error;

	/* The accounts on the disk. */
	count = 0;
	error = ml_config_folder(mailer->folder, sizeof(mailer->folder));
	if (error == 0)
		error = ml_accounts_load(mailer->folder, accounts, ML_ACCOUNTS_MAX, &count);
	if (error != 0)
		ml_log("ACCOUNTS failed error=%d", error);
	for (index = 0; index < count; index++)
		(void)ml_store_add_account(&accounts[index]);
	explicit_bzero(accounts, sizeof(accounts));
	ml_log("ACCOUNTS count=%zu", count);
	if (count == 0U) {
		mailer->view.adding = 1;
		mailer->view.choosing = 1;
		mailer->view.choice = -1;
	}

	/* The desktop's settings: whether the browser may fill in sign-in codes, and its changes. */
	mailer->settings = kl_settings_open(kl_app_display(mailer->app), NULL);
	if (mailer->settings != NULL) {
		mailer->view.codes_allowed = kl_settings_get_int(mailer->settings, ML_CODES_SETTING, 0);
		(void)kl_settings_watch(mailer->settings, ML_CODES_SETTING, ml_codes_changed, mailer, NULL);
	}

	/* The thread, which gets every account's mail first by itself. */
	mailer->trust_account = -1;
	ml_sync_begin(mailer);
}

/* Starts the thread with the accounts of the store; it posts when results wait. */
static void
ml_sync_begin(
	struct ml_window *mailer)
{
	const struct ml_account_config *accounts;
	char words[512];
	char number[16];
	size_t count;
	int unread;
	int ready;
	int error;

	/* The thread. */
	accounts = ml_accounts(&count);
	error = ml_sync_start(accounts, count, ml_sync_ready, mailer->app, &mailer->sync);
	if (error != 0) {
		ml_log("SYNC failed error=%d", error);
		(void)snprintf(number, sizeof(number), "%d", error);
		(void)kl_tr_format(words, sizeof(words), kl_tr("Mail cannot reach the servers ({1})."), number, (const char *)NULL);
		ml_status_set(mailer, words);
		mailer->sync = NULL;
		return;
	}

	/* An unread password is read again later. */
	unread = ml_any_password_unread();
	if (!unread) {
		mailer->password_retry_at = 0U;
	} else if (mailer->password_retry_at == 0U) {
		mailer->password_retry_at = kl_clock_us() + ML_PASSWORD_RETRY_FIRST_US;
	}

	/* The lacking accounts are told anew: removing one moves the others' bits. */
	mailer->status_unread = 0U;
	mailer->status_missing = 0U;

	/* Says the mail is got when an account can be, and tells the lacking ones. */
	ready = ml_any_password_ready();
	if (ready)
		ml_status_set(mailer, "Getting mail...");
	ml_status_show(mailer);
}

/*
 * Starts the thread again with the accounts as they are now (an account
 * changed, removed or trusted): the old one ends its sessions, and the
 * new one gets every account's mail (the store keeps what it has).
 */
static void
ml_servers_restart(
	struct ml_window *mailer)
{
	/* The old thread. */
	if (mailer->sync != NULL) {
		ml_sync_stop(mailer->sync);
		mailer->sync = NULL;
	}

	/* The new one. */
	ml_sync_begin(mailer);
	ml_log("SYNC restarted");
}

/*
 * Tells the window's loop that results wait, on the thread (the context
 * is the application): an event posted to the application.  Returns 0, or
 * the post's error (the thread tries again with its next result).
 */
static int
ml_sync_ready(
	void *context)
{
	struct kl_app *app;
	int error;

	/* The post (refused only for want of memory). */
	app = context;
	error = kl_app_post(app, ML_POST_RESULTS, NULL);
	if (error != 0) {
		ml_log("SYNC post error=%d", error);
		return error;
	}

	/* Succeeded: the window was told. */
	return 0;
}

/*
 * Starts the feed of the accounts the resident keeps; without it Mail shows
 * only its own.  With none by hand the form waits a little for them.
 */
static void
ml_feed_start(
	struct ml_window *mailer)
{
	char directory[ML_PATH_MAX];
	size_t count;
	int error;

	/* The directory of the mail of the resident, and its feed. */
	error = ol_kind_directory("mail", directory, sizeof(directory));
	if (error == 0) {
		(void)snprintf(mailer->online_directory, sizeof(mailer->online_directory), "%s", directory);
		ml_seen_read(&mailer->seen, directory);
		mailer->startup_until = kl_clock_us() + ML_STARTUP_US;
		error = ml_feed_open(directory, ml_feed_ready, mailer->app, &mailer->feed);
	}
	if (error != 0) {
		ml_log("FEED failed error=%d", error);
		mailer->feed = NULL;
		return;
	}

	/* No account by hand: nothing is shown until the resident's are known. */
	(void)ml_accounts(&count);
	if (count != 0U)
		return;
	mailer->view.adding = 0;
	mailer->view.looking = 1;
	mailer->look_until = kl_clock_us() + ML_LOOK_US;
}

/*
 * Connects to the online accounts when the page of a new account first
 * shows; a system without them offers IMAP alone, and any other failure
 * leaves the page as before an answer.
 */
static void
ml_offers_begin(
	struct ml_window *mailer)
{
	int shown;
	int error;

	/* Once, and only when the page shows. */
	if (mailer->offers_tried)
		return;
	shown = ml_view_services_shown(&mailer->view);
	if (!shown)
		return;
	mailer->offers_tried = 1;

	/* The connection and the list. */
	error = ml_offers_open(mailer->app, &mailer->offers_link);
	if (error == ENOTSUP) {
		mailer->view.offers.known = 1;
		mailer->view.offers.services = 0U;
		mailer->dirty = 1;
		return;
	}
	if (error != 0)
		ml_log("OFFERS failed error=%d", error);
}

/* Takes the online accounts' answers into the page. */
static void
ml_offers_news(
	struct ml_window *mailer)
{
	int changed;

	/* None without a connection. */
	if (mailer->offers_link == NULL)
		return;

	/* Drawn again when the rows may be others. */
	changed = ml_offers_take(mailer->offers_link, &mailer->view.offers);
	if (changed)
		mailer->dirty = 1;
}

/* Tells the window the feed has news; on the feed's thread. */
static int
ml_feed_ready(
	void *context)
{
	struct kl_app *app;
	int error;

	/* The post (refused only for want of memory). */
	app = context;
	error = kl_app_post(app, ML_POST_FEED, NULL);
	if (error != 0) {
		ml_log("FEED post error=%d", error);
		return error;
	}

	/* Succeeded: the window was told. */
	return 0;
}

/* Takes the feed's news into the store and the view. */
static void
ml_feed_news(
	struct ml_window *mailer)
{
	struct ml_feed_news news;
	char id[33];
	int taken;

	/* Each piece of news. */
	for (;;) {
		taken = ml_feed_take(mailer->feed, &news);
		if (!taken)
			break;
		mailer->dirty = 1;

		/* Each kind. */
		switch (news.kind) {
		case ML_FEED_LIST:
			ml_list_news(mailer, news.ids, news.count);
			break;
		case ML_FEED_SHOWN:
			(void)snprintf(id, sizeof(id), "%s", news.shown->id);
			ml_shown_news(mailer, news.shown);
			ml_outbox_shown(mailer, id);
			ml_moving_shown(mailer, id);
			break;
		case ML_FEED_BODY:
			ml_body_news(mailer, news.key, &news.body);
			break;
		case ML_FEED_STATUS:
			mailer->said = news.status;
			mailer->said_known = 1;
			mailer->view.resident_away = !news.status.running;
			break;
		case ML_FEED_FAILED:
			ml_change_failed(mailer, news.error);
			break;
		case ML_FEED_DRAFT:
			ml_draft_news(mailer, &news);
			break;
		case ML_FEED_SENT:
			ml_sent_news(mailer, &news);
			break;
		case ML_FEED_DRAFT_OPENED:
			ml_draft_opened(mailer, &news);
			break;
		case ML_FEED_SEND_DONE:
			ml_send_done(mailer, &news);
			break;
		case ML_FEED_MOVED:
			ml_moved_news(mailer, &news);
			break;
		default:
			break;
		}
	}
}

/* Hands what is to be kept to the feed, which stores it. */
static void
ml_kept_hand(
	struct ml_window *mailer)
{
	struct ml_kept *kept;
	int error;

	for (;;) {
		kept = ml_view_take_kept(&mailer->view);
		if (kept == NULL)
			break;

		/* Without a feed there are no accounts of the resident. */
		if (mailer->feed == NULL) {
			ml_kept_free(kept);
			continue;
		}

		/* Without memory it waits for the next round. */
		error = ml_feed_keep(mailer->feed, kept);
		if (error != 0) {
			ml_view_return_kept(&mailer->view, kept);
			ml_draft_failed(mailer, error);
			break;
		}
	}
}

/* Takes how keeping a draft went. */
static void
ml_draft_news(
	struct ml_window *mailer,
	struct ml_feed_news *news)
{
	struct ml_kept *kept;
	uint64_t now;
	int current;
	int differs;

	/* Whether it is of what is being written now. */
	now = kl_clock_us();
	differs = strcmp(mailer->view.writing.draft.uuid, news->key);
	current = mailer->view.composing && differs == 0;

	/* Stored: in the account, or on this computer as the account goes. */
	if (news->error == 0) {
		mailer->quit_held = 0;
		if (current)
			mailer->view.writing.done = news->serial;
		if (news->removed) {
			if (current)
				mailer->view.writing.stored = 0;
		} else if (news->local) {
			ml_view_notice(&mailer->view, "The account was removed. The draft was saved on this computer.", now);
			if (current)
				mailer->view.writing.gone = 1;
		} else if (current) {
			mailer->view.writing.stored = 1;
		}
		return;
	}

	/* A file's bytes are nowhere: the window gives all of it. */
	if (news->error == ENOENT && !news->local && news->kept == NULL) {
		if (current) {
			(void)ml_view_writing_due(&mailer->view, now, 1);
			mailer->view.writing.gone = 1;
		}
		return;
	}

	/* Not stored: what is being written stays and is kept again. */
	ml_draft_failed(mailer, news->error);
	kept = news->kept;
	news->kept = NULL;
	ml_draft_back(mailer, kept, current, now);
}

/*
 * Brings back a writing that could not be stored (kept, taken; NULL when the
 * window still has it); current: it is the one being written now.
 */
static void
ml_draft_back(
	struct ml_window *mailer,
	struct ml_kept *kept,
	int current,
	uint64_t now)
{
	int restored;
	int error;

	if (kept == NULL) {
		ml_view_writing_failed(&mailer->view, now);
		return;
	}

	/* The writing is still that draft: it is newer than what failed. */
	if (current) {
		ml_view_writing_failed(&mailer->view, now);
		ml_kept_free(kept);
		return;
	}

	/* The one the window let go of comes back, or is given once more. */
	restored = ml_view_writing_restore(&mailer->view, kept, now);
	if (restored)
		return;
	if (!kept->tried) {
		kept->tried = 1;
		error = ml_feed_keep(mailer->feed, kept);
		if (error == 0)
			return;
	}
	ml_kept_free(kept);
}

/* Sends the message being written for an account of the resident; a second press while it goes does nothing. */
static void
ml_online_send(
	struct ml_window *mailer)
{
	struct ml_letter *letter;
	const char *address;
	char notice[512];
	uint64_t now;
	int error;

	now = kl_clock_us();
	if (!mailer->view.composing || mailer->view.writing.sending || mailer->feed == NULL)
		return;

	/* An account that went: what is written is kept on this computer instead. */
	address = ml_online_address(mailer->view.writing.id);
	if (address == NULL) {
		(void)ml_view_writing_due(&mailer->view, now, 1);
		ml_kept_hand(mailer);
		return;
	}

	/* The message and its receivers. */
	error = ml_view_letter(&mailer->view, address, time(NULL), &letter, notice, sizeof(notice));
	if (error != 0) {
		ml_view_notice(&mailer->view, notice, now);
		ml_log("SEND refused error=%d", error);
		return;
	}

	/* What waits to be kept goes first, so that no older form comes after the send. */
	ml_kept_hand(mailer);
	error = ENOMEM;
	if (mailer->view.kept == NULL)
		error = ml_feed_send(mailer->feed, letter);
	if (error != 0) {
		ml_letter_free(letter);
		ml_view_writing_failed(&mailer->view, now);
		ml_view_notice(&mailer->view, "The message could not be sent.", now);
		return;
	}
	mailer->view.writing.sending = 1;
	ml_log("SEND queued online");
}

/* Takes how sending went. */
static void
ml_sent_news(
	struct ml_window *mailer,
	struct ml_feed_news *news)
{
	const struct ol_status_account *account;
	struct ml_kept *kept;
	const char *words;
	size_t index;
	uint64_t now;
	int current;
	int differs;

	/* Whether it is the one being written, on its way. */
	now = kl_clock_us();
	differs = strcmp(mailer->view.writing.draft.uuid, news->key);
	current = mailer->view.composing && mailer->view.writing.sending && differs == 0;

	/* Sent: the resident has it, and sends it once it reaches the service. */
	if (news->error == 0) {
		words = "The message is being sent.";
		for (index = 0; index < mailer->said.count; index++) {
			account = &mailer->said.accounts[index];
			differs = strcmp(account->id, news->id);
			if (differs == 0)
				differs = strcmp(account->error, "offline");
			if (differs == 0)
				words = "The message will be sent when the network is back.";
		}
		ml_view_notice(&mailer->view, words, now);
		mailer->quit_held = 0;
		if (current)
			ml_view_writing_sent(&mailer->view);
		return;
	}

	/* Kept on this computer as its account goes. */
	if (news->local) {
		ml_view_notice(&mailer->view, "The account was removed. The draft was saved on this computer.", now);
		if (current)
			ml_view_writing_unsent(&mailer->view, now, news->serial, 1, 1);
		return;
	}

	/* Not sent: the writing stays; one closed meanwhile whose draft was not stored comes back. */
	if (news->error != EALREADY)
		mailer->save_failed = 1;
	kept = news->kept;
	news->kept = NULL;
	if (current)
		ml_view_writing_unsent(&mailer->view, now, news->serial, kept == NULL, 0);
	if (kept != NULL)
		ml_draft_back(mailer, kept, current, now);

	/* A version that may wait to be sent is looked for before the next Send. */
	differs = strcmp(mailer->view.writing.draft.uuid, news->key);
	if (mailer->view.composing && differs == 0)
		ml_view_writing_send_state(&mailer->view, news, now);
	words = "The message could not be sent.";
	if (news->error == ENOSPC || news->error == EDQUOT)
		words = "The message could not be sent: the disk is full.";
	if (news->error == EALREADY && news->earlier == ML_EARLIER_WAITS)
		words = "An earlier version of this message is already waiting to be sent. Discard it in Outbox to send this one.";
	if (news->error == EALREADY && news->earlier == ML_EARLIER_SENT)
		words = "An earlier version of this message was already sent. Send again to send this one too.";
	ml_view_notice(&mailer->view, words, now);
	ml_log("SEND failed error=%d", news->error);
}

/* Asks the feed what the view asked of a message of the Outbox. */
static void
ml_send_asked(
	struct ml_window *mailer,
	const struct ml_request *request)
{
	unsigned what;
	int error;

	/* Tried again, sent again though it may arrive twice, moved into Drafts, or discarded. */
	what = ML_SEND_CHECK;
	if (request->action == ML_ACTION_SEND_TWICE)
		what = ML_SEND_TWICE;
	if (request->action == ML_ACTION_SEND_DISCARD)
		what = ML_SEND_DISCARD;
	if (request->action == ML_ACTION_SEND_TO_DRAFT)
		what = ML_SEND_TO_DRAFT;
	if (mailer->feed == NULL)
		return;
	error = ml_feed_send_ask(mailer->feed, what, request->online, request->key);
	if (error != 0) {
		ml_view_notice(&mailer->view, "That could not be asked.", kl_clock_us());
		return;
	}
	ml_log("SEND ask what=%u", what);

	/* The Drafts it goes to are shown. */
	if (request->action == ML_ACTION_SEND_TO_DRAFT) {
		(void)snprintf(mailer->moving_id, sizeof(mailer->moving_id), "%s", request->online);
		ml_moving_shown(mailer, mailer->moving_id);
	}

	/* Check Sent Mail tells what became of it; only the last one asked. */
	if (request->action != ML_ACTION_SEND_CHECK)
		return;
	(void)snprintf(mailer->check_uuid, sizeof(mailer->check_uuid), "%.36s", request->key);
	(void)snprintf(mailer->check_id, sizeof(mailer->check_id), "%s", request->online);
	mailer->check_answered = 0;
	(void)snprintf(mailer->view.checking, sizeof(mailer->view.checking), "%.36s", request->key);
	mailer->view.checked_uuid[0] = '\0';
}

/* Takes the answer about a message of the Outbox. */
static void
ml_send_done(
	struct ml_window *mailer,
	const struct ml_feed_news *news)
{
	const char *words;
	int differs;

	/* Check Sent Mail: the account's next forms tell what became of it; one gone tells it was sent. */
	differs = strcmp(mailer->check_uuid, news->key);
	if (news->change == ML_SEND_CHECK && differs == 0 && !mailer->check_answered) {
		if (news->error != 0 && news->error != ENOENT) {
			ml_check_end(mailer, "Could not check now.");
			return;
		}
		mailer->check_answered = 1;
		mailer->check_until = kl_clock_us() + (uint64_t)ML_CHECK_MS * 1000U;
		return;
	}

	/* Done, or a message no longer there or no longer one to send twice: its row says. */
	if (news->error == 0 || news->error == ENOENT || news->error == EINVAL)
		return;
	words = "The message could not be sent again.";
	if (news->change == ML_SEND_DISCARD)
		words = "The message could not be discarded.";
	if (news->change == ML_SEND_DISCARD && news->error == EBUSY)
		words = "The message is being sent now.";
	if (news->error == ENOTCONN)
		words = "Mail is not being updated right now.";
	ml_view_notice(&mailer->view, words, kl_clock_us());
}

/*
 * Shows the Drafts of the account whose message is moving there, once they are
 * among its folders, unless the user went elsewhere meanwhile.
 */
static void
ml_moving_shown(
	struct ml_window *mailer,
	const char *id)
{
	const struct ml_shown *account;
	size_t at;
	int differs;

	/* The account asked, still shown in its Outbox. */
	differs = strcmp(id, mailer->moving_id);
	if (mailer->moving_id[0] == '\0' || differs != 0)
		return;
	differs = strcmp(mailer->view.online, mailer->moving_id);
	if (differs == 0)
		differs = strcmp(mailer->view.stream, MR_OUTBOX);
	if (differs != 0) {
		mailer->moving_id[0] = '\0';
		return;
	}

	/* Its folder of drafts, when it has one now. */
	account = ml_online_of(id);
	if (account == NULL)
		return;
	for (at = 0; at < account->place_count; at++) {
		if (account->places[at].role != MB_ROLE_DRAFTS)
			continue;
		mailer->moving_id[0] = '\0';
		ml_view_place(&mailer->view, account->id, account->places[at].stream);
		mailer->view.opened = 0;
		return;
	}
}

/*
 * Takes how a move into Drafts ended: the draft this window asked for is
 * written again, unless something else is being written.
 */
static void
ml_moved_news(
	struct ml_window *mailer,
	const struct ml_feed_news *news)
{
	const char *words;
	int error;

	if (news->error == 0) {
		if (news->change != ML_SEND_TO_DRAFT)
			return;
		if (mailer->view.composing) {
			ml_view_notice(&mailer->view, "The message was moved to Drafts.", kl_clock_us());
			return;
		}
		error = ml_feed_draft_open(mailer->feed, news->id, news->key);
		if (error != 0)
			ml_view_notice(&mailer->view, "The draft could not be opened.", kl_clock_us());
		return;
	}

	words = "The message could not be moved to Drafts.";
	if (news->error == EALREADY)
		words = "The message had been sent.";
	if (news->error == EBUSY)
		words = "The message is being sent now.";
	ml_view_notice(&mailer->view, words, kl_clock_us());
}

/* What became of the message Check Sent Mail was asked of, as its account now shows it. */
static void
ml_check_conclude(
	struct ml_window *mailer,
	const struct ml_shown *account)
{
	const struct mr_send *send;
	struct tm parts;
	time_t now;
	char note[512];
	char clock[16];
	int differs;

	/* Gone: the service had it. */
	send = ml_send_find(account, mailer->check_uuid);
	if (send == NULL) {
		ml_view_notice(&mailer->view, "It had been sent.", kl_clock_us());
		ml_check_end(mailer, "");
		return;
	}

	/* Still not known to be sent: it was looked for and not found. */
	differs = strcmp(send->word, "unknown");
	if (send->state == MR_SEND_BLOCKED && differs == 0) {
		now = time(NULL);
		memset(&parts, 0, sizeof(parts));
		(void)localtime_r(&now, &parts);
		(void)snprintf(clock, sizeof(clock), "%02d:%02d", parts.tm_hour, parts.tm_min);
		(void)kl_tr_format(note, sizeof(note), kl_tr("Not found in Sent yet. Checked at {1}."), clock, (const char *)NULL);
		ml_check_end(mailer, note);
		return;
	}

	/* Blocked for another reason, or a try that failed: it could not be looked for. */
	if (send->state == MR_SEND_BLOCKED ||
	    ((send->state == MR_SEND_CHECKS || send->state == MR_SEND_WAITS) && send->word[0] != '\0'))
		ml_check_end(mailer, "Could not check now.");
}

/* Ends the wait for Check Sent Mail, with what stands under the reason ("" for nothing). */
static void
ml_check_end(
	struct ml_window *mailer,
	const char *note)
{
	(void)snprintf(mailer->view.checked_uuid, sizeof(mailer->view.checked_uuid), "%s", mailer->check_uuid);
	(void)snprintf(mailer->view.checked, sizeof(mailer->view.checked), "%s", note);
	mailer->view.checking[0] = '\0';
	mailer->check_uuid[0] = '\0';
	mailer->check_answered = 0;
}

/* Takes what a new form of an account says of its Outbox. */
static void
ml_outbox_shown(
	struct ml_window *mailer,
	const char *id)
{
	const struct ml_shown *account;
	int differs;
	int unseen;

	account = ml_online_of(id);
	if (account == NULL)
		return;

	/* What became of the message looked for. */
	differs = strcmp(id, mailer->check_id);
	if (differs == 0 && mailer->check_answered)
		ml_check_conclude(mailer, account);

	/* At the start, an Outbox with a message the user never saw is opened in place of the inbox. */
	if (kl_clock_us() >= mailer->startup_until)
		return;
	unseen = ml_seen_new(&mailer->seen, account);
	if (!unseen)
		return;
	mailer->startup_until = 0U;
	ml_view_place(&mailer->view, account->id, MR_OUTBOX);
	mailer->view.opened = 0;
	ml_log("OUTBOX opened at the start");
}

/* Notes the messages of the Outbox shown that wait for the user as seen. */
static void
ml_outbox_drawn(
	struct ml_window *mailer)
{
	const struct ml_shown *account;
	int differs;
	int added;
	int error;

	/* Only the Outbox, drawn. */
	differs = strcmp(mailer->view.stream, MR_OUTBOX);
	if (mailer->view.online[0] == '\0' || differs != 0 || mailer->view.composing || mailer->view.adding)
		return;
	account = ml_online_of(mailer->view.online);
	if (account == NULL)
		return;
	added = ml_seen_note(&mailer->seen, account);
	if (!added || mailer->online_directory[0] == '\0')
		return;

	error = ml_seen_write(&mailer->seen, mailer->online_directory);
	if (error != 0)
		ml_log("OUTBOX seen not kept error=%d", error);
}

/* The address of an account of the resident, or NULL when it is not there. */
static const char *
ml_online_address(
	const char *id)
{
	const struct ml_shown *shown;
	size_t count;
	size_t index;
	int differs;

	count = ml_online_count();
	for (index = 0; index < count; index++) {
		shown = ml_online(index);
		differs = strcmp(shown->id, id);
		if (differs == 0)
			return shown->address;
	}

	/* Not one of the resident's accounts now. */
	return NULL;
}

/* Tells the user a draft could not be saved. */
static void
ml_draft_failed(
	struct ml_window *mailer,
	int error)
{
	const char *words;

	words = "The draft could not be saved.";
	if (error == ENOSPC || error == EDQUOT)
		words = "The draft could not be saved: the disk is full.";
	ml_view_notice(&mailer->view, words, kl_clock_us());
	mailer->save_failed = 1;
	mailer->dirty = 1;
	ml_log("DRAFT failed error=%d", error);
}

/* Writes a draft read back again. */
static void
ml_draft_opened(
	struct ml_window *mailer,
	struct ml_feed_news *news)
{
	size_t index;
	int differs;

	/* It could not be read, or it is being written already. */
	differs = strcmp(mailer->view.writing.draft.uuid, news->key);
	if (news->error != 0) {
		ml_view_notice(&mailer->view, "The draft could not be opened.", kl_clock_us());
		ml_log("DRAFT open error=%d", news->error);
	} else if (!mailer->view.composing || differs != 0) {
		ml_view_write_draft(&mailer->view, news->id, news->draft, news->files);
	}

	/* What the writing did not take goes. */
	if (news->files != NULL && news->draft != NULL) {
		for (index = 0; index < news->draft->file_count; index++)
			free(news->files[index].data);
	}
	free(news->files);
	news->files = NULL;
	if (news->draft != NULL)
		mb_draft_clear(news->draft);
	free(news->draft);
	news->draft = NULL;
}

/*
 * Keeps what is being written before the end, and waits a while for it to be
 * stored; returns 1 to hold the end once when it could not be.
 */
static int
ml_quit_hold(
	struct ml_window *mailer)
{
	struct timespec pause;
	uint64_t started;
	uint64_t now;
	int busy;

	mailer->save_failed = 0;
	(void)ml_view_writing_leave(&mailer->view);
	if (mailer->view.composing && mailer->view.writing.id[0] != '\0')
		mailer->save_failed = 1;
	ml_kept_hand(mailer);

	/* Its news is queued before the feed stops being busy. */
	started = kl_clock_us();
	for (;;) {
		busy = ml_feed_busy(mailer->feed);
		if (mailer->feed != NULL)
			ml_feed_news(mailer);
		now = kl_clock_us();
		if (!busy || now - started >= ML_QUIT_WAIT_US)
			break;
		pause.tv_sec = 0;
		pause.tv_nsec = 10000000L;
		(void)nanosleep(&pause, NULL);
	}

	/* Held once: asked again, the window closes. */
	if (!mailer->save_failed || mailer->quit_held)
		return 0;
	mailer->quit_held = 1;
	mailer->view.quit = 0;
	mailer->dirty = 1;

	/* Held: the writing is back. */
	return 1;
}

/* Takes which accounts the resident keeps (ids, taken). */
static void
ml_list_news(
	struct ml_window *mailer,
	char (*ids)[33],
	size_t count)
{
	size_t index;
	int differs;
	int made;
	int gone;

	/* An account that was not listed before, while the page of a new account shows. */
	ml_arrived_find(mailer, ids, count);

	/* The list kept, and the accounts not in it gone. */
	free(mailer->listed);
	mailer->listed = ids;
	mailer->listed_count = count;
	mailer->listed_known = 1;
	ml_online_keep((const char (*)[33])mailer->listed, mailer->listed_count);
	ml_log("ONLINE accounts=%zu", count);

	/* What is written for an account that went is kept on this computer now. */
	gone = mailer->view.composing && mailer->view.writing.id[0] != '\0' && !mailer->view.writing.gone;
	for (index = 0; gone && index < count; index++) {
		differs = strcmp(ids[index], mailer->view.writing.id);
		if (differs == 0)
			gone = 0;
	}
	if (gone) {
		made = ml_view_writing_due(&mailer->view, kl_clock_us(), 1);
		if (made)
			mailer->view.writing.gone = 1;
	}

	/* The new one is there already: the page gives way to it. */
	ml_arrived_show(mailer);

	/* None: the form, when there is none by hand either. */
	if (count != 0U)
		return;
	mailer->view.looking = 0;
	ml_form_if_none(mailer);
}

/* Takes an account of the resident as it is now (shown, taken). */
static void
ml_shown_news(
	struct ml_window *mailer,
	struct ml_shown *shown)
{
	struct ml_message *message;
	char key[MB_KEY_ROOM];
	char id[33];
	size_t index;
	long found;
	int differs;
	int draft;
	int error;

	/* The message chosen, by its key, before its place in the list changes. */
	key[0] = '\0';
	if (mailer->view.online[0] != '\0' && mailer->view.selected >= 0) {
		message = ml_store_at(mailer->view.selected);
		if (message != NULL && message->key != NULL)
			(void)snprintf(key, sizeof(key), "%s", message->key);
	}

	/* In place of the one before, in the list's order when it is in it. */
	(void)snprintf(id, sizeof(id), "%s", shown->id);
	error = ml_online_put(shown);
	if (error != 0)
		ml_log("ONLINE put error=%d", error);
	for (index = 0; index < mailer->listed_count; index++) {
		differs = strcmp(mailer->listed[index], id);
		if (differs == 0) {
			ml_online_keep((const char (*)[33])mailer->listed, mailer->listed_count);
			break;
		}
	}
	ml_online_choose(mailer->view.online, mailer->view.stream);

	/* The same message stays chosen, with its body (a draft has none to ask for); one gone leaves none. */
	if (key[0] != '\0') {
		found = ml_online_find(key);
		mailer->view.selected = found;
		if (found < 0 && !mailer->view.composing)
			mailer->view.opened = 0;
		draft = key[0] == 'd';
		if (found >= 0 && !draft)
			ml_body_show(mailer, key);
	}

	/* The account that came while the page of a new account showed. */
	ml_arrived_show(mailer);

	/* The first of the resident's: a form that was there for none goes. */
	mailer->view.looking = 0;
	if (mailer->form_for_none) {
		mailer->form_for_none = 0;
		differs = ml_form_untouched(&mailer->view);
		if (differs)
			mailer->view.adding = 0;
	}
}

/* Keeps the id of an account the resident lists that it did not list before, while the page of a new account shows. */
static void
ml_arrived_find(
	struct ml_window *mailer,
	char (*ids)[33],
	size_t count)
{
	size_t index;
	size_t before;
	int differs;

	/* The first list tells no account as new, and only the page asks. */
	if (!mailer->listed_known || !mailer->view.adding || !mailer->view.choosing)
		return;

	/* The first id the list before has not. */
	for (index = 0; index < count; index++) {
		for (before = 0; before < mailer->listed_count; before++) {
			differs = strcmp(mailer->listed[before], ids[index]);
			if (differs == 0)
				break;
		}
		if (before == mailer->listed_count) {
			(void)snprintf(mailer->arrived, sizeof(mailer->arrived), "%s", ids[index]);
			return;
		}
	}
}

/* Shows the new account's inbox in place of the page, once it was read. */
static void
ml_arrived_show(
	struct ml_window *mailer)
{
	const struct ml_shown *account;
	size_t count;
	size_t index;
	int differs;

	/* No new account waits. */
	if (mailer->arrived[0] == '\0')
		return;

	/* Still to be read. */
	count = ml_online_count();
	differs = 1;
	for (index = 0; index < count; index++) {
		account = ml_online(index);
		differs = strcmp(account->id, mailer->arrived);
		if (differs == 0)
			break;
	}
	if (differs != 0)
		return;

	/* The page gives way to its inbox, unless the user left it since. */
	if (mailer->view.adding && mailer->view.choosing) {
		ml_view_place(&mailer->view, mailer->arrived, "");
		mailer->view.adding = 0;
		mailer->view.choosing = 0;
		mailer->view.opened = 0;
		mailer->form_for_none = 0;
		mailer->dirty = 1;
		ml_log("ONLINE added account shown");
	}
	mailer->arrived[0] = '\0';
}

/* Takes the body of a message; only the one chosen gets it. */
static void
ml_body_news(
	struct ml_window *mailer,
	const char *key,
	struct mr_body *body)
{
	struct ml_message *message;
	int differs;

	/* The message chosen. */
	message = NULL;
	if (mailer->view.online[0] != '\0' && mailer->view.selected >= 0)
		message = ml_store_at(mailer->view.selected);
	differs = 1;
	if (message != NULL && message->key != NULL)
		differs = strcmp(message->key, key);
	if (differs != 0) {
		mr_body_clear(body);
		return;
	}

	/* Kept for the account's next reading, and shown. */
	mr_body_clear(&mailer->body);
	mailer->body = *body;
	memset(body, 0, sizeof(*body));
	(void)snprintf(mailer->body_key, sizeof(mailer->body_key), "%s", key);
	ml_body_show(mailer, key);
}

/*
 * Gives the message chosen the body kept when it is its; else asks for its
 * body.
 */
static void
ml_body_show(
	struct ml_window *mailer,
	const char *key)
{
	int differs;
	int error;

	/* Another message's body is kept: this one's is asked for. */
	differs = strcmp(mailer->body_key, key);
	if (differs != 0) {
		mr_body_clear(&mailer->body);
		memset(&mailer->body, 0, sizeof(mailer->body));
		(void)snprintf(mailer->body_key, sizeof(mailer->body_key), "%s", key);
		ml_feed_body(mailer->feed, mailer->view.online, key);
		return;
	}

	/* Its own, once it came. */
	if (mailer->body.state == MB_BODY_NOT_ASKED)
		return;
	error = ml_online_body(key, &mailer->body);
	if (error != 0)
		ml_log("ONLINE body error=%d", error);
}

/* The view asked for the body of a message (opening it, or Try Again). */
static void
ml_body_wanted(
	struct ml_window *mailer,
	const struct ml_request *request)
{
	struct ml_message *message;
	char key[MB_KEY_ROOM];
	long index;

	/* By its key: the list may have changed since it was asked. */
	index = request->message;
	if (request->key[0] != '\0')
		index = ml_online_find(request->key);

	/* A message of the resident. */
	message = ml_store_at(index);
	if (mailer->view.online[0] == '\0' || message == NULL || message->key == NULL)
		return;
	(void)snprintf(key, sizeof(key), "%s", message->key);

	/* The one kept shows at once; the feed is asked either way (an opened mail is told to the resident). */
	ml_body_show(mailer, key);
	ml_feed_body(mailer->feed, mailer->view.online, key);
}

/*
 * Saves what the user did with a message of the resident (read, moved or
 * deleted), and shows it at once: the feed writes the change, the resident
 * sends it.
 */
static void
ml_online_change(
	struct ml_window *mailer,
	const struct ml_request *request)
{
	const struct ml_shown *account;
	const char *from;
	const char *to;
	unsigned change;
	unsigned role;
	size_t index;
	int error;

	/* The account it was asked on, and the message. */
	account = ml_online_of(request->online);
	if (account == NULL || request->key[0] == '\0')
		return;

	/* What kind of change; a move names where from and where to. */
	change = ML_CHANGE_SEEN;
	from = NULL;
	to = NULL;
	if (request->action == ML_ACTION_REMOVE_MESSAGE)
		change = ML_CHANGE_REMOVE;
	if (request->action == ML_ACTION_ARCHIVE || request->action == ML_ACTION_DELETE) {
		change = ML_CHANGE_MOVE;
		role = MB_ROLE_TRASH;
		if (request->action == ML_ACTION_ARCHIVE)
			role = MB_ROLE_ARCHIVE;
		for (index = 0; index < account->place_count && to == NULL; index++) {
			if (account->places[index].role == role)
				to = account->places[index].stream;
		}
		if (to == NULL)
			return;
		from = request->stream;
	}

	/* Saved on the feed's thread; without memory nothing changes. */
	error = ml_feed_change(mailer->feed, change, request->online, request->key, from, to);
	if (error != 0) {
		ml_change_failed(mailer, error);
		return;
	}
	ml_log("CHANGE kind=%u", change);

	/* The screen first; the folders' streams are the account's, still there. */
	ml_online_shown(mailer, request, change, to);
}

/* Shows a change at once in the account on the screen: the read mark, or the message gone. */
static void
ml_online_shown(
	struct ml_window *mailer,
	const struct ml_request *request,
	unsigned change,
	const char *to)
{
	struct ml_message *message;
	char selected[MB_KEY_ROOM];
	long found;
	int unread;
	int differs;

	/* Another account on the screen: its next reading tells. */
	differs = strcmp(mailer->view.online, request->online);
	if (differs != 0)
		return;
	found = ml_online_find(request->key);
	message = NULL;
	if (found >= 0)
		message = ml_store_at(found);

	/* Read: the mark off, one unread fewer. */
	if (change == ML_CHANGE_SEEN) {
		if (message != NULL)
			message->flags &= ~ML_UNREAD;
		ml_online_unread(request->stream, -1);
		return;
	}

	/* The message chosen, by its key, before the list changes. */
	selected[0] = '\0';
	if (mailer->view.selected >= 0) {
		message = ml_store_at(mailer->view.selected);
		if (message != NULL && message->key != NULL)
			(void)snprintf(selected, sizeof(selected), "%s", message->key);
	}

	/* Gone from the list; an unread one takes its number with it. */
	unread = 0;
	if (found >= 0) {
		message = ml_store_at(found);
		if ((message->flags & ML_UNREAD) != 0U)
			unread = 1;
	}
	(void)ml_online_hide(request->key);
	if (unread) {
		ml_online_unread(request->stream, -1);
		if (to != NULL)
			ml_online_unread(to, 1);
	}

	/* The message chosen stays chosen; one gone leaves none. */
	if (selected[0] == '\0')
		return;
	mailer->view.selected = ml_online_find(selected);
	if (mailer->view.selected < 0)
		mailer->view.opened = 0;
}

/* The account of the resident of an id, or NULL. */
static const struct ml_shown *
ml_online_of(
	const char *id)
{
	const struct ml_shown *shown;
	size_t count;
	size_t index;
	int differs;

	/* Each account. */
	count = ml_online_count();
	for (index = 0; index < count; index++) {
		shown = ml_online(index);
		differs = strcmp(shown->id, id);
		if (differs == 0)
			return shown;
	}

	return NULL;
}

/* Tells that a change could not be saved; the account's next form puts the message back. */
static void
ml_change_failed(
	struct ml_window *mailer,
	int error)
{
	const char *words;

	/* The words of why. */
	words = "The change could not be saved.";
	if (error == ENOSPC || error == EDQUOT)
		words = "The change could not be saved: the disk is full.";
	if (error == ENOENT || error == EBUSY)
		words = "This account is being removed.";
	ml_view_notice(&mailer->view, words, kl_clock_us());
	mailer->dirty = 1;
	ml_log("CHANGE failed error=%d", error);
}

/* Asks, when the account shown has changes the service refused, whether they were seen. */
static void
ml_ask_refused(
	struct ml_window *mailer)
{
	const struct ml_shown *shown;
	const char *pattern;
	char title[ML_TEXT_MAX];
	char number[32];

	/* Refused changes of the account shown. */
	shown = ml_online_of(mailer->view.online);
	if (shown == NULL || shown->refused == 0U)
		return;

	/* Their number, and that the mail shows as the server has it. */
	(void)snprintf(number, sizeof(number), "%zu", shown->refused);
	pattern = kl_trn("{1} change could not be made", "{1} changes could not be made", (unsigned long)shown->refused);
	(void)kl_tr_format(title, sizeof(title), pattern, number, (const char *)NULL);
	ml_view_ask(&mailer->view, ML_QUESTION_REFUSED, title, "The mail is shown as the server has it.");
}

/* Tells the feed the folder shown, when it changed. */
static void
ml_feed_place(
	struct ml_window *mailer)
{
	int account;
	int stream;

	/* Told before. */
	account = strcmp(mailer->told_id, mailer->view.online);
	stream = strcmp(mailer->told_stream, mailer->view.stream);
	if (account == 0 && stream == 0)
		return;

	/* The new one ("" and "": a folder by hand). */
	(void)snprintf(mailer->told_id, sizeof(mailer->told_id), "%s", mailer->view.online);
	(void)snprintf(mailer->told_stream, sizeof(mailer->told_stream), "%s", mailer->view.stream);
	ml_feed_show(mailer->feed, mailer->told_id, mailer->told_stream);
}

/* Shows the accounts by hand again. */
static void
ml_show_hand(
	struct ml_window *mailer)
{
	mailer->view.online[0] = '\0';
	mailer->view.stream[0] = '\0';
	ml_online_choose("", "");
}

/* The resident's accounts did not come in time: nothing waits for them any more. */
static void
ml_look_end(
	struct ml_window *mailer)
{
	mailer->view.looking = 0;
	mailer->dirty = 1;
	ml_form_if_none(mailer);
}

/* Shows the form of a new account when there is no account at all. */
static void
ml_form_if_none(
	struct ml_window *mailer)
{
	size_t hand_count;
	size_t online_count;

	/* Either kind. */
	(void)ml_accounts(&hand_count);
	online_count = ml_online_count();
	if (hand_count != 0U || online_count != 0U)
		return;

	/* The page of a new account, unless one is being added already; it closes when one of the resident's comes. */
	if (!mailer->view.adding) {
		mailer->view.adding = 1;
		mailer->view.choosing = 1;
		mailer->view.choice = -1;
	}
	mailer->form_for_none = 1;
}

/* Whether nothing was written in the form of a new account. */
static int
ml_form_untouched(
	const struct ml_view *view)
{
	/* An account edited is not such a form. */
	if (view->editing >= 0)
		return 0;

	/* Each field empty. */
	if (view->setup_name.length != 0U || view->setup_address.length != 0U || view->setup_password.length != 0U)
		return 0;
	if (view->setup_imap.length != 0U || view->setup_smtp.length != 0U)
		return 0;

	return 1;
}

/* What the resident says of the account shown, or NULL. */
static const struct ol_status_account *
ml_online_account(
	const struct ml_window *mailer)
{
	size_t index;
	int differs;

	/* Each account it names. */
	for (index = 0; index < mailer->said.count; index++) {
		differs = strcmp(mailer->said.accounts[index].id, mailer->view.online);
		if (differs == 0)
			return &mailer->said.accounts[index];
	}

	return NULL;
}

/*
 * The status line of the account of the resident shown: the resident away,
 * then the account's trouble, then a first getting of its mail, then the
 * messages not sent and the changes refused, then when it was last brought
 * up to date.
 */
static void
ml_online_status(
	const struct ml_window *mailer,
	char *words,
	size_t size)
{
	const struct ol_status_account *account;
	const struct ml_shown *shown;
	const struct ol_word *word;
	const char *pattern;
	char number[32];
	struct tm parts;
	time_t last;
	size_t count;
	size_t index;
	size_t refused;
	size_t unsent;
	int syncing;
	int differs;

	words[0] = '\0';
	if (!mailer->said_known)
		return;
	if (!mailer->said.running) {
		(void)snprintf(words, size, "%s", kl_tr("Mail is not being updated right now."));
		return;
	}
	account = ml_online_account(mailer);
	if (account == NULL)
		return;

	/* Its trouble. */
	if (account->error[0] != '\0') {
		differs = strcmp(account->error, "offline");
		if (differs == 0) {
			(void)snprintf(words, size, "%s", kl_tr("Offline"));
			return;
		}
		word = ol_word_find(account->error);
		(void)snprintf(words, size, "%s", kl_tr(word->reason));
		return;
	}

	/* Its mail being got for the first time, or a part of it still to come. */
	syncing = strcmp(account->phase, "syncing") == 0;
	if (syncing && (account->last == 0 || (account->total > 0 && account->done < account->total))) {
		ml_online_progress(account, words, size);
		return;
	}

	/* Messages the service refused to send, then changes it refused. */
	refused = 0;
	unsent = 0;
	count = ml_online_count();
	for (index = 0; index < count; index++) {
		shown = ml_online(index);
		differs = strcmp(shown->id, mailer->view.online);
		if (differs == 0) {
			refused = shown->refused;
			unsent = shown->unsent;
		}
	}
	if (unsent != 0U) {
		(void)snprintf(number, sizeof(number), "%zu", unsent);
		pattern = kl_trn("{1} message could not be sent", "{1} messages could not be sent", (unsigned long)unsent);
		(void)kl_tr_format(words, size, pattern, number, (const char *)NULL);
		return;
	}
	if (refused != 0U) {
		(void)snprintf(number, sizeof(number), "%zu", refused);
		pattern = kl_trn("{1} change could not be made", "{1} changes could not be made", (unsigned long)refused);
		(void)kl_tr_format(words, size, pattern, number, (const char *)NULL);
		return;
	}

	/* When it was last up to date. */
	if (account->last <= 0)
		return;
	last = (time_t)account->last;
	(void)localtime_r(&last, &parts);
	(void)snprintf(number, sizeof(number), "%02d:%02d", parts.tm_hour, parts.tm_min);
	(void)kl_tr_format(words, size, kl_tr("Updated {1}"), number, (const char *)NULL);
}

/* "Getting mail: 1,204 of 5,000", or without the numbers when the whole is not known. */
static void
ml_online_progress(
	const struct ol_status_account *account,
	char *words,
	size_t size)
{
	char done[32];
	char total[32];

	if (account->total <= 0) {
		(void)snprintf(words, size, "%s", kl_tr("Getting mail..."));
		return;
	}

	ml_thousands(account->done, done, sizeof(done));
	ml_thousands(account->total, total, sizeof(total));
	(void)kl_tr_format(words, size, kl_tr("Getting mail: {1} of {2}"), done, total, (const char *)NULL);
}

/* A number with a comma between each three digits. */
static void
ml_thousands(
	int64_t number,
	char *text,
	size_t size)
{
	char digits[32];
	size_t length;
	size_t used;
	size_t at;

	if (number < 0)
		number = 0;
	(void)snprintf(digits, sizeof(digits), "%lld", (long long)number);
	length = strlen(digits);

	/* A comma before each group of three from the end. */
	used = 0;
	for (at = 0; at < length && used + 2U < size; at++) {
		if (at != 0U && (length - at) % 3U == 0U)
			text[used++] = ',';
		text[used++] = digits[at];
	}
	text[used] = '\0';
}

/* Takes the thread's results into the store and the view. */
static void
ml_results(
	struct ml_window *mailer)
{
	struct ml_account_config config;
	struct ml_result result;
	const char *notice;
	char words[512];
	unsigned unread;
	unsigned missing;
	unsigned lacking;
	int taken;
	int index;

	/* Each result. */
	for (;;) {
		taken = ml_sync_take(mailer->sync, &result);
		if (!taken)
			break;
		mailer->dirty = 1;

		/* Each kind. */
		switch (result.kind) {
		case ML_RESULT_MESSAGE:
			ml_result_message(mailer, &result);
			break;
		case ML_RESULT_REFRESHED:
			ml_log("REFRESHED account=%d", result.account);
			ml_status_time(mailer);
			break;
		case ML_RESULT_SENT:
			ml_log("SENT account=%d", result.account);

			/* The message by hand being written closes; one of the resident's opened meanwhile stays. */
			if (mailer->view.writing.id[0] == '\0') {
				mailer->view.composing = 0;
				ml_view_attach_clear(&mailer->view);
			}
			ml_view_notice(&mailer->view, "Message sent.", kl_clock_us());
			break;
		case ML_RESULT_SIGNED_IN:
			/* The account that worked: kept, shown, and its mail got. */
			config = mailer->pending;
			index = ml_store_add_account(&config);
			explicit_bzero(&config, sizeof(config));
			ml_log("SIGNED-IN account=%d", index);
			if (index >= 0) {
				notice = ml_accounts_keep(mailer);
				if (notice != NULL)
					ml_view_notice(&mailer->view, notice, kl_clock_us());
				ml_show_hand(mailer);
				mailer->view.account = index;
				mailer->view.folder = ML_INBOX;
				mailer->view.selected = -1;
				mailer->view.adding = 0;
				ml_status_set(mailer, "Getting mail...");
			}

			/* The tried account is not needed after (its password goes). */
			explicit_bzero(&mailer->pending, sizeof(mailer->pending));
			break;
		case ML_RESULT_CHECKED:
			/* An account's new settings work: taken. */
			ml_edited(mailer, result.account);
			break;
		case ML_RESULT_FAILED:
			/* What failed, in the status and as a notice; a certificate the user may trust is asked about. */
			ml_log("FAILED account=%d error=%d", result.account, result.error);

			/* A lacking account's mail cannot be got: the line names it itself, and only a failed send is told there. */
			ml_password_sets(&unread, &missing);
			lacking = 0U;
			if (result.account >= 0 && (unsigned)result.account < ML_ACCOUNTS_MAX)
				lacking = ((unread | missing) >> result.account) & 1U;
			ml_failed_words(&result, words, sizeof(words));
			if (result.smtp || lacking == 0U)
				ml_status_set(mailer, words);
			ml_view_notice(&mailer->view, words, kl_clock_us());
			if (result.error == ML_ERROR_UNTRUSTED)
				ml_ask_trust(mailer, &result);
			break;
		default:
			break;
		}

		/* What the result held. */
		ml_sync_release(&result);
	}
}

/*
 * Keeps a message the thread got; a new arrival is told as a
 * notification, and its sign-in code to the compositor.
 */
static void
ml_result_message(
	struct ml_window *mailer,
	const struct ml_result *result)
{
	struct kl_mail_arrival arrival;
	struct kl_system *system;
	const struct ml_account_config *accounts;
	char title[ML_TEXT_MAX + 64U];
	size_t count;
	long found;
	int error;

	/* One kept already (a fetch after a move gives its folder again). */
	found = ml_store_find(result->account, result->folder, result->uid);
	if (found >= 0)
		return;

	/* Kept. */
	error = ml_store_add_parsed(result->account, result->folder, result->uid, result->flags, &result->parsed, time(NULL));
	if (error != 0) {
		ml_log("STORE failed error=%d", error);
		return;
	}

	/* The log the tests read (no words of the message). */
	ml_log("MESSAGE account=%d folder=%s uid=%lu arrived=%d code=%d", result->account, ml_folder_name(result->folder), (unsigned long)result->uid, result->arrived, result->parsed.code[0] != '\0');

	/* Only a new unread arrival is told. */
	if (!result->arrived || (result->flags & ML_UNREAD) == 0U)
		return;

	/* A notification. */
	(void)kl_tr_format(title, sizeof(title), kl_tr("New mail from {1}"), result->parsed.from_name, (const char *)NULL);
	(void)kl_app_notify(mailer->app, title, result->parsed.subject);

	/* Its sign-in code to the compositor, for the readers the user allows. */
	if (result->parsed.code[0] == '\0')
		return;
	system = kl_app_system(mailer->app);
	if (system == NULL)
		return;
	accounts = ml_accounts(&count);
	memset(&arrival, 0, sizeof(arrival));
	arrival.account = "";
	if ((size_t)result->account < count)
		arrival.account = accounts[result->account].name;
	arrival.from = result->parsed.from_name;
	arrival.subject = result->parsed.subject;
	arrival.code = result->parsed.code;
	error = kl_system_mail_arrived(system, &arrival, NULL);
	ml_log("ARRIVED told error=%d", error);
	(void)kl_system_dispatch(system, NULL);
}

/* Carries out what the view asked. */
static void
ml_requests(
	struct ml_window *mailer)
{
	struct ml_request request;
	struct ml_message *message;
	struct ml_job job;
	const struct ol_status_account *account;
	const struct ml_shown *shown;
	char id[33];
	int differs;
	int placed;
	int taken;

	/* What is to be kept goes first, so that a draft asked for after it is read as kept. */
	ml_kept_hand(mailer);

	/* Each request. */
	for (;;) {
		taken = ml_view_take_request(&mailer->view, &request);
		if (!taken)
			break;
		mailer->dirty = 1;

		/* The sign-in codes' switch needs no server. */
		if (request.action == ML_ACTION_CODES) {
			if (mailer->settings != NULL)
				(void)kl_settings_set_int(mailer->settings, ML_CODES_SETTING, mailer->view.codes_allowed, NULL);
			continue;
		}

		/* An account removed (the thread is started again without it). */
		if (request.action == ML_ACTION_REMOVE_ACCOUNT) {
			ml_remove_account(mailer, (int)request.message);
			continue;
		}

		/* The answer about a certificate. */
		if (request.action == ML_ACTION_TRUST) {
			ml_trust(mailer, (int)request.message);
			continue;
		}

		/* A service chosen on the page of a new account is added in Settings. */
		if (request.action == ML_ACTION_ADD_SERVICE) {
			ml_add_service(mailer, (unsigned)request.message);
			continue;
		}

		/* What the resident's accounts are asked. */
		if (request.action == ML_ACTION_PLACE) {
			ml_feed_place(mailer);
			continue;
		}
		if (request.action == ML_ACTION_BODY) {
			ml_body_wanted(mailer, &request);
			continue;
		}

		/* A draft of the resident's account to be written again. */
		if (request.action == ML_ACTION_DRAFT) {
			if (request.key[0] == 'd' && request.key[1] == '/')
				(void)ml_feed_draft_open(mailer->feed, request.online, request.key + 2);
			continue;
		}

		/* A message of the resident's account goes through the resident. */
		if (request.action == ML_ACTION_SEND && mailer->view.writing.id[0] != '\0') {
			ml_online_send(mailer);
			continue;
		}

		/* What was done with a message of the resident needs no server of Mail's own. */
		if (request.action == ML_ACTION_REMOVE_MESSAGE ||
		    (request.online[0] != '\0' && (request.action == ML_ACTION_ARCHIVE || request.action == ML_ACTION_DELETE || request.action == ML_ACTION_SEEN))) {
			ml_online_change(mailer, &request);
			continue;
		}
		if (request.action == ML_ACTION_SEND_CHECK || request.action == ML_ACTION_SEND_AGAIN ||
		    request.action == ML_ACTION_SEND_TWICE || request.action == ML_ACTION_SEND_DISCARD ||
		    request.action == ML_ACTION_SEND_TO_DRAFT) {
			ml_send_asked(mailer, &request);
			continue;
		}
		if (request.action == ML_ACTION_SEND_COPY) {
			kl_window_copy(mailer->window, mailer->view.details, strlen(mailer->view.details));
			continue;
		}
		if (request.action == ML_ACTION_DROP_REFUSED) {
			ml_feed_drop_refused(mailer->feed, request.online);
			continue;
		}
		if (request.action == ML_ACTION_ONLINE_STATUS) {
			account = ml_online_account(mailer);
			if (account == NULL)
				continue;
			differs = strcmp(account->error, "sign_in");
			if (differs != 0)
				differs = strcmp(account->error, "denied");
			shown = ml_online_of(mailer->view.online);
			if (differs == 0) {
				ml_action(mailer, ML_ACTION_ONLINE_ACCOUNT);
			} else {
				/* Messages not sent are looked at in the Outbox; changes refused are asked about besides. */
				placed = account->error[0] == '\0' && shown != NULL && shown->unsent != 0U;
				if (placed) {
					(void)snprintf(id, sizeof(id), "%s", shown->id);
					ml_view_place(&mailer->view, id, MR_OUTBOX);
				}
				if (!placed || shown->refused != 0U)
					ml_ask_refused(mailer);
			}
			continue;
		}
		if (request.action == ML_ACTION_GET)
			ml_feed_sync(mailer->feed);

		/* Without the thread nothing reaches a server. */
		if (mailer->sync == NULL) {
			ml_view_notice(&mailer->view, "Mail cannot reach the servers.", kl_clock_us());
			continue;
		}

		/* Each kind. */
		switch (request.action) {
		case ML_ACTION_SEND:
			ml_request_send(mailer);
			break;
		case ML_ACTION_GET:
			ml_refresh_all(mailer);
			break;
		case ML_ACTION_ARCHIVE:
			ml_request_move(mailer, request.message, ML_ARCHIVE);
			break;
		case ML_ACTION_DELETE:
			ml_request_move(mailer, request.message, ML_TRASH);
			break;
		case ML_ACTION_SEEN:
			/* Marked read on the server. */
			message = ml_store_at(request.message);
			if (message == NULL || message->uid == 0U)
				break;
			memset(&job, 0, sizeof(job));
			job.kind = ML_JOB_SEEN;
			job.account = message->account;
			job.folder = message->folder;
			job.uid = message->uid;
			(void)ml_sync_queue(mailer->sync, &job);
			break;
		case ML_ACTION_SIGN_IN:
			/* A new account signs in; an account edited has its new settings tried. */
			if (mailer->view.editing >= 0) {
				ml_request_check(mailer);
				break;
			}

			/* A new account. */
			ml_request_sign_in(mailer);
			break;
		default:
			break;
		}
	}

	/* The folder shown, when the view moved to another side or account. */
	ml_feed_place(mailer);
}

/* Writes the message of the view and asks the thread to send it from the account shown. */
static void
ml_request_send(
	struct ml_window *mailer)
{
	const struct ml_account_config *accounts;
	struct ml_job job;
	size_t count;
	int error;

	/* An account to send from, and someone to send to. */
	accounts = ml_accounts(&count);
	if ((size_t)mailer->view.account >= count) {
		ml_view_notice(&mailer->view, "Add an account to send mail.", kl_clock_us());
		return;
	}

	/* Someone to send to. */
	if (mailer->view.to.length == 0U) {
		ml_view_notice(&mailer->view, "Write whom the message is to.", kl_clock_us());
		return;
	}

	/* The message and its receivers. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEND;
	job.account = mailer->view.account;
	error = ml_compose_with(&accounts[mailer->view.account], mailer->view.to.text, mailer->view.cc.text, mailer->view.subject.text,
	    mailer->view.body.text, mailer->view.reply_id, mailer->view.attachments, mailer->view.attachment_count, time(NULL), &job.raw, &job.length);
	if (error != 0) {
		ml_view_notice(&mailer->view, "The message could not be written.", kl_clock_us());
		return;
	}

	/* The receivers: To and Cc. */
	(void)snprintf(job.receivers, sizeof(job.receivers), "%s,%s", mailer->view.to.text, mailer->view.cc.text);

	/* To the thread (it frees the bytes). */
	error = ml_sync_queue(mailer->sync, &job);
	if (error != 0) {
		free(job.raw);
		return;
	}

	/* The status while it is sent. */
	ml_status_set(mailer, "Sending...");
	ml_log("SEND queued bytes=%zu", job.length);
}

/*
 * Moves a message to the archive or the trash: hidden at once, moved on
 * the server.  A message of the trash deleted is deleted for good
 * (ws177-p015).
 */
static void
ml_request_move(
	struct ml_window *mailer,
	long index,
	enum ml_folder to_folder)
{
	struct ml_message *message;
	struct ml_job job;

	/* The message. */
	message = ml_store_at(index);
	if (message == NULL)
		return;

	/* Deleted in the trash: for good, on the server too. */
	if (message->folder == ML_TRASH && to_folder == ML_TRASH) {
		if (message->uid != 0U) {
			memset(&job, 0, sizeof(job));
			job.kind = ML_JOB_DELETE;
			job.account = message->account;
			job.folder = message->folder;
			job.uid = message->uid;
			(void)ml_sync_queue(mailer->sync, &job);
		}

		/* Hidden here. */
		message->folder = ML_FOLDERS;
		ml_log("DELETE message=%ld", index);
		ml_view_notice(&mailer->view, "The message is deleted for good.", kl_clock_us());
		return;
	}

	/* Already in that folder. */
	if (message->folder == to_folder)
		return;

	/* On the server (the copy comes back as the folder's new message). */
	if (message->uid != 0U) {
		memset(&job, 0, sizeof(job));
		job.kind = ML_JOB_MOVE;
		job.account = message->account;
		job.folder = message->folder;
		job.uid = message->uid;
		job.to_folder = to_folder;
		(void)ml_sync_queue(mailer->sync, &job);
	}

	/* Hidden here. */
	message->folder = ML_FOLDERS;
	ml_log("MOVE message=%ld to=%s", index, ml_folder_name(to_folder));
}

/* Asks the thread to try the form's new account; it is kept when it works. */
static void
ml_request_sign_in(
	struct ml_window *mailer)
{
	struct ml_account_config config;
	struct ml_job job;
	int error;

	/* The form's account. */
	error = ml_form_config(mailer, &config);
	if (error != 0)
		return;

	/* Tried by the thread; kept when it works. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SIGN_IN;
	job.account = -1;
	job.config = config;
	mailer->pending = config;
	error = ml_sync_queue(mailer->sync, &job);
	explicit_bzero(&config, sizeof(config));
	explicit_bzero(&job, sizeof(job));
	if (error != 0)
		return;
	ml_status_set(mailer, "Signing in...");
	ml_log("SIGN-IN queued");
}

/* Asks the thread to try the form's new settings of the account edited; they are taken when they work. */
static void
ml_request_check(
	struct ml_window *mailer)
{
	const struct ml_account_config *accounts;
	struct ml_account_config config;
	struct ml_job job;
	size_t count;
	int same;
	int error;

	/* The account edited. */
	accounts = ml_accounts(&count);
	if (mailer->view.editing < 0 || (size_t)mailer->view.editing >= count)
		return;

	/* The form's settings. */
	error = ml_form_config(mailer, &config);
	if (error != 0)
		return;

	/* A server that stays the same keeps the certificate the user trusted. */
	same = strcmp(config.imap.host, accounts[mailer->view.editing].imap.host);
	if (same == 0 && config.imap.port == accounts[mailer->view.editing].imap.port)
		(void)snprintf(config.imap.pin, sizeof(config.imap.pin), "%s", accounts[mailer->view.editing].imap.pin);
	same = strcmp(config.smtp.host, accounts[mailer->view.editing].smtp.host);
	if (same == 0 && config.smtp.port == accounts[mailer->view.editing].smtp.port)
		(void)snprintf(config.smtp.pin, sizeof(config.smtp.pin), "%s", accounts[mailer->view.editing].smtp.pin);

	/* Tried by the thread on a session of its own. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_CHECK;
	job.account = mailer->view.editing;
	job.config = config;
	mailer->pending = config;
	error = ml_sync_queue(mailer->sync, &job);
	explicit_bzero(&config, sizeof(config));
	explicit_bzero(&job, sizeof(job));
	if (error != 0)
		return;
	ml_status_set(mailer, "Checking the account...");
	ml_log("CHECK queued account=%d", mailer->view.editing);
}

/*
 * Reads the form into an account: the servers by the address's domain when
 * they are not written, and iCloud's for its addresses.  Returns 0, or -1
 * with the status saying what is missing.
 */
static int
ml_form_config(
	struct ml_window *mailer,
	struct ml_account_config *config)
{
	const char *domain;
	char server[ML_TEXT_MAX + 8U];
	int icloud;
	int error;

	/* An address with a domain, and a password. */
	domain = strchr(mailer->view.setup_address.text, '@');
	if (domain == NULL || domain[1] == '\0' || mailer->view.setup_password.length == 0U) {
		(void)snprintf(mailer->view.status, sizeof(mailer->view.status), "Write the email address and its password.");
		return -1;
	}

	/* The domain after the at sign, and whether it is one of iCloud's. */
	domain++;
	icloud = ml_icloud_domain(domain);

	/* The account. */
	memset(config, 0, sizeof(*config));
	(void)snprintf(config->name, sizeof(config->name), "%s", mailer->view.setup_name.text);
	if (config->name[0] == '\0')
		(void)snprintf(config->name, sizeof(config->name), "%s", mailer->view.setup_address.text);
	(void)snprintf(config->address, sizeof(config->address), "%s", mailer->view.setup_address.text);
	(void)snprintf(config->user, sizeof(config->user), "%s", mailer->view.setup_address.text);
	(void)snprintf(config->password, sizeof(config->password), "%s", mailer->view.setup_password.text);

	/* The IMAP server, imap.<domain> when it is not written. */
	(void)snprintf(server, sizeof(server), "%s", mailer->view.setup_imap.text);
	if (server[0] == '\0' && icloud)
		(void)snprintf(server, sizeof(server), "imap.mail.me.com:993");
	else if (server[0] == '\0')
		(void)snprintf(server, sizeof(server), "imap.%s", domain);
	error = ml_server_parse(server, 993U, &config->imap);

	/* The SMTP server, smtp.<domain> when it is not written. */
	(void)snprintf(server, sizeof(server), "%s", mailer->view.setup_smtp.text);
	if (server[0] == '\0' && icloud)
		(void)snprintf(server, sizeof(server), "smtp.mail.me.com:587");
	else if (server[0] == '\0')
		(void)snprintf(server, sizeof(server), "smtp.%s", domain);
	if (error == 0)
		error = ml_server_parse(server, 465U, &config->smtp);
	if (error != 0) {
		(void)snprintf(mailer->view.status, sizeof(mailer->view.status), "A server is not written right.");
		return -1;
	}

	/* Succeeded: the form's account is read. */
	return 0;
}

/* Tells whether a domain is one of iCloud's mail, whose servers it does not name. */
static int
ml_icloud_domain(
	const char *domain)
{
	static const char *const domains[] = { "icloud.com", "me.com", "mac.com" };
	size_t index;
	int differs;

	/* Each of its domains. */
	for (index = 0; index < sizeof(domains) / sizeof(domains[0]); index++) {
		differs = strcasecmp(domain, domains[index]);
		if (differs == 0)
			return 1;
	}

	/* Another service's. */
	return 0;
}

/*
 * Writes the accounts in the store to the settings file and their passwords
 * to their stores, and once both went through erases the passwords waiting to
 * be.  Returns the words to tell the user on a failure, else NULL.
 */
static const char *
ml_accounts_keep(
	struct ml_window *mailer)
{
	const struct ml_account_config *accounts;
	size_t count;
	int error;

	/* The settings; without them the passwords stay as they are. */
	accounts = ml_accounts(&count);
	error = ml_accounts_save_settings(mailer->folder, accounts, count);
	if (error != 0) {
		ml_log("ACCOUNTS save-failed error=%d", error);
		return ML_SETTINGS_SAVE_FAILED_TEXT;
	}

	/* The passwords. */
	error = ml_accounts_save_passwords(mailer->folder, accounts, count);
	if (error != 0) {
		ml_log("ACCOUNTS password-save-failed error=%d", error);
		return ML_PASSWORD_SAVE_FAILED_TEXT;
	}

	/* Succeeded: everything is kept, so the passwords no account needs go. */
	ml_forget_passwords(mailer);
	return NULL;
}

/* Remembers an address whose saved password is to be erased; the oldest one waiting is given up when there is no room. */
static void
ml_forget_add(
	struct ml_window *mailer,
	const char *address)
{
	size_t index;
	int same;

	/* Nothing is saved for no address. */
	if (address[0] == '\0')
		return;

	/* Already waiting. */
	for (index = 0; index < mailer->forget_count; index++) {
		same = strcmp(mailer->forget[index], address);
		if (same == 0)
			return;
	}

	/* Room for one more. */
	if (mailer->forget_count == ML_ACCOUNTS_MAX) {
		memmove(mailer->forget[0], mailer->forget[1], (ML_ACCOUNTS_MAX - 1U) * sizeof(mailer->forget[0]));
		mailer->forget_count--;
		ml_log("ACCOUNTS forget-list-full");
	}

	(void)snprintf(mailer->forget[mailer->forget_count], sizeof(mailer->forget[0]), "%s", address);
	mailer->forget_count++;
}

/*
 * Erases the saved passwords waiting to be.  An address an account uses now
 * keeps its password and waits no longer; one that cannot be erased waits for
 * the next time.
 */
static void
ml_forget_passwords(
	struct ml_window *mailer)
{
	const struct ml_account_config *accounts;
	size_t count;
	size_t index;
	size_t account;
	size_t kept;
	int used;
	int same;
	int error;

	/* Each address waiting. */
	accounts = ml_accounts(&count);
	kept = 0;
	for (index = 0; index < mailer->forget_count; index++) {
		used = 0;
		for (account = 0; account < count; account++) {
			same = strcmp(accounts[account].address, mailer->forget[index]);
			if (same == 0)
				used = 1;
		}
		if (used)
			continue;

		/* Its password is erased. */
		error = ml_secret_save(mailer->folder, mailer->forget[index], "");
		if (error == 0)
			continue;

		/* It waits, moved up over those done. */
		ml_log("ACCOUNTS secret-erase-failed error=%d", error);
		if (kept != index)
			memcpy(mailer->forget[kept], mailer->forget[index], sizeof(mailer->forget[0]));
		kept++;
	}

	mailer->forget_count = kept;
}

/*
 * Takes the new settings of an account edited that work: kept in place of
 * the old ones, its messages got again from its servers (the thread is
 * started again), and the password of an address it no longer has erased
 * once everything is saved.
 */
static void
ml_edited(
	struct ml_window *mailer,
	int index)
{
	struct ml_account_config old;
	const struct ml_account_config *accounts;
	const char *notice;
	size_t count;
	int same;

	/* The account as it was. */
	accounts = ml_accounts(&count);
	if (index < 0 || (size_t)index >= count)
		return;
	old = accounts[index];

	/* Its new settings, its old messages gone. */
	(void)ml_store_set_account(index, &mailer->pending);
	ml_store_drop_messages(index);
	explicit_bzero(&mailer->pending, sizeof(mailer->pending));

	/* A changed address's old password waits to be erased; everything is kept on the disk. */
	accounts = ml_accounts(&count);
	same = strcmp(old.address, accounts[index].address);
	if (same != 0)
		ml_forget_add(mailer, old.address);
	explicit_bzero(&old, sizeof(old));
	notice = ml_accounts_keep(mailer);

	/* The view: the form closed and emptied (the password goes from it), the account's inbox. */
	ml_view_action(&mailer->view, ML_ACTION_CANCEL, kl_clock_us());
	ml_show_hand(mailer);
	mailer->view.account = index;
	mailer->view.folder = ML_INBOX;
	mailer->view.selected = -1;
	ml_log("EDITED account=%d", index);

	/* Notifies the user whether the updated account and its password were saved. */
	if (notice == NULL)
		notice = "The account is changed.";
	ml_view_notice(&mailer->view, notice, kl_clock_us());

	/* Its mail got again. */
	ml_servers_restart(mailer);
}

/*
 * Removes an account: from the disk with its password, from the store with
 * its messages, and from the thread (started again without it).  Nothing
 * changes when the settings file cannot be written without it.
 */
static void
ml_remove_account(
	struct ml_window *mailer,
	int index)
{
	struct ml_account_config kept[ML_ACCOUNTS_MAX];
	char address[ML_TEXT_MAX];
	char words[512];
	const struct ml_account_config *accounts;
	const char *reason;
	size_t count;
	size_t kept_count;
	size_t at;
	int waits;
	int same;
	int error;

	/* The account. */
	accounts = ml_accounts(&count);
	if (index < 0 || (size_t)index >= count)
		return;
	(void)snprintf(address, sizeof(address), "%s", accounts[index].address);

	/* The settings without it are written first. */
	kept_count = 0;
	for (at = 0; at < count; at++) {
		if (at == (size_t)index)
			continue;
		kept[kept_count] = accounts[at];
		kept_count++;
	}
	error = ml_accounts_save_settings(mailer->folder, kept, kept_count);
	if (error != 0) {
		explicit_bzero(kept, sizeof(kept));
		ml_log("ACCOUNTS save-failed error=%d", error);
		reason = strerror(error);
		(void)kl_tr_format(words, sizeof(words), kl_tr(ML_REMOVE_FAILED_TEXT), kl_tr(reason), (const char *)NULL);
		ml_view_notice(&mailer->view, words, kl_clock_us());
		return;
	}

	/* Gone from the store, with its messages; the others' passwords are saved again. */
	(void)ml_store_remove_account(index);
	error = ml_accounts_save_passwords(mailer->folder, kept, kept_count);
	if (error != 0)
		ml_log("ACCOUNTS password-save-failed error=%d", error);
	explicit_bzero(kept, sizeof(kept));

	/* Its password is erased, or waits to be. */
	ml_forget_add(mailer, address);
	ml_forget_passwords(mailer);
	waits = 0;
	for (at = 0; at < mailer->forget_count; at++) {
		same = strcmp(mailer->forget[at], address);
		if (same == 0)
			waits = 1;
	}
	(void)ml_accounts(&count);

	/* The view: the form closed and emptied, the first account's inbox, or the form of a new one when none is left. */
	ml_view_action(&mailer->view, ML_ACTION_CANCEL, kl_clock_us());
	ml_show_hand(mailer);
	mailer->view.account = 0;
	mailer->view.folder = ML_INBOX;
	mailer->view.selected = -1;
	if (count == 0U)
		ml_form_if_none(mailer);
	ml_log("REMOVED account=%d count=%zu", index, count);

	/* Notifies the user whether the removed account's saved password was erased. */
	if (waits) {
		ml_view_notice(&mailer->view, ML_PASSWORD_ERASE_FAILED_TEXT, kl_clock_us());
	} else {
		ml_view_notice(&mailer->view, "The account is removed.", kl_clock_us());
	}

	/* The thread without it. */
	ml_servers_restart(mailer);
}

/*
 * Asks the user whether to trust a server's certificate that does not
 * verify, naming the server and the certificate's fingerprint (one the
 * user did not trust in this run is not asked about again).
 */
static void
ml_ask_trust(
	struct ml_window *mailer,
	const struct ml_result *result)
{
	char grouped[ML_PIN_MAX + ML_PIN_MAX / 2U];
	char body[1536];
	char title[512];
	char words[512];
	char why[512];
	char host[204];
	const char *language;
	int limit;
	size_t index;
	size_t at;
	int same;

	/* Nothing to trust without the certificate's fingerprint. */
	if (result->fingerprint[0] == '\0')
		return;

	/* Not trusted before in this run. */
	same = strcmp(result->fingerprint, mailer->declined);
	if (same == 0)
		return;

	/* What would be trusted. */
	mailer->trust_account = result->account;
	mailer->trust_smtp = result->smtp;
	(void)snprintf(mailer->trust_fingerprint, sizeof(mailer->trust_fingerprint), "%s", result->fingerprint);

	/* The fingerprint in pairs, as certificates' viewers show it. */
	at = 0;
	for (index = 0; result->fingerprint[index] != '\0' && at + 3U < sizeof(grouped); index++) {
		if (index != 0U && index % 2U == 0U) {
			grouped[at] = ':';
			at++;
		}

		/* The digit. */
		grouped[at] = result->fingerprint[index];
		at++;
	}

	/* Its end. */
	grouped[at] = '\0';

	/* The question. */
	(void)snprintf(host, sizeof(host), "%.200s", result->host);
	(void)kl_tr_format(title, sizeof(title), kl_tr("Trust the certificate of {1}?"), host, (const char *)NULL);

	/* Why; in English its first 200 bytes, in another language (not cut within a letter) all of it. */
	ml_failed_words(result, words, sizeof(words));
	language = kl_tr_language();
	limit = (int)sizeof(why) - 1;
	if (strcmp(language, "en") == 0)
		limit = 200;
	(void)snprintf(why, sizeof(why), "%.*s", limit, words);
	(void)kl_tr_format(body, sizeof(body),
	    kl_tr("Mail cannot verify it: {1} Trust it only for a server you know, such as your own. SHA-256 {2}"),
	    why, grouped, (const char *)NULL);
	ml_view_ask(&mailer->view, ML_QUESTION_TRUST, title, body);
}

/*
 * Carries out the answer about a certificate: trusted, it is kept with
 * the account (the form's account is tried again with it; an account's
 * is kept on the disk and the thread is started again); not trusted, it
 * is not asked about again in the run.
 */
static void
ml_trust(
	struct ml_window *mailer,
	int trusted)
{
	struct ml_account_config config;
	const struct ml_account_config *accounts;
	struct ml_server *server;
	struct ml_job job;
	const char *notice;
	const char *again;
	const char *between;
	char words[512];
	size_t count;
	int error;

	/* Not trusted. */
	if (!trusted) {
		(void)snprintf(mailer->declined, sizeof(mailer->declined), "%s", mailer->trust_fingerprint);
		mailer->trust_fingerprint[0] = '\0';
		ml_log("TRUST trusted=0");
		return;
	}

	/* The form's account (new or edited): tried again with the certificate. */
	if (mailer->trust_account < 0) {
		(void)snprintf(mailer->pending.imap.pin, sizeof(mailer->pending.imap.pin), "%s", mailer->trust_fingerprint);
		memset(&job, 0, sizeof(job));
		job.kind = ML_JOB_SIGN_IN;
		job.account = -1;
		if (mailer->view.editing >= 0) {
			job.kind = ML_JOB_CHECK;
			job.account = mailer->view.editing;
		}

		/* The account with the certificate, tried again. */
		job.config = mailer->pending;
		error = 0;
		if (mailer->sync != NULL)
			error = ml_sync_queue(mailer->sync, &job);
		explicit_bzero(&job, sizeof(job));
		mailer->trust_fingerprint[0] = '\0';
		ml_log("TRUST trusted=1 account=-1 error=%d", error);
		return;
	}

	/* An account's server. */
	accounts = ml_accounts(&count);
	if ((size_t)mailer->trust_account >= count)
		return;
	config = accounts[mailer->trust_account];
	server = &config.imap;
	if (mailer->trust_smtp)
		server = &config.smtp;
	(void)snprintf(server->pin, sizeof(server->pin), "%s", mailer->trust_fingerprint);

	/* Kept, on the disk too. */
	(void)ml_store_set_account(mailer->trust_account, &config);
	explicit_bzero(&config, sizeof(config));
	notice = ml_accounts_keep(mailer);
	ml_log("TRUST trusted=1 account=%d smtp=%d", mailer->trust_account, mailer->trust_smtp);
	mailer->trust_fingerprint[0] = '\0';

	/* What could not be kept; a message that could not be sent is sent again by the user. */
	if (notice != NULL) {
		again = "";
		between = "";
		if (mailer->trust_smtp) {
			again = kl_tr("Send the message again.");
			between = " ";
		}
		(void)snprintf(words, sizeof(words), "%s%s%s", again, between, kl_tr(notice));
		ml_view_notice(&mailer->view, words, kl_clock_us());
	} else if (mailer->trust_smtp) {
		ml_view_notice(&mailer->view, "The certificate is trusted. Send the message again.", kl_clock_us());
	}

	/* The thread with it. */
	ml_servers_restart(mailer);
}

/* Draws the question asked over the window, on the question's own input (ws177-p015). */
static void
ml_draw_question(
	struct ml_window *mailer,
	uint64_t now_us)
{
	struct kl_event event;
	int moving;
	int taken;

	/* No question. */
	if (mailer->view.question == ML_QUESTION_NONE)
		return;

	/* The dialog. */
	kl_ui_begin(mailer->dialog_ui, now_us);
	ml_view_question(&mailer->view, mailer->dialog_ui, &mailer->style, (int)mailer->logical_width, (int)mailer->logical_height, now_us);
	moving = kl_ui_end(mailer->dialog_ui, now_us);
	if (moving)
		mailer->moving = 1;

	/* What it did not take is nothing. */
	for (;;) {
		taken = kl_ui_take(mailer->dialog_ui, &event);
		if (!taken)
			break;
	}

	/* An answer: the window without the question is drawn next. */
	if (mailer->view.question == ML_QUESTION_NONE)
		mailer->dirty = 1;
}

/* Asks the thread for every account's mail, retrying unread passwords first. */
static void
ml_refresh_all(
	struct ml_window *mailer)
{
	int recovered[ML_ACCOUNTS_MAX];
	struct ml_job job;
	size_t count;
	size_t index;
	int ready;

	/* Retries loading saved passwords first; recovered accounts receive ML_JOB_PASSWORD directly. */
	(void)ml_retry_passwords(mailer, recovered);

	/* Refreshes each account that was not already handed a recovered password. */
	(void)ml_accounts(&count);
	for (index = 0; index < count; index++) {
		if (recovered[index])
			continue;
		memset(&job, 0, sizeof(job));
		job.kind = ML_JOB_REFRESH;
		job.account = (int)index;
		(void)ml_sync_queue(mailer->sync, &job);
	}

	/* Says the mail is got when an account can be. */
	ready = ml_any_password_ready();
	if (ready)
		ml_status_set(mailer, "Getting mail...");
}

/*
 * Retries loading saved passwords for accounts marked unreadable and hands
 * recovered accounts to the sync thread via ML_JOB_PASSWORD without restarting
 * it.  Returns 1 if at least one account recovered, 0 otherwise.
 */
static int
ml_retry_passwords(
	struct ml_window *mailer,
	int *recovered_accounts)
{
	const struct ml_account_config *accounts;
	struct ml_account_config retry[ML_ACCOUNTS_MAX];
	int indices[ML_ACCOUNTS_MAX];
	struct ml_job job;
	size_t count;
	size_t retry_count;
	size_t index;
	int recovered;
	int unread;
	int error;

	/* Clears the caller's optional recovered-account table. */
	if (recovered_accounts != NULL) {
		for (index = 0; index < ML_ACCOUNTS_MAX; index++)
			recovered_accounts[index] = 0;
	}

	/* Stops periodic retries once no account has password_unread set. */
	unread = ml_any_password_unread();
	if (!unread) {
		mailer->password_retry_at = 0U;
		return 0;
	}

	/* Collects only accounts currently marked unreadable so working passwords stay untouched. */
	accounts = ml_accounts(&count);
	retry_count = 0;
	for (index = 0; index < count && retry_count < ML_ACCOUNTS_MAX; index++) {
		if (!accounts[index].password_unread)
			continue;
		retry[retry_count] = accounts[index];
		indices[retry_count] = (int)index;
		retry_count++;
	}

	/* Attempts to read the missing passwords again. */
	error = ml_accounts_passwords(mailer->folder, retry, retry_count);
	if (error != 0)
		ml_log("ACCOUNTS passwords-failed error=%d", error);

	/* Hands recovered accounts to the running sync thread without restarting it, and stores them. */
	recovered = 0;
	for (index = 0; index < retry_count; index++) {
		if (retry[index].password_unread)
			continue;

		/* The thread gets it first: an account it could not be handed to stays unread and is tried again. */
		if (mailer->sync != NULL) {
			memset(&job, 0, sizeof(job));
			job.kind = ML_JOB_PASSWORD;
			job.account = indices[index];
			job.config = retry[index];
			error = ml_sync_queue(mailer->sync, &job);
			explicit_bzero(&job, sizeof(job));
			if (error != 0) {
				ml_log("SYNC password-queue error=%d", error);
				continue;
			}
		}

		(void)ml_store_set_account(indices[index], &retry[index]);
		recovered = 1;
		if (recovered_accounts != NULL)
			recovered_accounts[indices[index]] = 1;
	}

	/* Wipes the temporary password copies. */
	explicit_bzero(retry, sizeof(retry));

	/* Schedules the next periodic retry while any account stays unreadable. */
	unread = ml_any_password_unread();
	if (unread) {
		mailer->password_retry_at = kl_clock_us() + ML_PASSWORD_RETRY_NEXT_US;
	} else {
		mailer->password_retry_at = 0U;
	}

	/* A recovered account's mail is got; the line tells the ones still lacking. */
	if (recovered)
		ml_status_set(mailer, "Getting mail...");
	ml_status_show(mailer);

	/* Redraws the window when at least one account recovered. */
	if (recovered)
		mailer->dirty = 1;

	/* Reports whether any account recovered. */
	return recovered;
}

/*
 * Takes the accounts lacking a password as bits of their numbers: those
 * whose saved password could not be read, and those with none saved.
 */
static void
ml_password_sets(
	unsigned *unread,
	unsigned *missing)
{
	const struct ml_account_config *accounts;
	size_t count;
	size_t index;

	/* Sorts every stored account. */
	accounts = ml_accounts(&count);
	*unread = 0U;
	*missing = 0U;
	for (index = 0; index < count && index < ML_ACCOUNTS_MAX; index++) {
		if (accounts[index].password_unread) {
			*unread |= 1U << index;
		} else if (accounts[index].password[0] == '\0') {
			*missing |= 1U << index;
		}
	}
}

/* Reports whether any account in the store has an unreadable saved password. */
static int
ml_any_password_unread(void)
{
	unsigned unread;
	unsigned missing;

	/* The unread ones' bits. */
	ml_password_sets(&unread, &missing);
	return unread != 0U;
}

/* Reports whether any account in the store has its password, so that its mail can be got. */
static int
ml_any_password_ready(void)
{
	unsigned unread;
	unsigned missing;
	unsigned every;
	size_t count;

	/* An account outside both sets. */
	(void)ml_accounts(&count);
	ml_password_sets(&unread, &missing);
	every = (1U << count) - 1U;
	return (unread | missing) != every;
}

/*
 * Keeps what the mail's work says now.  A form shows it as it is; else the
 * status line is written again, a change of the lacking accounts told
 * before being done with.
 */
static void
ml_status_set(
	struct ml_window *mailer,
	const char *text)
{
	/* The words, newer than any change of the passwords. */
	(void)snprintf(mailer->status, sizeof(mailer->status), "%s", text);
	mailer->status_told = 0;

	/* The form's line takes them as they are (drawn in the window's language). */
	if (mailer->view.adding) {
		(void)snprintf(mailer->view.status, sizeof(mailer->view.status), "%s", text);
		return;
	}

	/* Else the line follows the rules. */
	ml_status_show(mailer);
}

/*
 * Writes the status line: the password words of the selected account when
 * it lacks one, those of a change of the lacking accounts still to be told,
 * and else what the mail's work last said.  A form keeps its own words.
 */
static void
ml_status_show(
	struct ml_window *mailer)
{
	char words[512];
	unsigned unread;
	unsigned missing;
	unsigned bit;
	size_t count;
	int same;

	/* An account of the resident says its own work (the form, when open, keeps its words). */
	if (mailer->view.online[0] != '\0' && !mailer->view.adding) {
		ml_online_status(mailer, words, sizeof(words));
		same = strcmp(words, mailer->view.status);
		if (same == 0)
			return;
		(void)snprintf(mailer->view.status, sizeof(mailer->view.status), "%s", words);
		mailer->dirty = 1;
		return;
	}

	/* Takes the lacking accounts as they are now; a change of them is to be told. */
	ml_password_sets(&unread, &missing);
	if (unread != mailer->status_unread || missing != mailer->status_missing) {
		mailer->status_unread = unread;
		mailer->status_missing = missing;
		mailer->status_told = (unread | missing) != 0U;
	}

	/* The form keeps its words. */
	if (mailer->view.adding)
		return;

	/* The selected account's bit (none when no account is selected). */
	(void)ml_accounts(&count);
	bit = 0U;
	if (mailer->view.account >= 0 && (size_t)mailer->view.account < count)
		bit = 1U << mailer->view.account;

	/* The selected account first, then a change still to be told (the unread ones before the missing). */
	if ((unread & bit) != 0U) {
		ml_password_text(words, sizeof(words), unread, mailer->view.account, 1);
	} else if ((missing & bit) != 0U) {
		ml_password_text(words, sizeof(words), missing, mailer->view.account, 0);
	} else if (mailer->status_told && unread != 0U) {
		ml_password_text(words, sizeof(words), unread, -1, 1);
	} else if (mailer->status_told) {
		ml_password_text(words, sizeof(words), missing, -1, 0);
	} else {
		(void)snprintf(words, sizeof(words), "%s", kl_tr(mailer->status));
	}

	/* Draws again only when the line changes. */
	same = strcmp(words, mailer->view.status);
	if (same == 0)
		return;
	(void)snprintf(mailer->view.status, sizeof(mailer->view.status), "%s", words);
	mailer->dirty = 1;
}

/*
 * Writes the words for the accounts of a set (not empty) that lack a
 * password, naming the given one, or the lowest of the set when it is -1.
 */
static void
ml_password_text(
	char *text,
	size_t size,
	unsigned set,
	int first,
	int unread)
{
	const struct ml_account_config *accounts;
	const char *address;
	const char *pattern;
	char name[152];
	char number[16];
	size_t count;
	unsigned more;
	int index;

	/* Counts the others of the set. */
	more = 0U;
	for (index = 0; index < (int)ML_ACCOUNTS_MAX; index++) {
		if ((set & (1U << index)) == 0U)
			continue;
		if (first < 0)
			first = index;
		if (index != first)
			more++;
	}

	/* The address leads, for the line is narrow and its end is cut. */
	accounts = ml_accounts(&count);
	address = accounts[first].address;
	(void)snprintf(name, sizeof(name), "%.150s", address);
	(void)snprintf(number, sizeof(number), "%u", more);
	if (more == 0U) {
		pattern = kl_tr("{1}: no saved password. Enter it in Edit Account.");
		if (unread)
			pattern = kl_tr("{1}: the saved password could not be read. Mail will try again.");
		(void)kl_tr_format(text, size, pattern, name, (const char *)NULL);
	} else {
		pattern = kl_tr("{1} and {2} more: no saved passwords. Enter them in Edit Account.");
		if (unread)
			pattern = kl_tr("{1} and {2} more: the saved passwords could not be read. Mail will try again.");
		(void)kl_tr_format(text, size, pattern, name, number, (const char *)NULL);
	}
}

/* Sets the status to "Updated" and the time now ("Updated 09:41"). */
static void
ml_status_time(
	struct ml_window *mailer)
{
	char words[ML_TEXT_MAX];
	char clock[16];
	struct tm parts;
	time_t now;

	/* The local time. */
	now = time(NULL);
	(void)localtime_r(&now, &parts);
	(void)snprintf(clock, sizeof(clock), "%02d:%02d", parts.tm_hour, parts.tm_min);
	(void)kl_tr_format(words, sizeof(words), kl_tr("Updated {1}"), clock, (const char *)NULL);
	ml_status_set(mailer, words);
}

/* Follows a change of the sign-in codes' setting (made here or in another program). */
static void
ml_codes_changed(
	void *data,
	const char *key,
	const char *value,
	unsigned flags)
{
	struct ml_window *mailer;

	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(flags);

	/* The switch shows the value. */
	mailer = data;
	mailer->view.codes_allowed = atoi(value);
	mailer->dirty = 1;
}

/* Opens the file chooser of Attach... (one at a time; ws189-p004). */
static void
ml_attach_choose(
	struct ml_window *mailer)
{
	static const struct kl_file_chooser_listener listener = { ml_attach_chooser_done };
	struct kl_file_chooser_options options;

	/* One at a time, while a message is written. */
	if (mailer->chooser != NULL || !mailer->view.composing)
		return;

	/* One file or more to open. */
	memset(&options, 0, sizeof(options));
	options.mode = KL_FILE_CHOOSER_OPEN | KL_FILE_CHOOSER_MULTIPLE;
	options.title = kl_tr("Attach Files");
	options.application = "mailer";
	options.font = ML_FONT;
	mailer->chooser = kl_file_chooser_open(kl_app_display(mailer->app), kl_window_toplevel(mailer->window), &options, &listener, mailer);
	ml_log("ATTACH chooser ok=%d", mailer->chooser != NULL);
	if (mailer->chooser == NULL)
		ml_view_notice(&mailer->view, "The file chooser could not be shown.", kl_clock_us());
}

/* Takes the chooser's answer: the files are attached later in the loop (not from inside the chooser's own call). */
static void
ml_attach_chooser_done(
	void *data,
	struct kl_file_chooser *chooser,
	unsigned result,
	const char *path,
	size_t filter)
{
	struct ml_window *mailer;

	/* Only that it answered: the files are read from the chooser. */
	(void)chooser;
	(void)result;
	(void)path;
	(void)filter;
	mailer = data;
	mailer->chooser_answered = 1;
}

/* Attaches the files the chooser chose, once it answered; the chooser goes. */
static void
ml_attach_chosen(
	struct ml_window *mailer)
{
	size_t count;
	size_t index;
	int error;

	/* Only an answer. */
	if (!mailer->chooser_answered)
		return;
	mailer->chooser_answered = 0;

	/* Each file chosen, in order (none when cancelled), stopping at the first that cannot be attached. */
	count = kl_file_chooser_count(mailer->chooser);
	for (index = 0; index < count; index++) {
		error = ml_attach_file(mailer, kl_file_chooser_path(mailer->chooser, index));
		if (error != 0)
			break;
	}

	/* The chooser goes, its paths read. */
	kl_file_chooser_destroy(mailer->chooser);
	mailer->chooser = NULL;
	mailer->dirty = 1;
}

/*
 * Attaches a file by its path: its bytes read whole (no more than a
 * message takes), under its name, its type from its name.  A failure is
 * told.  Returns 0 or an errno value.
 */
static int
ml_attach_file(
	struct ml_window *mailer,
	const char *path)
{
	unsigned char *data;
	const char *name;
	FILE *file;
	long size;
	size_t got;
	int error;

	/* The file. */
	file = fopen(path, "rb");
	if (file == NULL) {
		error = errno;
		ml_view_notice(&mailer->view, "The file could not be read.", kl_clock_us());
		return error;
	}

	/* Its size, no more than a message takes. */
	(void)fseek(file, 0L, SEEK_END);
	size = ftell(file);
	(void)fseek(file, 0L, SEEK_SET);
	if (size < 0 || (unsigned long)size > ML_ATTACH_TOTAL_MAX) {
		fclose(file);
		ml_view_notice(&mailer->view, "The file is too large to send.", kl_clock_us());
		return EFBIG;
	}

	/* Its bytes. */
	data = malloc((size_t)size + 1U);
	if (data == NULL) {
		fclose(file);
		return ENOMEM;
	}

	/* Read whole. */
	got = fread(data, 1, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size) {
		free(data);
		ml_view_notice(&mailer->view, "The file could not be read.", kl_clock_us());
		return EIO;
	}

	/* Attached under its name. */
	name = strrchr(path, '/');
	if (name == NULL) {
		name = path;
	} else {
		name++;
	}

	/* Its copy goes with the message. */
	error = ml_view_attach(&mailer->view, name, ml_attach_type(name), data, got);
	free(data);
	if (error != 0) {
		ml_view_notice(&mailer->view, "No more files fit in this message.", kl_clock_us());
		return error;
	}

	/* Succeeded: drawn with the message. */
	mailer->dirty = 1;
	return 0;
}

/*
 * Follows a drag over the window (ws189-p004): taken as a copy over a
 * message being written (no question asked, no account's form), its
 * attachments' row lit; a drop attaches what it carries.
 */
static void
ml_drop(
	struct ml_window *mailer,
	const struct kl_window_event *event)
{
	int taken;

	/* Dropped. */
	if (event->kind == KL_WINDOW_DROP) {
		ml_drop_take(mailer);
		mailer->view.drop_over = 0;
		mailer->dirty = 1;
		return;
	}

	/* Over the message being written, or not; the window is drawn again when that changed. */
	taken = 0;
	if (event->kind != KL_WINDOW_DROP_LEAVE &&
	    mailer->view.composing &&
	    !mailer->view.adding &&
	    mailer->view.question == ML_QUESTION_NONE)
		taken = 1;
	if (taken != mailer->view.drop_over)
		mailer->dirty = 1;
	mailer->view.drop_over = taken;

	/* The answer for the place (only a changed answer is sent). */
	if (taken) {
		kl_window_answer_drop(mailer->window, KL_DND_COPY, KL_DND_COPY);
	} else {
		kl_window_answer_drop(mailer->window, 0U, 0U);
	}
}

/*
 * Attaches what was dropped (ws189-p004): each file of the file names, or
 * the picture as "image.png" ("image 2.png" ... when that name is taken),
 * then finishes the drop as a copy, or gives it up.
 */
static void
ml_drop_take(
	struct ml_window *mailer)
{
	char path[ML_PATH_MAX];
	char name[ML_TEXT_MAX];
	const char *line;
	const char *end;
	unsigned type;
	size_t length;
	size_t index;
	size_t added;
	char *data;
	int number;
	int taken;
	int same;
	int error;

	/* Only over a message being written. */
	if (!mailer->view.drop_over) {
		kl_window_finish_drop(mailer->window, 0U);
		return;
	}

	/* What was dropped. */
	error = kl_window_receive_drop(mailer->window, &data, &length, &type);
	if (error != 0) {
		ml_log("DND drop failed errno=%d", error);
		kl_window_finish_drop(mailer->window, 0U);
		return;
	}

	/* A picture: the first name not taken among the files attached. */
	added = 0;
	if (type == KL_DROP_IMAGE) {
		for (number = 1; number < 100; number++) {
			/* The name with its number (none for the first). */
			if (number == 1) {
				(void)snprintf(name, sizeof(name), "image.png");
			} else {
				(void)snprintf(name, sizeof(name), "image %d.png", number);
			}

			/* Whether a file attached has it already. */
			taken = 0;
			for (index = 0; index < mailer->view.attachment_count; index++) {
				same = strcmp(mailer->view.attachments[index].name, name);
				if (same == 0)
					taken = 1;
			}

			/* Not taken: this one. */
			if (!taken)
				break;
		}

		/* Attached. */
		error = ml_view_attach(&mailer->view, name, "image/png", (const unsigned char *)data, length);
		if (error == 0)
			added++;
	}

	/* File names: a URI a line, each file read and attached. */
	if (type == KL_DROP_URIS) {
		for (line = data; line != NULL && *line != '\0'; line = end) {
			/* The line, to its end. */
			end = strchr(line, '\n');
			if (end == NULL) {
				end = line + strlen(line);
			} else {
				end++;
			}

			/* A file's path (comments and other schemes are not), attached. */
			error = ml_uri_path(line, (size_t)(end - line), path, sizeof(path));
			if (error != 0)
				continue;
			error = ml_attach_file(mailer, path);
			if (error == 0)
				added++;
		}
	}

	/* The data is not needed any more. */
	free(data);

	/* Finished as a copy when anything was attached, else given up. */
	if (added != 0U) {
		kl_window_finish_drop(mailer->window, KL_DND_COPY);
	} else {
		kl_window_finish_drop(mailer->window, 0U);
	}

	/* The log line the tests read. */
	ml_log("DND drop type=%u added=%zu count=%zu", type, added, mailer->view.attachment_count);
	mailer->dirty = 1;
}

/* Names the MIME type of a file by its name's extension (application/octet-stream when it is not known). */
static const char *
ml_attach_type(
	const char *name)
{
	static const char *const types[][2] = {
		{ ".png", "image/png" },
		{ ".jpg", "image/jpeg" },
		{ ".jpeg", "image/jpeg" },
		{ ".gif", "image/gif" },
		{ ".pdf", "application/pdf" },
		{ ".txt", "text/plain" }
	};
	const char *dot;
	size_t index;
	int same;

	/* The extension. */
	dot = strrchr(name, '.');
	if (dot == NULL)
		return "application/octet-stream";

	/* A known one. */
	for (index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
		same = strcasecmp(dot, types[index][0]);
		if (same == 0)
			return types[index][1];
	}

	/* Any other. */
	return "application/octet-stream";
}

/*
 * Reads the path of a "text/uri-list" line: file:// (with no host or
 * localhost), %XX turned back into bytes, the line's end left out.
 * Returns 0, EINVAL for another line (a comment, another scheme), or
 * ENAMETOOLONG.
 */
static int
ml_uri_path(
	const char *line,
	size_t length,
	char *path,
	size_t size)
{
	size_t used;
	size_t index;
	int differs;
	int high;
	int low;

	/* The line without its end. */
	while (length > 0U &&
	       (line[length - 1U] == '\n' ||
		line[length - 1U] == '\r'))
		length--;

	/* file:// first. */
	if (length < 8U)
		return EINVAL;
	differs = strncmp(line, "file://", 7U);
	if (differs != 0)
		return EINVAL;

	/* A host that is no host, or this one. */
	index = 7U;
	if (length - index >= 9U) {
		differs = strncmp(line + index, "localhost", 9U);
		if (differs == 0)
			index += 9U;
	}

	/* The path starts with its slash. */
	if (index >= length || line[index] != '/')
		return EINVAL;

	/* The path's bytes, %XX turned back. */
	used = 0;
	while (index < length) {
		/* Room for one more and the NUL. */
		if (used + 1U >= size)
			return ENAMETOOLONG;

		/* An escape. */
		if (line[index] == '%' && index + 2U < length) {
			high = ml_hex_digit(line[index + 1U]);
			low = ml_hex_digit(line[index + 2U]);
			if (high >= 0 && low >= 0) {
				path[used++] = (char)(high * 16 + low);
				index += 3U;
				continue;
			}
		}

		/* A byte as it is. */
		path[used++] = line[index];
		index++;
	}

	/* Succeeded: the path. */
	path[used] = '\0';
	return 0;
}

/* Gives a hexadecimal digit's value, or -1. */
static int
ml_hex_digit(
	char character)
{
	/* A decimal digit. */
	if (character >= '0' && character <= '9')
		return character - '0';

	/* A letter, either way. */
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not one. */
	return -1;
}

/* Turns pixels from the window into logical units at the window's scale. */
static double
ml_units(
	unsigned scale,
	double pixels)
{
	/* At 100 % the pixels are the units. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return pixels;
	return pixels * (double)KL_SCALE_BASE / (double)scale;
}

/* Turns a logical length into pixels at the window's scale. */
static int
ml_pixel(
	int units,
	unsigned scale)
{
	/* At 100 % the units are the pixels. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return units;
	if (units >= 0)
		return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
	return -((-units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE);
}

/* Computes the logical size of the canvas. */
static void
ml_logical_size(
	struct ml_window *mailer)
{
	struct kl_rect pixels;
	struct kl_rect units;

	/* Convert pixel canvas size to logical units. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)mailer->width;
	pixels.height = (int)mailer->height;
	kl_canvas_logical(&mailer->canvas, &pixels, &units);
	mailer->logical_width = (uint32_t)units.width;
	mailer->logical_height = (uint32_t)units.height;
}

/* Turns logical damage rectangles into pixel rectangles. */
static void
ml_part_pixels(
	const struct ml_window *mailer,
	const struct kl_rect *logical,
	unsigned count,
	struct kl_rect *pixels)
{
	unsigned index;
	int left;
	int top;
	int right;
	int bottom;

	/* Each rectangle, rounded outward and clamped to the pixel canvas. */
	for (index = 0U; index < count; index++) {
		left = (logical[index].x * (int)mailer->scale) / (int)KL_SCALE_BASE;
		top = (logical[index].y * (int)mailer->scale) / (int)KL_SCALE_BASE;
		right = ((logical[index].x + logical[index].width) * (int)mailer->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		bottom = ((logical[index].y + logical[index].height) * (int)mailer->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int)mailer->width)
			right = (int)mailer->width;
		if (bottom > (int)mailer->height)
			bottom = (int)mailer->height;
		pixels[index].x = left;
		pixels[index].y = top;
		pixels[index].width = right > left ? right - left : 0;
		pixels[index].height = bottom > top ? bottom - top : 0;
	}
}

/* Logs one summary line when a pane drag has finished. */
static void
ml_panes_report(
	struct ml_window *mailer)
{
	struct pn_report report;
	int ready;

	/* Takes at most one pending drag summary. */
	ready = pn_take_report(&mailer->view.panes, &report);
	if (ready == 0)
		return;

	/* Writes the drag timing summary to the application log. */
	ml_log("PANE index=%u from=%d to=%d way=%s frames=%u longest_us=%llu whole_us=%llu",
	       report.index,
	       report.from,
	       report.to,
	       report.way,
	       report.frames,
	       (unsigned long long)report.longest_us,
	       (unsigned long long)report.whole_us);
}

/* Saves due pane width changes to the application's settings file, logging any failure. */
static void
ml_panes_save(
	struct ml_window *mailer,
	uint64_t now_us,
	int all)
{
	int error;

	/* Writes due widths; returns immediately when nothing is pending. */
	error = pn_keep_save(&mailer->view.panes, "mailer", now_us, all);
	if (error != 0)
		ml_log("PANES save-failed error=%d", error);
}

/*
 * Writes what failed with a server in the window's language, from what the
 * thread said: what could not be done, on which server, and why.  In
 * English these are the result's own words.
 */
void
ml_failed_words(
	const struct ml_result *result,
	char *words,
	size_t size)
{
	const char *pattern;
	char reason[ML_TEXT_MAX];
	char host[84];

	/* The sentence of what failed; the password ones need no server. */
	switch (result->what) {
	case ML_FAILED_LOST:
		pattern = kl_tr("Lost the connection to {1}: {2}.");
		break;
	case ML_FAILED_ADD:
		pattern = kl_tr("Cannot add {1}: {2}.");
		break;
	case ML_FAILED_SIGN_IN:
		pattern = kl_tr("Cannot sign in to {1}: {2}.");
		break;
	case ML_FAILED_MARK:
		pattern = kl_tr("Cannot mark the message read on {1}: {2}.");
		break;
	case ML_FAILED_MOVE:
		pattern = kl_tr("Cannot move the message on {1}: {2}.");
		break;
	case ML_FAILED_DELETE:
		pattern = kl_tr("Cannot delete the message on {1}: {2}.");
		break;
	case ML_FAILED_FOLDERS:
		pattern = kl_tr("Cannot read the folders on {1}: {2}.");
		break;
	case ML_FAILED_SEND:
		pattern = kl_tr("Cannot send through {1}: {2}.");
		break;
	case ML_FAILED_GET:
		pattern = kl_tr("Cannot get mail from {1}: {2}.");
		break;
	case ML_FAILED_GET_LARGE:
		pattern = kl_tr("Cannot get a large message from {1}: {2}.");
		break;
	case ML_FAILED_UNREAD:
		(void)snprintf(words, size, "%s", kl_tr("The saved passwords could not be read. Mail will try again."));
		return;
	case ML_FAILED_MISSING:
		(void)snprintf(words, size, "%s", kl_tr("The account has no saved password. Enter it in Edit Account."));
		return;
	case ML_FAILED_NOTHING:
	default:
		(void)snprintf(words, size, "%s", result->text);
		return;
	}

	/* The server and why, put into it. */
	ml_failed_reason(result->error, result->said, reason, sizeof(reason));
	(void)snprintf(host, sizeof(host), "%.80s", result->host);
	(void)kl_tr_format(words, size, pattern, host, reason, (const char *)NULL);
}

/*
 * Says why something failed, as the thread does in English: the server's or
 * the TLS library's words when there are any (ours of them translated), else
 * the failure's meaning.  TLS that is not offered or cannot be set up is
 * always the meaning: the words said of it are ours, in English.
 */
static void
ml_failed_reason(
	int error,
	const char *said,
	char *reason,
	size_t size)
{
	const char *meaning;
	const char *translated;
	const char *detail;
	const char *pattern;
	char cut[124];
	char number[16];
	int differs;
	int own;

	/* An untrusted certificate, with the TLS library's words. */
	if (error == ML_ERROR_UNTRUSTED) {
		(void)snprintf(cut, sizeof(cut), "%.120s", said);
		(void)kl_tr_format(reason, size, kl_tr("its certificate is not trusted ({1})"), cut, (const char *)NULL);
		return;
	}

	/* A connection whose TLS did not start (tls.c's word before the colon is ours), with the TLS library's words. */
	detail = NULL;
	differs = strncmp(said, "handshake: ", 11U);
	if (differs == 0)
		detail = said + 11;
	differs = strncmp(said, "setup: ", 7U);
	if (differs == 0)
		detail = said + 7;
	if (error == EPROTO && detail != NULL) {
		(void)snprintf(cut, sizeof(cut), "%.120s", detail);
		(void)kl_tr_format(reason, size, kl_tr("the TLS connection could not be made ({1})"), cut, (const char *)NULL);
		return;
	}

	/* A server that sent us off: what it did in our words, and its own as they are. */
	pattern = NULL;
	differs = strncmp(said, ML_SAID_TURNED_AWAY, sizeof(ML_SAID_TURNED_AWAY) - 1U);
	if (differs == 0) {
		pattern = kl_tr("the server turned the connection away ({1})");
		detail = said + sizeof(ML_SAID_TURNED_AWAY) - 1U;
	}
	differs = strncmp(said, ML_SAID_ENDED, sizeof(ML_SAID_ENDED) - 1U);
	if (differs == 0) {
		pattern = kl_tr("the server ended the session ({1})");
		detail = said + sizeof(ML_SAID_ENDED) - 1U;
	}
	if (pattern != NULL) {
		detail += strspn(detail, " ");
		(void)snprintf(cut, sizeof(cut), "%.120s", detail);
		(void)kl_tr_format(reason, size, pattern, cut, (const char *)NULL);
		return;
	}

	/* The words said, unless the failure's meaning says them: a server's stay as they are. */
	own = error == ML_ERROR_NO_TLS || error == EPROTONOSUPPORT;
	if (said[0] != '\0' && !own) {
		translated = kl_tr(said);
		differs = strcmp(translated, said);
		if (differs == 0)
			(void)snprintf(reason, size, "%.150s", said);
		else
			(void)snprintf(reason, size, "%s", translated);
		return;
	}

	/* The meaning of the failure. */
	switch (error) {
	case ML_ERROR_NO_TLS:
		meaning = kl_tr("the server does not offer TLS, so the password is not sent");
		break;
	case ENOENT:
		meaning = kl_tr("the server's name was not found");
		break;
	case ETIMEDOUT:
		meaning = kl_tr("the server did not answer in time");
		break;
	case ECONNREFUSED:
		meaning = kl_tr("the server refused the connection");
		break;
	case ENETUNREACH:
	case EHOSTUNREACH:
		meaning = kl_tr("the network cannot reach the server");
		break;
	case EPIPE:
	case ECONNRESET:
		meaning = kl_tr("the server closed the connection");
		break;
	case EPROTONOSUPPORT:
		meaning = kl_tr("TLS cannot be set up");
		break;
	case EACCES:
		meaning = kl_tr("the server refused the user name or the password");
		break;
	default:
		(void)snprintf(number, sizeof(number), "%d", error);
		(void)kl_tr_format(reason, size, kl_tr("it failed ({1})"), number, (const char *)NULL);
		return;
	}
	(void)snprintf(reason, size, "%s", meaning);
}
