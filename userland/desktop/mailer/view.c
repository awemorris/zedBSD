/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail's view (WS169 p000, p004; mailer.h): three panes side by side -- the
 * accounts and their folders with New Message and Get Mail, the folder's
 * messages under a search field (the sender, the subject, a line of the
 * words, unread ones marked), and the message chosen with Reply, Reply
 * All, Forward, Archive and Delete over it (its sender, its date, its
 * words, the file it carries, and a sign-in code it holds standing out);
 * or, in the third pane, a new message being written (To, Cc, Subject and
 * the words).  A window narrower than ML_VIEW_NARROW leaves out the
 * folders and shows the list or the message, with a back button.  On
 * the compositor's glass the panes are cards with the desktop between.
 *
 * Sending, getting mail, archiving, deleting and opening an unread
 * message are queued as requests for the window (ml_view_take_request),
 * which carries them out with the servers.  Without an account, or after
 * Add Account, the list and the message give way to the page of a new
 * account (services.c): the services to choose from, and for IMAP the form
 * with the user's name, the address, the password and the two servers,
 * Sign In, and whether the browser may fill in sign-in codes.
 *
 * The accounts the resident keeps follow those by hand in the first pane,
 * each with the folders that play a part and the others folded under
 * "Other Folders"; which side is shown is the view's (online), and the
 * store gives that side's messages.  Their tools show only for what they
 * allow, and a body not there yet shows its preview.
 *
 * ws177-p015: Edit Account shows the same form with the account shown,
 * Save and Remove Account (asked first); a question (a certificate to
 * trust, an account to remove) is asked over the window with libkeiland's
 * dialog, drawn by ml_view_question on an input of its own; the accounts'
 * folders scroll when they do not fit; and the list shows every message
 * of the folder.
 */

#include "mailer.h"
#include "account-read.h"
#include "userland/desktop/libonline/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The width under which the folders are left out and the list or the message is shown alone. */
#define ML_VIEW_NARROW		900

/*
 * The panes: the folders' and the list's default widths and the reader's
 * minimum width.  The cards reach the window's edges, so that they line up
 * with the floating titlebar.
 */
#define ML_VIEW_SIDEBAR		220
#define ML_VIEW_LIST		340
#define ML_VIEW_MAIN_LEAST	440

/* The list: its header's height and a row's; the message's bar and the margin of its words. */
#define ML_VIEW_LIST_HEADER	104
#define ML_VIEW_ROW		78
#define ML_VIEW_BAR		56
#define ML_VIEW_PAD		24

/* The text sizes. */
#define ML_VIEW_TEXT_TITLE	20U
#define ML_VIEW_TEXT_NAME	14U
#define ML_VIEW_TEXT_BODY	14U
#define ML_VIEW_TEXT_SMALL	12U

/* The most lines a message's words are drawn in, and how long a notice shows. */
#define ML_VIEW_LINES_MAX	400
#define ML_VIEW_NOTICE_US	4000000U

/* The size a chip writes a notice in, for cutting it to the window. */
#define ML_VIEW_TEXT_NOTICE	13U

/* The widgets' ids. */
#define ML_ID_NEW		1U
#define ML_ID_FOLDER		2U
#define ML_ID_GET		3U
#define ML_ID_SEARCH		4U
#define ML_ID_LIST		5U
#define ML_ID_ROW		6U
#define ML_ID_TOOL		7U
#define ML_ID_READER		8U
#define ML_ID_BACK		9U
#define ML_ID_TO		10U
#define ML_ID_CC		11U
#define ML_ID_SUBJECT		12U
#define ML_ID_BODY		13U
#define ML_ID_SEND		14U
#define ML_ID_CANCEL		15U
#define ML_ID_ADD		16U
#define ML_ID_SETUP		17U
#define ML_ID_SIGN_IN		22U
#define ML_ID_CODES		23U
#define ML_ID_SETUP_CANCEL	24U
#define ML_ID_SIDEBAR		25U
#define ML_ID_DIALOG		26U
#define ML_ID_REMOVE		27U
#define ML_ID_ATTACH		28U
#define ML_ID_PLACE		29U
#define ML_ID_RETRY		30U
#define ML_ID_STATUS		31U
#define ML_ID_DELETE_DRAFT	32U
#define ML_ID_SEND_CHECK	33U
#define ML_ID_SEND_AGAIN	34U
#define ML_ID_SEND_DISCARD	35U
#define ML_ID_SEND_DETAILS	36U
#define ML_ID_DETAILS_COPY	37U
#define ML_ID_DETAILS_CLOSE	38U
#define ML_ID_SEND_TO_DRAFT	39U
#define ML_ID_ATTACH_REMOVE	100U
#define ML_ID_PANE		200U

/* The resident's folders: the rows one account's ids leave room for, and how far each step into a folder is. */
#define ML_VIEW_PLACE_ROWS	4096U
#define ML_VIEW_INDENT		12

/* The words when an account of the resident cannot be written to yet. */
#define ML_VIEW_READ_ONLY_TEXT	"This account can only be read for now."

/* Where the accounts' folders start below the sidebar's top, and how far above its bottom they end (Add Account, Get Mail). */
#define ML_VIEW_FOLDERS_TOP	104
#define ML_VIEW_FOLDERS_BOTTOM	112

/* The status line under Get Mail, and how far what is above it moves up for a second line. */
#define ML_VIEW_TEXT_STATUS	11U
#define ML_VIEW_STATUS_LINE	14

/* The colors: the folders' ground on an opaque window, white, and a code's tint. */
#define ML_COLOR_SIDEBAR	kl_theme_follow(KL_RGB(0xf4f6f9), KL_RGB(0x1f232a))
#define ML_COLOR_WHITE		KL_RGB(0xffffff)
#define ML_COLOR_SURFACE	(kl_theme_default()->panel)
#define ML_COLOR_CODE		KL_RGBA(kl_theme_default()->accent, 26)

/* Where the panes of a frame are (a pane left out is zero wide). */
struct view_layout {
	struct kl_rect sidebar;
	struct kl_rect list;
	struct kl_rect reader;
	/* The form of a new account, which takes the list's and the message's place (width 0 when it does not show). */
	struct kl_rect form;
};

/* One button of a message of the Outbox; action 0: words standing where a button was. */
struct view_send_button {
	const char *label;
	uint32_t id;
	unsigned action;
	unsigned flags;
};

/* The most of them a message has. */
#define VIEW_SEND_BUTTONS	5U

/* The folders' icons. */
static const enum kl_icon view_folder_icons[ML_FOLDERS] = { KL_ICON_DOWNLOADS, KL_ICON_SHARE, KL_ICON_DOCUMENTS, KL_ICON_FOLDER_LINE, KL_ICON_TRASH };

/* The gap between cards and the card corner radius for the opaque (0) and glass (1) looks. */
static const struct pn_look view_looks[2] = {
	{ 0, 16.0f },
	{ 10, 16.0f }
};

/* The resizable side panes in shrink order: folders first, then the message list. */
static const struct pn_spec view_pane_specs[2] = {
	{ "mailer.pane.folders", PN_LEFT, 180, 360 },
	{ "mailer.pane.messages", PN_LEFT, 260, 600 }
};

/*
 * The messages the list is being sorted among, for view_order (qsort's
 * comparison has no data of its own); set by view_shown just before it
 * sorts and only read while it does.
 */
static const struct ml_message *view_sort_messages;

/* The message's tools: their words and actions. */
static const char *const view_tools[] = { "Reply", "Reply All", "Forward" };
static const unsigned view_tool_actions[] = { ML_ACTION_REPLY, ML_ACTION_REPLY_ALL, ML_ACTION_FORWARD };

static const struct pn_look *view_look(const struct ml_view *view);
static void view_layout(const struct ml_view *view, int width, int height, struct view_layout *layout);
static void view_layout_panes(const struct ml_view *view, int width, int height, struct view_layout *layout);
static void view_sidebar(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static size_t view_status_wrap(const struct kl_style *style, const char *status, int width);
static const char *view_folder_words(unsigned role, const char *name);
static const char *view_subject(const struct ml_message *message);
static const char *view_receivers(const struct ml_message *message, char *text, size_t size);
static int view_button_width(const struct kl_style *style, const char *english, int least);
static void view_list(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_row(struct ml_view *view, const struct kl_style *style, size_t index, const struct kl_rect *row, int chosen);
static void view_reader(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_attachments(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *row);
static void view_compose(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_words(const struct kl_style *style, const char *text, int x, int y, int width, unsigned pixels, kl_color color, int draw);
static void view_avatar(const struct kl_style *style, const char *name, kl_color color, int cx, int cy, int radius);
static void view_clip(struct kl_canvas *canvas, float x, float y, float size, kl_color color);
static void view_edge(const struct ml_view *view, const struct kl_style *style, int x, int y, int width);
static size_t view_shown(struct ml_view *view);
static int view_order(const void *a, const void *b);
static void view_edit(struct ml_view *view);
static void view_server_text(const struct ml_server *server, char *text, size_t size);
static void view_setup_clear(struct ml_view *view);
static int view_is_unread(const struct ml_view *view, size_t index);
static int view_contains(const char *text, const char *part);
static int view_lower(int c);
static void view_open(struct ml_view *view, long index);
static void view_reply(struct ml_view *view, unsigned action);
static void view_setup(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_request(struct ml_view *view, unsigned action, long message);
static void view_answered(struct ml_view *view, unsigned action);
static void view_take_away(struct ml_view *view, unsigned action, uint64_t now_us);
static int view_offers(const struct ml_view *view, unsigned action);
static int view_has_role(const struct ml_shown *account, unsigned role);
static const char *view_action_name(unsigned action);
static int view_newer(const struct ml_message *messages, size_t a, size_t b);
static int view_no_account(const struct ml_view *view);
static const char *view_setup_hint(const struct ml_view *view);
static const struct ml_shown *view_account(const struct ml_view *view);
static const struct ml_place *view_place_of(const struct ml_shown *account, const char *stream);
static const char *view_inbox(const struct ml_shown *account);
static void view_follow(struct ml_view *view);
static void view_first_online(struct ml_view *view);
static void view_place(struct ml_view *view, const char *id, const char *stream);
static int view_leave(struct ml_view *view);
static void view_to_hand(struct ml_view *view);
static int view_allowed(const struct ml_view *view, unsigned right);
static int view_action_allowed(const struct ml_view *view, unsigned action);
static int view_waiting(const struct ml_view *view);
static int view_outgoing(const struct ml_view *view);
static int view_body_there(const struct ml_message *message);
static int view_matches(const struct ml_message *message, const char *part);
static void view_open_online(struct ml_view *view, struct ml_message *message, long index);
static int view_online_places(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, const struct kl_rect *viewport, size_t index, int y, uint64_t now_us);
static int view_place_row(struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, const struct kl_rect *viewport, uint32_t id_index, int y, unsigned depth, enum kl_icon icon, const char *label, long unread, int current);
static const struct mr_send *view_send_of(const struct ml_view *view, const struct ml_message *message);
static const struct mr_send *view_question_send(const struct ml_view *view);
static int view_selected_send(const struct ml_view *view);
static int view_send_top(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct mr_send *send, const struct ml_message *message, const struct kl_rect *body, int x, int y, int width, int draw);
static size_t view_send_buttons(const struct ml_view *view, const struct mr_send *send, struct view_send_button *buttons);
static void view_send_press(struct ml_view *view, const struct mr_send *send, unsigned action);
static void view_send_request(struct ml_view *view, unsigned action, const char *uuid);
static void view_details(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static void view_pending_body(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct ml_message *message, const struct kl_rect *body, int x, int y, int width);

/*
 * Makes the view's state: the first account's inbox, its first message
 * shown.
 */
int
ml_view_init(
	struct ml_view *view)
{
	int error;

	/* Nothing yet; the password's characters show as dots. */
	memset(view, 0, sizeof(view[0]));
	view->selected = -1;
	view->editing = -1;
	view->reader_message = -1;
	view->setup_password.secret = 1;
	view->setup_address.plain = 1;
	view->setup_imap.plain = 1;
	view->setup_smtp.plain = 1;

	/* The store gives the accounts by hand until a folder of the resident is shown. */
	ml_online_choose("", "");

	/* Initializes the resizable folders and message-list panes. */
	error = pn_init(&view->panes, view_pane_specs, 2U, ML_VIEW_MAIN_LEAST, ML_ID_PANE);
	if (error != 0)
		return error;

	/* The list's scroll, down only. */
	error = kl_scroll_init(&view->list_scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The message's scroll, down only. */
	error = kl_scroll_init(&view->reader_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->list_scroll);
		return error;
	}

	/* The accounts' folders' scroll, down only. */
	error = kl_scroll_init(&view->sidebar_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->reader_scroll);
		kl_scroll_release(&view->list_scroll);
		return error;
	}

	/* Succeeded: the inbox's first message shown (a narrow window shows the list first). */
	view_open(view, 0);
	return 0;
}

/*
 * Frees what the view's state holds.
 */
void
ml_view_release(
	struct ml_view *view)
{
	struct ml_kept *kept;

	/* The scrolls. */
	kl_scroll_release(&view->sidebar_scroll);
	kl_scroll_release(&view->reader_scroll);
	kl_scroll_release(&view->list_scroll);

	/* The list's messages. */
	free(view->shown);
	view->shown = NULL;
	view->shown_capacity = 0;

	/* The files attached. */
	ml_view_attach_clear(view);

	/* What is being written and what waits to be kept (the window kept it before). */
	mb_draft_clear(&view->writing.draft);
	while (view->kept != NULL) {
		kept = ml_view_take_kept(view);
		ml_kept_free(kept);
	}
}

/*
 * Attaches a file to the message being written (ws189-p004): a copy of its
 * bytes, under its name and type.  Returns 0, ENOSPC past ML_ATTACH_MAX,
 * EFBIG past ML_ATTACH_TOTAL_MAX in all, or ENOMEM.
 */
int
ml_view_attach(
	struct ml_view *view,
	const char *name,
	const char *type,
	const unsigned char *data,
	size_t length)
{
	struct ml_attachment *attachment;
	unsigned number;
	int drafted;
	int error;

	/* Room for one more, within the bytes a message takes. */
	if (view->attachment_count >= ML_ATTACH_MAX)
		return ENOSPC;
	if (length > ML_ATTACH_TOTAL_MAX - view->attachment_bytes)
		return EFBIG;

	/* The copy of its bytes. */
	drafted = view->composing && view->writing.id[0] != '\0';
	attachment = &view->attachments[view->attachment_count];
	memset(attachment, 0, sizeof(*attachment));
	attachment->data = malloc(length + 1U);
	if (attachment->data == NULL)
		return ENOMEM;
	if (length != 0U)
		memcpy(attachment->data, data, length);

	/* Its name, type and length. */
	(void)snprintf(attachment->name, sizeof(attachment->name), "%s", name);
	(void)snprintf(attachment->type, sizeof(attachment->type), "%s", type);
	attachment->length = length;

	/* The draft names it at once, with its number (attachments[i] is draft.files[i]). */
	if (drafted) {
		error = mb_draft_new_file(&view->writing.draft, attachment->name, attachment->type, length, &number);
		if (error != 0) {
			free(attachment->data);
			memset(attachment, 0, sizeof(*attachment));
			if (error == EMSGSIZE)
				return EFBIG;
			return error;
		}
	}
	view->attachment_count++;
	view->attachment_bytes += length;

	/* Succeeded: the file goes with the message. */
	ml_log("ATTACH add name=%s type=%s bytes=%zu count=%zu", attachment->name, attachment->type, length, view->attachment_count);
	return 0;
}

/*
 * Takes a file off the message being written.
 */
void
ml_view_attach_remove(
	struct ml_view *view,
	size_t index)
{
	struct mb_draft *draft;
	unsigned below;
	unsigned above;

	/* Only a file attached. */
	if (index >= view->attachment_count)
		return;

	/* The draft's file and what was given move as the attachments do. */
	draft = &view->writing.draft;
	if (view->composing && view->writing.id[0] != '\0' && index < draft->file_count) {
		free(draft->files[index].name);
		free(draft->files[index].type);
		memmove(&draft->files[index], &draft->files[index + 1U], (draft->file_count - index - 1U) * sizeof(draft->files[0]));
		draft->file_count--;
		below = view->writing.given & ((1U << index) - 1U);
		above = (view->writing.given >> (index + 1U)) << index;
		view->writing.given = below | above;
	}

	/* Its bytes, and the later ones moved up. */
	view->attachment_bytes -= view->attachments[index].length;
	free(view->attachments[index].data);
	memmove(&view->attachments[index], &view->attachments[index + 1U], (view->attachment_count - index - 1U) * sizeof(view->attachments[0]));
	view->attachment_count--;
	ml_log("ATTACH remove index=%zu count=%zu", index, view->attachment_count);
}

/*
 * Takes every file off the message being written.
 */
void
ml_view_attach_clear(
	struct ml_view *view)
{
	size_t index;

	/* Each file's bytes. */
	for (index = 0; index < view->attachment_count; index++)
		free(view->attachments[index].data);
	memset(view->attachments, 0, sizeof(view->attachments));
	view->attachment_count = 0;
	view->attachment_bytes = 0;
}

/*
 * Carries out an action of the menu, a key or a button.
 */
void
ml_view_action(
	struct ml_view *view,
	unsigned action,
	uint64_t now_us)
{
	int allowed;
	int saved;
	int left;

	/* The view changes, even when a frame of it is being drawn. */
	view->acted = 1;

	/* What an account of the resident does not allow is only told. */
	allowed = view_action_allowed(view, action);
	if (!allowed) {
		ml_view_notice(view, ML_VIEW_READ_ONLY_TEXT, now_us);
		return;
	}

	/* A message of the Outbox is not answered, forwarded or moved. */
	if (action == ML_ACTION_REPLY || action == ML_ACTION_REPLY_ALL || action == ML_ACTION_FORWARD ||
	    action == ML_ACTION_ARCHIVE || action == ML_ACTION_DELETE) {
		saved = view_selected_send(view);
		if (saved)
			return;
	}

	/* Each action. */
	switch (action) {
	case ML_ACTION_NEW:
		/* What was being written is kept first. */
		left = view_leave(view);
		if (!left)
			break;

		/* An empty message to write. */
		view->composing = 1;
		view->opened = 1;
		view->adding = 0;
		view->reply_id[0] = '\0';
		kl_field_set(&view->to, "");
		kl_field_set(&view->cc, "");
		kl_field_set(&view->subject, "");
		kl_text_area_set(&view->body, "");
		ml_view_attach_clear(view);
		ml_view_writing_start(view, NULL);
		ml_log("COMPOSE kind=new");
		break;
	case ML_ACTION_REPLY:
	case ML_ACTION_REPLY_ALL:
	case ML_ACTION_FORWARD:
		view_reply(view, action);
		break;
	case ML_ACTION_SEND:
		/* The message written, for the window to send (it closes the writing when it is sent); once. */
		if (!view->composing || view->writing.sending)
			break;

		view_request(view, ML_ACTION_SEND, -1);
		ml_log("REQUEST action=send to=%zu subject=%zu body=%zu", view->to.length, view->subject.length, view->body.length);
		break;
	case ML_ACTION_GET:
		view_request(view, ML_ACTION_GET, -1);
		ml_log("REQUEST action=get");
		break;
	case ML_ACTION_ARCHIVE:
	case ML_ACTION_DELETE:
		/* The message shown, for the window to move; nothing is shown after it. */
		if (view->selected < 0 || view->composing)
			break;

		/* One of the resident's: as far as its account and folder let it. */
		if (view->online[0] != '\0') {
			view_take_away(view, action, now_us);
			break;
		}

		view_request(view, action, view->selected);
		ml_log("REQUEST action=%s message=%ld", view_action_name(action), view->selected);
		view->selected = -1;
		view->opened = 0;
		break;
	case ML_ACTION_ADD_ACCOUNT:
		/* What was being written is kept first. */
		left = view_leave(view);
		if (!left)
			break;

		/* The form of a new account, empty (an account edited or tried before leaves nothing in it). */
		view_setup_clear(view);
		view->editing = -1;
		view->adding = 1;
		view->choosing = 1;
		view->choice = -1;
		view->asked = 0;
		view->opened = 1;
		ml_log("SETUP open");
		break;
	case ML_ACTION_EDIT_ACCOUNT:
		/* The form with the account shown. */
		view_edit(view);
		break;
	case ML_ACTION_ASK_REMOVE:
		/* The account edited is removed only when the user says so again. */
		if (view->editing < 0)
			break;
		ml_view_ask(view, ML_QUESTION_REMOVE, "Remove this account?",
		    "Mail forgets the account and its password on this computer. Its messages stay on the server.");
		break;
	case ML_ACTION_SIGN_IN:
		/* The form's account, for the window to try. */
		view_request(view, ML_ACTION_SIGN_IN, -1);
		ml_log("REQUEST action=sign-in address=%zu imap=%zu smtp=%zu", view->setup_address.length, view->setup_imap.length, view->setup_smtp.length);
		break;
	case ML_ACTION_CANCEL:
		/*
		 * The message written closes (kept as a draft for the resident's
		 * account), or the form of an account closes (an edited one's words go).
		 */
		if (view->editing >= 0)
			view_setup_clear(view);
		saved = ml_view_writing_leave(view);
		if (saved)
			ml_view_notice(view, "Saved in Drafts", now_us);
		view->adding = 0;
		view->choosing = 0;
		view->editing = -1;
		ml_log("COMPOSE kind=cancel");
		break;
	case ML_ACTION_ASK_DELETE_DRAFT:
		/* The draft being written goes only when the user says so. */
		if (!view->composing || view->writing.id[0] == '\0')
			break;
		ml_view_ask(view, ML_QUESTION_DELETE_DRAFT, "Delete this draft?", "It cannot be brought back.");
		(void)snprintf(view->question_key, sizeof(view->question_key), "%s", view->writing.draft.uuid);
		break;
	case ML_ACTION_DELETE_DRAFT:
		ml_view_writing_delete(view);
		view->selected = -1;
		view->opened = 0;
		break;
	case ML_ACTION_QUIT:
		view->quit = 1;
		break;
	default:
		break;
	}
}

/*
 * Takes a key no widget took: while the words of a new message have the
 * keyboard, it writes them; else Up and Down move through the list, Enter
 * opens the message and Esc goes back to the list of a narrow window.
 */
void
ml_view_key(
	struct ml_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	size_t count;
	size_t at;
	size_t i;
	int shown;
	int no_account;
	int taken;

	/* The keys with Ctrl, Alt or Super are the menu's. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* The page of a new account takes its own keys while it shows. */
	shown = ml_view_services_shown(view);
	if (shown) {
		no_account = view_no_account(view);
		taken = ml_services_key(view, key, !no_account, now_us);
		if (taken)
			return;
	}

	/* Esc goes back to the list of a narrow window. */
	if (key == KL_KEY_ESC) {
		view->opened = 0;
		return;
	}

	/* Enter opens the message of a narrow window. */
	if (key == KL_KEY_ENTER || key == KL_KEY_KPENTER) {
		view->opened = 1;
		return;
	}

	/* Up and Down alone move, through the messages the list shows. */
	count = view_shown(view);
	if ((key != KL_KEY_UP && key != KL_KEY_DOWN) || count == 0U)
		return;

	/* Where the message shown is among them (the first when it is not). */
	at = 0;
	for (i = 0; i < count; i++) {
		/* The message shown. */
		if ((long)view->shown[i] == view->selected)
			at = i;
	}

	/* One up or down, within the list. */
	if (key == KL_KEY_UP && at > 0U)
		at--;
	else if (key == KL_KEY_DOWN && at + 1U < count)
		at++;
	view_open(view, (long)view->shown[at]);
}

/*
 * Draws a frame of the view in a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end, and takes what the input did to its widgets.
 */
void
ml_view_draw(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct view_layout layout;
	struct kl_rect whole;
	struct kl_rect bottom;
	struct kl_rect between;
	const struct pn_look *look;
	char notice[512];
	int normal[2];
	int no_account;
	unsigned shown;

	/* The ground: clear on glass (the desktop shows between the cards), else white. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	if (view->glass) {
		kl_canvas_clear(style->canvas);
	} else {
		kl_canvas_fill(style->canvas, &whole, ML_COLOR_SURFACE);
	}

	/* The place shown follows the accounts of the resident as they come and go. */
	view_follow(view);

	/* Decides whether the window is narrow (showing a single pane). */
	view->narrow = 0;
	if (width < ML_VIEW_NARROW)
		view->narrow = 1;

	/* Selects which resizable panes are visible: none when narrow, folders only with the account form. */
	look = view_look(view);
	normal[0] = ML_VIEW_SIDEBAR;
	normal[1] = ML_VIEW_LIST;
	no_account = view_no_account(view);
	if (view->narrow) {
		shown = 0U;
	} else if (view->adding || no_account) {
		shown = 1U;
	} else {
		shown = 3U;
	}

	/* Computes current pane widths and lays out the panes for this frame. */
	pn_layout(&view->panes, width, look->gap, normal, shown);
	view_layout(view, width, height, &layout);

	/* The folders, on their card on glass, else on their own ground with an edge. */
	if (layout.sidebar.width > 0) {
		if (view->glass) {
			kl_canvas_round(style->canvas, (float)layout.sidebar.x, (float)layout.sidebar.y, (float)layout.sidebar.width, (float)layout.sidebar.height, look->radius, style->theme->glass_sidebar);
		} else {
			kl_canvas_fill(style->canvas, &layout.sidebar, ML_COLOR_SIDEBAR);
		}

		/* What is on it. */
		view_sidebar(view, ui, style, &layout.sidebar, now_us);

		/* Registers the resize gap between folders and the adjacent pane. */
		if ((shown & 1U) != 0U) {
			between.x = layout.sidebar.x + layout.sidebar.width;
			between.y = layout.sidebar.y;
			between.width = look->gap;
			between.height = layout.sidebar.height;
			pn_handle(&view->panes, ui, style, 0U, &between);
		}
	}

	/*
	 * Without an account, or after Add Account: the page of a new account
	 * or its form on one card where the list and the message go.
	 */
	if (layout.form.width > 0) {
		if (view->glass)
			kl_canvas_round(style->canvas, (float)layout.form.x, (float)layout.form.y, (float)layout.form.width, (float)layout.form.height, look->radius, style->theme->glass_content);
		if (view->choosing)
			ml_services_draw(view, ui, style, &layout.form, !no_account, now_us);
		else
			view_setup(view, ui, style, &layout.form, now_us);
	}

	/* The list, on its card on glass. */
	if (layout.list.width > 0) {
		if (view->glass)
			kl_canvas_round(style->canvas, (float)layout.list.x, (float)layout.list.y, (float)layout.list.width, (float)layout.list.height, look->radius, style->theme->glass_content);
		view_list(view, ui, style, &layout.list, now_us);

		/* Registers the resize gap between the message list and the message pane. */
		if ((shown & 2U) != 0U) {
			between.x = layout.list.x + layout.list.width;
			between.y = layout.list.y;
			between.width = look->gap;
			between.height = layout.list.height;
			pn_handle(&view->panes, ui, style, 1U, &between);
		}
	}

	/* The message or the one being written, on its card on glass. */
	if (layout.reader.width > 0) {
		if (view->glass)
			kl_canvas_round(style->canvas, (float)layout.reader.x, (float)layout.reader.y, (float)layout.reader.width, (float)layout.reader.height, look->radius, style->theme->glass_content);

		/* The one being written, or the one chosen. */
		if (view->composing)
			view_compose(view, ui, style, &layout.reader, now_us);
		else
			view_reader(view, ui, style, &layout.reader, now_us);
	}

	/* On an opaque window, the lines between the panes. */
	if (!view->glass) {
		bottom.y = 0;
		bottom.width = 1;
		bottom.height = height;
		bottom.x = layout.sidebar.x + layout.sidebar.width - 1;
		if (layout.sidebar.width > 0)
			kl_canvas_fill(style->canvas, &bottom, style->theme->separator);

		/* Between the list and the message, when both show. */
		bottom.x = layout.list.x + layout.list.width - 1;
		if (layout.list.width > 0 && layout.reader.width > 0)
			kl_canvas_fill(style->canvas, &bottom, style->theme->separator);
	}

	/* The notice over the bottom of the window while it shows, cut when the window is narrower than it. */
	if (view->notice[0] != '\0' && now_us < view->notice_until) {
		(void)kl_text_fit(style->text, view->notice, ML_VIEW_TEXT_NOTICE, 0, width - 60, notice, sizeof(notice));
		kl_chip(style, width / 2, height - 24, notice);
	}

	/* Draws active pane hover bars, focus rings, and drag lines over the frame. */
	pn_over(&view->panes, style);
}

/*
 * Lists the parts of the view that stand on the compositor's glass (its panes'
 * cards) for a window of a size, into up to capacity panels; returns how
 * many there are.
 */
size_t
ml_view_panels(
	struct ml_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	struct view_layout layout;
	struct kl_rect cards[4];
	const struct pn_look *look;
	size_t count;

	/* The panes, as the frame draws them (the form, when it shows, in the list's and the message's place). */
	view_layout(view, width, height, &layout);
	cards[0] = layout.sidebar;
	cards[1] = layout.list;
	cards[2] = layout.reader;
	cards[3] = layout.form;
	look = view_look(view);
	count = pn_glass(cards, 4U, look->radius, panels, capacity);

	/* Reports the panels listed. */
	return count;
}

/*
 * Reports how long the window may wait for input (ms) before the next
 * frame is due by itself: until the notice goes or the writing is to be
 * kept, or -1 for no time.
 */
int
ml_view_wait(
	const struct ml_view *view,
	uint64_t now_us)
{
	uint64_t left;
	int writing;
	int wait;

	/* The time the writing is to be kept. */
	writing = ml_view_writing_wait(view, now_us);

	/* No notice: only that, or input, changes the view. */
	if (view->notice[0] == '\0' || now_us >= view->notice_until)
		return writing;

	/* The notice's time left, rounded up, when it comes first. */
	left = view->notice_until - now_us;
	wait = (int)(left / 1000U) + 1;
	if (writing >= 0 && writing < wait)
		return writing;

	/* Succeeded: the notice's time. */
	return wait;
}

/* Selects the gap and corner radius table entry for the view's current look. */
static const struct pn_look *
view_look(
	const struct ml_view *view)
{
	/* Uses the glass look when standing on compositor glass. */
	if (view->glass != 0)
		return &view_looks[1];

	/* Uses the opaque look otherwise. */
	return &view_looks[0];
}

/*
 * Lays out the panes in a window of a size; without an account or while
 * one is added, the form of a new account takes the list's and the
 * message's place (the whole window when it is narrow).
 */
static void
view_layout(
	const struct ml_view *view,
	int width,
	int height,
	struct view_layout *layout)
{
	int no_account;

	/* The panes. */
	view_layout_panes(view, width, height, layout);

	/* The form, when there is no account or one is being added. */
	no_account = view_no_account(view);
	if (!view->adding && !no_account)
		return;

	/* One card from the list's left to the message's right, or the whole narrow window. */
	if (view->narrow) {
		layout->form.x = 0;
		layout->form.y = 0;
		layout->form.width = width;
		layout->form.height = height;
	} else {
		layout->form.x = layout->list.x;
		layout->form.y = layout->list.y;
		layout->form.width = layout->reader.x + layout->reader.width - layout->list.x;
		layout->form.height = layout->list.height;
	}

	/* The list and the message do not show under it. */
	layout->list.width = 0;
	layout->reader.width = 0;
}

/*
 * Lays out the panes in a window of a size: the folders, the list and the
 * message side by side, or in a narrow window the list or the message
 * alone; on glass, as cards with a gap between.
 */
static void
view_layout_panes(
	const struct ml_view *view,
	int width,
	int height,
	struct view_layout *layout)
{
	const struct pn_look *look;
	int margin;
	int gap;
	int sidebar_width;
	int list_width;
	int left;

	/* No margin, and the gap from the look table. */
	memset(layout, 0, sizeof(layout[0]));
	margin = 0;
	look = view_look(view);
	gap = look->gap;

	/* A narrow window: the list or the message alone. */
	if (view->narrow) {
		if (view->opened) {
			layout->reader.x = margin;
			layout->reader.y = margin;
			layout->reader.width = width - 2 * margin;
			layout->reader.height = height - 2 * margin;
		} else {
			layout->list.x = margin;
			layout->list.y = margin;
			layout->list.width = width - 2 * margin;
			layout->list.height = height - 2 * margin;
		}

		/* The one pane laid out. */
		return;
	}

	/* The folders, the list and the message, left to right, at their current pane widths. */
	sidebar_width = pn_width(&view->panes, 0U);
	list_width = pn_width(&view->panes, 1U);
	layout->sidebar.x = margin;
	layout->sidebar.y = margin;
	layout->sidebar.width = sidebar_width - margin;
	layout->sidebar.height = height - 2 * margin;
	left = sidebar_width + gap;
	layout->list.x = left;
	layout->list.y = margin;
	layout->list.width = list_width;
	layout->list.height = height - 2 * margin;
	left += list_width + gap;
	layout->reader.x = left;
	layout->reader.y = margin;
	layout->reader.width = width - left - margin;
	layout->reader.height = height - 2 * margin;
}

/*
 * Draws the folders' pane: the title, New Message, each account's folders
 * with their unread counts, and Get Mail at the bottom.
 */
static void
view_sidebar(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ml_account_config *accounts;
	const char *words;
	const char *status;
	struct kl_rect viewport;
	struct kl_rect button;
	struct kl_rect row;
	char count_text[24];
	size_t account_count;
	size_t online_count;
	size_t unread;
	size_t wrap;
	size_t a;
	unsigned hit;
	int clicked;
	int current;
	int extra;
	int width;
	int folder;
	int top;
	int y;

	/* The title, and New Message under it. */
	words = kl_tr("Mail");
	(void)kl_text_draw(style->text, style->canvas, area->x + 20, area->y + 38, words, strlen(words), 22U, 1, style->theme->text);
	button.x = area->x + 14;
	button.y = area->y + 54;
	button.width = area->width - 28;
	button.height = 34;
	clicked = kl_button(ui, style, ML_ID_NEW, &button, kl_tr("New Message"), KL_BUTTON_PRIMARY);
	if (clicked)
		ml_view_action(view, ML_ACTION_NEW, now_us);

	/* A status too long for one line takes two, and what is above it moves up. */
	status = kl_tr(view->status);
	wrap = view_status_wrap(style, status, area->width - 32);
	extra = 0;
	if (wrap != 0U)
		extra = ML_VIEW_STATUS_LINE;

	/*
	 * The accounts' folders between New Message and Add Account, scrolled
	 * when they do not fit (ws177-p015): their height is the last frame's.
	 */
	viewport.x = area->x;
	viewport.y = area->y + ML_VIEW_FOLDERS_TOP;
	viewport.width = area->width;
	viewport.height = area->height - ML_VIEW_FOLDERS_TOP - ML_VIEW_FOLDERS_BOTTOM - extra;
	if (viewport.height < 0)
		viewport.height = 0;
	kl_scroll_set_size(&view->sidebar_scroll, (double)viewport.width, (double)view->sidebar_height, (double)viewport.width, (double)viewport.height);
	kl_ui_scroll_region(ui, ML_ID_SIDEBAR, &viewport, &view->sidebar_scroll);
	kl_canvas_clip_push(style->canvas, &viewport);

	/* Each account: its name and address, and its folders. */
	accounts = ml_accounts(&account_count);
	top = viewport.y - (int)view->sidebar_scroll.y;
	y = top;
	for (a = 0; a < account_count; a++) {
		/* The account's name, and its address under it. */
		y = kl_sidebar_section(style, area->x + 8, y, area->width - 16, accounts[a].name);
		(void)kl_text_draw_fit(style->text, style->canvas, area->x + 16, y + 4, accounts[a].address, 11U, 0, area->width - 32, style->theme->text_faint);
		y += 14;
		for (folder = 0; folder < ML_FOLDERS; folder++) {
			/* The folder; a click shows it. */
			row.x = area->x + 8;
			row.y = y;
			row.width = area->width - 16;
			row.height = 30;
			current = 0;
			if (view->online[0] == '\0' && (int)a == view->account && folder == (int)view->folder)
				current = 1;
			y += 32;

			/* A row not wholly in the viewport is neither drawn nor pressed (Add Account is under it). */
			if (row.y < viewport.y || row.y + row.height > viewport.y + viewport.height)
				continue;
			words = view_folder_words(MB_ROLE_INBOX + (unsigned)folder, ml_folder_name((enum ml_folder)folder));
			clicked = kl_sidebar_item(ui, style, ML_ID_FOLDER, (uint32_t)(a * ML_FOLDERS + (size_t)folder), &row, view_folder_icons[folder], words, current);

			/* The count of unread messages at the right. */
			unread = ml_store_unread((int)a, (enum ml_folder)folder);
			if (unread != 0U) {
				(void)snprintf(count_text, sizeof(count_text), "%zu", unread);
				width = kl_text_width(style->text, count_text, strlen(count_text), ML_VIEW_TEXT_SMALL, 1);
				(void)kl_text_draw(style->text, style->canvas, row.x + row.width - 10 - width, row.y + 20, count_text, strlen(count_text), ML_VIEW_TEXT_SMALL, 1, style->theme->accent);
			}

			/* Clicked: the folder shown, from its top, without a message chosen. */
			if (clicked) {
				view_to_hand(view);
				view->account = (int)a;
				view->folder = (enum ml_folder)folder;
				view->selected = -1;
				(void)ml_view_writing_leave(view);
				kl_scroll_move_to(&view->list_scroll, 0.0, 0.0, 0, now_us);
				ml_log("FOLDER account=%zu folder=%s", a, ml_folder_name((enum ml_folder)folder));
			}
		}

		/* Space before the next account. */
		y += 10;
	}

	/* Then the accounts of the resident. */
	online_count = ml_online_count();
	for (a = 0; a < online_count; a++)
		y = view_online_places(view, ui, style, area, &viewport, a, y, now_us);

	/* Their height for the next frame's scroll, the clip gone, and the bar while they move. */
	view->sidebar_height = y - top;
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->sidebar_scroll, style->canvas, &viewport, style->theme, now_us);

	/* Add Account above Get Mail. */
	button.x = area->x + 14;
	button.y = area->y + area->height - 104 - extra;
	button.width = area->width - 28;
	button.height = 32;
	clicked = kl_button(ui, style, ML_ID_ADD, &button, kl_tr("Add Account"), 0U);
	if (clicked)
		ml_view_action(view, ML_ACTION_ADD_ACCOUNT, now_us);

	/* Get Mail at the bottom, and when it last did (or what failed). */
	button.y = area->y + area->height - 64 - extra;
	clicked = kl_button(ui, style, ML_ID_GET, &button, kl_tr("Get Mail"), 0U);
	if (clicked)
		ml_view_action(view, ML_ACTION_GET, now_us);
	if (wrap == 0U) {
		(void)kl_text_draw_fit(style->text, style->canvas, area->x + 16, area->y + area->height - 16, status, ML_VIEW_TEXT_STATUS, 0, area->width - 32, style->theme->text_faint);
	} else {
		(void)kl_text_draw(style->text, style->canvas, area->x + 16, area->y + area->height - 16 - extra, status, wrap, ML_VIEW_TEXT_STATUS, 0, style->theme->text_faint);
		(void)kl_text_draw_fit(style->text, style->canvas, area->x + 16, area->y + area->height - 16, status + wrap, ML_VIEW_TEXT_STATUS, 0, area->width - 32, style->theme->text_faint);
	}

	/* The line of an account of the resident can be pressed: a sign-in it asks for is done from there. */
	if (view->online[0] != '\0') {
		button.x = area->x + 8;
		button.y = area->y + area->height - 30 - extra;
		button.width = area->width - 16;
		button.height = 22 + extra;
		hit = kl_ui_hit(ui, ML_ID_STATUS, 0U, &button);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view_request(view, ML_ACTION_ONLINE_STATUS, -1);
	}
}

/*
 * How many bytes of the status go on its first line when it takes two; 0:
 * it goes on one.
 */
static size_t
view_status_wrap(
	const struct kl_style *style,
	const char *status,
	int width)
{
	size_t length;
	size_t first;
	int measured;

	/* All of it on one line when it fits. */
	length = strlen(status);
	measured = kl_text_width(style->text, status, length, ML_VIEW_TEXT_STATUS, 0);
	if (measured <= width)
		return 0U;

	/* Broken between words; a sidebar too narrow for any leaves one line. */
	first = kl_text_break(style->text, status, ML_VIEW_TEXT_STATUS, 0, width);
	if (first >= length)
		return 0U;

	/* Succeeded: the rest goes on the second line. */
	return first;
}

/* The words of a folder: a part's in the window's language, a folder of the user's as it is named. */
static const char *
view_folder_words(
	unsigned role,
	const char *name)
{
	/* A folder of no part is the user's. */
	if (role == MB_ROLE_NONE)
		return name;

	/* The folder, told apart from the action of the same word. */
	if (role == MB_ROLE_ARCHIVE)
		return kl_trc("folder", "Archive");
	return kl_tr(name);
}

/* A message's subject: the words Mail put for none, in the window's language. */
static const char *
view_subject(
	const struct ml_message *message)
{
	int differs;

	/* A subject written stays as it is. */
	differs = strcmp(message->subject, "(No subject)");
	if (differs != 0)
		return message->subject;
	return kl_tr("(No subject)");
}

/* To whom a message not at the service yet goes, or that it goes to no one yet. */
static const char *
view_receivers(
	const struct ml_message *message,
	char *text,
	size_t size)
{
	/* A message with no receiver written. */
	if (message->to == NULL || message->to[0] == '\0')
		return kl_tr("(No recipient)");

	/* The receivers. */
	(void)kl_tr_format(text, size, kl_tr("To: {1}"), message->to, (const char *)NULL);
	return text;
}

/*
 * How wide a button is: as asked, wider when its words in another language
 * need it.
 */
static int
view_button_width(
	const struct kl_style *style,
	const char *english,
	int least)
{
	const char *label;
	int width;

	/* In English the button keeps its width. */
	label = kl_tr(english);
	if (label == english)
		return least;

	/* Succeeded: the wider of the two. */
	width = kl_button_width(style, label);
	if (width < least)
		width = least;
	return width;
}

/*
 * Draws the list: the folder's name and counts, the search field, and a
 * row for each message the search lets through.
 */
static void
view_list(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ml_account_config *accounts;
	const struct ml_shown *online;
	const struct ml_place *place;
	const char *empty;
	const char *words;
	const char *pattern;
	struct kl_rect field;
	struct kl_rect list;
	struct kl_rect row;
	struct kl_rect button;
	char title[96];
	char counts[512];
	char total[96];
	char number[32];
	char unread_number[32];
	unsigned changes;
	unsigned hit;
	size_t account_count;
	size_t shown;
	size_t unread;
	size_t i;
	int waiting;
	int differs;
	int room;
	int left;
	int chosen;

	/* Back to the folders is not needed: a narrow window keeps the folder; its name and account head the list. */
	accounts = ml_accounts(&account_count);
	left = area->x + 18;
	online = view_account(view);
	place = view_place_of(online, view->stream);
	waiting = view_waiting(view);
	if (view->online[0] == '\0') {
		words = view_folder_words(MB_ROLE_INBOX + (unsigned)view->folder, ml_folder_name(view->folder));
		(void)snprintf(title, sizeof(title), "%s", words);
		(void)kl_text_draw(style->text, style->canvas, left, area->y + 36, title, strlen(title), ML_VIEW_TEXT_TITLE, 1, style->theme->text);
	} else {
		words = kl_tr("Mail");
		if (place != NULL)
			words = view_folder_words(place->role, place->name);
		(void)snprintf(title, sizeof(title), "%s", words);

		/* A folder's name may be long: cut before New Message in a narrow window. */
		room = area->width - 36;
		if (view->narrow)
			room -= view_button_width(style, "New Message", 120) + 10;
		(void)kl_text_draw_fit(style->text, style->canvas, left, area->y + 36, title, ML_VIEW_TEXT_TITLE, 1, room, style->theme->text);
	}

	/* The counts beside the account; only the account while the folder's mail is on its way. */
	shown = view_shown(view);
	counts[0] = '\0';
	(void)snprintf(number, sizeof(number), "%zu", shown);
	pattern = kl_trn("{1} messages", "{1} messages", (unsigned long)shown);
	(void)kl_tr_format(total, sizeof(total), pattern, number, (const char *)NULL);
	if (view->online[0] == '\0' && (size_t)view->account < account_count) {
		unread = ml_store_unread(view->account, view->folder);
		(void)snprintf(unread_number, sizeof(unread_number), "%zu", unread);
		(void)kl_tr_format(counts, sizeof(counts), kl_tr("{1} \xc2\xb7 {2}, {3} unread"), accounts[view->account].name, total, unread_number, (const char *)NULL);
	} else if (online != NULL && waiting) {
		(void)snprintf(counts, sizeof(counts), "%s", kl_tr(online->name));
	} else if (online != NULL) {
		unread = 0;
		if (place != NULL && place->unread > 0)
			unread = (size_t)place->unread;
		(void)snprintf(unread_number, sizeof(unread_number), "%zu", unread);
		(void)kl_tr_format(counts, sizeof(counts), kl_tr("{1} \xc2\xb7 {2}, {3} unread"), kl_tr(online->name), total, unread_number, (const char *)NULL);
		differs = strcmp(view->stream, MR_OUTBOX);
		if (differs == 0)
			(void)kl_tr_format(counts, sizeof(counts), kl_tr("{1} \xc2\xb7 {2} to send"), kl_tr(online->name), number, (const char *)NULL);
	}

	/* Under the folder's name. */
	(void)kl_text_draw_fit(style->text, style->canvas, left, area->y + 56, counts, ML_VIEW_TEXT_SMALL, 0, area->width - 36, style->theme->text_secondary);

	/* In a narrow window, New Message at the right of the title. */
	if (view->narrow) {
		button.width = view_button_width(style, "New Message", 120);
		button.height = 30;
		button.x = area->x + area->width - 16 - button.width;
		button.y = area->y + 16;
		chosen = kl_button(ui, style, ML_ID_NEW, &button, kl_tr("New Message"), KL_BUTTON_PRIMARY);
		if (chosen)
			ml_view_action(view, ML_ACTION_NEW, now_us);
	}

	/* The search; a change goes back to the top. */
	field.x = area->x + 14;
	field.y = area->y + 66;
	field.width = area->width - 28;
	field.height = 30;
	changes = kl_field(ui, style, ML_ID_SEARCH, &field, &view->search, kl_tr("Search mail"));
	if ((changes & KL_FIELD_CHANGED) != 0U)
		kl_scroll_move_to(&view->list_scroll, 0.0, 0.0, 0, now_us);

	/* The rows' viewport, which scrolls. */
	list.x = area->x;
	list.y = area->y + ML_VIEW_LIST_HEADER;
	list.width = area->width;
	list.height = area->height - ML_VIEW_LIST_HEADER;
	kl_scroll_set_size(&view->list_scroll, (double)list.width, (double)shown * ML_VIEW_ROW + 8.0, (double)list.width, (double)list.height);
	kl_ui_scroll_region(ui, ML_ID_LIST, &list, &view->list_scroll);
	kl_canvas_clip_push(style->canvas, &list);

	/* Each row: a click opens the message. */
	for (i = 0; i < shown; i++) {
		/* The row, inset. */
		row.x = list.x + 8;
		row.y = list.y + (int)i * ML_VIEW_ROW - (int)view->list_scroll.y;
		row.width = list.width - 16;
		row.height = ML_VIEW_ROW - 4;

		/* A row out of the viewport is not drawn. */
		if (row.y + row.height < list.y || row.y > list.y + list.height)
			continue;

		/* Its input. */
		hit = kl_ui_hit(ui, ML_ID_ROW, (uint32_t)view->shown[i], &row);
		if ((hit & KL_HIT_CLICKED) != 0U) {
			view_open(view, (long)view->shown[i]);
			view->opened = 1;
		}

		/* The ground under the pointer. */
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, style->theme->hover);

		/* The row's content; the chosen one is not marked in a narrow window, where the list stands alone. */
		chosen = 0;
		if ((long)view->shown[i] == view->selected && !view->narrow && !view->composing)
			chosen = 1;
		view_row(view, style, view->shown[i], &row, chosen);
	}

	/* The clip goes, the bar shows while the list moves, and a word for an empty list. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->list_scroll, style->canvas, &list, style->theme, now_us);
	if (shown == 0U && !view->looking) {
		empty = kl_tr("No messages");
		if (waiting)
			empty = kl_tr("Getting mail...");
		left = kl_text_width(style->text, empty, strlen(empty), ML_VIEW_TEXT_BODY, 0);
		(void)kl_text_draw(style->text, style->canvas, area->x + (area->width - left) / 2, list.y + 48, empty, strlen(empty), ML_VIEW_TEXT_BODY, 0, style->theme->text_faint);
	}
}

/*
 * Draws one message's row: the dot of an unread one, the sender, the
 * date, the subject, a line of the words, and a file's mark.
 */
static void
view_row(
	struct ml_view *view,
	const struct kl_style *style,
	size_t index,
	const struct kl_rect *row,
	int chosen)
{
	const struct ml_message *messages;
	const struct ml_message *message;
	const char *sender;
	const char *words;
	char receivers[ML_TEXT_MAX];
	char line[512];
	kl_color color;
	size_t count;
	size_t i;
	int outgoing;
	int unread;
	int date_width;
	int left;

	/* The message, and whether it is unread. */
	messages = ml_messages(&count);
	message = &messages[index];
	unread = view_is_unread(view, index);

	/* The selection under the chosen row, as Files shows it. */
	if (chosen)
		kl_canvas_round(style->canvas, (float)row->x, (float)row->y, (float)row->width, (float)row->height, 10.0f, style->theme->selection);

	/* The dot of an unread one. */
	if (unread)
		kl_canvas_circle(style->canvas, (float)row->x + 10.0f, (float)row->y + 20.0f, 4.0f, style->theme->accent);

	/*
	 * In the resident's Sent and Drafts, and in the Outbox, to whom it went
	 * stands where the sender does.
	 */
	sender = message->from_name;
	outgoing = view_outgoing(view);
	if ((message->marks & (MR_DRAFT | MR_SENDING)) != 0U) {
		sender = view_receivers(message, receivers, sizeof(receivers));
	} else if (outgoing) {
		(void)kl_tr_format(receivers, sizeof(receivers), kl_tr("To: {1}"), message->to, (const char *)NULL);
		sender = receivers;
	}

	/* The date at the right, the sender (bold while unread) before it. */
	left = row->x + 22;
	date_width = kl_text_width(style->text, message->date_short, strlen(message->date_short), ML_VIEW_TEXT_SMALL, 0);
	(void)kl_text_draw(style->text, style->canvas, row->x + row->width - 10 - date_width, row->y + 24, message->date_short, strlen(message->date_short), ML_VIEW_TEXT_SMALL, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, left, row->y + 24, sender, ML_VIEW_TEXT_NAME, unread, row->width - 40 - date_width, style->theme->text);

	/* The subject. */
	words = view_subject(message);
	(void)kl_text_draw_fit(style->text, style->canvas, left, row->y + 44, words, ML_VIEW_TEXT_SMALL + 1U, unread, row->width - 56, style->theme->text);

	/* A paper clip at the right of it when the message has a file (q826-i02: a file's icon at this size looked like a missing glyph). */
	if ((message->flags & ML_ATTACHMENT) != 0U)
		view_clip(style->canvas, (float)(row->x + row->width - 24), (float)row->y + 33.0f, 14.0f, style->theme->text_secondary);

	/* A line of the words (the preview, where there is one), the line breaks as spaces. */
	words = message->body;
	if (message->preview != NULL)
		words = message->preview;

	/* Where a message stands with the Outbox is Mail's own words. */
	if ((message->marks & (MR_SENDING | MR_MOVING)) != 0U)
		words = kl_tr(words);
	(void)snprintf(line, sizeof(line), "%s", words);
	for (i = 0; line[i] != '\0'; i++) {
		/* A line break. */
		if (line[i] == '\n')
			line[i] = ' ';
	}

	/* The line, cut to the row; why a message was not sent stands out. */
	color = style->theme->text_secondary;
	if ((message->marks & (MR_SENDING | MR_REFUSED)) == (MR_SENDING | MR_REFUSED))
		color = style->theme->danger;
	(void)kl_text_draw_fit(style->text, style->canvas, left, row->y + 63, line, ML_VIEW_TEXT_SMALL, 0, row->width - 34, color);
}

/*
 * Draws the message chosen: the bar of tools (back in a narrow window),
 * the subject, the sender with the date, a sign-in code standing out, the
 * words, and the file it carries; scrolled as a whole.
 */
static void
view_reader(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ml_message *messages;
	const struct ml_message *message;
	const struct mr_send *send;
	const char *words;
	struct kl_rect button;
	struct kl_rect body;
	char line[512];
	char receivers[ML_TEXT_MAX];
	enum kl_icon icon;
	const char *hint;
	unsigned action;
	unsigned hit;
	size_t count;
	double prev_y;
	double next_y;
	int can_send;
	int can_change;
	int offered;
	int there;
	int code;
	int clicked;
	int content;
	int top;
	int x;
	int y;
	int i;

	/* Nothing chosen (a draft is read in the writing, once it is there). */
	messages = ml_messages(&count);
	if (view->selected < 0 || (size_t)view->selected >= count || (messages[view->selected].marks & MR_DRAFT) != 0U) {
		view->reader_message = -1;
		view->reader_width = 0;
		view->reader_height = 0;
		words = kl_tr("No message selected");
		x = kl_text_width(style->text, words, strlen(words), 16U, 1);
		(void)kl_text_draw(style->text, style->canvas, area->x + (area->width - x) / 2, area->y + area->height / 2, words, strlen(words), 16U, 1, style->theme->text_secondary);
		return;
	}

	/* The bar: back in a narrow window, Reply, Reply All and Forward, Archive and Delete at the right. */
	message = &messages[view->selected];
	x = area->x + 16;
	if (view->narrow) {
		button.x = area->x + 8;
		button.y = area->y + 10;
		button.width = 36;
		button.height = 36;
		hit = kl_ui_hit(ui, ML_ID_BACK, 0U, &button);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view->opened = 0;
		kl_icon_draw(style->canvas, KL_ICON_BACK, (float)button.x + 7.0f, (float)button.y + 7.0f, 22.0f, style->theme->accent);
		x = area->x + 50;
	}

	/* A message of the Outbox has its own buttons, under why it was not sent. */
	send = view_send_of(view, message);

	/* What may be done with it: replies when the account may send, Archive and Delete when it may change. */
	can_send = 0;
	can_change = 0;
	if (send == NULL) {
		can_send = view_allowed(view, ML_ALLOW_SEND);
		can_change = view_allowed(view, ML_ALLOW_CHANGE);
	}

	/* Reply, Reply All and Forward, left to right. */
	for (i = 0; can_send && i < 3; i++) {
		/* One tool. */
		words = kl_tr(view_tools[i]);
		button.x = x;
		button.y = area->y + 12;
		button.width = kl_button_width(style, words);
		button.height = 32;

		/* One whose longer words would run into the icons is left to the menu. */
		if (can_change && words != view_tools[i] && button.x + button.width > area->x + area->width - 16 - 84)
			break;
		clicked = kl_button(ui, style, ML_ID_TOOL + (uint32_t)i, &button, words, 0U);
		if (clicked)
			ml_view_action(view, view_tool_actions[i], now_us);
		x += button.width + 8;
	}

	/* Archive and Delete, as icons. */
	for (i = 0; can_change && i < 2; i++) {
		/* One the account or the folder shown does not offer is not there. */
		action = ML_ACTION_DELETE;
		if (i == 0)
			action = ML_ACTION_ARCHIVE;
		offered = view_offers(view, action);
		if (!offered)
			continue;

		/* One of them. */
		button.width = 36;
		button.height = 32;
		button.x = area->x + area->width - 16 - (2 - i) * 42;
		button.y = area->y + 12;
		hit = kl_ui_hit(ui, ML_ID_TOOL + 10U + (uint32_t)i, 0U, &button);

		/* Archive (the first) or Delete, clicked; its icon, on a soft ground under the pointer. */
		icon = KL_ICON_TRASH;
		if (i == 0)
			icon = KL_ICON_FOLDER_LINE;

		/* Carried out when clicked. */
		if ((hit & KL_HIT_CLICKED) != 0U)
			ml_view_action(view, action, now_us);

		/* Drawn. */
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->hover);
		kl_icon_draw(style->canvas, icon, (float)button.x + 8.0f, (float)button.y + 6.0f, 20.0f, style->theme->icon);
	}

	/* The bar's edge. */
	view_edge(view, style, area->x, area->y + ML_VIEW_BAR, area->width);

	/* Measures the message height and updates the scroll bounds, capturing scroll position beforehand. */
	body.x = area->x;
	body.y = area->y + ML_VIEW_BAR;
	body.width = area->width;
	body.height = area->height - ML_VIEW_BAR;
	there = view_body_there(message);
	words = message->body;
	if (!there && message->preview != NULL)
		words = message->preview;
	if (!there && send != NULL)
		words = "";
	code = 0;
	if (there && message->code != NULL)
		code = 1;
	content = 128 + view_words(style, words, 0, 0, area->width - 2 * ML_VIEW_PAD, ML_VIEW_TEXT_BODY, style->theme->text, 0) + 120;
	if (code)
		content += 76;
	top = 0;
	if (send != NULL)
		top = view_send_top(view, ui, style, send, message, &body, area->x + ML_VIEW_PAD, 0, area->width - 2 * ML_VIEW_PAD, 0);
	content += top;
	prev_y = view->reader_scroll.y;
	kl_scroll_set_size(&view->reader_scroll, (double)body.width, (double)content, (double)body.width, (double)body.height);

	/* Scales the scroll position when the same message re-wraps at a changed body width. */
	if (view->reader_message == view->selected &&
	    view->reader_width > 0 &&
	    view->reader_width != body.width &&
	    view->reader_height > 0) {
		next_y = prev_y * (double)content / (double)view->reader_height;
		kl_scroll_move_to(&view->reader_scroll, 0.0, next_y, 0, now_us);
	}

	/* Records the measured message dimensions and binds the scroll region. */
	view->reader_message = view->selected;
	view->reader_width = body.width;
	view->reader_height = content;
	kl_ui_scroll_region(ui, ML_ID_READER, &body, &view->reader_scroll);
	kl_canvas_clip_push(style->canvas, &body);

	/* Why a message of the Outbox was not sent, and what can be done, above it. */
	x = area->x + ML_VIEW_PAD;
	if (send != NULL) {
		y = body.y + 16 - (int)view->reader_scroll.y;
		(void)view_send_top(view, ui, style, send, message, &body, x, y, area->width - 2 * ML_VIEW_PAD, 1);
	}

	/* The subject. */
	y = body.y + 40 - (int)view->reader_scroll.y + top;
	(void)kl_text_draw_fit(style->text, style->canvas, x, y, view_subject(message), ML_VIEW_TEXT_TITLE, 1, area->width - 2 * ML_VIEW_PAD, style->theme->text);

	/* The sender: the picture, the name and address, to whom, and the date at the right. */
	view_avatar(style, message->from_name, message->color, x + 20, y + 44, 20);
	if (send == NULL)
		(void)snprintf(line, sizeof(line), "%s  <%s>", message->from_name, message->from_address);
	else
		(void)snprintf(line, sizeof(line), "%s", view_receivers(message, receivers, sizeof(receivers)));
	(void)kl_text_draw_fit(style->text, style->canvas, x + 52, y + 40, line, ML_VIEW_TEXT_NAME, 1, area->width - 2 * ML_VIEW_PAD - 60, style->theme->text);
	(void)kl_tr_format(line, sizeof(line), kl_tr("To: {1} \xc2\xb7 {2}"), message->to, message->date_long, (const char *)NULL);
	if (send != NULL)
		(void)snprintf(line, sizeof(line), "%s", message->date_long);
	(void)kl_text_draw_fit(style->text, style->canvas, x + 52, y + 60, line, ML_VIEW_TEXT_SMALL, 0, area->width - 2 * ML_VIEW_PAD - 60, style->theme->text_secondary);
	view_edge(view, style, area->x, y + 84, area->width);
	y += 116;

	/* A sign-in code, standing out with what it is for. */
	if (code) {
		kl_canvas_round(style->canvas, (float)x, (float)y - 22.0f, (float)(area->width - 2 * ML_VIEW_PAD), 60.0f, 12.0f, ML_COLOR_CODE);
		(void)kl_text_draw(style->text, style->canvas, x + 16, y + 17, message->code, strlen(message->code), 24U, 1, style->theme->accent);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 140, y + 4, kl_tr("Sign-in code found in this message"), ML_VIEW_TEXT_SMALL, 1, area->width - 2 * ML_VIEW_PAD - 156, style->theme->text);
		hint = kl_tr("Allow Browser to fill it in under Add Account.");
		if (view->codes_allowed)
			hint = kl_tr("Browser can fill it in for you.");
		(void)kl_text_draw_fit(style->text, style->canvas, x + 140, y + 22, hint, 11U, 0, area->width - 2 * ML_VIEW_PAD - 156, style->theme->text_secondary);
		y += 76;
	}

	/* The words, or the preview while the body is not there. */
	y += view_words(style, words, x, y, area->width - 2 * ML_VIEW_PAD, ML_VIEW_TEXT_BODY, style->theme->text, 1);
	if (!there)
		view_pending_body(view, ui, style, message, &body, x, y, area->width - 2 * ML_VIEW_PAD);

	/* The file it carries, on a card. */
	if (there && message->file_name != NULL) {
		y += 16;
		kl_canvas_round(style->canvas, (float)x, (float)y, 280.0f, 60.0f, 14.0f, KL_RGBA(0x8a96aa, 26));
		kl_icon_file(style->canvas, style->text, (float)x + 10.0f, (float)y + 8.0f, 44.0f, style->theme->accent, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 62, y + 26, message->file_name, ML_VIEW_TEXT_BODY - 1U, 1, 206, style->theme->text);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 62, y + 45, message->file_detail, ML_VIEW_TEXT_SMALL, 0, 206, style->theme->text_secondary);
	}

	/* The clip goes, and the bar shows while the message moves. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->reader_scroll, style->canvas, &body, style->theme, now_us);
}

/*
 * Draws the message being written: its title with Cancel and Send, the
 * fields To, Cc and Subject, and its words, which take the keyboard when
 * clicked.
 */
static void
view_compose(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	static const char *const labels[] = { "To", "Cc", "Subject" };
	struct kl_field *fields[3];
	struct kl_rect button;
	struct kl_rect field;
	struct kl_rect body;
	struct kl_rect row;
	const char *words;
	int column;
	int measured;
	int clicked;
	unsigned flags;
	int remove;
	int title;
	int wide;
	int x;
	int y;
	int i;

	/* The title, Cancel and Send. */
	x = area->x + ML_VIEW_PAD;
	button.width = view_button_width(style, "Send", 80);
	button.height = 32;
	button.x = area->x + area->width - 16 - button.width;
	button.y = area->y + 12;
	flags = KL_BUTTON_PRIMARY;
	if (view->writing.sending)
		flags |= KL_BUTTON_DISABLED;
	clicked = kl_button(ui, style, ML_ID_SEND, &button, kl_tr("Send"), flags);
	if (clicked)
		ml_view_action(view, ML_ACTION_SEND, now_us);

	/* Cancel before it. */
	button.width = view_button_width(style, "Cancel", 80);
	button.x -= button.width + 8;
	clicked = kl_button(ui, style, ML_ID_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (clicked)
		ml_view_action(view, ML_ACTION_CANCEL, now_us);

	/* The title, and Delete Draft after it once the draft is on the disk; without room for both, the button alone. */
	words = kl_tr("New Message");
	title = kl_text_width(style->text, words, strlen(words), ML_VIEW_TEXT_TITLE, 1);
	remove = view->writing.id[0] != '\0' && view->writing.stored && !view->writing.gone && !view->writing.sending;
	wide = button.x - x;
	if (remove)
		wide -= kl_button_width(style, kl_tr("Delete Draft")) + 16;
	if (title + 8 <= wide)
		(void)kl_text_draw(style->text, style->canvas, x, area->y + 36, words, strlen(words), ML_VIEW_TEXT_TITLE, 1, style->theme->text);
	else
		title = -16;
	if (remove) {
		button.width = kl_button_width(style, kl_tr("Delete Draft"));
		button.x = x + title + 16;
		clicked = kl_button(ui, style, ML_ID_DELETE_DRAFT, &button, kl_tr("Delete Draft"), 0U);
		if (clicked)
			ml_view_action(view, ML_ACTION_ASK_DELETE_DRAFT, now_us);
	}

	/* The bar's edge. */
	view_edge(view, style, area->x, area->y + ML_VIEW_BAR, area->width);

	/* The warning of a draft that may have been sent. */
	y = area->y + ML_VIEW_BAR + 10;
	if (view->writing.id[0] != '\0' && view->writing.draft.unsure)
		y += view_words(style, kl_tr(ML_UNSURE_TEXT), x, y, area->width - 2 * ML_VIEW_PAD, ML_VIEW_TEXT_SMALL, style->theme->text_secondary, 1) + 4;

	/* The fields, a label each. */
	fields[0] = &view->to;
	fields[1] = &view->cc;
	fields[2] = &view->subject;

	/* The labels' column is as wide as the longest label. */
	column = 70;
	for (i = 0; i < 3; i++) {
		words = kl_tr(labels[i]);
		measured = kl_text_width(style->text, words, strlen(words), ML_VIEW_TEXT_BODY - 1U, 0) + 14;
		if (measured > column)
			column = measured;
	}
	for (i = 0; i < 3; i++) {
		words = kl_tr(labels[i]);
		(void)kl_text_draw(style->text, style->canvas, x, y + 21, words, strlen(words), ML_VIEW_TEXT_BODY - 1U, 0, style->theme->text_secondary);
		field.x = x + column;
		field.y = y;
		field.width = area->width - 2 * ML_VIEW_PAD - column;
		field.height = 32;
		(void)kl_field(ui, style, ML_ID_TO + (uint32_t)i, &field, fields[i], NULL);
		y += 40;
	}

	/* The words, in libkeiland's text area (an input method's text too, ws090-p022). */
	view_edge(view, style, area->x, y + 4, area->width);
	body.x = area->x + 8;
	body.y = y + 12;
	body.width = area->width - 16;
	body.height = area->y + area->height - body.y - 36;
	(void)kl_text_area(ui, style, ML_ID_BODY, &body, &view->body, kl_tr("Write your message here."));

	/* The files attached, under the words (ws189-p004). */
	row.x = area->x + 8;
	row.y = area->y + area->height - 34;
	row.width = area->width - 16;
	row.height = 30;
	view_attachments(view, ui, style, &row);
}

/*
 * Draws the files attached to the message being written (ws189-p004):
 * Attach..., then a chip for each file (its name and size, a button that
 * takes it off), "+N" for those without room; lit as every application
 * lights a drop's place while a drag of files or a picture is over the
 * message.
 */
static void
view_attachments(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *row)
{
	const struct ml_attachment *attachment;
	struct kl_rect button;
	char label[ML_TEXT_MAX + 32];
	char more[16];
	size_t index;
	int clicked;
	int width;
	int x;

	/* Where it is, for the window's drops; lit while a drop is over the message. */
	view->attach_row = *row;
	if (view->drop_over)
		kl_drop_frame(style->canvas, style->theme, (float)row->x, (float)row->y, (float)row->width, (float)row->height, 6.0f);

	/* Attach... */
	button.x = row->x + 4;
	button.y = row->y + 2;
	button.height = row->height - 4;
	button.width = kl_button_width(style, kl_tr("Attach..."));
	clicked = kl_button(ui, style, ML_ID_ATTACH, &button, kl_tr("Attach..."), 0U);
	if (clicked) {
		view->attach_asked = 1;
		ml_log("ATTACH asked");
	}

	/* Each file: its chip, then its button that takes it off. */
	x = button.x + button.width + 8;
	for (index = 0; index < view->attachment_count; index++) {
		attachment = &view->attachments[index];
		(void)snprintf(label, sizeof(label), "%s (%zu KB)", attachment->name, (attachment->length + 1023U) / 1024U);
		width = kl_text_width(style->text, label, strlen(label), ML_VIEW_TEXT_BODY - 2U, 0) + 16;
		if (width > 220)
			width = 220;

		/* No room: the rest counted. */
		if (x + width + 26 > row->x + row->width) {
			(void)snprintf(more, sizeof(more), "+%zu", view->attachment_count - index);
			(void)kl_text_draw(style->text, style->canvas, x, row->y + 20, more, strlen(more), ML_VIEW_TEXT_BODY - 2U, 0, style->theme->text_secondary);
			break;
		}

		/* The chip with its name and size. */
		kl_canvas_round(style->canvas, (float)x, (float)(row->y + 3), (float)(width + 24), (float)(row->height - 6), 6.0f, style->theme->control);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 8, row->y + 20, label, ML_VIEW_TEXT_BODY - 2U, 0, width - 12, style->theme->text);

		/* Its button that takes it off. */
		button.x = x + width;
		button.y = row->y + 5;
		button.width = 20;
		button.height = row->height - 10;
		clicked = kl_button(ui, style, ML_ID_ATTACH_REMOVE + (uint32_t)index, &button, "x", KL_BUTTON_QUIET);
		if (clicked) {
			ml_view_attach_remove(view, index);
			break;
		}

		/* The next chip's place. */
		x += width + 32;
	}
}

/*
 * Lays out (and draws, when asked) words in a width: each paragraph broken
 * into lines, an empty line between paragraphs.  Returns the height they
 * take, or with draw -1 the width of their last line (where a caret goes).
 */
static int
view_words(
	const struct kl_style *style,
	const char *text,
	int x,
	int y,
	int width,
	unsigned pixels,
	kl_color color,
	int draw)
{
	struct kl_text_line metrics;
	size_t length;
	size_t end;
	size_t shown;
	size_t at;
	int line_height;
	int height;
	int last;
	int lines;

	/* The line's height. */
	kl_text_metrics(style->text, pixels, &metrics);
	line_height = metrics.height + 6;
	height = 0;
	last = 0;
	lines = 0;
	at = 0;
	length = strlen(text);

	/* Each line of the text (a line break ends one; an empty one is a gap). */
	while (at <= length && lines < ML_VIEW_LINES_MAX) {
		/* Where the text's line ends. */
		end = at;
		while (end < length && text[end] != '\n')
			end++;

		/* Its pieces that fit the width (an empty line is one empty piece). */
		do {
			/* One piece: what fits the width, of what is left of the line. */
			shown = end - at;
			if (shown > 0U)
				shown = kl_text_break(style->text, text + at, pixels, 0, width);

			/* No further than the line's end, and a byte at least while some is left. */
			if (shown > end - at)
				shown = end - at;
			else if (shown == 0U && end > at)
				shown = 1;

			/* Drawn on its line. */
			if (draw == 1)
				(void)kl_text_draw(style->text, style->canvas, x, y + height + metrics.ascent, text + at, shown, pixels, 0, color);
			last = kl_text_width(style->text, text + at, shown, pixels, 0);
			height += line_height;
			lines++;
			at += shown;
		} while (at < end && lines < ML_VIEW_LINES_MAX);

		/* Past the line break. */
		at = end + 1U;
	}

	/* The width of the last line, for a caret. */
	if (draw == -1)
		return last;

	/* The height. */
	return height;
}

/*
 * Draws a sender's picture: a circle of its color with the first letter of
 * its name.
 */
static void
view_avatar(
	const struct kl_style *style,
	const char *name,
	kl_color color,
	int cx,
	int cy,
	int radius)
{
	size_t index;
	unsigned pixels;
	int width;

	/* The circle. */
	kl_canvas_circle(style->canvas, (float)cx, (float)cy, (float)radius, color);

	/* The name's first character in the middle. */
	index = 0;
	(void)kl_utf8_next(name, strlen(name), &index);
	pixels = (unsigned)(radius * 8 / 10);
	width = kl_text_width(style->text, name, index, pixels, 1);
	(void)kl_text_draw(style->text, style->canvas, cx - width / 2, kl_text_center(pixels, cy - radius, 2 * radius), name, index, pixels, 1, ML_COLOR_WHITE);
}

/*
 * Draws a line across a pane at a height: inset on glass.
 */
static void
view_edge(
	const struct ml_view *view,
	const struct kl_style *style,
	int x,
	int y,
	int width)
{
	struct kl_rect edge;

	/* Across the pane, inset on glass. */
	edge.x = x;
	edge.y = y;
	edge.width = width;
	edge.height = 1;
	if (view->glass) {
		edge.x += 16;
		edge.width -= 32;
		kl_canvas_fill(style->canvas, &edge, style->theme->row_separator);
	} else {
		kl_canvas_fill(style->canvas, &edge, style->theme->separator);
	}
}

/*
 * Finds the messages of the folder shown that the search lets through
 * (its words in the sender, the subject or the words) into view->shown,
 * the newest first, and reports how many.  The room grows with the
 * store; when it cannot, the list shows as many as there is room for.
 */
static size_t
view_shown(
	struct ml_view *view)
{
	const struct ml_message *messages;
	size_t *grown;
	size_t count;
	size_t found;
	size_t i;
	int online;
	int held;

	/* Room for every message of the store. */
	messages = ml_messages(&count);
	if (view->shown_capacity < count) {
		grown = realloc(view->shown, count * sizeof(grown[0]));
		if (grown != NULL) {
			view->shown = grown;
			view->shown_capacity = count;
		}
	}

	/* Each message of the folder, while there is room. */
	found = 0;
	online = 0;
	if (view->online[0] != '\0')
		online = 1;
	for (i = 0; i < count && found < view->shown_capacity; i++) {
		/* Another account's or folder's (those of the resident are of the folder shown already). */
		if (!online && (messages[i].account != view->account || messages[i].folder != view->folder))
			continue;

		/* Let through when the search's words are in it. */
		held = view_matches(&messages[i], view->search.text);
		if (held) {
			view->shown[found] = i;
			found++;
		}
	}

	/* The newest first (those of the resident come so). */
	if (!online && found > 1U) {
		view_sort_messages = messages;
		qsort(view->shown, found, sizeof(view->shown[0]), view_order);
		view_sort_messages = NULL;
	}

	/* The number found. */
	return found;
}

/* Orders two messages of the list for qsort: the newer first. */
static int
view_order(
	const void *a,
	const void *b)
{
	size_t first;
	size_t second;
	int newer;

	/* The two messages' indices. */
	first = *(const size_t *)a;
	second = *(const size_t *)b;

	/* The same message. */
	if (first == second)
		return 0;

	/* The first is newer: it goes before. */
	newer = view_newer(view_sort_messages, first, second);
	if (newer)
		return -1;

	/* The second is newer. */
	return 1;
}

/*
 * Reports whether a message is unread: marked so, and not opened yet.
 */
static int
view_is_unread(
	const struct ml_view *view,
	size_t index)
{
	const struct ml_message *messages;
	size_t count;

	UNUSED_PARAMETER(view);

	/* A message not there. */
	messages = ml_messages(&count);
	if (index >= count)
		return 0;

	/* Not marked unread (opening one takes the mark off). */
	if ((messages[index].flags & ML_UNREAD) == 0U)
		return 0;

	/* Unread. */
	return 1;
}

/*
 * Reports whether a text holds a part, the case of ASCII letters ignored
 * (an empty part is in every text).
 */
static int
view_contains(
	const char *text,
	const char *part)
{
	size_t length;
	size_t i;
	size_t j;
	int a;
	int b;

	/* Each place the part could start. */
	length = strlen(part);
	for (i = 0; text[i] != '\0' || length == 0U; i++) {
		/* The bytes from there, matched one by one in lower case. */
		for (j = 0; j < length; j++) {
			/* The two bytes, in lower case; a difference ends the match from there. */
			a = view_lower((unsigned char)text[i + j]);
			b = view_lower((unsigned char)part[j]);
			if (a != b)
				break;
		}

		/* Every byte of the part matched. */
		if (j == length)
			return 1;
	}

	/* Not held. */
	return 0;
}

/*
 * Reports a byte with an ASCII capital made small.
 */
static int
view_lower(
	int c)
{
	/* A capital, made small. */
	if (c >= 'A' && c <= 'Z')
		return c - 'A' + 'a';

	/* Anything else as it is. */
	return c;
}

/*
 * Opens a message: shown from its top, read, and the writing of a new one
 * left.
 */
static void
view_open(
	struct ml_view *view,
	long index)
{
	struct ml_message *message;
	int left;

	/* A message that is not there. */
	message = ml_store_at(index);
	if (message == NULL)
		return;

	/* What was being written is kept first. */
	left = view_leave(view);
	if (!left)
		return;

	/* Shown from its top. */
	view->selected = index;
	view->adding = 0;
	kl_scroll_move_to(&view->reader_scroll, 0.0, 0.0, 0, 0U);
	ml_log("OPEN message=%ld", index);

	/* A draft is written again, once the window has read it; not while it is still being taken out of the Outbox. */
	if ((message->marks & MR_DRAFT) != 0U) {
		if ((message->marks & MR_MOVING) == 0U)
			view_request(view, ML_ACTION_DRAFT, index);
		return;
	}

	/* One of the resident's: marked and its body asked for as the account allows. */
	if (message->key != NULL) {
		view_open_online(view, message, index);
		return;
	}

	/* Read: the mark taken off, and the server told. */
	if ((message->flags & ML_UNREAD) != 0U) {
		message->flags &= ~ML_UNREAD;
		view_request(view, ML_ACTION_SEEN, index);
	}
}

/*
 * Starts writing a reply to the message shown, to all of it, or its
 * forward: the fields filled and the message quoted under.
 */
static void
view_reply(
	struct ml_view *view,
	unsigned action)
{
	const struct ml_message *messages;
	const struct ml_message *message;
	char text[ML_BODY_MAX];
	char wrote[512];
	size_t count;
	const char *kind;
	const char *prefix;
	const char *answered;
	int left;

	/* A message to answer. */
	messages = ml_messages(&count);
	if (view->selected < 0 || (size_t)view->selected >= count)
		return;
	message = &messages[view->selected];

	/* A draft is not answered; what was being written is kept first. */
	if ((message->marks & MR_DRAFT) != 0U)
		return;
	left = view_leave(view);
	if (!left)
		return;

	/* The ID it answers (a forward answers none). */
	view->reply_id[0] = '\0';
	if (action != ML_ACTION_FORWARD && message->message_id != NULL)
		(void)snprintf(view->reply_id, sizeof(view->reply_id), "%s", message->message_id);

	/* A reply: to the sender, nobody in copy. */
	kind = "reply";
	prefix = "Re: ";
	kl_field_set(&view->to, message->from_address);
	kl_field_set(&view->cc, "");

	/* To all: the other receivers in copy; a forward: to nobody yet. */
	if (action == ML_ACTION_REPLY_ALL) {
		kind = "reply-all";
		if (message->cc != NULL && message->cc[0] != '\0')
			(void)snprintf(text, sizeof(text), "%s, %s", message->to, message->cc);
		else
			(void)snprintf(text, sizeof(text), "%s", message->to);
		kl_field_set(&view->cc, text);
	} else if (action == ML_ACTION_FORWARD) {
		kind = "forward";
		prefix = "Fwd: ";
		kl_field_set(&view->to, "");
	}

	/* The subject, with its prefix. */
	(void)snprintf(text, sizeof(text), "%s%s", prefix, message->subject);
	kl_field_set(&view->subject, text);

	/* The words: an empty line, then the message quoted under who wrote it when. */
	(void)kl_tr_format(wrote, sizeof(wrote), kl_tr("On {1}, {2} wrote:"), message->date_long, message->from_name, (const char *)NULL);
	(void)snprintf(text, sizeof(text), "\n\n%s\n\n%s", wrote, message->body);
	kl_text_area_set(&view->body, text);

	/* The caret on the empty line at the top, where the reply is written. */
	view->body.caret = 0;
	view->body.anchor = 0;

	/* Written in the third pane, with no file attached yet. */
	ml_view_attach_clear(view);
	view->composing = 1;
	view->opened = 1;
	answered = NULL;
	if (action != ML_ACTION_FORWARD)
		answered = message->key;
	ml_view_writing_start(view, answered);
	ml_log("COMPOSE kind=%s", kind);
}

/*
 * Keeps what is being written and ends the writing, before something else
 * takes its place; 0 when it stays (there was no memory to keep it).
 */
static int
view_leave(
	struct ml_view *view)
{
	(void)ml_view_writing_leave(view);
	if (view->composing)
		return 0;

	/* Succeeded: nothing is being written. */
	return 1;
}

/* Queues a request for the window (a full queue drops it: the user asks again). */
static void
view_request(
	struct ml_view *view,
	unsigned action,
	long message)
{
	struct ml_request *request;
	struct ml_message *about;

	/* No room. */
	if (view->request_count == ML_REQUESTS_MAX)
		return;

	/* At the end. */
	request = &view->requests[view->request_count];
	memset(request, 0, sizeof(*request));
	request->action = action;
	request->message = message;
	view->request_count++;

	/* One about the resident's side: named now, while the index still tells the message. */
	if (view->online[0] == '\0')
		return;
	(void)snprintf(request->online, sizeof(request->online), "%s", view->online);
	(void)snprintf(request->stream, sizeof(request->stream), "%s", view->stream);
	if (action != ML_ACTION_SEEN && action != ML_ACTION_ARCHIVE && action != ML_ACTION_DELETE && action != ML_ACTION_BODY && action != ML_ACTION_DRAFT)
		return;
	about = ml_store_at(message);
	if (about != NULL && about->key != NULL)
		(void)snprintf(request->key, sizeof(request->key), "%s", about->key);
}

/* Queues the answer of a question about the resident's side, with what it was asked about. */
static void
view_answered(
	struct ml_view *view,
	unsigned action)
{
	struct ml_request *request;

	/* No room: the user asks again. */
	if (view->request_count == ML_REQUESTS_MAX)
		return;

	/* At the end. */
	request = &view->requests[view->request_count];
	memset(request, 0, sizeof(*request));
	request->action = action;
	request->message = -1;
	(void)snprintf(request->online, sizeof(request->online), "%s", view->question_online);
	(void)snprintf(request->stream, sizeof(request->stream), "%s", view->question_stream);
	(void)snprintf(request->key, sizeof(request->key), "%s", view->question_key);
	view->request_count++;
}

/*
 * Carries out Archive or Delete on the message chosen of the resident: where
 * the account has no such folder a notice says so, and in the trash Delete
 * first asks.
 */
static void
view_take_away(
	struct ml_view *view,
	unsigned action,
	uint64_t now_us)
{
	const struct ml_shown *account;
	const struct ml_place *place;
	struct ml_message *message;
	unsigned role;
	int has;

	/* The account, its folder shown, and the message. */
	account = view_account(view);
	message = ml_store_at(view->selected);
	if (account == NULL || message == NULL || message->key == NULL || (message->marks & MR_DRAFT) != 0U)
		return;
	place = view_place_of(account, view->stream);
	role = MB_ROLE_NONE;
	if (place != NULL)
		role = place->role;

	/* In the trash, Delete is for good: asked first, where the service can. */
	if (action == ML_ACTION_DELETE && role == MB_ROLE_TRASH) {
		if ((account->can & MB_CAN_REMOVE) == 0U) {
			ml_view_notice(view, "This account cannot delete messages for good.", now_us);
			return;
		}
		ml_view_ask(view, ML_QUESTION_REMOVE_MESSAGE, "Delete this message for good?", "It cannot be brought back.");
		(void)snprintf(view->question_key, sizeof(view->question_key), "%s", message->key);
		return;
	}

	/* A message of the Archive is archived already. */
	if (action == ML_ACTION_ARCHIVE && role == MB_ROLE_ARCHIVE)
		return;

	/* What was sent and what is being written stay where they are: a service need not let them be archived. */
	if (action == ML_ACTION_ARCHIVE && (role == MB_ROLE_SENT || role == MB_ROLE_DRAFTS)) {
		ml_view_notice(view, "Sent messages and drafts cannot be archived.", now_us);
		return;
	}

	/* The folder it goes to must be there. */
	has = view_has_role(account, MB_ROLE_TRASH);
	if (action == ML_ACTION_ARCHIVE)
		has = view_has_role(account, MB_ROLE_ARCHIVE);
	if (!has) {
		if (action == ML_ACTION_ARCHIVE)
			ml_view_notice(view, "This account has no Archive folder.", now_us);
		else
			ml_view_notice(view, "This account has no Trash folder.", now_us);
		return;
	}

	/* Queued for the window; nothing is shown after it. */
	view_request(view, action, view->selected);
	ml_log("REQUEST action=%s message=%ld", view_action_name(action), view->selected);
	view->selected = -1;
	view->opened = 0;
}

/* Tells whether the message shown can be archived or deleted (the tool is drawn then). */
static int
view_offers(
	const struct ml_view *view,
	unsigned action)
{
	const struct ml_shown *account;
	const struct ml_place *place;
	unsigned role;
	int has;

	/* By hand every folder offers both. */
	if (view->online[0] == '\0')
		return 1;

	/* The account and its folder shown. */
	account = view_account(view);
	if (account == NULL)
		return 0;
	place = view_place_of(account, view->stream);
	role = MB_ROLE_NONE;
	if (place != NULL)
		role = place->role;

	/* Archive: with an Archive folder, outside it, the sent messages and the drafts. */
	if (action == ML_ACTION_ARCHIVE) {
		if (role == MB_ROLE_ARCHIVE || role == MB_ROLE_SENT || role == MB_ROLE_DRAFTS)
			return 0;
		has = view_has_role(account, MB_ROLE_ARCHIVE);
		return has;
	}

	/* Delete: for good in the trash where the service can, else with a Trash folder. */
	if (role == MB_ROLE_TRASH) {
		if ((account->can & MB_CAN_REMOVE) != 0U)
			return 1;
		return 0;
	}
	has = view_has_role(account, MB_ROLE_TRASH);
	return has;
}

/* Tells whether an account has a folder that plays a part. */
static int
view_has_role(
	const struct ml_shown *account,
	unsigned role)
{
	size_t index;

	/* Each folder. */
	for (index = 0; index < account->place_count; index++) {
		if (account->places[index].role == role)
			return 1;
	}

	return 0;
}

/* Names a move's action for the log. */
static const char *
view_action_name(
	unsigned action)
{
	/* The archive. */
	if (action == ML_ACTION_ARCHIVE)
		return "archive";

	/* The trash. */
	return "delete";
}

/* Tells whether message a is newer than b (by date, then by the order they came). */
static int
view_newer(
	const struct ml_message *messages,
	size_t a,
	size_t b)
{
	/* A later date. */
	if (messages[a].date != messages[b].date) {
		if (messages[a].date > messages[b].date)
			return 1;
		return 0;
	}

	/* The same date: the later one kept. */
	if (a > b)
		return 1;
	return 0;
}

/*
 * Draws the form of a new account: its fields, Sign In, Back to the page of
 * the services, the status, and whether the browser may fill in sign-in
 * codes from Mail.  The form of an account edited has Save, Cancel and
 * Remove Account.
 */
static void
view_setup(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	static const char *const labels[] = { "Your name", "Email", "Password", "IMAP server", "SMTP server" };
	static const char *const hints[] = { "Alex Example", "alex@example.net", "", "imap.example.net (993)", "smtp.example.net (465 or :587)" };
	struct kl_field *fields[5];
	struct kl_rect field;
	struct kl_rect button;
	int no_account;
	const char *title;
	const char *done;
	const char *line;
	const char *words;
	int column;
	int measured;
	int done_left;
	int clicked;
	int width;
	int on;
	int x;
	int y;
	int i;

	/* The form's title and its main button: a new account's, or an account edited. */
	title = "Add an Account";
	done = "Sign In";
	if (view->editing >= 0) {
		title = "Edit Account";
		done = "Save";
	}
	words = kl_tr(title);

	/* The title and what the form is for. */
	width = area->width - 2 * ML_VIEW_PAD;
	if (width > 560)
		width = 560;
	x = area->x + (area->width - width) / 2;
	y = area->y + 60;
	(void)kl_text_draw(style->text, style->canvas, x, y, words, strlen(words), 22U, 1, style->theme->text);
	line = kl_tr(view_setup_hint(view));
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 26, line, ML_VIEW_TEXT_SMALL, 0, width, style->theme->text_secondary);
	y += 52;

	/* The fields, a label each. */
	fields[0] = &view->setup_name;
	fields[1] = &view->setup_address;
	fields[2] = &view->setup_password;
	fields[3] = &view->setup_imap;
	fields[4] = &view->setup_smtp;

	/* The labels' column is as wide as the longest label, within half the form. */
	column = 120;
	for (i = 0; i < 5; i++) {
		words = kl_tr(labels[i]);
		measured = kl_text_width(style->text, words, strlen(words), ML_VIEW_TEXT_BODY - 1U, 0) + 14;
		if (measured > column)
			column = measured;
	}
	if (column > width / 2)
		column = width / 2;
	for (i = 0; i < 5; i++) {
		words = kl_tr(labels[i]);
		(void)kl_text_draw(style->text, style->canvas, x, y + 21, words, strlen(words), ML_VIEW_TEXT_BODY - 1U, 0, style->theme->text_secondary);
		field.x = x + column;
		field.y = y;
		field.width = width - column;
		field.height = 32;
		(void)kl_field(ui, style, ML_ID_SETUP + (uint32_t)i, &field, fields[i], hints[i]);
		y += 42;
	}

	/* Sign In, with Cancel for an account edited, or Back to the services for a new one. */
	y += 8;
	button.width = view_button_width(style, done, 110);
	button.height = 34;
	button.x = x + width - button.width;
	button.y = y;
	done_left = button.x;
	clicked = kl_button(ui, style, ML_ID_SIGN_IN, &button, kl_tr(done), KL_BUTTON_PRIMARY);
	if (clicked)
		ml_view_action(view, ML_ACTION_SIGN_IN, now_us);
	no_account = view_no_account(view);
	if (view->editing >= 0 && !no_account) {
		button.width = view_button_width(style, "Cancel", 110);
		button.x = done_left - button.width - 8;
		clicked = kl_button(ui, style, ML_ID_SETUP_CANCEL, &button, kl_tr("Cancel"), 0U);
		if (clicked)
			ml_view_action(view, ML_ACTION_CANCEL, now_us);
	}

	/* A new account's form goes back to the services, keeping what was written. */
	if (view->editing < 0) {
		button.x = x;
		button.width = view_button_width(style, "Back", 110);
		clicked = kl_button(ui, style, ML_ID_SETUP_CANCEL, &button, kl_tr("Back"), 0U);
		if (clicked) {
			view->choosing = 1;
			view->choice = -1;
		}
	}

	/* An account edited can be removed, at the left (asked first). */
	if (view->editing >= 0) {
		button.x = x;
		button.width = view_button_width(style, "Remove Account", 150);
		clicked = kl_button(ui, style, ML_ID_REMOVE, &button, kl_tr("Remove Account"), KL_BUTTON_DANGER);
		if (clicked)
			ml_view_action(view, ML_ACTION_ASK_REMOVE, now_us);
		y += 44;
	}

	/* What the last try said. */
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 22, kl_tr(view->status), ML_VIEW_TEXT_SMALL, 0, width - 240, style->theme->text_secondary);
	y += 70;

	/* The browser and the sign-in codes (the desktop's setting). */
	words = kl_tr("Sign-in codes");
	(void)kl_text_draw(style->text, style->canvas, x, y + 4, words, strlen(words), ML_VIEW_TEXT_NAME, 1, style->theme->text);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 24, kl_tr("Let Browser fill in sign-in codes from the mail that comes in."), ML_VIEW_TEXT_SMALL, 0, width - 70, style->theme->text_secondary);
	on = view->codes_allowed;
	clicked = kl_switch(ui, style, ML_ID_CODES, x + width - 52, y - 4, &on, 0U);
	if (clicked) {
		view->codes_allowed = on;
		view_request(view, ML_ACTION_CODES, -1);
		ml_log("CODES allowed=%d", on);
	}
}

/*
 * Tells whether the page of the services shows: a new account chosen, or no
 * account.
 */
int
ml_view_services_shown(
	const struct ml_view *view)
{
	int no_account;

	/* The form, or nothing of a new account. */
	if (!view->choosing)
		return 0;

	/* Asked for with Add Account. */
	if (view->adding)
		return 1;

	/* Or there is no account. */
	no_account = view_no_account(view);
	return no_account;
}

/*
 * Asks the window to add an account of a service in Settings.
 */
void
ml_view_ask_service(
	struct ml_view *view,
	unsigned service)
{
	/* The window starts Settings on that service. */
	view_request(view, ML_ACTION_ADD_SERVICE, (long)service);
	ml_log("REQUEST action=add-service service=%u", service);
}

/*
 * Asks a question over the window (ML_QUESTION_*), in place of one asked
 * before; ml_view_question draws it until it is answered.
 */
void
ml_view_ask(
	struct ml_view *view,
	unsigned question,
	const char *title,
	const char *body)
{
	/* The question and its words. */
	view->question = question;
	view->question_deliberate = 0;
	(void)snprintf(view->question_title, sizeof(view->question_title), "%s", kl_tr(title));
	(void)snprintf(view->question_body, sizeof(view->question_body), "%s", kl_tr(body));

	/* And the side it was asked on; a message's key is the caller's. */
	(void)snprintf(view->question_online, sizeof(view->question_online), "%s", view->online);
	(void)snprintf(view->question_stream, sizeof(view->question_stream), "%s", view->stream);
	view->question_key[0] = '\0';
	ml_log("QUESTION kind=%u", question);
}

/*
 * Draws the question asked over a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end of the question's own input, and takes its
 * answer: the window gets it as a request (ML_ACTION_TRUST, or
 * ML_ACTION_REMOVE_ACCOUNT, _REMOVE_MESSAGE or _DROP_REFUSED when it is
 * confirmed).
 */
void
ml_view_question(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	static const char *const trust_labels[] = { "Trust", "Cancel" };
	static const char *const remove_labels[] = { "Remove", "Cancel" };
	static const char *const delete_labels[] = { "Delete", "Cancel" };
	static const char *const refused_labels[] = { "OK" };
	static const char *const twice_labels[] = { "Send Again Although It May Arrive Twice", "Cancel" };
	static const char *const discard_labels[] = { "Discard", "Cancel" };
	const struct mr_send *send;
	const char *const *labels;
	const char *words[2];
	const struct ml_message *messages;
	size_t count;
	int label_count;
	int i;
	int differs;
	struct kl_rect area;
	unsigned question;
	long trusted;
	int answer;

	/* No question. */
	if (view->question == ML_QUESTION_NONE)
		return;

	/* The details are a card of their own: their words are long. */
	if (view->question == ML_QUESTION_DETAILS) {
		view_details(view, ui, style, width, height);
		return;
	}

	/* Its buttons. */
	labels = trust_labels;
	label_count = 2;
	if (view->question == ML_QUESTION_REMOVE)
		labels = remove_labels;
	if (view->question == ML_QUESTION_REMOVE_MESSAGE || view->question == ML_QUESTION_DELETE_DRAFT)
		labels = delete_labels;
	if (view->question == ML_QUESTION_REFUSED) {
		labels = refused_labels;
		label_count = 1;
	}
	if (view->question == ML_QUESTION_TWICE)
		labels = twice_labels;
	if (view->question == ML_QUESTION_DISCARD)
		labels = discard_labels;

	/* Over the whole window. */
	area.x = 0;
	area.y = 0;
	area.width = width;
	area.height = height;
	for (i = 0; i < label_count; i++)
		words[i] = kl_tr(labels[i]);
	answer = kl_dialog(ui, style, ML_ID_DIALOG, &area, view->question_title, view->question_body, words, label_count);
	if (answer < 0)
		return;

	/* Answered: the question goes. */
	question = view->question;
	view->question = ML_QUESTION_NONE;
	ml_log("ANSWER kind=%u choice=%d", question, answer);

	/* A certificate: trusted (the first button) or not, for the window. */
	if (question == ML_QUESTION_TRUST) {
		trusted = 0;
		if (answer == 0)
			trusted = 1;
		view_request(view, ML_ACTION_TRUST, trusted);
		return;
	}

	/* An account: removed when the user said so. */
	if (question == ML_QUESTION_REMOVE && answer == 0)
		view_request(view, ML_ACTION_REMOVE_ACCOUNT, view->editing);

	/* The draft being written, when it is still the one asked about. */
	differs = 1;
	if (question == ML_QUESTION_DELETE_DRAFT && answer == 0)
		differs = strcmp(view->writing.draft.uuid, view->question_key);
	if (differs == 0) {
		ml_view_action(view, ML_ACTION_DELETE_DRAFT, now_us);
		return;
	}

	/* A message of the Outbox: as it is when the button is pressed, else nothing is done. */
	send = NULL;
	if ((question == ML_QUESTION_TWICE || question == ML_QUESTION_DISCARD) && answer == 0)
		send = view_question_send(view);
	if (question == ML_QUESTION_TWICE && send != NULL) {
		differs = strcmp(send->word, "unknown");
		if (send->state == MR_SEND_BLOCKED && differs == 0)
			view_answered(view, ML_ACTION_SEND_TWICE);
	}
	if (question == ML_QUESTION_DISCARD && send != NULL)
		view_answered(view, ML_ACTION_SEND_DISCARD);

	/* The refused changes: seen, and discarded. */
	if (question == ML_QUESTION_REFUSED && answer == 0)
		view_answered(view, ML_ACTION_DROP_REFUSED);

	/* A message deleted for good: that one, wherever the list has it now. */
	if (question != ML_QUESTION_REMOVE_MESSAGE || answer != 0)
		return;
	view_answered(view, ML_ACTION_REMOVE_MESSAGE);
	messages = ml_messages(&count);
	if (view->selected < 0 || (size_t)view->selected >= count || messages[view->selected].key == NULL)
		return;
	differs = strcmp(messages[view->selected].key, view->question_key);
	if (differs == 0) {
		view->selected = -1;
		view->opened = 0;
	}
}

/*
 * Shows a notice for a while.
 */
void
ml_view_notice(
	struct ml_view *view,
	const char *message,
	uint64_t now_us)
{
	/* The words, in the window's language, and until when. */
	(void)snprintf(view->notice, sizeof(view->notice), "%s", kl_tr(message));
	view->notice_until = now_us + ML_VIEW_NOTICE_US;
}

/*
 * Takes the oldest request the view queued: 1 with it, 0 when none waits.
 */
int
ml_view_take_request(
	struct ml_view *view,
	struct ml_request *request)
{
	size_t index;

	/* None. */
	if (view->request_count == 0U)
		return 0;

	/* The first, the rest moved up. */
	*request = view->requests[0];
	for (index = 1; index < view->request_count; index++)
		view->requests[index - 1U] = view->requests[index];
	view->request_count--;
	return 1;
}

/* Draws a paper clip in a square of size from (x, y): a long loop and the inner wire up its middle. */
static void
view_clip(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	kl_color color)
{
	float width;
	float left;

	/* The loop, as tall as the square and half as wide, round at both ends. */
	width = 0.5f * size;
	left = x + 0.25f * size;
	kl_canvas_round_border(canvas, left, y, width, size, 0.5f * width, 1.5f, color);

	/* The inner wire, from near the bottom up to two thirds. */
	kl_canvas_line(canvas, left + 0.5f * width, y + 0.30f * size, left + 0.5f * width, y + 0.78f * size, 1.5f, color);
}

/* Opens the form with the account shown, its settings in the fields. */
static void
view_edit(
	struct ml_view *view)
{
	const struct ml_account_config *accounts;
	char server[ML_TEXT_MAX + 16U];
	size_t count;

	/* An account of the resident is changed in Settings, not here. */
	if (view->online[0] != '\0')
		return;

	/* An account to edit. */
	accounts = ml_accounts(&count);
	if (view->account < 0 || (size_t)view->account >= count)
		return;

	/* What was being written is kept first. */
	(void)ml_view_writing_leave(view);

	/* Its name, address and password. */
	kl_field_set(&view->setup_name, accounts[view->account].name);
	kl_field_set(&view->setup_address, accounts[view->account].address);
	kl_field_set(&view->setup_password, accounts[view->account].password);

	/* Its servers, as "host:port". */
	view_server_text(&accounts[view->account].imap, server, sizeof(server));
	kl_field_set(&view->setup_imap, server);
	view_server_text(&accounts[view->account].smtp, server, sizeof(server));
	kl_field_set(&view->setup_smtp, server);

	/* The form shows it. */
	view->editing = view->account;
	view->adding = 1;
	view->choosing = 0;
	view->opened = 1;
	view->status[0] = '\0';
	ml_log("SETUP open edit=%d", view->editing);
}

/* Writes a server as "host:port", as the form takes it. */
static void
view_server_text(
	const struct ml_server *server,
	char *text,
	size_t size)
{
	/* The host and its port. */
	(void)snprintf(text, size, "%s:%u", server->host, server->port);
}

/* Empties the form's fields (an account's password goes from them). */
static void
view_setup_clear(
	struct ml_view *view)
{
	/* Each field. */
	kl_field_set(&view->setup_name, "");
	kl_field_set(&view->setup_address, "");
	kl_field_set(&view->setup_password, "");
	kl_field_set(&view->setup_imap, "");
	kl_field_set(&view->setup_smtp, "");
}

/* Tells whether there is no account at all, by hand or of the resident. */
static int
view_no_account(
	const struct ml_view *view)
{
	size_t hand_count;
	size_t online_count;

	/* Not said while the resident's accounts are not yet known. */
	if (view->looking)
		return 0;

	/* Either kind. */
	(void)ml_accounts(&hand_count);
	online_count = ml_online_count();
	if (hand_count == 0U && online_count == 0U)
		return 1;

	/* There is one. */
	return 0;
}

/*
 * Gives the line under the form's title: for a new account whose address is
 * of a service the page offers, the row to choose; for another of iCloud's,
 * the password it takes; else what the form is for.
 */
static const char *
view_setup_hint(
	const struct ml_view *view)
{
	static const struct {
		const char *domain;
		unsigned service;
		const char *words;
	} domains[] = {
		{ "outlook.com", KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "For this address, go back and choose Microsoft Account." },
		{ "hotmail.com", KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "For this address, go back and choose Microsoft Account." },
		{ "live.com", KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "For this address, go back and choose Microsoft Account." },
		{ "msn.com", KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "For this address, go back and choose Microsoft Account." },
		{ "gmail.com", KL_ONLINE_SERVICE_GOOGLE, "For this address, go back and choose Google Account." },
		{ "googlemail.com", KL_ONLINE_SERVICE_GOOGLE, "For this address, go back and choose Google Account." },
		{ "icloud.com", KL_ONLINE_SERVICE_APPLE, "For this address, go back and choose Apple Account." },
		{ "me.com", KL_ONLINE_SERVICE_APPLE, "For this address, go back and choose Apple Account." },
		{ "mac.com", KL_ONLINE_SERVICE_APPLE, "For this address, go back and choose Apple Account." }
	};
	const char *at;
	size_t index;
	int differs;
	int offered;

	/* The domain of a new account's address, after its last @. */
	at = NULL;
	if (view->editing < 0)
		at = strrchr(view->setup_address.text, '@');

	/* A domain of a service whose row the page has. */
	if (at != NULL) {
		for (index = 0; index < sizeof(domains) / sizeof(domains[0]); index++) {
			differs = strcasecmp(at + 1, domains[index].domain);
			if (differs != 0)
				continue;
			offered = ml_services_has(view, domains[index].service);
			if (offered)
				return domains[index].words;
			if (domains[index].service == KL_ONLINE_SERVICE_APPLE)
				return "With iCloud, use an app-specific password made at account.apple.com.";
		}
	}

	/* The usual words. */
	return "Mail reads with IMAP and sends with SMTP. With Gmail, use an app password.";
}

/* Gives the account of the resident that is shown; NULL on the side by hand or when it is gone. */
static const struct ml_shown *
view_account(
	const struct ml_view *view)
{
	const struct ml_shown *account;
	size_t count;
	size_t index;
	int differs;

	/* The side by hand. */
	if (view->online[0] == '\0')
		return NULL;

	/* The account of the id shown. */
	count = ml_online_count();
	for (index = 0; index < count; index++) {
		account = ml_online(index);
		differs = strcmp(account->id, view->online);
		if (differs == 0)
			return account;
	}

	/* Gone. */
	return NULL;
}

/* Gives an account's folder of a stream; NULL when it has none. */
static const struct ml_place *
view_place_of(
	const struct ml_shown *account,
	const char *stream)
{
	size_t index;
	int differs;

	/* No account. */
	if (account == NULL)
		return NULL;

	/* Each folder. */
	for (index = 0; index < account->place_count; index++) {
		differs = strcmp(account->places[index].stream, stream);
		if (differs == 0)
			return &account->places[index];
	}

	/* Not one of them. */
	return NULL;
}

/* Gives the stream of an account's inbox; "" while it has none. */
static const char *
view_inbox(
	const struct ml_shown *account)
{
	size_t index;

	/* The folder that plays the inbox. */
	for (index = 0; index < account->place_count; index++) {
		if (account->places[index].role == MB_ROLE_INBOX)
			return account->places[index].stream;
	}

	/* None yet. */
	return "";
}

/*
 * Keeps the place shown right as the accounts of the resident come and go:
 * a gone account gives way to the first inbox, a folder that came after its
 * account or one that went is replaced by the inbox.
 */
static void
view_follow(
	struct ml_view *view)
{
	const struct ml_shown *account;
	const struct ml_place *place;
	const char *inbox;
	size_t hand_count;
	size_t online_count;
	int differs;

	/* How many of each kind there are. */
	(void)ml_accounts(&hand_count);
	online_count = ml_online_count();

	/* By hand with no account there: the resident's first. */
	if (view->online[0] == '\0') {
		if (hand_count == 0U && online_count != 0U)
			view_first_online(view);
		return;
	}

	/* The account shown is there: its inbox when the folder shown is not one of its. */
	account = view_account(view);
	if (account != NULL) {
		place = view_place_of(account, view->stream);
		if (place != NULL)
			return;
		inbox = view_inbox(account);
		differs = strcmp(inbox, view->stream);
		if (differs != 0 && inbox[0] != '\0')
			view_place(view, account->id, inbox);
		return;
	}

	/* Gone: the first account's inbox by hand, else the resident's first. */
	if (hand_count == 0U && online_count != 0U) {
		view_first_online(view);
		return;
	}

	/* The inbox by hand, from its top. */
	view_to_hand(view);
	view->account = 0;
	view->folder = ML_INBOX;
	view->selected = -1;
	kl_scroll_move_to(&view->list_scroll, 0.0, 0.0, 0, 0U);
}

/* Shows the inbox of the first account of the resident. */
static void
view_first_online(
	struct ml_view *view)
{
	const struct ml_shown *account;
	const char *inbox;

	/* The first account and its inbox. */
	account = ml_online(0U);
	inbox = view_inbox(account);
	view_place(view, account->id, inbox);
}

/* Goes back to the side of the accounts by hand. */
static void
view_to_hand(
	struct ml_view *view)
{
	/* No account of the resident, and the store's own side. */
	view->online[0] = '\0';
	view->stream[0] = '\0';
	ml_online_choose("", "");
}

/*
 * Shows a folder of an account of the resident: from its top, nothing
 * chosen, and the window told so that its mail is read.
 */
void
ml_view_place(
	struct ml_view *view,
	const char *id,
	const char *stream)
{
	/* What was being written is kept first. */
	(void)ml_view_writing_leave(view);
	view_place(view, id, stream);
}

/*
 * Shows a folder of an account of the resident, from its top, with no message
 * chosen; what is being written stays (the place follows the accounts).
 */
static void
view_place(
	struct ml_view *view,
	const char *id,
	const char *stream)
{
	const struct ml_shown *account;
	const struct ml_place *place;
	unsigned role;

	/* The place, and the store's side. */
	(void)snprintf(view->online, sizeof(view->online), "%s", id);
	(void)snprintf(view->stream, sizeof(view->stream), "%s", stream);
	ml_online_choose(view->online, view->stream);

	/* From its top, with no message chosen. */
	view->selected = -1;
	kl_scroll_move_to(&view->list_scroll, 0.0, 0.0, 0, 0U);
	view_request(view, ML_ACTION_PLACE, -1);

	/* Only the part it plays is told (no names). */
	role = 0U;
	account = view_account(view);
	place = view_place_of(account, view->stream);
	if (place != NULL)
		role = place->role;
	ml_log("PLACE role=%u", role);
}

/* Tells whether the account shown allows a right (ML_ALLOW_*); those by hand allow every one. */
static int
view_allowed(
	const struct ml_view *view,
	unsigned right)
{
	const struct ml_shown *account;

	/* By hand. */
	if (view->online[0] == '\0')
		return 1;

	/* The resident's account says. */
	account = view_account(view);
	if (account != NULL && (account->allowed & right) != 0U)
		return 1;

	/* Not this one. */
	return 0;
}

/* Tells whether an action may be done on the account shown. */
static int
view_action_allowed(
	const struct ml_view *view,
	unsigned action)
{
	int allowed;

	/* Writing needs the right to send, moving the right to change. */
	allowed = 1;
	switch (action) {
	case ML_ACTION_NEW:
	case ML_ACTION_REPLY:
	case ML_ACTION_REPLY_ALL:
	case ML_ACTION_FORWARD:
		allowed = view_allowed(view, ML_ALLOW_SEND);
		break;
	case ML_ACTION_ARCHIVE:
	case ML_ACTION_DELETE:
		allowed = view_allowed(view, ML_ALLOW_CHANGE);
		break;
	default:
		break;
	}

	/* What was found. */
	return allowed;
}

/* Tells whether the folder shown of the resident is still on its way. */
static int
view_waiting(
	const struct ml_view *view)
{
	const struct ml_shown *account;
	int differs;

	/* By hand nothing is waited for here. */
	if (view->online[0] == '\0')
		return 0;

	/* No account, or no folder yet. */
	account = view_account(view);
	if (account == NULL || view->stream[0] == '\0')
		return 1;

	/* The messages given are of another folder. */
	differs = strcmp(account->stream, view->stream);
	if (differs != 0)
		return 1;

	/* They are there. */
	return 0;
}

/* Tells whether the folder shown of the resident holds what the user sent or wrote. */
static int
view_outgoing(
	const struct ml_view *view)
{
	const struct ml_shown *account;
	const struct ml_place *place;

	/* The folder of the resident. */
	account = view_account(view);
	place = view_place_of(account, view->stream);
	if (place == NULL)
		return 0;

	/* Sent or Drafts. */
	if (place->role == MB_ROLE_SENT || place->role == MB_ROLE_DRAFTS)
		return 1;
	return 0;
}

/* Tells whether a message's words are there to show (those by hand always are). */
static int
view_body_there(
	const struct ml_message *message)
{
	/* By hand. */
	if (message->key == NULL)
		return 1;

	/* The resident's: the body, or its words alone. */
	if (message->body_state == MB_BODY_THERE || message->body_state == MB_BODY_TEXT)
		return 1;
	return 0;
}

/*
 * Tells whether the search's words are in a message: in its sender or
 * subject, then for one by hand in its words, for one of the resident in
 * its preview, its sender's address or its receivers.
 */
static int
view_matches(
	const struct ml_message *message,
	const char *part)
{
	int held;

	/* The sender and the subject. */
	held = view_contains(message->from_name, part);
	if (!held)
		held = view_contains(message->subject, part);
	if (held)
		return 1;

	/* By hand: the words. */
	if (message->key == NULL) {
		held = view_contains(message->body, part);
		return held;
	}

	/* The resident's: the preview, the address and the receivers. */
	held = view_contains(message->preview, part);
	if (!held)
		held = view_contains(message->from_address, part);
	if (!held)
		held = view_contains(message->to, part);
	return held;
}

/* Opens a message of the resident: marked read when that may be done, its body asked for when not there. */
static void
view_open_online(
	struct ml_view *view,
	struct ml_message *message,
	long index)
{
	int can_change;

	/* Read only where it can be told to the service. */
	can_change = view_allowed(view, ML_ALLOW_CHANGE);
	if (can_change && (message->flags & ML_UNREAD) != 0U) {
		message->flags &= ~ML_UNREAD;
		view_request(view, ML_ACTION_SEEN, index);
	}

	/* The body, when only the preview or the words are there. */
	if (message->body_state == MB_BODY_NOT_ASKED || message->body_state == MB_BODY_TEXT)
		view_request(view, ML_ACTION_BODY, index);
}

/*
 * Draws one account of the resident in the folders' pane: its name and
 * address, the folders that play a part, and the others folded under
 * "Other Folders".  Reports where the next account starts.
 */
static int
view_online_places(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	const struct kl_rect *viewport,
	size_t index,
	int y,
	uint64_t now_us)
{
	const struct ml_shown *account;
	const struct ml_place *place;
	const char *words;
	enum kl_icon icon;
	uint64_t fold;
	long unread;
	size_t others;
	size_t at;
	int current;
	int clicked;
	int shown;
	int differs;

	/* The account's name, and its address under it. */
	account = ml_online(index);
	y = kl_sidebar_section(style, area->x + 8, y, area->width - 16, kl_tr(account->name));
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + 16, y + 4, account->address, 11U, 0, area->width - 32, style->theme->text_faint);
	y += 14;

	/* Where the folders of no part start, and how many of them are unread. */
	others = 0;
	while (others < account->place_count && account->places[others].role != MB_ROLE_NONE)
		others++;
	unread = 0;
	for (at = others; at < account->place_count; at++) {
		if (account->places[at].unread > 0)
			unread += account->places[at].unread;
	}

	/* The accounts' bit of the fold (at most 64 accounts). */
	fold = (uint64_t)1 << (index % ML_ONLINE_MAX);
	shown = 0;
	if ((view->unfolded & fold) != 0U)
		shown = 1;

	/* Each folder, the fold's row standing before those of no part. */
	for (at = 0; at < account->place_count; at++) {
		if (at == others) {
			clicked = view_place_row(ui, style, area, viewport, (uint32_t)(index * ML_VIEW_PLACE_ROWS + account->place_count), y, 0U, KL_ICON_DISCLOSURE, kl_tr("Other Folders"), unread, 0);
			y += 32;
			if (clicked) {
				view->unfolded ^= fold;
				ml_log("FOLD account=%zu", index);
			}

			/* Folded: the rest do not show. */
			if (!shown)
				break;
		}

		/* The icon of the folder's part. */
		place = &account->places[at];
		icon = KL_ICON_FOLDER_LINE;
		if (place->role >= MB_ROLE_INBOX && place->role <= MB_ROLE_TRASH)
			icon = view_folder_icons[place->role - MB_ROLE_INBOX];
		if (place->role == ML_ROLE_OUTBOX)
			icon = KL_ICON_UP;

		/* The row, lit when it is the folder shown. */
		current = 0;
		differs = strcmp(view->online, account->id);
		if (differs == 0)
			differs = strcmp(view->stream, place->stream);
		if (differs == 0)
			current = 1;
		words = view_folder_words(place->role, place->name);
		clicked = view_place_row(ui, style, area, viewport, (uint32_t)(index * ML_VIEW_PLACE_ROWS + at), y, place->depth, icon, words, place->unread, current);
		y += 32;

		/* Clicked: the folder shown. */
		if (clicked) {
			ml_view_place(view, account->id, place->stream);
			kl_scroll_move_to(&view->list_scroll, 0.0, 0.0, 0, now_us);
		}
	}

	/* Space before the next account. */
	return y + 10;
}

/* Draws one folder's row of the resident with its unread count; 1 when it was clicked. */
static int
view_place_row(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	const struct kl_rect *viewport,
	uint32_t id_index,
	int y,
	unsigned depth,
	enum kl_icon icon,
	const char *label,
	long unread,
	int current)
{
	struct kl_rect row;
	char count_text[24];
	char cut[ML_TEXT_MAX];
	int count_width;
	int room;
	int clicked;

	/* Further in for each folder it is in. */
	row.x = area->x + 8 + (int)depth * ML_VIEW_INDENT;
	row.y = y;
	row.width = area->width - 16 - (int)depth * ML_VIEW_INDENT;
	row.height = 30;

	/* A row not wholly in the viewport is neither drawn nor pressed. */
	if (row.y < viewport->y || row.y + row.height > viewport->y + viewport->height)
		return 0;

	/* The count of unread messages, and the room it leaves the name. */
	count_text[0] = '\0';
	count_width = 0;
	room = row.width - 44;
	if (unread > 0) {
		(void)snprintf(count_text, sizeof(count_text), "%ld", unread);
		count_width = kl_text_width(style->text, count_text, strlen(count_text), ML_VIEW_TEXT_SMALL, 1);
		room -= count_width + 6;
	}

	/* The name cut to it. */
	(void)kl_text_fit(style->text, label, ML_VIEW_TEXT_NAME, current, room, cut, sizeof(cut));
	clicked = kl_sidebar_item(ui, style, ML_ID_PLACE, id_index, &row, icon, cut, current);

	/* The count at the right. */
	if (count_text[0] != '\0')
		(void)kl_text_draw(style->text, style->canvas, row.x + row.width - 10 - count_width, row.y + 20, count_text, strlen(count_text), ML_VIEW_TEXT_SMALL, 1, style->theme->accent);

	/* Succeeded: whether it was pressed. */
	return clicked;
}

/*
 * Draws what stands under the preview of a body not there yet: that it is
 * being got, or why it could not be, with a button that asks again.
 */
static void
view_pending_body(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct ml_message *message,
	const struct kl_rect *body,
	int x,
	int y,
	int width)
{
	const struct ol_word *word;
	const char *reason;
	struct kl_ui *input;
	struct kl_rect button;
	int clicked;

	/* A line under the preview. */
	y += 24;
	if (message->body_state != MB_BODY_FAILED) {
		(void)kl_text_draw_fit(style->text, style->canvas, x, y, kl_tr("Getting the message..."), ML_VIEW_TEXT_BODY, 0, width, style->theme->text_secondary);
		return;
	}

	/* Why it could not be got. */
	reason = "";
	if (message->body_reason != NULL)
		reason = message->body_reason;
	word = ol_word_find(reason);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y, kl_tr(word->reason), ML_VIEW_TEXT_BODY, 0, width, style->theme->text_secondary);

	/* Try Again, pressed only while it is wholly in view. */
	button.x = x;
	button.y = y + 14;
	button.width = kl_button_width(style, kl_tr("Try Again"));
	button.height = 32;
	input = ui;
	if (button.y < body->y || button.y + button.height > body->y + body->height)
		input = NULL;
	clicked = kl_button(input, style, ML_ID_RETRY, &button, kl_tr("Try Again"), 0U);
	if (clicked)
		view_request(view, ML_ACTION_BODY, view->selected);
}

/* The message of the Outbox a row is, of the account shown; NULL for any other. */
static const struct mr_send *
view_send_of(
	const struct ml_view *view,
	const struct ml_message *message)
{
	const struct ml_shown *account;
	const struct mr_send *send;
	int differs;

	/* A row of the Outbox is named "s/" and its uuid. */
	if (view->online[0] == '\0' || message->key == NULL)
		return NULL;
	differs = strncmp(message->key, "s/", 2U);
	if (differs != 0)
		return NULL;
	account = view_account(view);
	if (account == NULL)
		return NULL;
	send = ml_send_find(account, message->key + 2);

	/* It, or nothing when it went. */
	return send;
}

/* The message of the Outbox the question asked is about, as it is now; NULL when it went. */
static const struct mr_send *
view_question_send(
	const struct ml_view *view)
{
	const struct ml_shown *account;
	const struct mr_send *send;
	size_t count;
	size_t index;
	int differs;

	count = ml_online_count();
	for (index = 0U; index < count; index++) {
		account = ml_online(index);
		differs = strcmp(account->id, view->question_online);
		if (differs != 0)
			continue;
		send = ml_send_find(account, view->question_key);
		return send;
	}

	/* The account went. */
	return NULL;
}

/* Whether the message chosen is one of the Outbox. */
static int
view_selected_send(
	const struct ml_view *view)
{
	const struct ml_message *messages;
	const struct mr_send *send;
	size_t count;

	messages = ml_messages(&count);
	if (view->selected < 0 || (size_t)view->selected >= count)
		return 0;
	send = view_send_of(view, &messages[view->selected]);
	if (send == NULL)
		return 0;

	return 1;
}

/*
 * Draws, or with draw 0 only measures, what stands over a message of the
 * Outbox: why it was not sent or where it is, what Check Sent Mail found,
 * and its buttons, in as many rows as the width needs.  Returns its height.
 */
static int
view_send_top(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct mr_send *send,
	const struct ml_message *message,
	const struct kl_rect *body,
	int x,
	int y,
	int width,
	int draw)
{
	struct view_send_button buttons[VIEW_SEND_BUTTONS];
	const char *reason;
	const char *next;
	const char *label;
	struct kl_ui *input;
	struct kl_rect button;
	size_t count;
	size_t at;
	int differs;
	int clicked;
	int height;
	int left;

	/* That nothing is being done now. */
	height = 0;
	if (view->resident_away)
		height += view_words(style, kl_tr("Mail is not being updated right now."), x, y, width, ML_VIEW_TEXT_BODY, style->theme->text_secondary, draw) + 4;

	/* Why it waits for the user, or where it is. */
	ml_send_reason(send, &reason, &next);
	reason = kl_tr(reason);
	next = kl_tr(next);
	if (send->state == MR_SEND_BLOCKED) {
		height += view_words(style, reason, x, y + height, width, ML_VIEW_TEXT_BODY, style->theme->danger, draw);
		height += view_words(style, next, x, y + height, width, ML_VIEW_TEXT_BODY, style->theme->text_secondary, draw);
	} else {
		height += view_words(style, kl_tr(message->preview), x, y + height, width, ML_VIEW_TEXT_BODY, style->theme->text, draw);
		if (send->state == MR_SEND_WAITS && send->word[0] != '\0')
			height += view_words(style, next, x, y + height, width, ML_VIEW_TEXT_BODY, style->theme->text_secondary, draw);
	}

	/* What Check Sent Mail found of it. */
	differs = strcmp(view->checked_uuid, send->uuid);
	if (differs == 0 && view->checked[0] != '\0')
		height += view_words(style, kl_tr(view->checked), x, y + height, width, ML_VIEW_TEXT_BODY, style->theme->text_secondary, draw);
	height += 10;

	/* The buttons, left to right, a new row when one does not fit. */
	count = view_send_buttons(view, send, buttons);
	left = x;
	for (at = 0U; at < count; at++) {
		label = kl_tr(buttons[at].label);
		button.width = kl_button_width(style, label);
		if (button.width > width)
			button.width = width;
		button.height = 32;
		if (left != x && left + button.width > x + width) {
			left = x;
			height += button.height + 8;
		}
		button.x = left;
		button.y = y + height;
		left += button.width + 8;
		if (!draw)
			continue;

		/* Words where a button was. */
		if (buttons[at].action == 0U) {
			(void)kl_text_draw_fit(style->text, style->canvas, button.x, button.y + 21, label, ML_VIEW_TEXT_BODY, 0, button.width, style->theme->text_secondary);
			continue;
		}

		/* Pressed only while wholly in view. */
		input = ui;
		if (button.y < body->y || button.y + button.height > body->y + body->height)
			input = NULL;
		clicked = kl_button(input, style, buttons[at].id, &button, label, buttons[at].flags);
		if (clicked)
			view_send_press(view, send, buttons[at].action);
	}
	height += 32 + 16;

	/* A line between it and the message. */
	if (draw)
		view_edge(view, style, x - ML_VIEW_PAD, y + height, width + 2 * ML_VIEW_PAD);
	height += 8;

	/* Succeeded: what the message stands under. */
	return height;
}

/* The buttons of a message of the Outbox, as it stands. */
static size_t
view_send_buttons(
	const struct ml_view *view,
	const struct mr_send *send,
	struct view_send_button *buttons)
{
	size_t count;
	size_t at;
	int unknown;
	int checking;
	int differs;

	differs = strcmp(send->word, "unknown");
	unknown = send->state == MR_SEND_BLOCKED && differs == 0;
	differs = strcmp(view->checking, send->uuid);
	checking = differs == 0;
	count = 0U;

	/* The first one tries it again; a message not known to be sent is looked for first. */
	if (checking) {
		buttons[count].label = "Checking...";
		buttons[count].id = 0U;
		buttons[count].action = 0U;
		buttons[count].flags = 0U;
		count++;
	} else if (unknown) {
		buttons[count].label = "Check Sent Mail";
		buttons[count].id = ML_ID_SEND_CHECK;
		buttons[count].action = ML_ACTION_SEND_CHECK;
		buttons[count].flags = KL_BUTTON_PRIMARY;
		count++;
	} else if (send->state == MR_SEND_BLOCKED) {
		buttons[count].label = "Send Again";
		buttons[count].id = ML_ID_SEND_AGAIN;
		buttons[count].action = ML_ACTION_SEND_AGAIN;
		buttons[count].flags = KL_BUTTON_PRIMARY;
		count++;
	}
	if (unknown) {
		buttons[count].label = "Send Again...";
		buttons[count].id = ML_ID_SEND_AGAIN;
		buttons[count].action = ML_ACTION_SEND_TWICE;
		buttons[count].flags = 0U;
		count++;
	}

	/* One that waits for the user can be written further instead. */
	if (send->state == MR_SEND_BLOCKED) {
		buttons[count].label = "Move to Drafts";
		buttons[count].id = ML_ID_SEND_TO_DRAFT;
		buttons[count].action = ML_ACTION_SEND_TO_DRAFT;
		buttons[count].flags = 0U;
		count++;
	}

	/* Every one can be discarded. */
	buttons[count].label = "Discard This Message...";
	buttons[count].id = ML_ID_SEND_DISCARD;
	buttons[count].action = ML_ACTION_SEND_DISCARD;
	buttons[count].flags = 0U;
	count++;

	/* What the service said, of one that waits for the user. */
	if (send->state == MR_SEND_BLOCKED) {
		buttons[count].label = "Details";
		buttons[count].id = ML_ID_SEND_DETAILS;
		buttons[count].action = ML_ACTION_SEND_DETAILS;
		buttons[count].flags = 0U;
		if (send->detail == NULL)
			buttons[count].flags = KL_BUTTON_DISABLED;
		count++;
	}

	/* While the resident is away only the details can be seen. */
	for (at = 0U; view->resident_away && at < count; at++) {
		if (buttons[at].action != ML_ACTION_SEND_DETAILS && buttons[at].action != 0U)
			buttons[at].flags = KL_BUTTON_DISABLED;
	}

	return count;
}

/* Carries out a button of a message of the Outbox; the ones that cannot be taken back ask first. */
static void
view_send_press(
	struct ml_view *view,
	const struct mr_send *send,
	unsigned action)
{
	const char *words;

	switch (action) {
	case ML_ACTION_SEND_CHECK:
	case ML_ACTION_SEND_AGAIN:
	case ML_ACTION_SEND_TO_DRAFT:
		view_send_request(view, action, send->uuid);
		break;
	case ML_ACTION_SEND_TWICE:
		/* No answer is chosen beforehand, and Enter does not give one. */
		ml_view_ask(view, ML_QUESTION_TWICE, "It may arrive twice.", "");
		view->question_deliberate = 1;
		(void)snprintf(view->question_key, sizeof(view->question_key), "%s", send->uuid);
		break;
	case ML_ACTION_SEND_DISCARD:
		words = "It will not be sent, and it is not kept anywhere.";
		if (send->unsure)
			words = "It may have arrived already. It will not be sent, and it is not kept anywhere.";
		ml_view_ask(view, ML_QUESTION_DISCARD, "Discard this message?", words);
		(void)snprintf(view->question_key, sizeof(view->question_key), "%s", send->uuid);
		break;
	case ML_ACTION_SEND_DETAILS:
		/* The lines the reader made, cleaned of what must not be shown; Copy takes the same. */
		if (send->detail == NULL)
			break;
		(void)snprintf(view->details, sizeof(view->details), "%s", send->detail);
		ml_view_ask(view, ML_QUESTION_DETAILS, "Details", "");
		(void)snprintf(view->question_key, sizeof(view->question_key), "%s", send->uuid);
		break;
	default:
		break;
	}
}

/* Queues what was asked of a message of the Outbox of the account shown. */
static void
view_send_request(
	struct ml_view *view,
	unsigned action,
	const char *uuid)
{
	struct ml_request *request;

	/* No room: the user asks again. */
	if (view->request_count == ML_REQUESTS_MAX)
		return;

	request = &view->requests[view->request_count];
	memset(request, 0, sizeof(*request));
	request->action = action;
	request->message = -1;
	(void)snprintf(request->online, sizeof(request->online), "%s", view->online);
	(void)snprintf(request->stream, sizeof(request->stream), "%s", view->stream);
	(void)snprintf(request->key, sizeof(request->key), "%s", uuid);
	view->request_count++;
}

/* Draws the details of a message of the Outbox over the window, with Copy and Close. */
static void
view_details(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	struct kl_rect card;
	struct kl_rect button;
	struct kl_rect words;
	const char *words_title;
	int text_width;
	int text_height;
	int clicked;

	/* The window behind, veiled. */
	kl_canvas_round(style->canvas, 0.0f, 0.0f, (float)width, (float)height, 0.0f, KL_RGBA(0x0f172a, 46));

	/* A card as tall as the words need, within the window. */
	card.width = 480;
	if (card.width > width - 32)
		card.width = width - 32;
	text_width = card.width - 40;
	text_height = view_words(style, view->details, 0, 0, text_width, ML_VIEW_TEXT_SMALL + 1U, style->theme->text, 0);
	card.height = text_height + 124;
	if (card.height > height - 32)
		card.height = height - 32;
	card.x = (width - card.width) / 2;
	card.y = (height - card.height) / 2;
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, style->theme->panel);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 1.0f, style->theme->panel_edge);
	words_title = kl_tr("Details");
	(void)kl_text_draw(style->text, style->canvas, card.x + 20, card.y + 34, words_title, strlen(words_title), 16U, 1, style->theme->text);

	/* The words, cut to the card. */
	words.x = card.x + 20;
	words.y = card.y + 48;
	words.width = text_width;
	words.height = card.height - 108;
	kl_canvas_clip_push(style->canvas, &words);
	(void)view_words(style, view->details, words.x, words.y, text_width, ML_VIEW_TEXT_SMALL + 1U, style->theme->text, 1);
	kl_canvas_clip_pop(style->canvas);

	/* Close at the right, Copy before it. */
	button.width = kl_button_width(style, kl_tr("Close"));
	button.height = 32;
	button.x = card.x + card.width - 20 - button.width;
	button.y = card.y + card.height - 16 - button.height;
	clicked = kl_button(ui, style, ML_ID_DETAILS_CLOSE, &button, kl_tr("Close"), KL_BUTTON_PRIMARY);
	if (clicked)
		view->question = ML_QUESTION_NONE;
	button.x -= kl_button_width(style, kl_tr("Copy")) + 8;
	button.width = kl_button_width(style, kl_tr("Copy"));
	clicked = kl_button(ui, style, ML_ID_DETAILS_COPY, &button, kl_tr("Copy"), 0U);
	if (clicked)
		view_send_request(view, ML_ACTION_SEND_COPY, view->question_key);
}
