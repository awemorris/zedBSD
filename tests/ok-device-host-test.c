/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot loader command line's names of disks and partitions
 * (bootloader/common/ok-device.c), linked as it is built.
 *
 * The device paths are written byte by byte as the firmware gives them, and
 * the names and the bytes of the partition types are worked out by hand from
 * the rules, not taken from what the code answers.
 *
 * tests/ok-device-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "bootloader/common/ok-device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a device path the test writes, and the random ones it writes. */
#define PATH_ROOM 1024U
#define RANDOM_PATHS 200000L
#define RANDOM_ROOM 96U

/* A device path as it is being written. */
struct device_path {
	uint8_t bytes[PATH_ROOM];
	size_t length;
};

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/* The disks of the names' test, which are too large for a stack. */
static struct zbl_ok_devices devices;

static void expect(int condition, const char *what);
static void path_start(struct device_path *path);
static void node(struct device_path *path, unsigned type, unsigned subtype, const uint8_t *payload, size_t length);
static void put32(uint8_t *bytes, uint32_t value);
static void put16(uint8_t *bytes, uint16_t value);
static void acpi(struct device_path *path, uint32_t hid, uint32_t uid);
static void pci(struct device_path *path, unsigned function, unsigned device);
static void nvme(struct device_path *path, uint32_t number);
static void usb(struct device_path *path, unsigned port);
static void lun(struct device_path *path, unsigned number);
static void sata(struct device_path *path, unsigned port);
static void atapi(struct device_path *path, unsigned channel, unsigned slave);
static void scsi(struct device_path *path, unsigned target, unsigned unit);
static void slot(struct device_path *path, unsigned subtype, unsigned number);
static void plain(struct device_path *path, unsigned type, unsigned subtype);
static void end(struct device_path *path);
static void partition(struct device_path *path);
static void expect_path(const struct device_path *path, const char *text, unsigned controller_length, uint32_t target, uint32_t unit, const char *what);
static void expect_refused(const uint8_t *bytes, size_t size, const char *what);
static void add_disk(unsigned index, const char *path, const uint32_t *numbers, unsigned count);
static void expect_place(const char *text, enum zbl_ok_place_result result, unsigned disk, unsigned partition_index, const char *file, const char *what);
static void expect_type(const uint8_t *bytes, enum zbl_ok_partition_type type, const char *text);
static void expect_mbr(unsigned mbr_type, const char *text);
static void expect_size(uint64_t size, const char *text);
static uint32_t random_next(uint32_t *state);
static void test_paths(void);
static void test_broken(void);
static void test_random(void);
static void test_places(void);
static void test_longest(void);
static void test_types(void);
static void test_sizes(void);

/*
 * Runs every check and says whether all of them passed.
 */
int
main(void)
{
	/* Checks the paths, the names, the kinds and the sizes. */
	test_paths();
	test_broken();
	test_random();
	test_places();
	test_longest();
	test_types();
	test_sizes();

	/* Reports the result. */
	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts a check and prints it when it failed. */
static void
expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	checks++;

	/* Reports a failed one. */
	if (!condition) {
		failures++;
		printf("failed: %s\n", what);
	}
}

/* Empties a path. */
static void
path_start(
	struct device_path *path)
{
	path->length = 0;
}

/* Appends one node: type, subtype, length with the header, and the payload. */
static void
node(
	struct device_path *path,
	unsigned type,
	unsigned subtype,
	const uint8_t *payload,
	size_t length)
{
	uint8_t *bytes;

	/* Writes the header. */
	bytes = path->bytes + path->length;
	bytes[0] = (uint8_t)type;
	bytes[1] = (uint8_t)subtype;
	put16(bytes + 2, (uint16_t)(length + 4U));

	/* Writes the payload, if any. */
	if (length != 0U)
		memcpy(bytes + 4, payload, length);
	path->length += length + 4U;
}

/* Writes four little endian bytes. */
static void
put32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Writes two little endian bytes. */
static void
put16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* The ACPI node of a host bridge: HID and UID. */
static void
acpi(
	struct device_path *path,
	uint32_t hid,
	uint32_t uid)
{
	uint8_t payload[8];

	put32(payload, hid);
	put32(payload + 4, uid);
	node(path, 2U, 1U, payload, sizeof(payload));
}

/* The PCI node: function, then device. */
static void
pci(
	struct device_path *path,
	unsigned function,
	unsigned device)
{
	uint8_t payload[2];

	payload[0] = (uint8_t)function;
	payload[1] = (uint8_t)device;
	node(path, 1U, 1U, payload, sizeof(payload));
}

/* The NVMe namespace node: the number and an 8 byte identifier. */
static void
nvme(
	struct device_path *path,
	uint32_t number)
{
	uint8_t payload[12];

	memset(payload, 0x11, sizeof(payload));
	put32(payload, number);
	node(path, 3U, 0x17U, payload, sizeof(payload));
}

/* The USB node: the port and the interface. */
static void
usb(
	struct device_path *path,
	unsigned port)
{
	uint8_t payload[2];

	payload[0] = (uint8_t)port;
	payload[1] = 0U;
	node(path, 3U, 5U, payload, sizeof(payload));
}

/* The logical unit node that follows a USB node. */
static void
lun(
	struct device_path *path,
	unsigned number)
{
	uint8_t payload[1];

	payload[0] = (uint8_t)number;
	node(path, 3U, 0x11U, payload, sizeof(payload));
}

/* The SATA node: the adapter's port, the multiplier and the unit. */
static void
sata(
	struct device_path *path,
	unsigned port)
{
	uint8_t payload[6];

	memset(payload, 0, sizeof(payload));
	put16(payload, (uint16_t)port);
	node(path, 3U, 0x12U, payload, sizeof(payload));
}

/* The ATAPI node: primary or secondary, master or slave, and the unit. */
static void
atapi(
	struct device_path *path,
	unsigned channel,
	unsigned slave)
{
	uint8_t payload[4];

	memset(payload, 0, sizeof(payload));
	payload[0] = (uint8_t)channel;
	payload[1] = (uint8_t)slave;
	node(path, 3U, 1U, payload, sizeof(payload));
}

/* The SCSI node: the target and the logical unit. */
static void
scsi(
	struct device_path *path,
	unsigned target,
	unsigned unit)
{
	uint8_t payload[4];

	put16(payload, (uint16_t)target);
	put16(payload + 2, (uint16_t)unit);
	node(path, 3U, 2U, payload, sizeof(payload));
}

/* The SD (0x1a) and eMMC (0x1d) nodes: the slot's number. */
static void
slot(
	struct device_path *path,
	unsigned subtype,
	unsigned number)
{
	uint8_t payload[1];

	payload[0] = (uint8_t)number;
	node(path, 3U, subtype, payload, sizeof(payload));
}

/* A node with no payload of interest. */
static void
plain(
	struct device_path *path,
	unsigned type,
	unsigned subtype)
{
	uint8_t payload[4];

	memset(payload, 0, sizeof(payload));
	node(path, type, subtype, payload, sizeof(payload));
}

/* The end node of a whole path. */
static void
end(
	struct device_path *path)
{
	node(path, 0x7fU, 0xffU, NULL, 0U);
}

/* The partition node, a hard drive media node. */
static void
partition(
	struct device_path *path)
{
	uint8_t payload[38];

	memset(payload, 0, sizeof(payload));
	node(path, 4U, 1U, payload, sizeof(payload));
}

/* Checks the name a path gives. */
static void
expect_path(
	const struct device_path *path,
	const char *text,
	unsigned controller_length,
	uint32_t target,
	uint32_t unit,
	const char *what)
{
	struct zbl_ok_disk_path made;
	uint8_t *copy;
	int named;
	int same;

	/* Reads it from memory of exactly its size, so that reading past it is seen. */
	copy = malloc(path->length);
	if (copy == NULL) {
		expect(0, "out of memory");
		return;
	}
	memcpy(copy, path->bytes, path->length);
	memset(&made, 0x5a, sizeof(made));
	named = zbl_ok_disk_path_make(copy, path->length, &made);
	free(copy);

	/* Compares everything it made. */
	expect(named == 1, what);
	same = strcmp(made.text, text);
	expect(same == 0, what);
	if (same != 0)
		printf("  path is \"%s\", expected \"%s\"\n", made.text, text);
	expect(made.controller_length == controller_length, what);
	if (made.controller_length != controller_length)
		printf("  controller length %u, expected %u (%s)\n", made.controller_length, controller_length, what);
	expect(made.target == target, what);
	expect(made.unit == unit, what);
}

/* Checks that a path is not named. */
static void
expect_refused(
	const uint8_t *bytes,
	size_t size,
	const char *what)
{
	struct zbl_ok_disk_path made;
	uint8_t *copy;
	int named;

	/* Reads it from memory of exactly its size. */
	copy = malloc(size + 1U);
	if (copy == NULL) {
		expect(0, "out of memory");
		return;
	}
	if (size != 0U)
		memcpy(copy, bytes, size);
	memset(&made, 0x5a, sizeof(made));
	named = zbl_ok_disk_path_make(copy, size, &made);
	free(copy);

	/* Nothing is named. */
	expect(named == 0, what);
	expect(made.text[0] == '\0', what);
}

/* Adds a disk and its partitions to the table of the names' test. */
static void
add_disk(
	unsigned index,
	const char *path,
	const uint32_t *numbers,
	unsigned count)
{
	struct zbl_ok_disk *disk;
	unsigned added;

	/* Writes the disk. */
	disk = &devices.disks[index];
	strcpy(disk->path.text, path);
	disk->partition_first = devices.partition_count;
	disk->partition_count = count;

	/* Writes its partitions. */
	for (added = 0; added < count; added++) {
		devices.partitions[devices.partition_count].number = numbers[added];
		devices.partition_count++;
	}

	devices.disk_count = index + 1U;
}

/* Checks what a text names. */
static void
expect_place(
	const char *text,
	enum zbl_ok_place_result result,
	unsigned disk,
	unsigned partition_index,
	const char *file,
	const char *what)
{
	struct zbl_ok_place place;
	enum zbl_ok_place_result read;
	char *copy;
	size_t length;

	/* Reads it from memory of exactly its size, with no NUL after it. */
	length = strlen(text);
	copy = malloc(length + 1U);
	if (copy == NULL) {
		expect(0, "out of memory");
		return;
	}
	memcpy(copy, text, length);
	copy[length] = 'X';
	memset(&place, 0x5a, sizeof(place));
	read = zbl_ok_place_read(&devices, copy, length, &place);

	/* Compares the result, and as much of the place as it sets. */
	expect(read == result, what);
	if (read != result)
		printf("  \"%s\" read as %d, expected %d\n", text, (int)read, (int)result);
	if (result == ZBL_OK_PLACE_OK || result == ZBL_OK_PLACE_NO_PARTITION)
		expect(place.disk == disk, what);
	if (result == ZBL_OK_PLACE_OK) {
		expect(place.partition == partition_index, what);
		if (place.partition != partition_index)
			printf("  \"%s\" partition %u, expected %u\n", text, place.partition, partition_index);
		if (file == NULL) {
			expect(place.file.length == 0U, what);
		} else {
			expect(place.file.length == strlen(file), what);
			if (place.file.length == strlen(file))
				expect(memcmp(place.file.bytes, file, place.file.length) == 0, what);
		}
	}
	free(copy);
}

/* Checks the kind of a GPT type and its word. */
static void
expect_type(
	const uint8_t *bytes,
	enum zbl_ok_partition_type type,
	const char *text)
{
	struct zbl_ok_partition found;
	char word[ZBL_OK_TYPE_TEXT_SIZE];
	enum zbl_ok_partition_type named;

	/* Reads the kind of the bytes. */
	named = zbl_ok_partition_type_of(bytes);
	expect(named == type, text);

	/* Writes its word. */
	memset(&found, 0, sizeof(found));
	found.type = named;
	memset(word, 0x5a, sizeof(word));
	zbl_ok_partition_type_text(&found, word);
	expect(strcmp(word, text) == 0, text);
}

/* Checks the word of an MBR partition type. */
static void
expect_mbr(
	unsigned mbr_type,
	const char *text)
{
	struct zbl_ok_partition found;
	char word[ZBL_OK_TYPE_TEXT_SIZE];

	/* Writes the word of the MBR number. */
	memset(&found, 0, sizeof(found));
	found.type = ZBL_OK_PARTITION_MBR;
	found.mbr_type = (uint8_t)mbr_type;
	memset(word, 0x5a, sizeof(word));
	zbl_ok_partition_type_text(&found, word);
	expect(strcmp(word, text) == 0, text);
}

/* Checks the word of a size. */
static void
expect_size(
	uint64_t size,
	const char *text)
{
	char word[ZBL_OK_SIZE_TEXT_SIZE];
	int same;

	/* Writes the size. */
	memset(word, 0x5a, sizeof(word));
	zbl_ok_size_text(size, word);
	same = strcmp(word, text);
	expect(same == 0, text);
	if (same != 0)
		printf("  size is \"%s\", expected \"%s\"\n", word, text);
}

/* Gives the next number of a fixed pseudo random sequence. */
static uint32_t
random_next(
	uint32_t *state)
{
	/* A linear congruential step; the high bits are the useful ones. */
	*state = *state * 1103515245U + 12345U;

	/* Succeeded: the upper bits of the state. */
	return *state >> 8;
}

/* Checks every row of the table of node names. */
static void
test_paths(void)
{
	static struct device_path path;

	/* NVMe: the controller, and the namespace's number as the unit. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1dU);
	pci(&path, 0U, 0U);
	nvme(&path, 1U);
	end(&path);
	expect_path(&path, "/pci@0/pci@1d/nvme@0/disk", 20U, 0U, 1U, "nvme");

	/* The same with a partition after it, and no end node. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1dU);
	pci(&path, 0U, 0U);
	nvme(&path, 1U);
	partition(&path);
	plain(&path, 4U, 4U);
	end(&path);
	expect_path(&path, "/pci@0/pci@1d/nvme@0/disk", 20U, 0U, 1U, "nvme with a partition");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1dU);
	pci(&path, 0U, 0U);
	nvme(&path, 1U);
	expect_path(&path, "/pci@0/pci@1d/nvme@0/disk", 20U, 0U, 1U, "nvme with no end node");

	/* A PCI Express bridge, a UID and a function. */
	path_start(&path);
	acpi(&path, 0x0a0841d0U, 1U);
	pci(&path, 4U, 0x1dU);
	nvme(&path, 2U);
	end(&path);
	expect_path(&path, "/pci@1/nvme@1d,4/disk@2", 16U, 0U, 2U, "nvme namespace 2");

	/* USB: the port, and the hub before it. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x14U);
	usb(&path, 0xdU);
	end(&path);
	expect_path(&path, "/pci@0/usb@14/storage@d/disk", 13U, 0xdU, 0U, "usb");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x14U);
	usb(&path, 3U);
	usb(&path, 0xdU);
	end(&path);
	expect_path(&path, "/pci@0/usb@14/hub@3/storage@d/disk", 19U, 0xdU, 0U, "usb behind a hub");

	/* The logical unit of a USB storage: 0 is not written. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x14U);
	usb(&path, 0xdU);
	lun(&path, 0U);
	end(&path);
	expect_path(&path, "/pci@0/usb@14/storage@d/disk", 13U, 0xdU, 0U, "usb unit 0");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x14U);
	usb(&path, 0xdU);
	lun(&path, 2U);
	end(&path);
	expect_path(&path, "/pci@0/usb@14/storage@d/disk@2", 13U, 0xdU, 2U, "usb unit 2");

	/* A logical unit not after USB is another node. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x14U);
	lun(&path, 1U);
	end(&path);
	expect_path(&path, "/pci@0/pci@14/node@3,11/disk", 23U, 0U, 0U, "unit not after usb");

	/* SATA: the port is the target. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 2U, 0x1fU);
	sata(&path, 1U);
	end(&path);
	expect_path(&path, "/pci@0/sata@1f,2/disk@1", 16U, 1U, 0U, "sata");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x17U);
	sata(&path, 0x10U);
	end(&path);
	expect_path(&path, "/pci@0/sata@17/disk@10", 14U, 0x10U, 0U, "sata port 16");

	/* ATAPI: channel times 2 plus the drive. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 1U, 0x1fU);
	atapi(&path, 1U, 1U);
	end(&path);
	expect_path(&path, "/pci@0/sata@1f,1/disk@3", 16U, 3U, 0U, "atapi");

	/* SCSI: target, and the unit when it is not 0. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 5U);
	scsi(&path, 0x102U, 0U);
	end(&path);
	expect_path(&path, "/pci@0/scsi@5/disk@102", 13U, 0x102U, 0U, "scsi");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 5U);
	scsi(&path, 3U, 4U);
	end(&path);
	expect_path(&path, "/pci@0/scsi@5/disk@3,4", 13U, 3U, 4U, "scsi unit");

	/* SD and eMMC: the slot's number. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1aU);
	slot(&path, 0x1aU, 0U);
	end(&path);
	expect_path(&path, "/pci@0/sdhci@1a/disk", 15U, 0U, 0U, "sd");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1aU);
	slot(&path, 0x1dU, 1U);
	end(&path);
	expect_path(&path, "/pci@0/sdhci@1a/disk@1", 15U, 1U, 0U, "emmc");

	/* A node of another kind, and ACPI of another device, get a disk after them. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 3U);
	plain(&path, 1U, 4U);
	end(&path);
	expect_path(&path, "/pci@0/pci@3/node@1,4/disk", 21U, 0U, 0U, "another node");
	path_start(&path);
	acpi(&path, 0x030441d0U, 0U);
	end(&path);
	expect_path(&path, "/node@2,1/disk", 9U, 0U, 0U, "another acpi device");
	path_start(&path);
	plain(&path, 3U, 0x0aU);
	end(&path);
	expect_path(&path, "/node@3,a/disk", 9U, 0U, 0U, "a hexadecimal subtype");

	/* A disk before another node: the target and unit go back to 0. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 4U);
	nvme(&path, 2U);
	plain(&path, 1U, 4U);
	end(&path);
	expect_path(&path, "/pci@0/nvme@4/disk@2/node@1,4/disk", 29U, 0U, 0U, "a node after the disk");

	/* Bridges in a chain are all pci. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	pci(&path, 0U, 0x1cU);
	pci(&path, 0U, 0U);
	end(&path);
	expect_path(&path, "/pci@0/pci@1c/pci@0/disk", 19U, 0U, 0U, "bridges");

	/* A large UID. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0xffffffffU);
	end(&path);
	expect_path(&path, "/pci@ffffffff/disk", 13U, 0U, 0U, "a large uid");
}

/* Checks paths that cannot be named, and the limits. */
static void
test_broken(void)
{
	static struct device_path path;
	struct zbl_ok_disk_path made;
	unsigned index;
	int named;

	/* Nothing at all, an end alone, and a partition alone. */
	path_start(&path);
	expect_refused(path.bytes, 0U, "size 0");
	end(&path);
	expect_refused(path.bytes, path.length, "an end alone");
	path_start(&path);
	partition(&path);
	end(&path);
	expect_refused(path.bytes, path.length, "a partition alone");

	/* A length of 0 or 3, and one longer than what is left. */
	path_start(&path);
	pci(&path, 0U, 1U);
	path.bytes[2] = 0U;
	expect_refused(path.bytes, path.length, "length 0");
	path.bytes[2] = 3U;
	expect_refused(path.bytes, path.length, "length 3");
	path.bytes[2] = (uint8_t)(path.length + 1U);
	expect_refused(path.bytes, path.length, "length past the end");

	/* A node too short for what is read from it. */
	path_start(&path);
	pci(&path, 0U, 1U);
	path.bytes[2] = 5U;
	expect_refused(path.bytes, 5U, "short pci");
	path_start(&path);
	nvme(&path, 1U);
	path.bytes[2] = 7U;
	expect_refused(path.bytes, 7U, "short nvme");
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	path.bytes[2] = 11U;
	expect_refused(path.bytes, 11U, "short acpi");
	path_start(&path);
	usb(&path, 1U);
	path.bytes[2] = 4U;
	expect_refused(path.bytes, 4U, "short usb");

	/* Bytes left after the last node without an end. */
	path_start(&path);
	pci(&path, 0U, 1U);
	path.bytes[path.length] = 1U;
	path.bytes[path.length + 1U] = 1U;
	path.bytes[path.length + 2U] = 6U;
	expect_refused(path.bytes, path.length + 1U, "one byte left");
	expect_refused(path.bytes, path.length + 3U, "three bytes left");

	/* 33 parts. */
	path_start(&path);
	for (index = 0; index < 33U; index++)
		plain(&path, 1U, 1U);
	end(&path);
	expect_refused(path.bytes, path.length, "33 parts");

	/* A text of 80 characters is made: 6 + 3 * 7 + 8 * 6 + 5. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	for (index = 0; index < 3U; index++)
		pci(&path, 0U, 0x1dU);
	for (index = 0; index < 8U; index++)
		pci(&path, 0U, 0U);
	end(&path);
	memset(&made, 0x5a, sizeof(made));
	named = zbl_ok_disk_path_make(path.bytes, path.length, &made);
	expect(named == 1, "80 characters");
	expect(strlen(made.text) == 80U, "80 characters long");

	/* A text of 81 characters is not: 6 + 4 * 7 + 7 * 6 + 5. */
	path_start(&path);
	acpi(&path, 0x0a0341d0U, 0U);
	for (index = 0; index < 4U; index++)
		pci(&path, 0U, 0x1dU);
	for (index = 0; index < 7U; index++)
		pci(&path, 0U, 0U);
	end(&path);
	expect_refused(path.bytes, path.length, "81 characters");
}

/* Reads many random paths from memory of exactly their size. */
static void
test_random(void)
{
	static const uint8_t kinds[][2] = {
		{ 2U, 1U }, { 1U, 1U }, { 3U, 0x17U }, { 3U, 5U }, { 3U, 0x11U }, { 3U, 0x12U },
		{ 3U, 1U }, { 3U, 2U }, { 3U, 0x1aU }, { 3U, 0x1dU }, { 4U, 1U }, { 0x7fU, 0xffU },
		{ 9U, 9U }
	};
	struct zbl_ok_disk_path made;
	uint32_t state;
	uint32_t value;
	uint8_t *bytes;
	size_t size;
	size_t position;
	size_t length;
	long count;
	long named;
	int sound;
	int answer;

	/* Starts from a fixed seed. */
	state = 7U;
	sound = 1;
	named = 0;

	/* Makes and reads one path after another. */
	for (count = 0; count < RANDOM_PATHS; count++) {
		size = random_next(&state) % RANDOM_ROOM;
		bytes = malloc(size + 1U);
		if (bytes == NULL) {
			sound = 0;
			break;
		}

		/* Fills it with any bytes, then lays nodes of the known kinds over them. */
		for (position = 0; position < size; position++)
			bytes[position] = (uint8_t)random_next(&state);
		position = 0;
		while (position + 4U <= size) {
			value = random_next(&state);
			if ((value & 0x1fU) == 0U)
				break;
			bytes[position] = kinds[value % 13U][0];
			bytes[position + 1U] = kinds[value % 13U][1];
			length = 4U + (random_next(&state) % 13U);
			bytes[position + 2U] = (uint8_t)length;
			bytes[position + 3U] = 0U;
			if ((value & 0x1e0U) == 0U)
				bytes[position + 2U] = (uint8_t)value;
			position += length;
		}

		/* Reads it and checks what came out. */
		answer = zbl_ok_disk_path_make(bytes, size, &made);
		if (answer != 0) {
			named++;
			if (strlen(made.text) >= ZBL_OK_PATH_SIZE ||
			    made.text[0] != '/' ||
			    made.controller_length > strlen(made.text) ||
			    strstr(made.text, "disk") == NULL)
				sound = 0;
		} else if (made.text[0] != '\0') {
			sound = 0;
		}
		free(bytes);
	}
	expect(sound, "random paths");
	expect(named > 1000, "some random paths are named");
}

/* Checks the names a person types. */
static void
test_places(void)
{
	static const uint32_t first[] = { 1U, 2U, 3U };
	static const uint32_t second[] = { 1U, 5U };
	static const uint32_t third[] = { 1U };
	unsigned none;

	/* Three disks: one with a comma in its path and one with no path. */
	memset(&devices, 0, sizeof(devices));
	add_disk(0U, "/pci@0/nvme@4/disk", first, 3U);
	add_disk(1U, "/pci@0/pci@1d,4/nvme@0/disk", second, 2U);
	add_disk(2U, "", third, 1U);
	none = ZBL_OK_PARTITION_MAX;

	/* The first disk, with no partition written. */
	expect_place("disk", ZBL_OK_PLACE_OK, 0U, none, NULL, "disk");
	expect_place("disk0", ZBL_OK_PLACE_OK, 0U, none, NULL, "disk0");

	/* A partition by its number. */
	expect_place("disk1:5", ZBL_OK_PLACE_OK, 1U, 4U, NULL, "disk1:5");
	expect_place("disk1:1", ZBL_OK_PLACE_OK, 1U, 3U, NULL, "disk1:1");
	expect_place("disk0:3", ZBL_OK_PLACE_OK, 0U, 2U, NULL, "disk0:3");
	expect_place("disk2:1", ZBL_OK_PLACE_OK, 2U, 5U, NULL, "disk2:1");

	/* A file after a comma, as written; none when it is empty. */
	expect_place("disk0:3,/boot/vmunix", ZBL_OK_PLACE_OK, 0U, 2U, "/boot/vmunix", "a file");
	expect_place("disk0:1,\\EFI\\zedbsd", ZBL_OK_PLACE_OK, 0U, 0U, "\\EFI\\zedbsd", "a file with backslashes");
	expect_place("disk0:1,vmunix-A", ZBL_OK_PLACE_OK, 0U, 0U, "vmunix-A", "a file name");
	expect_place("disk0:1,", ZBL_OK_PLACE_OK, 0U, 0U, NULL, "an empty file");
	expect_place("disk0:1,a,b", ZBL_OK_PLACE_OK, 0U, 0U, "a,b", "a comma in the file");
	expect_place("disk2,vmunix", ZBL_OK_PLACE_OK, 2U, none, "vmunix", "a file of a disk");

	/* A path, in either case, with and without a partition. */
	expect_place("/pci@0/nvme@4/disk:2", ZBL_OK_PLACE_OK, 0U, 1U, NULL, "a path");
	expect_place("/PCI@0/NVME@4/DISK:2", ZBL_OK_PLACE_OK, 0U, 1U, NULL, "a path in capitals");
	expect_place("/pci@0/nvme@4/disk", ZBL_OK_PLACE_OK, 0U, none, NULL, "a path alone");
	expect_place("/pci@0/pci@1d,4/nvme@0/disk:5,/boot", ZBL_OK_PLACE_OK, 1U, 4U, "/boot", "a path with a comma");
	expect_place("/pci@0/pci@1d,4/nvme@0/disk,vmunix", ZBL_OK_PLACE_OK, 1U, none, "vmunix", "a path and a file");

	/* A disk that is not there. */
	expect_place("disk9", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "disk9");
	expect_place("disk3", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "disk3");
	expect_place("disk9:x", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "a disk that is not there first");
	expect_place("disk99999999999", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "a very large disk");
	expect_place("disk4294967296", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "a disk number that would wrap");
	expect_place("/pci@0/nvme@5/disk", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "an unknown path");
	expect_place("/pci@0/nvme@4/diskx", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "a longer path");
	expect_place("/pci@0", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "a part of a path");

	/* A partition that is not there, or is not a number. */
	expect_place("disk0:9", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "no such number");
	expect_place("disk0:x", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "not a number");
	expect_place("disk0:", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "no number");
	expect_place("disk0:,a", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "no number before a file");
	expect_place("disk0:3x", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "a number with a letter");
	expect_place("disk0:12345678901", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "eleven digits");
	expect_place("disk0:4294967299", ZBL_OK_PLACE_NO_PARTITION, 0U, 0U, NULL, "a number that would wrap to 3");
	expect_place("disk1:2", ZBL_OK_PLACE_NO_PARTITION, 1U, 0U, NULL, "a gap in the numbers");
	expect_place("/pci@0/pci@1d,4/nvme@0/disk:9", ZBL_OK_PLACE_NO_PARTITION, 1U, 0U, NULL, "no number on a path");

	/* Not a name of a device: a file. */
	expect_place("vmunix", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "vmunix");
	expect_place("diskette", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "diskette");
	expect_place("disk0x", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "disk0x");
	expect_place("disk00", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "disk00");
	expect_place("disk01", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "disk01");
	expect_place("dis", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "dis");
	expect_place("", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "empty");
	expect_place("/boot/vmunix", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "a file path");
	expect_place("/vmunix", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "a file at the root");
	expect_place("/a/b@c", ZBL_OK_PLACE_NOT_A_DEVICE, 0U, 0U, NULL, "an at sign after the first part");

	/* With no disks, disk0 is not there. */
	devices.disk_count = 0U;
	expect_place("disk0", ZBL_OK_PLACE_NO_DISK, 0U, 0U, NULL, "no disks");
}

/* Checks that the longest known path wins. */
static void
test_longest(void)
{
	static const uint32_t numbers[] = { 1U };

	/* One disk's path is the start of another's. */
	memset(&devices, 0, sizeof(devices));
	add_disk(0U, "/pci@0/pci@1d", numbers, 1U);
	add_disk(1U, "/pci@0/pci@1d,4/nvme@0/disk", numbers, 1U);

	/* The long one is taken when all of it is written. */
	expect_place("/pci@0/pci@1d,4/nvme@0/disk:1", ZBL_OK_PLACE_OK, 1U, 1U, NULL, "the longer path");

	/* The short one is taken when only its own text is followed by a comma. */
	expect_place("/pci@0/pci@1d,4", ZBL_OK_PLACE_OK, 0U, ZBL_OK_PARTITION_MAX, "4", "the shorter path and a file");
}

/* Checks the names of the partition types. */
static void
test_types(void)
{
	static const uint8_t efi[16] = { 0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b };
	static const uint8_t ufs[16] = { 0xb6, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b };
	static const uint8_t swap[16] = { 0xb5, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b };
	static const uint8_t unassigned[16] = { 0xe2, 0xa3, 0xf6, 0x7e, 0x43, 0xf2, 0x5d, 0x44, 0xb7, 0x7a, 0xc3, 0x7c, 0xa9, 0x60, 0x54, 0x18 };
	static const uint8_t basic[16] = { 0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7 };
	static const uint8_t reserved[16] = { 0x16, 0xe3, 0xc9, 0xe3, 0x5c, 0x0b, 0xb8, 0x4d, 0x81, 0x7d, 0xf9, 0x2d, 0xf0, 0x02, 0x15, 0xae };
	static const uint8_t recovery[16] = { 0xa4, 0xbb, 0x94, 0xde, 0xd1, 0x06, 0x40, 0x4d, 0xa1, 0x6a, 0xbf, 0xd5, 0x01, 0x79, 0xd6, 0xac };
	static const uint8_t linux_fs[16] = { 0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4 };
	static const uint8_t linux_swap[16] = { 0x6d, 0xfd, 0x57, 0x06, 0xab, 0xa4, 0xc4, 0x43, 0x84, 0xe5, 0x09, 0x33, 0xc8, 0x4b, 0x4f, 0x4f };
	static const uint8_t freebsd[16] = { 0x9d, 0x6b, 0xbd, 0x83, 0x41, 0x7f, 0xdc, 0x11, 0xbe, 0x0b, 0x00, 0x15, 0x60, 0xb8, 0x4f, 0x0f };
	static const uint8_t apfs[16] = { 0xef, 0x57, 0x34, 0x7c, 0x00, 0x00, 0xaa, 0x11, 0xaa, 0x11, 0x00, 0x30, 0x65, 0x43, 0xec, 0xac };
	static const uint8_t zero[16];
	struct zbl_ok_partition found;
	char word[ZBL_OK_TYPE_TEXT_SIZE];
	uint8_t near[16];

	/* The GPT kinds in the order the disk holds their bytes. */
	expect_type(efi, ZBL_OK_PARTITION_EFI, "EFI System");
	expect_type(ufs, ZBL_OK_PARTITION_ZEDBSD_UFS, "zedBSD UFS");
	expect_type(swap, ZBL_OK_PARTITION_ZEDBSD_SWAP, "zedBSD swap");
	expect_type(basic, ZBL_OK_PARTITION_BASIC_DATA, "Basic data");
	expect_type(reserved, ZBL_OK_PARTITION_MS_RESERVED, "MS reserved");
	expect_type(recovery, ZBL_OK_PARTITION_RECOVERY, "Recovery");
	expect_type(linux_fs, ZBL_OK_PARTITION_LINUX, "Linux");
	expect_type(linux_swap, ZBL_OK_PARTITION_LINUX_SWAP, "Linux swap");
	expect_type(freebsd, ZBL_OK_PARTITION_FREEBSD, "FreeBSD");
	expect_type(apfs, ZBL_OK_PARTITION_APFS, "Apple APFS");
	expect_type(unassigned, ZBL_OK_PARTITION_OTHER, "other");
	expect_type(zero, ZBL_OK_PARTITION_OTHER, "other");

	/* One byte different is another kind. */
	memcpy(near, efi, sizeof(near));
	near[15] ^= 1U;
	expect_type(near, ZBL_OK_PARTITION_OTHER, "other");

	/* A kind not read is unknown. */
	memset(&found, 0, sizeof(found));
	found.type = ZBL_OK_PARTITION_UNKNOWN;
	zbl_ok_partition_type_text(&found, word);
	expect(strcmp(word, "unknown") == 0, "unknown");

	/* The MBR numbers. */
	expect_mbr(0xefU, "EFI System");
	expect_mbr(0x01U, "FAT");
	expect_mbr(0x04U, "FAT");
	expect_mbr(0x06U, "FAT");
	expect_mbr(0x0bU, "FAT");
	expect_mbr(0x0cU, "FAT");
	expect_mbr(0x0eU, "FAT");
	expect_mbr(0x83U, "MBR 83");
	expect_mbr(0x07U, "MBR 07");
	expect_mbr(0x00U, "MBR 00");
	expect_mbr(0xabU, "MBR ab");
}

/* Checks the words for sizes. */
static void
test_sizes(void)
{
	/* The examples. */
	expect_size(0U, "0 KB");
	expect_size(UINT64_C(536870912), "512 MB");
	expect_size(UINT64_C(1073741824), "1024 MB");
	expect_size(UINT64_C(17179869184), "16 GB");
	expect_size(UINT64_C(238) << 30, "238 GB");
	expect_size(UINT64_MAX, "16777216 TB");

	/* Rounding and the change of unit. */
	expect_size(511U, "0 KB");
	expect_size(512U, "1 KB");
	expect_size(UINT64_C(2047) * 1024U, "2047 KB");
	expect_size(UINT64_C(2047) * 1024U + 511U, "2047 KB");
	expect_size(UINT64_C(2047) * 1024U + 512U, "2 MB");
	expect_size(UINT64_C(2048) * 1024U, "2 MB");
	expect_size(UINT64_C(1) << 40, "1024 GB");
	expect_size(UINT64_C(2048) << 30, "2 TB");
	expect_size(UINT64_C(5000) << 40, "5000 TB");
}
