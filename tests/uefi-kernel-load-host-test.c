/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the UEFI loader's reading of the kernel.
 *
 * It builds bootloader/uefi/bootx64.c into the program and gives it a fake
 * firmware: page and pool allocations, a FAT volume's files, and block
 * devices holding UFS images.  Every allocation and every open file is
 * counted, so a failure that leaves something behind is seen.
 *
 *   uefi-kernel-load-host-test --write-kernel FILE SEED
 *   uefi-kernel-load-host-test ROOT-A.img ROOT-B.img
 *
 * The expected operations and statuses are written by hand.
 */

#define _GNU_SOURCE

#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define efi_main loader_efi_main
#include "bootloader/uefi/bootx64.c"
#undef efi_main

/* The transition code the loader copies, which this test never runs. */
unsigned char zbl_transition_start[4];
unsigned char zbl_transition_quiet[4];
unsigned char zbl_transition_end[4];

/* The made kernel: where its segment lies in the file and how long it is. */
#define KERNEL_SEGMENT_OFFSET	0x2000U
#define KERNEL_SEGMENT_BYTES	(200U * 1024U)
#define KERNEL_SEGMENT_ZERO	0x3000U
#define KERNEL_FILE_BYTES	(KERNEL_SEGMENT_OFFSET + KERNEL_SEGMENT_BYTES)

/* The bytes of one made device path: four nodes and the end. */
#define DEVICE_PATH_BYTES	128U

/* The disks the fake firmware shows. */
#define FAKE_DISKS		4U

/* The disks' places in the table. */
#define DISK_ESP		0U
#define DISK_ROOT_A		1U
#define DISK_ROOT_B		2U
#define DISK_SPARE		3U

/* The allocations the fake firmware follows at once. */
#define FAKE_RECORDS		64U

/* The console text one case may print. */
#define CONSOLE_BYTES		16384U

/* One allocation the loader holds. */
struct fake_record {
	void *address;
	UINTN amount;
	int used;
};

/* One block device with the partition path the firmware names it by. */
struct fake_disk {
	EFI_BLOCK_IO_PROTOCOL block;
	EFI_BLOCK_IO_MEDIA media;
	uint8_t device_path[DEVICE_PATH_BYTES];
	uint8_t *image;
	uint64_t image_bytes;
	int present;
	int no_protocol;
	int null_protocol;
	int null_media;
	int null_read;
};

/* One file of the fake FAT volume. */
struct fake_entry {
	const char *name;
	const uint8_t *bytes;
	UINT64 length;
	UINT64 reported_length;
	int directory;
};

/* One open file or the volume's root. */
struct fake_file {
	EFI_FILE_PROTOCOL protocol;
	const struct fake_entry *entry;
	UINT64 position;
	int close_fails;
};

/* What the fake firmware holds: taken before a call and compared after. */
struct fake_counts {
	int open_files;
	int pages;
	int pools;
};

/* The PARTUUIDs of the two root partitions, and one no partition has. */
static const uint8_t uuid_a[16] = { 0xa1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t uuid_b[16] = { 0xb2, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t uuid_none[16] = { 0xc3, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* The allocations, and the frees of what was never allocated. */
static struct fake_record page_records[FAKE_RECORDS];
static struct fake_record pool_records[FAKE_RECORDS];
static int bad_frees;

/* The files open now, the FAT volume's root included. */
static int open_files;

/* The faults of the firmware. */
static int refuse_linked_pages;
static int refuse_all_pages;
static int fail_block_search;
static unsigned fat_reads;
static unsigned fat_failing_read;
static int fail_every_block_read;
static int failing_block_disk;
static uint64_t failing_block;
static int fail_kernel_close;

/* The disks, and the images of the two root partitions. */
static struct fake_disk disks[FAKE_DISKS];
static uint8_t *image_a;
static uint8_t *image_b;
static uint64_t image_a_bytes;
static uint64_t image_b_bytes;

/* The two kernels, with seeds 1 and 2, as the FAT volume and the roots hold them. */
static uint8_t kernel_one[KERNEL_FILE_BYTES];
static uint8_t kernel_two[KERNEL_FILE_BYTES];

/* The files of the FAT volume. */
static uint8_t junk_bytes[4096];
static uint8_t small_bytes[100];
static struct fake_entry fat_entries[] = {
	{ "vmunix", kernel_one, KERNEL_FILE_BYTES, KERNEL_FILE_BYTES, 0 },
	{ "junk", junk_bytes, sizeof(junk_bytes), sizeof(junk_bytes), 0 },
	{ "small", small_bytes, sizeof(small_bytes), sizeof(small_bytes), 0 },
	{ "huge", junk_bytes, sizeof(junk_bytes), 0x04000001ULL, 0 },
	{ "boot", junk_bytes, 0, 0, 1 },
	{ "other", junk_bytes, 16, 16, 0 }
};

/* What the loader has printed since the case began. */
static char console_text[CONSOLE_BYTES];
static size_t console_used;

/* The firmware's tables. */
static EFI_BOOT_SERVICES boot_services;
static EFI_SYSTEM_TABLE system_table;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL text_output;

/* The loader's state for one case. */
static struct loader_context loader;
static struct discovered_volume volume;
static struct zbl_uefi_kern_config config;
static struct zbl_elf64_plan load_plan;
static EFI_PHYSICAL_ADDRESS kernel_home;
static UINTN kernel_home_pages;
static struct loader_failure failure;

/* The boot disk's own partition path, which the root partitions are compared with. */
static uint8_t esp_path[DEVICE_PATH_BYTES];

/* How many failures and checks were made. */
static unsigned failures_checked;
static unsigned checks_failed;

static void check(int condition, const char *name, const char *what);
static struct fake_counts counts_now(void);
static int record_add(struct fake_record *records, void *address, UINTN amount);
static EFI_STATUS EFIAPI fake_allocate_pages(int type, int memory_type, UINTN pages, EFI_PHYSICAL_ADDRESS *address);
static EFI_STATUS EFIAPI fake_free_pages(EFI_PHYSICAL_ADDRESS address, UINTN pages);
static EFI_STATUS EFIAPI fake_allocate_pool(int memory_type, UINTN amount, void **pool);
static EFI_STATUS EFIAPI fake_free_pool(void *pool);
static EFI_STATUS EFIAPI fake_get_memory_map(UINTN *map_size, EFI_MEMORY_DESCRIPTOR *map, UINTN *map_key, UINTN *descriptor_size, UINT32 *descriptor_version);
static EFI_STATUS EFIAPI fake_locate_handle_buffer(int search, const EFI_GUID *protocol, void *key, UINTN *count, EFI_HANDLE **handles);
static EFI_STATUS EFIAPI fake_read_blocks(EFI_BLOCK_IO_PROTOCOL *block, UINT32 media_id, UINT64 lba, UINTN amount, void *buffer);
static EFI_STATUS EFIAPI fake_handle_protocol(EFI_HANDLE handle, const EFI_GUID *protocol, void **interface);
static EFI_STATUS EFIAPI fake_connect_controller(EFI_HANDLE controller, EFI_HANDLE *driver, void *remaining, BOOLEAN recursive);
static EFI_STATUS EFIAPI fake_output_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *output, const CHAR16 *string);
static EFI_STATUS EFIAPI fake_close(EFI_FILE_PROTOCOL *protocol);
static EFI_STATUS EFIAPI fake_read(EFI_FILE_PROTOCOL *protocol, UINTN *amount, void *buffer);
static EFI_STATUS EFIAPI fake_set_position(EFI_FILE_PROTOCOL *protocol, UINT64 position);
static EFI_STATUS EFIAPI fake_get_info(EFI_FILE_PROTOCOL *protocol, const EFI_GUID *type, UINTN *amount, void *buffer);
static struct fake_file *make_file(const struct fake_entry *entry);
static EFI_STATUS EFIAPI fake_open(EFI_FILE_PROTOCOL *directory, EFI_FILE_PROTOCOL **file, const CHAR16 *path, UINT64 mode, UINT64 attributes);
static void write_kernel_bytes(uint8_t *file, uint8_t seed);
static void put_le(uint8_t *bytes, uint64_t value, unsigned width);
static void make_device_path(uint8_t *path, unsigned disk, unsigned partition, const uint8_t *signature);
static void make_world(void);
static void reset_faults(void);
static void set_disk(unsigned index, uint8_t *image, uint64_t image_bytes, unsigned disk, unsigned partition, const uint8_t *signature);
static void configure(const char *kernel_path, const char *parameters, int on_root, const uint8_t *uuid);
static void configure_fat(void);
static void configure_root(void);
static EFI_STATUS run_load(void);
static void expect_failure(const char *name, const char *operation, EFI_STATUS status);
static void expect_success(const char *name, const uint8_t *kernel);
static void expect_root_failure(const char *name, const char *reason);
static void release_loaded(const char *name);
static void retry_fat(const char *name);
static void retry_root(const char *name);
static uint64_t find_block(const uint8_t *image, uint64_t image_bytes, const uint8_t *pattern);
static uint8_t *read_image(const char *path, uint64_t *bytes);
static void test_fat_failures(void);
static void test_root_failures(void);
static void test_root_reads(void);
static void test_partition_change(void);
static void test_volume_stays_open(void);
static void test_logo(void);

/* Checks one condition, telling which case failed it. */
static void
check(
	int condition,
	const char *name,
	const char *what)
{
	/* A condition that holds is not reported. */
	if (condition)
		return;

	printf("FAIL: %s: %s\n", name, what);
	checks_failed++;
}

/* Counts what the loader holds. */
static struct fake_counts
counts_now(
	void)
{
	struct fake_counts counts;
	unsigned index;

	counts.open_files = open_files;
	counts.pages = 0;
	counts.pools = 0;

	/* Counts the allocations still held. */
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (page_records[index].used)
			counts.pages++;
		if (pool_records[index].used)
			counts.pools++;
	}

	/* Reports what is held. */
	return counts;
}

/* Keeps an allocation in a table; returns 0 when the table is full. */
static int
record_add(
	struct fake_record *records,
	void *address,
	UINTN amount)
{
	unsigned index;

	/* Takes the first free slot. */
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!records[index].used) {
			records[index].address = address;
			records[index].amount = amount;
			records[index].used = 1;
			return 1;
		}
	}

	/* Reports a full table. */
	return 0;
}

/* Allocates pages, at the address asked for when the type says so. */
static EFI_STATUS EFIAPI
fake_allocate_pages(
	int type,
	int memory_type,
	UINTN pages,
	EFI_PHYSICAL_ADDRESS *address)
{
	void *mapped;
	int flags;
	int added;

	(void)memory_type;

	/* The faults refuse the request. */
	if (refuse_all_pages)
		return EFI_OUT_OF_RESOURCES;
	if (refuse_linked_pages && type == AllocateAddress && *address == 0x200000ULL)
		return EFI_NOT_FOUND;

	/* Maps the pages, exactly where asked for an address. */
	flags = MAP_PRIVATE | MAP_ANONYMOUS;
	if (type == AllocateAddress)
		flags |= MAP_FIXED_NOREPLACE;
	mapped = mmap(type == AllocateAddress ? (void *)(uintptr_t)*address : 0,
		      pages * PAGE_SIZE,
		      PROT_READ | PROT_WRITE,
		      flags,
		      -1,
		      0);
	if (mapped == MAP_FAILED)
		return EFI_NOT_FOUND;

	/* Keeps the allocation for the free. */
	added = record_add(page_records, mapped, pages);
	if (!added)
		return EFI_OUT_OF_RESOURCES;

	*address = (EFI_PHYSICAL_ADDRESS)(uintptr_t)mapped;
	return EFI_SUCCESS;
}

/* Frees pages that were allocated. */
static EFI_STATUS EFIAPI
fake_free_pages(
	EFI_PHYSICAL_ADDRESS address,
	UINTN pages)
{
	unsigned index;

	/* Finds the allocation and gives the memory back. */
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!page_records[index].used)
			continue;
		if (page_records[index].address != (void *)(uintptr_t)address)
			continue;
		if (page_records[index].amount != pages)
			continue;

		(void)munmap(page_records[index].address, pages * PAGE_SIZE);
		page_records[index].used = 0;
		return EFI_SUCCESS;
	}

	/* Counts a free of what was not held. */
	bad_frees++;
	return EFI_INVALID_PARAMETER;
}

/* Allocates pool storage. */
static EFI_STATUS EFIAPI
fake_allocate_pool(
	int memory_type,
	UINTN amount,
	void **pool)
{
	void *storage;
	int added;

	(void)memory_type;

	/* Allocates and keeps the storage. */
	storage = malloc(amount);
	if (storage == 0)
		return EFI_OUT_OF_RESOURCES;

	added = record_add(pool_records, storage, amount);
	if (!added) {
		free(storage);
		return EFI_OUT_OF_RESOURCES;
	}

	*pool = storage;
	return EFI_SUCCESS;
}

/* Frees pool storage that was allocated. */
static EFI_STATUS EFIAPI
fake_free_pool(
	void *pool)
{
	unsigned index;

	/* Finds the allocation and gives the memory back. */
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!pool_records[index].used)
			continue;
		if (pool_records[index].address != pool)
			continue;

		free(pool);
		pool_records[index].used = 0;
		return EFI_SUCCESS;
	}

	/* Counts a free of what was not held. */
	bad_frees++;
	return EFI_INVALID_PARAMETER;
}

/* Reports a map of one conventional range of 256 MiB from 2 MiB. */
static EFI_STATUS EFIAPI
fake_get_memory_map(
	UINTN *map_size,
	EFI_MEMORY_DESCRIPTOR *map,
	UINTN *map_key,
	UINTN *descriptor_size,
	UINT32 *descriptor_version)
{
	*descriptor_size = sizeof(*map);
	*descriptor_version = 1U;
	*map_key = 1U;

	/* Asks for room when there is not enough. */
	if (map == 0 || *map_size < sizeof(*map)) {
		*map_size = sizeof(*map);
		return EFI_BUFFER_TOO_SMALL;
	}

	memset(map, 0, sizeof(*map));
	map->Type = EfiConventionalMemory;
	map->PhysicalStart = 0x200000ULL;
	map->NumberOfPages = 0x10000ULL;
	*map_size = sizeof(*map);
	return EFI_SUCCESS;
}

/* Gives the list of the block devices, or of every handle. */
static EFI_STATUS EFIAPI
fake_locate_handle_buffer(
	int search,
	const EFI_GUID *protocol,
	void *key,
	UINTN *count,
	EFI_HANDLE **handles)
{
	EFI_STATUS status;
	EFI_HANDLE *list;
	UINTN used;
	unsigned index;

	(void)protocol;
	(void)key;

	/* The fault hides the block devices. */
	if (search == ByProtocol && fail_block_search)
		return EFI_NOT_FOUND;

	status = fake_allocate_pool(EfiLoaderData, FAKE_DISKS * sizeof(*list), (void **)&list);
	if (EFI_ERROR(status))
		return status;

	/* Lists the disks that are present. */
	used = 0;
	for (index = 0; index < FAKE_DISKS; index++) {
		if (disks[index].present) {
			list[used] = &disks[index];
			used++;
		}
	}

	*count = used;
	*handles = list;
	return EFI_SUCCESS;
}

/* Reads blocks of a disk's image. */
static EFI_STATUS EFIAPI
fake_read_blocks(
	EFI_BLOCK_IO_PROTOCOL *block,
	UINT32 media_id,
	UINT64 lba,
	UINTN amount,
	void *buffer)
{
	struct fake_disk *disk;

	(void)media_id;

	disk = (struct fake_disk *)block;

	/* The faults stop the read. */
	if (fail_every_block_read)
		return EFI_DEVICE_ERROR;
	if (failing_block_disk == (int)(disk - disks) && lba == failing_block)
		return EFI_DEVICE_ERROR;

	/* Reads past the image are refused. */
	if (disk->image == 0 || lba * 512U + amount > disk->image_bytes)
		return EFI_DEVICE_ERROR;

	memcpy(buffer, disk->image + lba * 512U, amount);
	return EFI_SUCCESS;
}

/* Gives a disk's protocols. */
static EFI_STATUS EFIAPI
fake_handle_protocol(
	EFI_HANDLE handle,
	const EFI_GUID *protocol,
	void **interface)
{
	struct fake_disk *disk;
	int is_path;

	disk = handle;
	is_path = memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0;

	/* The device path of the partition. */
	if (is_path) {
		*interface = disk->device_path;
		return EFI_SUCCESS;
	}

	/* The block device, with the faults applied to it. */
	if (disk->no_protocol)
		return EFI_UNSUPPORTED;

	disk->block.Media = &disk->media;
	if (disk->null_media)
		disk->block.Media = 0;
	disk->block.ReadBlocks = fake_read_blocks;
	if (disk->null_read)
		disk->block.ReadBlocks = 0;

	*interface = &disk->block;
	if (disk->null_protocol)
		*interface = 0;
	return EFI_SUCCESS;
}

/* Connects nothing: every disk is connected already. */
static EFI_STATUS EFIAPI
fake_connect_controller(
	EFI_HANDLE controller,
	EFI_HANDLE *driver,
	void *remaining,
	BOOLEAN recursive)
{
	(void)controller;
	(void)driver;
	(void)remaining;
	(void)recursive;

	return EFI_SUCCESS;
}

/* Keeps the loader's console text. */
static EFI_STATUS EFIAPI
fake_output_string(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *output,
	const CHAR16 *string)
{
	(void)output;

	/* Narrows the text, dropping what no longer fits. */
	while (*string != 0 && console_used + 1U < sizeof(console_text)) {
		console_text[console_used] = (char)*string;
		console_used++;
		string++;
	}

	console_text[console_used] = '\0';
	return EFI_SUCCESS;
}

/* Closes one file or the root. */
static EFI_STATUS EFIAPI
fake_close(
	EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;
	int fails;

	file = (struct fake_file *)protocol;
	fails = file->close_fails;
	open_files--;
	free(file);

	/* The fault makes the close report an error, the file gone all the same. */
	if (fails)
		return EFI_DEVICE_ERROR;

	return EFI_SUCCESS;
}

/* Reads a file from its position. */
static EFI_STATUS EFIAPI
fake_read(
	EFI_FILE_PROTOCOL *protocol,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	UINT64 left;

	file = (struct fake_file *)protocol;

	/* The fault fails one read by its number. */
	fat_reads++;
	if (fat_reads == fat_failing_read)
		return EFI_DEVICE_ERROR;

	left = 0;
	if (file->position < file->entry->length)
		left = file->entry->length - file->position;
	if (*amount > left)
		*amount = (UINTN)left;

	memcpy(buffer, file->entry->bytes + file->position, *amount);
	file->position += *amount;
	return EFI_SUCCESS;
}

/* Moves a file's position. */
static EFI_STATUS EFIAPI
fake_set_position(
	EFI_FILE_PROTOCOL *protocol,
	UINT64 position)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	file->position = position;
	return EFI_SUCCESS;
}

/* Reports a file's size and whether it is a directory. */
static EFI_STATUS EFIAPI
fake_get_info(
	EFI_FILE_PROTOCOL *protocol,
	const EFI_GUID *type,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	EFI_FILE_INFO *info;
	UINTN required;

	(void)type;

	file = (struct fake_file *)protocol;
	required = __builtin_offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16);

	/* Asks for room when there is not enough. */
	if (buffer == 0 || *amount < required) {
		*amount = required;
		return EFI_BUFFER_TOO_SMALL;
	}

	info = buffer;
	memset(info, 0, required);
	info->Size = required;
	info->FileSize = file->entry->reported_length;
	if (file->entry->directory)
		info->Attribute = EFI_FILE_DIRECTORY;
	*amount = required;
	return EFI_SUCCESS;
}

/* Makes one open file or root. */
static struct fake_file *
make_file(
	const struct fake_entry *entry)
{
	struct fake_file *file;

	file = calloc(1, sizeof(*file));
	if (file == 0) {
		printf("FAIL: no memory\n");
		exit(1);
	}

	file->protocol.Open = fake_open;
	file->protocol.Close = fake_close;
	file->protocol.Read = fake_read;
	file->protocol.SetPosition = fake_set_position;
	file->protocol.GetInfo = fake_get_info;
	file->entry = entry;
	open_files++;
	return file;
}

/* Opens a file of the FAT volume by its name. */
static EFI_STATUS EFIAPI
fake_open(
	EFI_FILE_PROTOCOL *directory,
	EFI_FILE_PROTOCOL **file,
	const CHAR16 *path,
	UINT64 mode,
	UINT64 attributes)
{
	struct fake_file *opened;
	char name[64];
	size_t used;
	unsigned index;

	(void)directory;
	(void)mode;
	(void)attributes;

	/* Narrows the path, without its leading backslash. */
	if (*path == '\\')
		path++;
	for (used = 0; path[used] != 0 && used + 1U < sizeof(name); used++)
		name[used] = (char)path[used];
	name[used] = '\0';

	/* Finds the file. */
	for (index = 0; index < sizeof(fat_entries) / sizeof(fat_entries[0]); index++) {
		if (strcmp(fat_entries[index].name, name) != 0)
			continue;

		opened = make_file(&fat_entries[index]);
		opened->close_fails = fail_kernel_close;
		*file = &opened->protocol;
		return EFI_SUCCESS;
	}

	/* Reports a name the volume does not have. */
	return EFI_NOT_FOUND;
}

/* Writes a little-endian number. */
static void
put_le(
	uint8_t *bytes,
	uint64_t value,
	unsigned width)
{
	unsigned index;

	/* Writes the low byte first. */
	for (index = 0; index < width; index++)
		bytes[index] = (uint8_t)(value >> (index * 8U));
}

/*
 * Makes a small ELF64 kernel of one PT_LOAD segment, linked where the amd64
 * loader expects it, whose bytes are numbers counted from the seed.
 */
static void
write_kernel_bytes(
	uint8_t *file,
	uint8_t seed)
{
	uint64_t virtual_address;
	uint8_t *program;
	uint32_t word;

	memset(file, 0, KERNEL_FILE_BYTES);
	virtual_address = AMD64_KERNEL_LINK_VIRT_BASE + AMD64_KERNEL_LINK_PHYS_START;

	/* The file header: an x86-64 executable with one program header after it. */
	memcpy(file, "\177ELF\2\1\1", 7);
	put_le(file + 16, 2, 2);
	put_le(file + 18, 62, 2);
	put_le(file + 20, 1, 4);
	put_le(file + 24, virtual_address, 8);
	put_le(file + 32, 64, 8);
	put_le(file + 52, 64, 2);
	put_le(file + 54, 56, 2);
	put_le(file + 56, 1, 2);

	/* The PT_LOAD segment, read and executed, with zeros past its file part. */
	program = file + 64;
	put_le(program + 0, 1, 4);
	put_le(program + 4, 5, 4);
	put_le(program + 8, KERNEL_SEGMENT_OFFSET, 8);
	put_le(program + 16, virtual_address, 8);
	put_le(program + 24, AMD64_KERNEL_LINK_PHYS_START, 8);
	put_le(program + 32, KERNEL_SEGMENT_BYTES, 8);
	put_le(program + 40, KERNEL_SEGMENT_BYTES + KERNEL_SEGMENT_ZERO, 8);
	put_le(program + 48, 0x1000, 8);

	/* The segment's bytes. */
	for (word = 0; word < KERNEL_SEGMENT_BYTES / 4U; word++)
		put_le(file + KERNEL_SEGMENT_OFFSET + word * 4U, ((uint32_t)seed << 24) + word, 4);
}

/* Builds the device path of a GPT partition: ACPI, PCI, SATA disk, HD(). */
static void
make_device_path(
	uint8_t *path,
	unsigned disk,
	unsigned partition,
	const uint8_t *signature)
{
	uint8_t *node;

	memset(path, 0, DEVICE_PATH_BYTES);
	node = path;

	/* The ACPI node. */
	node[0] = 2;
	node[1] = 1;
	node[2] = 12;
	node += 12;

	/* The PCI node. */
	node[0] = 1;
	node[1] = 1;
	node[2] = 6;
	node += 6;

	/* The SATA node, whose port tells the disks apart. */
	node[0] = 3;
	node[1] = 18;
	node[2] = 10;
	node[4] = (uint8_t)disk;
	node += 10;

	/* The HD() node: partition number, start, size, signature and the GPT types. */
	node[0] = 4;
	node[1] = 1;
	node[2] = 42;
	put_le(node + 4, partition, 4);
	put_le(node + 8, 2048U * partition, 8);
	put_le(node + 16, 32768U, 8);
	memcpy(node + 24, signature, 16);
	node[40] = 2;
	node[41] = 2;
	node += 42;

	/* The end of the path. */
	node[0] = 0x7f;
	node[1] = 0xff;
	node[2] = 4;
}

/* Puts one disk partition in the table. */
static void
set_disk(
	unsigned index,
	uint8_t *image,
	uint64_t image_bytes,
	unsigned disk,
	unsigned partition,
	const uint8_t *signature)
{
	struct fake_disk *slot;

	slot = &disks[index];
	memset(slot, 0, sizeof(*slot));
	slot->present = 1;
	slot->image = image;
	slot->image_bytes = image_bytes;
	slot->media.MediaId = 7U;
	slot->media.MediaPresent = 1;
	slot->media.LogicalPartition = 1;
	slot->media.BlockSize = 512U;
	slot->media.IoAlign = 0U;
	slot->media.LastBlock = image_bytes / 512U - 1U;

	/* The protocol a loader keeps stays usable, as a firmware's does. */
	slot->block.Media = &slot->media;
	slot->block.ReadBlocks = fake_read_blocks;
	make_device_path(slot->device_path, disk, partition, signature);
}

/* Clears every fault and puts the good disks back. */
static void
reset_faults(
	void)
{
	static const uint8_t esp_signature[16] = { 0xee };

	refuse_linked_pages = 0;
	refuse_all_pages = 0;
	fail_block_search = 0;
	fat_reads = 0;
	fat_failing_read = 0;
	fail_every_block_read = 0;
	failing_block_disk = -1;
	failing_block = 0;
	fail_kernel_close = 0;

	/* The boot disk holds the ESP and the two roots; the spare is not there. */
	memset(disks, 0, sizeof(disks));
	set_disk(DISK_ESP, image_a, image_a_bytes, 0, 1, esp_signature);
	set_disk(DISK_ROOT_A, image_a, image_a_bytes, 0, 2, uuid_a);
	set_disk(DISK_ROOT_B, image_b, image_b_bytes, 0, 3, uuid_b);
	make_device_path(esp_path, 0, 1, esp_signature);
}

/* Starts a case as a fresh loader: faults cleared, the volume's root open. */
static void
make_world(
	void)
{
	struct fake_file *root;
	enum zbl_uefi_device_path_result parsed;

	reset_faults();

	/* Closes the root the case before left open. */
	if (volume.root != 0)
		(void)volume.root->Close(volume.root);

	memset(&volume, 0, sizeof(volume));
	memset(&root_partition, 0, sizeof(root_partition));
	memset(&config, 0, sizeof(config));
	memset(&loader, 0, sizeof(loader));
	loader.system = &system_table;
	loader.boot = &boot_services;
	root = make_file(0);
	volume.root = &root->protocol;
	parsed = zbl_uefi_partition_path_parse(esp_path, sizeof(esp_path), &volume.path);
	check(parsed == ZBL_UEFI_DEVICE_PATH_OK, "world", "the boot partition's path parses");
	console_used = 0;
	console_text[0] = '\0';
}

/* Sets the configuration the loader goes by. */
static void
configure(
	const char *kernel_path,
	const char *parameters,
	int on_root,
	const uint8_t *uuid)
{
	memset(&config, 0, sizeof(config));
	strcpy(config.kernel_path, kernel_path);
	config.parameter_record.length = (uint16_t)strlen(parameters);
	memcpy(config.parameter_record.text, parameters, strlen(parameters) + 1U);
	volume.root_files.kernel_on_root = on_root;
	volume.root_files.logo_on_root = 0;
	if (uuid != 0)
		memcpy(volume.root_files.partuuid, uuid, 16);
}

/* A good configuration with the kernel on the FAT volume. */
static void
configure_fat(
	void)
{
	configure("vmunix", "", 0, 0);
}

/* A good configuration with the kernel on the first root partition. */
static void
configure_root(
	void)
{
	configure("boot/vmunix", "", 1, uuid_a);
}

/* Loads the kernel as the loader does. */
static EFI_STATUS
run_load(
	void)
{
	EFI_STATUS status;

	fat_reads = 0;
	status = load_kernel(&loader, &volume, &config, &load_plan, &kernel_home, &kernel_home_pages, &failure);
	return status;
}

/* Loads the kernel and requires the failure, with nothing left behind. */
static void
expect_failure(
	const char *name,
	const char *operation,
	EFI_STATUS status)
{
	struct fake_counts before;
	struct fake_counts after;
	EFI_STATUS got;
	int frees_before;

	before = counts_now();
	frees_before = bad_frees;
	memset(&failure, 0x5a, sizeof(failure));
	got = run_load();
	after = counts_now();

	check(got == status, name, "the returned status");
	check(failure.status == status, name, "the failure's status");
	check(strcmp(failure.operation, operation) == 0, name, "the failure's operation");
	if (strcmp(failure.operation, operation) != 0)
		printf("  got \"%.79s\"\n", failure.operation);
	check(after.open_files == before.open_files, name, "files left open");
	check(after.pages == before.pages, name, "pages left allocated");
	check(after.pools == before.pools, name, "pool left allocated");
	check(bad_frees == frees_before, name, "a free of nothing");
	check(volume.root != 0, name, "the volume stays open");
	failures_checked++;
}

/* Loads the kernel and requires success, then compares what was loaded. */
static void
expect_success(
	const char *name,
	const uint8_t *kernel)
{
	struct fake_counts before;
	struct fake_counts after;
	struct loader_failure untouched;
	const uint8_t *home;
	EFI_STATUS got;
	size_t index;
	int zeroed;

	before = counts_now();
	memset(&failure, 0x5a, sizeof(failure));
	memset(&untouched, 0x5a, sizeof(untouched));
	got = run_load();
	after = counts_now();

	check(got == EFI_SUCCESS, name, "the load succeeds");
	if (got != EFI_SUCCESS) {
		printf("  got \"%.79s\"\n", failure.operation);
		return;
	}

	check(memcmp(&failure, &untouched, sizeof(failure)) == 0, name, "the failure is left alone");
	check(after.open_files == before.open_files, name, "files left open");
	check(after.pages == before.pages + 1, name, "one page allocation, the kernel's");
	check(after.pools == before.pools, name, "pool left allocated");
	check(volume.root != 0, name, "the volume stays open");

	/* The segment is at its place, and the zeros after it. */
	home = (const uint8_t *)(uintptr_t)load_plan.segment[0].physical;
	check(memcmp(home, kernel + KERNEL_SEGMENT_OFFSET, KERNEL_SEGMENT_BYTES) == 0, name, "the kernel's bytes");
	zeroed = 1;
	for (index = 0; index < KERNEL_SEGMENT_ZERO; index++) {
		if (home[KERNEL_SEGMENT_BYTES + index] != 0)
			zeroed = 0;
	}

	check(zeroed, name, "the zeros past the file part");
	release_loaded(name);
}

/* Gives the loaded kernel's pages back, as a later boot step would not. */
static void
release_loaded(
	const char *name)
{
	EFI_STATUS status;

	status = fake_free_pages(kernel_home, kernel_home_pages);
	check(status == EFI_SUCCESS, name, "the kernel's pages are the allocation");
}

/* After a failure, a good configuration on the same volume loads. */
static void
retry_fat(
	const char *name)
{
	reset_faults();
	configure_fat();
	expect_success(name, kernel_one);
}

/* After a failure, a good configuration on the root loads. */
static void
retry_root(
	const char *name)
{
	reset_faults();
	configure_root();
	expect_success(name, kernel_one);
}

/* Finds the first 512-byte block of an image that starts with the pattern. */
static uint64_t
find_block(
	const uint8_t *image,
	uint64_t image_bytes,
	const uint8_t *pattern)
{
	uint64_t offset;

	/* Looks at every block's first bytes. */
	for (offset = 0; offset + 512U <= image_bytes; offset += 512U) {
		if (memcmp(image + offset, pattern, 64) == 0)
			return offset / 512U;
	}

	printf("FAIL: a pattern is not in the image\n");
	exit(1);
}

/* Reads a UFS image into memory. */
static uint8_t *
read_image(
	const char *path,
	uint64_t *bytes)
{
	FILE *stream;
	uint8_t *image;
	long length;
	size_t got;

	stream = fopen(path, "rb");
	if (stream == 0) {
		printf("FAIL: %s cannot be read\n", path);
		exit(1);
	}

	(void)fseek(stream, 0, SEEK_END);
	length = ftell(stream);
	(void)fseek(stream, 0, SEEK_SET);
	image = malloc((size_t)length);
	if (image == 0) {
		printf("FAIL: no memory\n");
		exit(1);
	}

	got = fread(image, 1, (size_t)length, stream);
	(void)fclose(stream);
	if (got != (size_t)length) {
		printf("FAIL: %s is short\n", path);
		exit(1);
	}

	*bytes = (uint64_t)length;
	return image;
}

/* The failures of a kernel on the FAT volume. */
static void
test_fat_failures(
	void)
{
	make_world();
	configure("vmunix-x", "", 0, 0);
	expect_failure("missing kernel", "Open configured kernel", EFI_NOT_FOUND);
	retry_fat("retry after missing kernel");

	make_world();
	configure("boot", "", 0, 0);
	expect_failure("kernel is a directory", "Open configured kernel", EFI_UNSUPPORTED);
	retry_fat("retry after a directory");

	make_world();
	configure("small", "", 0, 0);
	expect_failure("kernel too small", "Validate kernel file", EFI_BAD_BUFFER_SIZE);
	retry_fat("retry after too small");

	make_world();
	configure("huge", "", 0, 0);
	expect_failure("kernel too large", "Validate kernel file", EFI_BAD_BUFFER_SIZE);
	retry_fat("retry after too large");

	make_world();
	configure_fat();
	fat_failing_read = 1;
	expect_failure("header unreadable", "Read ELF header", EFI_DEVICE_ERROR);
	retry_fat("retry after the header");

	make_world();
	configure("junk", "", 0, 0);
	expect_failure("not ELF", "Validate ELF64", EFI_LOAD_ERROR);
	retry_fat("retry after not ELF");

	make_world();
	configure("vmunix", "kernel_phys=zz", 0, 0);
	expect_failure("bad kernel_phys", "Parse kernel_phys", EFI_INVALID_PARAMETER);
	retry_fat("retry after kernel_phys");

	make_world();
	configure("vmunix", "kernel_phys=link", 0, 0);
	refuse_linked_pages = 1;
	expect_failure("linked address taken", "Place kernel", EFI_NOT_FOUND);
	retry_fat("retry after linked address");

	make_world();
	configure_fat();
	refuse_all_pages = 1;
	expect_failure("no memory", "Place kernel", EFI_NOT_FOUND);
	retry_fat("retry after no memory");

	make_world();
	configure_fat();
	fat_failing_read = 2;
	expect_failure("segment unreadable", "Read ELF segment", EFI_DEVICE_ERROR);
	retry_fat("retry after the segment");

	make_world();
	configure_fat();
	fail_kernel_close = 1;
	expect_failure("kernel close fails", "Close kernel volume", EFI_DEVICE_ERROR);
	retry_fat("retry after the close");
}

/* Expects a root partition's failure, the root closed again, then a good load. */
static void
expect_root_failure(
	const char *name,
	const char *reason)
{
	char operation[128];

	(void)snprintf(operation, sizeof(operation), "loader: kernel UFS %s", reason);
	expect_failure(name, operation, EFI_LOAD_ERROR);
	check(root_partition.mounted == 0, name, "the root is not open");
	retry_root(name);
}

/* The failures of the root partition: every reason it can be refused for. */
static void
test_root_failures(
	void)
{
	make_world();
	configure_root();
	fail_block_search = 1;
	expect_root_failure("no block devices", "no block devices");

	make_world();
	configure_root();
	set_disk(DISK_SPARE, image_a, image_a_bytes, 1, 1, uuid_a);
	expect_root_failure("duplicate on another disk", "duplicate PARTUUID");

	make_world();
	configure("boot/vmunix", "", 1, uuid_none);
	expect_root_failure("no such partition", "root partition not found");

	make_world();
	configure_root();
	set_disk(DISK_SPARE, image_a, image_a_bytes, 0, 4, uuid_a);
	expect_root_failure("duplicate on the boot disk", "duplicate PARTUUID");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].no_protocol = 1;
	expect_root_failure("no protocol", "no block device");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].null_protocol = 1;
	expect_root_failure("null protocol", "no block device");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].null_media = 1;
	expect_root_failure("null media", "no block device");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].null_read = 1;
	expect_root_failure("no read", "no block device");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].media.MediaPresent = 0;
	expect_root_failure("media absent", "no partition medium");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].media.LogicalPartition = 0;
	expect_root_failure("not a partition", "no partition medium");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].media.BlockSize = 1024U;
	expect_root_failure("block size 1024", "unsupported block size");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].media.IoAlign = 8192U;
	expect_root_failure("alignment 8192", "unsupported alignment");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].media.LastBlock = UINT64_MAX;
	expect_root_failure("huge medium", "unsupported size");

	make_world();
	configure_root();
	disks[DISK_ROOT_A].image = calloc(1, (size_t)image_a_bytes);
	expect_failure("not UFS", "loader: kernel UFS not UFS", EFI_LOAD_ERROR);
	check(root_partition.mounted == 0, "not UFS", "the root is not open");
	free(disks[DISK_ROOT_A].image);
	retry_root("retry after not UFS");

	make_world();
	configure_root();
	fail_every_block_read = 1;
	expect_root_failure("superblock unreadable", "read error");

	make_world();
	configure("boot/none", "", 1, uuid_a);
	expect_failure("not on the root", "loader: kernel UFS not found", EFI_LOAD_ERROR);
	check(root_partition.mounted == 1, "not on the root", "the root stays open");
	retry_root("retry after not on the root");
}

/* A read error on the root after the file is found. */
static void
test_root_reads(
	void)
{
	uint64_t header_block;
	uint64_t segment_block;

	header_block = find_block(image_a, image_a_bytes, kernel_one);
	segment_block = find_block(image_a, image_a_bytes, kernel_one + KERNEL_SEGMENT_OFFSET);

	make_world();
	configure_root();
	failing_block_disk = (int)DISK_ROOT_A;
	failing_block = header_block;
	expect_failure("root header unreadable", "Read ELF header", EFI_DEVICE_ERROR);
	retry_root("retry after the root header");

	make_world();
	configure_root();
	failing_block_disk = (int)DISK_ROOT_A;
	failing_block = segment_block;
	expect_failure("root segment unreadable", "Read ELF segment", EFI_DEVICE_ERROR);
	retry_root("retry after the root segment");
}

/* The root opened for one PARTUUID, then the configuration names another. */
static void
test_partition_change(
	void)
{
	make_world();
	configure_root();
	expect_success("first root", kernel_one);
	configure("boot/vmunix", "", 1, uuid_b);
	expect_success("second root", kernel_two);
	configure("boot/vmunix", "", 1, uuid_a);
	expect_success("first root again", kernel_one);

	/* A partition that is not there closes the root; the old one opens again. */
	configure("boot/vmunix", "", 1, uuid_none);
	expect_failure("change to none", "loader: kernel UFS root partition not found", EFI_LOAD_ERROR);
	check(root_partition.mounted == 0, "change to none", "the root is not open");
	configure_root();
	expect_success("root after none", kernel_one);
}

/* After a success, the volume and the root still open other files. */
static void
test_volume_stays_open(
	void)
{
	static const CHAR16 other[] = { '\\', 'o', 't', 'h', 'e', 'r', 0 };
	EFI_FILE_PROTOCOL *file;
	struct boot_file marker;
	EFI_STATUS status;

	make_world();
	configure_fat();
	expect_success("load before reading", kernel_one);
	file = 0;
	status = volume.root->Open(volume.root, &file, other, EFI_FILE_MODE_READ, 0);
	check(status == EFI_SUCCESS && file != 0, "volume after load", "another file opens");
	if (status == EFI_SUCCESS)
		(void)file->Close(file);

	make_world();
	configure_root();
	expect_success("load from the root before reading", kernel_one);
	check(root_partition.mounted == 1, "root after load", "the root stays open");
	memset(&failure, 0x5a, sizeof(failure));
	status = boot_file_open(&loader, &volume, "etc/zedbsd-root", 1, &marker, &failure);
	check(status == EFI_SUCCESS, "root after load", "another file opens");
}

/* A logo the root partition does not give is not an error. */
static void
test_logo(
	void)
{
	struct zbl6_framebuffer framebuffer;
	struct fake_counts before;
	struct fake_counts after;
	const char *reason;
	const char *missing;
	int drawn;

	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.width = 1920;
	framebuffer.height = 1080;

	/* The root has no logo. */
	make_world();
	configure("vmunix", "logo=logo.ppm", 0, uuid_a);
	volume.root_files.logo_on_root = 1;
	before = counts_now();
	drawn = show_logo(&loader, &volume, &config, &framebuffer);
	after = counts_now();
	reason = strstr(console_text, "loader: kernel UFS not found: 0x8000000000000001\r\n");
	missing = strstr(console_text, "loader: the logo is missing\r\n");
	check(drawn == 0, "no logo on the root", "nothing is drawn");
	check(reason != 0, "no logo on the root", "the reason is told");
	check(missing != 0 && missing > reason, "no logo on the root", "then the logo is missing");
	check(after.open_files == before.open_files && after.pools == before.pools,
	      "no logo on the root", "nothing is left");

	/* The partition is not there. */
	make_world();
	configure("vmunix", "logo=logo.ppm", 0, uuid_none);
	volume.root_files.logo_on_root = 1;
	before = counts_now();
	drawn = show_logo(&loader, &volume, &config, &framebuffer);
	after = counts_now();
	reason = strstr(console_text, "loader: kernel UFS root partition not found: 0x8000000000000001\r\n");
	missing = strstr(console_text, "loader: the logo is missing\r\n");
	check(drawn == 0, "no partition for the logo", "nothing is drawn");
	check(reason != 0, "no partition for the logo", "the reason is told");
	check(missing != 0 && missing > reason, "no partition for the logo", "then the logo is missing");
	check(after.open_files == before.open_files && after.pools == before.pools,
	      "no partition for the logo", "nothing is left");

	/* A logo missing on the FAT volume tells only that. */
	make_world();
	configure("vmunix", "logo=logo.ppm", 0, 0);
	drawn = show_logo(&loader, &volume, &config, &framebuffer);
	check(drawn == 0, "no logo on the volume", "nothing is drawn");
	check(strcmp(console_text, "loader: the logo is missing\r\n") == 0,
	      "no logo on the volume", "only that it is missing");
}

/* Runs the test, or writes a kernel for the images it reads. */
int
main(
	int argc,
	char **argv)
{
	FILE *stream;
	static uint8_t file[KERNEL_FILE_BYTES];
	size_t written;

	/* Writes a kernel for the image the script makes. */
	if (argc == 4 && strcmp(argv[1], "--write-kernel") == 0) {
		write_kernel_bytes(file, (uint8_t)atoi(argv[3]));
		stream = fopen(argv[2], "wb");
		if (stream == 0)
			return 1;
		written = fwrite(file, 1, sizeof(file), stream);
		if (fclose(stream) != 0 || written != sizeof(file))
			return 1;
		return 0;
	}

	if (argc != 3) {
		printf("usage: %s ROOT-A.img ROOT-B.img\n", argv[0]);
		return 1;
	}

	/* Each line is out before a sanitizer's report at the end of the run. */
	(void)setvbuf(stdout, 0, _IONBF, 0);

	write_kernel_bytes(kernel_one, 1);
	write_kernel_bytes(kernel_two, 2);
	image_a = read_image(argv[1], &image_a_bytes);
	image_b = read_image(argv[2], &image_b_bytes);

	boot_services.AllocatePages = fake_allocate_pages;
	boot_services.FreePages = fake_free_pages;
	boot_services.AllocatePool = fake_allocate_pool;
	boot_services.FreePool = fake_free_pool;
	boot_services.GetMemoryMap = fake_get_memory_map;
	boot_services.LocateHandleBuffer = fake_locate_handle_buffer;
	boot_services.HandleProtocol = fake_handle_protocol;
	boot_services.ConnectController = fake_connect_controller;
	text_output.OutputString = fake_output_string;
	system_table.ConOut = &text_output;
	system_table.BootServices = &boot_services;

	test_fat_failures();
	test_root_failures();
	test_root_reads();
	test_partition_change();
	test_volume_stays_open();
	test_logo();

	/* Closes the root of the last case. */
	if (volume.root != 0)
		(void)volume.root->Close(volume.root);
	check(open_files == 0, "end", "every file is closed");
	check(counts_now().pools == 0, "end", "every pool is freed");
	check(counts_now().pages == 0, "end", "every page is freed");
	check(bad_frees == 0, "end", "no free of nothing");

	free(image_a);
	free(image_b);

	/* Reports the outcome. */
	printf("checked %u failures\n", failures_checked);
	if (checks_failed != 0) {
		printf("FAIL (%u checks)\n", checks_failed);
		return 1;
	}

	printf("PASS\n");
	return 0;
}
