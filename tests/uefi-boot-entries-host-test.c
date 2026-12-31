/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the UEFI loader's reading of the firmware's other boot
 * entries (bootloader/uefi/boot-entries.c) and of its write of BootNext.
 *
 * The fake firmware holds a table of variables, the loader's own image with
 * the device path it was loaded from and the file it names, and records
 * every SetVariable.  Every expected name, kind and number is written by
 * hand from the rules of the entries.
 */

#include "bootloader/uefi/boot-entries.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VARIABLES	600U
#define VALUE_ROOM	8192U
#define PATH_ROOM	512U

/* One variable of the fake firmware. */
struct fake_variable {
	char name[16];
	uint8_t data[VALUE_ROOM];
	UINTN size;
};

/* What one SetVariable was given. */
struct write_record {
	char name[16];
	EFI_GUID vendor;
	UINT32 attributes;
	UINTN size;
	uint8_t data[8];
};

/* A device path or a load option being put together. */
struct bytes {
	uint8_t data[VALUE_ROOM];
	size_t size;
};

static struct fake_variable variables[VARIABLES];
static unsigned variable_count;
static struct write_record writes[8];
static unsigned write_count;
static EFI_STATUS write_status;

static int image_token;
static int device_token;
static EFI_LOADED_IMAGE_PROTOCOL loaded_image;
static uint8_t own_path[PATH_ROOM];
static uint8_t own_file[PATH_ROOM];
static int device_path_fails;

/* The volumes with a file system the fake firmware knows, by their paths. */
static uint8_t volume_paths[4][PATH_ROOM];
static unsigned volume_count;
static unsigned lists_held;

static EFI_BOOT_SERVICES boot_services;
static EFI_RUNTIME_SERVICES runtime_services;
static EFI_SYSTEM_TABLE system_table;

static struct zbl_uefi_entries entries;

static unsigned checks_made;
static unsigned checks_failed;
static const char *case_name = "";

/* The signatures of two GPT partitions. */
static const uint8_t guid_one[16] = { 0x11, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t guid_two[16] = { 0x22, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static void
check(int condition, const char *what)
{
	checks_made++;
	if (condition)
		return;
	printf("FAIL: %s: %s\n", case_name, what);
	checks_failed++;
}

static void
put_le(uint8_t *to, uint64_t value, unsigned width)
{
	unsigned index;

	for (index = 0; index < width; index++)
		to[index] = (uint8_t)(value >> (index * 8U));
}

/* The fake firmware. */

static struct fake_variable *
variable_find(const char *name)
{
	unsigned index;

	for (index = 0; index < variable_count; index++) {
		if (strcmp(variables[index].name, name) == 0)
			return &variables[index];
	}
	return 0;
}

static void
variable_set(const char *name, const void *data, UINTN size)
{
	struct fake_variable *variable;

	variable = variable_find(name);
	if (variable == 0) {
		variable = &variables[variable_count];
		variable_count++;
		(void)snprintf(variable->name, sizeof(variable->name), "%s", name);
	}
	memcpy(variable->data, data, size);
	variable->size = size;
}

static void
ascii_name(const CHAR16 *name, char *out, size_t room)
{
	size_t used;

	for (used = 0; name[used] != 0 && used + 1U < room; used++)
		out[used] = (char)name[used];
	out[used] = '\0';
}

static EFI_STATUS EFIAPI
fake_get_variable(CHAR16 *name, const EFI_GUID *vendor, UINT32 *attributes, UINTN *size, void *data)
{
	struct fake_variable *variable;
	char plain[16];

	ascii_name(name, plain, sizeof(plain));
	if (memcmp(vendor, &EFI_GLOBAL_VARIABLE_GUID, sizeof(*vendor)) != 0)
		return EFI_NOT_FOUND;
	variable = variable_find(plain);
	if (variable == 0)
		return EFI_NOT_FOUND;
	if (*size < variable->size) {
		*size = variable->size;
		return EFI_BUFFER_TOO_SMALL;
	}
	memcpy(data, variable->data, variable->size);
	*size = variable->size;
	if (attributes != 0)
		*attributes = 7U;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_variable(CHAR16 *name, const EFI_GUID *vendor, UINT32 attributes, UINTN size, const void *data)
{
	struct write_record *record;

	if (write_count >= 8U)
		return EFI_DEVICE_ERROR;
	record = &writes[write_count];
	write_count++;
	memset(record, 0, sizeof(*record));
	ascii_name(name, record->name, sizeof(record->name));
	record->vendor = *vendor;
	record->attributes = attributes;
	record->size = size;
	if (size <= sizeof(record->data))
		memcpy(record->data, data, size);
	return write_status;
}

static EFI_STATUS EFIAPI
fake_handle_protocol(EFI_HANDLE handle, const EFI_GUID *protocol, void **interface)
{
	unsigned index;

	if (handle == &image_token && memcmp(protocol, &EFI_LOADED_IMAGE_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &loaded_image;
		return EFI_SUCCESS;
	}
	if (handle == &device_token && !device_path_fails &&
	    memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = own_path;
		return EFI_SUCCESS;
	}
	for (index = 0; index < volume_count; index++) {
		if (handle == volume_paths[index] &&
		    memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
			*interface = handle;
			return EFI_SUCCESS;
		}
	}
	return EFI_UNSUPPORTED;
}

static EFI_STATUS EFIAPI
fake_locate_handle_buffer(int type, const EFI_GUID *protocol, void *key, UINTN *count, EFI_HANDLE **handles)
{
	static EFI_HANDLE list[4];
	unsigned index;

	if (type != ByProtocol || key != 0 || volume_count == 0U ||
	    memcmp(protocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, sizeof(*protocol)) != 0)
		return EFI_NOT_FOUND;
	for (index = 0; index < volume_count; index++)
		list[index] = volume_paths[index];
	*count = volume_count;
	*handles = list;
	lists_held++;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_free_pool(void *pool)
{
	(void)pool;
	lists_held--;
	return EFI_SUCCESS;
}

/* Device paths. */

static void
node(struct bytes *path, unsigned type, unsigned subtype, const void *data, size_t length)
{
	uint8_t *at;

	at = path->data + path->size;
	at[0] = (uint8_t)type;
	at[1] = (uint8_t)subtype;
	put_le(at + 2, length + 4U, 2);
	if (length != 0U)
		memcpy(at + 4, data, length);
	path->size += length + 4U;
}

static void
node_end(struct bytes *path)
{
	node(path, 0x7f, 0xff, 0, 0);
}

static void
node_pci(struct bytes *path)
{
	static const uint8_t data[2] = { 0, 1 };

	node(path, 1, 1, data, sizeof(data));
}

static void
node_sata(struct bytes *path, unsigned port)
{
	uint8_t data[6];

	memset(data, 0, sizeof(data));
	data[0] = (uint8_t)port;
	node(path, 3, 18, data, sizeof(data));
}

static void
node_messaging(struct bytes *path, unsigned subtype)
{
	uint8_t data[8];

	memset(data, 0, sizeof(data));
	node(path, 3, subtype, data, sizeof(data));
}

/* HD(): signature_type 2 is a GPT GUID, 1 an MBR signature of four bytes. */
static void
node_hd(struct bytes *path, unsigned partition, uint64_t start, const uint8_t *signature, unsigned signature_type)
{
	uint8_t data[38];

	memset(data, 0, sizeof(data));
	put_le(data, partition, 4);
	put_le(data + 4, start, 8);
	put_le(data + 12, 32768U, 8);
	memcpy(data + 20, signature, signature_type == 2U ? 16U : 4U);
	data[36] = (uint8_t)(signature_type == 2U ? 2U : 1U);
	data[37] = (uint8_t)signature_type;
	node(path, 4, 1, data, sizeof(data));
}

static void
node_file(struct bytes *path, const char *name)
{
	uint8_t data[512];
	size_t length;
	size_t index;

	length = strlen(name) + 1U;
	for (index = 0; index < length; index++)
		put_le(data + index * 2U, (uint8_t)name[index], 2);
	node(path, 4, 4, data, length * 2U);
}

/* Load options. */

static void
option_bytes(struct bytes *option, uint32_t attributes, const uint16_t *description, const struct bytes *path)
{
	size_t index;

	option->size = 0;
	put_le(option->data, attributes, 4);
	put_le(option->data + 4, path->size, 2);
	option->size = 6;
	for (index = 0;; index++) {
		put_le(option->data + option->size, description[index], 2);
		option->size += 2;
		if (description[index] == 0)
			break;
	}
	memcpy(option->data + option->size, path->data, path->size);
	option->size += path->size;
}

static void
wide(const char *text, uint16_t *out)
{
	size_t index;

	for (index = 0; text[index] != '\0'; index++)
		out[index] = (uint8_t)text[index];
	out[index] = 0;
}

static void
entry_variable(unsigned number, const void *data, size_t size)
{
	char name[16];

	(void)snprintf(name, sizeof(name), "Boot%04X", number);
	variable_set(name, data, size);
}

static void
entry_wide(unsigned number, uint32_t attributes, const uint16_t *description, const struct bytes *path)
{
	static struct bytes option;

	option_bytes(&option, attributes, description, path);
	entry_variable(number, option.data, option.size);
}

static void
entry(unsigned number, const char *description, const struct bytes *path)
{
	uint16_t text[256];

	wide(description, text);
	entry_wide(number, 1U, text, path);
}

/* A short-form path HD(partition)/File(name), as Windows writes its entry. */
static void
short_path(struct bytes *path, const uint8_t *signature, const char *file)
{
	path->size = 0;
	node_hd(path, 1, 2048, signature, 2);
	if (file != 0)
		node_file(path, file);
	node_end(path);
}

/* A short-form path of a file no other number has, on the second partition. */
static void
apart_path(struct bytes *path, unsigned number)
{
	char file[16];

	(void)snprintf(file, sizeof(file), "\\a%u.efi", number);
	short_path(path, guid_two, file);
}

/* An entry of the name whose path no other number has. */
static void
apart_entry(unsigned number, const char *description)
{
	struct bytes path;

	apart_path(&path, number);
	entry(number, description, &path);
}

/* The same with a description of UTF-16 units and attributes. */
static void
apart_wide(unsigned number, uint32_t attributes, const uint16_t *description)
{
	struct bytes path;

	apart_path(&path, number);
	entry_wide(number, attributes, description, &path);
}

static void
order(const uint16_t *numbers, unsigned count)
{
	uint8_t data[1200];
	unsigned index;

	for (index = 0; index < count; index++)
		put_le(data + index * 2U, numbers[index], 2);
	variable_set("BootOrder", data, count * 2U);
}

static void
current(unsigned number)
{
	uint8_t data[2];

	put_le(data, number, 2);
	variable_set("BootCurrent", data, sizeof(data));
}

/* The loader's own image: PCI/SATA/HD(1, guid_one) and the file given. */
static void
own(const char *file)
{
	struct bytes path;
	struct bytes named;

	path.size = 0;
	node_pci(&path);
	node_sata(&path, 0);
	node_hd(&path, 1, 2048, guid_one, 2);
	node_end(&path);
	memcpy(own_path, path.data, path.size);
	named.size = 0;
	if (file != 0)
		node_file(&named, file);
	node_end(&named);
	memcpy(own_file, named.data, named.size);
	loaded_image.FilePath = own_file;
}

static void
world(void)
{
	variable_count = 0;
	write_count = 0;
	write_status = EFI_SUCCESS;
	device_path_fails = 0;
	memset(&loaded_image, 0, sizeof(loaded_image));
	loaded_image.DeviceHandle = &device_token;
	own("\\EFI\\zedBSD\\BOOTX64.EFI");
}

static void
find(void)
{
	memset(&entries, 0xa5, sizeof(entries));
	zbl_uefi_entries_find(&system_table, &image_token, &entries);
}

static void
expect_list(const uint16_t *numbers, unsigned count)
{
	unsigned index;

	check(entries.count == count, "the count");
	if (entries.count != count)
		return;
	for (index = 0; index < count; index++)
		check(entries.table[index].number == numbers[index], "the number in its place");
}

static void
expect_name(unsigned index, const char *name)
{
	check(index < entries.count && strcmp(entries.table[index].name, name) == 0, "the name");
	if (index < entries.count && strcmp(entries.table[index].name, name) != 0)
		printf("  wanted '%s' got '%s'\n", name, entries.table[index].name);
}

static void
expect_kind(unsigned index, const char *kind)
{
	check(index < entries.count && strcmp(entries.table[index].kind, kind) == 0, "the kind");
}

/* The cases. */

static void
test_order(void)
{
	static const uint16_t numbers[5] = { 3, 1, 3, 7, 2 };
	static const uint16_t wanted[3] = { 3, 1, 2 };
	struct bytes path;
	uint8_t three[3];
	static uint16_t many[520];
	unsigned index;

	case_name = "BootOrder's order, a number twice, a missing entry";
	world();
	apart_entry(1, "one");
	apart_entry(2, "two");
	apart_entry(3, "three");
	apart_entry(9, "not in BootOrder");
	short_path(&path, guid_two, "\\a.efi");
	order(numbers, 5);
	find();
	expect_list(wanted, 3);
	expect_name(0, "three");
	expect_name(1, "one");
	expect_name(2, "two");
	check(!entries.cut, "nothing was cut");

	case_name = "no BootOrder";
	world();
	entry(1, "one", &path);
	find();
	check(entries.count == 0, "none");

	case_name = "an empty BootOrder";
	variable_set("BootOrder", three, 0);
	find();
	check(entries.count == 0, "none");

	case_name = "a BootOrder of an odd size";
	three[0] = 1;
	three[1] = 0;
	three[2] = 1;
	variable_set("BootOrder", three, 3);
	find();
	check(entries.count == 0, "none");

	case_name = "513 numbers";
	for (index = 0; index < 513U; index++)
		many[index] = 1;
	order(many, 513);
	find();
	check(entries.count == 0, "none");

	case_name = "512 numbers";
	order(many, 512);
	find();
	check(entries.count == 1, "one");

	case_name = "no runtime services";
	system_table.RuntimeServices = 0;
	find();
	check(entries.count == 0, "none");
	system_table.RuntimeServices = &runtime_services;
}

static void
test_broken(void)
{
	static const uint16_t numbers[14] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
	static const uint16_t wanted[2] = { 1, 14 };
	static struct bytes option;
	static struct bytes path;
	uint16_t text[8];
	unsigned index;

	case_name = "broken options between good ones";
	world();
	apart_entry(1, "first");
	apart_entry(14, "last");
	short_path(&path, guid_two, "\\a.efi");
	wide("bad", text);

	/* 2: shorter than the header. */
	option_bytes(&option, 1, text, &path);
	entry_variable(2, option.data, 5);

	/* 3: the description has no NUL. */
	option.size = 0;
	put_le(option.data, 1, 4);
	put_le(option.data + 4, 4, 2);
	for (index = 6; index < 40; index += 2)
		put_le(option.data + index, 'x', 2);
	entry_variable(3, option.data, 40);

	/* 4: the path's length runs past the value. */
	option_bytes(&option, 1, text, &path);
	put_le(option.data + 4, path.size + 1U, 2);
	entry_variable(4, option.data, option.size);

	/* 5: a path of no bytes. */
	option_bytes(&option, 1, text, &path);
	put_le(option.data + 4, 0, 2);
	entry_variable(5, option.data, option.size);

	/* 6: a node of length 0, 7: a node of length 3, 8: a node past the path. */
	option_bytes(&option, 1, text, &path);
	put_le(option.data + 6 + 8 + 2, 0, 2);
	entry_variable(6, option.data, option.size);
	put_le(option.data + 6 + 8 + 2, 3, 2);
	entry_variable(7, option.data, option.size);
	put_le(option.data + 6 + 8 + 2, path.size + 1U, 2);
	entry_variable(8, option.data, option.size);

	/* 9: no end node. */
	option_bytes(&option, 1, text, &path);
	put_le(option.data + 4, path.size - 4U, 2);
	entry_variable(9, option.data, option.size);

	/* 10: only the end node. */
	{
		struct bytes end;

		end.size = 0;
		node_end(&end);
		entry_wide(10, 1, text, &end);
	}

	/* 11: larger than 4096 bytes. */
	option_bytes(&option, 1, text, &path);
	entry_variable(11, option.data, 4097);

	/* 12: the value ends before the description's NUL. */
	option_bytes(&option, 1, text, &path);
	entry_variable(12, option.data, 8);

	/* 13: no variable at all. */
	order(numbers, 14);
	find();
	expect_list(wanted, 2);
	expect_name(0, "first");
	expect_name(1, "last");

	case_name = "a path of two instances";
	world();
	{
		struct bytes two;

		two.size = 0;
		node_hd(&two, 1, 2048, guid_two, 2);
		node_file(&two, "\\a.efi");
		node(&two, 0x7f, 0x01, 0, 0);
		node_pci(&two);
		node_messaging(&two, 11);
		node_end(&two);
		entry(1, "two instances", &two);
	}
	order(numbers, 1);
	find();
	check(entries.count == 1, "the first instance counts");
	expect_kind(0, "");
}

static void
test_attributes(void)
{
	static const uint16_t numbers[5] = { 1, 2, 3, 4, 5 };
	static const uint16_t wanted[2] = { 1, 5 };
	uint16_t text[8];

	case_name = "attributes";
	world();
	wide("x", text);
	apart_wide(1, 0x00000001U, text);
	apart_wide(2, 0x00000000U, text);
	apart_wide(3, 0x00000009U, text);
	apart_wide(4, 0x00000101U, text);
	apart_wide(5, 0x00000003U, text);
	order(numbers, 5);
	find();
	expect_list(wanted, 2);
}

static void
test_names(void)
{
	static const uint16_t japanese[] = { 'W', 'i', 'n', 'd', 'o', 'w', 's', ' ', 0x30d6, 0x30fc, 0x30c8, 0 };
	static const uint16_t surrogates[] = { 'A', 0xd83d, 0xde00, 'B', 0 };
	static const uint16_t unreadable[] = { 0x8d77, 0x52d5, 0 };
	static const uint16_t empty[] = { 0 };
	static const uint16_t blank[] = { ' ', ' ', ' ', 0 };
	static const uint16_t padded[] = { ' ', ' ', 'O', 'S', ' ', ' ', 0 };
	static const uint16_t marks[] = { '-', '-', '-', 0 };
	static uint16_t long_name[200];
	static const uint16_t numbers[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	struct bytes path;
	char expected[128];
	unsigned index;

	case_name = "names";
	world();
	for (index = 0; index < 199U; index++)
		long_name[index] = 'a';
	long_name[199] = 0;
	apart_wide(1, 1, japanese);
	apart_wide(2, 1, surrogates);
	apart_wide(3, 1, unreadable);
	apart_wide(4, 1, empty);
	apart_wide(5, 1, blank);
	apart_wide(6, 1, padded);
	apart_wide(7, 1, marks);
	apart_wide(8, 1, long_name);
	order(numbers, 8);
	find();
	check(entries.count == 8, "all are offered");
	expect_name(0, "Windows ?");
	expect_name(1, "A?B");
	expect_name(2, "Boot entry 0003");
	expect_name(3, "Boot entry 0004");
	expect_name(4, "Boot entry 0005");
	expect_name(5, "OS");
	expect_name(6, "Boot entry 0007");
	memset(expected, 'a', 127);
	expected[127] = '\0';
	expect_name(7, expected);

	case_name = "a number in hex";
	world();
	apart_path(&path, 0x2aU);
	entry_wide(0x2aU, 1, empty, &path);
	{
		static const uint16_t one[1] = { 0x2a };

		order(one, 1);
	}
	find();
	expect_name(0, "Boot entry 002A");
}

static void
test_kinds(void)
{
	static const uint16_t numbers[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
	struct bytes path;

	case_name = "kinds";
	world();

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 23);
	node_hd(&path, 1, 2048, guid_two, 2);
	node_end(&path);
	entry(1, "nvme", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 5);
	node_messaging(&path, 11);
	node_end(&path);
	entry(2, "usb nic", &path);

	short_path(&path, guid_two, "\\a.efi");
	entry(3, "short", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 24);
	node_end(&path);
	entry(4, "uri", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 12);
	node_end(&path);
	entry(5, "ipv4", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 13);
	node_end(&path);
	entry(6, "ipv6", &path);

	path.size = 0;
	node_pci(&path);
	node_sata(&path, 1);
	node_end(&path);
	entry(7, "sata", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 5);
	node_end(&path);
	entry(8, "usb", &path);

	path.size = 0;
	node_pci(&path);
	node_messaging(&path, 26);
	node_end(&path);
	entry(9, "sd", &path);

	path.size = 0;
	node(&path, 1, 4, guid_two, 16);
	node_end(&path);
	entry(10, "vendor", &path);

	order(numbers, 10);
	find();
	check(entries.count == 10, "all are offered");
	expect_kind(0, "NVMe disk");
	expect_kind(1, "network");
	expect_kind(2, "");
	expect_kind(3, "network");
	expect_kind(4, "network");
	expect_kind(5, "network");
	expect_kind(6, "SATA disk");
	expect_kind(7, "USB disk");
	expect_kind(8, "SD card");
	expect_kind(9, "");
}

/* Reports whether a single entry of that path is offered. */
static int
offered(const struct bytes *path)
{
	static const uint16_t numbers[1] = { 1 };

	entry(1, "it", path);
	order(numbers, 1);
	find();
	return entries.count == 1;
}

static void
test_self(void)
{
	struct bytes path;
	static const uint8_t mbr[4] = { 1, 2, 3, 4 };

	case_name = "the number of the current boot";
	world();
	current(1);
	short_path(&path, guid_two, "\\other.efi");
	check(!offered(&path), "the current entry is left out");

	case_name = "another number than the current one";
	world();
	current(2);
	check(offered(&path), "offered");

	case_name = "short form of the same file";
	world();
	short_path(&path, guid_one, "\\EFI\\zedBSD\\BOOTX64.EFI");
	check(!offered(&path), "the same partition and file");

	case_name = "full form, other start and case";
	path.size = 0;
	node_pci(&path);
	node_sata(&path, 3);
	node_hd(&path, 1, 999999, guid_one, 2);
	node_file(&path, "/efi/zedbsd//bootx64.efi");
	node_end(&path);
	check(!offered(&path), "the same partition and file");

	case_name = "the same partition, another file (Windows)";
	short_path(&path, guid_one, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
	check(offered(&path), "offered");

	case_name = "another partition, the same file";
	short_path(&path, guid_two, "\\EFI\\zedBSD\\BOOTX64.EFI");
	check(offered(&path), "offered");

	case_name = "no file, own file is not the default";
	short_path(&path, guid_one, 0);
	check(offered(&path), "offered");

	case_name = "no file, own file is the default";
	own("\\EFI\\BOOT\\BOOTX64.EFI");
	check(!offered(&path), "left out");

	case_name = "a file in two nodes";
	own("\\EFI\\BOOT");
	{
		struct bytes named;

		named.size = 0;
		node_file(&named, "\\EFI\\");
		node_file(&named, "BOOT\\BOOTX64.EFI");
		node_end(&named);
		memcpy(own_file, named.data, named.size);
	}
	short_path(&path, guid_one, "\\EFI\\BOOT\\BOOTX64.EFI");
	check(!offered(&path), "left out");

	case_name = "the whole disk, own file is the default";
	world();
	own("\\EFI\\BOOT\\BOOTX64.EFI");
	path.size = 0;
	node_pci(&path);
	node_sata(&path, 0);
	node_end(&path);
	check(!offered(&path), "left out");

	case_name = "the whole disk, own file is another";
	own("\\EFI\\zedBSD\\BOOTX64.EFI");
	check(offered(&path), "offered");

	case_name = "another port's whole disk";
	own("\\EFI\\BOOT\\BOOTX64.EFI");
	path.size = 0;
	node_pci(&path);
	node_sata(&path, 1);
	node_end(&path);
	check(offered(&path), "offered");

	case_name = "a file without HD()";
	path.size = 0;
	node_pci(&path);
	node_sata(&path, 0);
	node_file(&path, "\\EFI\\BOOT\\BOOTX64.EFI");
	node_end(&path);
	check(offered(&path), "offered");

	case_name = "MBR";
	world();
	{
		struct bytes device;

		device.size = 0;
		node_pci(&device);
		node_sata(&device, 0);
		node_hd(&device, 2, 2048, mbr, 1);
		node_end(&device);
		memcpy(own_path, device.data, device.size);
	}
	path.size = 0;
	node_hd(&path, 2, 4096, mbr, 1);
	node_file(&path, "\\EFI\\zedBSD\\BOOTX64.EFI");
	node_end(&path);
	check(!offered(&path), "the same signature and partition");
	path.size = 0;
	node_hd(&path, 3, 2048, mbr, 1);
	node_file(&path, "\\EFI\\zedBSD\\BOOTX64.EFI");
	node_end(&path);
	check(offered(&path), "another partition of the same disk");

	case_name = "no BootCurrent";
	world();
	short_path(&path, guid_two, "\\other.efi");
	check(offered(&path), "offered");

	case_name = "the loaded image names no file";
	world();
	current(5);
	loaded_image.FilePath = 0;
	short_path(&path, guid_one, "\\EFI\\zedBSD\\BOOTX64.EFI");
	check(offered(&path), "only BootCurrent counts");
	current(1);
	check(!offered(&path), "BootCurrent still counts");

	case_name = "the loader's path cannot be read";
	world();
	device_path_fails = 1;
	check(offered(&path), "only BootCurrent counts");
}

static void
test_many(void)
{
	static uint16_t numbers[40];
	unsigned index;

	case_name = "32 entries";
	world();
	for (index = 0; index < 40U; index++) {
		numbers[index] = (uint16_t)(index + 1U);
		apart_entry(index + 1U, "many");
	}
	order(numbers, 32);
	find();
	check(entries.count == 32 && !entries.cut, "all of them, none cut");

	case_name = "33 entries";
	order(numbers, 33);
	find();
	check(entries.count == 32 && entries.cut, "the last is cut");
	check(entries.table[31].number == 32, "the first 32 are shown");

	case_name = "32 and a hidden one";
	{
		uint16_t text[8];

		wide("h", text);
		apart_wide(33, 9, text);
	}
	order(numbers, 33);
	find();
	check(entries.count == 32 && !entries.cut, "a hidden one does not count");
}

/* An entry of the name and the path with data of its own after the path. */
static void
data_entry(unsigned number, const char *description, const struct bytes *path, const char *data)
{
	static struct bytes option;
	uint16_t text[256];

	wide(description, text);
	option_bytes(&option, 1U, text, path);
	memcpy(option.data + option.size, data, strlen(data));
	option.size += strlen(data);
	entry_variable(number, option.data, option.size);
}

/* Reports the entries offered from two of them in that order. */
static void
find_two(const char *first, const struct bytes *first_path, const char *second, const struct bytes *second_path)
{
	static const uint16_t numbers[2] = { 1, 2 };

	world();
	entry(1, first, first_path);
	entry(2, second, second_path);
	order(numbers, 2);
	find();
}

static void
test_twice(void)
{
	static const uint16_t three[3] = { 1, 2, 3 };
	static const uint16_t second[1] = { 2 };
	static const uint16_t first[1] = { 1 };
	static const uint16_t both[2] = { 1, 2 };
	static const uint16_t moved[2] = { 3, 2 };
	static uint16_t numbers[34];
	struct bytes made;
	struct bytes own_made;
	struct bytes other;
	unsigned index;

	/* What a firmware makes: the whole device path and the default file in capitals. */
	made.size = 0;
	node_pci(&made);
	node_sata(&made, 0);
	node_hd(&made, 1, 2048, guid_two, 2);
	node_file(&made, "\\EFI\\BOOT\\BOOTX64.EFI");
	node_end(&made);
	short_path(&own_made, guid_two, "/efi/boot//bootx64.efi");

	case_name = "the firmware's nameless entry, then the named one";
	find_two("", &made, "zedBSD", &own_made);
	expect_list(second, 1);
	expect_name(0, "zedBSD");

	case_name = "the named one, then the nameless";
	find_two("zedBSD", &own_made, "", &made);
	expect_list(first, 1);
	expect_name(0, "zedBSD");

	case_name = "both named: the first";
	find_two("UEFI OS", &made, "zedBSD", &own_made);
	expect_list(first, 1);
	expect_name(0, "UEFI OS");

	case_name = "both nameless: the first";
	find_two("", &made, "", &own_made);
	expect_list(first, 1);
	expect_name(0, "Boot entry 0001");

	case_name = "a path without a file and the default file";
	short_path(&other, guid_two, 0);
	find_two("disk", &other, "zedBSD", &own_made);
	expect_list(first, 1);

	case_name = "another file of the partition";
	short_path(&other, guid_two, "\\EFI\\BOOT\\fallback.efi");
	find_two("a", &own_made, "b", &other);
	expect_list(both, 2);

	case_name = "the file on another partition";
	short_path(&other, guid_one, "\\other\\bootx64.efi");
	short_path(&own_made, guid_two, "\\other\\bootx64.efi");
	find_two("a", &own_made, "b", &other);
	expect_list(both, 2);

	case_name = "entries without a partition";
	other.size = 0;
	node_pci(&other);
	node_sata(&other, 1);
	node_end(&other);
	find_two("a", &other, "b", &other);
	expect_list(both, 2);

	short_path(&own_made, guid_two, "/efi/boot//bootx64.efi");

	case_name = "data on one side only: a firmware's mark beside an entry without";
	world();
	data_entry(1, "", &made, "vendor mark");
	entry(2, "zedBSD", &own_made);
	order(both, 2);
	find();
	expect_list(second, 1);

	case_name = "the same data on both";
	world();
	data_entry(1, "a", &made, "root=1");
	data_entry(2, "b", &own_made, "root=1");
	order(both, 2);
	find();
	expect_list(first, 1);

	case_name = "data on both that differ: two starts";
	world();
	data_entry(1, "a", &made, "root=1");
	data_entry(2, "b", &own_made, "root=2");
	order(both, 2);
	find();
	expect_list(both, 2);

	case_name = "a name takes the number's place in the list";
	world();
	short_path(&own_made, guid_two, "\\a.efi");
	entry(1, "", &own_made);
	apart_entry(2, "between");
	entry(3, "named", &own_made);
	order(three, 3);
	find();
	expect_list(moved, 2);
	expect_name(0, "named");

	case_name = "a second one of a full list";
	world();
	entry(1, "", &own_made);
	numbers[0] = 1;
	for (index = 1; index < 32U; index++) {
		apart_entry(index + 1U, "many");
		numbers[index] = (uint16_t)(index + 1U);
	}
	entry(40, "named", &own_made);
	numbers[32] = 40;
	order(numbers, 33);
	find();
	check(entries.count == 32 && !entries.cut, "it takes no room and cuts nothing");
	check(entries.table[0].number == 40, "the name takes the first place");
}

/* Adds the volume of a partition of the SATA disk on a port; 0 puts it on the disk itself. */
static void
volume(unsigned port, unsigned partition, const uint8_t *signature)
{
	struct bytes path;

	path.size = 0;
	node_pci(&path);
	node_sata(&path, port);
	if (partition != 0U)
		node_hd(&path, partition, 2048, signature, 2);
	node_end(&path);
	memcpy(volume_paths[volume_count], path.data, path.size);
	volume_count++;
}

static void
test_whole_disk(void)
{
	static const uint16_t first[1] = { 1 };
	static const uint16_t second[1] = { 2 };
	static const uint16_t both[2] = { 1, 2 };
	struct bytes disk;
	struct bytes installed;
	struct bytes other;

	disk.size = 0;
	node_pci(&disk);
	node_sata(&disk, 1);
	node_end(&disk);
	short_path(&installed, guid_two, "\\EFI\\BOOT\\BOOTX64.EFI");

	case_name = "a disk's entry beside the one of its only volume";
	volume_count = 0;
	volume(0, 1, guid_one);
	volume(1, 1, guid_two);
	find_two("zedBSD", &installed, "UEFI disk", &disk);
	expect_list(first, 1);
	expect_name(0, "zedBSD");

	case_name = "the disk's entry first: the partition's name is kept";
	find_two("UEFI disk", &disk, "zedBSD", &installed);
	expect_list(second, 1);
	expect_name(0, "zedBSD");

	case_name = "the disk's entry with a firmware's mark";
	world();
	entry(1, "zedBSD", &installed);
	data_entry(2, "UEFI disk", &disk, "vendor mark");
	order(both, 2);
	find();
	expect_list(first, 1);

	case_name = "the disk's entry alone keeps its name";
	world();
	entry(1, "UEFI disk", &disk);
	order(first, 1);
	find();
	expect_list(first, 1);
	expect_name(0, "UEFI disk");

	case_name = "another file of the disk's volume";
	short_path(&other, guid_two, "\\EFI\\other\\boot.efi");
	find_two("other", &other, "UEFI disk", &disk);
	expect_list(both, 2);

	case_name = "a disk with two volumes: which one starts is not known";
	volume(1, 2, guid_one);
	find_two("zedBSD", &installed, "UEFI disk", &disk);
	expect_list(both, 2);

	case_name = "a volume on another disk only";
	volume_count = 0;
	volume(0, 1, guid_two);
	find_two("zedBSD", &installed, "UEFI disk", &disk);
	expect_list(both, 2);

	case_name = "a volume on the disk itself";
	volume_count = 0;
	volume(1, 0, 0);
	find_two("zedBSD", &installed, "UEFI disk", &disk);
	expect_list(both, 2);

	case_name = "a volume below another device of the path";
	volume_count = 0;
	volume(1, 1, guid_two);
	disk.size = 0;
	node_pci(&disk);
	node_end(&disk);
	find_two("zedBSD", &installed, "UEFI disk", &disk);
	expect_list(both, 2);

	case_name = "whole disks";
	check(lists_held == 0U, "every list of volumes is released");
	check(write_count == 0U, "nothing is written");
	volume_count = 0;
}

static void
test_next(void)
{
	static const uint16_t numbers[2] = { 1, 2 };
	EFI_STATUS status;

	case_name = "reading writes nothing";
	world();
	current(0);
	apart_entry(1, "one");
	apart_entry(2, "two");
	order(numbers, 2);
	find();
	check(write_count == 0, "no variable was written");

	case_name = "BootNext";
	status = zbl_uefi_entry_next_set(&system_table, 0x0102U);
	check(status == EFI_SUCCESS, "it is taken");
	check(write_count == 1, "one variable was written");
	check(strcmp(writes[0].name, "BootNext") == 0, "its name");
	check(memcmp(&writes[0].vendor, &EFI_GLOBAL_VARIABLE_GUID, sizeof(EFI_GUID)) == 0, "the global GUID");
	check(writes[0].attributes == 7U, "its attributes");
	check(writes[0].size == 2U && writes[0].data[0] == 0x02U && writes[0].data[1] == 0x01U, "its two bytes");

	case_name = "a refused BootNext";
	write_count = 0;
	write_status = EFI_DEVICE_ERROR;
	status = zbl_uefi_entry_next_set(&system_table, 2);
	check(status == EFI_DEVICE_ERROR, "the failure is told");
	check(write_count == 1, "one try");

	case_name = "no runtime services";
	write_count = 0;
	system_table.RuntimeServices = 0;
	status = zbl_uefi_entry_next_set(&system_table, 2);
	check(EFI_ERROR(status), "refused");
	check(write_count == 0, "nothing was written");
	system_table.RuntimeServices = &runtime_services;
}

int
main(void)
{
	runtime_services.GetVariable = fake_get_variable;
	runtime_services.SetVariable = fake_set_variable;
	boot_services.HandleProtocol = fake_handle_protocol;
	boot_services.LocateHandleBuffer = fake_locate_handle_buffer;
	boot_services.FreePool = fake_free_pool;
	system_table.RuntimeServices = &runtime_services;
	system_table.BootServices = &boot_services;

	test_order();
	test_broken();
	test_attributes();
	test_names();
	test_kinds();
	test_self();
	test_many();
	test_twice();
	test_whole_disk();
	test_next();

	printf("%u checks, %u failed\n", checks_made, checks_failed);
	if (checks_failed != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
