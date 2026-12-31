/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the boot menu share: moving between screens and making
 * their rows, making the configuration from the choices and from the lines
 * changed by hand, reading what a configuration names, and putting texts
 * together.
 */

#ifndef KERN_BOOTLOADER_BOOT_MENU_INTERNAL_H
#define KERN_BOOTLOADER_BOOT_MENU_INTERNAL_H

#include "bootloader/common/boot-menu-ok.h"

/* The warnings that stop a boot or a save, in the order they are reported. */
#define MENU_PROBLEM_NONE 0
#define MENU_PROBLEM_KERNEL_MISSING 1
#define MENU_PROBLEM_DATA_MISSING 2
#define MENU_PROBLEM_NO_SYSTEM 3
#define MENU_PROBLEM_REFUSED 4
#define MENU_PROBLEM_UNUSABLE 5
#define MENU_PROBLEM_NOT_SAVABLE 6

/* Why an image cannot be chosen where boot0= names another volume. */
#define MENU_TEXT_BOOT0_ELSEWHERE "boot0= names another partition, so an image cannot be chosen."

/* The row codes from here on are rows that cannot be selected. */
#define MENU_CODE_UNSELECTABLE 0x2000U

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

/* Moving between screens and making their rows, in boot-menu.c. */
enum zbl_menu_action menu_go(struct zbl_menu *menu, enum zbl_menu_screen screen);
enum zbl_menu_action menu_start_over(struct zbl_menu *menu, enum zbl_menu_screen screen);
void menu_back(struct zbl_menu *menu);
void menu_show(struct zbl_menu *menu);
void menu_show_add(struct zbl_menu *menu, unsigned code);
void menu_select_first(struct zbl_menu *menu);
void menu_row_name(struct zbl_menu_row *row, const char *name);
void menu_row_detail(struct zbl_menu_row *row, const char *detail);
void menu_partition_name(const struct zbl_menu *menu, unsigned partition, struct menu_text *text);
void menu_item_detail(const struct zbl_menu *menu, const struct zbl_boot_item *item, struct menu_text *text);
void menu_date(const struct zbl_menu *menu, struct menu_text *text, int64_t modified);

/* Putting texts together, in boot-menu.c. */
void menu_text_start(struct menu_text *text, char *bytes, size_t capacity);
void menu_text(struct menu_text *text, const char *string);
void menu_text_bytes(struct menu_text *text, const char *bytes, size_t length);
void menu_number(struct menu_text *text, uint64_t number);

/* Making the configuration, in boot-menu-config.c. */
void menu_config_init(struct zbl_menu *menu);
void menu_config_copy(struct zbl_config *to, const struct zbl_config *from);
int menu_config_same(const struct zbl_config *first, const struct zbl_config *second);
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
void menu_choose_system_other(struct zbl_menu *menu, const char *value);
void menu_choose_kernel(struct zbl_menu *menu, const struct zbl_boot_item *item);
void menu_choose_data(struct zbl_menu *menu, const struct zbl_boot_item *item);

/* The lines changed by hand, in boot-menu-edits.c.  None of these makes the configuration again. */
int menu_edit_set(struct zbl_menu *menu, const char *token, size_t length);
int menu_edit_unset(struct zbl_menu *menu, const char *name, size_t length);
void menu_edit_forget(struct zbl_menu *menu, const char *name);
int menu_edit_at(const struct zbl_menu *menu, unsigned index, const char **token, size_t *length, int *taken_away);
size_t menu_edit_value(const struct zbl_menu *menu, const char *name, size_t name_length, const char **value);
enum zbl_config_result menu_edits_apply(struct zbl_menu *menu);

/* The screens of the options, of typing them and of saving, in boot-menu-options.c. */
void menu_options_fill(struct zbl_menu *menu);
void menu_options_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
enum zbl_menu_action menu_options_enter(struct zbl_menu *menu, unsigned code);
int menu_options_key(struct zbl_menu *menu, const struct zbl_menu_key *key, enum zbl_menu_action *action);
void menu_extra_fill(struct zbl_menu *menu);
void menu_extra_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
enum zbl_menu_action menu_extra_enter(struct zbl_menu *menu, unsigned code);
int menu_extra_key(struct zbl_menu *menu, const struct zbl_menu_key *key, enum zbl_menu_action *action);
void menu_save_fill(struct zbl_menu *menu);
void menu_save_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
enum zbl_menu_action menu_save_enter(struct zbl_menu *menu, unsigned code);
void menu_save_sub(const struct zbl_menu *menu, struct menu_text *sub);

/* The screens of a recovery and of a failed start, in boot-menu-recovery.c. */
void menu_recovery_fill(struct zbl_menu *menu);
void menu_recovery_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
enum zbl_menu_action menu_recovery_enter(struct zbl_menu *menu, unsigned code);
const char *menu_recovery_warning(const struct zbl_menu *menu);
void menu_failed_fill(struct zbl_menu *menu);
void menu_failed_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
enum zbl_menu_action menu_failed_enter(struct zbl_menu *menu, unsigned code);
int menu_failed_key(struct zbl_menu *menu, const struct zbl_menu_key *key, enum zbl_menu_action *action);
int menu_failed_before_offered(const struct zbl_menu *menu);

/* The command line, in boot-menu-cli.c. */
void menu_cli_init(struct zbl_menu *menu);
int menu_cli_key(struct zbl_menu *menu, const struct zbl_menu_key *key, enum zbl_menu_action *action);
void menu_cli_refused(struct zbl_menu *menu, const char *text);
enum zbl_menu_action menu_cli_failed(struct zbl_menu *menu, const char *reason);

/* The names of the disks' table and the words of its lists, in boot-menu-disks.c. */
int menu_disks_ready(const struct zbl_menu *menu);
int menu_disks_path(struct zbl_ok_text word);
struct zbl_ok_text menu_disks_short(const struct zbl_menu *menu, struct zbl_ok_text word, char *room, size_t size);
int menu_disks_device(struct zbl_menu *menu, struct zbl_ok_text value, struct menu_text *why);
int menu_disks_other(const struct menu_system *system);
int menu_disks_name(const struct zbl_menu *menu, const struct menu_system *system, struct menu_text *text);
unsigned menu_disks_marked(const struct zbl_menu *menu);
int menu_disks_partitions(struct zbl_menu *menu, struct zbl_ok_text argument, struct menu_text *why);
int menu_disks_directory(struct zbl_menu *menu, struct zbl_ok_text argument, struct menu_text *why);
void menu_disks_row(const struct zbl_menu *menu, const struct zbl_menu_directory_item *item, struct menu_text *text);
int menu_disks_end(const struct zbl_menu *menu, enum zbl_menu_directory_end end, struct menu_text *text);
int menu_disks_letter(const struct zbl_menu *menu, char letter, struct menu_text *text);

/* What a word given before the options of boot names. */
enum menu_env_word {
	MENU_ENV_WORD_DEVICE = 0,
	MENU_ENV_WORD_FILE,
	MENU_ENV_WORD_BOTH
};

/*
 * The settings by their names on the command line, in boot-menu-env.c.
 *
 * Those that choose return 0 and write why when they cannot; a refusal of a
 * line changed by hand is already shown, and why stays empty then.
 */
int menu_env_disks_wanted(const struct zbl_menu *menu, struct zbl_ok_text word);
int menu_env_disk_shaped(struct zbl_ok_text word);
enum menu_env_word menu_env_boot_word(const struct zbl_menu *menu, struct zbl_ok_text word, struct zbl_ok_text *device, struct zbl_ok_text *file);
int menu_env_device(struct zbl_menu *menu, struct zbl_ok_text value, struct menu_text *why);
int menu_env_file(struct zbl_menu *menu, struct zbl_ok_text value, struct menu_text *why);
int menu_env_data(struct zbl_menu *menu, struct zbl_ok_text value, struct menu_text *why);
int menu_env_option(struct zbl_menu *menu, const char *token, size_t length, struct menu_text *why);
int menu_env_set(struct zbl_menu *menu, struct zbl_ok_text name, struct zbl_ok_text value, struct menu_text *why);
int menu_env_default(struct zbl_menu *menu, struct zbl_ok_text name, struct menu_text *why);
int menu_env_get(struct zbl_menu *menu, struct zbl_ok_text name, struct menu_text *value);
int menu_env_row(struct zbl_menu *menu, unsigned index, char *row, size_t size);
int menu_env_file_row(struct zbl_menu *menu, const char *part, unsigned index, char *row, size_t size);

#endif
