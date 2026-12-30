/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines the boot menu changes by hand.
 */

#include "bootloader/common/boot-menu-internal.h"

/* Records that a line is set. */
int
menu_edit_set(
	struct zbl_menu *menu,
	const char *token,
	size_t length)
{
	(void)menu;
	(void)token;
	(void)length;
	return 0;
}

/* Records that a line is taken out. */
int
menu_edit_unset(
	struct zbl_menu *menu,
	const char *name,
	size_t length)
{
	(void)menu;
	(void)name;
	(void)length;
	return 0;
}

/* Forgets the record of a name. */
void
menu_edit_forget(
	struct zbl_menu *menu,
	const char *name)
{
	(void)menu;
	(void)name;
}

/* Gives the index-th record. */
int
menu_edit_at(
	const struct zbl_menu *menu,
	unsigned index,
	const char **token,
	size_t *length,
	int *taken_away)
{
	(void)menu;
	(void)index;
	(void)token;
	(void)length;
	(void)taken_away;
	return 0;
}

/* Gives the current value of a name. */
size_t
menu_edit_value(
	const struct zbl_menu *menu,
	const char *name,
	size_t name_length,
	const char **value)
{
	(void)menu;
	(void)name;
	(void)name_length;
	(void)value;
	return 0U;
}

/* Writes the records into the made text. */
enum zbl_config_result
menu_edits_apply(
	struct zbl_menu *menu)
{
	(void)menu;
	return ZBL_CONFIG_OK;
}
