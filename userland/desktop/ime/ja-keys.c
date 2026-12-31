/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of the Japanese engine, after the default keys of ATOK.
 *
 * Kana are typed in romaji.  While they are composed, Space, Henkan, Up,
 * Ctrl+Up and Ctrl+Down convert the whole composition; Enter, Down,
 * Ctrl+M and Ctrl+N commit it as it is.  Left and Right (Ctrl+K and Ctrl+L)
 * move the cursor, and Ctrl+Left and Ctrl+Right take it to the start and
 * the end; Backspace or Ctrl+H deletes the character before it, Delete or
 * Ctrl+G the one after, and Escape drops it all.  F6 to F10 give the forms; Ctrl+U,
 * I, O and P are F6 to F9, and Ctrl with the key at the place of the US
 * keyboard's [ (the Japanese keyboard's @) is F10.  A letter typed with
 * shift starts a word in letters.
 *
 * While a conversion is shown, Space, Shift+Space and Ctrl+Down give the next
 * candidate and Up and Ctrl+Up the one before; the window opens the first time
 * another candidate is asked for.  Henkan and Shift+Henkan then turn its
 * pages, and 1 to 9 choose a candidate on the page and commit up to the
 * segment in focus.  Left and Right (Ctrl+K and Ctrl+L) make the segment in
 * focus shorter or longer, after which it and those after it show the
 * characters typed until Space converts them; with shift they move the focus,
 * and Ctrl+Left and Ctrl+Right move it to the first and the last segment.
 * Down and Ctrl+N commit up to the segment in focus and Enter or Ctrl+M all;
 * Backspace and Ctrl+H go back to the kana and Escape drops it all.  A
 * character typed commits and starts anew.
 *
 * Shift+Down commits the first character, while kana are being typed too.
 * In a conversion Delete and Ctrl+G delete the first character of the
 * segment in focus and Shift+Delete the whole segment; Page Down commits its
 * first character alone and Page Up its last.  A form asked for again goes
 * on: katakana turns back to hiragana a character at a time from the end,
 * and the letters go to capitals and to a capital first letter.
 *
 * With nothing composed, in a conversion nothing was typed into since, or on
 * kana an earlier Ctrl+Backspace gave back that nothing has touched since,
 * Ctrl+Backspace takes back the newest commit; with nothing composed and
 * nothing to take back it goes on to the application.
 *
 * The keys of ATOK that have no operation here are swallowed while something
 * is composed, so that they do not reach the application; any other key with
 * Ctrl, Alt or Super commits and goes on.  Modifier keys themselves do
 * nothing.  This file binds keys to the operations of ja-engine.c,
 * ja-edit.c and ja-undo.c and nothing else, so that another way of converting
 * replaces it alone.
 */

#include "ja.h"

/*
 * The codes Ctrl+Left and Ctrl+Right stand for in the other tables: the
 * start and the end of a composition, the first and the last segment of a
 * conversion.  They are past every evdev code.
 */
#define KEYS_CODE_EDGE_FIRST	0x10000U
#define KEYS_CODE_EDGE_LAST	0x10001U

/*
 * One key, with the modifiers held, that ATOK uses for something this
 * engine does not do.  It is swallowed while something is composed.  A
 * code of 0 means the character names the key.
 */
struct keys_discarded {
	uint32_t code;
	uint32_t character;
	uint32_t modifiers;
};

/*
 * The keys swallowed while something is composed.  The table is never
 * written; it is read on each key pressed while something is composed,
 * after the control table, and one line adds or takes a key.
 */
static const struct keys_discarded keys_discarded_table[] = {
	{ IME_KEY_BACKSPACE, 0, IME_MOD_SHIFT },
	{ IME_KEY_F6, 0, IME_MOD_SHIFT },
	{ IME_KEY_MUHENKAN, 0, IME_MOD_SHIFT },
	{ IME_KEY_TAB, 0, IME_MOD_CTRL },
	{ IME_KEY_SPACE, 0, IME_MOD_CTRL },
	{ IME_KEY_DELETE, 0, IME_MOD_CTRL },
	{ IME_KEY_PAGE_UP, 0, IME_MOD_CTRL },
	{ IME_KEY_PAGE_DOWN, 0, IME_MOD_CTRL },
	{ IME_KEY_HOME, 0, IME_MOD_CTRL },
	{ IME_KEY_END, 0, IME_MOD_CTRL },
	{ IME_KEY_INSERT, 0, IME_MOD_CTRL },
	{ IME_KEY_F7, 0, IME_MOD_CTRL },
	{ IME_KEY_F8, 0, IME_MOD_CTRL },
	{ IME_KEY_F9, 0, IME_MOD_CTRL },
	{ IME_KEY_F10, 0, IME_MOD_CTRL },
	{ IME_KEY_F11, 0, IME_MOD_CTRL },
	{ IME_KEY_F12, 0, IME_MOD_CTRL },
	{ 0, 'j', IME_MOD_CTRL },
	{ IME_KEY_HENKAN, 0, IME_MOD_CTRL },
	{ IME_KEY_MUHENKAN, 0, IME_MOD_CTRL },
	{ IME_KEY_MUHENKAN, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ 0, 'M', IME_MOD_CTRL | IME_MOD_SHIFT },
	{ 0, 'R', IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_PAGE_UP, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_PAGE_DOWN, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_END, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_INSERT, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_F10, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_F11, 0, IME_MOD_CTRL | IME_MOD_SHIFT },
	{ IME_KEY_F12, 0, IME_MOD_CTRL | IME_MOD_SHIFT }
};

static void keys_act(struct ja_core *core, const struct ime_key *key, struct ime_output *out);
static void keys_type(struct ja_core *core, const struct ime_key *key, struct ime_output *out);
static bool keys_modifier(uint32_t code);
static bool keys_control(const struct ime_key *key, struct ime_key *stands_for);
static bool keys_unused(const struct ime_key *key);
static bool keys_is_printable(const struct ime_key *key);
static bool keys_is_upper(uint32_t character);
static bool keys_form(struct ja_core *core, uint32_t code);
static void keys_converting(struct ja_core *core, const struct ime_key *key, struct ime_output *out);
static void keys_composing(struct ja_core *core, const struct ime_key *key, struct ime_output *out);

/*
 * Acts on one key: types, converts, chooses or commits, or gives the key
 * back to the application.
 */
void
ja_keys_handle(
	struct ja_core *core,
	const struct ime_key *key,
	struct ime_output *out)
{
	bool composing;
	bool modifier;

	/* A modifier key does nothing of its own; with nothing composed the application hears it. */
	modifier = keys_modifier(key->code);
	if (modifier) {
		composing = ja_core_composing(core);
		if (!composing)
			out->pass_key = true;

		/* The key does nothing else. */
		return;
	}

	/* Any other key acts on what is composed, or starts something. */
	keys_act(core, key, out);

	/* A key that goes on to the application may change its text: no commit can be taken back after it. */
	if (out->pass_key)
		ja_undo_discard(core);
}

/*
 * Acts on a key that is not a modifier.
 */
static void
keys_act(
	struct ja_core *core,
	const struct ime_key *key,
	struct ime_output *out)
{
	struct ime_key stands_for;
	uint32_t held;
	bool composing;
	bool printable;
	bool taken;

	/* What the key does depends on whether anything is composed. */
	composing = ja_core_composing(core);

	/* The modifiers held, which choose the table. */
	held = key->modifiers & (IME_MOD_SHIFT | IME_MOD_CTRL | IME_MOD_ALT | IME_MOD_SUPER);

	/*
	 * Ctrl+Backspace takes back the last commit, one for each press; with
	 * nothing to take back it goes on only with nothing composed.
	 */
	if (held == IME_MOD_CTRL && key->code == IME_KEY_BACKSPACE) {
		taken = ja_core_undo(core, out);
		if (taken)
			out->no_repeat = true;

		/* With nothing to take back and nothing composed, the application hears the key. */
		if (!taken && !composing)
			out->pass_key = true;

		/* Ctrl+Backspace goes no further. */
		return;
	}

	/* Ctrl alone with one of its keys acts as the key it stands for. */
	if (composing && held == IME_MOD_CTRL) {
		taken = keys_control(key, &stands_for);
		if (taken) {
			/* A combination that stands for nothing is swallowed. */
			if (stands_for.code == 0U)
				return;

			/* The other tables read it as the key it stands for. */
			key = &stands_for;
			held = 0;
		}
	}

	/* The other keys ATOK uses that have no operation here are swallowed, so that no shortcut runs. */
	if (composing) {
		taken = keys_unused(key);
		if (taken)
			return;
	}

	/* Any other shortcut commits what is composed and goes on to the application. */
	if ((held & (IME_MOD_CTRL | IME_MOD_ALT | IME_MOD_SUPER)) != 0U) {
		if (composing)
			ja_core_commit(core, out);

		/* The application then hears the shortcut. */
		out->pass_key = true;
		return;
	}

	/* A conversion has its own keys. */
	if (core->converting) {
		keys_converting(core, key, out);
		return;
	}

	/* So does a composition. */
	if (composing) {
		keys_composing(core, key, out);
		return;
	}

	/* With nothing composed, a character starts a composition (the space stays a space). */
	printable = keys_is_printable(key);
	if (printable && key->character != ' ') {
		keys_type(core, key, out);
		return;
	}

	/* Every other key is the application's. */
	out->pass_key = true;
}

/*
 * Types a printable key into the composition; a letter typed with shift
 * starts a word in letters.
 */
static void
keys_type(
	struct ja_core *core,
	const struct ime_key *key,
	struct ime_output *out)
{
	bool upper;
	bool latched;

	UNUSED_PARAMETER(out);

	/* A capital letter keeps what follows as letters until it is converted or committed. */
	upper = keys_is_upper(key->character);
	latched = ja_core_literal_latched(core);
	if (upper && !latched)
		ja_core_latch_literal(core);

	/* The character goes in; a full composition drops it. */
	(void)ja_core_type(core, (char)key->character);
}

/*
 * Tells whether a key is a modifier or Caps Lock.
 */
static bool
keys_modifier(
	uint32_t code)
{
	/* Each modifier key, left and right. */
	switch (code) {
	case IME_KEY_LEFTCTRL:
	case IME_KEY_LEFTSHIFT:
	case IME_KEY_RIGHTSHIFT:
	case IME_KEY_LEFTALT:
	case IME_KEY_CAPSLOCK:
	case IME_KEY_RIGHTCTRL:
	case IME_KEY_RIGHTALT:
	case IME_KEY_LEFTMETA:
	case IME_KEY_RIGHTMETA:
		return true;
	default:
		break;
	}

	/* Not a modifier. */
	return false;
}

/*
 * Looks a key pressed with Ctrl alone up in the control table, and gives
 * the key without modifiers it stands for (code 0 when it is only
 * swallowed).
 *
 * Returns false when the table does not have it.
 */
static bool
keys_control(
	const struct ime_key *key,
	struct ime_key *stands_for)
{
	uint32_t code;

	/* The letters that stand for another key, then the keys told by their codes. */
	switch (key->character) {
	case 'h':
		code = IME_KEY_BACKSPACE;
		break;
	case 'm':
		code = IME_KEY_ENTER;
		break;
	case 'n':
		code = IME_KEY_DOWN;
		break;
	case 'g':
		code = IME_KEY_DELETE;
		break;
	case 'k':
		code = IME_KEY_LEFT;
		break;
	case 'l':
		code = IME_KEY_RIGHT;
		break;
	case 'u':
		code = IME_KEY_F6;
		break;
	case 'i':
		code = IME_KEY_F7;
		break;
	case 'o':
		code = IME_KEY_F8;
		break;
	case 'p':
		code = IME_KEY_F9;
		break;
	default:
		/* The key at the place of the US keyboard's [, and the named keys. */
		switch (key->code) {
		case IME_KEY_AT:
			code = IME_KEY_F10;
			break;
		case IME_KEY_DOWN:
			/* Converts, or gives the next candidate, as Space does. */
			code = IME_KEY_SPACE;
			break;
		case IME_KEY_UP:
			code = IME_KEY_UP;
			break;
		case IME_KEY_ENTER:
		case IME_KEY_KP_ENTER:
			code = IME_KEY_ENTER;
			break;
		case IME_KEY_LEFT:
			code = KEYS_CODE_EDGE_FIRST;
			break;
		case IME_KEY_RIGHT:
			code = KEYS_CODE_EDGE_LAST;
			break;
		default:
			return false;
		}

		break;
	}

	/* The key as the other tables read it: no modifiers and no character. */
	stands_for->code = code;
	stands_for->character = 0;
	stands_for->modifiers = 0;

	/* Succeeded: the table has the key. */
	return true;
}

/*
 * Tells whether a key, with its modifiers, is one ATOK uses for something
 * this engine does not do.
 */
static bool
keys_unused(
	const struct ime_key *key)
{
	const struct keys_discarded *entry;
	uint32_t held;
	size_t i;

	/* A key held with Alt or Super matches no entry. */
	held = key->modifiers & (IME_MOD_SHIFT | IME_MOD_CTRL | IME_MOD_ALT | IME_MOD_SUPER);

	/* Looks each entry of the table up. */
	for (i = 0; i < sizeof(keys_discarded_table) / sizeof(keys_discarded_table[0]); i++) {
		entry = &keys_discarded_table[i];
		if (entry->modifiers != held)
			continue;

		/* A key named by its code. */
		if (entry->code != 0U && entry->code == key->code)
			return true;

		/* A key named by its character. */
		if (entry->code == 0U && entry->character == key->character)
			return true;
	}

	/* Not in the table. */
	return false;
}

/*
 * Tells whether a key types a printable ASCII character.
 */
static bool
keys_is_printable(
	const struct ime_key *key)
{
	/* Below the space. */
	if (key->character < 0x20U)
		return false;

	/* Past the tilde. */
	if (key->character > 0x7eU)
		return false;

	/* A printable character. */
	return true;
}

/*
 * Tells whether a character is a capital letter.
 */
static bool
keys_is_upper(
	uint32_t character)
{
	/* Below A. */
	if (character < 'A')
		return false;

	/* Past Z. */
	if (character > 'Z')
		return false;

	/* A capital letter. */
	return true;
}

/*
 * Gives the form a function key asks for (F6 hiragana, F7 katakana, F8
 * half-width katakana, F9 full-width letters, F10 half-width letters).
 *
 * Returns whether the key was one of them.
 */
static bool
keys_form(
	struct ja_core *core,
	uint32_t code)
{
	/* Each function key's form. */
	switch (code) {
	case IME_KEY_F6:
		ja_core_apply_form(core, JA_FORM_HIRAGANA);
		return true;
	case IME_KEY_F7:
		ja_core_apply_form(core, JA_FORM_KATAKANA);
		return true;
	case IME_KEY_F8:
		ja_core_apply_form(core, JA_FORM_HALF_KATAKANA);
		return true;
	case IME_KEY_F9:
		ja_core_apply_form(core, JA_FORM_FULL_ASCII);
		return true;
	case IME_KEY_F10:
		ja_core_apply_form(core, JA_FORM_HALF_ASCII);
		return true;
	default:
		break;
	}

	/* Not a form key. */
	return false;
}

/*
 * Acts on a key while a conversion is shown.
 */
static void
keys_converting(
	struct ja_core *core,
	const struct ime_key *key,
	struct ime_output *out)
{
	int step;
	bool shift;
	bool handled;
	bool printable;
	bool window;

	/* Shift changes what several keys do. */
	shift = false;
	if ((key->modifiers & IME_MOD_SHIFT) != 0U)
		shift = true;

	/* The function keys give forms. */
	handled = keys_form(core, key->code);
	if (handled)
		return;

	/* The keys of a conversion. */
	switch (key->code) {
	case IME_KEY_SPACE:
		/* The next candidate, with shift too. */
		ja_core_next_candidate(core, 1);
		return;
	case IME_KEY_DOWN:
		/* Commits up to the segment in focus; with shift, the first character. */
		if (shift) {
			ja_core_commit_char(core, out);
		} else {
			ja_core_commit_focus(core, out);
		}

		/* The commit is done. */
		return;
	case IME_KEY_DELETE:
		/* The first character of the segment in focus; with shift, the segment.  Held, it acts once. */
		out->no_repeat = true;
		if (shift) {
			ja_core_delete_focus(core);
		} else {
			ja_core_delete(core);
		}

		/* The deletion is done. */
		return;
	case KEYS_CODE_EDGE_FIRST:
		/* The focus to the first segment. */
		ja_core_focus_edge(core, -1);
		return;
	case KEYS_CODE_EDGE_LAST:
		/* The focus to the last segment. */
		ja_core_focus_edge(core, 1);
		return;
	case IME_KEY_HENKAN:
		/* Forward, or back with shift. */
		step = 1;
		if (shift)
			step = -1;

		/* A page of the open window, or else a candidate. */
		window = ja_core_window_open(core);
		if (window) {
			ja_core_next_page(core, step);
		} else {
			ja_core_next_candidate(core, step);
		}

		/* The candidate or page is shown. */
		return;
	case IME_KEY_UP:
		/* The candidate before. */
		ja_core_next_candidate(core, -1);
		return;
	case IME_KEY_PAGE_DOWN:
		/* The first character of the segment alone; with shift, no operation.  Held, it acts once. */
		out->no_repeat = true;
		if (!shift)
			ja_core_commit_edge(core, false, out);

		/* Nothing more follows the commit. */
		return;
	case IME_KEY_PAGE_UP:
		/* The last character of the segment alone; with shift, no operation.  Held, it acts once. */
		out->no_repeat = true;
		if (!shift)
			ja_core_commit_edge(core, true, out);

		/* Nothing more follows the commit. */
		return;
	case IME_KEY_LEFT:
		/* A shorter segment; with shift, the segment before. */
		if (shift) {
			ja_core_move_focus(core, -1);
		} else {
			ja_core_resize_focus(core, -1);
		}

		/* The focus or its length has changed. */
		return;
	case IME_KEY_RIGHT:
		/* A longer segment; with shift, the segment after. */
		if (shift) {
			ja_core_move_focus(core, 1);
		} else {
			ja_core_resize_focus(core, 1);
		}

		/* The focus or its length has changed. */
		return;
	case IME_KEY_ENTER:
	case IME_KEY_KP_ENTER:
		/* Commits the whole conversion. */
		ja_core_commit(core, out);
		return;
	case IME_KEY_ESCAPE:
		/* Drops the composition, not only its conversion. */
		ja_core_clear(core);
		return;
	case IME_KEY_BACKSPACE:
		/* Back to the kana. */
		ja_core_cancel_conversion(core);
		return;
	default:
		break;
	}

	/*
	 * A number, of the top row or the keypad, chooses a candidate on the
	 * open window's page and commits up to the segment in focus.  Held,
	 * it does not go on to choose in the segments after.
	 */
	if (key->character >= '1' && key->character <= '9') {
		handled = ja_core_select_on_page(core, key->character - '1');
		if (handled) {
			ja_core_commit_focus(core, out);
			out->no_repeat = true;
			return;
		}
	}

	/* An open window swallows 0, which would ask ATOK for another list of candidates. */
	window = ja_core_window_open(core);
	if (window && key->character == '0')
		return;

	/* A character commits the conversion and starts the next composition. */
	printable = keys_is_printable(key);
	if (printable && key->character != ' ') {
		ja_core_commit(core, out);
		keys_type(core, key, out);
		return;
	}

	/* Any other key is swallowed, so that it does not act beside the conversion. */
}

/*
 * Acts on a key while kana are being typed.
 */
static void
keys_composing(
	struct ja_core *core,
	const struct ime_key *key,
	struct ime_output *out)
{
	bool shift;
	bool handled;
	bool printable;

	/* Shift turns several keys into no operation. */
	shift = false;
	if ((key->modifiers & IME_MOD_SHIFT) != 0U)
		shift = true;

	/* The function keys give forms. */
	handled = keys_form(core, key->code);
	if (handled)
		return;

	/* The keys of a composition. */
	switch (key->code) {
	case IME_KEY_SPACE:
	case IME_KEY_HENKAN:
		/* Converts the whole composition. */
		(void)ja_core_convert(core);
		return;
	case IME_KEY_UP:
		/* Up converts too; with shift it has no operation. */
		if (!shift)
			(void)ja_core_convert(core);

		/* The conversion, if any, is shown. */
		return;
	case IME_KEY_DOWN:
		/* Commits the part up to the focus, which while composing is all of it; with shift, the first character. */
		if (shift) {
			ja_core_commit_char(core, out);
		} else {
			ja_core_commit(core, out);
		}

		/* The commit is done. */
		return;
	case IME_KEY_ENTER:
	case IME_KEY_KP_ENTER:
		/* Commits the kana as they are. */
		ja_core_commit(core, out);
		return;
	case IME_KEY_ESCAPE:
		/* Drops the composition. */
		ja_core_clear(core);
		return;
	case IME_KEY_BACKSPACE:
		/* The character before the cursor. */
		ja_core_backspace(core);
		return;
	case IME_KEY_DELETE:
		/* The character after the cursor; with shift, no operation. */
		if (!shift)
			ja_core_delete(core);

		/* The deletion is done. */
		return;
	case IME_KEY_LEFT:
		/* The cursor; with shift, no operation. */
		if (!shift)
			ja_core_move_caret(core, -1);

		/* The cursor has moved, or nothing was asked for. */
		return;
	case IME_KEY_RIGHT:
		/* The cursor the other way; with shift, no operation. */
		if (!shift)
			ja_core_move_caret(core, 1);

		/* The cursor has moved, or nothing was asked for. */
		return;
	case KEYS_CODE_EDGE_FIRST:
		/* The cursor to the start. */
		ja_core_caret_edge(core, -1);
		return;
	case KEYS_CODE_EDGE_LAST:
		/* The cursor to the end. */
		ja_core_caret_edge(core, 1);
		return;
	default:
		break;
	}

	/* A character goes into the composition. */
	printable = keys_is_printable(key);
	if (printable) {
		keys_type(core, key, out);
		return;
	}

	/* Any other key is swallowed while composing. */
}
