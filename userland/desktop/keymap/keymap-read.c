/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the compositor's XKB keymap and types its keys (keymap-read.h).
 *
 * The compositor writes the whole keymap itself, so only its forms are read:
 * "<NAME> = N;" for the key codes (the evdev codes plus 8), and
 * "key <NAME> { [ a, b ] };" with an optional type["..."] for the symbols.
 * Everything else is skipped.  The symbol names are the ones the compositor's
 * layouts use, from the X Window System Protocol's keysym encoding; dead keys
 * compose with the canonical compositions of Unicode.  The levels, Caps Lock
 * and Control give the characters libxkbcommon gives.
 */

#include "keymap-read.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The longest keymap text that is read. */
#define KMR_TEXT_MAX		(64U * 1024U)

/* A key's name, of at most four letters, and its end. */
#define KMR_NAME_SIZE		5U

/* What the keymap's key codes are above the evdev codes. */
#define KMR_CODE_OFFSET		8U

/* The smallest buffer kmr_type fills: two characters of four bytes and the end, with room to spare. */
#define KMR_TEXT_SIZE		16U

/* The evdev codes of the modifier keys, which leave a dead key waiting. */
#define KMR_KEY_LEFTCTRL	29U
#define KMR_KEY_LEFTSHIFT	42U
#define KMR_KEY_RIGHTSHIFT	54U
#define KMR_KEY_LEFTALT		56U
#define KMR_KEY_CAPSLOCK	58U
#define KMR_KEY_NUMLOCK		69U
#define KMR_KEY_SCROLLLOCK	70U
#define KMR_KEY_RIGHTCTRL	97U
#define KMR_KEY_RIGHTALT	100U
#define KMR_KEY_LEFTMETA	125U
#define KMR_KEY_RIGHTMETA	126U

/* The evdev codes of the keypad, which kmr_find does not choose. */
#define KMR_KEY_KPASTERISK	55U
#define KMR_KEY_KP7		71U
#define KMR_KEY_KPDOT		83U
#define KMR_KEY_KPENTER		96U
#define KMR_KEY_KPSLASH		98U

/* The types of a key, which say how the modifiers pick its level. */
enum kmr_type_kind {
	KMR_ONE_LEVEL,
	KMR_TWO_LEVEL,
	KMR_ALPHABETIC,
	KMR_THREE_LEVEL,
	KMR_FOUR_LEVEL,
	KMR_FOUR_LEVEL_ALPHABETIC,
	KMR_KEYPAD
};

/* The pieces the text is made of. */
enum kmr_token_kind {
	KMR_TOKEN_END,
	KMR_TOKEN_WORD,
	KMR_TOKEN_STRING,
	KMR_TOKEN_MARK
};

/* One piece of the text; it points into the text and owns nothing. */
struct kmr_token {
	enum kmr_token_kind kind;
	const char *start;
	size_t length;
};

/* Where the reading is, and the key names read so far with their evdev codes. */
struct kmr_reader {
	const char *text;
	size_t length;
	size_t offset;
	char names[KMR_KEYS][KMR_NAME_SIZE];
	unsigned char codes[KMR_KEYS];
	unsigned name_count;
};

/* The symbols of one key's list: the character of each level and whether it is a keypad digit. */
struct kmr_symbols {
	uint32_t value[KMR_LEVELS];
	unsigned char keypad[KMR_LEVELS];
	unsigned count;
};

/* One symbol name and the character it stands for. */
struct kmr_symbol_row {
	const char *name;
	uint32_t value;
};

/* One accent and character that compose, and what they give. */
struct kmr_compose_row {
	uint32_t accent;
	uint32_t base;
	uint32_t composed;
};

/*
 * The symbol names the compositor's layouts use that type something, sorted by
 * strcmp for the search.  A name of one letter or digit stands for itself and
 * is not listed; any other name not listed types nothing.
 */
static const struct kmr_symbol_row kmr_symbol_rows[] = {
	{"AE", 0xc6U},
	{"Aacute", 0xc1U},
	{"Adiaeresis", 0xc4U},
	{"Agrave", 0xc0U},
	{"Aring", 0xc5U},
	{"BackSpace", 0x08U},
	{"Ccedilla", 0xc7U},
	{"Delete", 0x7fU},
	{"ETH", 0xd0U},
	{"Eacute", 0xc9U},
	{"Egrave", 0xc8U},
	{"Escape", 0x1bU},
	{"EuroSign", 0x20acU},
	{"Iacute", 0xcdU},
	{"KP_0", 0x30U},
	{"KP_1", 0x31U},
	{"KP_2", 0x32U},
	{"KP_3", 0x33U},
	{"KP_4", 0x34U},
	{"KP_5", 0x35U},
	{"KP_6", 0x36U},
	{"KP_7", 0x37U},
	{"KP_8", 0x38U},
	{"KP_9", 0x39U},
	{"KP_Add", 0x2bU},
	{"KP_Decimal", 0x2eU},
	{"KP_Divide", 0x2fU},
	{"KP_Enter", 0x0dU},
	{"KP_Multiply", 0x2aU},
	{"KP_Subtract", 0x2dU},
	{"Ntilde", 0xd1U},
	{"Oacute", 0xd3U},
	{"Odiaeresis", 0xd6U},
	{"Ooblique", 0xd8U},
	{"Return", 0x0dU},
	{"THORN", 0xdeU},
	{"Tab", 0x09U},
	{"Uacute", 0xdaU},
	{"Udiaeresis", 0xdcU},
	{"Ugrave", 0xd9U},
	{"aacute", 0xe1U},
	{"adiaeresis", 0xe4U},
	{"ae", 0xe6U},
	{"agrave", 0xe0U},
	{"ampersand", 0x26U},
	{"apostrophe", 0x27U},
	{"aring", 0xe5U},
	{"asciicircum", 0x5eU},
	{"asciitilde", 0x7eU},
	{"asterisk", 0x2aU},
	{"at", 0x40U},
	{"backslash", 0x5cU},
	{"bar", 0x7cU},
	{"braceleft", 0x7bU},
	{"braceright", 0x7dU},
	{"bracketleft", 0x5bU},
	{"bracketright", 0x5dU},
	{"brokenbar", 0xa6U},
	{"ccedilla", 0xe7U},
	{"cent", 0xa2U},
	{"colon", 0x3aU},
	{"comma", 0x2cU},
	{"copyright", 0xa9U},
	{"currency", 0xa4U},
	{"dead_acute", KMR_DEAD | '\''},
	{"dead_circumflex", KMR_DEAD | '^'},
	{"dead_diaeresis", KMR_DEAD | '"'},
	{"dead_grave", KMR_DEAD | '`'},
	{"dead_tilde", KMR_DEAD | '~'},
	{"degree", 0xb0U},
	{"division", 0xf7U},
	{"dollar", 0x24U},
	{"eacute", 0xe9U},
	{"egrave", 0xe8U},
	{"equal", 0x3dU},
	{"eth", 0xf0U},
	{"exclam", 0x21U},
	{"exclamdown", 0xa1U},
	{"grave", 0x60U},
	{"greater", 0x3eU},
	{"guillemotleft", 0xabU},
	{"guillemotright", 0xbbU},
	{"iacute", 0xedU},
	{"leftsinglequotemark", 0x2018U},
	{"less", 0x3cU},
	{"masculine", 0xbaU},
	{"minus", 0x2dU},
	{"mu", 0xb5U},
	{"multiply", 0xd7U},
	{"notsign", 0xacU},
	{"ntilde", 0xf1U},
	{"numbersign", 0x23U},
	{"oacute", 0xf3U},
	{"odiaeresis", 0xf6U},
	{"onehalf", 0xbdU},
	{"onequarter", 0xbcU},
	{"onesuperior", 0xb9U},
	{"ordfeminine", 0xaaU},
	{"oslash", 0xf8U},
	{"paragraph", 0xb6U},
	{"parenleft", 0x28U},
	{"parenright", 0x29U},
	{"percent", 0x25U},
	{"period", 0x2eU},
	{"periodcentered", 0xb7U},
	{"plus", 0x2bU},
	{"question", 0x3fU},
	{"questiondown", 0xbfU},
	{"quotedbl", 0x22U},
	{"registered", 0xaeU},
	{"rightsinglequotemark", 0x2019U},
	{"section", 0xa7U},
	{"semicolon", 0x3bU},
	{"slash", 0x2fU},
	{"space", 0x20U},
	{"ssharp", 0xdfU},
	{"sterling", 0xa3U},
	{"thorn", 0xfeU},
	{"threequarters", 0xbeU},
	{"threesuperior", 0xb3U},
	{"twosuperior", 0xb2U},
	{"uacute", 0xfaU},
	{"udiaeresis", 0xfcU},
	{"ugrave", 0xf9U},
	{"underscore", 0x5fU},
	{"yen", 0xa5U}
};

/* The compositions of the accents with the letters of Latin-1, and Y with diaeresis. */
static const struct kmr_compose_row kmr_compose_rows[] = {
	{'\'', 'a', 0x00e1U},
	{'\'', 'e', 0x00e9U},
	{'\'', 'i', 0x00edU},
	{'\'', 'o', 0x00f3U},
	{'\'', 'u', 0x00faU},
	{'\'', 'y', 0x00fdU},
	{'\'', 'c', 0x00e7U},
	{'\'', 'A', 0x00c1U},
	{'\'', 'E', 0x00c9U},
	{'\'', 'I', 0x00cdU},
	{'\'', 'O', 0x00d3U},
	{'\'', 'U', 0x00daU},
	{'\'', 'Y', 0x00ddU},
	{'\'', 'C', 0x00c7U},
	{'`', 'a', 0x00e0U},
	{'`', 'e', 0x00e8U},
	{'`', 'i', 0x00ecU},
	{'`', 'o', 0x00f2U},
	{'`', 'u', 0x00f9U},
	{'`', 'A', 0x00c0U},
	{'`', 'E', 0x00c8U},
	{'`', 'I', 0x00ccU},
	{'`', 'O', 0x00d2U},
	{'`', 'U', 0x00d9U},
	{'^', 'a', 0x00e2U},
	{'^', 'e', 0x00eaU},
	{'^', 'i', 0x00eeU},
	{'^', 'o', 0x00f4U},
	{'^', 'u', 0x00fbU},
	{'^', 'A', 0x00c2U},
	{'^', 'E', 0x00caU},
	{'^', 'I', 0x00ceU},
	{'^', 'O', 0x00d4U},
	{'^', 'U', 0x00dbU},
	{'"', 'a', 0x00e4U},
	{'"', 'e', 0x00ebU},
	{'"', 'i', 0x00efU},
	{'"', 'o', 0x00f6U},
	{'"', 'u', 0x00fcU},
	{'"', 'y', 0x00ffU},
	{'"', 'A', 0x00c4U},
	{'"', 'E', 0x00cbU},
	{'"', 'I', 0x00cfU},
	{'"', 'O', 0x00d6U},
	{'"', 'U', 0x00dcU},
	{'"', 'Y', 0x0178U},
	{'~', 'a', 0x00e3U},
	{'~', 'n', 0x00f1U},
	{'~', 'o', 0x00f5U},
	{'~', 'A', 0x00c3U},
	{'~', 'N', 0x00d1U},
	{'~', 'O', 0x00d5U}
};

static void kmr_next(struct kmr_reader *reader, struct kmr_token *token);
static int kmr_is_mark(const struct kmr_token *token, char mark);
static int kmr_is_word(const struct kmr_token *token, const char *word);
static int kmr_read_code(struct kmr_reader *reader);
static int kmr_read_key(struct kmr_reader *reader, struct kmr_keymap *keymap, unsigned *keys);
static int kmr_read_list(struct kmr_reader *reader, struct kmr_symbols *symbols);
static void kmr_symbol(const struct kmr_token *token, uint32_t *value, unsigned char *keypad);
static int kmr_symbol_order(const void *wanted, const void *row);
static unsigned char kmr_type_named(const struct kmr_token *token);
static unsigned char kmr_type_of(const struct kmr_symbols *symbols);
static uint32_t kmr_upper(uint32_t character);
static unsigned kmr_level(unsigned char type, uint32_t modifiers);
static uint32_t kmr_value(const struct kmr_keymap *keymap, uint32_t key, uint32_t modifiers);
static int kmr_is_modifier(uint32_t key);
static int kmr_is_keypad(uint32_t key);
static uint32_t kmr_control(uint32_t character);
static uint32_t kmr_compose(uint32_t accent, uint32_t character);

/*
 * Reads a keymap's text into a keymap.
 *
 * The text may or may not count its ending NUL in length, and nothing past
 * length is read.  A text that is broken, too long or without any key is
 * refused with EINVAL and the keymap is left as it was.
 */
int
kmr_read(
	struct kmr_keymap *keymap,
	const char *text,
	size_t length)
{
	struct kmr_keymap read_keymap;
	struct kmr_reader reader;
	struct kmr_token token;
	unsigned keys;
	unsigned depth;
	size_t end;
	int opens;
	int closes;
	int name_follows;
	int key_follows;
	int error;

	/* A text this long is no keymap of the compositor's. */
	if (length > KMR_TEXT_MAX)
		return EINVAL;

	/* The text ends at its first NUL, or at the length. */
	end = 0;
	while (end < length && text[end] != '\0')
		end++;

	/* Starts reading into a keymap of its own, so a refusal changes nothing. */
	memset(&reader, 0, sizeof(reader));
	reader.text = text;
	reader.length = end;
	memset(&read_keymap, 0, sizeof(read_keymap));

	/* Takes the key codes and the keys, and skips every other statement. */
	keys = 0U;
	depth = 0U;
	for (;;) {
		kmr_next(&reader, &token);
		if (token.kind == KMR_TOKEN_END)
			break;

		/* What the piece starts. */
		opens = kmr_is_mark(&token, '{');
		closes = kmr_is_mark(&token, '}');
		name_follows = kmr_is_mark(&token, '<');
		key_follows = kmr_is_word(&token, "key");

		/* The braces are counted, to find a text that was cut short. */
		error = 0;
		if (opens) {
			depth++;
		} else if (closes) {
			if (depth == 0U)
				return EINVAL;
			depth--;
		} else if (name_follows) {
			error = kmr_read_code(&reader);
		} else if (key_follows) {
			error = kmr_read_key(&reader, &read_keymap, &keys);
		}

		/* A statement that cannot be read refuses the text. */
		if (error != 0)
			return error;
	}

	/* A text that stops inside a block, or names no key, is broken. */
	if (depth != 0U)
		return EINVAL;
	if (keys == 0U)
		return EINVAL;

	/* Publishes the keymap. */
	*keymap = read_keymap;

	/* Succeeded: the keymap holds the text's keys. */
	return 0;
}

/*
 * Gives the character a key types under the modifiers.
 *
 * A dead key gives KMR_DEAD with its accent.  Keys that print nothing, and
 * codes beyond the keymap, give 0.  Control is not looked at.
 */
uint32_t
kmr_character(
	const struct kmr_keymap *keymap,
	uint32_t key,
	uint32_t modifiers)
{
	uint32_t value;

	/* The symbol of the level the modifiers pick. */
	value = kmr_value(keymap, key, modifiers);

	/* A dead key is reported as one. */
	if ((value & KMR_DEAD) != 0U)
		return value;

	/* The control characters of keys like Return are not printed. */
	if (value < 0x20U || value == 0x7fU)
		return 0U;

	/* Succeeded: the character. */
	return value;
}

/*
 * Types one press of a key into UTF-8 text, keeping dead keys.
 *
 * The text is NUL-terminated and its length is returned; a press that types
 * nothing yet returns 0 with an empty text.  The buffer must hold at least 16
 * bytes, or the text stays empty.  A modifier key leaves a dead key waiting;
 * any other key that types nothing drops it.
 */
size_t
kmr_type(
	const struct kmr_keymap *keymap,
	struct kmr_pending *pending,
	uint32_t key,
	uint32_t modifiers,
	char *text,
	size_t size)
{
	uint32_t value;
	uint32_t held;
	uint32_t accent;
	uint32_t composed;
	uint32_t character;
	size_t length;
	int modifier;

	/* Nothing is typed until it is known what. */
	if (size == 0U)
		return 0U;
	text[0] = '\0';
	if (size < KMR_TEXT_SIZE)
		return 0U;

	/* Shift and the like change no text and keep a dead key waiting. */
	modifier = kmr_is_modifier(key);
	if (modifier)
		return 0U;

	/* A key without a symbol here drops a waiting dead key. */
	value = kmr_value(keymap, key, modifiers);
	if (value == 0U) {
		pending->accent = 0U;
		return 0U;
	}

	/* With Control the character becomes its control character, and no dead key is kept. */
	if ((modifiers & KMR_CONTROL) != 0U) {
		pending->accent = 0U;
		if ((value & KMR_DEAD) != 0U)
			return 0U;
		character = kmr_control(value);
		length = kmr_utf8(character, text);
		return length;
	}

	/* A dead key waits for the next one; two of the same give the accent, two different give the first. */
	held = pending->accent;
	if ((value & KMR_DEAD) != 0U) {
		accent = value & ~KMR_DEAD;
		if (held == 0U) {
			pending->accent = accent;
			return 0U;
		}

		/* The same dead key twice types its accent. */
		if (held == accent) {
			pending->accent = 0U;
			length = kmr_utf8(held, text);
			return length;
		}

		/* Another dead key types the first accent and waits with its own. */
		pending->accent = accent;
		length = kmr_utf8(held, text);
		return length;
	}

	/* Without a dead key waiting, the character itself. */
	if (held == 0U) {
		length = kmr_utf8(value, text);
		return length;
	}

	/* The accent is used up by this character. */
	pending->accent = 0U;
	composed = kmr_compose(held, value);
	if (composed != 0U) {
		length = kmr_utf8(composed, text);
		return length;
	}

	/* A space types the accent alone. */
	if (value == ' ') {
		length = kmr_utf8(held, text);
		return length;
	}

	/* A key like Return drops the accent and does its own work. */
	if (value < 0x20U || value == 0x7fU) {
		length = kmr_utf8(value, text);
		return length;
	}

	/* A character that does not compose follows the accent. */
	length = kmr_utf8(held, text);
	length += kmr_utf8(value, text + length);

	/* Succeeded: both characters. */
	return length;
}

/*
 * Finds a key and modifiers that type a character.
 *
 * Modifiers are tried from none to Shift with AltGr, and the lowest code of
 * the first that types it is given.  The keypad and dead keys are not chosen.
 * Returns 1 when a key was found, else 0.
 */
int
kmr_find(
	const struct kmr_keymap *keymap,
	uint32_t character,
	uint32_t *key,
	uint32_t *modifiers)
{
	static const uint32_t tried[] = {0U, KMR_SHIFT, KMR_LEVEL3, KMR_SHIFT | KMR_LEVEL3};
	uint32_t code;
	uint32_t typed;
	size_t i;
	int keypad;

	/* No key types nothing, or a dead key's accent. */
	if (character == 0U || (character & KMR_DEAD) != 0U)
		return 0;

	/* Every key under each set of modifiers, the plainest set first. */
	for (i = 0; i < sizeof(tried) / sizeof(tried[0]); i++) {
		for (code = 0U; code < KMR_KEYS; code++) {
			keypad = kmr_is_keypad(code);
			if (keypad)
				continue;
			typed = kmr_character(keymap, code, tried[i]);
			if (typed == character) {
				*key = code;
				*modifiers = tried[i];
				return 1;
			}
		}
	}

	/* No key types it. */
	return 0;
}

/*
 * Writes a code point as NUL-terminated UTF-8 and returns its length.
 *
 * 0, a surrogate and a number beyond Unicode write an empty text.
 */
size_t
kmr_utf8(
	uint32_t character,
	char text[5])
{
	/* Nothing to write. */
	text[0] = '\0';
	if (character == 0U)
		return 0U;
	if (character >= 0xd800U && character <= 0xdfffU)
		return 0U;
	if (character > 0x10ffffU)
		return 0U;

	/* One byte. */
	if (character < 0x80U) {
		text[0] = (char)character;
		text[1] = '\0';
		return 1U;
	}

	/* Two bytes. */
	if (character < 0x800U) {
		text[0] = (char)(0xc0U | (character >> 6));
		text[1] = (char)(0x80U | (character & 0x3fU));
		text[2] = '\0';
		return 2U;
	}

	/* Three bytes. */
	if (character < 0x10000U) {
		text[0] = (char)(0xe0U | (character >> 12));
		text[1] = (char)(0x80U | ((character >> 6) & 0x3fU));
		text[2] = (char)(0x80U | (character & 0x3fU));
		text[3] = '\0';
		return 3U;
	}

	/* Four bytes. */
	text[0] = (char)(0xf0U | (character >> 18));
	text[1] = (char)(0x80U | ((character >> 12) & 0x3fU));
	text[2] = (char)(0x80U | ((character >> 6) & 0x3fU));
	text[3] = (char)(0x80U | (character & 0x3fU));
	text[4] = '\0';

	/* Succeeded: four bytes. */
	return 4U;
}

/* Takes the next piece of the text: a word, a quoted string, one mark, or the end. */
static void
kmr_next(
	struct kmr_reader *reader,
	struct kmr_token *token)
{
	char character;
	int word;

	/* Skips the white space. */
	while (reader->offset < reader->length) {
		character = reader->text[reader->offset];
		if (character != ' ' &&
		    character != '\t' &&
		    character != '\n' &&
		    character != '\r')
			break;
		reader->offset++;
	}

	/* Nothing is left. */
	token->start = reader->text + reader->offset;
	token->length = 0U;
	if (reader->offset >= reader->length) {
		token->kind = KMR_TOKEN_END;
		return;
	}

	/* A quoted string, whose marks are no statements of their own. */
	character = reader->text[reader->offset];
	if (character == '"') {
		reader->offset++;
		token->kind = KMR_TOKEN_STRING;
		token->start = reader->text + reader->offset;
		while (reader->offset < reader->length && reader->text[reader->offset] != '"')
			reader->offset++;
		token->length = (size_t)(reader->text + reader->offset - token->start);
		if (reader->offset < reader->length)
			reader->offset++;
		return;
	}

	/* A word is a run of letters, digits, '_' and '+'. */
	while (reader->offset < reader->length) {
		character = reader->text[reader->offset];
		word = 0;
		if (character >= 'a' && character <= 'z')
			word = 1;
		else if (character >= 'A' && character <= 'Z')
			word = 1;
		else if (character >= '0' && character <= '9')
			word = 1;
		else if (character == '_' || character == '+')
			word = 1;
		if (!word)
			break;
		reader->offset++;
	}

	/* The word that was read. */
	token->length = (size_t)(reader->text + reader->offset - token->start);
	if (token->length != 0U) {
		token->kind = KMR_TOKEN_WORD;
		return;
	}

	/* Any other character stands alone. */
	token->kind = KMR_TOKEN_MARK;
	token->length = 1U;
	reader->offset++;
}

/* Tells whether a piece is a given mark. */
static int
kmr_is_mark(
	const struct kmr_token *token,
	char mark)
{
	/* Only a mark of one character can be it. */
	if (token->kind != KMR_TOKEN_MARK)
		return 0;
	if (token->start[0] != mark)
		return 0;

	/* Succeeded: it is the mark. */
	return 1;
}

/* Tells whether a piece is a given word. */
static int
kmr_is_word(
	const struct kmr_token *token,
	const char *word)
{
	size_t length;
	int difference;

	/* A word of the same length. */
	if (token->kind != KMR_TOKEN_WORD)
		return 0;
	length = strlen(word);
	if (token->length != length)
		return 0;

	/* With the same letters, case and all. */
	difference = memcmp(token->start, word, length);
	if (difference != 0)
		return 0;

	/* Succeeded: it is the word. */
	return 1;
}

/* After '<': keeps "NAME> = N" as a key code; any other use of a name is left to the caller. */
static int
kmr_read_code(
	struct kmr_reader *reader)
{
	struct kmr_token name;
	struct kmr_token close;
	struct kmr_token equals;
	struct kmr_token number;
	uint32_t code;
	size_t start;
	size_t i;
	int closed;
	int assigned;

	/* Looks at what follows; a name that is not given a code is not a key code line. */
	start = reader->offset;
	kmr_next(reader, &name);
	kmr_next(reader, &close);
	kmr_next(reader, &equals);
	closed = kmr_is_mark(&close, '>');
	assigned = kmr_is_mark(&equals, '=');
	if (!closed || !assigned) {
		reader->offset = start;
		return 0;
	}

	/* A name of one to four letters. */
	if (name.kind != KMR_TOKEN_WORD || name.length >= KMR_NAME_SIZE)
		return EINVAL;

	/* The code, in decimal, up to just past the last one. */
	kmr_next(reader, &number);
	if (number.kind != KMR_TOKEN_WORD)
		return EINVAL;
	code = 0U;
	for (i = 0; i < number.length; i++) {
		if (number.start[i] < '0' || number.start[i] > '9')
			return EINVAL;
		code = code * 10U + (uint32_t)(number.start[i] - '0');
		if (code >= KMR_KEYS + KMR_CODE_OFFSET)
			return EINVAL;
	}

	/* The codes start at 8, which is the evdev code 0. */
	if (code < KMR_CODE_OFFSET)
		return EINVAL;

	/* There are no more names than codes. */
	if (reader->name_count >= KMR_KEYS)
		return EINVAL;

	/* Remembers the name with its evdev code. */
	memcpy(reader->names[reader->name_count], name.start, name.length);
	reader->names[reader->name_count][name.length] = '\0';
	reader->codes[reader->name_count] = (unsigned char)(code - KMR_CODE_OFFSET);
	reader->name_count++;

	/* Succeeded: the name is known. */
	return 0;
}

/* After "key": reads "<NAME> { ... }" into the keymap, counting the keys it set. */
static int
kmr_read_key(
	struct kmr_reader *reader,
	struct kmr_keymap *keymap,
	unsigned *keys)
{
	struct kmr_symbols symbols;
	struct kmr_symbols list;
	struct kmr_token token;
	struct kmr_token name;
	struct kmr_token close;
	struct kmr_token open;
	unsigned char type;
	unsigned char code;
	unsigned i;
	size_t start;
	size_t after;
	size_t length;
	int named;
	int ends;
	int nested;
	int bracket;
	int index;
	int typed;
	int closed;
	int opened;
	int difference;
	int error;

	/* Only "key <" is a key; the word elsewhere is skipped. */
	start = reader->offset;
	kmr_next(reader, &token);
	named = kmr_is_mark(&token, '<');
	if (!named) {
		reader->offset = start;
		return 0;
	}

	/* The name and the opening brace. */
	kmr_next(reader, &name);
	kmr_next(reader, &close);
	kmr_next(reader, &open);
	closed = kmr_is_mark(&close, '>');
	opened = kmr_is_mark(&open, '{');
	if (!closed || !opened)
		return EINVAL;
	if (name.kind != KMR_TOKEN_WORD || name.length >= KMR_NAME_SIZE)
		return EINVAL;

	/* Takes the type's name and the symbol list up to the closing brace. */
	memset(&symbols, 0, sizeof(symbols));
	typed = 0;
	type = KMR_ONE_LEVEL;
	for (;;) {
		/* A key cut short is broken. */
		kmr_next(reader, &token);
		if (token.kind == KMR_TOKEN_END)
			return EINVAL;

		/* The closing brace ends the key. */
		ends = kmr_is_mark(&token, '}');
		if (ends)
			break;

		/* A key has no block of its own. */
		nested = kmr_is_mark(&token, '{');
		if (nested)
			return EINVAL;

		/* The only string in a key is its type. */
		if (token.kind == KMR_TOKEN_STRING) {
			type = kmr_type_named(&token);
			typed = 1;
			continue;
		}

		/* A bracket holds symbols, or the group number of "type[group1] =". */
		bracket = kmr_is_mark(&token, '[');
		if (!bracket)
			continue;
		error = kmr_read_list(reader, &list);
		if (error != 0)
			return error;
		after = reader->offset;
		kmr_next(reader, &token);
		index = kmr_is_mark(&token, '=');
		reader->offset = after;
		if (!index)
			symbols = list;
	}

	/* A key whose name has no code cannot be typed, so it is left out. */
	code = 0U;
	for (i = 0; i < reader->name_count; i++) {
		length = strlen(reader->names[i]);
		if (length != name.length)
			continue;
		difference = memcmp(reader->names[i], name.start, length);
		if (difference == 0) {
			code = reader->codes[i];
			break;
		}
	}

	/* No name matched. */
	if (i == reader->name_count)
		return 0;

	/* Without a type given, the symbols say it. */
	if (!typed)
		type = kmr_type_of(&symbols);

	/* Stores the key. */
	keymap->type[code] = type;
	for (i = 0; i < KMR_LEVELS; i++)
		keymap->level[code][i] = symbols.value[i];
	(*keys)++;

	/* Succeeded: the key is in the keymap. */
	return 0;
}

/* After '[': reads the symbol names up to ']', keeping the first four. */
static int
kmr_read_list(
	struct kmr_reader *reader,
	struct kmr_symbols *symbols)
{
	struct kmr_token token;
	int ends;
	int comma;

	/* Starts with no symbols. */
	memset(symbols, 0, sizeof(*symbols));

	/* Takes each name; the commas only part them. */
	for (;;) {
		/* The closing bracket ends the list. */
		kmr_next(reader, &token);
		ends = kmr_is_mark(&token, ']');
		if (ends)
			break;

		/* A comma starts the next name. */
		comma = kmr_is_mark(&token, ',');
		if (comma)
			continue;

		/* Anything but a name, the end of the text included, is broken. */
		if (token.kind != KMR_TOKEN_WORD)
			return EINVAL;

		/* A fifth level and later are dropped. */
		if (symbols->count < KMR_LEVELS) {
			kmr_symbol(&token, &symbols->value[symbols->count], &symbols->keypad[symbols->count]);
			symbols->count++;
		}
	}

	/* Succeeded: the list is read. */
	return 0;
}

/* Gives the character of a symbol name, and whether it is a keypad digit or decimal point. */
static void
kmr_symbol(
	const struct kmr_token *token,
	uint32_t *value,
	unsigned char *keypad)
{
	const struct kmr_symbol_row *row;
	char character;
	int difference;

	/* Nothing until found. */
	*value = 0U;
	*keypad = 0U;

	/* A letter or a digit names itself. */
	if (token->length == 1U) {
		character = token->start[0];
		if (character >= 'a' && character <= 'z')
			*value = (unsigned char)character;
		else if (character >= 'A' && character <= 'Z')
			*value = (unsigned char)character;
		else if (character >= '0' && character <= '9')
			*value = (unsigned char)character;
		return;
	}

	/* Looks the longer name up; an unknown one types nothing. */
	row = bsearch(token,
		      kmr_symbol_rows,
		      sizeof(kmr_symbol_rows) / sizeof(kmr_symbol_rows[0]),
		      sizeof(kmr_symbol_rows[0]),
		      kmr_symbol_order);
	if (row == NULL)
		return;
	*value = row->value;

	/* The keypad's digits and its point make the key a keypad key. */
	if (token->length < 3U)
		return;
	difference = memcmp(token->start, "KP_", 3U);
	if (difference != 0)
		return;

	/* The other keypad names are the operators, which every level types. */
	if (*value >= '0' && *value <= '9')
		*keypad = 1U;
	else if (*value == '.')
		*keypad = 1U;
}

/* Orders a name in the text against a row of the symbol table, as strcmp does. */
static int
kmr_symbol_order(
	const void *wanted,
	const void *row)
{
	const struct kmr_token *token;
	const struct kmr_symbol_row *symbol;
	int difference;

	token = wanted;
	symbol = row;

	/* The letters the two share in length. */
	difference = strncmp(token->start, symbol->name, token->length);
	if (difference != 0)
		return difference;

	/* A name that goes on past the text's is the greater one. */
	if (symbol->name[token->length] != '\0')
		return -1;

	/* Succeeded: the same name. */
	return 0;
}

/* Gives the type a type name stands for; an unknown name is read as two levels. */
static unsigned char
kmr_type_named(
	const struct kmr_token *token)
{
	static const char *const names[] = {
		"ONE_LEVEL",
		"TWO_LEVEL",
		"ALPHABETIC",
		"THREE_LEVEL",
		"FOUR_LEVEL",
		"FOUR_LEVEL_ALPHABETIC",
		"KEYPAD"
	};
	size_t length;
	size_t i;
	int difference;

	/* The names are in the order of the types. */
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		length = strlen(names[i]);
		if (length != token->length)
			continue;
		difference = memcmp(names[i], token->start, length);
		if (difference == 0)
			return (unsigned char)i;
	}

	/* Succeeded: a type not known here. */
	return KMR_TWO_LEVEL;
}

/* Gives the type XKB gives a key whose type is not written. */
static unsigned char
kmr_type_of(
	const struct kmr_symbols *symbols)
{
	uint32_t upper;
	int letter;

	/* One symbol or none has one level. */
	if (symbols->count <= 1U)
		return KMR_ONE_LEVEL;

	/* A small letter followed by its capital is a letter key. */
	upper = kmr_upper(symbols->value[0]);
	letter = 0;
	if (upper != symbols->value[0] && upper == symbols->value[1])
		letter = 1;

	/* More than two symbols use AltGr. */
	if (symbols->count > 2U) {
		if (letter)
			return KMR_FOUR_LEVEL_ALPHABETIC;
		return KMR_FOUR_LEVEL;
	}

	/* Two symbols: letters, the keypad, or Shift alone. */
	if (letter)
		return KMR_ALPHABETIC;
	if (symbols->keypad[0] != 0U || symbols->keypad[1] != 0U)
		return KMR_KEYPAD;

	/* Succeeded: Shift alone. */
	return KMR_TWO_LEVEL;
}

/* Gives the capital of a small letter of Latin-1 or of the micro sign; any other character is itself. */
static uint32_t
kmr_upper(
	uint32_t character)
{
	/* The ASCII letters. */
	if (character >= 'a' && character <= 'z')
		return character - 0x20U;

	/* The letters of Latin-1, where 0xf7 is the division sign. */
	if (character >= 0xe0U && character <= 0xfeU && character != 0xf7U)
		return character - 0x20U;

	/* The capital of y with diaeresis is outside Latin-1. */
	if (character == 0xffU)
		return 0x178U;

	/* The micro sign's capital is the Greek Mu, as libxkbcommon has it. */
	if (character == 0xb5U)
		return 0x39cU;

	/* Succeeded: no capital. */
	return character;
}

/* Gives the level, from 0, that a type picks under the modifiers. */
static unsigned
kmr_level(
	unsigned char type,
	uint32_t modifiers)
{
	unsigned shift;
	unsigned lock;
	unsigned level3;
	unsigned num;

	/* Which of the modifiers are in effect. */
	shift = 0U;
	if ((modifiers & KMR_SHIFT) != 0U)
		shift = 1U;
	lock = 0U;
	if ((modifiers & KMR_LOCK) != 0U)
		lock = 1U;
	level3 = 0U;
	if ((modifiers & KMR_LEVEL3) != 0U)
		level3 = 1U;
	num = 0U;
	if ((modifiers & KMR_NUM) != 0U)
		num = 1U;

	/* The level each type gives them. */
	switch (type) {
	case KMR_TWO_LEVEL:
		return shift;
	case KMR_ALPHABETIC:
		return shift ^ lock;
	case KMR_THREE_LEVEL:
		if (shift != 0U && level3 != 0U)
			return 0U;
		if (level3 != 0U)
			return 2U;
		return shift;
	case KMR_FOUR_LEVEL:
		return shift + 2U * level3;
	case KMR_FOUR_LEVEL_ALPHABETIC:
		return (shift ^ lock) + 2U * level3;
	case KMR_KEYPAD:
		return shift ^ num;
	default:
		break;
	}

	/* Succeeded: one level only. */
	return 0U;
}

/* Gives the symbol a key has under the modifiers, with Caps Lock applied; 0 for none. */
static uint32_t
kmr_value(
	const struct kmr_keymap *keymap,
	uint32_t key,
	uint32_t modifiers)
{
	unsigned char type;
	unsigned level;
	uint32_t value;

	/* Codes beyond the keymap type nothing. */
	if (key >= KMR_KEYS)
		return 0U;

	/* The symbol of the level. */
	type = keymap->type[key];
	level = kmr_level(type, modifiers);
	value = keymap->level[key][level];

	/* Types that count Caps Lock have used it; elsewhere it still capitalizes a letter. */
	if ((modifiers & KMR_LOCK) != 0U &&
	    type != KMR_ALPHABETIC &&
	    type != KMR_FOUR_LEVEL_ALPHABETIC)
		value = kmr_upper(value);

	/* Succeeded: the symbol. */
	return value;
}

/* Tells whether a code is a modifier or lock key. */
static int
kmr_is_modifier(
	uint32_t key)
{
	/* The modifier keys. */
	switch (key) {
	case KMR_KEY_LEFTCTRL:
	case KMR_KEY_LEFTSHIFT:
	case KMR_KEY_RIGHTSHIFT:
	case KMR_KEY_LEFTALT:
	case KMR_KEY_CAPSLOCK:
	case KMR_KEY_NUMLOCK:
	case KMR_KEY_SCROLLLOCK:
	case KMR_KEY_RIGHTCTRL:
	case KMR_KEY_RIGHTALT:
	case KMR_KEY_LEFTMETA:
	case KMR_KEY_RIGHTMETA:
		return 1;
	default:
		break;
	}

	/* Succeeded: any other key. */
	return 0;
}

/* Tells whether a code is a key of the keypad. */
static int
kmr_is_keypad(
	uint32_t key)
{
	/* The keypad's keys are the run from 7 to the point, and three apart from it. */
	if (key == KMR_KEY_KPASTERISK)
		return 1;
	if (key >= KMR_KEY_KP7 && key <= KMR_KEY_KPDOT)
		return 1;
	if (key == KMR_KEY_KPENTER)
		return 1;
	if (key == KMR_KEY_KPSLASH)
		return 1;

	/* Succeeded: a key of the main block or elsewhere. */
	return 0;
}

/* Gives the character Control turns one into, as libxkbcommon does; 0 types nothing. */
static uint32_t
kmr_control(
	uint32_t character)
{
	/* The columns from '@' to '~', and the space, keep their low five bits. */
	if ((character >= '@' && character < 0x7fU) || character == ' ')
		return character & 0x1fU;

	/* The digits that stand for the control characters without a letter. */
	if (character == '2')
		return 0U;
	if (character >= '3' && character <= '7')
		return character - ('3' - 0x1bU);
	if (character == '8')
		return 0x7fU;
	if (character == '/')
		return 0x1fU;

	/* Succeeded: Control leaves it as it is. */
	return character;
}

/* Gives the character an accent and a character compose into, or 0. */
static uint32_t
kmr_compose(
	uint32_t accent,
	uint32_t character)
{
	size_t i;

	/* Looks for the pair. */
	for (i = 0; i < sizeof(kmr_compose_rows) / sizeof(kmr_compose_rows[0]); i++) {
		if (kmr_compose_rows[i].accent == accent && kmr_compose_rows[i].base == character)
			return kmr_compose_rows[i].composed;
	}

	/* Succeeded: they do not compose. */
	return 0U;
}
