/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names the boot loader's command line gives disks and partitions.
 *
 * A disk's path is made from the firmware's device path, which is read
 * twice: once to check that every node is inside the bytes and holds what is
 * read from it, and once to write the text, where the node after a node
 * decides its name.  A name a person types is compared with the paths that
 * are known, since a comma can be a part of a path.
 *
 * This part is free of the C library, of global data and of the firmware.
 */

#include "bootloader/common/ok-device.h"

#include "include/uapi/gpt-type.h"

/* The most nodes a device path may have before the disk. */
#define DEVICE_PARTS_MAX 32U

/* A node's header: its type, subtype and length, which counts the header. */
#define DEVICE_HEADER_SIZE 4U

/* The type that ends a path, and the node of a partition. */
#define DEVICE_TYPE_END 0x7fU
#define DEVICE_TYPE_MEDIA 4U
#define DEVICE_SUBTYPE_PARTITION 1U

/* The host bridges ACPI names: PNP0A03 and PNP0A08 in EISA form. */
#define DEVICE_HID_PCI 0x0a0341d0U
#define DEVICE_HID_PCI_EXPRESS 0x0a0841d0U

/* The most digits of a partition's number. */
#define PLACE_DIGITS_MAX 10U

/* The MBR types that are named. */
#define MBR_TYPE_EFI 0xefU

/* What a node of a device path is, as far as the name of a disk asks. */
enum part_kind {
	PART_OTHER = 0,
	PART_ACPI,
	PART_PCI,
	PART_NVME,
	PART_USB,
	PART_USB_LUN,
	PART_SATA,
	PART_ATAPI,
	PART_SCSI,
	PART_SD
};

/*
 * The text of a disk's path while it is written.
 *
 * over is set when a byte did not fit; the text is then not used.
 */
struct path_text {
	char *bytes;
	size_t length;
	int over;
};

/*
 * A path being written and what the parts read so far say about the disk.
 *
 * ends_disk is set when the last part written is a disk; then
 * controller_length, target and unit describe it.
 */
struct path_work {
	struct path_text text;
	unsigned controller_length;
	uint32_t target;
	uint32_t unit;
	int ends_disk;
};

static uint32_t read16(const uint8_t *bytes);
static uint32_t read32(const uint8_t *bytes);
static enum part_kind part_kind_of(unsigned type, unsigned subtype);
static size_t part_needed(enum part_kind kind);
static int parts_check(const uint8_t *path, size_t size, unsigned *count);
static void text_byte(struct path_text *text, char byte);
static void text_string(struct path_text *text, const char *string);
static void text_hex(struct path_text *text, uint32_t number);
static const char *controller_name(enum part_kind next);
static void part_other(struct path_work *work, const uint8_t *part);
static void part_disk_begin(struct path_work *work, const char *name);
static void part_write(struct path_work *work, const uint8_t *part, enum part_kind kind, enum part_kind previous, enum part_kind next);
static char lower(char byte);
static int path_matches(const char *path, size_t path_length, const char *text, size_t length);
static enum zbl_ok_place_result path_name(const struct zbl_ok_devices *devices, const char *text, size_t length, unsigned *disk, size_t *end);
static enum zbl_ok_place_result short_name(const struct zbl_ok_devices *devices, const char *text, size_t length, unsigned *disk, size_t *end);
static int number_read(const char *text, size_t length, size_t *position, uint64_t *number);
static unsigned partition_find(const struct zbl_ok_devices *devices, unsigned disk, uint64_t number);
static int guid_matches(const uint8_t type[16], const char *guid);
static unsigned hex_value(char digit);
static void word_copy(char *destination, size_t room, const char *word);
static void number_append(char *destination, size_t *length, uint32_t number);

/*
 * Writes the path of a disk and how much of it names the controller.
 *
 * Returns 0, with an empty text, when the disk cannot be named: a broken
 * path, too many nodes or a text that does not fit.
 */
int
zbl_ok_disk_path_make(
	const uint8_t *path,
	size_t size,
	struct zbl_ok_disk_path *made)
{
	struct path_work work;
	const uint8_t *part;
	enum part_kind kind;
	enum part_kind previous;
	enum part_kind next;
	unsigned count;
	unsigned index;
	size_t position;
	size_t length;
	int sound;

	/* Refuses a call without its result, and empties the result. */
	if (made == 0)
		return 0;

	/* Names nothing until the whole path is read. */
	made->text[0] = '\0';
	made->controller_length = 0;
	made->target = 0;
	made->unit = 0;

	/* Refuses a missing path. */
	if (path == 0)
		return 0;

	/* Checks every node before anything is read from it. */
	sound = parts_check(path, size, &count);
	if (!sound)
		return 0;

	/* Writes each node, with the kind of the one after it. */
	work.text.bytes = made->text;
	work.text.length = 0;
	work.text.over = 0;
	work.controller_length = 0;
	work.target = 0;
	work.unit = 0;
	work.ends_disk = 0;
	previous = PART_OTHER;
	position = 0;
	for (index = 0; index < count; index++) {
		part = path + position;
		length = read16(part + 2);
		kind = part_kind_of(part[0], part[1]);

		next = PART_OTHER;

		/* The last node has none after it. */
		if (index + 1U < count)
			next = part_kind_of(part[length], part[length + 1U]);

		part_write(&work, part, kind, previous, next);
		previous = kind;
		position += length;
	}

	/* A path that ends at something else than a disk gets a disk. */
	if (!work.ends_disk) {
		part_disk_begin(&work, "/disk");
		work.target = 0;
		work.unit = 0;
	}

	/* Refuses a text that did not fit. */
	if (work.text.over) {
		made->text[0] = '\0';
		return 0;
	}

	/* Ends the text and gives what the last disk part said. */
	made->text[work.text.length] = '\0';
	made->controller_length = work.controller_length;
	made->target = work.target;
	made->unit = work.unit;

	/* Succeeded: the disk has a path. */
	return 1;
}

/*
 * Reads a name, NAME[:N][,FILE], against the disks and partitions.
 *
 * The place's disk is set for OK and NO_PARTITION, the rest for OK only.
 * NOT_A_DEVICE says the text is to be taken as a file's name.
 */
enum zbl_ok_place_result
zbl_ok_place_read(
	const struct zbl_ok_devices *devices,
	const char *text,
	size_t length,
	struct zbl_ok_place *place)
{
	enum zbl_ok_place_result result;
	unsigned disk;
	unsigned partition;
	uint64_t number;
	size_t position;
	int sound;

	/* Refuses a call without its place, and empties the place. */
	if (place == 0)
		return ZBL_OK_PLACE_NOT_A_DEVICE;

	/* Names no disk, partition or file yet. */
	place->disk = 0;
	place->partition = ZBL_OK_PARTITION_MAX;
	place->file.bytes = 0;
	place->file.length = 0;

	/* Refuses a missing table or text, and an empty text. */
	if (devices == 0 || text == 0 || length == 0U)
		return ZBL_OK_PLACE_NOT_A_DEVICE;

	/* Reads the name of the disk: a path or a short name. */
	if (text[0] == '/') {
		result = path_name(devices, text, length, &disk, &position);
	} else {
		result = short_name(devices, text, length, &disk, &position);
	}

	/* Refuses a name that is not of a disk that is there. */
	if (result != ZBL_OK_PLACE_OK)
		return result;

	/* Keeps the disk, which is given even when the partition is not there. */
	place->disk = disk;

	/* Reads the partition's number and finds it on the disk. */
	partition = ZBL_OK_PARTITION_MAX;
	if (position < length && text[position] == ':') {
		position++;
		sound = number_read(text, length, &position, &number);
		if (!sound)
			return ZBL_OK_PLACE_NO_PARTITION;

		/* Refuses a number the disk does not have. */
		partition = partition_find(devices, disk, number);
		if (partition == ZBL_OK_PARTITION_MAX)
			return ZBL_OK_PLACE_NO_PARTITION;
	}

	/* Keeps the partition, or that none was written. */
	place->partition = partition;

	/* Gives the file after the comma, or none when it is empty. */
	if (position < length) {
		position++;

		/* A comma with nothing after it gives no file. */
		if (position < length) {
			place->file.bytes = text + position;
			place->file.length = length - position;
		}
	}

	/* Succeeded: the name was read. */
	return ZBL_OK_PLACE_OK;
}

/*
 * Tells the kind of a GPT partition from the 16 bytes of its type, as they
 * are on the disk.
 */
enum zbl_ok_partition_type
zbl_ok_partition_type_of(
	const uint8_t type[16])
{
	/* The types that are named, with the text form the tools write. */
	static const struct {
		const char *guid;
		enum zbl_ok_partition_type type;
	} kinds[] = {
		{ KERN_GPT_TYPE_EFI_SYSTEM, ZBL_OK_PARTITION_EFI },
		{ KERN_GPT_TYPE_ZEDBSD_UFS, ZBL_OK_PARTITION_ZEDBSD_UFS },
		{ KERN_GPT_TYPE_ZEDBSD_SWAP, ZBL_OK_PARTITION_ZEDBSD_SWAP },
		{ KERN_GPT_TYPE_BASIC_DATA, ZBL_OK_PARTITION_BASIC_DATA },
		{ KERN_GPT_TYPE_MICROSOFT_RESERVED, ZBL_OK_PARTITION_MS_RESERVED },
		{ KERN_GPT_TYPE_WINDOWS_RECOVERY, ZBL_OK_PARTITION_RECOVERY },
		{ KERN_GPT_TYPE_LINUX_FILESYSTEM, ZBL_OK_PARTITION_LINUX },
		{ KERN_GPT_TYPE_LINUX_SWAP, ZBL_OK_PARTITION_LINUX_SWAP },
		{ KERN_GPT_TYPE_FREEBSD_BOOT, ZBL_OK_PARTITION_FREEBSD },
		{ KERN_GPT_TYPE_APPLE_APFS, ZBL_OK_PARTITION_APFS }
	};
	size_t index;
	int matches;

	/* Refuses a missing type. */
	if (type == 0)
		return ZBL_OK_PARTITION_UNKNOWN;

	/* Looks for the type among the named ones. */
	for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		matches = guid_matches(type, kinds[index].guid);
		if (matches)
			return kinds[index].type;
	}

	/* Succeeded: a type with no name. */
	return ZBL_OK_PARTITION_OTHER;
}

/*
 * Writes the word for a partition's kind, at most 11 characters.
 */
void
zbl_ok_partition_type_text(
	const struct zbl_ok_partition *partition,
	char text[ZBL_OK_TYPE_TEXT_SIZE])
{
	/* The words in the order of the kinds, up to the MBR's. */
	static const char *const words[] = {
		"unknown",
		"other",
		"EFI System",
		"zedBSD UFS",
		"zedBSD swap",
		"Basic data",
		"MS reserved",
		"Recovery",
		"Linux",
		"Linux swap",
		"FreeBSD",
		"Apple APFS"
	};
	static const char digits[] = "0123456789abcdef";
	unsigned type;

	/* Refuses a call without its partition or its room. */
	if (partition == 0 || text == 0)
		return;

	/* A GPT kind has a word of its own. */
	if (partition->type != ZBL_OK_PARTITION_MBR) {
		type = (unsigned)partition->type;

		/* A kind outside the table is not known. */
		if (type >= sizeof(words) / sizeof(words[0]))
			type = ZBL_OK_PARTITION_UNKNOWN;

		/* Writes the kind's word. */
		word_copy(text, ZBL_OK_TYPE_TEXT_SIZE, words[type]);
		return;
	}

	/* An MBR type is named by its number. */
	switch (partition->mbr_type) {
	case MBR_TYPE_EFI:
		word_copy(text, ZBL_OK_TYPE_TEXT_SIZE, "EFI System");
		break;
	case 0x01:
	case 0x04:
	case 0x06:
	case 0x0b:
	case 0x0c:
	case 0x0e:
		word_copy(text, ZBL_OK_TYPE_TEXT_SIZE, "FAT");
		break;
	default:
		word_copy(text, ZBL_OK_TYPE_TEXT_SIZE, "MBR xx");
		text[4] = digits[partition->mbr_type >> 4];
		text[5] = digits[partition->mbr_type & 0x0fU];
		break;
	}
}

/*
 * Writes a size in the smallest unit that keeps the rounded number below
 * 2048; TB is kept however large.
 */
void
zbl_ok_size_text(
	uint64_t size,
	char text[ZBL_OK_SIZE_TEXT_SIZE])
{
	/* The units, each 1024 times the one before. */
	static const char *const units[] = { " KB", " MB", " GB", " TB" };
	uint64_t rounded;
	unsigned unit;
	unsigned shift;
	size_t length;
	size_t index;

	/* Refuses a call without its room. */
	if (text == 0)
		return;

	/* Takes the next unit until the rounded number is small enough. */
	rounded = 0;
	for (unit = 0; unit < 4U; unit++) {
		shift = 10U * (unit + 1U);
		rounded = (size >> shift) + ((size >> (shift - 1U)) & 1U);
		if (rounded < 2048U || unit == 3U)
			break;
	}

	/* Writes the number, which fits in 32 bits, and the unit. */
	length = 0;
	number_append(text, &length, (uint32_t)rounded);
	for (index = 0; units[unit][index] != '\0'; index++) {
		text[length] = units[unit][index];
		length++;
	}

	text[length] = '\0';
}

/* Reads two little endian bytes. */
static uint32_t
read16(
	const uint8_t *bytes)
{
	uint32_t number;

	/* Puts the bytes together, as they may not be aligned. */
	number = (uint32_t)bytes[0];
	number |= (uint32_t)bytes[1] << 8;

	/* Succeeded: the number. */
	return number;
}

/* Reads four little endian bytes. */
static uint32_t
read32(
	const uint8_t *bytes)
{
	uint32_t number;

	/* Puts the bytes together, as they may not be aligned. */
	number = (uint32_t)bytes[0];
	number |= (uint32_t)bytes[1] << 8;
	number |= (uint32_t)bytes[2] << 16;
	number |= (uint32_t)bytes[3] << 24;

	/* Succeeded: the number. */
	return number;
}

/* Tells what a node's type and subtype make it. */
static enum part_kind
part_kind_of(
	unsigned type,
	unsigned subtype)
{
	/* The hardware and ACPI nodes. */
	if (type == 1U && subtype == 1U)
		return PART_PCI;

	/* The ACPI node of a host bridge or another device. */
	if (type == 2U && subtype == 1U)
		return PART_ACPI;

	/* Every other node of a disk is a messaging node. */
	if (type != 3U)
		return PART_OTHER;

	/* The messaging subtype says what the disk is reached through. */
	switch (subtype) {
	case 0x01U:
		return PART_ATAPI;
	case 0x02U:
		return PART_SCSI;
	case 0x05U:
		return PART_USB;
	case 0x11U:
		return PART_USB_LUN;
	case 0x12U:
		return PART_SATA;
	case 0x17U:
		return PART_NVME;
	case 0x1aU:
	case 0x1dU:
		return PART_SD;
	default:
		break;
	}

	/* Every other messaging node. */
	return PART_OTHER;
}

/* Tells how long a node of a kind must be to hold what is read from it. */
static size_t
part_needed(
	enum part_kind kind)
{
	/* The header and the fields the name uses. */
	switch (kind) {
	case PART_ACPI:
		return 12U;
	case PART_PCI:
	case PART_SATA:
	case PART_ATAPI:
		return 6U;
	case PART_NVME:
	case PART_SCSI:
		return 8U;
	case PART_USB:
	case PART_USB_LUN:
	case PART_SD:
		return 5U;
	case PART_OTHER:
		break;
	}

	/* A node whose payload is not read needs its header only. */
	return DEVICE_HEADER_SIZE;
}

/* Checks the nodes up to the end or a partition and counts them; returns 0 when the path cannot be named. */
static int
parts_check(
	const uint8_t *path,
	size_t size,
	unsigned *count)
{
	enum part_kind kind;
	size_t position;
	size_t length;
	size_t needed;
	unsigned type;
	unsigned subtype;

	/* Walks one node after another. */
	*count = 0;
	position = 0;
	while (position < size) {
		/* A node header that does not fit is broken. */
		if (size - position < DEVICE_HEADER_SIZE)
			return 0;

		/* The end and the partition close the part that names the disk. */
		type = path[position];
		subtype = path[position + 1U];
		if (type == DEVICE_TYPE_END)
			break;

		/* The partition is not a part of the disk's name. */
		if (type == DEVICE_TYPE_MEDIA && subtype == DEVICE_SUBTYPE_PARTITION)
			break;

		/* A node that is shorter than its header or runs past the bytes is broken. */
		length = read16(path + position + 2U);
		if (length < DEVICE_HEADER_SIZE || length > size - position)
			return 0;

		/* A node too short for its fields is broken. */
		kind = part_kind_of(type, subtype);
		needed = part_needed(kind);
		if (length < needed)
			return 0;

		/* Too many nodes are refused. */
		if (*count == DEVICE_PARTS_MAX)
			return 0;

		(*count)++;
		position += length;
	}

	/* A path with no node names nothing. */
	if (*count == 0U)
		return 0;

	/* Succeeded: every node is whole. */
	return 1;
}

/* Writes one byte, or notes that it did not fit. */
static void
text_byte(
	struct path_text *text,
	char byte)
{
	/* The last place is kept for the NUL. */
	if (text->length >= ZBL_OK_PATH_SIZE - 1U) {
		text->over = 1;
		return;
	}

	text->bytes[text->length] = byte;
	text->length++;
}

/* Writes a text. */
static void
text_string(
	struct path_text *text,
	const char *string)
{
	size_t index;

	/* Writes one byte after another. */
	for (index = 0; string[index] != '\0'; index++)
		text_byte(text, string[index]);
}

/* Writes a number in lower case hexadecimal with no leading zeros. */
static void
text_hex(
	struct path_text *text,
	uint32_t number)
{
	static const char digits[] = "0123456789abcdef";
	unsigned shift;

	/* Finds the highest digit that is not zero; zero keeps one digit. */
	shift = 28U;
	while (shift > 0U && (number >> shift) == 0U)
		shift -= 4U;

	/* Writes from the highest digit down. */
	while (shift > 0U) {
		text_byte(text, digits[(number >> shift) & 0x0fU]);
		shift -= 4U;
	}

	text_byte(text, digits[number & 0x0fU]);
}

/* Gives the name of a PCI node from the node that follows it. */
static const char *
controller_name(
	enum part_kind next)
{
	/* The disk's kind names its controller. */
	switch (next) {
	case PART_NVME:
		return "nvme";
	case PART_USB:
		return "usb";
	case PART_SATA:
	case PART_ATAPI:
		return "sata";
	case PART_SCSI:
		return "scsi";
	case PART_SD:
		return "sdhci";
	case PART_OTHER:
	case PART_ACPI:
	case PART_PCI:
	case PART_USB_LUN:
		break;
	}

	/* Anything else is a PCI device. */
	return "pci";
}

/* Writes a node the names have no word for. */
static void
part_other(
	struct path_work *work,
	const uint8_t *part)
{
	/* The node is told by its type and subtype. */
	text_string(&work->text, "/node@");
	text_hex(&work->text, part[0]);
	text_byte(&work->text, ',');
	text_hex(&work->text, part[1]);
	work->ends_disk = 0;
}

/* Writes the word a disk starts with and notes that the controller ends before it. */
static void
part_disk_begin(
	struct path_work *work,
	const char *name)
{
	work->controller_length = (unsigned)work->text.length;
	text_string(&work->text, name);
	work->ends_disk = 1;
}

/* Writes one node of a path, given the nodes before and after it. */
static void
part_write(
	struct path_work *work,
	const uint8_t *part,
	enum part_kind kind,
	enum part_kind previous,
	enum part_kind next)
{
	uint32_t number;
	uint32_t hid;
	uint32_t function;
	const char *name;

	/* Each kind of node has its own words. */
	switch (kind) {
	case PART_ACPI:
		hid = read32(part + 4);

		/* Another ACPI device has no word. */
		if (hid != DEVICE_HID_PCI && hid != DEVICE_HID_PCI_EXPRESS) {
			part_other(work, part);
			break;
		}

		/* Writes the bridge by its number. */
		number = read32(part + 8);
		text_string(&work->text, "/pci@");
		text_hex(&work->text, number);
		work->ends_disk = 0;
		break;
	case PART_PCI:
		/* Writes the controller's name and the device's number. */
		function = part[4];
		name = controller_name(next);
		text_byte(&work->text, '/');
		text_string(&work->text, name);
		text_byte(&work->text, '@');
		text_hex(&work->text, part[5]);

		/* The function is written when it is not 0. */
		if (function != 0U) {
			text_byte(&work->text, ',');
			text_hex(&work->text, function);
		}

		work->ends_disk = 0;
		break;
	case PART_NVME:
		number = read32(part + 4);
		part_disk_begin(work, "/disk");

		/* The first namespace has no number. */
		if (number != 1U) {
			text_byte(&work->text, '@');
			text_hex(&work->text, number);
		}

		work->target = 0;
		work->unit = number;
		break;
	case PART_USB:
		number = part[4];
		if (next == PART_USB) {
			/* Another USB node after this one makes this one a hub. */
			text_string(&work->text, "/hub@");
			text_hex(&work->text, number);
			work->ends_disk = 0;
			break;
		}

		/* The last USB node is the storage, with its disk. */
		part_disk_begin(work, "/storage@");
		text_hex(&work->text, number);
		text_string(&work->text, "/disk");
		work->target = number;
		work->unit = 0;
		break;
	case PART_USB_LUN:
		/* A unit that does not follow a USB node has no word. */
		if (previous != PART_USB) {
			part_other(work, part);
			break;
		}

		/* The USB node before wrote the disk; a unit other than 0 numbers it. */
		number = part[4];
		if (number != 0U) {
			text_byte(&work->text, '@');
			text_hex(&work->text, number);
		}

		work->unit = number;
		break;
	case PART_SATA:
		number = read16(part + 4);
		part_disk_begin(work, "/disk@");
		text_hex(&work->text, number);
		work->target = number;
		work->unit = 0;
		break;
	case PART_ATAPI:
		/* The primary and secondary channels hold two drives each. */
		number = (uint32_t)part[4] * 2U + part[5];
		part_disk_begin(work, "/disk@");
		text_hex(&work->text, number);
		work->target = number;
		work->unit = 0;
		break;
	case PART_SCSI:
		work->target = read16(part + 4);
		work->unit = read16(part + 6);
		part_disk_begin(work, "/disk@");
		text_hex(&work->text, work->target);

		/* The unit is written when it is not 0. */
		if (work->unit != 0U) {
			text_byte(&work->text, ',');
			text_hex(&work->text, work->unit);
		}

		break;
	case PART_SD:
		number = part[4];
		part_disk_begin(work, "/disk");

		/* The first slot has no number. */
		if (number != 0U) {
			text_byte(&work->text, '@');
			text_hex(&work->text, number);
		}

		work->target = number;
		work->unit = 0;
		break;
	case PART_OTHER:
		part_other(work, part);
		break;
	}
}

/* Gives the small letter of a capital, and every other byte as it is. */
static char
lower(
	char byte)
{
	/* Only the capitals of ASCII have a small letter here. */
	if (byte >= 'A' && byte <= 'Z')
		return (char)(byte - 'A' + 'a');

	/* Succeeded: the byte itself. */
	return byte;
}

/* Tells whether a text starts with a path, followed by its end, a colon or a comma. */
static int
path_matches(
	const char *path,
	size_t path_length,
	const char *text,
	size_t length)
{
	size_t index;
	char expected;
	char typed;

	/* A shorter text cannot hold the path. */
	if (length < path_length)
		return 0;

	/* Compares without regard to case. */
	for (index = 0; index < path_length; index++) {
		expected = lower(path[index]);
		typed = lower(text[index]);
		if (expected != typed)
			return 0;
	}

	/* The path must end where the text does, or before a partition or a file. */
	if (length == path_length)
		return 1;

	/* A colon starts a partition and a comma a file. */
	if (text[path_length] == ':' || text[path_length] == ',')
		return 1;

	/* The text goes on with another name. */
	return 0;
}

/* Reads a name that starts with a slash: the longest known path, or not a device. */
static enum zbl_ok_place_result
path_name(
	const struct zbl_ok_devices *devices,
	const char *text,
	size_t length,
	unsigned *disk,
	size_t *end)
{
	const char *path;
	size_t path_length;
	size_t longest;
	size_t position;
	unsigned index;
	unsigned found;
	int matches;

	/* Looks for the longest path the text starts with. */
	longest = 0;
	found = 0;
	for (index = 0; index < devices->disk_count && index < ZBL_OK_DISK_MAX; index++) {
		path = devices->disks[index].path.text;
		for (path_length = 0; path_length < ZBL_OK_PATH_SIZE && path[path_length] != '\0'; path_length++) {
		}

		/* A disk with no path, or a shorter one than found already, is passed. */
		if (path_length <= longest)
			continue;

		matches = path_matches(path, path_length, text, length);
		if (matches) {
			longest = path_length;
			found = index;
		}
	}

	/* A known path names its disk. */
	if (longest != 0U) {
		*disk = found;
		*end = longest;
		return ZBL_OK_PLACE_OK;
	}

	/* A first part with an at sign is meant as a device path; otherwise it is a file's name. */
	for (position = 1U; position < length && text[position] != '/'; position++) {
		/* The at sign of a device path. */
		if (text[position] == '@')
			return ZBL_OK_PLACE_NO_DISK;
	}

	/* The text is a file's name. */
	return ZBL_OK_PLACE_NOT_A_DEVICE;
}

/* Reads disk or diskN, followed by the end, a colon or a comma. */
static enum zbl_ok_place_result
short_name(
	const struct zbl_ok_devices *devices,
	const char *text,
	size_t length,
	unsigned *disk,
	size_t *end)
{
	static const char word[] = "disk";
	size_t position;
	unsigned number;

	/* Refuses a text that does not start with the word. */
	for (position = 0; word[position] != '\0'; position++) {
		/* The word must be there whole. */
		if (position >= length || text[position] != word[position])
			return ZBL_OK_PLACE_NOT_A_DEVICE;
	}

	/* Reads the number; a leading 0 stands alone, and a large number stays large. */
	number = 0;
	if (position < length && text[position] == '0') {
		position++;
	} else {
		while (position < length && text[position] >= '0' && text[position] <= '9') {
			/* A number past the table stops growing, so it cannot wrap. */
			if (number < ZBL_OK_DISK_MAX)
				number = number * 10U + (unsigned)(text[position] - '0');

			position++;
		}
	}

	/* Anything else after the name makes it another word. */
	if (position < length && text[position] != ':' && text[position] != ',')
		return ZBL_OK_PLACE_NOT_A_DEVICE;

	/* Refuses a disk that is not there. */
	if (number >= devices->disk_count || number >= ZBL_OK_DISK_MAX)
		return ZBL_OK_PLACE_NO_DISK;

	/* Succeeded: a disk of the table. */
	*disk = number;
	*end = position;
	return ZBL_OK_PLACE_OK;
}

/* Reads a decimal number of up to ten digits that ends at the end or a comma. */
static int
number_read(
	const char *text,
	size_t length,
	size_t *position,
	uint64_t *number)
{
	unsigned digits;

	/* Gathers the digits; more than ten are refused. */
	*number = 0;
	digits = 0;
	while (*position < length && text[*position] >= '0' && text[*position] <= '9') {
		/* An eleventh digit is refused. */
		if (digits == PLACE_DIGITS_MAX)
			return 0;

		/* Adds the digit. */
		*number = *number * 10U + (uint64_t)(text[*position] - '0');
		digits++;
		(*position)++;
	}

	/* A number needs a digit. */
	if (digits == 0U)
		return 0;

	/* Only a comma may follow. */
	if (*position < length && text[*position] != ',')
		return 0;

	/* Succeeded: the number was read. */
	return 1;
}

/* Finds a partition of a disk by its number; ZBL_OK_PARTITION_MAX when there is none. */
static unsigned
partition_find(
	const struct zbl_ok_devices *devices,
	unsigned disk,
	uint64_t number)
{
	const struct zbl_ok_disk *found;
	unsigned offset;
	unsigned index;

	/* Looks through the disk's part of the table. */
	found = &devices->disks[disk];
	for (offset = 0; offset < found->partition_count; offset++) {
		index = found->partition_first + offset;

		/* The table ends here. */
		if (index >= devices->partition_count || index >= ZBL_OK_PARTITION_MAX)
			break;

		/* The number is the one asked for. */
		if (devices->partitions[index].number == number)
			return index;
	}

	/* The disk has no partition of this number. */
	return ZBL_OK_PARTITION_MAX;
}

/* Tells whether 16 bytes of a disk are the type written as this text. */
static int
guid_matches(
	const uint8_t type[16],
	const char *guid)
{
	/* Where in the text each byte of the disk's order is written. */
	static const uint8_t places[16] = { 6, 4, 2, 0, 11, 9, 16, 14, 19, 21, 24, 26, 28, 30, 32, 34 };
	unsigned index;
	unsigned high;
	unsigned low;

	/* Compares one byte after another. */
	for (index = 0; index < 16U; index++) {
		high = hex_value(guid[places[index]]);
		low = hex_value(guid[places[index] + 1U]);

		/* A different byte makes another type. */
		if (type[index] != (uint8_t)(high * 16U + low))
			return 0;
	}

	/* Succeeded: every byte is the same. */
	return 1;
}

/* Gives the value of a hexadecimal digit of a type's text. */
static unsigned
hex_value(
	char digit)
{
	/* The digits come first. */
	if (digit >= '0' && digit <= '9')
		return (unsigned)(digit - '0');

	/* Succeeded: a letter, in either case. */
	return (unsigned)(lower(digit) - 'a') + 10U;
}

/* Copies a word with its NUL, cut to the room. */
static void
word_copy(
	char *destination,
	size_t room,
	const char *word)
{
	size_t index;

	/* Copies up to the NUL or the room but one. */
	for (index = 0; index + 1U < room; index++) {
		/* The NUL ends the word. */
		if (word[index] == '\0')
			break;

		/* Copies the byte. */
		destination[index] = word[index];
	}

	destination[index] = '\0';
}

/* Appends a number in decimal. */
static void
number_append(
	char *destination,
	size_t *length,
	uint32_t number)
{
	char digits[10];
	unsigned count;

	/* Takes the digits from the lowest up. */
	count = 0;
	do {
		digits[count] = (char)('0' + number % 10U);
		number /= 10U;
		count++;
	} while (number != 0U);

	/* Writes them from the highest down. */
	while (count > 0U) {
		count--;
		destination[*length] = digits[count];
		(*length)++;
	}
}
