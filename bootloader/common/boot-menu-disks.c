/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The disks of the machine on the boot menu's command line.
 *
 * The loader fills a table of every disk and partition when the menu asks for
 * it (ZBL_MENU_DISKS); here its names are read: disk0:3, disk1,FILE or a
 * device path of show-disks.  A zedBSD partition of another disk is chosen by
 * its PARTUUID, so that a table read again, whose disks may be numbered anew,
 * keeps the choice.  The table's first disk is taken for the loader's one
 * only when the loader's own partition is on it.  The words of the lists, of
 * a directory and of the refusals are made here; the state of the command
 * line is in boot-menu-cli.c.
 */

#include "bootloader/common/boot-menu-internal.h"

/* What a rootpart= value of a partition starts with. */
#define PARTUUID_PREFIX "PARTUUID="

/* The columns of a row of a directory: the name's, then the size's. */
#define NAME_COLUMNS 32U
#define SIZE_COLUMNS 8U

/* The words of the refusals. */
#define TEXT_NO_DEVICE ": no such device."
#define TEXT_ONLY_DISK0 "Only a kernel of disk0 can be started."
#define TEXT_PARTITIONS_USAGE "Usage: partitions [DISK[:N]]"
#define TEXT_NO_ZEDBSD_HEAD "disk0 has no zedBSD partition "
#define TEXT_NO_PARTITION " has no partition "
#define TEXT_HOLDS_NO_ZEDBSD " holds no zedBSD."
#define TEXT_CANNOT_BE_READ " cannot be read as a zedBSD partition."
#define TEXT_SAME_UUID " has the same PARTUUID as "
#define TEXT_TOLD_APART ", so they cannot be told apart."
#define TEXT_NOT_FOUND " was not found on "
#define TEXT_NOT_DIRECTORY " is not a directory."
#define TEXT_NO_FILE_SYSTEM " has no file system that can be read."
#define TEXT_NOT_READ " could not be read."
#define TEXT_NO_FILES "No files."

static int disks_trusted(const struct zbl_menu *menu);
static unsigned disks_partition_disk(const struct zbl_ok_devices *devices, unsigned partition);
static void disks_partition_word(const struct zbl_ok_devices *devices, unsigned partition, struct menu_text *text);
static void disks_word(struct menu_text *text, unsigned disk);
static enum zbl_ok_place_result disks_read_place(const struct zbl_menu *menu, struct zbl_ok_text value, char *room, size_t size, struct zbl_ok_place *place);
static void disks_refuse(struct zbl_ok_text value, enum zbl_ok_place_result result, unsigned disk, struct menu_text *why);
static int disks_typed_number(struct zbl_ok_text value, struct zbl_ok_text *number);
static int disks_only_one(const struct zbl_menu *menu, unsigned disk, unsigned *partition, struct menu_text *why);
static int disks_twin(const struct zbl_ok_devices *devices, unsigned partition, unsigned *other);
static int disks_same_uuid(const char *first, size_t length, const char *second);
static char disks_lower(char character);
static size_t disks_length(const char *string);

/*
 * Reports whether the table of disks has been read and may be used.
 */
int
menu_disks_ready(
	const struct zbl_menu *menu)
{
	/* The loader gave a table and filled it once. */
	if (menu->machine->devices == NULL || !menu->machine->ok->disks_known)
		return 0;

	/* Succeeded: the table may be read. */
	return 1;
}

/*
 * Reports whether a word is a device path: it starts with '/' and its first
 * part has a '@', as no path of a file does.
 */
int
menu_disks_path(
	struct zbl_ok_text word)
{
	size_t index;

	/* Only a path from the top can be one. */
	if (word.length == 0U || word.bytes[0] != '/')
		return 0;

	/* Looks for the '@' in the first part. */
	for (index = 1U; index < word.length; index++) {
		if (word.bytes[index] == '/')
			break;

		if (word.bytes[index] == '@')
			return 1;
	}

	/* Reports a file's path. */
	return 0;
}

/*
 * Gives a device path of the table as the disk's short name and what follows
 * the path; any other word, or a path of no disk of the table, is given as it
 * is.  The result stands in room.
 */
struct zbl_ok_text
menu_disks_short(
	const struct zbl_menu *menu,
	struct zbl_ok_text word,
	char *room,
	size_t size)
{
	const struct zbl_ok_devices *devices;
	struct zbl_ok_place place;
	struct zbl_ok_text made;
	struct menu_text text;
	enum zbl_ok_place_result result;
	size_t length;
	int path;
	int ready;
	int trusted;

	/* Only a device path of a read table is rewritten. */
	path = menu_disks_path(word);
	ready = menu_disks_ready(menu);
	if (!path || !ready)
		return word;

	/* The path must name a disk that is there. */
	devices = menu->machine->devices;
	result = zbl_ok_place_read(devices, word.bytes, word.length, &place);
	if (result != ZBL_OK_PLACE_OK && result != ZBL_OK_PLACE_NO_PARTITION)
		return word;

	/* A disk0 the loader is not on has no short name here. */
	trusted = disks_trusted(menu);
	if (place.disk == 0U && !trusted)
		return word;

	/* The short name, then what stood after the path. */
	length = disks_length(devices->disks[place.disk].path.text);
	menu_text_start(&text, room, size);
	disks_word(&text, place.disk);
	menu_text_bytes(&text, word.bytes + length, word.length - length);
	if (text.cut)
		return word;

	made.bytes = room;
	made.length = text.length;

	/* Succeeded: the short form. */
	return made;
}

/*
 * Chooses the zedBSD partition a name of the table names; returns 0 and
 * writes why when it cannot.
 */
int
menu_disks_device(
	struct zbl_menu *menu,
	struct zbl_ok_text value,
	struct menu_text *why)
{
	const struct zbl_ok_devices *devices;
	const struct zbl_ok_partition *partition;
	struct zbl_ok_place place;
	struct zbl_ok_text number;
	struct menu_text text;
	enum zbl_ok_place_result result;
	char room[ZBL_OK_LINE_MAX + 1U];
	char rootpart[sizeof(PARTUUID_PREFIX) + ZBL_OK_UUID_SIZE];
	char type[ZBL_OK_TYPE_TEXT_SIZE];
	unsigned index;
	unsigned other;
	unsigned own;
	int numbered;
	int trusted;
	int done;
	int twin;

	/* Reads the name. */
	devices = menu->machine->devices;
	result = disks_read_place(menu, value, room, sizeof(room), &place);
	trusted = disks_trusted(menu);
	numbered = disks_typed_number(value, &number);

	/* A disk0 the loader is not on holds no partition it can name. */
	if ((result == ZBL_OK_PLACE_OK || result == ZBL_OK_PLACE_NO_PARTITION) && place.disk == 0U && !trusted) {
		if (numbered) {
			menu_text(why, TEXT_NO_ZEDBSD_HEAD);
			menu_text_bytes(why, number.bytes, number.length);
			menu_text(why, ".");
			return 0;
		}

		menu_text_bytes(why, value.bytes, value.length);
		menu_text(why, TEXT_NO_DEVICE);
		return 0;
	}

	if (result != ZBL_OK_PLACE_OK) {
		disks_refuse(value, result, place.disk, why);
		return 0;
	}

	/* A kernel is read only from the loader's disk. */
	if (place.file.length != 0U && place.disk != 0U) {
		menu_text(why, TEXT_ONLY_DISK0);
		return 0;
	}

	/* A disk alone names its only zedBSD partition. */
	index = place.partition;
	if (index >= ZBL_OK_PARTITION_MAX) {
		done = disks_only_one(menu, place.disk, &index, why);
		if (!done)
			return 0;
	}

	/* Only a zedBSD partition holds a system. */
	partition = &devices->partitions[index];
	if (partition->type != ZBL_OK_PARTITION_ZEDBSD_UFS) {
		disks_partition_word(devices, index, why);
		zbl_ok_partition_type_text(partition, type);
		menu_text(why, " (");
		menu_text(why, type);
		menu_text(why, ")");
		menu_text(why, TEXT_HOLDS_NO_ZEDBSD);
		return 0;
	}

	/* One of the loader's disk is one the menu already knows. */
	if (place.disk == 0U) {
		for (own = 0U; own < menu->machine->partition_count; own++) {
			if (menu->machine->partitions[own].number != partition->number)
				continue;

			menu_choose_system_partition(menu, own);
			return 1;
		}
	}

	/* A partition the menu does not know, or without a PARTUUID, cannot be named to the kernel. */
	if (place.disk == 0U || partition->uuid[0] == '\0') {
		disks_partition_word(devices, index, why);
		menu_text(why, TEXT_CANNOT_BE_READ);
		return 0;
	}

	/* The kernel names the root by its PARTUUID alone, which must be only one. */
	twin = disks_twin(devices, index, &other);
	if (twin) {
		disks_partition_word(devices, index, why);
		menu_text(why, TEXT_SAME_UUID);
		disks_partition_word(devices, other, why);
		menu_text(why, TEXT_TOLD_APART);
		return 0;
	}

	/* Chooses it by its PARTUUID. */
	menu_text_start(&text, rootpart, sizeof(rootpart));
	menu_text(&text, PARTUUID_PREFIX);
	menu_text(&text, partition->uuid);
	menu_choose_system_other(menu, rootpart);

	/* Succeeded: the partition is the system. */
	return 1;
}

/*
 * Reports whether a system is a partition of another disk, named by its
 * PARTUUID.
 */
int
menu_disks_other(
	const struct menu_system *system)
{
	static const char prefix[] = PARTUUID_PREFIX;
	size_t index;
	char left;
	char right;

	/* Only a value that is not of the loader's disk. */
	if (system->kind != ZBL_MENU_SYSTEM_OTHER || system->length < sizeof(prefix) - 1U)
		return 0;

	/* The value starts as a PARTUUID's does. */
	for (index = 0U; index < sizeof(prefix) - 1U; index++) {
		left = disks_lower(system->name[index]);
		right = disks_lower(prefix[index]);
		if (left != right)
			return 0;
	}

	/* Succeeded: it names a partition by its PARTUUID. */
	return 1;
}

/*
 * Writes the short name of the partition of the table a rootpart= value
 * names; returns 0 and writes nothing when the table has none.
 */
int
menu_disks_name(
	const struct zbl_menu *menu,
	const struct menu_system *system,
	struct menu_text *text)
{
	const struct zbl_ok_devices *devices;
	const char *uuid;
	size_t length;
	unsigned index;
	unsigned disk;
	int other;
	int ready;
	int trusted;
	int same;

	/* Only a PARTUUID of a read table can be named. */
	other = menu_disks_other(system);
	ready = menu_disks_ready(menu);
	if (!other || !ready)
		return 0;

	/* Looks for it among the partitions. */
	devices = menu->machine->devices;
	uuid = system->name + sizeof(PARTUUID_PREFIX) - 1U;
	length = system->length - (sizeof(PARTUUID_PREFIX) - 1U);
	trusted = disks_trusted(menu);
	for (index = 0U; index < devices->partition_count && index < ZBL_OK_PARTITION_MAX; index++) {
		same = disks_same_uuid(uuid, length, devices->partitions[index].uuid);
		if (!same)
			continue;

		disk = disks_partition_disk(devices, index);
		if (disk >= devices->disk_count || (disk == 0U && !trusted))
			continue;

		disks_partition_word(devices, index, text);
		return 1;
	}

	/* Reports a partition that is not there. */
	return 0;
}

/*
 * Gives the partition of the table the next start's root is, for the mark of
 * the lists; ZBL_OK_PARTITION_MAX when it is an image or not there.
 */
unsigned
menu_disks_marked(
	const struct zbl_menu *menu)
{
	const struct zbl_ok_devices *devices;
	struct menu_system system;
	const char *uuid;
	size_t length;
	unsigned index;
	int other;
	int same;

	/* The root's PARTUUID, from either kind of partition. */
	menu_system_effective(menu, &system);
	other = menu_disks_other(&system);
	if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
		uuid = menu->machine->partitions[system.partition].partuuid;
		length = disks_length(uuid);
	} else if (other) {
		uuid = system.name + sizeof(PARTUUID_PREFIX) - 1U;
		length = system.length - (sizeof(PARTUUID_PREFIX) - 1U);
	} else {
		return ZBL_OK_PARTITION_MAX;
	}

	/* Finds it in the table. */
	devices = menu->machine->devices;
	for (index = 0U; devices != NULL && index < devices->partition_count && index < ZBL_OK_PARTITION_MAX; index++) {
		same = disks_same_uuid(uuid, length, devices->partitions[index].uuid);
		if (same)
			return index;
	}

	/* Reports no partition. */
	return ZBL_OK_PARTITION_MAX;
}

/*
 * Reads the argument of partitions into the list it asks for; returns 0 and
 * writes why when it names nothing.
 */
int
menu_disks_partitions(
	struct zbl_menu *menu,
	struct zbl_ok_text argument,
	struct menu_text *why)
{
	const struct zbl_ok_devices *devices;
	struct zbl_ok_list_request *request;
	struct zbl_ok_place place;
	enum zbl_ok_place_result result;
	char room[ZBL_OK_LINE_MAX + 1U];
	size_t index;

	/* Without an argument every disk is listed. */
	request = &menu->machine->ok->request;
	request->list = ZBL_OK_LIST_PARTITIONS;
	request->disk = ZBL_OK_DISK_MAX;
	request->partition = 0U;
	request->marked = menu_disks_marked(menu);
	if (argument.length == 0U)
		return 1;

	/* One word only. */
	for (index = 0U; index < argument.length; index++) {
		if (argument.bytes[index] == ' ' || argument.bytes[index] == '\t') {
			menu_text(why, TEXT_PARTITIONS_USAGE);
			return 0;
		}
	}

	/* Without a table nothing is there. */
	devices = menu->machine->devices;
	if (devices == NULL) {
		menu_text_bytes(why, argument.bytes, argument.length);
		menu_text(why, TEXT_NO_DEVICE);
		return 0;
	}

	/* The word names a disk or a partition. */
	result = disks_read_place(menu, argument, room, sizeof(room), &place);
	if (result != ZBL_OK_PLACE_OK) {
		disks_refuse(argument, result, place.disk, why);
		return 0;
	}

	/* A file is not listed. */
	if (place.file.length != 0U) {
		menu_text(why, TEXT_PARTITIONS_USAGE);
		return 0;
	}

	/* A disk alone lists its partitions; a partition is told by itself. */
	if (place.partition >= ZBL_OK_PARTITION_MAX) {
		request->disk = place.disk;
	} else {
		request->list = ZBL_OK_LIST_PARTITION;
		request->partition = place.partition;
	}

	/* Succeeded: the list is asked for. */
	return 1;
}

/*
 * Reads "DISK[:N][,PATH]" of dir into the partition and the path to list;
 * returns 0 and writes why when it names no partition.
 */
int
menu_disks_directory(
	struct zbl_menu *menu,
	struct zbl_ok_text argument,
	struct menu_text *why)
{
	const struct zbl_ok_devices *devices;
	struct zbl_ok *ok;
	struct zbl_ok_place place;
	struct menu_text text;
	enum zbl_ok_place_result result;
	char room[ZBL_OK_LINE_MAX + 1U];
	size_t index;
	unsigned partition;
	char byte;
	int done;

	/* Without a table nothing is there. */
	devices = menu->machine->devices;
	if (devices == NULL) {
		menu_text_bytes(why, argument.bytes, argument.length);
		menu_text(why, TEXT_NO_DEVICE);
		return 0;
	}

	/* The name of the partition, then the path after ','. */
	result = disks_read_place(menu, argument, room, sizeof(room), &place);
	if (result != ZBL_OK_PLACE_OK) {
		disks_refuse(argument, result, place.disk, why);
		return 0;
	}

	/* A disk alone names its only zedBSD partition. */
	partition = place.partition;
	if (partition >= ZBL_OK_PARTITION_MAX) {
		done = disks_only_one(menu, place.disk, &partition, why);
		if (!done)
			return 0;
	}

	/* The path starts with '/' and has '/' between its parts. */
	ok = menu->machine->ok;
	ok->directory_partition = partition;
	ok->directory_named = 0;
	menu_text_start(&text, ok->job_part, sizeof(ok->job_part));
	if (place.file.length == 0U || (place.file.bytes[0] != '/' && place.file.bytes[0] != '\\'))
		menu_text(&text, "/");

	for (index = 0U; index < place.file.length; index++) {
		byte = place.file.bytes[index];
		if (byte == '\\')
			byte = '/';

		menu_text_bytes(&text, &byte, 1U);
	}

	/* Succeeded: the directory is named. */
	return 1;
}

/*
 * Writes one row of a directory: a directory's name with '/', a file's name,
 * size and date.
 */
void
menu_disks_row(
	const struct zbl_menu *menu,
	const struct zbl_menu_directory_item *item,
	struct menu_text *text)
{
	char size[ZBL_OK_SIZE_TEXT_SIZE];
	size_t start;
	size_t width;
	size_t length;

	/* A directory is told by its '/' alone. */
	start = text->length;
	menu_text(text, item->name);
	if (item->is_directory) {
		menu_text(text, "/");
		return;
	}

	/* The name fills its columns, or one blank follows a longer one. */
	width = text->length - start;
	if (width >= NAME_COLUMNS)
		menu_text(text, " ");

	while (width < NAME_COLUMNS) {
		menu_text(text, " ");
		width++;
	}

	/* The size stands at the right of its columns. */
	zbl_ok_size_text(item->size, size);
	length = disks_length(size);
	while (length < SIZE_COLUMNS) {
		menu_text(text, " ");
		length++;
	}

	menu_text(text, size);
	menu_text(text, "  ");
	menu_date(menu, text, item->modified);
}

/*
 * Writes what the end of a directory says; returns 0 when it says nothing.
 */
int
menu_disks_end(
	const struct zbl_menu *menu,
	enum zbl_menu_directory_end end,
	struct menu_text *text)
{
	const struct zbl_ok_devices *devices;
	const struct zbl_ok *ok;
	char type[ZBL_OK_TYPE_TEXT_SIZE];

	/* A directory that gave no name says so; an error says where. */
	ok = menu->machine->ok;
	devices = menu->machine->devices;
	switch (end) {
	case ZBL_MENU_DIRECTORY_ALL:
		if (ok->directory_named)
			return 0;

		menu_text(text, TEXT_NO_FILES);
		break;
	case ZBL_MENU_DIRECTORY_NOT_FOUND:
		menu_text(text, ok->job_part);
		menu_text(text, TEXT_NOT_FOUND);
		disks_partition_word(devices, ok->directory_partition, text);
		menu_text(text, ".");
		break;
	case ZBL_MENU_DIRECTORY_NOT_DIRECTORY:
		menu_text(text, ok->job_part);
		menu_text(text, TEXT_NOT_DIRECTORY);
		break;
	case ZBL_MENU_DIRECTORY_NO_FILE_SYSTEM:
		disks_partition_word(devices, ok->directory_partition, text);
		zbl_ok_partition_type_text(&devices->partitions[ok->directory_partition], type);
		menu_text(text, " (");
		menu_text(text, type);
		menu_text(text, ")");
		menu_text(text, TEXT_NO_FILE_SYSTEM);
		break;
	case ZBL_MENU_DIRECTORY_IO:
		disks_partition_word(devices, ok->directory_partition, text);
		menu_text(text, TEXT_NOT_READ);
		break;
	default:
		return 0;
	}

	/* Succeeded: the end has words. */
	return 1;
}

/*
 * Writes the path of the disk a letter of show-disks chooses, or its short
 * name when it has no path; returns 0 for a letter not on the list.
 */
int
menu_disks_letter(
	const struct zbl_menu *menu,
	char letter,
	struct menu_text *text)
{
	const struct zbl_ok_devices *devices;
	unsigned disk;

	/* The letters count the disks from 'a', in either case. */
	devices = menu->machine->devices;
	letter = disks_lower(letter);
	if (devices == NULL || letter < 'a' || letter > 'z')
		return 0;

	disk = (unsigned)(letter - 'a');
	if (disk >= devices->disk_count || disk >= ZBL_OK_DISK_MAX)
		return 0;

	/* A disk without a path is told by its short name. */
	if (devices->disks[disk].path.text[0] == '\0')
		disks_word(text, disk);
	else
		menu_text(text, devices->disks[disk].path.text);

	/* Succeeded: the letter chooses a disk. */
	return 1;
}

/* Reports whether the loader's own partition is on the table's first disk. */
static int
disks_trusted(
	const struct zbl_menu *menu)
{
	const struct zbl_ok_devices *devices;
	const struct zbl_ok_disk *disk;
	const char *own;
	size_t length;
	unsigned index;
	unsigned partition;
	int same;

	/* Without a table or the loader's PARTUUID nothing is told. */
	devices = menu->machine->devices;
	own = menu->machine->partuuid;
	if (devices == NULL || own == NULL || devices->disk_count == 0U)
		return 0;

	/* Looks for it among the first disk's partitions. */
	disk = &devices->disks[0];
	length = disks_length(own);
	for (index = 0U; index < disk->partition_count; index++) {
		partition = disk->partition_first + index;
		if (partition >= ZBL_OK_PARTITION_MAX)
			break;

		same = disks_same_uuid(own, length, devices->partitions[partition].uuid);
		if (same)
			return 1;
	}

	/* Reports another disk. */
	return 0;
}

/* Gives the disk a partition of the table is on, or disk_count when none. */
static unsigned
disks_partition_disk(
	const struct zbl_ok_devices *devices,
	unsigned partition)
{
	const struct zbl_ok_disk *disk;
	unsigned index;

	/* The disk whose run of partitions includes it. */
	for (index = 0U; index < devices->disk_count && index < ZBL_OK_DISK_MAX; index++) {
		disk = &devices->disks[index];
		if (partition >= disk->partition_first && partition - disk->partition_first < disk->partition_count)
			return index;
	}

	/* Reports none. */
	return devices->disk_count;
}

/* Writes a partition of the table as "diskK:N". */
static void
disks_partition_word(
	const struct zbl_ok_devices *devices,
	unsigned partition,
	struct menu_text *text)
{
	unsigned disk;

	/* The disk, then the partition's number. */
	disk = disks_partition_disk(devices, partition);
	disks_word(text, disk);
	menu_text(text, ":");
	menu_number(text, devices->partitions[partition].number);
}

/* Writes a disk's short name. */
static void
disks_word(
	struct menu_text *text,
	unsigned disk)
{
	/* "disk" and its number. */
	menu_text(text, "disk");
	menu_number(text, disk);
}

/* Reads a name of the table, whose short names' letters may be of either case. */
static enum zbl_ok_place_result
disks_read_place(
	const struct zbl_menu *menu,
	struct zbl_ok_text value,
	char *room,
	size_t size,
	struct zbl_ok_place *place)
{
	enum zbl_ok_place_result result;
	size_t length;
	size_t index;

	/* Copies the name, the letters of "disk" made small. */
	length = value.length;
	if (length > size - 1U)
		length = size - 1U;

	for (index = 0U; index < length; index++)
		room[index] = value.bytes[index];

	room[length] = '\0';
	for (index = 0U; index < 4U && index < length && room[0] != '/'; index++)
		room[index] = disks_lower(room[index]);

	result = zbl_ok_place_read(menu->machine->devices, room, length, place);

	/* Reports what it named. */
	return result;
}

/* Writes why a name of the table names nothing. */
static void
disks_refuse(
	struct zbl_ok_text value,
	enum zbl_ok_place_result result,
	unsigned disk,
	struct menu_text *why)
{
	struct zbl_ok_text number;
	size_t length;
	int numbered;
	int path;

	/* A partition that is not there is told by the number typed. */
	numbered = disks_typed_number(value, &number);
	if (result == ZBL_OK_PLACE_NO_PARTITION && numbered) {
		disks_word(why, disk);
		menu_text(why, TEXT_NO_PARTITION);
		menu_text_bytes(why, number.bytes, number.length);
		menu_text(why, ".");
		return;
	}

	/* A disk that is not there is told by its name alone, a path up to its ':'. */
	length = value.length;
	if (result == ZBL_OK_PLACE_NO_DISK) {
		path = menu_disks_path(value);
		for (length = 0U; length < value.length; length++) {
			if (value.bytes[length] == ':' || (!path && value.bytes[length] == ','))
				break;
		}
	}

	menu_text_bytes(why, value.bytes, length);
	menu_text(why, TEXT_NO_DEVICE);
}

/* Gives the digits of the partition's number typed after ':'; returns 0 when there are none. */
static int
disks_typed_number(
	struct zbl_ok_text value,
	struct zbl_ok_text *number)
{
	size_t start;
	size_t end;

	/* The number follows the first ':'. */
	number->bytes = "";
	number->length = 0U;
	for (start = 0U; start < value.length; start++) {
		if (value.bytes[start] == ':')
			break;
	}

	if (start >= value.length)
		return 0;

	start++;
	end = start;
	while (end < value.length && value.bytes[end] >= '0' && value.bytes[end] <= '9')
		end++;

	if (end == start)
		return 0;

	number->bytes = value.bytes + start;
	number->length = end - start;

	/* Succeeded: a number was typed. */
	return 1;
}

/* Gives the only zedBSD partition of a disk; writes why when there is not just one. */
static int
disks_only_one(
	const struct zbl_menu *menu,
	unsigned disk,
	unsigned *partition,
	struct menu_text *why)
{
	const struct zbl_ok_devices *devices;
	const struct zbl_ok_disk *found;
	unsigned index;
	unsigned at;
	unsigned count;
	unsigned told;

	/* Counts them. */
	devices = menu->machine->devices;
	found = &devices->disks[disk];
	count = 0U;
	for (index = 0U; index < found->partition_count; index++) {
		at = found->partition_first + index;
		if (at >= ZBL_OK_PARTITION_MAX)
			break;

		if (devices->partitions[at].type != ZBL_OK_PARTITION_ZEDBSD_UFS)
			continue;

		*partition = at;
		count++;
	}

	/* Just one is meant. */
	if (count == 1U)
		return 1;

	/* None says so. */
	disks_word(why, disk);
	if (count == 0U) {
		menu_text(why, " has no zedBSD partition.");
		return 0;
	}

	/* More than one are told by their numbers. */
	menu_text(why, " has ");
	menu_number(why, count);
	menu_text(why, " zedBSD partitions. Say which: ");
	told = 0U;
	for (index = 0U; index < found->partition_count; index++) {
		at = found->partition_first + index;
		if (at >= ZBL_OK_PARTITION_MAX)
			break;

		if (devices->partitions[at].type != ZBL_OK_PARTITION_ZEDBSD_UFS)
			continue;

		if (told != 0U && told == count - 1U)
			menu_text(why, " or ");
		else if (told != 0U)
			menu_text(why, ", ");

		disks_partition_word(devices, at, why);
		told++;
	}

	menu_text(why, ".");

	/* Reports that none was chosen. */
	return 0;
}

/* Finds another partition of the table with the same PARTUUID. */
static int
disks_twin(
	const struct zbl_ok_devices *devices,
	unsigned partition,
	unsigned *other)
{
	const char *uuid;
	size_t length;
	unsigned index;
	int same;

	/* Compares every other one. */
	uuid = devices->partitions[partition].uuid;
	length = disks_length(uuid);
	for (index = 0U; index < devices->partition_count && index < ZBL_OK_PARTITION_MAX; index++) {
		if (index == partition)
			continue;

		same = disks_same_uuid(uuid, length, devices->partitions[index].uuid);
		if (same) {
			*other = index;
			return 1;
		}
	}

	/* Reports no twin. */
	return 0;
}

/* Reports whether a PARTUUID of a length is another, the case not mattering; an empty one is none. */
static int
disks_same_uuid(
	const char *first,
	size_t length,
	const char *second)
{
	int same;

	/* A partition without one is never named by it. */
	if (length == 0U || second[0] == '\0')
		return 0;

	same = menu_name_is(first, length, second);

	/* Reports what the comparison said. */
	return same;
}

/* Makes a capital letter small. */
static char
disks_lower(
	char character)
{
	/* Only the letters change. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');

	/* Reports any other byte as it is. */
	return character;
}

/* Measures a string. */
static size_t
disks_length(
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
