/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the keymap reader (userland/desktop/keymap/keymap-read.c).
 *
 * The texts it reads are the ones the compositor's keymap.c builds for its
 * six layouts.  The expectations are written by hand for the keys that tell
 * the layouts apart, and every key is also compared with libxkbcommon when
 * the host has the library.
 */

#include "userland/desktop/keymap/keymap-read.h"
#include "userland/desktop/wayland/keymap.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The evdev codes the hand-written cases name. */
#define TEST_KEY_SHIFT		42U
#define TEST_KEY_RETURN		28U
#define TEST_KEY_LEFT		105U
#define TEST_KEY_SPACE		57U
#define TEST_KEY_E		18U
#define TEST_KEY_T		20U
#define TEST_KEY_APOSTROPHE	40U
#define TEST_KEY_GRAVE		41U

/* A run of keys of the US layout with the characters they type without and with Shift. */
struct test_row {
	uint32_t first;
	const char *plain;
	const char *shifted;
};

/* One key of one layout under some modifiers, and what kmr_character must report. */
struct test_case {
	int layout;
	uint32_t key;
	uint32_t modifiers;
	uint32_t character;
};

/* The functions of libxkbcommon the comparison uses. */
struct test_xkb {
	void *(*context_new)(int flags);
	void (*context_unref)(void *context);
	void *(*keymap_new_from_string)(void *context, const char *text, int format, int flags);
	void (*keymap_unref)(void *keymap);
	void *(*state_new)(void *keymap);
	void (*state_unref)(void *state);
	int (*state_update_mask)(void *state, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t depressed_layout, uint32_t latched_layout, uint32_t locked_layout);
	int (*state_key_get_utf8)(void *state, uint32_t key, char *buffer, size_t size);
	uint32_t (*state_key_get_one_sym)(void *state, uint32_t key);
};

/* The names of the six layouts, in the compositor's order. */
static const char *const test_layout_names[KWL_KEYMAP_LAYOUT_COUNT] = {
	"us", "us-intl", "fr", "es", "de", "jis"
};

/* How many checks failed. */
static unsigned test_failures;

int __real_mkstemp(char *template);
int __wrap_mkstemp(char *template);

static void test_check(int passed, const char *what);
static int test_load(struct kmr_keymap *keymap, int layout);
static void test_us(void);
static void test_layouts(void);
static void test_xkbcommon(void);
static unsigned test_xkbcommon_layout(const struct test_xkb *xkb, void *context, int layout);
static void test_dead(void);
static void test_typed(const struct kmr_keymap *keymap, struct kmr_pending *pending, uint32_t key, uint32_t modifiers, const char *expected, const char *what);
static void test_find(void);
static void test_broken(void);
static void test_refused(const struct kmr_keymap *before, const char *text, size_t length, const char *what);

/* Runs every check; the argument is the directory the keymap's files are made in. */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The compositor's temporary file is made where the test runs. */
	if (argc < 2)
		return 1;
	error = chdir(argv[1]);
	if (error != 0)
		return 1;

	/* The checks. */
	test_us();
	test_layouts();
	test_xkbcommon();
	test_dead();
	test_find();
	test_broken();

	/* Any failure fails the run. */
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes the compositor's temporary file in the working directory, not in the system's. */
int
__wrap_mkstemp(
	char *template)
{
	int descriptor;

	/* A shorter name than the one given, so it fits. */
	strcpy(template, "keymap-XXXXXX");
	descriptor = __real_mkstemp(template);

	/* Succeeded or failed as mkstemp says. */
	return descriptor;
}

/* Reports one check. */
static void
test_check(
	int passed,
	const char *what)
{
	if (passed) {
		printf("ok: %s\n", what);
	} else {
		printf("FAIL: %s\n", what);
		test_failures++;
	}
}

/* Reads a layout's text, as the compositor builds it, into a keymap. */
static int
test_load(
	struct kmr_keymap *keymap,
	int layout)
{
	const char *text;
	int error;

	/* The compositor builds the text. */
	error = kwl_keymap_set_layout(layout);
	if (error != 0)
		return error;
	text = kwl_keymap_text();

	/* The reader reads it, with its end. */
	error = kmr_read(keymap, text, strlen(text) + 1U);
	if (error != 0)
		return error;

	/* Succeeded: the keymap holds the layout. */
	return 0;
}

/* Every printable key of the US layout, with and without Shift. */
static void
test_us(void)
{
	static const struct test_row rows[] = {
		{2U, "1234567890-=", "!@#$%^&*()_+"},
		{16U, "qwertyuiop[]", "QWERTYUIOP{}"},
		{30U, "asdfghjkl;'", "ASDFGHJKL:\""},
		{41U, "`", "~"},
		{43U, "\\", "|"},
		{44U, "zxcvbnm,./", "ZXCVBNM<>?"}
	};
	struct kmr_keymap keymap;
	uint32_t key;
	uint32_t plain;
	uint32_t shifted;
	unsigned keys;
	unsigned wrong;
	size_t row;
	size_t i;
	int error;

	error = test_load(&keymap, KWL_KEYMAP_LAYOUT_US);
	test_check(error == 0, "T1 us is read");

	/* Each run of keys, one key at a time. */
	keys = 0U;
	wrong = 0U;
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (i = 0; rows[row].plain[i] != '\0'; i++) {
			key = rows[row].first + (uint32_t)i;
			plain = kmr_character(&keymap, key, 0U);
			shifted = kmr_character(&keymap, key, KMR_SHIFT);
			keys++;
			if (plain != (unsigned char)rows[row].plain[i] ||
			    shifted != (unsigned char)rows[row].shifted[i]) {
				printf("FAIL: us key %u gives %x %x\n", key, plain, shifted);
				wrong++;
			}
		}
	}
	printf("us keys checked: %u\n", keys);
	test_check(keys == 47U && wrong == 0U, "T1 us 47 keys with and without Shift");
}

/* The keys that tell the other layouts apart. */
static void
test_layouts(void)
{
	static const struct test_case cases[] = {
		{KWL_KEYMAP_LAYOUT_JIS, 3U, KMR_SHIFT, '"'},
		{KWL_KEYMAP_LAYOUT_JIS, 8U, KMR_SHIFT, '\''},
		{KWL_KEYMAP_LAYOUT_JIS, 11U, KMR_SHIFT, '~'},
		{KWL_KEYMAP_LAYOUT_JIS, 12U, 0U, '-'},
		{KWL_KEYMAP_LAYOUT_JIS, 12U, KMR_SHIFT, '='},
		{KWL_KEYMAP_LAYOUT_JIS, 13U, 0U, '^'},
		{KWL_KEYMAP_LAYOUT_JIS, 13U, KMR_SHIFT, '~'},
		{KWL_KEYMAP_LAYOUT_JIS, 26U, 0U, '@'},
		{KWL_KEYMAP_LAYOUT_JIS, 26U, KMR_SHIFT, '`'},
		{KWL_KEYMAP_LAYOUT_JIS, 27U, 0U, '['},
		{KWL_KEYMAP_LAYOUT_JIS, 27U, KMR_SHIFT, '{'},
		{KWL_KEYMAP_LAYOUT_JIS, 39U, 0U, ';'},
		{KWL_KEYMAP_LAYOUT_JIS, 39U, KMR_SHIFT, '+'},
		{KWL_KEYMAP_LAYOUT_JIS, 40U, 0U, ':'},
		{KWL_KEYMAP_LAYOUT_JIS, 40U, KMR_SHIFT, '*'},
		{KWL_KEYMAP_LAYOUT_JIS, 43U, 0U, ']'},
		{KWL_KEYMAP_LAYOUT_JIS, 43U, KMR_SHIFT, '}'},
		{KWL_KEYMAP_LAYOUT_JIS, 89U, 0U, '\\'},
		{KWL_KEYMAP_LAYOUT_JIS, 89U, KMR_SHIFT, '_'},
		{KWL_KEYMAP_LAYOUT_JIS, 124U, 0U, '\\'},
		{KWL_KEYMAP_LAYOUT_JIS, 124U, KMR_SHIFT, '|'},
		{KWL_KEYMAP_LAYOUT_JIS, 41U, 0U, 0U},
		{KWL_KEYMAP_LAYOUT_JIS, 41U, KMR_SHIFT, 0U},
		{KWL_KEYMAP_LAYOUT_DE, 21U, 0U, 'z'},
		{KWL_KEYMAP_LAYOUT_DE, 44U, 0U, 'y'},
		{KWL_KEYMAP_LAYOUT_DE, 12U, 0U, 0xdfU},
		{KWL_KEYMAP_LAYOUT_DE, 12U, KMR_SHIFT, '?'},
		{KWL_KEYMAP_LAYOUT_DE, 16U, KMR_LEVEL3, '@'},
		{KWL_KEYMAP_LAYOUT_DE, 18U, KMR_LEVEL3, 0x20acU},
		{KWL_KEYMAP_LAYOUT_FR, 16U, 0U, 'a'},
		{KWL_KEYMAP_LAYOUT_FR, 30U, 0U, 'q'},
		{KWL_KEYMAP_LAYOUT_FR, 3U, 0U, 0xe9U},
		{KWL_KEYMAP_LAYOUT_FR, 3U, KMR_LOCK, 0xc9U},
		{KWL_KEYMAP_LAYOUT_FR, 6U, KMR_LEVEL3, '['},
		{KWL_KEYMAP_LAYOUT_FR, 43U, KMR_SHIFT | KMR_LOCK, 0x39cU},
		{KWL_KEYMAP_LAYOUT_US_INTL, 18U, KMR_LEVEL3, 0xe9U},
		{KWL_KEYMAP_LAYOUT_US_INTL, 31U, KMR_LEVEL3, 0xdfU},
		{KWL_KEYMAP_LAYOUT_US_INTL, 31U, KMR_SHIFT | KMR_LEVEL3, 0xa7U},
		{KWL_KEYMAP_LAYOUT_US_INTL, 6U, KMR_LEVEL3, 0x20acU},
		{KWL_KEYMAP_LAYOUT_US_INTL, 40U, 0U, KMR_DEAD | '\''},
		{KWL_KEYMAP_LAYOUT_US_INTL, 7U, KMR_SHIFT, KMR_DEAD | '^'},
		{KWL_KEYMAP_LAYOUT_ES, 39U, 0U, 0xf1U},
		{KWL_KEYMAP_LAYOUT_ES, 39U, KMR_SHIFT, 0xd1U},
		{KWL_KEYMAP_LAYOUT_ES, 13U, 0U, 0xa1U},
		{KWL_KEYMAP_LAYOUT_ES, 3U, KMR_LEVEL3, '@'},
		{KWL_KEYMAP_LAYOUT_ES, 41U, 0U, 0xbaU},
		{KWL_KEYMAP_LAYOUT_ES, 43U, KMR_LEVEL3, '}'},
		{KWL_KEYMAP_LAYOUT_US, TEST_KEY_RETURN, 0U, 0U},
		{KWL_KEYMAP_LAYOUT_US, 79U, KMR_NUM, '1'},
		{KWL_KEYMAP_LAYOUT_US, 79U, 0U, 0U},
		{KWL_KEYMAP_LAYOUT_US, 4000U, 0U, 0U}
	};
	struct kmr_keymap keymap;
	uint32_t character;
	unsigned wrong;
	size_t i;
	int loaded;
	int error;

	/* Each case, reading a layout when it changes. */
	loaded = -1;
	wrong = 0U;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (cases[i].layout != loaded) {
			loaded = cases[i].layout;
			error = test_load(&keymap, loaded);
			if (error != 0) {
				printf("FAIL: %s is not read\n", test_layout_names[loaded]);
				wrong++;
			}
		}

		character = kmr_character(&keymap, cases[i].key, cases[i].modifiers);
		if (character != cases[i].character) {
			printf("FAIL: %s key %u modifiers %x gives %x, not %x\n",
			    test_layout_names[loaded], cases[i].key, cases[i].modifiers, character, cases[i].character);
			wrong++;
		}
	}
	printf("layout cases checked: %u\n", (unsigned)(sizeof(cases) / sizeof(cases[0])));
	test_check(wrong == 0U, "T1 jis, de, fr, us-intl and es keys");
}

/* Every key of every layout against libxkbcommon, when the host has it. */
static void
test_xkbcommon(void)
{
	struct test_xkb xkb;
	void *library;
	void *symbol;
	void *context;
	unsigned wrong;
	int layout;

	/* The library the comparison is against. */
	library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
	if (library == NULL) {
		printf("SKIP xkbcommon\n");
		return;
	}

	/* Its functions. */
	symbol = dlsym(library, "xkb_context_new");
	memcpy(&xkb.context_new, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_context_unref");
	memcpy(&xkb.context_unref, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_keymap_new_from_string");
	memcpy(&xkb.keymap_new_from_string, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_keymap_unref");
	memcpy(&xkb.keymap_unref, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_state_new");
	memcpy(&xkb.state_new, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_state_unref");
	memcpy(&xkb.state_unref, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_state_update_mask");
	memcpy(&xkb.state_update_mask, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_state_key_get_utf8");
	memcpy(&xkb.state_key_get_utf8, &symbol, sizeof(symbol));
	symbol = dlsym(library, "xkb_state_key_get_one_sym");
	memcpy(&xkb.state_key_get_one_sym, &symbol, sizeof(symbol));

	/* One context for all the layouts. */
	context = xkb.context_new(0);
	test_check(context != NULL, "T2 xkbcommon context");
	if (context == NULL) {
		(void)dlclose(library);
		return;
	}

	/* Each layout. */
	wrong = 0U;
	for (layout = 0; layout < KWL_KEYMAP_LAYOUT_COUNT; layout++)
		wrong += test_xkbcommon_layout(&xkb, context, layout);
	printf("xkbcommon differences: %u\n", wrong);
	test_check(wrong == 0U, "T2 same text as libxkbcommon");

	xkb.context_unref(context);
	(void)dlclose(library);
}

/* Compares one layout's keys under every set of modifiers; returns how many differ. */
static unsigned
test_xkbcommon_layout(
	const struct test_xkb *xkb,
	void *context,
	int layout)
{
	static const uint32_t levels[] = {0U, KMR_SHIFT, KMR_LEVEL3, KMR_SHIFT | KMR_LEVEL3};
	static const uint32_t locks[] = {0U, KMR_LOCK, KMR_NUM};
	static const uint32_t controls[] = {0U, KMR_CONTROL};
	struct kmr_keymap keymap;
	struct kmr_pending pending;
	char ours[16];
	char theirs[16];
	void *compiled;
	void *state;
	uint32_t key;
	uint32_t symbol;
	unsigned compared;
	unsigned wrong;
	size_t level;
	size_t lock;
	size_t control;
	size_t length;
	int error;

	/* The same text for both. */
	error = test_load(&keymap, layout);
	if (error != 0)
		return 1U;
	compiled = xkb->keymap_new_from_string(context, kwl_keymap_text(), 1, 0);
	if (compiled == NULL)
		return 1U;
	state = xkb->state_new(compiled);
	if (state == NULL) {
		xkb->keymap_unref(compiled);
		return 1U;
	}

	/* Every key under every set of modifiers, with no dead key waiting. */
	compared = 0U;
	wrong = 0U;
	for (level = 0; level < 4U; level++) {
		for (lock = 0; lock < 3U; lock++) {
			for (control = 0; control < 2U; control++) {
				(void)xkb->state_update_mask(state, levels[level] | controls[control], 0U, locks[lock], 0U, 0U, 0U);
				for (key = 1U; key <= 247U; key++) {
					pending.accent = 0U;
					length = kmr_type(&keymap, &pending, key, levels[level] | locks[lock] | controls[control], ours, sizeof(ours));
					theirs[0] = '\0';
					(void)xkb->state_key_get_utf8(state, key + 8U, theirs, sizeof(theirs));
					symbol = xkb->state_key_get_one_sym(state, key + 8U);
					if (symbol >= 0xfe50U && symbol <= 0xfe6fU)
						theirs[0] = '\0';
					compared++;
					if (strcmp(ours, theirs) != 0 || length != strlen(ours)) {
						printf("differs: %s key %u modifiers %x: %02x%02x%02x, xkbcommon %02x%02x%02x\n",
						    test_layout_names[layout], key, levels[level] | locks[lock] | controls[control],
						    (unsigned char)ours[0], (unsigned char)ours[1], (unsigned char)ours[2],
						    (unsigned char)theirs[0], (unsigned char)theirs[1], (unsigned char)theirs[2]);
						wrong++;
					}
				}
			}
		}
	}
	printf("%s: %u compared, %u differ\n", test_layout_names[layout], compared, wrong);

	xkb->state_unref(state);
	xkb->keymap_unref(compiled);

	/* Succeeded: reports how many differ. */
	return wrong;
}

/* One press and the text it must give. */
static void
test_typed(
	const struct kmr_keymap *keymap,
	struct kmr_pending *pending,
	uint32_t key,
	uint32_t modifiers,
	const char *expected,
	const char *what)
{
	char text[16];
	size_t length;
	int passed;

	length = kmr_type(keymap, pending, key, modifiers, text, sizeof(text));
	passed = 0;
	if (strcmp(text, expected) == 0 && length == strlen(expected))
		passed = 1;
	test_check(passed, what);
}

/* Dead keys, with US International. */
static void
test_dead(void)
{
	struct kmr_keymap keymap;
	struct kmr_pending pending;
	char text[16];
	size_t length;
	int error;

	error = test_load(&keymap, KWL_KEYMAP_LAYOUT_US_INTL);
	test_check(error == 0, "T3 us-intl is read");
	pending.accent = 0U;

	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute waits");
	test_typed(&keymap, &pending, TEST_KEY_E, 0U, "\xc3\xa9", "T3 acute e");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute waits again");
	test_typed(&keymap, &pending, TEST_KEY_SPACE, 0U, "'", "T3 acute space");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 first of two acutes");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "'", "T3 acute acute");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before t");
	test_typed(&keymap, &pending, TEST_KEY_T, 0U, "'t", "T3 acute t gives both");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before Shift");
	test_typed(&keymap, &pending, TEST_KEY_SHIFT, KMR_SHIFT, "", "T3 Shift types nothing");
	test_typed(&keymap, &pending, TEST_KEY_E, KMR_SHIFT, "\xc3\x89", "T3 acute Shift E");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before an arrow");
	test_typed(&keymap, &pending, TEST_KEY_LEFT, 0U, "", "T3 arrow types nothing");
	test_typed(&keymap, &pending, TEST_KEY_E, 0U, "e", "T3 e after the arrow");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before another dead key");
	test_typed(&keymap, &pending, TEST_KEY_GRAVE, 0U, "'", "T3 the first accent alone");
	test_typed(&keymap, &pending, TEST_KEY_E, 0U, "\xc3\xa8", "T3 the second accent composes");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before Return");
	test_typed(&keymap, &pending, TEST_KEY_RETURN, 0U, "\r", "T3 Return alone");
	test_typed(&keymap, &pending, TEST_KEY_E, 0U, "e", "T3 e after Return");
	test_typed(&keymap, &pending, TEST_KEY_APOSTROPHE, 0U, "", "T3 dead acute before Control");
	test_typed(&keymap, &pending, TEST_KEY_E, KMR_CONTROL, "\x05", "T3 Control drops the accent");
	test_typed(&keymap, &pending, TEST_KEY_E, 0U, "e", "T3 e after Control");

	/* A buffer too small for any key's text. */
	text[0] = 'x';
	length = kmr_type(&keymap, &pending, TEST_KEY_E, 0U, text, 15U);
	test_check(length == 0U && text[0] == '\0', "T3 small buffer gives nothing");
}

/* Every ASCII character is found on every layout, and types what was asked. */
static void
test_find(void)
{
	struct kmr_keymap keymap;
	uint32_t character;
	uint32_t key;
	uint32_t modifiers;
	unsigned wrong;
	unsigned missing;
	int expected_missing;
	int layout;
	int found;
	int error;

	/* Each layout's characters. */
	wrong = 0U;
	for (layout = 0; layout < KWL_KEYMAP_LAYOUT_COUNT; layout++) {
		error = test_load(&keymap, layout);
		if (error != 0)
			wrong++;
		missing = 0U;
		for (character = 0x20U; character <= 0x7eU; character++) {
			expected_missing = 0;
			if ((layout == KWL_KEYMAP_LAYOUT_ES || layout == KWL_KEYMAP_LAYOUT_DE) &&
			    (character == '^' || character == '`'))
				expected_missing = 1;

			key = 0U;
			modifiers = 0U;
			found = kmr_find(&keymap, character, &key, &modifiers);
			if (!found) {
				missing++;
				if (!expected_missing) {
					printf("FAIL: %s has no key for %c\n", test_layout_names[layout], (char)character);
					wrong++;
				}

				continue;
			}

			if (expected_missing || kmr_character(&keymap, key, modifiers) != character) {
				printf("FAIL: %s key %u modifiers %x for %c\n", test_layout_names[layout], key, modifiers, (char)character);
				wrong++;
			}
		}
		printf("%s: %u ASCII characters without a key\n", test_layout_names[layout], missing);
	}
	test_check(wrong == 0U, "T4 every ASCII character, but ^ and ` on es and de");

	/* The keypad is not chosen, and nothing stands for no character. */
	found = kmr_find(&keymap, 0U, &key, &modifiers);
	test_check(found == 0, "T4 no key for nothing");
}

/* One broken text: it is refused and the keymap stays as it was. */
static void
test_refused(
	const struct kmr_keymap *before,
	const char *text,
	size_t length,
	const char *what)
{
	struct kmr_keymap keymap;
	int passed;
	int error;

	keymap = *before;
	error = kmr_read(&keymap, text, length);
	passed = 0;
	if (error == EINVAL && memcmp(&keymap, before, sizeof(keymap)) == 0)
		passed = 1;
	test_check(passed, what);
}

/* Broken texts. */
static void
test_broken(void)
{
	static const char only_key[] = "key";
	static const char no_keys[] = "xkb_keymap { xkb_keycodes { <ESC> = 9; }; };";
	static const char big_number[] = "xkb_keymap { <ESC> = 9999; key <ESC> { [ a ] }; };";
	static const char small_number[] = "xkb_keymap { <ESC> = 7; key <ESC> { [ a ] }; };";
	static const char long_name[] = "xkb_keymap { <ESCAP> = 9; key <ESCAP> { [ a ] }; };";
	static const char open_key[] = "xkb_keymap { <ESC> = 9; key <ESC> { [ a ";
	static const char good[] = "xkb_keymap { <ESC> = 9; key <ESC> { [ a ] }; };";
	struct kmr_keymap before;
	struct kmr_keymap keymap;
	const char *text;
	char *copy;
	char *huge;
	size_t full;
	size_t length;
	unsigned refused;
	unsigned accepted;
	unsigned wrong;
	int error;

	error = test_load(&before, KWL_KEYMAP_LAYOUT_DE);
	test_check(error == 0, "T5 de is read");

	/* Small broken texts. */
	test_refused(&before, "", 0U, "T5 empty text");
	test_refused(&before, "", 1U, "T5 only the end");
	test_refused(&before, only_key, sizeof(only_key), "T5 only the word key");
	test_refused(&before, no_keys, sizeof(no_keys), "T5 no keys");
	test_refused(&before, big_number, sizeof(big_number), "T5 code 9999");
	test_refused(&before, small_number, sizeof(small_number), "T5 code 7");
	test_refused(&before, long_name, sizeof(long_name), "T5 name of five letters");
	test_refused(&before, open_key, sizeof(open_key), "T5 key cut short");

	/* The smallest text that is read, without its end. */
	error = kmr_read(&keymap, good, sizeof(good) - 1U);
	test_check(error == 0 && kmr_character(&keymap, 1U, 0U) == 'a', "T5 smallest text, no end byte");

	/* A layout cut at every length, in a buffer of just that size. */
	error = kwl_keymap_set_layout(KWL_KEYMAP_LAYOUT_US_INTL);
	test_check(error == 0, "T5 us-intl is built");
	text = kwl_keymap_text();
	full = strlen(text);
	refused = 0U;
	accepted = 0U;
	wrong = 0U;
	for (length = 1U; length < full; length++) {
		copy = malloc(length);
		if (copy == NULL) {
			wrong++;
			break;
		}

		memcpy(copy, text, length);
		keymap = before;
		error = kmr_read(&keymap, copy, length);
		free(copy);
		if (error == 0) {
			accepted++;
		} else {
			refused++;
			if (memcmp(&keymap, &before, sizeof(keymap)) != 0)
				wrong++;
		}
	}
	printf("cut texts: %u refused, %u accepted (of %u bytes)\n", refused, accepted, (unsigned)full);

	/* Only the cuts after the last closing brace may be read: its semicolon and the line ends. */
	test_check(wrong == 0U && accepted <= 2U && refused + accepted == full - 1U, "T5 cut texts");

	/* A text too long to be a keymap. */
	huge = malloc(100U * 1024U);
	test_check(huge != NULL, "T5 100 KiB buffer");
	if (huge == NULL)
		return;
	memset(huge, ' ', 100U * 1024U);
	memcpy(huge, good, sizeof(good) - 1U);
	test_refused(&before, huge, 100U * 1024U, "T5 100 KiB");
	free(huge);
}
