/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a security key around a sleep on the login and lock
 * screens (userland/desktop/wayland/greeter.c and lock-key.c): the login
 * screen asks whose the key is once after the wake, never while the sleep
 * is under way, and acts on the answer; the lock screen waits for its card.
 *
 * sessiond, the clock and the timers are faked; what the screen asks of
 * sessiond and its state are looked at.
 *
 * Built and run by wayland-key-sleep-host-test.sh.
 */

#include "userland/desktop/wayland/greeter.c"

#include <stdio.h>
#include <string.h>

/* The users shown. */
#define TEST_USERS	2U

/* A step of the fake clock, longer than the time between two askings. */
#define TEST_STEP_MS	2000U

/* The server the screen is of. */
static struct kwl_server test_server;

/* The fake clock. */
static uint64_t test_now = 10000U;

/* What sessiond answers to KEYOWNER: the owner (NULL: no key) and the key's options. */
static const char *test_owner;
static unsigned test_owner_pin;

/* How many times sessiond was asked whose the key is, to check a sign-in, and to stop one. */
static unsigned test_owners;
static unsigned test_attempts;
static unsigned test_cancels;

/* The account of the last sign-in asked. */
static char test_attempt_user[64];

/* The failures and the checks made. */
static unsigned test_failures;
static unsigned test_checks;

static void test_check(int passed, const char *what);
static void test_screen(const char *owner, unsigned pin);
static void test_answer(void);
static void test_sleep(void);
static void test_wake(void);
static void test_touch(void);
static void test_pin(void);
static void test_gone(void);
static void test_other(void);
static void test_late(void);
static void test_moved(void);
static void test_no_key(void);
static void test_lock(void);

/* Runs the cases. */
int
main(
	void)
{
	unsigned index;

	/* A login screen that has the display, with two users. */
	test_server.greeter = 1;
	test_server.handed_over = 1;
	greeter_user_count = TEST_USERS;
	for (index = 0U; index < TEST_USERS; index++)
		snprintf(greeter_users[index].name, sizeof(greeter_users[index].name), "user%u", index);

	/* The cases. */
	test_touch();
	test_pin();
	test_gone();
	test_other();
	test_late();
	test_moved();
	test_no_key();
	test_lock();

	/* The result. */
	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* A key that asks its touch alone: the attempt is stopped for the sleep and starts again after the wake. */
static void
test_touch(
	void)
{
	test_screen("user0", 0U);
	test_check(test_owners == 1U && test_attempts == 1U, "touch: the attempt starts");
	test_sleep();
	test_check(test_cancels == 1U, "touch: the sleep stops the attempt");
	test_check(greeter_key.step == KWL_KEY_AGAIN, "touch: Try again meanwhile, not the PIN's field");
	test_wake();
	test_check(test_owners == 2U, "touch: the owner asked after the wake");
	test_answer();
	test_check(test_attempts == 2U && greeter_key.step == KWL_KEY_TOUCH, "touch: the attempt starts again");
}

/* A key whose PIN is being typed: the same key keeps what was typed. */
static void
test_pin(
	void)
{
	int same;

	test_screen("user0", 1U);
	greeter_type_character(&test_server, '1');
	greeter_type_character(&test_server, '2');
	test_sleep();
	test_check(test_cancels == 0U, "pin: nothing to stop");
	test_wake();
	test_check(test_owners == 2U, "pin: the owner asked after the wake");
	test_answer();
	same = strcmp(greeter_password, "12");
	test_check(same == 0 && greeter_key.step == KWL_KEY_PIN, "pin: what was typed stays");
}

/* A key pulled while the machine slept: the password again. */
static void
test_gone(
	void)
{
	/* Its PIN was asked. */
	test_screen("user0", 1U);
	test_sleep();
	test_owner = NULL;
	test_wake();
	test_answer();
	test_check(greeter_style == KL_BACKEND_STYLE_PASSWORD && greeter_key.step == KWL_KEY_OFF, "gone: the password after the PIN");

	/* Its touch was awaited. */
	test_screen("user0", 0U);
	test_sleep();
	test_owner = NULL;
	test_wake();
	test_answer();
	test_check(greeter_style == KL_BACKEND_STYLE_PASSWORD && greeter_key.step == KWL_KEY_OFF, "gone: the password after the touch");
}

/* Another key plugged in while the machine slept: its owner. */
static void
test_other(
	void)
{
	int same;

	test_screen("user0", 1U);
	test_sleep();
	test_owner = "user1";
	test_owner_pin = 0U;
	test_wake();
	test_answer();

	/* The styles of the user now selected come first, then the attempt. */
	test_check(greeter_selected == 1U, "other: the new owner selected");
	greeter_styles_wanted = 0U;
	if (greeter_submit_pending)
		greeter_submit(&test_server);
	same = strcmp(test_attempt_user, "user1");
	test_check(test_attempts == 1U && same == 0, "other: the new owner's attempt");
}

/* An answer that comes while the sleep is under way starts nothing, and the owner is asked again after the wake. */
static void
test_late(
	void)
{
	test_screen("user0", 0U);
	test_attempts = 0U;
	greeter_key.step = KWL_KEY_OFF;
	greeter_waiting = 0U;
	greeter_key.owner_asked = 1U;
	test_sleep();
	greeter_key_owner_taken(&test_server, 0);
	test_check(test_attempts == 0U, "late: no attempt during the sleep");
	test_wake();
	test_check(test_owners == 2U, "late: the owner asked after the wake");
	test_answer();
	test_check(test_attempts == 1U, "late: the attempt after the wake");
}

/* A key that came or went as the machine woke asks the owner once, not twice. */
static void
test_moved(
	void)
{
	test_screen("user0", 1U);
	test_sleep();
	kwl_greeter_keys_changed(&test_server);
	test_wake();
	test_answer();
	test_now += TEST_STEP_MS;
	greeter_key_tick(&test_server);
	test_check(test_owners == 2U, "moved: the owner asked once after the wake");
}

/* No key: what is typed as the password stays. */
static void
test_no_key(
	void)
{
	int same;

	test_screen(NULL, 0U);
	greeter_type_character(&test_server, 'a');
	test_sleep();
	test_wake();
	test_answer();
	same = strcmp(greeter_password, "a");
	test_check(same == 0 && greeter_style == KL_BACKEND_STYLE_PASSWORD, "no key: the password typed stays");
}

/* The lock screen: its card closes, and the key is asked about when the card comes back. */
static void
test_lock(
	void)
{
	test_screen("user0", 1U);
	test_server.greeter = 0;
	test_server.locked = 1U;
	greeter_lock_card = 1U;
	kwl_key_reset(&greeter_key, 1U);
	greeter_key.step = KWL_KEY_PIN;
	test_sleep();
	test_check(!greeter_lock_card && greeter_key.step == KWL_KEY_OFF, "lock: the card closes");
	test_wake();
	test_check(test_owners == 1U && !greeter_key.owner_wanted, "lock: nothing asked without the card");
	test_server.greeter = 1;
	test_server.locked = 0U;
}

/* Starts the login screen afresh with the key there is, its owner asked and answered. */
static void
test_screen(
	const char *owner,
	unsigned pin)
{
	/* The screen as it opens. */
	greeter_erase();
	greeter_selected = 0U;
	greeter_waiting = 0U;
	greeter_answer_quiet = 0U;
	greeter_styles = KL_BACKEND_STYLE_PASSWORD;
	greeter_style = KL_BACKEND_STYLE_PASSWORD;
	greeter_styles_wanted = 0U;
	greeter_styles_asked = 0U;
	greeter_submit_pending = 0U;
	test_server.sleep.state = KWL_SLEEP_IDLE;
	kwl_key_reset(&greeter_key, 0U);
	kwl_key_listen(&greeter_key);

	/* The key, and nothing asked yet. */
	test_owner = owner;
	test_owner_pin = pin;
	test_owners = 0U;
	test_attempts = 0U;
	test_cancels = 0U;

	/* The owner asked and answered. */
	test_now += TEST_STEP_MS;
	greeter_key_tick(&test_server);
	test_answer();
}

/* sessiond answers KEYOWNER, when it was asked. */
static void
test_answer(
	void)
{
	if (greeter_key.owner_asked)
		greeter_key_owner_taken(&test_server, 0);
}

/* A sleep begins: the screen readies for it, the stopped attempt is answered, and passes come while the sleep is under way. */
static void
test_sleep(
	void)
{
	unsigned asked;

	/* As sleep.c begins it. */
	asked = test_owners;
	kwl_greeter_sleep(&test_server);
	test_server.sleep.state = KWL_SLEEP_PENDING;
	if (test_cancels != 0U && greeter_waiting)
		greeter_answered(&test_server, EACCES);

	/* Passes before the request, and while its answer is awaited. */
	test_now += TEST_STEP_MS;
	greeter_key_tick(&test_server);
	test_server.sleep.state = KWL_SLEEP_WAITING;
	test_now += TEST_STEP_MS;
	greeter_key_tick(&test_server);
	test_check(test_owners == asked, "nothing asked during the sleep");
}

/* The sleep was answered: the next pass. */
static void
test_wake(
	void)
{
	test_server.sleep.state = KWL_SLEEP_IDLE;
	test_now += TEST_STEP_MS;
	greeter_key_tick(&test_server);
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s: style %u step %d owners %u attempts %u\n", what, greeter_style, (int)greeter_key.step, test_owners, test_attempts);
	}
}

/* The text is as it is. */
const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

/* The clock is the tests'. */
uint64_t
kwl_milliseconds(
	void)
{
	return test_now;
}

/* The timers are not waited for. */
void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	timer->name = name;
	timer->fire = fire;
}

void
kwl_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t due_ms)
{
	(void)server;
	(void)timer;
	(void)due_ms;
}

/* The lock's swipe is not followed. */
void
kwl_lock_swipe_reset(
	struct kwl_lock_swipe *swipe)
{
	memset(swipe, 0, sizeof(*swipe));
}

/* The word of a refusal. */
const char *
kl_backend_session_reason(
	const struct kl_backend *backend)
{
	(void)backend;
	return "timeout";
}

/* KEYOWNER asked. */
int
kl_backend_session_key_owner(
	struct kl_backend *backend)
{
	(void)backend;
	test_owners++;
	return 0;
}

/* KEYOWNER's answer. */
void
kl_backend_session_key_owner_get(
	const struct kl_backend *backend,
	struct kl_backend_key_owner *owner)
{
	(void)backend;
	memset(owner, 0, sizeof(*owner));
	if (test_owner == NULL) {
		snprintf(owner->reason, sizeof(owner->reason), "%s", "no-key");
		return;
	}

	/* The owner, whose key asks its touch and maybe its PIN. */
	owner->found = 1U;
	snprintf(owner->user, sizeof(owner->user), "%s", test_owner);
	owner->key_pin = test_owner_pin;
	owner->key_touch = 1U;
}

/* A sign-in asked. */
int
kl_backend_session_authenticate(
	struct kl_backend *backend,
	const char *user,
	unsigned style,
	const char *secret)
{
	(void)backend;
	(void)style;
	(void)secret;
	test_attempts++;
	snprintf(test_attempt_user, sizeof(test_attempt_user), "%s", user);
	return 0;
}

/* A sign-in stopped. */
int
kl_backend_session_cancel(
	struct kl_backend *backend)
{
	(void)backend;
	test_cancels++;
	return 0;
}
