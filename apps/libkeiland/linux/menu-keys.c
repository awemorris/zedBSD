/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shortcuts of the menus of the layer for a plain Wayland compositor: how
 * one is written, which keysym a key event is, and which item it chooses.
 * Nothing here draws or touches Wayland.  The names and the matching follow
 * the menus of the Keiland compositor
 * (userland/desktop/wayland/menu-shell.c).
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-private.h"

#include <stdio.h>
#include <string.h>

/* The keysyms of '+' and of '=', which are on one key: '=' without Shift. */
#define MENU_KEYSYM_PLUS	0x2bU
#define MENU_KEYSYM_EQUAL	0x3dU

/* Values referenced: evdev's key codes (linux/input-event-codes.h) of Insert and of the function keys F1 to F10, F11 and F12. */
#define MENU_KEY_INSERT		110U
#define MENU_KEY_F1		59U
#define MENU_KEY_F11		87U
#define MENU_KEY_F12		88U

/*
 * One key that is known by its place on the keyboard rather than by the
 * character it types: its evdev code, its XKB keysym and the name a shortcut
 * of it is written with.
 */
struct menu_key {
	uint32_t code;
	uint32_t keysym;
	const char *name;
};

/*
 * The named keys, as the Keiland compositor names them.  Constant for the
 * whole program.  Two codes give Enter, so a name is found by the first row
 * of its keysym.
 */
static const struct menu_key menu_keys[] = {
	{ KL_KEY_ESC, 0xff1bU, "Esc" },
	{ KL_KEY_BACKSPACE, 0xff08U, "Backspace" },
	{ KL_KEY_TAB, 0xff09U, "Tab" },
	{ KL_KEY_ENTER, 0xff0dU, "Enter" },
	{ KL_KEY_KPENTER, 0xff0dU, "Enter" },
	{ KL_KEY_SPACE, 0x20U, "Space" },
	{ MENU_KEY_F1, 0xffbeU, "F1" },
	{ MENU_KEY_F1 + 1U, 0xffbfU, "F2" },
	{ MENU_KEY_F1 + 2U, 0xffc0U, "F3" },
	{ MENU_KEY_F1 + 3U, 0xffc1U, "F4" },
	{ MENU_KEY_F1 + 4U, 0xffc2U, "F5" },
	{ MENU_KEY_F1 + 5U, 0xffc3U, "F6" },
	{ MENU_KEY_F1 + 6U, 0xffc4U, "F7" },
	{ MENU_KEY_F1 + 7U, 0xffc5U, "F8" },
	{ MENU_KEY_F1 + 8U, 0xffc6U, "F9" },
	{ MENU_KEY_F1 + 9U, 0xffc7U, "F10" },
	{ MENU_KEY_F11, 0xffc8U, "F11" },
	{ MENU_KEY_F12, 0xffc9U, "F12" },
	{ KL_KEY_HOME, 0xff50U, "Home" },
	{ KL_KEY_UP, 0xff52U, "Up" },
	{ KL_KEY_PAGEUP, 0xff55U, "PgUp" },
	{ KL_KEY_LEFT, 0xff51U, "Left" },
	{ KL_KEY_RIGHT, 0xff53U, "Right" },
	{ KL_KEY_END, 0xff57U, "End" },
	{ KL_KEY_DOWN, 0xff54U, "Down" },
	{ KL_KEY_PAGEDOWN, 0xff56U, "PgDn" },
	{ MENU_KEY_INSERT, 0xff63U, "Ins" },
	{ KL_KEY_DELETE, 0xffffU, "Del" }
};

static void menu_append(char *text, size_t size, const char *part);
static const char *menu_key_name(uint32_t keysym, char *symbol);
static uint32_t menu_code_keysym(uint32_t code);
static uint32_t menu_text_keysym(const char *text, unsigned *modifiers);
static const struct menu_item *menu_match(const struct kl_menu *menu, uint32_t keysym, unsigned modifiers);
static int menu_usable(const struct kl_menu *menu, const struct menu_item *item);
static uint32_t menu_lower(uint32_t character);

/*
 * Writes an item's shortcut as it is shown ("Ctrl+Shift+T"), cut to the
 * buffer; an empty string for an item without one.  A buffer of no size is
 * not written.
 */
void
keiui_menu_shortcut_text(
	const struct menu_item *item,
	char *text,
	size_t size)
{
	const char *name;
	char symbol[2];

	/* No buffer, nothing to write. */
	if (size == 0U)
		return;

	/* The text starts empty, and an item without a shortcut keeps it so. */
	text[0] = '\0';
	if (item->keysym == 0U)
		return;

	/* The modifiers in a fixed order: Ctrl, Alt, Shift, Super. */
	if ((item->modifiers & KL_MENU_CTRL) != 0U)
		menu_append(text, size, "Ctrl+");
	if ((item->modifiers & KL_MENU_ALT) != 0U)
		menu_append(text, size, "Alt+");
	if ((item->modifiers & KL_MENU_SHIFT) != 0U)
		menu_append(text, size, "Shift+");
	if ((item->modifiers & KL_MENU_SUPER) != 0U)
		menu_append(text, size, "Super+");

	/* Then the key's name. */
	name = menu_key_name(item->keysym, symbol);
	menu_append(text, size, name);
}

/*
 * Tells the keysym of a key event, from its evdev code and the text it types,
 * in the terms of a shortcut: a letter small, with Shift kept in the
 * modifiers; another character as typed, with Shift taken out of them, for it
 * is in the character already.  Gives 0 for a key that is not known, and
 * leaves the modifiers then.  The modifiers' bits are those of KL_MOD_* and
 * KL_MENU_*, which are the same.
 */
uint32_t
keiui_menu_event_keysym(
	uint32_t code,
	const char *text,
	unsigned *modifiers)
{
	uint32_t keysym;

	/* A named key is told by its place, whatever it types. */
	keysym = menu_code_keysym(code);
	if (keysym != 0U)
		return keysym;

	/* Any other key is told by the character it types. */
	keysym = menu_text_keysym(text, modifiers);

	/* Succeeded: the keysym, or 0. */
	return keysym;
}

/*
 * Finds the item a shortcut chooses: the first one with that keysym and those
 * modifiers that is shown and enabled, with every submenu above it so, and
 * that is neither a submenu nor a separator; NULL when none is.  A letter is
 * the same in both cases.  '=' chooses an item of '+' when no item of '=' is
 * there, as the two are on one key.
 */
const struct menu_item *
keiui_menu_shortcut(
	const struct kl_menu *menu,
	uint32_t keysym,
	unsigned modifiers)
{
	const struct menu_item *item;
	uint32_t wanted;

	/* A key that is not known chooses nothing. */
	if (keysym == 0U)
		return NULL;

	/* An item of the key itself. */
	wanted = menu_lower(keysym);
	item = menu_match(menu, wanted, modifiers);
	if (item != NULL)
		return item;

	/* Only '=' stands for another key. */
	if (keysym != MENU_KEYSYM_EQUAL)
		return NULL;

	/* An item of '+', the character the same key gives with Shift. */
	item = menu_match(menu, MENU_KEYSYM_PLUS, modifiers);

	/* Succeeded: the item of '+', or NULL. */
	return item;
}

/* Appends a part to a text in a buffer of a size above 0, cutting what does not fit. */
static void
menu_append(
	char *text,
	size_t size,
	const char *part)
{
	size_t used;

	/* Writes behind what is there, which is always shorter than the buffer. */
	used = strlen(text);
	(void)snprintf(text + used, size - used, "%s", part);
}

/* Gives the name a keysym is written with: a named key's, a printable character itself with a letter in capitals, or "?".  symbol has room for 2. */
static const char *
menu_key_name(
	uint32_t keysym,
	char *symbol)
{
	unsigned index;

	/* A named key. */
	for (index = 0U; index < sizeof(menu_keys) / sizeof(menu_keys[0]); index++) {
		/* The first row with the keysym names it. */
		if (menu_keys[index].keysym == keysym)
			return menu_keys[index].name;
	}

	/* Only a printable character of ASCII can be written as itself. */
	if (keysym <= ' ' || keysym > '~')
		return "?";

	/* A letter is written as on the key, in capitals. */
	if (keysym >= 'a' && keysym <= 'z')
		keysym = keysym - 'a' + 'A';

	/* Succeeded: the character. */
	symbol[0] = (char)keysym;
	symbol[1] = '\0';
	return symbol;
}

/* Gives the keysym of a named key by its evdev code; 0 for any other key. */
static uint32_t
menu_code_keysym(
	uint32_t code)
{
	unsigned index;

	/* A search of the named keys. */
	for (index = 0U; index < sizeof(menu_keys) / sizeof(menu_keys[0]); index++) {
		/* The key with this code. */
		if (menu_keys[index].code == code)
			return menu_keys[index].keysym;
	}

	/* The key has no name. */
	return 0U;
}

/* Gives the keysym of the one character a key types, taking Shift out of the modifiers where the character holds it; 0 when unknown. */
static uint32_t
menu_text_keysym(
	const char *text,
	unsigned *modifiers)
{
	uint32_t character;
	size_t length;

	/* A key that types nothing, or more than one byte, is not known. */
	length = strlen(text);
	if (length != 1U)
		return 0U;

	/* With Ctrl held a letter types its control character, 1 for A to 26 for Z. */
	character = (unsigned char)text[0];
	if (character >= 1U && character <= 26U)
		return 'a' + character - 1U;

	/* No other byte outside the printable ASCII names a key. */
	if (character < ' ' || character > '~')
		return 0U;

	/* A capital is its small letter; the Shift that made it stays a modifier. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* A small letter is itself. */
	if (character >= 'a' && character <= 'z')
		return character;

	/* Shift chose any other character, and is part of it. */
	*modifiers &= ~KL_MENU_SHIFT;

	/* Succeeded: the character is its own keysym. */
	return character;
}

/* Finds the first usable item with a keysym (a letter small) and modifiers that a key can choose; NULL when none is. */
static const struct menu_item *
menu_match(
	const struct kl_menu *menu,
	uint32_t keysym,
	unsigned modifiers)
{
	const struct menu_item *item;
	uint32_t own;
	unsigned index;
	int usable;

	/* Every item with a shortcut, in the array's order. */
	for (index = 0U; index < menu->count; index++) {
		item = &menu->items[index];

		/* An item without a shortcut, or with other modifiers, is passed. */
		if (item->keysym == 0U || item->modifiers != modifiers)
			continue;

		/* So is an item of another key. */
		own = menu_lower(item->keysym);
		if (own != keysym)
			continue;

		/* A submenu or a separator reports no choice. */
		if (item->type == KL_MENU_ITEM_SUBMENU || item->type == KL_MENU_ITEM_SEPARATOR)
			continue;

		/* Nor does an item that cannot be chosen now. */
		usable = menu_usable(menu, item);
		if (usable)
			return item;
	}

	/* No usable item has the shortcut. */
	return NULL;
}

/* Tells whether an item and every submenu above it are shown and enabled. */
static int
menu_usable(
	const struct kl_menu *menu,
	const struct menu_item *item)
{
	/* Up the parents to the top level; the model keeps the chain whole and short. */
	while (item != NULL) {
		/* A hidden or disabled level makes the item unusable. */
		if (!item->visible || !item->enabled)
			return 0;

		/* The top is reached with every level usable. */
		if (item->parent == KL_MENU_ROOT)
			return 1;

		/* Up to the submenu it is in. */
		item = keiui_menu_find(menu, item->parent);
	}

	/* A chain that does not reach the top is not usable. */
	return 0;
}

/* Gives the small letter of a capital one of ASCII; any other value as it is. */
static uint32_t
menu_lower(
	uint32_t character)
{
	/* A capital. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* Succeeded: not a capital. */
	return character;
}
