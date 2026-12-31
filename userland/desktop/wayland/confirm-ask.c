/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dialog that confirms who the person is and takes their new PIN
 * (confirm-ask.h): when it opens and closes, what it takes of the input,
 * what it sends to the session manager, and where its parts are.
 *
 * A change readied by kwl_confirm_ask_begin shows nothing until the
 * manager's first word.  From then the form (confirm-form.c) says what each
 * step shows and takes, and what was typed stays in the form alone until it
 * is sent.  Every close goes through confirm_end, which wipes the form.
 *
 * The places are laid out when a frame is drawn, and a press is read
 * against the places of the last frame, which is what the person saw.
 */

#include "kwl.h"
#include "compose.h"
#include "confirm-ask.h"
#include "data.h"
#include "extras.h"
#include "glass.h"
#include "key-ask.h"
#include "popup.h"
#include "tablet.h"
#include "text-wrap.h"
#include "touch.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/wayland/typed-character.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How long the dialog takes no press after its first frame, opens for, and stays without a touch (milliseconds). */
#define CONFIRM_ARM_MS		500U
#define CONFIRM_OPEN_MS		200U
#define CONFIRM_IDLE_MS		60000U

/* How dark the dialog makes every display. */
#define CONFIRM_DARK		0.55f

/* The evdev codes the dialog takes apart from the characters, and the codes whose releases it keeps (up to KEY_MAX). */
#define CONFIRM_KEY_ESC		1U
#define CONFIRM_KEY_BACKSPACE	14U
#define CONFIRM_KEY_TAB		15U
#define CONFIRM_KEY_ENTER	28U
#define CONFIRM_KEY_KPENTER	96U
#define CONFIRM_KEY_UP		103U
#define CONFIRM_KEY_DOWN	108U
#define CONFIRM_KEYS		768U

/* The depressed modifiers in the seat's masks. */
#define CONFIRM_SHIFT		0x01U
#define CONFIRM_CONTROL		0x04U
#define CONFIRM_ALT		0x08U
#define CONFIRM_SUPER		0x40U

/* wl_seat's capability bits. */
#define CONFIRM_SEAT_KEYBOARD	2U
#define CONFIRM_SEAT_TOUCH	4U

/*
 * The card's widths (never closer to the screen's sides than half the gap),
 * its margins, the heights of its rows and the sizes of its parts, in
 * logical pixels.
 */
#define CONFIRM_WIDTH		380
#define CONFIRM_LOW_WIDTH	700
#define CONFIRM_LOW_SCREEN	480
#define CONFIRM_SCREEN_GAP	32
#define CONFIRM_TOP		24
#define CONFIRM_SIDE		28
#define CONFIRM_LOW_TOP		16
#define CONFIRM_LOW_SIDE	22
#define CONFIRM_TITLE		26
#define CONFIRM_LINE_ABOVE	2
#define CONFIRM_LINE_BELOW	14
#define CONFIRM_LINE_HEIGHT	20
#define CONFIRM_LINES		3U
#define CONFIRM_PERSON		40
#define CONFIRM_PERSON_BELOW	14
#define CONFIRM_FIELD		44
#define CONFIRM_ARROW		52
#define CONFIRM_ARROW_GAP	8
#define CONFIRM_MESSAGE_ABOVE	10
#define CONFIRM_MESSAGE		38
#define CONFIRM_MESSAGE_BELOW	6
#define CONFIRM_WAY_ABOVE	8
#define CONFIRM_WAY		40
#define CONFIRM_WAY_GAP		8
#define CONFIRM_CANCEL_ABOVE	10
#define CONFIRM_CANCEL		36
#define CONFIRM_CANCEL_WIDTH	128
#define CONFIRM_COLUMN_GAP	22
#define CONFIRM_PAD_WIDTH	330
#define CONFIRM_LEFT_LEAST	200

/*
 * What the card is made of on a screen: its size and margins, the widths of
 * the column everything but the keypad is in and of the keypad's own column
 * beside it (0 where there is none), the lines of the text, and which rows
 * it has.
 */
struct confirm_plan {
	int32_t width;
	int32_t height;
	int32_t top;
	int32_t side;
	int32_t left;
	int32_t pad;
	int32_t lines;
	unsigned low;
	unsigned person;
	unsigned keypad;
	unsigned ways;
};

/*
 * The dialog's state, the event loop's.  waiting is set from a change's
 * start to the manager's first word and open from then to the close; both
 * are 0 when there is no change.  surface is the one that asked and id the
 * question the manager asked last.  first_ms is when the first whole frame
 * was drawn (0 before), settled_ms when the first one after a change of the
 * screen was (0: none), opened_ms when the card opened and touched_ms when
 * the person or the manager last did something.  The form holds what was
 * typed and is wiped at every close; keypad_step and keypad_way are what
 * the keypad was last readied for.  keys_held keeps the keys the card
 * took, a bit a code, across a close: their releases are the card's.
 */
static struct {
	struct kwl_server *server;
	struct kwl_object *surface;
	unsigned waiting;
	unsigned open;
	uint32_t id;
	uint64_t first_ms;
	uint64_t settled_ms;
	uint64_t opened_ms;
	uint64_t touched_ms;
	unsigned refit;
	unsigned keyboard_asked;
	unsigned logged;
	enum kwl_confirm_step keypad_step;
	unsigned keypad_way;
	struct kwl_confirm_form form;
	struct kwl_keypad keypad;
	struct kwl_confirm_view view;
	struct kwl_timer timer;
	uint8_t keys_held[CONFIRM_KEYS / 8U];
} confirm_state;

static int confirm_other_dialog(struct kwl_server *server);
static int confirm_open(struct kwl_server *server);
static void confirm_words(struct kwl_server *server, const struct kl_backend_change_answer *answer);
static void confirm_end(const char *why);
static unsigned confirm_ways_of(unsigned styles);
static unsigned confirm_style_of(unsigned way);
static void confirm_keypad_reset(void);
static void confirm_keypad_fit(void);
static void confirm_do(struct kwl_server *server, enum kwl_confirm_action action);
static void confirm_send_proof(struct kwl_server *server);
static void confirm_send_secrets(struct kwl_server *server);
static enum kwl_confirm_part confirm_hit(int32_t x, int32_t y, unsigned *index);
static int confirm_inside(const int32_t *rect, int32_t x, int32_t y);
static void confirm_activate(struct kwl_server *server, enum kwl_confirm_part part, unsigned index);
static void confirm_pad(struct kwl_server *server, unsigned index);
static void confirm_key_act(struct kwl_server *server, uint32_t key, uint32_t state);
static void confirm_key_character(struct kwl_server *server, uint32_t key);
static int confirm_armed(void);
static void confirm_wake(struct kwl_server *server);
static float confirm_progress(void);
static void confirm_layout(struct kwl_server *server, struct kwl_confirm_layout *layout);
static void confirm_plan_card(struct kwl_server *server, unsigned low, unsigned person, struct confirm_plan *plan);
static int32_t confirm_line_count(struct kwl_server *server, int32_t width);
static int confirm_keypad_present(const struct kwl_server *server);
static void confirm_place(struct kwl_server *server, const struct confirm_plan *plan, struct kwl_confirm_layout *layout);
static void confirm_rect(int32_t *rect, int32_t x, int32_t y, int32_t width, int32_t height);
static void confirm_place_ways(const struct confirm_plan *plan, int32_t x, int32_t y, struct kwl_confirm_layout *layout);
static void confirm_log_places(const struct kwl_confirm_layout *layout);

/*
 * Tells whether the dialog can be shown here: a session of a session
 * manager, with a look that draws text.
 */
int
kwl_confirm_ask_available(
	struct kwl_server *server)
{
	int managed;

	/* The plain look draws no text, the login screen and a headless session have nobody to ask here. */
	if (server->settings == NULL || server->greeter || server->headless || !server->glass)
		return 0;

	/* A session manager that listens makes the changes. */
	managed = kl_backend_session_managed(server->backend);
	if (managed != 1)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/*
 * Prepares the dialog for a change asked for from surface; it opens with
 * the manager's first word.  Returns 0, or EBUSY while another dialog shows,
 * or ENOTSUP.
 */
int
kwl_confirm_ask_begin(
	struct kwl_server *server,
	struct kwl_object *surface,
	enum kwl_confirm_change change,
	enum kwl_confirm_have have)
{
	int available;
	int other;

	/* Nowhere to show it. */
	available = kwl_confirm_ask_available(server);
	if (!available)
		return ENOTSUP;

	/* One change at a time. */
	if (confirm_state.waiting || confirm_state.open)
		return EBUSY;

	/* None over another dialog. */
	other = confirm_other_dialog(server);
	if (other)
		return EBUSY;

	/* Waits for the manager's first word, with an empty form. */
	confirm_state.server = server;
	confirm_state.surface = surface;
	confirm_state.waiting = 1U;
	kwl_confirm_form_open(&confirm_state.form, change, have);

	/* Succeeded: the change is readied. */
	return 0;
}

/*
 * Takes the manager's answer to the change: the dialog opens, goes on or
 * closes.
 */
void
kwl_confirm_ask_take(
	struct kwl_server *server,
	const struct kl_backend_change_answer *answer)
{
	int opened;

	/* A word for no change of the dialog's is dropped. */
	if (!confirm_state.waiting && !confirm_state.open)
		return;
	confirm_state.server = server;

	/* The end of the change closes it; the questions go on below. */
	switch (answer->kind) {
	case KL_BACKEND_CHANGE_DONE:
		confirm_end("done");
		return;
	case KL_BACKEND_CHANGE_FAILED:
		confirm_end("failed");
		return;
	case KL_BACKEND_CHANGE_ASK:
	case KL_BACKEND_CHANGE_AGAIN:
	case KL_BACKEND_CHANGE_NEED:
		break;
	default:
		return;
	}

	/* The first question opens the card, unless the screen is another's. */
	if (!confirm_state.open) {
		opened = confirm_open(server);
		if (!opened)
			return;
	}

	/* The question is taken. */
	confirm_words(server, answer);
}

/*
 * Gives the change up, and closes the dialog; why is for the log.
 */
void
kwl_confirm_ask_close(
	struct kwl_server *server,
	const char *why)
{
	int error;

	/* Nothing to give up. */
	if (!confirm_state.waiting && !confirm_state.open)
		return;
	confirm_state.server = server;

	/* The manager hears that the person does not go on. */
	error = kl_backend_session_change_cancel(server->backend);
	if (error != 0)
		printf("KWL CONFIRM cancel errno=%d\n", error);

	/* The dialog goes. */
	confirm_end(why);
}

/*
 * Tells whether the dialog shows.
 */
int
kwl_confirm_ask_showing(
	void)
{
	/* Open from the manager's first word to the close. */
	if (confirm_state.open)
		return 1;
	return 0;
}

/*
 * Tells whether the dialog holds the input: it shows and the screen is not
 * locked.
 */
int
kwl_confirm_ask_holds(
	struct kwl_server *server)
{
	/* The lock screen has the input while it shows. */
	if (!confirm_state.open || server->locked)
		return 0;

	/* It holds it. */
	return 1;
}

/*
 * Takes a press or a release of the pointer (a finger's tap and a pen's
 * touch are one).  A key of the keypad acts as it is pressed, the rest of
 * the card when the press is let go where it began.  Returns 1 when it was
 * the dialog's: every one while it shows and the screen is not locked.
 */
int
kwl_confirm_ask_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	enum kwl_confirm_part part;
	enum kwl_confirm_part pressed;
	unsigned pressed_index;
	unsigned index;
	int armed;

	/* The lock screen has the buttons once the screen is locked. */
	if (!confirm_state.open || server->locked)
		return 0;

	/* The hand of another machine is nobody's here: it changes nothing. */
	if (server->input_lent)
		return 1;

	/* Only the left button acts. */
	if (button != KWL_BUTTON_LEFT)
		return 1;

	/* What is under the pointer. */
	part = confirm_hit(server->pointer_x, server->pointer_y, &index);

	/* A release takes what its press began on. */
	if (state == 0U) {
		pressed = confirm_state.view.pressed;
		pressed_index = confirm_state.view.pressed_index;
		confirm_state.view.pressed = KWL_CONFIRM_PART_NONE;
		server->dirty = 1;
		if (pressed != KWL_CONFIRM_PART_NONE &&
		    pressed != KWL_CONFIRM_PART_KEY &&
		    pressed == part &&
		    pressed_index == index)
			confirm_activate(server, part, index);

		return 1;
	}

	/* A press is a touch of the person's. */
	confirm_state.touched_ms = kwl_milliseconds();

	/* One before the card has been seen long enough may be meant for what was there. */
	armed = confirm_armed();
	if (!armed)
		return 1;

	/* The card itself and what is outside it do nothing. */
	if (part == KWL_CONFIRM_PART_NONE || part == KWL_CONFIRM_PART_OUTSIDE)
		return 1;

	/* The press holds what it is on; a key of the keypad acts at once. */
	confirm_state.view.pressed = part;
	confirm_state.view.pressed_index = index;
	server->dirty = 1;
	if (part == KWL_CONFIRM_PART_KEY)
		confirm_activate(server, part, index);

	/* Succeeded: the press was the dialog's. */
	return 1;
}

/*
 * Takes the pointer's motion (what is under it is drawn lit).  Returns 1
 * when it was the dialog's.
 */
int
kwl_confirm_ask_motion(
	struct kwl_server *server)
{
	enum kwl_confirm_part part;
	unsigned index;

	/* Only while it shows and the screen is not locked. */
	if (!confirm_state.open || server->locked)
		return 0;

	/* The hand of another machine lights nothing. */
	if (server->input_lent)
		return 1;

	/* What is under the pointer now; outside the card is nothing. */
	part = confirm_hit(server->pointer_x, server->pointer_y, &index);
	if (part == KWL_CONFIRM_PART_OUTSIDE)
		part = KWL_CONFIRM_PART_NONE;

	/* A new place is drawn lit. */
	if (part != confirm_state.view.hover || index != confirm_state.view.hover_index) {
		confirm_state.view.hover = part;
		confirm_state.view.hover_index = index;
		server->dirty = 1;
	}

	/* Succeeded: the motion was the dialog's. */
	return 1;
}

/*
 * Takes a key: the characters write the field, Backspace erases, Tab and
 * the arrows move the keys' choice, Enter presses it and Esc gives up.  The
 * release of a key pressed while it showed is its too, after it closed.
 * Returns 1 when the key was the dialog's (every one while it shows and the
 * screen is not locked).
 */
int
kwl_confirm_ask_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	uint8_t bit;
	int held;
	int armed;

	/* Whether the card took the press of this key (only the codes it keeps). */
	bit = (uint8_t)(1U << (key % 8U));
	held = 0;
	if (key < CONFIRM_KEYS && (confirm_state.keys_held[key / 8U] & bit) != 0U)
		held = 1;

	/* Its release goes nowhere else. */
	if (state == 0U && held) {
		confirm_state.keys_held[key / 8U] &= (uint8_t)~bit;
		return 1;
	}

	/* Without the card, or under the lock: only a key it took still repeats into no window. */
	if (!confirm_state.open || server->locked) {
		if (state == 2U && held)
			return 1;
		if (state == 1U && key < CONFIRM_KEYS)
			confirm_state.keys_held[key / 8U] &= (uint8_t)~bit;

		/* Another's. */
		return 0;
	}

	/* The hand of another machine types nothing here. */
	if (server->input_lent)
		return 1;

	/* A release of a key pressed before the card showed. */
	if (state == 0U)
		return 1;

	/* A key pressed now is the card's until it is let go, and a touch of the person's. */
	if (state == 1U) {
		if (key < CONFIRM_KEYS)
			confirm_state.keys_held[key / 8U] |= bit;

		confirm_state.touched_ms = kwl_milliseconds();
	}

	/* A key before the card has been seen long enough does nothing. */
	armed = confirm_armed();
	if (!armed)
		return 1;

	/* Does what the key does. */
	confirm_key_act(server, key, state);

	/* Succeeded: the key was the dialog's. */
	return 1;
}

/*
 * Moves the dialog on: the lock, the person's minute and the opening.
 */
void
kwl_confirm_ask_tick(
	struct kwl_server *server)
{
	uint64_t now;
	int takes;

	/* No change under way. */
	if (!confirm_state.waiting && !confirm_state.open)
		return;
	confirm_state.server = server;

	/* The lock screen and the login screen take the screen. */
	if (server->locked || server->greeter) {
		kwl_confirm_ask_close(server, "lock");
		return;
	}

	/* The rest is the card's. */
	if (!confirm_state.open)
		return;

	/* The person's minute runs only while they are asked; the manager's work does not count. */
	now = kwl_milliseconds();
	takes = kwl_confirm_form_takes_text(&confirm_state.form);
	if (!takes) {
		confirm_state.touched_ms = now;
	} else if (now - confirm_state.touched_ms >= CONFIRM_IDLE_MS) {
		kwl_confirm_ask_close(server, "idle");
		return;
	}

	/* The darkening opens frame by frame, new places are drawn whole, and a step that waits turns its mark. */
	if (!server->screen_off &&
	    (!takes ||
	     confirm_state.refit ||
	     confirm_state.first_ms == 0U ||
	     now < confirm_state.opened_ms + CONFIRM_OPEN_MS))
		server->dirty = 1;

	/* The next pass comes when the minute ends. */
	confirm_wake(server);
}

/*
 * The screen's size or turning changes: what is held is let go, and nothing
 * acts until the new places have been seen.
 */
void
kwl_confirm_ask_refit(
	void)
{
	/* Only a card that shows. */
	if (!confirm_state.open)
		return;

	/* Nothing held or lit over the change. */
	confirm_state.view.pressed = KWL_CONFIRM_PART_NONE;
	confirm_state.view.hover = KWL_CONFIRM_PART_NONE;

	/* The time the new places count from is the next frame's. */
	confirm_state.refit = 1U;
	confirm_state.settled_ms = 0U;
}

/*
 * A surface goes: a change asked for from it is given up.  The surface or
 * the toplevel that made it a window is passed.
 */
void
kwl_confirm_ask_gone(
	struct kwl_object *object)
{
	struct kwl_object *surface;

	/* No change under way. */
	if (!confirm_state.waiting && !confirm_state.open)
		return;

	/* The surface meant: itself, or the toplevel's. */
	surface = object;
	if (object->kind == KWL_TOPLEVEL)
		surface = object->surface;

	/* Another's. */
	if (surface != confirm_state.surface)
		return;

	/* The window that asked is gone. */
	kwl_confirm_ask_close(confirm_state.server, "gone");
}

/*
 * Draws the dialog over everything on the output: the darkened screen and
 * the card (confirm-draw.c) in the places laid out here.  Nothing shows on
 * the lock or the login screen, or with the screen off.
 */
void
kwl_confirm_ask_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	uint64_t now;
	float dark[4];
	unsigned kept;
	float progress;

	/* Only while it shows, and only over the desktop. */
	if (!confirm_state.open)
		return;
	if (server->locked || server->greeter || server->screen_off)
		return;

	/* Its first whole frame starts its clock to be armed (a frame of a part alone may show none of it). */
	now = kwl_milliseconds();
	if (server->dirty != 0 && confirm_state.first_ms == 0U)
		confirm_state.first_ms = now;

	/* The new places after a change of the screen count from the whole frame that shows them. */
	if (server->dirty != 0 && confirm_state.refit) {
		confirm_state.refit = 0U;
		confirm_state.settled_ms = now;
	}

	/* Drawn in the output's own places, over everything: nothing of a layer, a window's cover or a backdrop. */
	server->layer_on = 0;
	server->cover_count = 0U;
	server->draw_section = KWL_SECTION_OTHER;
	kwl_backdrop_reset(server);

	/* The whole screen darkened, as far as the dialog has opened: black in the dark appearance too. */
	progress = confirm_progress();
	dark[0] = 0.0f;
	dark[1] = 0.0f;
	dark[2] = 0.0f;
	dark[3] = CONFIRM_DARK * progress;
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height, 0.0f, dark);
	kwl_accent_done(server, kept);

	/* The places of this frame, which the input is read against, and the card in them. */
	confirm_layout(server, &confirm_state.view.layout);
	confirm_state.view.opened = progress;
	kwl_confirm_draw(server, command, &confirm_state.view);

	/* The places, once, for the tests that press them. */
	if (!confirm_state.logged) {
		confirm_state.logged = 1U;
		confirm_log_places(&confirm_state.view.layout);
	}
}

/*
 * Darkens a head of the extended desktop while the dialog shows (heads.c
 * draws each head in its own pass).
 */
void
kwl_confirm_ask_draw_head(
	struct kwl_server *server,
	struct kwl_list *command)
{
	float dark[4];
	unsigned kept;

	/* Only while it shows over the desktop, in a head's pass. */
	if (!confirm_state.open)
		return;
	if (server->locked || server->greeter || server->screen_off)
		return;
	if (server->view_width == 0U)
		return;

	/* The head's whole part of the plane, as dark as the output, in either appearance. */
	dark[0] = 0.0f;
	dark[1] = 0.0f;
	dark[2] = 0.0f;
	dark[3] = CONFIRM_DARK * confirm_progress();
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)server->view_x, (float)server->view_y, (float)server->view_width, (float)server->view_height, 0.0f, dark);
	kwl_accent_done(server, kept);
}

/* Tells whether a dialog other than this one shows. */
static int
confirm_other_dialog(
	struct kwl_server *server)
{
	int showing;

	/* The admin action's dialog. */
	showing = kwl_admin_ask_showing();
	if (showing)
		return 1;

	/* The security key's. */
	showing = kwl_key_ask_showing();
	if (showing)
		return 1;

	/* A pairing's window. */
	showing = kwl_bluetooth_ask_showing();
	if (showing)
		return 1;

	/* The power button's. */
	showing = kwl_power_dialog_showing(server);
	if (showing)
		return 1;

	/* None. */
	return 0;
}

/*
 * Opens the card for the first question: what holds the input lets go of it
 * (while the clients still hear the releases), then the clients lose the
 * keyboard and the pointer to the card.  Returns 1, or 0 when it cannot show
 * and the change is given up.
 */
static int
confirm_open(
	struct kwl_server *server)
{
	struct kwl_confirm_view *view;
	int other;

	/* Another dialog that came first keeps the screen. */
	other = confirm_other_dialog(server);
	if (other) {
		kwl_confirm_ask_close(server, "busy");
		return 0;
	}

	/* So does the lock, and a screen that shows nothing asks nobody. */
	if (server->locked || server->greeter || server->screen_off) {
		kwl_confirm_ask_close(server, "lock");
		return 0;
	}

	/* A popup's grab, a drag and drop, a window's move or resize, the fingers and the pens let go. */
	kwl_popup_dismiss_grab(server);
	if (server->dnd_active)
		kwl_data_drag_cancel(server);
	kwl_seat_grabs_end(server);
	kwl_touch_cancel(server, "confirm");
	kwl_tablet_cancel(server);

	/* The card from now, with nothing drawn, pressed or lit. */
	confirm_state.waiting = 0U;
	confirm_state.open = 1U;
	confirm_state.opened_ms = kwl_milliseconds();
	confirm_state.first_ms = 0U;
	confirm_state.settled_ms = 0U;
	confirm_state.refit = 0U;
	confirm_state.keyboard_asked = 0U;
	confirm_state.logged = 0U;
	view = &confirm_state.view;
	memset(view, 0, sizeof(*view));
	view->form = &confirm_state.form;
	view->keypad = &confirm_state.keypad;

	/* No client has the keyboard or the pointer while it shows (seat.c), and the cursor is the compositor's arrow. */
	kwl_seat_focus(server);
	kwl_seat_pointer_update(server);
	kwl_cursor_frame(server, 0U);
	server->dirty = 1;
	printf("KWL CONFIRM open\n");

	/* Succeeded: it shows from the next frame. */
	return 1;
}

/* Hands an ASK, an AGAIN or a NEED to the form, and readies the keypad and the minute for it. */
static void
confirm_words(
	struct kwl_server *server,
	const struct kl_backend_change_answer *answer)
{
	unsigned ways;
	unsigned first;

	/* The question's ID, and the ways as the form names them. */
	confirm_state.id = answer->id;
	ways = confirm_ways_of(answer->styles);
	first = confirm_ways_of(answer->first);

	/* The form goes to the step the manager asks for. */
	switch (answer->kind) {
	case KL_BACKEND_CHANGE_ASK:
		kwl_confirm_form_ask(&confirm_state.form, ways, first);
		break;
	case KL_BACKEND_CHANGE_AGAIN:
		kwl_confirm_form_again(&confirm_state.form, answer->reason, ways, first);
		break;
	default:
		kwl_confirm_form_need(&confirm_state.form, (int)answer->account);
		break;
	}

	/* A new step: the keypad starts over, nothing is held, and the minute starts again. */
	confirm_keypad_reset();
	confirm_state.view.pressed = KWL_CONFIRM_PART_NONE;
	confirm_state.touched_ms = kwl_milliseconds();
	server->dirty = 1;
	confirm_wake(server);
}

/*
 * Ends the change and closes the card: the form is wiped and the state is
 * forgotten but for the keys held.  What is being typed at a field goes to
 * no window after a close that was not the person's ("cancel").
 */
static void
confirm_end(
	const char *why)
{
	struct kwl_server *server;
	unsigned shown;
	int takes;
	int differs;

	/* No change under way. */
	if (!confirm_state.waiting && !confirm_state.open)
		return;

	/* The rest of what is being typed is kept from the window below. */
	takes = kwl_confirm_form_takes_text(&confirm_state.form);
	differs = strcmp(why, "cancel");
	if (differs != 0 && takes)
		kwl_key_view_drain();

	/* Nothing typed or said stays. */
	kwl_confirm_form_wipe(&confirm_state.form);
	shown = confirm_state.open;
	confirm_state.waiting = 0U;
	confirm_state.open = 0U;
	confirm_state.surface = NULL;
	confirm_state.id = 0U;
	confirm_state.keyboard_asked = 0U;
	confirm_state.refit = 0U;
	confirm_state.view.pressed = KWL_CONFIRM_PART_NONE;
	confirm_state.view.hover = KWL_CONFIRM_PART_NONE;
	printf("KWL CONFIRM closed why=%s\n", why);

	/* A card that showed gives the keyboard back to the window on top. */
	server = confirm_state.server;
	if (shown) {
		kwl_seat_focus(server);
		server->dirty = 1;
		confirm_wake(server);
	}
}

/* Gives the form's ways for the backend's styles; a style the card cannot confirm by is dropped. */
static unsigned
confirm_ways_of(
	unsigned styles)
{
	unsigned ways;

	/* Each way has its own bit on each side. */
	ways = 0U;
	if ((styles & KL_BACKEND_STYLE_PASSWORD) != 0U)
		ways |= KWL_CONFIRM_WAY_PASSWORD;
	if ((styles & KL_BACKEND_STYLE_RECOVERY) != 0U)
		ways |= KWL_CONFIRM_WAY_RECOVERY;
	if ((styles & KL_BACKEND_STYLE_PIN) != 0U)
		ways |= KWL_CONFIRM_WAY_PIN;

	/* The ways. */
	return ways;
}

/* Gives the backend's style for one of the form's ways, or 0 for none. */
static unsigned
confirm_style_of(
	unsigned way)
{
	/* Each way. */
	switch (way) {
	case KWL_CONFIRM_WAY_PASSWORD:
		return KL_BACKEND_STYLE_PASSWORD;
	case KWL_CONFIRM_WAY_RECOVERY:
		return KL_BACKEND_STYLE_RECOVERY;
	case KWL_CONFIRM_WAY_PIN:
		return KL_BACKEND_STYLE_PIN;
	default:
		break;
	}

	/* No way. */
	return 0U;
}

/* Readies the keypad for the form's step: the digits for a PIN, the letters for text. */
static void
confirm_keypad_reset(void)
{
	int digits;

	/* The keypad for what the field takes. */
	digits = kwl_confirm_form_digits(&confirm_state.form);
	kwl_keypad_reset(&confirm_state.keypad, (unsigned)digits);
	if (!digits)
		confirm_state.keypad.face = KWL_KEYPAD_FACE_LETTERS;

	/* What it was readied for. */
	confirm_state.keypad_step = confirm_state.form.step;
	confirm_state.keypad_way = confirm_state.form.way;
}

/* Readies the keypad again when the person's act changed the step or the way. */
static void
confirm_keypad_fit(void)
{
	/* The same step and way keep the face the person turned to. */
	if (confirm_state.form.step == confirm_state.keypad_step &&
	    confirm_state.form.way == confirm_state.keypad_way)
		return;

	/* A new one. */
	confirm_keypad_reset();
}

/* Does what a press or a key asks of the dialog. */
static void
confirm_do(
	struct kwl_server *server,
	enum kwl_confirm_action action)
{
	/* The keypad follows the step the form went to. */
	confirm_keypad_fit();
	server->dirty = 1;

	/* What there is to send, or the end. */
	switch (action) {
	case KWL_CONFIRM_SEND_PROOF:
		confirm_send_proof(server);
		break;
	case KWL_CONFIRM_SEND_SECRETS:
		confirm_send_secrets(server);
		break;
	case KWL_CONFIRM_CANCEL:
		kwl_confirm_ask_close(server, "cancel");
		break;
	case KWL_CONFIRM_STAY:
		break;
	}
}

/* Sends the proof to the manager and erases it; a proof that cannot go ends the change. */
static void
confirm_send_proof(
	struct kwl_server *server)
{
	unsigned style;
	int error;

	/* The proof, by the way it was given. */
	style = confirm_style_of(confirm_state.form.way);
	error = kl_backend_session_confirm(server->backend, confirm_state.id, style, confirm_state.form.secret);
	if (error != 0) {
		printf("KWL CONFIRM send errno=%d\n", error);
		kwl_confirm_ask_close(server, "send");
		return;
	}

	/* Sent. */
	kwl_confirm_form_sent(&confirm_state.form);
}

/* Sends the new PIN, with a new password where the account is asked for, and erases them; what cannot go ends the change. */
static void
confirm_send_secrets(
	struct kwl_server *server)
{
	const char *password;
	int error;

	/* A password only when the account asks for one. */
	password = NULL;
	if (confirm_state.form.account)
		password = confirm_state.form.password;

	/* The secrets. */
	error = kl_backend_session_give(server->backend, confirm_state.id, confirm_state.form.pin, password);
	if (error != 0) {
		printf("KWL CONFIRM send errno=%d\n", error);
		kwl_confirm_ask_close(server, "send");
		return;
	}

	/* Sent. */
	kwl_confirm_form_sent(&confirm_state.form);
}

/* Gives what of the last drawn card is at (x, y), and in *index which key or which way. */
static enum kwl_confirm_part
confirm_hit(
	int32_t x,
	int32_t y,
	unsigned *index)
{
	const struct kwl_confirm_layout *layout;
	size_t way;
	int inside;
	int key;

	/* A key of the keypad. */
	*index = 0U;
	layout = &confirm_state.view.layout;
	key = kwl_keypad_hit(layout->keys, layout->key_count, x, y);
	if (key >= 0) {
		*index = (unsigned)key;
		return KWL_CONFIRM_PART_KEY;
	}

	/* A way to confirm. */
	for (way = 0U; way < layout->way_count; way++) {
		inside = confirm_inside(layout->ways[way], x, y);
		if (inside) {
			*index = layout->way_bits[way];
			return KWL_CONFIRM_PART_WAY;
		}
	}

	/* The field. */
	inside = confirm_inside(layout->field, x, y);
	if (inside)
		return KWL_CONFIRM_PART_FIELD;

	/* The arrow. */
	inside = confirm_inside(layout->enter, x, y);
	if (inside)
		return KWL_CONFIRM_PART_ENTER;

	/* Cancel. */
	inside = confirm_inside(layout->cancel, x, y);
	if (inside)
		return KWL_CONFIRM_PART_CANCEL;

	/* The card itself. */
	inside = confirm_inside(layout->card, x, y);
	if (inside)
		return KWL_CONFIRM_PART_NONE;

	/* Outside. */
	return KWL_CONFIRM_PART_OUTSIDE;
}

/* Tells whether (x, y) is in a rectangle; an empty one holds nothing. */
static int
confirm_inside(
	const int32_t *rect,
	int32_t x,
	int32_t y)
{
	/* Left of or above it. */
	if (x < rect[0] || y < rect[1])
		return 0;

	/* Right of or below it. */
	if (x >= rect[0] + rect[2] || y >= rect[1] + rect[3])
		return 0;

	/* In it. */
	return 1;
}

/* Does what a place does. */
static void
confirm_activate(
	struct kwl_server *server,
	enum kwl_confirm_part part,
	unsigned index)
{
	enum kwl_confirm_action action;
	int takes;
	int digits;

	/* Each place. */
	switch (part) {
	case KWL_CONFIRM_PART_FIELD:
		/* The keys' choice goes to the field; a finger on a text's field asks for the letters. */
		takes = kwl_confirm_form_takes_text(&confirm_state.form);
		if (!takes)
			break;
		confirm_state.form.focus = KWL_CONFIRM_FOCUS_FIELD;
		digits = kwl_confirm_form_digits(&confirm_state.form);
		if (!digits && server->pointer_unmoved)
			confirm_state.keyboard_asked = 1U;
		server->dirty = 1;
		break;
	case KWL_CONFIRM_PART_ENTER:
		action = kwl_confirm_form_enter(&confirm_state.form);
		confirm_do(server, action);
		break;
	case KWL_CONFIRM_PART_KEY:
		confirm_pad(server, index);
		break;
	case KWL_CONFIRM_PART_WAY:
		kwl_confirm_form_choose(&confirm_state.form, index);
		confirm_do(server, KWL_CONFIRM_STAY);
		break;
	case KWL_CONFIRM_PART_CANCEL:
		/* A change being made cannot be given up. */
		if (confirm_state.form.step != KWL_CONFIRM_WORKING)
			kwl_confirm_ask_close(server, "cancel");

		break;
	case KWL_CONFIRM_PART_NONE:
	case KWL_CONFIRM_PART_OUTSIDE:
		break;
	}
}

/* Presses a key of the keypad as the last frame showed it. */
static void
confirm_pad(
	struct kwl_server *server,
	unsigned index)
{
	enum kwl_keypad_action pad_action;
	enum kwl_confirm_action action;
	char character;

	/* Only a key that was shown. */
	if (index >= confirm_state.view.layout.key_count)
		return;

	/* The key types, erases, enters or turns the keypad's face. */
	pad_action = kwl_keypad_press(&confirm_state.keypad, &confirm_state.view.layout.keys[index], &character);
	server->dirty = 1;
	switch (pad_action) {
	case KWL_KEYPAD_CHARACTER:
		kwl_confirm_form_type(&confirm_state.form, character);
		break;
	case KWL_KEYPAD_BACKSPACE:
		kwl_confirm_form_erase(&confirm_state.form);
		break;
	case KWL_KEYPAD_ENTER:
		action = kwl_confirm_form_enter(&confirm_state.form);
		confirm_do(server, action);
		break;
	default:
		break;
	}
}

/* Does what a key pressed or repeating on an armed card does. */
static void
confirm_key_act(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	enum kwl_confirm_action action;
	int step;

	/* Only Backspace repeats. */
	if (state == 2U) {
		if (key == CONFIRM_KEY_BACKSPACE) {
			kwl_confirm_form_erase(&confirm_state.form);
			confirm_state.touched_ms = kwl_milliseconds();
			server->dirty = 1;
		}

		return;
	}

	/* The keys that are not characters. */
	switch (key) {
	case CONFIRM_KEY_ESC:
		/* A change being made cannot be given up. */
		if (confirm_state.form.step != KWL_CONFIRM_WORKING)
			kwl_confirm_ask_close(server, "cancel");

		break;
	case CONFIRM_KEY_BACKSPACE:
		kwl_confirm_form_erase(&confirm_state.form);
		server->dirty = 1;
		break;
	case CONFIRM_KEY_TAB:
		step = 1;
		if ((server->modifiers & CONFIRM_SHIFT) != 0U)
			step = -1;
		kwl_confirm_form_move(&confirm_state.form, step);
		server->dirty = 1;
		break;
	case CONFIRM_KEY_DOWN:
		kwl_confirm_form_move(&confirm_state.form, 1);
		server->dirty = 1;
		break;
	case CONFIRM_KEY_UP:
		kwl_confirm_form_move(&confirm_state.form, -1);
		server->dirty = 1;
		break;
	case CONFIRM_KEY_ENTER:
	case CONFIRM_KEY_KPENTER:
		action = kwl_confirm_form_press(&confirm_state.form);
		confirm_do(server, action);
		break;
	default:
		confirm_key_character(server, key);
		break;
	}
}

/* Types the character of a key; Space away from the field presses the keys' choice. */
static void
confirm_key_character(
	struct kwl_server *server,
	uint32_t key)
{
	enum kwl_confirm_action action;
	char character;

	/* Keys held with Control, Alt or Super are shortcuts, not characters. */
	if ((server->modifiers & (CONFIRM_CONTROL | CONFIRM_ALT | CONFIRM_SUPER)) != 0U)
		return;

	/* A key with no character. */
	character = kwl_typed_character(key, server->modifiers, server->locked_modifiers);
	if ((unsigned char)character < 0x20)
		return;

	/* Space on a way or on Cancel presses it. */
	if (character == ' ' && confirm_state.form.focus != KWL_CONFIRM_FOCUS_FIELD) {
		action = kwl_confirm_form_press(&confirm_state.form);
		confirm_do(server, action);
		return;
	}

	/* Into the field. */
	kwl_confirm_form_type(&confirm_state.form, character);
	server->dirty = 1;
}

/* Tells whether the card takes presses and keys: a moment after its first frame, and after the screen changes.  Returns 1 or 0. */
static int
confirm_armed(void)
{
	uint64_t now;

	/* Not before it has been seen. */
	if (confirm_state.first_ms == 0U)
		return 0;

	/* Not for a moment after that. */
	now = kwl_milliseconds();
	if (now < confirm_state.first_ms + CONFIRM_ARM_MS)
		return 0;

	/* Not before the places of a changed screen have been drawn, nor a moment after. */
	if (confirm_state.refit)
		return 0;
	if (confirm_state.settled_ms != 0U && now < confirm_state.settled_ms + CONFIRM_ARM_MS)
		return 0;

	/* It takes them. */
	return 1;
}

/* Arms the timer for the end of the person's minute (or disarms it). */
static void
confirm_wake(
	struct kwl_server *server)
{
	uint64_t due;

	/* Only a card that shows has an end. */
	due = UINT64_MAX;
	if (confirm_state.open)
		due = confirm_state.touched_ms + CONFIRM_IDLE_MS;

	/* The pass at that time. */
	kwl_timer_wake_at(server, &confirm_state.timer, "confirm", due);
}

/* Tells how far the dialog's darkening has opened (0 to 1). */
static float
confirm_progress(void)
{
	uint64_t elapsed;
	float progress;

	/* The time since it opened, over the opening's. */
	elapsed = kwl_milliseconds() - confirm_state.opened_ms;
	progress = (float)elapsed / (float)CONFIRM_OPEN_MS;
	if (progress > 1.0f)
		progress = 1.0f;

	/* How far. */
	return progress;
}

/*
 * Lays the card out for the screen and the form's step: one column where it
 * fits, else the keypad beside the rest on a low screen, else without the
 * face and name, else packed from the top.
 */
static void
confirm_layout(
	struct kwl_server *server,
	struct kwl_confirm_layout *layout)
{
	struct confirm_plan plan;
	int32_t room;
	unsigned low;

	/* One column, with everything. */
	room = (int32_t)server->height - CONFIRM_SCREEN_GAP;
	confirm_plan_card(server, 0U, 1U, &plan);

	/* A low screen puts the keypad beside the rest. */
	if (plan.height > room && (int32_t)server->width >= CONFIRM_LOW_SCREEN)
		confirm_plan_card(server, 1U, 1U, &plan);

	/* A lower one still leaves the face and name out. */
	if (plan.height > room) {
		low = plan.low;
		confirm_plan_card(server, low, 0U, &plan);
	}

	/* The places. */
	confirm_place(server, &plan, layout);
}

/* Measures the card with its keypad beside (low) or under the rest, and with or without the face and name. */
static void
confirm_plan_card(
	struct kwl_server *server,
	unsigned low,
	unsigned person,
	struct confirm_plan *plan)
{
	int32_t inner;
	int32_t height;
	int32_t beside;
	unsigned offered;
	unsigned way;
	int present;

	/* The card's width and margins. */
	memset(plan, 0, sizeof(*plan));
	plan->low = low;
	plan->person = person;
	plan->width = CONFIRM_WIDTH;
	plan->top = CONFIRM_TOP;
	plan->side = CONFIRM_SIDE;
	if (low) {
		plan->width = CONFIRM_LOW_WIDTH;
		plan->top = CONFIRM_LOW_TOP;
		plan->side = CONFIRM_LOW_SIDE;
	}

	/* No wider than the screen allows. */
	if (plan->width > (int32_t)server->width - CONFIRM_SCREEN_GAP)
		plan->width = (int32_t)server->width - CONFIRM_SCREEN_GAP;

	/* The columns: the keypad takes its own beside the rest on a low screen. */
	inner = plan->width - 2 * plan->side;
	plan->left = inner;
	present = confirm_keypad_present(server);
	plan->keypad = (unsigned)present;
	if (low && present) {
		plan->pad = inner - CONFIRM_COLUMN_GAP - CONFIRM_LEFT_LEAST;
		if (plan->pad > CONFIRM_PAD_WIDTH)
			plan->pad = CONFIRM_PAD_WIDTH;
		plan->left = inner - plan->pad - CONFIRM_COLUMN_GAP;
	}

	/* The ways are listed for the proof, and only when there is a choice. */
	offered = 0U;
	if (confirm_state.form.step == KWL_CONFIRM_PROVE || confirm_state.form.step == KWL_CONFIRM_CHECKING) {
		for (way = KWL_CONFIRM_WAY_PASSWORD; way <= KWL_CONFIRM_WAY_PIN; way <<= 1) {
			if ((confirm_state.form.ways & way) != 0U)
				offered++;
		}
	}
	if (offered >= 2U)
		plan->ways = offered;

	/* The text's lines at the column's width. */
	plan->lines = confirm_line_count(server, plan->left);

	/* The rows of the column, from the top margin to the bottom one. */
	height = 2 * plan->top + CONFIRM_TITLE;
	height += CONFIRM_LINE_ABOVE + plan->lines * CONFIRM_LINE_HEIGHT + CONFIRM_LINE_BELOW;
	if (person)
		height += CONFIRM_PERSON + CONFIRM_PERSON_BELOW;
	height += CONFIRM_FIELD + CONFIRM_MESSAGE_ABOVE + CONFIRM_MESSAGE + CONFIRM_MESSAGE_BELOW;
	if (present && !low)
		height += kwl_keypad_height();
	if (plan->ways != 0U)
		height += CONFIRM_WAY_ABOVE + CONFIRM_WAY;
	height += CONFIRM_CANCEL_ABOVE + CONFIRM_CANCEL;

	/* The keypad beside may be the taller column. */
	beside = kwl_keypad_height() + 2 * plan->top;
	if (present && low && beside > height)
		height = beside;
	plan->height = height;
}

/* Counts the lines the step's text takes in width pixels, a "\n" ending one. */
static int32_t
confirm_line_count(
	struct kwl_server *server,
	int32_t width)
{
	struct kwl_confirm_texts texts;
	char segment[KWL_TEXT_WRAP_BYTES];
	const char *text;
	const char *end;
	size_t start[CONFIRM_LINES];
	size_t length[CONFIRM_LINES];
	size_t size;
	unsigned count;
	unsigned lines;

	/* A step with no text has no line. */
	kwl_confirm_form_texts(&confirm_state.form, &texts);
	if (texts.line[0] == '\0')
		return 0;

	/* The text in the person's language; each part between the ends of lines wraps by itself, up to the most lines. */
	text = kl_tr(texts.line);
	count = 0U;
	while (text != NULL && count < CONFIRM_LINES) {
		end = strchr(text, '\n');
		if (end != NULL)
			size = (size_t)(end - text);
		else
			size = strlen(text);
		if (size > sizeof(segment) - 1U)
			size = sizeof(segment) - 1U;

		/* The part alone, measured. */
		memcpy(segment, text, size);
		segment[size] = '\0';
		lines = kwl_text_wrap(server, SIZE_BAR, segment, width, CONFIRM_LINES - count, start, length);
		count += lines;

		/* The next part, if any. */
		if (end != NULL)
			text = end + 1;
		else
			text = NULL;
	}

	/* The lines. */
	return (int32_t)count;
}

/* Tells whether the step has a keypad (or had it, for a step that waits). */
static int
confirm_keypad_present(
	const struct kwl_server *server)
{
	int text_wanted;

	/* A text's keypad is for a finger that asked, or a machine with a touch screen and no keyboard. */
	text_wanted = 0;
	if (confirm_state.keyboard_asked)
		text_wanted = 1;
	else if ((server->capabilities & (CONFIRM_SEAT_KEYBOARD | CONFIRM_SEAT_TOUCH)) == CONFIRM_SEAT_TOUCH)
		text_wanted = 1;

	/* A PIN's keypad always shows. */
	switch (confirm_state.form.step) {
	case KWL_CONFIRM_PIN:
	case KWL_CONFIRM_PIN_AGAIN:
		return 1;
	case KWL_CONFIRM_PROVE:
	case KWL_CONFIRM_CHECKING:
		if (confirm_state.form.way == KWL_CONFIRM_WAY_PIN)
			return 1;
		return text_wanted;
	case KWL_CONFIRM_PASSWORD:
	case KWL_CONFIRM_PASSWORD_AGAIN:
		return text_wanted;
	case KWL_CONFIRM_WORKING:
		/* The keypad of the last typing: the password's where one was asked, else the PIN's. */
		if (confirm_state.form.account)
			return text_wanted;
		return 1;
	case KWL_CONFIRM_CLOSED:
		break;
	}

	/* No field. */
	return 0;
}

/* Puts each part of a measured card in the middle of the screen. */
static void
confirm_place(
	struct kwl_server *server,
	const struct confirm_plan *plan,
	struct kwl_confirm_layout *layout)
{
	int32_t height;
	int32_t x;
	int32_t y;
	int32_t top;
	int32_t lowest;
	int32_t covered;
	int takes;

	/* The card, no taller than the screen. */
	memset(layout, 0, sizeof(*layout));
	height = plan->height;
	if (height > (int32_t)server->height)
		height = (int32_t)server->height;
	top = ((int32_t)server->height - height) / 2;
	confirm_rect(layout->card, ((int32_t)server->width - plan->width) / 2, top, plan->width, height);
	x = layout->card[0] + plan->side;
	y = top + plan->top;

	/* The title and the text. */
	confirm_rect(layout->title, x, y, plan->left, CONFIRM_TITLE);
	y += CONFIRM_TITLE;
	confirm_rect(layout->line, x, y + CONFIRM_LINE_ABOVE, plan->left, plan->lines * CONFIRM_LINE_HEIGHT);
	y += CONFIRM_LINE_ABOVE + plan->lines * CONFIRM_LINE_HEIGHT + CONFIRM_LINE_BELOW;

	/* The face and name. */
	if (plan->person) {
		confirm_rect(layout->person, x, y, plan->left, CONFIRM_PERSON);
		y += CONFIRM_PERSON + CONFIRM_PERSON_BELOW;
	}

	/* The field, its arrow, the message and the keypad; a step that waits has one place for them all. */
	takes = kwl_confirm_form_takes_text(&confirm_state.form);
	if (takes) {
		confirm_rect(layout->field, x, y, plan->left - CONFIRM_ARROW_GAP - CONFIRM_ARROW, CONFIRM_FIELD);
		confirm_rect(layout->enter, x + plan->left - CONFIRM_ARROW, y, CONFIRM_ARROW, CONFIRM_FIELD);
		y += CONFIRM_FIELD;
		confirm_rect(layout->message, x, y + CONFIRM_MESSAGE_ABOVE, plan->left, CONFIRM_MESSAGE);
		y += CONFIRM_MESSAGE_ABOVE + CONFIRM_MESSAGE + CONFIRM_MESSAGE_BELOW;
		if (plan->keypad && !plan->low) {
			layout->key_count = kwl_keypad_layout(&confirm_state.keypad, x, y, plan->left, layout->keys, KWL_KEYPAD_KEYS);
			y += kwl_keypad_height();
		}

		/* A low screen's keypad is in the middle of its own column. */
		if (plan->keypad && plan->low) {
			layout->key_count = kwl_keypad_layout(&confirm_state.keypad,
							      x + plan->left + CONFIRM_COLUMN_GAP,
							      top + (height - kwl_keypad_height()) / 2,
							      plan->pad,
							      layout->keys,
							      KWL_KEYPAD_KEYS);
		}
	} else {
		covered = CONFIRM_FIELD + CONFIRM_MESSAGE_ABOVE + CONFIRM_MESSAGE + CONFIRM_MESSAGE_BELOW;
		if (plan->keypad && !plan->low)
			covered += kwl_keypad_height();
		confirm_rect(layout->field, x, y, plan->left, covered);
		y += covered;
	}

	/* The ways. */
	if (plan->ways != 0U) {
		y += CONFIRM_WAY_ABOVE;
		confirm_place_ways(plan, x, y, layout);
		y += CONFIRM_WAY;
	}

	/* Cancel, which is always on the card. */
	y += CONFIRM_CANCEL_ABOVE;
	lowest = top + height - plan->top - CONFIRM_CANCEL;
	if (y > lowest)
		y = lowest;
	confirm_rect(layout->cancel, x + (plan->left - CONFIRM_CANCEL_WIDTH) / 2, y, CONFIRM_CANCEL_WIDTH, CONFIRM_CANCEL);
}

/* Sets a rectangle. */
static void
confirm_rect(
	int32_t *rect,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	/* Where and how large. */
	rect[0] = x;
	rect[1] = y;
	rect[2] = width;
	rect[3] = height;
}

/* Places the ways offered side by side, in the form's order. */
static void
confirm_place_ways(
	const struct confirm_plan *plan,
	int32_t x,
	int32_t y,
	struct kwl_confirm_layout *layout)
{
	int32_t width;
	unsigned way;
	size_t index;

	/* Each the same width, with a gap between. */
	width = (plan->left - (int32_t)(plan->ways - 1U) * CONFIRM_WAY_GAP) / (int32_t)plan->ways;
	for (way = KWL_CONFIRM_WAY_PASSWORD; way <= KWL_CONFIRM_WAY_PIN; way <<= 1) {
		if ((confirm_state.form.ways & way) == 0U)
			continue;
		index = layout->way_count;
		confirm_rect(layout->ways[index], x + (int32_t)index * (width + CONFIRM_WAY_GAP), y, width, CONFIRM_WAY);
		layout->way_bits[index] = way;
		layout->way_count++;
	}
}

/* Logs where the card, its field and Cancel are, with nothing of what is typed. */
static void
confirm_log_places(
	const struct kwl_confirm_layout *layout)
{
	/* The three places the tests press. */
	printf("KWL CONFIRM card x=%d y=%d width=%d height=%d\n", layout->card[0], layout->card[1], layout->card[2], layout->card[3]);
	printf("KWL CONFIRM field x=%d y=%d width=%d height=%d\n", layout->field[0], layout->field[1], layout->field[2], layout->field[3]);
	printf("KWL CONFIRM cancel x=%d y=%d width=%d height=%d\n", layout->cancel[0], layout->cancel[1], layout->cancel[2], layout->cancel[3]);
}
