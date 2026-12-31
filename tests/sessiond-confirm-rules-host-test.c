/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of sessiond's rules for the changes it keeps for the person
 * at the screen (userland/desktop/sessiond/confirm-rules.c): the reading of
 * the session's lines, whether a change has to be confirmed, the ways to
 * confirm, and the text that lists them.
 */

#include "userland/desktop/sessiond/confirm-rules.h"

#include <stdio.h>
#include <string.h>

/* How many checks failed. */
static unsigned failures;

static void expect(int condition, const char *what);
static void expect_line(const char *text, enum sessiond_confirm_verb verb, int malformed, unsigned secrets, enum sessiond_change change, enum sessiond_change_origin origin, uint32_t id, unsigned style, int account);
static void expect_broken(const char *text, enum sessiond_confirm_verb verb, unsigned secrets);
static void expect_other(const char *text);
static void expect_styles(const char *listed, int has_password, unsigned styles);
static void expect_text(unsigned styles, size_t size, const char *wanted);
static void test_lines(void);
static void test_recent(void);
static void test_styles(void);

/* Counts and tells a check that failed. */
static void
expect(
	int condition,
	const char *what)
{
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Reads a line into a record that starts as rubbish and checks every member. */
static void
expect_line(
	const char *text,
	enum sessiond_confirm_verb verb,
	int malformed,
	unsigned secrets,
	enum sessiond_change change,
	enum sessiond_change_origin origin,
	uint32_t id,
	unsigned style,
	int account)
{
	struct sessiond_confirm_line line;
	int same;

	/* What a reader leaves unwritten shows. */
	memset(&line, 0x5a, sizeof(line));
	sessiond_confirm_line_read(text, &line);
	same = line.verb == verb && line.malformed == malformed && line.secrets == secrets && line.change == change &&
	    line.origin == origin && line.id == id && line.style == style && line.account == account;
	if (!same) {
		failures++;
		printf("FAIL: line \"%s\": verb %d malformed %d secrets %u change %d origin %d id %u style %u account %d\n",
		    text, (int)line.verb, line.malformed, line.secrets, (int)line.change, (int)line.origin,
		    (unsigned)line.id, line.style, line.account);
	}
}

/* A line of a verb that cannot be carried out: nothing but the verb and the secrets. */
static void
expect_broken(
	const char *text,
	enum sessiond_confirm_verb verb,
	unsigned secrets)
{
	expect_line(text, verb, 1, secrets, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 0U, 0U, 0);
}

/* A line about something else. */
static void
expect_other(
	const char *text)
{
	expect_line(text, SESSIOND_CONFIRM_VERB_NONE, 0, 0U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 0U, 0U, 0);
}

/* Checks the ways the account may confirm with. */
static void
expect_styles(
	const char *listed,
	int has_password,
	unsigned styles)
{
	unsigned given;

	given = sessiond_confirm_styles(listed, has_password);
	if (given != styles) {
		failures++;
		printf("FAIL: styles \"%s\" password %d: 0x%x, wanted 0x%x\n", listed, has_password, given, styles);
	}
}

/* Checks the list written into a buffer of size bytes, and what lies past it. */
static void
expect_text(
	unsigned styles,
	size_t size,
	const char *wanted)
{
	char text[64];
	size_t length;
	int same;

	/* A buffer that shows what is written past its size. */
	memset(text, '#', sizeof(text));
	length = sessiond_confirm_styles_text(styles, text, size);
	same = strcmp(text, wanted) == 0;
	if (!same || length != strlen(wanted) || text[size] != '#') {
		failures++;
		printf("FAIL: styles text 0x%x in %zu bytes: \"%.*s\" (%zu), wanted \"%s\"\n",
		    styles, size, (int)size, text, length, wanted);
	}
}

/* The session's lines: those that are carried out, those that are not, and those of others. */
static void
test_lines(
	void)
{
	/* A change and its cancel. */
	expect_line("CHANGE - pin", SESSIOND_CONFIRM_VERB_CHANGE, 0, 0U, SESSIOND_CHANGE_PIN, SESSIOND_ORIGIN_PERSON, 0U, 0U, 0);
	expect_line("CHANGE stale secure-pin", SESSIOND_CONFIRM_VERB_CHANGE, 0, 0U, SESSIOND_CHANGE_SECURE_PIN,
	    SESSIOND_ORIGIN_STALE, 0U, 0U, 0);
	expect_line("CHANGE other-program secure-pin-changed", SESSIOND_CONFIRM_VERB_CHANGE, 0, 0U,
	    SESSIOND_CHANGE_SECURE_PIN_CHANGED, SESSIOND_ORIGIN_OTHER_PROGRAM, 0U, 0U, 0);
	expect_line("CHANGE CANCEL", SESSIOND_CONFIRM_VERB_CANCEL, 0, 0U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 0U, 0U, 0);

	/* The answers to ASK, and to NEED. */
	expect_line("CONFIRM 7 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 7U,
	    SESSIOND_CONFIRM_PIN, 0);
	expect_line("CONFIRM 7 password", SESSIOND_CONFIRM_VERB_CONFIRM, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 7U,
	    SESSIOND_CONFIRM_PASSWORD, 0);
	expect_line("CONFIRM 7 recovery", SESSIOND_CONFIRM_VERB_CONFIRM, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 7U,
	    SESSIOND_CONFIRM_RECOVERY, 0);
	expect_line("CONFIRM 1 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 1U,
	    SESSIOND_CONFIRM_PIN, 0);
	expect_line("CONFIRM 4294967295 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON,
	    4294967295U, SESSIOND_CONFIRM_PIN, 0);
	expect_line("GIVE 7 pin", SESSIOND_CONFIRM_VERB_GIVE, 0, 1U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 7U, 0U, 0);
	expect_line("GIVE 7 account", SESSIOND_CONFIRM_VERB_GIVE, 0, 2U, SESSIOND_CHANGE_NONE, SESSIOND_ORIGIN_PERSON, 7U, 0U, 1);

	/* A CONFIRM that cannot be carried out still has its secret line. */
	expect_broken("CONFIRM 0 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 4294967296 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 99999999999999999999 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 07 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM +7 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM -7 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 7x pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 7 fido2", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 7", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 7 pin x", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM  7 pin", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);
	expect_broken("CONFIRM 7 pin ", SESSIOND_CONFIRM_VERB_CONFIRM, 1U);

	/* A GIVE that cannot be carried out: two lines when account is where it goes. */
	expect_broken("GIVE x account", SESSIOND_CONFIRM_VERB_GIVE, 2U);
	expect_broken("GIVE 7 account x", SESSIOND_CONFIRM_VERB_GIVE, 2U);
	expect_broken("GIVE 0 account", SESSIOND_CONFIRM_VERB_GIVE, 2U);
	expect_broken("GIVE 7 account ", SESSIOND_CONFIRM_VERB_GIVE, 2U);
	expect_broken("GIVE  7 account", SESSIOND_CONFIRM_VERB_GIVE, 2U);
	expect_broken("GIVE x pin", SESSIOND_CONFIRM_VERB_GIVE, 1U);
	expect_broken("GIVE 7 password", SESSIOND_CONFIRM_VERB_GIVE, 1U);
	expect_broken("GIVE 7", SESSIOND_CONFIRM_VERB_GIVE, 1U);
	expect_broken("GIVE", SESSIOND_CONFIRM_VERB_GIVE, 1U);

	/* A CHANGE that cannot be carried out, and a cancel with more. */
	expect_broken("CHANGE", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE - x", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE x pin", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE - pin x", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE  - pin", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE - pin ", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE ", SESSIOND_CONFIRM_VERB_CHANGE, 0U);
	expect_broken("CHANGE CANCEL x", SESSIOND_CONFIRM_VERB_CANCEL, 0U);
	expect_broken("CHANGE CANCEL ", SESSIOND_CONFIRM_VERB_CANCEL, 0U);

	/* Lines of others: the key's cancel, the unlock, words that only begin alike. */
	expect_other("CANCEL");
	expect_other("UNLOCK pin");
	expect_other("CHANGED - pin");
	expect_other("CONFIRMED 7 pin");
	expect_other("GIVEN 7 pin");
	expect_other(" CHANGE - pin");
	expect_other("");
}

/* How long a sign-in or an unlock is recent, and whom a change asks. */
static void
test_recent(
	void)
{
	long long now;

	now = 1000000LL;
	expect(sessiond_confirm_recent(now, 0LL) == 0, "never signed in");
	expect(sessiond_confirm_recent(now, -1LL) == 0, "a time before the clock");
	expect(sessiond_confirm_recent(now, now + 1LL) == 0, "a time to come");
	expect(sessiond_confirm_recent(now, now) == 1, "this very moment");
	expect(sessiond_confirm_recent(now, now - 299999LL) == 1, "just inside five minutes");
	expect(sessiond_confirm_recent(now, now - 300000LL) == 0, "five minutes ago");
	expect(sessiond_confirm_recent(100LL, 1LL) == 1, "the clock's first moments");

	/* Only the person's own change, just after, asks nothing. */
	expect(sessiond_confirm_wanted(SESSIOND_ORIGIN_PERSON, now, now - 1000LL) == 0, "the person, just after");
	expect(sessiond_confirm_wanted(SESSIOND_ORIGIN_PERSON, now, now - 300000LL) == 1, "the person, later");
	expect(sessiond_confirm_wanted(SESSIOND_ORIGIN_PERSON, now, 0LL) == 1, "the person, never signed in");
	expect(sessiond_confirm_wanted(SESSIOND_ORIGIN_STALE, now, now - 1000LL) == 1, "nobody pressed anything");
	expect(sessiond_confirm_wanted(SESSIOND_ORIGIN_OTHER_PROGRAM, now, now - 1000LL) == 1, "another program");
}

/* The ways to confirm, and their list. */
static void
test_styles(
	void)
{
	expect_styles("pin password", 1, SESSIOND_CONFIRM_PIN | SESSIOND_CONFIRM_PASSWORD);
	expect_styles("password fido2", 1, SESSIOND_CONFIRM_PASSWORD);
	expect_styles("fido2", 1, SESSIOND_CONFIRM_PASSWORD);
	expect_styles("", 1, SESSIOND_CONFIRM_PASSWORD);
	expect_styles("fido2", 0, SESSIOND_CONFIRM_RECOVERY);
	expect_styles("", 0, SESSIOND_CONFIRM_RECOVERY);
	expect_styles("pin", 0, SESSIOND_CONFIRM_PIN);
	expect_styles("recovery", 0, SESSIOND_CONFIRM_RECOVERY);
	expect_styles("card pin other", 1, SESSIOND_CONFIRM_PIN);
	expect_styles("pinx passwords", 1, SESSIOND_CONFIRM_PASSWORD);

	/* The order: the PIN, the password, the recovery code. */
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, SESSIOND_CONFIRM_STYLES_TEXT, "pin password");
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN | SESSIOND_CONFIRM_RECOVERY, SESSIOND_CONFIRM_STYLES_TEXT,
	    "pin password recovery");
	expect_text(SESSIOND_CONFIRM_RECOVERY, SESSIOND_CONFIRM_STYLES_TEXT, "recovery");
	expect_text(0U, SESSIOND_CONFIRM_STYLES_TEXT, "");

	/* A small buffer holds whole words only. */
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, 13U, "pin password");
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, 12U, "pin");
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, 4U, "pin");
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, 3U, "");
	expect_text(SESSIOND_CONFIRM_PASSWORD | SESSIOND_CONFIRM_PIN, 1U, "");
}

/* Runs every check. */
int
main(
	void)
{
	char untouched;
	size_t length;

	test_lines();
	test_recent();
	test_styles();

	/* No room at all writes nothing. */
	untouched = '#';
	length = sessiond_confirm_styles_text(SESSIOND_CONFIRM_PIN, &untouched, 0U);
	expect(length == 0U && untouched == '#', "a buffer of no size");

	if (failures != 0U) {
		printf("sessiond-confirm-rules-host-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("sessiond-confirm-rules-host-test: PASS\n");
	return 0;
}
