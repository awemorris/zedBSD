/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Phone's view (phone.h): the contacts at the left -- a search field over a
 * list of people, each with the picture of their initials, the latest item
 * and its time -- and at the right the chosen person's timeline in the way of
 * iOS's Messages: a header with the name, the number and a call button, the
 * items oldest first (messages in bubbles, the person's grey at the left and
 * one's own at the right, blue for RCS and green for the carrier's SMS and
 * MMS; calls, pictures and files on cards; each day under its date), and at
 * the bottom the field to write a message in, with buttons to attach and to
 * send.
 *
 * A window narrower than PH_VIEW_NARROW shows either the contacts or the
 * timeline, with a back button on the timeline.
 *
 * Sending, calling and attaching show for a while that there is no
 * backend, and log a "PHONE NOBACKEND" line for the tests.
 */

#include "phone.h"

#include "userland/desktop/preview/client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* The width under which the window shows the contacts or the timeline, not both. */
#define PH_VIEW_NARROW		680

/* The contacts' column: its default share and limits, resizable bounds, the title's band, a row's height. */
#define PH_VIEW_SIDEBAR_SHARE	0.34
#define PH_VIEW_SIDEBAR_MIN	260
#define PH_VIEW_SIDEBAR_MAX	340
#define PH_VIEW_PANE_MIN	220
#define PH_VIEW_PANE_MAX	420
#define PH_VIEW_MAIN_MIN	400
#define PH_VIEW_TITLE		96
#define PH_VIEW_ROW		68

/* The F key (evdev), for Ctrl+F. */
#define PH_VIEW_KEY_F		33U

/*
 * The cards on glass: the margin round them (0, using the window edges and
 * the titlebar's gap).
 */
#define PH_VIEW_MARGIN		0

/* The timeline's header, the field's band, a bubble's margins and corner, and its widest share. */
#define PH_VIEW_HEADER		64
#define PH_VIEW_COMPOSER	60
#define PH_VIEW_PAD_X		12
#define PH_VIEW_PAD_Y		8
#define PH_VIEW_SIDE		16
#define PH_VIEW_RADIUS		14.0f
#define PH_VIEW_TAIL		4.0f
#define PH_VIEW_BUBBLE_SHARE	0.64
#define PH_VIEW_BUBBLE_MAX	520
#define PH_VIEW_BUBBLE_MIN	160

/* The text sizes: the title, a name, a message, a detail. */
#define PH_VIEW_TEXT_TITLE	22U
#define PH_VIEW_TEXT_NAME	14U
#define PH_VIEW_TEXT_HEADER	16U
#define PH_VIEW_TEXT_BODY	14U
#define PH_VIEW_TEXT_SMALL	12U

/* The most lines of a bubble, and the most contacts shown (as many as the store keeps). */
#define PH_VIEW_LINES_MAX	32U
#define PH_VIEW_CONTACTS_MAX	1024U

/* How long a notice shows. */
#define PH_VIEW_NOTICE_US	4000000U

/* The widgets' ids. */
#define PH_ID_CONTACT		1U
#define PH_ID_SEARCH		2U
#define PH_ID_CONTACTS		3U
#define PH_ID_TIMELINE		4U
#define PH_ID_CALL		5U
#define PH_ID_SEND		6U
#define PH_ID_MESSAGE		7U
#define PH_ID_ATTACH		8U
#define PH_ID_BACK		9U
#define PH_ID_ADD		10U
#define PH_ID_NEW_NAME		11U
#define PH_ID_NEW_NUMBER	12U
#define PH_ID_SAVE		13U
#define PH_ID_CANCEL		14U
#define PH_ID_ATTACH_AWAY	15U
#define PH_ID_ATTACH_MEDIA	16U
#define PH_ID_ATTACH_FILE	17U
#define PH_ID_CALL_ANSWER	18U
#define PH_ID_CALL_HANGUP	19U
#define PH_ID_CALL_KEYPAD	20U
#define PH_ID_CALL_SWAP		21U
#define PH_ID_CALL_KEYS		22U	/* to 33: the keypad's twelve keys */
#define PH_ID_CALL_CARD		40U
#define PH_ID_DELETE_DIALOG	41U
#define PH_ID_DIAL		42U
#define PH_ID_LINK		43U

/* The most lines of links of one message that take a press, for their widgets' indexes. */
#define PH_VIEW_LINK_SPOTS	64U

/* The fewest digits a number typed into the search needs to start a conversation. */
#define PH_VIEW_DIAL_DIGITS	3U
#define PH_ID_PANES		0xfd00U

/*
 * The colors: the person's bubbles and cards (on glass, see-through
 * white), one's own over RCS (the accent) and over the carrier (teal), a
 * call's card, and the contacts' ground on an opaque window.
 */
#define PH_COLOR_INCOMING	kl_theme_choose(KL_RGB(0xedf1f6), KL_RGB(0x2f3540))
#define PH_COLOR_INCOMING_GLASS	kl_theme_choose(KL_RGBA(0xffffff, 205), KL_RGBA(0x2f3540, 205))
#define PH_COLOR_RCS		KL_RGB(0x2f7cf6)
#define PH_COLOR_SMS		KL_RGB(0x0f9d8a)
#define PH_COLOR_CARD		kl_theme_choose(KL_RGB(0xf7f8fa), KL_RGB(0x2a2f38))
#define PH_COLOR_CARD_GLASS	kl_theme_choose(KL_RGBA(0xffffff, 170), KL_RGBA(0x2a2f38, 170))
#define PH_COLOR_SIDEBAR	kl_theme_choose(KL_RGB(0xf4f6f9), KL_RGB(0x1f232a))
#define PH_COLOR_WHITE		KL_RGB(0xffffff)
#define PH_COLOR_SURFACE	kl_theme_choose(KL_RGB(0xffffff), KL_RGB(0x23272f))

/*
 * Small previews are bounded independently of the saved original files.  Each
 * is made by keiland-preview in its sandbox without waiting: waiting for a
 * free maker, being made, or done (made, or refused: the image is then
 * empty).
 */
#define VIEW_MEDIA_DONE		0
#define VIEW_MEDIA_WAITING	1
#define VIEW_MEDIA_MAKING	2

/* The previews kept, the most made at once, and the side they are fitted to. */
#define VIEW_MEDIA_KEPT		16U
#define VIEW_MEDIA_MAKERS	2U
#define VIEW_MEDIA_SIDE		480

struct view_media_picture {
	char path[4096];
	struct kl_image image;
	int state;
	struct preview_pending pending;
};

/* The handset's outline in an 18-pixel box (Material's "call"). */
static const float ph_view_handset[] = {
	17.01f, 12.38f, 16.40f, 12.36f, 15.79f, 12.31f, 15.20f, 12.23f, 14.62f, 12.13f, 14.04f, 11.99f,
	13.48f, 11.82f, 12.47f, 12.06f, 10.90f, 14.03f, 9.50f, 13.26f, 8.17f, 12.31f, 6.92f, 11.21f,
	5.79f, 9.97f, 4.81f, 8.63f, 4.01f, 7.20f, 5.96f, 5.54f, 6.08f, 5.39f, 6.17f, 5.23f,
	6.22f, 5.06f, 6.25f, 4.88f, 6.24f, 4.70f, 6.20f, 4.52f, 6.03f, 3.96f, 5.89f, 3.38f,
	5.78f, 2.80f, 5.70f, 2.21f, 5.66f, 1.60f, 5.64f, 0.99f, 5.60f, 0.73f, 5.50f, 0.49f,
	5.35f, 0.29f, 5.15f, 0.14f, 4.91f, 0.04f, 4.65f, 0.00f, 1.19f, 0.00f, 0.91f, 0.02f,
	0.64f, 0.09f, 0.39f, 0.21f, 0.19f, 0.40f, 0.05f, 0.66f, 0.00f, 0.99f, 0.62f, 5.48f,
	2.35f, 9.53f, 5.03f, 12.98f, 8.48f, 15.65f, 12.53f, 17.39f, 17.01f, 18.00f, 17.33f, 17.95f,
	17.58f, 17.82f, 17.77f, 17.62f, 17.90f, 17.37f, 17.98f, 17.10f, 18.00f, 16.82f, 18.00f, 13.37f,
	17.96f, 13.11f, 17.86f, 12.87f, 17.71f, 12.67f, 17.51f, 12.52f, 17.27f, 12.42f
};

/* The weekdays and the months as a date's words say them, in English (the catalogs hold theirs). */
static const char *const view_days[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const view_months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

/* Phone's single UI thread owns previews until eviction or view release. */
static struct view_media_picture view_media_pictures[VIEW_MEDIA_KEPT];

/* The next bounded preview slot to replace; advanced only on a cache miss. */
static size_t view_media_next;

/*
 * The gap between cards and the cards' corner radius for the opaque (0) and
 * glass (1) looks, read by both layout and glass panel reporting.
 */
static const struct pn_look view_looks[2] = {
	{ 0, 16.0f },
	{ 8, 16.0f }
};

/*
 * The resizable contacts column specification kept for the lifetime of the
 * view.
 */
static const struct pn_spec view_pane_specs[1] = {
	{ "phone.pane.contacts", PN_LEFT, PH_VIEW_PANE_MIN, PH_VIEW_PANE_MAX }
};

static const struct kl_image *view_media_picture(const char *path, int *loading);
static void view_media_start(void);
static void view_media_forget(struct view_media_picture *kept);
static int view_media(const struct kl_style *style, const struct ph_item *item, int x, int y, int width, int draw, struct ph_view *view, struct kl_ui *ui, size_t slot, const struct kl_rect *viewport);

static const struct pn_look *view_look(const struct ph_view *view);
static int view_sidebar_default(int width);
static void view_layout(const struct ph_view *view, int width, int height, struct kl_rect *sidebar, struct kl_rect *conversation);
static size_t view_filtered(const struct ph_view *view, size_t *indices, size_t size);
static int view_contains(const char *text, const char *part);
static int view_lower(int c);
static void view_request(struct ph_view *view, unsigned action, long contact);
static void view_written_keep(struct ph_view *view, const char *contact);
static void view_written_take(struct ph_view *view, const char *contact);
static void view_new_contact(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_edit_open(struct ph_view *view);
static void view_delete_open(struct ph_view *view);
static void view_delete_dialog(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static const struct ph_contact *view_shown(const struct ph_view *view);
static int view_number_words(const struct ph_view *view, char *number, size_t size);
static void view_digits(const char *number, char *digits, size_t size);
static int view_number_matches(const char *number, const char *typed);
static int view_dial_number(const struct ph_view *view, char *number, size_t size);
static void view_dial_open(struct ph_view *view, const char *number, uint64_t now_us);
static void view_dial_row(const struct kl_style *style, const char *number, const struct kl_rect *row);
static void view_sidebar(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_row(const struct kl_style *style, const struct ph_contact *contact, const struct kl_rect *row, int selected, int unread);
static void view_avatar(const struct kl_style *style, const struct ph_contact *contact, int cx, int cy, int radius);
static void view_conversation(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_header(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct ph_contact *contact, const struct kl_rect *area, uint64_t now_us);
static void view_timeline(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct ph_contact *contact, const struct kl_rect *area, uint64_t now_us);
static int view_item(const struct kl_style *style, const struct ph_item *item, const struct ph_item *previous, int x, int y, int width, int draw, struct ph_view *view, struct kl_ui *ui, size_t slot, const struct kl_rect *viewport);
static int view_text(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct ph_item *item, size_t slot, const struct kl_rect *viewport, int x, int y, int width, int draw);
static size_t view_link_next(const char *text, size_t from, size_t *start);
static int view_link_stops(const char *at);
static size_t view_link_trim(const char *link, size_t scheme, size_t length);
static void view_spot_add(struct ph_view *view, const struct kl_rect *rect, const struct kl_rect *viewport, unsigned long serial, size_t start, size_t length);
static int view_rect_cut(struct kl_rect *rect, const struct kl_rect *viewport);
static void view_menu_forget(struct ph_view *view);
static int view_call(const struct kl_style *style, const struct ph_item *item, int x, int y, int width, int draw);
static int view_photo(const struct kl_style *style, const struct ph_item *item, int x, int y, int width, int draw);
static int view_file(const struct kl_style *style, const struct ph_item *item, int x, int y, int width, int draw);
static void view_composer(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct ph_contact *contact, const struct kl_rect *area, uint64_t now_us);
static void view_attach_choices(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, const struct kl_rect *composer, uint64_t now_us);
static void view_call_card(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, uint64_t now_us);
static void view_call_keypad(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area);
static const char *view_call_words(const struct kl_phone_call *call, uint64_t since_us, uint64_t now_us, char *text, size_t size);
static void view_empty(const struct kl_style *style, const struct kl_rect *area, const char *title, const char *line);
static void view_handset(struct kl_canvas *canvas, float x, float y, float size, kl_color color);
static void view_centred(const struct kl_style *style, int cx, int baseline, const char *text, unsigned pixels, int bold, kl_color color);
static const char *view_channel_name(enum ph_channel channel);
static const char *view_preview(const struct ph_item *item);
static const struct ph_item *view_last_message(const struct ph_contact *contact);
static void view_day(const struct ph_item *item, char *out, size_t size);
static int view_button_width(const struct kl_style *style, int least, const char *first, const char *second);

/*
 * Makes the view's state: the fields empty, the scrolls at the top, the
 * first contact shown.
 */
int
ph_view_init(
	struct ph_view *view)
{
	int error;

	/* Nothing yet. */
	memset(view, 0, sizeof(view[0]));
	view->selected = -1;

	/* The contacts' scroll, down only. */
	error = kl_scroll_init(&view->contacts_scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The timeline's scroll, down only. */
	error = kl_scroll_init(&view->timeline_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->contacts_scroll);
		return error;
	}

	/* Initializes the resizable contacts column with its width limits. */
	error = pn_init(&view->panes, view_pane_specs, 1U, PH_VIEW_MAIN_MIN, PH_ID_PANES);
	if (error != 0) {
		kl_scroll_release(&view->timeline_scroll);
		kl_scroll_release(&view->contacts_scroll);
		return error;
	}

	/* Succeeded: the first contact is shown (a narrow window shows the list first). */
	ph_view_select(view, 0);
	return 0;
}

/*
 * Frees what the view's state holds.
 */
void
ph_view_release(
	struct ph_view *view)
{
	size_t index;

	/* Cached previews belong to this Phone view, not the media library; those being made are given up. */
	for (index = 0U; index < VIEW_MEDIA_KEPT; index++)
		view_media_forget(&view_media_pictures[index]);

	/* Unsent temporary pictures and retained paths belong to the view. */
	ph_draft_release(view);
	for (index = 0U; index < PH_WRITTEN_MAX; index++) {
		free(view->written[index].contact);
		free(view->written[index].text);
	}

	/* The scrolls. */
	kl_scroll_release(&view->timeline_scroll);
	kl_scroll_release(&view->contacts_scroll);

	/* What the context menu was about. */
	view_menu_forget(view);

	/* A question not answered goes, and a form not saved. */
	free(view->delete_id);
	view->delete_id = NULL;
	free(view->editing_id);
	view->editing_id = NULL;

	/* The timeline's measured heights. */
	free(view->item_heights);
	view->item_heights = NULL;
	view->item_heights_room = 0U;
}

/*
 * Shows a contact's timeline: at its end, its messages read, the field
 * holding the words written to it before, if any.
 */
void
ph_view_select(
	struct ph_view *view,
	long index)
{
	const struct ph_contact *contacts;
	size_t count;

	/* A contact that is not there. */
	contacts = ph_contacts(&count);
	if (index < 0 || (size_t)index >= count)
		return;

	/* The words written so far wait with the contact shown until now. */
	if (view->selected >= 0 && (size_t)view->selected < count)
		view_written_keep(view, contacts[view->selected].id);

	/* Shown from its end, with its own words in the field. */
	view->selected = index;
	view->attachment_page = 0U;
	view->to_end = 1;
	view->timeline_valid = 0;
	view->adding = 0;
	view->editing = 0;
	view_written_take(view, contacts[index].id);
	ph_log("SELECT contact=%ld", index);

	/* Its messages read: the window marks them so. */
	if (contacts[index].unread != 0U)
		view_request(view, PH_ACTION_READ, index);
}

/*
 * Carries out an action of the menu, a key or a button: sending, calling
 * and attaching show that there is no backend; Quit ends the program.
 */
void
ph_view_action(
	struct ph_view *view,
	unsigned action,
	uint64_t now_us)
{
	/* While the removal asks, the contacts' own actions wait for its answer. */
	if (view->delete_id != NULL && (action == PH_ACTION_ADD || action == PH_ACTION_EDIT || action == PH_ACTION_DELETE))
		return;

	/* Each action. */
	switch (action) {
	case PH_ACTION_SEND:
		/* Nothing written, or nobody to send to: nothing to send. */
		if (view->selected < 0)
			break;

		/* The paired phone takes no text to send. */
		if (view->cannot_send) {
			ph_view_notice(view, "The phone does not take texts to send.", now_us);
			break;
		}

		/* Asked of the window. */
		view_request(view, PH_ACTION_SEND, view->selected);
		ph_log("REQUEST action=send contact=%ld length=%zu", view->selected, view->message.length);
		break;
	case PH_ACTION_CALL:
		/* The contact shown, called by the window. */
		if (view->selected < 0)
			break;
		view_request(view, PH_ACTION_CALL, view->selected);
		ph_log("REQUEST action=call contact=%ld", view->selected);
		break;
	case PH_ACTION_ATTACH:
	case PH_ACTION_ATTACH_MEDIA:
		/* Chooses a file, or photos and videos, without sending or recording a timeline item. */
		view->attach_choices = 0;
		if (view->selected >= 0)
			view_request(view, action, view->selected);
		ph_log("REQUEST action=attach media=%d contact=%ld", action == PH_ACTION_ATTACH_MEDIA, view->selected);
		break;
	case PH_ACTION_CALL_ANSWER:
	case PH_ACTION_CALL_HANGUP:
	case PH_ACTION_CALL_SWAP:
		/* The paired phone's call: asked of the window. */
		view_request(view, action, view->selected);
		break;
	case PH_ACTION_ATTACH_CHOICES:
		/* The plus hides its two choices when they show. */
		if (view->attach_choices) {
			view->attach_choices = 0;
			break;
		}

		/* Otherwise it shows them, for the conversation chosen. */
		if (view->selected >= 0)
			view->attach_choices = 1;
		break;
	case PH_ACTION_ADD:
		/* The form of a new contact, in place of the timeline. */
		view->adding = 1;
		view->editing = 0;
		free(view->editing_id);
		view->editing_id = NULL;
		view->adding_focus = 1;
		view->opened = 1;
		kl_field_set(&view->new_name, "");
		kl_field_set(&view->new_number, "");
		ph_log("ADD open");
		break;
	case PH_ACTION_COPY:
		/* The message the context menu opened on. */
		if (view->menu_text != NULL)
			view_request(view, action, view->selected);
		break;
	case PH_ACTION_COPY_LINK:
		/* The link it opened on. */
		if (view->menu_link != NULL)
			view_request(view, action, view->selected);
		break;
	case PH_ACTION_EDIT:
		view_edit_open(view);
		break;
	case PH_ACTION_DELETE:
		view_delete_open(view);
		break;
	case PH_ACTION_SAVE:
		/* The new contact, for the window to keep (a number is needed). */
		if (view->new_number.length == 0U && view->editing) {
			ph_view_notice(view, "A number is needed.", now_us);
			break;
		}
		if (view->new_number.length == 0U) {
			ph_view_notice(view, "Write the contact's number.", now_us);
			break;
		}

		/* Asked of the window. */
		view_request(view, PH_ACTION_SAVE, -1);
		ph_log("REQUEST action=save name=%zu number=%zu", view->new_name.length, view->new_number.length);
		break;
	case PH_ACTION_CANCEL:
		view->adding = 0;
		view->editing = 0;
		ph_log("ADD cancel");
		break;
	case PH_ACTION_SYNC:
		/* Requests a complete sync without changing the selected conversation. */
		view_request(view, PH_ACTION_SYNC, -1);
		break;
	case PH_ACTION_QUIT:
		view->quit = 1;
		break;
	default:
		break;
	}
}

/*
 * Takes a key no widget took: Up and Down move through the contacts, Enter
 * opens the one chosen and Esc goes back to the list in a narrow window,
 * and Ctrl+F goes to the search field.
 */
void
ph_view_key(
	struct ph_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	size_t indices[PH_VIEW_CONTACTS_MAX];
	struct kl_rect row;
	size_t count;
	size_t at;
	size_t i;

	/* The question about a removal has the keyboard until it is answered. */
	if (view->delete_id != NULL)
		return;

	/* Ctrl+F: the search field. */
	if (key == PH_VIEW_KEY_F && (modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) == KL_MOD_CTRL) {
		view->search_focus = 1;
		view->opened = 0;
		return;
	}

	/* The keys with a modifier are the menu's. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Esc hides the plus's choices first. */
	if (key == KL_KEY_ESC && view->attach_choices) {
		view->attach_choices = 0;
		return;
	}

	/* Esc leaves the form of a new contact. */
	if (key == KL_KEY_ESC && view->adding) {
		ph_view_action(view, PH_ACTION_CANCEL, now_us);
		return;
	}

	/* Esc goes back to the list of a narrow window. */
	if (key == KL_KEY_ESC) {
		view->opened = 0;
		return;
	}

	/* Enter opens the timeline of a narrow window. */
	if (key == KL_KEY_ENTER || key == KL_KEY_KPENTER) {
		view->opened = 1;
		return;
	}

	/* Up and Down alone move, through the contacts the filter shows. */
	count = view_filtered(view, indices, PH_VIEW_CONTACTS_MAX);
	if ((key != KL_KEY_UP && key != KL_KEY_DOWN) || count == 0U)
		return;

	/* Where the contact shown is among them (the first when it is not). */
	at = 0;
	for (i = 0; i < count; i++) {
		/* The contact shown. */
		if ((long)indices[i] == view->selected)
			at = i;
	}

	/* One up or down, within the list. */
	if (key == KL_KEY_UP && at > 0U)
		at--;
	else if (key == KL_KEY_DOWN && at + 1U < count)
		at++;
	ph_view_select(view, (long)indices[at]);

	/* The list scrolls until its row is shown. */
	row.x = 0;
	row.y = (int)at * PH_VIEW_ROW;
	row.width = 1;
	row.height = PH_VIEW_ROW;
	kl_scroll_reveal(&view->contacts_scroll, &row, now_us);
}

/*
 * Takes a right press on a message: keeps its words, and the link under the
 * press, for the context menu's Copy and Copy Link.  Returns 1 when a menu
 * is to open.
 */
int
ph_view_context(
	struct ph_view *view,
	double x,
	double y)
{
	const struct ph_contact *contacts;
	const struct ph_spot *spot;
	const struct ph_spot *bubble;
	const struct ph_spot *link;
	const char *text;
	size_t length;
	size_t count;
	size_t index;
	size_t at;
	long contact;
	int error;

	/* What an earlier menu was about goes. */
	view_menu_forget(view);

	/* A question, a call's card or the plus's choices stand over the timeline. */
	if (view->delete_id != NULL || view->call_count != 0U || view->attach_choices)
		return 0;

	/* The message under the press, and the link under it. */
	bubble = NULL;
	link = NULL;
	for (index = 0U; index < view->spot_count; index++) {
		spot = &view->spots[index];
		if (x < (double)spot->rect.x || x >= (double)(spot->rect.x + spot->rect.width))
			continue;
		if (y < (double)spot->rect.y || y >= (double)(spot->rect.y + spot->rect.height))
			continue;
		if (spot->length == 0U)
			bubble = spot;
		else
			link = spot;
	}
	if (bubble == NULL)
		return 0;

	/* Its words, as the store keeps them now. */
	error = ph_store_find_serial(bubble->serial, &contact, &at);
	if (error != 0)
		return 0;
	contacts = ph_contacts(&count);
	text = contacts[contact].items[at].text;
	if (text == NULL)
		return 0;
	view->menu_text = strdup(text);
	if (view->menu_text == NULL)
		return 0;

	/* The link, when the press is on one of this message's. */
	length = strlen(text);
	if (link != NULL && link->serial == bubble->serial && link->start + link->length <= length)
		view->menu_link = strndup(text + link->start, link->length);

	/* Succeeded: a menu for this message. */
	return 1;
}

/*
 * Draws a frame of the view in a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end, and takes what the input did to its widgets.
 */
void
ph_view_draw(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	const struct pn_look *look;
	struct kl_rect whole;
	struct kl_rect sidebar;
	struct kl_rect conversation;
	struct kl_rect between;
	unsigned shown;
	int normal;

	/* The bubbles and links are recorded again as they are drawn. */
	view->spot_count = 0U;

	/* Resolves narrow mode and the contacts column width before laying out cards. */
	view->narrow = 0;
	if (width < PH_VIEW_NARROW)
		view->narrow = 1;
	look = view_look(view);
	normal = view_sidebar_default(width);
	shown = 1U;
	if (view->narrow)
		shown = 0U;
	pn_layout(&view->panes, width, look->gap, &normal, shown);

	/* The ground: clear on glass (the desktop shows between the cards), else white. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	if (view->glass) {
		kl_canvas_clear(style->canvas);
	} else {
		kl_canvas_fill(style->canvas, &whole, PH_COLOR_SURFACE);
	}

	/* Where the contacts and the timeline go (a narrow window shows one of them). */
	view_layout(view, width, height, &sidebar, &conversation);

	/* On glass, each stands on a card of its own. */
	if (view->glass && sidebar.width > 0)
		kl_canvas_round(style->canvas, (float)sidebar.x, (float)sidebar.y, (float)sidebar.width, (float)sidebar.height, look->radius, style->theme->glass_sidebar);
	if (view->glass && conversation.width > 0)
		kl_canvas_round(style->canvas, (float)conversation.x, (float)conversation.y, (float)conversation.width, (float)conversation.height, look->radius, style->theme->glass_content);

	/* The contacts column, its divider handle when side by side, and the timeline. */
	if (sidebar.width > 0)
		view_sidebar(view, ui, style, &sidebar, now_us);
	if (!view->narrow && sidebar.width > 0 && conversation.width > 0) {
		between.x = sidebar.x + sidebar.width;
		between.y = sidebar.y;
		between.width = conversation.x - between.x;
		between.height = sidebar.height;
		pn_handle(&view->panes, ui, style, 0U, &between);
	}
	if (conversation.width > 0)
		view_conversation(view, ui, style, &conversation, now_us);

	/* The notice over the bottom of the timeline (or of the window) while it shows. */
	if (view->notice != NULL && now_us < view->notice_until) {
		/* The timeline's card, or the window when it is not shown. */
		if (conversation.width <= 0)
			conversation = whole;

		/* The chip in the middle of it, above the field. */
		kl_chip(style, conversation.x + conversation.width / 2, conversation.y + conversation.height - PH_VIEW_COMPOSER - 14, view->notice);
	}

	/* The question about removing a contact, under a call. */
	view_delete_dialog(view, ui, style, width, height);

	/* The paired phone's call over everything, while there is one. */
	if (view->call_count != 0U)
		view_call_card(view, ui, style, width, now_us);

	/* Draws any hover bar, keyboard focus ring, or drag line when no call card covers the window. */
	if (view->call_count == 0U)
		pn_over(&view->panes, style);
}

/*
 * Lists the parts of the view that stand on the compositor's glass (the cards
 * of the contacts and of the timeline) for a window of a size, into up to
 * capacity panels; returns how many there are.
 */
size_t
ph_view_panels(
	struct ph_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	const struct pn_look *look;
	struct kl_rect cards[2];
	size_t count;

	/* Builds glass panels from the same card layout and corner radius used to draw. */
	look = view_look(view);
	view_layout(view, width, height, &cards[0], &cards[1]);
	count = pn_glass(cards, 2U, look->radius, panels, capacity);

	/* Reports the number of glass panels listed. */
	return count;
}

/*
 * Reports how long the window may wait for input (ms) before the next
 * frame is due by itself: until the notice goes, or -1 for no time.
 */
int
ph_view_wait(
	const struct ph_view *view,
	uint64_t now_us)
{
	uint64_t left;
	uint64_t tick;
	int wait;

	/* A call on: its time changes at the next whole second since it started. */
	wait = -1;
	if (view->call_since_us != 0U && now_us >= view->call_since_us) {
		tick = 1000000U - (now_us - view->call_since_us) % 1000000U;
		wait = (int)(tick / 1000U) + 1;
	}

	/* No notice: the call's second, or only input changes the view. */
	if (view->notice == NULL || now_us >= view->notice_until)
		return wait;

	/* The notice's time left, rounded up, or the call's second when it comes first. */
	left = view->notice_until - now_us;
	if (wait >= 0 && (uint64_t)wait < left / 1000U + 1U)
		return wait;
	return (int)(left / 1000U) + 1;
}

/* Returns the card gap and corner radius for the current opaque or glass look. */
static const struct pn_look *
view_look(
	const struct ph_view *view)
{
	/* Glass uses the second table entry; opaque uses the first. */
	if (view->glass)
		return &view_looks[1];

	/* Reports the opaque look. */
	return &view_looks[0];
}

/* Computes the default contacts column width for a window width. */
static int
view_sidebar_default(
	int width)
{
	int share;

	/* Scales with the window width within the default bounds. */
	share = (int)((double)width * PH_VIEW_SIDEBAR_SHARE);
	if (share < PH_VIEW_SIDEBAR_MIN)
		share = PH_VIEW_SIDEBAR_MIN;
	else if (share > PH_VIEW_SIDEBAR_MAX)
		share = PH_VIEW_SIDEBAR_MAX;

	/* Reports the default width in logical units. */
	return share;
}

/*
 * Lays out the contacts and the timeline in a window of a size: side by
 * side, the contacts a third of the width within limits, or in a narrow
 * window the one shown across it (the other zero wide); on glass, as
 * cards with a margin round them and a gap between.
 */
static void
view_layout(
	const struct ph_view *view,
	int width,
	int height,
	struct kl_rect *sidebar,
	struct kl_rect *conversation)
{
	const struct pn_look *look;
	int margin;
	int gap;
	int share;

	/* Reads the gap from the shared look table and applies margin on glass. */
	look = view_look(view);
	margin = 0;
	if (view->glass)
		margin = PH_VIEW_MARGIN;
	gap = look->gap;

	/* Both across the window within the margin, to begin with. */
	sidebar->x = margin;
	sidebar->y = margin;
	sidebar->width = width - 2 * margin;
	sidebar->height = height - 2 * margin;
	*conversation = *sidebar;

	/* A narrow window: the one shown alone. */
	if (view->narrow) {
		if (view->opened)
			sidebar->width = 0;
		else
			conversation->width = 0;
		return;
	}

	/* Uses the width computed by pn_layout, falling back to the default before the first frame. */
	if (view->panes.has_layout)
		share = pn_width(&view->panes, 0U);
	else
		share = view_sidebar_default(width);

	/* Places the contacts column on the left and the conversation in the remaining width. */
	sidebar->width = share - margin;
	conversation->x = share + gap;
	conversation->width = width - share - gap - margin;
}

/*
 * Finds the contacts the search field's words match (all of them while it
 * is empty) and reports how many: the words in the name or the number, or,
 * for a number typed with at least three digits, its digits in the number
 * however either of them is written.
 */
static size_t
view_filtered(
	const struct ph_view *view,
	size_t *indices,
	size_t size)
{
	const struct ph_contact *contacts;
	size_t found;
	size_t count;
	size_t i;
	char typed[PH_NUMBER_KEY_MAX];
	int numeric;
	int name;
	int number;
	int digits;

	/* Whether the words are a number. */
	numeric = view_number_words(view, typed, sizeof(typed));

	/* Each contact whose name, shown or kept, or number holds the words, or their digits. */
	contacts = ph_contacts(&count);
	found = 0;
	for (i = 0; i < count && found < size; i++) {
		/* The name, then the number; Phone's two conversations are found by the words shown too. */
		name = view_contains(contacts[i].name, view->search.text) ||
		       view_contains(ph_contact_name(&contacts[i]), view->search.text);
		number = view_contains(contacts[i].number, view->search.text);
		digits = 0;
		if (numeric)
			digits = view_number_matches(contacts[i].number, typed);
		if (name || number || digits) {
			indices[found] = i;
			found++;
		}
	}

	/* The number found. */
	return found;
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
		/* The bytes from there, matched one by one. */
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
 * Shows a notice for a while (its words copied).
 */
void
ph_view_notice(
	struct ph_view *view,
	const char *message,
	uint64_t now_us)
{
	/* The words, in the user's language, and until when. */
	(void)snprintf(view->notice_text, sizeof(view->notice_text), "%s", kl_tr(message));
	view->notice = view->notice_text;
	view->notice_until = now_us + PH_VIEW_NOTICE_US;
}

/*
 * Reports the row of the contact the form changes, or -1 when it is no
 * longer there.
 */
long
ph_view_editing_row(
	const struct ph_view *view)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t at;
	int same;

	/* The contact of the ID taken when the form opened, wherever it is now. */
	if (view->editing_id == NULL)
		return -1;
	contacts = ph_contacts(&count);
	for (at = 0U; at < count; at++) {
		same = strcmp(contacts[at].id, view->editing_id);
		if (same == 0 && !contacts[at].conversation)
			return (long)at;
	}

	/* Gone. */
	return -1;
}

/*
 * Reports how the menu shows an action for the contact shown: a contact
 * with a number can be edited, and only a contact (not a number's
 * conversation) removed.
 */
unsigned
ph_view_action_state(
	const struct ph_view *view,
	unsigned action)
{
	const struct ph_contact *shown;

	/* The contact shown, if any. */
	shown = view_shown(view);

	/* Editing needs a number; removing, a contact's file. */
	if (action == PH_ACTION_EDIT && (shown == NULL || shown->number[0] == '\0'))
		return KL_ACTION_DISABLED;
	if (action == PH_ACTION_DELETE && (shown == NULL || shown->conversation))
		return KL_ACTION_DISABLED;

	/* Every other action as it is. */
	return 0U;
}

/*
 * Puts the latest conversation first.  The row shown stays the same
 * conversation, and the list stays where it is scrolled.  Returns 1 when
 * that row moved.
 */
int
ph_view_sort(
	struct ph_view *view)
{
	long selected;

	/* The store's order, the chosen row followed. */
	selected = view->selected;
	ph_store_sort(&selected);
	if (selected == view->selected)
		return 0;

	/* The timeline's place belongs to the conversation, not to its row. */
	if (view->timeline_contact == view->selected)
		view->timeline_contact = selected;
	else
		view->timeline_valid = 0;
	view->selected = selected;

	/* Succeeded: it moved. */
	return 1;
}

/*
 * Moves what waits for a contact (its unsent words and files) to its new ID.
 */
void
ph_view_rename_contact(
	struct ph_view *view,
	const char *old_id,
	const char *new_id)
{
	char *copy;
	size_t index;
	int same;

	/* Each one's words, by the old ID (without memory they stay as they were). */
	for (index = 0U; index < PH_WRITTEN_MAX; index++) {
		if (view->written[index].contact == NULL)
			continue;
		same = strcmp(view->written[index].contact, old_id);
		if (same != 0)
			continue;
		copy = strdup(new_id);
		if (copy == NULL)
			continue;
		free(view->written[index].contact);
		view->written[index].contact = copy;
	}

	/* Each unsent file the same way. */
	for (index = 0U; index < view->attachment_count; index++) {
		same = strcmp(view->attachments[index].contact, old_id);
		if (same != 0)
			continue;
		copy = strdup(new_id);
		if (copy == NULL)
			continue;
		free(view->attachments[index].contact);
		view->attachments[index].contact = copy;
	}

	/* The timeline is measured again. */
	view->timeline_valid = 0;
}

/*
 * Drops what waits for a contact whose row (at index) went away, and keeps
 * the row shown in step with the list.
 */
void
ph_view_forget_contact(
	struct ph_view *view,
	const char *id,
	long index)
{
	size_t at;
	int same;

	/* Its unsent words. */
	for (at = 0U; at < PH_WRITTEN_MAX; at++) {
		if (view->written[at].contact == NULL)
			continue;
		same = strcmp(view->written[at].contact, id);
		if (same != 0)
			continue;
		free(view->written[at].contact);
		free(view->written[at].text);
		view->written[at].contact = NULL;
		view->written[at].text = NULL;
	}

	/* Its unsent files, the last first as the ones after move up. */
	for (at = view->attachment_count; at > 0U; at--) {
		same = strcmp(view->attachments[at - 1U].contact, id);
		if (same == 0)
			ph_draft_remove(view, at - 1U);
	}

	/* The row shown: none when it was that one, else the same contact one row up. */
	view->timeline_valid = 0;
	if (view->selected == index) {
		view->selected = -1;
		view->opened = 0;
		view->adding = 0;
		view->editing = 0;
		kl_field_set(&view->message, "");
		return;
	}
	if (view->selected > index)
		view->selected--;
}

/*
 * Takes the oldest request the view queued: 1 with it, 0 when none waits.
 */
int
ph_view_take_request(
	struct ph_view *view,
	struct ph_request *request)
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

/* Queues a request for the window (a full queue drops it: the user asks again). */
static void
view_request(
	struct ph_view *view,
	unsigned action,
	long contact)
{
	/* No room. */
	if (view->request_count == PH_REQUESTS_MAX)
		return;

	/* At the end, without stale attachment indexes from an earlier request. */
	memset(
	    &view->requests[view->request_count], 0, sizeof(view->requests[0]));
	view->requests[view->request_count].action = action;
	view->requests[view->request_count].contact = contact;
	view->request_count++;
}

/* Draws the form of a new contact: its name and number, Save and Cancel. */
static void
view_new_contact(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect field;
	struct kl_rect button;
	const char *title;
	unsigned changes;
	int clicked;
	int width;
	int x;
	int y;

	/* The name takes the keyboard when the form opens. */
	if (view->adding_focus) {
		kl_ui_set_focus(ui, PH_ID_NEW_NAME, 0U);
		view->adding_focus = 0;
	}

	/* The title. */
	width = area->width - 64;
	if (width > 420)
		width = 420;
	x = area->x + (area->width - width) / 2;
	y = area->y + 70;
	title = kl_tr("New Contact");
	if (view->editing)
		title = kl_tr("Edit Contact");
	(void)kl_text_draw(style->text, style->canvas, x, y, title, strlen(title), PH_VIEW_TEXT_TITLE, 1, style->theme->text);

	/* The name. */
	y += 24;
	(void)kl_text_draw(style->text, style->canvas, x, y + 21, kl_tr("Name"), strlen(kl_tr("Name")), PH_VIEW_TEXT_BODY, 0, style->theme->text_secondary);
	field.x = x + 90;
	field.y = y;
	field.width = width - 90;
	field.height = 32;
	changes = kl_field(ui, style, PH_ID_NEW_NAME, &field, &view->new_name, kl_tr("Their name"));

	/* The number. */
	y += 42;
	(void)kl_text_draw(style->text, style->canvas, x, y + 21, kl_tr("Number"), strlen(kl_tr("Number")), PH_VIEW_TEXT_BODY, 0, style->theme->text_secondary);
	field.y = y;
	changes |= kl_field(ui, style, PH_ID_NEW_NUMBER, &field, &view->new_number, "+81 90 1234 5678");

	/* Save, and Cancel before it. */
	y += 52;
	button.width = view_button_width(style, 90, kl_tr("Save"), kl_tr("Cancel"));
	button.height = 34;
	button.x = x + width - button.width;
	button.y = y;
	clicked = kl_button(ui, style, PH_ID_SAVE, &button, kl_tr("Save"), KL_BUTTON_PRIMARY);
	if (clicked || (changes & KL_FIELD_SUBMITTED) != 0U)
		ph_view_action(view, PH_ACTION_SAVE, now_us);
	button.x -= button.width + 8;
	clicked = kl_button(ui, style, PH_ID_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (clicked || (changes & KL_FIELD_CANCELLED) != 0U)
		ph_view_action(view, PH_ACTION_CANCEL, now_us);
}

/*
 * Opens the form for the contact shown, filled with its name and number; a
 * number's conversation without a contact gets the form of a new one with
 * its number.
 */
static void
view_edit_open(
	struct ph_view *view)
{
	const struct ph_contact *shown;
	const char *name;

	/* A contact with a number. */
	shown = view_shown(view);
	if (shown == NULL || shown->number[0] == '\0')
		return;

	/* The form, changing the contact or making one; a change remembers whom, as the list may move. */
	free(view->editing_id);
	view->editing_id = NULL;
	if (!shown->conversation) {
		view->editing_id = strdup(shown->id);
		if (view->editing_id == NULL)
			return;
	}
	view->adding = 1;
	view->editing = !shown->conversation;
	view->adding_focus = 1;
	view->opened = 1;
	name = "";
	if (view->editing)
		name = shown->name;
	kl_field_set(&view->new_name, name);
	kl_field_set(&view->new_number, shown->number);
	ph_log("EDIT open editing=%d contact=%ld", view->editing, view->selected);
}

/* Asks whether to remove the contact shown (a number's conversation has nothing to remove). */
static void
view_delete_open(
	struct ph_view *view)
{
	const struct ph_contact *shown;

	/* Only a contact. */
	shown = view_shown(view);
	if (shown == NULL || shown->conversation)
		return;

	/* Its ID is kept, so that the answer is about it whatever the list does. */
	view->delete_id = strdup(shown->id);
	view->delete_focus = view->delete_id != NULL;
	ph_log("DELETE ask contact=%ld", view->selected);
}

/*
 * Draws the question about removing a contact while one is asked, over the
 * window; its Delete asks the window.  The keyboard starts on Cancel.
 */
static void
view_delete_dialog(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	const char *labels[2];
	const struct ph_contact *contacts;
	struct kl_rect area;
	char heading[512];
	size_t count;
	size_t at;
	int answer;
	int same;

	/* Nothing asked. */
	if (view->delete_id == NULL)
		return;

	/* The contact of the question (one gone ends it). */
	contacts = ph_contacts(&count);
	for (at = 0U; at < count; at++) {
		same = strcmp(contacts[at].id, view->delete_id);
		if (same == 0)
			break;
	}
	if (at == count) {
		free(view->delete_id);
		view->delete_id = NULL;
		return;
	}

	/* Enter starts on Cancel, so that a key pressed by habit removes nothing. */
	if (view->delete_focus) {
		kl_ui_set_focus(ui, PH_ID_DELETE_DIALOG, 1U);
		view->delete_focus = 0;
	}

	/* The question. */
	area.x = 0;
	area.y = 0;
	area.width = width;
	area.height = height;
	labels[0] = kl_tr("Delete");
	labels[1] = kl_tr("Cancel");
	(void)kl_tr_format(heading, sizeof(heading), kl_tr("Delete {1}?"), contacts[at].name, (const char *)NULL);
	answer = kl_dialog(ui, style, PH_ID_DELETE_DIALOG, &area, heading, kl_tr("The messages with this number are kept."), labels, 2);
	if (answer < 0)
		return;

	/* Answered: Delete asks the window, Cancel changes nothing. */
	free(view->delete_id);
	view->delete_id = NULL;
	kl_ui_clear_focus(ui);
	if (answer == 0)
		view_request(view, PH_ACTION_DELETE, (long)at);
	ph_log("DELETE answer=%d", answer == 0);
}

/*
 * Tells whether the search's words are a number -- at least three digits,
 * with spaces and -.() between them and a + in front allowed -- and gives
 * them trimmed.
 */
static int
view_number_words(
	const struct ph_view *view,
	char *number,
	size_t size)
{
	const char *words;
	const char *separator;
	unsigned digits;
	unsigned plus;
	size_t length;
	size_t at;

	/* The words without the spaces around them. */
	words = view->search.text;
	while (*words == ' ')
		words++;
	length = strlen(words);
	while (length > 0U && words[length - 1U] == ' ')
		length--;
	if (length == 0U || length >= size)
		return 0;

	/* Digits and the separators of a number only. */
	digits = 0U;
	plus = 0U;
	for (at = 0U; at < length; at++) {
		if (words[at] >= '0' && words[at] <= '9') {
			digits++;
			continue;
		}
		if (words[at] == '+' && digits == 0U && plus == 0U) {
			plus++;
			continue;
		}
		separator = strchr(" -.()", words[at]);
		if (separator == NULL)
			return 0;
	}
	if (digits < PH_VIEW_DIAL_DIGITS)
		return 0;

	/* Succeeded: a number. */
	memcpy(number, words, length);
	number[length] = '\0';
	return 1;
}

/* Copies the digits of a number, what stands between them left out. */
static void
view_digits(
	const char *number,
	char *digits,
	size_t size)
{
	size_t used;
	size_t at;

	/* Each digit, while there is room. */
	used = 0U;
	for (at = 0U; number[at] != '\0' && used + 1U < size; at++) {
		if (number[at] < '0' || number[at] > '9')
			continue;
		digits[used] = number[at];
		used++;
	}
	digits[used] = '\0';
}

/*
 * Tells whether a contact's number holds the digits of a number typed into
 * the search: as written, or with the country code on one side only (the
 * number's key spells it out).
 */
static int
view_number_matches(
	const char *number,
	const char *typed)
{
	char held[PH_NUMBER_KEY_MAX];
	char wanted[PH_NUMBER_KEY_MAX];
	char key[PH_NUMBER_KEY_MAX];
	char typed_key[PH_NUMBER_KEY_MAX];
	const char *found;
	size_t length;
	int error;
	int same;

	/* The digits of both, as written. */
	view_digits(number, held, sizeof(held));
	view_digits(typed, wanted, sizeof(wanted));
	found = strstr(held, wanted);
	if (found != NULL)
		return 1;

	/* A sender of words has no key that starts with the country code. */
	error = ph_number_key(number, key, sizeof(key));
	if (error != 0 || key[0] != '+')
		return 0;

	/* Typed with the country code: the start of the key. */
	if (typed[0] == '+') {
		length = strlen(wanted);
		same = strncmp(key + 1, wanted, length);
		if (same == 0)
			return 1;
	}

	/* Typed as it is dialled here: its key is the start of the number's. */
	error = ph_number_key(typed, typed_key, sizeof(typed_key));
	if (error != 0 || typed_key[0] != '+')
		return 0;
	length = strlen(typed_key);
	same = strncmp(key, typed_key, length);
	if (same != 0)
		return 0;

	/* Succeeded: the same number's start. */
	return 1;
}

/*
 * Tells whether the search's words are a number to start a conversation
 * with -- one that no conversation has -- and gives it trimmed.
 */
static int
view_dial_number(
	const struct ph_view *view,
	char *number,
	size_t size)
{
	long found;
	int numeric;

	/* A number typed. */
	numeric = view_number_words(view, number, size);
	if (!numeric)
		return 0;

	/* One no conversation has yet. */
	found = ph_store_conversation(number, NULL, 0);
	if (found >= 0)
		return 0;

	/* Succeeded: a number to start with. */
	return 1;
}

/* Starts a number's conversation, shows it and empties the search. */
static void
view_dial_open(
	struct ph_view *view,
	const char *number,
	uint64_t now_us)
{
	long contact;

	/* The number's conversation, made. */
	contact = ph_store_conversation(number, NULL, 1);
	ph_log("DIAL open found=%d", contact >= 0);
	if (contact < 0) {
		ph_view_notice(view, "The conversation could not be started.", now_us);
		return;
	}

	/* Shown, with the whole list again. */
	kl_field_set(&view->search, "");
	kl_scroll_move_to(&view->contacts_scroll, 0.0, 0.0, 0, now_us);
	ph_view_select(view, contact);
	view->opened = 1;
}

/* Draws the row that starts a conversation with a number typed. */
static void
view_dial_row(
	const struct kl_style *style,
	const char *number,
	const struct kl_rect *row)
{
	char words[PH_FILTER_MAX + 128U];
	int centre;

	/* A plus where a contact's picture would be. */
	centre = row->y + row->height / 2;
	kl_canvas_circle(style->canvas, (float)row->x + 36.0f, (float)centre, 22.0f, style->theme->control);
	view_centred(style, row->x + 36, centre + 6, "+", PH_VIEW_TEXT_NAME, 1, style->theme->accent);

	/* The number and what a click does. */
	(void)kl_tr_format(words, sizeof(words), kl_tr("{1} \xe2\x80\x94 New conversation"), number, (const char *)NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + 70, centre + 5, words, PH_VIEW_TEXT_BODY, 0, row->width - 78, style->theme->text);
}

/* Reports the contact shown, or NULL for none. */
static const struct ph_contact *
view_shown(
	const struct ph_view *view)
{
	const struct ph_contact *contacts;
	size_t count;

	/* The row chosen, when it is there. */
	contacts = ph_contacts(&count);
	if (view->selected < 0 || (size_t)view->selected >= count)
		return NULL;

	/* Reports it. */
	return &contacts[view->selected];
}

/* Keeps the words in the message field for a contact, in place of what it had (nothing kept when the field is empty or no room is left). */
static void
view_written_keep(
	struct ph_view *view,
	const char *contact)
{
	struct ph_written *room;
	size_t index;

	/* Nothing written: the contact has nothing kept (what it had went into the field). */
	if (view->message.length == 0U)
		return;

	/* A free place. */
	room = NULL;
	for (index = 0U; index < PH_WRITTEN_MAX; index++) {
		if (view->written[index].contact == NULL)
			room = &view->written[index];
	}
	if (room == NULL)
		return;

	/* The contact and the words; both or neither. */
	room->contact = strdup(contact);
	room->text = strdup(view->message.text);
	if (room->contact == NULL || room->text == NULL) {
		free(room->contact);
		free(room->text);
		room->contact = NULL;
		room->text = NULL;
	}
}

/* Puts the words kept for a contact into the message field, which is emptied when there are none. */
static void
view_written_take(
	struct ph_view *view,
	const char *contact)
{
	struct ph_written *kept;
	size_t index;
	int differs;

	/* Empty, unless something is kept. */
	kl_field_set(&view->message, "");
	for (index = 0U; index < PH_WRITTEN_MAX; index++) {
		kept = &view->written[index];
		if (kept->contact == NULL)
			continue;
		differs = strcmp(kept->contact, contact);
		if (differs != 0)
			continue;

		/* The field holds them now. */
		kl_field_set(&view->message, kept->text);
		free(kept->contact);
		free(kept->text);
		kept->contact = NULL;
		kept->text = NULL;
	}
}

/*
 * Draws the contacts' column: the title, the search field and the list.
 */
static void
view_sidebar(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_contact *contacts;
	size_t indices[PH_VIEW_CONTACTS_MAX];
	struct kl_rect field;
	struct kl_rect list;
	struct kl_rect edge;
	struct kl_rect row;
	struct kl_rect button;
	const char *nothing;
	char number[PH_FILTER_MAX];
	unsigned hit;
	unsigned changes;
	size_t shown;
	size_t total;
	size_t rows;
	size_t i;
	int selected;
	int unread;
	int clicked;
	int dial;

	/* The column's ground and its edge against the timeline (on glass, its card is drawn already). */
	if (!view->glass) {
		kl_canvas_fill(style->canvas, area, PH_COLOR_SIDEBAR);
		edge = *area;
		edge.x = area->x + area->width - 1;
		edge.width = 1;
		kl_canvas_fill(style->canvas, &edge, style->theme->separator);
	}

	/* The title. */
	(void)kl_text_draw(style->text, style->canvas, area->x + 20, area->y + 38, kl_tr("Phone"), strlen(kl_tr("Phone")), PH_VIEW_TEXT_TITLE, 1, style->theme->text);

	/* A new contact: "+" at the right of the title. */
	button.width = 32;
	button.height = 32;
	button.x = area->x + area->width - 16 - button.width;
	button.y = area->y + 14;
	clicked = kl_button(ui, style, PH_ID_ADD, &button, "+", 0U);
	if (clicked)
		ph_view_action(view, PH_ACTION_ADD, now_us);

	/* Asked for with Ctrl+F: it takes the keyboard, and what is typed takes the place of its words. */
	if (view->search_focus) {
		view->search_focus = 0;
		view->search.anchor = 0;
		view->search.caret = view->search.length;
		kl_ui_set_focus(ui, PH_ID_SEARCH, 0U);
	}

	/* The search field; what it holds filters the list. */
	field.x = area->x + 16;
	field.y = area->y + 52;
	field.width = area->width - 32;
	field.height = 32;
	changes = kl_field(ui, style, PH_ID_SEARCH, &field, &view->search, kl_tr("Search"));
	if ((changes & KL_FIELD_CANCELLED) != 0U)
		kl_field_set(&view->search, "");
	if ((changes & (KL_FIELD_CHANGED | KL_FIELD_CANCELLED)) != 0U)
		kl_scroll_move_to(&view->contacts_scroll, 0.0, 0.0, 0, now_us);

	/* Enter or Escape, which ends the search, leaves the field: Up and Down move through the contacts again. */
	if ((changes & (KL_FIELD_SUBMITTED | KL_FIELD_CANCELLED)) != 0U)
		kl_ui_clear_focus(ui);

	/* Enter on a number no conversation has starts one. */
	dial = view_dial_number(view, number, sizeof(number));
	if (dial && (changes & KL_FIELD_SUBMITTED) != 0U) {
		view_dial_open(view, number, now_us);
		dial = 0;
	}

	/* The list's viewport, which scrolls. */
	contacts = ph_contacts(&total);
	shown = view_filtered(view, indices, PH_VIEW_CONTACTS_MAX);
	rows = shown;
	if (dial)
		rows++;
	list.x = area->x;
	list.y = area->y + PH_VIEW_TITLE;
	list.width = area->width - 1;
	list.height = area->height - PH_VIEW_TITLE;
	kl_scroll_set_size(&view->contacts_scroll, (double)list.width, (double)rows * PH_VIEW_ROW + 8.0, (double)list.width, (double)list.height);
	kl_ui_scroll_region(ui, PH_ID_CONTACTS, &list, &view->contacts_scroll);
	kl_canvas_clip_push(style->canvas, &list);

	/* Each row: a click shows the contact (and opens it in a narrow window). */
	for (i = 0; i < shown; i++) {
		/* The row, inset. */
		row.x = list.x + 8;
		row.y = list.y + (int)i * PH_VIEW_ROW - (int)view->contacts_scroll.y;
		row.width = list.width - 16;
		row.height = PH_VIEW_ROW - 4;

		/* A row out of the viewport is not drawn. */
		if (row.y + row.height < list.y || row.y > list.y + list.height)
			continue;

		/* Its input. */
		hit = kl_ui_hit(ui, PH_ID_CONTACT, (uint32_t)indices[i], &row);
		if ((hit & KL_HIT_CLICKED) != 0U) {
			ph_view_select(view, (long)indices[i]);
			view->opened = 1;
		}

		/* The ground under the pointer. */
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, style->theme->hover);

		/* Chosen: the chosen row is not marked in a narrow window, where the list stands alone. */
		selected = 0;
		if ((long)indices[i] == view->selected && !view->narrow)
			selected = 1;

		/* Messages not read (the window marks them read when the timeline is shown). */
		unread = 0;
		if (contacts[indices[i]].unread != 0U)
			unread = 1;

		/* The row's content. */
		view_row(style, &contacts[indices[i]], &row, selected, unread);
	}

	/* Below them, a new conversation with the number typed. */
	if (dial) {
		row.x = list.x + 8;
		row.y = list.y + (int)shown * PH_VIEW_ROW - (int)view->contacts_scroll.y;
		row.width = list.width - 16;
		row.height = PH_VIEW_ROW - 4;
		hit = kl_ui_hit(ui, PH_ID_DIAL, 0U, &row);
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, style->theme->hover);
		view_dial_row(style, number, &row);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view_dial_open(view, number, now_us);
	}

	/* The rows' clip goes, and the bar shows while the list moves. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->contacts_scroll, style->canvas, &list, style->theme, now_us);

	/* Nothing matched, or nobody is there yet. */
	nothing = kl_tr("No contacts match.");
	if (view->search.length == 0U)
		nothing = kl_tr("No contacts yet.");
	if (rows == 0U)
		view_centred(style, area->x + area->width / 2, list.y + 40, nothing, PH_VIEW_TEXT_BODY, 0, style->theme->text_faint);
}

/*
 * Draws one contact's row: the picture, the name, the time of the latest
 * item and a line of it; a dot when there are messages not read.
 */
static void
view_row(
	const struct kl_style *style,
	const struct ph_contact *contact,
	const struct kl_rect *row,
	int selected,
	int unread)
{
	const struct ph_item *last;
	const char *when;
	const char *line;
	const char *label;
	char day[64];
	char preview[1024];
	size_t preview_length;
	kl_color ink;
	kl_color soft;
	int time_width;
	int preview_width;
	int left;
	int today;
	int label_room;

	/* The colors of the words. */
	ink = style->theme->text;
	soft = style->theme->text_secondary;

	/* The selection under a chosen row, as Files shows it. */
	if (selected)
		kl_canvas_round(style->canvas, (float)row->x, (float)row->y, (float)row->width, (float)row->height, 10.0f, style->theme->selection);

	/* The dot of messages not read. */
	if (unread)
		kl_canvas_circle(style->canvas, (float)row->x + 7.0f, (float)row->y + (float)row->height / 2.0f, 4.0f, style->theme->accent);

	/* The picture. */
	view_avatar(style, contact, row->x + 14 + 22, row->y + row->height / 2, 22);

	/* The latest item, and a line of it ("No messages yet" without one). */
	left = row->x + 70;
	time_width = 0;
	line = kl_tr("No messages yet");
	if (contact->item_count != 0U) {
		/* The latest item's line and the day it happened. */
		last = &contact->items[contact->item_count - 1U];
		line = view_preview(last);
		view_day(last, day, sizeof(day));
		when = day;
		today = strcmp(last->day, "Today");

		/* Today's shows its time instead. */
		if (today == 0)
			when = last->time;

		/* The time at the right. */
		time_width = kl_text_width(style->text, when, strlen(when), PH_VIEW_TEXT_SMALL, 0);
		(void)kl_text_draw(style->text, style->canvas, row->x + row->width - 12 - time_width, row->y + 26, when, strlen(when), PH_VIEW_TEXT_SMALL, 0, soft);
	}

	/* Identifies a read-only name imported from the paired phone. */
	label_room = 0;
	if (contact->phone_named) {
		label = kl_tr("Phone");
		label_room = kl_text_width(style->text, label, strlen(label), PH_VIEW_TEXT_SMALL, 0) + 8;
		if (label_room < 45)
			label_room = 45;
		(void)kl_text_draw(style->text, style->canvas, row->x + row->width - label_room, row->y + 47, label, strlen(label), PH_VIEW_TEXT_SMALL, 0, soft);
	}

	/* Reserves space for the imported-name label in the preview line. */
	preview_width = row->width - 82 - label_room;

	/* Shows only the first logical line, with a complete UTF-8 prefix. */
	if (line == NULL)
		line = "";
	preview_length = strcspn(line, "\r\n");
	if (preview_length >= sizeof(preview)) {
		preview_length = sizeof(preview) - 1U;
		while (preview_length > 0U && ((unsigned char)line[preview_length] & 0xc0U) == 0x80U)
			preview_length--;
	}

	/* Copies the bounded first line into the fitting renderer. */
	memcpy(preview, line, preview_length);
	preview[preview_length] = '\0';

	/* The name, and the line under it. */
	(void)kl_text_draw_fit(style->text, style->canvas, left, row->y + 26, ph_contact_name(contact), PH_VIEW_TEXT_NAME, 1, row->width - 70 - time_width - 20, ink);
	(void)kl_text_draw_fit(style->text, style->canvas, left, row->y + 47, preview, PH_VIEW_TEXT_BODY - 1U, 0, preview_width, soft);
}

/*
 * Draws a contact's picture: a circle of its color with its initials.
 */
static void
view_avatar(
	const struct kl_style *style,
	const struct ph_contact *contact,
	int cx,
	int cy,
	int radius)
{
	unsigned pixels;
	int width;
	int baseline;

	/* The circle. */
	kl_canvas_circle(style->canvas, (float)cx, (float)cy, (float)radius, contact->color);

	/* The initials in the middle. */
	pixels = (unsigned)(radius * 7 / 10);
	width = kl_text_width(style->text, contact->initials, strlen(contact->initials), pixels, 1);
	baseline = kl_text_center(pixels, cy - radius, 2 * radius);
	(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, contact->initials, strlen(contact->initials), pixels, 1, PH_COLOR_WHITE);
}

/*
 * Draws the timeline's side: the header, the items and the field, or a
 * word when no contact is shown.
 */
static void
view_conversation(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_contact *contacts;
	const struct ph_contact *contact;
	struct kl_rect header;
	struct kl_rect timeline;
	struct kl_rect composer;
	size_t count;

	int composer_height;
	size_t draft_count;

	/* A new contact being added. */
	if (view->adding) {
		view_new_contact(view, ui, style, area, now_us);
		return;
	}

	/* No contact shown. */
	contacts = ph_contacts(&count);
	if (count == 0U) {
		view_empty(style, area, kl_tr("No contacts yet"), kl_tr("Add one with + at the top of the list."));
		return;
	}

	/* None chosen. */
	if (view->selected < 0 || (size_t)view->selected >= count) {
		view_empty(style, area, kl_tr("No conversation"), kl_tr("Choose a contact at the left."));
		return;
	}

	/* The three bands: the header, the items, the field. */
	contact = &contacts[view->selected];
	header = *area;
	header.height = PH_VIEW_HEADER;
	composer = *area;
	composer_height = PH_VIEW_COMPOSER;
	draft_count = ph_draft_count(view, contact->id);
	if (draft_count != 0U)
		composer_height += 54;
	composer.y = area->y + area->height - composer_height;
	composer.height = composer_height;
	timeline = *area;
	timeline.y = area->y + PH_VIEW_HEADER;
	timeline.height = area->height - PH_VIEW_HEADER - composer_height;
	view_timeline(view, ui, style, contact, &timeline, now_us);
	view_header(view, ui, style, contact, &header, now_us);
	view_composer(view, ui, style, contact, &composer, now_us);

	/* The plus's two choices over the conversation, on top of everything in it. */
	if (view->attach_choices)
		view_attach_choices(view, ui, style, area, &composer, now_us);
}

/*
 * Draws the timeline's header: back (in a narrow window), the picture, the
 * name, the number and the way the latest message went, and the call
 * button.
 */
static void
view_header(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct ph_contact *contact,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_item *message;
	struct kl_rect edge;
	struct kl_rect button;
	char line[128];
	kl_color ground;
	unsigned hit;
	int left;

	/* The band (white on an opaque window), its edge against the items (inset on glass). */
	edge = *area;
	edge.y = area->y + area->height - 1;
	edge.height = 1;
	if (view->glass) {
		edge.x += PH_VIEW_SIDE;
		edge.width -= 2 * PH_VIEW_SIDE;
		kl_canvas_fill(style->canvas, &edge, style->theme->row_separator);
	} else {
		kl_canvas_fill(style->canvas, area, PH_COLOR_SURFACE);
		kl_canvas_fill(style->canvas, &edge, style->theme->separator);
	}

	/* Back to the list, in a narrow window. */
	left = area->x + 16;
	if (view->narrow) {
		button.x = area->x + 6;
		button.y = area->y + 12;
		button.width = 40;
		button.height = 40;
		hit = kl_ui_hit(ui, PH_ID_BACK, 0U, &button);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view->opened = 0;
		kl_icon_draw(style->canvas, KL_ICON_BACK, (float)button.x + 8.0f, (float)button.y + 8.0f, 24.0f, style->theme->accent);
		left = area->x + 50;
	}

	/* The picture, the name, and the number with the way messages go. */
	view_avatar(style, contact, left + 20, area->y + area->height / 2, 20);
	(void)kl_text_draw_fit(style->text, style->canvas, left + 52, area->y + 28, ph_contact_name(contact), PH_VIEW_TEXT_HEADER, 1, area->width - (left - area->x) - 120, style->theme->text);
	message = view_last_message(contact);
	if (message == NULL)
		(void)snprintf(line, sizeof(line), "%s", contact->number);
	else
		(void)snprintf(line, sizeof(line), "%s \xc2\xb7 %s", contact->number, view_channel_name(message->channel));
	(void)kl_text_draw_fit(style->text, style->canvas, left + 52, area->y + 47, line, PH_VIEW_TEXT_SMALL, 0, area->width - (left - area->x) - 120, style->theme->text_secondary);

	/* The call button: a handset in a soft circle of the accent. */
	button.x = area->x + area->width - 58;
	button.y = area->y + 12;
	button.width = 40;
	button.height = 40;
	hit = kl_ui_hit(ui, PH_ID_CALL, 0U, &button);
	if ((hit & KL_HIT_CLICKED) != 0U)
		ph_view_action(view, PH_ACTION_CALL, now_us);
	ground = KL_RGBA(style->theme->accent, 28);
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		ground = KL_RGBA(style->theme->accent, 56);
	kl_canvas_circle(style->canvas, (float)button.x + 20.0f, (float)button.y + 20.0f, 20.0f, ground);
	view_handset(style->canvas, (float)button.x + 11.0f, (float)button.y + 11.0f, 18.0f, style->theme->accent);
}

/*
 * Draws the items of a timeline in its band, scrolled; at its end after a
 * contact is chosen.
 */
static void
view_timeline(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct ph_contact *contact,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_item *previous;
	int *grown;
	double limit;
	double old_y;
	double old_limit;
	double anchor_frac;
	double target_y;
	size_t anchor_index;
	size_t i;
	int content;
	int height;
	int kept;
	int y;
	int preserve;
	int at_end;
	int have_item_anchor;
	int old_content;
	int pos;
	int item_height;
	int new_anchor_pos;
	int new_anchor_height;

	/* A timeline with nothing in it. */
	if (contact->item_count == 0U) {
		view->timeline_valid = 0;
		view_empty(style, area, kl_tr("No messages yet"), kl_tr("Write a message or call to start."));
		return;
	}

	/* Checks whether only the width changed for the same conversation and item count. */
	preserve = 0;
	if (!view->to_end &&
	    view->timeline_valid &&
	    view->timeline_contact == view->selected &&
	    view->timeline_count == contact->item_count &&
	    view->timeline_width != area->width)
		preserve = 1;

	/* Samples scroll position and the top visible item from previous item_heights before re-measuring. */
	at_end = 0;
	have_item_anchor = 0;
	old_y = 0.0;
	old_content = 0;
	anchor_index = 0U;
	anchor_frac = 0.0;
	if (preserve) {
		old_y = view->timeline_scroll.y;
		old_limit = kl_scroll_limit_y(&view->timeline_scroll);
		old_content = view->timeline_content;
		if (old_limit > 0.0 && old_limit - old_y <= 2.0) {
			at_end = 1;
		} else if (view->timeline_has_heights &&
			   view->item_heights != NULL &&
			   view->item_heights_room >= contact->item_count) {
			/* Walks the previous widths' heights to find the first visible item and its offset fraction. */
			pos = 0;
			anchor_index = contact->item_count - 1U;
			anchor_frac = 1.0;
			for (i = 0U; i < contact->item_count; i++) {
				item_height = view->item_heights[i];
				if ((double)(pos + item_height) > old_y) {
					anchor_index = i;
					if (item_height > 0 && old_y > (double)pos)
						anchor_frac = (old_y - (double)pos) / (double)item_height;
					else
						anchor_frac = 0.0;
					break;
				}
				pos += item_height;
			}
			have_item_anchor = 1;
		}
	}

	/* Room to keep each item's height, so that it is measured once in the frame (without it, measured twice). */
	if (view->item_heights_room < contact->item_count) {
		grown = realloc(view->item_heights, contact->item_count * sizeof(*grown));
		if (grown != NULL) {
			view->item_heights = grown;
			view->item_heights_room = contact->item_count;
		}
	}
	kept = 0;
	if (view->item_heights_room >= contact->item_count)
		kept = 1;

	/* The items' height, measured without drawing. */
	new_anchor_pos = 0;
	new_anchor_height = 0;
	content = 0;
	previous = NULL;
	for (i = 0; i < contact->item_count; i++) {
		/* One item, below the one before. */
		height = view_item(style,
				   &contact->items[i],
				   previous,
				   area->x,
				   0,
				   area->width,
				   0,
				   view,
				   ui,
				   i,
				   area);
		if (have_item_anchor && i == anchor_index) {
			new_anchor_pos = content;
			new_anchor_height = height;
		}
		if (kept)
			view->item_heights[i] = height;
		content += height;
		previous = &contact->items[i];
	}

	/* The scroll's sizes, and its end or preserved visible item after resizing. */
	content += PH_VIEW_SIDE;
	kl_scroll_set_size(&view->timeline_scroll, (double)area->width, (double)content, (double)area->width, (double)area->height);
	if (view->to_end) {
		view->to_end = 0;
		limit = kl_scroll_limit_y(&view->timeline_scroll);
		kl_scroll_move_to(&view->timeline_scroll, 0.0, limit, 0, now_us);
	} else if (preserve) {
		if (at_end) {
			limit = kl_scroll_limit_y(&view->timeline_scroll);
			kl_scroll_move_to(&view->timeline_scroll, 0.0, limit, 0, 0);
		} else if (have_item_anchor) {
			target_y = (double)new_anchor_pos + anchor_frac * (double)new_anchor_height;
			kl_scroll_move_to(&view->timeline_scroll, 0.0, target_y, 0, 0);
		} else if (old_content > 0) {
			target_y = old_y * (double)content / (double)old_content;
			kl_scroll_move_to(&view->timeline_scroll, 0.0, target_y, 0, 0);
		}
	}

	/* Remembers this frame's timeline layout for the next width change. */
	view->timeline_valid = 1;
	view->timeline_contact = view->selected;
	view->timeline_count = contact->item_count;
	view->timeline_width = area->width;
	view->timeline_content = content;
	view->timeline_has_heights = kept;

	/* The viewport takes the wheel and a finger's drag. */
	kl_ui_scroll_region(ui, PH_ID_TIMELINE, area, &view->timeline_scroll);
	kl_canvas_clip_push(style->canvas, area);

	/* Each item, drawn where it is. */
	y = area->y - (int)view->timeline_scroll.y;
	previous = NULL;
	for (i = 0; i < contact->item_count; i++) {
		/* One item; those out of the band are only placed by the height measured above. */
		if (kept) {
			height = view->item_heights[i];
		} else {
			height = view_item(style,
					   &contact->items[i],
					   previous,
					   area->x,
					   y,
					   area->width,
					   0,
					   view,
					   ui,
					   i,
					   area);
		}
		if (y + height >= area->y && y <= area->y + area->height) {
			(void)view_item(style,
					&contact->items[i],
					previous,
					area->x,
					y,
					area->width,
					1,
					view,
					ui,
					i,
					area);
		}

		/* Position the following item below this completed row. */
		y += height;
		previous = &contact->items[i];
	}

	/* The clip goes, and the bar shows while the items move. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->timeline_scroll, style->canvas, area, style->theme, now_us);
}

/*
 * Lays out (and draws, when asked) one item of a timeline at a top edge:
 * the space after the one before, the date when the day changed, and the
 * item.  Returns the height it takes.
 */
static int
view_item(
	const struct kl_style *style,
	const struct ph_item *item,
	const struct ph_item *previous,
	int x,
	int y,
	int width,
	int draw,
	struct ph_view *view,
	struct kl_ui *ui,
	size_t slot,
	const struct kl_rect *viewport)
{
	char line[192];
	char day[64];
	int height;
	int same;

	/* Whether the day changed since the item before. */
	same = 1;
	if (previous != NULL)
		same = strcmp(previous->day, item->day);

	/* The first item, or a new day: the date, the time and the way it went, in the middle. */
	if (previous == NULL || same != 0) {
		/* The words of the date. */
		if (draw) {
			view_day(item, day, sizeof(day));
			(void)snprintf(line, sizeof(line), "%s \xc2\xb7 %s %s", view_channel_name(item->channel), day, item->time);
			view_centred(style, x + width / 2, y + 30, line, PH_VIEW_TEXT_SMALL, 0, style->theme->text_secondary);
		}

		/* The date's band. */
		height = 44;
	} else if (previous->outgoing == item->outgoing && previous->kind == PH_TEXT && item->kind == PH_TEXT) {
		/* Messages one after another from the same side stand close. */
		height = 3;
	} else {
		/* Anything else stands apart. */
		height = 10;
	}

	/* The item itself. */
	switch (item->kind) {
	case PH_TEXT:
		/* Media-only messages need no empty caption bubble. */
		if (item->media_count > 0U &&
		    (item->text == NULL || item->text[0] == '\0'))
			break;
		height += view_text(view, ui, style, item, slot, viewport, x, y + height, width, draw);
		break;
	case PH_CALL:
		height += view_call(style, item, x, y + height, width, draw);
		break;
	case PH_PHOTO:
		height += view_photo(style, item, x, y + height, width, draw);
		break;
	case PH_FILE:
		height += view_file(style, item, x, y + height, width, draw);
		break;
	default:
		break;
	}

	/* Received media appears under its caption in the same timeline item. */
	if (item->media_count > 0U) {
		height += view_media(style,
				     item,
				     x,
				     y + height,
				     width,
				     draw,
				     view,
				     ui,
				     slot,
				     viewport);
	}

	/* The height of the space and the item. */
	return height;
}

/*
 * Lays out (and draws) a message: its words broken into lines in a bubble
 * at its side, and under one's own its state.  Its web links are underlined
 * and take a click.  Returns its height.
 */
static int
view_text(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct ph_item *item,
	size_t slot,
	const struct kl_rect *viewport,
	int x,
	int y,
	int width,
	int draw)
{
	struct kl_text_line metrics;
	size_t starts[PH_VIEW_LINES_MAX];
	size_t lengths[PH_VIEW_LINES_MAX];
	const char *text;
	const char *detail;
	struct ph_request *request;
	struct kl_rect bubble;
	struct kl_rect part;
	struct kl_rect under;
	kl_color ground;
	kl_color ink;
	float tail;
	unsigned hit;
	size_t link;
	size_t link_length;
	size_t from;
	size_t to;
	uint32_t parts;
	int top;
	int step;
	size_t count;
	size_t at;
	size_t length;
	size_t shown;
	size_t line_length;
	size_t i;
	int widest;
	int line_width;
	int bubble_width;
	int bubble_height;
	int left;
	int detail_width;
	int height;

	/* The widest a bubble may be: a share of the timeline, within limits. */
	widest = (int)((double)width * PH_VIEW_BUBBLE_SHARE);
	if (widest > PH_VIEW_BUBBLE_MAX)
		widest = PH_VIEW_BUBBLE_MAX;
	else if (widest < PH_VIEW_BUBBLE_MIN)
		widest = PH_VIEW_BUBBLE_MIN;

	/* Its words', within its margins. */
	widest -= 2 * PH_VIEW_PAD_X;

	/* The lines, and the widest of them (a line's last space not counted). */
	text = item->text;
	if (text == NULL)
		text = "";
	length = strlen(text);
	count = 0;
	at = 0;
	bubble_width = 0;
	while (at < length && count < PH_VIEW_LINES_MAX) {
		/* Measures one logical line before asking the generic word wrapper. */
		line_length = strcspn(text + at, "\r\n");
		line_width = kl_text_width(style->text, text + at, line_length, PH_VIEW_TEXT_BODY, 0);
		shown = line_length;
		if (line_width > widest)
			shown = kl_text_break(style->text, text + at, PH_VIEW_TEXT_BODY, 0, widest);

		/* A nonempty oversized word still advances at least one character. */
		if (shown == 0U && line_length != 0U)
			shown = 1;

		/* Where it starts, and its length without the space it breaks at. */
		starts[count] = at;
		lengths[count] = shown;
		if (shown > 0U && text[at + shown - 1U] == ' ')
			lengths[count] = shown - 1U;

		/* Its width, the widest so far making the bubble's. */
		line_width = kl_text_width(style->text, text + at, lengths[count], PH_VIEW_TEXT_BODY, 0);
		if (line_width > bubble_width)
			bubble_width = line_width;

		/* The next line. */
		count++;
		at += shown;

		/* Consumes the line separator without drawing either CR or LF. */
		if (shown == line_length) {
			if (at < length && text[at] == '\r')
				at++;
			if (at < length && text[at] == '\n')
				at++;
		}
	}

	/* The bubble's size: its lines in its margins, one line's height at least. */
	kl_text_metrics(style->text, PH_VIEW_TEXT_BODY, &metrics);
	bubble_width += 2 * PH_VIEW_PAD_X;
	bubble_height = (int)count * (metrics.height + 2) + 2 * PH_VIEW_PAD_Y;
	if (bubble_height < 36)
		bubble_height = 36;

	/* Its side: one's own at the right. */
	left = x + PH_VIEW_SIDE;
	if (item->outgoing)
		left = x + width - PH_VIEW_SIDE - bubble_width;

	/* Its height, with the state under one's own. */
	height = bubble_height;
	if (item->outgoing && item->detail != NULL)
		height += 18;

	/* Measured only. */
	if (!draw)
		return height;

	/* The colors: the person's light (see-through on glass), one's own the accent over RCS and teal over the carrier. */
	ground = PH_COLOR_INCOMING;
	if (style->glass)
		ground = PH_COLOR_INCOMING_GLASS;
	ink = style->theme->text;
	if (item->outgoing) {
		ground = PH_COLOR_SMS;
		if (item->channel == PH_RCS)
			ground = PH_COLOR_RCS;
		ink = PH_COLOR_WHITE;
	}

	/* The bubble, its lower corner on the sender's side nearly square, and its lines. */
	kl_canvas_round(style->canvas, (float)left, (float)y, (float)bubble_width, (float)bubble_height, PH_VIEW_RADIUS, ground);
	tail = (float)left;
	if (item->outgoing)
		tail = (float)(left + bubble_width) - PH_VIEW_RADIUS;
	kl_canvas_round(style->canvas, tail, (float)(y + bubble_height) - PH_VIEW_RADIUS, PH_VIEW_RADIUS, PH_VIEW_RADIUS, PH_VIEW_TAIL, ground);
	for (i = 0; i < count; i++) {
		/* One line. */
		(void)kl_text_draw(style->text, style->canvas, left + PH_VIEW_PAD_X,
				   y + (bubble_height - (int)count * (metrics.height + 2)) / 2 + (int)i * (metrics.height + 2) + metrics.ascent + 1,
				   text + starts[i],
				   lengths[i],
				   PH_VIEW_TEXT_BODY,
				   0,
				   ink);
	}

	/* The bubble takes a right press. */
	bubble.x = left;
	bubble.y = y;
	bubble.width = bubble_width;
	bubble.height = bubble_height;
	view_spot_add(view, &bubble, viewport, item->serial, 0U, 0U);

	/* Each link, wherever its lines broke it. */
	top = y + (bubble_height - (int)count * (metrics.height + 2)) / 2;
	step = metrics.height + 2;
	parts = 0U;
	link = 0U;
	for (;;) {
		link_length = view_link_next(text, link, &link);
		if (link_length == 0U)
			break;

		/* The part of it on each line: underlined, clicked and pressed. */
		for (i = 0; i < count && parts < PH_VIEW_LINK_SPOTS; i++) {
			from = starts[i];
			if (link > from)
				from = link;
			to = starts[i] + lengths[i];
			if (link + link_length < to)
				to = link + link_length;
			if (from >= to)
				continue;
			part.x = left + PH_VIEW_PAD_X + kl_text_width(style->text, text + starts[i], from - starts[i], PH_VIEW_TEXT_BODY, 0);
			part.y = top + (int)i * step;
			part.width = kl_text_width(style->text, text + from, to - from, PH_VIEW_TEXT_BODY, 0);
			part.height = step;
			under = part;
			under.y += metrics.ascent + 3;
			under.height = 1;
			kl_canvas_fill(style->canvas, &under, ink);
			view_spot_add(view, &part, viewport, item->serial, link, link_length);

			/* A click opens it (the second of a double click does not open it again). */
			hit = 0U;
			if (view_rect_cut(&part, viewport))
				hit = kl_ui_hit_still(ui, PH_ID_LINK, (uint32_t)slot * PH_VIEW_LINK_SPOTS + parts, &part);
			parts++;
			if ((hit & KL_HIT_CLICKED) == 0U || (hit & KL_HIT_DOUBLE) != 0U)
				continue;
			if (view->request_count == PH_REQUESTS_MAX || link_length >= sizeof(request->path))
				continue;
			view_request(view, PH_ACTION_OPEN_LINK, view->selected);
			request = &view->requests[view->request_count - 1U];
			memcpy(request->path, text + link, link_length);
		}
		link += link_length;
	}

	/* One's own message's state, under it at the right. */
	if (item->outgoing && item->detail != NULL) {
		detail = kl_tr(item->detail);
		detail_width = kl_text_width(style->text, detail, strlen(detail), PH_VIEW_TEXT_SMALL - 1U, 0);
		(void)kl_text_draw(style->text, style->canvas, x + width - PH_VIEW_SIDE - 4 - detail_width, y + bubble_height + 14, detail, strlen(detail), PH_VIEW_TEXT_SMALL - 1U, 0, style->theme->text_faint);
	}

	/* The bubble's height, with the state. */
	return height;
}

/*
 * Finds the first web link of a message at or after a byte: http:// or
 * https:// in either case and the characters of a URL after it, without
 * the marks that end a sentence.  Returns its length and gives its start,
 * or 0 for none.
 */
static size_t
view_link_next(
	const char *text,
	size_t from,
	size_t *start)
{
	const char *found;
	size_t scheme;
	size_t length;
	int stops;
	int same;

	/* Each place either scheme may stand. */
	for (found = text + from; *found != '\0'; found++) {
		/* One of the two schemes opened. */
		scheme = 0U;
		same = strncasecmp(found, "http://", 7U);
		if (same == 0)
			scheme = 7U;
		same = strncasecmp(found, "https://", 8U);
		if (same == 0)
			scheme = 8U;

		/* Its end, and something after the scheme. */
		if (scheme != 0U) {
			length = scheme;
			stops = view_link_stops(found + length);
			while (!stops) {
				length++;
				stops = view_link_stops(found + length);
			}
			length = view_link_trim(found, scheme, length);
			if (length > scheme) {
				*start = (size_t)(found - text);
				return length;
			}
		}
	}

	/* No link. */
	return 0U;
}

/*
 * Tells whether a link ends before this byte: the end, or a byte that a
 * URL does not hold (RFC 3986), as each of Japanese text that goes on
 * without a space.
 */
static int
view_link_stops(
	const char *at)
{
	const char *mark;

	/* A letter or a digit. */
	if ((*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z') || (*at >= '0' && *at <= '9'))
		return 0;

	/* The end, and any other byte but the marks of a URL. */
	if (*at == '\0')
		return 1;
	mark = strchr("-._~:/?#[]@!$&'()*+,;=%", *at);
	if (mark == NULL)
		return 1;

	/* One of the marks. */
	return 0;
}

/*
 * Gives a link's length without the marks at its end that belong to the
 * sentence around it.  A closing bracket stays when the link opened it.
 */
static size_t
view_link_trim(
	const char *link,
	size_t scheme,
	size_t length)
{
	const char *mark;
	size_t index;
	size_t open;

	/* One mark after another, while any is at the end. */
	while (length > scheme) {
		/* Any mark but a closing bracket goes. */
		mark = strchr(".,;:!?'", link[length - 1U]);
		if (mark != NULL) {
			length--;
			continue;
		}

		/* Anything else ends the link. */
		if (link[length - 1U] != ')')
			break;

		/* The brackets open before the closing one at the end. */
		open = 0U;
		for (index = scheme; index < length - 1U; index++) {
			if (link[index] == '(')
				open++;
			else if (link[index] == ')' && open > 0U)
				open--;
		}

		/* The link's own bracket stays, the sentence's goes. */
		if (open > 0U)
			break;
		length--;
	}

	/* What is left. */
	return length;
}

/* Keeps a bubble's or a link's visible place for a press (without room, it takes none). */
static void
view_spot_add(
	struct ph_view *view,
	const struct kl_rect *rect,
	const struct kl_rect *viewport,
	unsigned long serial,
	size_t start,
	size_t length)
{
	struct kl_rect shown;
	int visible;

	/* The part inside the timeline. */
	shown = *rect;
	visible = view_rect_cut(&shown, viewport);
	if (!visible || view->spot_count == PH_SPOTS_MAX)
		return;

	/* Kept. */
	view->spots[view->spot_count].rect = shown;
	view->spots[view->spot_count].serial = serial;
	view->spots[view->spot_count].start = start;
	view->spots[view->spot_count].length = length;
	view->spot_count++;
}

/* Cuts a rectangle to the viewport's height; 0 when none of it shows. */
static int
view_rect_cut(
	struct kl_rect *rect,
	const struct kl_rect *viewport)
{
	/* The top, then the bottom. */
	if (rect->y < viewport->y) {
		rect->height -= viewport->y - rect->y;
		rect->y = viewport->y;
	}
	if (rect->y + rect->height > viewport->y + viewport->height)
		rect->height = viewport->y + viewport->height - rect->y;
	if (rect->height <= 0)
		return 0;

	/* Succeeded: some of it shows. */
	return 1;
}

/* Frees the words and link the context menu was about. */
static void
view_menu_forget(
	struct ph_view *view)
{
	free(view->menu_text);
	view->menu_text = NULL;
	free(view->menu_link);
	view->menu_link = NULL;
}

/*
 * Lays out (and draws) a call: a card at its side with a handset, what
 * kind of call it was, the way it went and how long it lasted.  Returns
 * its height.
 */
static int
view_call(
	const struct kl_style *style,
	const struct ph_item *item,
	int x,
	int y,
	int width,
	int draw)
{
	const char *title;
	char line[192];
	kl_color ground;
	kl_color tone;
	int card_width;
	int left;

	/* The card's size and side. */
	card_width = 236;
	left = x + PH_VIEW_SIDE;
	if (item->outgoing)
		left = x + width - PH_VIEW_SIDE - card_width;

	/* Measured only. */
	if (!draw)
		return 56;

	/* What kind of call: a call not answered is a missed one, in red. */
	tone = style->theme->good;
	if (item->outgoing && item->detail == NULL) {
		title = kl_tr("Not answered");
		tone = style->theme->text_secondary;
	} else if (item->outgoing) {
		title = kl_tr("Outgoing call");
	} else if (item->detail == NULL) {
		title = kl_tr("Missed call");
		tone = style->theme->danger;
	} else {
		title = kl_tr("Incoming call");
	}

	/* The card, the handset in its circle, and the words. */
	ground = PH_COLOR_CARD;
	if (style->glass)
		ground = PH_COLOR_CARD_GLASS;
	kl_canvas_round(style->canvas, (float)left, (float)y, (float)card_width, 56.0f, 16.0f, ground);
	kl_canvas_round_border(style->canvas, (float)left, (float)y, (float)card_width, 56.0f, 16.0f, 1.0f, style->theme->panel_edge);
	kl_canvas_circle(style->canvas, (float)left + 30.0f, (float)y + 28.0f, 18.0f, tone);
	view_handset(style->canvas, (float)left + 22.0f, (float)y + 20.0f, 16.0f, PH_COLOR_WHITE);
	(void)kl_text_draw(style->text, style->canvas, left + 58, y + 24, title, strlen(title), PH_VIEW_TEXT_BODY, 1, style->theme->text);
	if (item->detail != NULL)
		(void)snprintf(line, sizeof(line), "%s \xc2\xb7 %s \xc2\xb7 %s", view_channel_name(item->channel), item->time, kl_tr(item->detail));
	else
		(void)snprintf(line, sizeof(line), "%s \xc2\xb7 %s", view_channel_name(item->channel), item->time);
	(void)kl_text_draw_fit(style->text, style->canvas, left + 58, y + 43, line, PH_VIEW_TEXT_SMALL, 0, card_width - 70, style->theme->text_secondary);

	/* The card's height. */
	return 56;
}

/*
 * Lays out (and draws) a picture: the mock has none, so a drawn landscape
 * stands for it, with its caption under it.  Returns its height.
 */
static int
view_photo(
	const struct kl_style *style,
	const struct ph_item *item,
	int x,
	int y,
	int width,
	int draw)
{
	float mountains[14];
	struct kl_rect band;
	kl_color sky_top;
	kl_color sky_bottom;
	kl_color hill;
	kl_color ground;
	float left;
	float top;
	int picture_width;
	int picture_height;
	int height;
	int caption_width;

	/* The picture's size, with the caption's line. */
	picture_width = 240;
	picture_height = 160;
	height = picture_height;
	if (item->text != NULL)
		height += 20;

	/* Its side: one's own at the right. */
	left = (float)(x + PH_VIEW_SIDE);
	top = (float)y;
	if (item->outgoing)
		left = (float)(x + width - PH_VIEW_SIDE - picture_width);

	/* Measured only. */
	if (!draw)
		return height;

	/* The colours: a river's morning, or a warm evening for a picture with a caption. */
	sky_top = KL_RGB(0x8ec5f2);
	sky_bottom = KL_RGB(0xf6dcb0);
	hill = KL_RGB(0x4f7f6a);
	ground = KL_RGB(0x5b9bd5);
	if (item->text != NULL) {
		sky_top = KL_RGB(0xf2a65a);
		sky_bottom = KL_RGB(0xfbe3b8);
		hill = KL_RGB(0x9c4f2e);
		ground = KL_RGB(0xd9a066);
	}

	/* The sky, the sun, the hills and the water or the field. */
	kl_canvas_round_gradient(style->canvas, left, top, (float)picture_width, (float)picture_height, PH_VIEW_RADIUS, sky_top, sky_bottom);
	kl_canvas_circle(style->canvas, left + 178.0f, top + 46.0f, 18.0f, KL_RGBA(0xffffff, 200));
	mountains[0] = left;
	mountains[1] = top + 118.0f;
	mountains[2] = left + 62.0f;
	mountains[3] = top + 66.0f;
	mountains[4] = left + 104.0f;
	mountains[5] = top + 98.0f;
	mountains[6] = left + 150.0f;
	mountains[7] = top + 72.0f;
	mountains[8] = left + (float)picture_width;
	mountains[9] = top + 116.0f;
	mountains[10] = left + (float)picture_width;
	mountains[11] = top + 124.0f;
	mountains[12] = left;
	mountains[13] = top + 124.0f;
	kl_canvas_polygon(style->canvas, mountains, 7, hill);
	kl_canvas_round(style->canvas, left, top + 118.0f, (float)picture_width, (float)picture_height - 118.0f, PH_VIEW_RADIUS, ground);
	band.x = (int)left;
	band.y = (int)top + 118;
	band.width = picture_width;
	band.height = 12;
	kl_canvas_fill(style->canvas, &band, ground);

	/* The caption under it. */
	if (item->text != NULL) {
		caption_width = kl_text_width(style->text, item->text, strlen(item->text), PH_VIEW_TEXT_SMALL, 0);
		if (item->outgoing)
			left = (float)(x + width - PH_VIEW_SIDE - caption_width);
		(void)kl_text_draw(style->text, style->canvas, (int)left + 4, y + picture_height + 15, item->text, strlen(item->text), PH_VIEW_TEXT_SMALL, 0, style->theme->text_secondary);
	}

	/* The picture's height, with the caption. */
	return height;
}

/*
 * Gives a visible original's fitted preview: the one kept, or, the first
 * time, an empty image while keiland-preview makes it (*loading set when
 * loading is not NULL; the
 * window follows it with ph_view_media_follow).  A preview that could not
 * be made stays empty until its slot is reused.
 */
static const struct kl_image *
view_media_picture(
	const char *path,
	int *loading)
{
	struct view_media_picture *kept;
	size_t index;
	int same;

	/* Already kept, being made, or refused. */
	for (index = 0U; index < VIEW_MEDIA_KEPT; index++) {
		same = strcmp(path, view_media_pictures[index].path);
		if (same == 0) {
			if (loading != NULL)
				*loading = view_media_pictures[index].state != VIEW_MEDIA_DONE;
			return &view_media_pictures[index].image;
		}
	}

	/* Replaces the next bounded slot, giving up what it was making. */
	kept = &view_media_pictures[view_media_next];
	view_media_next = (view_media_next + 1U) % VIEW_MEDIA_KEPT;
	view_media_forget(kept);
	(void)snprintf(kept->path, sizeof(kept->path), "%s", path);
	kept->state = VIEW_MEDIA_WAITING;

	/* Started when a maker is free. */
	view_media_start();
	if (loading != NULL)
		*loading = 1;
	return &kept->image;
}

/* Starts the waiting previews while fewer than VIEW_MEDIA_MAKERS are being made. */
static void
view_media_start(
	void)
{
	struct preview_request request;
	struct view_media_picture *kept;
	size_t making;
	size_t index;
	int error;

	/* The ones being made. */
	making = 0U;
	for (index = 0U; index < VIEW_MEDIA_KEPT; index++) {
		if (view_media_pictures[index].state == VIEW_MEDIA_MAKING)
			making++;
	}

	/* The waiting ones, in the slots' order, while there is room. */
	memset(&request, 0, sizeof(request));
	request.width = VIEW_MEDIA_SIDE;
	request.height = VIEW_MEDIA_SIDE;
	for (index = 0U; index < VIEW_MEDIA_KEPT && making < VIEW_MEDIA_MAKERS; index++) {
		kept = &view_media_pictures[index];
		if (kept->state != VIEW_MEDIA_WAITING)
			continue;

		/* One that cannot be started is done, empty. */
		error = preview_picture_begin(kept->path, &request, &kept->pending);
		if (error != 0) {
			kept->state = VIEW_MEDIA_DONE;
			continue;
		}

		/* Being made. */
		kept->state = VIEW_MEDIA_MAKING;
		making++;
	}
}

/* Empties a slot: its preview released, one being made given up. */
static void
view_media_forget(
	struct view_media_picture *kept)
{
	/* The child, still at work, ended. */
	if (kept->state == VIEW_MEDIA_MAKING)
		preview_picture_cancel(&kept->pending);

	/* The slot, empty. */
	kl_image_release(&kept->image);
	kept->path[0] = '\0';
	kept->state = VIEW_MEDIA_DONE;
}

/*
 * Follows the previews being made without waiting, and starts the waiting
 * ones.  Returns nonzero when one was finished (the window is drawn again).
 */
int
ph_view_media_follow(
	void)
{
	struct preview_picture picture;
	struct view_media_picture *kept;
	size_t index;
	int finished;
	int changed;
	int error;

	/* Each one being made. */
	changed = 0;
	for (index = 0U; index < VIEW_MEDIA_KEPT; index++) {
		kept = &view_media_pictures[index];
		if (kept->state != VIEW_MEDIA_MAKING)
			continue;
		finished = preview_picture_follow(&kept->pending, &picture, &error);
		if (!finished)
			continue;

		/* Made (already fitted), or refused: done either way. */
		if (error == 0)
			ph_preview_adopt(&picture, &kept->image);
		kept->state = VIEW_MEDIA_DONE;
		changed = 1;
	}

	/* The next ones. */
	view_media_start();

	/* Whether the window has new pictures to draw. */
	return changed;
}

/* Tells whether any preview is waiting or being made (the window looks again soon). */
int
ph_view_media_busy(
	void)
{
	size_t index;

	/* Any slot not done. */
	for (index = 0U; index < VIEW_MEDIA_KEPT; index++) {
		if (view_media_pictures[index].state != VIEW_MEDIA_DONE)
			return 1;
	}

	/* Succeeded: none. */
	return 0;
}

/* Draws real photos and explicit video entries from completed Media imports. */
static int
view_media(
	const struct kl_style *style,
	const struct ph_item *item,
	int x,
	int y,
	int width,
	int draw,
	struct ph_view *view,
	struct kl_ui *ui,
	size_t slot,
	const struct kl_rect *viewport)
{
	const struct kl_image *image;
	const char *label;
	const char *name;
	size_t index;
	int loading;
	float scale;
	float fitted_width;
	float fitted_height;
	int left;
	int box_width;
	int top;
	int height;
	struct kl_rect hit_box;
	unsigned hit;
	struct ph_request *request;

	/* Uses the same fixed layout while measuring and drawing. */
	box_width = width - 2 * PH_VIEW_SIDE;
	if (box_width > 240)
		box_width = 240;
	left = x + PH_VIEW_SIDE;
	if (item->outgoing)
		left = x + width - PH_VIEW_SIDE - box_width;
	height = (int)item->media_count * 188;
	if (!draw)
		return height;

	/* The path label refers to the saved original even if its decoder is unsupported. */
	for (index = 0U; index < item->media_count; index++) {
		top = y + (int)index * 188 + 8;

		/* The attachment card opens its saved original only after a complete double click. */
		hit_box.x = left;
		hit_box.y = top;
		hit_box.width = box_width;
		hit_box.height = 180;
		if (hit_box.y < viewport->y) {
			hit_box.height -= viewport->y - hit_box.y;
			hit_box.y = viewport->y;
		}

		/* Cards outside the visible timeline never claim composer input. */
		if (hit_box.y + hit_box.height > viewport->y + viewport->height) {
			hit_box.height =
			    viewport->y + viewport->height - hit_box.y;
		}

		/* Only a visible card registers an attachment input target. */
		hit = 0U;
		if (hit_box.height > 0) {
			hit = kl_ui_hit(ui,
					10000U + (uint32_t)slot * PH_MEDIA_MAX +
					    (uint32_t)index,
					0U,
					&hit_box);
		}

		/* Copy the target path before a later sync can reorder the timeline. */
		if ((hit & KL_HIT_DOUBLE) != 0U &&
		    view->request_count < PH_REQUESTS_MAX) {
			request = &view->requests[view->request_count];
			memset(request, 0, sizeof(*request));
			request->action = PH_ACTION_OPEN_MEDIA;
			request->contact = view->selected;
			(void)snprintf(request->path,
				       sizeof(request->path),
				       "%s",
				       item->media[index]);
			request->video = item->media_video[index];
			view->request_count++;
		}

		/* The preview keeps the same rectangle as its input target. */
		kl_canvas_round(style->canvas, (float)left, (float)top, (float)box_width, 160.0f, PH_VIEW_RADIUS, PH_COLOR_SURFACE);
		label = kl_tr("Photo unavailable");
		if (item->media_video[index]) {
			label = kl_tr("Video saved in Photos");
		} else {
			image = view_media_picture(item->media[index], &loading);
			if (loading)
				label = kl_tr("Loading photo");
			if (image->pixels != NULL && image->width > 0 && image->height > 0) {
				scale = (float)box_width / (float)image->width;
				if ((float)image->height * scale > 160.0f)
					scale = 160.0f / (float)image->height;
				fitted_width = (float)image->width * scale;
				fitted_height = (float)image->height * scale;
				kl_canvas_image(style->canvas, image, (float)left + ((float)box_width - fitted_width) / 2.0f, (float)top + (160.0f - fitted_height) / 2.0f, fitted_width, fitted_height, PH_VIEW_RADIUS, 1.0f);
				label = NULL;
			}
		}

		/* A saved video or unreadable picture still has a visible explanation. */
		if (label != NULL)
			view_centred(style, left + box_width / 2, top + 82, label, PH_VIEW_TEXT_SMALL, 0, style->theme->text_secondary);
		name = strrchr(item->media[index], '/');
		if (name != NULL)
			name++;
		if (name == NULL)
			name = item->media[index];
		(void)kl_text_draw(style->text, style->canvas, left + 4, top + 176, name, strlen(name), PH_VIEW_TEXT_SMALL, 0, style->theme->text_secondary);
	}

	/* Succeeded: the same height is used for measurement and drawing. */
	return height;
}

/*
 * Lays out (and draws) a file: a card at its side with the file's
 * picture, its name, its type and size.  Returns its height.
 */
static int
view_file(
	const struct kl_style *style,
	const struct ph_item *item,
	int x,
	int y,
	int width,
	int draw)
{
	char label[8];
	const char *dot;
	kl_color ground;
	size_t i;
	int card_width;
	int left;

	/* The card's size and side. */
	card_width = 260;
	left = x + PH_VIEW_SIDE;
	if (item->outgoing)
		left = x + width - PH_VIEW_SIDE - card_width;

	/* Measured only. */
	if (!draw)
		return 60;

	/* The label on the file's picture: its extension in capitals. */
	label[0] = '\0';
	dot = strrchr(item->text, '.');
	if (dot != NULL) {
		(void)snprintf(label, sizeof(label), "%s", dot + 1);
		for (i = 0; label[i] != '\0'; i++) {
			/* One letter in capitals. */
			if (label[i] >= 'a' && label[i] <= 'z')
				label[i] = (char)(label[i] - 'a' + 'A');
		}
	}

	/* The card, the file's picture, the name and the detail. */
	ground = PH_COLOR_INCOMING;
	if (style->glass)
		ground = PH_COLOR_INCOMING_GLASS;
	kl_canvas_round(style->canvas, (float)left, (float)y, (float)card_width, 60.0f, 16.0f, ground);
	kl_icon_file(style->canvas, style->text, (float)left + 10.0f, (float)y + 8.0f, 44.0f, style->theme->danger, label);
	(void)kl_text_draw_fit(style->text, style->canvas, left + 60, y + 26, item->text, PH_VIEW_TEXT_BODY, 1, card_width - 72, style->theme->text);
	if (item->detail != NULL)
		(void)kl_text_draw_fit(style->text, style->canvas, left + 60, y + 45, kl_tr(item->detail), PH_VIEW_TEXT_SMALL, 0, card_width - 72, style->theme->text_secondary);

	/* The card's height. */
	return 60;
}

/*
 * Draws the band at the bottom: attach, the field to write a message in
 * (Enter sends) and send.
 */
static void
view_composer(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct ph_contact *contact,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_item *message;
	const char *placeholder;
	struct kl_rect edge;
	struct kl_rect button;
	struct kl_rect field;
	kl_color ground;
	unsigned changes;
	unsigned hit;

	struct kl_rect input;
	const char *name;
	const struct kl_image *preview;
	float scale;
	float preview_width;
	float preview_height;
	size_t index;
	size_t shown;
	int same;
	int removed;
	size_t skipped;
	size_t total;

	/* The band (white on an opaque window), its edge against the items (inset on glass). */
	edge = *area;
	edge.height = 1;
	if (view->glass) {
		edge.x += PH_VIEW_SIDE;
		edge.width -= 2 * PH_VIEW_SIDE;
		kl_canvas_fill(style->canvas, &edge, style->theme->row_separator);
	} else {
		kl_canvas_fill(style->canvas, area, PH_COLOR_SURFACE);
		kl_canvas_fill(style->canvas, &edge, style->theme->separator);
	}

	/* Draft cards show file names and photo/video icons, with an explicit remove action. */
	input = *area;
	input.y += area->height - PH_VIEW_COMPOSER;
	input.height = PH_VIEW_COMPOSER;
	shown = 0U;
	skipped = 0U;
	total = ph_draft_count(view, contact->id);
	if (view->attachment_page >= total)
		view->attachment_page = 0U;
	for (index = 0U; index < view->attachment_count; index++) {
		same = strcmp(view->attachments[index].contact, contact->id);
		if (same != 0)
			continue;
		if (skipped++ < view->attachment_page)
			continue;
		button.x = input.x + 12 + (int)shown * 156;
		button.y = area->y + 8;
		button.width = 148;
		button.height = 40;
		if (button.x + button.width > area->x + area->width - 58)
			break;
		kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->track);
		if (view->attachments[index].video) {
			kl_icon_draw(style->canvas, KL_ICON_MOVIES, (float)button.x + 6.0f, (float)button.y + 10.0f, 20.0f, style->theme->icon);
		} else {
			/* The same bounded cache serves received cards and unsent photo drafts. */
			preview = view_media_picture(view->attachments[index].path, NULL);
			if (preview->pixels != NULL && preview->width > 0 &&
			    preview->height > 0) {
				scale = 32.0f / (float)preview->width;
				if ((float)preview->height * scale > 32.0f)
					scale = 32.0f / (float)preview->height;
				preview_width = (float)preview->width * scale;
				preview_height = (float)preview->height * scale;
				kl_canvas_image(
				    style->canvas,
				    preview,
				    (float)button.x + 6.0f +
					(32.0f - preview_width) / 2.0f,
				    (float)button.y + 4.0f +
					(32.0f - preview_height) / 2.0f,
				    preview_width,
				    preview_height,
				    3.0f,
				    1.0f);
			} else {
				kl_icon_draw(style->canvas,
					     KL_ICON_PICTURES,
					     (float)button.x + 6.0f,
					     (float)button.y + 10.0f,
					     20.0f,
					     style->theme->icon);
			}
		}

		/* The name and remove action remain beside the thumbnail. */
		name = strrchr(view->attachments[index].path, '/');
		if (name != NULL)
			name++;
		else
			name = view->attachments[index].path;
		(void)kl_text_draw_fit(style->text,
				       style->canvas,
				       button.x + 42,
				       button.y + 25,
				       name,
				       PH_VIEW_TEXT_SMALL,
				       0,
				       72,
				       style->theme->text);
		button.x += 118;
		button.width = 28;
		hit = kl_ui_hit(ui, 900U + (uint32_t)index, 0U, &button);
		kl_icon_draw(style->canvas, KL_ICON_CLOSE, (float)button.x + 6.0f, (float)button.y + 12.0f, 16.0f, style->theme->icon);
		removed = 0;
		if ((hit & KL_HIT_CLICKED) != 0U) {
			ph_draft_remove(view, index);
			removed = 1;
		}

		/* Removal shifts later slots; stop this frame before drawing stale indexes. */
		if (removed)
			break;
		shown++;
	}

	/* Paging makes every retained attachment reachable even in a narrow composer. */
	if (total != 0U) {
		button.x = area->x + area->width - 54;
		button.y = area->y + 8;
		button.width = 24;
		button.height = 40;
		hit = kl_ui_hit(ui, 950U, 0U, &button);
		kl_icon_draw(style->canvas, KL_ICON_BACK, (float)button.x + 2.0f, (float)button.y + 10.0f, 20.0f, style->theme->icon);
		if ((hit & KL_HIT_CLICKED) != 0U && view->attachment_page != 0U)
			view->attachment_page--;
		button.x += 26;
		hit = kl_ui_hit(ui, 951U, 0U, &button);
		kl_icon_draw(style->canvas, KL_ICON_FORWARD, (float)button.x + 2.0f, (float)button.y + 10.0f, 20.0f, style->theme->icon);
		if ((hit & KL_HIT_CLICKED) != 0U && view->attachment_page + shown < total)
			view->attachment_page++;
	}

	/* Attach: a plus in a grey circle. */
	button.x = input.x + 12;
	button.y = input.y + 14;
	button.width = 32;
	button.height = 32;
	hit = kl_ui_hit(ui, PH_ID_ATTACH, 0U, &button);
	if ((hit & KL_HIT_CLICKED) != 0U)
		ph_view_action(view, PH_ACTION_ATTACH_CHOICES, now_us);
	ground = kl_theme_choose(KL_RGB(0xeef1f5), KL_RGB(0x2f3540));
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		ground = kl_theme_choose(KL_RGB(0xe1e6ee), KL_RGB(0x3a414d));
	kl_canvas_circle(style->canvas, (float)button.x + 16.0f, (float)button.y + 16.0f, 16.0f, ground);
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)button.x + 6.0f, (float)button.y + 6.0f, 20.0f, style->theme->icon);

	/* The field, named after the way the latest message went; Enter sends. */
	placeholder = kl_tr("Text Message");
	message = view_last_message(contact);
	if (message != NULL && message->channel == PH_RCS)
		placeholder = kl_tr("RCS Message");
	field.x = input.x + 54;
	field.y = input.y + 12;
	field.width = area->width - 54 - 56;
	field.height = 36;
	changes = kl_field(ui, style, PH_ID_MESSAGE, &field, &view->message, placeholder);
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		ph_view_action(view, PH_ACTION_SEND, now_us);

	/* Send: an arrow up in a circle of the accent, grey while nothing is written or the paired phone takes no text. */
	button.x = input.x + input.width - 46;
	button.y = input.y + 12;
	button.width = 36;
	button.height = 36;
	hit = kl_ui_hit(ui, PH_ID_SEND, 0U, &button);
	if ((hit & KL_HIT_CLICKED) != 0U)
		ph_view_action(view, PH_ACTION_SEND, now_us);
	ground = style->theme->track;
	if (view->message.length != 0U && !view->cannot_send)
		ground = style->theme->accent;
	kl_canvas_circle(style->canvas, (float)button.x + 18.0f, (float)button.y + 18.0f, 16.0f, ground);
	kl_icon_draw(style->canvas, KL_ICON_UP, (float)button.x + 8.0f, (float)button.y + 8.0f, 20.0f, PH_COLOR_WHITE);
}

/*
 * Draws the plus's card of two choices above it -- photos and videos from
 * the library, or a file -- and carries out a click: a choice asks the
 * window for it, and a click anywhere else in the conversation hides the
 * card.
 */
static void
view_attach_choices(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	const struct kl_rect *composer,
	uint64_t now_us)
{
	struct kl_rect card;
	struct kl_rect button;
	unsigned hit;
	int pressed;

	/* A click outside the card, over the conversation, hides it (recorded under the card). */
	hit = kl_ui_hit(ui, PH_ID_ATTACH_AWAY, 0U, area);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		view->attach_choices = 0;
		return;
	}

	/* The card above the plus, with a soft shadow, the way a menu stands over a window. */
	card.x = composer->x + 8;
	card.width = 220;
	card.height = 2 * 36 + 3 * 8;
	card.y = composer->y + composer->height - PH_VIEW_COMPOSER - card.height + 4;
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 12.0f, 12.0f, KL_RGBA(0x000000, 60));
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 12.0f, style->theme->card);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 12.0f, 1.0f, style->theme->card_edge);

	/* Photos and videos of the library, through the media picker. */
	button.x = card.x + 8;
	button.y = card.y + 8;
	button.width = card.width - 16;
	button.height = 36;
	pressed = kl_button(ui, style, PH_ID_ATTACH_MEDIA, &button, kl_tr("Photos & Videos"), 0U);
	if (pressed) {
		ph_view_action(view, PH_ACTION_ATTACH_MEDIA, now_us);
		return;
	}

	/* A file, through the file chooser. */
	button.y += 36 + 8;
	pressed = kl_button(ui, style, PH_ID_ATTACH_FILE, &button, kl_tr("File\xe2\x80\xa6"), 0U);
	if (pressed)
		ph_view_action(view, PH_ACTION_ATTACH, now_us);
}

/*
 * Draws the paired phone's call as a card at the window's top: who, what the
 * call is doing, and its buttons -- Answer and Decline while it rings, Hang
 * Up, Keypad and (with two calls) Swap once it is on; the keypad under them
 * when it shows.
 */
static void
view_call_card(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	uint64_t now_us)
{
	const struct kl_phone_call *call;
	struct kl_rect card;
	struct kl_rect button;
	char words[64];
	const char *who;
	const char *what;
	size_t index;
	int pressed;
	int ringing;

	/* The call to show: one that rings, else the first. */
	call = &view->calls[0];
	for (index = 0U; index < view->call_count; index++) {
		if (view->calls[index].state == KL_PHONE_CALL_INCOMING)
			call = &view->calls[index];
	}

	/* Whether it rings. */
	ringing = 0;
	if (call->state == KL_PHONE_CALL_INCOMING)
		ringing = 1;

	/* The card at the top, in the middle; taller with the keypad. */
	card.width = 420;
	if (card.width > width - 24)
		card.width = width - 24;
	card.height = 132;
	if (view->keypad && !ringing)
		card.height += 4 * 44 + 12;
	card.x = (width - card.width) / 2;
	card.y = 12;
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 16.0f, 16.0f, KL_RGBA(0x000000, 70));
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 16.0f, style->theme->card);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 16.0f, 1.0f, style->theme->card_edge);

	/* A click on the card stays on it (recorded under its buttons). */
	(void)kl_ui_hit(ui, PH_ID_CALL_CARD, 0U, &card);

	/* Who: the name the phone gave, else the number. */
	who = kl_tr("Unknown caller");
	if (call->number[0] != '\0')
		who = call->number;
	if (call->name[0] != '\0')
		who = call->name;
	(void)kl_text_draw_fit(style->text, style->canvas, card.x + 20, card.y + 34, who, PH_VIEW_TEXT_TITLE, 1, card.width - 40, style->theme->text);

	/* What the call is doing (with two calls, how many). */
	what = view_call_words(call, view->call_since_us, now_us, words, sizeof(words));
	(void)kl_text_draw_fit(style->text, style->canvas, card.x + 20, card.y + 58, what, PH_VIEW_TEXT_BODY, 0, card.width - 40, style->theme->text_secondary);

	/* The buttons' row. */
	button.y = card.y + 80;
	button.height = 36;
	button.width = (card.width - 20 * 2 - 10 * 2) / 3;
	button.x = card.x + 20;

	/* Ringing: Answer and Decline. */
	if (ringing) {
		button.width = (card.width - 20 * 2 - 10) / 2;
		pressed = kl_button(ui, style, PH_ID_CALL_ANSWER, &button, kl_tr("Answer"), KL_BUTTON_PRIMARY);
		if (pressed)
			ph_view_action(view, PH_ACTION_CALL_ANSWER, now_us);
		button.x += button.width + 10;
		pressed = kl_button(ui, style, PH_ID_CALL_HANGUP, &button, kl_tr("Decline"), KL_BUTTON_DANGER);
		if (pressed)
			ph_view_action(view, PH_ACTION_CALL_HANGUP, now_us);
		return;
	}

	/* On, being made, held or waiting: Hang Up, Keypad, and Swap when calls can be held and there are two. */
	pressed = kl_button(ui, style, PH_ID_CALL_HANGUP, &button, kl_tr("Hang Up"), KL_BUTTON_DANGER);
	if (pressed)
		ph_view_action(view, PH_ACTION_CALL_HANGUP, now_us);
	button.x += button.width + 10;
	pressed = kl_button(ui, style, PH_ID_CALL_KEYPAD, &button, kl_tr("Keypad"), 0U);
	if (pressed)
		view->keypad = !view->keypad;
	button.x += button.width + 10;
	if (view->call_count > 1U && view->hf.hold) {
		pressed = kl_button(ui, style, PH_ID_CALL_SWAP, &button, kl_tr("Swap"), 0U);
		if (pressed)
			ph_view_action(view, PH_ACTION_CALL_SWAP, now_us);
	}

	/* The keypad under them. */
	if (view->keypad) {
		button.x = card.x + 20;
		button.y = card.y + 128;
		button.width = card.width - 40;
		button.height = 4 * 44;
		view_call_keypad(view, ui, style, &button);
	}
}

/* Draws the call's keypad of twelve keys in an area; a key pressed is sent as DTMF. */
static void
view_call_keypad(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	static const char keys[] = "123456789*0#";
	struct kl_rect key;
	char label[2];
	unsigned index;
	int pressed;

	/* Each key in its row and column. */
	key.width = (area->width - 2 * 8) / 3;
	key.height = 36;
	for (index = 0U; index < 12U; index++) {
		key.x = area->x + (int)(index % 3U) * (key.width + 8);
		key.y = area->y + (int)(index / 3U) * 44;
		label[0] = keys[index];
		label[1] = '\0';
		pressed = kl_button(ui, style, PH_ID_CALL_KEYS + index, &key, label, 0U);
		if (!pressed)
			continue;

		/* Sent as DTMF by the window. */
		if (view->request_count < PH_REQUESTS_MAX) {
			memset(&view->requests[view->request_count], 0, sizeof(view->requests[0]));
			view->requests[view->request_count].action = PH_ACTION_CALL_KEY;
			view->requests[view->request_count].contact = view->selected;
			view->requests[view->request_count].key[0] = keys[index];
			view->request_count++;
		}
	}
}

/* Writes what a call is doing in words: ringing, calling, the time it has been on, on hold, waiting. */
static const char *
view_call_words(
	const struct kl_phone_call *call,
	uint64_t since_us,
	uint64_t now_us,
	char *text,
	size_t size)
{
	uint64_t seconds;

	/* Each state's words. */
	switch (call->state) {
	case KL_PHONE_CALL_INCOMING:
		return kl_tr("Incoming call");
	case KL_PHONE_CALL_DIALING:
		return kl_tr("Calling\xe2\x80\xa6");
	case KL_PHONE_CALL_ALERTING:
		return kl_tr("Ringing\xe2\x80\xa6");
	case KL_PHONE_CALL_HELD:
		return kl_tr("On hold");
	case KL_PHONE_CALL_WAITING:
		return kl_tr("Waiting");
	default:
		break;
	}

	/* On: the minutes and seconds since it started. */
	seconds = 0U;
	if (since_us != 0U && now_us > since_us)
		seconds = (now_us - since_us) / 1000000U;
	(void)snprintf(text, size, "%02u:%02u", (unsigned)(seconds / 60U), (unsigned)(seconds % 60U));

	/* Succeeded: the time. */
	return text;
}

/*
 * Draws a title and a line in the middle of an area that has nothing
 * else to show.
 */
static void
view_empty(
	const struct kl_style *style,
	const struct kl_rect *area,
	const char *title,
	const char *line)
{
	int cx;
	int cy;

	/* The two lines, around the middle. */
	cx = area->x + area->width / 2;
	cy = area->y + area->height / 2;
	view_centred(style, cx, cy - 4, title, PH_VIEW_TEXT_HEADER, 1, style->theme->text_secondary);
	view_centred(style, cx, cy + 20, line, PH_VIEW_TEXT_BODY, 0, style->theme->text_faint);
}

/*
 * Draws a handset in a square box of a size at (x, y).
 */
static void
view_handset(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	kl_color color)
{
	float points[sizeof(ph_view_handset) / sizeof(ph_view_handset[0])];
	float scale;
	size_t i;

	/* The outline, scaled from its 18-pixel box. */
	scale = size / 18.0f;
	for (i = 0; i < sizeof(points) / sizeof(points[0]); i += 2U) {
		points[i] = x + ph_view_handset[i] * scale;
		points[i + 1U] = y + ph_view_handset[i + 1U] * scale;
	}

	/* Filled. */
	kl_canvas_polygon(canvas, points, (int)(sizeof(points) / sizeof(points[0]) / 2U), color);
}

/*
 * Draws a line of text centred on a point across.
 */
static void
view_centred(
	const struct kl_style *style,
	int cx,
	int baseline,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int width;

	/* Half its width to the left. */
	width = kl_text_width(style->text, text, strlen(text), pixels, bold);
	(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, text, strlen(text), pixels, bold, color);
}

/*
 * Reports the name of a channel as the timeline shows it.
 */
static const char *
view_channel_name(
	enum ph_channel channel)
{
	/* Each channel. */
	switch (channel) {
	case PH_SMS:
		return "SMS";
	case PH_MMS:
		return "MMS";
	case PH_RCS:
		return "RCS";
	case PH_LINE:
		return kl_tr("Phone");
	case PH_VOIP:
		return "VoIP";
	default:
		break;
	}

	/* A channel not known. */
	return "";
}

/*
 * Reports the line of an item the list of contacts shows.
 */
static const char *
view_preview(
	const struct ph_item *item)
{
	/* A message's own words, or what the item was. */
	switch (item->kind) {
	case PH_TEXT:
		/* Identifies a media-only conversation without inventing caption text. */
		if (item->media_count > 0U &&
		    (item->text == NULL || item->text[0] == '\0')) {
			if (item->media_video[0])
				return kl_tr("Video");
			return kl_tr("Photo");
		}

		/* A caption remains the contact row's preview when present. */
		return item->text;
	case PH_CALL:
		/* A call: one's own not answered or made, the person's missed or answered. */
		if (item->outgoing && item->detail == NULL) {
			return kl_tr("Call not answered");
		} else if (item->outgoing) {
			return kl_tr("Outgoing call");
		} else if (item->detail == NULL) {
			return kl_tr("Missed call");
		} else {
			return kl_tr("Incoming call");
		}

	case PH_PHOTO:
		return kl_tr("Photo");
	case PH_FILE:
		return item->text;
	default:
		break;
	}

	/* A kind not known. */
	return "";
}

/*
 * Reports the name a contact is shown by: a conversation Phone itself keeps
 * for messages without a number of their own is named in the user's
 * language; its file keeps the English name, and a contact's own name is
 * never translated.
 */
const char *
ph_contact_name(
	const struct ph_contact *contact)
{
	int other;
	int withheld;

	/* A contact of the user's, by its own name. */
	if (!contact->conversation)
		return contact->name;

	/* A number's conversation, by its number; Phone's two, by their words. */
	other = strcmp(contact->name, "Other numbers");
	withheld = strcmp(contact->name, "No caller ID");
	if (other != 0 && withheld != 0)
		return contact->name;
	return kl_tr(contact->name);
}

/*
 * Writes an item's day as it is shown: today and yesterday by their words,
 * another day as its date in the user's language.  The item's own words
 * stay in English, as the list compares them.
 */
static void
view_day(
	const struct ph_item *item,
	char *out,
	size_t size)
{
	struct tm when;
	char number[16];
	const char *pattern;
	const char *weekday;
	const char *month;
	int today;
	int yesterday;

	/* Today and yesterday. */
	today = strcmp(item->day, "Today");
	yesterday = strcmp(item->day, "Yesterday");
	if (today == 0 || yesterday == 0) {
		(void)snprintf(out, size, "%s", kl_tr(item->day));
		return;
	}

	/* The weekday, the day of the month and the month, put in the language's order. */
	(void)localtime_r(&item->date, &when);
	(void)snprintf(number, sizeof(number), "%d", when.tm_mday);
	pattern = kl_trc("date", "{1}, {2} {3}");
	weekday = kl_trc("weekday", view_days[when.tm_wday]);
	month = kl_trc("month", view_months[when.tm_mon]);
	(void)kl_tr_format(out, size, pattern, weekday, number, month, (const char *)NULL);
}

/*
 * Reports the width two buttons share: what the wider of their words takes,
 * no narrower than least.
 */
static int
view_button_width(
	const struct kl_style *style,
	int least,
	const char *first,
	const char *second)
{
	int width;
	int other;

	/* The wider of the two. */
	width = kl_button_width(style, first);
	other = kl_button_width(style, second);
	if (other > width)
		width = other;

	/* Never narrower than the buttons were. */
	if (width < least)
		width = least;
	return width;
}

/*
 * Reports the latest message of a contact's timeline (not a call), NULL
 * when there is none.
 */
static const struct ph_item *
view_last_message(
	const struct ph_contact *contact)
{
	size_t i;

	/* From the end, the first that is not a call. */
	for (i = contact->item_count; i > 0U; i--) {
		/* A message, a picture or a file. */
		if (contact->items[i - 1U].kind != PH_CALL)
			return &contact->items[i - 1U];
	}

	/* Calls only, or nothing. */
	return NULL;
}
