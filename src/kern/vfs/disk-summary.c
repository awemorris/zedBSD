/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The summary of a whole disk: one line with its name, its size, its model
 * and its partitions, for the person at the console.  A disk with more to
 * tell than a row of the console holds goes on in indented lines, which begin
 * with a whole partition.  The places of the partitions on the disk are
 * diagnostic records and are not part of it.
 */

#include "disk-summary.h"

#include <kern/kcrt.h>
#include <uapi/errno.h>

#include <stdarg.h>
#include <stdint.h>

/* The room for a size; a device that reports nonsense still fits. */
#define SUMMARY_SIZE_MAX 32U

/* The longest model: the vendor, a space, the model and the NUL. */
#define SUMMARY_MODEL_MAX 64U

/* The longest item: the kind of table, a partition's number and its size. */
#define SUMMARY_ITEM_MAX 80U

/*
 * The most characters of a line.  The console has 80 columns, and a character
 * in the last one already moves the cursor to the next row.
 */
#define SUMMARY_LINE_MAX 79U

static void summary_append(char *text, size_t capacity, size_t *used, const char *format, ...) __attribute__((format(printf, 4, 5)));
static void summary_item(char *text, size_t capacity, size_t *used, const char *item);
static void summary_size(char *out, size_t size, uint64_t blocks, uint32_t block_size);
static void summary_name(char *out, size_t size, size_t *used, const char *field, size_t length);
static void summary_model(char *out, size_t size, const struct disk *disk);
static int summary_listed(const struct partition *entry);
static const char *summary_table(const char *table);
static void summary_failure(char *text, size_t capacity, size_t *used, int count);

/*
 * Writes the line that tells what a whole disk is.
 */
void
vfs_disk_summary(
	char *text,
	size_t capacity,
	const struct disk *disk,
	const char *table,
	const struct partition *entries,
	int count)
{
	char size[SUMMARY_SIZE_MAX];
	char model[SUMMARY_MODEL_MAX];
	char item[SUMMARY_ITEM_MAX];
	const char *comma;
	size_t used;
	size_t kind_length;
	unsigned listed;
	unsigned named;
	int slot;

	/* A buffer of nothing takes no text. */
	if (text == NULL || capacity == 0U)
		return;
	text[0] = '\0';
	used = 0U;

	/* Takes the names of the hardware, which are often padded with spaces. */
	summary_model(model, sizeof(model), disk);

	/* A drive without a medium has neither a size nor a table. */
	if (disk->d_block_count == 0U) {
		summary_append(text, capacity, &used, "%s: no medium", disk->d_name);
		if (model[0] != '\0')
			summary_append(text, capacity, &used, " (%s)", model);
		return;
	}

	/* Begins with the name, the size and the model. */
	summary_size(size, sizeof(size), disk->d_block_count, disk->d_block_size);
	summary_append(text, capacity, &used, "%s: %s", disk->d_name, size);
	if (model[0] != '\0')
		summary_append(text, capacity, &used, " (%s)", model);
	summary_append(text, capacity, &used, ",");

	/* A scan that failed says why nothing is listed. */
	if (count < 0) {
		summary_failure(text, capacity, &used, count);
		return;
	}

	/* Counts the partitions there are to name, never past the table. */
	if (count > (int)PARTITION_MAX)
		count = (int)PARTITION_MAX;
	listed = 0U;
	for (slot = 0; slot < count; slot++) {
		if (summary_listed(&entries[slot]))
			listed++;
	}

	/* A table without a partition, or neither of the two. */
	if (listed == 0U) {
		if (table[0] == '\0')
			(void)kern_snprintf(item, sizeof(item), "no partitions");
		else
			(void)kern_snprintf(item, sizeof(item), "%s: no partitions", summary_table(table));
		summary_item(text, capacity, &used, item);
		return;
	}

	/* The first item begins with the kind of table; some readers record none. */
	if (table[0] == '\0')
		(void)kern_snprintf(item, sizeof(item), "partitions: ");
	else
		(void)kern_snprintf(item, sizeof(item), "%s: ", summary_table(table));
	kind_length = kern_strlen(item);

	/* Names the first partitions with their sizes. */
	named = 0U;
	for (slot = 0; slot < count; slot++) {
		if (!summary_listed(&entries[slot]))
			continue;
		if (named == VFS_DISK_SUMMARY_PARTITIONS)
			break;
		summary_size(size, sizeof(size), entries[slot].p_block_count, disk->d_block_size);
		named++;

		/* A comma follows every partition but the last that is named. */
		comma = ",";
		if (named == listed || named == VFS_DISK_SUMMARY_PARTITIONS)
			comma = "";

		/* Adds the partition, after the kind of table when it is the first. */
		(void)kern_snprintf(item + kind_length, sizeof(item) - kind_length, "p%u %s%s", entries[slot].p_index + 1U, size, comma);
		summary_item(text, capacity, &used, item);
		kind_length = 0U;
	}

	/* Counts the partitions that were not named. */
	if (listed > named) {
		(void)kern_snprintf(item, sizeof(item), "and %u more", listed - named);
		summary_item(text, capacity, &used, item);
	}
}

/* Appends to the text; a piece that does not fit is cut and ends the text. */
static void
summary_append(
	char *text,
	size_t capacity,
	size_t *used,
	const char *format,
	...)
{
	va_list arguments;
	size_t room;
	int length;

	/* Nothing more fits once only the NUL has its place. */
	if (*used + 1U >= capacity)
		return;
	room = capacity - *used;

	/* Writes the piece after what is there. */
	va_start(arguments, format);
	length = kern_vsnprintf(text + *used, room, format, arguments);
	va_end(arguments);

	/* A piece that did not fit leaves the text full. */
	if (length < 0 || (size_t)length >= room) {
		*used = capacity - 1U;
		return;
	}

	/* Succeeded: the whole piece is in the text. */
	*used += (size_t)length;
}

/*
 * Appends an item after a space, or on a new indented line when the line it
 * would end on is longer than a row of the console holds.
 */
static void
summary_item(
	char *text,
	size_t capacity,
	size_t *used,
	const char *item)
{
	size_t start;
	size_t length;

	/* Finds the beginning of the line that the text ends in. */
	start = *used;
	while (start > 0U && text[start - 1U] != '\n')
		start--;

	/* The length of the line with a space and the item at its end. */
	length = *used - start;
	length += 1U;
	length += kern_strlen(item);

	/* Goes on in the line while the item fits whole. */
	if (length <= SUMMARY_LINE_MAX)
		summary_append(text, capacity, used, " %s", item);
	else
		summary_append(text, capacity, used, "\n    %s", item);
}

/*
 * Writes a size in units of 1024 with one decimal rounded half up, and none
 * when it is zero.
 *
 * Only shifts by constants are used on the 64-bit value: a 32-bit kernel has
 * no helper for a 64-bit division.
 */
static void
summary_size(
	char *out,
	size_t size,
	uint64_t blocks,
	uint32_t block_size)
{
	static const char *const units[] = { "KiB", "MiB", "GiB", "TiB" };
	uint64_t value;
	unsigned long long whole;
	unsigned tenths;
	unsigned unit;

	/* Takes the bytes, and goes up a unit while a whole one of the next is there. */
	value = blocks * block_size;
	unit = 0U;
	while (unit < 3U && (value >> 10) >= 1024U) {
		value >>= 10;
		unit++;
	}

	/* Splits it into the whole part and the rounded tenth. */
	whole = value >> 10;
	tenths = (unsigned)(((value & 1023U) * 10U + 512U) >> 10);
	if (tenths == 10U) {
		whole++;
		tenths = 0U;
	}

	/* Rounding may have reached the next unit. */
	if (whole == 1024U && unit < 3U) {
		whole = 1U;
		unit++;
	}

	/* Writes it, without a decimal that is zero. */
	if (tenths == 0U)
		(void)kern_snprintf(out, size, "%llu %s", whole, units[unit]);
	else
		(void)kern_snprintf(out, size, "%llu.%u %s", whole, tenths, units[unit]);
}

/*
 * Appends one name of the hardware after a space, without the spaces at its
 * ends and with a question mark for a byte that is not printable ASCII.
 * Room for the NUL is kept; the caller writes it.
 */
static void
summary_name(
	char *out,
	size_t size,
	size_t *used,
	const char *field,
	size_t length)
{
	size_t first;
	size_t end;
	size_t index;
	char byte;

	/* Finds the end of the text in its field. */
	end = 0U;
	while (end < length && field[end] != '\0')
		end++;

	/* Drops the spaces at both ends. */
	while (end > 0U && field[end - 1U] == ' ')
		end--;
	first = 0U;
	while (first < end && field[first] == ' ')
		first++;

	/* An empty name adds nothing, not even the space before it. */
	if (first == end)
		return;

	/* Parts it from the name before it. */
	if (*used != 0U && *used + 1U < size) {
		out[*used] = ' ';
		(*used)++;
	}

	/* Copies the bytes that can be shown. */
	for (index = first; index < end && *used + 1U < size; index++) {
		byte = field[index];
		if (byte < 0x20 || byte > 0x7e)
			byte = '?';
		out[*used] = byte;
		(*used)++;
	}
}

/* Writes the model of a disk: its vendor and its model, "" when it has neither. */
static void
summary_model(
	char *out,
	size_t size,
	const struct disk *disk)
{
	size_t used;

	/* Joins the two names the driver stored. */
	used = 0U;
	summary_name(out, size, &used, disk->d_vendor, sizeof(disk->d_vendor));
	summary_name(out, size, &used, disk->d_model, sizeof(disk->d_model));
	out[used] = '\0';
}

/* Tests whether an entry is a partition the summary names. */
static int
summary_listed(
	const struct partition *entry)
{
	/* An unused slot of a table holds no blocks. */
	if (entry->p_block_count == 0U)
		return 0;

	/* A partition that was not published has no disk. */
	if (entry->p_disk == NULL)
		return 0;

	/* Succeeded: it is one to name. */
	return 1;
}

/* Gives the name people use for the kind of table a scan recorded. */
static const char *
summary_table(
	const char *table)
{
	/* The kinds the readers of the tables record. */
	if (kern_strcmp(table, "gpt") == 0)
		return "GPT";
	if (kern_strcmp(table, "dos") == 0)
		return "MBR";
	if (kern_strcmp(table, "sun") == 0)
		return "Sun";
	if (kern_strcmp(table, "mac") == 0)
		return "Apple";

	/* Any other kind keeps its own name. */
	return table;
}

/* Says why a scan gave no partitions. */
static void
summary_failure(
	char *text,
	size_t capacity,
	size_t *used,
	int count)
{
	char item[SUMMARY_ITEM_MAX];

	/* A disk that did not give its table. */
	if (count == -EIO) {
		summary_item(text, capacity, used, "partition table not read (I/O error)");
		return;
	}

	/* A blank disk and a damaged table: the readers do not tell them apart. */
	if (count == -1 || count == -EINVAL) {
		summary_item(text, capacity, used, "no usable partition table");
		return;
	}

	/* Any other failure keeps its number. */
	(void)kern_snprintf(item, sizeof(item), "partition table not read (error %d)", -count);
	summary_item(text, capacity, used, item);
}
