/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of the menus of the layer for a plain Wayland compositor: the
 * shortcuts (how one is written, which keysym a key event is, and which item
 * it chooses), and the inputs of a window with a context menu.  The names and
 * the matching follow the menus of the Keiland compositor
 * (userland/desktop/wayland/menu-shell.c).
 *
 * A window's inputs come through keiui_menus_take as the program takes them
 * out of its queue, where the compositor moved the keyboard to the popups: the
 * arrows, Home and End move among the rows of the deepest popup, Right and
 * Left open and close a submenu, Enter and Space choose, Esc closes a level
 * and F10 the menu, and a letter or digit selects the next row starting with
 * it.  While a menu is open the program sees no key, pointer or text, and
 * neither does it see a release of a key the menu took, even one that comes
 * after it closed.  The keyboard's moves to the popups and back are not told
 * either; whether it came back is (menu-popup.c).
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-popup.h"

#include <stdio.h>
#include <string.h>

/* The keysyms of '+' and of '=', which are on one key: '=' without Shift. */
#define MENU_KEYSYM_PLUS	0x2bU
#define MENU_KEYSYM_EQUAL	0x3dU

/* Values referenced: evdev's key codes (linux/input-event-codes.h) of Insert and of the function keys F1, F10, F11 and F12. */
#define MENU_KEY_INSERT		110U
#define MENU_KEY_F1		59U
#define MENU_KEY_F10		68U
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
static int menu_take_swallowed(struct keiui_menus *menus, const struct kl_window_event *event);
static int menu_take_closed(struct keiui_menus *menus, const struct kl_window_event *event);
static void menu_key_press(struct keiui_menus *menus, const struct kl_window_event *event);
static void menu_key_letter(struct keiui_menus *menus, const char *text);
static void menu_key_select(struct keiui_menus *menus, uint32_t id);
static void menu_key_activate(struct keiui_menus *menus);
static void menu_key_submenu(struct keiui_menus *menus);
static int menu_key_taken(const struct keiui_menus *menus, uint32_t code);
static void menu_key_mark(struct keiui_menus *menus, uint32_t code, int taken);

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

/*
 * Takes an input the program is about to get when it is the menu's: 1 when
 * taken, 0 for the program.  The release of a key the menu took is taken even
 * after it closed; the keyboard's moves are taken while a menu is open or
 * settling, and only remembered; and while a menu is open, the keys are its
 * and the program gets no pointer or text.  A key that chooses may leave the
 * menus destroyed by the program.
 */
int
keiui_menus_take(
	struct keiui_menus *menus,
	const struct kl_window_event *event)
{
	int taken;

	/* A release goes with its press. */
	if (event->kind == KL_WINDOW_KEY && !event->pressed) {
		taken = menu_key_taken(menus, event->code);
		if (taken)
			menu_key_mark(menus, event->code, 0);
		return taken;
	}

	/* The keyboard going to the popups and back is not the program's; whether it came back is remembered. */
	if (event->kind == KL_WINDOW_FOCUS) {
		if (menus->depth == 0U && menus->settling == 0U && menus->lost == 0U)
			return 0;
		menus->lost = 0U;
		if (!event->pressed)
			menus->lost = 1U;
		return 1;
	}

	/* The press that closed a menu, and its release. */
	if (menus->swallow != 0U) {
		taken = menu_take_swallowed(menus, event);
		if (taken)
			return 1;
	}

	/* Without a menu open, only a repeat of a key the menu took is its. */
	if (menus->depth == 0U) {
		taken = menu_take_closed(menus, event);
		return taken;
	}

	/* What an open menu takes. */
	switch (event->kind) {
	case KL_WINDOW_KEY:
		/* Remembered for its release, and then carried out, which may end the menus. */
		if (!event->repeated)
			menu_key_mark(menus, event->code, 1);
		menu_key_press(menus, event);
		return 1;
	case KL_WINDOW_MOTION:
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
	case KL_WINDOW_BUTTON:
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		return 1;
	default:
		break;
	}

	/* The program's: a new size, a close and the like. */
	return 0;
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

/* Takes the press that closed a menu and then its release; 1 when it is one of them. */
static int
menu_take_swallowed(
	struct keiui_menus *menus,
	const struct kl_window_event *event)
{
	/* Only a button of the press waited for. */
	if (event->kind != KL_WINDOW_BUTTON || event->code != menus->swallow_button)
		return 0;

	/* The press itself, told by its serial. */
	if (menus->swallow == 1U) {
		if (!event->pressed || event->serial != menus->swallow_serial)
			return 0;
		menus->swallow = 2U;
		return 1;
	}

	/* Then its release; another press first means that it was lost, and that press is the program's. */
	if (event->pressed) {
		menus->swallow = 0U;
		return 0;
	}
	menus->swallow = 0U;

	/* Taken. */
	return 1;
}

/*
 * With no menu open: a repeat of a key the menu took is still its, and a new
 * press of one whose release never came is the program's again.
 */
static int
menu_take_closed(
	struct keiui_menus *menus,
	const struct kl_window_event *event)
{
	int taken;

	/* Only keys are remembered. */
	if (event->kind != KL_WINDOW_KEY)
		return 0;

	/* A key the menu did not take. */
	taken = menu_key_taken(menus, event->code);
	if (!taken)
		return 0;

	/* Held on after it closed the menu. */
	if (event->repeated)
		return 1;

	/* A new press: its release is the program's too. */
	menu_key_mark(menus, event->code, 0);
	return 0;
}

/*
 * Carries out a key of an open menu, on the deepest popup.  A held key
 * repeats the moves but neither chooses nor closes; a key with Control, Alt or
 * Super does nothing, and goes to no shortcut either.
 */
static void
menu_key_press(
	struct keiui_menus *menus,
	const struct kl_window_event *event)
{
	const struct menu_popup *popup;
	uint32_t id;

	/* Nothing of those with a modifier but Shift. */
	if ((event->modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Each key. */
	popup = &menus->popups[menus->depth - 1U];
	switch (event->code) {
	case KL_KEY_UP:
		id = keiui_menu_step(menus->menu, popup->parent, popup->selected, -1);
		menu_key_select(menus, id);
		return;
	case KL_KEY_DOWN:
		id = keiui_menu_step(menus->menu, popup->parent, popup->selected, 1);
		menu_key_select(menus, id);
		return;
	case KL_KEY_HOME:
		id = keiui_menu_step(menus->menu, popup->parent, 0U, 1);
		menu_key_select(menus, id);
		return;
	case KL_KEY_END:
		id = keiui_menu_step(menus->menu, popup->parent, 0U, -1);
		menu_key_select(menus, id);
		return;
	case KL_KEY_RIGHT:
		menu_key_submenu(menus);
		return;
	case KL_KEY_LEFT:
		/* Out of a submenu; the parent keeps its selection. */
		if (menus->depth > 1U)
			keiui_menus_close(menus, menus->depth - 1U);
		return;
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
	case KL_KEY_SPACE:
		if (!event->repeated)
			menu_key_activate(menus);
		return;
	case KL_KEY_ESC:
		/* One level at a time; the last one closes the menu. */
		if (event->repeated)
			return;
		if (menus->depth > 1U) {
			keiui_menus_close(menus, menus->depth - 1U);
		} else {
			keiui_menus_finish(menus);
		}
		return;
	case MENU_KEY_F10:
		if (!event->repeated)
			keiui_menus_finish(menus);
		return;
	default:
		break;
	}

	menu_key_letter(menus, event->text);
}

/* Selects the next row starting with the letter or digit a key types. */
static void
menu_key_letter(
	struct keiui_menus *menus,
	const char *text)
{
	const struct menu_popup *popup;
	uint32_t id;
	size_t length;
	int letter;

	/* One byte of ASCII, capitals as small letters. */
	length = strlen(text);
	if (length != 1U)
		return;
	letter = (unsigned char)text[0];
	if (letter >= 'A' && letter <= 'Z')
		letter += 'a' - 'A';

	/* Only a letter or a digit. */
	if ((letter < 'a' || letter > 'z') && (letter < '0' || letter > '9'))
		return;

	popup = &menus->popups[menus->depth - 1U];
	id = keiui_menu_letter(menus->menu, popup->parent, popup->selected, letter);
	menu_key_select(menus, id);
}

/* Selects a row of the deepest popup by a key, and scrolls it into sight; ID 0 selects nothing. */
static void
menu_key_select(
	struct keiui_menus *menus,
	uint32_t id)
{
	struct menu_popup *popup;

	/* A popup without a row to select keeps what it has. */
	if (id == 0U)
		return;

	popup = &menus->popups[menus->depth - 1U];
	popup->selected = id;
	popup->scroll = keiui_menu_scroll(menus->menu, popup->parent, id, popup->scroll, popup->full, popup->height);
	popup->dirty = 1U;
}

/* Enter or Space: a submenu opens on its first row, another row is chosen. */
static void
menu_key_activate(
	struct keiui_menus *menus)
{
	const struct menu_popup *popup;
	const struct menu_item *item;
	unsigned level;

	/* Nothing selected, nothing happens. */
	level = menus->depth - 1U;
	popup = &menus->popups[level];
	if (popup->selected == 0U)
		return;
	item = keiui_menu_find(menus->menu, popup->selected);
	if (item == NULL)
		return;

	/* A submenu opens as by Right. */
	if (item->type == KL_MENU_ITEM_SUBMENU) {
		menu_key_submenu(menus);
		return;
	}

	/* Chosen; the menus may be gone after it. */
	keiui_menus_choose(menus, level, popup->selected);
}

/* Right: the submenu of the selected row opens with its first row selected; any other row does nothing. */
static void
menu_key_submenu(
	struct keiui_menus *menus)
{
	const struct menu_popup *popup;
	const struct menu_item *item;
	uint32_t first;
	unsigned level;
	int selectable;

	/* Only a submenu's row that can be chosen. */
	level = menus->depth - 1U;
	popup = &menus->popups[level];
	if (popup->selected == 0U)
		return;
	item = keiui_menu_find(menus->menu, popup->selected);
	if (item == NULL || item->type != KL_MENU_ITEM_SUBMENU)
		return;
	selectable = keiui_menu_selectable(item);
	if (!selectable)
		return;

	/* Opened, unless it has no row or the levels are all used. */
	keiui_menus_open_child(menus, level, popup->selected);
	if (menus->depth <= level + 1U)
		return;

	popup = &menus->popups[level + 1U];
	first = keiui_menu_step(menus->menu, popup->parent, 0U, 1);
	menu_key_select(menus, first);
}

/* Reports whether the menu took the press of a key and waits for its release. */
static int
menu_key_taken(
	const struct keiui_menus *menus,
	uint32_t code)
{
	unsigned bit;

	/* A code past the bits is not remembered. */
	if (code >= MENU_TAKEN * 8U)
		return 0;

	bit = 1U << (code % 8U);
	if ((menus->taken[code / 8U] & bit) == 0U)
		return 0;

	/* Taken. */
	return 1;
}

/* Remembers (1) or forgets (0) that the menu took the press of a key. */
static void
menu_key_mark(
	struct keiui_menus *menus,
	uint32_t code,
	int taken)
{
	uint8_t bit;

	/* A code past the bits is not remembered, and its release is the program's. */
	if (code >= MENU_TAKEN * 8U)
		return;

	bit = (uint8_t)(1U << (code % 8U));
	if (taken) {
		menus->taken[code / 8U] |= bit;
	} else {
		menus->taken[code / 8U] &= (uint8_t)~bit;
	}
}
