/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The key the boot menu takes, shared by the firmware side that reads the
 * keyboard and the menu that acts on the keys.
 */

#ifndef KERN_BOOTLOADER_COMMON_MENU_KEY_H
#define KERN_BOOTLOADER_COMMON_MENU_KEY_H

/* What a key typed is: a character, a key with a name, or neither. */
enum zbl_menu_key_kind {
	ZBL_MENU_KEY_NONE = 0,
	ZBL_MENU_KEY_CHARACTER,
	ZBL_MENU_KEY_UP,
	ZBL_MENU_KEY_DOWN,
	ZBL_MENU_KEY_LEFT,
	ZBL_MENU_KEY_RIGHT,
	ZBL_MENU_KEY_HOME,
	ZBL_MENU_KEY_END,
	ZBL_MENU_KEY_PAGE_UP,
	ZBL_MENU_KEY_PAGE_DOWN,
	ZBL_MENU_KEY_ENTER,
	ZBL_MENU_KEY_ESCAPE,
	ZBL_MENU_KEY_BACKSPACE,
	ZBL_MENU_KEY_DELETE,
	ZBL_MENU_KEY_OTHER
};

/* One key typed: the character is set for CHARACTER only, and modifiers holds ZBL_BOOT_OVERRIDE_* bits. */
struct zbl_menu_key {
	enum zbl_menu_key_kind kind;
	char character;
	unsigned modifiers;
};

#endif
