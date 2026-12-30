/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The question about a page that does not respond, as other browsers ask
 * it: when a task of the page's scripts has run for ten seconds
 * (unresponsive.c's rule over browser_view_script_busy), a card in the
 * middle of the window says so and offers Wait (the main button: Enter
 * and Esc choose it too) and Stop script (browser_view_stop_script, which
 * ends that task and leaves the page).  A task that ends takes its card
 * away; Wait asks again after ten seconds more of the same task.
 *
 * Everything here is the window's thread's and none of it is the view's
 * work: the card is drawn with libkeiland's canvas, text and widgets into
 * memory of its own, which the drawing thread copies over the page's
 * frame (shell_render_overlay).  While the card shows, the pointer's input
 * over the content goes to it (the rest is dropped, as under a dialog) and
 * the keys but Enter and Esc to the shell's shortcuts only; the titlebar,
 * the window's size and the drawing go on.  Fingers are the card's as well
 * (shell_prompt_touch): the first one presses, moves and lifts as the
 * pointer's button, the rest is dropped, and the fingers the page had when the card
 * came are taken away (shell_prompt_take_fingers).
 *
 * The words are English keys of libkeiland's translations (domain
 * "browser"), read in the desktop's language; where the translations are
 * not there (Windows) the English shows.
 *
 * The same card is the About card of the menu's Help (shell_prompt_about):
 * the lines about the program (about.c), in English as the menu is, with
 * one button, OK, which Enter and Esc choose too.  It takes the input as the
 * question does.  The question comes first: the About card does not open
 * while it shows, and gives its place to it when a page stops responding.
 *
 * The same card asks whether a page's script may read the clipboard
 * (shell_prompt_clipboard), with Allow (the main button) and Block.  It
 * names the page's host and not its title, which the page chooses.  Enter
 * chooses nothing on it, so that one typed at the page does not allow; Esc
 * closes it with no answer; a press before the card was in the window for
 * half a second is not taken.
 * The answer is told exactly once as the card goes, however it goes; one that
 * goes for another tab, question or window was not closed by the person.
 *
 * The same card asks, of a reload of a page a form's POST brought, whether to
 * send the form again (shell_prompt_resubmit), with the keys and the guard of
 * the clipboard card.  It answers the view itself as it goes: sent again only
 * for its main button.  One the view takes back goes with no answer.
 *
 * And it asks, of a program about to end with downloads still going, whether
 * to stop them (shell_prompt_quit), with Keep Browsing (the main button,
 * which Enter and Esc choose) and Quit.  It takes the place of any other card.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The domain of the browser's translations. */
#define PROMPT_DOMAIN		"browser"

/* The card's widest, narrowest, and its room from the window's sides, in units (pixels at 100 %). */
#define PROMPT_WIDTH_MAX	460
#define PROMPT_WIDTH_MIN	200
#define PROMPT_MARGIN		16

/* The card's padding, the gap between its parts, and the room between its buttons. */
#define PROMPT_PAD		20
#define PROMPT_GAP		10
#define PROMPT_BUTTON_GAP	8

/* The same padding, above and below, and gap in a window too low for them. */
#define PROMPT_LOW_PAD		8
#define PROMPT_LOW_GAP		2

/* The title's and the explanation's sizes, the explanation's line and its most lines. */
#define PROMPT_TITLE_PX		17U
#define PROMPT_BODY_PX		14U
#define PROMPT_BODY_LINE	20
#define PROMPT_LINES		4

/* The most lines of the resubmit card's explanation, which is longer: a narrow card's words take more than the others'. */
#define PROMPT_RESUBMIT_LINES	8

/* The ids of the card's buttons for libkeiland's widgets. */
#define PROMPT_ID_WAIT		1U
#define PROMPT_ID_STOP		2U

/* How soon a card whose buttons still move is drawn again, in milliseconds. */
#define PROMPT_MOVING_MS	16

/* The longest page's name the explanation takes, in bytes. */
#define PROMPT_NAME_MAX		96U

/* The most lines the clipboard card's title takes, which names a host: the narrowest card's words take three in some languages. */
#define PROMPT_TITLE_LINES	4

/* How long after the first frame with the clipboard card a press on it is not taken, in milliseconds. */
#define PROMPT_ASK_GUARD_MS	500U

/* The texts of the card, in English, which are the translations' keys (locale/browser.keys lists them). */
enum prompt_text {
	PROMPT_TEXT_TITLE,
	PROMPT_TEXT_BODY,
	PROMPT_TEXT_WAIT,
	PROMPT_TEXT_STOP,
	PROMPT_TEXT_THIS_PAGE,
	PROMPT_TEXT_CLIPBOARD_TITLE,
	PROMPT_TEXT_CLIPBOARD_BODY,
	PROMPT_TEXT_ALLOW,
	PROMPT_TEXT_BLOCK,
	PROMPT_TEXT_RESUBMIT_TITLE,
	PROMPT_TEXT_RESUBMIT_BODY,
	PROMPT_TEXT_SEND_AGAIN,
	PROMPT_TEXT_CANCEL,
	PROMPT_TEXT_QUIT_TITLE,
	PROMPT_TEXT_QUIT_BODY,
	PROMPT_TEXT_KEEP_BROWSING,
	PROMPT_TEXT_QUIT,
	PROMPT_TEXT_BOOKMARK_ADDED,
	PROMPT_TEXT_BOOKMARK_KNOWN,
	PROMPT_TEXT_BOOKMARK_FAILED,
	PROMPT_TEXT_DONE,
	PROMPT_TEXT_REMOVE,
	PROMPT_TEXTS
};

/* The English of each text of the card ({1} the page's name or host, {2} the seconds). */
static const char *const prompt_english[PROMPT_TEXTS] = {
	"This page isn't responding",
	"A script on {1} has been running for {2} seconds. You can wait for it or stop it.",
	"Wait",
	"Stop script",
	"this page",
	"{1} wants to read your clipboard",
	"Copied text and images will be given to this site.",
	"Allow",
	"Block",
	"Send the form again?",
	"This page is the answer to a form you sent. Loading it again sends the form again, which may repeat what it did.",
	"Send again",
	"Cancel",
	"Downloads are still going",
	"If you quit now, they will be stopped.",
	"Keep Browsing",
	"Quit",
	"Bookmark added",
	"Already a bookmark",
	"The bookmark could not be saved.",
	"Done",
	"Remove"
};

/* What a drawing of the card says was chosen: nothing, its main button (Wait, OK, Allow, Send again, Keep Browsing, Done) or the other (Stop script, Block, Cancel, Quit, Remove). */
enum prompt_choice {
	PROMPT_NONE,
	PROMPT_WAIT,
	PROMPT_STOP
};

static void prompt_show(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, uint32_t milliseconds,
    uint32_t waited, uint64_t now_ms);
static void prompt_hide(struct shell_prompt *prompt, struct shell_render *render, const char *reason);
static void prompt_answer(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, enum prompt_choice choice);
static void prompt_compose(struct shell_prompt *prompt);
static void prompt_layout(struct shell_prompt *prompt);
static int prompt_fit_low(struct shell_prompt *prompt, int title_height, int window_height);
static void prompt_fit_title(struct shell_prompt *prompt, int width, int most);
static int prompt_title_fits(struct shell_prompt *prompt, int width, int most);
static size_t prompt_name_end(const char *name, size_t offset, char *end, size_t size);
static enum prompt_choice prompt_draw(struct shell_prompt *prompt, struct shell_render *render, uint64_t now_ms);
static void prompt_about_line(const struct shell_prompt *prompt);
static void prompt_finger(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, int type, int pressed,
    uint64_t now_ms);
static void prompt_finger_let_go(struct shell_prompt *prompt, struct browser_view *view, struct shell_render *render, uint64_t now_ms);
static void prompt_name(struct browser_view *view, char *name, size_t size);
static void prompt_host_name(struct browser_view *view, char *name, size_t size);
static size_t prompt_host(const char *url, const char **host);
static const char *prompt_tr(enum prompt_text text);
static int prompt_inside(const struct shell_prompt *prompt, int x, int y);
static int prompt_asks(enum shell_prompt_kind kind);
static int prompt_one_button(const struct shell_prompt *prompt);
static int prompt_ask(struct shell_prompt *prompt, struct shell_render *render, enum shell_prompt_kind kind,
    void (*asked)(void *context, int error), void *context, uint64_t now_ms);
static void prompt_resubmit_asked(void *context, int error);
static int prompt_pixels(const struct shell_prompt *prompt, int units);
static void prompt_pixel_rect(const struct shell_prompt *prompt, const struct kl_rect *units, struct kl_rect *pixels);
static double prompt_unit_of(const struct shell_prompt *prompt, int pixels);

/*
 * Reads the browser's translations in a language ("en", "ja", ...; NULL
 * for English), which every window's question words its card in.
 */
void
shell_prompt_catalogs(
	const char *language)
{
	int error;

	/* The catalogs; English needs none, and a system without them keeps the English. */
	if (language == NULL)
		language = "en";
	error = kl_tr_open(PROMPT_DOMAIN, language);
	if (error != 0 && error != ENOTSUP) {
		printf("ZBROWSER ERROR prompt-language language=%s error=%d\n", language, error);
		fflush(stdout);
	}
}

/*
 * Makes the question ready: the widgets' input and the text in the fonts
 * the pages use (or the bundled data's); its words are in the catalogs
 * read last (shell_prompt_catalogs).  Without a font the question is never
 * shown (a line says so).
 */
void
shell_prompt_open(
	struct shell_prompt *prompt,
	const struct browser_fonts *fonts)
{
	char directory[1024];
	char primary[1100];
	char fallback[1100];
	const char *sans;
	const char *other;
	int error;

	/* Nothing shows, no task is watched. */
	memset(prompt, 0, sizeof(*prompt));
	shell_unresponsive_init(&prompt->rule);

	/* The fonts: the pages' sans and fallback, or the bundled data's. */
	sans = NULL;
	other = NULL;
	if (fonts != NULL) {
		sans = fonts->sans;
		other = fonts->fallback;
	}
	if (sans == NULL) {
		error = kl_data_directory(directory, sizeof(directory));
		if (error == 0) {
			(void)snprintf(primary, sizeof(primary), "%s/fonts/keiland.ttf", directory);
			(void)snprintf(fallback, sizeof(fallback), "%s/fonts/keiland-fallback.ttf", directory);
			sans = primary;
			if (other == NULL)
				other = fallback;
		}
	}

	/* The text the card is written in. */
	error = ENOENT;
	if (sans != NULL)
		error = kl_text_open(&prompt->text, sans, other);
	if (error != 0) {
		printf("ZBROWSER ERROR prompt-font error=%d\n", error);
		fflush(stdout);
		return;
	}
	prompt->text_open = 1;

	/* The widgets' input. */
	prompt->ui = kl_ui_create();
	if (prompt->ui == NULL) {
		printf("ZBROWSER ERROR prompt-ui error=%d\n", ENOMEM);
		fflush(stdout);
		return;
	}
}

/*
 * Looks at the page's running task and at the input that waits for it, on
 * the window's thread: shows the question when the task has run long
 * enough while an input waits unanswered, takes it away when the task
 * ended or the input was answered, and draws a card whose buttons still
 * move.  Returns in how many milliseconds to look again (-1: no need).
 */
int
shell_prompt_round(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	uint64_t now_ms)
{
	enum shell_unresponsive_change change;
	enum prompt_choice choice;
	uint32_t milliseconds;
	uint32_t waited;
	uint32_t task;
	int timeout;
	int waiting;
	int busy;

	/* A question that cannot be drawn is never asked. */
	if (prompt->ui == NULL)
		return -1;

	/* The task that runs now and the input that waits for the page, and what the rule makes of them. */
	busy = browser_view_script_busy(view, &task, &milliseconds);
	waiting = browser_view_input_waiting(view, &waited);
	change = shell_unresponsive_step(&prompt->rule, busy, task, milliseconds, waiting, &timeout);
	if (change == SHELL_UNRESPONSIVE_HIDE && prompt->kind == SHELL_PROMPT_PAGE)
		prompt_hide(prompt, render, "ended");
	if (change == SHELL_UNRESPONSIVE_HIDE_INPUT && prompt->kind == SHELL_PROMPT_PAGE)
		prompt_hide(prompt, render, "input-answered");
	if (change == SHELL_UNRESPONSIVE_SHOW) {
		/* The question takes the place of the card that shows: an older task's, the About card, or the clipboard card. */
		prompt_hide(prompt, render, "ended");
		prompt->task = task;
		prompt_show(prompt, view, render, milliseconds, waited, now_ms);
	}

	/* A card whose buttons still move (their light), drawn again soon. */
	if (prompt->shown && prompt->moving) {
		choice = prompt_draw(prompt, render, now_ms);
		if (choice != PROMPT_NONE)
			prompt_answer(prompt, view, render, choice);
		if (prompt->shown && prompt->moving && timeout > PROMPT_MOVING_MS)
			timeout = PROMPT_MOVING_MS;
	}

	/* Succeeded: when to look again. */
	return timeout;
}

/*
 * Takes an input of the window while a card shows: the pointer over the card
 * to its buttons (over the rest of the content it is dropped), and Enter and
 * Esc to Wait (the About card's OK, the bookmark card's Done); on an asking card (the clipboard's and
 * the resubmit's) Enter does nothing and Esc closes it.
 * Returns 1 when the input was the card's (taken or dropped), 0 when the
 * window goes on with it (a key the shell's shortcuts may take, the focus,
 * a later start's location).
 */
int
shell_prompt_input(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	const struct shell_event *event,
	uint64_t now_ms)
{
	enum prompt_choice choice;
	uint64_t shown_us;
	int changed;
	int pressed;
	int inside;
	int asks;

	/* No question, nothing taken. */
	if (!prompt->shown)
		return 0;

	/* Each kind of input. */
	changed = 0;
	choice = PROMPT_NONE;
	switch (event->type) {
	case SHELL_EVENT_MOTION:
	case SHELL_EVENT_BUTTON:
		/* The pointer over the card is the widgets', in the card's own place. */
		inside = prompt_inside(prompt, event->x, event->y);
		if (inside) {
			changed = kl_ui_pointer_motion(prompt->ui, prompt_unit_of(prompt, event->x - prompt->x),
			    prompt_unit_of(prompt, event->y - prompt->y));
		} else {
			changed = kl_ui_pointer_leave(prompt->ui);
		}

		/* A left button over the card presses or lets go of what is under it. */
		if (event->type == SHELL_EVENT_BUTTON && inside && event->button == SHELL_BUTTON_LEFT) {
			/* A press before an asking card was seen, or just after, may be one meant for the page. */
			shown_us = shell_render_card_us(render);
			asks = prompt_asks(prompt->kind);
			if (asks && event->pressed &&
			    (shown_us == 0U || now_ms < shown_us / 1000U + PROMPT_ASK_GUARD_MS))
				break;

			/* The widgets' press or release. */
			pressed = kl_ui_pointer_button(prompt->ui, event->pressed, now_ms * 1000U);
			if (pressed)
				changed = 1;
		}
		break;
	case SHELL_EVENT_LEAVE:
		/* The pointer left the window. */
		changed = kl_ui_pointer_leave(prompt->ui);
		break;
	case SHELL_EVENT_SCROLL:
	case SHELL_EVENT_TEXT_COMMIT:
	case SHELL_EVENT_TEXT_PREEDIT:
	case SHELL_EVENT_TEXT_DELETE:
		/* The page's other input is dropped while the card shows (as under a dialog). */
		break;
	case SHELL_EVENT_KEY:
		/* Enter and Esc choose Wait; the other keys go to the shell's shortcuts. */
		if (event->key != KL_KEY_ENTER && event->key != KL_KEY_ESC)
			return 0;
		asks = prompt_asks(prompt->kind);
		if (asks) {
			/* Enter chooses nothing; Esc closes with no answer. */
			if (event->key == KL_KEY_ESC && event->pressed) {
				prompt->asked_error = ECANCELED;
				prompt_hide(prompt, render, "closed");
			}
			break;
		}
		if (event->pressed)
			choice = PROMPT_WAIT;
		break;
	default:
		/* The focus and a later start's location are the window's. */
		return 0;
	}

	/* The card drawn again with the change, which tells what was clicked. */
	if (changed && choice == PROMPT_NONE)
		choice = prompt_draw(prompt, render, now_ms);
	if (choice != PROMPT_NONE)
		prompt_answer(prompt, view, render, choice);

	/* Succeeded: the input was the question's. */
	return 1;
}

/*
 * Takes over the fingers the page has when a card shows: they end as taken
 * away (the page is told pointercancel once, and a later lift taps nothing).
 */
void
shell_prompt_take_fingers(
	struct shell_prompt *prompt,
	struct shell_touch *touch)
{
	struct shell_touch_event cancel;

	/* Only a card takes them, and only fingers the gestures still follow or that wait for an answer. */
	if (!prompt->shown || (touch->followed == 0U && !touch->lifted))
		return;

	/* The same end as the compositor taking the fingers. */
	memset(&cancel, 0, sizeof(cancel));
	cancel.type = SHELL_TOUCH_CANCEL;
	cancel.id = -1;
	cancel.arrival = shell_touch_clock();
	shell_touch_event(touch, &cancel);
}

/*
 * Takes one touch input while a card shows: the first finger on it presses,
 * moves and lifts as the pointer's primary button does, so that a lift off
 * the button clicks nothing; other fingers and the touch pad's scrolling are
 * dropped, and a finger the compositor takes clicks nothing either.
 *
 * Returns 1 when the input was the card's (the page must not see it), 0 when
 * the fingers' round goes on with it: no card shows, or a touch pad's fingers
 * lift, which ends a scroll begun before the card.
 */
int
shell_prompt_touch(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	const struct shell_touch_event *event,
	uint64_t now_ms)
{
	int inside;

	/* No card, nothing taken. */
	if (!prompt->shown)
		return 0;

	/* Each kind of touch. */
	switch (event->type) {
	case SHELL_TOUCH_DOWN:
		/* Only the first finger presses. */
		if (prompt->finger_down)
			break;
		prompt->finger_down = 1;
		prompt->finger = event->id;
		prompt->finger_x = event->x;
		prompt->finger_y = event->y;
		prompt_finger(prompt, view, render, SHELL_EVENT_MOTION, 0, now_ms);
		prompt_finger(prompt, view, render, SHELL_EVENT_BUTTON, 1, now_ms);
		break;
	case SHELL_TOUCH_MOTION:
		/* The finger that presses moves the pointer. */
		if (!prompt->finger_down || event->id != prompt->finger)
			break;
		prompt->finger_x = event->x;
		prompt->finger_y = event->y;
		prompt_finger(prompt, view, render, SHELL_EVENT_MOTION, 0, now_ms);
		break;
	case SHELL_TOUCH_UP:
		/* The finger that presses lets go; the others were never the card's. */
		if (!prompt->finger_down || event->id != prompt->finger)
			break;
		prompt->finger_down = 0;

		/* A lift outside the card ends the press with no click. */
		inside = prompt_inside(prompt, (int)prompt->finger_x, (int)prompt->finger_y);
		if (!inside) {
			prompt_finger_let_go(prompt, view, render, now_ms);
			break;
		}

		/* On the card, the button under the finger is clicked when the press began on it. */
		prompt_finger(prompt, view, render, SHELL_EVENT_BUTTON, 0, now_ms);
		break;
	case SHELL_TOUCH_CANCEL:
		/* The compositor took the fingers: the press ends and nothing is clicked. */
		if (!prompt->finger_down)
			break;
		prompt->finger_down = 0;
		prompt_finger_let_go(prompt, view, render, now_ms);
		break;
	case SHELL_TOUCH_PAD_STOP:
		/* The touch pad's fingers lift: the scroller hears it, as it began before the card. */
		return 0;
	default:
		break;
	}

	/* Succeeded: the input was the card's. */
	return 1;
}

/*
 * Shows the About card in the window: what the program is, its version, the
 * commit it was built from and, where the system says, the system.  Nothing
 * happens while a card shows (the question comes first) or without a font.
 */
void
shell_prompt_about(
	struct shell_prompt *prompt,
	struct shell_render *render,
	uint64_t now_ms)
{
	/* A card that cannot be drawn is never shown, and one card shows at a time. */
	if (prompt->ui == NULL || prompt->shown)
		return;

	/* The lines about the program, the name as the title, and the one button. */
	prompt->kind = SHELL_PROMPT_ABOUT;
	prompt->about_count = shell_about_lines(prompt->about_lines);
	(void)snprintf(prompt->title, sizeof(prompt->title), "%s", prompt->about_lines[0]);
	(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", "OK");
	prompt_layout(prompt);

	/* The card, drawn with nothing under the pointer yet, and shown. */
	(void)kl_ui_pointer_leave(prompt->ui);
	prompt->shown = 1;
	(void)prompt_draw(prompt, render, now_ms);
	prompt_about_line(prompt);
}

/*
 * Asks in the card whether the page of a view may read the clipboard, naming
 * its host.  The About card gives its place; while the question about a page
 * that does not respond (or an earlier such card) shows, or without a font,
 * nothing is asked and EPERM is returned.  asked is called exactly once, with
 * context: 0 allowed, EACCES refused, ECANCELED when the person closed the
 * card, EPERM when it went for another reason (another tab came to the front,
 * say), which is no answer of theirs.
 *
 * Returns 0 when the card shows, or EPERM.
 */
int
shell_prompt_clipboard(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	void (*asked)(void *context, int error),
	void *context,
	uint64_t now_ms)
{
	struct kl_rect allow;
	struct kl_rect block;
	int error;

	/* The host the card names. */
	prompt_host_name(view, prompt->name, sizeof(prompt->name));

	/* The card, unless another has its place. */
	error = prompt_ask(prompt, render, SHELL_PROMPT_CLIPBOARD, asked, context, now_ms);
	if (error != 0)
		return error;

	/* The line the tests read: the card and its buttons in the window, in its pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &allow);
	prompt_pixel_rect(prompt, &prompt->stop, &block);
	printf("ZBROWSER ASK clipboard shown x=%d y=%d width=%d height=%d allow=%d,%d,%d,%d block=%d,%d,%d,%d\n", prompt->x,
	    prompt->y, prompt->pixel_width, prompt->pixel_height, prompt->x + allow.x, prompt->y + allow.y, allow.width, allow.height,
	    prompt->x + block.x, prompt->y + block.y, block.width, block.height);
	fflush(stdout);

	/* Succeeded: the person is asked. */
	return 0;
}

/*
 * Asks in the card whether to send again the form whose answer the view's
 * page is (browser_callbacks.resubmit, of the number id), and answers the view
 * as the card goes (browser_view_resubmit_answer): again only for Send again.
 * The view must live until the card goes (shell_prompt_switch as its tab
 * leaves).  The About card gives its place; while another card shows, or
 * without a font, nothing is asked and EPERM is returned.
 *
 * Returns 0 when the card shows, or EPERM.
 */
int
shell_prompt_resubmit(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	uint64_t id,
	uint64_t now_ms)
{
	struct kl_rect send;
	struct kl_rect cancel;
	int error;

	/* The card, unless another has its place. */
	error = prompt_ask(prompt, render, SHELL_PROMPT_RESUBMIT, prompt_resubmit_asked, prompt, now_ms);
	if (error != 0)
		return error;

	/* The view and the question its answer goes to. */
	prompt->resubmit_view = view;
	prompt->resubmit_id = id;

	/* The line the tests read: the card and its buttons in the window, in its pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &send);
	prompt_pixel_rect(prompt, &prompt->stop, &cancel);
	printf("ZBROWSER ASK resubmit shown x=%d y=%d width=%d height=%d again=%d,%d,%d,%d cancel=%d,%d,%d,%d\n", prompt->x,
	    prompt->y, prompt->pixel_width, prompt->pixel_height, prompt->x + send.x, prompt->y + send.y, send.width, send.height,
	    prompt->x + cancel.x, prompt->y + cancel.y, cancel.width, cancel.height);
	fflush(stdout);

	/* Succeeded: the person is asked. */
	return 0;
}

/*
 * Asks in the card whether to end the program with downloads still going:
 * Quit sets *quit, Keep Browsing (and Enter and Esc) only takes the card
 * away.  Any other card gives its place.  Without a font nothing is asked
 * and EPERM is returned.
 *
 * Returns 0 when the card shows, or EPERM.
 */
int
shell_prompt_quit(
	struct shell_prompt *prompt,
	struct shell_render *render,
	int *quit,
	uint64_t now_ms)
{
	struct kl_rect keep;
	struct kl_rect end;

	/* A card that cannot be drawn asks nothing. */
	if (prompt->ui == NULL)
		return EPERM;

	/* The card that shows gives its place (an asking card's asker hears that nobody answered). */
	prompt_hide(prompt, render, "replaced");

	/* The card's words and its place. */
	prompt->kind = SHELL_PROMPT_QUIT;
	prompt->quit = quit;
	prompt_compose(prompt);
	prompt_layout(prompt);

	/* The card, drawn with nothing under the pointer yet, and shown. */
	(void)kl_ui_pointer_leave(prompt->ui);
	prompt->shown = 1;
	(void)prompt_draw(prompt, render, now_ms);

	/* The line the tests read: the card and its buttons in the window, in its pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &keep);
	prompt_pixel_rect(prompt, &prompt->stop, &end);
	printf("ZBROWSER QUIT asked x=%d y=%d width=%d height=%d keep=%d,%d,%d,%d quit=%d,%d,%d,%d\n", prompt->x, prompt->y,
	    prompt->pixel_width, prompt->pixel_height, prompt->x + keep.x, prompt->y + keep.y, keep.width, keep.height,
	    prompt->x + end.x, prompt->y + end.y, end.width, end.height);
	fflush(stdout);

	/* Succeeded: the person is asked. */
	return 0;
}

/*
 * Takes away the resubmit card about a view (NULL: any view), while it shows:
 * with no answer when the view took its question back (withdrawn), and else
 * answering that the form is not sent again (the window goes).
 */
void
shell_prompt_resubmit_dismiss(
	struct shell_prompt *prompt,
	struct shell_render *render,
	const struct browser_view *view,
	int withdrawn)
{
	const char *reason;

	/* Only that card, about that view. */
	if (!prompt->shown || prompt->kind != SHELL_PROMPT_RESUBMIT)
		return;
	if (view != NULL && view != prompt->resubmit_view)
		return;

	/* A question taken back is not answered. */
	reason = "dismissed";
	if (withdrawn) {
		prompt->resubmit_id = 0;
		reason = "withdrawn";
	}
	prompt_hide(prompt, render, reason);
}

/*
 * Takes the clipboard card away, while it shows, with no answer (the read it
 * asked for was given up, or its window goes); other cards stay.
 */
void
shell_prompt_dismiss(
	struct shell_prompt *prompt,
	struct shell_render *render)
{
	/* Only the clipboard card. */
	if (!prompt->shown || prompt->kind != SHELL_PROMPT_CLIPBOARD)
		return;

	/* It goes; the answer says that there was none. */
	prompt_hide(prompt, render, "dismissed");
}

/*
 * Says in the card that the page of title was bookmarked (known: that it was
 * bookmarked already) with Done and Remove, or, with error, that it could not
 * be, with OK alone.  asked (NULL: nobody) is called once as the card goes,
 * with context: 0 for Done, Enter and Esc, EACCES for Remove, and EPERM when
 * the card went for another reason.  While another card than the About card
 * shows, or without a font, nothing is shown and EPERM is returned.
 *
 * Returns 0 when the card shows, or EPERM.
 */
int
shell_prompt_bookmark(
	struct shell_prompt *prompt,
	struct shell_render *render,
	const char *title,
	int known,
	int error,
	void (*asked)(void *context, int error),
	void *context,
	uint64_t now_ms)
{
	struct kl_rect done;
	struct kl_rect remove;
	int shown;

	/* Another card keeps its words. */
	if (prompt->shown && prompt->kind != SHELL_PROMPT_ABOUT)
		return EPERM;

	/* What the card says. */
	(void)snprintf(prompt->bookmark_title, sizeof(prompt->bookmark_title), "%s", title);
	prompt->bookmark_known = known;
	prompt->bookmark_failed = 0;
	if (error != 0)
		prompt->bookmark_failed = 1;

	/* The card, as an asking one is shown. */
	shown = prompt_ask(prompt, render, SHELL_PROMPT_BOOKMARK, asked, context, now_ms);
	if (shown != 0)
		return shown;

	/* The line the tests read: the card and its buttons in the window, in its pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &done);
	prompt_pixel_rect(prompt, &prompt->stop, &remove);
	printf("ZBROWSER ASK bookmark shown x=%d y=%d width=%d height=%d done=%d,%d,%d,%d remove=%d,%d,%d,%d\n", prompt->x,
	    prompt->y, prompt->pixel_width, prompt->pixel_height, prompt->x + done.x, prompt->y + done.y, done.width, done.height,
	    prompt->x + remove.x, prompt->y + remove.y, remove.width, remove.height);
	fflush(stdout);

	/* Succeeded: the card shows. */
	return 0;
}

/* Takes the bookmark card away, while it shows (the page it is about has gone). */
void
shell_prompt_bookmark_dismiss(
	struct shell_prompt *prompt,
	struct shell_render *render)
{
	/* Only that card. */
	if (!prompt->shown || prompt->kind != SHELL_PROMPT_BOOKMARK)
		return;

	/* It goes, and nothing is taken away. */
	prompt_hide(prompt, render, "dismissed");
}

/*
 * Places the card in the window's new size (pixels) at the window's scale
 * (96ths; the card is laid out in units, drawn at the scale), and draws it
 * again while it shows.
 */
void
shell_prompt_resize(
	struct shell_prompt *prompt,
	struct shell_render *render,
	uint32_t width,
	uint32_t height,
	unsigned scale,
	uint64_t now_ms)
{
	/* The size the card is placed in, and the scale it is drawn at. */
	prompt->window_width = width;
	prompt->window_height = height;
	prompt->scale = scale != 0U ? scale : KL_SCALE_BASE;
	if (prompt->ui != NULL)
		kl_ui_set_scale(prompt->ui, prompt->scale);
	if (!prompt->shown)
		return;

	/* The card laid out and drawn at it. */
	prompt_layout(prompt);
	(void)prompt_draw(prompt, render, now_ms);
}

/*
 * Draws the card again (the desktop's appearance changed), while it shows.
 */
void
shell_prompt_redraw(
	struct shell_prompt *prompt,
	struct shell_render *render,
	uint64_t now_ms)
{
	/* Nothing shows. */
	if (!prompt->shown)
		return;

	/* The card in the theme now. */
	(void)prompt_draw(prompt, render, now_ms);
}

/* Words a card that shows in the catalogs read last, after the desktop's language changed (none shows: nothing to do). */
void
shell_prompt_language(
	struct shell_prompt *prompt,
	struct shell_render *render)
{
	/* A question that shows, in the new words (the About card's words do not change). */
	if (render == NULL || !prompt->shown || prompt->kind == SHELL_PROMPT_ABOUT)
		return;
	prompt_compose(prompt);
	prompt_layout(prompt);
	(void)prompt_draw(prompt, render, shell_clock());
}

/*
 * The window shows another page from now on: a question about the page
 * before goes away (the About card and the question whether to quit stay),
 * and the rule starts over for the page shown next.
 */
void
shell_prompt_switch(
	struct shell_prompt *prompt,
	struct shell_render *render)
{
	/* The About card and the question whether to quit are not about a page. */
	if (prompt->kind == SHELL_PROMPT_ABOUT || prompt->kind == SHELL_PROMPT_QUIT)
		return;

	/* The question (or the clipboard card) and what the rule watched. */
	prompt_hide(prompt, render, "switched");
	shell_unresponsive_init(&prompt->rule);
}

/*
 * Releases the question (the drawing thread's copy of the card is the
 * drawing thread's).
 */
void
shell_prompt_close(
	struct shell_prompt *prompt)
{
	/* The widgets, the text and the card's memory. */
	if (prompt->ui != NULL)
		kl_ui_destroy(prompt->ui);
	if (prompt->text_open)
		kl_text_close(&prompt->text);
	free(prompt->pixels);

	/* Nothing is held any more. */
	memset(prompt, 0, sizeof(*prompt));
}

/*
 * Writes a pattern with its places {1} and {2} filled (as kl_tr_format, which
 * a system without the translations lacks).
 */
void
shell_text_fill(
	char *out,
	size_t size,
	const char *pattern,
	const char *first,
	const char *second)
{
	const char *with;
	size_t used;
	size_t length;

	/* Each byte of the pattern, or a place's string, while there is room (and one byte for the end). */
	used = 0U;
	while (*pattern != '\0' && used + 1U < size) {
		/* A place: its string, cut to the room left. */
		with = NULL;
		if (pattern[0] == '{' && pattern[1] == '1' && pattern[2] == '}')
			with = first;
		if (pattern[0] == '{' && pattern[1] == '2' && pattern[2] == '}')
			with = second;
		if (with != NULL) {
			length = strlen(with);
			if (length > size - 1U - used)
				length = size - 1U - used;
			memcpy(out + used, with, length);
			used += length;
			pattern += 3;
			continue;
		}

		/* A byte of the pattern. */
		out[used++] = *pattern++;
	}

	/* The end. */
	out[used] = '\0';
}

/* Shows the question for the task the rule watches, which has run so long. */
static void
prompt_show(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	uint32_t milliseconds,
	uint32_t waited,
	uint64_t now_ms)
{
	struct kl_rect wait;
	struct kl_rect stop;

	/* The page's name and the seconds, worded, and the card laid out. */
	prompt->seconds = milliseconds / 1000U;
	prompt->input_ms = waited;
	prompt_name(view, prompt->name, sizeof(prompt->name));
	prompt_compose(prompt);
	prompt_layout(prompt);

	/* The card, drawn with nothing under the pointer yet, and shown. */
	(void)kl_ui_pointer_leave(prompt->ui);
	prompt->shown = 1;
	(void)prompt_draw(prompt, render, now_ms);

	/* The line the tests read: the card and its buttons in the window, in its pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &wait);
	prompt_pixel_rect(prompt, &prompt->stop, &stop);
	printf("ZBROWSER PROMPT shown task=%u seconds=%u input_ms=%u x=%d y=%d width=%d height=%d wait=%d,%d,%d,%d stop=%d,%d,%d,%d\n",
	    (unsigned)prompt->task, (unsigned)prompt->seconds, (unsigned)prompt->input_ms, prompt->x, prompt->y, prompt->pixel_width,
	    prompt->pixel_height, prompt->x + wait.x, prompt->y + wait.y, wait.width, wait.height, prompt->x + stop.x, prompt->y + stop.y,
	    stop.width, stop.height);
	fflush(stdout);
}

/* Takes the card away, says why in the line the tests read, and gives an asking card's answer. */
static void
prompt_hide(
	struct shell_prompt *prompt,
	struct shell_render *render,
	const char *reason)
{
	void (*asked)(void *context, int error);
	enum shell_prompt_kind kind;
	const char *name;
	void *context;
	int error;
	int asks;

	/* The drawing thread draws the page alone again. */
	if (!prompt->shown)
		return;
	prompt->shown = 0;
	prompt->moving = 0;
	prompt->finger_down = 0;

	/* Nor a press a button of it holds: the next card's button under the pointer is not clicked by its release. */
	(void)kl_ui_pointer_cancel(prompt->ui);
	shell_render_overlay(render, NULL, 0U, 0U, SHELL_OVERLAY_MIDDLE);

	/* No card is of a kind any more. */
	kind = prompt->kind;
	prompt->kind = SHELL_PROMPT_PAGE;

	/* The About card's line. */
	if (kind == SHELL_PROMPT_ABOUT) {
		printf("ZBROWSER ABOUT hidden reason=%s\n", reason);
		fflush(stdout);
		return;
	}

	/* The line of the question whether to quit. */
	if (kind == SHELL_PROMPT_QUIT) {
		printf("ZBROWSER QUIT hidden reason=%s\n", reason);
		fflush(stdout);
		return;
	}

	/* The bookmark card's line, and whether its bookmark is taken away. */
	if (kind == SHELL_PROMPT_BOOKMARK) {
		printf("ZBROWSER ASK bookmark hidden reason=%s\n", reason);
		fflush(stdout);
		asked = prompt->asked;
		context = prompt->asked_context;
		error = prompt->asked_error;
		prompt->asked = NULL;
		prompt->asked_context = NULL;
		if (asked != NULL)
			asked(context, error);
		return;
	}

	/* An asking card's line, and its answer last: what the answer does may show another card. */
	asks = prompt_asks(kind);
	if (asks) {
		name = "clipboard";
		if (kind == SHELL_PROMPT_RESUBMIT)
			name = "resubmit";
		printf("ZBROWSER ASK %s hidden reason=%s\n", name, reason);
		fflush(stdout);
		asked = prompt->asked;
		context = prompt->asked_context;
		error = prompt->asked_error;
		prompt->asked = NULL;
		prompt->asked_context = NULL;
		if (error == EPERM)
			prompt->giving_way = 1;
		if (asked != NULL)
			asked(context, error);
		prompt->giving_way = 0;
		return;
	}

	/* The line. */
	printf("ZBROWSER PROMPT hidden task=%u reason=%s\n", (unsigned)prompt->task, reason);
	fflush(stdout);
}

/* Whether the card has its main button alone: the About card's OK, and the OK of a bookmark that was not saved. */
static int
prompt_one_button(
	const struct shell_prompt *prompt)
{
	/* The About card. */
	if (prompt->kind == SHELL_PROMPT_ABOUT)
		return 1;

	/* A bookmark that could not be written has nothing to take away. */
	if (prompt->kind == SHELL_PROMPT_BOOKMARK && prompt->bookmark_failed)
		return 1;

	/* Succeeded: it has two. */
	return 0;
}

/* Carries out the button chosen: Wait asks again later, Stop script ends the task; either takes the card away. */
static void
prompt_answer(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	enum prompt_choice choice)
{
	uint32_t milliseconds;
	uint32_t task;
	int busy;
	int error;
	int asks;

	/* The About card's button only takes it away: no task and no rule are about it. */
	if (prompt->kind == SHELL_PROMPT_ABOUT) {
		prompt_hide(prompt, render, "answered");
		return;
	}

	/* The question whether to quit: Quit says so, Keep Browsing only takes the card away. */
	if (prompt->kind == SHELL_PROMPT_QUIT) {
		if (choice == PROMPT_STOP && prompt->quit != NULL)
			*prompt->quit = 1;
		prompt_hide(prompt, render, "answered");
		return;
	}

	/* An asking card's button, or the bookmark card's: the answer goes with the card. */
	asks = prompt_asks(prompt->kind);
	if (asks || prompt->kind == SHELL_PROMPT_BOOKMARK) {
		if (choice == PROMPT_STOP) {
			prompt->asked_error = EACCES;
		} else {
			prompt->asked_error = 0;
		}
		prompt_hide(prompt, render, "answered");
		return;
	}

	/* How long the task has run now (another task, or none: the rule starts again at the next look). */
	busy = browser_view_script_busy(view, &task, &milliseconds);
	if (!busy || task != prompt->task)
		milliseconds = 0U;

	/* Stop script: the task asked to end (the page stays). */
	if (choice == PROMPT_STOP) {
		error = browser_view_stop_script(view, prompt->task);
		printf("ZBROWSER PROMPT stop task=%u error=%d\n", (unsigned)prompt->task, error);
		fflush(stdout);
	} else {
		printf("ZBROWSER PROMPT wait task=%u\n", (unsigned)prompt->task);
		fflush(stdout);
	}

	/* The card goes; a task that goes on is asked about again later. */
	shell_unresponsive_answer(&prompt->rule, milliseconds);
	prompt_hide(prompt, render, "answered");
}

/* Words the card's title, explanation and buttons in the language read. */
static void
prompt_compose(
	struct shell_prompt *prompt)
{
	enum prompt_text text;
	char seconds[16];
	const char *name;

	/* The explanation, with the page's name (this page, when it has none) and the seconds. */
	name = prompt->name;
	if (name[0] == '\0')
		name = prompt_tr(PROMPT_TEXT_THIS_PAGE);

	/* The words of the question whether to quit. */
	if (prompt->kind == SHELL_PROMPT_QUIT) {
		(void)snprintf(prompt->title, sizeof(prompt->title), "%s", prompt_tr(PROMPT_TEXT_QUIT_TITLE));
		(void)snprintf(prompt->body, sizeof(prompt->body), "%s", prompt_tr(PROMPT_TEXT_QUIT_BODY));
		(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", prompt_tr(PROMPT_TEXT_KEEP_BROWSING));
		(void)snprintf(prompt->stop_label, sizeof(prompt->stop_label), "%s", prompt_tr(PROMPT_TEXT_QUIT));
		return;
	}

	/* The resubmit card's words. */
	if (prompt->kind == SHELL_PROMPT_RESUBMIT) {
		(void)snprintf(prompt->title, sizeof(prompt->title), "%s", prompt_tr(PROMPT_TEXT_RESUBMIT_TITLE));
		(void)snprintf(prompt->body, sizeof(prompt->body), "%s", prompt_tr(PROMPT_TEXT_RESUBMIT_BODY));
		(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", prompt_tr(PROMPT_TEXT_SEND_AGAIN));
		(void)snprintf(prompt->stop_label, sizeof(prompt->stop_label), "%s", prompt_tr(PROMPT_TEXT_CANCEL));
		return;
	}

	/* The bookmark card's words: what happened, and the page's title unless it could not be saved. */
	if (prompt->kind == SHELL_PROMPT_BOOKMARK) {
		text = PROMPT_TEXT_BOOKMARK_ADDED;
		if (prompt->bookmark_known)
			text = PROMPT_TEXT_BOOKMARK_KNOWN;
		if (prompt->bookmark_failed)
			text = PROMPT_TEXT_BOOKMARK_FAILED;
		(void)snprintf(prompt->title, sizeof(prompt->title), "%s", prompt_tr(text));
		prompt->body[0] = '\0';
		if (!prompt->bookmark_failed)
			(void)snprintf(prompt->body, sizeof(prompt->body), "%s", prompt->bookmark_title);
		(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", prompt_tr(PROMPT_TEXT_DONE));
		if (prompt->bookmark_failed)
			(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", "OK");
		(void)snprintf(prompt->stop_label, sizeof(prompt->stop_label), "%s", prompt_tr(PROMPT_TEXT_REMOVE));
		return;
	}

	/* The clipboard card's words, which name the host in the title. */
	if (prompt->kind == SHELL_PROMPT_CLIPBOARD) {
		shell_text_fill(prompt->title, sizeof(prompt->title), prompt_tr(PROMPT_TEXT_CLIPBOARD_TITLE), name, "");
		(void)snprintf(prompt->body, sizeof(prompt->body), "%s", prompt_tr(PROMPT_TEXT_CLIPBOARD_BODY));
		(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", prompt_tr(PROMPT_TEXT_ALLOW));
		(void)snprintf(prompt->stop_label, sizeof(prompt->stop_label), "%s", prompt_tr(PROMPT_TEXT_BLOCK));
		return;
	}
	(void)snprintf(seconds, sizeof(seconds), "%u", (unsigned)prompt->seconds);
	shell_text_fill(prompt->body, sizeof(prompt->body), prompt_tr(PROMPT_TEXT_BODY), name, seconds);

	/* The title and the buttons. */
	(void)snprintf(prompt->title, sizeof(prompt->title), "%s", prompt_tr(PROMPT_TEXT_TITLE));
	(void)snprintf(prompt->wait_label, sizeof(prompt->wait_label), "%s", prompt_tr(PROMPT_TEXT_WAIT));
	(void)snprintf(prompt->stop_label, sizeof(prompt->stop_label), "%s", prompt_tr(PROMPT_TEXT_STOP));
}

/*
 * Lays the card out in the window: its size (in units) by its words, less of
 * them in a low window so that its buttons are in it, its place in the middle
 * (in the window's pixels), its buttons at its bottom right (in units).
 */
static void
prompt_layout(
	struct shell_prompt *prompt)
{
	struct kl_text_line title;
	const struct kl_theme *theme;
	struct kl_style style;
	size_t done;
	size_t length;
	int window_width;
	int window_height;
	int lines;
	int most;
	int width;
	int side;
	int spare;
	int one;

	/* The window's size in units. */
	window_width = (int)(((uint64_t)prompt->window_width * KL_SCALE_BASE) / prompt->scale);
	window_height = (int)(((uint64_t)prompt->window_height * KL_SCALE_BASE) / prompt->scale);

	/* The width: the most, within the window's sides. */
	width = PROMPT_WIDTH_MAX;
	if (width > window_width - 2 * PROMPT_MARGIN)
		width = window_width - 2 * PROMPT_MARGIN;
	if (width < PROMPT_WIDTH_MIN)
		width = PROMPT_WIDTH_MIN;

	/*
	 * The title is one line, cut where too long, but an asking card's and the bookmark card's, which take the lines they
	 * need: the clipboard's names a host, and the resubmit's explanation is longer too.
	 */
	prompt->title_lines = 1;
	most = PROMPT_LINES;
	if (prompt->kind == SHELL_PROMPT_CLIPBOARD)
		prompt_fit_title(prompt, width, PROMPT_TITLE_LINES);
	if (prompt->kind == SHELL_PROMPT_RESUBMIT) {
		most = PROMPT_RESUBMIT_LINES;
		lines = prompt_title_fits(prompt, width, PROMPT_TITLE_LINES);
		if (lines > 0)
			prompt->title_lines = lines;
	}

	/* The bookmark card's title, which says what happened. */
	if (prompt->kind == SHELL_PROMPT_BOOKMARK) {
		lines = prompt_title_fits(prompt, width, PROMPT_TITLE_LINES);
		if (lines > 0)
			prompt->title_lines = lines;
	}

	/* How many lines the explanation takes at that width; the About card's lines under its title are one each. */
	done = 0U;
	for (lines = 0; prompt->kind != SHELL_PROMPT_ABOUT && prompt->body[done] != '\0' && lines < most; lines++) {
		length = kl_text_break(&prompt->text, prompt->body + done, PROMPT_BODY_PX, 0, width - 2 * PROMPT_PAD);
		if (length == 0U)
			break;
		done += length;
		while (prompt->body[done] == ' ')
			done++;
	}
	if (prompt->kind == SHELL_PROMPT_ABOUT)
		lines = (int)prompt->about_count - 1;
	prompt->lines = lines;

	/* The height: the title, the lines and the buttons, padded, or what of them a low window holds. */
	theme = kl_theme_default();
	kl_text_metrics(&prompt->text, PROMPT_TITLE_PX, &title);
	prompt->width = width;
	prompt->pad = PROMPT_PAD;
	prompt->gap = PROMPT_GAP;
	prompt->height = prompt_fit_low(prompt, title.height, window_height);

	/* Its size in pixels, and its place in the middle of the window (the drawing thread puts it there in its frame too). */
	prompt->pixel_width = prompt_pixels(prompt, prompt->width);
	prompt->pixel_height = prompt_pixels(prompt, prompt->height);
	prompt->x = ((int)prompt->window_width - prompt->pixel_width) / 2;
	prompt->y = ((int)prompt->window_height - prompt->pixel_height) / 2;
	if (prompt->x < 0)
		prompt->x = 0;
	if (prompt->y < 0)
		prompt->y = 0;

	/* The buttons from the right: Wait (the About card's OK, the clipboard card's Allow), the main one, then Stop script (Block). */
	memset(&style, 0, sizeof(style));
	style.text = &prompt->text;
	style.theme = theme;
	prompt->wait.width = kl_button_width(&style, prompt->wait_label);
	prompt->wait.height = theme->control_height;
	prompt->stop.width = kl_button_width(&style, prompt->stop_label);
	prompt->stop.height = theme->control_height;

	/* The room beside them, less where a narrow card's two buttons leave less, and the second cut where they leave none. */
	side = PROMPT_PAD;
	spare = prompt->width - prompt->wait.width - PROMPT_BUTTON_GAP - prompt->stop.width;
	if (spare < 0) {
		prompt->stop.width += spare;
		spare = 0;
	}

	/* About, and a bookmark that was not saved, have the first alone. */
	one = prompt_one_button(prompt);
	if (!one && spare < 2 * side)
		side = spare / 2;

	/* Their places. */
	prompt->wait.x = prompt->width - side - prompt->wait.width;
	prompt->wait.y = prompt->height - prompt->pad - prompt->wait.height;
	prompt->stop.x = prompt->wait.x - PROMPT_BUTTON_GAP - prompt->stop.width;
	prompt->stop.y = prompt->wait.y;
}

/*
 * Leaves out of a card what a window of a height (units) has no room for,
 * and reports the card's height: the explanation goes first, whole, for a
 * part of a sentence says nothing (the About card's last lines, each one of
 * its own), then some of the room around the parts, then lines of the
 * clipboard card's title, which still names the host's end.
 */
static int
prompt_fit_low(
	struct shell_prompt *prompt,
	int title_height,
	int window_height)
{
	const struct kl_theme *theme;
	int height;

	/* The title, the explanation and the buttons, padded, with less at each turn until the window holds them. */
	theme = kl_theme_default();
	for (;;) {
		height = 2 * prompt->pad + prompt->title_lines * title_height + 3 * prompt->gap + prompt->lines * PROMPT_BODY_LINE +
		    theme->control_height;
		if (height <= window_height)
			break;

		/* The next thing to leave out, or nothing more. */
		if (prompt->lines > 0 && prompt->kind == SHELL_PROMPT_ABOUT) {
			prompt->lines--;
		} else if (prompt->lines > 0) {
			prompt->lines = 0;
		} else if (prompt->pad != PROMPT_LOW_PAD) {
			prompt->pad = PROMPT_LOW_PAD;
			prompt->gap = PROMPT_LOW_GAP;
		} else if (prompt->title_lines > 1 &&
		    (prompt->kind == SHELL_PROMPT_RESUBMIT || prompt->kind == SHELL_PROMPT_BOOKMARK)) {
			prompt->title_lines = 1;
		} else if (prompt->title_lines > 1) {
			prompt_fit_title(prompt, prompt->width, prompt->title_lines - 1);
		} else {
			break;
		}
	}

	/* Succeeded: the height it takes. */
	return height;
}

/*
 * Words the clipboard card's title for a card of a width: with the whole
 * host, or, where the title then takes more lines than it may (most), with
 * the host's start cut away, for its end says whose it is.  A card too
 * narrow for the words shows the host's end alone, on one line.
 */
static void
prompt_fit_title(
	struct shell_prompt *prompt,
	int width,
	int most)
{
	char end[PROMPT_NAME_MAX + 4U];
	const char *name;
	size_t offset;
	size_t shortest;
	size_t length;
	size_t whole;
	int lines;

	/* The host the card was asked with ("this page" where it has none). */
	name = prompt->name;
	if (name[0] == '\0')
		name = prompt_tr(PROMPT_TEXT_THIS_PAGE);

	/* The longest end of it that takes a line of its own, the shortest end the title is given. */
	offset = 0U;
	for (;;) {
		shortest = offset;
		offset = prompt_name_end(name, offset, end, sizeof(end));
		whole = strlen(end);
		length = kl_text_break(&prompt->text, end, PROMPT_TITLE_PX, 1, width - 2 * PROMPT_PAD);
		if (length >= whole || name[offset] == '\0')
			break;
	}

	/* The title with the name, or with a shorter end of it, until it takes no more lines than it may. */
	for (offset = 0U; offset <= shortest;) {
		offset = prompt_name_end(name, offset, end, sizeof(end));
		shell_text_fill(prompt->title, sizeof(prompt->title), prompt_tr(PROMPT_TEXT_CLIPBOARD_TITLE), end, "");
		lines = prompt_title_fits(prompt, width, most);
		if (lines > 0) {
			prompt->title_lines = lines;
			return;
		}
	}

	/* A card too narrow for the words: the name's end alone. */
	(void)prompt_name_end(name, shortest, end, sizeof(end));
	(void)snprintf(prompt->title, sizeof(prompt->title), "%s", end);
	prompt->title_lines = 1;
}

/* Reports how many lines the title takes in a card of a width, or 0 when it takes more than it may. */
static int
prompt_title_fits(
	struct shell_prompt *prompt,
	int width,
	int most)
{
	size_t done;
	size_t length;
	int lines;

	/* One line after another, as the card draws them. */
	done = 0U;
	for (lines = 0; prompt->title[done] != '\0' && lines < most; lines++) {
		length = kl_text_break(&prompt->text, prompt->title + done, PROMPT_TITLE_PX, 1, width - 2 * PROMPT_PAD);
		if (length == 0U)
			return 0;
		done += length;
		while (prompt->title[done] == ' ')
			done++;
	}

	/* Some of it left out. */
	if (prompt->title[done] != '\0')
		return 0;

	/* Succeeded: the lines it takes. */
	return lines;
}

/*
 * Writes a name from an offset, at the start of a character, after an
 * ellipsis where the start is cut; reports the offset of the next character.
 */
static size_t
prompt_name_end(
	const char *name,
	size_t offset,
	char *end,
	size_t size)
{
	const char *mark;

	/* The name, after an ellipsis when its start is left out. */
	mark = "";
	if (offset != 0U)
		mark = "\xe2\x80\xa6";
	(void)snprintf(end, size, "%s%s", mark, name + offset);

	/* Past the character at the offset. */
	if (name[offset] != '\0')
		offset++;
	while (((unsigned char)name[offset] & 0xc0U) == 0x80U)
		offset++;

	/* Succeeded: where the next end starts. */
	return offset;
}

/*
 * Draws the card into its memory and hands it to the drawing thread.
 * Reports the button the input since the last drawing clicked.
 */
static enum prompt_choice
prompt_draw(
	struct shell_prompt *prompt,
	struct shell_render *render,
	uint64_t now_ms)
{
	const struct kl_theme *theme;
	struct kl_text_line title;
	struct kl_text_line body;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_rect rect;
	struct kl_rect whole;
	enum prompt_choice choice;
	uint32_t *pixels;
	size_t count;
	size_t done;
	size_t length;
	int baseline;
	int clicked;
	int line;
	int top;
	int error;
	int one;

	/* Memory for the card at its size in pixels. */
	count = (size_t)prompt->pixel_width * (size_t)prompt->pixel_height;
	if (count > prompt->pixel_count) {
		pixels = realloc(prompt->pixels, count * sizeof(uint32_t));
		if (pixels == NULL) {
			printf("ZBROWSER ERROR prompt-draw error=%d\n", ENOMEM);
			fflush(stdout);
			return PROMPT_NONE;
		}
		prompt->pixels = pixels;
		prompt->pixel_count = count;
	}

	/* The canvas over it. */
	error = kl_canvas_init(&canvas, prompt->pixels, (size_t)prompt->pixel_width, prompt->pixel_width, prompt->pixel_height);
	if (error != 0) {
		printf("ZBROWSER ERROR prompt-draw error=%d\n", error);
		fflush(stdout);
		return PROMPT_NONE;
	}
	kl_canvas_set_scale(&canvas, prompt->scale);
	theme = kl_theme_default();
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = &prompt->text;
	style.theme = theme;

	/* The card: opaque (it is copied over the page, so every pixel of it, which the units may not cover to its edge), with its edge. */
	rect.x = 0;
	rect.y = 0;
	rect.width = prompt->pixel_width;
	rect.height = prompt->pixel_height;
	kl_canvas_logical(&canvas, &rect, &whole);
	kl_canvas_fill(&canvas, &whole, theme->panel | 0xff000000U);
	kl_canvas_round_border(&canvas, 0.5f, 0.5f, (float)prompt->width - 1.0f, (float)prompt->height - 1.0f, 0.0f, 1.0f,
	    theme->panel_edge);

	/* The title, bold, on its line under the padding. */
	kl_text_metrics(&prompt->text, PROMPT_TITLE_PX, &title);
	kl_text_metrics(&prompt->text, PROMPT_BODY_PX, &body);
	if (prompt->kind == SHELL_PROMPT_CLIPBOARD || prompt->title_lines > 1) {
		/* An asking card's title, broken into its lines. */
		done = 0U;
		for (line = 0; line < prompt->title_lines; line++) {
			length = kl_text_break(&prompt->text, prompt->title + done, PROMPT_TITLE_PX, 1, prompt->width - 2 * PROMPT_PAD);
			if (length == 0U)
				break;
			(void)kl_text_draw(&prompt->text, &canvas, PROMPT_PAD, prompt->pad + line * title.height + title.ascent, prompt->title + done,
			    length, PROMPT_TITLE_PX, 1, theme->text);
			done += length;
			while (prompt->title[done] == ' ')
				done++;
		}
	} else {
		(void)kl_text_draw_fit(&prompt->text, &canvas, PROMPT_PAD, prompt->pad + title.ascent, prompt->title, PROMPT_TITLE_PX, 1,
		    prompt->width - 2 * PROMPT_PAD, theme->text);
	}

	/* The explanation, broken into its lines under the title; the About card's lines are cut where they are too long. */
	done = 0U;
	top = prompt->pad + prompt->title_lines * title.height + prompt->gap;
	for (line = 0; line < prompt->lines; line++) {
		if (prompt->kind == SHELL_PROMPT_ABOUT) {
			baseline = top + line * PROMPT_BODY_LINE + (PROMPT_BODY_LINE - body.height) / 2 + body.ascent;
			(void)kl_text_draw_fit(&prompt->text, &canvas, PROMPT_PAD, baseline, prompt->about_lines[line + 1], PROMPT_BODY_PX, 0,
			    prompt->width - 2 * PROMPT_PAD, theme->text_secondary);
			continue;
		}
		length = kl_text_break(&prompt->text, prompt->body + done, PROMPT_BODY_PX, 0, prompt->width - 2 * PROMPT_PAD);
		if (length == 0U)
			break;
		baseline = top + line * PROMPT_BODY_LINE + (PROMPT_BODY_LINE - body.height) / 2 + body.ascent;
		(void)kl_text_draw(&prompt->text, &canvas, PROMPT_PAD, baseline, prompt->body + done, length, PROMPT_BODY_PX, 0,
		    theme->text_secondary);
		done += length;
		while (prompt->body[done] == ' ')
			done++;
	}

	/* The buttons, which tell what the input since the last drawing clicked. */
	choice = PROMPT_NONE;
	kl_ui_begin(prompt->ui, now_ms * 1000U);
	clicked = 0;
	one = prompt_one_button(prompt);
	if (!one)
		clicked = kl_button(prompt->ui, &style, PROMPT_ID_STOP, &prompt->stop, prompt->stop_label, 0U);
	if (clicked)
		choice = PROMPT_STOP;
	clicked = kl_button(prompt->ui, &style, PROMPT_ID_WAIT, &prompt->wait, prompt->wait_label, KL_BUTTON_PRIMARY);
	if (clicked)
		choice = PROMPT_WAIT;
	prompt->moving = kl_ui_end(prompt->ui, now_ms * 1000U);
	kl_canvas_release(&canvas);

	/* The card, to the drawing thread. */
	shell_render_overlay(render, prompt->pixels, (uint32_t)prompt->pixel_width, (uint32_t)prompt->pixel_height,
	    SHELL_OVERLAY_MIDDLE);

	/* Succeeded: what was clicked, if anything. */
	return choice;
}

/* Gives the card the pointer's input at the place of its finger: a move, the primary button, or the pointer's leave. */
static void
prompt_finger(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	int type,
	int pressed,
	uint64_t now_ms)
{
	struct shell_event event;

	/* The pointer's event at the finger's place. */
	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = (int)prompt->finger_x;
	event.y = (int)prompt->finger_y;
	event.button = SHELL_BUTTON_LEFT;
	event.pressed = pressed;
	(void)shell_prompt_input(prompt, view, render, &event, now_ms);
}

/* Ends the finger's press with no click: the button is released at the card's corner, where no widget is. */
static void
prompt_finger_let_go(
	struct shell_prompt *prompt,
	struct browser_view *view,
	struct shell_render *render,
	uint64_t now_ms)
{
	prompt->finger_x = (float)(prompt->x + 1);
	prompt->finger_y = (float)(prompt->y + 1);
	prompt_finger(prompt, view, render, SHELL_EVENT_BUTTON, 0, now_ms);
}

/* Writes the line the tests read of the About card: the card and its button in the window, in its pixels. */
static void
prompt_about_line(
	const struct shell_prompt *prompt)
{
	struct kl_rect ok;

	/* The card and OK, in the window's pixels. */
	prompt_pixel_rect(prompt, &prompt->wait, &ok);
	printf("ZBROWSER ABOUT shown x=%d y=%d width=%d height=%d ok=%d,%d,%d,%d\n", prompt->x, prompt->y, prompt->pixel_width, prompt->pixel_height,
	    prompt->x + ok.x, prompt->y + ok.y, ok.width, ok.height);
	fflush(stdout);
}

/* Writes the name of the view's page for the question: its title, or its host where it has no title of its own. */
static void
prompt_name(
	struct browser_view *view,
	char *name,
	size_t size)
{
	const char *title;
	const char *url;
	const char *host;
	size_t length;

	/* The title, when the page has one of its own (the view gives the location for a page without). */
	name[0] = '\0';
	title = browser_view_title(view);
	url = browser_view_url(view);
	if (title != NULL && title[0] != '\0' && (url == NULL || strcmp(title, url) != 0)) {
		(void)snprintf(name, size, "%s", title);
	} else if (url != NULL) {
		/* The host, or the whole location where there is none. */
		length = prompt_host(url, &host);
		if (length != 0U) {
			(void)snprintf(name, size, "%.*s", (int)length, host);
		} else {
			(void)snprintf(name, size, "%s", url);
		}
	}

	/* Cut to its longest, at the start of a character. */
	length = strlen(name);
	if (length <= PROMPT_NAME_MAX)
		return;
	length = PROMPT_NAME_MAX;
	while (length > 0U && ((unsigned char)name[length] & 0xc0U) == 0x80U)
		length--;
	name[length] = '\0';
}

/*
 * Writes the host of the view's page for the clipboard card, "" where it has
 * none.  A host too long for it keeps its end, which says whose it is.
 */
static void
prompt_host_name(
	struct browser_view *view,
	char *name,
	size_t size)
{
	const char *url;
	const char *host;
	size_t length;

	/* The host of the location shown (the title is the page's words, and names nothing). */
	name[0] = '\0';
	url = browser_view_url(view);
	if (url == NULL)
		return;
	length = prompt_host(url, &host);
	if (length == 0U)
		return;

	/* A short one, whole. */
	if (length <= PROMPT_NAME_MAX) {
		(void)snprintf(name, size, "%.*s", (int)length, host);
		return;
	}

	/* The end of a long one, from the start of a character, after an ellipsis (three bytes). */
	host += length - (PROMPT_NAME_MAX - 3U);
	length = PROMPT_NAME_MAX - 3U;
	while (length > 0U && ((unsigned char)*host & 0xc0U) == 0x80U) {
		host++;
		length--;
	}
	(void)snprintf(name, size, "\xe2\x80\xa6%.*s", (int)length, host);
}

/* Finds the host (with its port) of a location, between "//" and the path and after any user's "@"; reports its length, 0 for none. */
static size_t
prompt_host(
	const char *url,
	const char **host)
{
	const char *start;
	size_t length;
	size_t index;

	/* Without "//" there is no authority. */
	start = strstr(url, "://");
	if (start == NULL)
		return 0U;
	start += 3;
	length = strcspn(start, "/?#");

	/* What stands before the last "@" is a user's name, not the host. */
	for (index = length; index > 0U; index--) {
		if (start[index - 1U] == '@') {
			start += index;
			length -= index;
			break;
		}
	}

	/* Succeeded: the host and its length. */
	*host = start;
	return length;
}

/* Gives a text of the card in the language read (the English where there is no translation). */
static const char *
prompt_tr(
	enum prompt_text text)
{
	const char *translated;

	/* The catalog's text (none where the translations are not there). */
	translated = kl_tr(prompt_english[text]);
	if (translated == NULL)
		return prompt_english[text];

	/* Succeeded: the text. */
	return translated;
}

/* Reports whether a place of the window is on the card. */
static int
prompt_inside(
	const struct shell_prompt *prompt,
	int x,
	int y)
{
	/* Left of it, right of it, above, below. */
	if (x < prompt->x || x >= prompt->x + prompt->pixel_width)
		return 0;
	if (y < prompt->y || y >= prompt->y + prompt->pixel_height)
		return 0;

	/* Succeeded: on the card. */
	return 1;
}

/* Reports whether a card of a kind asks the person something its asked callback is told: a guarded press, Enter nothing, Esc close. */
static int
prompt_asks(
	enum shell_prompt_kind kind)
{
	/* The clipboard card and the resubmit card. */
	if (kind == SHELL_PROMPT_CLIPBOARD || kind == SHELL_PROMPT_RESUBMIT)
		return 1;

	/* Succeeded: it asks nothing. */
	return 0;
}

/*
 * Shows an asking card of a kind, whose words are of the name and kind set
 * now: asked is called exactly once with context as it goes.  Reports EPERM
 * where it cannot ask (no font, another card's place, a card giving way).
 */
static int
prompt_ask(
	struct shell_prompt *prompt,
	struct shell_render *render,
	enum shell_prompt_kind kind,
	void (*asked)(void *context, int error),
	void *context,
	uint64_t now_ms)
{
	/* A card that cannot be drawn asks nothing. */
	if (prompt->ui == NULL)
		return EPERM;

	/* The question about a page comes first, and one card asks at a time. */
	if (prompt->shown && prompt->kind != SHELL_PROMPT_ABOUT)
		return EPERM;

	/* A card that goes for something else is not followed by one its answer asks for. */
	if (prompt->giving_way)
		return EPERM;

	/* The About card gives its place. */
	prompt_hide(prompt, render, "replaced");

	/* Who waits for the answer, which is that nobody answered until a button is chosen or the card is closed. */
	prompt->kind = kind;
	prompt->asked = asked;
	prompt->asked_context = context;
	prompt->asked_error = EPERM;

	/* The card's words and its place. */
	prompt_compose(prompt);
	prompt_layout(prompt);

	/* The card, drawn with nothing under the pointer yet, and shown. */
	(void)kl_ui_pointer_leave(prompt->ui);
	prompt->shown = 1;
	(void)prompt_draw(prompt, render, now_ms);

	/* Succeeded: the card shows. */
	return 0;
}

/* Answers the view as the resubmit card goes: the form again only when Send again was chosen. */
static void
prompt_resubmit_asked(
	void *context,
	int error)
{
	struct shell_prompt *prompt;
	struct browser_view *view;
	uint64_t id;
	int again;

	/* The question the card was about, which it answers once. */
	prompt = context;
	view = prompt->resubmit_view;
	id = prompt->resubmit_id;
	prompt->resubmit_view = NULL;
	prompt->resubmit_id = 0;

	/* One the view took back. */
	if (id == 0)
		return;

	/* The answer (a lack of memory sends nothing, which a person can try again). */
	again = 0;
	if (error == 0)
		again = 1;
	error = browser_view_resubmit_answer(view, id, again);
	if (error != 0) {
		printf("ZBROWSER ERROR resubmit-answer error=%d\n", error);
		fflush(stdout);
	}
}

/* Turns a length in units into pixels at the card's scale, up to the next pixel. */
static int
prompt_pixels(
	const struct shell_prompt *prompt,
	int units)
{
	/* The scale over 96, the length covered. */
	return (int)(((int64_t)units * (int64_t)prompt->scale + KL_SCALE_BASE - 1) / KL_SCALE_BASE);
}

/* Turns a rectangle of the card in units into its pixels (the edges to the pixels they fall in). */
static void
prompt_pixel_rect(
	const struct shell_prompt *prompt,
	const struct kl_rect *units,
	struct kl_rect *pixels)
{
	int right;
	int bottom;

	/* The near edges down, the far edges up. */
	pixels->x = (int)(((int64_t)units->x * (int64_t)prompt->scale) / KL_SCALE_BASE);
	pixels->y = (int)(((int64_t)units->y * (int64_t)prompt->scale) / KL_SCALE_BASE);
	right = prompt_pixels(prompt, units->x + units->width);
	bottom = prompt_pixels(prompt, units->y + units->height);
	pixels->width = right - pixels->x;
	pixels->height = bottom - pixels->y;
}

/* Turns a distance in pixels into units at the card's scale (for the widgets' input). */
static double
prompt_unit_of(
	const struct shell_prompt *prompt,
	int pixels)
{
	/* 96 over the scale. */
	return (double)pixels * (double)KL_SCALE_BASE / (double)prompt->scale;
}
