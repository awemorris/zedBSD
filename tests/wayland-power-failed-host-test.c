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
 * while.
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

const char *kl_backend_session_reason(const struct kl_backend *backend) { (void)backend; return ""; }
int kl_backend_session_key_owner(struct kl_backend *backend) { (void)backend; return 0; }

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

/* The words a failure is said with. */
static const char test_words[] = "Could not turn off. Hold the power button.";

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
	test_check(strcmp(greeter_message, test_words) == 0, "login: an ERROR is said under the field");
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
	test_check(strcmp(greeter_message, test_words) == 0, "login: a refusal is said");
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
	test_check(strcmp(greeter_message, test_words) == 0, "login: a send's failure is said");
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

	/* Held back for five seconds from the press: given up, and said. */
	test_reset(1, 0U);
	test_send_error = EBUSY;
	test_press(1);
	test_pass();
	test_now += 4999U;
	test_pass();
	test_check(greeter_powering[0] != '\0', "busy: still waiting before five seconds");
	test_now += 1U;
	test_pass();
	test_check(greeter_powering[0] == '\0', "busy: given up at five seconds");
	test_check(strcmp(greeter_message, test_words) == 0, "busy: the giving up is said");
	test_check(test_takes_input(), "busy: keys type again after giving up");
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
	test_check(test_notices == 1U && strcmp(test_notice_title, "Power") == 0 && strcmp(test_notice_body, test_words) == 0, "lock: a power failure is a notification");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, 0);
	test_check(test_notices == 1U && greeter_message[0] == '\0', "lock: an OK says nothing");

	/* The desktop. */
	test_reset(0, 0U);
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, EACCES);
	test_check(test_notices == 1U && strcmp(test_notice_body, test_words) == 0, "desktop: a refusal is a notification");
	kwl_handoff_answer(&test_server, KL_BACKEND_SESSION_POWER, 0);
	test_check(test_notices == 1U, "desktop: an OK says nothing");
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
	test_check(test_notices == 1U && strcmp(test_notice_body, test_words) == 0, "dialog: a send's failure is a notification");

	/* Sent: nothing to say until the answer. */
	test_reset(0, 0U);
	dialog->open = 1U;
	dialog->enabled = KWL_POWER_BIT(KWL_POWER_POWEROFF) | KWL_POWER_BIT(KWL_POWER_CANCEL);
	dialog->focus = KWL_POWER_POWEROFF;
	(void)kwl_power_dialog_key(&test_server, KEY_ENTER, 1U);
	test_check(test_sends == 1U && test_notices == 0U, "dialog: a sent request says nothing");
}

int
main(
	void)
{
	test_login();
	test_busy();
	test_session();
	test_dialog();

	/* The count, and failure when a check failed. */
	printf("wayland-power-failed-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
