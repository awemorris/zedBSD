/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail (WS169): Keiland's mail application.
 *
 * The accounts are kept on the disk (account.c, the passwords in
 * secret.c), their messages in memory while the program runs (store.c),
 * and a thread of their own talks to the servers (sync.c, with the
 * backend of mail.h): it gets the folders' latest messages, waits for new
 * ones with IDLE, sends, marks read and moves.
 *
 * The accounts signed in to Settings are kept by a resident of their own;
 * Mail shows them after its own, from what it reads of them
 * (account-read.h) made into the window's form (shown.c, store.c).
 *
 * The view (view.c) draws a frame with libkeiland's canvas and widgets and
 * knows nothing of the window or the servers -- what the user asks of the
 * servers it queues as requests the window takes (ml_view_take_request),
 * so that the host tests draw it into pictures; the window (main.c) feeds
 * it the input and the thread's results.
 */

#ifndef MAILER_MAILER_H
#define MAILER_MAILER_H

#include "mail.h"
#include "sync.h"

#include <keiland/keiland.h>
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/panes/panes.h"

#include <stddef.h>
#include <stdint.h>

struct mr_body;
struct mr_send;
struct mr_view;

/* The longest path of a file, with its NUL. */
#define ML_PATH_MAX		1024U

/*
 * One message as the view shows it: its account and folder (ML_FOLDERS
 * for one moved away and no longer shown), what it is (ML_*), its UID in
 * the folder (0 for one not on a server), its date, the sender's name,
 * address and color, to whom and in copy, its subject, its date as words
 * (short for the list, long for the reader), its words, the file it
 * carries ("name" and "type, size"; NULL for none), a sign-in code (NULL
 * for none), and its Message-ID (for a reply).
 *
 * A message of an account the resident keeps has also a key (NULL for one
 * of an account by hand), the line of words the list shows (NULL: the
 * words), what waits for it (MR_*), whether its words are there
 * (MB_BODY_*; MB_BODY_THERE for one by hand) and why they could not be
 * got (NULL for none).
 *
 * The strings are the store's (store.c), allocated for each message.
 */
struct ml_message {
	int account;
	enum ml_folder folder;
	unsigned flags;
	uint32_t uid;
	time_t date;
	char *from_name;
	char *from_address;
	kl_color color;
	char *to;
	char *cc;
	char *subject;
	char *date_short;
	char *date_long;
	char *body;
	char *file_name;
	char *file_detail;
	size_t file_size;	/* of the file, that its line is written again in another language */
	char *code;
	char *message_id;
	char *key;
	char *preview;
	unsigned marks;
	unsigned body_state;
	char *body_reason;
};

/* What the user may do with an account of the resident (bits). */
#define ML_ALLOW_CHANGE		1U	/* mark read, move, delete (the service can move: MB_CAN_MOVE) */
#define ML_ALLOW_SEND		2U

/* The most accounts of the resident shown. */
#define ML_ONLINE_MAX		64U

/* One folder of an account the resident keeps. */
struct ml_place {
	char stream[17];
	char *name;
	unsigned role;		/* enum mb_role */
	unsigned depth;		/* how many folders it is in */
	long unread;		/* -1: not told */
};

/*
 * An account of the resident, with the messages of the folder shown.  The
 * places of a part come first, then the others, each after the one it is
 * in.  Every string is owned (ml_shown_free).
 */
struct ml_shown {
	char id[33];
	char *name;		/* "Entra ID", "Microsoft Account", ... (English; translated as drawn) */
	char *address;
	unsigned allowed;	/* ML_ALLOW_* */
	unsigned can;		/* MB_CAN_* */
	struct ml_place *places;
	size_t place_count;
	char stream[17];	/* whose messages these are */
	struct ml_message *messages;
	size_t message_count;
	size_t refused;		/* changes the service refused */
	size_t unsent;		/* messages that are not sent unless the user says so */
	struct mr_send *sends;	/* to be sent, in the Outbox's order */
	size_t send_count;
};

/* The part a place plays when it is the Outbox, after those of enum mb_role. */
#define ML_ROLE_OUTBOX		7U

/* The code of the event the thread posts when results wait (kl_app_post). */
#define ML_POST_RESULTS		1U

/* The code of the event the feed of the resident's accounts posts when news waits (kl_app_post). */
#define ML_POST_FEED		2U

/* The code of the event posted when the online accounts have an answer (kl_app_post). */
#define ML_POST_OFFERS		3U

/* The actions of the menu, the keys and the buttons. */
#define ML_ACTION_NEW		1U
#define ML_ACTION_SEND		2U
#define ML_ACTION_REPLY		3U
#define ML_ACTION_REPLY_ALL	4U
#define ML_ACTION_FORWARD	5U
#define ML_ACTION_GET		6U
#define ML_ACTION_ARCHIVE	7U
#define ML_ACTION_DELETE	8U
#define ML_ACTION_CANCEL	9U
#define ML_ACTION_QUIT		10U
#define ML_ACTION_ADD_ACCOUNT	11U
#define ML_ACTION_SIGN_IN	12U
#define ML_ACTION_SEEN		13U
#define ML_ACTION_CODES		14U
#define ML_ACTION_EDIT_ACCOUNT	15U	/* the form with the account shown (ws177-p015) */
#define ML_ACTION_ASK_REMOVE	16U	/* the form's Remove Account: asks first */
#define ML_ACTION_REMOVE_ACCOUNT	17U	/* the account edited removed (the request's message is its index) */
#define ML_ACTION_TRUST		18U	/* the answer about a certificate (the request's message: 1 trusted, 0 not) */
#define ML_ACTION_PLACE		19U	/* another folder of an account of the resident is shown */
#define ML_ACTION_BODY		20U	/* the body of the message is wanted */
#define ML_ACTION_ONLINE_STATUS	21U	/* the status line of an account of the resident was pressed */
#define ML_ACTION_REMOVE_MESSAGE	22U	/* a message of the trash of the resident deleted for good, confirmed */
#define ML_ACTION_DROP_REFUSED	23U	/* the refused changes of the account shown discarded, confirmed */
#define ML_ACTION_DRAFT		24U	/* a draft of the resident's account, clicked, is to be written again */
#define ML_ACTION_ASK_DELETE_DRAFT	25U	/* Delete Draft: asks first */
#define ML_ACTION_DELETE_DRAFT	26U	/* the draft being written taken away, confirmed */
#define ML_ACTION_ADD_SERVICE	27U	/* the request's message is the service (KL_ONLINE_SERVICE_*) to add in Settings */
#define ML_ACTION_SEND_CHECK	28U	/* of the Outbox's message of the request's key (its uuid): looked for, not sent */
#define ML_ACTION_SEND_AGAIN	29U	/* sent again: whether it arrived is looked for first */
#define ML_ACTION_SEND_TWICE	30U	/* sent again though it may arrive twice, the user having said yes to that */
#define ML_ACTION_SEND_DISCARD	31U	/* discarded, the user having said so */
#define ML_ACTION_SEND_DETAILS	32U	/* the service's words about it are shown */
#define ML_ACTION_SEND_COPY	33U	/* the words shown are copied */
#define ML_ACTION_SEND_TO_DRAFT	34U	/* moved into Drafts, to be written further */

/* The services whose mail the resident keeps, bits (1 << KL_ONLINE_SERVICE_*): the page of a new account offers these. */
#define ML_ONLINE_SERVICES	((1U << KL_ONLINE_SERVICE_MICROSOFT_WORK) | (1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL) | (1U << KL_ONLINE_SERVICE_GOOGLE))

/* The questions the view asks over the window (ws177-p015). */
#define ML_QUESTION_NONE	0U
#define ML_QUESTION_TRUST	1U	/* whether to trust a server's certificate that does not verify */
#define ML_QUESTION_REMOVE	2U	/* whether to remove the account edited */
#define ML_QUESTION_REMOVE_MESSAGE	3U	/* whether to delete a message of the resident for good */
#define ML_QUESTION_REFUSED	4U	/* that changes of an account could not be made */
#define ML_QUESTION_DELETE_DRAFT	5U	/* whether to delete the draft being written */
#define ML_QUESTION_TWICE	6U	/* whether to send a message again that may arrive twice */
#define ML_QUESTION_DISCARD	7U	/* whether to discard a message of the Outbox */
#define ML_QUESTION_DETAILS	8U	/* the service's words about a message of the Outbox */

/* The most messages of the Outbox remembered as seen. */
#define ML_SEEN_MAX		100U

/* The messages of the Outbox shown to the user, the oldest first. */
struct ml_seen {
	char uuids[ML_SEEN_MAX][37];
	size_t count;
};

/* Over a draft that may have been sent already. */
#define ML_UNSURE_TEXT		"It is not known whether this was sent. If it is sent again, it may arrive twice."

/* The longest message body quoted in a reply, with its NUL. */
#define ML_BODY_MAX		8192U

/* The most requests the view queues for the window between two frames. */
#define ML_REQUESTS_MAX		8U

/*
 * Something the view asks of the servers (ML_ACTION_SEND, _GET, _ARCHIVE,
 * _DELETE, _SIGN_IN, _SEEN, _CODES, _REMOVE_ACCOUNT, _TRUST, _PLACE,
 * _BODY, _REMOVE_MESSAGE, _DROP_REFUSED, _ADD_SERVICE), for the window to
 * carry out: the action and the message it is about (-1 for none; an
 * account's index or an answer for _REMOVE_ACCOUNT and _TRUST, the service
 * for _ADD_SERVICE).
 *
 * One about an account of the resident also names it (online, empty by
 * hand), the folder shown when it was asked, and the message by its key
 * (empty for none): its index may name another message by the time it is
 * carried out.
 */
struct ml_request {
	unsigned action;
	long message;
	char online[33];
	char stream[17];
	char key[481];		/* MB_KEY_ROOM */
};

/* One file of a draft to be kept. */
struct ml_kept_file {
	unsigned number;		/* of the draft's file */
	unsigned char *bytes;		/* owned; NULL: given before */
	size_t length;
};

/*
 * What is being written, to be kept: the draft of the account id and the
 * bytes of its files not yet given, or the draft to be taken away (remove).
 * last: the window let go of it, so every file has its bytes.  stored: the
 * draft was on the disk when this was made.  serial counts what one writing
 * gave; tried: given once more after it could not be kept.
 */
struct ml_kept {
	char id[33];
	struct mb_draft draft;
	struct ml_kept_file *files;	/* one for each of draft.files */
	int remove;
	int last;
	int stored;
	int tried;
	unsigned long serial;
	struct ml_kept *next;
};

/*
 * A draft of a message this Mail wrote (restore.c): 0 with its files' bytes in
 * *files (the caller's; NULL for none), EINVAL for a message of another form,
 * EMSGSIZE for one too large, or an errno value.
 */
int ml_draft_from_raw(const char *raw, size_t length, struct mb_draft *draft, struct ml_kept_file **files);

/*
 * What the page of a new account knows of the system's online accounts
 * (offers.c): whether an answer came, the services the system can add, and
 * for each service the address of an account signed in whose mail is off
 * ("" for none).  Until the first answer known is 0.
 */
struct ml_offers {
	int known;
	unsigned services;			/* bits (1 << KL_ONLINE_SERVICE_*) */
	char off[KL_ONLINE_SERVICE_APPLE + 1U][ML_TEXT_MAX];
};

/* The connection to the online accounts the page's rows come from (offers.c). */
struct ml_offers_link;

/*
 * The view's state.
 *
 * What is shown: the account and folder, or the account of the resident
 * and the stream of its folder (online; empty for the accounts by hand),
 * which of the accounts' "Other Folders" are open (a bit each), the
 * message (-1 for none),
 * whether a narrow window shows the message instead of the list, whether
 * the last frame was narrow, the scrolls of the list and of the message,
 * and (ws177-p015) the scroll of the accounts' folders with their height
 * as the last frame measured it, and the messages the list shows, in its
 * order (allocated and grown as the folder grows, so that a list has no
 * limit).
 *
 * The search, and the message being written: whether it is open, its
 * fields and its body (libkeiland's text area, ws090-p022), and the ID of
 * the message it answers (empty for a new one).
 *
 * One written for an account of the resident is kept as a draft (writing.c):
 * writing.id names the account ("" for one by hand), writing.draft the
 * draft's name and files (its texts are the fields'), given the files whose
 * bytes were handed on (bit i: attachments[i]), mark what it looked like when
 * last handed on, changed_us the first change since (0: none), serial how
 * often it was handed on and done the last known to be on the disk, stored
 * whether it is on the disk, gone whether its account is.  kept holds what
 * waits to be taken (ml_view_take_kept), the oldest first.
 *
 * An account being added or edited: whether its form shows, the account
 * edited (-1 for a new one), its fields, and whether the browser may fill
 * in sign-in codes from Mail (the desktop's setting, as the window last
 * read it).  While a new one is added, choosing shows the page of the
 * services instead of the form; choice is the row the keyboard is on (-1:
 * none), unfocus asks the next frame to take the focus from the widgets,
 * and asked says that Settings was opened from the page.
 *
 * The question asked over the window (ML_QUESTION_*), its title and its
 * words, and for one about an account of the resident the account, the
 * folder and the message (by its key) it was asked about.
 *
 * The requests queued for the window, the status under Get Mail (when
 * mail was last got, or what failed), the notice shown at the bottom until
 * a time (empty for none), whether the window stands on glass, and
 * whether the program is to end.
 */
struct ml_view {
	int account;
	enum ml_folder folder;
	char online[33];
	char stream[17];
	uint64_t unfolded;
	long selected;
	int opened;
	int narrow;
	struct kl_scroll list_scroll;
	struct kl_scroll reader_scroll;
	struct kl_scroll sidebar_scroll;
	int sidebar_height;
	struct pn_panes panes;
	long reader_message;
	int reader_width;
	int reader_height;
	size_t *shown;
	size_t shown_capacity;

	struct kl_field search;
	int composing;
	struct kl_field to;
	struct kl_field cc;
	struct kl_field subject;
	struct kl_text_area body;
	char reply_id[ML_TEXT_MAX];

	struct {
		char id[33];
		struct mb_draft draft;
		unsigned given;
		uint64_t mark;
		uint64_t changed_us;
		unsigned long serial;
		unsigned long done;
		int stored;
		int gone;
		char send_uuid[37];	/* of the change that sends it; kept while the writing is open */
		int sending;		/* the feed's thread has it: nothing of it is kept meanwhile */
		int send_unsure;	/* a version put may wait to be sent: Send looks for send_uuid first */
		uint64_t send_mark;	/* the writing as it was in that version */
		char send_draft[37];	/* the draft that version names: an edited writing takes another name */
	} writing;
	struct ml_kept *kept;

	/*
	 * The files attached to the message being written (ws189-p004): each
	 * with its bytes (the view's, freed when they go), how many, their
	 * bytes in all; whether Attach... was chosen (the window opens the
	 * file chooser); whether a drag of files or a picture is over the
	 * message being written; and where the attachments' row was drawn.
	 */
	struct ml_attachment attachments[ML_ATTACH_MAX];
	size_t attachment_count;
	size_t attachment_bytes;
	int attach_asked;
	int drop_over;
	struct kl_rect attach_row;

	int adding;
	int looking;		/* the resident's accounts are not yet known: no form for there being none */
	int editing;
	int choosing;		/* while adding: the services are shown, not the form */
	int choice;		/* the row the keyboard is on; -1: none */
	int unfocus;		/* the keyboard moved the choice: the widgets let go of the focus */
	int asked;		/* Settings was opened from the page: its last line says so */
	struct ml_offers offers;	/* what the page knows of the system's online accounts */
	unsigned offered_rows;	/* the rows the page last offered, a bit each; a change drops the choice */
	struct kl_field setup_name;
	struct kl_field setup_address;
	struct kl_field setup_password;
	struct kl_field setup_imap;
	struct kl_field setup_smtp;
	int codes_allowed;

	unsigned question;
	char question_title[512];
	char question_body[1536];
	char question_online[33];
	char question_stream[17];
	char question_key[481];	/* MB_KEY_ROOM */

	/*
	 * The Outbox: the message whose Check Sent Mail is awaited, what the
	 * last one found (under its reason), whether the resident is away,
	 * whether the question asked cannot be answered with Enter, and the
	 * words of the details shown.
	 */
	char checking[37];
	char checked_uuid[37];
	char checked[512];
	int resident_away;
	int question_deliberate;
	char details[1536];

	struct ml_request requests[ML_REQUESTS_MAX];
	size_t request_count;
	char status[512];
	char notice[512];
	uint64_t notice_until;
	int glass;

	/* Whether an action was carried out since the last frame began, so that another is drawn. */
	int acted;

	int quit;
};

/* The messages and accounts of the run (store.c). */
const struct ml_account_config *ml_accounts(size_t *count);
const struct ml_message *ml_messages(size_t *count);
const char *ml_folder_name(enum ml_folder folder);
int ml_store_add_account(const struct ml_account_config *config);
int ml_store_set_account(int index, const struct ml_account_config *config);
int ml_store_remove_account(int index);
void ml_store_drop_messages(int account);
int ml_store_redate(time_t now);
int ml_store_insert(const struct ml_message *message);
int ml_store_add_parsed(int account, enum ml_folder folder, uint32_t uid, unsigned flags, const struct ml_parsed *parsed, time_t now);
long ml_store_find(int account, enum ml_folder folder, uint32_t uid);
uint32_t ml_store_last_uid(int account, enum ml_folder folder);
struct ml_message *ml_store_at(long index);
void ml_store_release(void);
size_t ml_store_unread(int account, enum ml_folder folder);	/* of an account by hand, whatever is shown */
void ml_message_dates(time_t date, time_t now, char *short_text, size_t short_size, char *long_text, size_t long_size);
void ml_store_words(time_t now);	/* every date and file line again, after the language changed */

/* What failed with a server, in the window's language (main.c). */
void ml_failed_words(const struct ml_result *result, char *words, size_t size);
kl_color ml_message_color(const char *address);
void ml_message_free(struct ml_message *message);		/* its strings */

/* What the window shows of the resident's accounts (shown.c, store.c). */
int ml_shown_make(const struct mr_view *view, time_t now, struct ml_shown **shown);	/* on any thread; nothing of view is kept */
void ml_shown_free(struct ml_shown *shown);
void ml_send_reason(const struct mr_send *send, const char **reason, const char **next);
const struct mr_send *ml_send_find(const struct ml_shown *shown, const char *uuid);	/* NULL: not there */
void ml_seen_read(struct ml_seen *seen, const char *directory);
int ml_seen_note(struct ml_seen *seen, const struct ml_shown *shown);			/* 1: one was not seen before */
int ml_seen_new(const struct ml_seen *seen, const struct ml_shown *shown);		/* 1: one that waits for the user was never seen */
int ml_seen_write(const struct ml_seen *seen, const char *directory);	/* why it was not sent, and what can be done */
size_t ml_online_count(void);
const struct ml_shown *ml_online(size_t index);
int ml_online_put(struct ml_shown *shown);				/* takes it; in place of the one of the same id, else at the end */
void ml_online_keep(const char (*ids)[33], size_t count);		/* the others go; the rest in this order */
void ml_online_choose(const char *id, const char *stream);		/* ml_messages gives that folder's; id "": the accounts by hand */
long ml_online_find(const char *key);					/* the index of a message among those given; -1 */
int ml_online_body(const char *key, const struct mr_body *body);	/* ENOENT: it is not among them */
int ml_online_hide(const char *key);					/* out of the side chosen; ENOENT */
void ml_online_unread(const char *stream, long step);			/* a folder of the account chosen; never below 0 */

/* The accounts on the disk (account.c, secret.c). */
int ml_config_folder(char *folder, size_t size);
int ml_accounts_load(const char *folder, struct ml_account_config *accounts, size_t capacity, size_t *count);
int ml_accounts_passwords(const char *folder, struct ml_account_config *accounts, size_t count);
int ml_accounts_save(const char *folder, const struct ml_account_config *accounts, size_t count);
int ml_accounts_save_settings(const char *folder, const struct ml_account_config *accounts, size_t count);
int ml_accounts_save_passwords(const char *folder, const struct ml_account_config *accounts, size_t count);
int ml_secret_load(const char *folder, const char *address, char *password, size_t size);
int ml_secret_save(const char *folder, const char *address, const char *password);
void ml_secret_tidy(const char *folder);

/* The view (view.c). */
int ml_view_init(struct ml_view *view);
void ml_view_release(struct ml_view *view);
void ml_view_action(struct ml_view *view, unsigned action, uint64_t now_us);
void ml_view_key(struct ml_view *view, uint32_t key, unsigned modifiers, uint64_t now_us);
void ml_view_draw(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
size_t ml_view_panels(struct ml_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);
int ml_view_wait(const struct ml_view *view, uint64_t now_us);
int ml_view_take_request(struct ml_view *view, struct ml_request *request);
void ml_view_notice(struct ml_view *view, const char *message, uint64_t now_us);
void ml_view_ask(struct ml_view *view, unsigned question, const char *title, const char *body);
void ml_view_question(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
int ml_view_attach(struct ml_view *view, const char *name, const char *type, const unsigned char *data, size_t length);
void ml_view_attach_remove(struct ml_view *view, size_t index);
void ml_view_attach_clear(struct ml_view *view);
void ml_view_place(struct ml_view *view, const char *id, const char *stream);	/* shows a folder of the resident */
void ml_view_ask_service(struct ml_view *view, unsigned service);		/* queues ML_ACTION_ADD_SERVICE */
int ml_view_services_shown(const struct ml_view *view);			/* 1: the page of a new account shows */

/* The page of a new account (services.c); cancel: there is an account to go back to. */
void ml_services_draw(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int cancel, uint64_t now_us);
int ml_services_key(struct ml_view *view, uint32_t key, int cancel, uint64_t now_us);	/* 1: taken */
int ml_services_has(const struct ml_view *view, unsigned service);		/* 1: the page has a row for it */

/*
 * The system's online accounts, as far as the page of a new account needs
 * them (offers.c).  open: connects and asks for the list; ML_POST_OFFERS is
 * posted when an answer waits (ENOTSUP: this system has no online accounts).
 * take: 1 when offers changed.  close: before kl_app_close.
 */
int ml_offers_open(struct kl_app *app, struct ml_offers_link **link);
int ml_offers_take(struct ml_offers_link *link, struct ml_offers *offers);
void ml_offers_close(struct ml_offers_link *link);

/* The message being written, kept as a draft (writing.c). */
void ml_view_writing_start(struct ml_view *view, const char *key);		/* key: the message answered, or NULL */
int ml_view_writing_leave(struct ml_view *view);				/* ends the writing; 1: a draft of it stands */
int ml_view_writing_due(struct ml_view *view, uint64_t now_us, int now);	/* 2 s after the first change, or now (the whole of it); 1: one made */
int ml_view_writing_wait(const struct ml_view *view, uint64_t now_us);		/* ms until it is due; -1 */
void ml_view_writing_delete(struct ml_view *view);
void ml_view_write_draft(struct ml_view *view, const char *id, struct mb_draft *draft, struct ml_attachment *files);	/* takes both; files: one for each of draft->files */
int ml_view_writing_restore(struct ml_view *view, struct ml_kept *kept, uint64_t now_us);	/* 1: taken back */
void ml_view_writing_failed(struct ml_view *view, uint64_t now_us);
struct ml_kept *ml_view_take_kept(struct ml_view *view);			/* NULL: nothing to keep */
void ml_view_return_kept(struct ml_view *view, struct ml_kept *kept);
void ml_kept_free(struct ml_kept *kept);

/* The message being written to be sent (writing.c); struct ml_letter is feed.h's. */
struct ml_letter;
int ml_view_letter(struct ml_view *view, const char *address, time_t now, struct ml_letter **letter, char *notice, size_t room);	/* EINVAL with a notice; the view keeps what is written */
void ml_letter_free(struct ml_letter *letter);
void ml_view_writing_sent(struct ml_view *view);									/* closes it without keeping */
void ml_view_writing_unsent(struct ml_view *view, uint64_t now_us, unsigned long serial, int stored, int local);
struct ml_feed_news;
void ml_view_writing_send_state(struct ml_view *view, const struct ml_feed_news *news, uint64_t now_us);	/* after a send that failed */

/* The log for the tests (main.c, and the host tests' own). */
void ml_log(const char *format, ...);

#endif
