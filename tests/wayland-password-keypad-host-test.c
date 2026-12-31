/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the password's keypad on the login screen and the lock
 * screen, with the real greeter.c and lock-keypad.c: it shows under a touch
 * screen without a keyboard and after a finger on the field, never for who
 * types on a keyboard; every printable character can be typed on it and
 * sent; and it lies inside the card, clear of the field and of what is
 * under it, on small and narrow outputs too.
 *
 * The faked session manager and compositor are the ones of
 * wayland-power-failed-host-test.c, whose checks are not run here.
 *
 * Built and run by wayland-password-keypad-host-test.sh.
 */

#define main power_failed_main
#include "wayland-power-failed-host-test.c"
#undef main

/* wl_seat's capability bits. */
#define PAD_POINTER	1U
#define PAD_KEYBOARD	2U
#define PAD_TOUCH	4U

/* Readies a screen whose field takes the password, with the seat's capabilities and nothing touched yet. */
static void
pad_ready(
	const int32_t *size,
	unsigned users,
	unsigned locked,
	unsigned capabilities)
{
	test_face(size, users, locked, KL_BACKEND_STYLE_PASSWORD);
	(void)kwl_greeter_key(&test_server, KEY_LEFTSHIFT, 1U);
	test_server.capabilities = capabilities;
	greeter_styles_reset();
	greeter_styles_wanted = 0U;
	greeter_styles = test_styles;
}

/* How many keys the keypad shows now (0: none). */
static size_t
pad_keys(
	void)
{
	struct greeter_layout layout;

	greeter_layout(&test_server, &layout);
	return layout.key_count;
}

/* Presses the field, with a finger (which hides the pointer) or a mouse. */
static void
pad_press_field(
	unsigned finger)
{
	struct greeter_layout layout;

	greeter_layout(&test_server, &layout);
	test_server.pointer_unmoved = finger;
	test_tap(layout.field);
}

/* Taps the shown key that does action (and types character). Returns 1 when the face has it. */
static int
pad_tap(
	enum kwl_keypad_action action,
	char character)
{
	struct greeter_layout layout;
	size_t index;

	greeter_layout(&test_server, &layout);
	for (index = 0U; index < layout.key_count; index++) {
		if (layout.keys[index].action != action || layout.keys[index].character != character)
			continue;
		test_tap(layout.keys[index].rect);
		return 1;
	}
	return 0;
}

/* Types one character on the keypad from whatever face shows. Returns 1 when the field got it. */
static int
pad_type(
	char character)
{
	static const enum kwl_keypad_action turns[] = {
		KWL_KEYPAD_DIGITS, KWL_KEYPAD_LETTERS, KWL_KEYPAD_SYMBOLS, KWL_KEYPAD_MORE
	};
	unsigned before;
	unsigned turn;
	char shown;
	int tapped;

	/* A capital is the letter after Shift. */
	before = greeter_password_length;
	shown = character;
	if (character >= 'A' && character <= 'Z')
		shown = (char)(character - 'A' + 'a');

	/* The faces in turn, until one has it. */
	for (turn = 0U; turn < sizeof(turns) / sizeof(turns[0]); turn++) {
		(void)pad_tap(turns[turn], '\0');
		if (shown != character && turns[turn] == KWL_KEYPAD_LETTERS)
			(void)pad_tap(KWL_KEYPAD_SHIFT, '\0');
		tapped = pad_tap(KWL_KEYPAD_CHARACTER, shown);
		if (tapped)
			return greeter_password_length == before + 1U && greeter_password[before] == character;
	}
	return 0;
}

/* When the keypad shows. */
static void
pad_shows(
	unsigned locked)
{
	static const int32_t size[2] = { 1280, 800 };

	/* A keyboard, with a mouse: none, also after a click on the field. */
	pad_ready(size, 1U, locked, PAD_POINTER | PAD_KEYBOARD);
	test_check(pad_keys() == 0U, "shows: none with a keyboard");
	pad_press_field(0U);
	test_check(pad_keys() == 0U, "shows: none after a click with a keyboard");

	/* Before any device is found: none. */
	pad_ready(size, 1U, locked, 0U);
	test_check(pad_keys() == 0U, "shows: none without any device");

	/* A mouse alone: after a click on the field. */
	pad_ready(size, 1U, locked, PAD_POINTER);
	test_check(pad_keys() == 0U, "shows: none with a mouse alone");
	pad_press_field(0U);
	test_check(pad_keys() != 0U, "shows: a click asks for it without a keyboard");

	/* A tablet: at once, and gone while a keyboard is there. */
	pad_ready(size, 1U, locked, PAD_POINTER | PAD_TOUCH);
	test_check(pad_keys() != 0U, "shows: at once with a touch screen and no keyboard");
	test_server.capabilities |= PAD_KEYBOARD;
	test_check(pad_keys() == 0U, "shows: goes when a keyboard comes");

	/* A keyboard and a touch screen: after a finger on the field, until a key. */
	pad_ready(size, 1U, locked, PAD_POINTER | PAD_KEYBOARD | PAD_TOUCH);
	test_check(pad_keys() == 0U, "shows: none before a finger with a keyboard");
	pad_press_field(1U);
	test_check(pad_keys() != 0U, "shows: a finger on the field asks for it");
	(void)kwl_greeter_key(&test_server, KEY_A, 1U);
	test_check(pad_keys() == 0U && greeter_password_length != 0U, "shows: a key types and takes it away");
}

/* Every printable character, Backspace and OK. */
static void
pad_types(
	unsigned locked)
{
	static const int32_t size[2] = { 1280, 800 };
	char what[64];
	int character;
	int typed;

	/* The password's keypad starts on the letters. */
	pad_ready(size, 1U, locked, PAD_TOUCH);
	typed = pad_tap(KWL_KEYPAD_CHARACTER, 'q');
	test_check(typed && greeter_password_length == 1U, "types: starts on the letters");
	(void)pad_tap(KWL_KEYPAD_BACKSPACE, '\0');
	test_check(greeter_password_length == 0U, "types: Backspace erases");

	/* All of ASCII's. */
	for (character = ' '; character <= '~'; character++) {
		typed = pad_type((char)character);
		snprintf(what, sizeof(what), "types: character 0x%02x", (unsigned)character);
		test_check(typed, what);
	}
	test_check(greeter_password_length == '~' - ' ' + 1U, "types: all of them are in the field");

	/* OK sends them; the login screen asks the manager. */
	if (locked)
		return;
	(void)pad_tap(KWL_KEYPAD_LETTERS, '\0');
	(void)pad_tap(KWL_KEYPAD_ENTER, '\0');
	test_check(test_auths == 1U && greeter_waiting && greeter_password_length == 0U, "types: OK sends the password and erases it");
}

/* Whether two rectangles have a point in common. */
static int
pad_meet(
	const int32_t *one,
	const int32_t *other)
{
	return one[0] < other[0] + other[2] && other[0] < one[0] + one[2] &&
	    one[1] < other[1] + other[3] && other[1] < one[1] + one[3];
}

/* Whether a rectangle is inside another. */
static int
pad_inside(
	const int32_t *inner,
	const int32_t *outer)
{
	return inner[0] >= outer[0] && inner[1] >= outer[1] &&
	    inner[0] + inner[2] <= outer[0] + outer[2] && inner[1] + inner[3] <= outer[1] + outer[3];
}

/* The places, on each size, with one user and two, on each face. */
static void
pad_places(
	unsigned locked)
{
	static const int32_t sizes[][2] = {
		{ 800, 480 }, { 640, 480 }, { 480, 480 }, { 640, 360 }, { 640, 400 }, { 1024, 600 }, { 800, 600 }, { 1280, 800 },
		{ 1366, 768 }, { 1920, 1080 }, { 412, 853 }, { 360, 640 }, { 800, 1280 }, { 512, 300 }
	};
	static const enum kwl_keypad_face faces[] = {
		KWL_KEYPAD_FACE_DIGITS, KWL_KEYPAD_FACE_LETTERS, KWL_KEYPAD_FACE_SYMBOLS, KWL_KEYPAD_FACE_MORE
	};
	struct greeter_layout layout;
	int32_t screen[4];
	char what[96];
	unsigned size;
	unsigned users;
	unsigned face;
	unsigned style;
	size_t key;
	int good;

	for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
		for (users = 1U; users <= 2U - locked; users++) {
			for (face = 0U; face < 4U; face++) {
				pad_ready(sizes[size], users, locked, PAD_TOUCH);
				greeter_keypad.face = faces[face];
				greeter_layout(&test_server, &layout);
				screen[0] = 0;
				screen[1] = 0;
				screen[2] = sizes[size][0];
				screen[3] = sizes[size][1];

				/* The card is on the screen and holds the field and every key, which meet nothing that is pressed. */
				good = layout.key_count != 0U && pad_inside(layout.card, screen) && pad_inside(layout.field, layout.card);
				for (key = 0U; key < layout.key_count; key++) {
					good = good && layout.keys[key].rect[2] > 0 && pad_inside(layout.keys[key].rect, layout.card) &&
					    !pad_meet(layout.keys[key].rect, layout.field) && !pad_meet(layout.keys[key].rect, layout.login);
					for (style = 0U; style < layout.style_count; style++)
						good = good && !pad_meet(layout.keys[key].rect, layout.styles[style]);
				}
				snprintf(what, sizeof(what), "places: %dx%d, %u users, face %u, locked %u", (int)screen[2], (int)screen[3], users, face, locked);
				test_check(good, what);
			}
		}
	}
}

int
main(
	void)
{
	unsigned locked;

	/* The login screen, then the lock screen. */
	for (locked = 0U; locked < 2U; locked++) {
		pad_shows(locked);
		pad_types(locked);
		pad_places(locked);
	}

	/* The count, and failure when a check failed. */
	printf("wayland-password-keypad-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
