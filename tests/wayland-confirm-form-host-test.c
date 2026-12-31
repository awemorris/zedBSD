/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the states of the dialog that confirms who the person is
 * and takes their new PIN (confirm-form.c), run alone.  After each change of
 * step every buffer the step has no use for is checked byte by byte to be
 * zero.
 *
 *   sh tests/wayland-confirm-form-host-test.sh
 */

#include "userland/desktop/wayland/confirm-form.h"

#include <stdio.h>
#include <string.h>

/* The buffers a step may keep, as bits. */
#define KEEP_NONE	0x00U
#define KEEP_TYPED	0x01U
#define KEEP_FIRST	0x02U
#define KEEP_SECRET	0x04U
#define KEEP_PIN	0x08U
#define KEEP_PASSWORD	0x10U

/* The three ways together. */
#define ALL_WAYS	(KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_RECOVERY | KWL_CONFIRM_WAY_PIN)

/* A check that names the line it stands on. */
#define CHECK(good)	test_check((good) != 0, #good, __LINE__)

/* A check that a string is the one expected. */
#define CHECK_TEXT(got, wanted)	test_text((got), (wanted), __LINE__)

/* A check that only the named buffers hold anything. */
#define CHECK_CLEAN(form, keep)	test_clean((form), (keep), __LINE__)

static unsigned test_checks;
static unsigned test_failed;

static void test_check(int good, const char *name, int line);
static void test_text(const char *got, const char *wanted, int line);
static void test_zero(const char *bytes, size_t size, const char *name, int line);
static void test_clean(const struct kwl_confirm_form *form, unsigned keep, int line);
static void test_type(struct kwl_confirm_form *form, const char *text);
static void test_prove(struct kwl_confirm_form *form, unsigned ways, unsigned first);
static void test_start(struct kwl_confirm_form *form, int account);
static void test_open_and_ask(void);
static void test_again(void);
static void test_need_and_wipe(void);
static void test_enter_prove(void);
static void test_enter_pin(void);
static void test_enter_password(void);
static void test_enter_empty(void);
static void test_typing(void);
static void test_erasing(void);
static void test_choosing(void);
static void test_moving(void);
static void test_pressing(void);
static void test_texts(void);
static void test_secure_pin_refusals(void);

int
main(void)
{
	/* Runs every group of checks. */
	test_open_and_ask();
	test_again();
	test_need_and_wipe();
	test_enter_prove();
	test_enter_pin();
	test_enter_password();
	test_enter_empty();
	test_typing();
	test_erasing();
	test_choosing();
	test_moving();
	test_pressing();
	test_texts();
	test_secure_pin_refusals();

	/* Reports the outcome. */
	printf("wayland-confirm-form: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and reports one that does not hold. */
static void
test_check(
	int good,
	const char *name,
	int line)
{
	test_checks++;
	if (!good) {
		test_failed++;
		printf("FAIL line %d: %s\n", line, name);
	}
}

/* Checks a string against the expected one. */
static void
test_text(
	const char *got,
	const char *wanted,
	int line)
{
	int differs;

	/* A missing string never matches. */
	test_checks++;
	differs = 1;
	if (got != NULL)
		differs = strcmp(got, wanted);

	/* Shows both when they differ. */
	if (differs != 0) {
		test_failed++;
		printf("FAIL line %d: got \"%s\", wanted \"%s\"\n", line, got == NULL ? "(null)" : got, wanted);
	}
}

/* Checks that every byte of a buffer is zero. */
static void
test_zero(
	const char *bytes,
	size_t size,
	const char *name,
	int line)
{
	size_t i;
	int clean;

	/* Looks at each byte. */
	clean = 1;
	for (i = 0; i < size; i++) {
		if (bytes[i] != 0)
			clean = 0;
	}

	test_check(clean, name, line);
}

/* Checks that the buffers not named in keep are wholly zero. */
static void
test_clean(
	const struct kwl_confirm_form *form,
	unsigned keep,
	int line)
{
	if ((keep & KEEP_TYPED) == 0) {
		test_zero(form->typed, sizeof(form->typed), "typed is zero", line);
		test_check(form->typed_length == 0, "typed_length is zero", line);
	}
	if ((keep & KEEP_FIRST) == 0)
		test_zero(form->first, sizeof(form->first), "first is zero", line);
	if ((keep & KEEP_SECRET) == 0)
		test_zero(form->secret, sizeof(form->secret), "secret is zero", line);
	if ((keep & KEEP_PIN) == 0)
		test_zero(form->pin, sizeof(form->pin), "pin is zero", line);
	if ((keep & KEEP_PASSWORD) == 0)
		test_zero(form->password, sizeof(form->password), "password is zero", line);
}

/* Types a whole string into the field. */
static void
test_type(
	struct kwl_confirm_form *form,
	const char *text)
{
	size_t i;

	for (i = 0; text[i] != '\0'; i++)
		kwl_confirm_form_type(form, text[i]);
}

/* Opens a PIN change at PROVE. */
static void
test_prove(
	struct kwl_confirm_form *form,
	unsigned ways,
	unsigned first)
{
	kwl_confirm_form_open(form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_ask(form, ways, first);
}

/* Opens a PIN change at the new PIN. */
static void
test_start(
	struct kwl_confirm_form *form,
	int account)
{
	kwl_confirm_form_open(form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_need(form, account);
}

/* open and ask: the state each leaves and the way chosen. */
static void
test_open_and_ask(void)
{
	struct kwl_confirm_form form;

	/* A form is closed and silent after open. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	CHECK(form.step == KWL_CONFIRM_CLOSED);
	CHECK(form.change == KWL_CONFIRM_CHANGE_SECURE_PIN);
	CHECK(form.have == KWL_CONFIRM_HAVE_SECURE_PIN);
	CHECK_TEXT(form.message, "");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* ASK goes to PROVE with the first way. */
	test_prove(&form, KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PIN);
	CHECK(form.step == KWL_CONFIRM_PROVE);
	CHECK(form.ways == (KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_PASSWORD));
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* A first that is not offered gives PIN, then PASSWORD, then RECOVERY. */
	test_prove(&form, KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_PIN);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	test_prove(&form, KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	test_prove(&form, KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_PIN);
	CHECK(form.way == KWL_CONFIRM_WAY_RECOVERY);
	test_prove(&form, ALL_WAYS, 0);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);

	/* No way at all means the password alone. */
	test_prove(&form, 0, KWL_CONFIRM_WAY_PIN);
	CHECK(form.ways == KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);

	/* A half-typed secret does not outlive a new ASK. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "half");
	form.focus = KWL_CONFIRM_FOCUS_CANCEL;
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_CLEAN(&form, KEEP_NONE);
}

/* again: every message, the way kept or chosen anew, the secrets erased. */
static void
test_again(void)
{
	struct kwl_confirm_form form;

	/* pin-off with a password to fall back on. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "pin-off", KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.step == KWL_CONFIRM_PROVE);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.message, "Too many wrong PINs. Use your password.");

	/* pin-off with no password. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "pin-off", KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_RECOVERY);
	CHECK(form.way == KWL_CONFIRM_WAY_RECOVERY);
	CHECK_TEXT(form.message, "Too many wrong PINs. Try again in 5 minutes.");

	/* The PIN was tried and is no longer offered, whatever the reason. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "bad-secret", KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.message, "Too many wrong PINs. Use your password.");
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "bad-secret", KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_RECOVERY);
	CHECK_TEXT(form.message, "Too many wrong PINs. Try again in 5 minutes.");

	/* A wrong secret names what was tried. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "bad-secret", ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.message, "Wrong PIN. Try again.");
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_again(&form, "bad-secret", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.message, "Wrong password. Try again.");
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_again(&form, "bad-secret", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK(form.way == KWL_CONFIRM_WAY_RECOVERY);
	CHECK_TEXT(form.message, "That recovery code is wrong. Try again.");

	/* The other reasons. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_again(&form, "timeout", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.message, "That took too long. Try again.");
	kwl_confirm_form_again(&form, "internal", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.message, "That did not work. Try again.");
	kwl_confirm_form_again(&form, NULL, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.message, "That did not work. Try again.");

	/* A way that is gone gives way to the first offered, else the default. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_again(&form, "bad-secret", KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_PIN, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_again(&form, "bad-secret", KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_PIN, KWL_CONFIRM_WAY_RECOVERY);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);

	/* No way at all means the password alone. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "bad-secret", 0, KWL_CONFIRM_WAY_PIN);
	CHECK(form.ways == KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.message, "Too many wrong PINs. Use your password.");

	/* The secret that was sent off does not come back. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "letmein-now");
	(void)kwl_confirm_form_enter(&form);
	CHECK(form.step == KWL_CONFIRM_CHECKING);
	kwl_confirm_form_again(&form, "bad-secret", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_CLEAN(&form, KEEP_NONE);
}

/* need and wipe. */
static void
test_need_and_wipe(void)
{
	struct kwl_confirm_form form;
	struct kwl_confirm_form zero;
	int differs;

	/* NEED goes to the new PIN and remembers whether a password follows. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "half");
	form.focus = KWL_CONFIRM_FOCUS_CANCEL;
	kwl_confirm_form_need(&form, 1);
	CHECK(form.step == KWL_CONFIRM_PIN);
	CHECK(form.account == 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");
	CHECK_CLEAN(&form, KEEP_NONE);
	kwl_confirm_form_need(&form, 0);
	CHECK(form.account == 0);

	/* NEED erases a first typing as well. */
	test_start(&form, 1);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "12");
	kwl_confirm_form_need(&form, 0);
	CHECK(form.step == KWL_CONFIRM_PIN);
	CHECK_CLEAN(&form, KEEP_NONE);

	/* wipe leaves nothing but a silent closed form. */
	test_start(&form, 1);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "password-one");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "password-one");
	kwl_confirm_form_wipe(&form);
	CHECK(form.step == KWL_CONFIRM_CLOSED);
	CHECK_TEXT(form.message, "");
	CHECK_CLEAN(&form, KEEP_NONE);
	memset(&zero, 0, sizeof(zero));
	zero.message = form.message;
	differs = memcmp(&form, &zero, sizeof(form));
	CHECK(differs == 0);
}

/* enter at PROVE. */
static void
test_enter_prove(void)
{
	struct kwl_confirm_form form;
	enum kwl_confirm_action action;

	/* A PIN that is too short is refused and erased. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "123");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PROVE);
	CHECK_TEXT(form.message, "A PIN has four to six digits.");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* Four digits are sent as the proof. */
	test_type(&form, "1234");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_PROOF);
	CHECK(form.step == KWL_CONFIRM_CHECKING);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	CHECK_TEXT(form.message, "");
	CHECK_TEXT(form.secret, "1234");
	CHECK_CLEAN(&form, KEEP_SECRET);
	kwl_confirm_form_sent(&form);
	CHECK_CLEAN(&form, KEEP_NONE);

	/* Six digits too. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "123456");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_PROOF);
	CHECK_TEXT(form.secret, "123456");

	/* A password of any length is sent as it is. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "x");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_PROOF);
	CHECK_TEXT(form.secret, "x");
	CHECK_CLEAN(&form, KEEP_SECRET);

	/* So is a recovery code. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_RECOVERY);
	test_type(&form, "ab12-cd34");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_PROOF);
	CHECK_TEXT(form.secret, "ab12-cd34");

	/* CHECKING does nothing more. */
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_CHECKING);
}

/* enter at PIN and PIN_AGAIN. */
static void
test_enter_pin(void)
{
	struct kwl_confirm_form form;
	enum kwl_confirm_action action;

	/* Too few digits are refused. */
	test_start(&form, 0);
	test_type(&form, "12");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PIN);
	CHECK_TEXT(form.message, "Use four to six digits.");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* A PIN moves on to the second typing. */
	test_type(&form, "2580");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PIN_AGAIN);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");
	CHECK_TEXT(form.first, "2580");
	CHECK_CLEAN(&form, KEEP_FIRST);

	/* A different second typing starts over. */
	test_type(&form, "2581");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PIN);
	CHECK_TEXT(form.message, "The two do not match. Choose again.");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* A shorter second typing differs too. */
	test_type(&form, "25800");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "2580");
	(void)kwl_confirm_form_enter(&form);
	CHECK(form.step == KWL_CONFIRM_PIN);

	/* The same twice is sent, with no password. */
	test_type(&form, "2580");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "2580");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_SECRETS);
	CHECK(form.step == KWL_CONFIRM_WORKING);
	CHECK_TEXT(form.message, "");
	CHECK_TEXT(form.pin, "2580");
	CHECK_TEXT(form.password, "");
	CHECK_CLEAN(&form, KEEP_PIN);
	kwl_confirm_form_sent(&form);
	CHECK_CLEAN(&form, KEEP_NONE);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_WORKING);

	/* Six digits fit the PIN. */
	test_start(&form, 0);
	test_type(&form, "987654");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "987654");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_SECRETS);
	CHECK_TEXT(form.pin, "987654");

	/* An account without a password goes on to one. */
	test_start(&form, 1);
	test_type(&form, "2580");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "2580");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");
	CHECK_TEXT(form.pin, "2580");
	CHECK_CLEAN(&form, KEEP_PIN);
}

/* enter at PASSWORD and PASSWORD_AGAIN. */
static void
test_enter_password(void)
{
	struct kwl_confirm_form form;
	enum kwl_confirm_action action;

	/* Gets to the password. */
	test_start(&form, 1);
	test_type(&form, "1357");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "1357");
	(void)kwl_confirm_form_enter(&form);

	/* Seven bytes are too short. */
	test_type(&form, "1234567");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD);
	CHECK_TEXT(form.message, "Use at least 8 characters.");
	CHECK_CLEAN(&form, KEEP_PIN);

	/* Eight will do. */
	test_type(&form, "abcdefgh");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD_AGAIN);
	CHECK_TEXT(form.message, "");
	CHECK_TEXT(form.first, "abcdefgh");
	CHECK_CLEAN(&form, KEEP_FIRST | KEEP_PIN);

	/* A different one starts the password over, the PIN kept. */
	test_type(&form, "abcdefgi");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD);
	CHECK_TEXT(form.message, "The two do not match. Choose again.");
	CHECK_TEXT(form.pin, "1357");
	CHECK_CLEAN(&form, KEEP_PIN);

	/* The same twice is sent with the PIN. */
	test_type(&form, "correct horse");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "correct horse");
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_SEND_SECRETS);
	CHECK(form.step == KWL_CONFIRM_WORKING);
	CHECK_TEXT(form.pin, "1357");
	CHECK_TEXT(form.password, "correct horse");
	CHECK_CLEAN(&form, KEEP_PIN | KEEP_PASSWORD);
	kwl_confirm_form_sent(&form);
	CHECK_CLEAN(&form, KEEP_NONE);
}

/* An empty field does nothing at any step, the message left. */
static void
test_enter_empty(void)
{
	struct kwl_confirm_form form;
	enum kwl_confirm_action action;

	/* PROVE, with a message standing. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "1");
	(void)kwl_confirm_form_enter(&form);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PROVE);
	CHECK_TEXT(form.message, "A PIN has four to six digits.");

	/* PIN. */
	test_start(&form, 1);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PIN);
	CHECK_TEXT(form.message, "");

	/* PIN_AGAIN. */
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PIN_AGAIN);
	CHECK_TEXT(form.first, "1234");

	/* PASSWORD. */
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD);

	/* PASSWORD_AGAIN. */
	test_type(&form, "abcdefgh");
	(void)kwl_confirm_form_enter(&form);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_PASSWORD_AGAIN);
	CHECK_TEXT(form.message, "");

	/* CLOSED. */
	kwl_confirm_form_wipe(&form);
	action = kwl_confirm_form_enter(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_CLOSED);
}

/* type: what each step takes. */
static void
test_typing(void)
{
	struct kwl_confirm_form form;
	int i;

	/* A PIN takes digits, six at most. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "a -");
	CHECK(form.typed_length == 0);
	test_type(&form, "1234567890");
	CHECK_TEXT(form.typed, "123456");
	test_start(&form, 0);
	test_type(&form, "x1y2z3w4v5u6t7");
	CHECK_TEXT(form.typed, "123456");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "x1234567");
	CHECK_TEXT(form.typed, "123456");

	/* Other fields take any byte of 0x20 and up but 0x7f. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_type(&form, '\x1f');
	kwl_confirm_form_type(&form, '\t');
	kwl_confirm_form_type(&form, '\x7f');
	kwl_confirm_form_type(&form, '\0');
	CHECK(form.typed_length == 0);
	test_type(&form, " ~");
	test_type(&form, "\xc3\xa9");
	CHECK_TEXT(form.typed, " ~\xc3\xa9");
	CHECK(form.typed_length == 4);

	/* 256 bytes fill the field. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	for (i = 0; i < 300; i++)
		kwl_confirm_form_type(&form, 'a');
	CHECK(form.typed_length == 256);
	CHECK(form.typed[255] == 'a');
	CHECK(form.typed[256] == '\0');

	/* A character taken clears the message and takes the keys to the field; one refused does neither. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "12");
	(void)kwl_confirm_form_enter(&form);
	form.focus = KWL_CONFIRM_FOCUS_CANCEL;
	test_type(&form, "a");
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	CHECK_TEXT(form.message, "A PIN has four to six digits.");
	test_type(&form, "1");
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");

	/* A step with no field takes nothing. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "secret-one");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "more");
	CHECK_CLEAN(&form, KEEP_SECRET);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	test_start(&form, 0);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "9");
	CHECK_CLEAN(&form, KEEP_PIN);
	kwl_confirm_form_wipe(&form);
	test_type(&form, "9");
	CHECK_CLEAN(&form, KEEP_NONE);
}

/* erase: the last character goes, its bytes zeroed. */
static void
test_erasing(void)
{
	struct kwl_confirm_form form;

	/* One byte. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "ab");
	kwl_confirm_form_erase(&form);
	CHECK(form.typed_length == 1);
	CHECK_TEXT(form.typed, "a");
	CHECK(form.typed[1] == '\0');

	/* A character of three bytes goes whole. */
	test_type(&form, "\xe3\x81\x82");
	CHECK(form.typed_length == 4);
	kwl_confirm_form_erase(&form);
	CHECK(form.typed_length == 1);
	test_zero(form.typed + 1, sizeof(form.typed) - 1, "the erased bytes are zero", __LINE__);

	/* The last one leaves the field empty. */
	kwl_confirm_form_erase(&form);
	CHECK_CLEAN(&form, KEEP_NONE);
	kwl_confirm_form_erase(&form);
	CHECK_CLEAN(&form, KEEP_NONE);

	/* A message goes with what is taken back. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_again(&form, "timeout", ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "ab");
	form.message = "Wrong password. Try again.";
	kwl_confirm_form_erase(&form);
	CHECK_TEXT(form.message, "");

	/* A step with no field is left as it is. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "abc");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_erase(&form);
	CHECK_TEXT(form.secret, "abc");
}

/* choose: another way, only at PROVE. */
static void
test_choosing(void)
{
	struct kwl_confirm_form form;

	/* The field and the message go, the keys go to the field. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "1");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "12");
	form.message = "Wrong PIN. Try again.";
	form.focus = KWL_CONFIRM_FOCUS_WAY;
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.step == KWL_CONFIRM_PROVE);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.message, "");
	CHECK_CLEAN(&form, KEEP_NONE);

	/* The way already chosen, one not offered, or more than one bit does nothing. */
	test_prove(&form, KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "12");
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.typed, "12");
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_RECOVERY);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_PASSWORD);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_choose(&form, 0);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.typed, "12");

	/* Outside PROVE nothing happens. */
	test_start(&form, 0);
	test_type(&form, "12");
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.typed, "12");
	CHECK(form.step == KWL_CONFIRM_PIN);
}

/* move: the order of the keys' choice. */
static void
test_moving(void)
{
	struct kwl_confirm_form form;

	/* The field, the ways in the listed order, Cancel, the field. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "12");
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_WAY);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	CHECK_TEXT(form.typed, "12");
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);

	/* The same backwards. */
	kwl_confirm_form_move(&form, -1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	kwl_confirm_form_move(&form, -1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_WAY);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, -1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_move(&form, -1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_move(&form, -1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);

	/* Two ways are listed, in the same order. */
	test_prove(&form, KWL_CONFIRM_WAY_PIN | KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.way_focus == KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);

	/* One way alone is not listed. */
	test_prove(&form, KWL_CONFIRM_WAY_PIN, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);

	/* The ways are listed at PROVE only. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_need(&form, 0);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);

	/* CHECKING has Cancel alone. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	test_type(&form, "abc");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);
	kwl_confirm_form_move(&form, -1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_CANCEL);

	/* WORKING and CLOSED do not move. */
	test_start(&form, 0);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
	kwl_confirm_form_wipe(&form);
	kwl_confirm_form_move(&form, 1);
	CHECK(form.focus == KWL_CONFIRM_FOCUS_FIELD);
}

/* press: what each choice does. */
static void
test_pressing(void)
{
	struct kwl_confirm_form form;
	struct kwl_confirm_form before;
	enum kwl_confirm_action action;
	int differs;

	/* On the field it enters. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "1234");
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_SEND_PROOF);
	CHECK_TEXT(form.secret, "1234");

	/* In CHECKING it cancels, the form untouched. */
	before = form;
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_CANCEL);
	differs = memcmp(&before, &form, sizeof(form));
	CHECK(differs == 0);

	/* On a way it chooses that way. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_move(&form, 1);
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.way == KWL_CONFIRM_WAY_PASSWORD);

	/* On Cancel it cancels, the form untouched. */
	test_prove(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	test_type(&form, "12");
	kwl_confirm_form_move(&form, -1);
	before = form;
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_CANCEL);
	differs = memcmp(&before, &form, sizeof(form));
	CHECK(differs == 0);

	/* WORKING and CLOSED do nothing. */
	test_start(&form, 0);
	test_type(&form, "1234");
	(void)kwl_confirm_form_press(&form);
	test_type(&form, "1234");
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_SEND_SECRETS);
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_STAY);
	CHECK(form.step == KWL_CONFIRM_WORKING);
	kwl_confirm_form_wipe(&form);
	action = kwl_confirm_form_press(&form);
	CHECK(action == KWL_CONFIRM_STAY);
}

/* texts, way_name, takes_text and digits. */
static void
test_texts(void)
{
	struct kwl_confirm_form form;
	struct kwl_confirm_texts texts;

	/* PROVE and CHECKING: each change and what the person has. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Confirm it is you");
	CHECK_TEXT(texts.line, "To change the PIN");
	CHECK_TEXT(texts.hint, "PIN");
	CHECK_TEXT(texts.waiting, "");
	CHECK(kwl_confirm_form_takes_text(&form) == 1);
	CHECK(kwl_confirm_form_digits(&form) == 1);
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.hint, "Password");
	CHECK(kwl_confirm_form_digits(&form) == 0);
	kwl_confirm_form_choose(&form, KWL_CONFIRM_WAY_RECOVERY);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.hint, "Recovery code");
	CHECK(kwl_confirm_form_digits(&form) == 0);
	test_type(&form, "abc");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Confirm it is you");
	CHECK_TEXT(texts.line, "To change the PIN");
	CHECK_TEXT(texts.hint, "");
	CHECK_TEXT(texts.waiting, "Checking...");
	CHECK(kwl_confirm_form_takes_text(&form) == 0);
	CHECK(kwl_confirm_form_digits(&form) == 0);

	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_ask(&form, KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "To set the PIN");

	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "To set the PIN");
	CHECK_TEXT(texts.hint, "Secure PIN");

	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "To change the Secure PIN");

	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "To set up the Secure PIN");
	CHECK_TEXT(texts.hint, "PIN");
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_ask(&form, KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "To set up the Secure PIN");

	/* The new PIN, its second typing and the work, for a first PIN. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_need(&form, 1);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the PIN");
	CHECK_TEXT(texts.line, "Choose four to six digits.");
	CHECK_TEXT(texts.hint, "New PIN");
	CHECK_TEXT(texts.waiting, "");
	CHECK(kwl_confirm_form_takes_text(&form) == 1);
	CHECK(kwl_confirm_form_digits(&form) == 1);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the PIN");
	CHECK_TEXT(texts.line, "Type it once more.");
	CHECK_TEXT(texts.hint, "The same again");
	CHECK_TEXT(texts.waiting, "");
	CHECK(kwl_confirm_form_takes_text(&form) == 1);
	CHECK(kwl_confirm_form_digits(&form) == 1);
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Password");
	CHECK_TEXT(texts.line, "Choose a password. It is for SSH, the text screen, and when the PIN cannot be used.");
	CHECK_TEXT(texts.hint, "New password");
	CHECK_TEXT(texts.waiting, "");
	CHECK(kwl_confirm_form_takes_text(&form) == 1);
	CHECK(kwl_confirm_form_digits(&form) == 0);
	test_type(&form, "abcdefgh");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Password");
	CHECK_TEXT(texts.line, "Type it once more.");
	CHECK_TEXT(texts.hint, "The same again");
	CHECK(kwl_confirm_form_takes_text(&form) == 1);
	CHECK(kwl_confirm_form_digits(&form) == 0);
	test_type(&form, "abcdefgh");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the PIN");
	CHECK_TEXT(texts.line, "");
	CHECK_TEXT(texts.hint, "");
	CHECK_TEXT(texts.waiting, "Setting the PIN...");
	CHECK(kwl_confirm_form_takes_text(&form) == 0);
	CHECK(kwl_confirm_form_digits(&form) == 0);

	/* A PIN in place of one, and the Secure PIN. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_need(&form, 0);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the Secure PIN");
	CHECK_TEXT(texts.line, "Choose four to six digits.\nThey take the place of the PIN you have now.");
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the Secure PIN");
	test_type(&form, "1234");
	(void)kwl_confirm_form_enter(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "Set up the Secure PIN");
	CHECK_TEXT(texts.waiting, "Setting up the security chip. This can take a few seconds...");

	/* A closed form says nothing. */
	kwl_confirm_form_wipe(&form);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.title, "");
	CHECK_TEXT(texts.line, "");
	CHECK_TEXT(texts.hint, "");
	CHECK_TEXT(texts.waiting, "");
	CHECK(kwl_confirm_form_takes_text(&form) == 0);
	CHECK(kwl_confirm_form_digits(&form) == 0);

	/* The names of the ways. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	CHECK_TEXT(kwl_confirm_form_way_name(&form, KWL_CONFIRM_WAY_PASSWORD), "Password");
	CHECK_TEXT(kwl_confirm_form_way_name(&form, KWL_CONFIRM_WAY_RECOVERY), "Recovery code");
	CHECK_TEXT(kwl_confirm_form_way_name(&form, KWL_CONFIRM_WAY_PIN), "PIN");
	CHECK_TEXT(kwl_confirm_form_way_name(&form, 0), "");
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	CHECK_TEXT(kwl_confirm_form_way_name(&form, KWL_CONFIRM_WAY_PIN), "Secure PIN");
}

/* again for a Secure PIN the chip did not judge: the words by what is left, and busy. */
static void
test_secure_pin_refusals(void)
{
	static const struct {
		const char *reason;
		unsigned ways;
		unsigned way;
		const char *message;
	} rows[] = {
		{ "chip-gone", KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD,
		  "The Secure PIN cannot be used now. Use your password." },
		{ "device", KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD,
		  "The Secure PIN cannot be used now. Use your password." },
		{ "chip-gone", KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_RECOVERY,
		  "The Secure PIN cannot be used now. Use your recovery code." },
		{ "device", KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_RECOVERY,
		  "The Secure PIN cannot be used now. Use your recovery code." },
		{ "chip-gone", KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_RECOVERY, KWL_CONFIRM_WAY_PASSWORD,
		  "The Secure PIN cannot be used now. Use your password." }
	};
	struct kwl_confirm_form form;
	struct kwl_confirm_texts texts;
	size_t index;

	/* The PIN is gone: what is left is named, and the field takes it. */
	for (index = 0U; index < sizeof(rows) / sizeof(rows[0]); index++) {
		kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
		kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
		kwl_confirm_form_again(&form, rows[index].reason, rows[index].ways, rows[index].way);
		CHECK(form.step == KWL_CONFIRM_PROVE);
		CHECK(form.way == rows[index].way);
		CHECK_TEXT(form.message, rows[index].message);
		CHECK_CLEAN(&form, KEEP_NONE);
	}

	/* A busy chip keeps the PIN offered and chosen. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	kwl_confirm_form_again(&form, "busy", ALL_WAYS, KWL_CONFIRM_WAY_PIN);
	CHECK(form.way == KWL_CONFIRM_WAY_PIN);
	CHECK_TEXT(form.message, "Busy. Try again.");

	/* The words are of the PIN alone: another way tried keeps its own. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_ask(&form, ALL_WAYS, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_again(&form, "device", KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_PIN, KWL_CONFIRM_WAY_PASSWORD);
	CHECK_TEXT(form.message, "That did not work. Try again.");

	/* A Secure PIN is named after what it is, and its new one takes the place of the old. */
	kwl_confirm_form_open(&form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	CHECK_TEXT(kwl_confirm_form_way_name(&form, KWL_CONFIRM_WAY_PIN), "Secure PIN");
	kwl_confirm_form_need(&form, 0);
	kwl_confirm_form_texts(&form, &texts);
	CHECK_TEXT(texts.line, "Choose four to six digits.\nThey take the place of the PIN you have now.");
}
