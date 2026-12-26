/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of stage 2 of the Moonphaser SoC v1 boot loader: boot-plan.c
 * and fdt-fill.c load from card images in memory into stand-ins for the
 * physical memory, and, built with MP1_CONSOLE_TEST, stage2.c itself runs
 * against stand-ins for the machine.
 *
 *     mp1-stage2-host-test WORKDIR
 *
 * tests/mp1-stage2-host-test.sh makes the images and the files in WORKDIR.
 * The expected values here are written from the specification of the loader
 * and from the sizes the script gives the files, not taken from the sources.
 */

#define _GNU_SOURCE

#include <signal.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sanitizer/asan_interface.h>

#include "boot-plan.h"

/*
 * The card: the first partition starts at block 2048.  disk.img and big.img
 * have a GPT, mbr.img an MBR.  The disks built here hold copies of
 * disk.img's volume, one after another.
 */
#define BLOCK			512U
#define PARTITION_LBA		2048U
#define VOLUME_BLOCKS		69632U

/* The GPT: 128 entries of 128 bytes at block 2, the backup at the end. */
#define GPT_TABLE_BLOCKS	32U

/* The memory map of the specification. */
#define SBI_AT			0x80000000ULL
#define SBI_LIMIT		1048576ULL
#define TREE_AT			0x80100000ULL
#define TREE_LIMIT		520192ULL
#define KERNEL_AT		0x80200000ULL
#define KERNEL_WINDOW		0x01000000ULL
#define RAMDISK_AT		0x88000000ULL
#define RAMDISK_LIMIT		922746880ULL
#define KERNEL_VIRTUAL		0xffffffff80000000ULL

/* The sizes of the files the script writes. */
#define SBI_BYTES		30001U
#define RAMDISK_BYTES		100003U

/* The room of /chosen/bootargs in the tree the script compiles. */
#define BOOTARGS_ROOM		3072U

/* The command line of the plain configuration, 58 bytes. */
#define COMMAND			"boot0=UUID=4D50-3146 rootpart=PARTLABEL=zedBSD-root cpus=1"

/* The iterations of the random damage test. */
#define FUZZ_ITERATIONS		20000

/* A card image mapped privately, so that a test may change it in memory. */
struct disk {
	uint8_t *data;
	uint64_t blocks;
};

/* One range of physical memory the loader asked for, between two guard pages. */
struct region {
	uint64_t physical;
	uint64_t bytes;
	uint8_t *data;
	uint8_t *mapping;
	size_t mapped;
};

/* One load and everything it did: the reads, the memory, the announcements. */
struct run {
	struct disk *disk;
	struct mp1_boot_state *state;
	struct mp1_boot_failure failure;
	int status;
	struct region region[24];
	unsigned regions;
	unsigned long outside;
	unsigned long misaligned;
	uint8_t *read_map;
	unsigned long reads;
	unsigned long fail_at;
	unsigned notes;
	char note_what[8][64];
	uint64_t note_bytes[8];
};

/* The volume of an image, seen by the test's own reading of the format. */
struct volume {
	uint8_t *base;
	uint64_t first;
	uint32_t cluster_sectors;
	uint32_t reserved;
	uint32_t fats;
	uint32_t fat_sectors;
	uint32_t data_start;
	uint32_t root;
	uint32_t clusters;
};

/* The directory of the script's files, and the counts of checks. */
static const char *work;
static unsigned long checks;
static unsigned long failures;

static void expect(int condition, const char *label, const char *what);
static uint8_t *file_load(const char *name, size_t *bytes);
static void disk_open(struct disk *disk, const char *name);
static void disk_close(struct disk *disk);
static void compose(struct disk *disk, unsigned count);
static uint64_t slot_first(unsigned slot);
static void volume_open(struct volume *volume, struct disk *disk);
static void volume_open_at(struct volume *volume, struct disk *disk, uint64_t first);
static uint32_t crc32_of(const uint8_t *data, size_t bytes);
static void gpt_seal(struct disk *disk, uint64_t header);
static void gpt_header_put(struct disk *disk, uint64_t at, uint64_t alternate, uint64_t table);
static void break_sector_size(struct disk *disk, uint64_t first);
static void break_fat16_field(struct disk *disk, uint64_t first);
static void break_serial_mark(struct disk *disk, uint64_t first);
static void make_exfat(struct disk *disk, uint64_t first);
static void remove_configuration(struct disk *disk, uint64_t first);
static void directory_configuration(struct disk *disk, uint64_t first);
static uint32_t get32(const uint8_t *bytes);
static void put16(uint8_t *bytes, uint32_t value);
static void put32(uint8_t *bytes, uint32_t value);
static uint32_t fat_get(const struct volume *volume, uint32_t cluster);
static void fat_set(const struct volume *volume, uint32_t cluster, uint32_t value);
static uint8_t *cluster_at(const struct volume *volume, uint32_t cluster);
static uint64_t cluster_lba(const struct volume *volume, uint32_t cluster);
static uint8_t *entry_find(const struct volume *volume, const char *path);
static uint32_t entry_cluster(const uint8_t *entry);
static void entry_set_cluster(uint8_t *entry, uint32_t cluster);
static size_t file_read(const struct volume *volume, const char *path, uint8_t *buffer, size_t capacity);
static void file_replace(const struct volume *volume, const char *path, const uint8_t *data, size_t bytes);
static void file_resize(const struct volume *volume, const char *path, size_t bytes);

#ifndef MP1_CONSOLE_TEST

static void put64(uint8_t *bytes, uint64_t value);
static void run_load(struct run *run, struct disk *disk, unsigned long fail_at);
static void run_end(struct run *run);
static void expect_failure(const struct run *run, uint32_t led, const char *what, const char *how, const char *label);
static void expect_numbers(const struct run *run, enum mp1_boot_detail detail, uint64_t first, uint64_t second, const char *label);
static const uint8_t *run_at(const struct run *run, uint64_t physical, uint64_t bytes);
static int test_read(void *context, uint64_t lba, uint32_t blocks, void *buffer);
static void *test_memory(void *context, uint64_t physical, uint64_t bytes);
static void test_note(void *context, const char *what, uint64_t bytes);
static void expect_placed(const struct run *run, uint64_t physical, const uint8_t *data, size_t bytes, const char *label);
static void expect_tree(const struct run *run, const char *name, const char *label);
static void expect_command(const struct run *run, const char *command, const char *label);
static void expect_kernel(const struct run *run, const uint8_t *file, const char *label);
static int read_any(const struct run *run, const struct volume *volume, const char *path, uint32_t first);
static void run_configuration(struct run *run, struct disk *disk, const char *text);
static void alarm_handler(int signal_number);
static void test_good(void);
static void test_configuration(void);
static void test_limits(void);
static void test_missing(void);
static void test_results(void);
static void test_elf(void);
static void test_tree(void);
static void test_tree_ends(void);
static void test_gpt_copies(void);
static void test_gpt_candidates(void);
static void long_root_and_bad_fat(struct disk *disk, uint64_t first);
static void move_entry(struct disk *disk, unsigned from, unsigned to);
static void expect_load(struct disk *disk, const char *label);
static void expect_skipped(const struct run *run, unsigned index, uint64_t first, uint32_t led, const char *what, const char *how, const char *label);
static uint32_t tree_cell(const uint8_t *tree, size_t at);
static void tree_put_cell(uint8_t *tree, size_t at, uint32_t value);
static size_t tree_property(const uint8_t *tree, uint32_t length);
static void test_read_failures(void);
static void test_damage(void);

#else

static int console_run(struct disk *disk, const struct mp1_record *record);
static void console_release(void);
static void console_expect(const char *text, uint32_t led, const char *label);
static void test_console(void);
static void test_console_gpt(const struct mp1_record *record, const char *good);
static void test_console_rates(const struct mp1_record *record, const char *good);

#endif

/*
 * Runs every test of this build.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	work = argv[1];

#ifndef MP1_CONSOLE_TEST
	test_good();
	test_configuration();
	test_limits();
	test_missing();
	test_results();
	test_elf();
	test_tree();
	test_tree_ends();
	test_gpt_copies();
	test_gpt_candidates();
	test_read_failures();
	test_damage();
#else
	test_console();
#endif

	/* Reports the outcome. */
	printf("%lu checks, %lu failed\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and reports a failed one. */
static void
expect(
	int condition,
	const char *label,
	const char *what)
{
	/* Counts it either way. */
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s: %s\n", label, what);
}

/* Reads one of the script's files whole. */
static uint8_t *
file_load(
	const char *name,
	size_t *bytes)
{
	char path[1024];
	FILE *stream;
	uint8_t *data;
	long size;

	/* Opens and measures it. */
	snprintf(path, sizeof(path), "%s/files/%s", work, name);
	stream = fopen(path, "rb");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}
	fseek(stream, 0, SEEK_END);
	size = ftell(stream);
	fseek(stream, 0, SEEK_SET);

	/* Reads it all. */
	data = malloc((size_t)size + 1U);
	if (data == NULL || fread(data, 1, (size_t)size, stream) != (size_t)size) {
		perror(path);
		exit(2);
	}
	fclose(stream);
	*bytes = (size_t)size;
	return data;
}

/* Maps an image privately: changes stay in this process. */
static void
disk_open(
	struct disk *disk,
	const char *name)
{
	char path[1024];
	struct stat status;
	int descriptor;

	/* Opens the image. */
	snprintf(path, sizeof(path), "%s/%s", work, name);
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0 || fstat(descriptor, &status) != 0) {
		perror(path);
		exit(2);
	}

	/* Maps all of it, for the pages that are touched only. */
	disk->data = mmap(NULL, (size_t)status.st_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_NORESERVE, descriptor, 0);
	if (disk->data == MAP_FAILED) {
		perror(path);
		exit(2);
	}
	close(descriptor);
	disk->blocks = (uint64_t)status.st_size / BLOCK;
}

/* Drops an image and every change made to it. */
static void
disk_close(
	struct disk *disk)
{
	munmap(disk->data, (size_t)(disk->blocks * BLOCK));
}

/*
 * Makes a GPT disk of count volumes, each a copy of disk.img's, one after
 * another from block 2048, all of the basic data type.
 */
static void
compose(
	struct disk *disk,
	unsigned count)
{
	/* The type as the table holds it: EBD0A0A2-B9E5-4433-87C0-68B6B72699C7. */
	static const uint8_t type[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
	struct disk source;
	uint8_t *entry;
	uint64_t backup_table;
	unsigned slot;

	disk->blocks = PARTITION_LBA + (uint64_t)count * VOLUME_BLOCKS + PARTITION_LBA;
	disk->data = mmap(NULL, (size_t)(disk->blocks * BLOCK), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (disk->data == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}

	/* The volumes, and their entries in both tables. */
	disk_open(&source, "disk.img");
	backup_table = disk->blocks - 1U - GPT_TABLE_BLOCKS;
	for (slot = 0; slot < count; slot++) {
		memcpy(disk->data + (size_t)slot_first(slot) * BLOCK, source.data + (size_t)PARTITION_LBA * BLOCK, (size_t)VOLUME_BLOCKS * BLOCK);
		entry = disk->data + 2U * BLOCK + slot * 128U;
		memcpy(entry, type, sizeof(type));
		entry[16] = (uint8_t)(slot + 1U);
		put32(entry + 32, (uint32_t)slot_first(slot));
		put32(entry + 40, (uint32_t)(slot_first(slot) + VOLUME_BLOCKS - 1U));
	}
	disk_close(&source);
	memcpy(disk->data + (size_t)backup_table * BLOCK, disk->data + 2U * BLOCK, (size_t)GPT_TABLE_BLOCKS * BLOCK);

	/* The protective entry, the two headers and their checksums. */
	disk->data[446 + 4] = 0xee;
	put32(disk->data + 446 + 8, 1);
	put32(disk->data + 446 + 12, (uint32_t)(disk->blocks - 1U));
	disk->data[510] = 0x55;
	disk->data[511] = 0xaa;
	gpt_header_put(disk, 1, disk->blocks - 1U, 2);
	gpt_header_put(disk, disk->blocks - 1U, 1, backup_table);
}

/* The first block of a composed disk's volume. */
static uint64_t
slot_first(
	unsigned slot)
{
	return PARTITION_LBA + (uint64_t)slot * VOLUME_BLOCKS;
}

/* A bit by bit CRC-32 of the reflected polynomial 0xEDB88320. */
static uint32_t
crc32_of(
	const uint8_t *data,
	size_t bytes)
{
	uint32_t crc;
	size_t index;
	unsigned bit;

	crc = 0xffffffffU;
	for (index = 0; index < bytes; index++) {
		crc ^= data[index];
		for (bit = 0; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return ~crc;
}

/* Recomputes the checksums of the header at a block and of its table. */
static void
gpt_seal(
	struct disk *disk,
	uint64_t header)
{
	uint8_t *block;

	block = disk->data + (size_t)header * BLOCK;
	put32(block + 88, crc32_of(disk->data + (size_t)get32(block + 72) * BLOCK, (size_t)GPT_TABLE_BLOCKS * BLOCK));
	put32(block + 16, 0);
	put32(block + 16, crc32_of(block, 92));
}

/* Writes a GPT header of 128 entries, with the usable blocks from 2048. */
static void
gpt_header_put(
	struct disk *disk,
	uint64_t at,
	uint64_t alternate,
	uint64_t table)
{
	uint8_t *header;

	header = disk->data + (size_t)at * BLOCK;
	memset(header, 0, BLOCK);
	memcpy(header, "EFI PART", 8);
	put32(header + 8, 0x00010000U);
	put32(header + 12, 92);
	put32(header + 24, (uint32_t)at);
	put32(header + 32, (uint32_t)alternate);
	put32(header + 40, PARTITION_LBA);
	put32(header + 48, (uint32_t)(disk->blocks - 2U - GPT_TABLE_BLOCKS));
	memset(header + 56, 0x5a, 16);
	put32(header + 72, (uint32_t)table);
	put32(header + 80, 128);
	put32(header + 84, 128);
	gpt_seal(disk, at);
}

/* Gives a volume sectors of 1024 bytes: a bad FAT32 boot sector. */
static void
break_sector_size(
	struct disk *disk,
	uint64_t first)
{
	put16(disk->data + (size_t)first * BLOCK + 11, 1024);
}

/* Fills a FAT16 field of a volume: not a FAT32 volume. */
static void
break_fat16_field(
	struct disk *disk,
	uint64_t first)
{
	put16(disk->data + (size_t)first * BLOCK + 22, 9);
}

/* Takes away a volume's serial number mark: a bad FAT32 boot sector. */
static void
break_serial_mark(
	struct disk *disk,
	uint64_t first)
{
	disk->data[(size_t)first * BLOCK + 66] = 0;
}

/* Gives a volume the start of an exFAT boot sector: its name and a zero BPB. */
static void
make_exfat(
	struct disk *disk,
	uint64_t first)
{
	uint8_t *sector;

	sector = disk->data + (size_t)first * BLOCK;
	memcpy(sector + 3, "EXFAT   ", 8);
	memset(sector + 11, 0, 53);
}

/* Takes away a volume's configuration file. */
static void
remove_configuration(
	struct disk *disk,
	uint64_t first)
{
	struct volume volume;

	volume_open_at(&volume, disk, first);
	entry_find(&volume, "zedbsd.cfg")[0] = 0xe5;
}

/* Makes a volume's configuration file a directory. */
static void
directory_configuration(
	struct disk *disk,
	uint64_t first)
{
	struct volume volume;

	volume_open_at(&volume, disk, first);
	entry_find(&volume, "zedbsd.cfg")[11] |= 0x10;
}

/* Takes the shape of the first volume from its boot sector. */
static void
volume_open(
	struct volume *volume,
	struct disk *disk)
{
	volume_open_at(volume, disk, PARTITION_LBA);
}

/* Takes the shape of the volume at a block from its boot sector. */
static void
volume_open_at(
	struct volume *volume,
	struct disk *disk,
	uint64_t first)
{
	const uint8_t *sector;
	uint32_t total;

	volume->first = first;
	volume->base = disk->data + (size_t)first * BLOCK;
	sector = volume->base;
	volume->cluster_sectors = sector[13];
	volume->reserved = (uint32_t)sector[14] | ((uint32_t)sector[15] << 8);
	volume->fats = sector[16];
	total = get32(sector + 32);
	volume->fat_sectors = get32(sector + 36);
	volume->root = get32(sector + 44);
	volume->data_start = volume->reserved + volume->fats * volume->fat_sectors;
	volume->clusters = (total - volume->data_start) / volume->cluster_sectors;
}

/* Reads a little-endian word. */
static uint32_t
get32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Writes a little-endian half word. */
static void
put16(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Writes a little-endian word. */
static void
put32(
	uint8_t *bytes,
	uint32_t value)
{
	put16(bytes, value);
	put16(bytes + 2, value >> 16);
}

/* Reads a FAT entry. */
static uint32_t
fat_get(
	const struct volume *volume,
	uint32_t cluster)
{
	return get32(volume->base + volume->reserved * BLOCK + cluster * 4U) & 0x0fffffffU;
}

/* Writes a FAT entry in every FAT. */
static void
fat_set(
	const struct volume *volume,
	uint32_t cluster,
	uint32_t value)
{
	uint32_t copy;

	for (copy = 0; copy < volume->fats; copy++)
		put32(volume->base + (size_t)(volume->reserved + copy * volume->fat_sectors) * BLOCK + cluster * 4U, value);
}

/* The bytes of a cluster. */
static uint8_t *
cluster_at(
	const struct volume *volume,
	uint32_t cluster)
{
	return volume->base + (size_t)(volume->data_start + (cluster - 2U) * volume->cluster_sectors) * BLOCK;
}

/* The first block of a cluster on the card. */
static uint64_t
cluster_lba(
	const struct volume *volume,
	uint32_t cluster)
{
	return volume->first + volume->data_start + (uint64_t)(cluster - 2U) * volume->cluster_sectors;
}

/* Finds the short directory entry of a path; the names used here are all 8.3. */
static uint8_t *
entry_find(
	const struct volume *volume,
	const char *path)
{
	char wanted[11];
	uint32_t cluster;
	uint32_t index;
	uint32_t count;
	size_t length;
	uint8_t *entry;
	uint8_t *found;
	const char *next;

	/* Walks the path from the root, one component at a time. */
	cluster = volume->root;
	for (;;) {
		/* Writes the component as the directory holds it. */
		next = strchr(path, '/');
		length = next == NULL ? strlen(path) : (size_t)(next - path);
		memset(wanted, ' ', sizeof(wanted));
		count = 0;
		for (index = 0; index < length; index++) {
			if (path[index] == '.') {
				count = 8;
				continue;
			}
			if (count < 11U)
				wanted[count++] = (char)(path[index] >= 'a' && path[index] <= 'z' ? path[index] - 32 : path[index]);
		}

		/* Searches the directory's chain. */
		found = NULL;
		while (found == NULL && cluster < 0x0ffffff8U) {
			for (index = 0; index < volume->cluster_sectors * BLOCK; index += 32U) {
				entry = cluster_at(volume, cluster) + index;
				if (entry[0] == 0 || entry[0] == 0xe5 || entry[11] == 0x0f)
					continue;
				if (memcmp(entry, wanted, 11) == 0) {
					found = entry;
					break;
				}
			}
			cluster = fat_get(volume, cluster);
		}
		if (found == NULL) {
			fprintf(stderr, "no entry %s\n", path);
			exit(2);
		}
		if (next == NULL)
			return found;
		cluster = entry_cluster(found);
		path = next + 1;
	}
}

/* The first cluster an entry names. */
static uint32_t
entry_cluster(
	const uint8_t *entry)
{
	return ((uint32_t)entry[21] << 24) | ((uint32_t)entry[20] << 16) | ((uint32_t)entry[27] << 8) | (uint32_t)entry[26];
}

/* Sets the first cluster an entry names. */
static void
entry_set_cluster(
	uint8_t *entry,
	uint32_t cluster)
{
	put16(entry + 20, cluster >> 16);
	put16(entry + 26, cluster);
}

/* Reads a file whole by the test's own walk of its chain. */
static size_t
file_read(
	const struct volume *volume,
	const char *path,
	uint8_t *buffer,
	size_t capacity)
{
	const uint8_t *entry;
	uint32_t cluster;
	size_t size;
	size_t done;
	size_t part;

	entry = entry_find(volume, path);
	size = get32(entry + 28);
	if (size > capacity) {
		fprintf(stderr, "%s does not fit\n", path);
		exit(2);
	}
	cluster = entry_cluster(entry);
	for (done = 0; done < size; done += part) {
		part = volume->cluster_sectors * BLOCK;
		if (part > size - done)
			part = size - done;
		memcpy(buffer + done, cluster_at(volume, cluster), part);
		cluster = fat_get(volume, cluster);
	}
	return size;
}

/* Gives a file new contents, freeing its old clusters and taking free ones. */
static void
file_replace(
	const struct volume *volume,
	const char *path,
	const uint8_t *data,
	size_t bytes)
{
	uint8_t *entry;
	uint32_t cluster;
	uint32_t next;
	uint32_t previous;
	uint32_t candidate;
	size_t cluster_bytes;
	size_t done;
	size_t part;

	entry = entry_find(volume, path);

	/* Frees the old chain. */
	cluster = entry_cluster(entry);
	while (cluster >= 2U && cluster < 0x0ffffff8U) {
		next = fat_get(volume, cluster);
		fat_set(volume, cluster, 0);
		cluster = next;
	}

	/* Takes free clusters for the new contents. */
	cluster_bytes = volume->cluster_sectors * BLOCK;
	previous = 0;
	candidate = 2;
	entry_set_cluster(entry, 0);
	for (done = 0; done < bytes; done += part) {
		while (fat_get(volume, candidate) != 0)
			candidate++;
		if (previous == 0)
			entry_set_cluster(entry, candidate);
		else
			fat_set(volume, previous, candidate);
		fat_set(volume, candidate, 0x0fffffffU);
		part = cluster_bytes;
		if (part > bytes - done)
			part = bytes - done;
		memset(cluster_at(volume, candidate), 0, cluster_bytes);
		memcpy(cluster_at(volume, candidate), data + done, part);
		previous = candidate;
	}
	put32(entry + 28, (uint32_t)bytes);
}

/* Replaces a file by itself cut or padded with zeros to a length. */
static void
file_resize(
	const struct volume *volume,
	const char *path,
	size_t bytes)
{
	const uint8_t *entry;
	uint8_t *data;
	size_t size;

	/* Reads the file into a buffer of zeros long enough for both lengths. */
	entry = entry_find(volume, path);
	size = get32(entry + 28);
	data = calloc(1, (size > bytes ? size : bytes) + 1U);
	file_read(volume, path, data, size);
	file_replace(volume, path, data, bytes);
	free(data);
}

#ifndef MP1_CONSOLE_TEST

/* Writes a little-endian double word. */
static void
put64(
	uint8_t *bytes,
	uint64_t value)
{
	put32(bytes, (uint32_t)value);
	put32(bytes + 4, (uint32_t)(value >> 32));
}

/* Blocks of the card that cannot be read, none when they are all ones. */
static uint64_t unreadable[2] = {UINT64_MAX, UINT64_MAX};

/* A block that can be read once and no more, and whether it has been. */
static uint64_t once_readable = UINT64_MAX;
static int once_read;

/* Takes blocks from the image, fails a chosen read, and notes what was read. */
static int
test_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	struct run *run;
	uint64_t index;

	run = context;
	run->reads++;

	/* The card's controller takes only word-aligned buffers. */
	if (((uintptr_t)buffer & 3U) != 0U)
		run->misaligned++;

	/* Fails the chosen read, leaving rubbish behind. */
	if (run->reads == run->fail_at) {
		memset(buffer, 0x5a, (size_t)blocks * BLOCK);
		return 1;
	}

	/* Refuses blocks outside the card. */
	if (lba > run->disk->blocks || blocks > run->disk->blocks - lba)
		return 1;

	/* Refuses the block that was good once, from its second read on. */
	if (once_readable >= lba && once_readable - lba < blocks) {
		if (once_read)
			return 1;
		once_read = 1;
	}

	/* Refuses the blocks that cannot be read. */
	for (index = 0; index < 2U; index++) {
		if (unreadable[index] >= lba && unreadable[index] - lba < blocks)
			return 1;
	}

	for (index = 0; index < blocks; index++)
		run->read_map[(lba + index) / 8U] |= (uint8_t)(1U << ((lba + index) % 8U));
	memcpy(buffer, run->disk->data + (size_t)lba * BLOCK, (size_t)blocks * BLOCK);
	return 0;
}

/* Gives memory between guard pages, only inside the memory map. */
static void *
test_memory(
	void *context,
	uint64_t physical,
	uint64_t bytes)
{
	static const uint64_t allowed[4][2] = {
		{SBI_AT, SBI_LIMIT},
		{TREE_AT, TREE_LIMIT},
		{KERNEL_AT, KERNEL_WINDOW},
		{RAMDISK_AT, RAMDISK_LIMIT},
	};
	struct run *run;
	struct region *region;
	size_t page;
	size_t pages;
	uint8_t *end;
	uint8_t *data;
	unsigned index;
	int inside;

	run = context;

	/* Refuses a range that leaves the ranges of the specification. */
	inside = 0;
	for (index = 0; index < 4U; index++) {
		if (physical >= allowed[index][0] &&
		    physical - allowed[index][0] <= allowed[index][1] &&
		    bytes <= allowed[index][1] - (physical - allowed[index][0]))
			inside = 1;
	}
	if (!inside || run->regions == sizeof(run->region) / sizeof(run->region[0])) {
		run->outside++;
		return NULL;
	}

	/* Maps room for it and poisons what lies around it. */
	page = (size_t)sysconf(_SC_PAGESIZE);
	pages = (size_t)((bytes + 8U + page - 1U) / page * page);
	region = &run->region[run->regions++];
	region->mapped = pages + 2U * page;
	region->mapping = mmap(NULL, region->mapped, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (region->mapping == MAP_FAILED || mprotect(region->mapping + page, pages, PROT_READ | PROT_WRITE) != 0) {
		perror("mmap");
		exit(2);
	}
	end = region->mapping + page + pages;
	data = end - bytes;
	data -= ((uintptr_t)data - (uintptr_t)physical) & 7U;
	region->physical = physical;
	region->bytes = bytes;
	region->data = data;

	/* Rubbish, so that a missing clear of bss shows. */
	if (bytes <= 32U * 1024U * 1024U)
		memset(data, 0xaa, (size_t)bytes);
	ASAN_POISON_MEMORY_REGION(data + bytes, (size_t)(end - (data + bytes)));
	return data;
}

/* Records an announcement. */
static void
test_note(
	void *context,
	const char *what,
	uint64_t bytes)
{
	struct run *run;

	run = context;
	if (run->notes < 8U) {
		snprintf(run->note_what[run->notes], sizeof(run->note_what[0]), "%s", what);
		run->note_bytes[run->notes] = bytes;
	}
	run->notes++;
}

/* Runs one load from a card image, failing read number fail_at (0: none). */
static void
run_load(
	struct run *run,
	struct disk *disk,
	unsigned long fail_at)
{
	struct mp1_boot_target target;

	memset(run, 0, sizeof(*run));
	run->disk = disk;
	run->fail_at = fail_at;
	run->read_map = calloc(1, (size_t)(disk->blocks / 8U + 1U));

	/* The state starts as rubbish: the loader must not rely on its bss. */
	run->state = malloc(sizeof(*run->state));
	memset(run->state, 0xa5, sizeof(*run->state));
	memset(&run->failure, 0, sizeof(run->failure));

	target.read = test_read;
	target.read_context = run;
	target.memory = test_memory;
	target.memory_context = run;
	target.note = test_note;
	target.note_context = run;

	/* A build of the SoC whose clocks are not the card's tree's. */
	target.cpu_hz = 300000000U;
	target.peripheral_hz = 150000000U;
	run->status = mp1_boot_load(run->state, &target, &run->failure);

	expect(run->outside == 0U, "memory", "a request outside the memory map");
	expect(run->misaligned == 0U, "read", "a buffer that is not word aligned");
}

/* Releases what a load took. */
static void
run_end(
	struct run *run)
{
	unsigned index;

	for (index = 0; index < run->regions; index++) {
		ASAN_UNPOISON_MEMORY_REGION(run->region[index].mapping, run->region[index].mapped);
		munmap(run->region[index].mapping, run->region[index].mapped);
	}
	free(run->read_map);
	free(run->state);
}

/* Checks that a load failed with a code, what and how. */
static void
expect_failure(
	const struct run *run,
	uint32_t led,
	const char *what,
	const char *how,
	const char *label)
{
	char message[512];
	int same;

	same = run->status == MP1_BOOT_FAILED && run->failure.led == led &&
	       strcmp(run->failure.what, what) == 0 && strcmp(run->failure.how, how) == 0;
	if (!same && run->status == MP1_BOOT_FAILED) {
		snprintf(message, sizeof(message), "got 0x%X %s: %s, wanted 0x%X %s: %s", run->failure.led,
			 run->failure.what, run->failure.how, led, what, how);
	} else {
		snprintf(message, sizeof(message), "status %d, wanted a failure", run->status);
	}
	expect(same, label, message);
}

/* Checks the numbers of a failure. */
static void
expect_numbers(
	const struct run *run,
	enum mp1_boot_detail detail,
	uint64_t first,
	uint64_t second,
	const char *label)
{
	char message[256];
	int same;

	same = run->failure.detail == detail && run->failure.number[0] == first && run->failure.number[1] == second;
	snprintf(message, sizeof(message), "detail %d numbers %llu %llu", (int)run->failure.detail,
		 (unsigned long long)run->failure.number[0], (unsigned long long)run->failure.number[1]);
	expect(same, label, message);
}

/* The bytes a load put at a physical address, or NULL when it put nothing. */
static const uint8_t *
run_at(
	const struct run *run,
	uint64_t physical,
	uint64_t bytes)
{
	const struct region *region;
	unsigned index;

	for (index = run->regions; index != 0U; index--) {
		region = &run->region[index - 1U];
		if (physical >= region->physical && physical - region->physical + bytes <= region->bytes)
			return region->data + (physical - region->physical);
	}
	return NULL;
}

/* Compares what a load put at an address with bytes. */
static void
expect_placed(
	const struct run *run,
	uint64_t physical,
	const uint8_t *data,
	size_t bytes,
	const char *label)
{
	const uint8_t *placed;

	placed = run_at(run, physical, bytes);
	expect(placed != NULL && memcmp(placed, data, bytes) == 0, label, "the bytes in memory differ");
}

/* Compares a load's tree with a tree the script compiled. */
static void
expect_tree(
	const struct run *run,
	const char *name,
	const char *label)
{
	uint8_t *expected;
	size_t bytes;

	expected = file_load(name, &bytes);
	expect_placed(run, TREE_AT, expected, bytes, label);
	free(expected);
}

/* Checks the command line in the tree a load put in memory. */
static void
expect_command(
	const struct run *run,
	const char *command,
	const char *label)
{
	uint8_t *expected;
	const uint8_t *placed;
	uint8_t room[BOOTARGS_ROOM];
	size_t bytes;
	size_t at;

	/* Finds where the plain command line lies in the expected tree. */
	expected = file_load("expected.dtb", &bytes);
	for (at = 0; at + 6U <= bytes; at++) {
		if (memcmp(expected + at, "boot0=", 6) == 0)
			break;
	}
	free(expected);

	memset(room, 0, sizeof(room));
	memcpy(room, command, strlen(command));
	placed = run_at(run, TREE_AT + at, BOOTARGS_ROOM);
	expect(run->status == MP1_BOOT_OK && placed != NULL && memcmp(placed, room, BOOTARGS_ROOM) == 0, label, "the command line differs");
}

/* Checks the kernel's segments and bss against its file. */
static void
expect_kernel(
	const struct run *run,
	const uint8_t *file,
	const char *label)
{
	/* The segments the script gives the kernel: offset, address, file and memory sizes. */
	static const uint64_t segment[3][4] = {
		{0x1000, 0x80200000ULL, 0x5003, 0x5003},
		{0x7000, 0x80210010ULL, 0x2345, 0x2345},
		{0xa000, 0x80220000ULL, 0x1001, 0x9000},
	};
	const uint8_t *placed;
	uint64_t index;
	unsigned which;
	int zero;

	for (which = 0; which < 3U; which++) {
		expect_placed(run, segment[which][1], file + segment[which][0], (size_t)segment[which][2], label);
		placed = run_at(run, segment[which][1], segment[which][3]);
		zero = placed != NULL;
		for (index = segment[which][2]; zero && index < segment[which][3]; index++) {
			if (placed[index] != 0)
				zero = 0;
		}
		expect(zero, label, "bss is not zero");
	}
}

/* Tells whether a load read any block of a file, from its first'th block on. */
static int
read_any(
	const struct run *run,
	const struct volume *volume,
	const char *path,
	uint32_t first)
{
	const uint8_t *entry;
	uint32_t cluster;
	uint32_t block;
	uint32_t sector;
	uint64_t lba;

	entry = entry_find(volume, path);
	cluster = entry_cluster(entry);
	for (block = 0; cluster >= 2U && cluster < 0x0ffffff8U; cluster = fat_get(volume, cluster)) {
		for (sector = 0; sector < volume->cluster_sectors; sector++, block++) {
			lba = cluster_lba(volume, cluster) + sector;
			if (block >= first && (run->read_map[lba / 8U] & (1U << (lba % 8U))) != 0)
				return 1;
		}
	}
	return 0;
}

/* Test 1: a good card, with and without a ramdisk. */
static void
test_good(void)
{
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *sbi;
	uint8_t *ramdisk;
	uint8_t *kernel;
	uint8_t *tree;
	size_t sbi_bytes;
	size_t ramdisk_bytes;
	size_t kernel_bytes;
	size_t tree_bytes;

	sbi = file_load("sbi.bin", &sbi_bytes);
	ramdisk = file_load("ramdisk.img", &ramdisk_bytes);
	kernel = file_load("vmunix", &kernel_bytes);
	tree = file_load("mp1.dtb", &tree_bytes);
	expect(sbi_bytes == SBI_BYTES && ramdisk_bytes == RAMDISK_BYTES, "setup", "file sizes");

	disk_open(&disk, "disk.img");
	run_load(&run, &disk, 0);
	expect(run.status == MP1_BOOT_OK, "good", "the load failed");
	expect_placed(&run, SBI_AT, sbi, SBI_BYTES, "good: sbi");
	expect_tree(&run, "expected.dtb", "good: tree");
	expect_placed(&run, RAMDISK_AT, ramdisk, RAMDISK_BYTES, "good: ramdisk");
	expect_kernel(&run, kernel, "good: kernel");
	expect_command(&run, COMMAND, "good: command line");
	expect(run.regions == 6U, "good", "six ranges: sbi, tree, three segments, ramdisk");
	expect(run.notes == 4U &&
	       strcmp(run.note_what[0], "/mp1.dtb") == 0 && run.note_bytes[0] == tree_bytes &&
	       strcmp(run.note_what[1], "/sbi.bin") == 0 && run.note_bytes[1] == SBI_BYTES &&
	       strcmp(run.note_what[2], "/boot/zed/vmunix") == 0 && run.note_bytes[2] == kernel_bytes &&
	       strcmp(run.note_what[3], "/ramdisk.img") == 0 && run.note_bytes[3] == RAMDISK_BYTES,
	       "good", "the announcements");
	expect(run.state->backup_gpt == 0U && run.state->skipped_count == 0U, "good", "the primary GPT and the first partition");
	run_end(&run);
	disk_close(&disk);

	/* A card with an MBR boots as before. */
	disk_open(&disk, "mbr.img");
	expect_load(&disk, "good: a card with an MBR");
	disk_close(&disk);

	/* Without a ramdisk the initrd range is zero and nothing is said of it. */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	entry_find(&volume, "ramdisk.img")[0] = 0xe5;
	run_load(&run, &disk, 0);
	expect(run.status == MP1_BOOT_OK, "no ramdisk", "the load failed");
	expect_tree(&run, "expected-noramdisk.dtb", "no ramdisk: tree");
	expect_kernel(&run, kernel, "no ramdisk: kernel");
	expect(run.notes == 3U && run_at(&run, RAMDISK_AT, 1) == NULL, "no ramdisk", "no ramdisk is read");
	run_end(&run);
	disk_close(&disk);

	free(sbi);
	free(ramdisk);
	free(kernel);
	free(tree);
}

/* Loads a card whose configuration is text, and hands back the run. */
static void
run_configuration(
	struct run *run,
	struct disk *disk,
	const char *text)
{
	struct volume volume;

	disk_open(disk, "disk.img");
	volume_open(&volume, disk);
	file_replace(&volume, "zedbsd.cfg", (const uint8_t *)text, strlen(text));
	run_load(run, disk, 0);
}

/* Test 4: the configuration's errors, and the command lines it builds. */
static void
test_configuration(void)
{
	static const struct {
		const char *text;
		const char *how;
		unsigned line;
	} bad[] = {
		{"kernel=boot/zed/vmunix\nrootpart=x\ncpus = 1\n", "invalid-character", 3},
		{"kernel=boot/zed/vmunix\ncpus\n", "malformed-line", 2},
		{"rootpart=x\ncpus=1\n", "missing-kernel", 0},
		{"kernel=boot/zed/vmunix\nkernel=boot/zed/vmunix\n", "duplicate-kernel", 2},
		{"kernel=../vmunix\n", "invalid-kernel-path", 1},
		{"kernel=boot/zed/vmunix\nswap0=../x\n", "invalid-parameter-path", 2},
	};
	static const struct {
		const char *text;
		const char *command;
	} good[] = {
		{"rootpart=x\nboot0=UUID=1111-2222\nkernel=boot/zed/vmunix\ncpus=1\n",
		 "rootpart=x boot0=UUID=1111-2222 cpus=1"},
		{"kernel=/boot/zed/vmunix\r\nswap0=swap.img\r\noverlay-root=images/root.img\r\ncpus=1\r\n",
		 "boot0=UUID=4D50-3146 swap0=boot0:swap.img overlay-root=boot0:images/root.img cpus=1"},
	};
	struct disk disk;
	struct run run;
	unsigned index;

	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		run_configuration(&run, &disk, bad[index].text);
		expect_failure(&run, 0xC3, "/zedbsd.cfg", bad[index].how, bad[index].text);
		expect_numbers(&run, bad[index].line == 0U ? MP1_BOOT_DETAIL_NONE : MP1_BOOT_DETAIL_LINE, bad[index].line, 0, bad[index].text);
		expect(run.notes == 0U, bad[index].text, "nothing is read after the configuration");
		run_end(&run);
		disk_close(&disk);
	}

	for (index = 0; index < sizeof(good) / sizeof(good[0]); index++) {
		run_configuration(&run, &disk, good[index].text);
		expect_command(&run, good[index].command, good[index].text);
		run_end(&run);
		disk_close(&disk);
	}
}

/* Test 2: each limit and one byte more. */
static void
test_limits(void)
{
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *data;
	uint8_t *kernel;
	uint8_t *entry;
	char *text;
	size_t kernel_bytes;
	size_t used;
	unsigned lines;

	kernel = file_load("vmunix", &kernel_bytes);

	/* The SBI firmware: 1 MiB passes, one more byte does not. */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	file_resize(&volume, "sbi.bin", 1048576U);
	run_load(&run, &disk, 0);
	data = calloc(1, 1048576U);
	file_read(&volume, "sbi.bin", data, 1048576U);
	expect(run.status == MP1_BOOT_OK, "sbi 1 MiB", "the load failed");
	expect_placed(&run, SBI_AT, data, 1048576U, "sbi 1 MiB");
	free(data);
	run_end(&run);
	file_resize(&volume, "sbi.bin", 1048577U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/sbi.bin", "too large", "sbi 1 MiB + 1");
	expect_numbers(&run, MP1_BOOT_DETAIL_TOO_LARGE, 1048577U, 1048576U, "sbi 1 MiB + 1");
	expect(run.notes == 0U, "sbi 1 MiB + 1", "nothing long was read");
	run_end(&run);
	disk_close(&disk);

	/* The device tree: 520192 passes (the tree in front of zeros). */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	file_resize(&volume, "mp1.dtb", 520192U);
	run_load(&run, &disk, 0);
	expect(run.status == MP1_BOOT_OK, "tree at the limit", "the load failed");
	expect_tree(&run, "expected.dtb", "tree at the limit");
	run_end(&run);
	file_resize(&volume, "mp1.dtb", 520193U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/mp1.dtb", "too large", "tree limit + 1");
	expect_numbers(&run, MP1_BOOT_DETAIL_TOO_LARGE, 520193U, 520192U, "tree limit + 1");
	run_end(&run);
	disk_close(&disk);

	/*
	 * The configuration: 4096 bytes pass the size check (the parser then
	 * refuses them: a file that long cannot hold a command line that fits),
	 * 4097 do not.
	 */
	text = malloc(4098);
	used = (size_t)sprintf(text, "kernel=boot/zed/vmunix\n");
	for (lines = 0; lines < 8U; lines++) {
		used += (size_t)sprintf(text + used, "p%u=", lines);
		memset(text + used, 'a', 500);
		used += 500;
		text[used++] = '\n';
	}
	while (used < 4095U) {
		memcpy(text + used, "q=", 2);
		used += 2;
		memset(text + used, 'b', 4095U - used);
		used = 4095U;
	}
	text[used++] = '\n';
	text[used] = '\0';
	expect(used == 4096U, "setup", "a 4096-byte configuration");
	run_configuration(&run, &disk, text);
	expect_failure(&run, 0xC3, "/zedbsd.cfg", "parameters-too-long", "configuration of 4096");
	run_end(&run);
	disk_close(&disk);
	text[4096] = '\n';
	text[4097] = '\0';
	run_configuration(&run, &disk, text);
	expect_failure(&run, 0xC3, "/zedbsd.cfg", "too large", "configuration of 4097");
	expect_numbers(&run, MP1_BOOT_DETAIL_TOO_LARGE, 4097U, 4096U, "configuration of 4097");
	run_end(&run);
	disk_close(&disk);
	free(text);

	/* The kernel's memory: exactly 16 MiB passes, one byte more does not. */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	data = malloc(kernel_bytes);
	memcpy(data, kernel, kernel_bytes);
	put64(data + 64 + 2 * 56 + 40, 0x81200000ULL - 0x80220000ULL);
	file_replace(&volume, "boot/zed/vmunix", data, kernel_bytes);
	run_load(&run, &disk, 0);
	expect(run.status == MP1_BOOT_OK, "kernel of 16 MiB", "the load failed");
	expect(run_at(&run, 0x80220000ULL, 0x81200000ULL - 0x80220000ULL) != NULL, "kernel of 16 MiB", "the last segment's memory");
	run_end(&run);
	put64(data + 64 + 2 * 56 + 40, 0x81200000ULL - 0x80220000ULL + 1U);
	file_replace(&volume, "boot/zed/vmunix", data, kernel_bytes);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC5, "/boot/zed/vmunix", "not a kernel for this machine", "kernel of 16 MiB + 1");
	run_end(&run);
	free(data);
	disk_close(&disk);

	/* The kernel's file is not cut by its size: 17 MiB of symbols load. */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	file_resize(&volume, "boot/zed/vmunix", 17U * 1024U * 1024U);
	run_load(&run, &disk, 0);
	expect(run.status == MP1_BOOT_OK, "a kernel file of 17 MiB", "the load failed");
	expect_kernel(&run, kernel, "a kernel file of 17 MiB");
	run_end(&run);

	/* The kernel must hold its headers: 511 bytes are too few, 512 are read. */
	file_resize(&volume, "boot/zed/vmunix", 511);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/boot/zed/vmunix", "too small", "a kernel of 511");
	expect_numbers(&run, MP1_BOOT_DETAIL_TOO_SMALL, 511, 512, "a kernel of 511");
	run_end(&run);
	file_resize(&volume, "boot/zed/vmunix", 512);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC5, "/boot/zed/vmunix", "not a kernel for this machine", "a kernel of 512");
	run_end(&run);
	disk_close(&disk);
	free(kernel);

	/* The ramdisk on the volume of 16 KiB clusters: the limit passes the size check. */
	disk_open(&disk, "big.img");
	volume_open(&volume, &disk);
	entry = entry_find(&volume, "ramdisk.img");
	put32(entry + 28, 922746880U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/ramdisk.img", "bad cluster chain", "ramdisk at the limit");
	expect(run.notes == 4U && run.note_bytes[3] == 922746880U, "ramdisk at the limit", "the read was begun");
	run_end(&run);
	put32(entry + 28, 922746881U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/ramdisk.img", "too large", "ramdisk limit + 1");
	expect_numbers(&run, MP1_BOOT_DETAIL_TOO_LARGE, 922746881U, 922746880U, "ramdisk limit + 1");
	expect(run.notes == 0U, "ramdisk limit + 1", "nothing was read");
	run_end(&run);
	disk_close(&disk);

	/* On the small volume a size the volume cannot hold is refused at the lookup. */
	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	entry = entry_find(&volume, "ramdisk.img");
	put32(entry + 28, 922746881U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC4, "/ramdisk.img", "bad cluster chain", "a ramdisk larger than the volume");
	run_end(&run);
	disk_close(&disk);
}

/* The files of the card, their names in reports and their codes. */
static const struct {
	const char *path;
	const char *what;
	uint32_t led;
} card_files[] = {
	{"zedbsd.cfg", "/zedbsd.cfg", 0xC3},
	{"sbi.bin", "/sbi.bin", 0xC4},
	{"mp1.dtb", "/mp1.dtb", 0xC4},
	{"boot/zed/vmunix", "/boot/zed/vmunix", 0xC4},
	{"ramdisk.img", "/ramdisk.img", 0xC4},
};

/* Test 3: each file missing, empty or a directory. */
static void
test_missing(void)
{
	struct disk disk;
	struct volume volume;
	struct run run;
	unsigned index;
	uint8_t *entry;
	int ramdisk;

	for (index = 0; index < 5U; index++) {
		ramdisk = strcmp(card_files[index].path, "ramdisk.img") == 0;

		/* Missing: only the ramdisk may be. */
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		entry_find(&volume, card_files[index].path)[0] = 0xe5;
		run_load(&run, &disk, 0);
		if (ramdisk)
			expect(run.status == MP1_BOOT_OK, "missing ramdisk", "the load failed");
		else
			expect_failure(&run, card_files[index].led, card_files[index].what, "not found", card_files[index].path);
		run_end(&run);
		disk_close(&disk);

		/* Empty. */
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		file_replace(&volume, card_files[index].path, NULL, 0);
		run_load(&run, &disk, 0);
		expect_failure(&run, card_files[index].led, card_files[index].what, "empty file", card_files[index].path);
		run_end(&run);
		disk_close(&disk);

		/* A directory, which the ramdisk may not be either. */
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		entry = entry_find(&volume, card_files[index].path);
		entry[11] |= 0x10;
		run_load(&run, &disk, 0);
		expect_failure(&run, card_files[index].led, card_files[index].what, "file and directory mixed up", card_files[index].path);
		run_end(&run);
		disk_close(&disk);
	}

	/* A file where a directory of the kernel's path must be. */
	run_configuration(&run, &disk, "kernel=sbi.bin/vmunix\n");
	expect_failure(&run, 0xC4, "/sbi.bin/vmunix", "file and directory mixed up", "a file as a directory");
	run_end(&run);
	disk_close(&disk);
}

/* The FAT32 results by where they happen: damaged chains and volumes. */
static void
test_results(void)
{
	static const struct {
		const char *image;
		uint32_t offset;
		uint32_t bytes;
		uint32_t value;
		const char *what;
		const char *how;
		const char *label;
	} volume_damage[] = {
		/* offset from the start of the card; value written little endian. */
		{"mbr.img", 510, 2, 0, "partition table", "no FAT32 partition in the MBR", "no MBR signature"},
		{"mbr.img", 446 + 4, 1, 0x83, "partition table", "no FAT32 partition in the MBR", "no FAT32 partition"},
		{"disk.img", 510, 2, 0, "partition table", "no FAT32 partition in the MBR", "a GPT card without the signature"},
		{"disk.img", 446 + 4, 1, 0x83, "partition table", "no FAT32 partition in the MBR", "a GPT card without the protective entry"},
		{"disk.img", 446, 1, 0x80, "partition table", "no usable GPT", "a bootable protective entry"},
		{"disk.img", 446 + 8, 4, 2, "partition table", "no usable GPT", "a protective entry from block 2"},
		{"disk.img", PARTITION_LBA * BLOCK + 11, 2, 1024, "FAT32", "bad FAT32 boot sector", "sector size"},
		{"disk.img", PARTITION_LBA * BLOCK + 22, 2, 9, "FAT32", "not a FAT32 volume", "a FAT16 field"},
		{"disk.img", PARTITION_LBA * BLOCK + 66, 1, 0, "FAT32", "bad FAT32 boot sector", "no serial mark"},
		{"mbr.img", PARTITION_LBA * BLOCK + 11, 2, 1024, "FAT32", "bad FAT32 boot sector", "sector size on an MBR card"},
	};
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *entry;
	uint32_t cluster;
	unsigned index;
	unsigned byte;

	for (index = 0; index < sizeof(volume_damage) / sizeof(volume_damage[0]); index++) {
		disk_open(&disk, volume_damage[index].image);
		for (byte = 0; byte < volume_damage[index].bytes; byte++)
			disk.data[volume_damage[index].offset + byte] = (uint8_t)(volume_damage[index].value >> (8U * byte));
		run_load(&run, &disk, 0);
		expect_failure(&run, 0xC2, volume_damage[index].what, volume_damage[index].how, volume_damage[index].label);
		run_end(&run);
		disk_close(&disk);
	}

	for (index = 0; index < 5U; index++) {
		/* A bad chain seen at the lookup: an empty file that names a cluster. */
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		entry = entry_find(&volume, card_files[index].path);
		put32(entry + 28, 0);
		run_load(&run, &disk, 0);
		expect_failure(&run, card_files[index].led, card_files[index].what, "bad cluster chain", card_files[index].path);
		run_end(&run);
		disk_close(&disk);

		/*
		 * A bad chain seen while reading: a file of one cluster whose
		 * chain goes on, or a longer one cut after its first cluster.
		 */
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		entry = entry_find(&volume, card_files[index].path);
		cluster = entry_cluster(entry);
		if (get32(entry + 28) <= BLOCK)
			fat_set(&volume, cluster, cluster);
		else
			fat_set(&volume, cluster, 0x0fffffffU);
		run_load(&run, &disk, 0);
		expect_failure(&run, card_files[index].led, card_files[index].what, "bad cluster chain", card_files[index].path);
		if (index == 3U)
			expect(run.notes == 3U, "kernel chain", "the failure was in the segments");
		run_end(&run);
		disk_close(&disk);
	}
}

/* Test 5: kernels the loader refuses. */
static void
test_elf(void)
{
	/* A change of the ELF bytes: where, how wide, the value. */
	static const struct {
		size_t offset;
		unsigned bytes;
		uint64_t value;
		const char *how;
		const char *label;
	} damage[] = {
		{18, 2, 62, "not a kernel for this machine", "machine"},
		{64 + 24, 8, 0x80100000ULL, "not a kernel for this machine", "below the window"},
		{64 + 56 + 24, 8, 0x80204000ULL, "not a kernel for this machine", "overlap"},
		{64 + 2 * 56 + 32, 8, 0x100000ULL, "not a kernel for this machine", "a part outside the file"},
		{24, 8, KERNEL_VIRTUAL + 4U, "entry is not at 0x80200000", "entry"},
	};
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *kernel;
	uint8_t *data;
	size_t bytes;
	unsigned index;
	unsigned byte;

	kernel = file_load("vmunix", &bytes);
	for (index = 0; index < sizeof(damage) / sizeof(damage[0]); index++) {
		data = malloc(bytes);
		memcpy(data, kernel, bytes);
		for (byte = 0; byte < damage[index].bytes; byte++)
			data[damage[index].offset + byte] = (uint8_t)(damage[index].value >> (8U * byte));

		/* A segment moved with its physical address moves its virtual one. */
		if (damage[index].offset >= 64U && (damage[index].offset - 64U) % 56U == 24U)
			put64(data + damage[index].offset - 8U, KERNEL_VIRTUAL + damage[index].value - KERNEL_AT);
		if (index == 3U)
			put64(data + 64 + 2 * 56 + 40, 0x100000ULL);

		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		file_replace(&volume, "boot/zed/vmunix", data, bytes);
		run_load(&run, &disk, 0);
		expect_failure(&run, 0xC5, "/boot/zed/vmunix", damage[index].how, damage[index].label);
		expect(run.notes == 0U, damage[index].label, "nothing long was read");
		expect(!read_any(&run, &volume, "sbi.bin", 0) && !read_any(&run, &volume, "ramdisk.img", 0),
		       damage[index].label, "the long files were not read");
		run_end(&run);
		disk_close(&disk);
		free(data);
	}
	free(kernel);
}

/* Test 6: trees the loader cannot fill, and the ones at the edges. */
static void
test_tree(void)
{
	static const struct {
		const char *tree;
		int ramdisk;
		const char *how;
		const char *expected;
	} cases[] = {
		{"nobootargs", 1, "no /chosen/bootargs", NULL},
		{"short", 1, "no room for the command line", NULL},
		{"exact", 1, NULL, "expected-exact.dtb"},
		{"noinitrd", 1, "no /chosen/linux,initrd-start", NULL},
		{"noinitrd", 0, NULL, "expected-noinitrd.dtb"},
		{"initrd4", 1, "/chosen/linux,initrd-start is not 8 bytes", NULL},
		{"initrd4", 0, "/chosen/linux,initrd-start is not 8 bytes", NULL},
		{"noend", 1, "no /chosen/linux,initrd-end", NULL},
		{"noend", 0, NULL, "expected-noend.dtb"},
		{"end4", 1, "/chosen/linux,initrd-end is not 8 bytes", NULL},
		{"end4", 0, "/chosen/linux,initrd-end is not 8 bytes", NULL},
		{"notimebase", 1, "no /cpus/timebase-frequency", NULL},
	};
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *tree;
	char name[64];
	size_t bytes;
	size_t plain_bytes;
	uint8_t *plain;
	unsigned index;
	unsigned kind;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(name, sizeof(name), "%s.dtb", cases[index].tree);
		tree = file_load(name, &bytes);
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		file_replace(&volume, "mp1.dtb", tree, bytes);
		if (!cases[index].ramdisk)
			entry_find(&volume, "ramdisk.img")[0] = 0xe5;
		run_load(&run, &disk, 0);
		if (cases[index].how == NULL) {
			expect(run.status == MP1_BOOT_OK, name, "the load failed");
			expect_tree(&run, cases[index].expected, name);
		} else {
			expect_failure(&run, 0xC6, "/mp1.dtb", cases[index].how, name);
			if (index == 1U)
				expect_numbers(&run, MP1_BOOT_DETAIL_ROOM, 58, 59, name);
			expect(!read_any(&run, &volume, "sbi.bin", 0), name, "sbi was not read");
			expect(!read_any(&run, &volume, "boot/zed/vmunix", 1), name, "the kernel's body was not read");
			if (cases[index].ramdisk)
				expect(!read_any(&run, &volume, "ramdisk.img", 0), name, "the ramdisk was not read");
		}
		run_end(&run);
		disk_close(&disk);
		free(tree);
	}

	/* A bad magic, a total size past the file, and a bad token. */
	plain = file_load("mp1.dtb", &plain_bytes);
	for (kind = 0; kind < 3U; kind++) {
		tree = malloc(plain_bytes);
		memcpy(tree, plain, plain_bytes);
		if (kind == 0U) {
			tree[0] ^= 0xffU;
		} else if (kind == 1U) {
			tree[4] = 0;
			tree[5] = (uint8_t)((plain_bytes + 1U) >> 16);
			tree[6] = (uint8_t)((plain_bytes + 1U) >> 8);
			tree[7] = (uint8_t)(plain_bytes + 1U);
		} else {
			/* The structure block starts where the header says, with a node. */
			tree[((uint32_t)tree[10] << 8 | tree[11]) + 3U] = 7;
		}
		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		file_replace(&volume, "mp1.dtb", tree, plain_bytes);
		run_load(&run, &disk, 0);
		expect_failure(&run, 0xC6, "/mp1.dtb", kind == 2U ? "damaged device tree" : "not a device tree", "a broken tree");
		expect(!read_any(&run, &volume, "sbi.bin", 0), "a broken tree", "sbi was not read");
		run_end(&run);
		disk_close(&disk);
		free(tree);
	}
	free(plain);
}

/*
 * Test 6, continued: damage past /chosen, or that only shows once the tree
 * has been written.  The firmware could not read any of these.
 */
static void
test_tree_ends(void)
{
	static const struct {
		const char *tree;
		const char *label;
	} cases[] = {
		{"mp1.dtb", "a bad token after /chosen"},
		{"mp1.dtb", "a node's end where the tree ends"},
		{"mp1.dtb", "a root that does not close"},
		{"mp1.dtb", "a reservation list inside the command line's room"},
		{"exact.dtb", "a reservation list that the command line overwrites"},
	};
	struct disk disk;
	struct volume volume;
	struct run run;
	uint8_t *tree;
	uint32_t end;
	size_t bytes;
	size_t at;
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		tree = file_load(cases[index].tree, &bytes);

		/* The structure block ends with the root's end and the end token. */
		end = tree_cell(tree, 8) + tree_cell(tree, 36);
		expect(tree_cell(tree, end - 8U) == 2U && tree_cell(tree, end - 4U) == 9U, cases[index].label, "the tree's end");

		if (index == 0U) {
			/* The memory node, which follows /chosen. */
			for (at = tree_cell(tree, 8); at < end; at += 4U) {
				if (memcmp(tree + at, "memory@80000000", 16) == 0)
					break;
			}
			tree_put_cell(tree, at - 4U, 7);
		} else if (index == 1U) {
			tree_put_cell(tree, end - 4U, 2);
		} else if (index == 2U) {
			tree_put_cell(tree, end - 8U, 4);
		} else {
			/*
			 * The list starts at the first 8-aligned byte of bootargs' room,
			 * zeroed so that it has its end before the command line is
			 * written.  In the large room it still has one afterwards.
			 */
			at = tree_property(tree, index == 3U ? BOOTARGS_ROOM : 59U);
			memset(tree + at, 0, index == 3U ? BOOTARGS_ROOM : 59U);
			tree_put_cell(tree, 16, (uint32_t)((at + 7U) & ~(size_t)7U));
		}

		disk_open(&disk, "disk.img");
		volume_open(&volume, &disk);
		file_replace(&volume, "mp1.dtb", tree, bytes);
		run_load(&run, &disk, 0);
		expect_failure(&run, 0xC6, "/mp1.dtb", "damaged device tree", cases[index].label);
		expect(!read_any(&run, &volume, "sbi.bin", 0), cases[index].label, "sbi was not read");
		expect(!read_any(&run, &volume, "ramdisk.img", 0), cases[index].label, "the ramdisk was not read");
		run_end(&run);
		disk_close(&disk);
		free(tree);
	}
}

/* Loads a card that must boot, and checks what was placed. */
static void
expect_load(
	struct disk *disk,
	const char *label)
{
	struct run run;
	uint8_t *kernel;
	uint8_t *sbi;
	size_t bytes;

	kernel = file_load("vmunix", &bytes);
	sbi = file_load("sbi.bin", &bytes);
	run_load(&run, disk, 0);
	expect(run.status == MP1_BOOT_OK, label, "the load failed");
	if (run.status == MP1_BOOT_OK) {
		expect_placed(&run, SBI_AT, sbi, SBI_BYTES, label);
		expect_tree(&run, "expected.dtb", label);
		expect_kernel(&run, kernel, label);
		expect_command(&run, COMMAND, label);
		expect(run.state->skipped_count == 0U && run.notes == 4U, label, "nothing to say of the other partitions");
		expect(run.state->rates.cpu == MP1_FDT_RATE_WRITTEN && run.state->rates.peripheral == MP1_FDT_RATE_WRITTEN, label,
		       "both clock rates were written");
	}
	run_end(&run);
	free(sbi);
	free(kernel);
}

/* Checks one partition that was passed over. */
static void
expect_skipped(
	const struct run *run,
	unsigned index,
	uint64_t first,
	uint32_t led,
	const char *what,
	const char *how,
	const char *label)
{
	const struct mp1_boot_skipped *skipped;
	char message[256];
	int same;

	skipped = &run->state->skipped[index];
	same = index < run->state->skipped_count && skipped->first == first && skipped->led == led &&
	       strcmp(skipped->what, what) == 0 && strcmp(skipped->how, how) == 0;
	snprintf(message, sizeof(message), "partition %u of %u: wanted %llu 0x%X %s: %s", index,
		 run->state->skipped_count, (unsigned long long)first, led, what, how);
	expect(same, label, message);
}

/* Moves an entry of both tables of a composed disk, and seals them again. */
static void
move_entry(
	struct disk *disk,
	unsigned from,
	unsigned to)
{
	uint64_t tables[2];
	uint8_t *table;
	unsigned index;

	tables[0] = 2U;
	tables[1] = disk->blocks - 1U - GPT_TABLE_BLOCKS;
	for (index = 0; index < 2U; index++) {
		table = disk->data + (size_t)tables[index] * BLOCK;
		memcpy(table + to * 128U, table + from * 128U, 128U);
		memset(table + from * 128U, 0, 128U);
	}
	gpt_seal(disk, 1);
	gpt_seal(disk, disk->blocks - 1U);
}

/*
 * Gives a volume a root directory of two clusters without zedbsd.cfg, so that
 * looking for it reads the FAT, and marks every other cluster of the FAT's
 * first block bad.
 */
static void
long_root_and_bad_fat(
	struct disk *disk,
	uint64_t first)
{
	struct volume volume;
	uint8_t *root;
	uint32_t second;
	uint32_t cluster;
	uint32_t offset;
	uint32_t bytes;

	volume_open_at(&volume, disk, first);
	entry_find(&volume, "zedbsd.cfg")[0] = 0xe5;

	/* A free cluster for the rest of the root. */
	for (second = 3U; fat_get(&volume, second) != 0U; second++)
		;

	/* The first cluster is full, so that a search goes on to the second. */
	root = cluster_at(&volume, volume.root);
	bytes = volume.cluster_sectors * BLOCK;
	for (offset = 0; offset < bytes; offset += 32U) {
		if (root[offset] == 0U)
			root[offset] = 0xe5;
	}
	memset(cluster_at(&volume, second), 0, bytes);

	for (cluster = 3U; cluster < BLOCK / 4U; cluster++)
		fat_set(&volume, cluster, 0x0ffffff7U);
	fat_set(&volume, volume.root, second);
	fat_set(&volume, second, 0x0fffffffU);
}

/* The GPT's two copies: the backup when the primary is damaged, neither when both are. */
static void
test_gpt_copies(void)
{
	/* A byte of a header, or of the table: the block of the copy and the offset. */
	static const struct {
		int table;
		uint32_t offset;
		const char *label;
	} damage[] = {
		{0, 0, "the header's signature"},
		{0, 72, "the header's table block"},
		{0, 88, "the header's table checksum"},
		{1, 32, "the first partition's start"},
		{1, 4000, "an unused entry"},
	};
	struct disk disk;
	struct run run;
	uint64_t last;
	uint64_t at;
	unsigned index;

	for (index = 0; index < sizeof(damage) / sizeof(damage[0]); index++) {
		/* The primary only: the backup is used. */
		disk_open(&disk, "disk.img");
		last = disk.blocks - 1U;
		at = damage[index].table ? 2U : 1U;
		disk.data[(size_t)at * BLOCK + damage[index].offset] ^= 1U;
		run_load(&run, &disk, 0);
		expect(run.status == MP1_BOOT_OK && run.state->backup_gpt == 1U, damage[index].label, "the backup boots");
		run_end(&run);

		/* Both. */
		at = damage[index].table ? last - GPT_TABLE_BLOCKS : last;
		disk.data[(size_t)at * BLOCK + damage[index].offset] ^= 1U;
		run_load(&run, &disk, 0);
		expect_failure(&run, 0xC2, "partition table", "no usable GPT", damage[index].label);
		run_end(&run);
		disk_close(&disk);
	}

	/* Neither copy can be read. */
	disk_open(&disk, "disk.img");
	unreadable[0] = 1;
	unreadable[1] = disk.blocks - 1U;
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC1, "partition table", "read error", "neither GPT header can be read");
	run_end(&run);
	unreadable[0] = UINT64_MAX;
	unreadable[1] = UINT64_MAX;
	disk_close(&disk);

	/* No partition of a type that may hold FAT32. */
	compose(&disk, 1);
	disk.data[2U * BLOCK] ^= 1U;
	disk.data[(size_t)(disk.blocks - 1U - GPT_TABLE_BLOCKS) * BLOCK] ^= 1U;
	gpt_seal(&disk, 1);
	gpt_seal(&disk, disk.blocks - 1U);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC2, "partition table", "no FAT32 partition in the GPT", "no candidate");
	run_end(&run);
	disk_close(&disk);
}

/* Which of several partitions boots, and what is said when none can. */
static void
test_gpt_candidates(void)
{
	struct disk disk;
	struct run run;

	/* A basic data partition with something else, then the boot volume. */
	compose(&disk, 2);
	make_exfat(&disk, slot_first(0));
	expect_load(&disk, "an exFAT partition first");
	disk_close(&disk);

	/* A FAT32 volume without the configuration, then the boot volume. */
	compose(&disk, 2);
	remove_configuration(&disk, slot_first(0));
	expect_load(&disk, "a volume without zedbsd.cfg first");
	disk_close(&disk);

	/* A FAT32 volume whose configuration is a directory, then the boot volume. */
	compose(&disk, 2);
	directory_configuration(&disk, slot_first(0));
	expect_load(&disk, "a directory zedbsd.cfg first");
	disk_close(&disk);

	/* A partition whose first block cannot be read, then the boot volume. */
	compose(&disk, 2);
	unreadable[0] = slot_first(0);
	expect_load(&disk, "an unreadable partition first");
	unreadable[0] = UINT64_MAX;
	disk_close(&disk);

	/* Two that cannot boot: the first one's reason. */
	compose(&disk, 2);
	break_sector_size(&disk, slot_first(0));
	remove_configuration(&disk, slot_first(1));
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC2, "FAT32", "bad FAT32 boot sector", "two bad partitions");
	expect(run.state->skipped_count == 2U, "two bad partitions", "both counted");
	expect_skipped(&run, 0, 2048U, 0xC2, "FAT32", "bad FAT32 boot sector", "two bad partitions");
	expect_skipped(&run, 1, 71680U, 0xC3, "/zedbsd.cfg", "not found", "two bad partitions");
	run_end(&run);
	disk_close(&disk);

	/* Five: four are kept, all are counted. */
	compose(&disk, 5);
	remove_configuration(&disk, slot_first(0));
	break_sector_size(&disk, slot_first(1));
	break_fat16_field(&disk, slot_first(2));
	break_serial_mark(&disk, slot_first(3));
	directory_configuration(&disk, slot_first(4));
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC3, "/zedbsd.cfg", "not found", "five bad partitions");
	expect(run.state->skipped_count == 5U, "five bad partitions", "five counted");
	expect_skipped(&run, 2, 141312U, 0xC2, "FAT32", "not a FAT32 volume", "five bad partitions");
	expect_skipped(&run, 3, 210944U, 0xC2, "FAT32", "bad FAT32 boot sector", "five bad partitions");
	run_end(&run);
	disk_close(&disk);

	/*
	 * A volume whose FAT is not the next one's: its root takes two clusters
	 * and has no configuration.  The next volume is read by its own FAT.
	 */
	compose(&disk, 2);
	long_root_and_bad_fat(&disk, slot_first(0));
	expect_load(&disk, "another FAT first");
	disk_close(&disk);

	/*
	 * A bad candidate, then one in the table's second block, which can no
	 * longer be read: the card's error, not the first candidate's reason.
	 */
	compose(&disk, 2);
	break_sector_size(&disk, slot_first(0));
	move_entry(&disk, 1U, 4U);
	expect_load(&disk, "a candidate in the second block of the table");
	once_readable = 3U;
	once_read = 0;
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC1, "partition table", "read error", "the table cannot be read further");
	run_end(&run);
	once_readable = UINT64_MAX;
	disk_close(&disk);

	/* The first one cannot be read and the other is bad: the card's error. */
	compose(&disk, 2);
	break_sector_size(&disk, slot_first(1));
	unreadable[0] = slot_first(0);
	run_load(&run, &disk, 0);
	expect_failure(&run, 0xC1, "FAT32", "read error", "unreadable then bad");
	run_end(&run);
	unreadable[0] = UINT64_MAX;
	disk_close(&disk);
}

/* Reads a big-endian cell of a tree. */
static uint32_t
tree_cell(
	const uint8_t *tree,
	size_t at)
{
	return (uint32_t)tree[at] << 24 | (uint32_t)tree[at + 1U] << 16 | (uint32_t)tree[at + 2U] << 8 | tree[at + 3U];
}

/* Writes a big-endian cell of a tree. */
static void
tree_put_cell(
	uint8_t *tree,
	size_t at,
	uint32_t value)
{
	tree[at] = (uint8_t)(value >> 24);
	tree[at + 1U] = (uint8_t)(value >> 16);
	tree[at + 2U] = (uint8_t)(value >> 8);
	tree[at + 3U] = (uint8_t)value;
}

/* Finds where the value of the property of this length lies in a tree. */
static size_t
tree_property(
	const uint8_t *tree,
	uint32_t length)
{
	size_t at;

	/* A property is its token, its length, its name's place and its value. */
	for (at = tree_cell(tree, 8); at < tree_cell(tree, 4); at += 4U) {
		if (tree_cell(tree, at) == 3U && tree_cell(tree, at + 4U) == length)
			break;
	}
	return at + 12U;
}

/*
 * Test 7: every read of a good load, failing in turn.  On the GPT card the
 * second read is the primary header and the 32 after it the primary table:
 * a failure of one of those boots from the backup.  Every other failure stops
 * with 0xC1, as every one does on the MBR card.
 */
static void
test_read_failures(void)
{
	struct disk disk;
	struct run run;
	unsigned long total;
	unsigned long which;
	unsigned long good;
	unsigned long recovered;

	disk_open(&disk, "disk.img");
	run_load(&run, &disk, 0);
	total = run.reads;
	run_end(&run);

	good = 0;
	recovered = 0;
	for (which = 1; which <= total; which++) {
		run_load(&run, &disk, which);
		if (which >= 2U && which < 2U + 1U + GPT_TABLE_BLOCKS) {
			if (run.status == MP1_BOOT_OK && run.state->backup_gpt == 1U)
				recovered++;
		} else if (run.status == MP1_BOOT_FAILED && run.failure.led == 0xC1) {
			good++;
		}
		run_end(&run);
	}
	printf("read failures: GPT %lu reads, %lu stopped with 0xC1, %lu booted from the backup\n", total, good, recovered);
	expect(recovered == 1U + GPT_TABLE_BLOCKS, "read failures", "every failed read of the primary boots from the backup");
	expect(total > 1U + GPT_TABLE_BLOCKS && good == total - 1U - GPT_TABLE_BLOCKS,
	       "read failures", "every other failed read must stop with 0xC1");
	disk_close(&disk);

	disk_open(&disk, "mbr.img");
	run_load(&run, &disk, 0);
	total = run.reads;
	run_end(&run);

	good = 0;
	for (which = 1; which <= total; which++) {
		run_load(&run, &disk, which);
		if (run.status == MP1_BOOT_FAILED && run.failure.led == 0xC1)
			good++;
		run_end(&run);
	}
	printf("read failures: MBR %lu reads, %lu stopped with 0xC1\n", total, good);
	expect(total > 0U && good == total, "read failures", "every failed read must stop with 0xC1");
	disk_close(&disk);
}

/* Says which input hung. */
static void
alarm_handler(
	int signal_number)
{
	static const char message[] = "FAIL: a load did not end within 5 seconds\n";
	ssize_t written;

	(void)signal_number;
	written = write(1, message, sizeof(message) - 1U);
	(void)written;
	_exit(1);
}

/* Test 9: random damage of the card's metadata. */
static void
test_damage(void)
{
	static struct {
		size_t offset;
		size_t bytes;
	} target[16];
	struct disk disk;
	struct volume volume;
	struct run run;
	unsigned targets;
	unsigned long outcome[256];
	size_t where[4];
	uint8_t before[4];
	unsigned iteration;
	unsigned changes;
	unsigned change;
	unsigned pick;
	static const char *const directories[] = {"boot", "boot/zed"};
	unsigned index;

	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);

	/* The MBR, both GPT headers and the primary table, the boot sector, the FAT and the directories. */
	targets = 0;
	target[targets].offset = 0;
	target[targets++].bytes = BLOCK;
	target[targets].offset = BLOCK;
	target[targets++].bytes = 92;
	target[targets].offset = 2U * BLOCK;
	target[targets++].bytes = 512;
	target[targets].offset = (size_t)(disk.blocks - 1U) * BLOCK;
	target[targets++].bytes = 92;
	target[targets].offset = (size_t)PARTITION_LBA * BLOCK;
	target[targets++].bytes = 90;
	target[targets].offset = (size_t)(PARTITION_LBA + volume.reserved) * BLOCK;
	target[targets++].bytes = 4096;
	target[targets].offset = (size_t)(cluster_at(&volume, volume.root) - disk.data);
	target[targets++].bytes = volume.cluster_sectors * BLOCK;
	for (index = 0; index < 2U; index++) {
		target[targets].offset = (size_t)(cluster_at(&volume, entry_cluster(entry_find(&volume, directories[index]))) - disk.data);
		target[targets++].bytes = volume.cluster_sectors * BLOCK;
	}

	/* The configuration, the ELF header and the start and end of the tree. */
	target[targets].offset = (size_t)(cluster_at(&volume, entry_cluster(entry_find(&volume, "zedbsd.cfg"))) - disk.data);
	target[targets++].bytes = 64;
	target[targets].offset = (size_t)(cluster_at(&volume, entry_cluster(entry_find(&volume, "boot/zed/vmunix"))) - disk.data);
	target[targets++].bytes = 232;
	target[targets].offset = (size_t)(cluster_at(&volume, entry_cluster(entry_find(&volume, "mp1.dtb"))) - disk.data);
	target[targets++].bytes = volume.cluster_sectors * BLOCK;

	signal(SIGALRM, alarm_handler);
	memset(outcome, 0, sizeof(outcome));
	srand(488);
	for (iteration = 0; iteration < FUZZ_ITERATIONS; iteration++) {
		changes = 1U + (unsigned)rand() % 4U;
		for (change = 0; change < changes; change++) {
			pick = (unsigned)rand() % targets;
			where[change] = target[pick].offset + (size_t)rand() % target[pick].bytes;
			before[change] = disk.data[where[change]];
			disk.data[where[change]] = (uint8_t)rand();
		}

		alarm(5);
		run_load(&run, &disk, 0);
		alarm(0);
		outcome[run.status == MP1_BOOT_OK ? 0U : run.failure.led & 0xffU]++;
		run_end(&run);

		for (change = changes; change != 0U; change--)
			disk.data[where[change - 1U]] = before[change - 1U];
	}
	printf("damage: %d iterations: loaded %lu, C1 %lu, C2 %lu, C3 %lu, C4 %lu, C5 %lu, C6 %lu\n",
	       FUZZ_ITERATIONS, outcome[0], outcome[0xC1], outcome[0xC2], outcome[0xC3], outcome[0xC4], outcome[0xC5], outcome[0xC6]);
	expect(outcome[0] + outcome[0xC1] + outcome[0xC2] + outcome[0xC3] + outcome[0xC4] + outcome[0xC5] + outcome[0xC6] == FUZZ_ITERATIONS,
	       "damage", "every load ends loaded or with a known code");
	disk_close(&disk);
}

#else

/* The console's text, the code shown and where the run ended. */
static char console[8192];
static size_t console_used;
static uint32_t console_led;
static jmp_buf console_end;
static uint64_t entered_firmware;
static uint64_t entered_tree;
static struct disk *console_disk;
static uint64_t console_fail_lba;
static uint64_t console_fail_lba2 = UINT64_MAX;
static uint32_t resumed_block_addressed;
static uint32_t resumed_rca;

/* What the SysRegs' clock registers read, and the page they are in. */
static uint32_t console_cpu_hz = 300000000U;
static uint32_t console_peripheral_hz = 150000000U;
#define CONSOLE_SYSREGS		(MP1_SYSREGS_CPU_HZ & ~0xfffUL)

/* What stage 2 says last of a good card: the clock rates and the start. */
static const char console_tail[] =
	"loader: timebase 300000000 Hz\nloader: peripheral clock 150000000 Hz\nloader: starting\n";

void mp1_stage2_main(const struct mp1_record *record);
void mp1_enter_firmware(uint64_t firmware, uint64_t device_tree);

/* Keeps a character of the console. */
void
mp1_uart_putc(
	char character)
{
	if (console_used + 1U < sizeof(console))
		console[console_used++] = character;
	console[console_used] = '\0';
}

/* Keeps a string of the console. */
void
mp1_uart_puts(
	const char *text)
{
	while (*text != '\0')
		mp1_uart_putc(*text++);
}

/* Keeps a number of the console. */
void
mp1_uart_put_decimal(
	uint64_t value)
{
	char digits[32];

	snprintf(digits, sizeof(digits), "%llu", (unsigned long long)value);
	mp1_uart_puts(digits);
}

/* Takes over the card as the record says. */
void
mp1_sd_resume(
	struct mp1_sd_card *card,
	uint32_t block_addressed,
	uint32_t rca)
{
	(void)card;
	resumed_block_addressed = block_addressed;
	resumed_rca = rca;
}

/* Reads the image, or fails at the chosen block as a damaged transfer does. */
int
mp1_sd_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	(void)context;
	if (console_fail_lba >= lba && console_fail_lba < lba + blocks)
		return MP1_SD_DATA_CRC;
	if (console_fail_lba2 >= lba && console_fail_lba2 < lba + blocks)
		return MP1_SD_DATA_CRC;
	if (lba + blocks > console_disk->blocks)
		return MP1_SD_DATA_TIMEOUT;
	memcpy(buffer, console_disk->data + (size_t)lba * BLOCK, (size_t)blocks * BLOCK);
	return MP1_SD_OK;
}

/* Names the results the test makes. */
const char *
mp1_sd_result_name(
	int result)
{
	if (result == MP1_SD_DATA_CRC)
		return "data CRC error";
	return "other";
}

/* The line of stop.c's mp1_stop(), and the end of the run. */
void
mp1_stop(
	uint32_t led,
	const char *what,
	const char *how)
{
	console_led = led;
	mp1_uart_puts("loader: ");
	mp1_uart_puts(what);
	mp1_uart_puts(": ");
	mp1_uart_puts(how);
	mp1_uart_puts("\n");
	longjmp(console_end, 1);
}

/* Notes the code of a report that stage2.c writes. */
void
mp1_stop_begin(
	uint32_t led)
{
	console_led = led;
}

/* Ends a run. */
void
mp1_wait(void)
{
	longjmp(console_end, 1);
}

/* Notes where the firmware was entered and ends the run. */
void
mp1_enter_firmware(
	uint64_t firmware,
	uint64_t device_tree)
{
	entered_firmware = firmware;
	entered_tree = device_tree;
	longjmp(console_end, 2);
}

/* Runs stage2.c on a card and a record, with physical memory at its addresses. */
static int
console_run(
	struct disk *disk,
	const struct mp1_record *record)
{
	uint8_t *memory;
	int ended;

	memory = mmap((void *)(uintptr_t)SBI_AT, 0x40000000UL, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
	if (memory != (uint8_t *)(uintptr_t)SBI_AT) {
		perror("mmap at 0x80000000");
		exit(2);
	}
	memory = mmap((void *)(uintptr_t)CONSOLE_SYSREGS, 0x1000UL, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (memory != (uint8_t *)(uintptr_t)CONSOLE_SYSREGS) {
		perror("mmap of the SysRegs");
		exit(2);
	}
	*(volatile uint32_t *)MP1_SYSREGS_CPU_HZ = console_cpu_hz;
	*(volatile uint32_t *)MP1_SYSREGS_PERIPH_HZ = console_peripheral_hz;
	console_disk = disk;
	console_used = 0;
	console[0] = '\0';
	console_led = 0;
	entered_firmware = 0;
	entered_tree = 0;
	ended = setjmp(console_end);
	if (ended == 0)
		mp1_stage2_main(record);
	return ended;
}

/* Releases the memory of a run. */
static void
console_release(void)
{
	munmap((void *)(uintptr_t)SBI_AT, 0x40000000UL);
	munmap((void *)(uintptr_t)CONSOLE_SYSREGS, 0x1000UL);
}

/* Checks the text and the code of a stopped run. */
static void
console_expect(
	const char *text,
	uint32_t led,
	const char *label)
{
	char message[9000];
	int same;

	same = strcmp(console, text) == 0 && console_led == led && entered_firmware == 0;
	snprintf(message, sizeof(message), "code 0x%X, said:\n%s", console_led, console);
	expect(same, label, message);
}

/*
 * The lines of the clock rates and the tree the firmware gets, for rates the
 * tree has, one it has not, and registers that are not believed.
 */
static void
test_console_rates(
	const struct mp1_record *record,
	const char *good)
{
	static const struct {
		uint32_t cpu_hz;
		uint32_t peripheral_hz;
		const char *lines;
		const char *tree;
	} cases[] = {
		{200000000U, 100000000U, "", "expected-kept.dtb"},
		{300000000U, 100000000U, "loader: timebase 300000000 Hz\n", "expected-cpu-only.dtb"},
		{0U, 2000000000U,
		 "loader: timebase 0 Hz is out of range, the device tree's value stays\n"
		 "loader: peripheral clock 2000000000 Hz is out of range, the device tree's value stays\n",
		 "expected-kept.dtb"},
	};
	struct disk disk;
	char expected[2048];
	uint8_t *tree;
	size_t tree_bytes;
	unsigned index;
	int ended;

	disk_open(&disk, "disk.img");
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		console_cpu_hz = cases[index].cpu_hz;
		console_peripheral_hz = cases[index].peripheral_hz;
		ended = console_run(&disk, record);
		snprintf(expected, sizeof(expected), "%.*s%sloader: starting\n",
			 (int)(strlen(good) - strlen(console_tail)), good, cases[index].lines);
		expect(ended == 2 && strcmp(console, expected) == 0, "console: clock rates", console);
		tree = file_load(cases[index].tree, &tree_bytes);
		expect(memcmp((const void *)(uintptr_t)TREE_AT, tree, tree_bytes) == 0, "console: clock rates", cases[index].tree);
		free(tree);
		console_release();
	}
	console_cpu_hz = 300000000U;
	console_peripheral_hz = 150000000U;
	disk_close(&disk);
}

/* The console's lines, the handing over and the stops, through stage2.c itself. */
static void
test_console(void)
{
	struct mp1_record record;
	struct disk disk;
	struct volume volume;
	uint8_t *tree;
	uint8_t *ramdisk;
	uint8_t *data;
	char expected[1024];
	size_t tree_bytes;
	size_t ramdisk_bytes;
	size_t kernel_bytes;
	uint8_t *kernel;
	int ended;

	record.magic = 0x3148504dU;
	record.version = 1;
	record.size = 24;
	record.block_addressed = 1;
	record.rca = 0x1234;
	record.copy = 0;
	tree = file_load("mp1.dtb", &tree_bytes);
	free(tree);
	kernel = file_load("vmunix", &kernel_bytes);
	free(kernel);
	ramdisk = file_load("ramdisk.img", &ramdisk_bytes);

	/* A good card: a line before each file and one before the firmware. */
	console_fail_lba = UINT64_MAX;
	disk_open(&disk, "disk.img");
	ended = console_run(&disk, &record);
	snprintf(expected, sizeof(expected),
		 "loader: /mp1.dtb: %zu bytes\nloader: /sbi.bin: 30001 bytes\n"
		 "loader: /boot/zed/vmunix: %zu bytes\nloader: /ramdisk.img: 100003 bytes\n%s",
		 tree_bytes, kernel_bytes, console_tail);
	expect(ended == 2 && strcmp(console, expected) == 0, "console: good", console);
	expect(entered_firmware == SBI_AT && entered_tree == TREE_AT, "console: good", "the firmware's entry and tree");
	expect(resumed_block_addressed == 1 && resumed_rca == 0x1234, "console: good", "the card was taken over");
	tree = file_load("expected.dtb", &tree_bytes);
	expect(memcmp((const void *)(uintptr_t)TREE_AT, tree, tree_bytes) == 0 &&
	       memcmp((const void *)(uintptr_t)RAMDISK_AT, ramdisk, ramdisk_bytes) == 0, "console: good", "the memory");
	free(tree);
	console_release();

	/* The GPT's cards, and the card with an MBR, say the same. */
	test_console_gpt(&record, expected);

	/* What stage 2 says of the clock rates. */
	test_console_rates(&record, expected);

	/* A read error of the kernel's body names what the card said. */
	volume_open(&volume, &disk);
	console_fail_lba = cluster_lba(&volume, entry_cluster(entry_find(&volume, "boot/zed/vmunix"))) + 8U;
	ended = console_run(&disk, &record);
	expect(ended == 1 && console_led == 0xC1 && strstr(console, "loader: /boot/zed/vmunix: data CRC error\n") != NULL,
	       "console: read error", console);
	console_release();

	/* A read error of the MBR. */
	console_fail_lba = 0;
	console_run(&disk, &record);
	console_expect("loader: partition table: data CRC error\n", 0xC1, "console: MBR read error");
	console_release();
	console_fail_lba = UINT64_MAX;

	/* A record stage 1 did not write. */
	record.magic = 0;
	console_run(&disk, &record);
	console_expect("loader: record: bad magic\n", 0xB2, "console: record magic");
	console_release();
	record.magic = 0x3148504dU;
	record.version = 2;
	console_run(&disk, &record);
	console_expect("loader: record: unknown version\n", 0xB2, "console: record version");
	console_release();
	record.version = 1;
	record.size = 20;
	console_run(&disk, &record);
	console_expect("loader: record: bad size\n", 0xB2, "console: record size");
	console_release();
	record.size = 24;

	/* The forms of the numbers. */
	file_resize(&volume, "sbi.bin", 1048577U);
	console_run(&disk, &record);
	console_expect("loader: /sbi.bin: 1048577 bytes, at most 1048576\n", 0xC4, "console: too large");
	console_release();
	disk_close(&disk);

	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	file_replace(&volume, "zedbsd.cfg", (const uint8_t *)"kernel=boot/zed/vmunix\nrootpart=x\ncpus = 1\n", 43);
	console_run(&disk, &record);
	console_expect("loader: /zedbsd.cfg: line 3: invalid-character\n", 0xC3, "console: line");
	console_release();
	file_replace(&volume, "zedbsd.cfg", (const uint8_t *)"rootpart=x\n", 11);
	console_run(&disk, &record);
	console_expect("loader: /zedbsd.cfg: missing-kernel\n", 0xC3, "console: no line");
	console_release();
	disk_close(&disk);

	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	file_resize(&volume, "boot/zed/vmunix", 511);
	console_run(&disk, &record);
	console_expect("loader: /boot/zed/vmunix: 511 bytes, at least 512\n", 0xC4, "console: too small");
	console_release();
	entry_find(&volume, "boot/zed/vmunix")[0] = 0xe5;
	console_run(&disk, &record);
	console_expect("loader: /boot/zed/vmunix: not found\n", 0xC4, "console: missing");
	console_release();
	disk_close(&disk);

	disk_open(&disk, "disk.img");
	volume_open(&volume, &disk);
	data = file_load("short.dtb", &tree_bytes);
	file_replace(&volume, "mp1.dtb", data, tree_bytes);
	console_run(&disk, &record);
	snprintf(expected, sizeof(expected),
		 "loader: /mp1.dtb: %zu bytes\nloader: /mp1.dtb: no room for the command line: 58 bytes, needs 59\n", tree_bytes);
	console_expect(expected, 0xC6, "console: room");
	console_release();
	disk_close(&disk);
	free(data);
	free(ramdisk);
}

/*
 * The console of the GPT's cases; good is what a boot without anything to
 * report says.
 */
static void
test_console_gpt(
	const struct mp1_record *record,
	const char *good)
{
	struct disk disk;
	char expected[2048];
	int ended;

	/* A card with an MBR. */
	disk_open(&disk, "mbr.img");
	ended = console_run(&disk, record);
	expect(ended == 2 && strcmp(console, good) == 0, "console: MBR card", console);
	console_release();
	disk_close(&disk);

	/* A damaged primary header: the backup, said once before starting. */
	disk_open(&disk, "disk.img");
	disk.data[BLOCK] ^= 1U;
	ended = console_run(&disk, record);
	snprintf(expected, sizeof(expected), "%.*sloader: the primary GPT is damaged, using the backup\n%s",
		 (int)(strlen(good) - strlen(console_tail)), good, console_tail);
	expect(ended == 2 && strcmp(console, expected) == 0, "console: backup GPT", console);
	console_release();

	/* A damaged primary and no configuration: the backup is still said. */
	remove_configuration(&disk, PARTITION_LBA);
	console_run(&disk, record);
	console_expect("loader: the primary GPT is damaged, using the backup\n"
		       "loader: /zedbsd.cfg: not found\n", 0xC3, "console: backup GPT and no zedbsd.cfg");
	console_release();

	/* Both damaged. */
	disk.data[(size_t)(disk.blocks - 1U) * BLOCK] ^= 1U;
	console_run(&disk, record);
	console_expect("loader: partition table: no usable GPT\n", 0xC2, "console: both GPTs damaged");
	console_release();
	disk_close(&disk);

	/* Neither GPT header can be read. */
	disk_open(&disk, "disk.img");
	console_fail_lba = 1;
	console_fail_lba2 = disk.blocks - 1U;
	console_run(&disk, record);
	console_expect("loader: partition table: data CRC error\n", 0xC1, "console: GPT read error");
	console_release();
	console_fail_lba = UINT64_MAX;
	console_fail_lba2 = UINT64_MAX;
	disk_close(&disk);

	/* Another partition before the boot volume: nothing more is said. */
	compose(&disk, 2);
	make_exfat(&disk, slot_first(0));
	ended = console_run(&disk, record);
	expect(ended == 2 && strcmp(console, good) == 0, "console: another partition first", console);
	console_release();
	disk_close(&disk);

	/* The only candidate is bad: the one line, as before. */
	compose(&disk, 1);
	break_sector_size(&disk, slot_first(0));
	console_run(&disk, record);
	console_expect("loader: FAT32: bad FAT32 boot sector\n", 0xC2, "console: one bad partition");
	console_release();
	disk_close(&disk);
	compose(&disk, 1);
	remove_configuration(&disk, slot_first(0));
	console_run(&disk, record);
	console_expect("loader: /zedbsd.cfg: not found\n", 0xC3, "console: one partition without zedbsd.cfg");
	console_release();
	disk_close(&disk);

	/* Two bad ones: each with its reason, then the first one's. */
	compose(&disk, 2);
	break_sector_size(&disk, slot_first(0));
	remove_configuration(&disk, slot_first(1));
	console_run(&disk, record);
	console_expect("loader: partition at block 2048: FAT32: bad FAT32 boot sector\n"
		       "loader: partition at block 71680: /zedbsd.cfg: not found\n"
		       "loader: FAT32: bad FAT32 boot sector\n", 0xC2, "console: two bad partitions");
	console_release();
	disk_close(&disk);

	/* Five: four lines and the count of the rest. */
	compose(&disk, 5);
	remove_configuration(&disk, slot_first(0));
	break_sector_size(&disk, slot_first(1));
	break_fat16_field(&disk, slot_first(2));
	break_serial_mark(&disk, slot_first(3));
	directory_configuration(&disk, slot_first(4));
	console_run(&disk, record);
	console_expect("loader: partition at block 2048: /zedbsd.cfg: not found\n"
		       "loader: partition at block 71680: FAT32: bad FAT32 boot sector\n"
		       "loader: partition at block 141312: FAT32: not a FAT32 volume\n"
		       "loader: partition at block 210944: FAT32: bad FAT32 boot sector\n"
		       "loader: and 1 more partitions\n"
		       "loader: /zedbsd.cfg: not found\n", 0xC3, "console: five bad partitions");
	console_release();
	disk_close(&disk);

	/* The first cannot be read and the other is bad: what the card said, last. */
	compose(&disk, 2);
	break_sector_size(&disk, slot_first(1));
	console_fail_lba = slot_first(0);
	console_run(&disk, record);
	console_expect("loader: partition at block 2048: FAT32: read error\n"
		       "loader: partition at block 71680: FAT32: bad FAT32 boot sector\n"
		       "loader: FAT32: data CRC error\n", 0xC1, "console: unreadable then bad");
	console_release();
	console_fail_lba = UINT64_MAX;
	disk_close(&disk);
}

#endif
