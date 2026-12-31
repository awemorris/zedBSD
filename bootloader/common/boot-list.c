/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' list of the kernels and system images on a disk.
 *
 * A name starting with vmunix is a kernel, rootfs.img and rootfs-*.img are
 * system images, data.img and data-*.img are data images; the case does not
 * matter.  Names ending in .new, .tmp or .swap are half written and are not
 * listed, nor are names the boot configuration cannot hold.  An empty file
 * is not listed, nor a kernel larger than a loader loads.
 *
 * The list holds the newest ZBL_BOOT_LIST_MAX items by modification date,
 * and always the kernels named vmunix and vmunix.old.  A scan reads the
 * inodes of a batch of names in the order of their numbers, so that one read
 * of an inode table block serves all of them.
 */

#include "bootloader/common/boot-list.h"

/* The largest kernel a loader loads. */
#define BOOT_KERNEL_SIZE_MAX UINT64_C(0x04000000)

/* The file types in an inode's mode, as UFS stores them. */
#define BOOT_MODE_TYPE 0170000U
#define BOOT_MODE_REGULAR 0100000U

/* The last second of the year 9999, the latest date the calendar gives. */
#define BOOT_SECONDS_MAX INT64_C(253402300799)

/* The seconds of a day. */
#define BOOT_DAY_SECONDS 86400

/* The days from the first day of the year 0, the calendar's origin, to 1970. */
#define BOOT_EPOCH_DAYS 719468U

/* The days of one cycle of 400 years. */
#define BOOT_ERA_DAYS 146097U

/* The rank of a kernel: the current one, the previous one and all others. */
#define BOOT_RANK_CURRENT 0
#define BOOT_RANK_PREVIOUS 1
#define BOOT_RANK_OTHER 2

static size_t name_length(const char *name);
static char lower(char character);
static int text_equal(const char *first, const char *second);
static int text_starts(const char *name, const char *prefix);
static int text_ends(const char *name, size_t length, const char *suffix);
static int names_compare(const char *first, const char *second);
static int name_printable(const char *name, size_t length);
static int name_half_written(const char *name, size_t length);
static int version_character(char character);
static int kernel_rank(const struct zbl_boot_item *item);
static int item_compare(const struct zbl_boot_item *first, const struct zbl_boot_item *second);
static void item_copy(struct zbl_boot_item *destination, const struct zbl_boot_item *source);
static uint32_t oldest_replaceable(const struct zbl_boot_list *list);
static enum zbl_ufs_result scan_batch(struct zbl_boot_list *list, struct zbl_ufs_volume *volume, uint32_t count);

/*
 * Empties a list.
 */
void
zbl_boot_list_init(
	struct zbl_boot_list *list)
{
	/* Refuses a call without its list. */
	if (list == 0)
		return;

	/* Forgets the items and the inode block read for the last scan. */
	list->count = 0;
	list->truncated = 0;
	list->cache.fragment = 0;
}

/*
 * Tells what a file name says the file is.
 *
 * ZBL_BOOT_ITEM_NONE stands for a name the list does not take.
 */
enum zbl_boot_item_kind
zbl_boot_name_kind(
	const char *name)
{
	size_t length;
	int printable;
	int half_written;
	int matches;
	int image;

	/* Refuses a call without its name. */
	if (name == 0)
		return ZBL_BOOT_ITEM_NONE;

	/* Refuses a name the list cannot store. */
	length = name_length(name);
	if (length == 0 || length >= ZBL_BOOT_NAME_STORAGE)
		return ZBL_BOOT_ITEM_NONE;

	/* Refuses a name the boot configuration cannot hold. */
	printable = name_printable(name, length);
	if (!printable)
		return ZBL_BOOT_ITEM_NONE;

	/* Refuses a file that is still being written. */
	half_written = name_half_written(name, length);
	if (half_written)
		return ZBL_BOOT_ITEM_NONE;

	/* A kernel is any name starting with vmunix. */
	matches = text_starts(name, "vmunix");
	if (matches)
		return ZBL_BOOT_ITEM_KERNEL;

	/* A system image is rootfs.img or rootfs-*.img. */
	image = text_ends(name, length, ".img");
	matches = text_equal(name, "rootfs.img");
	if (matches)
		return ZBL_BOOT_ITEM_SYSTEM;
	matches = text_starts(name, "rootfs-");
	if (matches && image)
		return ZBL_BOOT_ITEM_SYSTEM;

	/* A data image is data.img or data-*.img. */
	matches = text_equal(name, "data.img");
	if (matches)
		return ZBL_BOOT_ITEM_DATA;
	matches = text_starts(name, "data-");
	if (matches && image)
		return ZBL_BOOT_ITEM_DATA;

	/* Any other name is none of them. */
	return ZBL_BOOT_ITEM_NONE;
}

/*
 * Finds the version a kernel or system image name carries.
 *
 * It returns the version's length and makes *version point at it inside
 * name, or returns 0 and clears *version when the name carries none.
 */
size_t
zbl_boot_name_version(
	const char *name,
	const char **version)
{
	enum zbl_boot_item_kind kind;
	const char *start;
	size_t length;
	size_t index;
	int matches;
	int allowed;

	/* Refuses a call without its objects. */
	if (name == 0 || version == 0)
		return 0;
	*version = 0;

	/* Finds where the version would be: after vmunix- or rootfs- and before .img. */
	kind = zbl_boot_name_kind(name);
	length = name_length(name);
	if (kind == ZBL_BOOT_ITEM_KERNEL) {
		matches = text_starts(name, "vmunix-");
		if (!matches)
			return 0;
		start = name + 7;
		length -= 7;
	} else if (kind == ZBL_BOOT_ITEM_SYSTEM) {
		matches = text_starts(name, "rootfs-");
		if (!matches)
			return 0;
		start = name + 7;
		length -= 7 + 4;
	} else {
		return 0;
	}

	/* Refuses an empty or long version. */
	if (length == 0 || length > ZBL_BOOT_VERSION_MAX)
		return 0;

	/* Refuses a version with another character. */
	for (index = 0; index < length; index++) {
		allowed = version_character(start[index]);
		if (!allowed)
			return 0;
	}

	/* Succeeded: the version is inside the name. */
	*version = start;
	return length;
}

/*
 * Reports whether a kernel and a system image belong together: the same
 * version, or vmunix with rootfs.img.
 */
int
zbl_boot_names_pair(
	const char *kernel,
	const char *system)
{
	enum zbl_boot_item_kind kind;
	const char *kernel_version;
	const char *system_version;
	size_t kernel_length;
	size_t system_length;
	size_t index;
	char kernel_letter;
	char system_letter;
	int same;

	/* Refuses names that are not a kernel and a system image. */
	kind = zbl_boot_name_kind(kernel);
	if (kind != ZBL_BOOT_ITEM_KERNEL)
		return 0;
	kind = zbl_boot_name_kind(system);
	if (kind != ZBL_BOOT_ITEM_SYSTEM)
		return 0;

	/* Two versioned names belong together when the versions are the same. */
	kernel_length = zbl_boot_name_version(kernel, &kernel_version);
	system_length = zbl_boot_name_version(system, &system_version);
	if (kernel_length != 0 && system_length != 0) {
		if (kernel_length != system_length)
			return 0;
		for (index = 0; index < kernel_length; index++) {
			kernel_letter = lower(kernel_version[index]);
			system_letter = lower(system_version[index]);
			if (kernel_letter != system_letter)
				return 0;
		}
		return 1;
	}

	/* Without versions, only the current kernel and image belong together. */
	same = text_equal(kernel, "vmunix");
	if (!same)
		return 0;
	same = text_equal(system, "rootfs.img");
	if (!same)
		return 0;

	/* Reports the current pair. */
	return 1;
}

/*
 * Adds one item, if its name and size allow it.
 *
 * The item's kind is taken from its name.  When the list is full, the oldest
 * item other than vmunix and vmunix.old makes room, unless the new one is
 * older than it.  Returns 1 when the item is added.
 */
int
zbl_boot_list_add(
	struct zbl_boot_list *list,
	const struct zbl_boot_item *item)
{
	enum zbl_boot_item_kind kind;
	uint32_t slot;
	int rank;

	/* Refuses a call without its objects. */
	if (list == 0 || item == 0)
		return 0;

	/* Refuses a name the list does not take. */
	kind = zbl_boot_name_kind(item->name);
	if (kind == ZBL_BOOT_ITEM_NONE)
		return 0;

	/* Refuses an empty file and a kernel no loader loads. */
	if (item->size == 0)
		return 0;
	if (kind == ZBL_BOOT_ITEM_KERNEL && item->size > BOOT_KERNEL_SIZE_MAX)
		return 0;

	/* Takes the next free place, or makes room in a full list. */
	if (list->count < ZBL_BOOT_LIST_MAX) {
		slot = list->count;
		list->order[slot] = (uint16_t)slot;
		list->count++;
	} else {
		list->truncated = 1;
		slot = oldest_replaceable(list);
		if (slot == list->count)
			return 0;
		rank = BOOT_RANK_OTHER;
		if (kind == ZBL_BOOT_ITEM_KERNEL)
			rank = kernel_rank(item);
		if (rank == BOOT_RANK_OTHER && item->modified < list->items[slot].modified)
			return 0;
	}

	/* Stores the item with the kind its name gives. */
	item_copy(&list->items[slot], item);
	list->items[slot].kind = (uint8_t)kind;

	/* Succeeded: the list holds the item. */
	return 1;
}

/*
 * Adds the kernels and images a directory of a UFS volume holds.
 *
 * Only regular files are listed; a symbolic link is not followed.  An error
 * is reported after the items that were read have been added, and a damaged
 * inode only leaves its own name out.  The scan stops after
 * ZBL_BOOT_LIST_EXAMINED_MAX names and marks the list truncated.
 */
enum zbl_ufs_result
zbl_boot_list_scan(
	struct zbl_boot_list *list,
	struct zbl_ufs_volume *volume,
	const char *path,
	uint16_t place)
{
	struct zbl_ufs_directory directory;
	struct zbl_ufs_entry entry;
	struct zbl_boot_item *item;
	enum zbl_ufs_result result;
	enum zbl_ufs_result batch_result;
	enum zbl_boot_item_kind kind;
	uint32_t examined;
	uint32_t batched;
	size_t length;
	size_t index;

	/* Refuses a call without its objects. */
	if (list == 0 || volume == 0 || path == 0)
		return ZBL_UFS_INVALID_ARGUMENT;

	/* The inode block of another volume must not serve this one. */
	list->cache.fragment = 0;

	/* Opens the directory. */
	result = zbl_ufs_directory_open(volume, path, &directory);
	if (result != ZBL_UFS_OK)
		return result;

	/* Gathers the listable names in batches and reads each batch's inodes. */
	examined = 0;
	batched = 0;
	for (;;) {
		result = zbl_ufs_directory_next(volume, &directory, &entry);
		if (result != ZBL_UFS_OK)
			break;

		/* Stops a scan of an endless directory. */
		if (examined == ZBL_BOOT_LIST_EXAMINED_MAX) {
			list->truncated = 1;
			result = ZBL_UFS_NOT_FOUND;
			break;
		}
		examined++;

		/* Passes over a name with a NUL in it and a name not listed. */
		length = name_length(entry.name);
		if (length != entry.name_length)
			continue;
		kind = zbl_boot_name_kind(entry.name);
		if (kind == ZBL_BOOT_ITEM_NONE)
			continue;

		/* Keeps the name and the number until the batch is read. */
		item = &list->batch[batched];
		item->number = entry.number;
		item->place = place;
		item->kind = (uint8_t)kind;
		for (index = 0; index <= length; index++)
			item->name[index] = entry.name[index];
		batched++;

		/* Reads the inodes of a full batch. */
		if (batched == ZBL_BOOT_LIST_BATCH) {
			batch_result = scan_batch(list, volume, batched);
			if (batch_result != ZBL_UFS_OK)
				return batch_result;
			batched = 0;
		}
	}

	/* Reads the inodes of what is left, even after an error of the directory. */
	batch_result = scan_batch(list, volume, batched);

	/* Reports the error of the directory first, then that of the inodes. */
	if (result != ZBL_UFS_NOT_FOUND)
		return result;
	if (batch_result != ZBL_UFS_OK)
		return batch_result;

	/* Succeeded: the whole directory was read. */
	return ZBL_UFS_OK;
}

/*
 * Puts the items in the order a menu shows them.
 *
 * Kernels, system images and data images, then the partitions by number with
 * FAT last, then for kernels vmunix and vmunix.old, then the newest first and
 * the names in order.
 */
void
zbl_boot_list_sort(
	struct zbl_boot_list *list)
{
	uint32_t index;
	uint32_t at;
	uint16_t moving;
	int compared;

	/* Refuses a call without its list. */
	if (list == 0)
		return;

	/* Inserts each item among those before it, moving only the numbers. */
	for (index = 1; index < list->count; index++) {
		moving = list->order[index];
		for (at = index; at > 0; at--) {
			compared = item_compare(&list->items[moving], &list->items[list->order[at - 1U]]);
			if (compared >= 0)
				break;
			list->order[at] = list->order[at - 1U];
		}
		list->order[at] = moving;
	}
}

/*
 * Reports whether a name holds a part, the case not mattering.  An empty part
 * is in every name.
 */
int
zbl_boot_name_matches(
	const char *name,
	const char *part)
{
	size_t start;
	size_t index;
	char name_letter;
	char part_letter;

	/* Refuses a call without its objects. */
	if (name == 0 || part == 0)
		return 0;

	/* Tries the part at each place of the name. */
	start = 0;
	for (;;) {
		for (index = 0; part[index] != '\0'; index++) {
			name_letter = lower(name[start + index]);
			part_letter = lower(part[index]);
			if (name_letter != part_letter)
				break;
		}

		/* The whole part was found. */
		if (part[index] == '\0')
			return 1;

		/* No place is left. */
		if (name[start] == '\0')
			return 0;
		start++;
	}
}

/*
 * Counts the seconds from 1970 to a UTC date.
 *
 * A field outside its range is taken as the nearest end of it.
 */
int64_t
zbl_boot_seconds(
	unsigned year,
	unsigned month,
	unsigned day,
	unsigned hour,
	unsigned minute,
	unsigned second)
{
	uint64_t shifted_year;
	uint64_t era;
	uint64_t year_of_era;
	uint64_t month_from_march;
	uint64_t day_of_year;
	uint64_t day_of_era;
	int64_t days;
	int64_t seconds;

	/* Keeps the fields inside the ranges the arithmetic takes. */
	if (year < 1970U)
		year = 1970U;
	if (year > 9999U)
		year = 9999U;
	if (month < 1U)
		month = 1U;
	if (month > 12U)
		month = 12U;
	if (day < 1U)
		day = 1U;
	if (day > 31U)
		day = 31U;
	if (hour > 23U)
		hour = 23U;
	if (minute > 59U)
		minute = 59U;
	if (second > 59U)
		second = 59U;

	/* Counts the days with years starting in March, so that a leap day ends its year. */
	shifted_year = year;
	month_from_march = (uint64_t)month + 9U;
	if (month > 2U)
		month_from_march = (uint64_t)month - 3U;
	else
		shifted_year--;
	era = shifted_year / 400U;
	year_of_era = shifted_year - era * 400U;
	day_of_year = (153U * month_from_march + 2U) / 5U + day - 1U;
	day_of_era = year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
	days = (int64_t)(era * BOOT_ERA_DAYS + day_of_era) - (int64_t)BOOT_EPOCH_DAYS;

	/* Adds the time of day. */
	seconds = days * BOOT_DAY_SECONDS;
	seconds += (int64_t)hour * 3600 + (int64_t)minute * 60 + (int64_t)second;

	/* Reports the count. */
	return seconds;
}

/*
 * Turns seconds since 1970 into a UTC date.
 *
 * A time before 1970 or after the year 9999 is taken as the nearest end.
 */
void
zbl_boot_calendar(
	int64_t seconds,
	unsigned *year,
	unsigned *month,
	unsigned *day,
	unsigned *hour,
	unsigned *minute)
{
	uint64_t days;
	uint64_t of_day;
	uint64_t shifted;
	uint64_t era;
	uint64_t day_of_era;
	uint64_t year_of_era;
	uint64_t day_of_year;
	uint64_t month_from_march;
	uint64_t whole_year;
	uint64_t whole_month;

	/* Refuses a call without its outputs. */
	if (year == 0 || month == 0 || day == 0 || hour == 0 || minute == 0)
		return;

	/* Keeps the time inside the years the calendar gives. */
	if (seconds < 0)
		seconds = 0;
	if (seconds > BOOT_SECONDS_MAX)
		seconds = BOOT_SECONDS_MAX;

	/* Splits the time into days and the time of day. */
	days = (uint64_t)seconds / BOOT_DAY_SECONDS;
	of_day = (uint64_t)seconds % BOOT_DAY_SECONDS;

	/* Finds the year and month of the day, with years starting in March. */
	shifted = days + BOOT_EPOCH_DAYS;
	era = shifted / BOOT_ERA_DAYS;
	day_of_era = shifted - era * BOOT_ERA_DAYS;
	year_of_era = (day_of_era - day_of_era / 1460U + day_of_era / 36524U - day_of_era / 146096U) / 365U;
	day_of_year = day_of_era - (365U * year_of_era + year_of_era / 4U - year_of_era / 100U);
	month_from_march = (5U * day_of_year + 2U) / 153U;
	whole_year = year_of_era + era * 400U;
	whole_month = month_from_march + 3U;
	if (month_from_march >= 10U) {
		whole_month = month_from_march - 9U;
		whole_year++;
	}

	/* Hands out the date and time. */
	*year = (unsigned)whole_year;
	*month = (unsigned)whole_month;
	*day = (unsigned)(day_of_year - (153U * month_from_march + 2U) / 5U + 1U);
	*hour = (unsigned)(of_day / 3600U);
	*minute = (unsigned)(of_day % 3600U / 60U);
}

/* Measures a name up to the room of an item, so that a name with no end is seen. */
static size_t
name_length(
	const char *name)
{
	size_t length;

	/* Counts until the NUL or until the name is too long to store. */
	length = 0;
	while (length < ZBL_BOOT_NAME_STORAGE && name[length] != '\0')
		length++;

	/* Reports the length, ZBL_BOOT_NAME_STORAGE for a longer name. */
	return length;
}

/* Gives the lower case of an ASCII letter and any other byte as it is. */
static char
lower(
	char character)
{
	/* Only the capital letters change. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');

	/* Reports the byte unchanged. */
	return character;
}

/* Reports whether two names are the same, the case not mattering. */
static int
text_equal(
	const char *first,
	const char *second)
{
	size_t index;
	char first_letter;
	char second_letter;

	/* Compares until a difference or the end of the first. */
	for (index = 0; first[index] != '\0'; index++) {
		first_letter = lower(first[index]);
		second_letter = lower(second[index]);
		if (first_letter != second_letter)
			return 0;
	}

	/* The second must end where the first does. */
	if (second[index] != '\0')
		return 0;

	/* Reports the same name. */
	return 1;
}

/* Reports whether a name begins with a prefix, the case not mattering. */
static int
text_starts(
	const char *name,
	const char *prefix)
{
	size_t index;
	char name_letter;
	char prefix_letter;

	/* Compares each character of the prefix. */
	for (index = 0; prefix[index] != '\0'; index++) {
		name_letter = lower(name[index]);
		prefix_letter = lower(prefix[index]);
		if (name_letter != prefix_letter)
			return 0;
	}

	/* Reports that the prefix is there. */
	return 1;
}

/* Reports whether a name of a given length ends with a suffix, the case not mattering. */
static int
text_ends(
	const char *name,
	size_t length,
	const char *suffix)
{
	size_t suffix_length;
	int same;

	/* Refuses a name shorter than the suffix. */
	suffix_length = name_length(suffix);
	if (suffix_length > length)
		return 0;

	/* Compares the end of the name. */
	same = text_equal(name + (length - suffix_length), suffix);

	/* Reports whether the end matches. */
	return same;
}

/* Orders two names by their letters, the case aside, then by their bytes. */
static int
names_compare(
	const char *first,
	const char *second)
{
	size_t index;
	char first_lower;
	char second_lower;

	/* Compares the letters without their case. */
	for (index = 0; first[index] != '\0' || second[index] != '\0'; index++) {
		first_lower = lower(first[index]);
		second_lower = lower(second[index]);
		if (first_lower != second_lower) {
			if ((unsigned char)first_lower < (unsigned char)second_lower)
				return -1;
			return 1;
		}
	}

	/* Names that differ only in case are ordered by their bytes. */
	for (index = 0; first[index] != '\0'; index++) {
		if (first[index] != second[index]) {
			if ((unsigned char)first[index] < (unsigned char)second[index])
				return -1;
			return 1;
		}
	}

	/* Reports equal names. */
	return 0;
}

/* Reports whether every byte of a name is one the boot configuration holds. */
static int
name_printable(
	const char *name,
	size_t length)
{
	size_t index;
	unsigned char byte;

	/* Takes only the visible ASCII characters. */
	for (index = 0; index < length; index++) {
		byte = (unsigned char)name[index];
		if (byte < 0x21U || byte > 0x7eU)
			return 0;
	}

	/* Reports a name of visible characters. */
	return 1;
}

/* Reports whether a name ends in one of the suffixes of a half written file. */
static int
name_half_written(
	const char *name,
	size_t length)
{
	int ends;

	/* A file being written or swapped in. */
	ends = text_ends(name, length, ".new");
	if (ends)
		return 1;
	ends = text_ends(name, length, ".tmp");
	if (ends)
		return 1;
	ends = text_ends(name, length, ".swap");
	if (ends)
		return 1;

	/* Reports a finished file. */
	return 0;
}

/* Reports whether a character may be part of a version. */
static int
version_character(
	char character)
{
	/* Letters and digits. */
	if (character >= 'a' && character <= 'z')
		return 1;
	if (character >= 'A' && character <= 'Z')
		return 1;
	if (character >= '0' && character <= '9')
		return 1;

	/* The punctuation a version uses. */
	if (character == '.' || character == '_' || character == '+' || character == '-')
		return 1;

	/* Reports another character. */
	return 0;
}

/* Ranks the current kernel first and the previous one second. */
static int
kernel_rank(
	const struct zbl_boot_item *item)
{
	int same;

	/* The kernel the configuration boots. */
	same = text_equal(item->name, "vmunix");
	if (same)
		return BOOT_RANK_CURRENT;

	/* The one before it. */
	same = text_equal(item->name, "vmunix.old");
	if (same)
		return BOOT_RANK_PREVIOUS;

	/* Reports any other kernel. */
	return BOOT_RANK_OTHER;
}

/* Orders two items as a menu shows them: negative when the first comes first. */
static int
item_compare(
	const struct zbl_boot_item *first,
	const struct zbl_boot_item *second)
{
	int first_rank;
	int second_rank;
	int compared;

	/* Kernels, then system images, then data images. */
	if (first->kind != second->kind) {
		if (first->kind < second->kind)
			return -1;
		return 1;
	}

	/* The partitions by number, the FAT volume last. */
	if (first->place != second->place) {
		if (first->place < second->place)
			return -1;
		return 1;
	}

	/* Among kernels, the current and the previous one first. */
	if (first->kind == ZBL_BOOT_ITEM_KERNEL) {
		first_rank = kernel_rank(first);
		second_rank = kernel_rank(second);
		if (first_rank != second_rank) {
			if (first_rank < second_rank)
				return -1;
			return 1;
		}
	}

	/* The newest first. */
	if (first->modified != second->modified) {
		if (first->modified > second->modified)
			return -1;
		return 1;
	}

	/* Files of the same date by their names. */
	compared = names_compare(first->name, second->name);

	/* Reports the order of the names. */
	return compared;
}

/* Copies an item without the C library. */
static void
item_copy(
	struct zbl_boot_item *destination,
	const struct zbl_boot_item *source)
{
	uint8_t *output;
	const uint8_t *input;
	size_t index;

	/* Copies each byte. */
	output = (uint8_t *)destination;
	input = (const uint8_t *)source;
	for (index = 0; index < sizeof(*destination); index++)
		output[index] = input[index];
}

/*
 * Finds the oldest item a newer one may replace, or the count when only
 * vmunix and vmunix.old are left.
 */
static uint32_t
oldest_replaceable(
	const struct zbl_boot_list *list)
{
	const struct zbl_boot_item *item;
	uint32_t oldest;
	uint32_t index;
	int rank;

	/* Looks at every item but the current and previous kernels. */
	oldest = list->count;
	for (index = 0; index < list->count; index++) {
		item = &list->items[index];
		rank = BOOT_RANK_OTHER;
		if (item->kind == ZBL_BOOT_ITEM_KERNEL)
			rank = kernel_rank(item);
		if (rank != BOOT_RANK_OTHER)
			continue;
		if (oldest == list->count || item->modified < list->items[oldest].modified)
			oldest = index;
	}

	/* Reports the place to replace. */
	return oldest;
}

/*
 * Reads the inodes of a batch of names in the order of their numbers, and
 * adds the regular files among them.
 */
static enum zbl_ufs_result
scan_batch(
	struct zbl_boot_list *list,
	struct zbl_ufs_volume *volume,
	uint32_t count)
{
	struct zbl_ufs_information information;
	struct zbl_boot_item *item;
	enum zbl_ufs_result result;
	uint8_t sorted[ZBL_BOOT_LIST_BATCH];
	uint32_t index;
	uint32_t at;

	/* Sorts the batch by inode number, moving only its places. */
	for (index = 0; index < count; index++) {
		for (at = index; at > 0; at--) {
			if (list->batch[sorted[at - 1U]].number <= list->batch[index].number)
				break;
			sorted[at] = sorted[at - 1U];
		}
		sorted[at] = (uint8_t)index;
	}

	/* Asks each inode what the file is and adds it. */
	for (index = 0; index < count; index++) {
		item = &list->batch[sorted[index]];
		result = zbl_ufs_inode_information(volume, &list->cache, item->number, &information);
		if (result == ZBL_UFS_BAD_INODE)
			continue;
		if (result != ZBL_UFS_OK)
			return result;

		/* Lists only regular files: a symbolic link is not followed. */
		if ((information.mode & BOOT_MODE_TYPE) != BOOT_MODE_REGULAR)
			continue;
		item->size = information.size;
		item->modified = information.modified;
		(void)zbl_boot_list_add(list, item);
	}

	/* Succeeded: the batch is in the list. */
	return ZBL_UFS_OK;
}
