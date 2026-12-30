/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the boot menu share: moving between screens, making the
 * configuration from the choices, reading what a configuration names, and
 * putting texts together.
 */

#ifndef KERN_BOOTLOADER_BOOT_MENU_INTERNAL_H
#define KERN_BOOTLOADER_BOOT_MENU_INTERNAL_H

#include "bootloader/common/boot-menu.h"

/* The warnings that stop a boot or a save, in the order they are reported. */
#define MENU_PROBLEM_NONE 0
#define MENU_PROBLEM_KERNEL_MISSING 1
#define MENU_PROBLEM_DATA_MISSING 2
#define MENU_PROBLEM_NO_SYSTEM 3
#define MENU_PROBLEM_REFUSED 4
#define MENU_PROBLEM_UNUSABLE 5
#define MENU_PROBLEM_NOT_SAVABLE 6

/* A text being put together in a buffer; once cut it ends in "..." and takes no more. */
struct menu_text {
	char *bytes;
	size_t capacity;
	size_t length;
	int cut;
};

/*
 * What a configuration or the choices name as the system.
 *
 * The name of an image and the value of an unknown partition point into the
 * text they were read from and are not terminated.
 */
struct menu_system {
	enum zbl_menu_system_kind kind;
	unsigned partition;
	const char *name;
	size_t length;
};

/*
 * The kernel a configuration names.
 *
 * place is the partition's number or ZBL_BOOT_PLACE_FAT, and 0 when the
 * named file cannot be one of the list's.  name points at the part after the
 * last '/' of the value.
 */
struct menu_kernel {
	uint16_t place;
	const char *name;
	size_t length;
};

/* Moving between screens, in boot-menu.c. */
enum zbl_menu_action menu_go(struct zbl_menu *menu, enum zbl_menu_screen screen);
void menu_back(struct zbl_menu *menu);

/* Putting texts together, in boot-menu.c. */
void menu_text_start(struct menu_text *text, char *bytes, size_t capacity);
void menu_text(struct menu_text *text, const char *string);
void menu_text_bytes(struct menu_text *text, const char *bytes, size_t length);
void menu_number(struct menu_text *text, uint64_t number);

/* Making the configuration, in boot-menu-config.c. */
void menu_config_init(struct zbl_menu *menu);
void menu_rebuild(struct zbl_menu *menu);
void menu_base_set(struct zbl_menu *menu, const struct zbl_config *base);
int menu_before_offered(const struct zbl_menu *menu);
int menu_base_partition(const struct zbl_menu *menu);
void menu_system_of(const struct zbl_menu *menu, const struct zbl_config *config, struct menu_system *system);
void menu_system_effective(const struct zbl_menu *menu, struct menu_system *system);
void menu_kernel_of(const struct zbl_menu *menu, const struct zbl_config *config, struct menu_kernel *kernel);
void menu_kernel_shown(const struct zbl_menu *menu, struct menu_kernel *kernel);
size_t menu_data_of(const struct zbl_config *config, const char **name);
size_t menu_data_effective(const struct zbl_menu *menu, const char **name);
int menu_kernel_is(const struct menu_kernel *kernel, const struct zbl_boot_item *item);
int menu_name_is(const char *name, size_t length, const char *item);
void menu_choose_system_partition(struct zbl_menu *menu, unsigned partition);
void menu_choose_system_image(struct zbl_menu *menu, const char *image);
void menu_choose_kernel(struct zbl_menu *menu, const struct zbl_boot_item *item);
void menu_choose_data(struct zbl_menu *menu, const struct zbl_boot_item *item);

#endif
