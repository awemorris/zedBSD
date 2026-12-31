/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The other entries of the firmware's boot menu.
 *
 * An entry is offered when BootOrder names it, its load option can be read,
 * it is active, not hidden and of the boot category, and it is not the loader
 * itself.  The loader itself is the entry BootCurrent names, and any entry
 * that leads to the same file: the same partition and file, or the whole disk
 * the loader was loaded from when the loader is the default file.
 *
 * Entries of one partition and file, as a firmware makes beside an entry of
 * the system's own, are offered once: the first of them that has a name, else
 * the first.  Two that both carry data of their own, and not the same, are two
 * starts and both offered.  An entry of a whole disk, as a firmware makes for
 * each one, starts the default file of the disk's only volume, and gives way
 * to an entry that names the partition and has a name.
 *
 * Variables are data from outside: every length is checked before the bytes
 * it covers are read, and an entry that is not sound is passed over.
 *
 * Values referenced: UEFI Specification 2.10, EFI_LOAD_OPTION, the global
 * variables, and the device path nodes.
 */

#include "boot-entries.h"

#include "partitions.h"
#include "volume-discovery.h"

#include "bootloader/common/boot-choice.h"

/* The sizes of a load option's parts before the description. */
#define LOAD_OPTION_HEADER		6U

/* The attributes of a load option that decide whether it is offered. */
#define LOAD_OPTION_ACTIVE		0x00000001U
#define LOAD_OPTION_HIDDEN		0x00000008U
#define LOAD_OPTION_CATEGORY		0x00001f00U

/* The nodes of a device path. */
#define NODE_HEADER_SIZE		4U
#define NODE_END			0x7fU
#define NODE_END_INSTANCE		0x01U
#define NODE_END_ENTIRE			0xffU
#define NODE_MESSAGING			0x03U
#define NODE_MEDIA			0x04U
#define NODE_HARD_DRIVE			0x01U
#define NODE_FILE_PATH			0x04U

/* The messaging nodes of a network boot. */
#define MESSAGING_MAC			0x0bU
#define MESSAGING_IPV4			0x0cU
#define MESSAGING_IPV6			0x0dU
#define MESSAGING_URI			0x18U

/* The HD() node: its size and where its fields lie. */
#define HARD_DRIVE_SIZE			ZBL_UEFI_HARD_DRIVE_NODE_SIZE
#define HARD_DRIVE_NUMBER		4U
#define HARD_DRIVE_SIGNATURE		24U
#define HARD_DRIVE_SIGNATURE_TYPE	41U
#define SIGNATURE_MBR			0x01U
#define SIGNATURE_GUID			0x02U

/* The attributes of BootNext, which must survive the reset. */
#define NEXT_ATTRIBUTES (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

/* The file a firmware starts from a path that names none, as names are compared. */
static const char default_file[] = "efi\\boot\\bootx64.efi";

/* The names of the variables that are read and the one that is written. */
static CHAR16 order_name[] = { 'B', 'o', 'o', 't', 'O', 'r', 'd', 'e', 'r', 0 };
static CHAR16 current_name[] = { 'B', 'o', 'o', 't', 'C', 'u', 'r', 'r', 'e', 'n', 't', 0 };
static CHAR16 next_name[] = { 'B', 'o', 'o', 't', 'N', 'e', 'x', 't', 0 };

/*
 * A load option: its attributes, the units of its name, its first device path
 * instance, and the size and hash of the data after its paths.
 */
struct load_option {
	uint32_t attributes;
	const uint8_t *description;
	size_t description_units;
	const uint8_t *path;
	size_t path_size;
	size_t data_size;
	uint64_t data_hash;
};

/*
 * What tells the loader's own entry: the number BootCurrent names, and the
 * path and file the loader's image was loaded from.
 */
struct own_image {
	int has_current;
	uint16_t current;
	const uint8_t *path;
	size_t path_size;
	int has_file;
};

static uint32_t read_le(const uint8_t *bytes, unsigned width);
static size_t instance_size(const uint8_t *path, size_t size);
static int path_file(const uint8_t *path, size_t size, CHAR16 *file);
static int file_add(CHAR16 *file, size_t *used, CHAR16 unit);
static int file_same(const CHAR16 *left, const CHAR16 *right);
static int file_is_default(const CHAR16 *file);
static void own_find(EFI_SYSTEM_TABLE *system, EFI_HANDLE image, struct zbl_uefi_entries *entries, struct own_image *own);
static int own_entry(const struct own_image *own, struct zbl_uefi_entries *entries, uint16_t number, const struct load_option *option);
static const uint8_t *hard_drive_node(const uint8_t *path, size_t size);
static int partition_same(const uint8_t *left, const uint8_t *right);
static int load_option_parse(const uint8_t *value, size_t size, struct load_option *option);
static int number_listed(const struct zbl_uefi_entries *entries, size_t before, uint16_t number);
static const uint8_t *entry_start(EFI_BOOT_SERVICES *boot, const struct load_option *option, CHAR16 *file);
static const uint8_t *disk_partition(EFI_BOOT_SERVICES *boot, const uint8_t *disk, size_t size);
static unsigned entry_listed(const struct zbl_uefi_entries *entries, const uint8_t *partition, const struct load_option *option);
static void target_keep(struct zbl_uefi_entry_target *target, const uint8_t *partition, const CHAR16 *file, const struct load_option *option, int named);
static int entry_name(const struct load_option *option, uint16_t number, char *name);
static const char *entry_kind(const uint8_t *path, size_t size);
static void number_name(uint16_t number, CHAR16 *name);

/*
 * Reads the entries that can be started besides the loader itself, in
 * BootOrder's order; writes nothing.  Without a BootOrder of at most 512
 * numbers there are none.
 */
void
zbl_uefi_entries_find(
	EFI_SYSTEM_TABLE *system,
	EFI_HANDLE image,
	struct zbl_uefi_entries *entries)
{
	CHAR16 name[9];
	struct own_image own;
	struct load_option option;
	struct zbl_menu_other *other;
	const uint8_t *partition;
	const uint8_t *node;
	char shown[ZBL_MENU_ROW_NAME_SIZE];
	EFI_GET_VARIABLE get;
	EFI_STATUS status;
	UINT32 attributes;
	UINTN size;
	size_t index;
	size_t listed;
	uint16_t number;
	unsigned place;
	unsigned at;
	int sound;
	int is_own;
	int repeated;
	int named;

	/* Nothing is offered yet. */
	entries->count = 0U;
	entries->cut = 0;

	/* A firmware without variables offers nothing. */
	if (system == 0 || system->RuntimeServices == 0 || system->RuntimeServices->GetVariable == 0)
		return;
	get = system->RuntimeServices->GetVariable;

	/* BootOrder names what is offered, and in what order. */
	attributes = 0U;
	size = sizeof(entries->order);
	status = get(order_name, &EFI_GLOBAL_VARIABLE_GUID, &attributes, &size, entries->order);
	if (EFI_ERROR(status) || size > sizeof(entries->order) || (size & 1U) != 0U)
		return;
	listed = size / 2U;

	/* Finds what the loader's own entry looks like. */
	own_find(system, image, entries, &own);

	/* Takes each number once, in the order given. */
	for (index = 0U; index < listed; index++) {
		number = (uint16_t)read_le(entries->order + index * 2U, 2U);
		repeated = number_listed(entries, index, number);
		if (repeated)
			continue;

		/* An entry whose variable cannot be read whole is passed over. */
		number_name(number, name);
		attributes = 0U;
		size = sizeof(entries->value);
		status = get(name, &EFI_GLOBAL_VARIABLE_GUID, &attributes, &size, entries->value);
		if (EFI_ERROR(status) || size > sizeof(entries->value))
			continue;

		/* A broken option is passed over, and so is one not to be offered. */
		sound = load_option_parse(entries->value, size, &option);
		if (!sound)
			continue;
		if ((option.attributes & LOAD_OPTION_ACTIVE) == 0U ||
		    (option.attributes & LOAD_OPTION_HIDDEN) != 0U ||
		    (option.attributes & LOAD_OPTION_CATEGORY) != 0U)
			continue;

		/* The loader is not offered to itself. */
		is_own = own_entry(&own, entries, number, &option);
		if (is_own)
			continue;

		/* Looks for an entry kept before that starts the same thing. */
		named = entry_name(&option, number, shown);
		partition = entry_start(system->BootServices, &option, entries->file);
		place = entry_listed(entries, partition, &option);

		/* The name of a whole disk is the firmware's, and worth less than one of a partition. */
		node = hard_drive_node(option.path, option.path_size);
		if (node == 0)
			named = 0;

		/* Such an entry gives way only to a name it lacks; a new one needs room. */
		if (place != entries->count) {
			if (entries->targets[place].named || !named)
				continue;
		} else if (place == ZBL_MENU_OTHER_MAX) {
			/* One more than the room marks the list as cut. */
			entries->cut = 1;
			break;
		}

		/* Keeps the entry's number, name and kind, and what it starts. */
		other = &entries->table[place];
		other->number = number;
		for (at = 0U; at < ZBL_MENU_ROW_NAME_SIZE; at++)
			other->name[at] = shown[at];
		other->kind = entry_kind(option.path, option.path_size);
		target_keep(&entries->targets[place], partition, entries->file, &option, named);
		if (place == entries->count)
			entries->count++;
	}
}

/*
 * Names the entry the firmware is to start once at the next start; BootNext is
 * the only variable the entries write.
 */
EFI_STATUS
zbl_uefi_entry_next_set(
	EFI_SYSTEM_TABLE *system,
	uint16_t number)
{
	uint8_t bytes[2];
	EFI_STATUS status;

	/* Refuses a firmware without the service. */
	if (system == 0 || system->RuntimeServices == 0 || system->RuntimeServices->SetVariable == 0)
		return EFI_UNSUPPORTED;

	/* Writes the number, low byte first. */
	bytes[0] = (uint8_t)number;
	bytes[1] = (uint8_t)(number >> 8);
	status = system->RuntimeServices->SetVariable(next_name, &EFI_GLOBAL_VARIABLE_GUID, NEXT_ATTRIBUTES, sizeof(bytes), bytes);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the firmware starts that entry once at the next start. */
	return EFI_SUCCESS;
}

/*
 * Takes back the entry named for the next start, so that a restart that did
 * not happen leaves none behind; the answer of the firmware is not looked at.
 */
void
zbl_uefi_entry_next_clear(
	EFI_SYSTEM_TABLE *system)
{
	/* A firmware without the service holds nothing that could be taken back. */
	if (system == 0 || system->RuntimeServices == 0 || system->RuntimeServices->SetVariable == 0)
		return;

	/* A write of no bytes deletes the variable. */
	(void)system->RuntimeServices->SetVariable(next_name, &EFI_GLOBAL_VARIABLE_GUID, NEXT_ATTRIBUTES, 0U, 0);
}

/* Reads a number of up to four bytes, the low one first. */
static uint32_t
read_le(
	const uint8_t *bytes,
	unsigned width)
{
	uint32_t value;
	unsigned index;

	/* Takes each byte in its place. */
	value = 0U;
	for (index = 0U; index < width; index++)
		value |= (uint32_t)bytes[index] << (8U * index);

	/* Reports the number. */
	return value;
}

/*
 * Measures the first instance of a device path: the bytes before its end
 * node, or 0 when a node is broken, the end node is missing or nothing comes
 * before it.
 */
static size_t
instance_size(
	const uint8_t *path,
	size_t size)
{
	size_t offset;
	size_t length;

	/* Walks node after node until an end node. */
	offset = 0U;
	while (size - offset >= NODE_HEADER_SIZE) {
		length = read_le(path + offset + 2U, 2U);
		if (length < NODE_HEADER_SIZE || length > size - offset)
			return 0U;

		/* The end of an instance or of the path ends it. */
		if (path[offset] == NODE_END) {
			if (length != NODE_HEADER_SIZE ||
			    (path[offset + 1U] != NODE_END_INSTANCE && path[offset + 1U] != NODE_END_ENTIRE))
				return 0U;
			return offset;
		}

		offset += length;
	}

	/* The path ran out without an end node. */
	return 0U;
}

/*
 * Writes the file a sound instance names, in the form names are compared:
 * lower case, '\' for '/', none at the start and none doubled, the names of
 * more file nodes joined by '\'.  Returns 1, 0 when the path names no file
 * and -1 when the name is longer than the room.
 */
static int
path_file(
	const uint8_t *path,
	size_t size,
	CHAR16 *file)
{
	size_t offset;
	size_t length;
	size_t unit;
	size_t used;
	CHAR16 character;
	int named;
	int fits;

	/* Looks at each node of the instance. */
	named = 0;
	used = 0U;
	for (offset = 0U; offset < size; offset += length) {
		length = read_le(path + offset + 2U, 2U);
		if (path[offset] != NODE_MEDIA || path[offset + 1U] != NODE_FILE_PATH)
			continue;

		/* A node after the first is below the one before it. */
		if (named && used != 0U) {
			fits = file_add(file, &used, '\\');
			if (!fits)
				return -1;
		}
		named = 1;

		/* Takes the node's units up to its NUL. */
		for (unit = NODE_HEADER_SIZE; unit + 2U <= length; unit += 2U) {
			character = (CHAR16)read_le(path + offset + unit, 2U);
			if (character == 0U)
				break;
			fits = file_add(file, &used, character);
			if (!fits)
				return -1;
		}
	}

	/* A path without a file node names none. */
	if (!named)
		return 0;

	/* Ends the name. */
	file[used] = 0U;
	return 1;
}

/* Puts one unit of a file name in the form names are compared; returns 0 when there is no room. */
static int
file_add(
	CHAR16 *file,
	size_t *used,
	CHAR16 unit)
{
	/* One form of the separator and of the letters. */
	if (unit == '/')
		unit = '\\';
	if (unit >= 'A' && unit <= 'Z')
		unit = (CHAR16)(unit - 'A' + 'a');

	/* A separator at the start or after another one says nothing. */
	if (unit == '\\' && (*used == 0U || file[*used - 1U] == '\\'))
		return 1;

	/* The room keeps a NUL at the end. */
	if (*used + 1U >= ZBL_UEFI_ENTRY_FILE_MAX)
		return 0;

	/* Keeps the unit. */
	file[*used] = unit;
	(*used)++;
	return 1;
}

/* Reports whether two file names in the compared form are the same. */
static int
file_same(
	const CHAR16 *left,
	const CHAR16 *right)
{
	size_t index;

	/* Compares unit by unit to the NUL. */
	for (index = 0U; left[index] != 0U; index++) {
		if (left[index] != right[index])
			return 0;
	}

	/* The other must end there too. */
	return right[index] == 0U;
}

/* Reports whether a file name is the one a firmware starts when a path names none. */
static int
file_is_default(
	const CHAR16 *file)
{
	size_t index;

	/* Compares unit by unit to the NUL. */
	for (index = 0U; default_file[index] != '\0'; index++) {
		if (file[index] != (CHAR16)default_file[index])
			return 0;
	}

	/* The name must end there. */
	return file[index] == 0U;
}

/*
 * Finds what the loader's own entry looks like.  What cannot be read is left
 * unknown, and then only the number BootCurrent names tells the entry.
 */
static void
own_find(
	EFI_SYSTEM_TABLE *system,
	EFI_HANDLE image,
	struct zbl_uefi_entries *entries,
	struct own_image *own)
{
	EFI_LOADED_IMAGE_PROTOCOL *loaded;
	EFI_DEVICE_PATH_PROTOCOL *device_path;
	EFI_BOOT_SERVICES *boot;
	EFI_STATUS status;
	UINT32 attributes;
	UINTN size;
	uint8_t current[2];
	size_t measured;
	int named;

	/* Nothing is known yet. */
	own->has_current = 0;
	own->current = 0U;
	own->path = 0;
	own->path_size = 0U;
	own->has_file = 0;

	/* The number of the running entry. */
	attributes = 0U;
	size = sizeof(current);
	status = system->RuntimeServices->GetVariable(current_name, &EFI_GLOBAL_VARIABLE_GUID, &attributes, &size, current);
	if (!EFI_ERROR(status) && size == sizeof(current)) {
		own->has_current = 1;
		own->current = (uint16_t)read_le(current, 2U);
	}

	/* The loader's image. */
	boot = system->BootServices;
	if (boot == 0 || boot->HandleProtocol == 0)
		return;
	loaded = 0;
	status = boot->HandleProtocol(image, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (void **)&loaded);
	if (EFI_ERROR(status) || loaded == 0 || loaded->DeviceHandle == 0)
		return;

	/* The path of the device it was loaded from. */
	device_path = 0;
	status = boot->HandleProtocol(loaded->DeviceHandle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&device_path);
	if (EFI_ERROR(status) || device_path == 0)
		return;
	measured = instance_size((const uint8_t *)device_path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES);
	if (measured == 0U)
		return;
	own->path = (const uint8_t *)device_path;
	own->path_size = measured;

	/* The file it was loaded from. */
	if (loaded->FilePath == 0)
		return;
	measured = instance_size(loaded->FilePath, ZBL_UEFI_DEVICE_PATH_MAX_BYTES);
	if (measured == 0U)
		return;
	named = path_file(loaded->FilePath, measured, entries->own_file);
	if (named == 1)
		own->has_file = 1;
}

/* Reports whether an entry leads to the loader itself. */
static int
own_entry(
	const struct own_image *own,
	struct zbl_uefi_entries *entries,
	uint16_t number,
	const struct load_option *option)
{
	const uint8_t *partition;
	const uint8_t *own_partition;
	size_t index;
	int named;
	int same;

	/* The running entry is the loader's. */
	if (own->has_current && number == own->current)
		return 1;

	/* Without the loader's path and file nothing more can be told. */
	if (own->path == 0 || !own->has_file)
		return 0;

	/* The file the entry names, or the default one when it names none. */
	named = path_file(option->path, option->path_size, entries->file);
	if (named < 0)
		return 0;

	/* A partition entry is the loader's when the partition and the file are. */
	partition = hard_drive_node(option->path, option->path_size);
	if (partition != 0) {
		own_partition = hard_drive_node(own->path, own->path_size);
		if (own_partition == 0)
			return 0;
		same = partition_same(partition, own_partition);
		if (!same)
			return 0;

		/* The files are compared; an entry that names none names the default one. */
		if (named == 0)
			same = file_is_default(entries->own_file);
		else
			same = file_same(entries->file, entries->own_file);

		/* Reports whether the entry leads to the loader. */
		return same;
	}

	/* A whole disk is the loader's when it is the disk of the default file's loader. */
	if (named != 0 || option->path_size > own->path_size)
		return 0;
	for (index = 0U; index < option->path_size; index++) {
		if (option->path[index] != own->path[index])
			return 0;
	}

	/* Reports whether the loader is the default file. */
	same = file_is_default(entries->own_file);
	return same;
}

/* Finds the HD() node of a sound instance, or returns 0. */
static const uint8_t *
hard_drive_node(
	const uint8_t *path,
	size_t size)
{
	size_t offset;
	size_t length;

	/* Looks at each node of the instance. */
	for (offset = 0U; offset < size; offset += length) {
		length = read_le(path + offset + 2U, 2U);
		if (path[offset] == NODE_MEDIA &&
		    path[offset + 1U] == NODE_HARD_DRIVE &&
		    length == HARD_DRIVE_SIZE)
			return path + offset;
	}

	/* The path names no partition. */
	return 0;
}

/* Reports whether two HD() nodes name the same partition; where it starts and how large it is does not matter. */
static int
partition_same(
	const uint8_t *left,
	const uint8_t *right)
{
	uint32_t left_number;
	uint32_t right_number;
	size_t length;
	size_t index;

	/* The signatures must be of one kind: a GPT GUID, or an MBR signature with a number. */
	if (left[HARD_DRIVE_SIGNATURE_TYPE] != right[HARD_DRIVE_SIGNATURE_TYPE])
		return 0;
	if (left[HARD_DRIVE_SIGNATURE_TYPE] == SIGNATURE_GUID) {
		length = 16U;
	} else if (left[HARD_DRIVE_SIGNATURE_TYPE] == SIGNATURE_MBR) {
		left_number = read_le(left + HARD_DRIVE_NUMBER, 4U);
		right_number = read_le(right + HARD_DRIVE_NUMBER, 4U);
		if (left_number != right_number)
			return 0;
		length = 4U;
	} else {
		return 0;
	}

	/* Compares the signatures. */
	for (index = 0U; index < length; index++) {
		if (left[HARD_DRIVE_SIGNATURE + index] != right[HARD_DRIVE_SIGNATURE + index])
			return 0;
	}

	/* The nodes name one partition. */
	return 1;
}

/*
 * Takes a load option apart; returns 0 when it is shorter than its parts, its
 * name has no NUL or its device path is not sound.
 */
static int
load_option_parse(
	const uint8_t *value,
	size_t size,
	struct load_option *option)
{
	size_t path_length;
	size_t position;
	uint32_t unit;

	/* The attributes and the path's length come first. */
	if (size < LOAD_OPTION_HEADER)
		return 0;
	option->attributes = read_le(value, 4U);
	path_length = read_le(value + 4U, 2U);
	if (path_length == 0U)
		return 0;

	/* The name runs to its NUL. */
	unit = 1U;
	for (position = LOAD_OPTION_HEADER; position + 2U <= size; position += 2U) {
		unit = read_le(value + position, 2U);
		if (unit == 0U)
			break;
	}
	if (unit != 0U)
		return 0;
	option->description = value + LOAD_OPTION_HEADER;
	option->description_units = (position - LOAD_OPTION_HEADER) / 2U;

	/* The device path follows it; what comes after is the entry's own. */
	position += 2U;
	if (path_length > size - position)
		return 0;
	option->path = value + position;
	option->path_size = instance_size(option->path, path_length);
	if (option->path_size == 0U)
		return 0;

	/* What follows all the paths is the data the started program is given. */
	option->data_size = size - position - path_length;
	option->data_hash = zbl_boot_hash(option->path + path_length, option->data_size);

	/* Succeeded: the parts are sound. */
	return 1;
}

/* Reports whether a number comes earlier in BootOrder. */
static int
number_listed(
	const struct zbl_uefi_entries *entries,
	size_t before,
	uint16_t number)
{
	uint32_t earlier;
	size_t index;

	/* Looks at each number before the place. */
	for (index = 0U; index < before; index++) {
		earlier = read_le(entries->order + index * 2U, 2U);
		if (earlier == number)
			return 1;
	}

	/* The number is new. */
	return 0;
}

/*
 * Finds what an entry starts: its HD() node, that of a whole disk's only
 * volume, or 0 when there is none or the file is too long; and in file the
 * file, the default one when it names none.
 */
static const uint8_t *
entry_start(
	EFI_BOOT_SERVICES *boot,
	const struct load_option *option,
	CHAR16 *file)
{
	const uint8_t *partition;
	size_t index;
	int found;

	/* The file the entry names. */
	found = path_file(option->path, option->path_size, file);
	if (found < 0)
		return 0;

	/* Only an entry that leads to a partition can start what another one starts. */
	partition = hard_drive_node(option->path, option->path_size);
	if (partition == 0 && found == 0)
		partition = disk_partition(boot, option->path, option->path_size);
	if (partition == 0)
		return 0;

	/* A path without a file starts the default one. */
	if (found == 0) {
		for (index = 0U; index < sizeof(default_file); index++)
			file[index] = (CHAR16)default_file[index];
	}

	/* Reports the partition. */
	return partition;
}

/*
 * Finds the HD() node of the partition a firmware starts a whole disk from:
 * the one with a file system.  Returns 0 when the disk has no such partition,
 * or more than one, since which of them is taken cannot be told.
 */
static const uint8_t *
disk_partition(
	EFI_BOOT_SERVICES *boot,
	const uint8_t *disk,
	size_t size)
{
	struct zbl_uefi_partition_path whole;
	struct zbl_uefi_partition_path volume;
	enum zbl_uefi_device_path_result parsed;
	const uint8_t *partition;
	EFI_HANDLE *handles;
	EFI_STATUS status;
	UINTN count;
	UINTN index;
	void *path;
	int same;

	/* Asks for every volume with a file system the firmware reads. */
	if (boot == 0 || boot->LocateHandleBuffer == 0 || boot->HandleProtocol == 0 || boot->FreePool == 0)
		return 0;
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0)
		return 0;

	/* The disk, in the form the partitions' paths are compared in. */
	whole.bytes = disk;
	whole.path_size = size;
	whole.disk_prefix_size = size;
	whole.partition_offset = size;

	/* Looks for the partitions of the disk among them. */
	partition = 0;
	for (index = 0U; index < count; index++) {
		path = 0;
		status = boot->HandleProtocol(handles[index], &EFI_DEVICE_PATH_PROTOCOL_GUID, &path);
		if (EFI_ERROR(status))
			continue;
		parsed = zbl_uefi_partition_path_parse(path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &volume);
		if (parsed != ZBL_UEFI_DEVICE_PATH_OK)
			continue;
		same = zbl_uefi_partition_paths_same_disk(&whole, &volume);
		if (!same)
			continue;

		/* A second one leaves open which the firmware takes. */
		if (partition != 0) {
			partition = 0;
			break;
		}
		partition = volume.bytes + volume.partition_offset;
	}

	/* Releases the list; the paths stay the firmware's. */
	(void)boot->FreePool(handles);

	/* Reports the only one, or that there is none. */
	return partition;
}

/*
 * Finds the kept entry of the partition, the file of entries->file and data
 * that do not tell the two apart, or gives entries->count.
 */
static unsigned
entry_listed(
	const struct zbl_uefi_entries *entries,
	const uint8_t *partition,
	const struct load_option *option)
{
	const struct zbl_uefi_entry_target *target;
	unsigned place;
	int same;

	/* An entry without a partition is like no other. */
	if (partition == 0)
		return entries->count;

	/* Compares each kept entry's partition, then its file, then the data. */
	for (place = 0U; place < entries->count; place++) {
		target = &entries->targets[place];
		if (!target->known)
			continue;
		same = partition_same(partition, target->partition);
		if (!same)
			continue;
		same = file_same(entries->file, target->file);
		if (!same)
			continue;

		/* Data of both that differ make two starts, as of one kernel with two command lines. */
		if (option->data_size != 0U && target->data_size != 0U) {
			if (option->data_size != target->data_size)
				continue;
			if (option->data_hash != target->data_hash)
				continue;
		}

		/* Reports the one that starts the same. */
		return place;
	}

	/* None starts it. */
	return entries->count;
}

/* Keeps what an entry starts; partition is 0 when it is not to be compared. */
static void
target_keep(
	struct zbl_uefi_entry_target *target,
	const uint8_t *partition,
	const CHAR16 *file,
	const struct load_option *option,
	int named)
{
	size_t index;

	/* What the name is worth counts for every entry. */
	target->named = named;
	target->data_size = option->data_size;
	target->data_hash = option->data_hash;
	target->known = 0;
	if (partition == 0)
		return;

	/* Copies the node and the file, which the next entry's reading overwrites. */
	for (index = 0U; index < sizeof(target->partition); index++)
		target->partition[index] = partition[index];
	for (index = 0U; index < ZBL_UEFI_ENTRY_FILE_MAX - 1U && file[index] != 0U; index++)
		target->file[index] = file[index];
	target->file[index] = 0U;
	target->known = 1;
}

/*
 * Writes the name an entry is shown with: its printable ASCII as it is, one
 * '?' for each run of anything else, without blanks at the ends.  A name with
 * no letter or digit gives way to the entry's number; returns whether the
 * description gave the name.
 */
static int
entry_name(
	const struct load_option *option,
	uint16_t number,
	char *name)
{
	static const char digits[] = "0123456789ABCDEF";
	static const char numbered[] = "Boot entry ";
	size_t index;
	size_t used;
	size_t at;
	uint32_t unit;
	char character;
	int unreadable;
	int meaning;

	/* Takes the units one after another. */
	used = 0U;
	unreadable = 0;
	for (index = 0U; index < option->description_units; index++) {
		unit = read_le(option->description + index * 2U, 2U);
		if (unit >= 0x20U && unit <= 0x7eU) {
			character = (char)unit;
			unreadable = 0;
		} else {
			if (unreadable)
				continue;
			character = '?';
			unreadable = 1;
		}

		/* Blanks at the start are left out, and what does not fit. */
		if (used == 0U && character == ' ')
			continue;
		if (used + 1U >= ZBL_MENU_ROW_NAME_SIZE)
			break;
		name[used] = character;
		used++;
	}

	/* Blanks at the end are left out. */
	while (used != 0U && name[used - 1U] == ' ')
		used--;
	name[used] = '\0';

	/* A name that says something has a letter or a digit. */
	meaning = 0;
	for (at = 0U; at < used; at++) {
		if ((name[at] >= '0' && name[at] <= '9') ||
		    (name[at] >= 'A' && name[at] <= 'Z') ||
		    (name[at] >= 'a' && name[at] <= 'z'))
			meaning = 1;
	}
	if (meaning)
		return 1;

	/* Otherwise the number says which entry it is, as its variable is named. */
	for (at = 0U; numbered[at] != '\0'; at++)
		name[at] = numbered[at];
	for (index = 0U; index < 4U; index++)
		name[at + index] = digits[(number >> (12U - index * 4U)) & 0xfU];
	name[at + 4U] = '\0';

	/* The number names it. */
	return 0;
}

/* Names what kind of thing an entry starts, or gives an empty text. */
static const char *
entry_kind(
	const uint8_t *path,
	size_t size)
{
	const char *disk;
	size_t offset;
	size_t length;

	/* A network node comes first: a network adapter on USB has both. */
	for (offset = 0U; offset < size; offset += length) {
		length = read_le(path + offset + 2U, 2U);
		if (path[offset] != NODE_MESSAGING)
			continue;
		if (path[offset + 1U] == MESSAGING_MAC ||
		    path[offset + 1U] == MESSAGING_IPV4 ||
		    path[offset + 1U] == MESSAGING_IPV6 ||
		    path[offset + 1U] == MESSAGING_URI)
			return "network";
	}

	/* Otherwise the bus the disk is on, when the path says it. */
	disk = zbl_uefi_disk_kind((const EFI_DEVICE_PATH_PROTOCOL *)path, size);
	if (disk == 0)
		return "";

	/* Reports the kind of disk. */
	return disk;
}

/* Writes the name of an entry's variable: "Boot" and four digits in upper case. */
static void
number_name(
	uint16_t number,
	CHAR16 *name)
{
	static const char digits[] = "0123456789ABCDEF";
	unsigned index;

	/* The word, then the number from the high digit. */
	name[0] = 'B';
	name[1] = 'o';
	name[2] = 'o';
	name[3] = 't';
	for (index = 0U; index < 4U; index++)
		name[4U + index] = (CHAR16)digits[(number >> (12U - index * 4U)) & 0xfU];
	name[8] = 0U;
}
