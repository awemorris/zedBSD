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
 * attempt is stopped; a login granted meanwhile drops the request; and the
 * message is laid out on its lines.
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

	/* The count, and failure when a check failed. */
	printf("wayland-power-failed-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
