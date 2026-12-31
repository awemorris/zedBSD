/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's two panels (view.h): the list of servers (view-list.c) and
 * the details (view-detail.c) or the form (form.c) of the one chosen.  Each
 * panel is a card apart from the other, and the gap between them can be
 * dragged (userland/desktop/panes).  A narrow window shows one panel at a
 * time, with a button back to the list.
 *
 * The server chosen is kept by its id.  A new one that is not in the list
 * yet stays chosen; one that left the list gives its place to the next in
 * the order of the names.  Leaving a form with changes is asked about by the
 * form; where the user was going is kept until the form may go, and
 * forgotten when the user keeps the form.
 *
 * A question of a connection is shown as a card (ask.h) where the server it is
 * about stands: a test's in the form, another in its details.  A form that
 * closes says to stop what its Connect began.
 */

#include "userland/desktop/remotefiles/view.h"

#include "userland/desktop/panes/panes.h"
#include "userland/desktop/remotefiles/ask.h"
#include "userland/desktop/remotefiles/form.h"
#include "userland/desktop/remotefiles/view-detail.h"
#include "userland/desktop/remotefiles/view-list.h"
#include "userland/desktop/remotefiles/view-text.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Below this width one panel is shown at a time. */
#define VIEW_NARROW		680

/* The list panel's widths: the usual one and its bounds, and the least the other panel keeps. */
#define VIEW_PANE_DEFAULT	260
#define VIEW_PANE_MINIMUM	200
#define VIEW_PANE_MAXIMUM	420
#define VIEW_MAIN_LEAST		360

/* The back button of a narrow window: its size, its margin and its picture. */
#define VIEW_BACK		44
#define VIEW_BACK_MARGIN	4
#define VIEW_BACK_ICON		20

/* The inner margin of a panel's words, and their size. */
#define VIEW_PAD		20
#define VIEW_TEXT_WORDS		14U

/* The room of a question's title and body. */
#define VIEW_QUESTION_TITLE	512U
#define VIEW_QUESTION_BODY	768U

/* The line of trouble kept. */
#define VIEW_TROUBLE		512U

/* The key N, which starts a new server with Ctrl. */
#define VIEW_KEY_N		49U

/* How many answered questions are remembered, so that none is shown again. */
#define VIEW_ANSWERED		16U

/* The widgets' ids, apart from those of the other parts of the window. */
#define VIEW_ID_BACK		101U
#define VIEW_ID_QUESTION	102U
#define VIEW_ID_PANES		150U

/* What stands on the second panel in place of the details. */
enum view_form {
	VIEW_FORM_NONE,
	VIEW_FORM_NEW,
	VIEW_FORM_EDIT
};

/* Where the user was going when the form had to be left first. */
enum view_target {
	VIEW_TO_NOWHERE,
	VIEW_TO_SERVER,
	VIEW_TO_NEW,
	VIEW_TO_BACK,
	VIEW_TO_CLOSE
};

/*
 * The view: its panels' widths, the parts of the panels, which server is
 * chosen, the form, the question over the window, the line of trouble and the
 * card of a connection's question.
 */
struct rf_view {
	struct pn_panes panes;
	struct rf_list *list;
	struct rf_detail *detail;
	struct rf_form *form;

	/* The server chosen ("" for none), its name for its place in the order, and whether the list has held it. */
	char chosen[RF_SERVER_ID_SIZE];
	char chosen_name[256];
	int chosen_seen;

	/* The form, the narrow window's panel, and the looks of the last frame. */
	enum view_form form_open;
	int detail_shown;
	int narrow;
	int glass;

	/* Where the user was going while the form asks about its changes, and whether the window may go. */
	enum view_target leaving;
	char leaving_id[RF_SERVER_ID_SIZE];
	int left;

	/* The question over the window, and what was agreed to and not yet taken. */
	enum rf_view_asking asking;
	char asking_id[RF_SERVER_ID_SIZE];
	char asking_name[256];
	uint32_t asking_count;
	enum rf_view_asking agreed;
	char agreed_id[RF_SERVER_ID_SIZE];

	/* The line of trouble of one server. */
	char trouble_id[RF_SERVER_ID_SIZE];
	char trouble[VIEW_TROUBLE];

	/* The frame drawn last is behind what is now chosen. */
	int stale;

	/* The card of a connection's question, those answered, and a form closed whose Connect is to stop. */
	struct rf_ask *card;
	uint32_t answered[VIEW_ANSWERED];
	size_t answered_next;
	int stopping;
};

/* The list panel: the one pane of the window, at the left. */
static const struct pn_spec view_specs[] = {
	{ "remotefiles.pane.servers", PN_LEFT, VIEW_PANE_MINIMUM, VIEW_PANE_MAXIMUM }
};

/* The gap between the cards and their corner, opaque and on glass. */
static const struct pn_look view_looks[] = {
	{ 12, 16.0f },
	{ 8, 16.0f }
};

static const struct pn_look *view_look(const struct rf_view *view);
static void view_rects(const struct rf_view *view, int width, int height, struct kl_rect *first, struct kl_rect *second);
static int view_second(struct rf_view *view, struct rf_draw *draw, struct rf_client *client, const struct kl_rect *panel, const struct kl_rect *window, struct rf_view_wish *wish, int *form_done);
static void view_question(struct rf_view *view, struct rf_draw *draw, const struct kl_rect *window);
static int view_question_words(const struct rf_view *view, char *title, char *body, const char **agree);
static void view_follow(struct rf_view *view, struct rf_client *client);
static const struct rf_client_server *view_find(struct rf_client *client, const char *id);
static const struct rf_client_server *view_after(const struct rf_client_server *servers, size_t count, const char *name, const char *id);
static int view_order(const char *first_name, const char *first_id, const char *second_name, const char *second_id);
static const struct rf_client_server *view_waiting(struct rf_client *client);
static void view_go(struct rf_view *view, enum view_target target, const char *id);
static void view_apply(struct rf_view *view, enum view_target target, const char *id);
static void view_close_form(struct rf_view *view);
static void view_activate(const struct rf_client_server *server, struct rf_view_wish *wish);
static void view_heard(struct rf_view *view, const struct rf_view_wish *wish);
static const struct rf_client_question *view_asked(const struct rf_view *view, struct rf_client *client);
static void view_stop(struct rf_view *view, enum view_form before, struct rf_view_wish *wish);

/*
 * Makes the view with nothing chosen.
 */
int
rf_view_open(
	struct rf_view **view)
{
	struct rf_view *made;
	int error;

	/* Nothing is made yet. */
	*view = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The panels' widths. */
	error = pn_init(&made->panes, view_specs, 1U, VIEW_MAIN_LEAST, VIEW_ID_PANES);
	if (error != 0) {
		rf_view_close(made);
		return error;
	}

	/* The list of servers. */
	error = rf_list_open(&made->list);
	if (error != 0) {
		rf_view_close(made);
		return error;
	}

	/* The details. */
	error = rf_detail_open(&made->detail);
	if (error != 0) {
		rf_view_close(made);
		return error;
	}

	/* The form. */
	error = rf_form_open(&made->form);
	if (error != 0) {
		rf_view_close(made);
		return error;
	}

	/* The card of a question. */
	error = rf_ask_open(&made->card);
	if (error != 0) {
		rf_view_close(made);
		return error;
	}
	*view = made;

	/* Succeeded: the view can be drawn. */
	return 0;
}

/*
 * Lets go of the view; the form wipes what was typed.
 */
void
rf_view_close(
	struct rf_view *view)
{
	/* Nothing was made. */
	if (view == NULL)
		return;

	/* The parts of the panels, a part not made being nothing. */
	rf_ask_close(view->card);
	rf_form_close(view->form);
	rf_detail_close(view->detail);
	rf_list_close(view->list);
	free(view);
}

/*
 * Draws one frame of the window and tells what was chosen in it.
 */
void
rf_view_draw(
	struct rf_view *view,
	struct rf_draw *draw,
	struct rf_client *client,
	int width,
	int height,
	struct rf_view_wish *wish)
{
	const struct kl_style *style;
	const struct pn_look *look;
	struct kl_rect all;
	struct kl_rect first;
	struct kl_rect second;
	struct kl_rect between;
	const struct rf_client_server *server;
	const struct rf_client_question *question;
	enum view_form form_before;
	char picked[RF_SERVER_ID_SIZE];
	const char *shown_id;
	enum rf_view_asking asked;
	int normal;
	unsigned shown;
	int making;
	int list_result;
	int detail_result;
	int form_done;
	int moving;

	/* Nothing is chosen yet, and the frame is taken to be current. */
	memset(wish, 0, sizeof(*wish));
	style = draw->style;
	view->glass = style->glass;
	view->narrow = 0;
	if (width < VIEW_NARROW)
		view->narrow = 1;
	view->stale = 0;
	form_before = view->form_open;

	/* The server chosen follows the list. */
	view_follow(view, client);

	/* The question of what is shown, in its card. */
	question = view_asked(view, client);
	rf_ask_show(view->card, question);
	draw->card = NULL;
	if (question != NULL)
		draw->card = view->card;

	/* A question over the window takes this frame's input. */
	asked = view->asking;
	list_result = 0;
	detail_result = 0;
	form_done = 0;
	picked[0] = '\0';
	kl_ui_begin(draw->ui, draw->now_us);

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

	/* The widths of the panels, and their places. */
	look = view_look(view);
	normal = VIEW_PANE_DEFAULT;
	shown = 1U;
	if (view->narrow)
		shown = 0U;
	pn_layout(&view->panes, width, look->gap, &normal, shown);
	view_rects(view, width, height, &first, &second);

	/* The list; a narrow window shows it with no row chosen, so that any row opens. */
	if (first.width > 0) {
		kl_panel(style, &first, 1);
		shown_id = view->chosen;
		making = 0;
		if (view->form_open == VIEW_FORM_NEW)
			making = 1;
		if (view->narrow)
			shown_id = "";
		list_result = rf_list_draw(view->list, draw, &first, client, shown_id, making, picked);
	}

	/* The details or the form. */
	if (second.width > 0) {
		kl_panel(style, &second, 0);
		detail_result = view_second(view, draw, client, &second, &all, wish, &form_done);
	}

	/* The handle between the panels, side by side. */
	if (first.width > 0 && second.width > 0) {
		between.x = first.x + first.width;
		between.y = first.y;
		between.width = second.x - between.x;
		between.height = first.height;
		pn_handle(&view->panes, draw->ui, style, 0U, &between);
	}

	/* The question, over everything. */
	if (view->asking != RF_VIEW_ASKS_NOTHING)
		view_question(view, draw, &all);
	pn_over(&view->panes, style);

	/* The frame's end, and whether something still moves. */
	moving = kl_ui_end(draw->ui, draw->now_us);
	if (moving)
		draw->again = 1;

	/* Under a question nothing else is chosen. */
	if (asked != RF_VIEW_ASKS_NOTHING) {
		memset(wish, 0, sizeof(*wish));
		list_result = 0;
		detail_result = 0;
		form_done = 0;
	}

	/* What the list chose. */
	if (list_result == 2) {
		view_go(view, VIEW_TO_NEW, "");
	} else if (list_result == 1) {
		view_go(view, VIEW_TO_SERVER, picked);
	} else if (list_result == 3) {
		view_go(view, VIEW_TO_SERVER, picked);
		if (view->form_open == VIEW_FORM_NONE)
			view_activate(view_find(client, picked), wish);
	}

	/* What the details chose. */
	if (detail_result == 2) {
		view_go(view, VIEW_TO_NEW, "");
	} else if (detail_result == 1) {
		server = view_find(client, view->chosen);
		if (server != NULL) {
			rf_form_show(view->form, &server->entry);
			view->form_open = VIEW_FORM_EDIT;
			view->detail_shown = 1;
			view->stale = 1;
		}
	}

	/* A form the user kept after being asked forgets where they were going, the window's close too. */
	if (form_done == 2) {
		view->leaving = VIEW_TO_NOWHERE;
		view->leaving_id[0] = '\0';
	}

	/* A form that may go lets the user get where they were going, else back. */
	if (form_done == 1 && view->form_open != VIEW_FORM_NONE) {
		if (view->leaving != VIEW_TO_NOWHERE) {
			view_apply(view, view->leaving, view->leaving_id);
		} else {
			view_apply(view, VIEW_TO_BACK, "");
		}
	}

	/* A server chosen just now is found in the list, so that its leaving it is seen. */
	view_follow(view, client);

	/* A choice about a server takes back its line of trouble; a form closed stops its Connect. */
	view_heard(view, wish);
	view_stop(view, form_before, wish);
	if (view->stopping)
		draw->again = 1;
	if (view->stale)
		draw->again = 1;
}

/*
 * Takes a key no widget took: Ctrl+N, Esc, Enter and Delete.
 */
int
rf_view_key(
	struct rf_view *view,
	struct rf_client *client,
	const struct kl_event *event,
	struct rf_view_wish *wish)
{
	const struct rf_client_server *server;
	const struct rf_client_question *asked;
	enum view_form form_before;
	int broken;

	/* Only keys, and not while a question is shown. */
	memset(wish, 0, sizeof(*wish));
	if (event->kind != KL_EVENT_KEY || view->asking != RF_VIEW_ASKS_NOTHING)
		return 0;

	/* Ctrl+N starts a new server, when the list can be written. */
	if ((event->modifiers & KL_MOD_CTRL) != 0U && event->code == VIEW_KEY_N) {
		broken = rf_client_broken(client);
		form_before = view->form_open;
		if (!broken)
			view_go(view, VIEW_TO_NEW, "");
		view_stop(view, form_before, wish);
		return 1;
	}

	/* Esc leaves the form, or a narrow window's details. */
	if (event->code == KL_KEY_ESC) {
		if (view->form_open != VIEW_FORM_NONE) {
			form_before = view->form_open;
			view_go(view, VIEW_TO_BACK, "");
			view_stop(view, form_before, wish);
			return 1;
		}
		if (view->narrow && view->detail_shown) {
			view->detail_shown = 0;
			return 1;
		}
		return 0;
	}

	/* The rest is about the server chosen, which a narrow window's list does not show. */
	if (view->form_open != VIEW_FORM_NONE || (view->narrow && !view->detail_shown))
		return 0;
	server = view_find(client, view->chosen);
	if (server == NULL)
		return 0;

	/* Enter opens or connects, but not while the server asks something in its card. */
	if (event->code == KL_KEY_ENTER || event->code == KL_KEY_KPENTER) {
		asked = view_asked(view, client);
		if (asked != NULL)
			return 1;
		view_activate(server, wish);
		view_heard(view, wish);
		return 1;
	}

	/* Delete removes, after a question. */
	if (event->code == KL_KEY_DELETE) {
		wish->action = RF_VIEW_REMOVE;
		memcpy(wish->id, server->entry.id, sizeof(wish->id));
		view_heard(view, wish);
		return 1;
	}

	/* Succeeded: the key is not the view's. */
	return 0;
}

/*
 * Gives the panels' widths, for the window's input and settings.
 */
struct pn_panes *
rf_view_panes(
	struct rf_view *view)
{
	/* The view's own. */
	return &view->panes;
}

/*
 * Lists the cards that stand on the compositor's glass, for a window of
 * width by height units, in units.  Returns how many there are.
 */
size_t
rf_view_panels(
	struct rf_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	const struct pn_look *look;
	struct kl_rect cards[2];
	size_t count;

	/* The places a frame of this size draws them at. */
	view->narrow = 0;
	if (width < VIEW_NARROW)
		view->narrow = 1;
	look = view_look(view);
	view_rects(view, width, height, &cards[0], &cards[1]);
	count = pn_glass(cards, 2U, look->radius, panels, capacity);

	/* Succeeded: the cards listed. */
	return count;
}

/*
 * Shows a server, asking first when the form has changes.
 */
void
rf_view_show(
	struct rf_view *view,
	const char *id)
{
	/* The server's details, in a narrow window too. */
	view_go(view, VIEW_TO_SERVER, id);
}

/*
 * Starts a new server, asking first when the form has changes.
 */
void
rf_view_show_new(
	struct rf_view *view)
{
	/* The form of a new one. */
	view_go(view, VIEW_TO_NEW, "");
}

/*
 * Shows the server with a question or a failure, unless the form is open.
 */
void
rf_view_show_waiting(
	struct rf_view *view,
	struct rf_client *client)
{
	const struct rf_client_server *server;

	/* What the user types is not taken from them. */
	if (view->form_open != VIEW_FORM_NONE)
		return;

	/* The one that waits for the user, else the one chosen already or the first. */
	server = view_waiting(client);
	if (server != NULL) {
		view_apply(view, VIEW_TO_SERVER, server->entry.id);
	} else {
		view_follow(view, client);
	}
}

/*
 * Tells whether the window may close; a form with changes asks first.
 */
int
rf_view_leave(
	struct rf_view *view)
{
	int may;

	/* Without a form nothing is lost. */
	if (view->form_open == VIEW_FORM_NONE)
		return 1;

	/* A form without changes goes at once. */
	may = rf_form_leave(view->form);
	if (may) {
		view_close_form(view);
		return 1;
	}

	/* The window goes after the form's answer. */
	view->leaving = VIEW_TO_CLOSE;
	view->leaving_id[0] = '\0';

	/* Succeeded: the question is asked. */
	return 0;
}

/*
 * Tells whether the window, which asked to close, may go now.
 */
int
rf_view_left(
	const struct rf_view *view)
{
	/* Set when the form's answer let it go. */
	return view->left;
}

/*
 * Says a line of trouble in the details of a server.
 */
void
rf_view_say(
	struct rf_view *view,
	const char *id,
	const char *text)
{
	/* Kept until the next choice about that server. */
	(void)snprintf(view->trouble_id, sizeof(view->trouble_id), "%s", id);
	(void)snprintf(view->trouble, sizeof(view->trouble), "%s", text);
}

/*
 * Puts a question over the window.
 */
void
rf_view_ask(
	struct rf_view *view,
	enum rf_view_asking asking,
	const char *id,
	const char *name,
	uint32_t count)
{
	/* The question and what it is about. */
	view->asking = asking;
	(void)snprintf(view->asking_id, sizeof(view->asking_id), "%s", id);
	(void)snprintf(view->asking_name, sizeof(view->asking_name), "%s", name);
	view->asking_count = count;
}

/*
 * Hands out, once, what the user agreed to.
 */
int
rf_view_agreed(
	struct rf_view *view,
	enum rf_view_asking *asked,
	char id[RF_SERVER_ID_SIZE])
{
	/* Nothing agreed to. */
	if (view->agreed == RF_VIEW_ASKS_NOTHING)
		return 0;
	*asked = view->agreed;
	memcpy(id, view->agreed_id, RF_SERVER_ID_SIZE);
	view->agreed = RF_VIEW_ASKS_NOTHING;

	/* Succeeded: it is taken. */
	return 1;
}

/*
 * Stops showing a question of a connection that was answered.
 */
void
rf_view_answered(
	struct rf_view *view,
	uint32_t number)
{
	/* The next frame passes it by. */
	view->answered[view->answered_next] = number;
	view->answered_next = (view->answered_next + 1U) % VIEW_ANSWERED;
}

/*
 * Gives the view's form.
 */
struct rf_form *
rf_view_form(
	struct rf_view *view)
{
	/* The view's own. */
	return view->form;
}

/*
 * Gives the view's card of a question.
 */
struct rf_ask *
rf_view_card(
	struct rf_view *view)
{
	/* The view's own. */
	return view->card;
}

/* Gives the gap and corner of the look in force. */
static const struct pn_look *
view_look(
	const struct rf_view *view)
{
	/* The second is the glass one. */
	if (view->glass)
		return &view_looks[1];

	/* Succeeded: the opaque one. */
	return &view_looks[0];
}

/*
 * Places the two panels within a margin of the window: side by side with the
 * gap between them, or in a narrow window the one shown across it (the other
 * zero wide).
 */
static void
view_rects(
	const struct rf_view *view,
	int width,
	int height,
	struct kl_rect *first,
	struct kl_rect *second)
{
	const struct pn_look *look;
	int margin;
	int share;

	/* Both across the window within the margin, to begin with. */
	look = view_look(view);
	margin = look->gap;
	first->x = margin;
	first->y = margin;
	first->width = width - 2 * margin;
	first->height = height - 2 * margin;
	*second = *first;

	/* A narrow window: one of them alone. */
	if (view->narrow) {
		if (view->detail_shown) {
			first->width = 0;
		} else {
			second->width = 0;
		}
		return;
	}

	/* The list's width, with the usual one before the first frame. */
	share = VIEW_PANE_DEFAULT;
	if (view->panes.has_layout)
		share = pn_width(&view->panes, 0U);
	first->width = share - margin;
	second->x = share + look->gap;
	second->width = width - second->x - margin;
}

/*
 * Draws the second panel: the back button of a narrow window, then the form
 * or the details.  Returns what the details chose; *form_done gets what the
 * form said: 1 when it may go, 2 when it was kept after being asked.
 */
static int
view_second(
	struct rf_view *view,
	struct rf_draw *draw,
	struct rf_client *client,
	const struct kl_rect *panel,
	const struct kl_rect *window,
	struct rf_view_wish *wish,
	int *form_done)
{
	const struct kl_style *style;
	const struct rf_client_server *server;
	struct kl_rect place;
	struct kl_rect back;
	const char *trouble;
	int pressed;
	int result;
	int same;

	/* The back button, above what it leaves. */
	style = draw->style;
	place = *panel;
	if (view->narrow) {
		back.x = panel->x + VIEW_BACK_MARGIN;
		back.y = panel->y + VIEW_BACK_MARGIN;
		back.width = VIEW_BACK;
		back.height = VIEW_BACK;
		pressed = kl_icon_button(draw->ui, style, VIEW_ID_BACK, 0U, &back, KL_ICON_BACK, VIEW_BACK_ICON, KL_BUTTON_QUIET);
		if (pressed)
			view_go(view, VIEW_TO_BACK, "");
		place.y += VIEW_BACK;
		place.height -= VIEW_BACK;
	}

	/* The form, while one is open. */
	if (view->form_open != VIEW_FORM_NONE) {
		*form_done = rf_form_draw(view->form, draw, &place, window, wish);
		return 0;
	}

	/* A server chosen that the list does not hold yet is on its way. */
	server = view_find(client, view->chosen);
	if (server == NULL && view->chosen[0] != '\0') {
		(void)rf_text_wrapped(style, place.x + VIEW_PAD, place.y + VIEW_PAD, place.width - 2 * VIEW_PAD, kl_tr("Starting..."), VIEW_TEXT_WORDS, 0, style->theme->text_secondary, 1);
		return 0;
	}

	/* The details, with the line of trouble when it is this server's. */
	trouble = NULL;
	same = strcmp(view->trouble_id, view->chosen);
	if (same == 0 && view->chosen[0] != '\0')
		trouble = view->trouble;
	result = rf_detail_draw(view->detail, draw, &place, client, server, trouble, wish);

	/* Succeeded: what the details chose. */
	return result;
}

/* Draws the question over the window and takes its answer. */
static void
view_question(
	struct rf_view *view,
	struct rf_draw *draw,
	const struct kl_rect *window)
{
	char title[VIEW_QUESTION_TITLE];
	char body[VIEW_QUESTION_BODY];
	const char *labels[2];
	const char *agree;
	int worded;
	int pressed;

	/* A question without words is not asked. */
	agree = NULL;
	worded = view_question_words(view, title, body, &agree);
	if (!worded) {
		view->asking = RF_VIEW_ASKS_NOTHING;
		view->stale = 1;
		return;
	}

	/* The answer first, Cancel last (Enter and Esc). */
	labels[0] = agree;
	labels[1] = kl_tr("Cancel");
	pressed = kl_dialog(draw->ui, draw->style, VIEW_ID_QUESTION, window, title, body, labels, 2);
	if (pressed == 0) {
		view->agreed = view->asking;
		memcpy(view->agreed_id, view->asking_id, sizeof(view->agreed_id));
		view->asking = RF_VIEW_ASKS_NOTHING;
		view->stale = 1;
	} else if (pressed == 1) {
		view->asking = RF_VIEW_ASKS_NOTHING;
		view->stale = 1;
	}
}

/* Gives the words of the question in force; 0 when it has none. */
static int
view_question_words(
	const struct rf_view *view,
	char *title,
	char *body,
	const char **agree)
{
	const char *pattern;
	char number[16];

	/* Each question has its title, its body and the word that agrees to it. */
	title[0] = '\0';
	body[0] = '\0';
	*agree = NULL;
	switch (view->asking) {
	case RF_VIEW_ASKS_REMOVE:
		/* What stays on the server and what is taken from this computer. */
		(void)kl_tr_format(title, VIEW_QUESTION_TITLE, kl_tr("Remove {1}?"), view->asking_name, (const char *)NULL);
		(void)snprintf(body, VIEW_QUESTION_BODY, "%s", kl_tr("The files on the server stay as they are. The saved password and the copies on this computer are removed."));
		*agree = kl_tr("Remove");
		return 1;
	case RF_VIEW_ASKS_BUSY:
		/* The files open, in the language's form for their number. */
		(void)kl_tr_format(title, VIEW_QUESTION_TITLE, kl_tr("Disconnect {1}?"), view->asking_name, (const char *)NULL);
		pattern = kl_trn("{1} file is open. The program that uses it will get errors.", "{1} files are open. The programs that use them will get errors.", (unsigned long)view->asking_count);
		(void)snprintf(number, sizeof(number), "%lu", (unsigned long)view->asking_count);
		(void)kl_tr_format(body, VIEW_QUESTION_BODY, pattern, number, (const char *)NULL);
		*agree = kl_tr("Disconnect Anyway");
		return 1;
	case RF_VIEW_ASKS_NOTHING:
	default:
		break;
	}

	/* Succeeded: no words. */
	return 0;
}

/*
 * Keeps the server chosen in step with the list: the first one when none is
 * chosen, the next in the order when the chosen one left it.  A form keeps
 * what it was opened for.
 */
static void
view_follow(
	struct rf_view *view,
	struct rf_client *client)
{
	const struct rf_client_server *servers;
	const struct rf_client_server *server;
	size_t count;

	/* The form's choice stands while it is open. */
	if (view->form_open != VIEW_FORM_NONE)
		return;

	/* The one chosen, while it is there; a new one is waited for. */
	servers = rf_client_servers(client, &count);
	if (view->chosen[0] != '\0') {
		server = view_find(client, view->chosen);
		if (server != NULL) {
			view->chosen_seen = 1;
			(void)snprintf(view->chosen_name, sizeof(view->chosen_name), "%s", server->entry.name);
			return;
		}
		if (!view->chosen_seen)
			return;
		server = view_after(servers, count, view->chosen_name, view->chosen);
	} else {
		server = view_after(servers, count, "", "");
	}

	/* No server at all: nothing is chosen, and a narrow window shows the list. */
	if (server == NULL) {
		view->chosen[0] = '\0';
		view->chosen_name[0] = '\0';
		view->chosen_seen = 0;
		view->detail_shown = 0;
		return;
	}
	memcpy(view->chosen, server->entry.id, sizeof(view->chosen));
	(void)snprintf(view->chosen_name, sizeof(view->chosen_name), "%s", server->entry.name);
	view->chosen_seen = 1;
}

/* Finds the server of an id, or NULL. */
static const struct rf_client_server *
view_find(
	struct rf_client *client,
	const char *id)
{
	const struct rf_client_server *servers;
	size_t count;
	size_t index;
	int same;

	/* Every one the client knows. */
	servers = rf_client_servers(client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(servers[index].entry.id, id);
		if (same == 0)
			return &servers[index];
	}

	/* Succeeded: none has it. */
	return NULL;
}

/*
 * Gives the server that comes first after a name and id in the order of the
 * names, else the last one; NULL when there is none.
 */
static const struct rf_client_server *
view_after(
	const struct rf_client_server *servers,
	size_t count,
	const char *name,
	const char *id)
{
	const struct rf_client_server *next;
	const struct rf_client_server *last;
	const struct rf_client_server *one;
	size_t index;
	int order;

	/* The least of those after, and the greatest of all. */
	next = NULL;
	last = NULL;
	for (index = 0U; index < count; index++) {
		one = &servers[index];
		if (last == NULL) {
			last = one;
		} else {
			order = view_order(one->entry.name, one->entry.id, last->entry.name, last->entry.id);
			if (order > 0)
				last = one;
		}

		/* Only those after the place asked for. */
		order = view_order(one->entry.name, one->entry.id, name, id);
		if (order <= 0)
			continue;
		if (next == NULL) {
			next = one;
			continue;
		}
		order = view_order(one->entry.name, one->entry.id, next->entry.name, next->entry.id);
		if (order < 0)
			next = one;
	}

	/* The next one when there is one. */
	if (next != NULL)
		return next;

	/* Succeeded: the one before, or none. */
	return last;
}

/* Orders two servers by name without regard to case, then by id. */
static int
view_order(
	const char *first_name,
	const char *first_id,
	const char *second_name,
	const char *second_id)
{
	int order;

	/* The names decide. */
	order = strcasecmp(first_name, second_name);
	if (order != 0)
		return order;

	/* Succeeded: equal names go by id. */
	order = strcmp(first_id, second_id);
	return order;
}

/* Finds the server that waits for the user: a question first, else a failure; NULL for none. */
static const struct rf_client_server *
view_waiting(
	struct rf_client *client)
{
	const struct rf_client_server *servers;
	const struct rf_client_question *questions;
	const struct rf_client_server *failed;
	const struct rf_client_server *asking;
	size_t count;
	size_t question_count;
	size_t index;
	size_t number;
	int same;
	int order;
	int waits;

	/* The first in the order of each kind. */
	servers = rf_client_servers(client, &count);
	questions = rf_client_questions(client, &question_count);
	failed = NULL;
	asking = NULL;
	for (index = 0U; index < count; index++) {
		/* A question of its connection, by its phase or by the questions held. */
		waits = 0;
		same = strcmp(servers[index].now.phase, "question");
		if (same == 0)
			waits = 1;
		for (number = 0U; number < question_count; number++) {
			same = strcmp(questions[number].id, servers[index].entry.id);
			if (same == 0)
				waits = 1;
		}
		if (waits) {
			order = -1;
			if (asking != NULL)
				order = view_order(servers[index].entry.name, servers[index].entry.id, asking->entry.name, asking->entry.id);
			if (order < 0)
				asking = &servers[index];
			continue;
		}

		/* A failure, unless the user gave the connection up. */
		same = strcmp(servers[index].now.phase, "failed");
		if (same != 0)
			continue;
		same = strcmp(servers[index].now.error, "canceled");
		if (same == 0)
			continue;
		order = -1;
		if (failed != NULL)
			order = view_order(servers[index].entry.name, servers[index].entry.id, failed->entry.name, failed->entry.id);
		if (order < 0)
			failed = &servers[index];
	}

	/* A question before a failure. */
	if (asking != NULL)
		return asking;

	/* Succeeded: the failure, or none. */
	return failed;
}

/* Goes somewhere, asking first when a form with changes would be left. */
static void
view_go(
	struct rf_view *view,
	enum view_target target,
	const char *id)
{
	int may;
	int same;

	/* The row of the server being changed, and the new one's row, keep their form. */
	same = strcmp(view->chosen, id);
	if (target == VIEW_TO_SERVER && view->form_open == VIEW_FORM_EDIT && same == 0) {
		view->detail_shown = 1;
		view->stale = 1;
		return;
	}
	if (target == VIEW_TO_NEW && view->form_open == VIEW_FORM_NEW) {
		view->detail_shown = 1;
		view->stale = 1;
		return;
	}

	/* A form with changes asks; where the user was going is kept. */
	if (view->form_open != VIEW_FORM_NONE) {
		may = rf_form_leave(view->form);
		if (!may) {
			view->leaving = target;
			(void)snprintf(view->leaving_id, sizeof(view->leaving_id), "%s", id);
			view->stale = 1;
			return;
		}
	}
	view_apply(view, target, id);
}

/* Goes somewhere, letting go of the form. */
static void
view_apply(
	struct rf_view *view,
	enum view_target target,
	const char *id)
{
	enum view_form left_form;
	char wanted[RF_SERVER_ID_SIZE];
	int same;

	/* The id before the form's state is reset, as it may be the one kept. */
	(void)snprintf(wanted, sizeof(wanted), "%s", id);
	left_form = view->form_open;
	if (left_form != VIEW_FORM_NONE)
		view_close_form(view);
	view->leaving = VIEW_TO_NOWHERE;
	view->stale = 1;

	/* Each place. */
	switch (target) {
	case VIEW_TO_SERVER:
		same = strcmp(view->chosen, wanted);
		if (same != 0) {
			memcpy(view->chosen, wanted, sizeof(view->chosen));
			view->chosen_name[0] = '\0';
			view->chosen_seen = 0;
		}
		view->detail_shown = 1;
		break;
	case VIEW_TO_NEW:
		rf_form_show(view->form, NULL);
		view->form_open = VIEW_FORM_NEW;
		view->detail_shown = 1;
		break;
	case VIEW_TO_BACK:
		/* A changed server's form goes back to its details; everything else back to the list. */
		if (left_form != VIEW_FORM_EDIT)
			view->detail_shown = 0;
		break;
	case VIEW_TO_CLOSE:
		view->left = 1;
		break;
	case VIEW_TO_NOWHERE:
		break;
	}
}

/* Closes the form, wiping what was typed. */
static void
view_close_form(
	struct rf_view *view)
{
	/* The password goes with it. */
	rf_form_wipe(view->form);
	view->form_open = VIEW_FORM_NONE;
}

/* Makes the choice of a row activated: open a connected server, else connect. */
static void
view_activate(
	const struct rf_client_server *server,
	struct rf_view_wish *wish)
{
	int same;

	/* A server that is not in the list yet has nothing to do. */
	if (server == NULL)
		return;

	/* A connected one is opened in Files. */
	wish->action = RF_VIEW_CONNECT;
	same = strcmp(server->now.phase, "connected");
	if (same == 0)
		wish->action = RF_VIEW_OPEN;
	memcpy(wish->id, server->entry.id, sizeof(wish->id));
}

/* Takes back the line of trouble of the server a new choice is about. */
static void
view_heard(
	struct rf_view *view,
	const struct rf_view_wish *wish)
{
	const char *id;
	int same;

	/* Nothing chosen. */
	if (wish->action == RF_VIEW_NOTHING)
		return;

	/* The switches name their server in the registration. */
	id = wish->id;
	if (id[0] == '\0')
		id = wish->entry.id;
	same = strcmp(view->trouble_id, id);
	if (same == 0) {
		view->trouble_id[0] = '\0';
		view->trouble[0] = '\0';
	}
}

/*
 * Gives the question the card shows: a test's while the form is open, else the
 * chosen server's; NULL when none waits.  A certificate is never shown.
 */
static const struct rf_client_question *
view_asked(
	const struct rf_view *view,
	struct rf_client *client)
{
	const struct rf_client_question *questions;
	const char *wanted;
	size_t count;
	size_t index;
	size_t answered;
	int same;
	int seen;

	/* A test's questions have no id. */
	wanted = view->chosen;
	if (view->form_open != VIEW_FORM_NONE)
		wanted = "";
	else if (view->chosen[0] == '\0')
		return NULL;

	/* The first one of that place not answered yet. */
	questions = rf_client_questions(client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(questions[index].id, wanted);
		if (same != 0 || questions[index].kind == RF_ASK_CERTIFICATE)
			continue;
		seen = 0;
		for (answered = 0U; answered < VIEW_ANSWERED; answered++) {
			if (view->answered[answered] == questions[index].number)
				seen = 1;
		}
		if (!seen)
			return &questions[index];
	}

	/* Succeeded: nothing to ask. */
	return NULL;
}

/*
 * Says to stop the form's Connect when the form open at the start was closed
 * or replaced; in the next call when this one says something else.
 */
static void
view_stop(
	struct rf_view *view,
	enum view_form before,
	struct rf_view_wish *wish)
{
	if (before != VIEW_FORM_NONE && view->form_open != before)
		view->stopping = 1;
	if (!view->stopping || wish->action != RF_VIEW_NOTHING)
		return;
	wish->action = RF_VIEW_FORM_STOP;
	view->stopping = 0;
}
