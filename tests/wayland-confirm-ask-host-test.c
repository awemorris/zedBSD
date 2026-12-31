/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the dialog that confirms who the person is and takes
 * their new PIN (userland/desktop/wayland/confirm-ask.c, with the real
 * confirm-form.c and lock-keypad.c): when it opens and closes, what it
 * takes of the input, what it sends to the session manager, and where its
 * parts are on large and small screens.
 *
 * The compositor, the backend, the drawing, the fonts and the clock are
 * faked here.  The check reads the dialog only through what the dialog's
 * drawing is given and what the backend is sent.
 *
 * Built and run by wayland-confirm-ask-host-test.sh.
 */

#include "userland/desktop/wayland/confirm-ask.c"

#include "userland/desktop/wayland/glass.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <stdio.h>
#include <string.h>

/* The evdev codes the check presses. */
#define TEST_KEY_ESC		1U
#define TEST_KEY_1		2U
#define TEST_KEY_0		11U
#define TEST_KEY_BACKSPACE	14U
#define TEST_KEY_TAB		15U
#define TEST_KEY_ENTER		28U
#define TEST_KEY_A		30U

/* The seat's capabilities. */
#define TEST_POINTER		1U
#define TEST_KEYBOARD		2U
#define TEST_TOUCH		4U

/* The compositor, the surface of the program that asks, and its toplevel. */
static struct kwl_server test_server;
static struct kwl_object test_surface;
static struct kwl_object test_toplevel;

/* The clock, and what the fakes saw. */
static uint64_t test_now = 1000U;
static unsigned test_cancels;
static unsigned test_confirms;
static unsigned test_gives;
static unsigned test_drains;
static int test_confirm_error;
static int test_give_error;
static int test_managed = 1;

/* What the last confirm and give carried. */
static uint32_t test_confirm_id;
static unsigned test_confirm_style;
static char test_confirm_secret[KWL_CONFIRM_SECRET_SIZE];
static uint32_t test_give_id;
static char test_give_pin[KWL_CONFIRM_SECRET_SIZE];
static char test_give_password[KWL_CONFIRM_SECRET_SIZE];
static int test_give_has_password;

/* The last view drawn, and a form of zeros for a dialog never drawn. */
static const struct kwl_confirm_view *test_view;
static const struct kwl_confirm_form test_no_form;

/* The other dialogs, as the check says they show. */
static int test_other_dialog;

static unsigned test_checks;
static unsigned test_failures;

uint64_t
kwl_milliseconds(
	void)
{
	return test_now;
}

const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

int
kl_backend_session_managed(
	const struct kl_backend *backend)
{
	(void)backend;
	return test_managed;
}

int
kl_backend_session_confirm(
	struct kl_backend *backend,
	uint32_t id,
	unsigned style,
	const char *secret)
{
	(void)backend;
	test_confirms++;
	test_confirm_id = id;
	test_confirm_style = style;
	snprintf(test_confirm_secret, sizeof(test_confirm_secret), "%s", secret);
	return test_confirm_error;
}

int
kl_backend_session_give(
	struct kl_backend *backend,
	uint32_t id,
	const char *pin,
	const char *password)
{
	(void)backend;
	test_gives++;
	test_give_id = id;
	snprintf(test_give_pin, sizeof(test_give_pin), "%s", pin);
	test_give_has_password = password != NULL;
	snprintf(test_give_password, sizeof(test_give_password), "%s", password != NULL ? password : "");
	return test_give_error;
}

int
kl_backend_session_change_cancel(
	struct kl_backend *backend)
{
	(void)backend;
	test_cancels++;
	return 0;
}

void
kwl_key_view_drain(
	void)
{
	test_drains++;
}

void
kwl_confirm_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	(void)server;
	(void)command;
	test_view = view;
}

int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)strlen(text) * 7;
}

int
kwl_admin_ask_showing(
	void)
{
	return test_other_dialog == 1;
}

int
kwl_key_ask_showing(
	void)
{
	return test_other_dialog == 2;
}

int
kwl_bluetooth_ask_showing(
	void)
{
	return test_other_dialog == 3;
}

int
kwl_power_dialog_showing(
	struct kwl_server *server)
{
	(void)server;
	return test_other_dialog == 4;
}

int
kwl_system_dialog_showing(
	void)
{
	return test_other_dialog == 1 || test_other_dialog == 2 || kwl_confirm_ask_showing();
}

void
kwl_popup_dismiss_grab(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_data_drag_cancel(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_seat_grabs_end(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_touch_cancel(
	struct kwl_server *server,
	const char *reason)
{
	(void)server;
	(void)reason;
}

void
kwl_tablet_cancel(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_seat_focus(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_seat_pointer_update(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_cursor_frame(
	struct kwl_server *server,
	uint32_t edges)
{
	(void)server;
	(void)edges;
}

void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	(void)at_ms;
}

void
kwl_backdrop_reset(
	struct kwl_server *server)
{
	(void)server;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	(void)server;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned kept)
{
	(void)server;
	(void)kept;
}

void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
}

static void
test_check(
	int condition,
	const char *what)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL %s\n", what);
}

/* Readies a screen of the given size with a keyboard and a mouse, no dialog and no count. */
static void
test_ready(
	int width,
	int height)
{
	kwl_confirm_ask_close(&test_server, "reset");
	memset(&test_server, 0, sizeof(test_server));
	test_server.width = (uint32_t)width;
	test_server.height = (uint32_t)height;
	test_server.glass = 1U;
	test_server.settings = (struct kwl_settings_store *)&test_server;
	test_server.capabilities = TEST_POINTER | TEST_KEYBOARD;
	memset(&test_surface, 0, sizeof(test_surface));
	test_surface.kind = KWL_SURFACE;
	memset(&test_toplevel, 0, sizeof(test_toplevel));
	test_toplevel.kind = KWL_TOPLEVEL;
	test_toplevel.surface = &test_surface;
	test_cancels = 0U;
	test_confirms = 0U;
	test_gives = 0U;
	test_drains = 0U;
	test_confirm_error = 0;
	test_give_error = 0;
	test_other_dialog = 0;
	test_view = NULL;
	test_now += 1000U;
}

/* The form the last frame showed. */
static const struct kwl_confirm_form *
test_form(
	void)
{
	if (test_view == NULL)
		return &test_no_form;
	return test_view->form;
}

/* Draws one whole frame. */
static void
test_frame(
	void)
{
	test_server.dirty = 1;
	kwl_confirm_ask_draw(&test_server, NULL);
}

/* Moves the clock and runs a pass. */
static void
test_advance(
	uint64_t milliseconds)
{
	test_now += milliseconds;
	kwl_confirm_ask_tick(&test_server);
}

/* A change begun from the surface. */
static int
test_begin(
	void)
{
	return kwl_confirm_ask_begin(&test_server, &test_surface, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
}

/* One word of the manager's. */
static void
test_word(
	unsigned kind,
	uint32_t id,
	unsigned styles,
	unsigned first,
	unsigned account)
{
	struct kl_backend_change_answer answer;

	memset(&answer, 0, sizeof(answer));
	answer.kind = kind;
	answer.id = id;
	answer.styles = styles;
	answer.first = first;
	answer.account = account;
	answer.reason = kind == KL_BACKEND_CHANGE_AGAIN ? "bad-secret" : "";
	kwl_confirm_ask_take(&test_server, &answer);
}

/* A dialog asking for the PIN or the password, drawn and past the moment it takes nothing. */
static void
test_open_ask(
	void)
{
	(void)test_begin();
	test_word(KL_BACKEND_CHANGE_ASK, 7U, KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PIN, 0U);
	test_frame();
	test_advance(500U);
	test_frame();
}

/* One key pressed and released. Returns whether the dialog took both. */
static int
test_key(
	uint32_t key)
{
	int pressed;
	int released;

	pressed = kwl_confirm_ask_key(&test_server, key, 1U);
	released = kwl_confirm_ask_key(&test_server, key, 0U);
	return pressed && released;
}

/* The digits of a text, typed with the digit keys. */
static void
test_type(
	const char *digits)
{
	for (; *digits != '\0'; digits++) {
		if (*digits == '0')
			(void)test_key(TEST_KEY_0);
		else
			(void)test_key(TEST_KEY_1 + (uint32_t)(*digits - '1'));
	}
}

/* Puts the pointer in the middle of a place. */
static void
test_point(
	const int32_t *rect)
{
	test_server.pointer_x = rect[0] + rect[2] / 2;
	test_server.pointer_y = rect[1] + rect[3] / 2;
}

/* Presses and releases the left button on a place. */
static void
test_press(
	const int32_t *rect)
{
	test_point(rect);
	(void)kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 1U);
	(void)kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 0U);
}

/* The shown keypad key that does action (and types character), or NULL. */
static const struct kwl_keypad_key *
test_pad(
	enum kwl_keypad_action action,
	char character)
{
	size_t index;

	if (test_view == NULL)
		return NULL;
	for (index = 0U; index < test_view->layout.key_count; index++) {
		if (test_view->layout.keys[index].action == action &&
		    test_view->layout.keys[index].character == character)
			return &test_view->layout.keys[index];
	}
	return NULL;
}

/* Presses a shown keypad key. Returns whether there was one. */
static int
test_tap_pad(
	enum kwl_keypad_action action,
	char character)
{
	const struct kwl_keypad_key *key;

	key = test_pad(action, character);
	if (key == NULL)
		return 0;
	test_press(key->rect);
	return 1;
}

/* Whether every byte of the form is zero but the message, which is the empty text. */
static int
test_wiped(
	const struct kwl_confirm_form *form)
{
	struct kwl_confirm_form clean;

	memset(&clean, 0, sizeof(clean));
	clean.message = form->message;
	return form->message != NULL && form->message[0] == '\0' && memcmp(&clean, form, sizeof(clean)) == 0;
}

/* 1: a PIN typed as the proof. */
static void
test_proof(void)
{
	test_ready(1280, 800);
	test_open_ask();
	test_check(kwl_confirm_ask_showing() == 1, "1: the dialog shows");
	test_check(kwl_confirm_ask_holds(&test_server) == 1, "1: the dialog holds the input");
	test_type("1234");
	test_check(test_form()->typed_length == 4U, "1: four digits typed");
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirms == 1U, "1: confirm once");
	test_check(test_confirm_id == 7U && test_confirm_style == KL_BACKEND_STYLE_PIN, "1: confirm by the PIN");
	test_check(strcmp(test_confirm_secret, "1234") == 0, "1: confirm the digits");
	test_check(test_form()->secret[0] == '\0', "1: the form keeps no secret");
}

/* 2: the new PIN, twice. */
static void
test_new_pin(void)
{
	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	(void)test_key(TEST_KEY_ENTER);
	test_word(KL_BACKEND_CHANGE_NEED, 8U, 0U, 0U, 0U);
	test_frame();
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_gives == 1U, "2: give once");
	test_check(test_give_id == 8U && strcmp(test_give_pin, "5678") == 0 && !test_give_has_password, "2: give the PIN alone");
	test_check(test_form()->pin[0] == '\0', "2: the form keeps no PIN");
}

/* 3: a wrong PIN leaves the password alone, with no row of ways. */
static void
test_again(void)
{
	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	(void)test_key(TEST_KEY_ENTER);
	test_word(KL_BACKEND_CHANGE_AGAIN, 9U, KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PASSWORD, 0U);
	test_frame();
	test_check(test_form()->ways == KWL_CONFIRM_WAY_PASSWORD, "3: the password alone");
	test_check(test_view != NULL && test_view->layout.way_count == 0U, "3: no row of ways");
}

/* 4: nothing acts for half a second after the first frame, or after the screen changes. */
static void
test_arming(void)
{
	const struct kwl_keypad_key *one;

	test_ready(1280, 800);
	(void)test_begin();
	test_word(KL_BACKEND_CHANGE_ASK, 7U, KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN, 0U);
	test_frame();
	test_advance(499U);
	test_check(test_key(TEST_KEY_ESC) == 1, "4: a key is taken at 499 ms");
	test_check(kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "4: Esc does nothing at 499 ms");
	one = test_pad(KWL_KEYPAD_CHARACTER, '1');
	test_check(one != NULL, "4: the keypad shows");
	if (one != NULL)
		test_press(one->rect);
	test_check(test_form()->typed_length == 0U, "4: a press does nothing at 499 ms");
	test_advance(1U);
	if (one != NULL)
		test_press(one->rect);
	test_check(test_form()->typed_length == 1U, "4: a press acts at 500 ms");

	/* The screen changes: what is shown anew takes nothing for half a second. */
	test_type("234");
	kwl_confirm_ask_refit();
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirms == 0U, "4: nothing acts before the new places are drawn");
	test_frame();
	test_advance(499U);
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirms == 0U, "4: Enter does nothing 499 ms after the change");
	test_advance(1U);
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirms == 1U, "4: Enter acts 500 ms after the change");
}

/* 5: the input of another machine changes nothing and does not restart the minute. */
static void
test_lent(void)
{
	int32_t cancel[4];

	test_ready(1280, 800);
	test_open_ask();
	memset(cancel, 0, sizeof(cancel));
	if (test_view != NULL)
		memcpy(cancel, test_view->layout.cancel, sizeof(cancel));
	test_server.input_lent = 1U;
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 1U) == 1, "5: a lent key is taken");
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 0U) == 1, "5: a lent release is taken");
	test_point(cancel);
	test_check(kwl_confirm_ask_motion(&test_server) == 1, "5: a lent motion is taken");
	test_check(kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 1U) == 1, "5: a lent press is taken");
	test_check(kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 0U) == 1, "5: a lent button's release is taken");
	(void)kwl_confirm_ask_key(&test_server, TEST_KEY_ESC, 1U);
	test_check(test_form()->typed_length == 0U && kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "5: nothing changes");
	test_advance(59000U);
	(void)kwl_confirm_ask_key(&test_server, TEST_KEY_1, 1U);
	(void)kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 1U);
	test_advance(1000U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "5: lent input does not restart the minute");
	test_server.input_lent = 0U;
}

/* 6: the minute runs while the person is asked, not while the manager works. */
static void
test_idle(void)
{
	test_ready(1280, 800);
	test_open_ask();
	test_advance(59000U);
	(void)test_key(TEST_KEY_1);
	test_advance(59999U);
	test_check(kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "6: open before a minute without a touch");
	test_advance(1U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "6: closed after a minute");
	test_check(test_wiped(test_form()), "6: the form is wiped");

	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	(void)test_key(TEST_KEY_ENTER);
	test_advance(200000U);
	test_advance(30000U);
	test_check(kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "6: open while the manager checks");
	test_word(KL_BACKEND_CHANGE_AGAIN, 9U, KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN, 0U);
	test_advance(59999U);
	test_check(kwl_confirm_ask_showing() == 1, "6: the minute starts again with AGAIN");
	test_advance(1U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "6: closed a minute after AGAIN");
}

/* Checks that the dialog closed once, with the form wiped, and stays closed. */
static void
test_closed_once(
	const struct kwl_confirm_form *form,
	const char *what)
{
	char text[96];

	test_advance(100U);
	test_advance(120000U);
	snprintf(text, sizeof(text), "7: %s closes and cancels once", what);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, text);
	snprintf(text, sizeof(text), "7: %s wipes the form", what);
	test_check(test_wiped(form), text);
}

/* 7: every way it is given up. */
static void
test_given_up(void)
{
	const struct kwl_confirm_form *form;

	/* Esc. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("12");
	form = test_form();
	(void)test_key(TEST_KEY_ESC);
	test_closed_once(form, "Esc");

	/* The lock. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("12");
	form = test_form();
	test_server.locked = 1U;
	test_advance(1U);
	test_closed_once(form, "the lock");

	/* The sleep. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("12");
	form = test_form();
	kwl_confirm_ask_close(&test_server, "sleep");
	test_closed_once(form, "sleep");

	/* The power button. */
	test_ready(1280, 800);
	test_open_ask();
	form = test_form();
	kwl_confirm_ask_close(&test_server, "power");
	test_closed_once(form, "the power button");

	/* The window goes: its surface, or its toplevel. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("12");
	form = test_form();
	kwl_confirm_ask_gone(&test_surface);
	test_closed_once(form, "the surface");
	test_ready(1280, 800);
	test_open_ask();
	form = test_form();
	kwl_confirm_ask_gone(&test_toplevel);
	test_closed_once(form, "the toplevel");

	/* The answer cannot be sent. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	form = test_form();
	test_confirm_error = EIO;
	(void)test_key(TEST_KEY_ENTER);
	test_closed_once(form, "a send that fails");

	/* The new PIN cannot be sent. */
	test_ready(1280, 800);
	test_open_ask();
	test_word(KL_BACKEND_CHANGE_NEED, 8U, 0U, 0U, 0U);
	test_frame();
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_type("5678");
	form = test_form();
	test_give_error = EIO;
	(void)test_key(TEST_KEY_ENTER);
	test_closed_once(form, "a give that fails");
}

/* 8: what is typed at the field goes nowhere after a close that was not the person's. */
static void
test_drained(void)
{
	test_ready(1280, 800);
	test_open_ask();
	test_server.locked = 1U;
	test_advance(1U);
	test_check(test_drains == 1U, "8: the lock at the field keeps the rest of the typing");

	test_ready(1280, 800);
	test_open_ask();
	(void)test_key(TEST_KEY_ESC);
	test_check(test_drains == 0U, "8: Esc keeps nothing");

	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	(void)test_key(TEST_KEY_ENTER);
	test_server.locked = 1U;
	test_advance(1U);
	test_check(test_drains == 0U, "8: the lock while the manager checks keeps nothing");
}

/* 9: the change's end closes without a cancel. */
static void
test_ended(void)
{
	const struct kwl_confirm_form *form;

	test_ready(1280, 800);
	test_open_ask();
	test_type("12");
	form = test_form();
	test_word(KL_BACKEND_CHANGE_DONE, 0U, 0U, 0U, 0U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 0U && test_wiped(form), "9: DONE closes and cancels nothing");

	test_ready(1280, 800);
	test_open_ask();
	test_word(KL_BACKEND_CHANGE_FAILED, 0U, 0U, 0U, 0U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 0U, "9: FAILED closes and cancels nothing");
	test_check(kwl_confirm_ask_holds(&test_server) == 0, "9: the input is free again");
}

/* 10: a change given up before the first word, and what stops a change from beginning or opening. */
static void
test_before_word(void)
{
	test_ready(1280, 800);
	test_check(test_begin() == 0, "10: a change begins");
	test_check(kwl_confirm_ask_showing() == 0, "10: nothing shows yet");
	test_check(test_begin() == EBUSY, "10: one change at a time");
	kwl_confirm_ask_close(&test_server, "gone");
	test_check(test_cancels == 1U, "10: it is cancelled");
	test_word(KL_BACKEND_CHANGE_ASK, 7U, KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN, 0U);
	test_check(kwl_confirm_ask_showing() == 0, "10: the later ASK does not open it");

	test_ready(1280, 800);
	test_other_dialog = 3;
	test_check(test_begin() == EBUSY, "10: not while another dialog shows");

	test_ready(1280, 800);
	(void)test_begin();
	test_other_dialog = 4;
	test_word(KL_BACKEND_CHANGE_ASK, 7U, KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN, 0U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "10: a dialog that came first keeps the screen");

	test_ready(1280, 800);
	(void)test_begin();
	test_server.screen_off = 1U;
	test_word(KL_BACKEND_CHANGE_NEED, 7U, 0U, 0U, 0U);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "10: it does not open with the screen off");

	test_ready(1280, 800);
	test_server.glass = 0U;
	test_check(test_begin() == ENOTSUP, "10: not with a look that draws no text");
	test_ready(1280, 800);
	test_server.greeter = 1U;
	test_check(test_begin() == ENOTSUP, "10: not on the login screen");
	test_ready(1280, 800);
	test_managed = 0;
	test_check(test_begin() == ENOTSUP, "10: not without a session manager");
	test_managed = 1;
}

/* 11: a key held when it closes is released to no one else. */
static void
test_held(void)
{
	test_ready(1280, 800);
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_A, 1U) == 0, "11: a key is another's while it is closed");
	test_open_ask();
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 1U) == 1, "11: a key is taken");
	test_word(KL_BACKEND_CHANGE_FAILED, 0U, 0U, 0U, 0U);
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 2U) == 1, "11: its repeat stays with the card");
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 0U) == 1, "11: its release stays with the card");
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 1U) == 0, "11: the next press is another's");
	test_check(kwl_confirm_ask_key(&test_server, TEST_KEY_1, 0U) == 0, "11: and so is its release");
}

/* Whether two places have a point in common. */
static int
test_meet(
	const int32_t *one,
	const int32_t *other)
{
	if (one[2] <= 0 || one[3] <= 0 || other[2] <= 0 || other[3] <= 0)
		return 0;
	return one[0] < other[0] + other[2] && other[0] < one[0] + one[2] &&
	    one[1] < other[1] + other[3] && other[1] < one[1] + one[3];
}

/* Whether a place is inside another. */
static int
test_inside(
	const int32_t *inner,
	const int32_t *outer)
{
	return inner[0] >= outer[0] && inner[1] >= outer[1] &&
	    inner[0] + inner[2] <= outer[0] + outer[2] && inner[1] + inner[3] <= outer[1] + outer[3];
}

/* Every place of a layout is on the screen and in the card, and no two meet. */
static int
test_layout_good(
	const struct kwl_confirm_layout *layout,
	int width,
	int height)
{
	const int32_t *places[KWL_KEYPAD_KEYS + KWL_CONFIRM_WAYS + 8U];
	int32_t screen[4];
	size_t count;
	size_t i;
	size_t j;

	screen[0] = 0;
	screen[1] = 0;
	screen[2] = width;
	screen[3] = height;
	if (!test_inside(layout->card, screen))
		return 0;
	count = 0U;
	places[count++] = layout->title;
	places[count++] = layout->line;
	places[count++] = layout->person;
	places[count++] = layout->field;
	places[count++] = layout->enter;
	places[count++] = layout->message;
	places[count++] = layout->cancel;
	for (i = 0U; i < layout->way_count; i++)
		places[count++] = layout->ways[i];
	for (i = 0U; i < layout->key_count; i++)
		places[count++] = layout->keys[i].rect;
	for (i = 0U; i < count; i++) {
		if (places[i][2] > 0 && places[i][3] > 0 && !test_inside(places[i], layout->card))
			return 0;
		for (j = i + 1U; j < count; j++) {
			if (test_meet(places[i], places[j]))
				return 0;
		}
	}
	return layout->cancel[2] > 0 && layout->cancel[3] > 0 && layout->field[2] > 0 && layout->title[2] > 0;
}

/* 12: the places on large, low, narrow and small screens. */
static void
test_places(void)
{
	static const int32_t sizes[][2] = { { 1280, 800 }, { 640, 400 }, { 360, 640 }, { 480, 320 } };
	struct kwl_confirm_layout asked;
	char what[96];
	unsigned size;
	int good;

	for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
		test_ready(sizes[size][0], sizes[size][1]);
		test_open_ask();
		snprintf(what, sizeof(what), "12: %dx%d, the proof's places", (int)sizes[size][0], (int)sizes[size][1]);
		good = test_view != NULL && test_view->layout.way_count == 2U && test_view->layout.key_count != 0U &&
		    test_layout_good(&test_view->layout, sizes[size][0], sizes[size][1]);
		test_check(good, what);
		if (test_view == NULL)
			continue;
		if (sizes[size][0] == 640) {
			snprintf(what, sizeof(what), "12: 640x400, the keypad beside the field");
			test_check(test_view->layout.key_count != 0U &&
			    test_view->layout.keys[0].rect[0] >= test_view->layout.enter[0] + test_view->layout.enter[2], what);
		}
		asked = test_view->layout;

		/* While the manager checks, the card stays as it is and the field covers the keypad. */
		test_type("1234");
		(void)test_key(TEST_KEY_ENTER);
		test_frame();
		snprintf(what, sizeof(what), "12: %dx%d, the check's places", (int)sizes[size][0], (int)sizes[size][1]);
		good = memcmp(test_view->layout.card, asked.card, sizeof(asked.card)) == 0 && test_view->layout.key_count == 0U &&
		    test_view->layout.enter[2] == 0 && test_view->layout.field[3] > asked.field[3] &&
		    test_layout_good(&test_view->layout, sizes[size][0], sizes[size][1]);
		test_check(good, what);

		/* A password typed where no keyboard is shows its letters. */
		test_server.capabilities = TEST_TOUCH;
		test_word(KL_BACKEND_CHANGE_NEED, 8U, 0U, 0U, 1U);
		test_frame();
		test_type("5678");
		(void)test_key(TEST_KEY_ENTER);
		test_type("5678");
		(void)test_key(TEST_KEY_ENTER);
		test_frame();
		snprintf(what, sizeof(what), "12: %dx%d, the password's keypad", (int)sizes[size][0], (int)sizes[size][1]);
		good = test_form()->step == KWL_CONFIRM_PASSWORD && test_pad(KWL_KEYPAD_CHARACTER, 'q') != NULL &&
		    test_view->layout.way_count == 0U && test_layout_good(&test_view->layout, sizes[size][0], sizes[size][1]);
		test_check(good, what);
	}

	/* With a keyboard the password has no keypad, until a finger is on the field. */
	test_ready(1280, 800);
	test_open_ask();
	test_word(KL_BACKEND_CHANGE_NEED, 8U, 0U, 0U, 1U);
	test_frame();
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_frame();
	test_check(test_view != NULL && test_form()->step == KWL_CONFIRM_PASSWORD && test_view->layout.key_count == 0U,
	    "12: no keypad for the password with a keyboard");
	if (test_view != NULL)
		test_press(test_view->layout.field);
	test_frame();
	test_check(test_view != NULL && test_view->layout.key_count == 0U, "12: a mouse on the field asks for none");
	test_server.pointer_unmoved = 1U;
	if (test_view != NULL)
		test_press(test_view->layout.field);
	test_frame();
	test_check(test_pad(KWL_KEYPAD_CHARACTER, 'q') != NULL, "12: a finger on the field asks for the letters");
}

/* 13: what a press does on each place. */
static void
test_presses(void)
{
	int32_t outside[4];
	int32_t password[4];

	/* The arrow. */
	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	if (test_view != NULL)
		test_press(test_view->layout.enter);
	test_check(test_confirms == 1U && test_confirm_style == KL_BACKEND_STYLE_PIN, "13: the arrow enters");

	/* The keypad's digits, its Backspace and its OK. */
	test_ready(1280, 800);
	test_open_ask();
	(void)test_tap_pad(KWL_KEYPAD_CHARACTER, '1');
	(void)test_tap_pad(KWL_KEYPAD_CHARACTER, '2');
	(void)test_tap_pad(KWL_KEYPAD_CHARACTER, '9');
	(void)test_tap_pad(KWL_KEYPAD_BACKSPACE, '\0');
	(void)test_tap_pad(KWL_KEYPAD_CHARACTER, '3');
	(void)test_tap_pad(KWL_KEYPAD_CHARACTER, '4');
	(void)test_tap_pad(KWL_KEYPAD_ENTER, '\0');
	test_check(test_confirms == 1U && strcmp(test_confirm_secret, "1234") == 0, "13: the keypad types and its OK sends");

	/* A way: the password is chosen, and typed by the keys. */
	test_ready(1280, 800);
	test_open_ask();
	memset(password, 0, sizeof(password));
	if (test_view != NULL && test_view->layout.way_count == 2U) {
		test_check(test_view->layout.way_bits[0] == KWL_CONFIRM_WAY_PASSWORD && test_view->layout.way_bits[1] == KWL_CONFIRM_WAY_PIN,
		    "13: the password then the PIN");
		memcpy(password, test_view->layout.ways[0], sizeof(password));
	}
	test_press(password);
	test_check(test_form()->way == KWL_CONFIRM_WAY_PASSWORD, "13: a way is chosen");
	(void)test_key(TEST_KEY_A);
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirms == 1U && test_confirm_style == KL_BACKEND_STYLE_PASSWORD && strcmp(test_confirm_secret, "a") == 0,
	    "13: the password is sent as one");

	/* The recovery code goes as one. */
	test_ready(1280, 800);
	(void)test_begin();
	test_word(KL_BACKEND_CHANGE_ASK, 7U, KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_KEY,
	    KL_BACKEND_STYLE_RECOVERY, 0U);
	test_frame();
	test_advance(500U);
	(void)test_key(TEST_KEY_A);
	(void)test_key(TEST_KEY_ENTER);
	test_check(test_confirm_style == KL_BACKEND_STYLE_RECOVERY, "13: the recovery code is sent as one");

	/* Tab to Cancel and Enter gives it up. */
	test_ready(1280, 800);
	test_open_ask();
	(void)test_key(TEST_KEY_TAB);
	(void)test_key(TEST_KEY_TAB);
	(void)test_key(TEST_KEY_TAB);
	(void)test_key(TEST_KEY_ENTER);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U && test_confirms == 0U, "13: Enter on Cancel cancels");

	/* Cancel: a release elsewhere does nothing, on it gives up. */
	test_ready(1280, 800);
	test_open_ask();
	memset(outside, 0, sizeof(outside));
	outside[2] = 2;
	outside[3] = 2;
	if (test_view != NULL)
		test_point(test_view->layout.cancel);
	(void)kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 1U);
	test_point(outside);
	(void)kwl_confirm_ask_button(&test_server, KWL_BUTTON_LEFT, 0U);
	test_check(kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "13: a release elsewhere does nothing");
	test_press(outside);
	test_check(kwl_confirm_ask_showing() == 1, "13: a press outside the card does nothing");
	if (test_view != NULL)
		test_press(test_view->layout.cancel);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "13: Cancel gives it up");
}

/*
 * 14: an answer the manager does not take leaves the dialog waiting; Cancel
 * ends a check, and the manager's end of the change ends any wait.
 */
static void
test_unanswered(void)
{
	const struct kwl_confirm_form *form;

	test_ready(1280, 800);
	test_open_ask();
	test_type("1234");
	(void)test_key(TEST_KEY_ENTER);
	test_frame();
	test_check(test_form()->step == KWL_CONFIRM_CHECKING, "14: the dialog waits");
	test_advance(1000U);
	test_server.dirty = 0;
	test_advance(16U);
	test_check(test_server.dirty != 0, "14: a waiting step is drawn anew, so its mark turns");
	test_advance(3600000U);
	test_frame();
	if (test_view != NULL)
		test_press(test_view->layout.cancel);
	test_check(kwl_confirm_ask_showing() == 0 && test_cancels == 1U, "14: Cancel ends a check that is not answered");

	test_ready(1280, 800);
	test_open_ask();
	test_word(KL_BACKEND_CHANGE_NEED, 8U, 0U, 0U, 0U);
	test_frame();
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_type("5678");
	(void)test_key(TEST_KEY_ENTER);
	test_frame();
	form = test_form();
	test_check(form->step == KWL_CONFIRM_WORKING, "14: the dialog works");
	(void)test_key(TEST_KEY_ESC);
	if (test_view != NULL)
		test_press(test_view->layout.cancel);
	test_check(kwl_confirm_ask_showing() == 1 && test_cancels == 0U, "14: the change being made is not cancelled");
	test_advance(400000U);
	test_word(KL_BACKEND_CHANGE_FAILED, 0U, 0U, 0U, 0U);
	test_check(kwl_confirm_ask_showing() == 0 && test_wiped(form), "14: the manager's end closes it");
}

int
main(
	void)
{
	test_proof();
	test_new_pin();
	test_again();
	test_arming();
	test_lent();
	test_idle();
	test_given_up();
	test_drained();
	test_ended();
	test_before_word();
	test_held();
	test_places();
	test_presses();
	test_unanswered();

	/* The count, and failure when a check failed. */
	printf("wayland-confirm-ask-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
