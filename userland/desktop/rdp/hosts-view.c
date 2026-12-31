/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the saved connections: a panel with the list and "New
 * Connection" at its foot, and a card with the fields of the connection shown
 * and the buttons.  In a narrow window each label stands above its field, and
 * the card scrolls when they do not all fit.
 *
 * The card is laid out twice each frame: once to measure its height, then to
 * draw it at its scroll.  Leaving changed fields (another row, or the window's
 * close) and deleting a connection are asked about first, in a dialog over the
 * window.  Nothing here reads or writes a file: the window does, and hands
 * the list it wrote back to the view.  The password is only ever in its field
 * and in the entry the caller erases.
 */

#include "hosts-view.h"
#include "view-text.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The places of the two panels, and the list's panel's width in a wide and a narrow window. */
#define HOSTS_MARGIN		12
#define HOSTS_GAP		12
#define HOSTS_SIDE_WIDTH	270
#define HOSTS_SIDE_NARROW	180
#define HOSTS_NARROW_WINDOW	640

/* The corner of the glass under a panel, the same as kl_panel draws. */
#define HOSTS_PANEL_RADIUS	16

/* The list's panel: its title, its rows (two lines each) and the new connection's place at its foot. */
#define HOSTS_SIDE_PAD		10
#define HOSTS_TITLE_TOP		14
#define HOSTS_TITLE_HEIGHT	22
#define HOSTS_LIST_TOP		41
#define HOSTS_ROW_HEIGHT	62
#define HOSTS_ROW_PAD		12
#define HOSTS_ROW_BAR		8
#define HOSTS_NEW_HEIGHT	30
#define HOSTS_NEW_FOOT		45

/* The card: below this width the labels go above the fields. */
#define HOSTS_CARD_STACKED	420
#define HOSTS_PAD_WIDE		35
#define HOSTS_PAD_NARROW	12
#define HOSTS_PAD_TOP		28
#define HOSTS_PAD_BOTTOM	26

/* The card's parts: label column, fields, the port beside the address, and buttons. */
#define HOSTS_LABEL_WIDTH	120
#define HOSTS_FIELD_HEIGHT	34
#define HOSTS_FIELD_GAP		11
#define HOSTS_PASSWORD_GAP	15
#define HOSTS_TITLE_GAP		4
#define HOSTS_STACKED_GAP	2
#define HOSTS_MESSAGE_GAP	8
#define HOSTS_LINE_AFTER	18
#define HOSTS_SUBTITLE_GAP	22
#define HOSTS_PORT_WIDTH	90
#define HOSTS_PORT_LABEL	64
#define HOSTS_PORT_GAP		8
#define HOSTS_BUTTON_MIN	66
#define HOSTS_BUTTON_GAP	10
#define HOSTS_BUTTON_INSET	8

/* The text sizes. */
#define HOSTS_TEXT_TITLE	20U
#define HOSTS_TEXT_LABEL	14U
#define HOSTS_TEXT_NOTE		12U
#define HOSTS_TEXT_NAME		14U
#define HOSTS_TEXT_BUTTON	14U

/* The most bytes of the address field, which may hold a whole user@host:port while it is typed. */
#define HOSTS_ADDRESS_LIMIT	400U

/* The port of a connection that names none. */
#define HOSTS_PORT		3389U

/* The widgets' ids. */
#define HOSTS_ID_LIST		1U
#define HOSTS_ID_NEW		2U
#define HOSTS_ID_NAME		3U
#define HOSTS_ID_ADDRESS	4U
#define HOSTS_ID_PORT		5U
#define HOSTS_ID_USER		6U
#define HOSTS_ID_DOMAIN		7U
#define HOSTS_ID_PASSWORD	8U
#define HOSTS_ID_DELETE		9U
#define HOSTS_ID_SAVE		10U
#define HOSTS_ID_CONNECT	11U
#define HOSTS_ID_DIALOG		12U
#define HOSTS_ID_CARD		13U

/* What the list's panel was asked to show when nothing was. */
#define HOSTS_WANTED_NONE	(-3L)

/* The room of one text of the window. */
#define HOSTS_TEXT		768U

/* Where the card's layout is: its content's left edge and width, the next part's top, and whether it draws or only measures. */
struct hosts_layout {
	const struct kl_style *style;
	struct kl_ui *ui;
	struct kl_rect card;
	uint64_t now_us;
	int x;
	int width;
	int y;
	int stacked;
	int drawing;
};

static void view_take_list(struct hosts_view *view, const struct rdp_host_list *list);
static void view_rects(int width, int height, struct kl_rect *side, struct kl_rect *card);
static void view_side(struct hosts_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, long *wanted, int *activated);
static void view_side_row(const struct kl_style *style, const struct rdp_host_entry *entry, const struct kl_rect *row, kl_color ink);
static enum hosts_action view_card(struct hosts_view *view, struct hosts_layout *layout);
static enum hosts_action view_card_fields(struct hosts_view *view, struct hosts_layout *layout);
static unsigned view_field_row(struct hosts_view *view, struct hosts_layout *layout, const char *label, uint32_t id, struct kl_field *field, const char *placeholder, unsigned bit);
static unsigned view_address_row(struct hosts_view *view, struct hosts_layout *layout);
static unsigned view_field(struct hosts_view *view, struct hosts_layout *layout, uint32_t id, const struct kl_rect *rect, struct kl_field *field, const char *placeholder, unsigned bit);
static void view_label(struct hosts_layout *layout, const char *label, int x, int width, int height);
static enum hosts_action view_buttons(struct hosts_view *view, struct hosts_layout *layout);
static int view_button(struct hosts_view *view, struct hosts_layout *layout, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
static void view_reveal(struct hosts_view *view, struct hosts_layout *layout, uint32_t id, const struct kl_rect *rect);
static enum hosts_action view_question(struct hosts_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static void view_choose(struct hosts_view *view, long wanted);
static enum hosts_action view_go(struct hosts_view *view);
static void view_select(struct hosts_view *view, long index);
static void view_fill(struct hosts_view *view);
static void view_wipe_password(struct hosts_view *view);
static uint32_t view_field_focus(const struct hosts_view *view);
static void view_text_of(const struct kl_field *field, char *out, size_t size);
static void view_message(struct hosts_view *view, unsigned bit, const char *message);
static int view_split_address(struct hosts_view *view, struct rdp_host_entry *out);
static int view_port_of(const char *text, uint16_t *port);
static void view_copy_cut(char *out, size_t size, const char *text);

/*
 * Starts with the first saved connection shown, or a new one when there is
 * none, and the keyboard where the next thing is typed.
 */
int
hosts_view_init(
	struct hosts_view *view,
	const struct rdp_host_list *list)
{
	long first;
	int error;

	/* Refuses missing arguments. */
	if (view == NULL || list == NULL)
		return EINVAL;

	/* Starts empty, with a copy of the list. */
	memset(view, 0, sizeof(*view));
	view_take_list(view, list);

	/* Makes the list's state. */
	error = kl_list_init(&view->rows);
	if (error != 0)
		return error;

	/* Makes the card's scroll. */
	error = kl_scroll_init(&view->scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_list_release(&view->rows);
		return error;
	}

	/* Shows the first connection, or a new one. */
	first = -1;
	if (view->list.count > 0U)
		first = 0;

	/* Its fields and password come with it. */
	view_select(view, first);
	view->focus_wanted = view_field_focus(view);

	/* Succeeded: the view can be drawn. */
	return 0;
}

/*
 * Erases the password's field and frees what the view holds.
 */
void
hosts_view_release(
	struct hosts_view *view)
{
	/* Erases everything the password's field held. */
	OPENSSL_cleanse(&view->password, sizeof(view->password));

	/* Frees the list's and the card's scrolls. */
	kl_list_release(&view->rows);
	kl_scroll_release(&view->scroll);
}

/*
 * Draws one frame of the window and returns what the user chose in it.  While
 * a question is shown, what the panels under it report is not taken.
 */
enum hosts_action
hosts_view_draw(
	struct hosts_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct hosts_layout layout;
	struct kl_rect all;
	struct kl_rect side;
	enum hosts_action action;
	enum hosts_action chosen;
	long wanted;
	int activated;
	int asked;

	/* The keyboard goes where the last change asked. */
	view->redraw = 0;
	if (view->focus_wanted != 0U)
		kl_ui_set_focus(ui, view->focus_wanted, 0U);

	/* The request is served once. */
	view->focus_wanted = 0U;

	/* Whether a question stood over the window before this frame. */
	asked = view->asking;
	action = HOSTS_ACTION_NONE;
	kl_ui_begin(ui, now_us);

	/* The window's ground: clear on glass, else the theme's. */
	all.x = 0;
	all.y = 0;
	all.width = width;
	all.height = height;
	if (style->glass) {
		kl_canvas_clear(style->canvas);
	} else {
		kl_canvas_gradient(style->canvas, &all, style->theme->ground_top, style->theme->ground_bottom);
	}

	/* The list's panel on the left and the card with the fields beside it. */
	memset(&layout, 0, sizeof(layout));
	layout.style = style;
	layout.ui = ui;
	layout.now_us = now_us;
	view_rects(width, height, &side, &layout.card);

	/* The list, and the row or the new connection it asks for. */
	view_side(view, ui, style, &side, &wanted, &activated);
	if (asked == HOSTS_ASKING_NONE && wanted != HOSTS_WANTED_NONE)
		view_choose(view, wanted);

	/* A double click or Enter on the row shown connects. */
	if (asked == HOSTS_ASKING_NONE && view->asking == HOSTS_ASKING_NONE && activated)
		action = HOSTS_ACTION_CONNECT;

	/* The fields and buttons of the connection shown. */
	chosen = view_card(view, &layout);
	if (asked == HOSTS_ASKING_NONE && chosen != HOSTS_ACTION_NONE)
		action = chosen;

	/* The question, over everything. */
	if (view->asking != HOSTS_ASKING_NONE) {
		chosen = view_question(view, ui, style, width, height);
		if (chosen != HOSTS_ACTION_NONE)
			action = chosen;
	}

	/* The frame's end, and whether something still moves. */
	view->moving = kl_ui_end(ui, now_us);

	/* The window's close with nothing to ask. */
	if (view->closing) {
		view->closing = 0;
		action = HOSTS_ACTION_CLOSE;
	}

	/* Succeeded: what was chosen. */
	return action;
}

/*
 * Makes the connection the fields describe: the blanks around each text are
 * left out, and a user@host:port typed as the address goes into its fields.
 */
int
hosts_view_entry(
	struct hosts_view *view,
	struct rdp_host_entry *out)
{
	const struct rdp_host_entry *saved;
	const struct kl_field *fields[5];
	struct kl_field *port_field;
	char text[KL_FIELD_MAX];
	unsigned bit;
	size_t index;
	int valid;
	int error;

	/* Refuses missing arguments and starts from an empty entry. */
	if (view == NULL || out == NULL)
		return EINVAL;

	/* Nothing is carried over from the caller. */
	memset(out, 0, sizeof(*out));
	view->bad = 0U;
	view->message[0] = '\0';

	/* Keeps the desktop's size of the saved connection, which has no field here. */
	if (view->selected >= 0) {
		saved = &view->list.entries[view->selected];
		out->width = saved->width;
		out->height = saved->height;
	}

	/* Refuses a character that cannot be kept, in every field that has one. */
	fields[0] = &view->name;
	fields[1] = &view->address;
	fields[2] = &view->port;
	fields[3] = &view->user;
	fields[4] = &view->domain;
	for (index = 0U; index < 5U; index++) {
		/* Marks the field whose text has such a character. */
		valid = rdp_hosts_text_valid(fields[index]->text);
		bit = 1U << index;
		if (!valid)
			view_message(view, bit, kl_tr("This text has characters that cannot be used."));
	}

	/* Stops at such a character before the address is read. */
	if (view->bad != 0U)
		return EINVAL;

	/* The address, whose user, domain and port go to their fields. */
	error = view_split_address(view, out);
	if (error != 0)
		return error;

	/* The port, 3389 when the field is empty. */
	port_field = &view->port;
	view_text_of(port_field, text, sizeof(text));
	error = view_port_of(text, &out->port);
	if (error != 0) {
		view_message(view, HOSTS_BAD_PORT, kl_tr("The port must be from 1 to 65535."));
		return EINVAL;
	}

	/* The user and the domain. */
	view_text_of(&view->user, text, sizeof(text));
	view_copy_cut(out->user, sizeof(out->user), text);
	view_text_of(&view->domain, text, sizeof(text));
	view_copy_cut(out->domain, sizeof(out->domain), text);

	/* The name, the address when none was given. */
	view_text_of(&view->name, text, sizeof(text));
	if (text[0] != '\0') {
		view_copy_cut(out->name, sizeof(out->name), text);
	} else {
		view_copy_cut(out->name, sizeof(out->name), out->host_name);
	}

	/* The password as typed, blanks and all; the field's limit keeps it within its room. */
	memcpy(out->password, view->password.text, view->password.length);
	out->password[view->password.length] = '\0';

	/* Succeeded: the entry can connect or be saved. */
	return 0;
}

/*
 * Tells whether the fields differ from the connection shown; the password,
 * which is never saved, does not count.
 */
int
hosts_view_changed(
	const struct hosts_view *view)
{
	const struct rdp_host_entry *saved;
	char name[KL_FIELD_MAX];
	char address[KL_FIELD_MAX];
	char port[KL_FIELD_MAX];
	char user[KL_FIELD_MAX];
	char domain[KL_FIELD_MAX];
	char number[16];
	int differs;

	/* The texts as they would be saved. */
	view_text_of(&view->name, name, sizeof(name));
	view_text_of(&view->address, address, sizeof(address));
	view_text_of(&view->port, port, sizeof(port));
	view_text_of(&view->user, user, sizeof(user));
	view_text_of(&view->domain, domain, sizeof(domain));

	/* A new connection has changed once anything is typed. */
	if (view->selected < 0) {
		if (name[0] != '\0' || address[0] != '\0')
			return 1;

		/* The same for a user or a domain. */
		if (user[0] != '\0' || domain[0] != '\0')
			return 1;

		/* The port starts as the usual one. */
		differs = strcmp(port, "3389");
		if (port[0] != '\0' && differs != 0)
			return 1;

		/* Succeeded: nothing was typed. */
		return 0;
	}

	/* Each field against the saved connection. */
	saved = &view->list.entries[view->selected];
	differs = strcmp(name, saved->name);
	if (differs != 0)
		return 1;

	/* The address. */
	differs = strcmp(address, saved->host_name);
	if (differs != 0)
		return 1;

	/* The port, compared as its digits. */
	(void)snprintf(number, sizeof(number), "%u", (unsigned)saved->port);
	differs = strcmp(port, number);
	if (differs != 0)
		return 1;

	/* The user. */
	differs = strcmp(user, saved->user);
	if (differs != 0)
		return 1;

	/* The domain. */
	differs = strcmp(domain, saved->domain);
	if (differs != 0)
		return 1;

	/* Succeeded: nothing but the password may differ. */
	return 0;
}

/*
 * Takes the window's close: changes are asked about, and without any the next
 * frame says to close.
 */
void
hosts_view_close(
	struct hosts_view *view)
{
	int changed;

	/* Nothing to lose: the window may close. */
	changed = hosts_view_changed(view);
	if (!changed) {
		view->asking = HOSTS_ASKING_NONE;
		view->closing = 1;
		return;
	}

	/* Asks, and closes after the answer. */
	view->asking = HOSTS_ASKING_UNSAVED;
	view->next = HOSTS_NEXT_CLOSE;
}

/*
 * Takes the list as written after a save and shows the saved connection, then
 * goes on to what the unsaved question had put off.
 */
enum hosts_action
hosts_view_saved(
	struct hosts_view *view,
	const struct rdp_host_list *list,
	long index)
{
	enum hosts_action action;
	long count;
	int leaving;

	/* The list as it is now, with the saved connection shown. */
	view_take_list(view, list);
	count = (long)view->list.count;
	if (index >= count)
		index = count - 1;

	/* Shows that row. */
	view->selected = index;
	view->rows.selected = index;
	view->bad = 0U;
	view->message[0] = '\0';
	view->redraw = 1;

	/* Its fields as saved; the password stays, to connect with next. */
	view_fill(view);

	/* What waited for the save. */
	leaving = view->leaving;
	view->leaving = 0;
	action = HOSTS_ACTION_NONE;
	if (leaving)
		action = view_go(view);

	/* Succeeded: close, or nothing more. */
	return action;
}

/*
 * Takes the list as written after the connection shown was deleted, and shows
 * the one that took its row.
 */
void
hosts_view_deleted(
	struct hosts_view *view,
	const struct rdp_host_list *list)
{
	long index;
	long count;

	/* The list as it is now. */
	view_take_list(view, list);

	/* The connection that took the deleted row, else the last one, else a new one. */
	index = view->selected;
	count = (long)view->list.count;
	if (index >= count)
		index = count - 1;

	/* Shows it, with an empty password. */
	view_select(view, index);
	view->focus_wanted = view_field_focus(view);
	view->redraw = 1;
}

/*
 * Shows a new connection, asking first when there are changes; does nothing
 * while a question is shown.
 */
void
hosts_view_new(
	struct hosts_view *view)
{
	/* A question has to be answered first. */
	if (view->asking != HOSTS_ASKING_NONE)
		return;

	/* A new connection already shown only takes the keyboard back to its address. */
	view->redraw = 1;
	if (view->selected == HOSTS_NEXT_NEW) {
		view->focus_wanted = HOSTS_ID_ADDRESS;
		return;
	}

	/* The new connection, after the unsaved question when there are changes. */
	view_choose(view, HOSTS_NEXT_NEW);
}

/*
 * Erases the password's field (a connection took the password).
 */
void
hosts_view_wipe_password(
	struct hosts_view *view)
{
	/* The empty field is drawn next. */
	view_wipe_password(view);
	view->redraw = 1;
}

/*
 * Lists the window's glass panels, the list's and the card's, for a window of
 * width by height units, in units.  Returns how many were written.
 */
size_t
hosts_view_panels(
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	struct kl_rect rects[2];
	size_t count;

	/* The panels as a frame draws them. */
	view_rects(width, height, &rects[0], &rects[1]);

	/* Each one that shows, while there is room. */
	for (count = 0U; count < 2U && count < capacity; count++) {
		memset(&panels[count], 0, sizeof(panels[count]));
		panels[count].x = rects[count].x;
		panels[count].y = rects[count].y;
		panels[count].width = rects[count].width;
		panels[count].height = rects[count].height;
		panels[count].radius = HOSTS_PANEL_RADIUS;
		panels[count].kind = KL_GLASS_CARD;
	}

	/* Succeeded: the panels listed. */
	return count;
}

/* Places the list's panel on the left, narrower in a narrow window, and the card over the rest. */
static void
view_rects(
	int width,
	int height,
	struct kl_rect *side,
	struct kl_rect *card)
{
	/* The list's panel. */
	side->x = HOSTS_MARGIN;
	side->y = HOSTS_MARGIN;
	side->width = HOSTS_SIDE_WIDTH;
	if (width < HOSTS_NARROW_WINDOW)
		side->width = HOSTS_SIDE_NARROW;

	/* The panels reach from margin to margin. */
	side->height = height - 2 * HOSTS_MARGIN;

	/* The card takes the rest. */
	card->x = side->x + side->width + HOSTS_GAP;
	card->y = HOSTS_MARGIN;
	card->width = width - card->x - HOSTS_MARGIN;
	card->height = height - 2 * HOSTS_MARGIN;
}

/* Copies a list into the view, without any password it carried. */
static void
view_take_list(
	struct hosts_view *view,
	const struct rdp_host_list *list)
{
	unsigned index;

	/* The entries, unless the caller changed the view's own. */
	if (list != &view->list)
		view->list = *list;

	/* A password stays only in its field. */
	for (index = 0U; index < RDP_HOSTS_MAX; index++)
		OPENSSL_cleanse(view->list.entries[index].password, sizeof(view->list.entries[index].password));
}

/* Draws the list's panel: its title, the saved connections and the new one's place; says which was chosen or activated. */
static void
view_side(
	struct hosts_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	long *wanted,
	int *activated)
{
	struct kl_theme theme;
	struct kl_style rows_style;
	struct kl_rect list;
	struct kl_rect place;
	struct kl_rect row;
	kl_color ink;
	unsigned changes;
	size_t first;
	size_t last;
	size_t index;
	int baseline;
	int new_current;
	int clicked;

	/* Nothing is asked for until the panel says. */
	*wanted = HOSTS_WANTED_NONE;
	*activated = 0;

	/* The panel and its title. */
	kl_panel(style, panel, 1);
	baseline = kl_text_center(HOSTS_TEXT_NOTE, panel->y + HOSTS_TITLE_TOP, HOSTS_TITLE_HEIGHT);
	(void)kl_text_draw_fit(style->text, style->canvas, panel->x + HOSTS_SIDE_PAD + HOSTS_ROW_PAD, baseline, kl_tr("Saved Connections"), HOSTS_TEXT_NOTE, 0, panel->width - 2 * HOSTS_SIDE_PAD - HOSTS_ROW_PAD, style->theme->text_secondary);

	/* The list's look: rows of two lines, pale when the list has not the keyboard. */
	theme = *style->theme;
	theme.row_height = HOSTS_ROW_HEIGHT;
	theme.selection_inactive = style->theme->selection;
	rows_style = *style;
	rows_style.theme = &theme;

	/* The saved connections, between the title and the new one's place. */
	list.x = panel->x + HOSTS_SIDE_PAD;
	list.y = panel->y + HOSTS_LIST_TOP;
	list.width = panel->width - 2 * HOSTS_SIDE_PAD + HOSTS_ROW_BAR;
	list.height = panel->height - HOSTS_LIST_TOP - HOSTS_NEW_FOOT - HOSTS_ROW_BAR;
	if (list.height < 0)
		list.height = 0;

	/* Lays out the rows that show. */
	changes = kl_list_begin(ui, &rows_style, HOSTS_ID_LIST, &list, &view->rows, view->list.count, &first, &last);
	for (index = first; index < last; index++) {
		changes |= kl_list_row(ui, &rows_style, HOSTS_ID_LIST, &list, &view->rows, index, &row, &ink);
		view_side_row(style, &view->list.entries[index], &row, ink);
	}

	/* Ends the list and draws its bar. */
	kl_list_end(ui, &rows_style, &list, &view->rows);

	/* The new connection's place at the foot. */
	place.x = panel->x + HOSTS_SIDE_PAD;
	place.y = panel->y + panel->height - HOSTS_NEW_FOOT;
	place.width = panel->width - 2 * HOSTS_SIDE_PAD;
	place.height = HOSTS_NEW_HEIGHT;
	new_current = 0;
	if (view->selected < 0)
		new_current = 1;

	/* The row that starts a new connection. */
	clicked = kl_sidebar_item(ui, style, HOSTS_ID_NEW, 0U, &place, KL_ICON_PLUS, kl_tr("New Connection"), new_current);

	/* A new connection asked for, else another row. */
	if (clicked) {
		*wanted = HOSTS_NEXT_NEW;
		return;
	}

	/* A row chosen by a click or a key. */
	if (view->rows.selected >= 0 && view->rows.selected != view->selected)
		*wanted = view->rows.selected;

	/* A double click or Enter on a row. */
	if ((changes & KL_LIST_ACTIVATED) != 0U)
		*activated = 1;
}

/* Draws a row's two lines: the connection's name, and who it signs in to where. */
static void
view_side_row(
	const struct kl_style *style,
	const struct rdp_host_entry *entry,
	const struct kl_rect *row,
	kl_color ink)
{
	const char *name;
	char address[RDP_HOSTS_ADDRESS_MAX];
	char who[HOSTS_TEXT];
	kl_color second;
	int baseline;
	int width;
	int error;

	/* The address, with its port when it is not the usual one. */
	(void)snprintf(address, sizeof(address), "%s", entry->host_name);
	if (entry->port != HOSTS_PORT) {
		error = rdp_hosts_address_text(entry->host_name, entry->port, address, sizeof(address));
		if (error != 0)
			(void)snprintf(address, sizeof(address), "%s", entry->host_name);
	}

	/* Who signs in, when the connection says. */
	if (entry->user[0] == '\0') {
		(void)snprintf(who, sizeof(who), "%s", address);
	} else if (entry->domain[0] == '\0') {
		(void)snprintf(who, sizeof(who), "%s@%s", entry->user, address);
	} else {
		(void)snprintf(who, sizeof(who), "%s\\%s@%s", entry->domain, entry->user, address);
	}

	/* A connection without a name goes by its address. */
	name = entry->name;
	if (name[0] == '\0')
		name = entry->host_name;

	/* The second line is quiet, but on the accent it takes the row's ink. */
	second = style->theme->text_secondary;
	if (ink != style->theme->text)
		second = ink;

	/* The name, bold, and the line under it. */
	width = row->width - 2 * HOSTS_ROW_PAD;
	baseline = kl_text_center(HOSTS_TEXT_NAME, row->y + 8, 24);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + HOSTS_ROW_PAD, baseline, name, HOSTS_TEXT_NAME, 1, width, ink);
	baseline = kl_text_center(HOSTS_TEXT_NOTE, row->y + 32, 20);
	(void)kl_text_draw_fit(style->text, style->canvas, row->x + HOSTS_ROW_PAD, baseline, who, HOSTS_TEXT_NOTE, 0, width, second);
}

/* Draws the card: measures its parts, then draws them at the card's scroll; returns what was chosen. */
static enum hosts_action
view_card(
	struct hosts_view *view,
	struct hosts_layout *layout)
{
	struct kl_rect card;
	struct kl_rect clip;
	enum hosts_action action;
	int padding;
	int height;

	/* Labels above the fields when the card is narrow. */
	card = layout->card;
	padding = HOSTS_PAD_WIDE;
	if (card.width < HOSTS_CARD_STACKED) {
		layout->stacked = 1;
		padding = HOSTS_PAD_NARROW;
	}

	/* The content lies within the padding. */
	layout->x = card.x + padding;
	layout->width = card.width - 2 * padding;

	/* Measures the parts' height. */
	layout->drawing = 0;
	layout->y = 0;
	(void)view_card_fields(view, layout);
	height = layout->y + HOSTS_PAD_TOP + HOSTS_PAD_BOTTOM;

	/* The card, which the wheel and a finger scroll when the parts do not fit. */
	kl_panel(layout->style, &card, 0);
	kl_scroll_set_size(&view->scroll, (double)card.width, (double)height, (double)card.width, (double)card.height);
	kl_ui_scroll_region(layout->ui, HOSTS_ID_CARD, &card, &view->scroll);

	/* The parts, within the card's edge. */
	clip.x = card.x + 1;
	clip.y = card.y + 1;
	clip.width = card.width - 2;
	clip.height = card.height - 2;
	kl_canvas_clip_push(layout->style->canvas, &clip);
	layout->drawing = 1;
	layout->y = card.y + HOSTS_PAD_TOP - (int)view->scroll.y;
	action = view_card_fields(view, layout);
	kl_canvas_clip_pop(layout->style->canvas);
	(void)kl_scroll_draw_bars(&view->scroll, layout->style->canvas, &card, layout->style->theme, layout->now_us);

	/* Succeeded: what was chosen. */
	return action;
}

/* Lays out the card's parts from the top; returns what was chosen when it draws. */
static enum hosts_action
view_card_fields(
	struct hosts_view *view,
	struct hosts_layout *layout)
{
	const struct kl_theme *theme;
	const char *title;
	const struct rdp_host_entry *saved;
	struct kl_text_line line;
	enum hosts_action action;
	enum hosts_action pressed;
	unsigned changes;
	int note_x;
	int note_width;
	int baseline;

	/* The colours of this frame. */
	theme = layout->style->theme;

	/* The title: the connection's name, or that it is a new one. */
	title = kl_tr("New Connection");
	if (view->selected >= 0) {
		saved = &view->list.entries[view->selected];
		title = saved->name;
		if (title[0] == '\0')
			title = saved->host_name;
	}

	/* The title's height at its size. */
	kl_text_metrics(layout->style->text, HOSTS_TEXT_TITLE, &line);
	if (layout->drawing) {
		baseline = layout->y + line.ascent;
		(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, layout->x, baseline, title, HOSTS_TEXT_TITLE, 1, layout->width, theme->text);
	}

	/* The words under the title start below it. */
	layout->y += line.height + HOSTS_TITLE_GAP;

	/* What to do. */
	layout->y = rdp_view_text_wrapped(layout->style, layout->x, layout->y, layout->width, kl_tr("Enter the password and press Connect."), HOSTS_TEXT_LABEL, 0, theme->text_secondary, layout->drawing);
	layout->y += HOSTS_SUBTITLE_GAP - VIEW_TEXT_LINE_EXTRA;

	/* The fields. */
	changes = view_field_row(view, layout, kl_tr("Name"), HOSTS_ID_NAME, &view->name, NULL, HOSTS_BAD_NAME);
	changes |= view_address_row(view, layout);
	changes |= view_field_row(view, layout, kl_tr("User Name"), HOSTS_ID_USER, &view->user, NULL, HOSTS_BAD_USER);
	changes |= view_field_row(view, layout, kl_tr("Domain"), HOSTS_ID_DOMAIN, &view->domain, kl_tr("None (only when needed)"), HOSTS_BAD_DOMAIN);
	layout->y += HOSTS_PASSWORD_GAP;
	changes |= view_field_row(view, layout, kl_tr("Password"), HOSTS_ID_PASSWORD, &view->password, NULL, 0U);
	layout->y -= HOSTS_FIELD_GAP;

	/* That the password is not kept, under its field. */
	note_x = layout->x;
	note_width = layout->width;
	if (!layout->stacked) {
		note_x += HOSTS_LABEL_WIDTH;
		note_width -= HOSTS_LABEL_WIDTH;
	}

	/* The note starts a gap below the password. */
	layout->y += HOSTS_BUTTON_GAP;
	layout->y = rdp_view_text_wrapped(layout->style, note_x, layout->y, note_width, kl_tr("The password is not saved."), HOSTS_TEXT_NOTE, 0, theme->text_secondary, layout->drawing);

	/* What went wrong, under that. */
	if (view->message[0] != '\0') {
		layout->y += HOSTS_MESSAGE_GAP;
		layout->y = rdp_view_text_wrapped(layout->style, note_x, layout->y, note_width, view->message, HOSTS_TEXT_LABEL, 0, theme->danger, layout->drawing);
	}

	/* The line above the buttons. */
	layout->y += HOSTS_PAD_BOTTOM;
	if (layout->drawing)
		kl_canvas_line(layout->style->canvas, (float)layout->x, (float)layout->y, (float)(layout->x + layout->width), (float)layout->y, 1.0f, theme->separator);

	/* The buttons start below the line. */
	layout->y += HOSTS_LINE_AFTER;

	/* The buttons. */
	action = HOSTS_ACTION_NONE;
	pressed = view_buttons(view, layout);
	if (pressed != HOSTS_ACTION_NONE)
		action = pressed;

	/* Enter in a field connects. */
	if (action == HOSTS_ACTION_NONE && (changes & KL_FIELD_SUBMITTED) != 0U)
		action = HOSTS_ACTION_CONNECT;

	/* Succeeded: what was chosen. */
	return action;
}

/* A field with its label beside it, or above it in a narrow card; returns what the field reports. */
static unsigned
view_field_row(
	struct hosts_view *view,
	struct hosts_layout *layout,
	const char *label,
	uint32_t id,
	struct kl_field *field,
	const char *placeholder,
	unsigned bit)
{
	struct kl_rect rect;
	struct kl_text_line line;
	unsigned changes;

	/* The label above, or beside. */
	rect.x = layout->x;
	rect.width = layout->width;
	if (layout->stacked) {
		kl_text_metrics(layout->style->text, HOSTS_TEXT_LABEL, &line);
		view_label(layout, label, layout->x, layout->width, line.height);
		layout->y += line.height + HOSTS_STACKED_GAP;
	} else {
		view_label(layout, label, layout->x, HOSTS_LABEL_WIDTH, HOSTS_FIELD_HEIGHT);
		rect.x += HOSTS_LABEL_WIDTH;
		rect.width -= HOSTS_LABEL_WIDTH;
	}

	/* The field, and the room under it. */
	rect.y = layout->y;
	rect.height = HOSTS_FIELD_HEIGHT;
	changes = view_field(view, layout, id, &rect, field, placeholder, bit);
	layout->y += HOSTS_FIELD_HEIGHT + HOSTS_FIELD_GAP;

	/* Succeeded: what the field reports. */
	return changes;
}

/* The address with the port beside it, or each on its own row in a narrow card. */
static unsigned
view_address_row(
	struct hosts_view *view,
	struct hosts_layout *layout)
{
	struct kl_rect rect;
	unsigned changes;
	int right;

	/* In a narrow card, one row each. */
	if (layout->stacked) {
		changes = view_field_row(view, layout, kl_tr("Address"), HOSTS_ID_ADDRESS, &view->address, NULL, HOSTS_BAD_ADDRESS);
		changes |= view_field_row(view, layout, kl_tr("Port"), HOSTS_ID_PORT, &view->port, NULL, HOSTS_BAD_PORT);
		return changes;
	}

	/* The address up to the port's label. */
	view_label(layout, kl_tr("Address"), layout->x, HOSTS_LABEL_WIDTH, HOSTS_FIELD_HEIGHT);
	right = layout->x + layout->width;
	rect.x = layout->x + HOSTS_LABEL_WIDTH;
	rect.y = layout->y;
	rect.width = right - rect.x - HOSTS_PORT_WIDTH - HOSTS_PORT_LABEL - HOSTS_PORT_GAP;
	rect.height = HOSTS_FIELD_HEIGHT;
	changes = view_field(view, layout, HOSTS_ID_ADDRESS, &rect, &view->address, NULL, HOSTS_BAD_ADDRESS);

	/* The port at the right. */
	view_label(layout, kl_tr("Port"), rect.x + rect.width + 2 * HOSTS_PORT_GAP, HOSTS_PORT_LABEL - HOSTS_PORT_GAP, HOSTS_FIELD_HEIGHT);
	rect.x = right - HOSTS_PORT_WIDTH;
	rect.width = HOSTS_PORT_WIDTH;
	changes |= view_field(view, layout, HOSTS_ID_PORT, &rect, &view->port, NULL, HOSTS_BAD_PORT);
	layout->y += HOSTS_FIELD_HEIGHT + HOSTS_FIELD_GAP;

	/* Succeeded: what both report. */
	return changes;
}

/* Draws one field with its red edge when it cannot be used; a change takes back what was said about it. */
static unsigned
view_field(
	struct hosts_view *view,
	struct hosts_layout *layout,
	uint32_t id,
	const struct kl_rect *rect,
	struct kl_field *field,
	const char *placeholder,
	unsigned bit)
{
	const struct kl_theme *theme;
	unsigned changes;

	/* Only measured: nothing is drawn or taken. */
	if (!layout->drawing)
		return 0U;

	/* The field itself. */
	changes = kl_field(layout->ui, layout->style, id, rect, field, placeholder);

	/* A change takes back the field's edge and the message. */
	if ((changes & KL_FIELD_CHANGED) != 0U) {
		view->bad &= ~bit;
		view->message[0] = '\0';
		view->redraw = 1;
	}

	/* The red edge of a field that cannot be used. */
	theme = layout->style->theme;
	if ((view->bad & bit) != 0U)
		kl_canvas_round_border(layout->style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.5f, theme->danger);

	/* Brings a field that got the keyboard into sight. */
	view_reveal(view, layout, id, rect);

	/* Succeeded: what the field reports. */
	return changes;
}

/* A field's label in a height. */
static void
view_label(
	struct hosts_layout *layout,
	const char *label,
	int x,
	int width,
	int height)
{
	int baseline;

	/* Only measured: nothing is drawn. */
	if (!layout->drawing)
		return;

	/* The label, quiet, in the middle of its height. */
	baseline = kl_text_center(HOSTS_TEXT_LABEL, layout->y, height);
	(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, x, baseline, label, HOSTS_TEXT_LABEL, 0, width, layout->style->theme->text_secondary);
}

/*
 * Draws the buttons: Delete at the left of a saved connection, Save and
 * Connect at the right; one above the other when they do not fit in a row.
 */
static enum hosts_action
view_buttons(
	struct hosts_view *view,
	struct hosts_layout *layout)
{
	const char *labels[3];
	uint32_t ids[3];
	unsigned flags[3];
	struct kl_rect rects[3];
	enum hosts_action action;
	enum hosts_action actions[3];
	int widths[3];
	int height;
	int count;
	int total;
	int changed;
	int stacked;
	int right;
	int index;
	int pressed;

	/* The buttons are as tall as the theme's controls. */
	height = layout->style->theme->control_height;
	count = 0;

	/* Delete, for a saved connection. */
	if (view->selected >= 0) {
		labels[count] = kl_tr("Delete");
		ids[count] = HOSTS_ID_DELETE;
		actions[count] = HOSTS_ACTION_DELETE;
		flags[count] = KL_BUTTON_DANGER;
		if (view->locked || view->list.dropped != 0U)
			flags[count] |= KL_BUTTON_DISABLED;

		/* Delete takes the first place. */
		count++;
	}

	/* Save, off without changes or when the file cannot be written. */
	labels[count] = kl_tr("Save");
	if (view->selected >= 0)
		labels[count] = kl_tr("Save Changes");

	/* Save is the next one. */
	ids[count] = HOSTS_ID_SAVE;
	actions[count] = HOSTS_ACTION_SAVE;
	flags[count] = 0U;
	changed = hosts_view_changed(view);
	if (!changed || view->locked || view->list.dropped != 0U)
		flags[count] = KL_BUTTON_DISABLED;

	/* Save takes its place. */
	count++;

	/* Connect, the default one. */
	labels[count] = kl_tr("Connect");
	ids[count] = HOSTS_ID_CONNECT;
	actions[count] = HOSTS_ACTION_CONNECT;
	flags[count] = KL_BUTTON_PRIMARY;
	count++;

	/* Each button's width, and whether they all fit in a row. */
	total = (count - 1) * HOSTS_BUTTON_GAP;
	for (index = 0; index < count; index++) {
		widths[index] = kl_button_width(layout->style, labels[index]);
		if (widths[index] < HOSTS_BUTTON_MIN)
			widths[index] = HOSTS_BUTTON_MIN;

		/* The row's width with this button. */
		total += widths[index];
	}

	/* Stacks the buttons when a row cannot hold them. */
	stacked = 0;
	if (total > layout->width)
		stacked = 1;

	/* Their places: in a row, Delete at the left and the rest at the right. */
	right = layout->x + layout->width;
	for (index = count - 1; index >= 0; index--) {
		rects[index].y = layout->y;
		rects[index].width = widths[index];
		rects[index].height = height;
		right -= widths[index];
		rects[index].x = right;
		right -= HOSTS_BUTTON_GAP;
		if (stacked) {
			rects[index].x = layout->x;
			rects[index].width = layout->width;
			rects[index].y = layout->y + index * (height + HOSTS_BUTTON_GAP);
		}
	}

	/* Delete goes to the left edge, apart from the others. */
	if (!stacked && actions[0] == HOSTS_ACTION_DELETE)
		rects[0].x = layout->x;

	/* The room they take. */
	layout->y += height;
	if (stacked)
		layout->y += (count - 1) * (height + HOSTS_BUTTON_GAP);

	/* A measuring pass draws nothing. */
	if (!layout->drawing)
		return HOSTS_ACTION_NONE;

	/* Draws them left to right, so that Tab goes that way. */
	action = HOSTS_ACTION_NONE;
	for (index = 0; index < count; index++) {
		pressed = view_button(view, layout, ids[index], &rects[index], labels[index], flags[index]);
		if (pressed)
			action = actions[index];
	}

	/* Delete is asked about first. */
	if (action == HOSTS_ACTION_DELETE) {
		view->asking = HOSTS_ASKING_DELETE;
		action = HOSTS_ACTION_NONE;
	}

	/* A save chosen here goes nowhere else after. */
	if (action == HOSTS_ACTION_SAVE)
		view->leaving = 0;

	/* Succeeded: what was pressed. */
	return action;
}

/* Draws one button, its label cut to fit; returns 1 when it was pressed. */
static int
view_button(
	struct hosts_view *view,
	struct hosts_layout *layout,
	uint32_t id,
	const struct kl_rect *rect,
	const char *label,
	unsigned flags)
{
	char cut[HOSTS_TEXT];
	int pressed;

	/* The label, with an ellipsis when it is wider than the button. */
	(void)kl_text_fit(layout->style->text, label, HOSTS_TEXT_BUTTON, 1, rect->width - HOSTS_BUTTON_INSET, cut, sizeof(cut));

	/* The button. */
	pressed = kl_button(layout->ui, layout->style, id, rect, cut, flags);
	view_reveal(view, layout, id, rect);

	/* Succeeded: whether it was pressed. */
	return pressed;
}

/* Scrolls the card to a widget that has just taken the keyboard. */
static void
view_reveal(
	struct hosts_view *view,
	struct hosts_layout *layout,
	uint32_t id,
	const struct kl_rect *rect)
{
	struct kl_rect content;
	int focused;

	/* Forgets a widget the keyboard left, so that it is brought back when it returns. */
	focused = kl_ui_has_focus(layout->ui, id, 0U);
	if (!focused) {
		if (view->focused == id)
			view->focused = 0U;

		/* There is nothing to bring into sight. */
		return;
	}

	/* Only the widget that newly has the keyboard. */
	if (view->focused == id)
		return;

	/* Remembers that it has been brought into sight. */
	view->focused = id;

	/* Its place in the card's content, with the room around it. */
	content.x = 0;
	content.y = rect->y - layout->card.y + (int)view->scroll.y - HOSTS_PAD_TOP;
	content.width = 1;
	content.height = rect->height + 2 * HOSTS_PAD_TOP;
	kl_scroll_reveal(&view->scroll, &content, layout->now_us);
	view->redraw = 1;
}

/* Shows the question over the window and carries out its answer. */
static enum hosts_action
view_question(
	struct hosts_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	const struct rdp_host_entry *saved;
	const char *labels[3];
	const char *name;
	const char *body;
	char title[HOSTS_TEXT];
	struct kl_rect area;
	enum hosts_action action;
	int count;
	int answer;
	int asking;

	/* Remembers which question is answered. */
	asking = view->asking;

	/* The question's words and buttons, the last of which cancels. */
	if (asking == HOSTS_ASKING_DELETE) {
		saved = &view->list.entries[view->selected];
		name = saved->name;
		if (name[0] == '\0')
			name = saved->host_name;

		/* Says which connection is deleted. */
		(void)kl_tr_format(title, sizeof(title), kl_tr("Delete {1}?"), name, (const char *)NULL);
		body = kl_tr("The saved connection is removed. The remembered certificate stays.");
		labels[0] = kl_tr("Delete");
		labels[1] = kl_tr("Cancel");
		count = 2;
	} else {
		(void)snprintf(title, sizeof(title), "%s", kl_tr("Save the changes?"));
		body = "";
		labels[0] = kl_tr("Save");
		labels[1] = kl_tr("Discard");
		labels[2] = kl_tr("Cancel");
		count = 3;
	}

	/* The dialog over the whole window. */
	area.x = 0;
	area.y = 0;
	area.width = width;
	area.height = height;
	answer = kl_dialog(ui, style, HOSTS_ID_DIALOG, &area, title, body, labels, count);
	if (answer < 0)
		return HOSTS_ACTION_NONE;

	/* Answered: the question goes, and the keyboard returns to a field. */
	view->asking = HOSTS_ASKING_NONE;
	view->redraw = 1;
	action = HOSTS_ACTION_NONE;
	if (asking == HOSTS_ASKING_DELETE) {
		if (answer == 0)
			action = HOSTS_ACTION_DELETE;
	} else if (answer == 0) {
		view->leaving = 1;
		action = HOSTS_ACTION_SAVE;
	} else if (answer == 1) {
		action = view_go(view);
	}

	/* The keyboard goes back to a field. */
	view->focus_wanted = view_field_focus(view);

	/* Succeeded: what the answer asks of the window. */
	return action;
}

/* Shows the row or new connection asked for, after asking when changes would be lost. */
static void
view_choose(
	struct hosts_view *view,
	long wanted)
{
	int changed;

	/* The one already shown. */
	if (wanted == view->selected)
		return;

	/* Changes are asked about first; the row shown stays marked meanwhile. */
	view->redraw = 1;
	changed = hosts_view_changed(view);
	if (changed) {
		view->asking = HOSTS_ASKING_UNSAVED;
		view->next = wanted;
		view->rows.selected = view->selected;
		return;
	}

	/* Shows it; a new connection is typed from its address. */
	view_select(view, wanted);
	if (wanted < 0)
		view->focus_wanted = HOSTS_ID_ADDRESS;
}

/* Goes where the unsaved question was to lead: another row, a new connection, or the window's close. */
static enum hosts_action
view_go(
	struct hosts_view *view)
{
	long next;
	long count;

	/* The window closes. */
	next = view->next;
	if (next == HOSTS_NEXT_CLOSE)
		return HOSTS_ACTION_CLOSE;

	/* The row, when the list still has it. */
	count = (long)view->list.count;
	if (next >= count)
		next = count - 1;

	/* Shows that row, or a new connection. */
	view_select(view, next);
	view->focus_wanted = view_field_focus(view);

	/* Succeeded: the window stays. */
	return HOSTS_ACTION_NONE;
}

/* Shows a saved connection, or a new one (-1), with an empty password. */
static void
view_select(
	struct hosts_view *view,
	long index)
{
	/* The row, and nothing said about another one. */
	view->selected = index;
	view->rows.selected = index;
	view->bad = 0U;
	view->message[0] = '\0';
	view->focused = 0U;

	/* The fields, and no password. */
	view_wipe_password(view);
	view_fill(view);
}

/* Puts the connection shown into the fields, with their limits and kinds. */
static void
view_fill(
	struct hosts_view *view)
{
	const struct rdp_host_entry *saved;
	char number[16];

	/* The address and port show as typed and take no input method. */
	view->address.plain = 1;
	view->port.plain = 1;

	/* The most each takes. */
	kl_field_set_limit(&view->name, sizeof(view->list.entries[0].name) - 1U);
	kl_field_set_limit(&view->address, HOSTS_ADDRESS_LIMIT);
	kl_field_set_limit(&view->port, 5U);
	kl_field_set_limit(&view->user, sizeof(view->list.entries[0].user) - 1U);
	kl_field_set_limit(&view->domain, sizeof(view->list.entries[0].domain) - 1U);

	/* A new connection starts empty, on the usual port. */
	if (view->selected < 0) {
		kl_field_set(&view->name, "");
		kl_field_set(&view->address, "");
		kl_field_set(&view->port, "3389");
		kl_field_set(&view->user, "");
		kl_field_set(&view->domain, "");
		return;
	}

	/* The saved connection's values. */
	saved = &view->list.entries[view->selected];
	(void)snprintf(number, sizeof(number), "%u", (unsigned)saved->port);
	kl_field_set(&view->name, saved->name);
	kl_field_set(&view->address, saved->host_name);
	kl_field_set(&view->port, number);
	kl_field_set(&view->user, saved->user);
	kl_field_set(&view->domain, saved->domain);
}

/* Erases the password's field and sets it up again as a secret one. */
static void
view_wipe_password(
	struct hosts_view *view)
{
	/* Nothing of the old text stays. */
	OPENSSL_cleanse(&view->password, sizeof(view->password));

	/* A secret field of the password's length. */
	view->password.secret = 1;
	kl_field_set_limit(&view->password, sizeof(view->list.entries[0].password) - 1U);
}

/* The field where typing goes next: the password of a saved connection, else the address. */
static uint32_t
view_field_focus(
	const struct hosts_view *view)
{
	/* A new connection starts at its address. */
	if (view->selected < 0)
		return HOSTS_ID_ADDRESS;

	/* A saved one needs its password. */
	return HOSTS_ID_PASSWORD;
}

/* Copies a field's text without the blanks around it. */
static void
view_text_of(
	const struct kl_field *field,
	char *out,
	size_t size)
{
	const char *start;
	const char *end;
	size_t length;

	/* Leaves out the blanks at both ends. */
	start = field->text;
	while (*start == ' ' || *start == '\t')
		start++;

	/* The end, before the blanks there. */
	end = field->text + field->length;
	while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
		end--;

	/* Copies the rest, which the fields' limits keep within size. */
	length = (size_t)(end - start);
	if (length >= size)
		length = size - 1U;

	/* Copies the text between the blanks. */
	memcpy(out, start, length);
	out[length] = '\0';
}

/* Marks a field as one that cannot be used and says why. */
static void
view_message(
	struct hosts_view *view,
	unsigned bit,
	const char *message)
{
	view->bad |= bit;
	(void)snprintf(view->message, sizeof(view->message), "%s", message);
}

/*
 * Reads the address field into out's host.  An address with a user, domain,
 * port or brackets is split, and what it names replaces those fields.
 */
static int
view_split_address(
	struct hosts_view *view,
	struct rdp_host_entry *out)
{
	struct rdp_host_entry parsed;
	struct rdp_host_entry other;
	char address[KL_FIELD_MAX];
	char number[16];
	const char *split;
	size_t length;
	int error;

	/* An address is needed. */
	view_text_of(&view->address, address, sizeof(address));
	if (address[0] == '\0') {
		view_message(view, HOSTS_BAD_ADDRESS, kl_tr("Enter an address."));
		return EINVAL;
	}

	/* A plain host is kept as it is, when it fits. */
	split = strpbrk(address, "@\\[:");
	if (split == NULL) {
		length = strlen(address);
		if (length >= sizeof(out->host_name)) {
			view_message(view, HOSTS_BAD_ADDRESS, kl_tr("The address cannot be used."));
			return EINVAL;
		}

		/* Keeps the whole address. */
		memcpy(out->host_name, address, length + 1U);
		return 0;
	}

	/* Splits it; parsing with two default ports tells whether it names one. */
	error = rdp_hosts_parse_target(address, 1U, &parsed);
	if (error != 0) {
		view_message(view, HOSTS_BAD_ADDRESS, kl_tr("The address cannot be used."));
		return EINVAL;
	}

	/* The second parse, with another default port. */
	error = rdp_hosts_parse_target(address, 2U, &other);
	if (error != 0) {
		view_message(view, HOSTS_BAD_ADDRESS, kl_tr("The address cannot be used."));
		return EINVAL;
	}

	/* The host goes to the address, and what was written with it to its fields. */
	(void)snprintf(out->host_name, sizeof(out->host_name), "%s", parsed.host_name);
	kl_field_set(&view->address, parsed.host_name);
	if (parsed.port == other.port) {
		(void)snprintf(number, sizeof(number), "%u", (unsigned)parsed.port);
		kl_field_set(&view->port, number);
	}

	/* What was written with the host goes to its own field. */
	if (parsed.user[0] != '\0')
		kl_field_set(&view->user, parsed.user);

	/* The domain likewise. */
	if (parsed.domain[0] != '\0')
		kl_field_set(&view->domain, parsed.domain);

	/* The fields changed: draw them again. */
	view->redraw = 1;

	/* Succeeded: the host is read. */
	return 0;
}

/* Reads a port field's text, 1 to 65535; an empty one is the usual port. */
static int
view_port_of(
	const char *text,
	uint16_t *port)
{
	uint32_t number;
	size_t index;

	/* The usual port when none was typed. */
	if (text[0] == '\0') {
		*port = HOSTS_PORT;
		return 0;
	}

	/* Digits only, within a port's range. */
	number = 0U;
	for (index = 0U; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;

		/* Takes the next digit. */
		number = number * 10U + (uint32_t)(text[index] - '0');
		if (number > 65535U)
			return EINVAL;
	}

	/* Port 0 is no port. */
	if (number == 0U)
		return EINVAL;

	/* Gives the port. */
	*port = (uint16_t)number;

	/* Succeeded: the port is read. */
	return 0;
}

/* Copies a text into a field of a connection, cut at a character's start when it is too long. */
static void
view_copy_cut(
	char *out,
	size_t size,
	const char *text)
{
	size_t length;

	/* As much as the field holds, without half a character. */
	length = strlen(text);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* Copies what fits. */
	memcpy(out, text, length);
	out[length] = '\0';
}
