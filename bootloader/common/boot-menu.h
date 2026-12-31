/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's state: which screen it is on, what is selected, and the
 * configuration it would boot.
 *
 * The menu reads no disk, draws nothing and calls no firmware.  The loader
 * tells it what the machine has, feeds it one key or one second at a time,
 * does the action it answers with and draws the page and the rows it names.
 * What it gives back to boot is the whole text of a zedbsd.cfg, built from
 * the saved one by the editor of boot-config-edit.h; a text left unchanged is
 * the saved one byte for byte.
 *
 * Nothing here calls a C library, and no function keeps state outside the
 * struct zbl_menu the caller holds.
 */

#ifndef KERN_BOOTLOADER_BOOT_MENU_H
#define KERN_BOOTLOADER_BOOT_MENU_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/boot-choice.h"
#include "bootloader/common/boot-config-edit.h"
#include "bootloader/common/boot-list.h"
#include "bootloader/common/menu-key.h"
#include "bootloader/common/ok-device.h"

/* The room of a row's name and of the text at its right, the NUL included. */
#define ZBL_MENU_ROW_NAME_SIZE 128U
#define ZBL_MENU_ROW_DETAIL_SIZE 128U

/* The room of a warning, a line under the title, a note and a refusal. */
#define ZBL_MENU_TEXT_SIZE 256U

/* The longest text a list is narrowed by. */
#define ZBL_MENU_FILTER_MAX 31U

/* How many screens can stand behind the shown one. */
#define ZBL_MENU_STACK_MAX 8U

/* How many partitions of the disk the menu offers. */
#define ZBL_MENU_PARTITION_MAX 128U

/* How many other entries of the firmware's boot menu are offered. */
#define ZBL_MENU_OTHER_MAX 32U

/* How many rows a screen has at most: every item of a list, every partition and a few lines of text. */
#define ZBL_MENU_SHOWN_MAX (ZBL_BOOT_LIST_MAX + ZBL_MENU_PARTITION_MAX + 8U)

/* How long an untouched menu waits before it boots what the start would have. */
#define ZBL_MENU_SECONDS 60U

/* The room of the lines changed by hand, and of a line being typed. */
#define ZBL_MENU_EDITS_SIZE 1024U
#define ZBL_MENU_TYPED_MAX 255U

struct zbl_ok;
struct zbl_ok_view;
struct zbl_start_screen;

/* What the loader does after a key, a second or a failed start. */
enum zbl_menu_action {
	ZBL_MENU_NONE = 0,
	ZBL_MENU_DRAW,
	ZBL_MENU_LIST,
	ZBL_MENU_BOOT,
	ZBL_MENU_SAVE_AND_BOOT,
	ZBL_MENU_FIRMWARE,
	ZBL_MENU_RESTART,
	ZBL_MENU_POWER_OFF,
	ZBL_MENU_LEAVE,
	ZBL_MENU_START_OTHER,
	ZBL_MENU_RUN,

	/* Read the disks; read one more name of a directory. */
	ZBL_MENU_DISKS,
	ZBL_MENU_DIRECTORY
};

/* The screens of the menu. */
enum zbl_menu_screen {
	ZBL_MENU_MAIN = 0,
	ZBL_MENU_CUSTOM,
	ZBL_MENU_KERNEL,
	ZBL_MENU_SYSTEM,
	ZBL_MENU_DATA,
	ZBL_MENU_OPTIONS,
	ZBL_MENU_EXTRA,
	ZBL_MENU_SAVE,
	ZBL_MENU_RECOVERY,
	ZBL_MENU_FAILED,
	ZBL_MENU_CLI,
	ZBL_MENU_OTHER
};

/* A zedBSD partition of the disk; partuuid is the 36 characters and a NUL. */
struct zbl_menu_partition {
	uint64_t size;
	uint16_t number;
	char partuuid[37];
};

/*
 * Another entry of the firmware's boot menu: its number, the name it is shown
 * with and its kind, which is empty when it is not known.
 */
struct zbl_menu_other {
	uint16_t number;
	char name[ZBL_MENU_ROW_NAME_SIZE];
	const char *kind;
};

/*
 * What the menu knows of the machine.
 *
 * The loader owns all of it and keeps it while the menu lives; partuuid,
 * notice, saved, started, before and others may be NULL.  started is what an
 * unchanged menu starts when that is not the saved settings: those of this
 * start alone.  Nothing is chosen from it or saved.  others_cut says that
 * there were more other entries than are kept.  usual says what zedbsd.cfg
 * itself was found to be.  The list is read by the menu only after
 * zbl_menu_listed(), and it must be sorted by then.
 *
 * devices holds every disk and partition, which the loader fills when it is
 * asked with ZBL_MENU_DISKS; its contents are read only after
 * zbl_menu_disks_read().
 *
 * boot_partition is the number of the partition the loader is on, 0 when it
 * is not known.  ok is the command line's storage; without it the command
 * line cannot be opened.  start holds the rows the command line starts with
 * and banner the rows it shows again when asked; either may be NULL.
 */
struct zbl_menu_machine {
	const char *disk;
	const char *uuid;
	const char *partuuid;
	const char *notice;
	const struct zbl_config *saved;
	const struct zbl_config *started;
	const struct zbl_config *before;
	enum zbl_boot_file_state usual;
	const struct zbl_boot_list *list;
	const struct zbl_menu_partition *partitions;
	unsigned partition_count;
	const struct zbl_menu_other *others;
	unsigned other_count;
	int others_cut;
	unsigned year;
	int may_save;
	int may_open_firmware;
	uint16_t boot_partition;
	struct zbl_ok *ok;
	const struct zbl_start_screen *start;
	const struct zbl_start_screen *banner;
	const struct zbl_ok_devices *devices;
};

/* What a row is. */
enum zbl_menu_row_kind {
	ZBL_MENU_ROW_ITEM = 0,
	ZBL_MENU_ROW_GROUP,
	ZBL_MENU_ROW_GAP,
	ZBL_MENU_ROW_TYPED,
	ZBL_MENU_ROW_TEXT
};

/* The mark drawn before a row's name. */
enum zbl_menu_mark {
	ZBL_MENU_MARK_NONE = 0,
	ZBL_MENU_MARK_CHECK_OFF,
	ZBL_MENU_MARK_CHECK_ON,
	ZBL_MENU_MARK_RADIO_OFF,
	ZBL_MENU_MARK_RADIO_ON
};

/* One row as it is drawn; turns says that the left and right keys change it. */
struct zbl_menu_row {
	enum zbl_menu_row_kind kind;
	enum zbl_menu_mark mark;
	int off;
	int turns;
	char name[ZBL_MENU_ROW_NAME_SIZE];
	char detail[ZBL_MENU_ROW_DETAIL_SIZE];
};

/*
 * The rest of a screen; an empty text is not drawn, and the texts live until
 * the next call that changes the menu.
 */
struct zbl_menu_page {
	const char *title;
	const char *sub;
	const char *warning;
	const char *line;
	const char *note;
	const char *enter;
	const char *space;
	int narrows;
	size_t rows;
	size_t selected;
};

/* One screen left behind, with the row that was selected on it. */
struct zbl_menu_frame {
	enum zbl_menu_screen screen;
	size_t selected;
};

/* What the system of the next boot is. */
enum zbl_menu_system_kind {
	ZBL_MENU_SYSTEM_NONE = 0,
	ZBL_MENU_SYSTEM_PARTITION,
	ZBL_MENU_SYSTEM_IMAGE,
	ZBL_MENU_SYSTEM_OTHER
};

/*
 * What the person has chosen in place of the saved settings.
 *
 * Everything here is forgotten when the settings before are taken.  A
 * system of NONE keeps the one of the base configuration.
 */
struct zbl_menu_choice {
	/* The chosen system: an image by its name, or a partition by its place in the machine's table. */
	enum zbl_menu_system_kind system;
	unsigned partition;
	char image[ZBL_BOOT_NAME_STORAGE];

	/* The rootpart= value of a system on another disk, for ZBL_MENU_SYSTEM_OTHER. */
	char other[9U + ZBL_OK_UUID_SIZE];

	/* The chosen kernel: its partition's number (ZBL_BOOT_PLACE_FAT for the FAT volume) and name. */
	int kernel_set;
	uint16_t kernel_place;
	char kernel[ZBL_BOOT_NAME_STORAGE];

	/* The chosen data image. */
	int data_set;
	char data[ZBL_BOOT_NAME_STORAGE];

	/* An image was chosen for which the volume has no kernel of its version. */
	int kernel_missing;
};

/*
 * The menu.
 *
 * The loader keeps one, static, and only the boot-menu*.c files look inside
 * it.
 */
struct zbl_menu {
	/* The machine, which the loader keeps. */
	const struct zbl_menu_machine *machine;

	/* The screen shown, its selected row and the screens behind it. */
	enum zbl_menu_screen screen;
	size_t selected;
	struct zbl_menu_frame stack[ZBL_MENU_STACK_MAX];
	unsigned depth;

	/* The narrowing text of a list. */
	char filter[ZBL_MENU_FILTER_MAX + 1U];
	size_t filter_length;

	/* Whether the disk was asked for, read and read whole. */
	int list_asked;
	int listed;
	int incomplete;

	/* The seconds left before the unchanged settings boot; 0 once a key was taken or when they cannot. */
	unsigned seconds;

	/* The seconds lead to a restart of the machine instead. */
	int restarting;

	/* What an unchanged menu starts, and whether it can be booted. */
	const struct zbl_config *started;
	int started_good;

	/* What was found at the start, and whether boot0= lets an image be chosen. */
	int saved_good;
	int before_good;
	int boot0_ok;

	/* The choices, and the configuration they are made from and into. */
	struct zbl_menu_choice choice;
	struct zbl_config base;
	struct zbl_config made;
	struct zbl_config scratch;
	struct zbl_config_workspace workspace;

	/* The lines changed by hand: "name=value" sets one and "-name" takes it out, each ending in a NUL. */
	char edits[ZBL_MENU_EDITS_SIZE];
	size_t edits_length;

	/* The text being typed. */
	char typed[ZBL_MENU_TYPED_MAX + 1U];
	size_t typed_length;

	/* The lines of the saved text that were left out, worded; empty when none were. */
	char dropped[ZBL_MENU_TEXT_SIZE];

	/* What the last making found: the first of the warnings that stop a boot or a save, or 0. */
	int problem;
	int edit_refused;
	int mismatched;

	/* The configuration of the last boot action. */
	const struct zbl_config *result;

	/* The other entry of the last action to start one. */
	const struct zbl_menu_other *other;

	/* The last start was asked for on the command line, where a failure goes back to. */
	int ok_started;

	/* The configuration of the last failed start and why it failed; tried_known is 0 when there was none. */
	struct zbl_config tried;
	int tried_known;
	char failure[ZBL_MENU_TEXT_SIZE];

	/* The configuration of a start the choices have no part in: a recovery, or the kernel before. */
	struct zbl_config special;

	/* The texts the page points at. */
	int refused;
	char refusal[ZBL_MENU_TEXT_SIZE];
	char problem_text[ZBL_MENU_TEXT_SIZE];
	char sub[ZBL_MENU_TEXT_SIZE];
	char note[ZBL_MENU_TEXT_SIZE];
	char line[ZBL_KERN_CONFIG_FILE_MAX + 1U];

	/* The rows of the shown screen, each a code the screen turns into a row. */
	size_t shown_count;
	uint16_t shown[ZBL_MENU_SHOWN_MAX];
};

/* Why the names of a directory ended, or that there are more. */
enum zbl_menu_directory_end {
	ZBL_MENU_DIRECTORY_MORE = 0,
	ZBL_MENU_DIRECTORY_ALL,
	ZBL_MENU_DIRECTORY_NOT_FOUND,
	ZBL_MENU_DIRECTORY_NOT_DIRECTORY,
	ZBL_MENU_DIRECTORY_NO_FILE_SYSTEM,
	ZBL_MENU_DIRECTORY_IO
};

/*
 * One name of a directory; ended says that there are no more, and why.  The
 * name is read only when ended is ZBL_MENU_DIRECTORY_MORE; modified is in
 * seconds since 1970 UTC.
 */
struct zbl_menu_directory_item {
	enum zbl_menu_directory_end ended;
	const char *name;
	uint64_t size;
	int64_t modified;
	int is_directory;
};

_Static_assert(sizeof(struct zbl_menu) <= 65536U, "the menu fits the loader's static storage");

void zbl_menu_init(struct zbl_menu *menu, const struct zbl_menu_machine *machine);
enum zbl_menu_action zbl_menu_key(struct zbl_menu *menu, const struct zbl_menu_key *key);
enum zbl_menu_action zbl_menu_second(struct zbl_menu *menu);
void zbl_menu_listed(struct zbl_menu *menu, int complete);
void zbl_menu_refuse(struct zbl_menu *menu, const char *text);
void zbl_menu_page(const struct zbl_menu *menu, struct zbl_menu_page *page);
void zbl_menu_row(const struct zbl_menu *menu, size_t index, struct zbl_menu_row *row);
const struct zbl_config *zbl_menu_result(const struct zbl_menu *menu);
const struct zbl_menu_other *zbl_menu_other_chosen(const struct zbl_menu *menu);

/* Shows why a start failed and what can be done; tried is copied and may be NULL. */
enum zbl_menu_action zbl_menu_fail(struct zbl_menu *menu, const char *reason, const struct zbl_config *tried);

/* Whether the command line is shown, which is drawn as rows of text and not by zbl_menu_draw(). */
int zbl_menu_console(const struct zbl_menu *menu);

/* Takes the size of the text screen; another size than before starts the output again. */
void zbl_menu_console_size(struct zbl_menu *menu, unsigned columns, unsigned rows);

/* Asks for the line that tells of menu and help above the first prompt. */
void zbl_menu_console_hint(struct zbl_menu *menu);

/* Gives one row of the command line, from 0 at the top. */
void zbl_menu_console_row(const struct zbl_menu *menu, unsigned index, struct zbl_ok_view *view);

/* Whether the last start was asked for on the command line, where a failure goes back to. */
int zbl_menu_console_started(const struct zbl_menu *menu);

/* Goes on with a command that is still running, after ZBL_MENU_RUN. */
enum zbl_menu_action zbl_menu_run(struct zbl_menu *menu);

/* Whether the disks are to be looked for anew, with a driver on every device, before they are read. */
int zbl_menu_disks_probe(const struct zbl_menu *menu);

/* Goes on after the disks were read, which the menu asked for with ZBL_MENU_DISKS. */
enum zbl_menu_action zbl_menu_disks_read(struct zbl_menu *menu);

/* Tells which directory is being listed: a partition of the disks and a path; returns 0 when none is. */
int zbl_menu_directory(const struct zbl_menu *menu, unsigned *partition, struct zbl_ok_text *path);

/* Takes one name, or the end; returns ZBL_MENU_DIRECTORY for the next one. */
enum zbl_menu_action zbl_menu_directory_take(struct zbl_menu *menu, const struct zbl_menu_directory_item *item);

/* Restarts the machine from an untouched menu when its seconds are over; for the screen of a failed start nobody may be at. */
void zbl_menu_restart_count(struct zbl_menu *menu);

/* Opens the command line over the main screen, whatever screen is shown; choices and the countdown stay. */
enum zbl_menu_action zbl_menu_open_cli(struct zbl_menu *menu);

#endif
