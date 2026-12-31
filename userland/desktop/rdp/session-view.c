/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection window's cards: a dark ground with one card in the middle,
 * a title, text wrapped to the card, a block of fingerprints or the sign-in
 * fields, and the buttons at the bottom right.  The right button is the
 * default one, which Enter takes; Esc always closes.
 *
 * The card is laid out twice each frame: once to measure its height, then to
 * draw it where it stands.
 */

#include "session-view.h"
#include "view-text.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The card's size and place. */
#define VIEW_CARD_WIDTH		500
#define VIEW_CARD_MARGIN	12
#define VIEW_CARD_PADDING	26
#define VIEW_CARD_CORNER	12.0f

/* The window's ground around the card. */
#define VIEW_GROUND		0xff181c20U

/* The space between parts, between lines, and the sizes of the fields and buttons. */
#define VIEW_GAP		12
#define VIEW_LINE_EXTRA		VIEW_TEXT_LINE_EXTRA
#define VIEW_BLOCK_PADDING	12
#define VIEW_BLOCK_CORNER	8.0f
#define VIEW_FIELD_HEIGHT	34
#define VIEW_BUTTON_MIN		80
#define VIEW_BUTTON_GAP		10

/* The size of a button's label as kl_button draws it, and the room kept at its sides when it is cut. */
#define VIEW_BUTTON_TEXT	14U
#define VIEW_BUTTON_INSET	8

/* The widgets' ids. */
#define VIEW_ID_USER		1U
#define VIEW_ID_PASSWORD	2U
#define VIEW_ID_LEFT		3U
#define VIEW_ID_DEFAULT		4U

/* The room of one text of a card. */
#define VIEW_TEXT		768U

/* Where a layout is: the inner left edge and width, the next part's top, and whether it draws or only measures. */
struct view_layout {
	const struct kl_style *style;
	struct kl_ui *ui;
	int x;
	int width;
	int y;
	int drawing;
};

/* A card's two buttons: the left one may be absent. */
struct view_buttons {
	const char *left;
	enum session_action left_action;
	unsigned left_flags;
	const char *right;
	enum session_action right_action;
};

static enum session_action view_content(struct session_view *view, struct view_layout *layout);
static enum session_action view_sign_in(struct session_view *view, struct view_layout *layout);
static void view_certificate(struct session_view *view, struct view_layout *layout);
static void view_ended(struct session_view *view, struct view_layout *layout);
static const char *view_closed_words(uint32_t error_info);
static void view_buttons_of(const struct session_view *view, struct view_buttons *buttons);
static enum session_action view_buttons_draw(struct view_layout *layout, const struct view_buttons *buttons);
static void view_title(struct view_layout *layout, const char *string, kl_color color);
static void view_body(struct view_layout *layout, const char *string);
static void view_note(struct view_layout *layout, const char *string);
static void view_wrapped(struct view_layout *layout, const char *string, unsigned pixels, int bold, kl_color color);
static void view_block(struct view_layout *layout, const char *first, const char *second, const char *third);
static void view_fingerprint(char *out, size_t size, const char *fingerprint, unsigned first, unsigned count);

/*
 * Shows a card: what was drawn before takes no more input, and the keyboard
 * goes where Enter should land.
 */
void
session_view_show(
	struct session_view *view,
	struct kl_ui *ui,
	enum session_card card,
	uint64_t now_us)
{
	uint32_t focus;

	/* The card, and when it came up. */
	view->card = card;
	view->shown_us = now_us;

	/* The fields' kind and limits, whatever they held before. */
	view->password.secret = 1;
	kl_field_set_limit(&view->user, SESSION_VIEW_TEXT_MAX);
	kl_field_set_limit(&view->password, SESSION_VIEW_TEXT_MAX);

	/* The default button, or on the sign-in card the first field to fill in. */
	focus = VIEW_ID_DEFAULT;
	if (card == SESSION_CARD_SIGN_IN) {
		focus = VIEW_ID_PASSWORD;
		if (view->target != NULL &&
		    view->target->user[0] == '\0' &&
		    view->user.length == 0U)
			focus = VIEW_ID_USER;
	}

	/* The keyboard goes there. */
	kl_ui_set_focus(ui, focus, 0U);
}

/*
 * Draws one frame of the card and returns what the user chose in it; a
 * choice made while the card is new is dropped.
 */
enum session_action
session_view_draw(
	struct session_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct view_layout layout;
	struct kl_rect all;
	enum session_action action;
	int card_width;
	int card_height;
	int left;
	int top;

	/* The card's width, narrower in a narrow window. */
	card_width = VIEW_CARD_WIDTH;
	if (card_width > width - 2 * VIEW_CARD_MARGIN)
		card_width = width - 2 * VIEW_CARD_MARGIN;

	/* No narrower than a button and the padding. */
	if (card_width < 2 * VIEW_CARD_PADDING + VIEW_BUTTON_MIN)
		card_width = 2 * VIEW_CARD_PADDING + VIEW_BUTTON_MIN;

	/* A first pass measures the card's height. */
	memset(&layout, 0, sizeof(layout));
	layout.style = style;
	layout.ui = ui;
	layout.x = 0;
	layout.width = card_width - 2 * VIEW_CARD_PADDING;
	layout.y = 0;
	layout.drawing = 0;
	(void)view_content(view, &layout);
	card_height = layout.y + 2 * VIEW_CARD_PADDING;

	/* In the middle; a card taller than the window stands at the top. */
	left = (width - card_width) / 2;
	top = (height - card_height) / 2;
	if (top < VIEW_CARD_MARGIN)
		top = VIEW_CARD_MARGIN;

	/* The card's place, which the window asks for. */
	view->panel.x = left;
	view->panel.y = top;
	view->panel.width = card_width;
	view->panel.height = card_height;

	/* The ground, the card and its content. */
	kl_ui_begin(ui, now_us);
	all.x = 0;
	all.y = 0;
	all.width = width;
	all.height = height;
	kl_canvas_fill(style->canvas, &all, VIEW_GROUND);
	kl_canvas_round(style->canvas, (float)left, (float)top, (float)card_width, (float)card_height, VIEW_CARD_CORNER, style->theme->panel);
	layout.x = left + VIEW_CARD_PADDING;
	layout.y = top + VIEW_CARD_PADDING;
	layout.drawing = 1;
	action = view_content(view, &layout);
	(void)kl_ui_end(ui, now_us);

	/* A card that just came up takes nothing. */
	if (now_us - view->shown_us < SESSION_VIEW_GUARD_US)
		action = SESSION_ACTION_NONE;

	/* Succeeded: what was chosen. */
	return action;
}

/*
 * Returns what a key chooses without the widgets: Esc closes, Enter takes the
 * default button.
 */
enum session_action
session_view_key(
	const struct session_view *view,
	uint32_t key,
	int repeated,
	uint64_t now_us)
{
	struct view_buttons buttons;

	/* A held key and a key pressed as the card came up choose nothing. */
	if (repeated || now_us - view->shown_us < SESSION_VIEW_GUARD_US)
		return SESSION_ACTION_NONE;

	/* Esc closes. */
	if (key == KL_KEY_ESC)
		return SESSION_ACTION_CLOSE;

	/* Of the other keys only Enter chooses. */
	if (key != KL_KEY_ENTER && key != KL_KEY_KPENTER)
		return SESSION_ACTION_NONE;

	/* The sign-in card's Enter is its field's or its focused button's. */
	if (view->card == SESSION_CARD_SIGN_IN)
		return SESSION_ACTION_NONE;

	/* Every other card's Enter takes the default button, whatever has the keyboard. */
	view_buttons_of(view, &buttons);

	/* Succeeded: the default button's choice. */
	return buttons.right_action;
}

/*
 * Tells whether a key must be kept from the widgets, so that no button is
 * pressed by a key the view has not let through.
 */
int
session_view_holds(
	const struct session_view *view,
	uint32_t key,
	int repeated,
	uint64_t now_us)
{
	/* Nothing while the card is new. */
	if (now_us - view->shown_us < SESSION_VIEW_GUARD_US)
		return 1;

	/* Esc is the view's. */
	if (key == KL_KEY_ESC)
		return 1;

	/* Enter is the view's, but on the sign-in card a fresh one goes to the field. */
	if (key == KL_KEY_ENTER || key == KL_KEY_KPENTER) {
		/* A held Enter chooses nothing. */
		if (repeated)
			return 1;

		/* No other card has a field to take it. */
		if (view->card != SESSION_CARD_SIGN_IN)
			return 1;

		/* A fresh Enter on the sign-in card is the field's. */
		return 0;
	}

	/* A held Space would press a button again and again. */
	if (key == KL_KEY_SPACE && repeated && view->card != SESSION_CARD_SIGN_IN)
		return 1;

	/* Succeeded: the widgets take the key. */
	return 0;
}

/*
 * Erases the password's field.
 */
void
session_view_wipe(
	struct session_view *view)
{
	OPENSSL_cleanse(&view->password, sizeof(view->password));
}

/* Lays out the card's parts from the top; returns what was chosen when it draws. */
static enum session_action
view_content(
	struct session_view *view,
	struct view_layout *layout)
{
	struct view_buttons buttons;
	enum session_action field_action;
	enum session_action button_action;
	char title[VIEW_TEXT];

	/* Only a field gives an action before the buttons. */
	field_action = SESSION_ACTION_NONE;

	/* The part above the buttons. */
	switch (view->card) {
	case SESSION_CARD_CONNECTING:
		(void)kl_tr_format(title, sizeof(title), kl_tr("Connecting to {1}..."), view->target->host_name, (const char *)NULL);
		view_title(layout, title, layout->style->theme->text);
		break;
	case SESSION_CARD_SIGN_IN:
		field_action = view_sign_in(view, layout);
		break;
	case SESSION_CARD_CERT_NEW:
	case SESSION_CARD_CERT_CHANGED:
		view_certificate(view, layout);
		break;
	case SESSION_CARD_ENDED:
		view_ended(view, layout);
		break;
	}

	/* The buttons, after one more gap. */
	layout->y += VIEW_GAP / 2;
	view_buttons_of(view, &buttons);
	button_action = view_buttons_draw(layout, &buttons);
	if (button_action != SESSION_ACTION_NONE)
		return button_action;

	/* Succeeded: what the fields gave, if anything. */
	return field_action;
}

/* The sign-in card: who it signs in to, and the fields; Enter in a field connects. */
static enum session_action
view_sign_in(
	struct session_view *view,
	struct view_layout *layout)
{
	const struct rdp_host_entry *target;
	struct kl_rect rect;
	char title[VIEW_TEXT];
	char who[VIEW_TEXT];
	unsigned changes;
	enum session_action action;

	/* The computer signed in to; nothing is chosen yet. */
	target = view->target;
	action = SESSION_ACTION_NONE;

	/* The title, or what went wrong the last time. */
	if (view->refused) {
		view_title(layout, kl_tr("Could not sign in"), layout->style->theme->text);
		view_body(layout, kl_tr("The user name or the password is wrong."));
	} else {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Sign in to {1}"), target->host_name, (const char *)NULL);
		view_title(layout, title, layout->style->theme->text);
	}

	/* Who signs in where, or the field for the name. */
	if (target->user[0] != '\0') {
		if (target->domain[0] != '\0')
			(void)snprintf(who, sizeof(who), "%s\\%s@%s", target->domain, target->user, target->host_name);
		else
			(void)snprintf(who, sizeof(who), "%s@%s", target->user, target->host_name);

		/* The line under the title. */
		view_wrapped(layout, who, layout->style->theme->text_body, 0, layout->style->theme->text_secondary);
		layout->y += VIEW_GAP;
	} else {
		if (layout->drawing) {
			rect.x = layout->x;
			rect.y = layout->y;
			rect.width = layout->width;
			rect.height = VIEW_FIELD_HEIGHT;
			changes = kl_field(layout->ui, layout->style, VIEW_ID_USER, &rect, &view->user, kl_tr("User name"));
			if ((changes & KL_FIELD_SUBMITTED) != 0U)
				action = SESSION_ACTION_RETRY;
		}

		/* The field's room, drawn or not. */
		layout->y += VIEW_FIELD_HEIGHT + VIEW_GAP;
	}

	/* The password, shown as dots. */
	if (layout->drawing) {
		view->password.secret = 1;
		rect.x = layout->x;
		rect.y = layout->y;
		rect.width = layout->width;
		rect.height = VIEW_FIELD_HEIGHT;
		changes = kl_field(layout->ui, layout->style, VIEW_ID_PASSWORD, &rect, &view->password, kl_tr("Password"));
		if ((changes & KL_FIELD_SUBMITTED) != 0U)
			action = SESSION_ACTION_RETRY;
	}

	/* The password field's room. */
	layout->y += VIEW_FIELD_HEIGHT + VIEW_GAP;

	/* Succeeded: whether Enter in a field asked to connect. */
	return action;
}

/* The certificate cards: a new server's fingerprint, or the old and the new one of a server that changed. */
static void
view_certificate(
	struct session_view *view,
	struct view_layout *layout)
{
	const struct kl_theme *theme;
	char text[VIEW_TEXT];
	char first[VIEW_TEXT];
	char second[VIEW_TEXT];
	char groups[96];
	char tail[32];

	/* The colours of the theme. */
	theme = layout->style->theme;

	/* A server seen for the first time: its whole fingerprint in two lines. */
	if (view->card == SESSION_CARD_CERT_NEW) {
		view_title(layout, kl_tr("This is the first connection to this computer"), theme->text);
		(void)kl_tr_format(text, sizeof(text), kl_tr("Make sure that {1} is the computer you mean. It is safe to connect when that computer shows the same fingerprint."), view->target->host_name, (const char *)NULL);
		view_body(layout, text);
		view_fingerprint(first, sizeof(first), view->end.fingerprint, 0U, 8U);
		view_fingerprint(second, sizeof(second), view->end.fingerprint, 8U, 8U);
		view_block(layout, "SHA-256", first, second);
		view_note(layout, kl_tr("You will not be asked again for the same fingerprint."));
		return;
	}

	/* A certificate other than the remembered one: the ends of both. */
	view_title(layout, kl_tr("The certificate of this computer has changed"), theme->danger);
	(void)kl_tr_format(text, sizeof(text), kl_tr("Another computer may be pretending to be {1}. Do not connect unless you know that its certificate was made again."), view->target->host_name, (const char *)NULL);
	view_body(layout, text);
	view_fingerprint(groups, sizeof(groups), view->known, 0U, 4U);
	view_fingerprint(tail, sizeof(tail), view->known, 14U, 2U);
	(void)snprintf(text, sizeof(text), "%s  ...  %s", groups, tail);
	(void)kl_tr_format(first, sizeof(first), kl_tr("Before: {1}"), text, (const char *)NULL);
	view_fingerprint(groups, sizeof(groups), view->end.fingerprint, 0U, 4U);
	view_fingerprint(tail, sizeof(tail), view->end.fingerprint, 14U, 2U);
	(void)snprintf(text, sizeof(text), "%s  ...  %s", groups, tail);
	(void)kl_tr_format(second, sizeof(second), kl_tr("Now: {1}"), text, (const char *)NULL);
	view_block(layout, NULL, first, second);
	view_note(layout, kl_tr("Your password has not been sent."));
}

/*
 * The words for the number a server gave when it ended the session (Set Error
 * Info, MS-RDPBCGR 2.2.5.1.1), or NULL for a number with none of its own.
 */
static const char *
view_closed_words(
	uint32_t error_info)
{
	/* The numbers that have words of their own. */
	switch (error_info) {
	case 0x00000001U:	/* Disconnected by an administrator. */
	case 0x00000002U:	/* Logged off by an administrator. */
	case 0x0000000BU:	/* Disconnected by the user's request. */
	case 0x0000000CU:	/* Logged off by the user. */
		return "You were signed out of {1}.";
	case 0x00000003U:	/* The idle time limit. */
	case 0x00000004U:	/* The logon time limit. */
		return "{1} ended the session because of its time limit.";
	case 0x00000005U:	/* Another connection took the session. */
		return "Someone else connected to {1}, so this connection ended.";
	case 0x00000019U:	/* The server is shutting down. */
	case 0x0000001AU:	/* The server is restarting. */
		return "{1} is shutting down or restarting.";
	default:
		break;
	}

	/* The number has no words of its own. */
	return NULL;
}

/* The card of a session that could not start or ended, with the reason in words. */
static void
view_ended(
	struct session_view *view,
	struct view_layout *layout)
{
	const char *host;
	const char *pattern;
	const char *title;
	char text[VIEW_TEXT];
	char port[16];
	char code[32];
	int show_code;

	/* The computer's name and port; most cards are of a connection not made. */
	host = view->target->host_name;
	(void)snprintf(port, sizeof(port), "%u", (unsigned)view->target->port);
	title = "Could not connect";
	show_code = 0;

	/* The remembered certificates could not be used: nothing was sent. */
	if (view->store_error != 0) {
		view_title(layout, kl_tr(title), layout->style->theme->text);
		(void)kl_tr_format(text, sizeof(text), kl_tr("The remembered certificates could not be read or written: {1}"), strerror(view->store_error), (const char *)NULL);
		view_body(layout, text);
		return;
	}

	/* The reason's words. */
	switch (view->end.reason) {
	case RDP_END_RESOLVE:
		pattern = "The address of {1} was not found. Check the address.";
		break;
	case RDP_END_REFUSED:
		pattern = "{1} refused the connection to port {2}. Check that its Remote Desktop is running and that the port is right.";
		break;
	case RDP_END_UNREACHABLE:
		pattern = "{1} cannot be reached. Check the network.";
		break;
	case RDP_END_TIMEOUT:
		pattern = "{1} did not answer.";
		break;
	case RDP_END_TLS:
		pattern = "A secure connection to {1} could not be made.";
		break;
	case RDP_END_NEED_NLA:
		pattern = "{1} asks for a sign-in method this program does not support.";
		break;
	case RDP_END_NO_TLS:
		pattern = "{1} does not offer a secure connection, so nothing was sent to it.";
		break;
	case RDP_END_ACCOUNT:
		/* The NTSTATUS says what is wrong with the account. */
		switch (view->end.error_info) {
		case 0xC0000071U:
		case 0xC0000224U:
			pattern = "Your password on {1} has expired. Change it on that computer, then connect again.";
			break;
		case 0xC0000234U:
			pattern = "Your account on {1} is locked. Wait a while or ask its administrator.";
			break;
		case 0xC0000072U:
		case 0xC0000193U:
			pattern = "Your account on {1} is disabled or has expired.";
			break;
		case 0xC000006EU:
		case 0xC000006FU:
		case 0xC0000070U:
		case 0xC000015BU:
			pattern = "{1} does not let this account sign in this way. An account without a password cannot be used.";
			break;
		default:
			pattern = "{1} did not accept the sign-in.";
			show_code = 1;
			break;
		}

		break;
	case RDP_END_DENIED:
		pattern = "This account is not allowed to use Remote Desktop on {1}.";
		break;
	case RDP_END_OLD_SECURITY:
		pattern = "{1} uses an old, unsafe sign-in method. Update that computer. Your password was not sent.";
		break;
	case RDP_END_NOT_GENUINE:
		if (view->end.credentials_sent != 0)
			pattern = "The connection to {1} may have been tampered with. Your password was sent. If you did not expect this, change it.";
		else
			pattern = "The connection to {1} may have been tampered with. Your password was not sent.";

		break;
	case RDP_END_LICENSE:
		pattern = "{1} needs a Remote Desktop license that this program cannot provide.";
		break;
	case RDP_END_GRAPHICS:
		pattern = "{1} sends its screen in a form this program does not support.";
		break;
	case RDP_END_DECODER:
		pattern = "This computer could not start its video decoder.";
		break;
	case RDP_END_PROTOCOL:
		pattern = "{1} sent something this program does not understand.";
		break;
	case RDP_END_MEMORY:
		pattern = "There is not enough memory.";
		break;
	default:
		/* The server's own reason for ending, when it gave one known. */
		pattern = view_closed_words(view->end.error_info);
		if (pattern == NULL) {
			pattern = "{1} closed the connection.";
			show_code = 1;
		}

		/* A desktop that had arrived did connect. */
		if (view->connected)
			title = "The connection has ended";

		break;
	}

	/* The title, then the reason. */
	view_title(layout, kl_tr(title), layout->style->theme->text);
	(void)kl_tr_format(text, sizeof(text), kl_tr(pattern), host, port, (const char *)NULL);
	view_body(layout, text);

	/* The server's own number when no more specific message matched. */
	if (show_code != 0 && view->end.error_info != 0U) {
		(void)snprintf(code, sizeof(code), "0x%X", (unsigned)view->end.error_info);
		(void)kl_tr_format(text, sizeof(text), kl_tr("Code: {1}"), code, (const char *)NULL);
		view_note(layout, text);
	}
}

/* The buttons of a card. */
static void
view_buttons_of(
	const struct session_view *view,
	struct view_buttons *buttons)
{
	memset(buttons, 0, sizeof(*buttons));

	/* The words and choices of each card. */
	switch (view->card) {
	case SESSION_CARD_CONNECTING:
		buttons->right = "Cancel";
		buttons->right_action = SESSION_ACTION_CLOSE;
		break;
	case SESSION_CARD_SIGN_IN:
		buttons->left = "Close";
		buttons->left_action = SESSION_ACTION_CLOSE;
		buttons->right = view->refused ? "Try Again" : "Connect";
		buttons->right_action = SESSION_ACTION_RETRY;
		break;
	case SESSION_CARD_CERT_NEW:
		buttons->left = "Cancel";
		buttons->left_action = SESSION_ACTION_CLOSE;
		buttons->right = "Remember and Connect";
		buttons->right_action = SESSION_ACTION_TRUST;
		break;
	case SESSION_CARD_CERT_CHANGED:
		buttons->left = "Remember the New Certificate and Connect";
		buttons->left_action = SESSION_ACTION_TRUST;
		buttons->left_flags = KL_BUTTON_DANGER;
		buttons->right = "Do Not Connect";
		buttons->right_action = SESSION_ACTION_CLOSE;
		break;
	case SESSION_CARD_ENDED:
		buttons->left = "Close";
		buttons->left_action = SESSION_ACTION_CLOSE;
		buttons->right = "Try Again";
		buttons->right_action = SESSION_ACTION_RETRY;
		break;
	}
}

/*
 * Places the buttons at the bottom right, the default on the right; when they
 * do not fit side by side, one above the other with the default below.  A
 * label wider than the card is cut with an ellipsis.
 */
static enum session_action
view_buttons_draw(
	struct view_layout *layout,
	const struct view_buttons *buttons)
{
	const struct kl_style *style;
	struct kl_rect left;
	struct kl_rect right;
	char left_label[VIEW_TEXT];
	char right_label[VIEW_TEXT];
	enum session_action action;
	int left_width;
	int right_width;
	int height;
	int stacked;
	int pressed;

	/* No button is pressed yet. */
	style = layout->style;
	action = SESSION_ACTION_NONE;
	height = style->theme->control_height;

	/* Each button's width, no narrower than a comfortable one and no wider than the card. */
	right_width = kl_button_width(style, kl_tr(buttons->right));
	if (right_width < VIEW_BUTTON_MIN)
		right_width = VIEW_BUTTON_MIN;

	/* The left button's, when the card has one. */
	left_width = 0;
	if (buttons->left != NULL) {
		left_width = kl_button_width(style, kl_tr(buttons->left));
		if (left_width < VIEW_BUTTON_MIN)
			left_width = VIEW_BUTTON_MIN;
	}

	/* Side by side unless both do not fit. */
	stacked = 0;
	if (buttons->left != NULL && left_width + VIEW_BUTTON_GAP + right_width > layout->width)
		stacked = 1;

	/* No button is wider than the card. */
	if (right_width > layout->width)
		right_width = layout->width;

	/* Nor the left one. */
	if (left_width > layout->width)
		left_width = layout->width;

	/* Their places. */
	left.x = layout->x + layout->width - right_width - VIEW_BUTTON_GAP - left_width;
	left.y = layout->y;
	right.x = layout->x + layout->width - right_width;
	right.y = layout->y;
	if (stacked) {
		left.x = layout->x + layout->width - left_width;
		right.y = layout->y + height + VIEW_BUTTON_GAP;
		layout->y += height + VIEW_BUTTON_GAP;
	}

	/* The row's height. */
	layout->y += height;
	left.width = left_width;
	left.height = height;
	right.width = right_width;
	right.height = height;

	/* The measuring pass draws nothing. */
	if (!layout->drawing)
		return SESSION_ACTION_NONE;

	/* Draws them, the left one first so that Tab goes left to right. */
	if (buttons->left != NULL) {
		(void)kl_text_fit(style->text, kl_tr(buttons->left), VIEW_BUTTON_TEXT, 1, left.width - VIEW_BUTTON_INSET, left_label, sizeof(left_label));
		pressed = kl_button(layout->ui, style, VIEW_ID_LEFT, &left, left_label, buttons->left_flags);
		if (pressed)
			action = buttons->left_action;
	}

	/* The default one, drawn last. */
	(void)kl_text_fit(style->text, kl_tr(buttons->right), VIEW_BUTTON_TEXT, 1, right.width - VIEW_BUTTON_INSET, right_label, sizeof(right_label));
	pressed = kl_button(layout->ui, style, VIEW_ID_DEFAULT, &right, right_label, KL_BUTTON_PRIMARY);
	if (pressed)
		action = buttons->right_action;

	/* Succeeded: the button pressed, if one was. */
	return action;
}

/* A card's title, bold. */
static void
view_title(
	struct view_layout *layout,
	const char *string,
	kl_color color)
{
	view_wrapped(layout, string, layout->style->theme->text_title + 1U, 1, color);
	layout->y += VIEW_GAP;
}

/* A paragraph of a card. */
static void
view_body(
	struct view_layout *layout,
	const char *string)
{
	view_wrapped(layout, string, layout->style->theme->text_body, 0, layout->style->theme->text);
	layout->y += VIEW_GAP;
}

/* A faint small line under the rest. */
static void
view_note(
	struct view_layout *layout,
	const char *string)
{
	view_wrapped(layout, string, layout->style->theme->text_small, 0, layout->style->theme->text_secondary);
	layout->y += VIEW_GAP;
}

/* Sets a text in the layout's width, over as many lines as it needs, and moves past it. */
static void
view_wrapped(
	struct view_layout *layout,
	const char *string,
	unsigned pixels,
	int bold,
	kl_color color)
{
	/* The program's shared setting of wrapped text. */
	layout->y = rdp_view_text_wrapped(layout->style, layout->x, layout->y, layout->width, string, pixels, bold, color, layout->drawing);
}

/* A shaded block of up to three lines (first may be NULL): a label and the fingerprints. */
static void
view_block(
	struct view_layout *layout,
	const char *first,
	const char *second,
	const char *third)
{
	struct view_layout inner;
	const char *lines[3];
	const struct kl_theme *theme;
	int height;
	size_t index;

	/* The theme, and the lines in their order. */
	theme = layout->style->theme;
	lines[0] = first;
	lines[1] = second;
	lines[2] = third;

	/* Measures the lines inside the block. */
	inner = *layout;
	inner.x = layout->x + VIEW_BLOCK_PADDING;
	inner.width = layout->width - 2 * VIEW_BLOCK_PADDING;
	inner.y = 0;
	inner.drawing = 0;
	for (index = 0; index < 3U; index++) {
		if (lines[index] != NULL)
			view_wrapped(&inner, lines[index], theme->text_body, 0, theme->text);
	}

	/* The height the lines take, with the padding. */
	height = inner.y + 2 * VIEW_BLOCK_PADDING - VIEW_LINE_EXTRA;

	/* The ground, then the lines on it. */
	if (layout->drawing) {
		kl_canvas_round(layout->style->canvas, (float)layout->x, (float)layout->y, (float)layout->width, (float)height, VIEW_BLOCK_CORNER, theme->ground_top);
		inner.y = layout->y + VIEW_BLOCK_PADDING;
		inner.drawing = 1;
		for (index = 0; index < 3U; index++) {
			if (lines[index] != NULL)
				view_wrapped(&inner, lines[index], theme->text_body, 0, theme->text);
		}
	}

	/* The next part starts under the block. */
	layout->y += height + VIEW_GAP;
}

/* Writes count groups of four digits of a fingerprint from group first, in capitals, two spaces apart. */
static void
view_fingerprint(
	char *out,
	size_t size,
	const char *fingerprint,
	unsigned first,
	unsigned count)
{
	size_t length;
	size_t used;
	unsigned group;
	unsigned digit;
	char c;

	/* Only the groups that are whole in the fingerprint. */
	length = strlen(fingerprint);
	used = 0U;
	for (group = first; group < first + count && (size_t)(group + 1U) * 4U <= length; group++) {
		if (used + 7U >= size)
			break;

		/* Two spaces between groups. */
		if (group > first) {
			out[used++] = ' ';
			out[used++] = ' ';
		}

		/* The four digits, in capitals. */
		for (digit = 0U; digit < 4U; digit++) {
			c = fingerprint[group * 4U + digit];
			if (c >= 'a' && c <= 'f')
				c = (char)(c - 'a' + 'A');

			/* The digit, in its capital. */
			out[used++] = c;
		}
	}

	/* The text ends. */
	out[used] = '\0';
}
