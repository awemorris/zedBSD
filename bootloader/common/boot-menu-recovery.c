/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's screens of a recovery and of a start that failed.
 */

#include "bootloader/common/boot-menu-internal.h"

/*
 * Shows why a start failed and what can be done.
 */
enum zbl_menu_action
zbl_menu_fail(
	struct zbl_menu *menu,
	const char *reason,
	const struct zbl_config *tried)
{
	(void)menu;
	(void)reason;
	(void)tried;
	return ZBL_MENU_NONE;
}
