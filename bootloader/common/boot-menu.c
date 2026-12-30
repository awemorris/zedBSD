/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "bootloader/common/boot-menu-internal.h"

void zbl_menu_init(struct zbl_menu *menu, const struct zbl_menu_machine *machine) { menu->machine = machine; menu->shown_count = 0; menu->selected = 0; }
enum zbl_menu_action zbl_menu_key(struct zbl_menu *menu, const struct zbl_menu_key *key) { (void)menu; (void)key; return ZBL_MENU_NONE; }
enum zbl_menu_action zbl_menu_second(struct zbl_menu *menu) { (void)menu; return ZBL_MENU_NONE; }
void zbl_menu_listed(struct zbl_menu *menu, int complete) { (void)menu; (void)complete; }
void zbl_menu_refuse(struct zbl_menu *menu, const char *text) { (void)menu; (void)text; }
void zbl_menu_page(const struct zbl_menu *menu, struct zbl_menu_page *page) { (void)menu; page->title = ""; page->sub = ""; page->warning = ""; page->line = ""; page->note = ""; page->enter = ""; page->space = ""; page->narrows = 0; page->rows = 0; page->selected = 0; }
void zbl_menu_row(const struct zbl_menu *menu, size_t index, struct zbl_menu_row *row) { (void)menu; (void)index; row->kind = ZBL_MENU_ROW_GAP; row->name[0] = 0; row->detail[0] = 0; }
const struct zbl_config *zbl_menu_result(const struct zbl_menu *menu) { (void)menu; return 0; }
