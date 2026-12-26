/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot loaders' FAT32 reader
 * (bootloader/common/fat32-read.c, linked as it is built, with
 * bootloader/bios/fat-directory.c).
 *
 * tests/boot-fat32-host-test.sh runs it twice: "generate DIR" writes the
 * files that go onto the images, mtools makes the images from them, and
 * "run DIR" reads the images and compares what comes back with the files.
 * The images are mapped privately, so damage is written into the mapping and
 * never into the file.
 *
 * Expected values are written out by hand from the FAT32 format and from the
 * promises in bootloader/common/fat32-read.h: which result each damage gives,
 * how many blocks a contiguous file is read in, which paths are refused.
 * Every read the reader makes is checked to stay inside the partition, to ask
 * for 1 to 128 blocks and to use a buffer aligned to 4 bytes.
 *
 * Every case has a limit of five seconds, so a walk that does not end fails
 * the test.  The last line is "PASS" or "FAIL".
 */

#include "bootloader/common/fat32-read.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Where the partition of every image starts, in blocks. */
#define PARTITION_FIRST 2048U

/* The time one case may take, in seconds. */
#define CASE_SECONDS 5U

/* The serial the images are formatted with, and its text. */
#define VOLUME_TEXT "1234-ABCD"

/* The size of the big file: 10240 sectors. */
#define BIG_BYTES (5U * 1024U * 1024U)

/* The files in the directory of many files. */
#define MANY_FILES 300U

/* The files that, with "." and "..", fill one directory sector. */
#define FULL_FILES 14U

/* The reads of several files in turn, and how often a read fails in them. */
#define TURN_READS 3000U
#define FAIL_ONE_IN 40U

/* The random reads per image, and the rounds of random damage. */
#define RANDOM_READS 2000U
#define DAMAGE_ROUNDS 20000U

/* The bytes of damage that can be undone at once. */
#define UNDO_MAX 4096U

/* The end mark written into chains, and the bad cluster mark. */
#define EOC 0x0fffffffU
#define BAD_CLUSTER 0x0ffffff7U

/* A name of 200 characters, for a long name over several directory sectors. */
#define VERY_LONG_PATTERN 'L'
#define VERY_LONG_LENGTH 200U

/* The name of a long file, without spaces. */
#define LONG_NAME "A-Long-File-Name.For.The.Kernel-Image.bin"

/* One mapped disk image and what the reader has asked of it. */
struct disk {
	uint8_t *map;
	size_t bytes;
	uint64_t partition_blocks;
	uint32_t spc;
	uint32_t reserved;
	uint32_t fats;
	uint32_t fat_sectors;
	uint32_t data_start;
	uint32_t clusters;
	uint32_t root_cluster;
	unsigned long calls;
	unsigned long data_runs;
	unsigned long data_run_blocks;
	unsigned long max_blocks;
	unsigned long fat_calls;
	long fail_after;
	uint32_t fail_one_in;
	unsigned long injected;
	size_t undo_count;
	size_t undo_offset[UNDO_MAX];
	uint8_t undo_byte[UNDO_MAX];
};

/* How many checks failed and ran. */
static unsigned long failures;
static unsigned long checks;

/* The case under way, named when it runs out of time. */
static const char *case_name = "";

/* The state of the test's random numbers. */
static uint64_t random_state = UINT64_C(0x9e3779b97f4a7c15);

static void expect(int condition, const char *what);
static void expect_result(const char *what, enum zbl_fat32_result got, enum zbl_fat32_result wanted);
static void time_out(int signal_number);
static void case_begin(const char *name);
static void case_end(void);
static uint32_t random_next(void);
static uint32_t random_below(uint32_t limit);
static uint32_t le16(const uint8_t *p);
static uint32_t le32(const uint8_t *p);
static void put16(uint8_t *p, uint32_t v);
static void put32(uint8_t *p, uint32_t v);
static int disk_read(void *context, uint64_t lba, uint32_t blocks, void *buffer);
static int disk_open(struct disk *disk, const char *path, uint32_t total);
static void disk_close(struct disk *disk);
static void disk_shape(struct disk *disk);
static void patch(struct disk *disk, size_t offset, const void *bytes, size_t length);
static void patch8(struct disk *disk, size_t offset, uint32_t value);
static void patch16(struct disk *disk, size_t offset, uint32_t value);
static void patch32(struct disk *disk, size_t offset, uint32_t value);
static void restore(struct disk *disk);
static size_t boot_at(uint32_t field);
static uint8_t *cluster_pointer(struct disk *disk, uint32_t cluster);
static uint32_t fat_get(struct disk *disk, uint32_t cluster);
static void fat_put(struct disk *disk, uint32_t cluster, uint32_t value);
static uint8_t *directory_entry(struct disk *disk, uint32_t directory, const char *short_name);
static uint32_t entry_cluster(const uint8_t *entry);
static uint32_t chain_cluster(struct disk *disk, uint32_t first, uint32_t index);
static uint8_t *file_load(const char *directory, const char *name, uint32_t *size);
static void file_write(const char *directory, const char *name, uint32_t size);
static void generate(const char *directory);
static enum zbl_fat32_result open_disk(struct disk *disk, struct zbl_fat32_volume *volume);
static enum zbl_fat32_result read_whole(struct zbl_fat32_volume *volume, const char *path);
static void check_file(struct zbl_fat32_volume *volume, const char *directory, const char *path, const char *content);
static void check_random_reads(struct zbl_fat32_volume *volume, const char *directory, const char *path, const char *content, unsigned rounds);
static void check_runs(struct disk *disk, struct zbl_fat32_volume *volume, const char *directory);
static void check_paths(struct disk *disk, struct zbl_fat32_volume *volume);
static void check_ranges(struct disk *disk, struct zbl_fat32_volume *volume);
static void check_interleaved(struct disk *disk, struct zbl_fat32_volume *volume, const char *directory, uint32_t spc);
static void check_read_again(struct disk *disk, struct zbl_fat32_volume *volume, const char *directory);
static void check_image(const char *directory, uint32_t spc, uint32_t total);
static void relocate(struct disk *disk, const char *short_name);
static void check_fragments(const char *directory, uint32_t spc, uint32_t total);
static void expect_open(struct disk *disk, const char *what, enum zbl_fat32_result wanted);
static void check_mbr(void);
static void check_boot_sector_damage(struct disk *disk);
static void check_chain_damage(struct disk *disk);
static void check_directory_damage(struct disk *disk);
static void check_read_failures(struct disk *disk);
static void check_random_damage(struct disk *disk);
static void check_damaged(const char *directory);
static void check_names(void);

/*
 * Generates the files of the images, or reads the images and checks the reader.
 */
int
main(
	int argc,
	char **argv)
{
	int mode;

	/* Refuses a call without its mode and directory. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s generate|run DIR\n", argv[0]);
		return 2;
	}

	/* Writes the files the images are made from. */
	mode = strcmp(argv[1], "generate");
	if (mode == 0) {
		generate(argv[2]);
		if (failures != 0)
			return 1;

		return 0;
	}

	/* Arranges for a walk that never ends to fail the test. */
	signal(SIGALRM, time_out);

	check_mbr();
	check_names();

	/* Reads the three cluster sizes, whole and fragmented. */
	check_image(argv[2], 1U, 80000U);
	check_image(argv[2], 4U, 300000U);
	check_image(argv[2], 64U, 4300000U);
	check_fragments(argv[2], 1U, 80000U);
	check_fragments(argv[2], 4U, 300000U);
	check_fragments(argv[2], 64U, 4300000U);

	/* Damages the small image in chosen and in random ways. */
	check_damaged(argv[2]);

	printf("%lu checks, %lu failures\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	printf("PASS\n");
	return 0;
}

/* Counts one check and prints it when it fails. */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;

		/* Keeps a runaway loop of failures readable. */
		if (failures <= 60)
			printf("FAIL: %s (case %s)\n", what, case_name);
	}
}

/* Checks that a result is the wanted one. */
static void
expect_result(
	const char *what,
	enum zbl_fat32_result got,
	enum zbl_fat32_result wanted)
{
	char message[256];

	snprintf(message, sizeof(message), "%s: got \"%s\", wanted \"%s\"", what,
		 zbl_fat32_result_name(got), zbl_fat32_result_name(wanted));
	expect(got == wanted, message);
}

/* Fails the test for a case that did not end. */
static void
time_out(
	int signal_number)
{
	static const char prefix[] = "FAIL: time limit in case ";
	ssize_t written;

	(void)signal_number;
	written = write(1, prefix, sizeof(prefix) - 1);
	written = write(1, case_name, strlen(case_name));
	written = write(1, "\nFAIL\n", 6);
	(void)written;
	_exit(1);
}

/* Starts the time limit of one case. */
static void
case_begin(
	const char *name)
{
	case_name = name;
	alarm(CASE_SECONDS);
}

/* Ends the case. */
static void
case_end(void)
{
	alarm(0);
	case_name = "";
}

/* Gives the next number of a fixed sequence. */
static uint32_t
random_next(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (uint32_t)(random_state >> 32);
}

/* Gives a number below a limit. */
static uint32_t
random_below(
	uint32_t limit)
{
	if (limit == 0U)
		return 0U;
	return random_next() % limit;
}

/* Reads a little-endian 16-bit value, independently of the reader. */
static uint32_t
le16(
	const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

/* Reads a little-endian 32-bit value. */
static uint32_t
le32(
	const uint8_t *p)
{
	return le16(p) | (le16(p + 2) << 16);
}

/* Writes a little-endian 16-bit value. */
static void
put16(
	uint8_t *p,
	uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* Writes a little-endian 32-bit value. */
static void
put32(
	uint8_t *p,
	uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

/* The reader's way to the disk, which checks every request it is given. */
static int
disk_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	struct disk *disk = context;
	uint64_t end;
	uint64_t relative;
	uint32_t draw;
	uint32_t fail;

	disk->calls++;
	if (blocks > disk->max_blocks)
		disk->max_blocks = blocks;

	/* Refuses, as a failure of the test, what the reader must never ask. */
	end = (uint64_t)PARTITION_FIRST + disk->partition_blocks;
	if (blocks == 0U || blocks > ZBL_FAT32_READ_BLOCKS_MAX ||
	    lba < PARTITION_FIRST || lba + blocks > end) {
		expect(0, "read asked for blocks outside the partition or too many");
		return 1;
	}
	if (((uintptr_t)buffer & 3U) != 0U) {
		expect(0, "read given a buffer that is not aligned to 4 bytes");
		return 1;
	}

	/* Counts the reads of the FAT, and the runs of data. */
	relative = lba - PARTITION_FIRST;
	if (relative >= disk->reserved && relative < disk->data_start)
		disk->fat_calls++;
	if (blocks > 1U) {
		disk->data_runs++;
		disk->data_run_blocks += blocks;
	}

	/*
	 * Fails on request, or at random; a failing read leaves wrong bytes in
	 * part of the buffer, as a disk that stops halfway does.
	 */
	fail = 0U;
	if (disk->fail_after == 0)
		fail = 1U;
	if (disk->fail_after > 0)
		disk->fail_after--;
	if (disk->fail_one_in != 0U) {
		draw = random_below(disk->fail_one_in);
		if (draw == 0U)
			fail = 1U;
	}
	if (fail != 0U) {
		memset(buffer, 0xee, (size_t)blocks * 256U);
		disk->injected++;
		return 1;
	}

	memcpy(buffer, disk->map + lba * 512U, (size_t)blocks * 512U);
	return 0;
}

/* Maps an image privately and writes an MBR for its one partition. */
static int
disk_open(
	struct disk *disk,
	const char *path,
	uint32_t total)
{
	struct stat st;
	uint8_t *record;
	int fd;
	int error;

	memset(disk, 0, sizeof(*disk));
	disk->fail_after = -1;
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		expect(0, "cannot open the image");
		return 1;
	}

	/* Takes the image's size. */
	error = fstat(fd, &st);
	if (error != 0) {
		expect(0, "cannot stat the image");
		close(fd);
		return 1;
	}

	disk->bytes = (size_t)st.st_size;
	disk->partition_blocks = total;
	disk->map = mmap(NULL, disk->bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
	close(fd);
	if (disk->map == MAP_FAILED) {
		expect(0, "cannot map the image");
		return 1;
	}

	/* One FAT32 entry that starts where the script put the volume. */
	record = disk->map + 446;
	memset(record, 0, 64);
	record[4] = 0x0c;
	put32(record + 8, PARTITION_FIRST);
	put32(record + 12, total);
	disk->map[510] = 0x55;
	disk->map[511] = 0xaa;

	disk_shape(disk);
	return 0;
}

/* Unmaps an image, which leaves the file as it was. */
static void
disk_close(
	struct disk *disk)
{
	munmap(disk->map, disk->bytes);
}

/* Reads the volume's shape from the boot sector, independently of the reader. */
static void
disk_shape(
	struct disk *disk)
{
	const uint8_t *boot = disk->map + (size_t)PARTITION_FIRST * 512U;
	uint32_t total;

	disk->spc = boot[13];
	disk->reserved = le16(boot + 14);
	disk->fats = boot[16];
	disk->fat_sectors = le32(boot + 36);
	total = le32(boot + 32);
	disk->data_start = disk->reserved + disk->fats * disk->fat_sectors;
	disk->clusters = (total - disk->data_start) / disk->spc;
	disk->root_cluster = le32(boot + 44);
}

/* Writes bytes into the mapped image, keeping what they replaced. */
static void
patch(
	struct disk *disk,
	size_t offset,
	const void *bytes,
	size_t length)
{
	const uint8_t *source = bytes;
	size_t i;

	for (i = 0; i < length; i++) {
		if (disk->undo_count >= UNDO_MAX || offset + i >= disk->bytes) {
			expect(0, "the test ran out of room to undo damage");
			return;
		}

		disk->undo_offset[disk->undo_count] = offset + i;
		disk->undo_byte[disk->undo_count] = disk->map[offset + i];
		disk->undo_count++;
		disk->map[offset + i] = source[i];
	}
}

/* Damages one byte. */
static void
patch8(
	struct disk *disk,
	size_t offset,
	uint32_t value)
{
	uint8_t b = (uint8_t)value;

	patch(disk, offset, &b, 1);
}

/* Damages a 16-bit field. */
static void
patch16(
	struct disk *disk,
	size_t offset,
	uint32_t value)
{
	uint8_t b[2];

	put16(b, value);
	patch(disk, offset, b, 2);
}

/* Damages a 32-bit field. */
static void
patch32(
	struct disk *disk,
	size_t offset,
	uint32_t value)
{
	uint8_t b[4];

	put32(b, value);
	patch(disk, offset, b, 4);
}

/* Undoes every patch, the last one first. */
static void
restore(
	struct disk *disk)
{
	while (disk->undo_count != 0) {
		disk->undo_count--;
		disk->map[disk->undo_offset[disk->undo_count]] = disk->undo_byte[disk->undo_count];
	}

	disk_shape(disk);
}

/* The place of a boot sector field in the image. */
static size_t
boot_at(
	uint32_t field)
{
	return (size_t)PARTITION_FIRST * 512U + field;
}

/* The bytes of a cluster in the mapping. */
static uint8_t *
cluster_pointer(
	struct disk *disk,
	uint32_t cluster)
{
	uint64_t sector = disk->data_start + (uint64_t)(cluster - 2U) * disk->spc;

	return disk->map + (PARTITION_FIRST + sector) * 512U;
}

/* Reads the first FAT, which is the one in use while mirroring is on. */
static uint32_t
fat_get(
	struct disk *disk,
	uint32_t cluster)
{
	const uint8_t *fat = disk->map + ((size_t)PARTITION_FIRST + disk->reserved) * 512U;

	return le32(fat + (size_t)cluster * 4U) & 0x0fffffffU;
}

/* Writes a FAT entry into every FAT. */
static void
fat_put(
	struct disk *disk,
	uint32_t cluster,
	uint32_t value)
{
	uint32_t copy;
	size_t offset;

	for (copy = 0; copy < disk->fats; copy++) {
		offset = ((size_t)PARTITION_FIRST + disk->reserved + (size_t)copy * disk->fat_sectors) * 512U;
		patch32(disk, offset + (size_t)cluster * 4U, value);
	}
}

/* Finds an entry by its 11-byte short name in a directory's chain. */
static uint8_t *
directory_entry(
	struct disk *disk,
	uint32_t directory,
	const char *short_name)
{
	uint32_t cluster = directory;
	uint8_t *data;
	size_t i;
	int differs;

	while (cluster >= 2U && cluster <= disk->clusters + 1U) {
		data = cluster_pointer(disk, cluster);
		for (i = 0; i < (size_t)disk->spc * 512U; i += 32U) {
			/* A long-name entry has no short name of its own. */
			differs = memcmp(data + i, short_name, 11);
			if (differs == 0 && data[i + 11] != 0x0f)
				return data + i;
		}

		cluster = fat_get(disk, cluster);
	}

	expect(0, "the test did not find an entry it looks for");
	return NULL;
}

/* The first cluster a directory entry names. */
static uint32_t
entry_cluster(
	const uint8_t *entry)
{
	return (le16(entry + 20) << 16) | le16(entry + 26);
}

/* The cluster at an index of a chain. */
static uint32_t
chain_cluster(
	struct disk *disk,
	uint32_t first,
	uint32_t index)
{
	uint32_t cluster = first;

	while (index != 0U) {
		cluster = fat_get(disk, cluster);
		index--;
	}

	return cluster;
}

/* Reads one of the generated files whole. */
static uint8_t *
file_load(
	const char *directory,
	const char *name,
	uint32_t *size)
{
	char path[1024];
	struct stat st;
	uint8_t *data;
	FILE *stream;
	size_t got;
	int fd;
	int error;

	snprintf(path, sizeof(path), "%s/content/%s", directory, name);
	stream = fopen(path, "rb");
	if (stream == NULL) {
		expect(0, "cannot open a generated file");
		exit(1);
	}

	/* Takes the file's size. */
	fd = fileno(stream);
	error = fstat(fd, &st);
	if (error != 0) {
		expect(0, "cannot stat a generated file");
		exit(1);
	}

	*size = (uint32_t)st.st_size;
	data = malloc(st.st_size != 0 ? (size_t)st.st_size : 1U);
	got = fread(data, 1, (size_t)st.st_size, stream);
	fclose(stream);
	expect(got == (size_t)st.st_size, "short read of a generated file");
	return data;
}

/* Writes one file of a pattern that depends on its name, so no two are alike. */
static void
file_write(
	const char *directory,
	const char *name,
	uint32_t size)
{
	char path[1024];
	uint64_t state = UINT64_C(1469598103934665603);
	FILE *stream;
	const char *p;
	uint32_t i;

	for (p = name; *p != '\0'; p++)
		state = (state ^ (uint8_t)*p) * UINT64_C(1099511628211);

	snprintf(path, sizeof(path), "%s/content/%s", directory, name);
	stream = fopen(path, "wb");
	if (stream == NULL) {
		expect(0, "cannot create a generated file");
		return;
	}

	for (i = 0; i < size; i++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		fputc((int)((state >> 32) & 0xff), stream);
	}

	fclose(stream);
}

/* Writes the files the script puts onto the images. */
static void
generate(
	const char *directory)
{
	static const uint32_t sizes[] = { 1U, 4U, 64U };
	char path[1024];
	char name[512];
	char very_long[VERY_LONG_LENGTH + 1];
	unsigned i;

	snprintf(path, sizeof(path), "%s/content", directory);
	mkdir(path, 0777);
	snprintf(path, sizeof(path), "%s/content/many", directory);
	mkdir(path, 0777);
	snprintf(path, sizeof(path), "%s/content/full", directory);
	mkdir(path, 0777);

	file_write(directory, "one.bin", 1U);
	file_write(directory, "sector.bin", 512U);
	file_write(directory, "empty.bin", 0U);
	file_write(directory, "big.bin", BIG_BYTES);
	file_write(directory, "lower.txt", 777U);
	file_write(directory, "deep.bin", 70000U);
	file_write(directory, LONG_NAME, 3000U);
	memset(very_long, VERY_LONG_PATTERN, VERY_LONG_LENGTH);
	very_long[VERY_LONG_LENGTH] = '\0';
	file_write(directory, very_long, 100U);

	/* The files whose size depends on the cluster size. */
	for (i = 0; i < 3U; i++) {
		snprintf(name, sizeof(name), "cluster-%u.bin", (unsigned)sizes[i]);
		file_write(directory, name, sizes[i] * 512U);
		snprintf(name, sizeof(name), "three-%u.bin", (unsigned)sizes[i]);
		file_write(directory, name, 3U * sizes[i] * 512U + 1U);
	}

	for (i = 0; i < MANY_FILES; i++) {
		snprintf(name, sizeof(name), "many/file-number-%03u.data", i);
		file_write(directory, name, 1U + (i * 37U) % 1500U);
	}

	for (i = 0; i < FULL_FILES; i++) {
		snprintf(name, sizeof(name), "full/F%02u", i);
		file_write(directory, name, 10U + i);
	}
}

/* Finds the partition in the MBR and opens it, as a loader does. */
static enum zbl_fat32_result
open_disk(
	struct disk *disk,
	struct zbl_fat32_volume *volume)
{
	uint32_t first;
	uint32_t blocks;
	enum zbl_fat32_result result;

	result = zbl_mbr_find_fat32(disk->map, &first, &blocks);
	if (result != ZBL_FAT32_OK)
		return result;

	return zbl_fat32_open(volume, disk_read, disk, first, blocks);
}

/* Looks a file up and reads all of it into a buffer of exactly its size. */
static enum zbl_fat32_result
read_whole(
	struct zbl_fat32_volume *volume,
	const char *path)
{
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *buffer;

	result = zbl_fat32_lookup(volume, path, &file);
	if (result != ZBL_FAT32_OK)
		return result;

	/* A damaged entry can name a huge size; the reader must stop before it matters. */
	if (file.size > 8U * 1024U * 1024U)
		return ZBL_FAT32_OUT_OF_RANGE;

	buffer = malloc(file.size != 0U ? file.size : 1U);
	result = zbl_fat32_read(volume, &file, 0U, buffer, file.size);
	free(buffer);
	return result;
}

/* Compares a whole file with the file it was copied from, at every alignment. */
static void
check_file(
	struct zbl_fat32_volume *volume,
	const char *directory,
	const char *path,
	const char *content)
{
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *wanted;
	uint8_t *buffer;
	uint32_t size;
	uint32_t shift;

	/* Reads the wanted bytes and finds the file. */
	case_begin(path);
	wanted = file_load(directory, content, &size);
	result = zbl_fat32_lookup(volume, path, &file);
	expect_result(path, result, ZBL_FAT32_OK);
	if (result != ZBL_FAT32_OK) {
		free(wanted);
		case_end();
		return;
	}

	expect(file.size == size, "a file's size");
	for (shift = 0; shift < 4U; shift++) {
		buffer = malloc((size_t)size + 4U);
		memset(buffer, 0xa5, (size_t)size + 4U);
		result = zbl_fat32_read(volume, &file, 0U, buffer + shift, size);
		expect_result(path, result, ZBL_FAT32_OK);
		expect(memcmp(buffer + shift, wanted, size) == 0, "a file's bytes");
		expect(shift == 0U || buffer[shift - 1U] == 0xa5, "bytes before the range are untouched");
		expect(buffer[shift + size] == 0xa5, "bytes after the range are untouched");
		free(buffer);
	}

	free(wanted);
	case_end();
}

/* Reads random ranges and compares them with the file. */
static void
check_random_reads(
	struct zbl_fat32_volume *volume,
	const char *directory,
	const char *path,
	const char *content,
	unsigned rounds)
{
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *wanted;
	uint8_t *buffer;
	uint32_t size;
	uint32_t offset;
	uint32_t bytes;
	uint32_t shift;
	unsigned round;
	int differs;

	/* Reads the wanted bytes and finds the file. */
	wanted = file_load(directory, content, &size);
	case_begin("random reads");
	result = zbl_fat32_lookup(volume, path, &file);
	expect_result(path, result, ZBL_FAT32_OK);
	for (round = 0; result == ZBL_FAT32_OK && round < rounds; round++) {
		/* Mixes short reads, sector-sized ones and long ones. */
		offset = random_below(size);
		if ((round & 3U) == 0U)
			offset &= ~511U;
		bytes = random_below(size - offset + 1U);
		if ((round & 1U) != 0U)
			bytes %= 5000U;
		shift = random_below(4U);

		buffer = malloc((size_t)bytes + 4U);
		memset(buffer, 0x5a, (size_t)bytes + 4U);
		result = zbl_fat32_read(volume, &file, offset, buffer + shift, bytes);
		differs = memcmp(buffer + shift, wanted + offset, bytes);
		if (result != ZBL_FAT32_OK ||
		    differs != 0 ||
		    buffer[shift + bytes] != 0x5a) {
			printf("offset %u bytes %u shift %u\n", offset, bytes, shift);
			expect(0, "a random read");
			result = ZBL_FAT32_IO;
		} else {
			checks++;
		}

		free(buffer);
		alarm(CASE_SECONDS);
	}

	free(wanted);
	case_end();
}

/* Checks that a contiguous file is read in runs, and that the chain is walked once. */
static void
check_runs(
	struct disk *disk,
	struct zbl_fat32_volume *volume,
	const char *directory)
{
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *wanted;
	uint8_t *buffer;
	uint32_t size;
	uint32_t offset;
	uint32_t step;

	wanted = file_load(directory, "big.bin", &size);
	buffer = malloc(size);
	case_begin("runs");

	/* 5 MiB is 10240 sectors, which is 80 reads of 128 blocks. */
	result = zbl_fat32_lookup(volume, "big.bin", &file);
	expect_result("big.bin", result, ZBL_FAT32_OK);
	disk->data_runs = 0;
	disk->data_run_blocks = 0;
	disk->max_blocks = 0;
	disk->fat_calls = 0;
	result = zbl_fat32_read(volume, &file, 0U, buffer, size);
	expect_result("big.bin whole", result, ZBL_FAT32_OK);
	expect(memcmp(buffer, wanted, size) == 0, "big.bin bytes");
	expect(disk->data_runs == 80UL, "a contiguous 5 MiB file is read in 80 runs");
	expect(disk->data_run_blocks == 10240UL, "the runs carry the whole file");
	expect(disk->max_blocks == 128UL, "a run is at most 128 blocks");

	/* 10240 clusters of one sector need 80 FAT sectors, and one more at each end. */
	expect(disk->fat_calls <= 82UL, "each FAT sector is read once for one read");

	/* Reading on from where the last read stopped does not walk from the head. */
	result = zbl_fat32_lookup(volume, "big.bin", &file);
	expect_result("big.bin again", result, ZBL_FAT32_OK);
	disk->fat_calls = 0;
	for (offset = 0; offset < size; offset += step) {
		step = 1000U;
		if (step > size - offset)
			step = size - offset;
		result = zbl_fat32_read(volume, &file, offset, buffer + offset, step);
		if (result != ZBL_FAT32_OK) {
			expect(0, "a sequential read");
			break;
		}
		alarm(CASE_SECONDS);
	}

	expect(memcmp(buffer, wanted, size) == 0, "big.bin in pieces");
	expect(disk->fat_calls <= 82UL, "reading in order walks the chain once");
	free(buffer);
	free(wanted);
	case_end();
}

/* Checks the paths the lookup takes and refuses. */
static void
check_paths(
	struct disk *disk,
	struct zbl_fat32_volume *volume)
{
	static const struct {
		const char *path;
		enum zbl_fat32_result wanted;
	} cases[] = {
		{ "missing.bin", ZBL_FAT32_NOT_FOUND },
		{ "dir/missing", ZBL_FAT32_NOT_FOUND },
		{ "missing/deep.bin", ZBL_FAT32_NOT_FOUND },
		{ "full/nothing", ZBL_FAT32_NOT_FOUND },
		{ "ZBOOT", ZBL_FAT32_NOT_FOUND },
		{ "one.bin/x", ZBL_FAT32_WRONG_TYPE },
		{ "dir", ZBL_FAT32_WRONG_TYPE },
		{ "dir/sub", ZBL_FAT32_WRONG_TYPE },
		{ "", ZBL_FAT32_INVALID_ARGUMENT },
		{ "/", ZBL_FAT32_INVALID_ARGUMENT },
		{ "//one.bin", ZBL_FAT32_INVALID_ARGUMENT },
		{ "dir//sub/deep.bin", ZBL_FAT32_INVALID_ARGUMENT },
		{ "dir/", ZBL_FAT32_INVALID_ARGUMENT },
		{ ".", ZBL_FAT32_INVALID_ARGUMENT },
		{ "..", ZBL_FAT32_INVALID_ARGUMENT },
		{ "dir/./sub/deep.bin", ZBL_FAT32_INVALID_ARGUMENT },
		{ "dir/../one.bin", ZBL_FAT32_INVALID_ARGUMENT },
		{ "missing/..", ZBL_FAT32_INVALID_ARGUMENT },
		{ "...", ZBL_FAT32_NOT_FOUND },
	};
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	char long_path[400];
	unsigned long calls;
	size_t i;

	case_begin("paths");
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		result = zbl_fat32_lookup(volume, cases[i].path, &file);
		expect_result(cases[i].path, result, cases[i].wanted);
	}

	/* A refused path is refused before anything is read. */
	calls = disk->calls;
	result = zbl_fat32_lookup(volume, "dir/..", &file);
	expect_result("dir/..", result, ZBL_FAT32_INVALID_ARGUMENT);
	expect(disk->calls == calls, "a refused path reads nothing");

	/* The limit is 255 bytes: 255 are looked up, 256 are refused. */
	memset(long_path, 'a', sizeof(long_path));
	long_path[255] = '\0';
	result = zbl_fat32_lookup(volume, long_path, &file);
	expect_result("255 bytes", result, ZBL_FAT32_NOT_FOUND);
	long_path[255] = 'a';
	long_path[256] = '\0';
	result = zbl_fat32_lookup(volume, long_path, &file);
	expect_result("256 bytes", result, ZBL_FAT32_INVALID_ARGUMENT);

	/* Names match whatever their case, with or without the leading slash. */
	result = zbl_fat32_lookup(volume, "/ONE.BIN", &file);
	expect_result("/ONE.BIN", result, ZBL_FAT32_OK);
	result = zbl_fat32_lookup(volume, "/Lower.TXT", &file);
	expect_result("/Lower.TXT", result, ZBL_FAT32_OK);
	result = zbl_fat32_lookup(volume, "/DIR/Sub/DEEP.bin", &file);
	expect_result("/DIR/Sub/DEEP.bin", result, ZBL_FAT32_OK);
	result = zbl_fat32_lookup(volume, "a-long-file-name.for.the.kernel-image.BIN", &file);
	expect_result("long name in another case", result, ZBL_FAT32_OK);

	/* Calls without their objects. */
	result = zbl_fat32_lookup(NULL, "one.bin", &file);
	expect_result("no volume", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_lookup(volume, NULL, &file);
	expect_result("no path", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_lookup(volume, "one.bin", NULL);
	expect_result("no file", result, ZBL_FAT32_INVALID_ARGUMENT);
	case_end();
}

/* Checks the range rules, and that a range outside reads nothing. */
static void
check_ranges(
	struct disk *disk,
	struct zbl_fat32_volume *volume)
{
	static const struct {
		uint32_t offset;
		uint32_t bytes;
	} outside[] = {
		{ 778U, 0U }, { 777U, 1U }, { 0U, 778U }, { 1U, 777U },
		{ 0xffffffffU, 2U }, { 2U, 0xffffffffU }, { 0xffffffffU, 0xffffffffU },
	};
	struct zbl_fat32_file file;
	struct zbl_fat32_file empty;
	enum zbl_fat32_result result;
	uint8_t buffer[1024];
	unsigned long calls;
	size_t i;

	/* Finds a file of 777 bytes. */
	case_begin("ranges");
	result = zbl_fat32_lookup(volume, "lower.txt", &file);
	expect_result("lower.txt", result, ZBL_FAT32_OK);
	expect(file.size == 777U, "the size of lower.txt");

	memset(buffer, 0x11, sizeof(buffer));
	calls = disk->calls;
	for (i = 0; i < sizeof(outside) / sizeof(outside[0]); i++) {
		result = zbl_fat32_read(volume, &file, outside[i].offset, buffer, outside[i].bytes);
		expect_result("a range outside the file", result, ZBL_FAT32_OUT_OF_RANGE);
	}

	expect(disk->calls == calls, "a range outside the file reads nothing");
	for (i = 0; i < sizeof(buffer); i++) {
		if (buffer[i] != 0x11)
			break;
	}
	expect(i == sizeof(buffer), "a range outside the file writes nothing");

	result = zbl_fat32_read(volume, &file, 777U, buffer, 0U);
	expect_result("nothing at the end", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(volume, &file, 776U, buffer, 1U);
	expect_result("the last byte", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(volume, &file, 0U, NULL, 1U);
	expect_result("no buffer", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_read(volume, &file, 0U, NULL, 0U);
	expect_result("no buffer for nothing", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(NULL, &file, 0U, buffer, 1U);
	expect_result("no volume", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_read(volume, NULL, 0U, buffer, 1U);
	expect_result("no file", result, ZBL_FAT32_INVALID_ARGUMENT);

	/* An empty file opens and has no byte to read. */
	result = zbl_fat32_lookup(volume, "empty.bin", &empty);
	expect_result("empty.bin", result, ZBL_FAT32_OK);
	expect(empty.size == 0U, "an empty file's size");
	calls = disk->calls;
	result = zbl_fat32_read(volume, &empty, 0U, buffer, 0U);
	expect_result("nothing of an empty file", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(volume, &empty, 0U, buffer, 1U);
	expect_result("a byte of an empty file", result, ZBL_FAT32_OUT_OF_RANGE);
	expect(disk->calls == calls, "an empty file reads nothing");
	case_end();
}

/*
 * Reads three files in turn through the one volume, whose cached sectors they
 * share, with reads that now and then fail.
 */
static void
check_interleaved(
	struct disk *disk,
	struct zbl_fat32_volume *volume,
	const char *directory,
	uint32_t spc)
{
	static const char *const paths[3] = { "big.bin", "three.bin", "dir/sub/deep.bin" };
	struct zbl_fat32_file files[3];
	enum zbl_fat32_result result;
	char three[64];
	const char *contents[3];
	uint8_t *wanted[3];
	uint8_t *buffer;
	uint32_t sizes[3];
	uint32_t offset;
	uint32_t bytes;
	uint32_t shift;
	uint32_t round;
	uint32_t which;
	unsigned long before;
	unsigned long succeeded;
	unsigned long failed;
	unsigned i;
	int differs;

	/* Finds the files and reads the bytes they must give. */
	case_begin("files in turn");
	snprintf(three, sizeof(three), "three-%u.bin", (unsigned)spc);
	contents[0] = "big.bin";
	contents[1] = three;
	contents[2] = "deep.bin";
	for (i = 0; i < 3U; i++) {
		wanted[i] = file_load(directory, contents[i], &sizes[i]);
		result = zbl_fat32_lookup(volume, paths[i], &files[i]);
		expect_result(paths[i], result, ZBL_FAT32_OK);
	}

	/* Reads ranges of one file or another, forward and back. */
	succeeded = 0;
	failed = 0;
	for (round = 0; round < TURN_READS; round++) {
		which = random_below(3U);
		offset = random_below(sizes[which]);
		if ((round & 2U) == 0U)
			offset &= ~511U;
		bytes = random_below(sizes[which] - offset + 1U);
		if ((round & 1U) != 0U)
			bytes %= 9000U;
		shift = random_below(4U);

		/* Every third read runs on a disk that fails now and then. */
		disk->fail_one_in = 0U;
		if (round % 3U == 0U)
			disk->fail_one_in = FAIL_ONE_IN;

		before = disk->injected;
		buffer = malloc((size_t)bytes + 4U);
		result = zbl_fat32_read(volume, &files[which], offset, buffer + shift, bytes);
		disk->fail_one_in = 0U;

		/* A read fails only when the disk failed, and is right otherwise. */
		if (disk->injected != before) {
			expect_result("a read on a failing disk", result, ZBL_FAT32_IO);
			failed++;
		} else {
			differs = 1;
			if (result == ZBL_FAT32_OK)
				differs = memcmp(buffer + shift, wanted[which] + offset, bytes);
			expect(differs == 0, "a read between reads of other files");
			succeeded++;
		}

		free(buffer);
		alarm(CASE_SECONDS);
	}

	expect(succeeded != 0 && failed != 0, "both outcomes are reached");
	for (i = 0; i < 3U; i++)
		free(wanted[i]);
	case_end();
}

/*
 * Fails each read of a range in turn and reads the same file again, which
 * must give the right bytes whatever the failure left behind.
 */
static void
check_read_again(
	struct disk *disk,
	struct zbl_fat32_volume *volume,
	const char *directory)
{
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *wanted;
	uint8_t *buffer;
	uint32_t size;
	uint32_t offset;
	uint32_t bytes;
	long after;
	int differs;
	int ended;

	/* A range from inside a sector to near the end, so every kind of read is in it. */
	case_begin("read again");
	wanted = file_load(directory, "big.bin", &size);
	offset = 700U;
	bytes = 2U * 1024U * 1024U;
	buffer = malloc(bytes);

	ended = 0;
	for (after = 0; after < 400 && !ended; after++) {
		result = zbl_fat32_lookup(volume, "big.bin", &file);
		expect_result("big.bin", result, ZBL_FAT32_OK);

		disk->fail_after = after;
		result = zbl_fat32_read(volume, &file, offset, buffer, bytes);
		disk->fail_after = -1;
		if (result == ZBL_FAT32_OK) {
			ended = 1;
			break;
		}

		expect_result("a failing read of a range", result, ZBL_FAT32_IO);
		result = zbl_fat32_read(volume, &file, offset, buffer, bytes);
		expect_result("the same range again", result, ZBL_FAT32_OK);
		differs = memcmp(buffer, wanted + offset, bytes);
		expect(differs == 0, "the bytes after a failure");
		alarm(CASE_SECONDS);
	}

	expect(ended, "the reads stop failing when enough of them work");
	free(buffer);
	free(wanted);
	case_end();
}

/* Reads a correct image with one cluster size. */
static void
check_image(
	const char *directory,
	uint32_t spc,
	uint32_t total)
{
	static const char *const plain[][2] = {
		{ "one.bin", "one.bin" },
		{ "sector.bin", "sector.bin" },
		{ "big.bin", "big.bin" },
		{ "empty.bin", "empty.bin" },
		{ "lower.txt", "lower.txt" },
		{ LONG_NAME, LONG_NAME },
		{ "dir/sub/deep.bin", "deep.bin" },
		{ "/dir/sub/deep.bin", "deep.bin" },
	};
	char path[1024];
	char content[64];
	char name[64];
	char very_long[VERY_LONG_LENGTH + 1];
	struct disk disk;
	struct zbl_fat32_volume volume;
	enum zbl_fat32_result result;
	char uuid[ZBL_FAT32_UUID_SIZE];
	unsigned i;
	int failed;

	snprintf(path, sizeof(path), "%s/disk-%u.img", directory, (unsigned)spc);
	failed = disk_open(&disk, path, total);
	if (failed)
		return;

	case_begin("open");
	result = open_disk(&disk, &volume);
	expect_result("open", result, ZBL_FAT32_OK);
	expect(volume.sectors_per_cluster == spc, "the cluster size mtools made");
	result = zbl_fat32_uuid(&volume, uuid);
	expect_result("uuid", result, ZBL_FAT32_OK);
	expect(strcmp(uuid, VOLUME_TEXT) == 0, "the serial's text");
	case_end();

	for (i = 0; i < sizeof(plain) / sizeof(plain[0]); i++)
		check_file(&volume, directory, plain[i][0], plain[i][1]);

	memset(very_long, VERY_LONG_PATTERN, VERY_LONG_LENGTH);
	very_long[VERY_LONG_LENGTH] = '\0';
	check_file(&volume, directory, very_long, very_long);
	snprintf(content, sizeof(content), "cluster-%u.bin", (unsigned)spc);
	check_file(&volume, directory, "cluster.bin", content);
	snprintf(content, sizeof(content), "three-%u.bin", (unsigned)spc);
	check_file(&volume, directory, "three.bin", content);

	/* Every file of the big directory, over many sectors and clusters. */
	for (i = 0; i < MANY_FILES; i++) {
		snprintf(name, sizeof(name), "many/file-number-%03u.data", i);
		check_file(&volume, directory, name, name);
	}

	for (i = 0; i < FULL_FILES; i++) {
		snprintf(name, sizeof(name), "full/F%02u", i);
		check_file(&volume, directory, name, name);
	}

	check_paths(&disk, &volume);
	check_ranges(&disk, &volume);
	check_runs(&disk, &volume, directory);
	check_interleaved(&disk, &volume, directory, spc);
	check_read_again(&disk, &volume, directory);
	check_random_reads(&volume, directory, "big.bin", "big.bin", RANDOM_READS);
	snprintf(content, sizeof(content), "three-%u.bin", (unsigned)spc);
	check_random_reads(&volume, directory, "three.bin", content, RANDOM_READS);
	disk_close(&disk);
}

/* Moves a file's clusters into scattered runs that go backward on the disk. */
static void
relocate(
	struct disk *disk,
	const char *short_name)
{
	uint8_t *entry;
	uint32_t *old;
	uint32_t *fresh;
	uint32_t first;
	uint32_t count;
	uint32_t cluster;
	uint32_t top;
	uint32_t used;
	uint32_t run;
	uint32_t i;
	uint32_t j;
	uint32_t breaks;
	uint32_t value;
	size_t cluster_bytes = (size_t)disk->spc * 512U;
	uint8_t *data;
	uint8_t *fat;

	entry = directory_entry(disk, disk->root_cluster, short_name);
	if (entry == NULL)
		return;

	/* Collects the chain. */
	first = entry_cluster(entry);
	old = malloc(sizeof(*old) * (disk->clusters + 2U));
	fresh = malloc(sizeof(*fresh) * (disk->clusters + 2U));
	count = 0;
	for (cluster = first; cluster >= 2U && cluster <= disk->clusters + 1U; cluster = fat_get(disk, cluster))
		old[count++] = cluster;

	/* The highest cluster anything uses; the runs go above it. */
	used = 2U;
	for (cluster = 2U; cluster <= disk->clusters + 1U; cluster++) {
		value = fat_get(disk, cluster);
		if (value != 0U)
			used = cluster;
	}

	/* Lays the runs out from the top down, with a free cluster between them. */
	top = used + 2U + count * 2U + count;
	if (top > disk->clusters + 1U) {
		expect(0, "no room to fragment");
		free(old);
		free(fresh);
		return;
	}

	i = 0;
	while (i < count) {
		run = 1U + random_below(i % 3U == 0U ? 3U : 200U);
		if (run > count - i)
			run = count - i;
		top -= run + 1U;
		for (j = 0; j < run; j++)
			fresh[i + j] = top + j;
		i += run;
	}

	/* Copies the data, then writes the new chain and frees the old one. */
	data = malloc((size_t)count * cluster_bytes);
	for (i = 0; i < count; i++)
		memcpy(data + i * cluster_bytes, cluster_pointer(disk, old[i]), cluster_bytes);
	for (i = 0; i < count; i++)
		memcpy(cluster_pointer(disk, fresh[i]), data + i * cluster_bytes, cluster_bytes);
	for (j = 0; j < disk->fats; j++) {
		fat = disk->map + ((size_t)PARTITION_FIRST + disk->reserved + (size_t)j * disk->fat_sectors) * 512U;
		for (i = 0; i < count; i++)
			put32(fat + (size_t)old[i] * 4U, 0U);
		for (i = 0; i + 1U < count; i++)
			put32(fat + (size_t)fresh[i] * 4U, fresh[i + 1U]);
		put32(fat + (size_t)fresh[count - 1U] * 4U, EOC);
	}

	/* The file must really be in pieces, or nothing is tested. */
	breaks = 0U;
	for (i = 0; i + 1U < count; i++) {
		if (fresh[i + 1U] != fresh[i] + 1U)
			breaks++;
	}
	expect(breaks != 0U, "the file was not fragmented");

	put16(entry + 20, fresh[0] >> 16);
	put16(entry + 26, fresh[0]);
	free(data);
	free(old);
	free(fresh);
}

/* Reads files whose clusters are scattered over the disk. */
static void
check_fragments(
	const char *directory,
	uint32_t spc,
	uint32_t total)
{
	char path[1024];
	char content[64];
	struct disk disk;
	struct zbl_fat32_volume volume;
	enum zbl_fat32_result result;
	int failed;

	snprintf(path, sizeof(path), "%s/disk-%u.img", directory, (unsigned)spc);
	failed = disk_open(&disk, path, total);
	if (failed)
		return;

	case_begin("fragment");
	relocate(&disk, "BIG     BIN");
	relocate(&disk, "THREE   BIN");
	result = open_disk(&disk, &volume);
	expect_result("open a fragmented image", result, ZBL_FAT32_OK);
	case_end();

	snprintf(content, sizeof(content), "three-%u.bin", (unsigned)spc);
	check_file(&volume, directory, "big.bin", "big.bin");
	check_file(&volume, directory, "three.bin", content);
	check_random_reads(&volume, directory, "big.bin", "big.bin", RANDOM_READS);
	check_random_reads(&volume, directory, "three.bin", content, RANDOM_READS);
	check_interleaved(&disk, &volume, directory, spc);
	check_read_again(&disk, &volume, directory);
	disk_close(&disk);
}

/* Checks the answer of opening a damaged volume, then repairs it. */
static void
expect_open(
	struct disk *disk,
	const char *what,
	enum zbl_fat32_result wanted)
{
	struct zbl_fat32_volume volume;
	enum zbl_fat32_result result;

	case_begin(what);
	result = open_disk(disk, &volume);
	expect_result(what, result, wanted);
	case_end();
	restore(disk);
}

/* Checks which entry of an MBR's table is taken. */
static void
check_mbr(void)
{
	uint8_t sector[512];
	uint8_t *entry;
	uint32_t first;
	uint32_t blocks;
	enum zbl_fat32_result result;

	case_begin("mbr");
	memset(sector, 0, sizeof(sector));
	sector[510] = 0x55;
	sector[511] = 0xaa;
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("an empty table", result, ZBL_FAT32_BAD_MBR);

	/* Other types are passed over, and so are unusable FAT32 entries. */
	entry = sector + 446;
	entry[4] = 0x83;
	put32(entry + 8, 100U);
	put32(entry + 12, 100U);
	entry += 16;
	entry[4] = 0x0c;
	put32(entry + 8, 0U);
	put32(entry + 12, 100U);
	entry += 16;
	entry[4] = 0x0b;
	put32(entry + 8, 300U);
	put32(entry + 12, 40U);
	entry += 16;
	entry[4] = 0x0c;
	put32(entry + 8, 900U);
	put32(entry + 12, 40U);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("the first usable entry", result, ZBL_FAT32_OK);
	expect(first == 300U && blocks == 40U, "the third entry is taken");

	entry = sector + 446 + 16;
	put32(entry + 8, 200U);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("type 0x0C", result, ZBL_FAT32_OK);
	expect(first == 200U && blocks == 100U, "the second entry is taken");

	memset(sector + 446, 0, 64);
	entry = sector + 446;
	entry[4] = 0x0e;
	put32(entry + 8, 1U);
	put32(entry + 12, 1U);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("type 0x0E", result, ZBL_FAT32_BAD_MBR);
	entry[4] = 0x0c;
	put32(entry + 12, 0U);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("size 0", result, ZBL_FAT32_BAD_MBR);
	put32(entry + 8, 0xffffffffU);
	put32(entry + 12, 2U);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("an end past 2^32", result, ZBL_FAT32_BAD_MBR);
	put32(entry + 8, 1U);
	put32(entry + 12, 0xffffffffU);
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("an end at 2^32", result, ZBL_FAT32_OK);

	sector[510] = 0;
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("no 55", result, ZBL_FAT32_BAD_MBR);
	sector[510] = 0x55;
	sector[511] = 0;
	result = zbl_mbr_find_fat32(sector, &first, &blocks);
	expect_result("no AA", result, ZBL_FAT32_BAD_MBR);
	result = zbl_mbr_find_fat32(NULL, &first, &blocks);
	expect_result("no sector", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_mbr_find_fat32(sector, NULL, &blocks);
	expect_result("no first", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_mbr_find_fat32(sector, &first, NULL);
	expect_result("no blocks", result, ZBL_FAT32_INVALID_ARGUMENT);
	case_end();
}

/* Checks that every result has a name of its own. */
static void
check_names(void)
{
	static const enum zbl_fat32_result all[] = {
		ZBL_FAT32_OK, ZBL_FAT32_INVALID_ARGUMENT, ZBL_FAT32_IO, ZBL_FAT32_BAD_MBR,
		ZBL_FAT32_NOT_FAT32, ZBL_FAT32_BAD_BPB, ZBL_FAT32_BAD_CHAIN, ZBL_FAT32_NOT_FOUND,
		ZBL_FAT32_WRONG_TYPE, ZBL_FAT32_OUT_OF_RANGE, ZBL_FAT32_BAD_GPT,
		ZBL_FAT32_NO_PARTITION,
	};
	size_t count = sizeof(all) / sizeof(all[0]);
	size_t i;
	size_t j;

	for (i = 0; i < count; i++) {
		expect(zbl_fat32_result_name(all[i])[0] != '\0', "a result has a name");
		for (j = 0; j < i; j++)
			expect(strcmp(zbl_fat32_result_name(all[i]), zbl_fat32_result_name(all[j])) != 0, "names differ");
	}

	expect(strcmp(zbl_fat32_result_name(ZBL_FAT32_BAD_CHAIN), "bad cluster chain") == 0, "the chain's name");
	expect(strcmp(zbl_fat32_result_name(ZBL_FAT32_BAD_GPT), "no usable GPT") == 0, "the GPT's name");
	expect(strcmp(zbl_fat32_result_name(ZBL_FAT32_NO_PARTITION), "no FAT32 partition in the GPT") == 0, "the GPT's partition name");
}

/* Damages the boot sector, one field at a time. */
static void
check_boot_sector_damage(
	struct disk *disk)
{
	struct zbl_fat32_volume volume;
	enum zbl_fat32_result result;
	uint32_t total = (uint32_t)disk->partition_blocks;
	uint32_t data_start = disk->data_start;
	uint32_t clusters = disk->clusters;
	uint32_t i;
	char uuid[ZBL_FAT32_UUID_SIZE];
	static const uint32_t bad_sector_sizes[] = { 0U, 511U, 513U, 1024U, 4096U };
	static const uint32_t bad_clusters_sizes[] = { 0U, 3U, 5U, 6U, 7U, 9U, 63U, 65U, 129U, 192U, 255U };

	patch8(disk, boot_at(510), 0U);
	expect_open(disk, "signature 55", ZBL_FAT32_NOT_FAT32);
	patch8(disk, boot_at(511), 0U);
	expect_open(disk, "signature AA", ZBL_FAT32_NOT_FAT32);
	for (i = 0; i < sizeof(bad_sector_sizes) / sizeof(bad_sector_sizes[0]); i++) {
		patch16(disk, boot_at(11), bad_sector_sizes[i]);
		expect_open(disk, "sector size", ZBL_FAT32_BAD_BPB);
	}
	for (i = 0; i < sizeof(bad_clusters_sizes) / sizeof(bad_clusters_sizes[0]); i++) {
		patch8(disk, boot_at(13), bad_clusters_sizes[i]);
		expect_open(disk, "sectors per cluster", ZBL_FAT32_BAD_BPB);
	}

	/* 128 sectors a cluster is allowed, but leaves too few clusters here. */
	patch8(disk, boot_at(13), 128U);
	expect_open(disk, "128 sectors a cluster", ZBL_FAT32_NOT_FAT32);
	patch16(disk, boot_at(14), 0U);
	expect_open(disk, "no reserved sector", ZBL_FAT32_BAD_BPB);
	patch8(disk, boot_at(16), 0U);
	expect_open(disk, "no FAT", ZBL_FAT32_BAD_BPB);
	patch8(disk, boot_at(16), 3U);
	expect_open(disk, "three FATs", ZBL_FAT32_BAD_BPB);
	patch16(disk, boot_at(17), 1U);
	expect_open(disk, "root entries", ZBL_FAT32_NOT_FAT32);
	patch16(disk, boot_at(19), 1U);
	expect_open(disk, "16-bit total", ZBL_FAT32_NOT_FAT32);
	patch16(disk, boot_at(22), 1U);
	expect_open(disk, "16-bit FAT size", ZBL_FAT32_NOT_FAT32);
	patch32(disk, boot_at(32), 0U);
	expect_open(disk, "total 0", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(32), total + 1U);
	expect_open(disk, "total past the partition", ZBL_FAT32_BAD_BPB);
	patch16(disk, boot_at(42), 1U);
	expect_open(disk, "version", ZBL_FAT32_BAD_BPB);

	/* The data area must lie inside the volume, without 32-bit wrapping. */
	patch32(disk, boot_at(36), 0U);
	expect_open(disk, "no FAT sectors", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(36), 0xffffffffU);
	expect_open(disk, "a huge FAT", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(36), 0x80000000U);
	expect_open(disk, "FAT size that wraps 32 bits", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(32), data_start);
	expect_open(disk, "data starts at the end", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(36), 1U);
	expect_open(disk, "a FAT too small", ZBL_FAT32_BAD_BPB);

	/* The cluster count: 65524 is FAT16, 65525 is FAT32. */
	patch32(disk, boot_at(32), data_start + 65524U);
	expect_open(disk, "65524 clusters", ZBL_FAT32_NOT_FAT32);
	patch32(disk, boot_at(32), data_start + 65525U);
	expect_open(disk, "65525 clusters", ZBL_FAT32_OK);

	/* One FAT must hold (clusters + 2) entries of 4 bytes. */
	patch32(disk, boot_at(36), (uint32_t)(((uint64_t)clusters + 2U) * 4U / 512U) - 1U);
	expect_open(disk, "a FAT one sector short", ZBL_FAT32_BAD_BPB);

	/* The root cluster lies from 2 to the count plus 1. */
	patch32(disk, boot_at(44), 0U);
	expect_open(disk, "root 0", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(44), 1U);
	expect_open(disk, "root 1", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(44), clusters + 2U);
	expect_open(disk, "root past the end", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(44), 0x10000002U);
	expect_open(disk, "root with high bits", ZBL_FAT32_BAD_BPB);
	patch32(disk, boot_at(44), clusters + 1U);
	expect_open(disk, "root at the last cluster", ZBL_FAT32_OK);

	/* With mirroring off the flags name the FAT in use; it must exist. */
	patch16(disk, boot_at(40), 0x0082U);
	expect_open(disk, "active FAT 2 of 2", ZBL_FAT32_BAD_BPB);
	patch16(disk, boot_at(40), 0x008fU);
	expect_open(disk, "active FAT 15", ZBL_FAT32_BAD_BPB);
	patch16(disk, boot_at(40), 0x0001U);
	expect_open(disk, "mirroring on ignores the number", ZBL_FAT32_OK);

	/* A serial that the boot sector does not mark is not one. */
	for (i = 0; i < 2U; i++) {
		patch8(disk, boot_at(66), i == 0U ? 0U : 0x28U);
		case_begin("an unmarked serial");
		result = open_disk(disk, &volume);
		expect_result("open without the mark", result, ZBL_FAT32_OK);
		memset(uuid, 'x', sizeof(uuid));
		result = zbl_fat32_uuid(&volume, uuid);
		expect_result("the serial without the mark", result, ZBL_FAT32_BAD_BPB);
		expect(uuid[0] == 'x', "nothing is written without a serial");
		result = read_whole(&volume, "three.bin");
		expect_result("files are read without a serial", result, ZBL_FAT32_OK);
		case_end();
		restore(disk);
	}

	/* The partition must hold the volume. */
	case_begin("partition too small");
	result = zbl_fat32_open(&volume, disk_read, disk, PARTITION_FIRST, total - 1U);
	expect_result("partition one block short", result, ZBL_FAT32_BAD_BPB);
	result = zbl_fat32_open(&volume, disk_read, disk, PARTITION_FIRST, 0U);
	expect_result("an empty partition", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_open(NULL, disk_read, disk, PARTITION_FIRST, total);
	expect_result("no volume", result, ZBL_FAT32_INVALID_ARGUMENT);
	result = zbl_fat32_open(&volume, NULL, disk, PARTITION_FIRST, total);
	expect_result("no read", result, ZBL_FAT32_INVALID_ARGUMENT);
	case_end();

	/* A volume bigger than FAT32 can number; only the boot sector is read. */
	disk->partition_blocks = 0xffffffffU;
	patch8(disk, boot_at(13), 1U);
	patch32(disk, boot_at(32), 0xffffffffU);
	patch32(disk, boot_at(36), 0x00ffffffU);
	case_begin("too many clusters");
	result = zbl_fat32_open(&volume, disk_read, disk, PARTITION_FIRST, 0xffffffffU);
	expect_result("too many clusters", result, ZBL_FAT32_BAD_BPB);
	case_end();
	disk->partition_blocks = total;
	restore(disk);
}

/* Damages the chains of files. */
static void
check_chain_damage(
	struct disk *disk)
{
	struct zbl_fat32_volume volume;
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *entry;
	uint8_t buffer[4096];
	uint32_t c[4];
	uint32_t heads[4] = { 0U, 1U, 0U, 0x10000002U };
	size_t at;
	size_t second;
	uint32_t end_marks[3] = { 0x0ffffff8U, 0x0fffffffU, 0xfffffff8U };
	uint32_t spare;
	uint32_t i;
	static const struct {
		const char *what;
		uint32_t value;
	} bad_links[] = {
		{ "a link to 0", 0U },
		{ "a link to 1", 1U },
		{ "a bad cluster mark", BAD_CLUSTER },
		{ "a reserved value", 0x0ffffff6U },
		{ "the chain ends early", EOC },
		{ "the chain ends early at the lowest mark", 0x0ffffff8U },
	};

	/* three.bin is four clusters of one sector. */
	entry = directory_entry(disk, disk->root_cluster, "THREE   BIN");
	if (entry == NULL)
		return;
	for (i = 0; i < 4U; i++)
		c[i] = chain_cluster(disk, entry_cluster(entry), i);
	spare = disk->clusters;
	expect(fat_get(disk, spare) == 0U, "the spare cluster is free");

	for (i = 0; i < sizeof(bad_links) / sizeof(bad_links[0]); i++) {
		fat_put(disk, c[1], bad_links[i].value);
		case_begin(bad_links[i].what);
		result = open_disk(disk, &volume);
		expect_result("open", result, ZBL_FAT32_OK);
		result = read_whole(&volume, "three.bin");
		expect_result(bad_links[i].what, result, ZBL_FAT32_BAD_CHAIN);
		case_end();
		restore(disk);
	}

	fat_put(disk, c[1], disk->clusters + 2U);
	case_begin("a link past the data area");
	result = open_disk(disk, &volume);
	result = read_whole(&volume, "three.bin");
	expect_result("a link past the data area", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* A loop inside the file, one on its last cluster, and a chain that goes on. */
	fat_put(disk, c[1], c[0]);
	case_begin("a loop inside the file");
	result = open_disk(disk, &volume);
	result = read_whole(&volume, "three.bin");
	expect_result("a loop inside the file", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	fat_put(disk, c[3], c[3]);
	case_begin("the last cluster points at itself");
	result = open_disk(disk, &volume);
	result = read_whole(&volume, "three.bin");
	expect_result("the last cluster points at itself", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	fat_put(disk, c[3], spare);
	fat_put(disk, spare, EOC);
	case_begin("a chain longer than the size");
	result = open_disk(disk, &volume);
	result = read_whole(&volume, "three.bin");
	expect_result("a chain longer than the size", result, ZBL_FAT32_BAD_CHAIN);
	result = zbl_fat32_lookup(&volume, "three.bin", &file);
	expect_result("lookup", result, ZBL_FAT32_OK);

	/* The end is checked only once a read reaches the last cluster. */
	result = zbl_fat32_read(&volume, &file, 0U, buffer, 1536U);
	expect_result("the clusters before the last", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(&volume, &file, 1536U, buffer, 1U);
	expect_result("the last cluster", result, ZBL_FAT32_BAD_CHAIN);
	result = zbl_fat32_read(&volume, &file, 1536U, buffer, 1U);
	expect_result("the last cluster again", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* Damage further on does not stop a read of what comes before. */
	fat_put(disk, c[2], 0U);
	case_begin("partial read before damage");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "three.bin", &file);
	expect_result("lookup", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(&volume, &file, 0U, buffer, 1024U);
	expect_result("before the damage", result, ZBL_FAT32_OK);
	result = zbl_fat32_read(&volume, &file, 0U, buffer, 1537U);
	expect_result("through the damage", result, ZBL_FAT32_BAD_CHAIN);
	result = zbl_fat32_read(&volume, &file, 0U, buffer, 10U);
	expect_result("the start again", result, ZBL_FAT32_OK);
	case_end();
	restore(disk);

	/* The end marks count, and the high 4 bits of an entry do not. */
	for (i = 0; i < 3U; i++) {
		fat_put(disk, c[3], end_marks[i]);
		fat_put(disk, c[1], c[2] | 0xf0000000U);
		case_begin("end marks");
		result = open_disk(disk, &volume);
		result = read_whole(&volume, "three.bin");
		expect_result("an end mark", result, ZBL_FAT32_OK);
		case_end();
		restore(disk);
	}

	/* A file whose first cluster cannot be. */
	heads[2] = disk->clusters + 2U;
	at = (size_t)(entry - disk->map);
	for (i = 0; i < 4U; i++) {
		patch16(disk, at + 20U, heads[i] >> 16);
		patch16(disk, at + 26U, heads[i]);
		case_begin("a bad first cluster");
		result = open_disk(disk, &volume);
		result = read_whole(&volume, "three.bin");
		expect_result("a bad first cluster", result, ZBL_FAT32_BAD_CHAIN);
		case_end();
		restore(disk);
	}

	/* A size that needs more clusters than the volume has is refused at once. */
	at = (size_t)(entry - disk->map);
	patch32(disk, at + 28U, disk->clusters * 512U + 1U);
	case_begin("a size beyond the volume");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "three.bin", &file);
	expect_result("a size beyond the volume", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* The largest size the volume could hold is looked up, and fails at its chain. */
	patch32(disk, at + 28U, disk->clusters * 512U);
	case_begin("a size as large as the volume");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "three.bin", &file);
	expect_result("a size as large as the volume", result, ZBL_FAT32_OK);
	case_end();
	restore(disk);

	patch32(disk, at + 28U, 0xffffffffU);
	case_begin("the largest size there is");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "three.bin", &file);
	expect_result("the largest size there is", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* An empty file names no cluster. */
	entry = directory_entry(disk, disk->root_cluster, "EMPTY   BIN");
	if (entry == NULL)
		return;
	patch16(disk, (size_t)(entry - disk->map) + 26U, 5U);
	case_begin("an empty file with a cluster");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "empty.bin", &file);
	expect_result("an empty file with a cluster", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* A loop far back in a long chain. */
	entry = directory_entry(disk, disk->root_cluster, "BIG     BIN");
	if (entry == NULL)
		return;
	fat_put(disk, chain_cluster(disk, entry_cluster(entry), 9000U), chain_cluster(disk, entry_cluster(entry), 3U));
	case_begin("a long loop");
	result = open_disk(disk, &volume);
	result = read_whole(&volume, "big.bin");
	expect_result("a long loop", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	/* The second FAT is used when the flags say so, and only it. */
	fat_put(disk, c[1], 0U);
	second = ((size_t)PARTITION_FIRST + disk->reserved + disk->fat_sectors) * 512U;
	patch32(disk, second + (size_t)c[1] * 4U, c[2]);
	patch16(disk, boot_at(40), 0x0081U);
	case_begin("the second FAT");
	result = open_disk(disk, &volume);
	expect_result("open with the second FAT", result, ZBL_FAT32_OK);
	result = read_whole(&volume, "three.bin");
	expect_result("the second FAT", result, ZBL_FAT32_OK);
	case_end();
	restore(disk);
}

/* Damages the directories. */
static void
check_directory_damage(
	struct disk *disk)
{
	struct zbl_fat32_volume volume;
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	uint8_t *full_entry;
	uint8_t *data;
	uint32_t full;
	uint32_t root_last;
	uint32_t next;
	uint32_t spare = disk->clusters;
	uint32_t i;
	static const uint32_t links[] = { 0U, 1U, BAD_CLUSTER, 0x0ffffff0U };

	full_entry = directory_entry(disk, disk->root_cluster, "FULL       ");
	if (full_entry == NULL)
		return;
	full = entry_cluster(full_entry);

	/* The directory fills its one cluster, so the walk goes on past it. */
	data = cluster_pointer(disk, full);
	for (i = 0; i < 16U; i++)
		expect(data[i * 32U] != 0U, "full/ has no free entry");
	expect(fat_get(disk, full) >= 0x0ffffff8U, "full/ is one cluster");

	fat_put(disk, full, full);
	case_begin("a directory that loops on itself");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "full/nothing", &file);
	expect_result("a directory that loops on itself", result, ZBL_FAT32_BAD_CHAIN);
	result = zbl_fat32_lookup(&volume, "full/F13", &file);
	expect_result("a name in a looping directory", result, ZBL_FAT32_OK);
	case_end();
	restore(disk);

	/* A loop of two clusters. */
	fat_put(disk, full, spare);
	fat_put(disk, spare, full);
	patch(disk, (size_t)(cluster_pointer(disk, spare) - disk->map), data, 512U);
	case_begin("a directory loop of two clusters");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "full/nothing", &file);
	expect_result("a directory loop of two clusters", result, ZBL_FAT32_BAD_CHAIN);
	case_end();
	restore(disk);

	for (i = 0; i < sizeof(links) / sizeof(links[0]); i++) {
		fat_put(disk, full, links[i]);
		case_begin("a directory with a bad link");
		result = open_disk(disk, &volume);
		result = zbl_fat32_lookup(&volume, "full/nothing", &file);
		expect_result("a directory with a bad link", result, ZBL_FAT32_BAD_CHAIN);
		case_end();
		restore(disk);
	}

	/* A subdirectory that does not start in the data area. */
	for (i = 0; i < 2U; i++) {
		patch16(disk, (size_t)(full_entry - disk->map) + 20U, 0U);
		patch16(disk, (size_t)(full_entry - disk->map) + 26U, i);
		case_begin("a subdirectory at cluster 0 or 1");
		result = open_disk(disk, &volume);
		result = zbl_fat32_lookup(&volume, "full/F00", &file);
		expect_result("a subdirectory at cluster 0 or 1", result, ZBL_FAT32_BAD_CHAIN);
		case_end();
		restore(disk);
	}

	/* The root directory, made to have no end mark, then to loop. */
	root_last = disk->root_cluster;
	for (;;) {
		next = fat_get(disk, root_last);
		if (next >= 0x0ffffff8U)
			break;

		root_last = next;
	}
	data = cluster_pointer(disk, root_last);
	for (i = 0; i < 16U; i++) {
		if (data[i * 32U] == 0U)
			patch8(disk, (size_t)(data - disk->map) + i * 32U, 0xe5U);
	}
	fat_put(disk, root_last, disk->root_cluster);
	case_begin("a root directory that loops");
	result = open_disk(disk, &volume);
	result = zbl_fat32_lookup(&volume, "nothing", &file);
	expect_result("a root directory that loops", result, ZBL_FAT32_BAD_CHAIN);
	result = zbl_fat32_lookup(&volume, "one.bin", &file);
	expect_result("a name in a looping root", result, ZBL_FAT32_OK);
	case_end();
	restore(disk);
}

/* Makes each read in turn fail. */
static void
check_read_failures(
	struct disk *disk)
{
	struct zbl_fat32_volume volume;
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	static uint8_t buffer[BIG_BYTES];
	long after;
	int ended;

	ended = 0;
	for (after = 0; after < 400 && !ended; after++) {
		case_begin("a failing read");
		disk->fail_after = after;
		result = open_disk(disk, &volume);
		if (result == ZBL_FAT32_OK)
			result = zbl_fat32_lookup(&volume, "dir/sub/deep.bin", &file);
		if (result == ZBL_FAT32_OK)
			result = zbl_fat32_read(&volume, &file, 1U, buffer, file.size - 1U);
		if (result == ZBL_FAT32_OK)
			ended = 1;
		else
			expect_result("a failing read", result, ZBL_FAT32_IO);
		case_end();
	}

	expect(ended, "the reads stop failing when enough of them work");
	disk->fail_after = -1;
}

/* Damages the volume at random and only requires that the reader stays in bounds and ends. */
static void
check_random_damage(
	struct disk *disk)
{
	static const char *const names[] = {
		"big.bin", "three.bin", "cluster.bin", "many/file-number-299.data",
		"dir/sub/deep.bin", "full/F13", "nothing", "full/nothing", "lower.txt",
	};
	struct zbl_fat32_volume volume;
	struct zbl_fat32_file file;
	enum zbl_fat32_result result;
	static uint8_t buffer[65536];
	uint8_t sector[512];
	uint32_t directory_clusters[8];
	uint32_t directory_count;
	uint32_t round;
	uint32_t count;
	uint32_t area;
	uint32_t j;
	uint32_t offset;
	uint32_t value;
	uint32_t bytes;
	uint32_t first;
	uint32_t blocks;
	unsigned long opened;
	unsigned long read_ok;
	unsigned long refused;
	size_t at;
	size_t fat_start;
	uint8_t *entry;
	const char *name;
	uint32_t interesting[10];
	uint32_t choice;

	/* The directories whose sectors are damaged. */
	directory_count = 0;
	directory_clusters[directory_count++] = disk->root_cluster;
	entry = directory_entry(disk, disk->root_cluster, "FULL       ");
	if (entry != NULL)
		directory_clusters[directory_count++] = entry_cluster(entry);
	entry = directory_entry(disk, disk->root_cluster, "DIR        ");
	if (entry != NULL)
		directory_clusters[directory_count++] = entry_cluster(entry);
	entry = directory_entry(disk, disk->root_cluster, "MANY       ");
	if (entry != NULL) {
		directory_clusters[directory_count++] = entry_cluster(entry);
		directory_clusters[directory_count] = fat_get(disk, entry_cluster(entry));
		directory_count++;
	}

	fat_start = ((size_t)PARTITION_FIRST + disk->reserved) * 512U;
	interesting[0] = 0U;
	interesting[1] = 1U;
	interesting[2] = 2U;
	interesting[3] = BAD_CLUSTER;
	interesting[4] = 0x0ffffff8U;
	interesting[5] = disk->clusters + 1U;
	interesting[6] = disk->clusters + 2U;
	interesting[7] = 0xffffffffU;
	interesting[8] = 0x80000000U;
	interesting[9] = 0x0fffffffU;

	opened = 0;
	read_ok = 0;
	refused = 0;
	for (round = 0; round < DAMAGE_ROUNDS; round++) {
		case_begin("random damage");
		count = 1U + random_below(8U);
		for (j = 0; j < count; j++) {
			/* Half the rounds keep clear of the boot sector so that more open. */
			area = random_below((round & 1U) != 0U ? 2U : 3U) + ((round & 1U) != 0U ? 1U : 0U);
			value = random_next();
			if ((value & 1U) != 0U)
				value = interesting[random_below(10U)];

			if (area == 0U) {
				at = boot_at(random_below(96U));
			} else if (area == 1U) {
				at = fat_start + random_below(16U * 512U);
			} else {
				offset = directory_clusters[random_below(directory_count)];
				at = (size_t)(cluster_pointer(disk, offset) - disk->map) + random_below(512U);
			}

			/* Damages a whole field or one byte of it. */
			choice = random_next() & 1U;
			if (choice != 0U)
				patch32(disk, at & ~(size_t)3U, value);
			else
				patch8(disk, at, value);
		}

		/* The MBR itself is damaged in a copy. */
		memcpy(sector, disk->map, 512);
		for (j = 0; j < 4U; j++)
			sector[random_below(512U)] = (uint8_t)random_next();
		result = zbl_mbr_find_fat32(sector, &first, &blocks);
		checks++;

		result = open_disk(disk, &volume);
		if (result == ZBL_FAT32_OK) {
			opened++;
			name = names[random_below(sizeof(names) / sizeof(names[0]))];
			result = zbl_fat32_lookup(&volume, name, &file);
		}

		if (result == ZBL_FAT32_OK) {
			offset = random_below(file.size);
			bytes = file.size - offset;
			if (bytes > sizeof(buffer))
				bytes = sizeof(buffer);
			result = zbl_fat32_read(&volume, &file, offset, buffer, bytes);
			if (result == ZBL_FAT32_OK && file.size <= sizeof(buffer))
				result = zbl_fat32_read(&volume, &file, 0U, buffer, file.size);
		}

		if (result == ZBL_FAT32_OK)
			read_ok++;
		else
			refused++;

		restore(disk);
		case_end();
	}

	printf("random damage: %u rounds, %lu opened, %lu read, %lu refused\n",
	       (unsigned)DAMAGE_ROUNDS, opened, read_ok, refused);
	expect(opened > 0 && read_ok > 0 && refused > 0, "the damage reaches both outcomes");
}

/* Runs all damage on the image with one-sector clusters. */
static void
check_damaged(
	const char *directory)
{
	char path[1024];
	struct disk disk;
	struct zbl_fat32_volume volume;
	enum zbl_fat32_result result;
	int failed;

	snprintf(path, sizeof(path), "%s/disk-1.img", directory);
	failed = disk_open(&disk, path, 80000U);
	if (failed)
		return;

	case_begin("the image before damage");
	result = open_disk(&disk, &volume);
	expect_result("open", result, ZBL_FAT32_OK);
	case_end();

	check_boot_sector_damage(&disk);
	check_chain_damage(&disk);
	check_directory_damage(&disk);
	check_read_failures(&disk);
	check_random_damage(&disk);
	disk_close(&disk);
}
