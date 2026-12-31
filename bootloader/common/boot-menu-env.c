/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The settings by their names on the boot menu's command line.
 *
 * boot-device is the system: a partition of the disk (disk0:N) or a system
 * image of the loader's partition (disk0:E,NAME).  boot-file is the kernel: a
 * path on the root partition, or a file of the loader's partition
 * (disk0:E,NAME).  data-file is an image's data image.  Every other name is a
 * line of zedbsd.cfg.  Reading a value chooses as the screens choose, so both
 * make the same configuration; writing one words the configuration made, and
 * the saved one, in the same form.
 */

#include "bootloader/common/boot-menu-internal.h"

/* The room of a value of a line of the file and of what is worded of it. */
#define ENV_VALUE_SIZE (ZBL_KERN_CONFIG_LINE_MAX + 32U)

/* The room of a "name=value" made from a name and a value. */
#define ENV_TOKEN_SIZE (ZBL_KERN_CONFIG_LINE_MAX + 2U)

/* The columns of the table of printenv: the name, the value and the saved value. */
#define ENV_VALUE_COLUMN 16U
#define ENV_SAVED_COLUMN 48U

/* The column dir writes the right text in. */
#define ENV_DETAIL_COLUMN 40U

/* The head of the table of printenv. */
#define ENV_TABLE_HEAD "Variable Name   Value                           Saved Value"

/* What the settings' names refuse. */
#define TEXT_NO_DEVICE ": no such device."
#define TEXT_BOOT_DEVICE_KIND "boot-device takes a partition or an image. Use boot-file for the kernel."
#define TEXT_IMAGE_PATH_HEAD "A system image starts a kernel of "
#define TEXT_IMAGE_PATH_TAIL ". Write its name."
#define TEXT_IN_PARTITION "Data is in the partition."
#define TEXT_IMAGES_ONLY "Use boot-device and data-file for the images."
#define TEXT_WITH_IMAGE "Use boot-file and boot-device with a system image."
#define TEXT_ONLY_DISK0 "Only a kernel of disk0 can be started."

/* A word read as a disk's name: disk0, then ":N" and ",NAME" when given. */
struct env_disk {
	int numbered;
	uint32_t number;
	int named;
	const char *name;
	size_t name_length;
};

/* One line of a configuration that has a name and a value; both point into the text. */
struct env_line {
	const char *name;
	size_t name_length;
	const char *value;
	size_t value_length;
};

static int disk_read(struct zbl_ok_text value, struct env_disk *disk);
static int disk_shaped(struct zbl_ok_text value);
static int env_device_missing(struct zbl_menu *menu, const struct env_disk *disk, struct zbl_ok_text value, struct menu_text *why);
static int env_device_partition(struct zbl_menu *menu, const struct env_disk *disk, struct menu_text *why);
static int env_device_image(struct zbl_menu *menu, const char *name, size_t length, struct menu_text *why);
static int env_file_efi(struct zbl_menu *menu, const char *name, size_t length, struct menu_text *why);
static int env_file_path(struct zbl_menu *menu, const struct menu_system *system, const char *path, size_t length, struct menu_text *why);
static int env_file_named(struct zbl_menu *menu, const struct menu_system *system, const char *name, size_t length, struct menu_text *why);
static void env_default_device(struct zbl_menu *menu);
static void env_default_kernel(struct zbl_menu *menu);
static void env_default_data(struct zbl_menu *menu);
static int env_default_line(struct zbl_menu *menu, struct zbl_ok_text name, struct menu_text *why);
static unsigned env_partition_count(const struct zbl_menu *menu);
static int env_partition_find(const struct zbl_menu *menu, uint32_t number, unsigned *partition);
static const struct zbl_boot_item *env_item_find(const struct zbl_menu *menu, enum zbl_boot_item_kind kind, uint16_t place, const char *name);
static void env_disk_word(const struct zbl_menu *menu, struct menu_text *text, uint32_t number);
static void env_efi_word(const struct zbl_menu *menu, struct menu_text *text, const char *name, size_t length);
static int env_system_word(const struct zbl_menu *menu, const struct menu_system *system, struct menu_text *text);
static void env_kernel_word(const struct zbl_menu *menu, const char *value, size_t length, struct menu_text *text);
static int env_kernel_current(const struct zbl_menu *menu, struct menu_text *text);
static int env_saved_get(const struct zbl_menu *menu, const char *name, struct menu_text *text);
static int env_line_next(const struct zbl_config *config, size_t *position, struct env_line *line);
static int env_line_hidden(const struct env_line *line);
static unsigned env_line_before(const struct zbl_config *config, const struct env_line *line);
static int env_row_special(struct zbl_menu *menu, const char *name, char *row, size_t size);
static void env_row_write(char *row, size_t size, const char *name, size_t name_length, const char *current, size_t current_length, const char *saved, size_t saved_length);
static int env_file_group(struct zbl_menu *menu, enum zbl_boot_item_kind kind, uint16_t place, const char *part, unsigned index, unsigned *seen, char *row, size_t size);
static void env_pad(struct menu_text *text, size_t column);
static void env_copy(char *destination, size_t size, const char *bytes, size_t length);
static void env_strip_slashes(const char **bytes, size_t *length);
static int env_is(const char *bytes, size_t length, const char *string);
static int env_starts(const char *bytes, size_t length, const char *prefix);
static size_t env_length(const char *string);

/*
 * Reports whether a word can only be read with the table of the disks: a
 * device path, another disk, or a partition of disk0 the menu does not know.
 */
int
menu_env_disks_wanted(
	const struct zbl_menu *menu,
	struct zbl_ok_text word)
{
	struct env_disk disk;
	unsigned partition;
	int path;
	int shaped;
	int read;
	int found;

	/* A device path is read from the table; a file needs none. */
	path = menu_disks_path(word);
	if (path)
		return 1;

	shaped = disk_shaped(word);
	if (!shaped)
		return 0;

	/* Another disk is only in the table. */
	read = disk_read(word, &disk);
	if (!read)
		return 1;

	if (!disk.numbered)
		return 0;

	/* A file of the loader's partition and a zedBSD partition of the menu are known. */
	if (disk.named && disk.number == menu->machine->boot_partition)
		return 0;

	found = env_partition_find(menu, disk.number, &partition);

	/* Reports a partition the menu does not know. */
	return !found;
}

/*
 * Reports whether a word is a device's name: it begins as "disk" does, or is
 * a device path.
 */
int
menu_env_disk_shaped(
	struct zbl_ok_text word)
{
	int shaped;
	int path;

	/* Either form of a device's name. */
	shaped = disk_shaped(word);
	path = menu_disks_path(word);

	/* Reports a device's name. */
	return shaped || path;
}

/*
 * Reads a word given before the options of boot: a device, a file, or both
 * in disk0:N,PATH.  device and file get the parts to show for it.
 */
enum menu_env_word
menu_env_boot_word(
	const struct zbl_menu *menu,
	struct zbl_ok_text word,
	struct zbl_ok_text *device,
	struct zbl_ok_text *file)
{
	const struct zbl_boot_item *item;
	struct env_disk disk;
	char name[ZBL_OK_LINE_MAX + 1U];
	const char *bytes;
	size_t length;
	unsigned partition;
	uint32_t efi;
	int shaped;
	int read;
	int found;

	/* A word that does not look like a disk is a file. */
	device->bytes = word.bytes;
	device->length = 0U;
	file->bytes = word.bytes;
	file->length = word.length;
	shaped = menu_env_disk_shaped(word);
	if (!shaped)
		return MENU_ENV_WORD_FILE;

	/* Anything else is a device until it proves to name a file too. */
	device->length = word.length;
	file->length = 0U;
	read = disk_read(word, &disk);
	if (!read || !disk.named || !disk.numbered)
		return MENU_ENV_WORD_DEVICE;

	/* A kernel of the loader's partition is a file. */
	efi = menu->machine->boot_partition;
	if (disk.number == efi) {
		bytes = disk.name;
		length = disk.name_length;
		env_strip_slashes(&bytes, &length);
		env_copy(name, sizeof(name), bytes, length);
		item = env_item_find(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, name);
		if (item == NULL)
			return MENU_ENV_WORD_DEVICE;

		/* The whole word is the file. */
		device->length = 0U;
		file->length = word.length;
		return MENU_ENV_WORD_FILE;
	}

	/* A path of a zedBSD partition names the system and the kernel. */
	found = env_partition_find(menu, disk.number, &partition);
	if (!found)
		return MENU_ENV_WORD_DEVICE;

	/* The device ends before the comma, and the path follows it. */
	device->length = (size_t)(disk.name - word.bytes) - 1U;
	file->bytes = disk.name;
	file->length = disk.name_length;

	/* Succeeded: the word names both. */
	return MENU_ENV_WORD_BOTH;
}

/*
 * Chooses the system boot-device names.
 */
int
menu_env_device(
	struct zbl_menu *menu,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	struct env_disk disk;
	struct zbl_ok_text word;
	char room[ZBL_OK_LINE_MAX + 1U];
	unsigned partition;
	uint32_t efi;
	int shaped;
	int ready;
	int read;
	int found;
	int done;

	/* A device path of disk0 is read as its short name. */
	word = menu_disks_short(menu, value, room, sizeof(room));
	read = disk_read(word, &disk);
	if (!read) {
		/* Other disks and paths are read from the table. */
		shaped = menu_env_disk_shaped(word);
		ready = menu_disks_ready(menu);
		if (shaped && ready) {
			done = menu_disks_device(menu, word, why);
			return done;
		}

		menu_text_bytes(why, value.bytes, value.length);
		menu_text(why, TEXT_NO_DEVICE);
		return 0;
	}

	/* A name in a zedBSD partition is a kernel, not a system. */
	efi = menu->machine->boot_partition;
	if (disk.named && disk.numbered && disk.number != efi) {
		found = env_partition_find(menu, disk.number, &partition);
		if (!found) {
			done = env_device_missing(menu, &disk, word, why);
			return done;
		}

		menu_text(why, TEXT_BOOT_DEVICE_KIND);
		return 0;
	}

	/* A name of the loader's partition is a system image. */
	if (disk.named) {
		done = env_device_image(menu, disk.name, disk.name_length, why);
		return done;
	}

	/* A partition the menu does not know is read from the table. */
	if (disk.numbered) {
		found = env_partition_find(menu, disk.number, &partition);
		if (!found) {
			done = env_device_missing(menu, &disk, word, why);
			return done;
		}
	}

	/* A disk without a name is a partition. */
	done = env_device_partition(menu, &disk, why);

	/* Reports whether it was chosen. */
	return done;
}

/*
 * Chooses the kernel boot-file names.
 */
int
menu_env_file(
	struct zbl_menu *menu,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	struct menu_system system;
	struct env_disk disk;
	char room[ZBL_OK_LINE_MAX + 1U];
	size_t index;
	uint32_t root;
	uint32_t efi;
	int shaped;
	int other;
	int path;
	int read;
	int done;

	/* A device path of disk0 is read as its short name; one of no disk0 is no kernel. */
	value = menu_disks_short(menu, value, room, sizeof(room));
	path = menu_disks_path(value);
	if (path) {
		menu_text_bytes(why, value.bytes, value.length);
		menu_text(why, TEXT_NO_DEVICE);
		return 0;
	}

	/* Nor is a file of another disk, whose number is not 0. */
	shaped = disk_shaped(value);
	read = disk_read(value, &disk);
	other = shaped && !read && value.length > 4U && value.bytes[4] >= '1' && value.bytes[4] <= '9';
	for (index = 0U; other && index < value.length; index++) {
		if (value.bytes[index] != ',')
			continue;

		menu_text(why, TEXT_ONLY_DISK0);
		return 0;
	}

	/* The kernel is looked for where the system chosen keeps it. */
	menu_system_effective(menu, &system);
	efi = menu->machine->boot_partition;
	root = 0U;
	if (system.kind == ZBL_MENU_SYSTEM_PARTITION)
		root = menu->machine->partitions[system.partition].number;

	/* A name of a partition is one of the loader's or of the root's. */
	if (read && disk.named) {
		/* The loader's partition holds files by their names. */
		if (!disk.numbered || disk.number == efi) {
			done = env_file_efi(menu, disk.name, disk.name_length, why);
			return done;
		}

		/* The root partition holds them by their paths. */
		if (system.kind == ZBL_MENU_SYSTEM_PARTITION && disk.number == root) {
			done = env_file_path(menu, &system, disk.name, disk.name_length, why);
			return done;
		}

		/* An image starts only a kernel of the loader's partition. */
		if (system.kind == ZBL_MENU_SYSTEM_IMAGE) {
			done = env_file_path(menu, &system, disk.name, disk.name_length, why);
			return done;
		}

		/* Another partition's kernel cannot be started. */
		menu_text(why, "The kernel must be on ");
		if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
			env_disk_word(menu, why, root);
			menu_text(why, " or ");
		}

		env_disk_word(menu, why, efi);
		menu_text(why, ".");
		return 0;
	}

	/* A path is written as it is; a name is looked for in the lists. */
	if (value.length != 0U && (value.bytes[0] == '/' || value.bytes[0] == '\\'))
		done = env_file_path(menu, &system, value.bytes, value.length, why);
	else
		done = env_file_named(menu, &system, value.bytes, value.length, why);

	/* Reports whether it was chosen. */
	return done;
}

/*
 * Chooses the data image data-file names.
 */
int
menu_env_data(
	struct zbl_menu *menu,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	const struct zbl_boot_item *item;
	struct menu_system system;
	struct env_disk disk;
	char name[ZBL_OK_LINE_MAX + 1U];
	char room[ZBL_OK_LINE_MAX + 1U];
	const char *bytes;
	size_t length;
	uint32_t efi;
	int read;

	/* A partition keeps its data in itself. */
	menu_system_effective(menu, &system);
	if (system.kind != ZBL_MENU_SYSTEM_IMAGE) {
		menu_text(why, TEXT_IN_PARTITION);
		return 0;
	}

	/* The name may stand with the loader's partition, named by its path too. */
	value = menu_disks_short(menu, value, room, sizeof(room));
	bytes = value.bytes;
	length = value.length;
	efi = menu->machine->boot_partition;
	read = disk_read(value, &disk);
	if (read && disk.named && (!disk.numbered || disk.number == efi)) {
		bytes = disk.name;
		length = disk.name_length;
	}

	/* Looks for the data image and takes it as the list would. */
	env_strip_slashes(&bytes, &length);
	env_copy(name, sizeof(name), bytes, length);
	item = env_item_find(menu, ZBL_BOOT_ITEM_DATA, ZBL_BOOT_PLACE_FAT, name);
	if (item == NULL) {
		env_disk_word(menu, why, efi);
		menu_text(why, " has no ");
		menu_text(why, name);
		menu_text(why, ".");
		return 0;
	}

	menu_choose_data(menu, item);

	/* Succeeded: the data image is chosen. */
	return 1;
}

/*
 * Records a line "name=value" typed for a name of its own.
 */
int
menu_env_option(
	struct zbl_menu *menu,
	const char *token,
	size_t length,
	struct menu_text *why)
{
	struct menu_system system;
	size_t equal;
	int images;
	int kernel;
	int set;

	/* Takes the name before the '='. */
	equal = 0U;
	while (equal < length && token[equal] != '=')
		equal++;

	/* The images are chosen by their own names. */
	images = menu_name_is(token, equal, "overlay-root");
	if (!images)
		images = menu_name_is(token, equal, "overlay-data");
	if (images) {
		menu_text(why, TEXT_IMAGES_ONLY);
		return 0;
	}

	/* So are the kernel and the system of an image. */
	kernel = menu_name_is(token, equal, "kernel");
	if (!kernel)
		kernel = menu_name_is(token, equal, "rootpart");
	if (kernel) {
		menu_system_effective(menu, &system);
		if (system.kind == ZBL_MENU_SYSTEM_IMAGE) {
			menu_text(why, TEXT_WITH_IMAGE);
			return 0;
		}
	}

	/* Records the line; a refusal of it is already shown. */
	set = menu_edit_set(menu, token, length);
	if (!set)
		return 0;

	menu_rebuild(menu);

	/* Succeeded: the line is set. */
	return 1;
}

/*
 * Sets a setting of a name to a value.
 */
int
menu_env_set(
	struct zbl_menu *menu,
	struct zbl_ok_text name,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	char token[ENV_TOKEN_SIZE];
	struct menu_text text;
	int named;
	int done;

	/* The system, the kernel and the data image have their own reading. */
	named = env_is(name.bytes, name.length, "boot-device");
	if (named) {
		done = menu_env_device(menu, value, why);
		return done;
	}

	named = env_is(name.bytes, name.length, "boot-file");
	if (named) {
		done = menu_env_file(menu, value, why);
		return done;
	}

	named = env_is(name.bytes, name.length, "data-file");
	if (named) {
		done = menu_env_data(menu, value, why);
		return done;
	}

	/* Any other name is a line of the file. */
	menu_text_start(&text, token, sizeof(token));
	menu_text_bytes(&text, name.bytes, name.length);
	menu_text(&text, "=");
	menu_text_bytes(&text, value.bytes, value.length);
	done = menu_env_option(menu, token, text.length, why);

	/* Reports whether it was set. */
	return done;
}

/*
 * Takes a setting back to the saved one; a name the saved settings do not
 * have is taken away.
 */
int
menu_env_default(
	struct zbl_menu *menu,
	struct zbl_ok_text name,
	struct menu_text *why)
{
	int named;
	int done;

	/* The system, the kernel and the data image are taken back by their choices. */
	named = env_is(name.bytes, name.length, "boot-device");
	if (named) {
		env_default_device(menu);
		return 1;
	}

	named = env_is(name.bytes, name.length, "boot-file");
	if (named) {
		env_default_kernel(menu);
		return 1;
	}

	named = env_is(name.bytes, name.length, "data-file");
	if (named) {
		env_default_data(menu);
		return 1;
	}

	/* Any other name is a line of the file. */
	done = env_default_line(menu, name, why);

	/* Reports whether it was taken back. */
	return done;
}

/*
 * Words the value a setting has now; returns 0 when it has none.
 */
int
menu_env_get(
	struct zbl_menu *menu,
	struct zbl_ok_text name,
	struct menu_text *value)
{
	struct menu_system system;
	char terminated[ZBL_OK_LINE_MAX + 1U];
	const char *found;
	const char *data;
	size_t length;
	int named;
	int set;

	/* The system is worded from the choice. */
	named = env_is(name.bytes, name.length, "boot-device");
	if (named) {
		menu_system_effective(menu, &system);
		set = env_system_word(menu, &system, value);
		return set;
	}

	/* So are the kernel and an image's data image. */
	named = env_is(name.bytes, name.length, "boot-file");
	if (named) {
		set = env_kernel_current(menu, value);
		return set;
	}

	named = env_is(name.bytes, name.length, "data-file");
	if (named) {
		menu_system_effective(menu, &system);
		if (system.kind != ZBL_MENU_SYSTEM_IMAGE)
			return 0;

		length = menu_data_effective(menu, &data);
		if (length == 0U)
			return 0;

		env_efi_word(menu, value, data, length);
		return 1;
	}

	/* Any other name is the made configuration's line. */
	env_copy(terminated, sizeof(terminated), name.bytes, name.length);
	found = NULL;
	length = zbl_config_get(&menu->made, terminated, 0U, &found);
	if (length == 0U)
		return 0;

	menu_text_bytes(value, found, length);

	/* Succeeded: the value is worded. */
	return 1;
}

/*
 * Writes the index-th row of the table of the settings; returns 0 past the
 * last one.
 */
int
menu_env_row(
	struct zbl_menu *menu,
	unsigned index,
	char *row,
	size_t size)
{
	const struct zbl_config *saved;
	struct env_line line;
	struct menu_system system;
	struct menu_system saved_system;
	struct menu_text text;
	char name[ENV_TOKEN_SIZE];
	const char *value;
	const char *data;
	size_t position;
	size_t length;
	size_t data_length;
	unsigned at;
	unsigned before;
	int image;
	int hidden;
	int found;
	int done;

	/* The head and the empty row under it. */
	menu_text_start(&text, row, size);
	if (index == 0U) {
		menu_text(&text, ENV_TABLE_HEAD);
		return 1;
	}

	if (index == 1U)
		return 1;

	/* The system and the kernel come first. */
	at = 2U;
	if (index == at) {
		done = env_row_special(menu, "boot-device", row, size);
		return done;
	}

	at++;
	if (index == at) {
		done = env_row_special(menu, "boot-file", row, size);
		return done;
	}

	/* An image's data image follows when the settings or the saved ones have one. */
	at++;
	saved = menu->machine->saved;
	menu_system_effective(menu, &system);
	image = 0;
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE)
		image = 1;

	if (saved != NULL) {
		menu_system_of(menu, saved, &saved_system);
		if (saved_system.kind == ZBL_MENU_SYSTEM_IMAGE)
			image = 1;
	}

	if (image) {
		if (index == at) {
			done = env_row_special(menu, "data-file", row, size);
			return done;
		}

		at++;
	}

	/* Then the lines of the configuration made, each with its saved one. */
	position = 0U;
	for (;;) {
		found = env_line_next(&menu->made, &position, &line);
		if (!found)
			break;

		hidden = env_line_hidden(&line);
		if (hidden)
			continue;

		if (index != at) {
			at++;
			continue;
		}

		/* The saved line of the same name and turn. */
		before = env_line_before(&menu->made, &line);
		env_copy(name, sizeof(name), line.name, line.name_length);
		value = "";
		length = 0U;
		if (saved != NULL)
			length = zbl_config_get(saved, name, before, &value);

		env_row_write(row, size, line.name, line.name_length, line.value, line.value_length, value, length);
		return 1;
	}

	/* Then the names only the saved settings have. */
	position = 0U;
	for (;;) {
		if (saved == NULL)
			break;

		found = env_line_next(saved, &position, &line);
		if (!found)
			break;

		hidden = env_line_hidden(&line);
		if (hidden)
			continue;

		/* A name the made configuration has was written already. */
		env_copy(name, sizeof(name), line.name, line.name_length);
		data = NULL;
		data_length = zbl_config_get(&menu->made, name, 0U, &data);
		if (data_length != 0U)
			continue;

		if (index != at) {
			at++;
			continue;
		}

		env_row_write(row, size, line.name, line.name_length, "", 0U, line.value, line.value_length);
		return 1;
	}

	/* Last, what stops the settings, after an empty row. */
	if (menu->problem == MENU_PROBLEM_NONE)
		return 0;

	if (index == at)
		return 1;

	at++;
	if (index == at) {
		menu_text(&text, menu->problem_text);
		return 1;
	}

	/* Reports that there are no more rows. */
	return 0;
}

/*
 * Writes the index-th kernel or image whose name has part, as it is typed;
 * returns 0 past the last one.
 */
int
menu_env_file_row(
	struct zbl_menu *menu,
	const char *part,
	unsigned index,
	char *row,
	size_t size)
{
	struct menu_system system;
	uint16_t number;
	unsigned seen;
	int found;

	/* The kernels of the partition chosen as the system come first. */
	seen = 0U;
	menu_system_effective(menu, &system);
	if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
		number = menu->machine->partitions[system.partition].number;
		found = env_file_group(menu, ZBL_BOOT_ITEM_KERNEL, number, part, index, &seen, row, size);
		if (found)
			return 1;
	}

	/* Then the loader's partition's kernels, system images and data images. */
	found = env_file_group(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, part, index, &seen, row, size);
	if (found)
		return 1;

	found = env_file_group(menu, ZBL_BOOT_ITEM_SYSTEM, ZBL_BOOT_PLACE_FAT, part, index, &seen, row, size);
	if (found)
		return 1;

	found = env_file_group(menu, ZBL_BOOT_ITEM_DATA, ZBL_BOOT_PLACE_FAT, part, index, &seen, row, size);

	/* Reports whether there is such a row. */
	return found;
}

/* Reads "disk0" (or "disk"), a partition's number after ':' and a name after ','. */
static int
disk_read(
	struct zbl_ok_text value,
	struct env_disk *disk)
{
	static const char letters[] = "disk";
	const char *bytes;
	size_t length;
	size_t at;
	size_t digits;
	uint32_t number;
	char letter;

	/* The disk's letters come first, in any case. */
	disk->numbered = 0;
	disk->number = 0U;
	disk->named = 0;
	disk->name = "";
	disk->name_length = 0U;
	bytes = value.bytes;
	length = value.length;
	if (length < 4U)
		return 0;

	for (at = 0U; at < 4U; at++) {
		letter = bytes[at];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != letters[at])
			return 0;
	}

	/* The disk's number may be left out. */
	if (at < length && bytes[at] == '0')
		at++;

	/* A partition's number follows ':'; a number past any partition's stays past it. */
	if (at < length && bytes[at] == ':') {
		at++;
		number = 0U;
		digits = 0U;
		while (at < length && bytes[at] >= '0' && bytes[at] <= '9') {
			number = number * 10U + (uint32_t)(bytes[at] - '0');
			if (number > 0x10000U)
				number = 0x10000U;

			at++;
			digits++;
		}

		if (digits == 0U)
			return 0;

		disk->numbered = 1;
		disk->number = number;
	}

	/* A name follows ','. */
	if (at < length && bytes[at] == ',') {
		at++;
		if (at == length)
			return 0;

		disk->named = 1;
		disk->name = bytes + at;
		disk->name_length = length - at;
		return 1;
	}

	/* Nothing else may follow. */
	if (at != length)
		return 0;

	/* Succeeded: the word names a disk or a partition. */
	return 1;
}

/* Reports whether a word begins as a disk's name does: "disk" and a digit, ':', ',' or nothing. */
static int
disk_shaped(
	struct zbl_ok_text value)
{
	static const char letters[] = "disk";
	size_t at;
	char letter;

	/* The disk's letters, in any case. */
	if (value.length < 4U)
		return 0;

	for (at = 0U; at < 4U; at++) {
		letter = value.bytes[at];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != letters[at])
			return 0;
	}

	/* What may follow them. */
	if (value.length == 4U)
		return 1;

	letter = value.bytes[4];
	if ((letter >= '0' && letter <= '9') || letter == ':' || letter == ',')
		return 1;

	/* Reports another word. */
	return 0;
}

/* Chooses a partition the menu does not know, from the table of the disks when it was read. */
static int
env_device_missing(
	struct zbl_menu *menu,
	const struct env_disk *disk,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	int ready;
	int done;

	/* The table knows every partition of every disk. */
	ready = menu_disks_ready(menu);
	if (ready) {
		done = menu_disks_device(menu, value, why);
		return done;
	}

	menu_text(why, "disk0 has no zedBSD partition ");
	menu_number(why, disk->number);
	menu_text(why, ".");

	/* Reports that none was chosen. */
	return 0;
}

/* Chooses the partition a disk word names, or the only one. */
static int
env_device_partition(
	struct zbl_menu *menu,
	const struct env_disk *disk,
	struct menu_text *why)
{
	unsigned partition;
	unsigned count;
	unsigned index;
	int found;

	/* A number names one of the zedBSD partitions. */
	if (disk->numbered) {
		found = env_partition_find(menu, disk->number, &partition);
		if (!found) {
			menu_text(why, "disk0 has no zedBSD partition ");
			menu_number(why, disk->number);
			menu_text(why, ".");
			return 0;
		}

		menu_choose_system_partition(menu, partition);
		return 1;
	}

	/* Without a number only one partition can be meant. */
	count = env_partition_count(menu);
	if (count == 1U) {
		menu_choose_system_partition(menu, 0U);
		return 1;
	}

	if (count == 0U) {
		menu_text(why, "disk0 has no zedBSD partition.");
		return 0;
	}

	/* More than one are told by their numbers. */
	menu_text(why, "disk0 has ");
	menu_number(why, count);
	menu_text(why, " zedBSD partitions. Say which: ");
	for (index = 0U; index < count; index++) {
		if (index != 0U && index == count - 1U)
			menu_text(why, " or ");
		else if (index != 0U)
			menu_text(why, ", ");

		env_disk_word(menu, why, menu->machine->partitions[index].number);
	}

	menu_text(why, ".");

	/* Reports that none was chosen. */
	return 0;
}

/* Chooses a system image of the loader's partition. */
static int
env_device_image(
	struct zbl_menu *menu,
	const char *name,
	size_t length,
	struct menu_text *why)
{
	const struct zbl_boot_item *item;
	char image[ZBL_OK_LINE_MAX + 1U];

	/* Looks for the image by its name. */
	env_strip_slashes(&name, &length);
	env_copy(image, sizeof(image), name, length);
	item = env_item_find(menu, ZBL_BOOT_ITEM_SYSTEM, ZBL_BOOT_PLACE_FAT, image);
	if (item == NULL) {
		env_disk_word(menu, why, menu->machine->boot_partition);
		menu_text(why, " has no ");
		menu_text(why, image);
		menu_text(why, ".");
		return 0;
	}

	/* Takes it where boot0= allows. */
	if (!menu->boot0_ok) {
		menu_text(why, MENU_TEXT_BOOT0_ELSEWHERE);
		return 0;
	}

	menu_choose_system_image(menu, item->name);

	/* Succeeded: the image is chosen. */
	return 1;
}

/* Chooses a kernel of the loader's partition by its name. */
static int
env_file_efi(
	struct zbl_menu *menu,
	const char *name,
	size_t length,
	struct menu_text *why)
{
	const struct zbl_boot_item *item;
	char kernel[ZBL_OK_LINE_MAX + 1U];

	/* Looks for the kernel. */
	env_strip_slashes(&name, &length);
	env_copy(kernel, sizeof(kernel), name, length);
	item = env_item_find(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, kernel);
	if (item == NULL) {
		menu_text(why, "The kernel ");
		menu_text(why, kernel);
		menu_text(why, " was not found on ");
		env_disk_word(menu, why, menu->machine->boot_partition);
		menu_text(why, ".");
		return 0;
	}

	menu_choose_kernel(menu, item);

	/* Succeeded: the kernel is chosen. */
	return 1;
}

/* Writes a path of the root partition as the kernel= line. */
static int
env_file_path(
	struct zbl_menu *menu,
	const struct menu_system *system,
	const char *path,
	size_t length,
	struct menu_text *why)
{
	char token[ENV_TOKEN_SIZE];
	struct menu_text text;
	size_t index;
	char byte;
	int other;
	int set;

	/* The loader reads no kernel of another disk. */
	other = menu_disks_other(system);
	if (other) {
		menu_text(why, TEXT_ONLY_DISK0);
		return 0;
	}

	/* An image keeps no kernel of its own. */
	if (system->kind == ZBL_MENU_SYSTEM_IMAGE) {
		menu_text(why, TEXT_IMAGE_PATH_HEAD);
		env_disk_word(menu, why, menu->machine->boot_partition);
		menu_text(why, TEXT_IMAGE_PATH_TAIL);
		return 0;
	}

	/* The path starts with '/' and has '/' between its parts. */
	menu_text_start(&text, token, sizeof(token));
	menu_text(&text, "kernel=rootpart:");
	if (length == 0U || (path[0] != '/' && path[0] != '\\'))
		menu_text(&text, "/");

	for (index = 0U; index < length; index++) {
		byte = path[index];
		if (byte == '\\')
			byte = '/';

		menu_text_bytes(&text, &byte, 1U);
	}

	/* Records the line; a refusal of it is already shown. */
	set = menu_edit_set(menu, token, text.length);
	if (!set)
		return 0;

	menu_rebuild(menu);

	/* Succeeded: the kernel is set. */
	return 1;
}

/* Chooses a kernel by its name: the root partition's first, then the loader's. */
static int
env_file_named(
	struct zbl_menu *menu,
	const struct menu_system *system,
	const char *name,
	size_t length,
	struct menu_text *why)
{
	const struct zbl_boot_item *item;
	char kernel[ZBL_OK_LINE_MAX + 1U];
	char path[ZBL_OK_LINE_MAX + 8U];
	struct menu_text text;
	uint16_t number;
	int done;

	/* Looks in the chosen partition first. */
	env_copy(kernel, sizeof(kernel), name, length);
	item = NULL;
	number = 0U;
	if (system->kind == ZBL_MENU_SYSTEM_PARTITION) {
		number = menu->machine->partitions[system->partition].number;
		item = env_item_find(menu, ZBL_BOOT_ITEM_KERNEL, number, kernel);
	}

	/* Then in the loader's partition. */
	if (item == NULL)
		item = env_item_find(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, kernel);

	if (item != NULL) {
		menu_choose_kernel(menu, item);
		return 1;
	}

	/* A list that could not be read whole may miss a kernel of the root partition. */
	if (system->kind == ZBL_MENU_SYSTEM_PARTITION && menu->incomplete) {
		menu_text_start(&text, path, sizeof(path));
		menu_text(&text, "/boot/");
		menu_text(&text, kernel);
		done = env_file_path(menu, system, path, text.length, why);
		return done;
	}

	/* Says where it was looked for. */
	menu_text(why, "The kernel ");
	if (system->kind == ZBL_MENU_SYSTEM_PARTITION) {
		menu_text(why, "/boot/");
		menu_text(why, kernel);
		menu_text(why, " was not found on ");
		env_disk_word(menu, why, number);
	} else {
		menu_text(why, kernel);
		menu_text(why, " was not found on ");
		env_disk_word(menu, why, menu->machine->boot_partition);
	}

	menu_text(why, ".");

	/* Reports that none was chosen. */
	return 0;
}

/* Takes the system back to the saved one. */
static void
env_default_device(
	struct zbl_menu *menu)
{
	const struct zbl_config *saved;
	struct menu_system system;
	char image[ZBL_BOOT_NAME_STORAGE];
	char rootpart[sizeof(menu->choice.other)];
	int other;

	/* The saved system, when it names a partition or an image. */
	saved = menu->machine->saved;
	system.kind = ZBL_MENU_SYSTEM_NONE;
	if (saved != NULL)
		menu_system_of(menu, saved, &system);

	if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
		menu_choose_system_partition(menu, system.partition);
		return;
	}

	if (system.kind == ZBL_MENU_SYSTEM_IMAGE && menu->boot0_ok) {
		env_copy(image, sizeof(image), system.name, system.length);
		menu_choose_system_image(menu, image);
		return;
	}

	/* A partition of another disk, when the value is a PARTUUID. */
	other = menu_disks_other(&system);
	if (other && system.length < sizeof(rootpart)) {
		env_copy(rootpart, sizeof(rootpart), system.name, system.length);
		menu_choose_system_other(menu, rootpart);
		return;
	}

	/* Otherwise nothing is chosen in place of the settings the choices are made from. */
	menu_edit_forget(menu, "rootpart");
	menu_edit_forget(menu, "kernel");
	menu->choice.system = ZBL_MENU_SYSTEM_NONE;
	menu->choice.kernel_set = 0;
	menu->choice.kernel_missing = 0;
	menu_rebuild(menu);
}

/* Takes the kernel back to the saved one. */
static void
env_default_kernel(
	struct zbl_menu *menu)
{
	const struct zbl_config *saved;
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct menu_system system;
	struct menu_kernel kernel;
	char token[ENV_TOKEN_SIZE];
	char current[ENV_VALUE_SIZE];
	char wanted[ENV_VALUE_SIZE];
	struct menu_text current_text;
	struct menu_text wanted_text;
	struct menu_text text;
	const char *value;
	size_t length;
	uint32_t index;
	int same;
	int set;

	/* Forgets what was chosen or typed for the kernel. */
	menu_edit_forget(menu, "kernel");
	menu->choice.kernel_set = 0;
	menu->choice.kernel_missing = 0;
	menu_rebuild(menu);

	/* Without a saved kernel= line there is nothing more. */
	saved = menu->machine->saved;
	if (saved == NULL)
		return;

	value = NULL;
	length = zbl_config_get(saved, "kernel", 0U, &value);
	if (length == 0U)
		return;

	/* The kernel may already be the saved one. */
	menu_text_start(&current_text, current, sizeof(current));
	menu_text_start(&wanted_text, wanted, sizeof(wanted));
	(void)env_kernel_current(menu, &current_text);
	env_kernel_word(menu, value, length, &wanted_text);
	same = 0;
	if (current_text.length == wanted_text.length)
		same = env_is(current, current_text.length, wanted);

	if (same)
		return;

	/* A kernel of the lists is chosen as from them. */
	menu_kernel_of(menu, saved, &kernel);
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind != ZBL_BOOT_ITEM_KERNEL || kernel.length == 0U)
			continue;

		same = menu_kernel_is(&kernel, item);
		if (!same)
			continue;

		menu_choose_kernel(menu, item);
		return;
	}

	/* Any other is written as its line, which an image does not take. */
	menu_system_effective(menu, &system);
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE)
		return;

	menu_text_start(&text, token, sizeof(token));
	menu_text(&text, "kernel=");
	menu_text_bytes(&text, value, length);
	set = menu_edit_set(menu, token, text.length);
	if (set)
		menu_rebuild(menu);
}

/* Takes an image's data image back to the saved one. */
static void
env_default_data(
	struct zbl_menu *menu)
{
	const struct zbl_config *saved;
	const struct zbl_boot_item *item;
	struct menu_system system;
	char name[ZBL_BOOT_NAME_STORAGE];
	const char *wanted;
	const char *current;
	size_t wanted_length;
	size_t current_length;
	int same;

	/* Forgets the data image chosen. */
	menu->choice.data_set = 0;
	menu_rebuild(menu);

	/* Only an image has one. */
	menu_system_effective(menu, &system);
	saved = menu->machine->saved;
	if (system.kind != ZBL_MENU_SYSTEM_IMAGE || saved == NULL)
		return;

	wanted_length = menu_data_of(saved, &wanted);
	if (wanted_length == 0U)
		return;

	/* It may already be the saved one. */
	current_length = menu_data_effective(menu, &current);
	env_copy(name, sizeof(name), wanted, wanted_length);
	same = 0;
	if (current_length != 0U)
		same = menu_name_is(current, current_length, name);

	if (same)
		return;

	item = env_item_find(menu, ZBL_BOOT_ITEM_DATA, ZBL_BOOT_PLACE_FAT, name);
	if (item != NULL)
		menu_choose_data(menu, item);
}

/* Takes a line of the file back to the saved one. */
static int
env_default_line(
	struct zbl_menu *menu,
	struct zbl_ok_text name,
	struct menu_text *why)
{
	const struct zbl_config *saved;
	char terminated[ZBL_OK_LINE_MAX + 1U];
	char token[ENV_TOKEN_SIZE];
	struct menu_text text;
	const char *wanted;
	const char *current;
	size_t wanted_length;
	size_t current_length;
	int same;
	int done;
	int taken;

	/* Forgets what was done to the name. */
	env_copy(terminated, sizeof(terminated), name.bytes, name.length);
	menu_edit_forget(menu, terminated);
	menu_rebuild(menu);

	/* Reads the saved line and the one made now. */
	saved = menu->machine->saved;
	wanted = "";
	wanted_length = 0U;
	if (saved != NULL)
		wanted_length = zbl_config_get(saved, terminated, 0U, &wanted);

	current = "";
	current_length = zbl_config_get(&menu->made, terminated, 0U, &current);

	/* A name the saved settings do not have is taken away. */
	if (wanted_length == 0U) {
		if (current_length == 0U)
			return 1;

		taken = menu_edit_unset(menu, name.bytes, name.length);
		if (!taken)
			return 0;

		menu_rebuild(menu);
		return 1;
	}

	/* A line that is the saved one already stays. */
	same = 0;
	if (wanted_length == current_length) {
		env_copy(token, sizeof(token), wanted, wanted_length);
		same = env_is(current, current_length, token);
	}

	if (same)
		return 1;

	/* Writes the saved one. */
	menu_text_start(&text, token, sizeof(token));
	menu_text(&text, terminated);
	menu_text(&text, "=");
	menu_text_bytes(&text, wanted, wanted_length);
	done = menu_env_option(menu, token, text.length, why);

	/* Reports whether it was written. */
	return done;
}

/* Counts the partitions the menu offers. */
static unsigned
env_partition_count(
	const struct zbl_menu *menu)
{
	unsigned count;

	/* The table takes no more. */
	count = menu->machine->partition_count;
	if (count > ZBL_MENU_PARTITION_MAX)
		count = ZBL_MENU_PARTITION_MAX;

	/* Reports the count. */
	return count;
}

/* Finds the partition of a number; returns 0 when the disk has none. */
static int
env_partition_find(
	const struct zbl_menu *menu,
	uint32_t number,
	unsigned *partition)
{
	unsigned count;
	unsigned index;

	/* Looks at every partition offered. */
	count = env_partition_count(menu);
	for (index = 0U; index < count; index++) {
		if (menu->machine->partitions[index].number != number)
			continue;

		*partition = index;
		return 1;
	}

	/* No partition has the number. */
	return 0;
}

/*
 * Gives the list's first item of a kind and place with a name, or NULL.  The
 * loader's partition's names match in any case; a root partition's must match.
 */
static const struct zbl_boot_item *
env_item_find(
	const struct zbl_menu *menu,
	enum zbl_boot_item_kind kind,
	uint16_t place,
	const char *name)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct menu_kernel wanted;
	uint32_t index;
	int same;

	/* Takes the name as a kernel of that place, which carries the rule of its volume. */
	wanted.place = place;
	wanted.name = name;
	wanted.length = env_length(name);
	if (wanted.length == 0U)
		return NULL;

	/* Looks at the list in its order. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if ((enum zbl_boot_item_kind)item->kind != kind)
			continue;

		/* Compares the name by the volume's rule. */
		same = menu_kernel_is(&wanted, item);
		if (same)
			return item;
	}

	/* No item has it. */
	return NULL;
}

/* Words a disk and a partition's number; 0 leaves the number out. */
static void
env_disk_word(
	const struct zbl_menu *menu,
	struct menu_text *text,
	uint32_t number)
{
	/* The disk is the one the loader is on. */
	(void)menu;
	menu_text(text, "disk0");
	if (number == 0U)
		return;

	menu_text(text, ":");
	menu_number(text, number);
}

/* Words a file of the loader's partition. */
static void
env_efi_word(
	const struct zbl_menu *menu,
	struct menu_text *text,
	const char *name,
	size_t length)
{
	/* The partition, then the name. */
	env_disk_word(menu, text, menu->machine->boot_partition);
	menu_text(text, ",");
	menu_text_bytes(text, name, length);
}

/* Words a system; returns 0 for none. */
static int
env_system_word(
	const struct zbl_menu *menu,
	const struct menu_system *system,
	struct menu_text *text)
{
	int named;

	/* A partition by its number, an image by its name, another disk's as the table names it. */
	switch (system->kind) {
	case ZBL_MENU_SYSTEM_PARTITION:
		env_disk_word(menu, text, menu->machine->partitions[system->partition].number);
		return 1;
	case ZBL_MENU_SYSTEM_IMAGE:
		env_efi_word(menu, text, system->name, system->length);
		return 1;
	case ZBL_MENU_SYSTEM_OTHER:
		named = menu_disks_name(menu, system, text);
		if (!named)
			menu_text_bytes(text, system->name, system->length);

		return 1;
	default:
		break;
	}

	/* Reports no system. */
	return 0;
}

/* Words a kernel= value: a path of the root partition, or a file of the loader's. */
static void
env_kernel_word(
	const struct zbl_menu *menu,
	const char *value,
	size_t length,
	struct menu_text *text)
{
	size_t index;
	int prefixed;

	/* A kernel of the root partition is its path. */
	prefixed = env_starts(value, length, "rootpart:");
	if (prefixed) {
		value += 9;
		length -= 9U;
		if (length == 0U || value[0] != '/')
			menu_text(text, "/");

		menu_text_bytes(text, value, length);
		return;
	}

	/* A file of the loader's partition may say so. */
	prefixed = env_starts(value, length, "boot0:");
	if (prefixed) {
		value += 6;
		length -= 6U;
	}

	/* A value naming another volume is shown as it is. */
	for (index = 0U; index < length; index++) {
		if (value[index] == ':') {
			menu_text_bytes(text, value, length);
			return;
		}
	}

	env_strip_slashes(&value, &length);
	env_efi_word(menu, text, value, length);
}

/* Words the kernel the settings have now; returns 0 for none. */
static int
env_kernel_current(
	const struct zbl_menu *menu,
	struct menu_text *text)
{
	const struct zbl_config *config;
	const char *value;
	size_t length;

	/* A choice that could not be written still says which kernel is meant. */
	if (menu->edit_refused && menu->choice.kernel_set) {
		if (menu->choice.kernel_place == ZBL_BOOT_PLACE_FAT) {
			env_efi_word(menu, text, menu->choice.kernel, env_length(menu->choice.kernel));
			return 1;
		}

		menu_text(text, "/boot/");
		menu_text(text, menu->choice.kernel);
		return 1;
	}

	/* Otherwise the configuration made, or the one it is made from. */
	config = &menu->made;
	if (menu->edit_refused)
		config = &menu->base;

	value = NULL;
	length = zbl_config_get(config, "kernel", 0U, &value);
	if (length == 0U)
		return 0;

	env_kernel_word(menu, value, length, text);

	/* Succeeded: the kernel is worded. */
	return 1;
}

/* Words the value a setting has in the saved settings; returns 0 for none. */
static int
env_saved_get(
	const struct zbl_menu *menu,
	const char *name,
	struct menu_text *text)
{
	const struct zbl_config *saved;
	struct menu_system system;
	const char *value;
	size_t length;
	int named;
	int set;

	/* Without saved settings there is no value. */
	saved = menu->machine->saved;
	if (saved == NULL)
		return 0;

	/* The system. */
	named = env_is(name, env_length(name), "boot-device");
	if (named) {
		menu_system_of(menu, saved, &system);
		set = env_system_word(menu, &system, text);
		return set;
	}

	/* The kernel. */
	named = env_is(name, env_length(name), "boot-file");
	if (named) {
		value = NULL;
		length = zbl_config_get(saved, "kernel", 0U, &value);
		if (length == 0U)
			return 0;

		env_kernel_word(menu, value, length, text);
		return 1;
	}

	/* An image's data image. */
	length = menu_data_of(saved, &value);
	if (length == 0U)
		return 0;

	env_efi_word(menu, text, value, length);

	/* Succeeded: the value is worded. */
	return 1;
}

/*
 * Reads the next line of a configuration that has a name and a value, from a
 * position it moves past the line.  Returns 0 at the end of the text.
 */
static int
env_line_next(
	const struct zbl_config *config,
	size_t *position,
	struct env_line *line)
{
	const char *text;
	size_t start;
	size_t end;
	size_t length;
	size_t equal;

	/* Takes one line after another until one has both. */
	text = (const char *)config->text;
	while (*position < config->size) {
		start = *position;
		end = start;
		while (end < config->size && text[end] != '\n')
			end++;

		*position = end + 1U;

		/* A CR before the LF is part of the ending. */
		length = end - start;
		if (length != 0U && text[start + length - 1U] == '\r')
			length--;

		/* A comment is not a setting. */
		if (length == 0U || text[start] == '#')
			continue;

		/* The name ends at the first '=', and the value follows it. */
		equal = 0U;
		while (equal < length && text[start + equal] != '=')
			equal++;

		if (equal == 0U || equal + 1U >= length)
			continue;

		line->name = text + start;
		line->name_length = equal;
		line->value = text + start + equal + 1U;
		line->value_length = length - equal - 1U;
		return 1;
	}

	/* Reports the end of the text. */
	return 0;
}

/* Reports whether a line is not listed: the three names' lines and what the loader keeps. */
static int
env_line_hidden(
	const struct env_line *line)
{
	static const char *const names[] = { "rootpart", "kernel", "overlay-root", "overlay-data" };
	unsigned index;
	int named;

	/* The lines shown as boot-device, boot-file and data-file. */
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		named = env_is(line->name, line->name_length, names[index]);
		if (named)
			return 1;
	}

	/* The lines the loader alone reads, but the one a person sets. */
	named = env_starts(line->name, line->name_length, "menu.");
	if (!named)
		return 0;

	named = env_is(line->name, line->name_length, "menu.wait");
	if (named)
		return 0;

	/* Reports a line of the loader's. */
	return 1;
}

/* Counts the lines of a line's name that stand before it. */
static unsigned
env_line_before(
	const struct zbl_config *config,
	const struct env_line *line)
{
	struct env_line other;
	size_t position;
	size_t index;
	unsigned count;
	int same;
	int found;

	/* Walks the lines up to the one asked about. */
	position = 0U;
	count = 0U;
	for (;;) {
		found = env_line_next(config, &position, &other);
		if (!found || other.name >= line->name)
			break;

		/* The names are compared whole. */
		if (other.name_length != line->name_length)
			continue;

		same = 1;
		for (index = 0U; index < line->name_length; index++) {
			if (other.name[index] != line->name[index])
				same = 0;
		}

		if (same)
			count++;
	}

	/* Reports the count. */
	return count;
}

/* Writes the row of one of the three names, its value and its saved one. */
static int
env_row_special(
	struct zbl_menu *menu,
	const char *name,
	char *row,
	size_t size)
{
	char current[ENV_VALUE_SIZE];
	char saved[ENV_VALUE_SIZE];
	struct menu_text current_text;
	struct menu_text saved_text;
	struct zbl_ok_text asked;

	/* Words both. */
	asked.bytes = name;
	asked.length = env_length(name);
	menu_text_start(&current_text, current, sizeof(current));
	menu_text_start(&saved_text, saved, sizeof(saved));
	(void)menu_env_get(menu, asked, &current_text);
	(void)env_saved_get(menu, name, &saved_text);

	/* Writes the row. */
	env_row_write(row, size, name, asked.length, current, current_text.length, saved, saved_text.length);

	/* Succeeded: the row is written. */
	return 1;
}

/* Writes a row of the table: a mark when the values differ, the name and both values. */
static void
env_row_write(
	char *row,
	size_t size,
	const char *name,
	size_t name_length,
	const char *current,
	size_t current_length,
	const char *saved,
	size_t saved_length)
{
	struct menu_text text;
	size_t index;
	int differs;

	/* Compares the two values. */
	differs = 0;
	if (current_length != saved_length)
		differs = 1;

	for (index = 0U; !differs && index < current_length; index++) {
		if (current[index] != saved[index])
			differs = 1;
	}

	/* The mark, the name and the value. */
	menu_text_start(&text, row, size);
	if (differs)
		menu_text(&text, "* ");
	else
		menu_text(&text, "  ");

	menu_text_bytes(&text, name, name_length);
	env_pad(&text, ENV_VALUE_COLUMN);
	menu_text_bytes(&text, current, current_length);

	/* The saved value, when there is one. */
	if (saved_length == 0U)
		return;

	env_pad(&text, ENV_SAVED_COLUMN);
	menu_text_bytes(&text, saved, saved_length);
}

/* Writes the index-th matching item of a kind and place, counting those passed in seen. */
static int
env_file_group(
	struct zbl_menu *menu,
	enum zbl_boot_item_kind kind,
	uint16_t place,
	const char *part,
	unsigned index,
	unsigned *seen,
	char *row,
	size_t size)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct menu_text text;
	uint32_t at;
	int matches;

	/* Looks at the list in its order. */
	list = menu->machine->list;
	for (at = 0U; at < list->count; at++) {
		item = &list->items[list->order[at]];
		if ((enum zbl_boot_item_kind)item->kind != kind || item->place != place)
			continue;

		/* A part given narrows the names. */
		matches = zbl_boot_name_matches(item->name, part);
		if (!matches)
			continue;

		if (*seen != index) {
			(*seen)++;
			continue;
		}

		/* The name as it is typed, then the right text at its column. */
		menu_text_start(&text, row, size);
		if (place == ZBL_BOOT_PLACE_FAT) {
			env_efi_word(menu, &text, item->name, env_length(item->name));
		} else {
			menu_text(&text, "/boot/");
			menu_text(&text, item->name);
		}

		env_pad(&text, ENV_DETAIL_COLUMN);
		menu_item_detail(menu, item, &text);
		return 1;
	}

	/* Reports that the row is in a later group. */
	return 0;
}

/* Adds blanks up to a column, or one blank when the text is past it. */
static void
env_pad(
	struct menu_text *text,
	size_t column)
{
	/* A text past the column still gets a blank. */
	if (text->length >= column) {
		menu_text(text, " ");
		return;
	}

	/* A cut text takes no more. */
	while (!text->cut && text->length < column)
		menu_text(text, " ");
}

/* Copies bytes into a terminated string, cut to its room. */
static void
env_copy(
	char *destination,
	size_t size,
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Copies what fits before the NUL. */
	if (length > size - 1U)
		length = size - 1U;

	for (index = 0U; index < length; index++)
		destination[index] = bytes[index];

	destination[length] = '\0';
}

/* Passes the slashes at the start of a name of the loader's partition. */
static void
env_strip_slashes(
	const char **bytes,
	size_t *length)
{
	/* Each one is passed. */
	while (*length != 0U && (**bytes == '/' || **bytes == '\\')) {
		(*bytes)++;
		(*length)--;
	}
}

/* Reports whether bytes are a string, the case mattering. */
static int
env_is(
	const char *bytes,
	size_t length,
	const char *string)
{
	size_t index;

	/* Compares each byte, and the string must end with them. */
	for (index = 0U; index < length; index++) {
		if (string[index] != bytes[index] || string[index] == '\0')
			return 0;
	}

	if (string[length] != '\0')
		return 0;

	/* Reports the same text. */
	return 1;
}

/* Reports whether bytes start with a prefix. */
static int
env_starts(
	const char *bytes,
	size_t length,
	const char *prefix)
{
	size_t index;

	/* Compares each byte of the prefix. */
	for (index = 0U; prefix[index] != '\0'; index++) {
		if (index >= length || bytes[index] != prefix[index])
			return 0;
	}

	/* Reports that they start so. */
	return 1;
}

/* Measures a string. */
static size_t
env_length(
	const char *string)
{
	size_t length;

	/* Counts the bytes before the NUL. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}
