/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog of the compositor's requests (key-ask.c): what it
 * shows of the state the keys report, the input it takes while it
 * shows, and the PIN's field.  The drawing is another file.
 *
 * The dialog takes every button, motion and key while it shows.  Whatever
 * accepts (the arrow, OK, an account, Enter and Space) waits until the state
 * has been on screen for KEY_VIEW_ARM_MS, so that a press or a key meant
 * for the screen before is never one of this one's; Cancel and Esc act at
 * once.  Each time a PIN is asked for, the field takes no character, no
 * keypad press and no Enter until it has been drawn and the typing has
 * paused: what was being typed into the window, or for the key before, is
 * not this PIN.  A held key repeating stops holding it back after
 * KEY_VIEW_PAUSE_MAX_MS.  The field is drawn faint meanwhile.  A point
 * is read against the last drawn frame, which is what the person saw.  A
 * PIN is sent once per confirming, never again by itself.
 *
 * When the screen's size or turning changes, what is held is let go and the
 * card is laid out again; no press is taken until the new places have been
 * on screen for KEY_VIEW_ARM_MS, for a finger may be over something else
 * than it meant.  The keyboard goes on, as its keys are not places.
 *
 * A dialog that goes for a reason other than the person's while a PIN is
 * being typed keeps the rest of the typing and the presses from the window
 * below until the typing pauses (kwl_key_view_drain).
 */

#include "userland/desktop/wayland/key-ask.h"

#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"
#include "userland/desktop/wayland/key-ask-secret.h"
#include "userland/desktop/wayland/key-ask-view.h"
#include "userland/desktop/wayland/key-rules.h"
#include "userland/desktop/wayland/key-states.h"
#include "userland/desktop/wayland/key-text.h"
#include "userland/desktop/wayland/typed-character.h"
#include "data.h"
#include "extras.h"
#include "popup.h"
#include "tablet.h"
#include "touch.h"

#include <string.h>

/* How long a state is on screen before what accepts may act (ms). */
#define KEY_VIEW_ARM_MS		500U

/* The least a request's time for the card to say that it is nearly over, and how long before its end (ms). */
#define KEY_VIEW_LATE_WHOLE_MS	60000U
#define KEY_VIEW_LATE_LEFT_MS	(KWL_KEY_VIEW_LATE_SECONDS * 1000U)

/* How long the typing has to pause before a PIN's field takes it, and how long a repeating key holds it back (ms). */
#define KEY_VIEW_PAUSE_MS	500U
#define KEY_VIEW_PAUSE_MAX_MS	5000U

/* What is kept after the dialog went under a PIN: how long after the last input, and at the most (ms). */
#define KEY_VIEW_DRAIN_QUIET_MS	700U
#define KEY_VIEW_DRAIN_MAX_MS	10000U

/* The codes of the keys whose release still belongs to the dialog. */
#define KEY_VIEW_KEYS		768U

/* The evdev codes the dialog takes apart from the characters. */
#define KEY_VIEW_ESC		1U
#define KEY_VIEW_BACKSPACE	14U
#define KEY_VIEW_TAB		15U
#define KEY_VIEW_ENTER		28U
#define KEY_VIEW_SPACE		57U
#define KEY_VIEW_KPENTER	96U
#define KEY_VIEW_UP		103U
#define KEY_VIEW_DOWN		108U

/* The depressed modifiers in the seat's masks. */
#define KEY_VIEW_SHIFT		0x01U
#define KEY_VIEW_CONTROL	0x04U
#define KEY_VIEW_ALT		0x08U
#define KEY_VIEW_SUPER		0x40U

/* The most items the keys' choice moves among: the field, its arrow, the accounts' rows, OK and Cancel. */
#define KEY_VIEW_CHOICES	(2U + KWL_KEY_ASK_ACCOUNT_ROWS + 2U)

/* The dialog, and the keys and buttons pressed on it whose release is still its too. */
static struct kwl_key_view key_view;
static uint8_t key_view_held[KEY_VIEW_KEYS / 8U];
static uint32_t key_view_buttons;

/* The rest of a PIN's typing after the dialog went: whether it is still kept, the latest time, and its last input. */
static unsigned key_view_drain_on;
static uint64_t key_view_drain_end_ms;
static uint64_t key_view_drain_input_ms;

static int key_view_row_shown(unsigned row);
static int key_view_inside(const int32_t *rect, int32_t x, int32_t y);
static int key_view_hit(int32_t x, int32_t y);
static void key_view_damage(struct kwl_server *server, int item);
static void key_view_hover(struct kwl_server *server);
static void key_view_press(struct kwl_server *server, int item);
static void key_view_pad_press(struct kwl_server *server, unsigned index);
static void key_view_activate(struct kwl_server *server, int item, const char *why);
static void key_view_confirm(struct kwl_server *server);
static void key_view_choose(struct kwl_server *server, unsigned row);
static void key_view_move(struct kwl_server *server, int back);
static int key_view_type(struct kwl_server *server, uint32_t key);
static int key_view_after_key(struct kwl_server *server, uint32_t key, uint32_t state, int held);
static int key_view_guarded(struct kwl_server *server, uint32_t state);
static void key_view_names(struct kwl_server *server, const struct key_ask_request *request);
static void key_view_relist(void);
static void key_view_single_spaces(char *text);
static size_t key_view_space(const char *text);
static int key_view_moved(const struct kwl_key_ask_layout *layout);
static void key_view_clean(char *out, size_t size, const char *text, size_t characters);

/*
 * Opens the dialog of a request whose relying party is checked: what holds
 * the input lets go of it, then the clients lose the keyboard and the
 * pointer to the dialog.  Returns 0, or an errno value when the PIN's field
 * cannot be made.
 */
int
kwl_key_view_open(
	struct kwl_server *server,
	const struct key_ask_request *request)
{
	int error;

	/* The PIN's field first: without it there is no dialog. */
	error = kwl_key_secret_open();
	if (error != 0)
		return error;

	/* A popup's grab, a drag and drop, a window's move or resize, the fingers and the pens let go. */
	kwl_popup_dismiss_grab(server);
	if (server->dnd_active)
		kwl_data_drag_cancel(server);

	/* Ends the grabs the dialog would be under. */
	kwl_seat_grabs_end(server);
	kwl_touch_cancel(server, "key");
	kwl_tablet_cancel(server);

	/* The dialog from now, looking for keys, with Cancel chosen; it takes the input itself. */
	key_view_drain_on = 0U;
	memset(&key_view, 0, sizeof(key_view));
	key_view.open = 1U;
	key_view.opened_ms = kwl_milliseconds();
	key_view.state = KWL_KEY_STATE_WAIT;
	key_view.focus = KEY_VIEW_CANCEL;
	key_view.pressed = KEY_VIEW_NONE;
	key_view.hover = KEY_VIEW_UNKNOWN;
	kwl_keypad_reset(&key_view.keypad, 0U);
	key_view_names(server, request);

	/* A request of a minute or more says once that half a minute is left. */
	if (request->timeout_ms >= KEY_VIEW_LATE_WHOLE_MS)
		key_view.late_ms = request->due_ms - KEY_VIEW_LATE_LEFT_MS;

	/* No client has the keyboard or the pointer while it shows (seat.c), and the cursor is the compositor's arrow. */
	kwl_seat_focus(server);
	kwl_seat_pointer_update(server);
	kwl_cursor_frame(server, 0U);
	server->dirty = 1;

	/* Succeeded: it shows from the next frame. */
	return 0;
}

/* Closes the dialog, empties the PIN's field and forgets the accounts' names; the window on top gets the keyboard back. */
void
kwl_key_view_close(
	struct kwl_server *server)
{
	/* What was typed and what the keys named goes, whether or not it shows. */
	kwl_key_secret_wipe();
	memset(key_view.accounts, 0, sizeof(key_view.accounts));
	key_view.account_count = 0U;
	if (!key_view.open)
		return;

	/* The dialog goes. */
	key_view.open = 0U;
	key_view.laid_out = 0U;
	key_view.pressed = KEY_VIEW_NONE;

	/* The keyboard's focus as it would be without it. */
	kwl_seat_focus(server);
	server->dirty = 1;
}

/*
 * Keeps the rest of what is being typed and pressed from the window below,
 * after the dialog went under a PIN for a reason other than the person's:
 * until the input pauses for KEY_VIEW_DRAIN_QUIET_MS or an Enter or Esc,
 * and at most KEY_VIEW_DRAIN_MAX_MS.
 */
void
kwl_key_view_drain(
	void)
{
	uint64_t now;

	/* From now. */
	now = kwl_milliseconds();
	key_view_drain_on = 1U;
	key_view_drain_end_ms = now + KEY_VIEW_DRAIN_MAX_MS;
	key_view_drain_input_ms = now;
}

/* Tells whether the rest of a PIN's typing is still kept from the window below. */
int
kwl_key_view_draining(
	struct kwl_server *server)
{
	uint64_t now;

	/* Nothing is kept. */
	if (!key_view_drain_on)
		return 0;

	/* A new dialog, the lock screen and the login screen take the input themselves. */
	if (key_view.open || server->locked || server->greeter) {
		key_view_drain_on = 0U;
		return 0;
	}

	/* The input paused, or it went on for as long as it may. */
	now = kwl_milliseconds();
	if (now >= key_view_drain_input_ms + KEY_VIEW_DRAIN_QUIET_MS || now >= key_view_drain_end_ms) {
		key_view_drain_on = 0U;
		return 0;
	}

	/* Succeeded: still kept. */
	return 1;
}

/*
 * Shows a state the keys report, with its counts.  A new state empties the
 * field, starts the keypad over, moves the keys' choice to the field or
 * Cancel and waits to be seen again; the same state changes the counts alone.
 */
void
kwl_key_view_state(
	struct kwl_server *server,
	unsigned state,
	unsigned notice,
	unsigned keys,
	unsigned retries,
	int wrong,
	unsigned accounts)
{
	unsigned before;
	unsigned relisted;

	/* Only a dialog that shows. */
	if (!key_view.open)
		return;

	/* The list of accounts as it was, and whether a name of it changed. */
	before = key_view.account_count;
	relisted = key_view.relisted;
	key_view.relisted = 0U;

	/* The counts, of this state or the new one. */
	if (accounts > KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX)
		accounts = KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX;

	/* Takes the key's state. */
	key_view.keys = keys;
	key_view.retries = retries;
	key_view.wrong = wrong;
	key_view.account_count = accounts;
	server->dirty = 1;

	/* A key that was there is asked for again when it goes; one that is not registered asks for another. */
	switch (state) {
	case KWL_KEY_STATE_TOUCH:
	case KWL_KEY_STATE_PIN:
	case KWL_KEY_STATE_CHECKING:
	case KWL_KEY_STATE_REPLUG:
		key_view.had_key = 1U;
		break;
	case KWL_KEY_STATE_WRONG_KEY:
		key_view.had_key = 0U;
		break;
	default:
		break;
	}

	if (state == key_view.state && notice == key_view.notice && state != KWL_KEY_STATE_PIN) {
		/* Another list of accounts under the same state: what was held chose on the old one. */
		if (state == KWL_KEY_STATE_ACCOUNT && (relisted != 0U || accounts != before))
			key_view_relist();
		return;
	}

	/* A new screen (each asking for a PIN is one): nothing typed or held carries over, and it is not armed until it has been seen. */
	kwl_key_secret_wipe();
	kwl_keypad_reset(&key_view.keypad, 0U);
	key_view.state = state;
	key_view.notice = notice;
	key_view.too_short = 0U;
	key_view.account_page = 0U;
	key_view.typing_ms = 0U;
	key_view.typing_dropped = 0U;
	if (state == KWL_KEY_STATE_PIN) {
		key_view.typing_ms = kwl_milliseconds();
		key_view.typing_since_ms = key_view.typing_ms;
	}

	/* A press on Cancel stays. */
	if (key_view.pressed != KEY_VIEW_CANCEL)
		key_view.pressed = KEY_VIEW_NONE;

	/* Forgets what was hovered and armed. */
	key_view.hover = KEY_VIEW_UNKNOWN;
	key_view.state_ms = 0U;
	key_view.armed_drawn = 0U;
	key_view.focus = KEY_VIEW_CANCEL;
	if (state == KWL_KEY_STATE_PIN)
		key_view.focus = KEY_VIEW_FIELD;
}

/* Keeps one account's names, as the keys gave them. */
void
kwl_key_view_account(
	unsigned index,
	const struct kl_backend_security_key_account *account)
{
	struct kwl_key_view_account *slot;
	struct kwl_key_view_account kept;
	size_t length;
	int name_differs;
	int display_differs;

	/* Within the list. */
	if (index >= KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX)
		return;

	/* The names, made fit to be drawn; the key may have left them unended. */
	length = strnlen(account->name, sizeof(account->name));
	(void)kwl_key_text_clean(kept.name, sizeof(kept.name), account->name, length, KWL_KEY_VIEW_NAME_CHARACTERS);
	length = strnlen(account->display_name, sizeof(account->display_name));
	(void)kwl_key_text_clean(kept.display_name, sizeof(kept.display_name), account->display_name, length,
	    KWL_KEY_VIEW_NAME_CHARACTERS);

	/* Another name in the row makes another list. */
	slot = &key_view.accounts[index];
	name_differs = strcmp(slot->name, kept.name);
	display_differs = strcmp(slot->display_name, kept.display_name);
	if (name_differs != 0 || display_differs != 0)
		key_view.relisted = 1U;
	*slot = kept;
}

/*
 * Tells whether a PIN may still be being typed: its field shows, or the keys
 * are being waited for again within a moment of the last input to it.
 */
int
kwl_key_view_typing(
	void)
{
	uint64_t now;

	/* Nothing shows. */
	if (!key_view.open)
		return 0;

	/* The field itself. */
	if (key_view.state == KWL_KEY_STATE_PIN)
		return 1;

	/* A wait that cut the typing off (a key that left or came back). */
	now = kwl_milliseconds();
	if (key_view.state == KWL_KEY_STATE_WAIT && key_view.pin_input_ms != 0U &&
	    now < key_view.pin_input_ms + KEY_VIEW_DRAIN_QUIET_MS)
		return 1;

	/* No PIN is being typed. */
	return 0;
}

/* Gives the state shown, or 0 without a dialog. */
unsigned
kwl_key_view_state_now(
	void)
{
	if (!key_view.open)
		return 0U;

	/* Gives the state. */
	return key_view.state;
}

/* Gives when the dialog was first drawn, or 0 before that. */
uint64_t
kwl_key_view_first_ms(
	void)
{
	return key_view.first_ms;
}

/*
 * Gives when the dialog is to be drawn again, because it becomes armed or
 * because its time is nearly over, or UINT64_MAX when it is not.
 */
uint64_t
kwl_key_view_due_ms(
	void)
{
	uint64_t until;
	uint64_t late;

	/* Nothing without a dialog. */
	if (!key_view.open)
		return UINT64_MAX;

	/* The places of a changed screen are to be drawn whole at once: no press is taken until a frame showed them. */
	if (key_view.refit)
		return 0U;

	/* The line saying that the time is nearly over, once. */
	late = UINT64_MAX;
	if (key_view.late_ms != 0U && !key_view.late_drawn)
		late = key_view.late_ms;

	/* Nothing else waits before the state was drawn, or once it was drawn armed. */
	if (key_view.state_ms == 0U || key_view.armed_drawn)
		return late;

	/* While the PIN's field waits, the time it stops waiting; else the time it arms. */
	until = key_view.state_ms + KEY_VIEW_ARM_MS;
	if (key_view.typing_ms != 0U)
		until = key_view.typing_ms + KEY_VIEW_PAUSE_MS;

	/* Succeeded: the sooner of the two. */
	if (late < until)
		return late;
	return until;
}

/*
 * Lets go of what is held and lays the card out again, for the screen's size
 * or turning changes: the next frame draws the new places, and no press is
 * taken until they have been seen for a moment.  The rest of the dialog, the
 * PIN typed among it, stays.
 */
void
kwl_key_view_refit(
	void)
{
	/* Only a dialog that shows. */
	if (!key_view.open)
		return;

	/* What a finger or the pointer is on may be somewhere else now. */
	key_view.pressed = KEY_VIEW_NONE;
	key_view.hover = KEY_VIEW_UNKNOWN;
	key_view.laid_out = 0U;

	/* The time the new places count from is the next frame's. */
	key_view.refit = 1U;
	key_view.settled_ms = 0U;
}

/* Gives the dialog's state to the drawing. */
const struct kwl_key_view *
kwl_key_view_get(
	void)
{
	return &key_view;
}

/* Gives how many rows of accounts the card has: the accounts while four or fewer, else four and "More accounts". */
unsigned
kwl_key_view_rows(
	void)
{
	struct kwl_key_screen screen;
	int error;

	/* Only a state that lists them. */
	error = kwl_key_state_screen(key_view.state, key_view.notice, &screen);
	if (error != 0 || (screen.fields & KWL_KEY_FIELD_ACCOUNTS) == 0U)
		return 0U;

	/* A page of them, and the row that turns it. */
	if (key_view.account_count > KWL_KEY_VIEW_PAGE)
		return KWL_KEY_ASK_ACCOUNT_ROWS;

	/* Gives the count. */
	return key_view.account_count;
}

/*
 * Tells whether the PIN's field still waits at now for the typing to pause,
 * and ends the waiting once it paused or went on for as long as it may.
 */
int
kwl_key_view_waiting(
	uint64_t now)
{
	if (!key_view.open || key_view.typing_ms == 0U)
		return 0;

	/* A field not drawn yet takes nothing. */
	if (key_view.state_ms == 0U)
		return 1;

	/* The typing paused. */
	if (now >= key_view.typing_ms + KEY_VIEW_PAUSE_MS) {
		key_view.typing_ms = 0U;
		return 0;
	}

	/* Succeeded: still waiting. */
	return 1;
}

/* Tells whether what accepts may act: the state has been on screen long enough, and the field waits no more. */
int
kwl_key_view_armed(
	uint64_t now)
{
	int waiting;

	/* Nothing shows. */
	if (!key_view.open)
		return 0;

	/* A PIN's field still waiting accepts nothing. */
	waiting = kwl_key_view_waiting(now);
	if (waiting || key_view.state_ms == 0U)
		return 0;

	/* What accepts is armed only after a moment. */
	if (now < key_view.state_ms + KEY_VIEW_ARM_MS)
		return 0;

	/* Succeeded: armed. */
	return 1;
}

/*
 * Takes the placement the drawing laid out, and lays the keypad's keys out in
 * it.  An account or a button that moves while its state is on screen is let
 * go and seen again, as after a change of the screen.
 */
void
kwl_key_view_place(
	const struct kwl_key_ask_layout *layout)
{
	int moved;

	/* What a press was on may be somewhere else now. */
	moved = key_view_moved(layout);
	if (moved)
		kwl_key_view_refit();

	/* The frame's placement, which the input is read against from now. */
	key_view.layout = *layout;
	key_view.laid_out = 1U;

	/* The side is kept for the next change of the screen. */
	key_view.side = layout->space.side;

	/* The keypad, when the card has one. */
	key_view.pad_count = 0U;
	if (layout->keypad[3] > 0) {
		key_view.pad_count = kwl_keypad_layout(&key_view.keypad, layout->keypad[0], layout->keypad[1], layout->keypad[2],
		    key_view.pad_keys, KWL_KEYPAD_KEYS);
	}
}

/* Notes that a frame drew the dialog at now: the first one, the state's first one, and an armed one. */
void
kwl_key_view_drawn(
	uint64_t now)
{
	int armed;

	/* The new places after a change of the screen count from here. */
	if (key_view.refit) {
		key_view.refit = 0U;
		key_view.settled_ms = now;
	}

	/* The line saying that the time is nearly over is on screen. */
	if (key_view.late_ms != 0U && now >= key_view.late_ms)
		key_view.late_drawn = 1U;

	/* Remembers when the dialog first showed. */
	if (key_view.first_ms == 0U)
		key_view.first_ms = now;

	/* Remembers when this state began; the PIN's field waits from then. */
	if (key_view.state_ms == 0U) {
		key_view.state_ms = now;
		if (key_view.typing_ms != 0U) {
			key_view.typing_ms = now;
			key_view.typing_since_ms = now;
		}
	}

	/* Arms the buttons once they have shown long enough. */
	armed = kwl_key_view_armed(now);
	if (armed)
		key_view.armed_drawn = 1U;
}

/*
 * Takes a button while the dialog shows: the keypad's keys act as they are
 * pressed, the rest as a press on them is let go there.  Returns 1 when the
 * button was the dialog's: every one while it shows and the screen is not
 * locked, the release of one pressed on it, and a press while the rest of a
 * PIN's typing is kept.
 */
int
kwl_key_ask_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	uint32_t bit;
	int drained;
	int choice;
	int item;

	/* The lock screen has the buttons once the screen is locked. */
	if (server->locked)
		return 0;

	/* Without the dialog: the release of a button pressed on it, and a press while a PIN's typing is kept. */
	bit = 1U << (button % 32U);
	if (!key_view.open) {
		if (state == 0U && (key_view_buttons & bit) != 0U) {
			key_view_buttons &= ~bit;
			return 1;
		}

		/* A release of a button the dialog never had is the window's. */
		if (state == 0U)
			return 0;

		/* A press is the window's once nothing is kept. */
		drained = kwl_key_view_draining(server);
		if (!drained) {
			key_view_buttons &= ~bit;
			return 0;
		}

		/* Kept, and the input goes on; lent input is kept but changes nothing. */
		key_view_buttons |= bit;
		if (!server->input_lent)
			key_view_drain_input_ms = kwl_milliseconds();

		/* Succeeded: the press is kept. */
		return 1;
	}

	/* Lent input is no one's hand: it neither presses nor takes anything. */
	if (server->input_lent)
		return 1;

	/* Its release is the dialog's even after the dialog goes. */
	if (state != 0U)
		key_view_buttons |= bit;
	else
		key_view_buttons &= ~bit;

	/* Only the left button (a finger's tap and a pen's touch are one) acts. */
	if (button != KWL_BUTTON_LEFT)
		return 1;

	/* Reads what is under the pointer. */
	item = key_view_hit(server->pointer_x, server->pointer_y);

	/* A press holds what it is on; a release on what its press held takes it (the keypad's keys acted already). */
	if (state != 0U) {
		key_view_press(server, item);
	} else {
		choice = key_view.pressed;
		key_view.pressed = KEY_VIEW_NONE;
		server->dirty = 1;
		if (choice >= 0 && choice < KEY_VIEW_KEYPAD && item == choice)
			key_view_activate(server, choice, "press");
	}

	/* A finger's tap placed the pointer with no motion: what is under it now, while the dialog shows. */
	if (key_view.open)
		key_view_hover(server);

	/* Succeeded: the button was the dialog's. */
	return 1;
}

/* Takes the pointer's motion while the dialog shows (what is under it is drawn lit).  Returns 1 when it was the dialog's. */
int
kwl_key_ask_motion(
	struct kwl_server *server)
{
	/* Only while it shows and the screen is not locked. */
	if (!key_view.open || server->locked)
		return 0;

	/* What is under the pointer is drawn lit. */
	key_view_hover(server);

	/* Succeeded: the motion was the dialog's. */
	return 1;
}

/*
 * Takes a key while the dialog shows: Esc cancels, Enter and Space take the
 * keys' choice once armed, Tab and the arrows move it, and in the PIN's
 * state the characters and Backspace write the field.  The release of a key
 * pressed while it showed is its too, after it closed, and so is what is
 * typed while the rest of a PIN's typing is kept.  Returns 1 when the key
 * was the dialog's (every one while it shows and the screen is not locked).
 */
int
kwl_key_ask_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	uint64_t now;
	uint8_t bit;
	int taken;
	int held;
	int armed;
	int enter;
	int pin;
	int back;
	int guarded;

	/* Whether the dialog had the press of the key (only the codes it keeps). */
	bit = (uint8_t)(1U << (key % 8U));
	held = 0;
	if (key < KEY_VIEW_KEYS && (key_view_held[key / 8U] & bit) != 0U)
		held = 1;

	/* Its release goes nowhere else. */
	if (state == 0U && held) {
		key_view_held[key / 8U] &= (uint8_t)~bit;
		return 1;
	}

	/* Without the dialog: what is kept after it went. */
	if (!key_view.open) {
		taken = key_view_after_key(server, key, state, held);
		return taken;
	}

	/* The lock screen has the keys once the screen is locked. */
	if (server->locked)
		return 0;

	/* A key pressed now is the dialog's until it is let go. */
	if (state == 1U && key < KEY_VIEW_KEYS)
		key_view_held[key / 8U] |= bit;

	/* A PIN's field takes nothing until the typing pauses. */
	pin = key_view.state == KWL_KEY_STATE_PIN;
	if (pin && state != 0U)
		key_view.pin_input_ms = kwl_milliseconds();

	/* Whether it still waits for that. */
	guarded = key_view_guarded(server, state);

	/* A repeating Backspace erases; nothing else repeats. */
	if (state == 2U && key == KEY_VIEW_BACKSPACE && pin && !guarded) {
		kwl_key_secret_erase();
		key_view.too_short = 0U;
		server->dirty = 1;
		return 1;
	}

	/* Only a press is acted on. */
	if (state != 1U)
		return 1;

	/* Esc cancels at once. */
	if (key == KEY_VIEW_ESC) {
		kwl_key_ask_close(server, KWL_KEY_CLOSE_CANCEL, "escape");
		return 1;
	}

	/* Until the typing pauses, no character and no Enter; the keys that move the choice act. */
	if (guarded && key != KEY_VIEW_TAB && key != KEY_VIEW_UP && key != KEY_VIEW_DOWN)
		return 1;

	/* Enter, and Space outside the field, take the keys' choice once armed. */
	now = kwl_milliseconds();
	armed = kwl_key_view_armed(now);
	enter = key == KEY_VIEW_ENTER || key == KEY_VIEW_KPENTER;
	if (enter || (key == KEY_VIEW_SPACE && !pin)) {
		if (armed)
			key_view_activate(server, key_view.focus, "key");

		/* The key is the dialog's. */
		return 1;
	}

	/* Tab and the arrows move the keys' choice; Shift and the up arrow go back. */
	if (key == KEY_VIEW_TAB || key == KEY_VIEW_UP || key == KEY_VIEW_DOWN) {
		back = key == KEY_VIEW_UP;
		if (key == KEY_VIEW_TAB && (server->modifiers & KEY_VIEW_SHIFT) != 0U)
			back = 1;

		/* Moves the focus. */
		key_view_move(server, back);
		return 1;
	}

	/* The PIN's field takes the rest. */
	if (!pin)
		return 1;

	/* Space on an unarmed item does nothing. */
	if (key == KEY_VIEW_SPACE && !armed)
		return 1;

	/* Space on Cancel cancels. */
	if (key == KEY_VIEW_SPACE && key_view.focus == KEY_VIEW_CANCEL) {
		key_view_activate(server, KEY_VIEW_CANCEL, "key");
		return 1;
	}

	/* Succeeded: typed, or nothing. */
	(void)key_view_type(server, key);
	return 1;
}

/*
 * A key while the dialog is not open: a repeat of one it took is still its
 * own, and while the rest of a PIN's typing is kept every press goes nowhere,
 * an Enter or Esc ending that.  A release of a key pressed before is the
 * window's.  Returns 1 when the key goes to no window.
 */
static int
key_view_after_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state,
	int held)
{
	uint8_t bit;
	int drained;
	int ends;

	/* A held key of the dialog's repeats into no window. */
	if (state == 2U && held)
		return 1;

	/* The release of a key the dialog never had is the window's. */
	if (state == 0U)
		return 0;

	/* A press is the window's once nothing is kept. */
	bit = (uint8_t)(1U << (key % 8U));
	drained = kwl_key_view_draining(server);
	if (!drained) {
		if (state == 1U && key < KEY_VIEW_KEYS)
			key_view_held[key / 8U] &= (uint8_t)~bit;

		/* Not the dialog's. */
		return 0;
	}

	/* The input goes on, and its release is kept too. */
	if (state == 1U && key < KEY_VIEW_KEYS)
		key_view_held[key / 8U] |= bit;

	/* Lent input is kept but changes nothing. */
	if (server->input_lent)
		return 1;

	/* The pause is counted from here. */
	key_view_drain_input_ms = kwl_milliseconds();

	/* Enter or Esc ends what was being typed. */
	ends = key == KEY_VIEW_ENTER || key == KEY_VIEW_KPENTER || key == KEY_VIEW_ESC;
	if (state == 1U && ends)
		key_view_drain_on = 0U;

	/* Succeeded: kept. */
	return 1;
}

/*
 * Tells whether the PIN's field still waits for the typing to pause, and
 * starts the pause over at each key pressed or repeating (or keypad key
 * tapped) meanwhile, which the card then asks to stop.
 */
static int
key_view_guarded(
	struct kwl_server *server,
	uint32_t state)
{
	uint64_t now;
	int waiting;

	/* Only a PIN's field waits. */
	now = kwl_milliseconds();
	waiting = kwl_key_view_waiting(now);
	if (!waiting)
		return 0;

	/* A press starts the pause over, and a repeating key for a while; a release does not count. */
	if (state == 1U || (state == 2U && now < key_view.typing_since_ms + KEY_VIEW_PAUSE_MAX_MS)) {
		key_view.typing_ms = now;
		key_view.typing_dropped = 1U;
		server->dirty = 1;
	}

	/* Succeeded: still waiting. */
	return 1;
}

/* Tells whether a row of the accounts holds something: an account of the page, or "More accounts". */
static int
key_view_row_shown(
	unsigned row)
{
	unsigned rows;

	/* Only a row that is shown can be chosen. */
	rows = kwl_key_view_rows();
	if (row >= rows)
		return 0;

	/* The last row is the next page when there are more. */
	if (rows == KWL_KEY_ASK_ACCOUNT_ROWS && row == KWL_KEY_VIEW_PAGE)
		return 1;

	/* A row past the end chooses nothing. */
	if (key_view.account_page * KWL_KEY_VIEW_PAGE + row >= key_view.account_count)
		return 0;

	/* Succeeded: the row is chosen. */
	return 1;
}

/* Tells whether a point is within a rectangle of some height. */
static int
key_view_inside(
	const int32_t *rect,
	int32_t x,
	int32_t y)
{
	if (rect[3] <= 0)
		return 0;

	/* Outside its sides. */
	if (x < rect[0] || x >= rect[0] + rect[2])
		return 0;

	/* Above or below it. */
	if (y < rect[1] || y >= rect[1] + rect[3])
		return 0;

	/* Succeeded: inside. */
	return 1;
}

/* Gives what the point is on in the last drawn frame (enum key_view_item), KEY_VIEW_NONE for nothing that acts. */
static int
key_view_hit(
	int32_t x,
	int32_t y)
{
	struct kwl_key_screen screen;
	unsigned row;
	int index;
	int inside;
	int shown;
	int error;

	/* Nothing is anywhere before the first frame. */
	if (!key_view.laid_out)
		return KEY_VIEW_NONE;

	/* Nothing is hit on a state with no screen. */
	error = kwl_key_state_screen(key_view.state, key_view.notice, &screen);
	if (error != 0)
		return KEY_VIEW_NONE;

	/* The PIN's keypad, field and arrow. */
	if ((screen.fields & KWL_KEY_FIELD_PIN) != 0U) {
		if (key_view.layout.keypad[3] > 0) {
			index = kwl_keypad_hit(key_view.pad_keys, key_view.pad_count, x, y);
			if (index >= 0)
				return KEY_VIEW_KEYPAD + index;
		}

		/* The field takes the press. */
		inside = key_view_inside(key_view.layout.field, x, y);
		if (inside)
			return KEY_VIEW_FIELD;

		/* So does the confirm button. */
		inside = key_view_inside(key_view.layout.confirm, x, y);
		if (inside)
			return KEY_VIEW_CONFIRM;
	}

	/* The accounts' rows. */
	for (row = 0U; row < key_view.layout.accounts && row < KWL_KEY_ASK_ACCOUNT_ROWS; row++) {
		shown = key_view_row_shown(row);
		inside = key_view_inside(key_view.layout.account[row], x, y);
		if (shown && inside)
			return KEY_VIEW_ACCOUNT + (int)row;
	}

	/* Cancel or Close, and OK where the state has one beside it. */
	inside = key_view_inside(key_view.layout.button[1], x, y);
	if (key_view.layout.buttons >= 1U && inside)
		return KEY_VIEW_CANCEL;

	/* An excluded key's OK is the first button. */
	inside = key_view_inside(key_view.layout.button[0], x, y);
	if (key_view.layout.buttons >= 2U && key_view.state == KWL_KEY_STATE_EXCLUDED && inside)
		return KEY_VIEW_OK;

	/* Nothing there. */
	return KEY_VIEW_NONE;
}

/*
 * Marks what an item (enum key_view_item) shows its hover on, a pixel around
 * it, as damage for the next frame: nothing for none or the field.
 */
static void
key_view_damage(
	struct kwl_server *server,
	int item)
{
	const int32_t *rect;
	unsigned index;

	/* The rectangle the drawing last placed it in. */
	rect = NULL;
	if (item == KEY_VIEW_CONFIRM) {
		rect = key_view.layout.confirm;
	} else if (item == KEY_VIEW_CANCEL) {
		rect = key_view.layout.button[1];
	} else if (item == KEY_VIEW_OK) {
		rect = key_view.layout.button[0];
	} else if (item >= KEY_VIEW_KEYPAD) {
		index = (unsigned)(item - KEY_VIEW_KEYPAD);
		if (index < key_view.pad_count)
			rect = key_view.pad_keys[index].rect;
	} else if (item >= KEY_VIEW_ACCOUNT) {
		index = (unsigned)(item - KEY_VIEW_ACCOUNT);
		if (index < key_view.layout.accounts)
			rect = key_view.layout.account[index];
	}

	/* Nothing to draw for it. */
	if (rect == NULL)
		return;

	/* Its rectangle. */
	kwl_damage_rect(server, rect[0] - 1, rect[1] - 1, rect[0] + rect[2] + 1, rect[1] + rect[3] + 1);
}

/*
 * Keeps what is under the pointer as the hover.  Only a change of it is
 * drawn again: the two things alone once a whole frame showed the dialog
 * armed, everything before that, over a changed screen, or when what the
 * frame showed lit is not known.
 */
static void
key_view_hover(
	struct kwl_server *server)
{
	int item;

	/* A change of what is under the pointer. */
	item = key_view_hit(server->pointer_x, server->pointer_y);
	if (item != key_view.hover) {
		if (key_view.hover == KEY_VIEW_UNKNOWN || !key_view.armed_drawn || key_view.refit || !key_view.laid_out) {
			server->dirty = 1;
		} else {
			key_view_damage(server, key_view.hover);
			key_view_damage(server, item);
		}
	}

	/* What the next change is compared with. */
	key_view.hover = item;
}

/* A press: a keypad's key acts at once, the field takes the keys' choice, the rest is held until let go. */
static void
key_view_press(
	struct kwl_server *server,
	int item)
{
	uint64_t now;
	int guarded;
	int armed;

	/* No press is taken before the places of a changed screen have been seen: it may be meant for what was there. */
	now = kwl_milliseconds();
	if (key_view.refit)
		return;
	if (key_view.settled_ms != 0U && now < key_view.settled_ms + KEY_VIEW_ARM_MS)
		return;

	/* The keypad's key, lit while held; one tapped while the field waits is not the PIN's. */
	if (item >= KEY_VIEW_KEYPAD) {
		key_view.pin_input_ms = kwl_milliseconds();
		guarded = key_view_guarded(server, 1U);
		if (guarded)
			return;

		/* Lit, and what it does. */
		key_view.pressed = item;
		server->dirty = 1;
		key_view_pad_press(server, (unsigned)(item - KEY_VIEW_KEYPAD));
		return;
	}

	/* The field: the keys go to it. */
	if (item == KEY_VIEW_FIELD) {
		key_view.focus = KEY_VIEW_FIELD;
		server->dirty = 1;
		return;
	}

	/* Cancel at once; what accepts only once armed. */
	if (item < 0)
		return;

	/* An unarmed item takes no press. */
	armed = kwl_key_view_armed(now);
	if (item != KEY_VIEW_CANCEL && !armed)
		return;

	/* Holds the item for the release. */
	key_view.pressed = item;
	server->dirty = 1;
}

/* Does what a keypad's key does, then lays the keys out again for the face it left. */
static void
key_view_pad_press(
	struct kwl_server *server,
	unsigned index)
{
	enum kwl_keypad_action action;
	uint64_t now;
	char character;
	int armed;

	/* A key of the frame the person saw. */
	if (index >= key_view.pad_count)
		return;

	/* Presses the key of the pad. */
	character = '\0';
	action = kwl_keypad_press(&key_view.keypad, &key_view.pad_keys[index], &character);

	/* A character or Backspace writes the field; the face's keys changed the keypad already. */
	if (action == KWL_KEYPAD_CHARACTER) {
		(void)kwl_key_secret_add(character);
		key_view.too_short = 0U;
	} else if (action == KWL_KEYPAD_BACKSPACE) {
		kwl_key_secret_erase();
		key_view.too_short = 0U;
	}

	/* The keys of the face now shown, so that the next finger lands on them. */
	if (key_view.layout.keypad[3] > 0) {
		key_view.pad_count = kwl_keypad_layout(&key_view.keypad, key_view.layout.keypad[0], key_view.layout.keypad[1],
		    key_view.layout.keypad[2], key_view.pad_keys, KWL_KEYPAD_KEYS);
	}

	/* Redraws the dialog. */
	server->dirty = 1;

	/* The keypad's OK confirms, once armed. */
	if (action != KWL_KEYPAD_ENTER)
		return;

	/* Arms the buttons once they have shown long enough. */
	now = kwl_milliseconds();
	armed = kwl_key_view_armed(now);
	if (armed)
		key_view_confirm(server);
}

/* Does what an item does (a press let go on it, or the keys' choice taken). */
static void
key_view_activate(
	struct kwl_server *server,
	int item,
	const char *why)
{
	/* Each item. */
	switch (item) {
	case KEY_VIEW_FIELD:
	case KEY_VIEW_CONFIRM:
		key_view_confirm(server);
		break;
	case KEY_VIEW_CANCEL:
		kwl_key_ask_close(server, KWL_KEY_CLOSE_CANCEL, why);
		break;
	case KEY_VIEW_OK:
		kwl_key_ask_confirm(server);
		break;
	default:
		if (item >= KEY_VIEW_ACCOUNT && item < KEY_VIEW_ACCOUNT + (int)KWL_KEY_ASK_ACCOUNT_ROWS)
			key_view_choose(server, (unsigned)(item - KEY_VIEW_ACCOUNT));

		break;
	}
}

/* Sends the PIN typed, once it is long enough; a shorter one stays in the field and is not sent. */
static void
key_view_confirm(
	struct kwl_server *server)
{
	unsigned length;

	/* Only while the PIN is asked for. */
	if (key_view.state != KWL_KEY_STATE_PIN)
		return;

	/* A PIN shorter than CTAP lets one be would only be refused. */
	length = kwl_key_secret_length();
	if (length < KWL_KEY_SECRET_MIN) {
		key_view.too_short = 1U;
		server->dirty = 1;
		return;
	}

	/* Succeeded: handed to the keys. */
	kwl_key_ask_pin(server);
}

/* Takes a row of the accounts: "More accounts" turns the page, another row chooses its account. */
static void
key_view_choose(
	struct kwl_server *server,
	unsigned row)
{
	unsigned pages;
	unsigned index;
	int shown;

	/* Only a row that holds something. */
	shown = key_view_row_shown(row);
	if (!shown)
		return;

	/* The next page, around to the first. */
	if (key_view.account_count > KWL_KEY_VIEW_PAGE && row == KWL_KEY_VIEW_PAGE) {
		pages = (key_view.account_count + KWL_KEY_VIEW_PAGE - 1U) / KWL_KEY_VIEW_PAGE;
		key_view.account_page = (key_view.account_page + 1U) % pages;
		server->dirty = 1;
		return;
	}

	/* Succeeded: the account. */
	index = key_view.account_page * KWL_KEY_VIEW_PAGE + row;
	kwl_key_ask_account(server, index);
}

/* Moves the keys' choice to the next item shown, from the top: the field, its arrow, the accounts, OK, Cancel. */
static void
key_view_move(
	struct kwl_server *server,
	int back)
{
	struct kwl_key_screen screen;
	int choices[KEY_VIEW_CHOICES];
	unsigned count;
	unsigned place;
	unsigned row;
	int shown;
	int error;

	/* What the state shows that can be chosen. */
	error = kwl_key_state_screen(key_view.state, key_view.notice, &screen);
	if (error != 0)
		return;

	/* The field first, when it is there. */
	count = 0U;
	if ((screen.fields & KWL_KEY_FIELD_PIN) != 0U) {
		choices[count++] = KEY_VIEW_FIELD;
		choices[count++] = KEY_VIEW_CONFIRM;
	}

	/* Then the accounts that are shown. */
	for (row = 0U; row < KWL_KEY_ASK_ACCOUNT_ROWS; row++) {
		shown = key_view_row_shown(row);
		if (shown)
			choices[count++] = KEY_VIEW_ACCOUNT + (int)row;
	}

	/* Then the buttons. */
	if (key_view.state == KWL_KEY_STATE_EXCLUDED)
		choices[count++] = KEY_VIEW_OK;

	/* Cancel is always there. */
	choices[count++] = KEY_VIEW_CANCEL;

	/* From the choice now, or the first when it is not among them. */
	for (place = 0U; place < count; place++) {
		if (choices[place] == key_view.focus)
			break;
	}

	/* Moves one place, around the ends. */
	if (place == count) {
		place = 0U;
	} else if (back) {
		place = (place + count - 1U) % count;
	} else {
		place = (place + 1U) % count;
	}

	/* Succeeded: chosen, and drawn so. */
	key_view.focus = choices[place];
	server->dirty = 1;
}

/* Types a key into the PIN's field, or takes the last character back.  Returns 1 when the field changed. */
static int
key_view_type(
	struct kwl_server *server,
	uint32_t key)
{
	char character;
	int taken;

	/* Backspace. */
	if (key == KEY_VIEW_BACKSPACE) {
		kwl_key_secret_erase();
		key_view.too_short = 0U;
		server->dirty = 1;
		return 1;
	}

	/* Keys held with Control, Alt or Super are shortcuts, not characters. */
	if ((server->modifiers & (KEY_VIEW_CONTROL | KEY_VIEW_ALT | KEY_VIEW_SUPER)) != 0U)
		return 0;

	/* Only a character goes into the field. */
	character = kwl_typed_character(key, server->modifiers, server->locked_modifiers);
	if (character == '\0')
		return 0;

	/* Succeeded: into the field, where the keys then are. */
	taken = kwl_key_secret_add(character);
	key_view.too_short = 0U;
	key_view.focus = KEY_VIEW_FIELD;
	server->dirty = 1;
	return taken;
}

/*
 * Keeps what the card names of a request, made fit to be drawn.  The site and
 * the origins are kept whole (the drawing cuts them at their left, so that
 * what names their owner stays).
 */
static void
key_view_names(
	struct kwl_server *server,
	const struct key_ask_request *request)
{
	const struct kwl_key_client_data *data;
	const char *program;
	char host[KWL_KEY_HOST_SIZE];
	char name[KWL_KEY_ASK_NAME_SIZE];
	unsigned kind;
	int differs;
	int named;
	int error;

	/* The site, and the page's origin when its host is another name. */
	data = &request->client_data;
	if (request->rp_id != NULL)
		key_view_clean(key_view.site, sizeof(key_view.site), request->rp_id, strlen(request->rp_id));

	/* The page's origin is shown too when its host is not the site asked for. */
	error = kwl_key_origin_host(data->origin, host, sizeof(host), NULL);
	if (error == 0 && request->rp_id != NULL) {
		differs = strcmp(host, request->rp_id);
		if (differs != 0)
			key_view_clean(key_view.origin, sizeof(key_view.origin), data->origin, strlen(data->origin));
	}

	/* A frame of another origin, and the embedding page when it can be told. */
	if (data->has_top_origin || data->cross_origin)
		key_view.framed = 1U;

	/* The embedding page is named when it is another site and can be told. */
	if (data->has_top_origin) {
		error = kwl_key_top_origin(data->top_origin, &kind);
		if (error == 0 && kind == KWL_KEY_TOP_ORIGIN)
			key_view_clean(key_view.top, sizeof(key_view.top), data->top_origin, strlen(data->top_origin));
	}

	/* The program: Home's name for it, or its path; every program but the browser is warned of. */
	program = request->object->client->program;
	key_view.warn = 1U;
	if (program != NULL) {
		differs = strcmp(program, KWL_KEY_ASK_BROWSER);
		if (differs == 0)
			key_view.warn = 0U;

		/* Names the program by its application when it is one. */
		named = kwl_home_app_named(server, program, name, sizeof(name));
		if (named) {
			key_view_clean(key_view.app, sizeof(key_view.app), name, strlen(name));
			key_view_single_spaces(key_view.app);
		} else {
			key_view.app_is_path = 1U;
			key_view_clean(key_view.app, sizeof(key_view.app), program, strlen(program));
		}
	}

	/* A registration's account, and a site that asks for the key's model. */
	if (request->operation == KL_SECURITY_KEY_WIRE_OPERATION_CREATE) {
		key_view.create = 1U;
		if (request->user_name != NULL)
			key_view_clean(key_view.user, sizeof(key_view.user), request->user_name, KWL_KEY_VIEW_NAME_CHARACTERS);
	}

	/* Says when the key's make and model are asked for. */
	if (request->attestation != KL_SECURITY_KEY_WIRE_ATTESTATION_NONE)
		key_view.model = 1U;
}

/* Lets go of what is held on the list of accounts, turns to its first page and waits for the new one to be seen. */
static void
key_view_relist(
	void)
{
	/* A press on Cancel stays. */
	if (key_view.pressed != KEY_VIEW_CANCEL)
		key_view.pressed = KEY_VIEW_NONE;

	/* Arms again from the next frame, as for a new state. */
	key_view.hover = KEY_VIEW_UNKNOWN;
	key_view.account_page = 0U;
	key_view.focus = KEY_VIEW_CANCEL;
	key_view.state_ms = 0U;
	key_view.armed_drawn = 0U;
}

/*
 * Leaves one space where a name has a run of any spaces, so that no part of it
 * stands apart as if it were a line of its own.
 */
static void
key_view_single_spaces(
	char *text)
{
	size_t from;
	size_t to;
	size_t space;

	/* Copies each byte, and a space for a run of spaces of any kind. */
	to = 0U;
	from = 0U;
	while (text[from] != '\0') {
		space = key_view_space(text + from);
		if (space == 0U) {
			text[to] = text[from];
			to++;
			from++;
			continue;
		}

		/* One space, unless the last byte is one already. */
		from += space;
		if (to == 0U || text[to - 1U] != ' ') {
			text[to] = ' ';
			to++;
		}
	}

	/* Ends the shorter name. */
	text[to] = '\0';
}

/*
 * Gives how many bytes the space at text takes, 0 when no space is there: the
 * ASCII space, the no-break spaces U+00A0 and U+202F, the spaces U+2000 to
 * U+200A, U+205F and the ideographic space U+3000.
 */
static size_t
key_view_space(
	const char *text)
{
	const unsigned char *at;

	/* The one byte of ASCII, then those of two and three bytes. */
	at = (const unsigned char *)text;
	if (at[0] == ' ')
		return 1U;
	if (at[0] == 0xC2U && at[1] == 0xA0U)
		return 2U;
	if (at[0] == 0xE2U && at[1] == 0x80U && ((at[2] >= 0x80U && at[2] <= 0x8AU) || at[2] == 0xAFU))
		return 3U;
	if (at[0] == 0xE2U && at[1] == 0x81U && at[2] == 0x9FU)
		return 3U;
	if (at[0] == 0xE3U && at[1] == 0x80U && at[2] == 0x80U)
		return 3U;

	/* Succeeded: not a space. */
	return 0U;
}

/* Tells whether an account, the PIN's field, its arrow, the keypad or a button of the dialog, whose state is on screen, would be placed elsewhere. */
static int
key_view_moved(
	const struct kwl_key_ask_layout *layout)
{
	const struct kwl_key_ask_layout *seen;
	unsigned rows;
	unsigned row;
	int differs;

	/* Nothing moves before the state is seen. */
	if (!key_view.open || !key_view.laid_out || key_view.state_ms == 0U)
		return 0;

	/* The rows of accounts both have. */
	seen = &key_view.layout;
	rows = seen->accounts;
	if (layout->accounts < rows)
		rows = layout->accounts;
	for (row = 0U; row < rows; row++) {
		differs = memcmp(seen->account[row], layout->account[row], sizeof(layout->account[row]));
		if (differs != 0)
			return 1;
	}

	/* The PIN's field, where both have one. */
	if (seen->field[3] > 0 && layout->field[3] > 0) {
		differs = memcmp(seen->field, layout->field, sizeof(layout->field));
		if (differs != 0)
			return 1;
	}

	/* The field's arrow. */
	if (seen->confirm[3] > 0 && layout->confirm[3] > 0) {
		differs = memcmp(seen->confirm, layout->confirm, sizeof(layout->confirm));
		if (differs != 0)
			return 1;
	}

	/* The keypad, whose keys act as they are pressed. */
	if (seen->keypad[3] > 0 && layout->keypad[3] > 0) {
		differs = memcmp(seen->keypad, layout->keypad, sizeof(layout->keypad));
		if (differs != 0)
			return 1;
	}

	/* The buttons, when there are as many as before. */
	if (seen->buttons == layout->buttons) {
		differs = memcmp(seen->button, layout->button, sizeof(layout->button));
		if (differs != 0)
			return 1;
	}

	/* Succeeded: everything a press may be on is where it was. */
	return 0;
}

/* Copies a text made fit to be drawn, of at most this many characters. */
static void
key_view_clean(
	char *out,
	size_t size,
	const char *text,
	size_t characters)
{
	(void)kwl_key_text_clean(out, size, text, strlen(text), characters);
}
