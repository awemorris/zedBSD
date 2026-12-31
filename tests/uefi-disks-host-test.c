/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the UEFI loader's table of the disks (bootloader/uefi/disks.c),
 * the model of a disk (disk-model.c) and the reading of a directory
 * (disk-directory.c), linked as they are built.
 *
 * A fake firmware holds the handles: block devices over memory, device paths,
 * DiskInfo and NVMe pass-thru protocols and FAT volumes.  Every boot service
 * the code must not use is left out, so that a call of it stops the test.
 * The GPT and MBR images are written here with a CRC of the test's own, and
 * the expected tables are worked out from the rules, not taken from what the
 * code answers.
 *
 * tests/uefi-disks-host-test.sh builds and runs it, with a UFS image as its
 * one argument.  The last line is "PASS" or "FAIL".
 */

#include "disks.h"
#include "disk-directory.h"
#include "disk-model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The handles the fake firmware has, and the room of a device path. */
#define FAKE_HANDLES 200U
#define FAKE_PATH_BYTES 256U

/* The entries of the fake FAT volume and of a directory of it. */
#define FAKE_NODES 32U
#define FAKE_CHILDREN 16U
#define FAKE_FILES 64U
#define FAKE_NAME_UNITS 260U

/* The bytes of a GPT header and the offsets of its fields. */
#define GPT_HEADER_BYTES 92U

/* The ways one copy of a GPT can be broken. */
enum breakage {
	BREAK_NONE = 0,
	BREAK_SIGNATURE,
	BREAK_HEADER_SMALL,
	BREAK_HEADER_LARGE,
	BREAK_HEADER_CRC,
	BREAK_MY_LBA,
	BREAK_ENTRY_SMALL,
	BREAK_ENTRY_ODD,
	BREAK_ENTRY_LARGE,
	BREAK_COUNT_ZERO,
	BREAK_COUNT_MANY,
	BREAK_TABLE_LARGE,
	BREAK_TABLE_LBA,
	BREAK_TABLE_PAST,
	BREAK_TABLE_CRC,
	BREAK_KINDS
};

/* One entry of the fake FAT volume. */
struct fake_node {
	CHAR16 name[FAKE_NAME_UNITS];
	int is_directory;
	uint64_t size;
	EFI_TIME time;
	struct fake_node *children[FAKE_CHILDREN];
	unsigned child_count;
};

/* One open file of the fake FAT volume. */
struct fake_file {
	EFI_FILE_PROTOCOL protocol;
	struct fake_handle *volume;
	struct fake_node *node;
	unsigned next;
	int used;
};

/* One handle of the fake firmware and what is installed on it. */
struct fake_handle {
	int has_block;
	EFI_BLOCK_IO_PROTOCOL block;
	EFI_BLOCK_IO_MEDIA media;
	int has_path;
	uint8_t path[FAKE_PATH_BYTES];
	size_t path_length;
	uint8_t *data;
	uint64_t data_bytes;
	uint64_t fail_lba[4];
	unsigned fail_count;
	int fail_all;
	unsigned reads;
	int gone;
	int has_info;
	EFI_DISK_INFO_PROTOCOL info;
	uint8_t info_data[512];
	UINT32 info_size;
	EFI_STATUS info_status;
	unsigned inquiries;
	unsigned identifies;
	int has_nvme;
	EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL nvme;
	uint8_t nvme_data[4096];
	UINT32 nvme_length;
	EFI_STATUS nvme_status;
	unsigned commands;
	int has_fs;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs;
	struct fake_node *top;
	EFI_STATUS open_volume_status;
	EFI_STATUS open_status;
	int fail_read_at;
	int endless;
	CHAR16 endless_name[2];
};

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/* The handles, and the order the firmware lists them in. */
static struct fake_handle handles[FAKE_HANDLES];
static struct fake_handle *listed[FAKE_HANDLES];
static unsigned handle_count;
static int reversed;

/* What the firmware lent and got back, and what must not happen. */
static unsigned pools_live;
static unsigned pages_live;
static unsigned writes;
static int fail_locate;
static int fail_pages;

/* The FAT volume and its open files. */
static struct fake_node nodes[FAKE_NODES];
static unsigned node_count;
static struct fake_file files[FAKE_FILES];
static unsigned opens;
static unsigned closes;

/* The boot services the code is given. */
static EFI_BOOT_SERVICES boot;

/* The tables the code fills. */
static struct zbl_uefi_disks disks;
static struct zbl_uefi_disks disks_other;

/* The UFS image the directory is read from. */
static uint8_t *ufs_image;
static uint64_t ufs_bytes;

static void expect(int condition, const char *what);
static void firmware_reset(void);
static struct fake_handle *handle_add(void);
static struct fake_handle *disk_add(uint32_t block_size, uint64_t blocks);
static struct fake_handle *partition_add(const struct fake_handle *disk, uint32_t number, uint64_t start, uint64_t size, const uint8_t signature[16], int gpt);
static void node_add(struct fake_handle *handle, unsigned type, unsigned subtype, const uint8_t *payload, size_t length);
static void path_end(struct fake_handle *handle);
static void path_acpi(struct fake_handle *handle);
static void path_pci(struct fake_handle *handle, unsigned device);
static void path_nvme(struct fake_handle *handle, uint32_t number);
static void path_sata(struct fake_handle *handle, unsigned port, unsigned multiplier);
static void path_usb(struct fake_handle *handle, unsigned port);
static void path_copy(struct fake_handle *handle, const struct fake_handle *disk);
static void put16(uint8_t *bytes, uint16_t value);
static void put32(uint8_t *bytes, uint32_t value);
static void put64(uint8_t *bytes, uint64_t value);
static uint64_t get64(const uint8_t *bytes);
static uint32_t get32(const uint8_t *bytes);
static uint32_t crc32_of(const uint8_t *bytes, size_t size);
static void gpt_write(struct fake_handle *disk, const char *prefix);
static void gpt_copy_write(struct fake_handle *disk, uint64_t header_lba, uint64_t table_lba, const char *prefix, uint32_t entries);
static void gpt_break(struct fake_handle *disk, uint64_t header_lba, enum breakage kind);
static void gpt_reseal(struct fake_handle *disk, uint64_t header_lba);
static void signature_of(uint32_t number, uint8_t signature[16]);
static void find(const struct fake_handle *own);
static void balanced(const char *what);
static void expect_disk(unsigned index, const struct fake_handle *disk, const char *what);
static void expect_partition(unsigned index, uint32_t number, enum zbl_ok_partition_type type, const char *uuid, const char *label, const char *what);
static struct fake_handle *gpt_disk(uint32_t block_size);
static void test_order(void);
static void test_prefix_order(void);
static void test_unusable(void);
static void test_many_disks(void);
static void test_partitions(void);
static void test_many_partitions(void);
static void test_two_disks(void);
static void test_gpt_broken(void);
static void test_gpt_reads(void);
static void test_gpt_refusals(void);
static void test_mbr(void);
static void test_labels(void);
static void test_duplicates(void);
static void test_nvme_model(void);
static void test_disk_info_model(void);
static void test_ufs(const char *image);
static void test_fat(void);
static void test_no_file_system(void);
static void ufs_partition(struct fake_handle *handle);
static uint64_t ufs_inode_offset(uint32_t number);
static uint32_t ufs_number(struct fake_handle *handle, const char *directory, const char *name);
static struct zbl_ok_text text_of(const char *text);
static enum zbl_uefi_directory_result directory_open(struct fake_handle *handle, const char *path, struct zbl_uefi_directory *directory);
static int directory_find(struct fake_handle *handle, const char *path, const char *name, struct zbl_uefi_directory_item *found, unsigned *count);
static struct fake_node *fat_node(struct fake_node *parent, const char *name, int is_directory, uint64_t size);
static struct fake_handle *fat_handle(void);
static struct fake_file *fat_open_node(struct fake_handle *volume, struct fake_node *node);

static EFI_STATUS EFIAPI fake_locate(int search, const EFI_GUID *guid, void *key, UINTN *count, EFI_HANDLE **buffer);
static EFI_STATUS EFIAPI fake_handle_protocol(EFI_HANDLE handle, const EFI_GUID *guid, void **interface);
static EFI_STATUS EFIAPI fake_allocate_pages(int type, int memory, UINTN pages, EFI_PHYSICAL_ADDRESS *address);
static EFI_STATUS EFIAPI fake_free_pages(EFI_PHYSICAL_ADDRESS address, UINTN pages);
static EFI_STATUS EFIAPI fake_allocate_pool(int memory, UINTN size, void **buffer);
static EFI_STATUS EFIAPI fake_free_pool(void *buffer);
static EFI_STATUS EFIAPI fake_read_blocks(struct efi_block_io_protocol *block, UINT32 media, UINT64 lba, UINTN size, void *buffer);
static void fake_write(void);
static EFI_STATUS EFIAPI fake_inquiry(EFI_DISK_INFO_PROTOCOL *info, void *data, UINT32 *size);
static EFI_STATUS EFIAPI fake_identify(EFI_DISK_INFO_PROTOCOL *info, void *data, UINT32 *size);
static EFI_STATUS EFIAPI fake_pass_thru(EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *self, UINT32 namespace_id, EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET *packet, void *event);
static EFI_STATUS EFIAPI fake_open_volume(void *self, EFI_FILE_PROTOCOL **root);
static EFI_STATUS EFIAPI fake_file_open(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **file, const CHAR16 *path, UINT64 mode, UINT64 attributes);
static EFI_STATUS EFIAPI fake_file_close(EFI_FILE_PROTOCOL *self);
static EFI_STATUS EFIAPI fake_file_read(EFI_FILE_PROTOCOL *self, UINTN *size, void *buffer);
static EFI_STATUS EFIAPI fake_file_get_info(EFI_FILE_PROTOCOL *self, const EFI_GUID *guid, UINTN *size, void *buffer);
static UINTN fat_info(const struct fake_node *node, void *buffer);

/*
 * Runs every check and says whether all of them passed.
 */
int
main(
	int argc,
	char **argv)
{
	uint8_t check[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };

	/* Needs the image of the UFS volume. */
	if (argc != 2) {
		printf("usage: test IMAGE\nFAIL\n");
		return 1;
	}

	/* The test's own CRC gives the published check value. */
	expect(crc32_of(check, sizeof(check)) == 0xcbf43926U, "the CRC of the test");

	/* Checks the table, then the model, then the directories. */
	test_order();
	test_prefix_order();
	test_unusable();
	test_many_disks();
	test_partitions();
	test_many_partitions();
	test_two_disks();
	test_gpt_broken();
	test_gpt_reads();
	test_gpt_refusals();
	test_mbr();
	test_labels();
	test_duplicates();
	test_nvme_model();
	test_disk_info_model();
	test_ufs(argv[1]);
	test_fat();
	test_no_file_system();

	/* Nothing was written to any disk. */
	expect(writes == 0U, "no write or reset was called");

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

/* Gives the code an empty firmware. */
static void
firmware_reset(void)
{
	unsigned index;

	/* Gives back the disks' memory and forgets every handle. */
	for (index = 0; index < handle_count; index++) {
		if (handles[index].data != ufs_image)
			free(handles[index].data);
	}
	memset(handles, 0, sizeof(handles));
	memset(nodes, 0, sizeof(nodes));
	memset(files, 0, sizeof(files));
	handle_count = 0;
	node_count = 0;
	reversed = 0;
	fail_locate = 0;
	fail_pages = 0;
	pools_live = 0;
	pages_live = 0;
	opens = 0;
	closes = 0;

	/* Only the services the code may use are there. */
	memset(&boot, 0, sizeof(boot));
	boot.LocateHandleBuffer = fake_locate;
	boot.HandleProtocol = fake_handle_protocol;
	boot.AllocatePages = fake_allocate_pages;
	boot.FreePages = fake_free_pages;
	boot.AllocatePool = fake_allocate_pool;
	boot.FreePool = fake_free_pool;
}

/* A new handle with nothing on it. */
static struct fake_handle *
handle_add(void)
{
	struct fake_handle *handle;

	/* Takes the next place. */
	handle = &handles[handle_count];
	handle_count++;
	handle->info_status = EFI_SUCCESS;
	handle->nvme_status = EFI_SUCCESS;
	handle->open_volume_status = EFI_SUCCESS;
	handle->open_status = EFI_SUCCESS;
	handle->fail_read_at = -1;

	/* Succeeded: the handle. */
	return handle;
}

/* A new block device that is a whole disk, its memory empty. */
static struct fake_handle *
disk_add(
	uint32_t block_size,
	uint64_t blocks)
{
	struct fake_handle *handle;

	/* The media of a disk that is there. */
	handle = handle_add();
	handle->has_block = 1;
	handle->block.Media = &handle->media;
	handle->block.ReadBlocks = fake_read_blocks;
	handle->block.Reset = (void *)fake_write;
	handle->block.WriteBlocks = (void *)fake_write;
	handle->block.FlushBlocks = (void *)fake_write;
	handle->media.MediaId = 7U + handle_count;
	handle->media.MediaPresent = 1;
	handle->media.BlockSize = block_size;
	handle->media.IoAlign = 8U;
	handle->media.LastBlock = blocks - 1U;
	handle->data_bytes = blocks * block_size;
	handle->data = calloc(1U, (size_t)handle->data_bytes);
	expect(handle->data != 0, "memory of a disk");
	handle->has_path = 1;

	/* Succeeded: the disk. */
	return handle;
}

/* A new partition handle of a disk, with the disk's path and an HD node. */
static struct fake_handle *
partition_add(
	const struct fake_handle *disk,
	uint32_t number,
	uint64_t start,
	uint64_t size,
	const uint8_t signature[16],
	int gpt)
{
	struct fake_handle *handle;
	uint8_t payload[38];

	/* A partition is a logical block device; its own blocks are not read by the table. */
	handle = handle_add();
	handle->has_block = 1;
	handle->block.Media = &handle->media;
	handle->block.ReadBlocks = fake_read_blocks;
	handle->block.Reset = (void *)fake_write;
	handle->block.WriteBlocks = (void *)fake_write;
	handle->block.FlushBlocks = (void *)fake_write;
	handle->media.MediaPresent = 1;
	handle->media.LogicalPartition = 1;
	handle->media.BlockSize = disk->media.BlockSize;
	handle->media.LastBlock = 0;
	handle->has_path = 1;

	/* The disk's nodes, the HD node and the end. */
	path_copy(handle, disk);
	memset(payload, 0, sizeof(payload));
	put32(payload, number);
	put64(payload + 4, start);
	put64(payload + 12, size);
	memcpy(payload + 20, signature, 16U);
	if (gpt) {
		payload[36] = 2U;
		payload[37] = 2U;
	} else {
		payload[36] = 1U;
		payload[37] = 1U;
	}
	node_add(handle, 4U, 1U, payload, sizeof(payload));
	path_end(handle);

	/* Succeeded: the partition. */
	return handle;
}

/* Adds one node to a handle's path. */
static void
node_add(
	struct fake_handle *handle,
	unsigned type,
	unsigned subtype,
	const uint8_t *payload,
	size_t length)
{
	uint8_t *node;

	/* The header holds the whole length, little endian. */
	node = handle->path + handle->path_length;
	node[0] = (uint8_t)type;
	node[1] = (uint8_t)subtype;
	put16(node + 2, (uint16_t)(4U + length));
	if (length != 0U)
		memcpy(node + 4, payload, length);
	handle->path_length += 4U + length;
}

/* Ends a handle's path. */
static void
path_end(
	struct fake_handle *handle)
{
	node_add(handle, 0x7fU, 0xffU, 0, 0);
}

/* The PCI Express host bridge. */
static void
path_acpi(
	struct fake_handle *handle)
{
	uint8_t payload[8];

	put32(payload, 0x0a0841d0U);
	put32(payload + 4, 0);
	node_add(handle, 2U, 1U, payload, sizeof(payload));
}

/* A PCI device, function 0. */
static void
path_pci(
	struct fake_handle *handle,
	unsigned device)
{
	uint8_t payload[2];

	payload[0] = 0;
	payload[1] = (uint8_t)device;
	node_add(handle, 1U, 1U, payload, sizeof(payload));
}

/* An NVMe namespace. */
static void
path_nvme(
	struct fake_handle *handle,
	uint32_t number)
{
	uint8_t payload[12];

	memset(payload, 0, sizeof(payload));
	put32(payload, number);
	node_add(handle, 3U, 0x17U, payload, sizeof(payload));
}

/* A SATA disk. */
static void
path_sata(
	struct fake_handle *handle,
	unsigned port,
	unsigned multiplier)
{
	uint8_t payload[6];

	memset(payload, 0, sizeof(payload));
	put16(payload, (uint16_t)port);
	put16(payload + 2, (uint16_t)multiplier);
	node_add(handle, 3U, 0x12U, payload, sizeof(payload));
}

/* A USB port. */
static void
path_usb(
	struct fake_handle *handle,
	unsigned port)
{
	uint8_t payload[2];

	payload[0] = (uint8_t)port;
	payload[1] = 0;
	node_add(handle, 3U, 0x05U, payload, sizeof(payload));
}

/* Copies a disk's nodes, without its end. */
static void
path_copy(
	struct fake_handle *handle,
	const struct fake_handle *disk)
{
	handle->path_length = disk->path_length - 4U;
	memcpy(handle->path, disk->path, handle->path_length);
}

static void
put16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

static void
put32(
	uint8_t *bytes,
	uint32_t value)
{
	put16(bytes, (uint16_t)value);
	put16(bytes + 2, (uint16_t)(value >> 16));
}

static void
put64(
	uint8_t *bytes,
	uint64_t value)
{
	put32(bytes, (uint32_t)value);
	put32(bytes + 4, (uint32_t)(value >> 32));
}

static uint32_t
get32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint64_t
get64(
	const uint8_t *bytes)
{
	return (uint64_t)get32(bytes) | (uint64_t)get32(bytes + 4) << 32;
}

/* The CRC-32 of the GPT, one bit at a time. */
static uint32_t
crc32_of(
	const uint8_t *bytes,
	size_t size)
{
	uint32_t crc;
	size_t index;
	int bit;

	crc = 0xffffffffU;
	for (index = 0; index < size; index++) {
		crc ^= bytes[index];
		for (bit = 0; bit < 8; bit++) {
			if (crc & 1U)
				crc = (crc >> 1) ^ 0xedb88320U;
			else
				crc >>= 1;
		}
	}
	return ~crc;
}

/* The unique GUID of a partition's number: bytes that are all different. */
static void
signature_of(
	uint32_t number,
	uint8_t signature[16])
{
	unsigned index;

	for (index = 0; index < 16U; index++)
		signature[index] = (uint8_t)(index * 0x11U + number - 1U);
}

/* Writes both copies of a GPT of two partitions, the labels of the backup marked "B-". */
static void
gpt_write(
	struct fake_handle *disk,
	const char *prefix)
{
	uint64_t last;
	uint64_t table_blocks;
	char backup[40];

	last = disk->media.LastBlock;
	table_blocks = (128U * 128U + disk->media.BlockSize - 1U) / disk->media.BlockSize;
	snprintf(backup, sizeof(backup), "B-%s", prefix);
	gpt_copy_write(disk, 1U, 2U, prefix, 128U);
	gpt_copy_write(disk, last, last - table_blocks, backup, 128U);
}

/*
 * Writes one copy: partition 1 is the EFI system partition labelled
 * prefix+"one", partition 2 a zedBSD UFS labelled prefix+"two".
 */
static void
gpt_copy_write(
	struct fake_handle *disk,
	uint64_t header_lba,
	uint64_t table_lba,
	const char *prefix,
	uint32_t entries)
{
	static const uint8_t types[2][16] = {
		{ 0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b },
		{ 0xb6, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b }
	};
	static const char *const names[2] = { "one", "two" };
	uint8_t *header;
	uint8_t *table;
	uint8_t *entry;
	char label[64];
	uint32_t block;
	unsigned number;
	size_t index;

	block = disk->media.BlockSize;
	table = disk->data + table_lba * block;
	for (number = 1; number <= 2U; number++) {
		entry = table + (number - 1U) * 128U;
		memcpy(entry, types[number - 1U], 16U);
		signature_of(number, entry + 16);
		put64(entry + 32, 2048U * number);
		put64(entry + 40, 2048U * number + 99U);
		snprintf(label, sizeof(label), "%s%s", prefix, names[number - 1U]);
		for (index = 0; index < strlen(label) && index < 36U; index++)
			put16(entry + 56 + 2 * index, (uint16_t)label[index]);
	}

	header = disk->data + header_lba * block;
	memcpy(header, "EFI PART", 8U);
	put32(header + 8, 0x00010000U);
	put32(header + 12, GPT_HEADER_BYTES);
	put32(header + 16, 0);
	put64(header + 24, header_lba);
	put64(header + 32, header_lba == 1U ? disk->media.LastBlock : 1U);
	put64(header + 40, 34U);
	put64(header + 48, disk->media.LastBlock - 34U);
	memset(header + 56, 0xab, 16U);
	put64(header + 72, table_lba);
	put32(header + 80, entries);
	put32(header + 84, 128U);
	put32(header + 88, crc32_of(table, (size_t)entries * 128U));
	put32(header + 16, crc32_of(header, GPT_HEADER_BYTES));
}

/* Breaks one copy in one way, keeping the CRCs right for the rest. */
static void
gpt_break(
	struct fake_handle *disk,
	uint64_t header_lba,
	enum breakage kind)
{
	uint8_t *header;
	uint8_t *table;
	uint32_t block;
	uint32_t size;
	uint32_t entries;
	uint32_t entry_size;
	uint64_t table_lba;
	uint32_t header_size;
	uint64_t table_bytes;

	block = disk->media.BlockSize;
	header = disk->data + header_lba * block;
	table_lba = get64(header + 72);
	table = disk->data + table_lba * block;
	header_size = GPT_HEADER_BYTES;
	entries = get32(header + 80);
	entry_size = get32(header + 84);
	size = (uint32_t)disk->media.LastBlock;

	switch (kind) {
	case BREAK_NONE:
	case BREAK_KINDS:
		return;
	case BREAK_SIGNATURE:
		header[0] = 'X';
		break;
	case BREAK_HEADER_SMALL:
		header_size = 91U;
		put32(header + 12, header_size);
		break;
	case BREAK_HEADER_LARGE:
		header_size = block;
		put32(header + 12, block + 1U);
		break;
	case BREAK_HEADER_CRC:
		header[60] ^= 1U;
		return;
	case BREAK_MY_LBA:
		put64(header + 24, 5U);
		break;
	case BREAK_ENTRY_SMALL:
		entry_size = 64U;
		break;
	case BREAK_ENTRY_ODD:
		entry_size = 192U;
		break;
	case BREAK_ENTRY_LARGE:
		entry_size = 8192U;
		entries = 4U;
		break;
	case BREAK_COUNT_ZERO:
		entries = 0;
		break;
	case BREAK_COUNT_MANY:
		entries = 1025U;
		break;
	case BREAK_TABLE_LARGE:
		entries = 1024U;
		entry_size = 256U;
		break;
	case BREAK_TABLE_LBA:
		put64(header + 72, 1U);
		break;
	case BREAK_TABLE_PAST:
		put64(header + 72, (uint64_t)size);
		break;
	case BREAK_TABLE_CRC:
		table[0] ^= 0x40U;
		return;
	}
	put32(header + 80, entries);
	put32(header + 84, entry_size);

	/* The table's CRC over what the header says now, when it is all in the disk. */
	table_bytes = (uint64_t)entries * entry_size;
	if (table_lba * block + table_bytes <= disk->data_bytes)
		put32(header + 88, crc32_of(table, (size_t)table_bytes));
	put32(header + 16, 0);
	put32(header + 16, crc32_of(header, header_size));
}

/* Writes the CRCs of one copy again, over the table of 128 entries. */
static void
gpt_reseal(
	struct fake_handle *disk,
	uint64_t header_lba)
{
	uint8_t *header;
	uint8_t *table;

	header = disk->data + header_lba * disk->media.BlockSize;
	table = disk->data + get64(header + 72) * disk->media.BlockSize;
	put32(header + 88, crc32_of(table, 128U * 128U));
	put32(header + 16, 0);
	put32(header + 16, crc32_of(header, GPT_HEADER_BYTES));
}

/* Reads the table, with the loader's partition or none. */
static void
find(
	const struct fake_handle *own)
{
	struct zbl_uefi_partition_path view;
	unsigned index;
	enum zbl_uefi_device_path_result parsed;

	/* The firmware lists the handles in order, or backwards. */
	for (index = 0; index < handle_count; index++) {
		if (reversed)
			listed[index] = &handles[handle_count - 1U - index];
		else
			listed[index] = &handles[index];
	}

	memset(&disks, 0xa5, sizeof(disks));
	if (own == 0) {
		zbl_uefi_disks_find(&boot, 0, &disks);
		return;
	}
	parsed = zbl_uefi_partition_path_parse(own->path, ZBL_UEFI_DEVICE_PATH_MAX_BYTES, &view);
	expect(parsed == ZBL_UEFI_DEVICE_PATH_OK, "the loader's partition parses");
	zbl_uefi_disks_find(&boot, &view, &disks);
}

/* Everything lent was given back. */
static void
balanced(
	const char *what)
{
	expect(pools_live == 0U && pages_live == 0U, what);
}

/* A disk of the table is a handle of the fake firmware. */
static void
expect_disk(
	unsigned index,
	const struct fake_handle *disk,
	const char *what)
{
	expect(index < disks.devices.disk_count && disks.disk_handles[index] == (EFI_HANDLE)disk, what);
}

/* One partition of the table. */
static void
expect_partition(
	unsigned index,
	uint32_t number,
	enum zbl_ok_partition_type type,
	const char *uuid,
	const char *label,
	const char *what)
{
	const struct zbl_ok_partition *partition;
	int right;

	/* The place must be in the table. */
	expect(index < disks.devices.partition_count, what);
	if (index >= disks.devices.partition_count)
		return;

	partition = &disks.devices.partitions[index];
	right = partition->number == number && partition->type == type &&
	    strcmp(partition->uuid, uuid) == 0 && strcmp(partition->label, label) == 0;
	expect(right, what);
	if (!right) {
		printf("  %s: %u %u \"%s\" \"%s\"\n", what, (unsigned)partition->number,
		    (unsigned)partition->type, partition->uuid, partition->label);
	}
}

/* The uuid text of the signature of partitions 1 and 2, as the first three fields are little endian. */
#define UUID_ONE "33221100-5544-7766-8899-aabbccddeeff"
#define UUID_TWO "34231201-5645-7867-899a-abbccddeef00"

/* A NVMe disk with a GPT of two partitions, and their handles. */
static struct fake_handle *
gpt_disk(
	uint32_t block_size)
{
	struct fake_handle *disk;
	uint8_t signature[16];

	disk = disk_add(block_size, 4096U);
	path_acpi(disk);
	path_pci(disk, 0x1dU);
	path_nvme(disk, 1U);
	path_end(disk);
	gpt_write(disk, "");
	signature_of(1U, signature);
	(void)partition_add(disk, 1U, 2048U, 100U, signature, 1);
	signature_of(2U, signature);
	(void)partition_add(disk, 2U, 4096U, 100U, signature, 1);

	/* Succeeded: the disk. */
	return disk;
}

/* The loader's disk first, the others by their paths, however the firmware lists them. */
static void
test_order(void)
{
	struct fake_handle *nvme;
	struct fake_handle *usb;
	struct fake_handle *own;
	struct fake_handle *stranger;
	struct fake_handle *mine;
	uint8_t signature[16];

	/* The USB stick on device 14 comes before the NVMe disk on device 1d by the bytes. */
	firmware_reset();
	nvme = disk_add(512U, 64U);
	path_acpi(nvme);
	path_pci(nvme, 0x1dU);
	path_nvme(nvme, 1U);
	path_end(nvme);
	usb = disk_add(512U, 64U);
	path_acpi(usb);
	path_pci(usb, 0x14U);
	path_usb(usb, 2U);
	path_end(usb);
	signature_of(1U, signature);
	own = partition_add(nvme, 1U, 8U, 8U, signature, 1);
	find(own);
	expect(disks.devices.disk_count == 2U, "two disks");
	expect_disk(0, nvme, "the loader's disk is disk0");
	expect_disk(1U, usb, "the other one is disk1");
	expect(strcmp(disks.devices.disks[0].path.text, "/pci@0/nvme@1d/disk") == 0, "the NVMe path");
	expect(strcmp(disks.devices.disks[1].path.text, "/pci@0/usb@14/storage@2/disk") == 0, "the USB path");
	expect(disks.devices.disks[0].size == 64U * 512U && disks.devices.disks[0].block_size == 512U, "size and block");
	expect(disks.devices.cut == 0 && disks.devices.incomplete == 0, "nothing is missing");
	balanced("order with own");

	/* The same firmware listed backwards gives the same table. */
	memcpy(&disks_other, &disks, sizeof(disks));
	reversed = 1;
	find(own);
	expect(memcmp(&disks.devices, &disks_other.devices, sizeof(disks.devices)) == 0, "backwards, the same table");
	expect(memcmp(disks.disk_handles, disks_other.disk_handles, sizeof(disks.disk_handles)) == 0, "backwards, the same disk handles");
	expect(memcmp(disks.partition_handles, disks_other.partition_handles, sizeof(disks.partition_handles)) == 0, "backwards, the same partition handles");
	balanced("order backwards");

	/* With no loader's partition the order is by the paths, and nothing fails. */
	reversed = 0;
	find(0);
	expect_disk(0, usb, "no own: the USB disk first");
	expect_disk(1U, nvme, "no own: the NVMe disk second");
	expect(disks.devices.incomplete == 0, "no own is no failure");

	/* A partition of a disk that is not there gives the same order. */
	stranger = disk_add(512U, 64U);
	stranger->has_block = 0;
	path_acpi(stranger);
	path_pci(stranger, 0x1fU);
	path_nvme(stranger, 1U);
	path_end(stranger);
	mine = partition_add(stranger, 1U, 8U, 8U, signature, 1);
	mine->has_block = 0;
	find(mine);
	expect(disks.devices.disk_count == 2U, "a handle without blocks is not a disk");
	expect_disk(0, usb, "own not found: by path");
	balanced("order without own");
}

/* A path that starts another comes before it. */
static void
test_prefix_order(void)
{
	struct fake_handle *longer;
	struct fake_handle *shorter;

	firmware_reset();
	longer = disk_add(512U, 16U);
	path_acpi(longer);
	path_pci(longer, 2U);
	path_sata(longer, 0, 0);
	node_add(longer, 3U, 0x1bU, (const uint8_t *)"x", 1U);
	path_end(longer);
	shorter = disk_add(512U, 16U);
	path_acpi(shorter);
	path_pci(shorter, 2U);
	path_sata(shorter, 0, 0);
	path_end(shorter);
	find(0);
	expect_disk(0, shorter, "the shorter path first");
	expect_disk(1U, longer, "the longer path second");
}

/* Devices that hold nothing readable are left out. */
static void
test_unusable(void)
{
	struct fake_handle *good;
	struct fake_handle *bad;
	unsigned which;

	firmware_reset();
	for (which = 0; which < 4U; which++) {
		bad = disk_add(512U, 16U);
		path_acpi(bad);
		path_pci(bad, 0x10U + which);
		path_nvme(bad, 1U);
		path_end(bad);
		if (which == 0)
			bad->media.MediaPresent = 0;
		if (which == 1U)
			bad->media.BlockSize = 0;
		if (which == 2U)
			bad->media.LastBlock = UINT64_MAX;
		if (which == 3U)
			bad->media.LastBlock = UINT64_MAX / 512U;
	}

	/* A logical partition with no HD node is neither a disk nor a partition. */
	bad = disk_add(512U, 16U);
	bad->media.LogicalPartition = 1;
	path_acpi(bad);
	path_pci(bad, 3U);
	path_end(bad);

	/* The one disk that is there. */
	good = disk_add(4096U, 16U);
	path_acpi(good);
	path_pci(good, 0x1dU);
	path_nvme(good, 1U);
	path_end(good);
	good->media.ReadOnly = 1;
	good->media.RemovableMedia = 1;
	find(0);
	expect(disks.devices.disk_count == 1U, "one usable disk");
	expect_disk(0, good, "the usable one");
	expect(disks.devices.disks[0].size == 16U * 4096U, "its size");
	expect(disks.devices.disks[0].read_only != 0 && disks.devices.disks[0].removable != 0, "its flags");
	expect(disks.devices.partition_count == 0U && disks.devices.cut == 0 && disks.devices.incomplete == 0, "nothing else");
	balanced("unusable");

	/* A firmware that lists no block devices leaves the table empty and not whole. */
	fail_locate = 1;
	find(0);
	expect(disks.devices.disk_count == 0U && disks.devices.partition_count == 0U && disks.devices.incomplete == 1, "no list of devices");
	balanced("no list");
}

/* The seventeenth disk is left out. */
static void
test_many_disks(void)
{
	struct fake_handle *disk[17];
	struct fake_handle *own;
	uint8_t signature[16];
	unsigned index;

	firmware_reset();
	for (index = 0; index < 17U; index++) {
		disk[index] = disk_add(512U, 16U);
		path_acpi(disk[index]);
		path_pci(disk[index], index + 1U);
		path_nvme(disk[index], 1U);
		path_end(disk[index]);
	}

	/* The loader's disk is the last by its path, and still stays. */
	signature_of(1U, signature);
	own = partition_add(disk[16], 1U, 8U, 8U, signature, 1);
	find(own);
	expect(disks.devices.disk_count == 16U && disks.devices.cut == 1, "sixteen disks and cut");
	expect_disk(0, disk[16], "own first of seventeen");
	for (index = 1U; index < 16U; index++)
		expect_disk(index, disk[index - 1U], "the others by their paths");
	expect(disks.devices.partition_count == 1U, "the loader's partition");
	balanced("seventeen disks");

	/* Backwards the same disks are left. */
	memcpy(&disks_other, &disks, sizeof(disks));
	reversed = 1;
	find(own);
	expect(memcmp(&disks.devices, &disks_other.devices, sizeof(disks.devices)) == 0, "seventeen backwards");
	expect(memcmp(disks.disk_handles, disks_other.disk_handles, sizeof(disks.disk_handles)) == 0, "seventeen backwards handles");
}

/* The partitions of a disk in the order of their numbers, with their kinds and labels. */
static void
test_partitions(void)
{
	struct fake_handle *disk;
	struct fake_handle *three;
	struct fake_handle *huge;
	uint8_t signature[16];

	firmware_reset();
	disk = disk_add(512U, 4096U);
	path_acpi(disk);
	path_pci(disk, 0x1dU);
	path_nvme(disk, 1U);
	path_end(disk);
	gpt_write(disk, "");

	/* The table has two rows; the third partition's row is empty. */
	signature_of(3U, signature);
	three = partition_add(disk, 3U, 3000U, 10U, signature, 1);
	signature_of(1U, signature);
	(void)partition_add(disk, 1U, 2048U, 100U, signature, 1);
	signature_of(2U, signature);
	(void)partition_add(disk, 2U, 4096U, 1000U, signature, 1);

	/* A partition whose end is past 64 bits of bytes is left out. */
	huge = partition_add(disk, 4U, UINT64_MAX / 512U + 1U, 1U, signature, 1);
	(void)huge;
	huge = partition_add(disk, 5U, 1U, UINT64_MAX / 512U + 1U, signature, 1);
	(void)huge;

	find(0);
	expect(disks.devices.partition_count == 3U, "three partitions");
	expect(disks.devices.disks[0].partition_first == 0U && disks.devices.disks[0].partition_count == 3U, "the disk's run");
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "one", "partition 1");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "two", "partition 2");
	expect(disks.devices.partitions[0].start == 2048U * 512U && disks.devices.partitions[0].size == 100U * 512U, "start and size of 1");
	expect(disks.devices.partitions[1].size == 1000U * 512U, "size of 2");
	expect(disks.partition_handles[2] == (EFI_HANDLE)three, "the third handle");
	expect(disks.devices.partitions[2].number == 3U, "partition 3");

	/* The third row of the table is empty: its unique GUID is not the signature. */
	expect_partition(2U, 3U, ZBL_OK_PARTITION_UNKNOWN, "35241302-5746-7968-8a9b-acbdcedff001", "", "partition 3 without a row");
	expect(disks.devices.incomplete == 0, "a missing row is not a failure");
	balanced("partitions");
}

/* The hundred and twenty ninth partition is left out. */
static void
test_many_partitions(void)
{
	struct fake_handle *disk;
	uint8_t signature[16];
	uint32_t number;

	firmware_reset();
	disk = disk_add(512U, 4096U);
	path_acpi(disk);
	path_pci(disk, 0x1dU);
	path_nvme(disk, 1U);
	path_end(disk);
	gpt_write(disk, "");
	for (number = 129U; number >= 1U; number--) {
		signature_of(number, signature);
		(void)partition_add(disk, number, number, 1U, signature, 1);
	}
	find(0);
	expect(disks.devices.partition_count == 128U && disks.devices.cut == 1, "128 partitions and cut");
	expect(disks.devices.partitions[0].number == 1U && disks.devices.partitions[127].number == 128U, "the smallest numbers");
	expect(disks.devices.disks[0].partition_count == 128U, "the disk's run of 128");
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "one", "partition 1 of many");
	balanced("129 partitions");
}

/* Two disks: the partitions of each stand together, disk0's first. */
static void
test_two_disks(void)
{
	struct fake_handle *first;
	struct fake_handle *second;
	uint8_t signature[16];

	firmware_reset();
	second = disk_add(512U, 4096U);
	path_acpi(second);
	path_pci(second, 0x1dU);
	path_nvme(second, 1U);
	path_end(second);
	first = disk_add(512U, 4096U);
	path_acpi(first);
	path_pci(first, 0x14U);
	path_usb(first, 1U);
	path_end(first);
	gpt_write(second, "s-");
	gpt_write(first, "f-");
	signature_of(2U, signature);
	(void)partition_add(second, 2U, 4096U, 10U, signature, 1);
	(void)partition_add(first, 2U, 4096U, 10U, signature, 1);
	signature_of(1U, signature);
	(void)partition_add(second, 1U, 2048U, 10U, signature, 1);
	find(0);
	expect(disks.devices.partition_count == 3U, "three of two disks");
	expect(disks.devices.disks[0].partition_first == 0U && disks.devices.disks[0].partition_count == 1U, "the run of disk0");
	expect(disks.devices.disks[1].partition_first == 1U && disks.devices.disks[1].partition_count == 2U, "the run of disk1");
	expect_partition(0, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "f-two", "disk0 partition 2");
	expect_partition(1U, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "s-one", "disk1 partition 1");
	expect_partition(2U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "s-two", "disk1 partition 2");
	balanced("two disks");
}

/* Every way of a broken copy, of the primary alone and of both, for both block sizes. */
static void
test_gpt_broken(void)
{
	static const uint32_t blocks[2] = { 512U, 4096U };
	struct fake_handle *disk;
	unsigned size;
	int kind;
	char what[80];

	for (size = 0; size < 2U; size++) {
		/* The good disk shows the primary's labels. */
		firmware_reset();
		(void)gpt_disk(blocks[size]);
		find(0);
		expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "one", "good primary 1");
		expect_partition(1U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "two", "good primary 2");
		balanced("good GPT");

		for (kind = BREAK_SIGNATURE; kind < BREAK_KINDS; kind++) {
			/* The primary alone: the backup is used. */
			firmware_reset();
			disk = gpt_disk(blocks[size]);
			gpt_break(disk, 1U, (enum breakage)kind);
			find(0);
			snprintf(what, sizeof(what), "primary broken %d block %u", kind, (unsigned)blocks[size]);
			expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "B-one", what);
			expect_partition(1U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "B-two", what);
			expect(disks.devices.incomplete == 0, what);
			balanced(what);

			/* The backup alone: the primary is used. */
			firmware_reset();
			disk = gpt_disk(blocks[size]);
			gpt_break(disk, disk->media.LastBlock, (enum breakage)kind);
			find(0);
			snprintf(what, sizeof(what), "backup broken %d block %u", kind, (unsigned)blocks[size]);
			expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "one", what);

			/* Both: the rows stay, unnamed. */
			firmware_reset();
			disk = gpt_disk(blocks[size]);
			gpt_break(disk, 1U, (enum breakage)kind);
			gpt_break(disk, disk->media.LastBlock, (enum breakage)kind);
			find(0);
			snprintf(what, sizeof(what), "both broken %d block %u", kind, (unsigned)blocks[size]);
			expect(disks.devices.partition_count == 2U, what);
			expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, UUID_ONE, "", what);
			expect_partition(1U, 2U, ZBL_OK_PARTITION_UNKNOWN, UUID_TWO, "", what);
			expect(disks.devices.incomplete == 0, what);
			balanced(what);
		}
	}
}

/* Reads that fail, and a row whose unique GUID is not the partition's. */
static void
test_gpt_reads(void)
{
	struct fake_handle *disk;
	uint8_t *entry;

	/* The primary header cannot be read: the backup names, and something was not read. */
	firmware_reset();
	disk = gpt_disk(512U);
	disk->fail_lba[0] = 1U;
	disk->fail_count = 1U;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "B-one", "primary header unread 1");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "B-two", "primary header unread 2");
	expect(disks.devices.incomplete == 1, "primary header unread is told");
	balanced("primary header unread");

	/* The primary table cannot be read. */
	firmware_reset();
	disk = gpt_disk(512U);
	disk->fail_lba[0] = 2U;
	disk->fail_count = 1U;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "B-one", "primary table unread");
	expect(disks.devices.incomplete == 1, "primary table unread is told");

	/* Both headers cannot be read: unknown, and the rows stay. */
	firmware_reset();
	disk = gpt_disk(512U);
	disk->fail_lba[0] = 1U;
	disk->fail_lba[1] = disk->media.LastBlock;
	disk->fail_count = 2U;
	find(0);
	expect(disks.devices.partition_count == 2U, "rows stay");
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, UUID_ONE, "", "both unread");
	expect(disks.devices.incomplete == 1, "both unread is told");
	balanced("both unread");

	/* A row whose unique GUID is another one is not the partition's. */
	firmware_reset();
	disk = gpt_disk(512U);
	entry = disk->data + 2U * 512U + 128U;
	entry[16] ^= 1U;
	gpt_reseal(disk, 1U);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "one", "row 1 is the partition's");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_UNKNOWN, UUID_TWO, "", "row 2 is another's");

	/* The backup's row is checked the same way. */
	firmware_reset();
	disk = gpt_disk(512U);
	disk->data[512U] = 'X';
	entry = disk->data + (disk->media.LastBlock - 32U) * 512U + 128U;
	entry[16] ^= 1U;
	gpt_reseal(disk, disk->media.LastBlock);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "B-one", "backup row 1");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_UNKNOWN, UUID_TWO, "", "backup row 2 is another's");
}

/* Disks whose tables are not read. */
static void
test_gpt_refusals(void)
{
	struct fake_handle *disk;

	/* No pages: unknown, and told. */
	firmware_reset();
	disk = gpt_disk(512U);
	fail_pages = 1;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, UUID_ONE, "", "no pages");
	expect(disks.devices.partition_count == 2U && disks.devices.incomplete == 1, "no pages is told");
	expect(disk->reads == 0U, "nothing read without pages");
	balanced("no pages");

	/* A device that needs a stricter alignment than a page is not read. */
	firmware_reset();
	disk = gpt_disk(512U);
	disk->media.IoAlign = 8192U;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, UUID_ONE, "", "strict alignment");
	expect(disk->reads == 0U && disks.devices.incomplete == 1, "strict alignment is not read");
	balanced("strict alignment");

	/* Blocks of 2048 bytes have no GPT read, and no failure is told. */
	firmware_reset();
	disk = gpt_disk(2048U);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, UUID_ONE, "", "blocks of 2048");
	expect(disks.devices.incomplete == 0, "2048 is no failure");
}

/* The partitions of an MBR disk. */
static void
test_mbr(void)
{
	struct fake_handle *disk;
	uint8_t signature[16];
	uint8_t *sector;

	/* Three partitions, 1 and 2 of the table and 5 an extended one. */
	firmware_reset();
	disk = disk_add(512U, 4096U);
	path_acpi(disk);
	path_pci(disk, 0x1dU);
	path_nvme(disk, 1U);
	path_end(disk);
	sector = disk->data;
	sector[0x1be + 4] = 0x83;
	sector[0x1be + 16 + 4] = 0xef;
	sector[0x1be + 64 + 4] = 0x07;
	sector[510] = 0x55;
	sector[511] = 0xaa;
	memset(signature, 0, sizeof(signature));
	put32(signature, 0xabcd1234U);
	(void)partition_add(disk, 1U, 8U, 8U, signature, 0);
	(void)partition_add(disk, 2U, 16U, 8U, signature, 0);
	(void)partition_add(disk, 5U, 24U, 8U, signature, 0);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_MBR, "abcd1234-01", "", "MBR 1");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_MBR, "abcd1234-02", "", "MBR 2");
	expect_partition(2U, 5U, ZBL_OK_PARTITION_UNKNOWN, "abcd1234-05", "", "MBR 5");
	expect(disks.devices.partitions[0].mbr_type == 0x83U && disks.devices.partitions[1].mbr_type == 0xefU, "MBR types");
	balanced("MBR");

	/* A signature of 0 gives no uuid. */
	firmware_reset();
	disk = disk_add(512U, 4096U);
	path_acpi(disk);
	path_pci(disk, 0x1dU);
	path_nvme(disk, 1U);
	path_end(disk);
	disk->data[510] = 0x55;
	disk->data[511] = 0xaa;
	disk->data[0x1be + 4] = 0x0c;
	memset(signature, 0, sizeof(signature));
	(void)partition_add(disk, 1U, 8U, 8U, signature, 0);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_MBR, "", "", "MBR without signature");
	expect(disks.devices.partitions[0].mbr_type == 0x0cU, "its type");

	/* Without the mark of an MBR the kind is not known. */
	disk->data[511] = 0;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, "", "", "no MBR mark");

	/* A block 0 that cannot be read. */
	disk->data[511] = 0xaa;
	disk->fail_lba[0] = 0;
	disk->fail_count = 1U;
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_UNKNOWN, "", "", "MBR unread");
	expect(disks.devices.incomplete == 1, "MBR unread is told");
}

/* The labels of the GPT in ASCII. */
static void
test_labels(void)
{
	struct fake_handle *disk;
	uint8_t *table;
	uint8_t *entry;
	unsigned index;

	firmware_reset();
	disk = gpt_disk(512U);
	table = disk->data + 2U * 512U;

	/* "A", a letter outside ASCII, a space, "B" and spaces at the end. */
	entry = table;
	memset(entry + 56, 0, 72U);
	put16(entry + 56, 'A');
	put16(entry + 58, 0x3042U);
	put16(entry + 60, ' ');
	put16(entry + 62, 'B');
	put16(entry + 64, ' ');
	put16(entry + 66, ' ');

	/* 36 units with no NUL at the end. */
	entry = table + 128U;
	for (index = 0; index < 36U; index++)
		put16(entry + 56 + 2U * index, (uint16_t)('a' + index % 26U));
	gpt_reseal(disk, 1U);
	find(0);
	expect_partition(0, 1U, ZBL_OK_PARTITION_EFI, UUID_ONE, "A? B", "label with other letters");
	expect_partition(1U, 2U, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_TWO, "abcdefghijklmnopqrstuvwxyzabcdefghij", "label of 36");
}

/* Two disks of the same text, and a disk with no device path. */
static void
test_duplicates(void)
{
	struct fake_handle *first;
	struct fake_handle *second;
	struct fake_handle *bare;

	firmware_reset();
	second = disk_add(512U, 16U);
	path_acpi(second);
	path_pci(second, 0x17U);
	path_sata(second, 0, 1U);
	path_end(second);
	first = disk_add(512U, 16U);
	path_acpi(first);
	path_pci(first, 0x17U);
	path_sata(first, 0, 0);
	path_end(first);
	find(0);
	expect_disk(0, first, "the first of the same text");
	expect_disk(1U, second, "the second of the same text");
	expect(strcmp(disks.devices.disks[0].path.text, "/pci@0/sata@17/disk@0") == 0, "the first keeps its path");
	expect(disks.devices.disks[1].path.text[0] == '\0', "the second has none");

	/* A disk with no device path is listed, first and without a path. */
	bare = disk_add(512U, 16U);
	bare->has_path = 0;
	find(0);
	expect(disks.devices.disk_count == 3U, "three disks");
	expect_disk(0, bare, "a disk with no path");
	expect(disks.devices.disks[0].path.text[0] == '\0', "it has no path text");
	balanced("duplicates");
}

/* The answer of an Identify Controller: the model at 24 and the revision at 64. */
static void
nvme_answer(
	struct fake_handle *handle,
	const char *model,
	const char *revision)
{
	memset(handle->nvme_data, 0, sizeof(handle->nvme_data));
	memset(handle->nvme_data + 24, ' ', 40U);
	memcpy(handle->nvme_data + 24, model, strlen(model));
	memset(handle->nvme_data + 64, ' ', 8U);
	memcpy(handle->nvme_data + 64, revision, strlen(revision));
	handle->nvme_length = 4096U;
}

/* A controller's pass-thru handle: the disk's path without the namespace. */
static struct fake_handle *
nvme_controller(
	const struct fake_handle *disk)
{
	struct fake_handle *handle;

	handle = handle_add();
	handle->has_path = 1;
	handle->path_length = disk->path_length - 4U - 16U;
	memcpy(handle->path, disk->path, handle->path_length);
	path_end(handle);
	handle->has_nvme = 1;
	handle->nvme.PassThru = fake_pass_thru;
	return handle;
}

/* The model of NVMe disks. */
static void
test_nvme_model(void)
{
	struct fake_handle *first;
	struct fake_handle *second;
	struct fake_handle *one;
	struct fake_handle *two;
	struct fake_handle *lonely;
	char model[ZBL_OK_MODEL_SIZE];

	firmware_reset();
	first = disk_add(512U, 16U);
	path_acpi(first);
	path_pci(first, 0x1dU);
	path_nvme(first, 1U);
	path_end(first);
	second = disk_add(512U, 16U);
	path_acpi(second);
	path_pci(second, 0x1eU);
	path_nvme(second, 1U);
	path_end(second);
	lonely = disk_add(512U, 16U);
	path_acpi(lonely);
	path_pci(lonely, 0x1fU);
	path_nvme(lonely, 1U);
	path_end(lonely);
	one = nvme_controller(first);
	two = nvme_controller(second);
	nvme_answer(one, "SAMSUNG MZVL2256HCHQ-00B00", "GXA7401Q");
	nvme_answer(two, "Other", "1");

	zbl_uefi_disk_model(&boot, first, model);
	expect(strcmp(model, "SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q") == 0, "NVMe model");
	expect(one->commands == 1U && two->commands == 0U, "one command to the disk's own controller");
	zbl_uefi_disk_model(&boot, second, model);
	expect(strcmp(model, "Other 1") == 0, "the second controller");
	balanced("NVMe");

	/* A disk with no pass-thru handle of its own. */
	zbl_uefi_disk_model(&boot, lonely, model);
	expect(model[0] == '\0' && one->commands == 1U && two->commands == 1U, "no controller, no command");

	/* A refused command and a short answer give no model. */
	one->nvme_status = EFI_DEVICE_ERROR;
	zbl_uefi_disk_model(&boot, first, model);
	expect(model[0] == '\0', "NVMe error");
	one->nvme_status = EFI_SUCCESS;
	one->nvme_length = 71U;
	zbl_uefi_disk_model(&boot, first, model);
	expect(model[0] == '\0', "NVMe short");
	one->nvme_length = 72U;
	zbl_uefi_disk_model(&boot, first, model);
	expect(model[0] != '\0', "NVMe of 72 bytes");
	balanced("NVMe refusals");

	/* The disk's DiskInfo is not asked, and no page is left when none can be had. */
	first->has_info = 1;
	first->info.Interface = EFI_DISK_INFO_AHCI_INTERFACE_GUID;
	first->info.Identify = fake_identify;
	first->info.Inquiry = fake_inquiry;
	one->nvme_length = 4096U;
	zbl_uefi_disk_model(&boot, first, model);
	expect(first->identifies == 0U && first->inquiries == 0U, "no DiskInfo for NVMe");
	fail_pages = 1;
	zbl_uefi_disk_model(&boot, first, model);
	expect(model[0] == '\0', "no page for NVMe");
	balanced("NVMe pages");
}

/* Writes a text into an ATA field, two bytes swapped, padded with spaces. */
static void
ata_text(
	uint8_t *field,
	size_t size,
	const char *text)
{
	size_t index;
	char byte;

	for (index = 0; index < size; index++) {
		byte = index < strlen(text) ? text[index] : ' ';
		field[index ^ 1U] = (uint8_t)byte;
	}
}

/* A disk with DiskInfo of an interface. */
static struct fake_handle *
info_disk(
	const EFI_GUID *interface,
	unsigned device)
{
	struct fake_handle *disk;

	disk = disk_add(512U, 16U);
	path_acpi(disk);
	path_pci(disk, device);
	path_sata(disk, 0, 0);
	path_end(disk);
	disk->has_info = 1;
	disk->info.Interface = *interface;
	disk->info.Identify = fake_identify;
	disk->info.Inquiry = fake_inquiry;
	return disk;
}

/* The model of the other disks. */
static void
test_disk_info_model(void)
{
	struct fake_handle *disk;
	const EFI_GUID *interfaces[3];
	char model[ZBL_OK_MODEL_SIZE];
	unsigned index;
	static const EFI_GUID unknown = { 0x11111111, 0x2222, 0x3333, { 1, 2, 3, 4, 5, 6, 7, 8 } };

	/* ATA: the model at 54 and the revision at 46, swapped in pairs; inner spaces become one. */
	firmware_reset();
	disk = info_disk(&EFI_DISK_INFO_AHCI_INTERFACE_GUID, 0x17U);
	ata_text(disk->info_data + 54, 40U, "WDC  WD10EZEX");
	ata_text(disk->info_data + 46, 8U, "01.01A01");
	disk->info_size = 512U;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(strcmp(model, "WDC WD10EZEX 01.01A01") == 0, "AHCI model");
	expect(disk->identifies == 1U && disk->inquiries == 0U, "AHCI uses Identify");
	disk->info.Interface = EFI_DISK_INFO_IDE_INTERFACE_GUID;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(strcmp(model, "WDC WD10EZEX 01.01A01") == 0, "IDE model");
	disk->info_size = 93U;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(model[0] == '\0', "ATA short");
	disk->info_size = 94U;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(model[0] != '\0', "ATA of 94");
	disk->info_status = EFI_DEVICE_ERROR;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(model[0] == '\0', "ATA error");

	/* SCSI, USB and UFS: an Inquiry with the maker, the model and the revision. */
	interfaces[0] = &EFI_DISK_INFO_USB_INTERFACE_GUID;
	interfaces[1] = &EFI_DISK_INFO_SCSI_INTERFACE_GUID;
	interfaces[2] = &EFI_DISK_INFO_UFS_INTERFACE_GUID;
	for (index = 0; index < 3U; index++) {
		firmware_reset();
		disk = info_disk(interfaces[index], 0x14U);
		memcpy(disk->info_data + 8, "SanDisk ", 8U);
		memcpy(disk->info_data + 16, "Ultra           ", 16U);
		memcpy(disk->info_data + 32, "1.00", 4U);
		disk->info_size = 36U;
		zbl_uefi_disk_model(&boot, disk, model);
		expect(strcmp(model, "SanDisk Ultra 1.00") == 0, "inquiry model");
		expect(disk->inquiries == 1U && disk->identifies == 0U, "Inquiry is used");
		disk->info_size = 35U;
		zbl_uefi_disk_model(&boot, disk, model);
		expect(model[0] == '\0', "inquiry short");
		disk->info_size = 36U;
		disk->info_status = EFI_DEVICE_ERROR;
		zbl_uefi_disk_model(&boot, disk, model);
		expect(model[0] == '\0', "inquiry error");
		disk->info_status = EFI_SUCCESS;

		/* All spaces and zeros make nothing; other bytes are question marks. */
		memset(disk->info_data + 8, ' ', 8U);
		memset(disk->info_data + 16, 0, 16U);
		memset(disk->info_data + 32, ' ', 4U);
		zbl_uefi_disk_model(&boot, disk, model);
		expect(model[0] == '\0', "inquiry blank");
		memcpy(disk->info_data + 16, "  A\x01\xff  B\0C  ", 12U);
		zbl_uefi_disk_model(&boot, disk, model);
		expect(strcmp(model, "A?? B?C") == 0, "unprintable bytes and spaces");
	}

	/* An interface with no word for it, and a disk with no DiskInfo. */
	firmware_reset();
	disk = info_disk(&unknown, 0x14U);
	disk->info_size = 512U;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(model[0] == '\0' && disk->inquiries == 0U && disk->identifies == 0U, "unknown interface");
	disk->has_info = 0;
	zbl_uefi_disk_model(&boot, disk, model);
	expect(model[0] == '\0', "no DiskInfo");
	balanced("models");
}

/* A partition handle over the UFS image. */
static void
ufs_partition(
	struct fake_handle *handle)
{
	handle->has_block = 1;
	handle->block.Media = &handle->media;
	handle->block.ReadBlocks = fake_read_blocks;
	handle->block.Reset = (void *)fake_write;
	handle->block.WriteBlocks = (void *)fake_write;
	handle->block.FlushBlocks = (void *)fake_write;
	handle->media.MediaPresent = 1;
	handle->media.LogicalPartition = 1;
	handle->media.BlockSize = 512U;
	handle->media.IoAlign = 4096U;
	handle->media.LastBlock = ufs_bytes / 512U - 1U;
	handle->data = ufs_image;
	handle->data_bytes = ufs_bytes;
}

/* Where an inode is in the image, from the superblock's numbers. */
static uint64_t
ufs_inode_offset(
	uint32_t number)
{
	const uint8_t *super;
	uint32_t iblkno;
	uint32_t block_size;
	uint32_t fragment_size;
	uint32_t fragments;
	uint32_t inodes;
	uint32_t per_group;
	uint32_t group_fragments;
	uint64_t fragment;

	super = ufs_image + 65536U;
	iblkno = get32(super + 16U);
	block_size = get32(super + 48U);
	fragment_size = get32(super + 52U);
	fragments = get32(super + 56U);
	inodes = get32(super + 120U);
	per_group = get32(super + 184U);
	group_fragments = get32(super + 188U);
	expect(block_size == fragment_size * fragments, "the superblock");
	fragment = (uint64_t)(number / per_group) * group_fragments + iblkno +
	    (uint64_t)((number % per_group) / inodes) * fragments;
	return fragment * fragment_size + (uint64_t)(number % inodes) * 256U;
}

/* The inode number of a name in a directory of the image. */
static uint32_t
ufs_number(
	struct fake_handle *handle,
	const char *directory,
	const char *name)
{
	static struct zbl_ufs_work work;
	static struct zbl_uefi_partition_device reader;
	struct zbl_ufs_volume volume;
	struct zbl_ufs_directory records;
	struct zbl_ufs_entry entry;

	if (zbl_uefi_partition_mount(&handle->block, &reader, &work, &volume) != ZBL_UFS_OK)
		return 0;
	if (zbl_ufs_directory_open(&volume, directory, &records) != ZBL_UFS_OK)
		return 0;
	while (zbl_ufs_directory_next(&volume, &records, &entry) == ZBL_UFS_OK) {
		if (strcmp(entry.name, name) == 0)
			return entry.number;
	}
	return 0;
}

/* A text that does not end with a NUL. */
static struct zbl_ok_text
text_of(
	const char *text)
{
	struct zbl_ok_text made;

	made.bytes = text;
	made.length = strlen(text);
	return made;
}

/* Opens a directory with the storage of the test. */
static enum zbl_uefi_directory_result
directory_open(
	struct fake_handle *handle,
	const char *path,
	struct zbl_uefi_directory *directory)
{
	static struct zbl_ufs_work work __attribute__((aligned(4096)));
	static struct zbl_ufs_inode_cache cache;
	static char bytes[600];
	struct zbl_ok_text text;
	size_t length;

	/* The bytes after the text are not a NUL. */
	length = strlen(path);
	memset(bytes, 'Z', sizeof(bytes));
	memcpy(bytes, path, length);
	text.bytes = bytes;
	text.length = length;
	memset(&work, 0, sizeof(work));
	memset(&cache, 0x5a, sizeof(cache));
	memset(directory, 0xa5, sizeof(*directory));
	return zbl_uefi_directory_open(&boot, (EFI_HANDLE)handle, text, &work, &cache, directory);
}

/* Looks for a name in a directory and counts the names. */
static int
directory_find(
	struct fake_handle *handle,
	const char *path,
	const char *name,
	struct zbl_uefi_directory_item *found,
	unsigned *count)
{
	static struct zbl_uefi_directory directory;
	struct zbl_uefi_directory_item item;
	enum zbl_uefi_directory_result result;
	int present;

	present = 0;
	*count = 0;
	result = directory_open(handle, path, &directory);
	if (result != ZBL_UEFI_DIRECTORY_OK)
		return 0;
	for (;;) {
		result = zbl_uefi_directory_next(&directory, &item);
		if (result != ZBL_UEFI_DIRECTORY_OK)
			break;
		(*count)++;
		if (strcmp(item.name, name) == 0) {
			*found = item;
			present = 1;
		}
	}
	expect(result == ZBL_UEFI_DIRECTORY_END, "a directory ends");
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_END, "it stays ended");
	zbl_uefi_directory_close(&directory);
	zbl_uefi_directory_close(&directory);
	return present;
}

/* The directories of a UFS volume. */
static void
test_ufs(
	const char *image)
{
	static struct zbl_uefi_directory directory;
	struct fake_handle *handle;
	struct zbl_uefi_directory_item item;
	enum zbl_uefi_directory_result result;
	char long_path[300];
	uint64_t offset;
	uint32_t number;
	unsigned count;
	FILE *file;
	long size;
	size_t taken;

	/* Reads the image. */
	file = fopen(image, "rb");
	expect(file != 0, "the image opens");
	if (file == 0)
		return;
	(void)fseek(file, 0, SEEK_END);
	size = ftell(file);
	(void)fseek(file, 0, SEEK_SET);
	ufs_image = malloc((size_t)size);
	taken = fread(ufs_image, 1U, (size_t)size, file);
	(void)fclose(file);
	ufs_bytes = (uint64_t)size;
	expect(taken == (size_t)size, "the image reads");

	firmware_reset();
	handle = handle_add();
	ufs_partition(handle);

	/* The top has the two names of the tree; the root is written empty or as a slash. */
	expect(directory_find(handle, "", "file.txt", &item, &count), "the top, empty path");
	expect(count == 2U && item.size == 7U && !item.is_directory, "two names at the top, file.txt is a file");
	expect(directory_find(handle, "/", "etc", &item, &count), "the top, slash");
	expect(count == 2U && item.is_directory, "etc is a directory");
	expect(directory_find(handle, "\\", "etc", &item, &count) && count == 2U, "the top, backslash");

	/* A modification time the test writes into the inode is given back. */
	number = ufs_number(handle, "/etc", "hosts");
	expect(number != 0U, "hosts has an inode");
	offset = ufs_inode_offset(number);
	put64(ufs_image + offset + 40U, 1700000000U);
	number = ufs_number(handle, "/etc", "broken");
	expect(number != 0U, "broken has an inode");
	offset = ufs_inode_offset(number);
	put16(ufs_image + offset, 0);

	/* The names of etc, however its path is written. */
	expect(directory_find(handle, "/etc", "hosts", &item, &count), "etc");
	expect(count == 6U && item.size == 10U && !item.is_directory && item.modified == 1700000000, "hosts");
	expect(directory_find(handle, "etc", "rc.conf", &item, &count) && item.size == 3U, "etc without a slash");
	expect(directory_find(handle, "\\etc", "zedbsd-root", &item, &count) && item.size == 19U, "etc by a backslash");
	expect(directory_find(handle, "etc/", "sub", &item, &count) && item.is_directory, "etc with a slash at the end");
	expect(directory_find(handle, "//etc//sub\\", "deep", &item, &count) && item.size == 7U, "doubled separators");
	expect(directory_find(handle, "/etc", "link", &item, &count) && !item.is_directory, "a link is listed");

	/* A broken inode keeps its name, with nothing for its size and date. */
	expect(directory_find(handle, "/etc", "broken", &item, &count), "the broken inode is listed");
	expect(item.size == 0U && item.modified == 0 && !item.is_directory && count == 6U, "broken is zeroed");

	/* The dot names are passed over. */
	expect(!directory_find(handle, "/etc", ".", &item, &count), "no dot");
	expect(!directory_find(handle, "/etc", "..", &item, &count), "no dot dot");

	/* What is not a directory, and what is not there. */
	result = directory_open(handle, "/nope", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_FOUND, "a missing path");
	result = directory_open(handle, "/etc/hosts", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_DIRECTORY, "a file");
	result = directory_open(handle, "/etc/hosts/x", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_DIRECTORY, "a file on the way");
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_DIRECTORY, "a failed open gives nothing");
	zbl_uefi_directory_close(&directory);

	/* Bytes a path cannot hold, and a path past 255. */
	result = directory_open(handle, "/e tc", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_FOUND, "a space");
	result = directory_open(handle, "/etc\x7f", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_FOUND, "a DEL");
	memset(long_path, 'a', sizeof(long_path));
	long_path[256] = '\0';
	result = directory_open(handle, long_path, &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_FOUND, "256 characters");
	memset(long_path, '/', 252U);
	memcpy(long_path + 252, "etc", 4U);
	result = directory_open(handle, long_path, &directory);
	expect(result == ZBL_UEFI_DIRECTORY_OK, "255 characters");
	zbl_uefi_directory_close(&directory);

	/* A read that fails after the open ends the directory with an error, and stays so. */
	result = directory_open(handle, "/etc", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_OK, "etc opens");
	handle->fail_all = 1;
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "a read error");
	handle->fail_all = 0;
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "an error stays");
	zbl_uefi_directory_close(&directory);

	/* A read that fails at the open. */
	handle->fail_all = 1;
	result = directory_open(handle, "/etc", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "the volume cannot be read");
	handle->fail_all = 0;

	/* A pulled stick: the firmware refuses its protocols. */
	handle->gone = 1;
	result = directory_open(handle, "/etc", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "gone");
	handle->gone = 0;
	balanced("UFS");
}

/* A new node of the FAT volume under a directory. */
static struct fake_node *
fat_node(
	struct fake_node *parent,
	const char *name,
	int is_directory,
	uint64_t size)
{
	struct fake_node *node;
	size_t index;

	node = &nodes[node_count];
	node_count++;
	for (index = 0; name[index] != '\0'; index++)
		node->name[index] = (CHAR16)(unsigned char)name[index];
	node->is_directory = is_directory;
	node->size = size;
	node->time.Year = 2026;
	node->time.Month = 1;
	node->time.Day = 2;
	node->time.Hour = 3;
	node->time.Minute = 4;
	node->time.Second = 5;
	if (parent != 0) {
		parent->children[parent->child_count] = node;
		parent->child_count++;
	}
	return node;
}

/* A handle that carries a FAT volume. */
static struct fake_handle *
fat_handle(void)
{
	struct fake_handle *handle;
	struct fake_node *top;
	struct fake_node *efi;
	struct fake_node *boot_directory;
	struct fake_node *loader;
	static char long_name[256];
	unsigned index;

	handle = handle_add();
	handle->has_fs = 1;
	handle->fs.OpenVolume = fake_open_volume;
	top = fat_node(0, "", 1, 0);
	efi = fat_node(top, "EFI", 1, 0);
	(void)fat_node(top, "a.txt", 0, 42U);
	(void)fat_node(efi, ".", 1, 0);
	(void)fat_node(efi, "..", 1, 0);
	boot_directory = fat_node(efi, "BOOT", 1, 0);
	for (index = 0; index < 255U; index++)
		long_name[index] = (char)('a' + index % 26U);
	long_name[255] = '\0';
	(void)fat_node(efi, long_name, 0, 5U);
	loader = fat_node(efi, "cafe.txt", 0, 6U);
	loader->name[3] = 0x00e9U;
	(void)fat_node(boot_directory, ".", 1, 0);
	(void)fat_node(boot_directory, "..", 1, 0);
	(void)fat_node(boot_directory, "BOOTX64.EFI", 0, 1234U);
	handle->top = top;
	return handle;
}

/* The directories of a FAT volume. */
static void
test_fat(void)
{
	static struct zbl_uefi_directory directory;
	struct fake_handle *handle;
	struct zbl_uefi_directory_item item;
	enum zbl_uefi_directory_result result;
	struct fake_node *boot_directory;
	unsigned count;
	unsigned index;
	static char long_name[256];

	firmware_reset();
	handle = fat_handle();
	for (index = 0; index < 255U; index++)
		long_name[index] = (char)('a' + index % 26U);
	long_name[255] = '\0';

	expect(directory_find(handle, "", "a.txt", &item, &count), "the top of FAT");
	expect(count == 2U && item.size == 42U && !item.is_directory, "two names, a.txt");

	/* 2026-01-02 03:04:05 with no time zone is 1767323045 seconds after 1970. */
	expect(directory_find(handle, "/", "EFI", &item, &count) && item.is_directory && item.modified == 1767323045, "EFI and its date");
	expect(directory_find(handle, "/EFI", "BOOT", &item, &count), "EFI directory");
	expect(count == 3U, "the dot names are passed over");
	expect(directory_find(handle, "EFI", long_name, &item, &count) && item.size == 5U, "a name of 255");
	expect(directory_find(handle, "EFI", "caf?.txt", &item, &count), "a letter outside ASCII");
	expect(directory_find(handle, "\\EFI\\BOOT", "BOOTX64.EFI", &item, &count) && item.size == 1234U, "BOOT");
	expect(directory_find(handle, "EFI/BOOT/", "BOOTX64.EFI", &item, &count) && count == 1U, "BOOT with slashes");

	/* A time zone of 60 minutes moves the date as the boot configuration's files are dated. */
	boot_directory = handle->top->children[0]->children[2];
	boot_directory->children[2]->time.TimeZone = 60;
	expect(directory_find(handle, "EFI/BOOT", "BOOTX64.EFI", &item, &count) && item.modified == 1767326645, "a time zone");
	boot_directory->children[2]->time.TimeZone = 2047;
	expect(directory_find(handle, "EFI/BOOT", "BOOTX64.EFI", &item, &count) && item.modified == 1767323045, "no time zone");
	expect(opens == closes, "every open file is closed");

	/* What is not there and what is no directory. */
	result = directory_open(handle, "/nope", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_FOUND, "a missing FAT path");
	zbl_uefi_directory_close(&directory);
	result = directory_open(handle, "/a.txt", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NOT_DIRECTORY, "a FAT file");
	zbl_uefi_directory_close(&directory);
	handle->open_status = EFI_DEVICE_ERROR;
	result = directory_open(handle, "/EFI", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "an open that fails");
	handle->open_status = EFI_SUCCESS;
	handle->open_volume_status = EFI_DEVICE_ERROR;
	result = directory_open(handle, "/EFI", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "a volume that fails");
	handle->open_volume_status = EFI_SUCCESS;
	zbl_uefi_directory_close(&directory);
	expect(opens == closes, "every open file is closed after failures");

	/* A read that fails is told and stays. */
	handle->fail_read_at = 0;
	result = directory_open(handle, "/EFI", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_OK, "EFI opens");
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "a FAT read error");
	handle->fail_read_at = -1;
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_IO, "a FAT error stays");
	zbl_uefi_directory_close(&directory);
	zbl_uefi_directory_close(&directory);
	expect(opens == closes, "closed once");

	/* A directory with no end stops after 65536 names. */
	handle->endless = 1;
	handle->endless_name[0] = 'x';
	result = directory_open(handle, "", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_OK, "endless opens");
	for (count = 0; count < 70000U; count++) {
		result = zbl_uefi_directory_next(&directory, &item);
		if (result != ZBL_UEFI_DIRECTORY_OK)
			break;
	}
	expect(count == 65536U && result == ZBL_UEFI_DIRECTORY_END, "65536 names and the end");
	zbl_uefi_directory_close(&directory);

	/* A directory that gives the dot names for ever ends too. */
	handle->endless_name[0] = '.';
	result = directory_open(handle, "", &directory);
	result = zbl_uefi_directory_next(&directory, &item);
	expect(result == ZBL_UEFI_DIRECTORY_END, "endless dots");
	zbl_uefi_directory_close(&directory);
	expect(opens == closes, "every endless file is closed");
	balanced("FAT");
}

/* A partition with no file system the loader reads. */
static void
test_no_file_system(void)
{
	static struct zbl_uefi_directory directory;
	struct fake_handle *handle;
	enum zbl_uefi_directory_result result;

	firmware_reset();
	handle = disk_add(512U, 4096U);
	handle->media.LogicalPartition = 1;
	result = directory_open(handle, "", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM, "an empty partition");
	handle->media.BlockSize = 2048U;
	result = directory_open(handle, "", &directory);
	expect(result == ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM, "blocks the reader cannot take");
	zbl_uefi_directory_close(&directory);
}

static EFI_STATUS EFIAPI
fake_locate(
	int search,
	const EFI_GUID *guid,
	void *key,
	UINTN *count,
	EFI_HANDLE **buffer)
{
	EFI_HANDLE *made;
	unsigned index;
	unsigned found;
	int block;

	expect(search == ByProtocol && key == 0, "locate by protocol");
	if (fail_locate)
		return EFI_DEVICE_ERROR;
	block = memcmp(guid, &EFI_BLOCK_IO_PROTOCOL_GUID, sizeof(*guid)) == 0;
	made = malloc(sizeof(*made) * FAKE_HANDLES);
	found = 0;
	for (index = 0; index < handle_count; index++) {
		if (block && listed[index]->has_block)
			made[found++] = listed[index];
		if (!block && memcmp(guid, &EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID, sizeof(*guid)) == 0 && handles[index].has_nvme)
			made[found++] = &handles[index];
	}
	if (found == 0U) {
		free(made);
		return EFI_NOT_FOUND;
	}
	pools_live++;
	*count = found;
	*buffer = made;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_handle_protocol(
	EFI_HANDLE handle,
	const EFI_GUID *guid,
	void **interface)
{
	struct fake_handle *found;

	found = handle;
	if (found->gone)
		return EFI_INVALID_PARAMETER;
	if (memcmp(guid, &EFI_BLOCK_IO_PROTOCOL_GUID, sizeof(*guid)) == 0 && found->has_block) {
		*interface = &found->block;
		return EFI_SUCCESS;
	}
	if (memcmp(guid, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*guid)) == 0 && found->has_path) {
		*interface = found->path;
		return EFI_SUCCESS;
	}
	if (memcmp(guid, &EFI_DISK_INFO_PROTOCOL_GUID, sizeof(*guid)) == 0 && found->has_info) {
		*interface = &found->info;
		return EFI_SUCCESS;
	}
	if (memcmp(guid, &EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID, sizeof(*guid)) == 0 && found->has_nvme) {
		*interface = &found->nvme;
		return EFI_SUCCESS;
	}
	if (memcmp(guid, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, sizeof(*guid)) == 0 && found->has_fs) {
		*interface = &found->fs;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static EFI_STATUS EFIAPI
fake_allocate_pages(
	int type,
	int memory,
	UINTN pages,
	EFI_PHYSICAL_ADDRESS *address)
{
	void *made;

	expect(type == AllocateAnyPages && memory == EfiLoaderData, "pages of loader data");
	if (fail_pages)
		return EFI_OUT_OF_RESOURCES;
	made = aligned_alloc(4096U, pages * 4096U);
	if (made == 0)
		return EFI_OUT_OF_RESOURCES;
	memset(made, 0xcc, pages * 4096U);
	pages_live += (unsigned)pages;
	*address = (EFI_PHYSICAL_ADDRESS)(uintptr_t)made;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_free_pages(
	EFI_PHYSICAL_ADDRESS address,
	UINTN pages)
{
	free((void *)(uintptr_t)address);
	pages_live -= (unsigned)pages;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_allocate_pool(
	int memory,
	UINTN size,
	void **buffer)
{
	(void)memory;
	*buffer = malloc(size);
	pools_live++;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_free_pool(
	void *buffer)
{
	free(buffer);
	pools_live--;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_read_blocks(
	struct efi_block_io_protocol *block,
	UINT32 media,
	UINT64 lba,
	UINTN size,
	void *buffer)
{
	struct fake_handle *handle;
	uint64_t blocks;
	unsigned index;

	handle = (struct fake_handle *)((char *)block - offsetof(struct fake_handle, block));
	handle->reads++;
	expect(media == handle->media.MediaId, "the media id of the medium");
	expect(handle->media.IoAlign <= 1U || (uintptr_t)buffer % handle->media.IoAlign == 0, "an aligned buffer");
	expect(size % handle->media.BlockSize == 0, "whole blocks");
	blocks = size / handle->media.BlockSize;
	if (lba > handle->media.LastBlock || blocks > handle->media.LastBlock + 1U - lba)
		return EFI_INVALID_PARAMETER;
	if (handle->fail_all)
		return EFI_DEVICE_ERROR;
	for (index = 0; index < handle->fail_count; index++) {
		if (handle->fail_lba[index] >= lba && handle->fail_lba[index] < lba + blocks)
			return EFI_DEVICE_ERROR;
	}
	memcpy(buffer, handle->data + lba * handle->media.BlockSize, size);
	return EFI_SUCCESS;
}

static void
fake_write(void)
{
	writes++;
}

static EFI_STATUS EFIAPI
fake_inquiry(
	EFI_DISK_INFO_PROTOCOL *info,
	void *data,
	UINT32 *size)
{
	struct fake_handle *handle;

	handle = (struct fake_handle *)((char *)info - offsetof(struct fake_handle, info));
	handle->inquiries++;
	if (handle->info_status != EFI_SUCCESS)
		return handle->info_status;
	if (*size < handle->info_size)
		return EFI_BUFFER_TOO_SMALL;
	memcpy(data, handle->info_data, handle->info_size);
	*size = handle->info_size;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_identify(
	EFI_DISK_INFO_PROTOCOL *info,
	void *data,
	UINT32 *size)
{
	struct fake_handle *handle;

	handle = (struct fake_handle *)((char *)info - offsetof(struct fake_handle, info));
	handle->identifies++;
	if (handle->info_status != EFI_SUCCESS)
		return handle->info_status;
	if (*size < handle->info_size)
		return EFI_BUFFER_TOO_SMALL;
	memcpy(data, handle->info_data, handle->info_size);
	*size = handle->info_size;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_pass_thru(
	EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *self,
	UINT32 namespace_id,
	EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET *packet,
	void *event)
{
	struct fake_handle *handle;
	const EFI_NVM_EXPRESS_COMMAND *command;

	handle = (struct fake_handle *)((char *)self - offsetof(struct fake_handle, nvme));
	handle->commands++;
	command = packet->NvmeCmd;
	expect(namespace_id == 0U && event == 0, "the controller, blocking");
	expect(command != 0 && packet->NvmeCompletion != 0, "a command and a completion");
	expect(command->Cdw0 == 0x06U && command->Flags == 0x04U && command->Nsid == 0U && command->Cdw10 == 1U, "Identify Controller");
	expect(command->Cdw2 == 0U && command->Cdw3 == 0U && command->Cdw11 == 0U && command->Cdw12 == 0U &&
	    command->Cdw13 == 0U && command->Cdw14 == 0U && command->Cdw15 == 0U, "no other words");
	expect(packet->CommandTimeout == 10000000U && packet->QueueType == 0U, "admin queue, one second");
	expect(packet->TransferLength == 4096U && packet->MetadataBuffer == 0 && packet->MetadataLength == 0U, "4096 bytes and no metadata");
	expect((uintptr_t)packet->TransferBuffer % 4096U == 0, "a buffer on a page");
	if (handle->nvme_status != EFI_SUCCESS)
		return handle->nvme_status;
	memcpy(packet->TransferBuffer, handle->nvme_data, 4096U);
	packet->TransferLength = handle->nvme_length;
	return EFI_SUCCESS;
}

/* Opens one file of the FAT volume. */
static struct fake_file *
fat_open_node(
	struct fake_handle *volume,
	struct fake_node *node)
{
	struct fake_file *file;
	unsigned index;

	for (index = 0; index < FAKE_FILES; index++) {
		if (!files[index].used)
			break;
	}
	expect(index < FAKE_FILES, "files left");
	file = &files[index];
	memset(file, 0, sizeof(*file));
	file->used = 1;
	file->volume = volume;
	file->node = node;
	file->protocol.Open = fake_file_open;
	file->protocol.Close = fake_file_close;
	file->protocol.Read = fake_file_read;
	file->protocol.GetInfo = fake_file_get_info;
	opens++;
	return file;
}

static EFI_STATUS EFIAPI
fake_open_volume(
	void *self,
	EFI_FILE_PROTOCOL **root)
{
	struct fake_handle *handle;

	handle = (struct fake_handle *)((char *)self - offsetof(struct fake_handle, fs));
	if (handle->open_volume_status != EFI_SUCCESS)
		return handle->open_volume_status;
	*root = &fat_open_node(handle, handle->top)->protocol;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_open(
	EFI_FILE_PROTOCOL *self,
	EFI_FILE_PROTOCOL **file,
	const CHAR16 *path,
	UINT64 mode,
	UINT64 attributes)
{
	struct fake_file *from;
	struct fake_node *node;
	struct fake_node *child;
	size_t at;
	size_t length;
	unsigned index;
	unsigned unit;

	from = (struct fake_file *)self;
	expect(mode == EFI_FILE_MODE_READ && attributes == 0U, "opened for reading only");
	if (from->volume->open_status != EFI_SUCCESS)
		return from->volume->open_status;
	node = from->node;
	expect(path[0] == '\\', "an absolute path with backslashes");
	at = 0;
	while (path[at] != 0U) {
		expect(path[at] == '\\', "components are split by backslashes");
		at++;
		for (length = 0; path[at + length] != 0U && path[at + length] != '\\'; length++) {
		}
		if (length == 0U)
			break;
		child = 0;
		for (index = 0; index < node->child_count; index++) {
			for (unit = 0; unit < length; unit++) {
				if (node->children[index]->name[unit] != path[at + unit])
					break;
			}
			if (unit == length && node->children[index]->name[length] == 0U)
				child = node->children[index];
		}
		if (child == 0)
			return EFI_NOT_FOUND;
		node = child;
		at += length;
	}
	*file = &fat_open_node(from->volume, node)->protocol;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_close(
	EFI_FILE_PROTOCOL *self)
{
	struct fake_file *file;

	file = (struct fake_file *)self;
	expect(file->used, "closed once");
	file->used = 0;
	closes++;
	return EFI_SUCCESS;
}

/* The information of a node as the firmware writes it; returns its size. */
static UINTN
fat_info(
	const struct fake_node *node,
	void *buffer)
{
	EFI_FILE_INFO *info;
	CHAR16 *name;
	size_t units;
	UINTN size;

	for (units = 0; node->name[units] != 0U; units++) {
	}
	size = offsetof(EFI_FILE_INFO, FileName) + (units + 1U) * sizeof(CHAR16);
	if (buffer == 0)
		return size;
	info = buffer;
	memset(info, 0, size);
	info->Size = size;
	info->FileSize = node->size;
	info->ModificationTime = node->time;
	if (node->is_directory)
		info->Attribute = EFI_FILE_DIRECTORY;
	name = (CHAR16 *)(void *)((uint8_t *)buffer + offsetof(EFI_FILE_INFO, FileName));
	memcpy(name, node->name, (units + 1U) * sizeof(CHAR16));
	return size;
}

static EFI_STATUS EFIAPI
fake_file_read(
	EFI_FILE_PROTOCOL *self,
	UINTN *size,
	void *buffer)
{
	struct fake_file *file;
	struct fake_node endless;
	UINTN needed;

	file = (struct fake_file *)self;
	if (file->volume->fail_read_at == (int)file->next)
		return EFI_DEVICE_ERROR;
	if (file->volume->endless) {
		memset(&endless, 0, sizeof(endless));
		endless.name[0] = file->volume->endless_name[0];
		needed = fat_info(&endless, 0);
		if (*size < needed)
			return EFI_BUFFER_TOO_SMALL;
		*size = fat_info(&endless, buffer);
		return EFI_SUCCESS;
	}
	if (file->next >= file->node->child_count) {
		*size = 0;
		return EFI_SUCCESS;
	}
	needed = fat_info(file->node->children[file->next], 0);
	if (*size < needed)
		return EFI_BUFFER_TOO_SMALL;
	*size = fat_info(file->node->children[file->next], buffer);
	file->next++;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_get_info(
	EFI_FILE_PROTOCOL *self,
	const EFI_GUID *guid,
	UINTN *size,
	void *buffer)
{
	struct fake_file *file;
	UINTN needed;

	file = (struct fake_file *)self;
	expect(memcmp(guid, &EFI_FILE_INFO_ID, sizeof(*guid)) == 0, "file information");
	needed = fat_info(file->node, 0);
	if (*size < needed) {
		*size = needed;
		return EFI_BUFFER_TOO_SMALL;
	}
	*size = fat_info(file->node, buffer);
	return EFI_SUCCESS;
}
