/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the lists of disks and partitions.
 *
 * A list is walked from its start for every row asked for: the rows before
 * the wanted one are made and dropped.  The tables are small, and nothing has
 * to be kept between two calls.  A row is never longer than its room and
 * ends with no space.  The screen is 80 columns wide, so a model that would
 * not fit is left out of the rows that carry one beside a path.
 *
 * This part is free of the C library, of global data and of the firmware.
 */

#include "bootloader/common/ok-list.h"

/* The width of the screen that a model is fitted into. */
#define LIST_COLUMNS 80U

/* The columns of the fields of a partition's row and of a disk's heading. */
#define LIST_NAME_COLUMNS 9U
#define LIST_SIZE_COLUMNS 8U
#define LIST_TYPE_COLUMNS 11U
#define LIST_UUID_COLUMNS (ZBL_OK_UUID_SIZE - 1U)
#define LIST_LABEL_COLUMNS 10U

/* The columns of the names in the list of aliases and of the fields of one partition. */
#define LIST_ALIAS_COLUMNS 10U
#define LIST_FIELD_COLUMNS 12U

/* The digits of the largest 64 bit number. */
#define LIST_DIGITS_MAX 20U

/* A row being written; a byte past the room is dropped. */
struct list_row {
	char bytes[ZBL_OK_LIST_ROW_SIZE];
	size_t length;
};

/* The rows of one list as they are made: the one asked for is kept in text. */
struct list_rows {
	unsigned wanted;
	unsigned made;
	char *text;
	int found;
};

static void row_clear(struct list_row *row);
static void row_byte(struct list_row *row, char byte);
static void row_text(struct list_row *row, const char *text, size_t most);
static void row_pad(struct list_row *row, size_t column);
static void row_number(struct list_row *row, uint64_t number, unsigned base);
static void row_name(struct list_row *row, unsigned disk);
static void row_path(struct list_row *row, const struct zbl_ok_devices *devices, unsigned disk);
static void row_size(struct list_row *row, uint64_t size);
static void row_model(struct list_row *row, const char *model);
static void row_field(struct list_row *row, const char *name);
static void rows_end(struct list_rows *rows, struct list_row *row);
static void rows_fixed(struct list_rows *rows, const char *text);
static size_t text_length(const char *text, size_t most);
static unsigned disk_total(const struct zbl_ok_devices *devices);
static unsigned partition_total(const struct zbl_ok_devices *devices);
static void list_probe(struct list_rows *rows, const struct zbl_ok_devices *devices);
static int probe_grouped(const struct zbl_ok_devices *devices, unsigned disk, unsigned other);
static void probe_unit(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned disk);
static void list_partitions(struct list_rows *rows, const struct zbl_ok_devices *devices, const struct zbl_ok_list_request *request);
static void partitions_heading(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned disk);
static void partitions_of(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned disk, unsigned marked);
static void partition_line(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned disk, unsigned index, unsigned marked);
static void list_partition(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned index);
static void list_show(struct list_rows *rows, const struct zbl_ok_devices *devices);
static void list_aliases(struct list_rows *rows, const struct zbl_ok_devices *devices);
static void alias_line(struct list_rows *rows, const struct zbl_ok_devices *devices, unsigned disk, const char *name);
static void list_devices(struct list_rows *rows, const struct zbl_ok_devices *devices);
static int devices_written(const struct zbl_ok_devices *devices, unsigned disk, size_t length);

/*
 * Writes one row of a list, from 0; returns 0 after the last one.
 *
 * A missing argument and a list that is none of the lists give no rows.
 */
int
zbl_ok_list_row(
	const struct zbl_ok_devices *devices,
	const struct zbl_ok_list_request *request,
	unsigned index,
	char text[ZBL_OK_LIST_ROW_SIZE])
{
	struct list_rows rows;
	unsigned disks;

	/* Refuses a call without its table, request or room. */
	if (devices == 0 || request == 0 || text == 0)
		return 0;

	/* Starts before the first row, with nothing found. */
	text[0] = '\0';
	rows.wanted = index;
	rows.made = 0;
	rows.text = text;
	rows.found = 0;

	/* One partition is a list of its own, with no note after it. */
	if (request->list == ZBL_OK_LIST_PARTITION) {
		list_partition(&rows, devices, request->partition);
		return rows.found;
	}

	/* A list that is none of the lists has no rows. */
	disks = disk_total(devices);
	if ((unsigned)request->list > (unsigned)ZBL_OK_LIST_DEVICES)
		return 0;

	/* With no disk every list says only that. */
	if (disks == 0U) {
		rows_fixed(&rows, "No disks were found.");
		return rows.found;
	}

	/* Makes the rows of the list that was asked for. */
	switch (request->list) {
	case ZBL_OK_LIST_PROBE:
		list_probe(&rows, devices);
		break;
	case ZBL_OK_LIST_PARTITIONS:
		list_partitions(&rows, devices, request);
		break;
	case ZBL_OK_LIST_SHOW_DISKS:
		list_show(&rows, devices);
		break;
	case ZBL_OK_LIST_ALIASES:
		list_aliases(&rows, devices);
		break;
	case ZBL_OK_LIST_DEVICES:
		list_devices(&rows, devices);
		break;
	case ZBL_OK_LIST_PARTITION:
		break;
	}

	/* Says after the list what it does not hold. */
	if (devices->cut)
		rows_fixed(&rows, "More disks or partitions are not shown.");

	/* Says after the list that something could not be read. */
	if (devices->incomplete)
		rows_fixed(&rows, "Some of the disks could not be read.");

	/* Succeeded: tells whether the row was among them. */
	return rows.found;
}

/* Empties a row. */
static void
row_clear(
	struct list_row *row)
{
	/* A new row has no bytes. */
	row->length = 0;
}

/* Adds one byte, unless the row is full. */
static void
row_byte(
	struct list_row *row,
	char byte)
{
	/* The last place is kept for the NUL. */
	if (row->length >= ZBL_OK_LIST_ROW_SIZE - 1U)
		return;

	row->bytes[row->length] = byte;
	row->length++;
}

/* Adds a text of at most so many bytes, up to its NUL. */
static void
row_text(
	struct list_row *row,
	const char *text,
	size_t most)
{
	size_t index;

	/* Adds one byte after another. */
	for (index = 0; index < most; index++) {
		/* The NUL ends the text. */
		if (text[index] == '\0')
			break;

		/* Adds the byte. */
		row_byte(row, text[index]);
	}
}

/* Adds spaces until the row is as long as the column. */
static void
row_pad(
	struct list_row *row,
	size_t column)
{
	/* Stops when the row is as long as asked, or full. */
	while (row->length < column && row->length < ZBL_OK_LIST_ROW_SIZE - 1U)
		row_byte(row, ' ');
}

/* Adds a number in decimal, or in lower case hexadecimal. */
static void
row_number(
	struct list_row *row,
	uint64_t number,
	unsigned base)
{
	static const char symbols[] = "0123456789abcdef";
	char digits[LIST_DIGITS_MAX];
	unsigned count;

	/* Takes the digits from the lowest up. */
	count = 0;
	do {
		digits[count] = symbols[number % base];
		number /= base;
		count++;
	} while (number != 0U);

	/* Writes them from the highest down. */
	while (count > 0U) {
		count--;
		row_byte(row, digits[count]);
	}
}

/* Adds the short name of a disk. */
static void
row_name(
	struct list_row *row,
	unsigned disk)
{
	/* The word and the disk's place in the table. */
	row_text(row, "disk", 4U);
	row_number(row, disk, 10U);
}

/* Adds the path of a disk, or its short name when it has none. */
static void
row_path(
	struct list_row *row,
	const struct zbl_ok_devices *devices,
	unsigned disk)
{
	const char *path;

	/* A disk without a path is told by its name. */
	path = devices->disks[disk].path.text;
	if (path[0] == '\0') {
		row_name(row, disk);
		return;
	}

	/* Writes the path. */
	row_text(row, path, ZBL_OK_PATH_SIZE - 1U);
}

/* Adds a size to the right of its column, kept one space apart from what is before it. */
static void
row_size(
	struct list_row *row,
	uint64_t size)
{
	char text[ZBL_OK_SIZE_TEXT_SIZE];
	size_t length;
	size_t start;

	/* Writes the size's words and measures them. */
	zbl_ok_size_text(size, text);
	length = text_length(text, ZBL_OK_SIZE_TEXT_SIZE);

	/* Fills the column up to the right. */
	start = row->length;
	if (length < LIST_SIZE_COLUMNS)
		row_pad(row, start + LIST_SIZE_COLUMNS - length);

	/* A size that fills its column must not touch the name. */
	if (row->length == start && start > 0U && row->bytes[start - 1U] != ' ')
		row_byte(row, ' ');

	row_text(row, text, ZBL_OK_SIZE_TEXT_SIZE);
}

/* Adds two spaces and a model when the row still fits the screen. */
static void
row_model(
	struct list_row *row,
	const char *model)
{
	size_t length;

	/* A disk that told no model adds nothing. */
	length = text_length(model, ZBL_OK_MODEL_SIZE);
	if (length == 0U)
		return;

	/* A model that does not fit is left out whole. */
	if (row->length + 2U + length > LIST_COLUMNS)
		return;

	row_byte(row, ' ');
	row_byte(row, ' ');
	row_text(row, model, ZBL_OK_MODEL_SIZE);
}

/* Starts a row of one partition's list with the name of its field. */
static void
row_field(
	struct list_row *row,
	const char *name)
{
	/* The values stand in one column. */
	row_clear(row);
	row_text(row, name, LIST_FIELD_COLUMNS);
	row_pad(row, LIST_FIELD_COLUMNS);
}

/* Ends a row, without its trailing spaces, and keeps it when it is the one wanted. */
static void
rows_end(
	struct list_rows *rows,
	struct list_row *row)
{
	size_t index;

	/* Drops the spaces at the end. */
	while (row->length > 0U && row->bytes[row->length - 1U] == ' ')
		row->length--;

	/* Copies the wanted one out. */
	if (rows->made == rows->wanted) {
		for (index = 0; index < row->length; index++)
			rows->text[index] = row->bytes[index];
		rows->text[row->length] = '\0';
		rows->found = 1;
	}

	rows->made++;
}

/* Makes a row of a fixed text. */
static void
rows_fixed(
	struct list_rows *rows,
	const char *text)
{
	struct list_row row;

	/* Writes the text as the whole row. */
	row_clear(&row);
	row_text(&row, text, ZBL_OK_LIST_ROW_SIZE);
	rows_end(rows, &row);
}

/* Measures a text of at most so many bytes. */
static size_t
text_length(
	const char *text,
	size_t most)
{
	size_t length;

	/* Counts up to the NUL. */
	for (length = 0; length < most; length++) {
		/* The NUL ends the text. */
		if (text[length] == '\0')
			break;
	}

	/* Succeeded: the length. */
	return length;
}

/* How many disks of the table there are, never more than it has room for. */
static unsigned
disk_total(
	const struct zbl_ok_devices *devices)
{
	/* A count past the table is cut to it. */
	if (devices->disk_count > ZBL_OK_DISK_MAX)
		return ZBL_OK_DISK_MAX;

	/* Succeeded: the count. */
	return devices->disk_count;
}

/* How many partitions of the table there are, never more than it has room for. */
static unsigned
partition_total(
	const struct zbl_ok_devices *devices)
{
	/* A count past the table is cut to it. */
	if (devices->partition_count > ZBL_OK_PARTITION_MAX)
		return ZBL_OK_PARTITION_MAX;

	/* Succeeded: the count. */
	return devices->partition_count;
}

/* The disks by what they hang on, one group for each controller. */
static void
list_probe(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices)
{
	struct list_row row;
	const struct zbl_ok_disk_path *path;
	unsigned disks;
	unsigned disk;
	unsigned other;
	uint32_t target;
	size_t length;
	int grouped;
	int written;

	/* A group is made where its first disk is. */
	disks = disk_total(devices);
	for (disk = 0; disk < disks; disk++) {
		/* A disk of an earlier group was written there. */
		for (other = 0; other < disk; other++) {
			grouped = probe_grouped(devices, other, disk);
			if (grouped)
				break;
		}

		/* The group of an earlier disk holds this one. */
		if (other < disk)
			continue;

		/* The controller the disk is on, or that it has no name. */
		path = &devices->disks[disk].path;
		row_clear(&row);
		if (path->text[0] == '\0') {
			row_text(&row, "(unnamed)", ZBL_OK_LIST_ROW_SIZE);
		} else {
			length = path->controller_length;
			if (length > ZBL_OK_PATH_SIZE - 1U)
				length = ZBL_OK_PATH_SIZE - 1U;
			row_text(&row, path->text, length);
		}

		rows_end(rows, &row);

		/* Every disk of the group, with its target when that changes. */
		written = 0;
		target = 0;
		for (other = disk; other < disks; other++) {
			grouped = probe_grouped(devices, disk, other);
			if (!grouped)
				continue;

			/* The target is told once for the disks that follow each other on it. */
			path = &devices->disks[other].path;
			if (!written || path->target != target) {
				row_clear(&row);
				row_text(&row, "Target ", ZBL_OK_LIST_ROW_SIZE);
				row_number(&row, path->target, 16U);
				rows_end(rows, &row);
			}

			/* Writes the disk's row. */
			probe_unit(rows, devices, other);
			written = 1;
			target = path->target;
		}

		/* A blank row ends each group. */
		rows_fixed(rows, "");
	}
}

/* Whether a disk belongs to the group of another: the same controller, and both named. */
static int
probe_grouped(
	const struct zbl_ok_devices *devices,
	unsigned disk,
	unsigned other)
{
	const struct zbl_ok_disk_path *first;
	const struct zbl_ok_disk_path *second;
	size_t length;
	size_t index;

	/* A disk is always of its own group. */
	if (disk == other)
		return 1;

	/* A disk without a path stands alone. */
	first = &devices->disks[disk].path;
	second = &devices->disks[other].path;
	if (first->text[0] == '\0' || second->text[0] == '\0')
		return 0;

	/* The part of the paths that names the controller must be the same. */
	if (first->controller_length != second->controller_length)
		return 0;

	/* Compares the bytes of that part. */
	length = first->controller_length;
	if (length > ZBL_OK_PATH_SIZE - 1U)
		length = ZBL_OK_PATH_SIZE - 1U;
	for (index = 0; index < length; index++) {
		/* A differing byte is another controller. */
		if (first->text[index] != second->text[index])
			return 0;
	}

	/* Succeeded: one controller holds both. */
	return 1;
}

/* One disk's row in the list by controller. */
static void
probe_unit(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned disk)
{
	const struct zbl_ok_disk *found;
	struct list_row row;
	const char *kind;
	char size[ZBL_OK_SIZE_TEXT_SIZE];
	size_t length;

	/* The unit number on the controller. */
	found = &devices->disks[disk];
	row_clear(&row);
	row_text(&row, "  Unit ", ZBL_OK_LIST_ROW_SIZE);
	row_number(&row, found->path.unit, 16U);

	/* What it is: a disc that only reads, one that is pulled out, or a disk. */
	if (found->read_only && found->block_size == 2048U) {
		kind = "Read Only device";
	} else if (found->removable) {
		kind = "Removable Disk";
	} else {
		kind = "Disk";
	}

	row_text(&row, "   ", 3U);
	row_text(&row, kind, ZBL_OK_LIST_ROW_SIZE);

	/* The model, when the disk tells one. */
	length = text_length(found->model, ZBL_OK_MODEL_SIZE);
	if (length != 0U) {
		row_text(&row, "   ", 3U);
		row_text(&row, found->model, ZBL_OK_MODEL_SIZE);
	}

	/* The size and the short name. */
	zbl_ok_size_text(found->size, size);
	row_text(&row, "   ", 3U);
	row_text(&row, size, ZBL_OK_SIZE_TEXT_SIZE);
	row_text(&row, "  ", 2U);
	row_name(&row, disk);
	rows_end(rows, &row);
}

/* The partitions of every disk under a heading each, or of one disk alone. */
static void
list_partitions(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	const struct zbl_ok_list_request *request)
{
	struct list_row row;
	unsigned disks;
	unsigned disk;
	unsigned count;

	/* One disk's partitions, or that it has none. */
	disks = disk_total(devices);
	if (request->disk < ZBL_OK_DISK_MAX) {
		count = 0;
		if (request->disk < disks)
			count = devices->disks[request->disk].partition_count;

		/* Says that there are none. */
		if (count == 0U) {
			row_clear(&row);
			row_text(&row, "No partitions were found on ", ZBL_OK_LIST_ROW_SIZE);
			row_name(&row, request->disk);
			row_byte(&row, '.');
			rows_end(rows, &row);
			return;
		}

		/* Writes them without a heading. */
		partitions_of(rows, devices, request->disk, request->marked);
		return;
	}

	/* Every disk, its heading first. */
	for (disk = 0; disk < disks; disk++) {
		partitions_heading(rows, devices, disk);
		partitions_of(rows, devices, disk, request->marked);
	}
}

/* The heading of a disk in the list of partitions. */
static void
partitions_heading(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned disk)
{
	struct list_row row;

	/* The name, the size, the path and, when it fits, the model. */
	row_clear(&row);
	row_name(&row, disk);
	row_size(&row, devices->disks[disk].size);
	row_text(&row, "  ", 2U);
	row_path(&row, devices, disk);
	row_model(&row, devices->disks[disk].model);
	rows_end(rows, &row);
}

/* The rows of the partitions of one disk. */
static void
partitions_of(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned disk,
	unsigned marked)
{
	const struct zbl_ok_disk *found;
	unsigned total;
	unsigned offset;
	unsigned index;

	/* The disk's part of the table, never past its end. */
	found = &devices->disks[disk];
	total = partition_total(devices);
	for (offset = 0; offset < found->partition_count; offset++) {
		index = found->partition_first + offset;

		/* The table ends here. */
		if (index >= total)
			break;

		/* Writes the partition's row. */
		partition_line(rows, devices, disk, index, marked);
	}
}

/* One partition's row: its mark, name, size, kind, uuid and label. */
static void
partition_line(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned disk,
	unsigned index,
	unsigned marked)
{
	const struct zbl_ok_partition *partition;
	struct list_row row;
	char type[ZBL_OK_TYPE_TEXT_SIZE];
	size_t start;
	size_t room;

	/* The mark of the partition the next start takes. */
	partition = &devices->partitions[index];
	row_clear(&row);
	if (index == marked) {
		row_text(&row, "* ", 2U);
	} else {
		row_text(&row, "  ", 2U);
	}

	/* The name, then the size to the right of its column. */
	start = row.length;
	row_name(&row, disk);
	row_byte(&row, ':');
	row_number(&row, partition->number, 10U);
	row_pad(&row, start + LIST_NAME_COLUMNS);
	row_size(&row, partition->size);
	row_text(&row, "  ", 2U);

	/* The kind in its column. */
	zbl_ok_partition_type_text(partition, type);
	start = row.length;
	row_text(&row, type, ZBL_OK_TYPE_TEXT_SIZE);
	row_pad(&row, start + LIST_TYPE_COLUMNS);
	row_byte(&row, ' ');

	/* The uuid in its column, which is blank when there is none. */
	start = row.length;
	row_text(&row, partition->uuid, LIST_UUID_COLUMNS);
	row_pad(&row, start + LIST_UUID_COLUMNS);
	row_byte(&row, ' ');

	/* The start of the label, shorter when the row is wider than the screen. */
	room = 0;
	if (row.length < LIST_COLUMNS)
		room = LIST_COLUMNS - row.length;
	if (room > LIST_LABEL_COLUMNS)
		room = LIST_LABEL_COLUMNS;
	row_text(&row, partition->label, room);
	rows_end(rows, &row);
}

/* All that is known of one partition, a field to a row. */
static void
list_partition(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned index)
{
	const struct zbl_ok_partition *partition;
	const struct zbl_ok_disk *found;
	struct list_row row;
	char text[ZBL_OK_SIZE_TEXT_SIZE];
	char type[ZBL_OK_TYPE_TEXT_SIZE];
	unsigned disks;
	unsigned disk;

	/* Refuses a partition that is not in the table. */
	if (index >= partition_total(devices))
		return;

	/* Finds the disk whose part of the table holds it. */
	disks = disk_total(devices);
	for (disk = 0; disk < disks; disk++) {
		found = &devices->disks[disk];

		/* The disk whose run of partitions includes the index. */
		if (index >= found->partition_first && index - found->partition_first < found->partition_count)
			break;
	}

	/* A partition of no disk is not told. */
	if (disk == disks)
		return;

	partition = &devices->partitions[index];

	/* Its name. */
	row_field(&row, "name");
	row_name(&row, disk);
	row_byte(&row, ':');
	row_number(&row, partition->number, 10U);
	rows_end(rows, &row);

	/* Its path, when the disk has one. */
	if (devices->disks[disk].path.text[0] != '\0') {
		row_field(&row, "path");
		row_path(&row, devices, disk);
		row_byte(&row, ':');
		row_number(&row, partition->number, 10U);
		rows_end(rows, &row);
	}

	/* Its size as the lists write it and in bytes. */
	zbl_ok_size_text(partition->size, text);
	row_field(&row, "size");
	row_text(&row, text, ZBL_OK_SIZE_TEXT_SIZE);
	row_text(&row, " (", 2U);
	row_number(&row, partition->size, 10U);
	row_text(&row, " bytes)", ZBL_OK_LIST_ROW_SIZE);
	rows_end(rows, &row);

	/* Where it starts on the disk. */
	row_field(&row, "start");
	row_number(&row, partition->start, 10U);
	row_text(&row, " bytes", ZBL_OK_LIST_ROW_SIZE);
	rows_end(rows, &row);

	/* Its kind. */
	zbl_ok_partition_type_text(partition, type);
	row_field(&row, "type");
	row_text(&row, type, ZBL_OK_TYPE_TEXT_SIZE);
	rows_end(rows, &row);

	/* Its uuid. */
	row_field(&row, "partuuid");
	if (partition->uuid[0] == '\0') {
		row_text(&row, "(none)", ZBL_OK_LIST_ROW_SIZE);
	} else {
		row_text(&row, partition->uuid, ZBL_OK_UUID_SIZE - 1U);
	}

	rows_end(rows, &row);

	/* Its label. */
	row_field(&row, "label");
	if (partition->label[0] == '\0') {
		row_text(&row, "(none)", ZBL_OK_LIST_ROW_SIZE);
	} else {
		row_text(&row, partition->label, ZBL_OK_LABEL_SIZE - 1U);
	}

	rows_end(rows, &row);
}

/* The disks with a letter each, to choose one by. */
static void
list_show(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices)
{
	struct list_row row;
	unsigned disks;
	unsigned disk;

	/* A letter from a for each disk, of which there are at most sixteen. */
	disks = disk_total(devices);
	for (disk = 0; disk < disks; disk++) {
		row_clear(&row);
		row_byte(&row, (char)('a' + disk));
		row_text(&row, ") ", 2U);
		row_path(&row, devices, disk);
		row_model(&row, devices->disks[disk].model);
		rows_end(rows, &row);
	}

	/* The last choice is none. */
	rows_fixed(rows, "q) NO SELECTION");
}

/* The short names and the paths they stand for. */
static void
list_aliases(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices)
{
	struct list_row row;
	unsigned disks;
	unsigned disk;

	/* A line for each disk that has a path. */
	disks = disk_total(devices);
	for (disk = 0; disk < disks; disk++) {
		/* A disk with no path has no alias. */
		if (devices->disks[disk].path.text[0] == '\0')
			continue;

		/* Writes the disk's short name. */
		row_clear(&row);
		row_name(&row, disk);
		row.bytes[row.length] = '\0';
		alias_line(rows, devices, disk, row.bytes);
	}

	/* The plain word disk is the loader's own disk. */
	if (devices->disks[0].path.text[0] != '\0')
		alias_line(rows, devices, 0, "disk");
}

/* One alias: the name in its column, then the path. */
static void
alias_line(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices,
	unsigned disk,
	const char *name)
{
	struct list_row row;

	/* Writes the name and the path. */
	row_clear(&row);
	row_text(&row, name, LIST_ALIAS_COLUMNS);
	row_pad(&row, LIST_ALIAS_COLUMNS);
	row_path(&row, devices, disk);
	rows_end(rows, &row);
}

/* The paths as a tree, each part of a path written the first time it is met. */
static void
list_devices(
	struct list_rows *rows,
	const struct zbl_ok_devices *devices)
{
	struct list_row row;
	const char *path;
	unsigned disks;
	unsigned disk;
	size_t length;
	int written;

	/* Takes the disks in order, and the parts of each path from the start. */
	disks = disk_total(devices);
	for (disk = 0; disk < disks; disk++) {
		path = devices->disks[disk].path.text;

		/* A disk with no path is told by its name. */
		if (path[0] == '\0') {
			row_clear(&row);
			row_name(&row, disk);
			rows_end(rows, &row);
			continue;
		}

		/* A part ends at a slash or at the end of the path. */
		for (length = 1; length < ZBL_OK_PATH_SIZE; length++) {
			/* Only the ends of parts make rows. */
			if (path[length] != '/' && path[length] != '\0')
				continue;

			/* Writes a part no earlier disk has. */
			written = devices_written(devices, disk, length);
			if (!written) {
				row_clear(&row);
				row_text(&row, path, length);
				rows_end(rows, &row);
			}

			/* The end of the path ends its parts. */
			if (path[length] == '\0')
				break;
		}
	}
}

/* Whether an earlier disk's path has the first bytes of this one as a part of its own. */
static int
devices_written(
	const struct zbl_ok_devices *devices,
	unsigned disk,
	size_t length)
{
	const char *path;
	const char *other;
	unsigned earlier;
	size_t index;

	/* Looks through the disks before this one. */
	path = devices->disks[disk].path.text;
	for (earlier = 0; earlier < disk; earlier++) {
		other = devices->disks[earlier].path.text;

		/* Compares the bytes of the part. */
		for (index = 0; index < length; index++) {
			/* A differing byte, or a shorter path, is another part. */
			if (other[index] != path[index])
				break;
		}

		/* The whole part matched and the other path ends it there. */
		if (index == length && (other[length] == '/' || other[length] == '\0'))
			return 1;
	}

	/* Succeeded: no earlier disk wrote it. */
	return 0;
}
