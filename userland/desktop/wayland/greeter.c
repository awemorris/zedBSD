/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The login screen (ws035-p095, plan/ws035/login-manager-design.md).
 *
 * The compositor --greeter draws it in place of the desktop and opens no Wayland
 * socket.  sessiond starts it as the unprivileged _greeter account, with
 * the display and the input devices given to that account, and answers on
 * the descriptor --auth-fd names:
 *
 *   READY                   GO: the display may be taken (handoff.c)
 *   STYLES name             STYLES password[ pin]: how the user may log in now
 *   AUTH name style         then the secret's line: OK, the user is in; FAIL reason
 *   LOCKED                  (none; after OK only) the session is to start locked
 *   POWER poweroff|reboot   OK (sent by libkeiland-backend's power, ws131-p005);
 *                           a failure is said under the field, and the
 *                           screen takes input again.  A login granted
 *                           meanwhile drops a request still held back
 *
 * After OK the screen says "Starting session..." and takes no input until
 * sessiond closes the descriptor, once the session is ready to take the
 * display; the compositor then ends.  A lock asked for in that time (Super+L,
 * the lid, a sleep) is sent once as LOCKED, and the session starts with its
 * lock screen.  libkeiland-backend speaks
 * these lines (ws131-p006): this screen asks through
 * kl_backend_session_authenticate, kl_backend_session_unlock and
 * kl_backend_power_action, and the answers come back through handoff.c as
 * kwl_greeter_answer.
 *
 * The same screen is a session's lock (ws035-p102, kwl_lock): the session's
 * user only, no power buttons, and the secret goes to sessiond on the
 * session's descriptor (--control-fd) as UNLOCK style; OK unlocks, FAIL
 * (after sessiond's delay) asks again.
 *
 * The lock screen shows the clock and "Swipe up to unlock" first, without
 * the card (ws187-p002, lock-swipe.c): a swipe up from the lower part of
 * the output (a finger, or the pointer dragged), two fingers up on a touch
 * pad, or the wheel turned up opens a lock the session made itself (the
 * lid, sleep) within LOCK_GRACE_SECONDS of locking, and otherwise brings
 * the card; so does a key, which goes into the field.  The card goes
 * again after GREETER_CARD_IDLE_MS with nothing typed.  On the lock screen
 * the card offers its styles side by side under the field (ws187-p003):
 * Password, PIN and Security Key, each only when sessiond says the user
 * has it now; a press, or Tab, chooses one.
 *
 * The PIN (ws172-p002, docs/architecture/security.md "Login
 * authentication"): sessiond says which styles the user may use now
 * (STYLES); when the PIN is one the field takes the PIN first, with the
 * keypad under it, and a link under it switches between the PIN and the
 * password.  A PIN has four to six digits.  Nothing is checked here:
 * /usr/sbin/passkey checks both, and sessiond turns the PIN off after five
 * wrong ones until the password.
 *
 * The password has a keypad too, on its letters, where it cannot be typed
 * otherwise: under a touch screen without a keyboard, and after a finger
 * (or any press without a keyboard) on the field, until a key is typed on a
 * keyboard.
 *
 * An account without a password (docs/architecture/security.md "The
 * recovery code") is offered its recovery code in the password's place: the
 * field takes it as it is typed, hyphens, spaces and small letters and all,
 * and passkey reads it.  After too many wrong PINs the screen says when the
 * PIN may be tried again, and a Secure PIN that the security chip cannot
 * check goes, leaving the recovery code.
 *
 * The screen is the blurred wallpaper with the time, large, and the date
 * above the middle (ws187-p001, lock-clock.c: sized by the output's
 * shorter side, clear of the card, on a portrait output too), a frosted
 * card in the middle with the users (the accounts with a uid
 * of 1000 or more and a login shell, or root when there are none), the
 * selected user's password field and the Log In button, and Restart and
 * Shut Down at the bottom right.  Where the output has no room for every
 * user's row the card shows some of them around the selected one, with a
 * mark at their right; a press on a row, or the keys, brings the next ones.
 * The password is shown as dots, sent to sessiond and erased at once; it is
 * never logged.
 *
 * Keys: the characters type into the password (US layout, Shift and Caps
 * Lock), Backspace erases, Esc clears, Enter logs in, Up, Down and Tab
 * choose the user.
 *
 * The security key's mode (ws199-p001 sections 3.6 to 3.8, lock-key.c):
 * a key plugged in, or held to a reader, while the login screen shows (or
 * while the lock screen's card shows) is asked about (KEYOWNER); its
 * owner is selected and asked for the key's PIN (a keypad just under the
 * field, lock-keypad.c) and its touch, or for the touch alone; the lock
 * screen of an account that asks neither says "Checking your security
 * key..." for half a second at least and unlocks.  Password goes back to
 * the password; an attempt that ran out of time offers "Try again".  A
 * sleep closes the lock screen's card and cancels an attempt under way.
 */

#include "language.h"
#include "glass.h"
#include "lock-clock.h"
#include "lock-key.h"
#include "lock-keypad.h"
#include "lock-keypad-draw.h"
#include "lock-swipe.h"
#include "pin-words.h"
#include "record.h"
#include "tablet.h"
#include "text-wrap.h"
#include "touch.h"
#include "typed-character.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "include/kern/os-name.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The users shown, at most, and the longest name and password. */
#define GREETER_USERS		8U
#define GREETER_NAME		32U
#define GREETER_PASSWORD	128U

/* The first uid of a person's account, and the first of the system's high ones. */
#define GREETER_UID_FIRST	1000U
#define GREETER_UID_LAST	59999U

/* Marks a parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The styles the card may offer side by side: the password or the recovery code, the PIN and a security key. */
#define GREETER_STYLES		3U

/* The styles there are in greeter_style_order; the password and the recovery code are never offered together. */
#define GREETER_ORDERED		4U

/* What the log has said of the keypad since the screen showed (greeter_keypad_logged). */
#define GREETER_KEYPAD_UNSAID	0U
#define GREETER_KEYPAD_NONE	1U
#define GREETER_KEYPAD_SAID	2U

/* The card: its width, its corner, a user row's height, and the password field's height. */
#define GREETER_CARD_WIDTH	380
#define GREETER_CARD_RADIUS	22.0f
#define GREETER_ROW		44
#define GREETER_FIELD		44
#define GREETER_AVATAR		72

/* The line under the message that switches between the PIN and the password: its height, and the card's margin under it. */
#define GREETER_LINK		28
#define GREETER_LINK_MARGIN	4

/*
 * The lock screen's styles side by side in that line instead (ws187-p003,
 * BUG-283: taller buttons, the card growing downwards): their height and
 * the card's margin under them.
 */
#define GREETER_STYLE_HEIGHT	40
#define GREETER_STYLE_MARGIN	20

/* The seat's capabilities (wl_seat's bits) the password's keypad looks at. */
#define GREETER_SEAT_KEYBOARD	2U
#define GREETER_SEAT_TOUCH	4U

/* A PIN's fewest and most digits. */
#define GREETER_PIN_MIN		4U
#define GREETER_PIN_MAX		6U

/* The fewest characters of a security key's own PIN (CTAP 2.1). */
#define GREETER_KEY_PIN_MIN	4U

/* The power buttons' size (both the wide one where a word in the session's language needs it), and their gap to the output's edge. */
#define GREETER_BUTTON_WIDTH	112
#define GREETER_BUTTON_WIDE	132
#define GREETER_BUTTON_HEIGHT	36
#define GREETER_MARGIN		24

/*
 * An output lower than this (pixels) has no room for the card and the power
 * buttons under it: its card leaves out these heights, the avatar (and with
 * the users' rows the name too), its margin is smaller, and its buttons are
 * the wide ones.  The time shows over a card whose top
 * is at least as low as GREETER_LOW_CLOCK.
 */
#define GREETER_LOW_HEIGHT	432
#define GREETER_LOW_LESS	100
#define GREETER_LOW_LESS_ROWS	140
#define GREETER_LOW_MARGIN	8
#define GREETER_LOW_CLOCK	72

/*
 * A card that would lie over the power buttons or pass the output's foot
 * stands on the buttons instead.  On an output at least GREETER_BESIDE_OUTPUT
 * wide its keypad goes beside the field: the card is as wide as the output
 * lets it, at most GREETER_BESIDE_WIDTH, the keypad's column GREETER_BESIDE_KEYPAD
 * (a face of ten keys a row takes what a column of GREETER_BESIDE_FIELD leaves),
 * and GREETER_BESIDE_GAP between the columns.  On a narrower one it leaves out
 * what a low output's card does.
 */
#define GREETER_BESIDE_OUTPUT	480
#define GREETER_BESIDE_WIDTH	560
#define GREETER_BESIDE_KEYPAD	224
#define GREETER_BESIDE_FIELD	180
#define GREETER_BESIDE_GAP	16

/* The card's padding above and below the keypad beside the field. */
#define GREETER_BESIDE_PADDING	8

/* The space under the users' rows. */
#define GREETER_ROWS_BELOW	12

/*
 * The fewest users' rows a card with no room for every user shows, and the
 * mark at their right that says more users are there: its distance from the
 * rows, its width and its least height (pixels).
 */
#define GREETER_ROWS_LEAST	2U
#define GREETER_MARK_GAP	6
#define GREETER_MARK_WIDTH	4
#define GREETER_MARK_LEAST	12

/* The longest wait for the "Shutting down..." picture before the power request goes (ws099-p009). */
#define GREETER_POWER_MS	1000U

/*
 * How long a power request is asked again while the backend awaits another
 * answer (EBUSY), from the press: longer than the manager's longest delay
 * of a refused password's answer.
 */
#define GREETER_POWER_BUSY_MS	20000U

/*
 * The line under the field: room for a power failure's two texts, the lines
 * it is drawn on at most, and their step (pixels).  Where the card with them
 * would pass the output's foot or lie over the power buttons, the message is
 * drawn on GREETER_MESSAGE_COVERED lines, each cut in its middle.
 */
#define GREETER_MESSAGE_BYTES	384U
#define GREETER_MESSAGE_LINES	4U
#define GREETER_MESSAGE_COVERED	2U
#define GREETER_MESSAGE_STEP	20

/* What the room kept for a message goes with (greeter_message_room): the user, the style, the output's size and the column's width. */
#define GREETER_ROOM_FACE	5U

/* The dots of the power screen's spinner, and the time one turn takes. */
#define GREETER_SPINNER_DOTS	8U
#define GREETER_SPINNER_MS	1200U

/*
 * The pale glow behind the clock: how far it reaches past the wider line
 * across and past the two lines down, how far its soft edge spreads, and
 * its corner (pixels).
 */
#define GREETER_GLOW_ACROSS	32
#define GREETER_GLOW_DOWN	16
#define GREETER_GLOW_SPREAD	70
#define GREETER_GLOW_RADIUS	52.0f

/*
 * How long after a lock the session made itself a swipe alone opens it
 * (ws187-p002; the default the user decided on 2026-10-08, five
 * minutes, on the wall clock).
 */
#define LOCK_GRACE_SECONDS	300

/* How long the lock screen's card stays with nothing typed and no input before only the clock shows again. */
#define GREETER_CARD_IDLE_MS	30000U

/* The lock screen's "Swipe up to unlock": its baseline above the output's foot, and its opacity at rest (pixels). */
#define GREETER_HINT_FOOT	64
#define GREETER_HINT_OPACITY	0.80f

/* The modifiers' evdev codes: a key that only modifies brings no card (left and right Ctrl, Shift, Alt, Super, Caps Lock). */
#define GREETER_KEY_LEFTCTRL	29U
#define GREETER_KEY_LEFTSHIFT	42U
#define GREETER_KEY_RIGHTSHIFT	54U
#define GREETER_KEY_LEFTALT	56U
#define GREETER_KEY_CAPSLOCK	58U
#define GREETER_KEY_RIGHTCTRL	97U
#define GREETER_KEY_RIGHTALT	100U
#define GREETER_KEY_LEFTMETA	125U
#define GREETER_KEY_RIGHTMETA	126U

/* The Caps Lock bit of the seat's locked modifiers. */
#define GREETER_CAPS		0x2U

/* The mark's square at the bottom left, in pixels. */
#define GREETER_BRAND_MARK	48

/* The evdev codes of the keys the screen takes apart from the characters. */
#define GREETER_KEY_ESC		1U
#define GREETER_KEY_BACKSPACE	14U
#define GREETER_KEY_TAB		15U
#define GREETER_KEY_ENTER	28U
#define GREETER_KEY_KPENTER	96U
#define GREETER_KEY_UP		103U
#define GREETER_KEY_DOWN	108U

/* The pointer's left button. */
#define GREETER_BUTTON_LEFT	0x110U

/*
 * What a press on the screen hit: nothing, a user's row, the password
 * field, the Log In button, the PIN-or-password link, one of the lock
 * screen's styles, Restart or Shut Down.
 */
enum greeter_hit {
	GREETER_HIT_NONE,
	GREETER_HIT_USER,
	GREETER_HIT_FIELD,
	GREETER_HIT_LOGIN,
	GREETER_HIT_SWITCH,
	GREETER_HIT_STYLE,
	GREETER_HIT_KEYPAD,
	GREETER_HIT_AGAIN,
	GREETER_HIT_RESTART,
	GREETER_HIT_POWEROFF
};

/*
 * One user the screen offers: the account's name and the name shown.
 */
struct greeter_user {
	char name[GREETER_NAME];
	char shown[GREETER_NAME];
};

/* Where the lines of the message under the field are in it. */
struct greeter_lines {
	unsigned count;
	size_t start[GREETER_MESSAGE_LINES];
	size_t length[GREETER_MESSAGE_LINES];
};

/*
 * Where the parts of the screen are this frame, in output pixels
 * (x, y, width, height), laid out again on every frame and press; on the
 * lock screen the styles offered side by side in the link's line, with
 * their KL_BACKEND_STYLE_* and how many (none while only the password is);
 * the keypad's keys while the field takes a PIN (none otherwise), the
 * message line's baseline and the most lines the message is drawn on.  The
 * avatar has no size where it is not shown.
 * row_count is how many of the rows show (none for one user alone) and
 * row_users the user each of them stands for: fewer than the users where the
 * card has no room for every one.
 * column is the left edge and width of the column the avatar, the rows, the
 * field and what is under it stand in: the card's inside, or its left part
 * where the keypad is beside the field.
 */
struct greeter_layout {
	int32_t card[4];
	int32_t column[2];
	int32_t avatar[4];
	int32_t rows[GREETER_USERS][4];
	unsigned row_count;
	unsigned row_users[GREETER_USERS];
	int32_t field[4];
	int32_t login[4];
	int32_t link[4];
	int32_t styles[GREETER_STYLES][4];
	unsigned style_bits[GREETER_STYLES];
	unsigned style_count;
	struct kwl_keypad_key keys[KWL_KEYPAD_KEYS];
	size_t key_count;
	int32_t message;
	unsigned message_most;
	int32_t restart[4];
	int32_t poweroff[4];
};

/*
 * How the card is built with a number of users' rows: its parts' heights
 * without a message's further lines, and its form (standing on the power
 * buttons, or with the keypad beside the field).  Worked out for one layout,
 * again with a row fewer while the card does not fit.
 */
struct greeter_form {
	int32_t base_height;
	int32_t card_height;
	int32_t link_height;
	int32_t rows_below;
	int32_t less;
	int32_t keypad_height;
	int32_t beside_width;
	int32_t beside_height;
	int wanted;
	int beside;
	int standing;
};

/*
 * The order the styles stand in: on the card's row, for the next one of the
 * link and Tab, and for the first one offered.  The recovery code is in the
 * password's place (greeter_styles_take offers one of the two), so at most
 * GREETER_STYLES of these show.  Never changed.
 */
static const unsigned greeter_style_order[GREETER_ORDERED] = {
	KL_BACKEND_STYLE_PASSWORD,
	KL_BACKEND_STYLE_RECOVERY,
	KL_BACKEND_STYLE_PIN,
	KL_BACKEND_STYLE_KEY
};

/*
 * The users read once at the start, the one selected, what has been typed
 * (erased as soon as it is sent), the line under the field (in the
 * language of when it was set, WS158), whether an answer is awaited.  The compositor runs one
 * greeter, so these live for the process.
 */
static struct greeter_user greeter_users[GREETER_USERS];
static unsigned greeter_user_count;
static unsigned greeter_selected;
static char greeter_password[GREETER_PASSWORD];
static unsigned greeter_password_length;
static char greeter_message[GREETER_MESSAGE_BYTES];
static unsigned greeter_waiting;
static unsigned greeter_starting;

/*
 * Set once the login screen has said LOCKED for the session that is
 * starting, so that it is said only once; cleared with greeter_starting.
 */
static unsigned greeter_lock_asked;

/*
 * The room (pixels) the card keeps for the further lines of a message that
 * has gone, 0 for none, and the face of the card it is kept for: only
 * greeter_message_room touches them.
 */
static int32_t greeter_room;
static int32_t greeter_room_face[GREETER_ROOM_FACE];

/*
 * Shut Down or Restart pressed (ws099-p009): the power request waiting to
 * go ("poweroff" or "reboot", empty when none), whether it has gone, and the
 * frame count and time when it was pressed.  The screen says "Shutting
 * down..." first, and the request goes to sessiond once that picture has
 * been shown (the frame count has moved on twice, or GREETER_POWER_MS has
 * passed), so the picture the display keeps at the end is that one.  A
 * request that cannot be asked, or that sessiond could not carry out, ends
 * this state (greeter_power_failed): the screen takes input again.
 */
static char greeter_powering[16];
static unsigned greeter_power_sent;
static uint64_t greeter_power_frame;
static uint64_t greeter_power_ms;

/*
 * The styles (ws172-p002): those sessiond last said the selected user may
 * use now (KL_BACKEND_STYLE_* bits), the one the field takes, whether the
 * user chose it with the link, and whether STYLES is to be asked (wanted:
 * it waits for the answer under way) or is asked.
 */
static unsigned greeter_styles;
static unsigned greeter_style;
static unsigned greeter_style_chosen;
static unsigned greeter_styles_wanted;
static unsigned greeter_styles_asked;

/*
 * Set while the selected user's PIN is the Secure PIN, as sessiond last said
 * (kept beside greeter_styles, whose bits are the places the screen offers);
 * 0 from greeter_styles_reset until the answer.
 */
static unsigned greeter_secure_pin;

/* Enter pressed while the session manager answered something else: the secret goes once it is free. */
static unsigned greeter_submit_pending;

/* A security key waits to be touched for the attempt under way (sessiond's TOUCH, ws172-p003). */
static unsigned greeter_touch;

/*
 * The security key's mode (lock-key.c) and the keypad under the field
 * (lock-keypad.c): one of each, for the login screen or the lock screen
 * that shows.  greeter_keypad_asked is set by a finger on the field, for the
 * password's keypad where there is a keyboard, and cleared by a key.
 */
static struct kwl_key_mode greeter_key;
static struct kwl_keypad greeter_keypad;
static unsigned greeter_keypad_asked;

/*
 * The timers of the screen's waits: the lock screen's card left alone
 * (GREETER_CARD_IDLE_MS after the last input), and the security key's
 * (a grant held back for "Checking", and the next asking of whose a key
 * is).  The pass a timer wakes looks at the time (kwl_greeter_tick); a
 * wait that ended meanwhile leaves its timer armed, and it then fires
 * once for nothing.  Readied by the first wait; only the event loop
 * touches them.
 */
static struct kwl_timer greeter_card_timer;
static struct kwl_timer greeter_key_timer;

/*
 * The timer of a power request's longest wait for its picture
 * (GREETER_POWER_MS after the press, greeter_power_send): armed while the
 * request waits, so that it goes then even when no frame came.  A
 * wake-only timer (kwl_timer_wake_at); one left armed after the request
 * went fires once for nothing.
 */
static struct kwl_timer greeter_power_timer;

/* An attempt a sleep cancelled: its answer (a timeout) is not said on the screen the wake shows. */
static unsigned greeter_answer_quiet;

/*
 * The styles whose places the log last said for the tests' pointer: the
 * link's and the styles' places are written when the screen shows and when
 * other styles are offered, not for a move a press brought about
 * (input-secret.c).  greeter_places_logged is 0 until the first are written
 * since the screen showed.
 */
static unsigned greeter_logged_bits[GREETER_STYLES];
static unsigned greeter_logged_count;
static unsigned greeter_places_logged;

/* What the log has said of the keypad since the screen showed: nothing yet, that there is none, or its place. */
static unsigned greeter_keypad_logged;

/*
 * The lock screen's moves and grace (ws187-p002): whether the lock was the
 * user's choice (it always asks for the secret, kwl_lock_reason_manual),
 * when it locked on the wall clock, whether the card with the field shows
 * (a swipe outside the grace, or a key, brought it; 0 shows the clock and
 * the hint only), and the moves being followed.  Set by kwl_lock, cleared
 * by kwl_lock_release.
 */
static unsigned greeter_lock_manual;
static int64_t greeter_lock_at;
static unsigned greeter_lock_card;
static struct kwl_lock_swipe greeter_swipe;

static void greeter_message_break(struct kwl_server *server, struct greeter_lines *lines, int32_t limit, unsigned most);
static int32_t greeter_message_room(struct kwl_server *server, const struct greeter_layout *layout, int32_t message_height);
static void greeter_read_users(void);
static void greeter_add_user(const char *name, const char *gecos);
static void greeter_layout(struct kwl_server *server, struct greeter_layout *layout);
static void greeter_form(struct kwl_server *server, struct greeter_layout *layout, unsigned rows, struct greeter_form *form);
static int greeter_form_fits(struct kwl_server *server, const struct greeter_layout *layout, const struct greeter_form *form);
static void greeter_layout_users(struct greeter_layout *layout, unsigned rows);
static int32_t greeter_card_top(int32_t height, int32_t base_height, int32_t card_height, int32_t buttons_top, int standing);
static int greeter_card_covers(struct kwl_server *server, const struct greeter_layout *layout, int32_t top, int32_t card_height);
static enum greeter_hit greeter_hit(struct kwl_server *server, const struct greeter_layout *layout, unsigned *user);
static int32_t greeter_card_width(struct kwl_server *server);
static int32_t greeter_button_width(struct kwl_server *server);
static int greeter_inside(const int32_t *rect, int32_t x, int32_t y);
static int greeter_lit(struct kwl_server *server, const int32_t *rect);
static void greeter_draw_card(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_draw_rows(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_draw_field(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_draw_button(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, const char *label, int strong);
static void greeter_draw_clock(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_draw_brand(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_draw_hint(struct kwl_server *server, struct kwl_list *command);
static void greeter_lock_swiped(struct kwl_server *server, const char *via);
static void greeter_layout_styles(struct kwl_server *server, struct greeter_layout *layout);
static void greeter_draw_styles(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_style_choose(struct kwl_server *server, unsigned style);
static int greeter_key_modifies(uint32_t key);
static void greeter_draw_centered(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t middle, int32_t baseline, const char *text, int32_t limit, const float *color);
static void greeter_select(struct kwl_server *server, unsigned user);
static void greeter_type(struct kwl_server *server, uint32_t key);
static void greeter_submit(struct kwl_server *server);
static void greeter_power(struct kwl_server *server, const char *what);
static void greeter_power_send(struct kwl_server *server);
static void greeter_power_failed(struct kwl_server *server, int error);
static void greeter_draw_power(struct kwl_server *server, struct kwl_list *command, const struct greeter_layout *layout);
static void greeter_answered(struct kwl_server *server, int error);
static void greeter_unlock(struct kwl_server *server);
static void greeter_refused(struct kwl_server *server);
static unsigned greeter_next_style(void);
static unsigned greeter_first_style(void);
static const char *greeter_pin_name(void);
static int greeter_pin_refused(const char *reason);
static void greeter_key_refused(const char *reason);
static void greeter_styles_reset(void);
static void greeter_styles_ask(struct kwl_server *server);
static void greeter_styles_take(struct kwl_server *server);
static void greeter_style_switch(struct kwl_server *server);
static void greeter_erase(void);
static int greeter_keypad_wanted(struct kwl_server *server);
static void greeter_style_take(unsigned style);
static void greeter_lock_tell(struct kwl_server *server);
static int greeter_field_wanted(void);
static void greeter_keypad_press(struct kwl_server *server, const struct greeter_layout *layout, unsigned index);
static void greeter_type_character(struct kwl_server *server, char character);
static int greeter_key_listening(struct kwl_server *server);
static void greeter_key_tick(struct kwl_server *server);
static void greeter_wait(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms);
static void greeter_wait_fired(void *context, struct kwl_timer *timer);
static void greeter_key_owner_taken(struct kwl_server *server, int error);
static void greeter_key_enter(struct kwl_server *server, unsigned user);
static void greeter_key_granted(struct kwl_server *server);
static void greeter_key_try_again(struct kwl_server *server);
static int greeter_user_index(const char *name);
static void greeter_keypad_log(struct kwl_server *server);
static void greeter_places_log(const struct greeter_layout *layout);
static void greeter_places_report(struct kwl_server *server);

/*
 * Prepares the login screen: the users, and the answers' descriptor.
 */
int
kwl_greeter_open(
	struct kwl_server *server)
{
	int flags;
	int error;

	/* The users shown; the first one's styles are asked once the screen runs. */
	greeter_read_users();
	greeter_selected = 0U;
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_styles_reset();

	/* The screen shows: its layout is logged once (greeter_keypad_log, greeter_places_log). */
	greeter_keypad_logged = GREETER_KEYPAD_UNSAID;
	greeter_places_logged = 0U;

	/* A key already there is asked about once the screen runs (ws199-p001). */
	kwl_key_reset(&greeter_key, 0U);
	kwl_key_listen(&greeter_key);
	greeter_keypad_asked = 0U;

	/* sessiond's answers are read without waiting for them. */
	flags = fcntl(server->auth_fd, F_GETFL);
	if (flags < 0) {
		printf("KWL GREETER auth-fd=%d errno=%d\n", server->auth_fd, errno);
		return EBADF;
	}

	/* The descriptor does not wait, and does not go to the programs the compositor starts. */
	error = fcntl(server->auth_fd, F_SETFL, flags | O_NONBLOCK);
	if (error != 0)
		return errno;
	(void)fcntl(server->auth_fd, F_SETFD, FD_CLOEXEC);

	/* Succeeded: the screen can be drawn. */
	printf("KWL GREETER open users=%u selected=%s\n", greeter_user_count, greeter_users[0].name);
	return 0;
}

/*
 * Locks a session (ws035-p102): the lock screen covers the desktop and
 * takes every key and button until the user's password unlocks it.
 * Returns 1 when locked, 0 when this compositor cannot be unlocked (no
 * sessiond to check the password) and so is not locked.  The login screen
 * is not locked; once the person has signed in it asks sessiond for the
 * session to start locked, and returns 0.
 */
int
kwl_lock(
	struct kwl_server *server,
	const char *reason)
{
	struct passwd *entry;
	int managed;
	int error;

	/* The login screen: a lock asked for after the sign in is the session's to make. */
	if (server->greeter) {
		if (greeter_starting && !greeter_lock_asked) {
			greeter_lock_asked = 1U;
			error = kl_backend_session_lock_state(server->backend, 1U);
			printf("KWL GREETER lock asked error=%d\n", error);
		}

		/* Not locked: the login screen goes on. */
		return 0;
	}

	/* Only a session a session manager started (it unlocks), and once. */
	managed = kl_backend_session_managed(server->backend);
	if (!managed)
		return 0;
	if (server->locked)
		return 1;

	/* The session's own user, and nothing typed. */
	greeter_user_count = 0U;
	entry = getpwuid(getuid());
	if (entry != NULL)
		greeter_add_user(entry->pw_name, entry->pw_gecos);
	if (greeter_user_count == 0U)
		greeter_add_user("?", NULL);
	greeter_selected = 0U;
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_waiting = 0U;
	greeter_starting = 0U;
	greeter_lock_asked = 0U;

	/* Whether the user's PIN can unlock it: sessiond is asked; no key is listened to before the card (ws199-p001). */
	greeter_styles_reset();
	kwl_key_reset(&greeter_key, 1U);
	greeter_keypad_asked = 0U;

	/* The screen shows: its layout is logged once (greeter_keypad_log, greeter_places_log). */
	greeter_keypad_logged = GREETER_KEYPAD_UNSAID;
	greeter_places_logged = 0U;

	/* Whether the user chose the lock, and when it locked: the grace a swipe alone has (ws187-p002); only the clock shows. */
	greeter_lock_manual = (unsigned)kwl_lock_reason_manual(reason);
	greeter_lock_at = (int64_t)time(NULL);
	greeter_lock_card = 0U;
	kwl_lock_swipe_reset(&greeter_swipe);

	/* The clipboard's history goes (clipboard.c), and a security key's change of Settings is stopped (ws199-p001). */
	kwl_clipboard_history_clear(server, "lock");
	kwl_system_keys_cancel(server, "lock");

	/* A swap of arranged windows being dragged is given up (arrange-shell.c, ws177-p036). */
	kwl_arrange_swap_cancel(server, "lock");
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "lock");

	/* A recording of the screen stops and is saved; the lock does not wait for it (record.c). */
	kwl_record_stop(server, KWL_RECORD_LOCKED);

	/* The on-screen keyboard's panel goes with the desktop it types into. */
	kwl_keyboard_close(server, "lock");

	/* Succeeded: the lock screen shows, and sessiond knows (a session that crashes now starts again locked). */
	server->locked = 1U;
	server->dirty = 1;

	/* The fingers down belong to the desktop: they let go, and go nowhere until they lift. */
	kwl_touch_cancel(server, "lock");
	kwl_tablet_cancel(server);
	printf("KWL LOCK locked reason=%s user=%s manual=%u\n", reason, greeter_users[0].name, greeter_lock_manual);
	greeter_lock_tell(server);
	return 1;
}

/*
 * Unlocks the session without the password (the lid opened soon after it
 * locked it, ws132-p008): what was typed is erased and the desktop shows.
 */
void
kwl_lock_release(
	struct kwl_server *server,
	const char *reason)
{
	/* Only a locked session. */
	if (!server->locked)
		return;

	/* Nothing typed stays, and an answer still on its way acts on nothing. */
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_waiting = 0U;
	greeter_submit_pending = 0U;

	/* The next lock starts with the clock alone, no move followed and no key's mode. */
	greeter_lock_card = 0U;
	kwl_lock_swipe_reset(&greeter_swipe);
	kwl_key_reset(&greeter_key, 1U);

	/* Succeeded: the desktop shows; the idle time starts again. */
	server->locked = 0U;
	server->lock_input_ms = kwl_milliseconds();
	server->dirty = 1;
	printf("KWL LOCK unlocked reason=%s\n", reason);
	greeter_lock_tell(server);
	kwl_lock_idle_pace(server);

	/* The keys there may have changed while it was locked (ws199-p001). */
	kwl_system_keys_changed(server);
}

/*
 * Acts on an answer of the session manager's to the login screen's or the
 * lock screen's request (libkeiland-backend reads it; handoff.c passes it
 * on).  request is the KL_BACKEND_SESSION_* it answers.
 */
void
kwl_greeter_answer(
	struct kwl_server *server,
	unsigned request,
	int error)
{
	/*
	 * The styles the user may use now: no longer asked, whatever shows;
	 * taken while the screen shows and no newer asking waits (another user
	 * was selected meanwhile).
	 */
	if (request == KL_BACKEND_SESSION_STYLES) {
		greeter_styles_asked = 0U;
		if (error != 0 || greeter_styles_wanted)
			return;
		if (server->greeter || server->locked) {
			greeter_styles_take(server);
			greeter_keypad_log(server);
		}

		/* Taken. */
		return;
	}

	/* Only while the login screen or the lock screen shows. */
	if (!server->greeter && !server->locked)
		return;

	/* Whose the key there is (ws199-p001). */
	if (request == KL_BACKEND_SESSION_KEYOWNER) {
		greeter_key_owner_taken(server, error);
		return;
	}

	/* A security key waits to be touched: said until the answer (ws172-p003). */
	if (request == KL_BACKEND_SESSION_TOUCH) {
		if (greeter_waiting) {
			greeter_touch = 1U;
			server->dirty = 1;
			printf("KWL GREETER touch\n");
		}

		/* Not an answer: the attempt still waits. */
		return;
	}

	/*
	 * A power request's answer ends here: it is not a secret's, which
	 * greeter_answered would say the login failed for.  Granted, the machine
	 * is ending.  Otherwise the login screen takes input again and says so;
	 * a locked session's lock screen (the request came from the session,
	 * which locked meanwhile) keeps a notification.
	 */
	if (request == KL_BACKEND_SESSION_POWER) {
		if (error == 0)
			return;
		printf("KWL GREETER power answer error=%d what=%s\n", error, greeter_powering);
		if (greeter_powering[0] != '\0') {
			greeter_power_failed(server, error);
		} else {
			kwl_power_failed_notify(server, server->power_restart, error);
		}

		/* Said. */
		return;
	}

	/* The same answers for both. */
	greeter_answered(server, error);

	/* The answer may have changed the styles offered: where they are now. */
	greeter_places_report(server);
}

/*
 * Draws the login screen over the whole output.
 */
void
kwl_greeter_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct greeter_layout layout;
	struct glass_shape shape;

	/* Where everything goes. */
	greeter_layout(server, &layout);

	/*
	 * The wallpaper, blurred and washed towards a pale sky so the screen is
	 * as bright and airy as the boot screen; the words on it are dark slate
	 * (ws035-p109).
	 */
	glass_shape_init(&shape, 0.0f, 0.0f, (float)server->width, (float)server->height);
	shape.mode = MODE_GLASS;
	shape.color[0] = 0.96f;
	shape.color[1] = 0.98f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.30f;
	shape.opaque = 1.0f;
	shape.wash = 1U;
	glass_shape_draw(server, command, &shape);

	/* The time and the date, above the card. */
	greeter_draw_clock(server, command, &layout);

	/* The mark and the system's name at the bottom left. */
	greeter_draw_brand(server, command, &layout);

	/* Shutting down or restarting: only that, with a spinner, in the card. */
	if (greeter_powering[0] != '\0') {
		greeter_draw_power(server, command, &layout);
		return;
	}

	/* A lock screen before a swipe or a key: the hint instead of the card (ws187-p002). */
	if (server->locked && !greeter_lock_card) {
		greeter_draw_hint(server, command);
		return;
	}

	/* The card with the users, the password and Log In; where its styles are, when others are offered. */
	greeter_places_log(&layout);
	greeter_draw_card(server, command, &layout);

	/* The power buttons (not on a session's lock screen). */
	if (!server->locked) {
		greeter_draw_button(server, command, layout.restart, kl_tr("Restart"), 0);
		greeter_draw_button(server, command, layout.poweroff, kl_tr("Shut Down"), 0);
	}
}

/*
 * Handles a pointer button on the login screen: every button is the screen's.
 */
int
kwl_greeter_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	struct greeter_layout layout;
	enum greeter_hit hit;
	unsigned user;
	int swiped;

	/* A lock screen before its card: the left button's press and release may be a swipe up (ws187-p002). */
	if (server->locked && !greeter_lock_card) {
		if (button != GREETER_BUTTON_LEFT)
			return 1;

		/* A press is followed when it is in the lower part. */
		if (state != 0U) {
			(void)kwl_lock_swipe_press(&greeter_swipe, server->pointer_x, server->pointer_y, (int32_t)server->height);
			server->dirty = 1;
			return 1;
		}

		/* The release says whether it swiped. */
		swiped = kwl_lock_swipe_release(&greeter_swipe, (int32_t)server->height);
		server->dirty = 1;
		if (swiped)
			greeter_lock_swiped(server, "pointer");
		return 1;
	}

	/* Only the left button's press does anything, and nothing once the session is starting or the machine ending. */
	if (button != GREETER_BUTTON_LEFT || state == 0U || greeter_starting || greeter_powering[0] != '\0')
		return 1;

	/* What the press is on. */
	greeter_layout(server, &layout);
	user = 0U;
	hit = greeter_hit(server, &layout, &user);

	/* Acts on it. */
	switch (hit) {
	case GREETER_HIT_USER:
		greeter_select(server, user);
		break;
	case GREETER_HIT_FIELD:
		/* A finger (which hides the pointer), or any press without a keyboard, asks for the password's keypad. */
		if (server->pointer_unmoved || (server->capabilities & GREETER_SEAT_KEYBOARD) == 0U)
			greeter_keypad_asked = 1U;
		break;
	case GREETER_HIT_LOGIN:
		greeter_submit(server);
		break;
	case GREETER_HIT_SWITCH:
		greeter_style_switch(server);
		break;
	case GREETER_HIT_STYLE:
		greeter_style_choose(server, layout.style_bits[user]);
		break;
	case GREETER_HIT_KEYPAD:
		greeter_keypad_press(server, &layout, user);
		break;
	case GREETER_HIT_AGAIN:
		greeter_key_try_again(server);
		break;
	case GREETER_HIT_RESTART:
		if (!server->locked)
			greeter_power(server, "reboot");
		break;
	case GREETER_HIT_POWEROFF:
		if (!server->locked)
			greeter_power(server, "poweroff");
		break;
	default:
		break;
	}

	/* The press was the screen's. */
	server->dirty = 1;
	return 1;
}

/*
 * Handles a key on the login screen: every key is the screen's.
 */
int
kwl_greeter_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	int error;
	int held;
	int modifies;

	/* Releases do nothing, and nothing does once the session is starting or the machine ending. */
	if (state == 0U || greeter_starting || greeter_powering[0] != '\0')
		return 1;

	/* A key around a sleep is not the user's (the one that woke the machine, or typed unseen, sleep.c). */
	held = kwl_sleep_keys_held_now(server);
	if (held)
		return 1;

	/* The keyboard is used: the password's keypad a finger asked for goes. */
	greeter_keypad_asked = 0U;

	/*
	 * A lock screen before its card: a key that does more than modify
	 * brings the card and goes on into it (Enter only brings it), so a
	 * keyboard alone can start typing (ws187-p002); a key never opens the lock without the secret.
	 */
	if (server->locked && !greeter_lock_card) {
		/* A modifier alone brings no card. */
		modifies = greeter_key_modifies(key);
		if (modifies)
			return 1;

		/* Brings the card, and the key goes on into its field; a security key there is asked about (ws199-p001). */
		greeter_lock_card = 1U;
		kwl_lock_swipe_reset(&greeter_swipe);
		kwl_key_listen(&greeter_key);
		printf("KWL LOCK card via=key\n");

		/* Enter only brings it: nothing is typed yet, and an empty password is not one to try. */
		if (key == GREETER_KEY_ENTER || key == GREETER_KEY_KPENTER) {
			server->dirty = 1;
			return 1;
		}
	}

	/* Routes the key by its code. */
	server->dirty = 1;
	switch (key) {
	case GREETER_KEY_ENTER:
	case GREETER_KEY_KPENTER:
		/* Enter tries the key again after its time ran out (ws199-p001), or logs in. */
		if (greeter_key.step == KWL_KEY_AGAIN) {
			greeter_key_try_again(server);
			return 1;
		}

		/* Logs in. */
		greeter_submit(server);
		return 1;
	case GREETER_KEY_BACKSPACE:
		/* Backspace erases the last character. */
		if (greeter_password_length > 0U) {
			greeter_password_length--;
			greeter_password[greeter_password_length] = '\0';
		}

		/* The key was the screen's. */
		return 1;
	case GREETER_KEY_ESC:
		/* Esc stops a security key's attempt (ws172-p003), or clears the password. */
		if (greeter_waiting && greeter_style == KL_BACKEND_STYLE_KEY) {
			error = kl_backend_session_cancel(server->backend);

			/* Only a failure is logged: a line for every press would tell what is pressed (input-secret.c). */
			if (error != 0)
				printf("KWL GREETER cancel error=%d\n", error);
			return 1;
		}

		/* Otherwise what was typed goes. */
		greeter_erase();
		return 1;
	case GREETER_KEY_UP:
		/* The user above. */
		if (greeter_selected > 0U)
			greeter_select(server, greeter_selected - 1U);
		return 1;
	case GREETER_KEY_TAB:
		/* On the lock screen (one user) Tab moves to the next style offered (ws187-p003). */
		if (server->locked) {
			greeter_style_switch(server);
			return 1;
		}

		/* On the login screen the user below, from the last back to the first. */
		greeter_select(server, (greeter_selected + 1U) % greeter_user_count);
		return 1;
	case GREETER_KEY_DOWN:
		/* The user below, from the last back to the first. */
		greeter_select(server, (greeter_selected + 1U) % greeter_user_count);
		return 1;
	default:
		break;
	}

	/* Any other key may type a character. */
	greeter_type(server, key);
	return 1;
}

/*
 * Follows the pointer pressed on a lock screen before its card: how far a
 * swipe has gone up (ws187-p002; the hint follows it).
 */
void
kwl_greeter_motion(
	struct kwl_server *server)
{
	/* Only a lock screen before its card follows a press. */
	if (!server->locked || greeter_lock_card)
		return;

	/* Nothing pressed in the lower part. */
	if (!greeter_swipe.pressing)
		return;

	/* The swipe so far, drawn at the next frame. */
	kwl_lock_swipe_motion(&greeter_swipe, server->pointer_x, server->pointer_y);
	server->dirty = 1;
}

/*
 * Takes the wheel's notches (positive down) on a lock screen before its
 * card: turned up two notches in a row, it is a swipe (ws187-p002).
 */
void
kwl_greeter_wheel(
	struct kwl_server *server,
	int32_t vertical)
{
	int swiped;

	/* Only a lock screen before its card. */
	if (!server->locked || greeter_lock_card)
		return;

	/* The notches, counted. */
	swiped = kwl_lock_swipe_wheel(&greeter_swipe, vertical, kwl_milliseconds());
	if (swiped)
		greeter_lock_swiped(server, "wheel");
}

/*
 * Takes two fingers' travel on a touch pad (micrometres, positive down,
 * the fingers' own way) on a lock screen before its card: far enough up,
 * it is a swipe (ws187-p002).
 */
void
kwl_greeter_pad_scroll(
	struct kwl_server *server,
	int64_t down_um)
{
	int swiped;

	/* Only a lock screen before its card. */
	if (!server->locked || greeter_lock_card)
		return;

	/* The travel, counted. */
	swiped = kwl_lock_swipe_pad(&greeter_swipe, down_um);
	if (swiped)
		greeter_lock_swiped(server, "pad");
}

/*
 * Takes the end of a touch on a touch pad on the lock screen: a gesture up
 * (two fingers from the bottom edge, three fingers up) with its travel
 * along its way, or 0 for any other end; far enough, it is a swipe
 * (ws187-p002).  The next touch counts afresh.
 */
void
kwl_greeter_pad_end(
	struct kwl_server *server,
	int64_t gesture_up_um)
{
	int swiped;

	/* Only a lock screen. */
	if (!server->locked)
		return;

	/* A gesture up far enough, before the card, is a swipe. */
	swiped = 0;
	if (!greeter_lock_card && gesture_up_um > 0)
		swiped = kwl_lock_swipe_pad_gesture(&greeter_swipe, gesture_up_um);

	/* The touch has ended either way. */
	kwl_lock_swipe_pad_end(&greeter_swipe);
	if (swiped)
		greeter_lock_swiped(server, "pad");
}

/*
 * Tells whether the login screen has logged in and waits for the session
 * to take the display (it shows "Starting session..." until it ends).
 */
int
kwl_greeter_starting(void)
{
	/* Starting once the login was accepted. */
	if (greeter_starting)
		return 1;

	/* Succeeded: not starting. */
	return 0;
}

/*
 * Shows a line under the password field of the login or lock screen (a
 * sleep's reason, ws052-p012), cut at a character's end to fit.
 */
void
kwl_greeter_say(
	struct kwl_server *server,
	const char *text)
{
	size_t length;

	/* The text, cut to the line's room without splitting a UTF-8 character. */
	length = strlen(text);
	if (length >= sizeof(greeter_message)) {
		length = sizeof(greeter_message) - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The line holds the text. */
	memcpy(greeter_message, text, length);
	greeter_message[length] = '\0';

	/* Drawn at the next frame. */
	server->dirty = 1;
}

/*
 * Redraws when the minute changes, and sends a power request once its
 * picture is shown (the answers come through kwl_greeter_answer).
 */
void
kwl_greeter_tick(
	struct kwl_server *server)
{
	uint64_t now_ms;
	uint64_t due_ms;
	int64_t minute;
	int shown;

	/* The clock shows a new minute (its timer wakes the pass at the next while the screen shows it). */
	minute = (int64_t)(time(NULL) / 60);
	if (minute != server->clock_minute) {
		server->clock_minute = minute;
		server->dirty = 1;
	}

	/* Asks whether the screen shows the clock. */
	shown = kwl_clock_shown(server);

	/* The clock's timer follows whether the screen shows the clock. */
	kwl_clock_follow(server, shown);

	/*
	 * The styles of the selected user, asked once no other answer is
	 * awaited and the display has been handed over (sessiond reads a
	 * session's lines before its READY as nothing, and an answer to the
	 * login screen's would come during the wait for GO).
	 */
	if (greeter_styles_wanted && !greeter_waiting && !greeter_styles_asked && server->handed_over)
		greeter_styles_ask(server);

	/* A secret held back while another request was answered goes now. */
	if (greeter_submit_pending && !greeter_styles_asked && !greeter_styles_wanted)
		greeter_submit(server);

	/* The security key's mode: whose a key is asked, and a grant held back for "Checking" (ws199-p001). */
	greeter_key_tick(server);

	/* The lock screen's card left alone with nothing typed goes, and the clock shows alone again (ws187-p002). */
	if (server->locked &&
	    greeter_lock_card &&
	    greeter_password_length == 0U &&
	    !greeter_waiting) {
		/* Hides the card once the input has been quiet long enough. */
		now_ms = kwl_milliseconds();
		if (now_ms - server->lock_input_ms >= GREETER_CARD_IDLE_MS) {
			greeter_lock_card = 0U;
			greeter_message[0] = '\0';
			(void)kwl_key_sleep(&greeter_key);
			server->dirty = 1;
			printf("KWL LOCK card hidden\n");
		} else {
			greeter_wait(server, &greeter_card_timer, "lock-card", server->lock_input_ms + GREETER_CARD_IDLE_MS);
		}
	}

	/* The lock screen has only its clock and its styles. */
	if (!server->greeter)
		return;

	/*
	 * Shutting down: the spinner turns with the frames, and the request
	 * goes once its picture is shown (two frames, or GREETER_POWER_MS,
	 * whose end the timer wakes for).  One held back by another request is
	 * asked again with the next passes, until GREETER_POWER_BUSY_MS.
	 */
	if (greeter_powering[0] != '\0') {
		server->dirty = 1;
		greeter_power_send(server);
		if (greeter_powering[0] != '\0' && !greeter_power_sent) {
			/* The next time that changes what is done: the picture's longest wait, then the giving up. */
			now_ms = kwl_milliseconds();
			due_ms = greeter_power_ms + GREETER_POWER_MS;
			if (now_ms >= due_ms)
				due_ms = greeter_power_ms + GREETER_POWER_BUSY_MS;
			kwl_timer_wake_at(server, &greeter_power_timer, "greeter-power", due_ms);
		}
	}
}

/* Reads the users offered: the people's accounts, or root when there are none. */
static void
greeter_read_users(
	void)
{
	struct passwd *entry;
	const char *shell;
	size_t length;
	int nologin;
	int match;

	/* Each account with a person's uid and a shell to log in to. */
	greeter_user_count = 0U;
	setpwent();
	for (;;) {
		entry = getpwent();
		if (entry == NULL)
			break;
		if (entry->pw_uid < GREETER_UID_FIRST || entry->pw_uid > GREETER_UID_LAST)
			continue;

		/* An account whose shell is nologin or false cannot log in. */
		shell = entry->pw_shell;
		length = strlen(shell);
		nologin = 0;
		if (length >= 7U) {
			match = strcmp(shell + length - 7U, "nologin");
			if (match == 0)
				nologin = 1;
		}

		/* The same for false. */
		if (length >= 5U) {
			match = strcmp(shell + length - 5U, "false");
			if (match == 0)
				nologin = 1;
		}

		/* Such an account is not offered. */
		if (nologin)
			continue;

		/* A person who can log in. */
		greeter_add_user(entry->pw_name, entry->pw_gecos);
	}

	/* The accounts are read. */
	endpwent();

	/* A machine without a person's account offers root. */
	if (greeter_user_count == 0U)
		greeter_add_user("root", "System Administrator");
}

/* Adds one user, shown by the first part of its GECOS field when it has one. */
static void
greeter_add_user(
	const char *name,
	const char *gecos)
{
	struct greeter_user *user;
	char *comma;

	/* The list holds what fits. */
	if (greeter_user_count >= GREETER_USERS)
		return;

	/* The name, and the name shown. */
	user = &greeter_users[greeter_user_count];
	snprintf(user->name, sizeof(user->name), "%s", name);
	snprintf(user->shown, sizeof(user->shown), "%s", name);
	if (gecos != NULL && gecos[0] != '\0' && gecos[0] != ',') {
		snprintf(user->shown, sizeof(user->shown), "%s", gecos);
		comma = strchr(user->shown, ',');
		if (comma != NULL)
			*comma = '\0';
	}

	/* One more in the list. */
	greeter_user_count++;
}

/*
 * Lays the screen out for the output's size and the number of users: with
 * every user's row, or with as many as leave the card inside the output and
 * clear of the power buttons.
 */
static void
greeter_layout(
	struct kwl_server *server,
	struct greeter_layout *layout)
{
	struct greeter_form form;
	struct greeter_lines lines;
	int32_t width;
	int32_t height;
	int32_t card_height;
	int32_t message_height;
	int32_t button_width;
	int32_t margin;
	int32_t top;
	int32_t x;
	int32_t y;
	unsigned index;
	unsigned rows;
	int fits;

	/* The keypad has the digits alone for the PIN. */
	greeter_keypad.digits_only = 0U;
	if (greeter_style == KL_BACKEND_STYLE_PIN)
		greeter_keypad.digits_only = 1U;

	/* Restart and Shut Down at the bottom right, nearer the corner on a low output. */
	width = (int32_t)server->width;
	height = (int32_t)server->height;
	button_width = greeter_button_width(server);
	margin = GREETER_MARGIN;
	if (height < GREETER_LOW_HEIGHT)
		margin = GREETER_LOW_MARGIN;
	layout->poweroff[0] = width - margin - button_width;
	layout->poweroff[1] = height - margin - GREETER_BUTTON_HEIGHT;
	layout->poweroff[2] = button_width;
	layout->poweroff[3] = GREETER_BUTTON_HEIGHT;
	layout->restart[0] = layout->poweroff[0] - 12 - button_width;
	layout->restart[1] = layout->poweroff[1];
	layout->restart[2] = button_width;
	layout->restart[3] = GREETER_BUTTON_HEIGHT;

	/* The card with every user's row, and with a row fewer while it does not fit. */
	rows = 0U;
	if (greeter_user_count > 1U)
		rows = greeter_user_count;
	greeter_form(server, layout, rows, &form);
	while (rows > GREETER_ROWS_LEAST) {
		fits = greeter_form_fits(server, layout, &form);
		if (fits)
			break;
		rows--;
		greeter_form(server, layout, rows, &form);
	}

	/* Whose rows they are. */
	greeter_layout_users(layout, rows);

	/* The message's lines past its first (a power failure's): the card grows downwards for them too. */
	card_height = form.card_height;
	message_height = 0;
	layout->message_most = GREETER_MESSAGE_LINES;
	greeter_message_break(server, &lines, layout->column[1] + 16, layout->message_most);
	if (lines.count > 1U)
		message_height = (int32_t)(lines.count - 1U) * GREETER_MESSAGE_STEP;

	/* A card those lines would take past the output's foot or over the power buttons shows the message on fewer. */
	top = greeter_card_top(height, form.base_height, card_height + message_height, layout->poweroff[1], form.standing);
	if (lines.count > GREETER_MESSAGE_COVERED &&
	    greeter_card_covers(server, layout, top, card_height + message_height)) {
		layout->message_most = GREETER_MESSAGE_COVERED;
		greeter_message_break(server, &lines, layout->column[1] + 16, layout->message_most);
		message_height = (int32_t)(lines.count - 1U) * GREETER_MESSAGE_STEP;
	}

	/* The room of a message that has gone stays while the card has the same face. */
	message_height = greeter_message_room(server, layout, message_height);

	/* The card, as tall as its lines. */
	card_height += message_height;
	layout->card[1] = greeter_card_top(height, form.base_height, card_height, layout->poweroff[1], form.standing);
	layout->card[3] = card_height;

	/* The card's inside, from its top. */
	x = layout->column[0];
	y = layout->card[1] + 28;

	/* The selected user's avatar, centred in the column. */
	layout->avatar[0] = x + (layout->column[1] - GREETER_AVATAR) / 2;
	layout->avatar[1] = y;
	layout->avatar[2] = GREETER_AVATAR;
	layout->avatar[3] = GREETER_AVATAR;
	y += GREETER_AVATAR + 48 - form.less;

	/* A card that leaves it out has none. */
	if (form.less != 0)
		layout->avatar[2] = 0;

	/* One row a user when there is more than one. */
	for (index = 0U; index < GREETER_USERS; index++) {
		layout->rows[index][0] = x;
		layout->rows[index][1] = y + (int32_t)index * GREETER_ROW;
		layout->rows[index][2] = layout->column[1];
		layout->rows[index][3] = GREETER_ROW - 4;
	}

	/* Below the rows. */
	y += (int32_t)rows * GREETER_ROW + form.rows_below;

	/* The password field, with Log In at its right. */
	layout->field[0] = x;
	layout->field[1] = y;
	layout->field[2] = layout->column[1] - GREETER_FIELD - 8;
	layout->field[3] = GREETER_FIELD;
	layout->login[0] = layout->field[0] + layout->field[2] + 8;
	layout->login[1] = y;
	layout->login[2] = GREETER_FIELD;
	layout->login[3] = GREETER_FIELD;

	/* The keypad's keys under the field, or in the column beside it, in the middle of the card's height. */
	layout->key_count = 0U;
	if (form.wanted && form.beside) {
		layout->key_count = kwl_keypad_layout(&greeter_keypad, x + layout->column[1] + GREETER_BESIDE_GAP,
		    layout->card[1] + (layout->card[3] - form.beside_height) / 2, form.beside_width, layout->keys, KWL_KEYPAD_KEYS);
	} else if (form.wanted) {
		layout->key_count = kwl_keypad_layout(&greeter_keypad, x, y + GREETER_FIELD + 8, layout->column[1], layout->keys, KWL_KEYPAD_KEYS);
	}

	/* The message's line under the field (and the keypad), and under it the link that switches between the PIN and the password. */
	layout->message = y + form.keypad_height + GREETER_FIELD + 28;
	layout->link[0] = x;
	layout->link[1] = y + form.keypad_height + message_height + GREETER_FIELD + 40;
	layout->link[2] = layout->column[1];
	layout->link[3] = form.link_height;

	/* The lock screen's styles in the link's line. */
	greeter_layout_styles(server, layout);
}

/*
 * Works out the card with a number of users' rows (0 for one user alone):
 * the heights of its parts and its form, and its place and its column across
 * the output.
 */
static void
greeter_form(
	struct kwl_server *server,
	struct greeter_layout *layout,
	unsigned rows,
	struct greeter_form *form)
{
	int32_t width;
	int32_t height;
	int32_t link_margin;
	int32_t inner;
	int32_t less;
	int32_t top;
	int low;
	int crowded;

	/* One form of the card, in one column and with nothing left out yet. */
	width = (int32_t)server->width;
	height = (int32_t)server->height;
	memset(form, 0, sizeof(*form));
	form->rows_below = GREETER_ROWS_BELOW;

	/* The card: the avatar, the name, the other users' rows, the field and a line for messages. */
	form->base_height = 28 + GREETER_AVATAR + 48 + (int32_t)rows * GREETER_ROW + GREETER_ROWS_BELOW + GREETER_FIELD + 40 + GREETER_LINK + GREETER_LINK_MARGIN;

	/* What a card with little room leaves out above the field. */
	less = GREETER_LOW_LESS_ROWS;
	if (rows == 0U)
		less = GREETER_LOW_LESS;

	/* A low output's card leaves it out. */
	low = 0;
	if (height < GREETER_LOW_HEIGHT) {
		low = 1;
		form->less = less;
	}

	/* The card's height without it. */
	form->base_height -= form->less;

	/* The styles side by side (when sessiond offers more than the password) take a taller line, and the card grows downwards for them. */
	form->link_height = GREETER_LINK;
	link_margin = GREETER_LINK_MARGIN;
	if ((greeter_styles & (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY)) != 0U) {
		form->link_height = GREETER_STYLE_HEIGHT;
		link_margin = GREETER_STYLE_MARGIN;
	}

	/* The keypad just under the field, while the field is typed on it: the card grows downwards for it too. */
	form->wanted = greeter_keypad_wanted(server);
	if (form->wanted)
		form->keypad_height = kwl_keypad_height() + 8;

	/*
	 * Where the card goes in one column: placed by its height without the
	 * styles and the keypad (its top stays where it was), raised as much as
	 * its foot would pass the output's (the clock above it then shrinks,
	 * lock-clock.c); a low output's stands on the power buttons.  The
	 * message's further lines are left out here: they are wrapped to the
	 * width this decides.
	 */
	form->card_height = form->base_height - GREETER_LINK - GREETER_LINK_MARGIN + form->link_height + link_margin + form->keypad_height;
	layout->card[2] = greeter_card_width(server);
	layout->card[0] = (width - layout->card[2]) / 2;
	form->standing = low;
	top = greeter_card_top(height, form->base_height, form->card_height, layout->poweroff[1], form->standing);

	/* Crowded: the card would pass the output's foot, or lie over the power buttons. */
	crowded = greeter_card_covers(server, layout, top, form->card_height);

	/* A crowded card stands on the buttons: with the keypad beside the field where there is width, else without what a low one leaves out. */
	if (crowded) {
		form->standing = 1;
		if (width >= GREETER_BESIDE_OUTPUT) {
			if (form->wanted)
				form->beside = 1;
		} else if (form->less == 0) {
			form->less = less;
			form->base_height -= less;
			form->card_height -= less;
		}
	}

	/* The card's column is its inside, unless the keypad stands beside the field. */
	layout->column[0] = layout->card[0] + 24;
	layout->column[1] = layout->card[2] - 48;
	if (form->beside) {
		/* The card as wide as the output lets it. */
		layout->card[2] = width - 2 * GREETER_LOW_MARGIN;
		if (layout->card[2] > GREETER_BESIDE_WIDTH)
			layout->card[2] = GREETER_BESIDE_WIDTH;
		layout->card[0] = (width - layout->card[2]) / 2;
		inner = layout->card[2] - 48;

		/* A face of ten keys a row (the letters and the symbols) takes more of it. */
		form->beside_width = GREETER_BESIDE_KEYPAD;
		if (!greeter_keypad.digits_only && greeter_keypad.face != KWL_KEYPAD_FACE_DIGITS &&
		    inner - GREETER_BESIDE_GAP - GREETER_BESIDE_FIELD > form->beside_width)
			form->beside_width = inner - GREETER_BESIDE_GAP - GREETER_BESIDE_FIELD;

		/* The field's column is what is left of it. */
		layout->column[0] = layout->card[0] + 24;
		layout->column[1] = inner - GREETER_BESIDE_GAP - form->beside_width;

		/* A low output's rows lose the space under them. */
		if (low && rows != 0U)
			form->rows_below = 0;

		/* The keypad is no longer under the field. */
		form->card_height = form->base_height - GREETER_LINK - GREETER_LINK_MARGIN + form->link_height + link_margin - GREETER_ROWS_BELOW + form->rows_below;
		form->beside_height = kwl_keypad_height();
		form->keypad_height = 0;
		if (form->card_height < form->beside_height + 2 * GREETER_BESIDE_PADDING)
			form->card_height = form->beside_height + 2 * GREETER_BESIDE_PADDING;
	}
}

/*
 * Tells whether the card of a form lies inside the output and clear of the
 * power buttons: one that stands on the buttons with the further line of a
 * message shown on the fewest lines, as it has no other room for it.
 */
static int
greeter_form_fits(
	struct kwl_server *server,
	const struct greeter_layout *layout,
	const struct greeter_form *form)
{
	int32_t card_height;
	int32_t top;
	int covers;

	/* The card's height, and the line kept for a message. */
	card_height = form->card_height;
	if (form->standing)
		card_height += (int32_t)(GREETER_MESSAGE_COVERED - 1U) * GREETER_MESSAGE_STEP;

	/* Where that card would stand. */
	top = greeter_card_top((int32_t)server->height, form->base_height, card_height, layout->poweroff[1], form->standing);
	covers = greeter_card_covers(server, layout, top, card_height);
	if (covers)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Says which users the card's rows stand for.  Fewer rows than users show
 * the users around the selected one, so that a press on a row next to it
 * goes on through the others; two rows are the selected user and the next
 * one, the first again after the last.
 */
static void
greeter_layout_users(
	struct greeter_layout *layout,
	unsigned rows)
{
	unsigned first;
	unsigned index;

	/* Every user from the first, or with the selected one in the middle of the rows. */
	first = 0U;
	if (rows < greeter_user_count && greeter_selected > rows / 2U)
		first = greeter_selected - rows / 2U;

	/* No row is left empty after the last user. */
	if (rows < greeter_user_count && first > greeter_user_count - rows)
		first = greeter_user_count - rows;

	/* Two rows have no middle: the selected one is the first. */
	if (rows < greeter_user_count && rows == GREETER_ROWS_LEAST)
		first = greeter_selected;

	/* Each row's user. */
	layout->row_count = rows;
	memset(layout->row_users, 0, sizeof(layout->row_users));
	for (index = 0U; index < rows; index++)
		layout->row_users[index] = (first + index) % greeter_user_count;
}

/*
 * Gives the top of a card card_height tall: in the middle, a little low, by
 * base_height, or standing on the power buttons (at buttons_top), and at the
 * top of the output when that leaves no room for the time.
 */
static int32_t
greeter_card_top(
	int32_t height,
	int32_t base_height,
	int32_t card_height,
	int32_t buttons_top,
	int standing)
{
	int32_t top;

	/* On the buttons. */
	if (standing) {
		top = buttons_top - GREETER_LOW_MARGIN - card_height;
		if (top < GREETER_LOW_CLOCK)
			top = GREETER_LOW_MARGIN;
		return top;
	}

	/* In the middle, raised where its foot would pass the output's. */
	top = height / 2 - base_height / 2 + height / 16;
	if (top + card_height > height - GREETER_MARGIN)
		top = height - GREETER_MARGIN - card_height;
	if (top < GREETER_MARGIN)
		top = GREETER_MARGIN;

	/* Succeeded: the card's top. */
	return top;
}

/*
 * Says whether a card card_height tall with its top at top would pass the
 * output's foot, or lie over the power buttons (a lock screen has none).
 */
static int
greeter_card_covers(
	struct kwl_server *server,
	const struct greeter_layout *layout,
	int32_t top,
	int32_t card_height)
{
	/* Past the output's foot. */
	if (top + card_height > (int32_t)server->height)
		return 1;

	/* A lock screen has no buttons to lie over. */
	if (server->locked)
		return 0;

	/* Over Restart, the left one of the buttons. */
	if (layout->card[0] + layout->card[2] > layout->restart[0] && top + card_height > layout->restart[1])
		return 1;

	/* Clear of both. */
	return 0;
}

/* Gives the card's width: the usual one, or as much as a narrow output has room for. */
static int32_t
greeter_card_width(
	struct kwl_server *server)
{
	int32_t room;

	/* The output's width, with a little of it at each side. */
	room = (int32_t)server->width - 2 * GREETER_LOW_MARGIN;
	if (room < GREETER_CARD_WIDTH)
		return room;

	/* The usual one fits. */
	return GREETER_CARD_WIDTH;
}

/* Gives the width of the two power buttons: the usual one, or the wide one on a low output and where either's word does not fit. */
static int32_t
greeter_button_width(
	struct kwl_server *server)
{
	int32_t word;

	/* A low output's. */
	if ((int32_t)server->height < GREETER_LOW_HEIGHT)
		return GREETER_BUTTON_WIDE;

	/* A word wider than the usual button's inside. */
	word = glass_text_width(server, SIZE_TITLE, kl_tr("Restart"));
	if (word > GREETER_BUTTON_WIDTH - 8)
		return GREETER_BUTTON_WIDE;
	word = glass_text_width(server, SIZE_TITLE, kl_tr("Shut Down"));
	if (word > GREETER_BUTTON_WIDTH - 8)
		return GREETER_BUTTON_WIDE;

	/* Both fit. */
	return GREETER_BUTTON_WIDTH;
}

/* Says what the pointer is on, and which user's row when it is one. */
static enum greeter_hit
greeter_hit(
	struct kwl_server *server,
	const struct greeter_layout *layout,
	unsigned *user)
{
	unsigned index;
	int inside;
	int login;
	int key;

	/* A user's row, when rows are shown. */
	for (index = 0U; index < layout->row_count; index++) {
		inside = greeter_inside(layout->rows[index], server->pointer_x, server->pointer_y);
		if (inside) {
			*user = layout->row_users[index];
			return GREETER_HIT_USER;
		}
	}

	/* "Try again" in the field's and Log In's place after an attempt of the key ran out of time (ws199-p001). */
	inside = greeter_inside(layout->field, server->pointer_x, server->pointer_y);
	login = greeter_inside(layout->login, server->pointer_x, server->pointer_y);
	if ((inside || login) && greeter_key.step == KWL_KEY_AGAIN)
		return GREETER_HIT_AGAIN;

	/* The field, Log In and the power buttons. */
	if (inside)
		return GREETER_HIT_FIELD;
	if (login)
		return GREETER_HIT_LOGIN;

	/* A key of the PIN's keypad. */
	key = kwl_keypad_hit(layout->keys, layout->key_count, server->pointer_x, server->pointer_y);
	if (key >= 0) {
		*user = (unsigned)key;
		return GREETER_HIT_KEYPAD;
	}

	/* One of the styles offered, in the link's line (ws187-p003, ws172-p007). */
	for (index = 0U; index < layout->style_count; index++) {
		inside = greeter_inside(layout->styles[index], server->pointer_x, server->pointer_y);
		if (inside) {
			*user = index;
			return GREETER_HIT_STYLE;
		}
	}

	/* A lock screen has no power buttons. */
	if (server->locked && layout->style_count != 0U)
		return GREETER_HIT_NONE;

	/* The link, where the styles are not side by side, and the login screen's power buttons. */
	inside = greeter_inside(layout->link, server->pointer_x, server->pointer_y);
	if (inside && layout->style_count == 0U && (greeter_styles & (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY)) != 0U)
		return GREETER_HIT_SWITCH;
	inside = greeter_inside(layout->restart, server->pointer_x, server->pointer_y);
	if (inside)
		return GREETER_HIT_RESTART;
	inside = greeter_inside(layout->poweroff, server->pointer_x, server->pointer_y);
	if (inside)
		return GREETER_HIT_POWEROFF;

	/* Nothing. */
	return GREETER_HIT_NONE;
}

/* Reports whether a point is inside a rectangle (x, y, width, height). */
static int
greeter_inside(
	const int32_t *rect,
	int32_t x,
	int32_t y)
{
	/* Left of it or above it. */
	if (x < rect[0] || y < rect[1])
		return 0;

	/* Right of it or below it. */
	if (x >= rect[0] + rect[2] || y >= rect[1] + rect[3])
		return 0;

	/* Succeeded: the point is inside. */
	return 1;
}

/* Reports whether the pointer lights a rectangle being drawn, which a move onto it or off it then draws again (damage.c). */
static int
greeter_lit(
	struct kwl_server *server,
	const int32_t *rect)
{
	int inside;

	/* The rectangle, recorded with what the scene is drawn with. */
	kwl_hover_probe(server, rect[0], rect[1], rect[2], rect[3]);

	/* Whether the pointer is on it. */
	inside = greeter_inside(rect, server->pointer_x, server->pointer_y);
	return inside;
}

/* Draws the frosted card: the avatar and name, the users' rows, the field and the message. */
static void
greeter_draw_card(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	static const float faint[4] = { 0.10f, 0.14f, 0.22f, 0.62f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float avatar[4] = { 0.26f, 0.48f, 0.86f, 1.0f };
	static const float warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };
	struct glass_shape shape;
	const struct greeter_user *user;
	const float *color;
	const char *link;
	unsigned next;
	char letter[5];
	char line[GREETER_MESSAGE_BYTES];
	struct greeter_lines lines;
	int32_t middle;
	int32_t baseline;
	int32_t limit;
	size_t length;
	unsigned index;
	unsigned kept;
	int inside;
	int field;

	/* The card's shadow. */
	glass_shape_init(&shape, (float)layout->card[0], (float)layout->card[1] + 10.0f, (float)layout->card[2], (float)layout->card[3]);
	shape.quad[0] -= 60.0f;
	shape.quad[1] -= 60.0f;
	shape.quad[2] += 120.0f;
	shape.quad[3] += 120.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = GREETER_CARD_RADIUS;
	shape.soft = 30.0f;
	shape.color[0] = 0.12f;
	shape.color[1] = 0.20f;
	shape.color[2] = 0.34f;
	shape.color[3] = 0.16f;
	glass_shape_draw(server, command, &shape);

	/* The frosted glass, whiter than the windows' so the dark text reads on it. */
	glass_shape_init(&shape, (float)layout->card[0], (float)layout->card[1], (float)layout->card[2], (float)layout->card[3]);
	shape.mode = MODE_GLASS;
	shape.radius = GREETER_CARD_RADIUS;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.62f;
	shape.edge = 0.70f;
	glass_shape_draw(server, command, &shape);

	/* The selected user's avatar: a circle with the first character of the name. */
	user = &greeter_users[greeter_selected];
	if (layout->avatar[2] != 0)
		glass_draw_solid(server, command, (float)layout->avatar[0], (float)layout->avatar[1], (float)GREETER_AVATAR, (float)GREETER_AVATAR, (float)GREETER_AVATAR / 2.0f, avatar);

	/* The first character of the name, all of its bytes, a small letter made capital. */
	length = 1U;
	while (length < sizeof(letter) - 1U && ((unsigned char)user->shown[length] & 0xc0U) == 0x80U)
		length++;
	memcpy(letter, user->shown, length);
	letter[length] = '\0';
	if (letter[0] >= 'a' && letter[0] <= 'z')
		letter[0] = (char)(letter[0] - 'a' + 'A');
	middle = layout->avatar[0] + GREETER_AVATAR / 2;
	limit = layout->column[1] + 16;
	if (layout->avatar[2] != 0) {
		/* White on the blue in the dark appearance too, which turns a white over. */
		kept = kwl_accent_as_is(server);
		greeter_draw_centered(server, command, SIZE_ICON, middle, layout->avatar[1] + GREETER_AVATAR / 2 + 13, letter, GREETER_AVATAR, white);
		kwl_accent_done(server, kept);
	}

	/* The name under it, above the rows (which alone name the users where there is no avatar). */
	baseline = layout->rows[0][1] - 16;
	if (layout->avatar[2] != 0 || greeter_user_count <= 1U)
		greeter_draw_centered(server, command, SIZE_SEARCH, middle, baseline, user->shown, limit, ink);

	/* The users' rows, when there is more than one. */
	greeter_draw_rows(server, command, layout);

	/* The password field and Log In (or what the security key's mode says in their place), and the PIN's keypad under them. */
	greeter_draw_field(server, command, layout);
	kwl_keypad_draw(server, command, &greeter_keypad, layout->keys, layout->key_count, 1.0f);
	for (index = 0U; index < layout->key_count; index++)
		(void)greeter_lit(server, layout->keys[index].rect);

	/* The line under the field: a wrong password, or the wait for the answer (said in the field's place in the key's mode). */
	baseline = layout->message;
	field = greeter_field_wanted();
	if (greeter_starting) {
		greeter_draw_centered(server, command, SIZE_TITLE, middle, baseline, kl_tr("Starting session..."), limit, faint);
	} else if (greeter_waiting && field && greeter_touch) {
		greeter_draw_centered(server, command, SIZE_TITLE, middle, baseline, kl_tr("Touch your security key."), limit, ink);
	} else if (greeter_waiting && field) {
		greeter_draw_centered(server, command, SIZE_TITLE, middle, baseline, kl_tr("Checking..."), limit, faint);
	} else if (greeter_message[0] == '\0' && greeter_style == KL_BACKEND_STYLE_PASSWORD && (server->locked_modifiers & GREETER_CAPS) != 0U) {
		/* Nothing else to say: why the letters of the password come out large. */
		greeter_draw_centered(server, command, SIZE_TITLE, middle, baseline, kl_tr("Caps Lock is on."), limit, ink);
	} else {
		/* The message, on its lines. */
		greeter_message_break(server, &lines, limit, layout->message_most);
		for (index = 0U; index < lines.count; index++) {
			memcpy(line, greeter_message + lines.start[index], lines.length[index]);
			line[lines.length[index]] = '\0';
			greeter_draw_centered(server, command, SIZE_TITLE, middle, baseline + (int32_t)index * GREETER_MESSAGE_STEP, line,
			    limit, warning);
		}
	}

	/* The styles side by side instead of the link (ws187-p003, ws172-p007). */
	if (layout->style_count != 0U) {
		greeter_draw_styles(server, command, layout);
		return;
	}

	/* The link to the next style, while there is another than the password. */
	if ((greeter_styles & (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY)) == 0U || greeter_starting)
		return;
	next = greeter_next_style();
	link = kl_tr("Use your password");
	if (next == KL_BACKEND_STYLE_RECOVERY)
		link = kl_tr("Use your recovery code");
	if (next == KL_BACKEND_STYLE_PIN)
		link = kl_tr("Use your PIN");
	if (next == KL_BACKEND_STYLE_KEY)
		link = kl_tr("Use a security key");
	inside = greeter_lit(server, layout->link);
	color = faint;
	if (inside)
		color = ink;
	greeter_draw_centered(server, command, SIZE_BAR, middle, layout->link[1] + 20, link, limit, color);
}

/*
 * Draws the users' rows the card shows, the selected one lit, and where they
 * are fewer than the users a mark at their right: its height and its place
 * say which part of the users the rows are.
 */
static void
greeter_draw_rows(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	static const float faint[4] = { 0.10f, 0.14f, 0.22f, 0.62f };
	static const float chosen[4] = { 1.0f, 1.0f, 1.0f, 0.55f };
	static const float hover[4] = { 1.0f, 1.0f, 1.0f, 0.28f };
	static const float mark[4] = { 0.10f, 0.14f, 0.22f, 0.35f };
	const struct greeter_user *user;
	const int32_t *row;
	int32_t height;
	int32_t length;
	int32_t top;
	int32_t width;
	unsigned first;
	unsigned hidden;
	unsigned index;
	int inside;

	/* Each row. */
	for (index = 0U; index < layout->row_count; index++) {
		/* The selected user's row is lit, and the one under the pointer a little. */
		row = layout->rows[index];
		user = &greeter_users[layout->row_users[index]];
		inside = greeter_lit(server, row);
		if (layout->row_users[index] == greeter_selected) {
			glass_draw_solid(server, command, (float)row[0], (float)row[1], (float)row[2], (float)row[3], 10.0f, chosen);
		} else if (inside) {
			glass_draw_solid(server, command, (float)row[0], (float)row[1], (float)row[2], (float)row[3], 10.0f, hover);
		}

		/* The name shown, and the account's name at the right. */
		glass_draw_text(server, command, SIZE_TITLE, row[0] + 14, row[1] + 26, user->shown, row[2] - 28, ink);
		width = glass_text_width(server, SIZE_BAR, user->name);
		glass_draw_text(server, command, SIZE_BAR, row[0] + row[2] - 14 - width, row[1] + 26, user->name, 120, faint);
	}

	/* Every user has a row: no mark. */
	if (layout->row_count == 0U || layout->row_count >= greeter_user_count)
		return;

	/* The mark's height is the rows' part of the users. */
	height = (int32_t)layout->row_count * GREETER_ROW - 4;
	length = height * (int32_t)layout->row_count / (int32_t)greeter_user_count;
	if (length < GREETER_MARK_LEAST)
		length = GREETER_MARK_LEAST;

	/* It goes down with the first row's user, to the foot at the last ones. */
	hidden = greeter_user_count - layout->row_count;
	first = layout->row_users[0];
	if (first > hidden)
		first = hidden;
	top = layout->rows[0][1] + (height - length) * (int32_t)first / (int32_t)hidden;
	glass_draw_solid(server, command, (float)(layout->rows[0][0] + layout->rows[0][2] + GREETER_MARK_GAP), (float)top,
	    (float)GREETER_MARK_WIDTH, (float)length, (float)GREETER_MARK_WIDTH / 2.0f, mark);
}

/* Draws the password field (dots for the characters, or its hint) and the Log In button. */
static void
greeter_draw_field(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float field[4] = { 1.0f, 1.0f, 1.0f, 0.86f };
	static const float rim[4] = { 0.26f, 0.48f, 0.86f, 0.90f };
	static const float dot[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	static const float hint[4] = { 0.10f, 0.14f, 0.22f, 0.45f };
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	static const float faint[4] = { 0.10f, 0.14f, 0.22f, 0.62f };
	const char *hint_text;
	const char *first;
	const char *second;
	int32_t again[4];
	int32_t middle;
	int32_t limit;
	float x;
	float y;
	unsigned index;
	unsigned shown;
	int wanted;

	/* After an attempt of the key that ran out of time: "Try again" across the field's and Log In's place (ws199-p001). */
	middle = layout->field[0] + (layout->login[0] + layout->login[2] - layout->field[0]) / 2;
	limit = layout->column[1] + 16;
	if (greeter_key.step == KWL_KEY_AGAIN) {
		again[0] = layout->field[0];
		again[1] = layout->field[1];
		again[2] = layout->login[0] + layout->login[2] - layout->field[0];
		again[3] = layout->field[3];
		greeter_draw_button(server, command, again, kl_tr("Try again"), 1);
		return;
	}

	/* An attempt of the key's mode under way: what it waits for, in the field's place. */
	wanted = greeter_field_wanted();
	if (!wanted) {
		first = kl_tr("Checking...");
		second = NULL;
		if (greeter_key.step == KWL_KEY_CHECKING)
			first = kl_tr("Checking your security key...");
		if (greeter_key.step == KWL_KEY_TOUCH && (greeter_touch || !greeter_key.key_pin)) {
			first = kl_tr("Touch your security key");
			second = kl_tr("or hold it to the reader.");
		}

		/* One line in the middle, or two. */
		if (second == NULL) {
			greeter_draw_centered(server, command, SIZE_TITLE, middle, layout->field[1] + 28, first, limit, ink);
			return;
		}

		/* Two: the touch, and the reader. */
		greeter_draw_centered(server, command, SIZE_TITLE, middle, layout->field[1] + 18, first, limit, ink);
		greeter_draw_centered(server, command, SIZE_BAR, middle, layout->field[1] + 40, second, limit, faint);
		return;
	}

	/* The field: a blue rim around a white box. */
	glass_draw_solid(server, command, (float)layout->field[0] - 2.0f, (float)layout->field[1] - 2.0f, (float)layout->field[2] + 4.0f, (float)layout->field[3] + 4.0f, 12.0f, rim);
	glass_draw_solid(server, command, (float)layout->field[0], (float)layout->field[1], (float)layout->field[2], (float)layout->field[3], 10.0f, field);

	/* The hint while it is empty: the style the field takes. */
	hint_text = kl_tr("Password");
	if (greeter_style == KL_BACKEND_STYLE_RECOVERY)
		hint_text = kl_tr("Recovery code");
	if (greeter_style == KL_BACKEND_STYLE_PIN)
		hint_text = greeter_pin_name();
	if (greeter_style == KL_BACKEND_STYLE_KEY)
		hint_text = kl_tr("Security key PIN");
	if (greeter_password_length == 0U) {
		glass_draw_text(server, command, SIZE_TITLE, layout->field[0] + 16, layout->field[1] + 28, hint_text, layout->field[2] - 32, hint);
	}

	/* A dot a character, as many as fit. */
	shown = greeter_password_length;
	if (shown > (unsigned)((layout->field[2] - 32) / 16))
		shown = (unsigned)((layout->field[2] - 32) / 16);
	y = (float)layout->field[1] + (float)GREETER_FIELD / 2.0f - 5.0f;
	for (index = 0U; index < shown; index++) {
		x = (float)layout->field[0] + 16.0f + (float)index * 16.0f;
		glass_draw_solid(server, command, x, y, 10.0f, 10.0f, 5.0f, dot);
	}

	/* Log In: a right arrow (U+2192, from the glyph cache and its fallback font) on the blue button (ws035-p116). */
	greeter_draw_button(server, command, layout->login, "\xe2\x86\x92", 1);
}

/* Draws one button: frosted, or blue when it is the strong one; lit under the pointer. */
static void
greeter_draw_button(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	const char *label,
	int strong)
{
	static const float blue[4] = { 0.20f, 0.44f, 0.86f, 1.0f };
	static const float blue_lit[4] = { 0.28f, 0.54f, 0.95f, 1.0f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float slate[4] = { 0.17f, 0.23f, 0.31f, 1.0f };
	struct glass_shape shape;
	unsigned kept;
	int inside;

	/* Whether the pointer is on it. */
	inside = greeter_lit(server, rect);

	/* The strong button is solid blue. */
	if (strong) {
		if (inside) {
			glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], 10.0f, blue_lit);
		} else {
			glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], 10.0f, blue);
		}

		/* Its label, white in the dark appearance too, which turns a white over. */
		kept = kwl_accent_as_is(server);
		greeter_draw_centered(server, command, SIZE_SEARCH, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 8, label, rect[2], white);
		kwl_accent_done(server, kept);
		return;
	}

	/* The others are light frosted glass with a slate label, whiter under the pointer. */
	glass_shape_init(&shape, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3]);
	shape.mode = MODE_GLASS;
	shape.radius = (float)rect[3] / 2.0f;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.55f;
	if (inside)
		shape.color[3] = 0.78f;
	shape.edge = 0.80f;
	glass_shape_draw(server, command, &shape);
	greeter_draw_centered(server, command, SIZE_TITLE, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 5, label, rect[2] - 8, slate);
}

/*
 * Draws the mark and the system's name at the bottom left of the output, as
 * on the boot screen (the whole name, never its first letter alone); nothing
 * on a narrow output where the power buttons would cover them.
 */
static void
greeter_draw_brand(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float slate[4] = { 0.17f, 0.23f, 0.31f, 0.95f };
	unsigned kept;
	int32_t x;
	int32_t y;
	int32_t name;

	/* The mark's square, level with the power buttons' foot. */
	x = GREETER_MARGIN;
	y = (int32_t)server->height - GREETER_MARGIN - GREETER_BRAND_MARK;
	if ((int32_t)server->height < GREETER_LOW_HEIGHT)
		y = (int32_t)server->height - GREETER_LOW_MARGIN - GREETER_BRAND_MARK;

	/* How wide the name is, at most as it is drawn. */
	name = glass_text_width(server, SIZE_ICON, ZEDBSD_OS_NAME);
	if (name > 200)
		name = 200;

	/* Under the power buttons (shown on the login screen alone, not while the machine ends): nothing. */
	if (!server->locked && greeter_powering[0] == '\0' &&
	    x + GREETER_BRAND_MARK + 8 + name > layout->restart[0] &&
	    y + GREETER_BRAND_MARK > layout->restart[1])
		return;

	/* The mark in its own colours, not turned over for the dark appearance. */
	kept = kwl_accent_as_is(server);
	glass_draw_mark(server, command, x, y, GREETER_BRAND_MARK, GLASS_MARK_SPLASH, 1.0f);
	kwl_accent_done(server, kept);

	/* The name beside it, on the mark's lower part, in the boot screen's slate. */
	glass_draw_text(server, command, SIZE_ICON, x + GREETER_BRAND_MARK + 8, y + GREETER_BRAND_MARK - 12, ZEDBSD_OS_NAME, 200, slate);
}

/*
 * Draws the time, large, and the date under it, above the middle of the
 * output and clear of the card (ws187-p001, lock-clock.c).
 */
static void
greeter_draw_clock(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float slate[4] = { 0.15f, 0.21f, 0.29f, 1.0f };
	static const float soft[4] = { 0.20f, 0.27f, 0.36f, 0.88f };
	struct kwl_lock_clock clock;
	struct glass_shape shape;
	char text[64];
	char date[64];
	struct tm local;
	time_t now;
	int32_t middle;
	int32_t time_width;
	int32_t date_width;
	int32_t glow_width;
	int large_error;

	/* The time and the date now. */
	now = time(NULL);
	memset(&local, 0, sizeof(local));
	(void)localtime_r(&now, &local);
	(void)strftime(text, sizeof(text), "%H:%M", &local);
	kwl_language_date(&local, KWL_LANGUAGE_DATE_LONG, date, sizeof(date));

	/* Where the two lines go and how large the time is, for this output and this card. */
	middle = (int32_t)server->width / 2;
	kwl_lock_clock_layout((int32_t)server->width, (int32_t)server->height, layout->card[1], &clock);

	/* A low output whose card leaves no room above it has a clock only while the card does not show. */
	if (clock.pixels == 0) {
		if (!server->locked || greeter_lock_card || greeter_powering[0] != '\0')
			return;
		kwl_lock_clock_layout((int32_t)server->width, (int32_t)server->height, (int32_t)server->height, &clock);
	}

	/* The time's digits at that size, or the atlas's clock size when they cannot be made. */
	large_error = glass_large_prepare(server, (unsigned)clock.pixels);
	time_width = glass_text_width(server, SIZE_CLOCK, text);
	if (large_error == 0)
		time_width = glass_large_text_width(server, text);
	date_width = glass_text_width(server, SIZE_SEARCH, date);

	/* The glow is as wide as the wider line. */
	glow_width = time_width;
	if (date_width > glow_width)
		glow_width = date_width;

	/*
	 * A soft pale glow behind the time and the date: a local scrim that
	 * keeps the slate words readable on a bright or busy wallpaper without
	 * darkening the screen (ws035-p109).  In the dark appearance the words
	 * are pale, and the glow behind them is dark.
	 */
	glass_shape_init(
		&shape,
		(float)(middle - glow_width / 2 - GREETER_GLOW_ACROSS),
		(float)(clock.top - GREETER_GLOW_DOWN),
		(float)(glow_width + 2 * GREETER_GLOW_ACROSS),
		(float)(clock.bottom - clock.top + 2 * GREETER_GLOW_DOWN));
	shape.quad[0] -= (float)GREETER_GLOW_SPREAD;
	shape.quad[1] -= (float)GREETER_GLOW_SPREAD;
	shape.quad[2] += (float)(2 * GREETER_GLOW_SPREAD);
	shape.quad[3] += (float)(2 * GREETER_GLOW_SPREAD);
	shape.mode = MODE_SHADOW;
	shape.radius = GREETER_GLOW_RADIUS;
	shape.soft = 60.0f;
	shape.color[0] = 0.97f;
	shape.color[1] = 0.99f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.42f;
	if (server->dark != 0) {
		shape.color[0] = 0.05f;
		shape.color[1] = 0.06f;
		shape.color[2] = 0.09f;
	}
	glass_shape_draw(server, command, &shape);

	/* The time, centred on its baseline. */
	if (large_error == 0) {
		glass_draw_large_text(server, command, middle - time_width / 2, clock.time_baseline, text, slate);
	} else {
		greeter_draw_centered(server, command, SIZE_CLOCK, middle, clock.time_baseline, text, (int32_t)server->width, slate);
	}

	/* The date under it. */
	greeter_draw_centered(server, command, SIZE_SEARCH, middle, clock.date_baseline, date, (int32_t)server->width, soft);
}

/*
 * Draws the lock screen's "Swipe up to unlock" at the foot of the output
 * (ws187-p002): a press being swiped carries it up with the pointer, fading
 * as it nears the swipe's distance.
 */
static void
greeter_draw_hint(
	struct kwl_server *server,
	struct kwl_list *command)
{
	float color[4] = { 0.15f, 0.21f, 0.29f, GREETER_HINT_OPACITY };
	const char *hint;
	int32_t distance;
	int32_t rise;
	int32_t baseline;

	/* How far a press being swiped has gone up, at most the swipe's distance. */
	distance = kwl_lock_swipe_distance((int32_t)server->height);
	rise = 0;
	if (greeter_swipe.pressing && greeter_swipe.up > 0) {
		rise = greeter_swipe.up;
		if (rise > distance)
			rise = distance;
	}

	/* Carried up by the rise, and fading to a third of its opacity at the distance. */
	baseline = (int32_t)server->height - GREETER_HINT_FOOT - rise;
	color[3] = GREETER_HINT_OPACITY * (1.0f - 0.67f * (float)rise / (float)distance);

	/* Draws the words, centred. */
	hint = kl_tr("Swipe up to unlock");
	greeter_draw_centered(server, command, SIZE_SEARCH, (int32_t)server->width / 2, baseline, hint, (int32_t)server->width, color);
}

/*
 * Acts on a swipe on the lock screen (ws187-p002): a lock the session made
 * itself opens within its grace; otherwise the card asks for the secret.
 */
static void
greeter_lock_swiped(
	struct kwl_server *server,
	const char *via)
{
	int grace;

	/* Whether the lock is in its grace now. */
	grace = kwl_lock_grace(greeter_lock_manual, greeter_lock_at, (int64_t)time(NULL), LOCK_GRACE_SECONDS);
	printf("KWL LOCK swipe via=%s grace=%d manual=%u\n", via, grace, greeter_lock_manual);

	/* In its grace: open, without the secret. */
	if (grace) {
		kwl_lock_release(server, "swipe");
		return;
	}

	/* Otherwise the card, with the field taking the keys; a security key there is asked about (ws199-p001). */
	greeter_lock_card = 1U;
	kwl_lock_swipe_reset(&greeter_swipe);
	kwl_key_listen(&greeter_key);
	server->dirty = 1;
}

/* Tells whether a key only modifies the others (Ctrl, Shift, Alt, Super, Caps Lock). */
static int
greeter_key_modifies(
	uint32_t key)
{
	/* Each modifier's code. */
	switch (key) {
	case GREETER_KEY_LEFTCTRL:
	case GREETER_KEY_RIGHTCTRL:
	case GREETER_KEY_LEFTSHIFT:
	case GREETER_KEY_RIGHTSHIFT:
	case GREETER_KEY_LEFTALT:
	case GREETER_KEY_RIGHTALT:
	case GREETER_KEY_LEFTMETA:
	case GREETER_KEY_RIGHTMETA:
	case GREETER_KEY_CAPSLOCK:
		return 1;
	default:
		break;
	}

	/* Succeeded: a key that does more. */
	return 0;
}

/* Draws a line of text centred on a point of its baseline, no wider than limit. */
static void
greeter_draw_centered(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t middle,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	int32_t width;

	/* How wide it is, at most the limit (a longer text is cut in its middle). */
	width = glass_text_width(server, size, text);
	if (width > limit)
		width = limit;

	/* Half of it to the left of the middle. */
	glass_draw_text_middle(server, command, size, middle - width / 2, baseline, text, limit, color);
}

/* Selects a user, clearing what was typed for the one before. */
static void
greeter_select(
	struct kwl_server *server,
	unsigned user)
{
	int match;

	/* A user that is not there. */
	if (user >= greeter_user_count)
		return;

	/* The new user starts with an empty password, and its styles are asked. */
	greeter_selected = user;
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_styles_reset();
	server->dirty = 1;

	/* Another user than the key's owner leaves the key's mode (ws199-p001). */
	match = -1;
	if (greeter_key.known)
		match = strcmp(greeter_key.user, greeter_users[user].name);
	if (match != 0)
		kwl_key_leave(&greeter_key);
}

/* Types a key's character into the password. */
static void
greeter_type(
	struct kwl_server *server,
	uint32_t key)
{
	char character;

	/* The key's character on the US layout, with Shift and Caps Lock (typed-character.c). */
	character = kwl_typed_character(key, server->modifiers, server->locked_modifiers);
	if (character == 0)
		return;

	/* The character into the field. */
	greeter_type_character(server, character);
}

/* Types one character into the field (from the keyboard or the keypad). */
static void
greeter_type_character(
	struct kwl_server *server,
	char character)
{
	int wanted;

	/* While an answer is awaited, or the password is full, nothing is typed. */
	if (greeter_waiting || greeter_password_length + 1U >= sizeof(greeter_password))
		return;

	/* Nor while the key's mode shows no field (ws199-p001). */
	wanted = greeter_field_wanted();
	if (!wanted)
		return;

	/* The PIN takes six digits at most. */
	if (greeter_style == KL_BACKEND_STYLE_PIN) {
		if (character < '0' || character > '9')
			return;
		if (greeter_password_length >= GREETER_PIN_MAX)
			return;
	}

	/* The character, drawn at the next frame. */
	greeter_password[greeter_password_length] = character;
	greeter_password_length++;
	greeter_password[greeter_password_length] = '\0';
	greeter_message[0] = '\0';
	server->dirty = 1;
}

/* Sends the selected user's password to the session manager and erases it. */
static void
greeter_submit(
	struct kwl_server *server)
{
	int attempting;
	int error;

	/* One question at a time; while the styles are asked the secret waits for their answer. */
	greeter_submit_pending = 0U;
	if (greeter_waiting)
		return;
	if (greeter_styles_asked || greeter_styles_wanted) {
		greeter_submit_pending = 1U;
		return;
	}

	/* The key's mode's attempt without its PIN (the touch alone, or the lock's check) sends nothing typed (ws199-p001). */
	attempting = 0;
	if (greeter_style == KL_BACKEND_STYLE_KEY)
		attempting = kwl_key_attempting(&greeter_key);
	if (attempting)
		greeter_erase();

	/* Enter with no PIN or recovery code typed asks nothing and says nothing; an empty password goes, for the account that has one. */
	if (greeter_password_length == 0U && !attempting) {
		if (greeter_style == KL_BACKEND_STYLE_PIN ||
		    greeter_style == KL_BACKEND_STYLE_KEY ||
		    greeter_style == KL_BACKEND_STYLE_RECOVERY)
			return;
	}

	/* A PIN is four to six digits; a shorter one is not sent (it would count as a wrong one). */
	if (greeter_style == KL_BACKEND_STYLE_PIN && (greeter_password_length < GREETER_PIN_MIN || greeter_password_length > GREETER_PIN_MAX)) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("A PIN has four to six digits."));
		server->dirty = 1;
		return;
	}

	/* A security key's PIN has at least four characters (CTAP's least). */
	if (greeter_style == KL_BACKEND_STYLE_KEY && !attempting && greeter_password_length < GREETER_KEY_PIN_MIN) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("A security key's PIN has at least four characters."));
		server->dirty = 1;
		return;
	}

	/* The request (unlock on a session's lock screen), through the backend. */
	greeter_waiting = 1;
	greeter_touch = 0U;
	greeter_message[0] = '\0';
	if (server->locked) {
		error = kl_backend_session_unlock(server->backend, greeter_style, greeter_password);
	} else {
		error = kl_backend_session_authenticate(server->backend, greeter_users[greeter_selected].name, greeter_style, greeter_password);
	}

	/* A session manager busy with another request: the secret stays typed and goes on a later tick. */
	if (error == EBUSY) {
		greeter_waiting = 0;
		greeter_submit_pending = 1U;
		return;
	}

	/* Nothing typed is kept once it is asked. */
	greeter_erase();
	if (error != 0) {
		printf("KWL GREETER send errno=%d\n", error);
		greeter_waiting = 0;

		/* The field was emptied: the line under it says why (a key's mode says it itself). */
		if (greeter_style != KL_BACKEND_STYLE_KEY)
			snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("The login failed."));
		(void)kwl_key_answer(&greeter_key, error, "internal", kwl_milliseconds());
	}

	/* The key's mode waits for the touch (or checks the key) from now. */
	if (error == 0 && greeter_style == KL_BACKEND_STYLE_KEY)
		kwl_key_started(&greeter_key, kwl_milliseconds());

	/* The screen shows the wait. */
	server->dirty = 1;
	printf("KWL GREETER auth user=%s style=%u\n", greeter_users[greeter_selected].name, greeter_style);
}

/*
 * Starts ending the machine (Shut Down or Restart): the screen says so from
 * the next frame, and greeter_power_send sends the request once that
 * picture has been shown.
 */
static void
greeter_power(
	struct kwl_server *server,
	const char *what)
{
	int attempting;
	int error;

	/* Nothing typed stays, and a secret held back is not sent: the screen may come back with nobody there. */
	greeter_erase();

	/*
	 * A security key's attempt would hold the request back until its touch:
	 * one under way is cancelled, as Esc does, and one not sent yet is given
	 * up ("Try again" when the screen comes back).  A password's or a PIN's
	 * check is left alone: cancelled, it would count as a failed try.
	 */
	if (greeter_waiting && greeter_style == KL_BACKEND_STYLE_KEY) {
		error = kl_backend_session_cancel(server->backend);
		if (error != 0)
			printf("KWL GREETER cancel error=%d\n", error);
	} else {
		attempting = kwl_key_attempting(&greeter_key);
		if (attempting)
			(void)kwl_key_answer(&greeter_key, ECANCELED, "canceled", kwl_milliseconds());
	}

	/* The request to send, and when it was asked for. */
	(void)snprintf(greeter_powering, sizeof(greeter_powering), "%s", what);
	greeter_power_sent = 0U;
	greeter_power_frame = server->frame;
	greeter_power_ms = kwl_milliseconds();
	server->dirty = 1;
	printf("KWL GREETER powering=%s frame=%llu\n", what, (unsigned long long)kwl_log_count(server->frame, server->secret_frames));
}

/*
 * Asks for the power action once the "Shutting down..." picture has been
 * shown (two frames on, or GREETER_POWER_MS).  The backend sends it to
 * sessiond (ws131-p005); sessiond's answer is read with the others.  While
 * the backend awaits another answer (a password's check) it is left unsent
 * for the next pass, until GREETER_POWER_BUSY_MS; a request that cannot be
 * sent ends the "Shutting down..." state.
 */
static void
greeter_power_send(
	struct kwl_server *server)
{
	uint64_t elapsed;
	unsigned action;
	int reboot;
	int error;

	/* Sent already. */
	if (greeter_power_sent)
		return;

	/* The picture is shown once two frames have gone since the press, or after the longest wait. */
	elapsed = kwl_milliseconds() - greeter_power_ms;
	if (server->frame < greeter_power_frame + 2U && elapsed < GREETER_POWER_MS)
		return;

	/* The action the button asked for. */
	action = KL_BACKEND_POWER_POWEROFF;
	reboot = strcmp(greeter_powering, "reboot");
	if (reboot == 0)
		action = KL_BACKEND_POWER_REBOOT;

	/* The request, through the backend; one that must wait for another answer is asked again. */
	error = kl_backend_power_action(server->backend, action);
	if (error == EBUSY && elapsed < GREETER_POWER_BUSY_MS)
		return;
	greeter_power_sent = 1U;
	if (error != 0)
		printf("KWL GREETER send errno=%d\n", error);
	printf("KWL GREETER power=%s frames=%llu ms=%llu\n", greeter_powering, (unsigned long long)(server->frame - greeter_power_frame), (unsigned long long)elapsed);

	/* Not asked: the screen comes back and says so. */
	if (error != 0)
		greeter_power_failed(server, error);
}

/*
 * Ends a power request that could not be asked or carried out: the card and
 * the buttons come back and take input again, and the lines under the field
 * say what happened and what works.  A request another one held off (error
 * EBUSY) is to be tried again; the machine is well, so the power button is
 * not named.
 */
static void
greeter_power_failed(
	struct kwl_server *server,
	int error)
{
	const char *happened;
	int restart;

	/* The log names the request before it is dropped. */
	printf("KWL GREETER power failed what=%s error=%d\n", greeter_powering, error);

	/* What did not happen, by the request. */
	happened = kl_tr("The computer could not be turned off.");
	restart = strcmp(greeter_powering, "reboot");
	if (restart == 0)
		happened = kl_tr("The computer could not be restarted.");

	/* No request waits any more. */
	greeter_powering[0] = '\0';
	greeter_power_sent = 0U;

	/* What to do next: try again, or the button, held. */
	if (error == EBUSY) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("Busy. Try again."));
	} else {
		snprintf(greeter_message, sizeof(greeter_message), "%s\n%s", happened,
		    kl_tr("To turn it off, press and hold the power button. Recent changes may be lost."));
	}

	/* Drawn at the next frame. */
	server->dirty = 1;
}

/*
 * Breaks the message under the field into the lines it is drawn on: none
 * while it is not shown; one for a text of one line, as it always was (cut
 * in its middle when too long); for a power failure's two texts, parted by a
 * new line, each wrapped to limit pixels, the second below the first.  A text
 * after a new line alone (greeter_pin_refused) is wrapped on its own.
 */
static void
greeter_message_break(
	struct kwl_server *server,
	struct greeter_lines *lines,
	int32_t limit,
	unsigned most)
{
	char happened[GREETER_MESSAGE_BYTES];
	const char *split;
	size_t rest;
	unsigned first;
	unsigned index;

	/* Nothing is shown while starting or while an answer is awaited. */
	lines->count = 0U;
	if (greeter_starting || greeter_waiting || greeter_message[0] == '\0')
		return;

	/* One line. */
	lines->count = 1U;
	lines->start[0] = 0U;
	split = strchr(greeter_message, '\n');
	if (split == NULL) {
		lines->length[0] = strlen(greeter_message);
		return;
	}

	/* The first text, on half of the lines at the most. */
	(void)snprintf(happened, sizeof(happened), "%.*s", (int)(split - greeter_message), greeter_message);
	lines->count = kwl_text_wrap(server, SIZE_TITLE, happened, limit, most / 2U, lines->start, lines->length);

	/* The second wrapped below it, in the lines left. */
	first = lines->count;
	rest = (size_t)(split - greeter_message) + 1U;
	lines->count += kwl_text_wrap(server, SIZE_TITLE, greeter_message + rest, limit, most - first,
	    &lines->start[first], &lines->length[first]);

	/* Its lines' places in the whole message. */
	for (index = first; index < lines->count; index++)
		lines->start[index] += rest;
}

/*
 * Gives the room the card has for its message's further lines: what the
 * message shown now takes, or more where one shown before it on the same
 * face took more.  The keypad then stays where it is when a digit takes the
 * message away, while an answer is awaited and when a shorter message comes.
 */
static int32_t
greeter_message_room(
	struct kwl_server *server,
	const struct greeter_layout *layout,
	int32_t message_height)
{
	int32_t face[GREETER_ROOM_FACE];
	int differs;

	/* The face of the card now. */
	face[0] = (int32_t)greeter_selected;
	face[1] = (int32_t)greeter_style;
	face[2] = (int32_t)server->width;
	face[3] = (int32_t)server->height;
	face[4] = layout->column[1];

	/* Another face, or a screen starting or ending, gives the room up. */
	differs = memcmp(greeter_room_face, face, sizeof(face));
	if (differs != 0 || greeter_starting || greeter_powering[0] != '\0')
		greeter_room = 0;

	/* Only a screen that takes input keeps room. */
	if (greeter_starting || greeter_powering[0] != '\0')
		return message_height;

	/* The taller of the two is kept from now. */
	memcpy(greeter_room_face, face, sizeof(face));
	if (greeter_room < message_height)
		greeter_room = message_height;

	/* Succeeded: the room for this face. */
	return greeter_room;
}

/* Draws the card of a machine that is ending: "Shutting down..." or "Restarting...", and a turning ring of dots. */
static void
greeter_draw_power(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	struct glass_shape shape;
	const char *words;
	float dot[4];
	float angle;
	float phase;
	float cx;
	float cy;
	int32_t middle;
	unsigned index;
	int reboot;

	/* The card's frosted glass, as the login card's. */
	glass_shape_init(&shape, (float)layout->card[0], (float)layout->card[1], (float)layout->card[2], (float)layout->card[3]);
	shape.mode = MODE_GLASS;
	shape.radius = GREETER_CARD_RADIUS;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.62f;
	shape.edge = 0.70f;
	glass_shape_draw(server, command, &shape);

	/* The words, in the card's upper half. */
	words = kl_tr("Shutting down...");
	reboot = strcmp(greeter_powering, "reboot");
	if (reboot == 0)
		words = kl_tr("Restarting...");
	middle = layout->card[0] + layout->card[2] / 2;
	greeter_draw_centered(server, command, SIZE_SEARCH, middle, layout->card[1] + layout->card[3] * 2 / 5, words, layout->card[2] - 32, ink);

	/* The spinner under them: dots on a ring, the brightest turning with the time. */
	cx = (float)middle;
	cy = (float)(layout->card[1] + layout->card[3] * 2 / 3);
	phase = (float)(kwl_milliseconds() % GREETER_SPINNER_MS) / (float)GREETER_SPINNER_MS;
	for (index = 0U; index < GREETER_SPINNER_DOTS; index++) {
		angle = 6.2831853f * (float)index / (float)GREETER_SPINNER_DOTS;
		dot[0] = 0.26f;
		dot[1] = 0.48f;
		dot[2] = 0.86f;
		dot[3] = 0.25f + 0.75f * fmodf(1.0f + (float)index / (float)GREETER_SPINNER_DOTS - phase, 1.0f);
		glass_draw_solid(server, command, cx + 22.0f * sinf(angle) - 5.0f, cy - 22.0f * cosf(angle) - 5.0f, 10.0f, 10.0f, 5.0f, dot);
	}
}

/*
 * Acts on one answer of the session manager's: 0 granted (OK), EACCES
 * refused (FAIL, with its word: kl_backend_session_reason), EBUSY another
 * request under way, EIO not done (ERROR), another a line not understood.
 */
static void
greeter_answered(
	struct kwl_server *server,
	int error)
{
	enum kwl_key_action action;
	const char *answer;
	int attempting;

	/* The screen is redrawn with the result (no touch is awaited any more); the answer as the manager said it. */
	server->dirty = 1;
	greeter_touch = 0U;
	answer = "?";
	if (error == 0) {
		answer = "OK";
	} else if (error == EACCES) {
		answer = "FAIL";
	} else if (error == EBUSY) {
		answer = "BUSY";
	} else if (error == EIO) {
		answer = "ERROR";
	}

	/* The log names the answer and its word. */
	printf("KWL GREETER answer=%s reason=%s\n", answer, kl_backend_session_reason(server->backend));

	/* The attempt a sleep cancelled ends without a word. */
	if (greeter_answer_quiet && greeter_waiting && error != 0) {
		greeter_answer_quiet = 0U;
		greeter_waiting = 0;
		return;
	}

	/* Any other answer is said. */
	greeter_answer_quiet = 0U;

	/*
	 * The key's mode's attempt (ws199-p001): granted at once, or once
	 * "Checking" has shown half a second (the tick then unlocks); ended
	 * because its key went (the owner is asked again, nothing is said).
	 */
	attempting = kwl_key_attempting(&greeter_key);
	action = KWL_KEY_NOTHING;
	if (greeter_waiting && attempting)
		action = kwl_key_answer(&greeter_key, error, kl_backend_session_reason(server->backend), kwl_milliseconds());
	if (action == KWL_KEY_WAIT) {
		printf("KWL GREETER key granted wait\n");
		return;
	}

	/* The attempt ended because its key went: nothing said, the owner asked again. */
	if (attempting && action == KWL_KEY_NOTHING) {
		greeter_waiting = 0;
		greeter_message[0] = '\0';
		printf("KWL GREETER key attempt ended step=%d\n", (int)greeter_key.step);
		return;
	}

	/* Unlocked: the desktop shows again. */
	if (error == 0 && greeter_waiting && server->locked) {
		greeter_unlock(server);
		printf("KWL LOCK unlocked\n");
		return;
	}

	/* Logged in: the screen stays until sessiond closes the descriptor (the session is then ready). */
	if (error == 0 && greeter_waiting) {
		greeter_waiting = 0;
		greeter_starting = 1;

		/* A power request still held back is dropped: the manager reads no request of this screen's after a login. */
		if (greeter_powering[0] != '\0')
			printf("KWL GREETER power dropped what=%s\n", greeter_powering);
		greeter_powering[0] = '\0';
		printf("KWL GREETER starting\n");
		return;
	}

	/* A refusal says why; another failure says it failed. */
	if (action == KWL_KEY_REFUSED)
		printf("KWL GREETER key refused step=%d\n", (int)greeter_key.step);
	if (error == EACCES) {
		greeter_refused(server);
	} else if (error == EBUSY) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("Busy. Try again."));
	} else if (error == EIO) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("The login failed."));
	}

	/* The next secret can be typed. */
	greeter_waiting = 0;
}

/*
 * Says why sessiond refused the secret, and asks the styles again after a
 * wrong PIN (the fifth turns the PIN off).
 */
static void
greeter_refused(
	struct kwl_server *server)
{
	const char *reason;
	int same;
	int worded;

	/* The PIN is off now (five wrong ones): the password. */
	reason = kl_backend_session_reason(server->backend);
	same = strcmp(reason, "pin-off");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("Use your password."));
		greeter_styles &= ~KL_BACKEND_STYLE_PIN;
		if (greeter_styles == 0U)
			greeter_styles = KL_BACKEND_STYLE_PASSWORD;
		greeter_style_take(greeter_first_style());

		/* The password turned off (WS200): another way. */
		if (greeter_style != KL_BACKEND_STYLE_PASSWORD)
			snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("That way to sign in is turned off. Use another."));
		return;
	}

	/* The account cannot log in. */
	same = strcmp(reason, "locked");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("This account is locked."));
		return;
	}

	/*
	 * Too many wrong PINs of an account without a password: nothing was
	 * checked, the PIN stays offered and the next try waits.  The words are
	 * long, so they start with a new line, which greeter_message_break wraps.
	 */
	same = strcmp(reason, "pin-wait");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "\n%s", kl_tr("Too many wrong PINs. Try again in 5 minutes."));
		return;
	}

	/* A PIN the security chip did not judge (a Secure PIN): not the user's mistake either. */
	if (greeter_style == KL_BACKEND_STYLE_PIN) {
		worded = greeter_pin_refused(reason);
		if (worded != 0)
			return;
	}

	/* The check itself failed (passkey is missing or broke): not the user's mistake. */
	same = strcmp(reason, "internal");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("The login failed."));
		return;
	}

	/* The check took too long. */
	same = strcmp(reason, "timeout");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("That took too long. Try again."));
		return;
	}

	/* A way to sign in the account turned off (WS200): said, and the styles asked again. */
	same = strcmp(reason, "style-off");
	if (same == 0) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("That way to sign in is turned off. Use another."));
		greeter_styles_wanted = 1U;
		return;
	}

	/* A security key's refusals (ws172-p003). */
	if (greeter_style == KL_BACKEND_STYLE_KEY) {
		greeter_key_refused(reason);
		return;
	}

	/* A wrong PIN: said, and whether the PIN is still offered is asked. */
	if (greeter_style == KL_BACKEND_STYLE_PIN) {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("Wrong PIN. Try again."));
		greeter_styles_wanted = 1U;
		return;
	}

	/* A wrong recovery code, its words long enough to be wrapped. */
	if (greeter_style == KL_BACKEND_STYLE_RECOVERY) {
		snprintf(greeter_message, sizeof(greeter_message), "\n%s", kl_tr("That recovery code is wrong. Try again."));
		return;
	}

	/* A wrong password. */
	snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("Wrong password. Try again."));
}

/*
 * Says why a PIN was not judged and, when it cannot be used now, takes it
 * out of the ways offered.  Returns 1 when the reason is one of these, 0
 * when it is not.
 */
static int
greeter_pin_refused(
	const char *reason)
{
	const char *said;
	unsigned styles;
	unsigned left;
	int lost;

	/* What would be left without the PIN, as the pin-off refusal leaves it. */
	styles = greeter_styles & ~KL_BACKEND_STYLE_PIN;
	if (styles == 0U)
		styles = KL_BACKEND_STYLE_PASSWORD;
	left = 0U;
	if ((styles & KL_BACKEND_STYLE_PASSWORD) != 0U)
		left |= KWL_PIN_LEFT_PASSWORD;
	if ((styles & KL_BACKEND_STYLE_RECOVERY) != 0U)
		left |= KWL_PIN_LEFT_RECOVERY;
	if ((styles & KL_BACKEND_STYLE_KEY) != 0U)
		left |= KWL_PIN_LEFT_OTHER;

	/* Words it, or leaves it to the other refusals. */
	said = kwl_pin_words(reason, left, &lost);
	if (said == NULL)
		return 0;

	/*
	 * A PIN that cannot be used goes from the ways offered.  Its message is
	 * long, so it starts with a new line, which greeter_message_break wraps;
	 * the other words are short and stay on one line.
	 */
	if (lost != 0) {
		greeter_styles = styles;
		greeter_style_take(greeter_first_style());
		snprintf(greeter_message, sizeof(greeter_message), "\n%s", kl_tr(said));
	} else {
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr(said));
	}

	/* Succeeded: the reason was one of these. */
	return 1;
}

/* Takes the lock screen away: the desktop shows, and the idle time starts again. */
static void
greeter_unlock(
	struct kwl_server *server)
{
	/* No answer is awaited any more, and no key's mode stays. */
	greeter_waiting = 0;
	kwl_key_reset(&greeter_key, 1U);
	server->locked = 0U;
	server->lock_input_ms = kwl_milliseconds();
	kwl_lid_unlocked(&server->lid);
	kwl_system_keys_changed(server);
	greeter_lock_tell(server);
	kwl_lock_idle_pace(server);
}

/* Tells sessiond whether the lock screen shows; a session without one has nothing to tell. */
static void
greeter_lock_tell(
	struct kwl_server *server)
{
	int error;

	/* LOCKED or UNLOCKED. */
	error = kl_backend_session_lock_state(server->backend, server->locked);
	if (error != 0 && error != ENOTSUP)
		printf("KWL LOCK tell locked=%u errno=%d\n", server->locked, error);
}

/* Starts the styles again for a new user or screen: the password until sessiond says more. */
static void
greeter_styles_reset(
	void)
{
	greeter_styles = KL_BACKEND_STYLE_PASSWORD;
	greeter_secure_pin = 0U;
	greeter_style_take(KL_BACKEND_STYLE_PASSWORD);
	greeter_style_chosen = 0U;
	greeter_styles_wanted = 1U;
	greeter_submit_pending = 0U;
}

/* Makes the field take a style, its keypad starting on the letters for the password and the recovery code, on the digits otherwise. */
static void
greeter_style_take(
	unsigned style)
{
	greeter_style = style;
	kwl_keypad_reset(&greeter_keypad, 0U);
	if (style == KL_BACKEND_STYLE_PASSWORD || style == KL_BACKEND_STYLE_RECOVERY)
		greeter_keypad.face = KWL_KEYPAD_FACE_LETTERS;
}

/* Asks sessiond the selected user's styles (the session's own on the lock screen). */
static void
greeter_styles_ask(
	struct kwl_server *server)
{
	const char *user;
	int error;

	/* The login screen names the user; the lock screen's is the session's. */
	user = NULL;
	if (!server->locked)
		user = greeter_users[greeter_selected].name;
	error = kl_backend_session_styles(server->backend, user);

	/* A busy manager is asked again on a later tick; any other failure leaves the password alone. */
	if (error == EBUSY)
		return;
	greeter_styles_wanted = 0U;
	if (error == 0)
		greeter_styles_asked = 1U;
}

/*
 * Takes sessiond's styles: the PIN is offered (and taken first unless the
 * user chose another way) or not (the password or the recovery code then).
 */
static void
greeter_styles_take(
	struct kwl_server *server)
{
	unsigned styles;

	/*
	 * The styles as sessiond offers them (WS200: the password too may be
	 * turned off); none known, the password.
	 */
	styles = kl_backend_session_styles_get(server->backend);
	greeter_styles = styles & (KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY);
	if (greeter_styles == 0U)
		greeter_styles = KL_BACKEND_STYLE_PASSWORD;

	/* The recovery code stands in the password's place; offered both, the password stays and the row keeps to its places. */
	if ((greeter_styles & KL_BACKEND_STYLE_PASSWORD) != 0U)
		greeter_styles &= ~KL_BACKEND_STYLE_RECOVERY;
	greeter_secure_pin = 0U;
	if ((styles & KL_BACKEND_STYLE_SECURE_PIN) != 0U)
		greeter_secure_pin = 1U;
	server->dirty = 1;
	printf("KWL GREETER styles=%u\n", greeter_styles);

	/* The key's mode keeps the key's style (its owner has a key, whatever was said, ws199-p001). */
	if (greeter_key.step != KWL_KEY_OFF) {
		greeter_styles |= KL_BACKEND_STYLE_KEY;
		greeter_style = KL_BACKEND_STYLE_KEY;
		return;
	}

	/* A style no longer offered gives way to the first one offered, and what was typed for it goes. */
	if ((greeter_styles & greeter_style) == 0U) {
		greeter_erase();
		greeter_style_take(greeter_first_style());
	}

	/* No PIN: the password or the recovery code (or the key the user chose). */
	if ((greeter_styles & KL_BACKEND_STYLE_PIN) == 0U)
		return;

	/* The PIN first, while nothing is typed and the user did not choose another way. */
	if (!greeter_style_chosen && greeter_password_length == 0U)
		greeter_style = KL_BACKEND_STYLE_PIN;
}

/* Switches the field to the next style the user has: the password or the recovery code, the PIN, a security key (the link under it). */
static void
greeter_style_switch(
	struct kwl_server *server)
{
	/* Only while another style than the password is offered and no answer is awaited. */
	if ((greeter_styles & (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY)) == 0U || greeter_waiting)
		return;

	/* The next style, chosen as a press chooses it. */
	greeter_style_choose(server, greeter_next_style());
}

/*
 * Lays out the styles side by side in the link's line (ws187-p003 on the
 * lock screen, ws172-p007 on the login screen): those sessiond offers the
 * user now, in the order of greeter_style_order, each an equal part of the
 * line; none while neither the PIN nor a security key is offered.
 */
static void
greeter_layout_styles(
	struct kwl_server *server,
	struct greeter_layout *layout)
{
	int32_t part;
	unsigned index;
	unsigned count;

	UNUSED_PARAMETER(server);

	/* Offers none until sessiond offers more than the password. */
	layout->style_count = 0U;
	if ((greeter_styles & (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY)) == 0U)
		return;

	/* The styles offered, in their order; never more than the row's places. */
	count = 0U;
	for (index = 0U; index < GREETER_ORDERED && count < GREETER_STYLES; index++) {
		if ((greeter_styles & greeter_style_order[index]) != 0U) {
			layout->style_bits[count] = greeter_style_order[index];
			count++;
		}
	}

	/* Each an equal part of the link's line, a small gap between them. */
	part = layout->link[2] / (int32_t)count;
	for (index = 0U; index < count; index++) {
		layout->styles[index][0] = layout->link[0] + (int32_t)index * part + 2;
		layout->styles[index][1] = layout->link[1];
		layout->styles[index][2] = part - 4;
		layout->styles[index][3] = layout->link[3];
	}

	/* Succeeded: the styles are laid out. */
	layout->style_count = count;
}

/*
 * Draws the lock screen's styles side by side (ws187-p003): the field's
 * style lit, the one under the pointer lighter, the others' names faint.
 */
static void
greeter_draw_styles(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct greeter_layout *layout)
{
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	static const float faint[4] = { 0.10f, 0.14f, 0.22f, 0.62f };
	static const float chosen[4] = { 1.0f, 1.0f, 1.0f, 0.70f };
	static const float hover[4] = { 1.0f, 1.0f, 1.0f, 0.32f };
	const int32_t *rect;
	const float *color;
	const char *label;
	unsigned index;
	int inside;

	/* Each style offered. */
	for (index = 0U; index < layout->style_count; index++) {
		/* Its pill: lit when the field takes it, lighter under the pointer. */
		rect = layout->styles[index];
		inside = greeter_lit(server, rect);
		color = faint;
		if (layout->style_bits[index] == greeter_style) {
			glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], (float)rect[3] / 2.0f, chosen);
			color = ink;
		} else if (inside) {
			glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], (float)rect[3] / 2.0f, hover);
			color = ink;
		}

		/* Its name. */
		label = kl_tr("Password");
		if (layout->style_bits[index] == KL_BACKEND_STYLE_RECOVERY)
			label = kl_tr("Recovery code");
		if (layout->style_bits[index] == KL_BACKEND_STYLE_PIN)
			label = greeter_pin_name();
		if (layout->style_bits[index] == KL_BACKEND_STYLE_KEY)
			label = kl_tr("Security Key");
		greeter_draw_centered(server, command, SIZE_BAR, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 5, label, rect[2] - 8, color);
	}
}

/*
 * Makes the field take a style the lock screen offers, chosen by a press
 * (ws187-p003); nothing typed for the other stays.
 */
static void
greeter_style_choose(
	struct kwl_server *server,
	unsigned style)
{
	enum kwl_key_action action;

	/* Keeps the style while an answer is awaited. */
	if (greeter_waiting)
		return;

	/* Has nothing to change for the style the field takes already. */
	if (style == greeter_style)
		return;

	/* The style, chosen by the user, with nothing typed; its keypad on its first face. */
	greeter_style_take(style);
	greeter_style_chosen = 1U;
	greeter_erase();
	greeter_message[0] = '\0';
	server->dirty = 1;

	/* Another style than the key's leaves the key's mode (ws199-p001). */
	if (style != KL_BACKEND_STYLE_KEY) {
		kwl_key_leave(&greeter_key);
		return;
	}

	/* The key's: its owner's step when the owner is known, else the owner is asked. */
	action = kwl_key_choose(&greeter_key, greeter_users[greeter_selected].name);
	if (action == KWL_KEY_ENTER)
		greeter_key_enter(server, greeter_selected);
}

/* Erases what has been typed. */
static void
greeter_erase(
	void)
{
	/* Every byte, not only the characters typed; nothing waits to be sent. */
	memset(greeter_password, 0, sizeof(greeter_password));
	greeter_password_length = 0U;
	greeter_submit_pending = 0U;
}

/*
 * Gives the style after the field's in greeter_style_order, among those
 * offered.
 */
static unsigned
greeter_next_style(void)
{
	unsigned at;
	unsigned step;
	unsigned next;

	/* Where the field's style is in the order (the password when it is none of them). */
	at = 0U;
	for (step = 0U; step < GREETER_ORDERED; step++) {
		if (greeter_style_order[step] == greeter_style)
			at = step;
	}

	/* The next one offered after it, around the order (WS200: the password may be off). */
	for (step = 1U; step <= GREETER_ORDERED; step++) {
		next = greeter_style_order[(at + step) % GREETER_ORDERED];
		if ((greeter_styles & next) != 0U)
			return next;
	}

	/* None offered: the password. */
	return KL_BACKEND_STYLE_PASSWORD;
}

/* Gives the name of the user's PIN, in the screen's language: the Secure PIN's own when it is one. */
static const char *
greeter_pin_name(
	void)
{
	/* The Secure PIN keeps its name. */
	if (greeter_secure_pin != 0U)
		return kl_tr("Secure PIN");

	/* The ordinary PIN. */
	return kl_tr("PIN");
}

/* Gives the first style offered in greeter_style_order (the password when none is). */
static unsigned
greeter_first_style(void)
{
	unsigned index;

	/* The first of the order the user has. */
	for (index = 0U; index < GREETER_ORDERED; index++) {
		if ((greeter_styles & greeter_style_order[index]) != 0U)
			return greeter_style_order[index];
	}

	/* None offered: the password. */
	return KL_BACKEND_STYLE_PASSWORD;
}

/* Says why a security key's attempt was refused (ws172-p003). */
static void
greeter_key_refused(
	const char *reason)
{
	const char *said;
	int same;

	/* No registered key plugged in. */
	said = kl_tr("Wrong security key PIN. Try again.");
	same = strcmp(reason, "no-key");
	if (same == 0)
		said = kl_tr("No registered security key is plugged in.");

	/* The key locked itself (too many wrong PINs). */
	same = strcmp(reason, "key-locked");
	if (same == 0)
		said = kl_tr("The security key is locked.");

	/* The key did not answer as it should. */
	same = strcmp(reason, "device");
	if (same == 0)
		said = kl_tr("The security key did not answer.");

	/* A key that may have been copied. */
	same = strcmp(reason, "cloned");
	if (same == 0)
		said = kl_tr("This security key cannot be used.");

	/* A key that asks its PIN although the account does not (ws199-p001 R6). */
	same = strcmp(reason, "pin-required");
	if (same == 0)
		said = kl_tr("Enter your security key's PIN.");

	/* The line under the field. */
	snprintf(greeter_message, sizeof(greeter_message), "%s", said);
}

/*
 * Tells whether the keypad shows under the field: while the field takes the
 * PIN or a security key's PIN, and while it takes the password or the
 * recovery code where a keyboard is not what types it, and nothing is
 * starting or ending.
 */
static int
greeter_keypad_wanted(
	struct kwl_server *server)
{
	int field;

	/* Nothing to type while starting or ending. */
	if (greeter_starting || greeter_powering[0] != '\0')
		return 0;

	/* No field in its place. */
	field = greeter_field_wanted();
	if (!field)
		return 0;

	/* The PIN, or a security key's PIN. */
	if (greeter_style == KL_BACKEND_STYLE_PIN || greeter_style == KL_BACKEND_STYLE_KEY)
		return 1;

	/* The password or the recovery code: a finger on the field asked for it. */
	if (greeter_keypad_asked)
		return 1;

	/* Or there is a touch screen and no keyboard. */
	if ((server->capabilities & (GREETER_SEAT_KEYBOARD | GREETER_SEAT_TOUCH)) == GREETER_SEAT_TOUCH)
		return 1;

	/* The keyboard types it. */
	return 0;
}

/*
 * Tells whether the field shows: always but in the security key's mode
 * while it waits for the touch, checks the key or offers "Try again".
 */
static int
greeter_field_wanted(void)
{
	/* The key's mode's steps without the field. */
	if (greeter_style == KL_BACKEND_STYLE_KEY && greeter_key.step != KWL_KEY_OFF && greeter_key.step != KWL_KEY_PIN)
		return 0;

	/* The field. */
	return 1;
}

/* Acts on a press of the keypad's key at index: a character typed, one erased, the PIN sent, or the keypad changed. */
static void
greeter_keypad_press(
	struct kwl_server *server,
	const struct greeter_layout *layout,
	unsigned index)
{
	enum kwl_keypad_action action;
	char character;

	/* A key that is not there, or nothing to type while an answer is awaited. */
	if (index >= layout->key_count || greeter_waiting)
		return;

	/*
	 * What the key does.  Nothing is logged for it, nor for another face it
	 * lays out: the presses would tell what is typed (input-secret.c).
	 */
	action = kwl_keypad_press(&greeter_keypad, &layout->keys[index], &character);
	server->dirty = 1;

	/* A character, Backspace, or Enter. */
	switch (action) {
	case KWL_KEYPAD_CHARACTER:
		greeter_type_character(server, character);
		break;
	case KWL_KEYPAD_BACKSPACE:
		if (greeter_password_length > 0U) {
			greeter_password_length--;
			greeter_password[greeter_password_length] = '\0';
		}

		/* One erased. */
		break;
	case KWL_KEYPAD_ENTER:
		greeter_submit(server);
		break;
	default:
		break;
	}
}

/*
 * Tells whether the screen listens for security keys (ws199-p001): the
 * login screen while it is not starting, ending or going to sleep, the
 * lock screen while its card shows.
 */
static int
greeter_key_listening(
	struct kwl_server *server)
{
	/* The lock screen: its card. */
	if (server->locked) {
		if (greeter_lock_card)
			return 1;
		return 0;
	}

	/* Not a login screen, or one starting or ending. */
	if (!server->greeter || greeter_starting || greeter_powering[0] != '\0')
		return 0;

	/* A sleep under way: whose the key is waits for the wake, and sessiond has the sleep alone to answer. */
	if (server->sleep.state != KWL_SLEEP_IDLE)
		return 0;

	/* Succeeded: the login screen listens. */
	return 1;
}

/*
 * Moves the security key's mode on, every tick: a grant held back until
 * "Checking" has shown half a second, and KEYOWNER once it may be asked
 * (after the styles, while nothing else is awaited, the display handed
 * over).
 */
static void
greeter_key_tick(
	struct kwl_server *server)
{
	enum kwl_key_action action;
	uint64_t now_ms;
	uint64_t next_ms;
	uint64_t owner_ms;
	int listening;
	int due;
	int error;

	/* A grant held back that is due; the timer waits for one still held back. */
	now_ms = kwl_milliseconds();
	action = kwl_key_tick(&greeter_key, now_ms);
	if (action == KWL_KEY_GRANTED)
		greeter_key_granted(server);
	next_ms = kwl_key_next(&greeter_key);

	/* Whose a key is, once it may be asked (on the clock: a second after the last asking). */
	listening = greeter_key_listening(server);
	if (!listening || greeter_waiting || greeter_styles_asked || greeter_styles_wanted || greeter_submit_pending || !server->handed_over) {
		greeter_wait(server, &greeter_key_timer, "lock-key", next_ms);
		return;
	}

	/* Not a second since the last asking: the timer waits for the earlier of the two times. */
	due = kwl_key_owner_due(&greeter_key, now_ms);
	if (!due) {
		owner_ms = kwl_key_owner_next(&greeter_key);
		if (owner_ms < next_ms)
			next_ms = owner_ms;
		greeter_wait(server, &greeter_key_timer, "lock-key", next_ms);
		return;
	}

	/* The timer waits for a grant held back; the answer to the asking moves the mode on. */
	greeter_wait(server, &greeter_key_timer, "lock-key", next_ms);

	/* Asked. */
	error = kl_backend_session_key_owner(server->backend);
	kwl_key_owner_sent(&greeter_key, now_ms, error);
	printf("KWL GREETER key owner asked error=%d\n", error);
}

/* Takes KEYOWNER's answer: the owner selected in its step, a key not registered here said, or the password again when the key went. */
static void
greeter_key_owner_taken(
	struct kwl_server *server,
	int error)
{
	struct kl_backend_key_owner answer;
	struct kwl_key_owner owner;
	enum kwl_key_action action;
	unsigned shown;
	unsigned style;
	int listening;
	int user;

	/* The answer, nothing taken while the screen does not listen. */
	kl_backend_session_key_owner_get(server->backend, &answer);
	listening = greeter_key_listening(server);
	if (!listening) {
		greeter_key.owner_asked = 0U;
		return;
	}

	/* The owner among the users shown (the lock screen's own user). */
	user = -1;
	if (answer.found)
		user = greeter_user_index(answer.user);
	shown = 0U;
	if (user >= 0)
		shown = 1U;

	/* What the mode makes of it. */
	memset(&owner, 0, sizeof(owner));
	owner.error = error;
	owner.found = answer.found;
	owner.user = answer.user;
	owner.key_pin = answer.key_pin;
	owner.key_touch = answer.key_touch;
	owner.card = answer.card;
	owner.reason = answer.reason;
	action = kwl_key_owner_answer(&greeter_key, &owner, shown);
	printf("KWL GREETER key owner error=%d found=%u user=%s reason=%s action=%d\n", error, answer.found, answer.user, answer.reason,
	    (int)action);
	server->dirty = 1;

	/* Acts on it. */
	switch (action) {
	case KWL_KEY_ENTER:
		greeter_key_enter(server, (unsigned)user);
		break;
	case KWL_KEY_NOT_HERE:
		snprintf(greeter_message, sizeof(greeter_message), "%s", kl_tr("This security key is not registered here."));
		break;
	case KWL_KEY_LEAVE:
		/* The key went: the password again, or the recovery code that stands in its place, with nothing typed. */
		style = KL_BACKEND_STYLE_PASSWORD;
		if ((greeter_styles & KL_BACKEND_STYLE_RECOVERY) != 0U)
			style = KL_BACKEND_STYLE_RECOVERY;
		greeter_style_take(style);
		greeter_erase();
		greeter_message[0] = '\0';
		break;
	default:
		break;
	}
}

/*
 * Shows the owner's step of the security key's mode: the owner selected
 * (the login screen), the key's style with nothing typed and the keypad
 * on its digits; the attempt without the PIN goes at once (the touch, or
 * the lock's check).
 */
static void
greeter_key_enter(
	struct kwl_server *server,
	unsigned user)
{
	int attempting;

	/* The owner, on the login screen (its styles are asked again). */
	if (!server->locked && user != greeter_selected)
		greeter_select(server, user);

	/* The key's style, with nothing typed. */
	greeter_styles |= KL_BACKEND_STYLE_KEY;
	greeter_style_take(KL_BACKEND_STYLE_KEY);
	greeter_style_chosen = 1U;
	greeter_erase();
	greeter_message[0] = '\0';
	server->dirty = 1;

	/* The touch alone, or the lock's check: sent at once (after the styles, when they are asked). */
	attempting = kwl_key_attempting(&greeter_key);
	if (attempting)
		greeter_submit(server);
}

/* The security key's attempt was granted after "Checking" showed long enough: the lock screen unlocks. */
static void
greeter_key_granted(
	struct kwl_server *server)
{
	/* Only an attempt still awaited on the lock screen. */
	if (!greeter_waiting || !server->locked)
		return;

	/* Unlocked: the desktop shows again. */
	greeter_unlock(server);
	server->dirty = 1;
	printf("KWL LOCK unlocked via=key-checked\n");
}

/* Takes "Try again" after the key's attempt ran out of time: the owner's step again. */
static void
greeter_key_try_again(
	struct kwl_server *server)
{
	enum kwl_key_action action;

	/* Only while nothing is awaited. */
	if (greeter_waiting)
		return;

	/* The step again. */
	action = kwl_key_try_again(&greeter_key);
	if (action == KWL_KEY_ENTER)
		greeter_key_enter(server, greeter_selected);
}

/* Gives the index of the user shown with an account's name, or -1. */
static int
greeter_user_index(
	const char *name)
{
	unsigned index;
	int same;

	/* Each user shown. */
	for (index = 0U; index < greeter_user_count; index++) {
		same = strcmp(greeter_users[index].name, name);
		if (same == 0)
			return (int)index;
	}

	/* None. */
	return -1;
}

/*
 * Takes a security key that came or went (the backend's keys_changed,
 * ws199-p001): the screen that listens asks whose it is; a USB key that
 * went during an attempt cancels it.
 */
void
kwl_greeter_keys_changed(
	struct kwl_server *server)
{
	enum kwl_key_action action;
	int listening;
	int error;

	/* Only the login screen and the lock screen. */
	if (!server->greeter && !server->locked)
		return;

	/* What the mode makes of it. */
	listening = greeter_key_listening(server);
	action = kwl_key_keys_changed(&greeter_key, (unsigned)listening);
	if (action != KWL_KEY_CANCEL)
		return;

	/* The attempt's key went: cancelled (its answer asks the owner again). */
	error = kl_backend_session_cancel(server->backend);
	printf("KWL GREETER key went cancel error=%d\n", error);
}

/*
 * The compositor's own security key dialog let its keys go (key-ask.c): a
 * key it held was skipped by the lock screen's question, which does not ask
 * again by itself, so it is asked once more.
 */
void
kwl_greeter_key_released(
	struct kwl_server *server)
{
	int listening;

	/* Only the lock screen's card waits for a key while the desktop's dialog could hold one. */
	if (!server->locked)
		return;

	/* No card while the key is not listened to. */
	listening = greeter_key_listening(server);
	if (!listening)
		return;

	/* The owner of the keys is asked again. */
	kwl_key_listen(&greeter_key);
}

/*
 * Readies the login or lock screen for a sleep: the key's attempt under
 * way is cancelled, the login screen asks again after the wake whose a key
 * still plugged in is, and the lock screen's card closes (the wake shows
 * the clock and the hint first).
 */
void
kwl_greeter_sleep(
	struct kwl_server *server)
{
	int attempting;
	int error;

	/* Only the login screen and the lock screen. */
	if (!server->greeter && !server->locked)
		return;

	/* An attempt of the key's under way is cancelled. */
	attempting = kwl_key_sleep(&greeter_key);
	if (attempting) {
		error = kl_backend_session_cancel(server->backend);
		greeter_answer_quiet = 1U;
		printf("KWL GREETER sleep cancel error=%d\n", error);
	}

	/* The lock screen's card closes, with nothing typed. */
	if (server->locked && greeter_lock_card) {
		greeter_lock_card = 0U;
		kwl_lock_swipe_reset(&greeter_swipe);
		greeter_erase();
		greeter_message[0] = '\0';
		server->dirty = 1;
		printf("KWL LOCK card closed via=sleep\n");
	}
}

/*
 * Logs where the PIN's keypad is and its first and last keys, for the
 * tests' pointer (its keys are a grid: the digits 3 by 4), or that none
 * shows.
 */
static void
greeter_keypad_log(
	struct kwl_server *server)
{
	struct greeter_layout layout;
	const struct kwl_keypad_key *last;

	/* Where everything goes. */
	greeter_layout(server, &layout);

	/* No keypad; the styles under the field then stand higher.  Said once while the screen shows. */
	if (layout.key_count == 0U) {
		if (greeter_keypad_logged == GREETER_KEYPAD_UNSAID) {
			printf("KWL GREETER keypad none\n");
			greeter_keypad_logged = GREETER_KEYPAD_NONE;
		}

		/* The styles' places, when they are not where the log said. */
		greeter_places_log(&layout);
		return;
	}

	/*
	 * The first key and the last, once while the screen shows: a line for
	 * each layout would tell which keys were pressed (input-secret.c).  The
	 * styles under the keypad follow.
	 */
	last = &layout.keys[layout.key_count - 1U];
	if (greeter_keypad_logged != GREETER_KEYPAD_SAID) {
		printf("KWL GREETER keypad keys=%zu face=%u x=%d y=%d right=%d bottom=%d\n", layout.key_count, (unsigned)greeter_keypad.face, layout.keys[0].rect[0],
		    layout.keys[0].rect[1], last->rect[0] + last->rect[2], last->rect[1] + last->rect[3]);
		greeter_keypad_logged = GREETER_KEYPAD_SAID;
	}
	greeter_places_log(&layout);
}

/*
 * Logs where the link to the next style and the styles side by side are,
 * for the tests' pointer, when the screen shows and when other styles are
 * offered than the log said.
 */
static void
greeter_places_log(
	const struct greeter_layout *layout)
{
	unsigned index;
	int bits_changed;

	/* Whether the styles differ from what the log last said. */
	bits_changed = memcmp(greeter_logged_bits, layout->style_bits, sizeof(greeter_logged_bits[0]) * layout->style_count);

	/*
	 * The log says it already: lines were written, and either no style is
	 * offered yet or the styles offered are the ones it said.  A move alone
	 * is not said: it follows a press (the keypad or a message coming and
	 * going), which the log does not tell (input-secret.c).
	 */
	if (greeter_places_logged &&
	    (layout->style_count == 0U ||
	     (greeter_logged_count == layout->style_count && bits_changed == 0)))
		return;

	/* Where the link to the next style is. */
	printf("KWL GREETER link x=%d y=%d width=%d height=%d\n", layout->link[0], layout->link[1], layout->link[2], layout->link[3]);

	/* Where each style offered is (none while only the password is). */
	for (index = 0U; index < layout->style_count; index++) {
		printf("KWL GREETER style-at style=%u x=%d y=%d width=%d height=%d\n", layout->style_bits[index], layout->styles[index][0], layout->styles[index][1],
		    layout->styles[index][2], layout->styles[index][3]);
	}

	/* What the log now says, to be compared with the next layout. */
	memcpy(greeter_logged_bits, layout->style_bits, sizeof(greeter_logged_bits[0]) * layout->style_count);
	greeter_logged_count = layout->style_count;
	greeter_places_logged = 1U;
}

/* Lays the screen out and logs where its styles are when others are offered. */
static void
greeter_places_report(
	struct kwl_server *server)
{
	struct greeter_layout layout;

	/* Where everything goes now. */
	greeter_layout(server, &layout);

	/* The styles' lines, when others are offered. */
	greeter_places_log(&layout);
}

/*
 * Arms one of the screen's timers for at_ms (UINT64_MAX: no wait), whose
 * pass looks at the time again (kwl_greeter_tick).
 */
static void
greeter_wait(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	/* The timer, readied once. */
	if (timer->fire == NULL)
		kwl_timer_init(timer, name, greeter_wait_fired);

	/* The pass at that time moves the screen's wait on. */
	kwl_timer_set(server, timer, at_ms);
}

/*
 * Ends a wait of the screen: the pass the timer woke hides the card left
 * alone, shows a grant held back, or asks whose a key is
 * (kwl_greeter_tick looks at the time and at the screen's state).
 */
static void
greeter_wait_fired(
	void *context,
	struct kwl_timer *timer)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(timer);
}
