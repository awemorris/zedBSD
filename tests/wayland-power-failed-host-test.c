/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a Power Off or Restart that does not happen: the real
 * greeter.c, handoff.c and power-dialog.c, with a session manager faked at
 * the backend's calls (it refuses a request, is busy, or answers with a
 * failure) and the rest of the compositor faked.  The login screen must
 * come back and take input, saying what happened; a locked session must
 * not say the login failed; and a session must be told by a notification.
 * A request held back while another is answered is asked again, for a
 * while; nothing typed and no held secret is left behind; a security key's
 * attempt is stopped; a login granted meanwhile drops the request; the
 * message is laid out on its lines; and the PIN's keypad stays where it is
 * while a PIN is typed, sent and refused under it.  A refusal of the PIN
 * that is not the person's mistake (the security chip of a Secure PIN) is
 * worded by what is left, and takes the PIN away when it cannot be used.
 *
 * Built and run by wayland-power-failed-host-test.sh.
 */

#include GREETER_SOURCE

#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The server under test. */
static struct kwl_server test_server;

/* The clock the compositor reads. */
static uint64_t test_now = 100000U;

/* What the faked session manager's send gives, the requests it was given, and the last one. */
static int test_send_error;
static unsigned test_sends;
static unsigned test_last_action;

/* The secrets sent to the manager, the cancels, and the word of its last answer. */
static unsigned test_auths;
static unsigned test_cancels;
static const char *test_reason = "";

/* The styles the manager says the user has. */
static unsigned test_styles;

/* The notifications posted, and the last one's words. */
static unsigned test_notices;
static char test_notice_title[128];
static char test_notice_body[256];

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The parts of the backend the screens reach. */
int
kl_backend_power_action(struct kl_backend *backend, unsigned action)
{
	(void)backend;
	test_sends++;
	test_last_action = action;
	return test_send_error;
}

const char *kl_backend_session_reason(const struct kl_backend *backend) { (void)backend; return test_reason; }
int kl_backend_session_key_owner(struct kl_backend *backend) { (void)backend; return 0; }
int kl_backend_session_styles(struct kl_backend *backend, const char *user) { (void)backend; (void)user; return 0; }
unsigned kl_backend_session_styles_get(const struct kl_backend *backend) { (void)backend; return test_styles; }
int kl_backend_session_cancel(struct kl_backend *backend) { (void)backend; test_cancels++; return 0; }

int
kl_backend_session_authenticate(struct kl_backend *backend, const char *user, unsigned style, const char *secret)
{
	(void)backend;
	(void)user;
	(void)style;
	(void)secret;
	test_auths++;
	return 0;
}

/* The words' widths: 7 pixels a byte, so that the wrapping is the real one. */
int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; return (int32_t)strlen(text) * 7; }

/* The parts of the compositor the screens reach. */
const char *kl_tr(const char *text) { return text; }
uint64_t kwl_milliseconds(void) { return test_now; }
void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms) { (void)server; (void)timer; (void)name; (void)at_ms; }
int kwl_clock_shown(const struct kwl_server *server) { (void)server; return 0; }
void kwl_clock_follow(struct kwl_server *server, int shown) { (void)server; (void)shown; }
int kwl_sleep_keys_held_now(struct kwl_server *server) { (void)server; return 0; }
int kwl_sleep_waiting(struct kwl_server *server) { (void)server; return 0; }
void kwl_system_session_free(struct kwl_server *server) { (void)server; }
void kwl_lid_screen_restore(struct kwl_server *server) { (void)server; }
void kwl_timer_init(struct kwl_timer *timer, const char *name, kwl_timer_fire_fn *fire) { (void)name; timer->fire = fire; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t at_ms) { (void)server; (void)timer; (void)at_ms; }

uint32_t
kwl_notify_post_system(struct kwl_server *server, const char *title, const char *body, unsigned flags)
{
	(void)server;
	(void)flags;
	test_notices++;
	snprintf(test_notice_title, sizeof(test_notice_title), "%s", title);
	snprintf(test_notice_body, sizeof(test_notice_body), "%s", body);
	return test_notices;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s\n", what);
}

/* Puts the screens back to a fresh login screen (greeter 1) or a session (0), locked or not. */
static void
test_reset(
	int greeter,
	unsigned locked)
{
	memset(&test_server, 0, sizeof(test_server));
	test_server.greeter = greeter;
	test_server.locked = locked;
	test_server.width = 1280U;
	test_server.height = 800U;
	test_server.auth_fd = -1;
	greeter_user_count = 1U;
	snprintf(greeter_users[0].name, sizeof(greeter_users[0].name), "%s", "user");
	snprintf(greeter_users[0].shown, sizeof(greeter_users[0].shown), "%s", "User");
	greeter_selected = 0U;
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_waiting = 0U;
	greeter_starting = 0U;
	greeter_powering[0] = '\0';
	greeter_power_sent = 0U;
	greeter_lock_card = locked;
	greeter_style = KL_BACKEND_STYLE_PASSWORD;
	greeter_styles = KL_BACKEND_STYLE_PASSWORD;
	greeter_styles_wanted = 0U;
	greeter_styles_asked = 0U;
	kwl_key_reset(&greeter_key, locked);
	test_auths = 0U;
	test_cancels = 0U;
	test_reason = "";
	test_send_error = 0;
	test_sends = 0U;
	test_notices = 0U;
	test_notice_title[0] = '\0';
	test_notice_body[0] = '\0';
}

/* Presses the login screen's Shut Down (poweroff 1) or Restart button. */
static void
test_press(
	int poweroff)
{
	struct greeter_layout layout;
	const int32_t *rect;

	greeter_layout(&test_server, &layout);
	rect = layout.restart;
	if (poweroff)
		rect = layout.poweroff;
	test_server.pointer_x = rect[0] + rect[2] / 2;
	test_server.pointer_y = rect[1] + rect[3] / 2;
	(void)kwl_greeter_button(&test_server, BTN_LEFT, 1U);
}

/* Lets the "Shutting down..." picture be shown, and runs a pass. */
static void
test_pass(
	void)
{
	test_server.frame += 2U;
	kwl_greeter_tick(&test_server);
}

/* Whether the login screen takes input again: a key types into the field, and no power request waits. */
static int
test_takes_input(
	void)
{
	unsigned before;

	if (greeter_powering[0] != '\0')
		return 0;
	before = greeter_password_length;
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	return greeter_password_length == before + 1U;
}

/* The words a failure is said with: on the login screen, in a notification, and while another request holds it off. */
static const char test_off[] = "The computer could not be turned off.\n"
    "To turn it off, press and hold the power button. Recent changes may be lost.";
static const char test_restart[] = "The computer could not be restarted.\n"
    "To turn it off, press and hold the power button. Recent changes may be lost.";
static const char test_note[] = "Hold the power button to turn off. Recent changes may be lost.";
static const char test_busy_words[] = "Busy. Try again.";

/* Whether the last notification had these words. */
static int
test_noticed(
	const char *title,
	const char *body)
{
	return strcmp(test_notice_title, title) == 0 && strcmp(test_notice_body, body) == 0;
}

/* The login screen: a request refused or failed by the manager, or not sent. */
static void
test_login(
	void)
{
	/* The manager could not carry it out: the screen comes back and says so. */
	test_reset(1, 0U);
	test_press(1);
	test_check(strcmp(greeter_powering, "poweroff") == 0, "login: Shut Down starts the power state");
	test_pass();
	test_check(test_sends == 1U && test_last_action == KL_BACKEND_POWER_POWEROFF, "login: the request goes once");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(greeter_powering[0] == '\0', "login: an ERROR ends the power state");
	test_check(strcmp(greeter_message, test_off) == 0, "login: an ERROR is said under the field");
	test_check(test_notices == 0U, "login: no notification on the login screen");
	test_press(1);
	test_check(strcmp(greeter_powering, "poweroff") == 0, "login: Shut Down takes a press again");
	test_pass();
	test_check(test_sends == 2U, "login: the second request goes");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(test_takes_input(), "login: keys type again after an ERROR");

	/* Refused (FAIL): the same. */
	test_reset(1, 0U);
	test_press(0);
	test_pass();
	test_check(test_last_action == KL_BACKEND_POWER_REBOOT, "login: Restart asks a reboot");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EACCES);
	test_check(strcmp(greeter_message, test_restart) == 0, "login: a refused restart is said as a restart's");
	test_check(test_takes_input(), "login: keys type again after a refusal");

	/* Granted: the machine is ending, and the screen stays. */
	test_reset(1, 0U);
	test_press(1);
	test_pass();
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, 0);
	test_check(strcmp(greeter_powering, "poweroff") == 0 && greeter_message[0] == '\0', "login: an OK leaves the screen ending");

	/* It cannot be sent. */
	test_reset(1, 0U);
	test_send_error = ENOTSUP;
	test_press(1);
	test_pass();
	test_check(strcmp(greeter_message, test_off) == 0, "login: a send's failure is said");
	test_check(test_takes_input(), "login: keys type again after a send's failure");
}

/* The login screen while the backend awaits another answer (a password's check). */
static void
test_busy(
	void)
{
	/* Held back, then asked again and taken. */
	test_reset(1, 0U);
	test_send_error = EBUSY;
	test_press(1);
	test_pass();
	test_check(test_sends == 1U && greeter_powering[0] != '\0', "busy: the request waits");
	test_now += 2000U;
	test_pass();
	test_check(test_sends == 2U && greeter_powering[0] != '\0', "busy: it is asked again");
	test_send_error = 0;
	test_pass();
	test_check(test_sends == 3U, "busy: it goes once the other answer came");
	test_pass();
	test_check(test_sends == 3U, "busy: it goes only once");
	test_check(greeter_message[0] == '\0', "busy: nothing is said");

	/* Held back for twenty seconds from the press: given up, and said to be tried again. */
	test_reset(1, 0U);
	test_send_error = EBUSY;
	test_press(1);
	test_pass();
	test_now += 19999U;
	test_pass();
	test_check(greeter_powering[0] != '\0', "busy: still waiting before twenty seconds");
	test_now += 1U;
	test_pass();
	test_check(greeter_powering[0] == '\0', "busy: given up at twenty seconds");
	test_check(strcmp(greeter_message, test_busy_words) == 0, "busy: the giving up says to try again");
	test_check(test_takes_input(), "busy: keys type again after giving up");

	/* A manager that answers it is busy: the same words. */
	test_reset(1, 0U);
	test_press(1);
	test_pass();
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EBUSY);
	test_check(strcmp(greeter_message, test_busy_words) == 0, "busy: a busy answer says to try again");
}

/* A locked session, and a session: a failure is a notification, never a failed login. */
static void
test_session(
	void)
{
	/* The lock screen. */
	test_reset(0, 1U);
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(greeter_message[0] == '\0', "lock: a power failure is not said as a login's");
	test_check(test_notices == 1U && test_noticed("Could not turn off", test_note), "lock: a power failure is a notification");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, 0);
	test_check(test_notices == 1U && greeter_message[0] == '\0', "lock: an OK says nothing");

	/* The desktop. */
	test_reset(0, 0U);
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EACCES);
	test_check(test_notices == 1U && test_noticed("Could not turn off", test_note), "desktop: a refusal is a notification");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, 0);
	test_check(test_notices == 1U, "desktop: an OK says nothing");

	/* A restart's failure, and a busy manager's answer. */
	test_reset(0, 0U);
	test_server.power_restart = 1U;
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(test_noticed("Could not restart", test_note), "desktop: a restart's failure says so");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EBUSY);
	test_check(test_noticed("Could not restart", test_busy_words), "desktop: a busy answer says to try again");
}

/* The desktop's Power Off dialog: a request that cannot be sent is said at once. */
static void
test_dialog(
	void)
{
	struct kwl_power_dialog *dialog;

	/* The dialog open on Power Off, taken with Enter. */
	test_reset(0, 0U);
	dialog = &test_server.power_dialog;
	dialog->open = 1U;
	dialog->enabled = KWL_POWER_BIT(KWL_POWER_POWEROFF) | KWL_POWER_BIT(KWL_POWER_CANCEL);
	dialog->focus = KWL_POWER_POWEROFF;
	test_send_error = EBUSY;
	(void)kwl_power_dialog_key(&test_server, KEY_ENTER, 1U);
	test_check(dialog->closing != 0U, "dialog: it closes");
	test_check(test_notices == 1U && test_noticed("Could not turn off", test_busy_words), "dialog: a busy send says to try again");

	/* Sent: nothing to say until the answer. */
	test_reset(0, 0U);
	dialog->open = 1U;
	dialog->enabled = KWL_POWER_BIT(KWL_POWER_POWEROFF) | KWL_POWER_BIT(KWL_POWER_CANCEL);
	dialog->focus = KWL_POWER_POWEROFF;
	(void)kwl_power_dialog_key(&test_server, KEY_ENTER, 1U);
	test_check(test_sends == 1U && test_notices == 0U, "dialog: a sent request says nothing");

	/* A Restart sent, whose failure comes later. */
	test_reset(0, 0U);
	dialog->open = 1U;
	dialog->enabled = KWL_POWER_BIT(KWL_POWER_RESTART) | KWL_POWER_BIT(KWL_POWER_CANCEL);
	dialog->focus = KWL_POWER_RESTART;
	(void)kwl_power_dialog_key(&test_server, KEY_ENTER, 1U);
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(test_noticed("Could not restart", test_note), "dialog: a restart's later failure says restart");
}

/* What was typed, a password's check and a security key's attempt under a Shut Down. */
static void
test_under_way(
	void)
{
	/* A login granted while the request is held back: the session starts, and nothing is sent. */
	test_reset(1, 0U);
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	(void)kwl_greeter_key(&test_server, KEY_ENTER, 1U);
	test_check(greeter_waiting && test_auths == 1U, "login under way: the password is checked");
	test_send_error = EBUSY;
	test_press(1);
	test_pass();
	test_check(test_cancels == 0U, "login under way: a password's check is not cancelled");
	test_send_error = 0;
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, 0);
	test_sends = 0U;
	test_pass();
	test_pass();
	test_check(greeter_starting && greeter_powering[0] == '\0', "login under way: a login drops the held power request");
	test_check(test_sends == 0U, "login under way: nothing is sent after the login");

	/* A refused password's answer comes late (its delay): the request still goes. */
	test_reset(1, 0U);
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	(void)kwl_greeter_key(&test_server, KEY_ENTER, 1U);
	test_send_error = EBUSY;
	test_press(1);
	test_pass();
	test_now += 16000U;
	test_pass();
	test_check(greeter_powering[0] != '\0', "late answer: the request is still held after the longest delay");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, EACCES);
	test_send_error = 0;
	test_sends = 0U;
	test_pass();
	test_check(test_sends == 1U, "late answer: it goes after the refusal");

	/* A password typed and not sent does not stay after a failure. */
	test_reset(1, 0U);
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	test_press(1);
	test_pass();
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(greeter_password_length == 0U, "typed: nothing typed is left after a failure");

	/* Enter held back for the styles, then Shut Down: the secret must not go. */
	test_reset(1, 0U);
	greeter_styles_asked = 1U;
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	(void)kwl_greeter_key(&test_server, KEY_ENTER, 1U);
	test_press(1);
	greeter_styles_asked = 0U;
	test_pass();
	test_check(test_auths == 0U, "typed: a held secret is not sent after Shut Down");

	/* A security key's attempt under way is cancelled, and its answer does not stand in the failure's way. */
	test_reset(1, 0U);
	greeter_waiting = 1U;
	greeter_style = KL_BACKEND_STYLE_KEY;
	greeter_key.step = KWL_KEY_TOUCH;
	test_press(1);
	test_check(test_cancels == 1U, "key: the attempt under way is cancelled");
	test_reason = "timeout";
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, EACCES);
	test_reason = "";
	test_pass();
	test_check(test_sends == 1U, "key: the power request goes after the cancel");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
	test_check(strcmp(greeter_message, test_off) == 0 && greeter_key.step == KWL_KEY_AGAIN, "key: the failure is said, with Try again");

	/* One not sent yet is given up. */
	test_reset(1, 0U);
	greeter_styles_asked = 1U;
	greeter_style = KL_BACKEND_STYLE_KEY;
	greeter_key.step = KWL_KEY_TOUCH;
	greeter_submit_pending = 1U;
	test_press(1);
	greeter_styles_asked = 0U;
	test_pass();
	test_check(test_auths == 0U && test_cancels == 0U && greeter_key.step == KWL_KEY_AGAIN, "key: an attempt not sent is given up");
}

/* The message's lines and the card's room for them. */
static void
test_lines(
	void)
{
	struct greeter_layout plain;
	struct greeter_layout failed;
	struct greeter_lines lines;
	unsigned index;
	int fits;

	/* One line: as before. */
	test_reset(1, 0U);
	snprintf(greeter_message, sizeof(greeter_message), "%s", "Wrong password. Try again.");
	greeter_message_break(&test_server, &lines, greeter_card_width(&test_server) - 32, GREETER_MESSAGE_LINES);
	test_check(lines.count == 1U && lines.length[0] == strlen(greeter_message), "lines: one text is one line");
	greeter_layout(&test_server, &plain);

	/* A failure: what happened, then what to do, wrapped to the card (two more lines at 7 pixels a byte). */
	snprintf(greeter_message, sizeof(greeter_message), "%s", test_off);
	greeter_message_break(&test_server, &lines, greeter_card_width(&test_server) - 32, GREETER_MESSAGE_LINES);
	test_check(lines.count == 3U, "lines: the failure takes three lines");
	test_check(lines.start[0] == 0U && lines.length[0] == strlen("The computer could not be turned off."), "lines: the first line is what happened");
	fits = 1;
	for (index = 1U; index < lines.count; index++) {
		if (lines.length[index] * 7U > 348U || greeter_message[lines.start[index]] == ' ' || greeter_message[lines.start[index]] == '\n')
			fits = 0;
	}
	test_check(fits, "lines: the further lines fit the card and begin with a word");
	greeter_layout(&test_server, &failed);
	test_check(failed.card[3] == plain.card[3] + 40 && failed.link[1] == plain.link[1] + 40, "lines: the card and the link make room");
	test_check(failed.card[1] == plain.card[1] && failed.message == plain.message, "lines: the card's top and the message stay");

	/* A first text too long for one line is wrapped too, and the second starts after it. */
	snprintf(greeter_message, sizeof(greeter_message), "%s\n%s", "The computer could not be turned off and it is still running.", "Short.");
	greeter_message_break(&test_server, &lines, greeter_card_width(&test_server) - 32, GREETER_MESSAGE_LINES);
	test_check(lines.count == 3U && lines.length[0] * 7U <= 348U, "lines: a long first text takes two lines");
	test_check(lines.length[2] == strlen("Short.") && strncmp(greeter_message + lines.start[2], "Short.", 6U) == 0, "lines: the second text follows them");

	/* Nothing is shown while an answer is awaited. */
	greeter_waiting = 1U;
	greeter_message_break(&test_server, &lines, greeter_card_width(&test_server) - 32, GREETER_MESSAGE_LINES);
	test_check(lines.count == 0U, "lines: none while an answer is awaited");
}

/*
 * A failure's message on small screens with two users and a PIN: it is drawn
 * on two lines, and the card with the link under the keypad stays above the
 * power buttons; with room, on all its lines.
 */
static void
test_covered(
	void)
{
	static const int32_t sizes[][2] = { { 512, 300 }, { 300, 512 }, { 1280, 800 } };
	struct greeter_layout layout;
	struct greeter_lines lines;
	unsigned index;

	/* Each size. */
	for (index = 0U; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		/* The failed login screen of two users whose field takes a PIN. */
		test_reset(1, 0U);
		test_server.width = (uint32_t)sizes[index][0];
		test_server.height = (uint32_t)sizes[index][1];
		greeter_user_count = 2U;
		snprintf(greeter_users[1].name, sizeof(greeter_users[1].name), "%s", "other");
		snprintf(greeter_users[1].shown, sizeof(greeter_users[1].shown), "%s", "Other");
		greeter_styles = KL_BACKEND_STYLE_PIN;
		greeter_style = KL_BACKEND_STYLE_PIN;
		snprintf(greeter_message, sizeof(greeter_message), "%s", test_off);
		greeter_layout(&test_server, &layout);
		greeter_message_break(&test_server, &lines, layout.column[1] + 16, layout.message_most);

		/* A large screen has room for all the lines. */
		if (sizes[index][0] == 1280) {
			test_check(layout.message_most == GREETER_MESSAGE_LINES && lines.count > GREETER_MESSAGE_COVERED, "covered: a large screen keeps all the lines");
			continue;
		}

		/* A small one has fewer lines and the link clear of the buttons. */
		test_check(layout.message_most == GREETER_MESSAGE_COVERED && lines.count == GREETER_MESSAGE_COVERED, "covered: a small screen has two lines");
		test_check(layout.link[1] + layout.link[3] <= layout.restart[1], "covered: the link is above the power buttons");
		test_check(layout.card[1] >= 0 && layout.card[1] + layout.card[3] <= sizes[index][1], "covered: the card is inside the output");
	}

	/* As the other cases found it. */
	greeter_styles = 0U;
	greeter_style = 0U;
}

/* Lays the screen out so that two layouts can be compared whole: every byte set, and without the most lines, which move nothing. */
static void
test_layout(
	struct greeter_layout *layout)
{
	memset(layout, 0, sizeof(*layout));
	greeter_layout(&test_server, layout);
	layout->message_most = 0U;
}

/* Whether everything the screen draws and hits is where the layout has it. */
static int
test_unmoved(
	const struct greeter_layout *before)
{
	struct greeter_layout now;

	test_layout(&now);
	return memcmp(before, &now, sizeof(now)) == 0;
}

/* Presses the middle of a rectangle of the screen. */
static void
test_tap(
	const int32_t *rect)
{
	test_server.pointer_x = rect[0] + rect[2] / 2;
	test_server.pointer_y = rect[1] + rect[3] / 2;
	(void)kwl_greeter_button(&test_server, BTN_LEFT, 1U);
}

/* Readies the login screen, or the lock screen's card, of an output's size and a number of users whose field takes style. */
static void
test_face(
	const int32_t *size,
	unsigned users,
	unsigned locked,
	unsigned style)
{
	struct greeter_layout layout;

	test_reset(!locked, locked);
	test_server.width = (uint32_t)size[0];
	test_server.height = (uint32_t)size[1];
	greeter_user_count = users;
	snprintf(greeter_users[1].name, sizeof(greeter_users[1].name), "%s", "other");
	snprintf(greeter_users[1].shown, sizeof(greeter_users[1].shown), "%s", "Other");
	test_styles = KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY;
	greeter_styles = test_styles;
	greeter_style = style;
	kwl_keypad_reset(&greeter_keypad, 0U);

	/* The room a message of the case before left goes with a login. */
	greeter_starting = 1U;
	greeter_layout(&test_server, &layout);
	greeter_starting = 0U;
}

/* Lets a Shut Down fail, which leaves its message of more than one line. */
static void
test_fail_power(
	void)
{
	test_press(1);
	test_pass();
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
}

/*
 * The PIN's keypad under a power failure's message: nothing moves while a
 * PIN is typed, sent, refused and typed again.  The room the message had
 * goes with the face it was shown on.
 */
static void
test_still(
	void)
{
	static const int32_t sizes[][2] = {
		{ 800, 480 }, { 720, 480 }, { 640, 480 }, { 853, 480 }, { 480, 480 }, { 640, 360 }, { 640, 400 }, { 1024, 600 },
		{ 800, 600 }, { 1280, 800 }, { 1366, 768 }, { 1280, 720 }, { 412, 853 }, { 512, 300 }, { 300, 512 }, { 1920, 1080 }
	};
	static const int32_t wide[2] = { 1280, 800 };
	struct greeter_layout before;
	struct greeter_layout fresh;
	char what[96];
	unsigned index;
	unsigned users;
	unsigned tap;
	unsigned typed;
	int same;

	/* Each size, with one user and with two. */
	for (index = 0U; index < 2U * sizeof(sizes) / sizeof(sizes[0]); index++) {
		users = index % 2U + 1U;
		test_face(sizes[index / 2U], users, 0U, KL_BACKEND_STYLE_PIN);
		test_layout(&fresh);
		test_fail_power();
		test_layout(&before);

		/* The first digit takes the message away, and nothing moves. */
		test_tap(before.keys[4].rect);
		same = test_unmoved(&before);
		snprintf(what, sizeof(what), "still: %dx%d, %u users: the first digit moves nothing", (int)test_server.width, (int)test_server.height, users);
		test_check(greeter_message[0] == '\0' && greeter_password_length == 1U && same, what);

		/* Three more at the same place are the same key; Enter sends them, and the wait, the refusal and the styles move nothing. */
		for (tap = 0U; tap < 3U; tap++)
			test_tap(before.keys[4].rect);
		typed = greeter_password_length;
		same = memcmp(greeter_password, "5555", 4U) == 0;
		(void)kwl_greeter_key(&test_server, KEY_ENTER, 1U);
		same = same && greeter_waiting && test_unmoved(&before);
		kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, EACCES);
		same = same && strcmp(greeter_message, "Wrong PIN. Try again.") == 0 && test_unmoved(&before);
		test_server.handed_over = 1U;
		test_pass();
		kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_STYLES, 0);
		same = same && test_unmoved(&before);
		snprintf(what, sizeof(what), "still: %dx%d, %u users: a refused PIN moves nothing", (int)test_server.width, (int)test_server.height, users);
		test_check(typed == 4U && same, what);

		/* The next PIN's first digit takes that message away, and a line said meanwhile comes: nothing moves. */
		test_tap(before.keys[4].rect);
		same = test_unmoved(&before);
		kwl_greeter_say(&test_server, "Sleep was cancelled: Wi-Fi was busy.");
		same = same && test_unmoved(&before);
		snprintf(what, sizeof(what), "still: %dx%d, %u users: the next PIN moves nothing", (int)test_server.width, (int)test_server.height, users);
		test_check(same, what);

		/* The password's face and back: the PIN's is as it was before the failure. */
		(void)greeter_style_choose(&test_server, KL_BACKEND_STYLE_PASSWORD);
		test_layout(&before);
		(void)greeter_style_choose(&test_server, KL_BACKEND_STYLE_PIN);
		snprintf(what, sizeof(what), "still: %dx%d, %u users: another face takes the room back", (int)test_server.width, (int)test_server.height, users);
		test_check(test_unmoved(&fresh), what);
	}

	/* Another user's face, a login and the next power request take the room back too. */
	test_face(wide, 2U, 0U, KL_BACKEND_STYLE_PIN);
	test_fail_power();
	test_layout(&before);
	test_tap(before.keys[4].rect);
	greeter_select(&test_server, 1U);
	test_layout(&before);
	test_face(wide, 2U, 0U, KL_BACKEND_STYLE_PASSWORD);
	greeter_styles = KL_BACKEND_STYLE_PASSWORD;
	greeter_selected = 1U;
	test_layout(&fresh);
	test_check(before.card[3] == fresh.card[3], "still: another user takes the room back");

	/* A login. */
	test_face(wide, 1U, 0U, KL_BACKEND_STYLE_PIN);
	greeter_starting = 1U;
	test_layout(&fresh);
	greeter_starting = 0U;
	test_fail_power();
	test_layout(&before);
	for (tap = 0U; tap < 4U; tap++)
		test_tap(before.keys[4].rect);
	(void)kwl_greeter_key(&test_server, KEY_ENTER, 1U);
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, 0);
	test_check(greeter_starting && test_unmoved(&fresh), "still: a login takes the room back");

	/* A power request that ends in a message of one line. */
	test_face(wide, 1U, 0U, KL_BACKEND_STYLE_PIN);
	test_layout(&fresh);
	test_fail_power();
	test_layout(&before);
	test_tap(before.keys[4].rect);
	test_press(1);
	test_layout(&before);
	test_pass();
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EBUSY);
	test_check(test_unmoved(&fresh), "still: the next power request takes the room back");

	/* A security key's PIN, whose keypad has the letters too. */
	test_face(sizes[0], 1U, 0U, KL_BACKEND_STYLE_KEY);
	test_fail_power();
	test_layout(&before);
	test_tap(before.keys[4].rect);
	test_check(greeter_password_length == 1U && test_unmoved(&before), "still: a security key's PIN moves nothing");

	/* Another size of the output takes the room back. */
	test_server.width = 1280U;
	test_server.height = 800U;
	test_layout(&before);
	test_face(wide, 1U, 0U, KL_BACKEND_STYLE_KEY);
	test_check(test_unmoved(&before), "still: another size takes the room back");

	/* The lock screen has messages of one line alone: a line, a digit, the wait and a refusal move nothing. */
	for (index = 0U; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		test_face(sizes[index], 1U, 1U, KL_BACKEND_STYLE_PIN);
		test_layout(&before);
		kwl_greeter_say(&test_server, "Sleep was cancelled: a network change is waiting to be confirmed.");
		same = test_unmoved(&before);
		test_tap(before.keys[4].rect);
		same = same && greeter_message[0] == '\0' && greeter_password_length == 1U && test_unmoved(&before);
		kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EIO);
		same = same && test_unmoved(&before);
		snprintf(what, sizeof(what), "still: %dx%d: the lock screen's keypad stays", (int)test_server.width, (int)test_server.height);
		test_check(same, what);
	}

	/* As the other cases found it. */
	greeter_styles = 0U;
	greeter_style = 0U;
}

/* Whether a part of the login screen is inside the output and clear of Restart and Shut Down. */
static int
test_clear(
	const struct greeter_layout *layout,
	const int32_t *rect)
{
	/* A part that does not show. */
	if (rect[2] == 0)
		return 1;

	/* Inside the output. */
	if (rect[0] < 0 || rect[1] < 0)
		return 0;
	if (rect[0] + rect[2] > (int32_t)test_server.width || rect[1] + rect[3] > (int32_t)test_server.height)
		return 0;

	/* Above the buttons, or at the left of them. */
	if (rect[1] + rect[3] > layout->restart[1] && rect[0] + rect[2] > layout->restart[0])
		return 0;
	return 1;
}

/* Whether all the parts of the login screen's card that take a press are clear (test_clear). */
static int
test_card_clear(
	const struct greeter_layout *layout)
{
	unsigned index;
	int clear;

	/* The field, Log In and the link's line. */
	clear = test_clear(layout, layout->field) && test_clear(layout, layout->login) && test_clear(layout, layout->link);

	/* The rows, the styles and the keys. */
	for (index = 0U; index < layout->row_count; index++)
		clear = clear && test_clear(layout, layout->rows[index]);
	for (index = 0U; index < layout->style_count; index++)
		clear = clear && test_clear(layout, layout->styles[index]);
	for (index = 0U; index < layout->key_count; index++)
		clear = clear && test_clear(layout, layout->keys[index].rect);
	return clear;
}

/* Presses the row after the selected user's (step 1) or before it (-1); nothing where there is none. */
static void
test_next_row(
	int step)
{
	struct greeter_layout layout;
	unsigned index;
	int next;

	/* The selected user's row, and the one next to it. */
	greeter_layout(&test_server, &layout);
	for (index = 0U; index < layout.row_count; index++) {
		if (layout.row_users[index] == greeter_selected)
			break;
	}
	next = (int)index + step;
	if (next < 0 || next >= (int)layout.row_count)
		return;
	test_tap(layout.rows[next]);
}

/*
 * Three to eight users on small screens: what takes a press is inside the
 * output and clear of the power buttons, the selected user has a row, and
 * presses on the rows reach every user; with room, every user has a row.
 */
static void
test_rows(
	void)
{
	static const int32_t sizes[][2] = {
		{ 512, 300 }, { 640, 360 }, { 640, 400 }, { 800, 480 }, { 853, 480 }, { 853, 533 }, { 960, 540 }, { 960, 600 },
		{ 1024, 600 }, { 1097, 617 }, { 300, 512 }, { 400, 640 }, { 412, 853 }, { 1280, 720 }, { 1280, 800 }, { 1920, 1080 }
	};
	static const unsigned styles[] = { KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PIN };
	struct greeter_layout layout;
	char what[96];
	unsigned index;
	unsigned style;
	unsigned users;
	unsigned user;
	unsigned seen;
	int clear;
	int shown;

	/* Each size, with the password typed on a keyboard and with the PIN's keypad. */
	for (index = 0U; index < 2U * sizeof(sizes) / sizeof(sizes[0]); index++) {
		style = styles[index % 2U];
		for (users = 3U; users <= GREETER_USERS; users++) {
			test_face(sizes[index / 2U], users, 0U, style);
			test_server.capabilities = GREETER_SEAT_KEYBOARD;
			for (user = 0U; user < users; user++) {
				snprintf(greeter_users[user].name, sizeof(greeter_users[user].name), "user%u", user);
				snprintf(greeter_users[user].shown, sizeof(greeter_users[user].shown), "User %u", user);
			}

			/* Each user selected: everything is clear, and one of the rows is the user's. */
			clear = 1;
			shown = 1;
			for (greeter_selected = 0U; greeter_selected < users; greeter_selected++) {
				greeter_layout(&test_server, &layout);
				clear = clear && test_card_clear(&layout) && layout.row_count >= 2U;
				seen = 0U;
				for (user = 0U; user < layout.row_count; user++) {
					if (layout.row_users[user] == greeter_selected)
						seen++;
				}
				shown = shown && seen == 1U;
			}
			snprintf(what, sizeof(what), "rows: %dx%d, %u users, style %u: clear of the edges and the buttons", (int)test_server.width, (int)test_server.height, users, style);
			test_check(clear, what);
			snprintf(what, sizeof(what), "rows: %dx%d, %u users, style %u: the selected user has one row", (int)test_server.width, (int)test_server.height, users, style);
			test_check(shown, what);

			/* A large screen has every user's row, in order. */
			if (sizes[index / 2U][1] >= 720 && sizes[index / 2U][0] >= 1280)
				test_check(layout.row_count == users && layout.row_users[0] == 0U && layout.row_users[users - 1U] == users - 1U, "rows: a large screen shows every user");

			/* Presses on the rows go from the first user to the last. */
			greeter_selected = 0U;
			for (user = 1U; user < users; user++)
				test_next_row(1);
			snprintf(what, sizeof(what), "rows: %dx%d, %u users, style %u: presses reach the last user", (int)test_server.width, (int)test_server.height, users, style);
			test_check(greeter_selected == users - 1U, what);

			/* And back to the first: up a row, or past the last one where only two show. */
			greeter_layout(&test_server, &layout);
			for (user = 1U; user < users && layout.row_count > 2U; user++)
				test_next_row(-1);
			if (layout.row_count == 2U)
				test_next_row(1);
			snprintf(what, sizeof(what), "rows: %dx%d, %u users, style %u: presses come back to the first user", (int)test_server.width, (int)test_server.height, users, style);
			test_check(greeter_selected == 0U, what);
		}
	}

	/* As the other cases found it. */
	greeter_styles = 0U;
	greeter_style = 0U;
}

/*
 * A PIN the chip did not judge: the words by what is left, on the login and
 * the lock screen; a PIN that cannot be used goes from the styles; a busy
 * chip keeps it; and any other word is the ordinary one.
 */
static void
test_pin_refused(
	void)
{
	static const struct {
		unsigned styles;
		const char *reason;
		const char *said;
		unsigned left;
		unsigned style;
	} rows[] = {
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "chip-gone",
		  "\nThe Secure PIN cannot be used now. Use your password.", KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PASSWORD },
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "device",
		  "\nThe Secure PIN cannot be used now. Use your password.", KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PASSWORD },
		{ KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY, "chip-gone",
		  "\nThe Secure PIN cannot be used now. Use another way to sign in.", KL_BACKEND_STYLE_KEY, KL_BACKEND_STYLE_KEY },
		{ KL_BACKEND_STYLE_PIN, "device",
		  "\nThe Secure PIN cannot be used now. Use your password.", KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PASSWORD },
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "busy",
		  "Busy. Try again.", KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN },
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "bad-secret",
		  "Wrong PIN. Try again.", KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN },
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "pin-off",
		  "Use your password.", KL_BACKEND_STYLE_PASSWORD, KL_BACKEND_STYLE_PASSWORD },
		{ KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, "internal",
		  "The login failed.", KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN, KL_BACKEND_STYLE_PIN }
	};
	static const int32_t wide[2] = { 1280, 800 };
	struct greeter_lines lines;
	struct greeter_layout layout;
	unsigned index;
	unsigned locked;
	char what[512];
	int same;

	/* Each reason, on the login and the lock screen. */
	for (index = 0U; index < 2U * sizeof(rows) / sizeof(rows[0]); index++) {
		locked = index % 2U;
		test_face(wide, 1U, locked, KL_BACKEND_STYLE_PIN);
		greeter_styles = rows[index / 2U].styles;
		test_reason = rows[index / 2U].reason;
		greeter_waiting = 1U;
		kwl_handoff_answer(&test_server, locked ? KL_BACKEND_SESSION_UNLOCK : KL_BACKEND_SESSION_AUTH, EACCES);
		same = strcmp(greeter_message, rows[index / 2U].said) == 0;
		snprintf(what, sizeof(what), "pin refused: %s, row %u: said '%s'", rows[index / 2U].reason, index / 2U, greeter_message);
		test_check(same, what);
		same = greeter_styles == rows[index / 2U].left && greeter_style == rows[index / 2U].style;
		snprintf(what, sizeof(what), "pin refused: %s, row %u: styles %u style %u", rows[index / 2U].reason, index / 2U,
		    greeter_styles, greeter_style);
		test_check(same, what);
	}

	/* A long message of a PIN that cannot be used is drawn on two lines, nothing cut. */
	test_face(wide, 1U, 0U, KL_BACKEND_STYLE_PIN);
	test_reason = "chip-gone";
	greeter_waiting = 1U;
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_AUTH, EACCES);
	greeter_layout(&test_server, &layout);
	greeter_message_break(&test_server, &lines, layout.column[1] + 16, layout.message_most);
	test_check(lines.count == 2U && lines.length[0] * 7U <= (unsigned)layout.column[1] + 16U &&
	    lines.length[1] * 7U <= (unsigned)layout.column[1] + 16U, "pin refused: the long message takes two lines");
	test_reason = "";
}

int
main(
	void)
{
	test_login();
	test_busy();
	test_session();
	test_dialog();
	test_under_way();
	test_lines();
	test_covered();
	test_still();
	test_rows();
	test_pin_refused();

	/* The count, and failure when a check failed. */
	printf("wayland-power-failed-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
