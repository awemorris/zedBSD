/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Editing zedbsd.cfg and deciding whether a text may be booted or saved.
 *
 * The boot menu changes settings by writing the whole text of a new
 * zedbsd.cfg from the one a person may have written by hand, so every edit
 * here leaves the lines it does not name byte for byte as they were: their
 * order, their line endings, empty lines and names nobody knows.
 *
 * The grammar of the file is that of zedbsd-config.c.  A line is name=value
 * and ends at an LF, a CR just before it belonging to the ending; a CR
 * anywhere else is part of the line.
 *
 * Lines whose name starts with "menu." are read by the loader alone.  It
 * takes them out before the kernel sees the text:
 *
 *   menu.wait=N              seconds the first screen waits for a key, 0 to 30;
 *                            1.5 seconds without the line
 *   menu.option=name=value   an option offered in the menu; repeatable
 *   menu.kernel=, menu.logo=, menu.rootpart=, menu.swap0= to menu.swap3=
 *                            the lines set aside while an image is booted
 *
 * Nothing here calls the firmware or a C library, so the same file goes into
 * the loader and into the program that confirms a trial.  No function keeps
 * state of its own.  Only the kernel, rootpart and partuuid arguments may be
 * NULL.
 */

#ifndef KERN_BOOTLOADER_BOOT_CONFIG_EDIT_H
#define KERN_BOOTLOADER_BOOT_CONFIG_EDIT_H

#include <stddef.h>

#include "bootloader/uefi/root-config.h"
#include "bootloader/uefi/zedbsd-config.h"

/* The longest name of a file on the boot volume that may be chosen. */
#define ZBL_CONFIG_NAME_MAX 63U

/* The wait without menu.wait=, in milliseconds, and the most the line may ask for, in seconds. */
#define ZBL_CONFIG_WAIT_DEFAULT_MS 1500U
#define ZBL_CONFIG_WAIT_MAX_SECONDS 30U

/* The outcome of an edit; every value but OK leaves the configuration as it was. */
enum zbl_config_result {
	ZBL_CONFIG_OK = 0,
	ZBL_CONFIG_NOT_FOUND,
	ZBL_CONFIG_BAD_NAME,
	ZBL_CONFIG_BAD_VALUE,
	ZBL_CONFIG_FILE_TOO_LONG,
	ZBL_CONFIG_TOO_MANY_LINES,
	ZBL_CONFIG_LINE_TOO_LONG,
	ZBL_CONFIG_NEEDS_KERNEL,
	ZBL_CONFIG_NO_PARTITION
};

/* The text of a configuration file. */
struct zbl_config {
	size_t size;
	unsigned char text[ZBL_KERN_CONFIG_FILE_MAX];
};

/* What a configuration is checked for. */
enum zbl_config_use { ZBL_CONFIG_FOR_BOOT = 0, ZBL_CONFIG_FOR_SAVE };

/* What the check found; reason is a name to show, and line is 0 when no line is to blame. */
struct zbl_config_report {
	int usable;
	const char *reason;
	unsigned line;
};

/* The room a check needs; the loader has it static, since its stack is small. */
struct zbl_config_workspace {
	unsigned char stripped[ZBL_KERN_CONFIG_FILE_MAX];
	unsigned char split[ZBL_KERN_CONFIG_FILE_MAX];
	struct zbl_uefi_root_config root;
	struct zbl_uefi_kern_config configuration;
};

/*
 * Takes a file's bytes as they are; only a file beyond the loader's bound is
 * refused, so that a broken file can still be shown and repaired.
 */
enum zbl_config_result zbl_config_load(struct zbl_config *config, const void *bytes, size_t size);

/*
 * Gives the value of a name's index-th line that has one, counting from 0.
 * *value points into the text and is not terminated.  Returns the value's
 * length, or 0 when there is no such line.
 */
size_t zbl_config_get(const struct zbl_config *config, const char *name, unsigned index, const char **value);

/*
 * Writes name=value into the first line of the name, removing the later
 * ones, or appends the line when there is none.  A result beyond the file's
 * bounds is refused.
 */
enum zbl_config_result zbl_config_set(struct zbl_config *config, const char *name, const char *value);

/* Removes every line of the name together with its line ending. */
void zbl_config_unset(struct zbl_config *config, const char *name);

/*
 * Copies a text without its menu. lines and returns the copy's size; output
 * needs room for size bytes.
 */
size_t zbl_config_strip_menu(const void *source, size_t size, void *output);

/* Reports how long menu.wait= asks the loader's first screen to wait, in milliseconds. */
unsigned zbl_config_wait(const struct zbl_config *config);

/* Reports whether the configuration boots an image rather than a partition. */
int zbl_config_uses_image(const struct zbl_config *config);

/*
 * Makes the configuration boot the system and data images of those names on
 * the boot volume, with the kernel of that name when one is given.  scratch
 * is working room.
 */
enum zbl_config_result zbl_config_choose_image(struct zbl_config *config, struct zbl_config *scratch, const char *system, const char *data, const char *kernel);

/*
 * Makes the configuration boot a partition again, with rootpart (a whole
 * PARTUUID=... value) when one is given.  scratch is working room.
 */
enum zbl_config_result zbl_config_choose_partition(struct zbl_config *config, struct zbl_config *scratch, const char *rootpart);

/* Reports whether boot0= names the volume with these identifiers, or is left to the loader. */
int zbl_config_boot0_is(const struct zbl_config *config, const char *uuid, const char *partuuid);

/*
 * Runs a text through the loader's parsers.  For a boot the form without the
 * menu. lines must pass; for a save the form with them must pass too, since
 * an older loader reads it.  uuid is the selected volume's XXXX-XXXX serial.
 * On success the workspace holds the result of the form without menu. lines.
 * Returns report->usable.
 */
int zbl_config_check(const void *source, size_t size, enum zbl_config_use use, const char *uuid, struct zbl_config_workspace *workspace, struct zbl_config_report *report);

/* Names an edit result for a loader message. */
const char *zbl_config_result_name(enum zbl_config_result result);

#endif
