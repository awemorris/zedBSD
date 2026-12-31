/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form that adds a server or changes one (form.h): the protocol, the
 * server and who signs in, the shared folder of SMB with the folders a test
 * listed, the name, the options that are seldom needed, and Cancel, Save and
 * Connect.  An address pasted as the server is taken apart into its fields.
 * What the window can tell without the server is checked here; the rest is
 * said by the daemon's answer, at the field it names.  Leaving a form with
 * changes is asked about, and the password typed is wiped whenever the form
 * is left.  While a test asks something, its card (ask.h) stands where
 * "Connecting..." would.
 *
 * The form is laid out twice each frame: once to measure its height, then to
 * draw it at its scroll.
 */

#include "userland/desktop/remotefiles/form.h"

#include "userland/desktop/remotefiles/ask.h"
#include "userland/desktop/remotefiles/target.h"
#include "userland/desktop/remotefiles/view-text.h"
#include "userland/desktop/remotefiles/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The panel's parts: the inner margin, wide and narrow, and the width below which labels go above the fields. */
#define FORM_PAD		20
#define FORM_PAD_NARROW		12
#define FORM_STACKED_BELOW	420

/* The spaces between the parts, the room of the title, and the space inside a field before its text. */
#define FORM_TITLE_HEIGHT	30
#define FORM_GAP		10
#define FORM_GAP_SMALL		4
#define FORM_GAP_BUTTONS	10
#define FORM_GAP_SECTION	18
#define FORM_FIELD_PAD		10

/* The label column of a wide form: its least and most width, and the space after it. */
#define FORM_LABEL_MIN		96
#define FORM_LABEL_MAX		170
#define FORM_LABEL_GAP		12

/* The buttons' least width, and the protocol buttons' least width. */
#define FORM_BUTTON_MIN		88
#define FORM_TYPE_MIN		80

/* A disclosure's row: its height, the chevron's button and its picture. */
#define FORM_TOGGLE_HEIGHT	30
#define FORM_TOGGLE_ICON	28
#define FORM_TOGGLE_PICTURE	16

/* The shared folders: a row's height, how many show at once, the edge around them and the scroll bar's room. */
#define FORM_SHARE_ROW		44
#define FORM_SHARE_ROWS		6
#define FORM_SHARE_EDGE		4
#define FORM_SHARE_BAR		8

/* The text sizes. */
#define FORM_TEXT_TITLE		20U
#define FORM_TEXT_BODY		14U
#define FORM_TEXT_NOTE		12U

/* The most shared folders kept, as many as the client tells. */
#define FORM_SHARES		256U

/* The room of the line of trouble and of the server's details. */
#define FORM_MESSAGE		768U
#define FORM_DETAIL		256U

/* The room of the text that tells what a test listed the folders for. */
#define FORM_KEY		(4U * KL_FIELD_MAX + 16U)

/* The widgets' ids, apart from those of the other parts of the window; each field's id is FORM_ID_FIELD and its place. */
#define FORM_ID_CANCEL		401U
#define FORM_ID_SAVE		402U
#define FORM_ID_CONNECT		403U
#define FORM_ID_TYPE		404U
#define FORM_ID_SHARES		406U
#define FORM_ID_MORE		407U
#define FORM_ID_MORE_LABEL	408U
#define FORM_ID_AUTOMATIC	409U
#define FORM_ID_REMEMBER	410U
#define FORM_ID_SCROLL		411U
#define FORM_ID_DIALOG		412U
#define FORM_ID_DETAILS		413U
#define FORM_ID_DETAILS_LABEL	414U
#define FORM_ID_FIELD		420U

/* The buttons pressed in a frame (bits). */
#define FORM_PRESSED_CANCEL	1U
#define FORM_PRESSED_SAVE	2U
#define FORM_PRESSED_CONNECT	4U

/* The fields, by their place in the form's arrays. */
enum form_field {
	FORM_HOST,
	FORM_USER,
	FORM_PASSWORD,
	FORM_SHARE,
	FORM_NAME,
	FORM_PORT,
	FORM_DOMAIN,
	FORM_FOLDER,
	FORM_KEY_FILE,
	FORM_FIELDS
};

/*
 * One protocol the form can make a server of: its URL scheme, the name on its
 * button (not translated) and the RF_FIELD_* it asks for.  The fields are the
 * same as the protocol's backend asks for; the window does not link the
 * backends.
 */
struct form_kind {
	const char *scheme;
	const char *title;
	unsigned fields;
};

/*
 * What the form keeps between frames.  One lives as long as the view; showing
 * a server or a new one starts it over, and only the password is wiped when
 * the form is left.
 */
struct rf_form {
	/* Whether a kept server is changed, the registration it had, and the protocol chosen now and at the start. */
	int editing;
	struct rf_registration original;
	size_t kind;
	size_t loaded_kind;

	/* The fields, their texts at the start, and the two switches of a new server with their start. */
	struct kl_field fields[FORM_FIELDS];
	char loaded[FORM_FIELDS][KL_FIELD_MAX];
	int automatic;
	int remember;
	int loaded_automatic;
	int loaded_remember;

	/* Its Connect or Save is under way; More Options and Details are open. */
	int busy;
	int more_open;
	int detail_open;

	/* What went wrong (the line of trouble, the fields with a red edge, the server's words), and Connect as Guest offered. */
	unsigned bad;
	char message[FORM_MESSAGE];
	char detail[FORM_DETAIL];
	int guest_offered;

	/* The shared folders a test listed, what they were listed for, and the list's selection and scroll. */
	struct rf_client_share shares[FORM_SHARES];
	size_t share_count;
	int shares_more;
	int listed;
	char listed_key[FORM_KEY];
	struct kl_list share_rows;

	/* The form asks whether to give up its changes. */
	int asking;

	/* The panel's scroll: whether it goes back to the top, to the line of trouble or to the folders listed, at the next frame. */
	struct kl_scroll scroll;
	int rewind;
	int reveal_status;
	int reveal_shares;

	/* The keyboard: the server's field had it, the widget last brought into sight, and the one to focus next. */
	int host_focused;
	uint32_t focused;
	uint32_t focus_wanted;

	/* Something changed, so the frame is drawn once more. */
	int again;

	/* A test's card stood in the last frame, so that a new one is brought into sight. */
	int carded;
};

/* Where the layout is: the content's left edge and width, the next part's top, whether it draws or only measures, and what was done. */
struct form_layout {
	const struct kl_style *style;
	struct kl_ui *ui;
	struct kl_rect place;
	uint64_t now_us;
	int x;
	int width;
	int y;
	int stacked;
	int label_width;
	int drawing;
	unsigned pressed;
	int submitted;
	int cancelled;

	/* The frame, for a test's card, and what the card chose. */
	struct rf_draw *draw;
	struct rf_view_wish *wish;
};

/* The protocols, SFTP first: the one a new server starts with. */
static const struct form_kind form_kinds[] = {
	{ "sftp", "SFTP", RF_FIELD_USER | RF_FIELD_PASSWORD | RF_FIELD_FOLDER | RF_FIELD_KEY_FILE | RF_FIELD_PORT },
	{ "smb", "SMB", RF_FIELD_USER | RF_FIELD_PASSWORD | RF_FIELD_DOMAIN | RF_FIELD_PLACE | RF_FIELD_FOLDER | RF_FIELD_PORT }
};

/* The heads that start the server's words with the kind of a refusal, which the window's own sentence says already. */
static const char *const form_detail_heads[] = {
	"password: ",
	"method: ",
	"key-changed: ",
	"key-revoked: ",
	"key-unknown: ",
	"guest: ",
	"share: ",
	"folder: "
};

static void form_load(struct rf_form *form, enum form_field field, const char *text);
static size_t form_kind_of(const char *scheme);
static void form_parts(struct rf_form *form, struct form_layout *layout);
static void form_type_row(struct rf_form *form, struct form_layout *layout);
static void form_field_row(struct rf_form *form, struct form_layout *layout, enum form_field field, const char *label, const char *placeholder);
static void form_field_box(struct rf_form *form, struct form_layout *layout, enum form_field field, const struct kl_rect *rect, const char *placeholder);
static void form_static_field(struct rf_form *form, struct form_layout *layout, enum form_field field, const struct kl_rect *rect, const char *placeholder);
static void form_label(struct form_layout *layout, const char *label, int x, int width, int height);
static void form_share_list(struct rf_form *form, struct form_layout *layout);
static void form_share_row(const struct kl_style *style, const struct rf_client_share *share, const struct kl_rect *row, kl_color ink, kl_color quiet);
static int form_toggle(struct rf_form *form, struct form_layout *layout, uint32_t id, uint32_t label_id, const char *label, int open);
static void form_switch_row(struct rf_form *form, struct form_layout *layout, uint32_t id, const char *label, int *on);
static void form_status(struct rf_form *form, struct form_layout *layout);
static void form_buttons(struct rf_form *form, struct form_layout *layout);
static void form_reveal(struct rf_form *form, struct form_layout *layout, uint32_t id, const struct kl_rect *rect);
static void form_reveal_rows(struct rf_form *form, struct form_layout *layout, int top, int bottom);
static int form_label_width(const struct rf_form *form, const struct kl_style *style, int width);
static int form_question(struct rf_form *form, struct rf_draw *draw, const struct kl_rect *window);
static void form_choose(struct rf_form *form, enum rf_view_action action, struct rf_view_wish *wish);
static void form_split(struct rf_form *form);
static void form_split_take(struct rf_form *form, const struct rf_place *place);
static int form_entry(struct rf_form *form, struct rf_registration *entry, int need_share);
static void form_words_entry(const struct rf_form *form, struct rf_registration *entry);
static const char *form_value(const struct rf_form *form, enum form_field field, const char *original);
static void form_trimmed(const char *text, char *out, size_t size);
static int form_port_of(const char *text, unsigned *port);
static void form_refuse(struct rf_form *form, enum form_field field, const char *message);
static void form_name_hint(const struct rf_form *form, char *hint, size_t size);
static void form_key(const struct rf_form *form, char *key, size_t size);
static void form_follow_shares(struct rf_form *form);
static int form_modified(const struct rf_form *form);
static int form_more_filled(const struct rf_form *form);
static void form_edited(struct rf_form *form, enum form_field field);
static const char *form_detail_text(const char *detail);
static void form_answered(struct rf_form *form, const struct rf_client_result *result);
static void form_refused_field(struct rf_form *form, const struct rf_client_result *result);

/*
 * Makes the form's state, set for a new server.
 */
int
rf_form_open(
	struct rf_form **form)
{
	struct rf_form *made;
	int error;

	/* Nothing is made yet. */
	*form = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The selection and scroll of the shared folders. */
	error = kl_list_init(&made->share_rows);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The panel's scroll. */
	error = kl_scroll_init(&made->scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_list_release(&made->share_rows);
		free(made);
		return error;
	}

	/* A new server's fields to begin with. */
	rf_form_show(made, NULL);
	*form = made;

	/* Succeeded: the form can be drawn. */
	return 0;
}

/*
 * Lets go of the form, wiping what was typed.
 */
void
rf_form_close(
	struct rf_form *form)
{
	/* Nothing was made. */
	if (form == NULL)
		return;

	/* The password goes first. */
	rf_form_wipe(form);

	/* The list's and the panel's scrolls, then the form. */
	kl_list_release(&form->share_rows);
	kl_scroll_release(&form->scroll);
	free(form);
}

/*
 * Starts the form for a kept server, or for a new one.
 */
void
rf_form_show(
	struct rf_form *form,
	const struct rf_registration *entry)
{
	struct rf_registration original;
	char port[16];
	size_t index;

	/* The registration is copied first, as it may be the form's own. */
	memset(&original, 0, sizeof(original));
	if (entry != NULL)
		original = *entry;

	/* What was typed before goes, the password wiped first. */
	rf_form_wipe(form);
	for (index = 0U; index < FORM_FIELDS; index++) {
		memset(&form->fields[index], 0, sizeof(form->fields[index]));
		form->loaded[index][0] = '\0';
	}
	form->fields[FORM_PASSWORD].secret = 1;

	/* Everything said about the fields before goes too. */
	form->busy = 0;
	form->bad = 0U;
	form->message[0] = '\0';
	form->detail[0] = '\0';
	form->detail_open = 0;
	form->guest_offered = 0;
	form->listed = 0;
	form->share_count = 0U;
	form->shares_more = 0;
	form->share_rows.selected = -1;
	form->asking = 0;

	/* The panel starts at its top. */
	form->rewind = 1;
	form->reveal_status = 0;
	form->reveal_shares = 0;
	form->host_focused = 0;
	form->focused = 0U;
	form->again = 1;

	/* A new server: SFTP, both switches on, and the keyboard at the server. */
	form->editing = 0;
	form->original = original;
	form->kind = 0U;
	form->automatic = 1;
	form->remember = 1;
	form->focus_wanted = FORM_ID_FIELD + FORM_HOST;

	/* A kept server's fields; the keyboard waits for the user. */
	if (entry != NULL) {
		form->editing = 1;
		form->focus_wanted = 0U;
		form->kind = form_kind_of(original.place.scheme);
		form->automatic = original.automatic;
		form->remember = original.remember;

		/* The port only when the registration names one. */
		port[0] = '\0';
		if (original.place.port != 0U)
			(void)snprintf(port, sizeof(port), "%u", original.place.port);

		/* Each text, cut to the field's room when it is longer. */
		form_load(form, FORM_HOST, original.place.host);
		form_load(form, FORM_USER, original.place.user);
		form_load(form, FORM_SHARE, original.place.place);
		form_load(form, FORM_NAME, original.name);
		form_load(form, FORM_PORT, port);
		form_load(form, FORM_DOMAIN, original.place.domain);
		form_load(form, FORM_FOLDER, original.place.folder);
		form_load(form, FORM_KEY_FILE, original.key_file);
	}

	/* The start to tell changes from. */
	form->loaded_kind = form->kind;
	form->loaded_automatic = form->automatic;
	form->loaded_remember = form->remember;

	/* The options that hold something are shown. */
	form->more_open = form_more_filled(form);
}

/*
 * Draws the form and tells whether it may go.
 */
int
rf_form_draw(
	struct rf_form *form,
	struct rf_draw *draw,
	const struct kl_rect *place,
	const struct kl_rect *window,
	struct rf_view_wish *wish)
{
	const struct kl_style *style;
	struct form_layout layout;
	struct kl_rect clip;
	int padding;
	int height;
	int focused;
	int answer;
	int may;

	style = draw->style;

	/* The keyboard goes where the last change asked. */
	if (form->focus_wanted != 0U)
		kl_ui_set_focus(draw->ui, form->focus_wanted, 0U);
	form->focus_wanted = 0U;

	/* An address left in the server's field is taken apart. */
	focused = kl_ui_has_focus(draw->ui, FORM_ID_FIELD + FORM_HOST, 0U);
	if (form->host_focused && !focused && !form->busy)
		form_split(form);
	form->host_focused = focused;

	/* A list of another server's folders goes. */
	form_follow_shares(form);

	/* The content's place: labels above the fields and buttons one above another in a narrow panel. */
	memset(&layout, 0, sizeof(layout));
	layout.style = style;
	layout.ui = draw->ui;
	layout.place = *place;
	layout.now_us = draw->now_us;
	layout.draw = draw;
	layout.wish = wish;
	padding = FORM_PAD;
	if (place->width < FORM_STACKED_BELOW) {
		layout.stacked = 1;
		padding = FORM_PAD_NARROW;
	}
	layout.x = place->x + padding;
	layout.width = place->width - 2 * padding;
	layout.label_width = form_label_width(form, style, layout.width);

	/* Measures the content's height. */
	layout.drawing = 0;
	layout.y = 0;
	form_parts(form, &layout);
	height = layout.y + 2 * FORM_PAD;

	/* The panel scrolls when the content does not fit; a new form starts at its top. */
	kl_scroll_set_size(&form->scroll, (double)place->width, (double)height, (double)place->width, (double)place->height);
	if (form->rewind)
		kl_scroll_move_to(&form->scroll, 0.0, 0.0, 0, draw->now_us);
	form->rewind = 0;
	kl_ui_scroll_region(draw->ui, FORM_ID_SCROLL, place, &form->scroll);

	/* Draws the parts within the panel. */
	clip.x = place->x + 1;
	clip.y = place->y + 1;
	clip.width = place->width - 2;
	clip.height = place->height - 2;
	kl_canvas_clip_push(style->canvas, &clip);
	layout.drawing = 1;
	layout.y = place->y + FORM_PAD - (int)form->scroll.y;
	form_parts(form, &layout);
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&form->scroll, style->canvas, place, style->theme, draw->now_us);

	/* The question about the changes stands over the window and takes the frame. */
	if (form->asking) {
		answer = form_question(form, draw, window);
		if (form->again)
			draw->again = 1;
		form->again = 0;
		return answer;
	}

	/* Esc in a field leaves the form, asking first when it has changes. */
	if (layout.cancelled) {
		may = rf_form_leave(form);
		if (may)
			return 1;
		draw->again = 1;
		return 0;
	}

	/* Cancel stops what is under way, else the form goes. */
	if ((layout.pressed & FORM_PRESSED_CANCEL) != 0U) {
		if (!form->busy)
			return 1;
		wish->action = RF_VIEW_FORM_STOP;
		if (form->editing)
			memcpy(wish->id, form->original.id, sizeof(wish->id));
	}

	/* Save keeps the server; Connect, Enter in a field and a shared folder activated try it. */
	if (!form->busy) {
		if ((layout.pressed & FORM_PRESSED_SAVE) != 0U) {
			form_choose(form, RF_VIEW_FORM_SAVE, wish);
		} else if ((layout.pressed & FORM_PRESSED_CONNECT) != 0U || layout.submitted) {
			form_choose(form, RF_VIEW_FORM_CONNECT, wish);
		}
	}

	/* A change is shown in the next frame. */
	if (form->again)
		draw->again = 1;
	form->again = 0;

	/* Succeeded: the form stays. */
	return 0;
}

/*
 * Tells whether the form may be left without losing what was typed.
 */
int
rf_form_leave(
	struct rf_form *form)
{
	int modified;

	/* The question stands already. */
	if (form->asking)
		return 0;

	/* Nothing would be lost. */
	modified = form_modified(form);
	if (!modified)
		return 1;

	/* The user is asked first. */
	form->asking = 1;
	form->again = 1;

	/* Succeeded: the answer comes from rf_form_draw. */
	return 0;
}

/*
 * Says that the form's Connect or Save is under way.
 */
void
rf_form_busy(
	struct rf_form *form,
	int busy)
{
	/* What went wrong before goes with a new try. */
	if (busy) {
		form->message[0] = '\0';
		form->detail[0] = '\0';
		form->bad = 0U;
		form->reveal_status = 1;
	}

	/* Its controls are off meanwhile. */
	form->busy = busy;
	form->again = 1;
}

/*
 * Takes what made the form's Connect or Save fail.
 */
void
rf_form_failed(
	struct rf_form *form,
	const struct rf_client_result *result)
{
	const char *reason;
	char most[16];

	/* The form is free for another try, with nothing said yet. */
	form->busy = 0;
	form->bad = 0U;
	form->message[0] = '\0';
	form->detail[0] = '\0';
	form->detail_open = 0;
	form->guest_offered = 0;
	form->reveal_status = 1;
	form->again = 1;

	/* A test that did not connect tells why in a word; otherwise an errno. */
	if (result->error == 0) {
		form_answered(form, result);
	} else if (result->error == ETIMEDOUT) {
		(void)snprintf(form->message, sizeof(form->message), "%s", kl_tr("Remote Files did not start."));
	} else if (result->error == EEXIST) {
		form_refuse(form, FORM_NAME, kl_tr("Another server has this name."));
	} else if (result->error == ENOSPC) {
		(void)snprintf(most, sizeof(most), "%u", RF_SERVERS_MOST);
		(void)kl_tr_format(form->message, sizeof(form->message), kl_tr("No more than {1} servers can be kept."), most, (const char *)NULL);
	} else if (result->error == EINVAL && result->word[0] != '\0') {
		form_refused_field(form, result);
	} else {
		reason = strerror(result->error);
		(void)kl_tr_format(form->message, sizeof(form->message), kl_tr("It could not be done: {1}"), reason, (const char *)NULL);
	}
}

/*
 * Takes the shared folders a test listed.
 */
void
rf_form_shares(
	struct rf_form *form,
	const struct rf_client_share *shares,
	size_t count,
	int more)
{
	/* As many as the form keeps; a missing list is an empty one. */
	if (shares == NULL)
		count = 0U;
	if (count > FORM_SHARES)
		count = FORM_SHARES;
	if (count != 0U)
		memcpy(form->shares, shares, count * sizeof(form->shares[0]));
	form->share_count = count;
	form->shares_more = more;

	/* What they were listed for, so that another server drops them. */
	form->listed = 1;
	form_key(form, form->listed_key, sizeof(form->listed_key));

	/* The form is free again, and nothing is wrong. */
	form->busy = 0;
	form->bad = 0U;
	form->message[0] = '\0';
	form->detail[0] = '\0';
	form->guest_offered = 0;
	form->share_rows.selected = -1;
	form->again = 1;

	/* A server that lists none has its folder typed, else the folders are brought into sight. */
	form->reveal_shares = 0;
	if (count == 0U) {
		form->reveal_status = 1;
		(void)snprintf(form->message, sizeof(form->message), "%s", kl_tr("This server does not show its shared folders. Type the name."));
		form->focus_wanted = FORM_ID_FIELD + FORM_SHARE;
	} else {
		form->reveal_shares = 1;
	}
}

/*
 * Tells whether a test with these fields listed the folders.
 */
int
rf_form_signed_in(
	const struct rf_form *form)
{
	char key[FORM_KEY];
	int same;

	/* No test listed them. */
	if (!form->listed)
		return 0;

	/* The fields that say which server and who must be the same. */
	form_key(form, key, sizeof(key));
	same = strcmp(key, form->listed_key);
	if (same != 0)
		return 0;

	/* Succeeded: no other test is needed. */
	return 1;
}

/*
 * Copies the password typed.
 */
int
rf_form_take_password(
	struct rf_form *form,
	char *password,
	size_t size)
{
	/* Nothing to give without room. */
	if (size == 0U)
		return 0;
	password[0] = '\0';

	/* An empty field. */
	if (form->fields[FORM_PASSWORD].length == 0U)
		return 0;
	(void)snprintf(password, size, "%s", form->fields[FORM_PASSWORD].text);

	/* Succeeded: the password is the caller's to wipe. */
	return 1;
}

/*
 * Wipes the password typed.
 */
void
rf_form_wipe(
	struct rf_form *form)
{
	struct kl_field *field;

	/* Every byte of the field, then its places. */
	field = &form->fields[FORM_PASSWORD];
	explicit_bzero(field->text, sizeof(field->text));
	field->length = 0U;
	field->caret = 0U;
	field->anchor = 0U;
	field->scroll = 0;
}

/* Sets a field's text at the start and remembers it. */
static void
form_load(
	struct rf_form *form,
	enum form_field field,
	const char *text)
{
	size_t length;

	/* The field cuts a longer text between characters; what it took is what an untouched one holds. */
	kl_field_set(&form->fields[field], text);
	length = strlen(form->fields[field].text);
	memcpy(form->loaded[field], form->fields[field].text, length + 1U);
}

/* Gives the protocol of a scheme, SFTP for one the form has not. */
static size_t
form_kind_of(
	const char *scheme)
{
	size_t index;
	int same;

	/* Every protocol of the form. */
	for (index = 0U; index < sizeof(form_kinds) / sizeof(form_kinds[0]); index++) {
		same = strcasecmp(form_kinds[index].scheme, scheme);
		if (same == 0)
			return index;
	}

	/* Succeeded: the first one. */
	return 0U;
}

/* Lays out the form's parts from the top, and draws them when the layout draws. */
static void
form_parts(
	struct rf_form *form,
	struct form_layout *layout)
{
	const struct kl_theme *theme;
	const char *title;
	char hint[256];
	unsigned fields;
	int baseline;
	int pressed;

	theme = layout->style->theme;

	/* The title says which of the two it is. */
	title = kl_tr("New Server");
	if (form->editing)
		title = kl_tr("Edit Server");
	if (layout->drawing) {
		baseline = kl_text_center(FORM_TEXT_TITLE, layout->y, FORM_TITLE_HEIGHT);
		(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, layout->x, baseline, title, FORM_TEXT_TITLE, 1, layout->width, theme->text);
	}
	layout->y += FORM_TITLE_HEIGHT + FORM_GAP_SMALL;

	/* What to type. */
	layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, kl_tr("Enter the server, or paste an address such as sftp://user@host/folder."), FORM_TEXT_BODY, 0, theme->text_secondary, layout->drawing);
	layout->y += FORM_GAP;

	/* The protocol, the server, who signs in and the password. */
	form_type_row(form, layout);
	form_field_row(form, layout, FORM_HOST, kl_tr("Server"), NULL);
	form_field_row(form, layout, FORM_USER, kl_tr("User Name"), NULL);
	form_field_row(form, layout, FORM_PASSWORD, kl_tr("Password"), kl_tr("Asked when connecting"));

	/* The shared folder with the folders listed, or the folder to start in. */
	fields = form_kinds[form->kind].fields;
	if ((fields & RF_FIELD_PLACE) != 0U) {
		form_field_row(form, layout, FORM_SHARE, kl_tr("Shared Folder"), kl_tr("Choose after signing in"));
		form_share_list(form, layout);
	} else if ((fields & RF_FIELD_FOLDER) != 0U) {
		form_field_row(form, layout, FORM_FOLDER, kl_tr("Folder"), kl_tr("Home folder"));
	}

	/* The name, with the one it would get in faint letters. */
	form_name_hint(form, hint, sizeof(hint));
	form_field_row(form, layout, FORM_NAME, kl_tr("Name"), hint);

	/* The options seldom needed. */
	pressed = form_toggle(form, layout, FORM_ID_MORE, FORM_ID_MORE_LABEL, kl_tr("More Options"), form->more_open);
	if (pressed) {
		if (form->more_open) {
			form->more_open = 0;
		} else {
			form->more_open = 1;
		}
		form->again = 1;
	}

	/* The fields of those; SMB's folder is here since the shared folder stands above. */
	if (form->more_open) {
		form_field_row(form, layout, FORM_PORT, kl_tr("Port"), NULL);
		if ((fields & RF_FIELD_DOMAIN) != 0U)
			form_field_row(form, layout, FORM_DOMAIN, kl_tr("Domain"), NULL);
		if ((fields & RF_FIELD_PLACE) != 0U)
			form_field_row(form, layout, FORM_FOLDER, kl_tr("Folder"), NULL);
		if ((fields & RF_FIELD_KEY_FILE) != 0U)
			form_field_row(form, layout, FORM_KEY_FILE, kl_tr("Key File"), kl_tr("The usual keys in ~/.ssh"));
	}

	/* The two switches of a new server; a kept one has them in its details. */
	if (!form->editing) {
		layout->y += FORM_GAP_SMALL;
		form_switch_row(form, layout, FORM_ID_AUTOMATIC, kl_tr("Connect when I log in"), &form->automatic);
		form_switch_row(form, layout, FORM_ID_REMEMBER, kl_tr("Remember the password"), &form->remember);
	}

	/* What is under way or went wrong, then the buttons. */
	form_status(form, layout);
	form_buttons(form, layout);
}

/* The two protocol buttons beside their label; a kept server keeps its protocol. */
static void
form_type_row(
	struct rf_form *form,
	struct form_layout *layout)
{
	struct kl_rect rect;
	struct kl_text_line line;
	unsigned flags;
	size_t index;
	int width;
	int pressed;
	int height;

	height = layout->style->theme->control_height;

	/* The label above, or beside. */
	rect.x = layout->x;
	if (layout->stacked) {
		kl_text_metrics(layout->style->text, FORM_TEXT_BODY, &line);
		form_label(layout, kl_tr("Type"), layout->x, layout->width, line.height);
		layout->y += line.height + FORM_GAP_SMALL;
	} else {
		form_label(layout, kl_tr("Type"), layout->x, layout->label_width - FORM_LABEL_GAP, height);
		rect.x += layout->label_width;
	}
	rect.y = layout->y;
	rect.height = height;

	/* Each protocol, the chosen one in the accent. */
	for (index = 0U; index < sizeof(form_kinds) / sizeof(form_kinds[0]); index++) {
		width = kl_button_width(layout->style, form_kinds[index].title);
		if (width < FORM_TYPE_MIN)
			width = FORM_TYPE_MIN;
		rect.width = width;

		/* The one chosen, and none to press while the protocol cannot change. */
		flags = 0U;
		if (index == form->kind)
			flags = KL_BUTTON_PRIMARY;
		if (form->editing || form->busy)
			flags |= KL_BUTTON_DISABLED;

		/* Draws it, and takes another protocol. */
		if (layout->drawing) {
			pressed = kl_button(layout->ui, layout->style, FORM_ID_TYPE + (uint32_t)index, &rect, form_kinds[index].title, flags);
			form_reveal(form, layout, FORM_ID_TYPE + (uint32_t)index, &rect);
			if (pressed && index != form->kind) {
				form->kind = index;
				form_edited(form, FORM_HOST);
			}
		}
		rect.x += width + FORM_GAP_SMALL;
	}
	layout->y += height + FORM_GAP;
}

/* A field with its label beside it, or above it in a narrow panel. */
static void
form_field_row(
	struct rf_form *form,
	struct form_layout *layout,
	enum form_field field,
	const char *label,
	const char *placeholder)
{
	struct kl_rect rect;
	struct kl_text_line line;
	int height;

	height = layout->style->theme->control_height;

	/* The label above, or beside. */
	rect.x = layout->x;
	rect.width = layout->width;
	if (layout->stacked) {
		kl_text_metrics(layout->style->text, FORM_TEXT_BODY, &line);
		form_label(layout, label, layout->x, layout->width, line.height);
		layout->y += line.height + FORM_GAP_SMALL;
	} else {
		form_label(layout, label, layout->x, layout->label_width - FORM_LABEL_GAP, height);
		rect.x += layout->label_width;
		rect.width -= layout->label_width;
	}

	/* The field, and the room under it. */
	rect.y = layout->y;
	rect.height = height;
	form_field_box(form, layout, field, &rect, placeholder);
	layout->y += height + FORM_GAP;
}

/* Draws one field with its red edge when it cannot be used, and takes what was typed. */
static void
form_field_box(
	struct rf_form *form,
	struct form_layout *layout,
	enum form_field field,
	const struct kl_rect *rect,
	const char *placeholder)
{
	const struct kl_theme *theme;
	uint32_t id;
	unsigned changes;

	/* Only measured: nothing is drawn or taken. */
	if (!layout->drawing)
		return;

	/* A field off while the form is busy only shows its text. */
	if (form->busy) {
		form_static_field(form, layout, field, rect, placeholder);
		return;
	}

	/* The field itself. */
	id = FORM_ID_FIELD + (uint32_t)field;
	changes = kl_field(layout->ui, layout->style, id, rect, &form->fields[field], placeholder);

	/* A change takes back what was said about the fields. */
	if ((changes & KL_FIELD_CHANGED) != 0U)
		form_edited(form, field);

	/* Enter connects, and Esc leaves the form. */
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		layout->submitted = 1;
	if ((changes & KL_FIELD_CANCELLED) != 0U)
		layout->cancelled = 1;

	/* The red edge of a field that cannot be used. */
	theme = layout->style->theme;
	if ((form->bad & (1U << field)) != 0U)
		kl_canvas_round_border(layout->style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.5f, theme->danger);

	/* Brings a field that got the keyboard into sight. */
	form_reveal(form, layout, id, rect);
}

/* Draws a field that takes no input: its text, or dots for the password, in the faint ink. */
static void
form_static_field(
	struct rf_form *form,
	struct form_layout *layout,
	enum form_field field,
	const struct kl_rect *rect,
	const char *placeholder)
{
	const struct kl_theme *theme;
	const struct kl_field *shown;
	const char *text;
	char dots[KL_FIELD_MAX * 3U];
	size_t index;
	size_t used;
	int baseline;

	theme = layout->style->theme;
	shown = &form->fields[field];
	text = shown->text;

	/* A password shows a dot for each of its characters. */
	if (shown->secret) {
		used = 0U;
		for (index = 0U; index < shown->length && used + 4U < sizeof(dots); index++) {
			/* Only a character's first byte makes a dot. */
			if (((unsigned char)shown->text[index] & 0xc0U) == 0x80U)
				continue;
			memcpy(dots + used, "\xe2\x80\xa2", 3U);
			used += 3U;
		}
		dots[used] = '\0';
		text = dots;
	}

	/* An empty field shows its hint. */
	if (text[0] == '\0' && placeholder != NULL)
		text = placeholder;

	/* The ground and edge of a field, then its words. */
	kl_canvas_round(layout->style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, theme->control);
	kl_canvas_round_border(layout->style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.0f, theme->control_edge);
	baseline = kl_text_center(FORM_TEXT_BODY, rect->y, rect->height);
	(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, rect->x + FORM_FIELD_PAD, baseline, text, FORM_TEXT_BODY, 0, rect->width - 2 * FORM_FIELD_PAD, theme->text_faint);
}

/* A field's label within a width, in the middle of a height. */
static void
form_label(
	struct form_layout *layout,
	const char *label,
	int x,
	int width,
	int height)
{
	int baseline;

	/* Only measured: nothing is drawn. */
	if (!layout->drawing)
		return;

	/* The label, quiet. */
	baseline = kl_text_center(FORM_TEXT_BODY, layout->y, height);
	(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, x, baseline, label, FORM_TEXT_BODY, 0, width, layout->style->theme->text_secondary);
}

/*
 * The shared folders a test listed, under their field: up to six rows with
 * more scrolling inside, and a line when the server has others.  A row chosen
 * is put in the field; a row activated connects.
 */
static void
form_share_list(
	struct rf_form *form,
	struct form_layout *layout)
{
	const struct kl_theme *theme;
	struct kl_theme rows_theme;
	struct kl_style rows_style;
	struct kl_rect frame;
	struct kl_rect rows;
	struct kl_rect row;
	kl_color ink;
	kl_color quiet;
	unsigned changes;
	size_t first;
	size_t last;
	size_t index;
	size_t visible;
	long chosen;
	int same;

	/* Only when a test listed some. */
	if (!form->listed || form->share_count == 0U)
		return;
	theme = layout->style->theme;

	/* The frame stands in the field's column, close under the field. */
	visible = form->share_count;
	if (visible > FORM_SHARE_ROWS)
		visible = FORM_SHARE_ROWS;
	frame.x = layout->x;
	frame.width = layout->width;
	if (!layout->stacked) {
		frame.x += layout->label_width;
		frame.width -= layout->label_width;
	}
	frame.y = layout->y - FORM_GAP + FORM_GAP_SMALL;
	frame.height = (int)visible * FORM_SHARE_ROW + 2 * FORM_SHARE_EDGE;

	/* Folders just listed are brought into sight. */
	if (layout->drawing && form->reveal_shares) {
		form->reveal_shares = 0;
		form_reveal_rows(form, layout, frame.y, frame.y + frame.height);
	}

	/* The frame and its rows. */
	if (layout->drawing) {
		kl_canvas_round(layout->style->canvas, (float)frame.x, (float)frame.y, (float)frame.width, (float)frame.height, theme->control_radius, theme->panel);
		kl_canvas_round_border(layout->style->canvas, (float)frame.x, (float)frame.y, (float)frame.width, (float)frame.height, theme->control_radius, 1.0f, theme->control_edge);

		/* The row of the folder in the field is the one selected. */
		chosen = -1;
		for (index = 0U; index < form->share_count; index++) {
			same = strcmp(form->shares[index].name, form->fields[FORM_SHARE].text);
			if (same == 0)
				chosen = (long)index;
		}
		form->share_rows.selected = chosen;

		/* Taller rows than the theme's, for a finger. */
		rows_theme = *theme;
		rows_theme.row_height = FORM_SHARE_ROW;
		rows_style = *layout->style;
		rows_style.theme = &rows_theme;
		rows.x = frame.x + FORM_SHARE_EDGE;
		rows.y = frame.y + FORM_SHARE_EDGE;
		rows.width = frame.width - 2 * FORM_SHARE_EDGE + FORM_SHARE_BAR;
		rows.height = frame.height - 2 * FORM_SHARE_EDGE;

		/* Each row in sight, with its name and what the server says of it. */
		changes = kl_list_begin(layout->ui, &rows_style, FORM_ID_SHARES, &rows, &form->share_rows, form->share_count, &first, &last);
		for (index = first; index < last; index++) {
			changes |= kl_list_row(layout->ui, &rows_style, FORM_ID_SHARES, &rows, &form->share_rows, index, &row, &ink);
			quiet = theme->text_secondary;
			if (ink != theme->text)
				quiet = ink;
			form_share_row(layout->style, &form->shares[index], &row, ink, quiet);
		}
		kl_list_end(layout->ui, &rows_style, &rows, &form->share_rows);

		/* A row chosen by a click, a tap or a key goes in the field; an activated one connects. */
		if (!form->busy && (changes & (KL_LIST_SELECTED | KL_LIST_ACTIVATED | KL_LIST_TOUCHED)) != 0U && form->share_rows.selected >= 0) {
			index = (size_t)form->share_rows.selected;
			kl_field_set(&form->fields[FORM_SHARE], form->shares[index].name);
			form_edited(form, FORM_SHARE);
			if ((changes & KL_LIST_ACTIVATED) != 0U)
				layout->submitted = 1;
		}
	}
	layout->y = frame.y + frame.height + FORM_GAP;

	/* Folders the list does not hold. */
	if (form->shares_more) {
		layout->y = rf_text_wrapped(layout->style, frame.x, layout->y - FORM_GAP_SMALL, frame.width, kl_tr("Not all shared folders are shown."), FORM_TEXT_NOTE, 0, theme->text_secondary, layout->drawing);
		layout->y += FORM_GAP;
	}
}

/* Draws one shared folder's row: its name and, beside it, what the server says of it. */
static void
form_share_row(
	const struct kl_style *style,
	const struct rf_client_share *share,
	const struct kl_rect *row,
	kl_color ink,
	kl_color quiet)
{
	size_t length;
	int baseline;
	int width;
	int name;

	/* The name takes what it needs, up to half the row when there is a note. */
	width = row->width - 2 * FORM_FIELD_PAD;
	length = strlen(share->name);
	name = kl_text_width(style->text, share->name, length, FORM_TEXT_BODY, 0);
	if (name > width / 2 && share->note[0] != '\0')
		name = width / 2;
	if (name > width)
		name = width;
	baseline = kl_text_center(FORM_TEXT_BODY, row->y, row->height);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + FORM_FIELD_PAD, baseline, share->name, FORM_TEXT_BODY, 0, name, ink);

	/* The note in the rest. */
	width -= name + 2 * FORM_FIELD_PAD;
	if (share->note[0] != '\0' && width > 0)
		(void)kl_text_draw_fit(style->text, style->canvas, row->x + 3 * FORM_FIELD_PAD + name, baseline, share->note, FORM_TEXT_NOTE, 0, width, quiet);
}

/* A disclosure: a chevron that opens what follows, with its label, which opens it too; returns 1 when pressed. */
static int
form_toggle(
	struct rf_form *form,
	struct form_layout *layout,
	uint32_t id,
	uint32_t label_id,
	const char *label,
	int open)
{
	struct kl_rect row;
	struct kl_rect button;
	enum kl_icon icon;
	size_t length;
	unsigned hit;
	int pressed;
	int chevron;
	int baseline;
	int width;

	/* The row of the chevron and the label. */
	length = strlen(label);
	width = kl_text_width(layout->style->text, label, length, FORM_TEXT_BODY, 0);
	row.x = layout->x;
	row.y = layout->y;
	row.width = FORM_TOGGLE_ICON + 2 * FORM_GAP_SMALL + width;
	if (row.width > layout->width)
		row.width = layout->width;
	row.height = FORM_TOGGLE_HEIGHT;
	layout->y += FORM_TOGGLE_HEIGHT + FORM_GAP;

	/* Only measured: nothing is drawn or taken. */
	if (!layout->drawing)
		return 0;

	/* The label's click first, so that the chevron's button lies on top of it. */
	pressed = 0;
	hit = kl_ui_hit(layout->ui, label_id, 0U, &row);
	if ((hit & KL_HIT_CLICKED) != 0U)
		pressed = 1;

	/* The chevron, pointing down while open; the keyboard reaches it. */
	icon = KL_ICON_DISCLOSURE;
	if (open)
		icon = KL_ICON_DOWN;
	button.x = row.x;
	button.y = row.y + (row.height - FORM_TOGGLE_ICON) / 2;
	button.width = FORM_TOGGLE_ICON;
	button.height = FORM_TOGGLE_ICON;
	chevron = kl_icon_button(layout->ui, layout->style, id, 0U, &button, icon, FORM_TOGGLE_PICTURE, KL_BUTTON_QUIET);
	if (chevron)
		pressed = 1;

	/* The label beside it. */
	baseline = kl_text_center(FORM_TEXT_BODY, row.y, row.height);
	(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, row.x + FORM_TOGGLE_ICON + FORM_GAP_SMALL, baseline, label, FORM_TEXT_BODY, 0, layout->width - FORM_TOGGLE_ICON - FORM_GAP_SMALL, layout->style->theme->text);
	form_reveal(form, layout, id, &button);

	/* Succeeded: whether it was pressed. */
	return pressed;
}

/* A switch at the right of its label, which goes on over more lines when it is long. */
static void
form_switch_row(
	struct rf_form *form,
	struct form_layout *layout,
	uint32_t id,
	const char *label,
	int *on)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	unsigned flags;
	int label_width;
	int text_height;
	int height;
	int changed;

	theme = layout->style->theme;

	/* The row is as tall as its taller part. */
	label_width = layout->width - theme->switch_width - FORM_LABEL_GAP;
	text_height = rf_text_wrapped(layout->style, 0, 0, label_width, label, FORM_TEXT_BODY, 0, theme->text, 0);
	height = theme->control_height;
	if (text_height > height)
		height = text_height;

	/* The label, then the switch at the right edge. */
	rect.x = layout->x + layout->width - theme->switch_width;
	rect.y = layout->y + (height - theme->switch_height) / 2;
	rect.width = theme->switch_width;
	rect.height = theme->switch_height;
	if (layout->drawing) {
		(void)rf_text_wrapped(layout->style, layout->x, layout->y + (height - text_height) / 2, label_width, label, FORM_TEXT_BODY, 0, theme->text, 1);

		/* The switch itself, off while the form is busy. */
		flags = 0U;
		if (form->busy)
			flags = KL_BUTTON_DISABLED;
		changed = kl_switch(layout->ui, layout->style, id, rect.x, rect.y, on, flags);
		form_reveal(form, layout, id, &rect);
		if (changed)
			form->again = 1;
	}
	layout->y += height + FORM_GAP_SMALL;
}

/*
 * What stands above the buttons: that the server is being reached, or what
 * went wrong with the server's own words behind Details.
 */
static void
form_status(
	struct rf_form *form,
	struct form_layout *layout)
{
	const struct kl_theme *theme;
	int top;
	int pressed;

	theme = layout->style->theme;
	layout->y += FORM_GAP_SECTION - FORM_GAP;
	top = layout->y;

	/* A test's question, brought into sight when new; else under way. */
	if (layout->draw->card != NULL) {
		if (layout->drawing && !form->carded) {
			form->carded = 1;
			form->reveal_status = 1;
		}
		layout->y = rf_ask_draw(layout->draw->card, layout->draw, layout->x, layout->y, layout->width, layout->drawing, layout->wish);
		layout->y += FORM_GAP;
	} else {
		form->carded = 0;
		if (form->busy) {
			layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, kl_tr("Connecting..."), FORM_TEXT_BODY, 0, theme->text_secondary, layout->drawing);
			layout->y += FORM_GAP;
		}
	}

	/* What went wrong. */
	if (!form->busy && form->message[0] != '\0') {
		layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, form->message, FORM_TEXT_BODY, 0, theme->danger, layout->drawing);
		layout->y += FORM_GAP_SMALL;
	}

	/* What a guest's connection does not do. */
	if (!form->busy && form->guest_offered) {
		layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, kl_tr("What is sent and received as a guest is not protected."), FORM_TEXT_BODY, 0, theme->text_secondary, layout->drawing);
		layout->y += FORM_GAP_SMALL;
	}

	/* The server's words, folded. */
	if (!form->busy && form->detail[0] != '\0') {
		pressed = form_toggle(form, layout, FORM_ID_DETAILS, FORM_ID_DETAILS_LABEL, kl_tr("Details"), form->detail_open);
		if (pressed) {
			if (form->detail_open) {
				form->detail_open = 0;
			} else {
				form->detail_open = 1;
			}
			form->again = 1;
		}

		/* Open: the words, broken into lines. */
		if (form->detail_open) {
			layout->y -= FORM_GAP - FORM_GAP_SMALL;
			layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, form->detail, FORM_TEXT_NOTE, 0, theme->text_secondary, layout->drawing);
			layout->y += FORM_GAP;
		}
	}

	/* A new line of trouble is brought into sight with the buttons under it. */
	if (layout->drawing && form->reveal_status) {
		form->reveal_status = 0;
		form_reveal_rows(form, layout, top, layout->y + theme->control_height);
	}
}

/*
 * Cancel, Save and Connect at the right, one above another when the panel is
 * narrow or they do not fit.
 */
static void
form_buttons(
	struct rf_form *form,
	struct form_layout *layout)
{
	const char *labels[3];
	uint32_t ids[3];
	unsigned bits[3];
	unsigned flags[3];
	struct kl_rect rects[3];
	int widths[3];
	int height;
	int total;
	int stacked;
	int right;
	int index;
	int pressed;

	height = layout->style->theme->control_height;

	/* Cancel, which stops a try under way. */
	labels[0] = kl_tr("Cancel");
	ids[0] = FORM_ID_CANCEL;
	bits[0] = FORM_PRESSED_CANCEL;
	flags[0] = 0U;

	/* Save. */
	labels[1] = kl_tr("Save");
	ids[1] = FORM_ID_SAVE;
	bits[1] = FORM_PRESSED_SAVE;
	flags[1] = 0U;
	if (form->busy)
		flags[1] = KL_BUTTON_DISABLED;

	/* Connect, the main one, which may offer to go on as a guest. */
	labels[2] = kl_tr("Connect");
	if (form->guest_offered)
		labels[2] = kl_tr("Connect as Guest");
	ids[2] = FORM_ID_CONNECT;
	bits[2] = FORM_PRESSED_CONNECT;
	flags[2] = KL_BUTTON_PRIMARY;
	if (form->busy)
		flags[2] |= KL_BUTTON_DISABLED;

	/* Each one's width, and whether they stand in a row. */
	total = 2 * FORM_GAP_BUTTONS;
	for (index = 0; index < 3; index++) {
		widths[index] = kl_button_width(layout->style, labels[index]);
		if (widths[index] < FORM_BUTTON_MIN)
			widths[index] = FORM_BUTTON_MIN;
		total += widths[index];
	}
	stacked = layout->stacked;
	if (total > layout->width)
		stacked = 1;

	/* Their places: at the right of a row, or each across the panel. */
	right = layout->x + layout->width;
	for (index = 2; index >= 0; index--) {
		rects[index].y = layout->y;
		rects[index].height = height;
		rects[index].width = widths[index];
		right -= widths[index];
		rects[index].x = right;
		right -= FORM_GAP_BUTTONS;
		if (stacked) {
			rects[index].x = layout->x;
			rects[index].width = layout->width;
			rects[index].y = layout->y + index * (height + FORM_GAP_BUTTONS);
		}
	}

	/* The room they take. */
	layout->y += height;
	if (stacked)
		layout->y += 2 * (height + FORM_GAP_BUTTONS);
	if (!layout->drawing)
		return;

	/* Draws them in the order Tab goes. */
	for (index = 0; index < 3; index++) {
		pressed = kl_button(layout->ui, layout->style, ids[index], &rects[index], labels[index], flags[index]);
		form_reveal(form, layout, ids[index], &rects[index]);
		if (pressed)
			layout->pressed |= bits[index];
	}
}

/* Scrolls the panel to a widget that has just taken the keyboard. */
static void
form_reveal(
	struct rf_form *form,
	struct form_layout *layout,
	uint32_t id,
	const struct kl_rect *rect)
{
	int focused;

	/* Forgets a widget the keyboard left, so that it is brought back when it returns. */
	focused = kl_ui_has_focus(layout->ui, id, 0U);
	if (!focused) {
		if (form->focused == id)
			form->focused = 0U;
		return;
	}

	/* Only the widget that newly has the keyboard. */
	if (form->focused == id)
		return;
	form->focused = id;
	form_reveal_rows(form, layout, rect->y, rect->y + rect->height);
}

/* Scrolls the panel so that the rows from top to bottom, with the margin around them, show. */
static void
form_reveal_rows(
	struct rf_form *form,
	struct form_layout *layout,
	int top,
	int bottom)
{
	struct kl_rect content;

	/* Their places in the content, whose top is above the panel by the scroll. */
	content.x = 0;
	content.y = top - layout->place.y + (int)form->scroll.y - FORM_PAD;
	content.width = 1;
	content.height = bottom - top + 2 * FORM_PAD;
	kl_scroll_reveal(&form->scroll, &content, layout->now_us);
	form->again = 1;
}

/* Gives the width of the label column: the widest label of the form and the space after it, within its bounds. */
static int
form_label_width(
	const struct rf_form *form,
	const struct kl_style *style,
	int width)
{
	const char *labels[8];
	size_t length;
	size_t index;
	int widest;
	int one;
	int most;

	/* The labels this protocol shows. */
	labels[0] = kl_tr("Type");
	labels[1] = kl_tr("Server");
	labels[2] = kl_tr("User Name");
	labels[3] = kl_tr("Password");
	labels[4] = kl_tr("Name");
	labels[5] = kl_tr("Folder");
	labels[6] = kl_tr("Port");
	labels[7] = kl_tr("Key File");
	if ((form_kinds[form->kind].fields & RF_FIELD_PLACE) != 0U) {
		labels[5] = kl_tr("Shared Folder");
		labels[7] = kl_tr("Domain");
	}

	/* The widest of them. */
	widest = FORM_LABEL_MIN - FORM_LABEL_GAP;
	for (index = 0U; index < sizeof(labels) / sizeof(labels[0]); index++) {
		length = strlen(labels[index]);
		one = kl_text_width(style->text, labels[index], length, FORM_TEXT_BODY, 0);
		if (one > widest)
			widest = one;
	}
	widest += FORM_LABEL_GAP;

	/* Not so wide that the fields get too narrow. */
	most = FORM_LABEL_MAX;
	if (most > width * 2 / 5)
		most = width * 2 / 5;
	if (widest > most)
		widest = most;

	/* Succeeded: the column's width. */
	return widest;
}

/* Asks whether to give up the changes; returns 1 when they are given up, 2 when they are kept, 0 while asking. */
static int
form_question(
	struct rf_form *form,
	struct rf_draw *draw,
	const struct kl_rect *window)
{
	const char *labels[2];
	int pressed;

	/* Discard first, Cancel last (Enter and Esc). */
	labels[0] = kl_tr("Discard");
	labels[1] = kl_tr("Cancel");
	pressed = kl_dialog(draw->ui, draw->style, FORM_ID_DIALOG, window, kl_tr("Discard the changes?"), "", labels, 2);

	/* Given up: the password goes at once. */
	if (pressed == 0) {
		form->asking = 0;
		rf_form_wipe(form);
		draw->again = 1;
		return 1;
	}

	/* Kept: the form stays as it was. */
	if (pressed == 1) {
		form->asking = 0;
		draw->again = 1;
		return 2;
	}

	/* Succeeded: still asked. */
	return 0;
}

/* Makes the choice of Save or Connect from the fields, or says what cannot be used. */
static void
form_choose(
	struct rf_form *form,
	enum rf_view_action action,
	struct rf_view_wish *wish)
{
	struct rf_registration entry;
	int need_share;
	int signed_in;
	int error;

	/* What was said before goes; an address still in the server's field is taken apart. */
	form->bad = 0U;
	form->message[0] = '\0';
	form_split(form);
	if ((form->bad & (1U << FORM_HOST)) != 0U)
		return;

	/* The shared folder is needed to save, and to connect once the folders were listed. */
	need_share = 0;
	if (action == RF_VIEW_FORM_SAVE)
		need_share = 1;
	signed_in = rf_form_signed_in(form);
	if (signed_in)
		need_share = 1;

	/* What the window can check by itself. */
	error = form_entry(form, &entry, need_share);
	if (error != 0)
		return;

	/* Connect as Guest goes on as a guest. */
	if (action == RF_VIEW_FORM_CONNECT && form->guest_offered)
		entry.guest = 1;

	/* The choice. */
	form->detail[0] = '\0';
	wish->action = action;
	wish->entry = entry;
	memcpy(wish->id, entry.id, sizeof(wish->id));
	form->again = 1;
}

/*
 * Takes apart an address typed or pasted in the server's field: its parts go
 * to their fields and its scheme chooses the protocol.  A text that reads as
 * no address stays when it is a bare IPv6 address.
 */
static void
form_split(
	struct rf_form *form)
{
	struct rf_place place;
	char text[KL_FIELD_MAX];
	char url[KL_FIELD_MAX + 16U];
	const char *scheme;
	const char *found;
	const char *mark;
	const char *at;
	size_t colons;
	int error;
	int same;

	/* A kept server's host that was not touched is kept as it is. */
	same = strcmp(form->fields[FORM_HOST].text, form->loaded[FORM_HOST]);
	if (form->editing && same == 0)
		return;

	/* An empty field has nothing to take apart. */
	form_trimmed(form->fields[FORM_HOST].text, text, sizeof(text));
	if (text[0] == '\0')
		return;

	/* A text without a scheme is read with the chosen one. */
	found = strstr(text, "://");
	if (found != NULL) {
		(void)snprintf(url, sizeof(url), "%s", text);
	} else {
		scheme = form_kinds[form->kind].scheme;
		(void)snprintf(url, sizeof(url), "%s://%s", scheme, text);
	}

	/* An address that reads gives each field its part. */
	error = rf_place_read(url, &place);
	if (error == 0) {
		form_split_take(form, &place);
		return;
	}

	/* A bare IPv6 address has two colons or more and none of the URL's marks. */
	colons = 0U;
	for (at = text; *at != '\0'; at++) {
		/* Counts the colons. */
		if (*at == ':')
			colons++;
	}
	mark = strpbrk(text, "[/@");
	if (found == NULL && colons >= 2U && mark == NULL)
		return;

	/* Anything else is no server's name. */
	form_refuse(form, FORM_HOST, kl_tr("This server's name cannot be used."));
}

/* Puts the parts of an address that was read into their fields. */
static void
form_split_take(
	struct rf_form *form,
	const struct rf_place *place)
{
	char port[16];
	size_t kind;
	int same;

	/* A kept server keeps its protocol. */
	kind = form_kind_of(place->scheme);
	if (form->editing && kind != form->loaded_kind) {
		form_refuse(form, FORM_HOST, kl_tr("This server's name cannot be used."));
		return;
	}

	/* The protocol of the address. */
	if (kind != form->kind) {
		form->kind = kind;
		form->again = 1;
	}

	/* The host alone stays in the server's field. */
	same = strcmp(form->fields[FORM_HOST].text, place->host);
	if (same != 0) {
		kl_field_set(&form->fields[FORM_HOST], place->host);
		form_edited(form, FORM_HOST);
	}

	/* The user and the domain the address has. */
	if (place->user[0] != '\0')
		kl_field_set(&form->fields[FORM_USER], place->user);
	if (place->domain[0] != '\0') {
		kl_field_set(&form->fields[FORM_DOMAIN], place->domain);
		form->more_open = 1;
	}

	/* The port. */
	if (place->port != 0U) {
		(void)snprintf(port, sizeof(port), "%u", place->port);
		kl_field_set(&form->fields[FORM_PORT], port);
		form->more_open = 1;
	}

	/* The shared folder and the folder; SMB's folder is among the options. */
	if (place->place[0] != '\0')
		kl_field_set(&form->fields[FORM_SHARE], place->place);
	if (place->folder[0] != '\0') {
		kl_field_set(&form->fields[FORM_FOLDER], place->folder);
		if ((form_kinds[form->kind].fields & RF_FIELD_PLACE) != 0U)
			form->more_open = 1;
	}
}

/*
 * Makes the registration the fields describe.  Returns 0, or EINVAL after
 * saying what cannot be used; a shared folder is asked for when need_share.
 */
static int
form_entry(
	struct rf_form *form,
	struct rf_registration *entry,
	int need_share)
{
	const char *value;
	char host[KL_FIELD_MAX];
	char user[KL_FIELD_MAX];
	char domain[KL_FIELD_MAX];
	char port_text[KL_FIELD_MAX];
	char original_port[16];
	unsigned fields;
	unsigned port;
	size_t length;
	int same_host;
	int same_user;
	int error;

	fields = form_kinds[form->kind].fields;

	/* A kept server starts from what it was; a new one from the switches. */
	memset(entry, 0, sizeof(*entry));
	if (form->editing) {
		*entry = form->original;
	} else {
		entry->automatic = form->automatic;
		entry->remember = form->remember;
	}
	(void)snprintf(entry->place.scheme, sizeof(entry->place.scheme), "%s", form_kinds[form->kind].scheme);

	/* The host, without the blanks around it. */
	value = form_value(form, FORM_HOST, form->original.place.host);
	form_trimmed(value, host, sizeof(host));
	if (host[0] == '\0') {
		form_refuse(form, FORM_HOST, kl_tr("Enter a server."));
		return EINVAL;
	}

	/* A host longer than a registration keeps cannot be used. */
	length = strlen(host);
	if (length >= sizeof(entry->place.host)) {
		form_refuse(form, FORM_HOST, kl_tr("This server's name cannot be used."));
		return EINVAL;
	}

	/* The user, who may be none. */
	value = form_value(form, FORM_USER, form->original.place.user);
	form_trimmed(value, user, sizeof(user));
	length = strlen(user);
	if (length >= sizeof(entry->place.user)) {
		form_refuse(form, FORM_USER, kl_tr("This user name cannot be used."));
		return EINVAL;
	}

	/* SMB's domain. */
	domain[0] = '\0';
	if ((fields & RF_FIELD_DOMAIN) != 0U) {
		value = form_value(form, FORM_DOMAIN, form->original.place.domain);
		form_trimmed(value, domain, sizeof(domain));
	}
	length = strlen(domain);
	if (length >= sizeof(entry->place.domain)) {
		form_refuse(form, FORM_DOMAIN, kl_tr("This user name cannot be used."));
		return EINVAL;
	}

	/* The shared folder of SMB. */
	entry->place.place[0] = '\0';
	if ((fields & RF_FIELD_PLACE) != 0U) {
		value = form_value(form, FORM_SHARE, form->original.place.place);
		if (value[0] == '\0' && need_share) {
			form_refuse(form, FORM_SHARE, kl_tr("Enter the shared folder."));
			return EINVAL;
		}

		/* One too long is no folder. */
		length = strlen(value);
		if (length >= sizeof(entry->place.place)) {
			form_refuse(form, FORM_SHARE, kl_tr("This folder cannot be used."));
			return EINVAL;
		}
		(void)snprintf(entry->place.place, sizeof(entry->place.place), "%s", value);
	}

	/* The port, the usual one when empty. */
	original_port[0] = '\0';
	if (form->original.place.port != 0U)
		(void)snprintf(original_port, sizeof(original_port), "%u", form->original.place.port);
	value = form_value(form, FORM_PORT, original_port);
	form_trimmed(value, port_text, sizeof(port_text));
	error = form_port_of(port_text, &port);
	if (error != 0) {
		form_refuse(form, FORM_PORT, kl_tr("Enter a port from 1 to 65535."));
		return EINVAL;
	}
	entry->place.port = port;

	/* SSH's key file, from the root. */
	entry->key_file[0] = '\0';
	if ((fields & RF_FIELD_KEY_FILE) != 0U) {
		value = form_value(form, FORM_KEY_FILE, form->original.key_file);
		if (value[0] != '\0' && value[0] != '/') {
			form_refuse(form, FORM_KEY_FILE, kl_tr("Enter the key file's full path."));
			return EINVAL;
		}
		(void)snprintf(entry->key_file, sizeof(entry->key_file), "%s", value);
	}

	/* The name; an empty one takes the usual one. */
	value = form_value(form, FORM_NAME, form->original.name);
	length = strlen(value);
	if (length >= sizeof(entry->name)) {
		form_refuse(form, FORM_NAME, kl_tr("This name cannot be used."));
		return EINVAL;
	}
	(void)snprintf(entry->name, sizeof(entry->name), "%s", value);

	/* A guest stays one only while the server and the user are the same. */
	entry->guest = 0;
	same_host = strcmp(host, form->original.place.host);
	same_user = strcmp(user, form->original.place.user);
	if (form->editing && same_host == 0 && same_user == 0)
		entry->guest = form->original.guest;

	/* The texts go in, and the folder to start in; each was measured above. */
	memcpy(entry->place.host, host, strlen(host) + 1U);
	memcpy(entry->place.user, user, strlen(user) + 1U);
	memcpy(entry->place.domain, domain, strlen(domain) + 1U);
	value = form_value(form, FORM_FOLDER, form->original.place.folder);
	(void)snprintf(entry->place.folder, sizeof(entry->place.folder), "%s", value);

	/* Succeeded: the registration can be saved or tried. */
	return 0;
}

/* Makes the registration a sentence of a failure is about, with the name it would get. */
static void
form_words_entry(
	const struct rf_form *form,
	struct rf_registration *entry)
{
	/* The fields as they are. */
	memset(entry, 0, sizeof(*entry));
	(void)snprintf(entry->place.scheme, sizeof(entry->place.scheme), "%s", form_kinds[form->kind].scheme);
	form_trimmed(form->fields[FORM_HOST].text, entry->place.host, sizeof(entry->place.host));
	form_trimmed(form->fields[FORM_USER].text, entry->place.user, sizeof(entry->place.user));
	form_trimmed(form->fields[FORM_SHARE].text, entry->place.place, sizeof(entry->place.place));
	form_trimmed(form->fields[FORM_NAME].text, entry->name, sizeof(entry->name));
	(void)form_port_of(form->fields[FORM_PORT].text, &entry->place.port);

	/* The usual name fills an empty one; what else the check says does not matter here. */
	(void)rf_registration_check(entry, NULL);
}

/* Gives a field's text, or the registration's own when the field was not touched (it may be longer than the field). */
static const char *
form_value(
	const struct rf_form *form,
	enum form_field field,
	const char *original)
{
	int same;

	/* An untouched field of a kept server stands for the whole value. */
	same = strcmp(form->fields[field].text, form->loaded[field]);
	if (form->editing && same == 0)
		return original;

	/* Succeeded: what is typed. */
	return form->fields[field].text;
}

/* Copies a text without the blanks around it, cut when it does not fit. */
static void
form_trimmed(
	const char *text,
	char *out,
	size_t size)
{
	size_t length;

	/* The blanks before. */
	while (*text == ' ' || *text == '\t')
		text++;

	/* The blanks after. */
	length = strlen(text);
	while (length > 0U && (text[length - 1U] == ' ' || text[length - 1U] == '\t'))
		length--;
	if (length >= size)
		length = size - 1U;
	memcpy(out, text, length);
	out[length] = '\0';
}

/* Reads a port: empty is 0 (the usual one), else 1 to 65535; EINVAL leaves 0. */
static int
form_port_of(
	const char *text,
	unsigned *port)
{
	unsigned number;
	size_t index;

	/* Empty is the protocol's own. */
	*port = 0U;
	if (text[0] == '\0')
		return 0;

	/* Only digits, stopping as soon as the number is too large. */
	number = 0U;
	for (index = 0U; text[index] != '\0'; index++) {
		/* Anything else is no port. */
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;
		number = number * 10U + (unsigned)(text[index] - '0');
		if (number > 65535U)
			return EINVAL;
	}

	/* Port 0 is no port. */
	if (number == 0U)
		return EINVAL;
	*port = number;

	/* Succeeded: the port read. */
	return 0;
}

/* Says what cannot be used, at its field, which gets the keyboard and is shown when it is folded away. */
static void
form_refuse(
	struct rf_form *form,
	enum form_field field,
	const char *message)
{
	/* The red edge and the line. */
	form->bad = 1U << field;
	(void)snprintf(form->message, sizeof(form->message), "%s", message);
	form->focus_wanted = FORM_ID_FIELD + (uint32_t)field;
	form->reveal_status = 1;
	form->again = 1;

	/* A field among the options opens them. */
	if (field == FORM_PORT || field == FORM_DOMAIN || field == FORM_KEY_FILE)
		form->more_open = 1;
	if (field == FORM_FOLDER && (form_kinds[form->kind].fields & RF_FIELD_PLACE) != 0U)
		form->more_open = 1;
}

/* Gives the name a server without one gets, for the name's faint letters; "" while there is no server. */
static void
form_name_hint(
	const struct rf_form *form,
	char *hint,
	size_t size)
{
	struct rf_registration entry;
	const char *at;

	/* An address not yet taken apart names nothing. */
	hint[0] = '\0';
	at = strpbrk(form->fields[FORM_HOST].text, "/@");
	if (at != NULL)
		return;

	/* The registration's own rule for the usual name. */
	form_words_entry(form, &entry);
	entry.name[0] = '\0';
	if ((form_kinds[form->kind].fields & RF_FIELD_PLACE) == 0U)
		entry.place.place[0] = '\0';
	(void)rf_registration_check(&entry, NULL);
	(void)snprintf(hint, size, "%s", entry.name);
}

/* Writes what says which server a test's folders belong to: the protocol, the host, the user, the domain and the port. */
static void
form_key(
	const struct rf_form *form,
	char *key,
	size_t size)
{
	/* A newline, which no field holds, keeps the parts apart. */
	(void)snprintf(key, size, "%s\n%s\n%s\n%s\n%s",
		       form_kinds[form->kind].scheme,
		       form->fields[FORM_HOST].text,
		       form->fields[FORM_USER].text,
		       form->fields[FORM_DOMAIN].text,
		       form->fields[FORM_PORT].text);
}

/* Drops the listed folders when the server or who signs in changed. */
static void
form_follow_shares(
	struct rf_form *form)
{
	int signed_in;

	/* Nothing listed. */
	if (!form->listed)
		return;

	/* Still for the same. */
	signed_in = rf_form_signed_in(form);
	if (signed_in)
		return;
	form->listed = 0;
	form->share_count = 0U;
	form->shares_more = 0;
	form->share_rows.selected = -1;
	form->again = 1;
}

/* Tells whether something but the password and the folding was changed. */
static int
form_modified(
	const struct rf_form *form)
{
	size_t index;
	int same;

	/* The protocol. */
	if (form->kind != form->loaded_kind)
		return 1;

	/* Every field but the password. */
	for (index = 0U; index < FORM_FIELDS; index++) {
		if (index == FORM_PASSWORD)
			continue;
		same = strcmp(form->fields[index].text, form->loaded[index]);
		if (same != 0)
			return 1;
	}

	/* The two switches. */
	if (form->automatic != form->loaded_automatic)
		return 1;
	if (form->remember != form->loaded_remember)
		return 1;

	/* Succeeded: nothing was changed. */
	return 0;
}

/* Tells whether one of the options that are folded away holds something. */
static int
form_more_filled(
	const struct rf_form *form)
{
	/* The port. */
	if (form->fields[FORM_PORT].text[0] != '\0')
		return 1;

	/* SMB's domain and folder, or SSH's key file. */
	if ((form_kinds[form->kind].fields & RF_FIELD_PLACE) != 0U) {
		if (form->fields[FORM_DOMAIN].text[0] != '\0')
			return 1;
		if (form->fields[FORM_FOLDER].text[0] != '\0')
			return 1;
	} else if (form->fields[FORM_KEY_FILE].text[0] != '\0') {
		return 1;
	}

	/* Succeeded: they are empty. */
	return 0;
}

/* Takes back what was said about the fields after one changed. */
static void
form_edited(
	struct rf_form *form,
	enum form_field field)
{
	/* The red edge, the line, the server's words and the guest's offer. */
	form->bad &= ~(1U << field);
	form->message[0] = '\0';
	form->detail[0] = '\0';
	form->guest_offered = 0;
	form->again = 1;
}

/* Gives the server's words without the head the window's sentence says already. */
static const char *
form_detail_text(
	const char *detail)
{
	size_t index;
	size_t length;
	int same;

	/* The first head that matches. */
	for (index = 0U; index < sizeof(form_detail_heads) / sizeof(form_detail_heads[0]); index++) {
		length = strlen(form_detail_heads[index]);
		same = strncmp(detail, form_detail_heads[index], length);
		if (same == 0)
			return detail + length;
	}

	/* Succeeded: it has none. */
	return detail;
}

/* Takes the word of a test that did not connect. */
static void
form_answered(
	struct rf_form *form,
	const struct rf_client_result *result)
{
	struct rf_registration entry;
	const char *pattern;
	const char *detail;
	unsigned fields;
	int canceled;
	int guest;
	int hidden;
	int same;

	/* The user gave it up: nothing to say. */
	canceled = strcmp(result->word, "canceled");
	if (canceled == 0)
		return;

	/* The sentence of the word, about the server as it was tried, and the server's words. */
	form_words_entry(form, &entry);
	pattern = kl_tr(rf_word_text(result->word, entry.place.scheme));
	rf_word_fill(pattern, result->word, &entry, form->message, sizeof(form->message));
	detail = form_detail_text(result->detail);
	(void)snprintf(form->detail, sizeof(form->detail), "%s", detail);

	/* A server that only lets guests in offers to go on as one. */
	guest = strcmp(result->word, "guest");
	if (guest == 0)
		form->guest_offered = 1;

	/* A shared folder that could not be found by listing is typed. */
	fields = form_kinds[form->kind].fields;
	if ((fields & RF_FIELD_PLACE) == 0U || form->fields[FORM_SHARE].text[0] != '\0')
		return;
	hidden = 0;
	same = strcmp(result->word, "access");
	if (same == 0)
		hidden = 1;
	same = strcmp(result->word, "share");
	if (same == 0)
		hidden = 1;
	same = strcmp(result->word, "folder");
	if (same == 0)
		hidden = 1;
	same = strcmp(result->word, "no-files");
	if (same == 0)
		hidden = 1;
	if (hidden) {
		(void)snprintf(form->message, sizeof(form->message), "%s", kl_tr("This server does not show its shared folders. Type the name."));
		form->focus_wanted = FORM_ID_FIELD + FORM_SHARE;
	}
}

/* Marks the field the daemon refused, with the sentence of that field. */
static void
form_refused_field(
	struct rf_form *form,
	const struct rf_client_result *result)
{
	const char *reason;
	int same;

	/* The host. */
	same = strcmp(result->word, "host");
	if (same == 0) {
		form_refuse(form, FORM_HOST, kl_tr("This server's name cannot be used."));
		return;
	}

	/* The user and the domain. */
	same = strcmp(result->word, "user");
	if (same == 0) {
		form_refuse(form, FORM_USER, kl_tr("This user name cannot be used."));
		return;
	}
	same = strcmp(result->word, "domain");
	if (same == 0) {
		form_refuse(form, FORM_DOMAIN, kl_tr("This user name cannot be used."));
		return;
	}

	/* The shared folder and the folder. */
	same = strcmp(result->word, "place");
	if (same == 0) {
		form_refuse(form, FORM_SHARE, kl_tr("This folder cannot be used."));
		return;
	}
	same = strcmp(result->word, "folder");
	if (same == 0) {
		form_refuse(form, FORM_FOLDER, kl_tr("This folder cannot be used."));
		return;
	}

	/* The key file, the port and the name. */
	same = strcmp(result->word, "key_file");
	if (same == 0) {
		form_refuse(form, FORM_KEY_FILE, kl_tr("Enter the key file's full path."));
		return;
	}
	same = strcmp(result->word, "port");
	if (same == 0) {
		form_refuse(form, FORM_PORT, kl_tr("Enter a port from 1 to 65535."));
		return;
	}
	same = strcmp(result->word, "name");
	if (same == 0) {
		form_refuse(form, FORM_NAME, kl_tr("This name cannot be used."));
		return;
	}

	/* A word with no field of the form. */
	reason = strerror(result->error);
	(void)kl_tr_format(form->message, sizeof(form->message), kl_tr("It could not be done: {1}"), reason, (const char *)NULL);
}
