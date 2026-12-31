/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the recovery code on the login and lock screens
 * (userland/desktop/wayland/greeter.c): the ways offered to an account
 * without a password, the field that takes the code, and what the screens
 * say after a refusal of the code or of the PIN.
 *
 * sessiond's answers, the drawing and the translation are faked; the state
 * of the screen, what it draws and what it asks are looked at.  The security
 * key's mode, the keypad's faces and the words of the PIN are the real ones.
 *
 * Built and run by wayland-greeter-recovery-host-test.sh.
 */

#include "userland/desktop/wayland/greeter.c"

#include <stdio.h>
#include <string.h>

/* The most texts one drawing keeps, and their longest. */
#define TEST_TEXTS	32U
#define TEST_TEXT	256U

/* A character of the fake font is this wide, and the card's column limit is column[1] + 16. */
#define TEST_ADVANCE	8
#define TEST_LIMIT	328

/* The code the tests type (its hyphens, spaces and small letters go as they are). */
#define TEST_CODE	"abcd-1234 efgh-5678"

/* The server drawn into. */
static struct kwl_server test_server;

/* What sessiond says: the styles, and the reason of a refusal. */
static unsigned test_styles;
static const char *test_reason = "";

/* The last secret asked, its style, and how many were. */
static unsigned test_asked;
static unsigned test_asked_style;
static char test_asked_secret[GREETER_PASSWORD];

/* The texts of the last drawing, their widths, and the dots. */
static char test_texts[TEST_TEXTS][TEST_TEXT];
static unsigned test_text_count;
static unsigned test_too_wide;
static unsigned test_dots;

/* The failures and the checks made. */
static unsigned test_failures;
static unsigned test_checks;

static void test_check(int passed, const char *what);
static void test_screen(unsigned styles);
static void test_draw(struct greeter_layout *layout);
static int test_drawn(const char *text);
static int test_row(const char *first, const char *second, const char *third, unsigned count);
static int test_message(const char *expected);
static void test_type(const char *text);
static void test_refuse(const char *reason);
static void test_keep(const char *text);
static void test_offered(void);
static void test_typed(void);
static void test_wrong(void);
static void test_waiting(void);
static void test_lost(void);
static void test_alone(void);
static void test_password(void);
static void test_key_gone(void);

/* Runs the screens' cases. */
int
main(
	void)
{
	/* The card of one user, on the login screen. */
	test_server.glass = 1;
	test_server.greeter = 1;
	greeter_user_count = 1U;
	greeter_selected = 0U;
	snprintf(greeter_users[0].name, sizeof(greeter_users[0].name), "%s", "user");
	snprintf(greeter_users[0].shown, sizeof(greeter_users[0].shown), "%s", "User");

	/* The cases. */
	test_offered();
	test_typed();
	test_wrong();
	test_waiting();
	test_lost();
	test_alone();
	test_password();
	test_key_gone();

	/* The result. */
	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* An account without a password: the recovery code stands where the password does, and the PIN is taken first. */
static void
test_offered(
	void)
{
	struct greeter_layout layout;
	int row;

	/* The PIN, the Secure PIN and a security key with the recovery code. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN | KL_BACKEND_STYLE_KEY);
	test_draw(&layout);
	row = test_row("Recovery code", "Secure PIN", "Security Key", 3U);
	test_check(row, "row: Recovery code, Secure PIN, Security Key");
	test_check(greeter_style == KL_BACKEND_STYLE_PIN, "the PIN first");
	test_check(test_drawn("Secure PIN"), "the PIN's hint");

	/* The next style after the recovery code is the PIN, after the key the recovery code. */
	greeter_style_choose(&test_server, KL_BACKEND_STYLE_RECOVERY);
	test_check(greeter_next_style() == KL_BACKEND_STYLE_PIN, "after the recovery code the PIN");
	greeter_style = KL_BACKEND_STYLE_KEY;
	test_check(greeter_next_style() == KL_BACKEND_STYLE_RECOVERY, "after the key the recovery code");

	/* A password and a recovery code together leave three places: the password stays. */
	test_screen(KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY);
	test_draw(&layout);
	row = test_row("Password", "PIN", "Security Key", 3U);
	test_check(row, "the password stays over the recovery code");
}

/* The recovery code is typed as it is and sent as it is. */
static void
test_typed(
	void)
{
	struct greeter_layout layout;
	int same;

	/* The code chosen: its hint, the letters on the keypad, nothing typed. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN);
	greeter_style_choose(&test_server, KL_BACKEND_STYLE_RECOVERY);
	test_draw(&layout);
	test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the recovery code chosen");
	test_check(test_drawn("Recovery code"), "the recovery code's hint");
	test_check(greeter_keypad.face == KWL_KEYPAD_FACE_LETTERS, "letters on the keypad");

	/* An empty code is not sent. */
	test_asked = 0U;
	greeter_submit(&test_server);
	test_check(test_asked == 0U, "an empty code is not sent");

	/* Typed, drawn as dots only. */
	test_type(TEST_CODE);
	test_draw(&layout);
	test_check(greeter_password_length == strlen(TEST_CODE), "every character of the code kept");
	test_check(test_dots == strlen(TEST_CODE) || test_dots == (unsigned)((layout.field[2] - 32) / 16), "drawn as dots");
	test_check(!test_drawn(TEST_CODE), "the code is not drawn");

	/* Sent as typed, with the recovery code's style. */
	greeter_submit(&test_server);
	same = strcmp(test_asked_secret, TEST_CODE);
	test_check(test_asked == 1U && same == 0, "the code sent as typed");
	test_check(test_asked_style == KL_BACKEND_STYLE_RECOVERY, "the recovery code's style");
	test_check(greeter_password_length == 0U, "nothing typed is kept");

	/* The right code logs in as any secret does. */
	greeter_answered(&test_server, 0);
	test_check(greeter_starting == 1U, "the right code starts the session");
	greeter_starting = 0U;
}

/* A wrong code is said, and the field stays the code's. */
static void
test_wrong(
	void)
{
	struct greeter_layout layout;
	int said;

	/* The code tried and refused. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN);
	greeter_style_choose(&test_server, KL_BACKEND_STYLE_RECOVERY);
	test_type(TEST_CODE);
	greeter_submit(&test_server);
	test_refuse("bad-secret");
	test_draw(&layout);
	said = test_message("That recovery code is wrong. Try again.");
	test_check(said, "a wrong code is said");
	test_check(test_too_wide == 0U, "the words of a wrong code are not cut");
	test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the field stays the code's");
}

/* Too many wrong PINs: the wait is said, and the PIN stays offered. */
static void
test_waiting(
	void)
{
	struct greeter_layout layout;
	int said;
	int row;

	/* The PIN tried and held off. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN);
	test_type("123456");
	greeter_submit(&test_server);
	test_refuse("pin-wait");
	test_draw(&layout);
	said = test_message("Too many wrong PINs. Try again in 5 minutes.");
	test_check(said, "the wait is said");
	test_check(test_too_wide == 0U, "the words of the wait are not cut");
	test_check(greeter_style == KL_BACKEND_STYLE_PIN, "the field stays the PIN's");
	row = test_row("Recovery code", "Secure PIN", NULL, 2U);
	test_check(row, "the row does not change");
	test_check(greeter_styles_wanted == 0U, "the styles are not asked again");
}

/* A Secure PIN the chip cannot check goes, and the recovery code takes its place. */
static void
test_lost(
	void)
{
	static const char *const reasons[] = { "chip-gone", "device" };
	struct greeter_layout layout;
	unsigned index;
	int said;
	int row;

	/* Each reason that loses the PIN. */
	for (index = 0U; index < sizeof(reasons) / sizeof(reasons[0]); index++) {
		test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN | KL_BACKEND_STYLE_KEY);
		test_type("123456");
		greeter_submit(&test_server);
		test_refuse(reasons[index]);
		test_draw(&layout);
		said = test_message("The Secure PIN cannot be used now. Use your recovery code.");
		test_check(said, "the lost PIN names the recovery code");
		test_check(test_too_wide == 0U, "the words of a lost PIN are not cut");
		test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the field is the recovery code's");
		test_check((greeter_styles & KL_BACKEND_STYLE_PIN) == 0U, "the PIN is gone");
		test_check(test_drawn("Recovery code"), "the recovery code's hint after the PIN");
		row = test_row("Recovery code", "Security Key", NULL, 2U);
		test_check(row, "the row without the PIN");
	}

	/* The PIN and the recovery code only: the field alone is left. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN);
	test_type("123456");
	greeter_submit(&test_server);
	test_refuse("chip-gone");
	test_draw(&layout);
	test_check(greeter_styles == KL_BACKEND_STYLE_RECOVERY && layout.style_count == 0U, "no row once the PIN is gone");
	test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the recovery code is left");
}

/* The recovery code alone: the field alone, with no row and no link. */
static void
test_alone(
	void)
{
	struct greeter_layout layout;

	/* The one way there is. */
	test_screen(KL_BACKEND_STYLE_RECOVERY);
	test_draw(&layout);
	test_check(layout.style_count == 0U, "no row");
	test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the field takes the recovery code");
	test_check(test_drawn("Recovery code"), "the recovery code's hint alone");
	test_check(!test_drawn("Use your password") && !test_drawn("Use your recovery code"), "no link");
}

/* An account with a password is as it was. */
static void
test_password(
	void)
{
	struct greeter_layout layout;
	int said;
	int row;

	/* The row and the PIN first. */
	test_screen(KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_KEY);
	test_draw(&layout);
	row = test_row("Password", "PIN", "Security Key", 3U);
	test_check(row, "row: Password, PIN, Security Key");
	test_check(greeter_style == KL_BACKEND_STYLE_PIN, "the PIN first with a password");

	/* A lost PIN leaves the password. */
	test_type("123456");
	greeter_submit(&test_server);
	test_refuse("chip-gone");
	said = test_message("The Secure PIN cannot be used now. Use your password.");
	test_check(said, "a lost PIN names the password");
	test_check(greeter_style == KL_BACKEND_STYLE_PASSWORD, "the field is the password's");

	/* A wrong password, and an empty one still goes. */
	test_type("secret");
	greeter_submit(&test_server);
	test_refuse("bad-secret");
	said = test_message("Wrong password. Try again.");
	test_check(said, "a wrong password is said");
	test_asked = 0U;
	greeter_submit(&test_server);
	test_check(test_asked == 1U, "an empty password goes");
	greeter_waiting = 0U;
}

/* The security key that went gives the field back to what stands in the password's place. */
static void
test_key_gone(
	void)
{
	/* An account without a password. */
	test_screen(KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_KEY);
	greeter_key.step = KWL_KEY_PIN;
	greeter_key.owner_asked = 1U;
	greeter_style = KL_BACKEND_STYLE_KEY;
	greeter_key_owner_taken(&test_server, 0);
	test_check(greeter_style == KL_BACKEND_STYLE_RECOVERY, "the key gone: the recovery code");

	/* An account with a password. */
	test_screen(KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_KEY);
	greeter_key.step = KWL_KEY_PIN;
	greeter_key.owner_asked = 1U;
	greeter_style = KL_BACKEND_STYLE_KEY;
	greeter_key_owner_taken(&test_server, 0);
	test_check(greeter_style == KL_BACKEND_STYLE_PASSWORD, "the key gone: the password");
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
		printf("FAIL %s: style %u styles %u message \"%s\"\n", what, greeter_style, greeter_styles, greeter_message);
	}
}

/* Starts the screen afresh and takes sessiond's styles for it. */
static void
test_screen(
	unsigned styles)
{
	greeter_erase();
	greeter_message[0] = '\0';
	greeter_waiting = 0U;
	greeter_starting = 0U;
	kwl_key_reset(&greeter_key, 0U);
	greeter_styles_reset();
	greeter_styles_wanted = 0U;
	test_styles = styles;
	greeter_styles_take(&test_server);
}

/* Lays the card's parts out and draws them, keeping the texts. */
static void
test_draw(
	struct greeter_layout *layout)
{
	/* A card of one user. */
	memset(layout, 0, sizeof(*layout));
	layout->card[2] = 380;
	layout->card[3] = 420;
	layout->column[1] = TEST_LIMIT - 16;
	layout->field[2] = 250;
	layout->field[3] = 44;
	layout->login[0] = 258;
	layout->login[2] = 52;
	layout->link[2] = 330;
	layout->link[3] = GREETER_STYLE_HEIGHT;
	layout->message_most = GREETER_MESSAGE_LINES;

	/* The row of styles, and the card. */
	greeter_layout_styles(&test_server, layout);
	test_text_count = 0U;
	test_too_wide = 0U;
	test_dots = 0U;
	greeter_draw_card(&test_server, NULL, layout);
}

/* Tells whether a text was drawn. */
static int
test_drawn(
	const char *text)
{
	unsigned index;
	int same;

	/* Each text drawn. */
	for (index = 0U; index < test_text_count; index++) {
		same = strcmp(test_texts[index], text);
		if (same == 0)
			return 1;
	}

	/* Not drawn. */
	return 0;
}

/* Tells whether the row offers count styles with these names, in this order. */
static int
test_row(
	const char *first,
	const char *second,
	const char *third,
	unsigned count)
{
	struct greeter_layout layout;
	const char *names[GREETER_STYLES];
	const char *label;
	unsigned index;
	int same;

	/* The row as it is laid out now. */
	memset(&layout, 0, sizeof(layout));
	layout.link[2] = 330;
	greeter_layout_styles(&test_server, &layout);
	if (layout.style_count != count)
		return 0;

	/* Each name in its place. */
	names[0] = first;
	names[1] = second;
	names[2] = third;
	for (index = 0U; index < count; index++) {
		label = "Password";
		if (layout.style_bits[index] == KL_BACKEND_STYLE_RECOVERY)
			label = "Recovery code";
		if (layout.style_bits[index] == KL_BACKEND_STYLE_PIN)
			label = greeter_pin_name();
		if (layout.style_bits[index] == KL_BACKEND_STYLE_KEY)
			label = "Security Key";
		same = strcmp(label, names[index]);
		if (same != 0)
			return 0;
	}

	/* The row is as asked. */
	return 1;
}

/* Tells whether the message under the field is this one, whether it starts on a line of its own or not. */
static int
test_message(
	const char *expected)
{
	const char *message;
	int same;

	/* The leading new line only asks for wrapping. */
	message = greeter_message;
	if (message[0] == '\n')
		message++;
	same = strcmp(message, expected);
	if (same != 0)
		return 0;
	return 1;
}

/* Types each character of a text into the field. */
static void
test_type(
	const char *text)
{
	size_t index;

	for (index = 0U; text[index] != '\0'; index++)
		greeter_type_character(&test_server, text[index]);
}

/* sessiond refuses the secret sent, with a reason. */
static void
test_refuse(
	const char *reason)
{
	test_reason = reason;
	greeter_answered(&test_server, EACCES);
}

/* Keeps a text drawn, and notes one wider than the column. */
static void
test_keep(
	const char *text)
{
	if ((int)strlen(text) * TEST_ADVANCE > TEST_LIMIT)
		test_too_wide++;
	if (test_text_count >= TEST_TEXTS)
		return;
	snprintf(test_texts[test_text_count], sizeof(test_texts[0]), "%s", text);
	test_text_count++;
}

/* The text is as it is. */
const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

/* sessiond's styles. */
unsigned
kl_backend_session_styles_get(
	const struct kl_backend *backend)
{
	(void)backend;
	return test_styles;
}

/* The word of a refusal. */
const char *
kl_backend_session_reason(
	const struct kl_backend *backend)
{
	(void)backend;
	return test_reason;
}

/* A login's secret is kept for the checks. */
int
kl_backend_session_authenticate(
	struct kl_backend *backend,
	const char *user,
	unsigned style,
	const char *secret)
{
	(void)backend;
	(void)user;
	test_asked++;
	test_asked_style = style;
	snprintf(test_asked_secret, sizeof(test_asked_secret), "%s", secret);
	return 0;
}

/* KEYOWNER's answer: no key is plugged in any more. */
void
kl_backend_session_key_owner_get(
	const struct kl_backend *backend,
	struct kl_backend_key_owner *owner)
{
	(void)backend;
	memset(owner, 0, sizeof(*owner));
	snprintf(owner->reason, sizeof(owner->reason), "%s", "no-key");
}

/* The clock does not move. */
uint64_t
kwl_milliseconds(
	void)
{
	return 1000U;
}

/* A shape is not looked at. */
void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	memset(shape, 0, sizeof(*shape));
}

void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
}

/* The field's dots are counted. */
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
	(void)radius;
	(void)color;
	if (width == 10.0f && height == 10.0f)
		test_dots++;
}

/* A character of the fake font is TEST_ADVANCE wide. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return TEST_ADVANCE * (int32_t)strlen(text);
}

void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)limit;
	(void)color;
	test_keep(text);
}

void
glass_draw_text_middle(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)limit;
	(void)color;
	test_keep(text);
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
	unsigned previous)
{
	(void)server;
	(void)previous;
}

void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
kwl_keypad_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_keypad *pad,
	const struct kwl_keypad_key *keys,
	size_t count,
	float opacity)
{
	(void)server;
	(void)command;
	(void)pad;
	(void)keys;
	(void)count;
	(void)opacity;
}
