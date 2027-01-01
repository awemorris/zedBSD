/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the GPT reader of the Moonphaser SoC v1 loader
 * (moonphaser-soc's fw/mp1-bootloader/gpt-read.c), and of its agreement with
 * the kernel's readers (src/drivers/disklabel/{pcat,gpt,mbr}.c), which are
 * linked beside it and read the same disks.
 *
 *     boot-gpt-host-test WORKDIR [SGDISK_IMAGE SFDISK_IMAGE]
 *
 * The disks are built here, in memory, and every expected value is written by
 * hand from the UEFI specification and the loader's promises.  tests/
 * boot-gpt-host-test.sh makes the two images of the partitioning tools.
 *
 * The loader may differ from the kernel only in these cases:
 *   X1  two good copies disagree, so the kernel takes neither;
 *   X2  the primary names a backup block past the card, so the kernel drops
 *       the primary;
 *   X3  the only usable copy is at the card's last block, which the loader
 *       does not know;
 *   X4  the table is larger than 1 MiB, which the loader does not read.
 * Any other difference is a failure, and the disk is written to WORKDIR.
 *
 * The last line is "PASS" or "FAIL".
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/disklabel/disklabel.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/partition.h>
#include <uapi/errno.h>

#include "mp1-bootloader/gpt-read.h"

#define BLOCK		512U
#define CARD_MAX	40960U
#define CAPACITY	16U

/* The disk of the hand-made cases, its partitions' starts and lengths. */
#define HAND_BLOCKS	32768U

/* The random disks. */
#define RANDOM_BLOCKS	4096U
#define RANDOM_ROUNDS	200000U

/* The reads one open may make: three copies of a header and 1 MiB of table. */
#define OPEN_READS_MAX	(3U * 2049U)

/* The kinds of damage of the random test. */
enum damage_kind {
	DAMAGE_HEADER = 0,
	DAMAGE_ENTRY,
	DAMAGE_MBR,
	DAMAGE_CARD,
	DAMAGE_MOVE,
	DAMAGE_END_COPY,
	DAMAGE_UNREADABLE,
	DAMAGE_KINDS
};

/* One change to a disk, applied by apply(). */
struct damage {
	unsigned kind;
	unsigned target;		/* 1 the primary, 2 the backup, 3 both */
	unsigned field;
	unsigned index;
	uint64_t value;
};

/* The shape of a disk the builder makes. */
struct shape {
	uint32_t blocks;
	uint32_t count;
	uint32_t bytes;
	uint32_t first_usable;
	uint32_t used;
};

/* What the loader made of the disk. */
struct outcome {
	int present;
	enum zbl_fat32_result opened;
	int backup;
	unsigned candidates;
	uint32_t first[40];
	uint32_t blocks[40];
	enum zbl_fat32_result end;
	unsigned long reads;
};

/* What the kernel made of it. */
struct kernel_outcome {
	int result;
	struct partition entries[CAPACITY];
};

/* The disk and which of its blocks have been written. */
static uint8_t image[(size_t)CARD_MAX * BLOCK];
static uint8_t dirty[CARD_MAX];
static uint32_t card_blocks;
static uint64_t unreadable;

/* The blocks the loader asked for, and how many. */
static uint8_t loader_read_map[CARD_MAX];
static unsigned long loader_reads;

/* The kernel's messages of the last scan. */
static char kernel_log[8192];
static size_t kernel_log_used;

static const char *work;
static unsigned long checks;
static unsigned long failures;

/* How often each exception to the agreement was seen. */
static unsigned long seen_x1;
static unsigned long seen_x2;
static unsigned long seen_x3;
static unsigned long seen_x4;
static unsigned long both_open;
static unsigned long both_refuse;

static const uint8_t type_basic[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
static const uint8_t type_esp[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
static const uint8_t type_ufs[16] = {0xb6, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b};
static const uint8_t type_swap[16] = {0xb5, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b};

static uint64_t random_state = 488014U;

/* --- the kernel's side of the world ------------------------------------ */

/* The kernel's block read, from the disk of the case. */
int
disk_read(
	struct disk *disk,
	uint64_t lba,
	uint32_t count,
	void *buffer)
{
	(void)disk;

	if (lba >= card_blocks || count > card_blocks - lba)
		return -1;
	if (unreadable >= lba && unreadable < lba + count)
		return -1;
	memcpy(buffer, image + lba * BLOCK, (size_t)count * BLOCK);
	return 0;
}

/* The kernel's record of a disk's partition table kind, which no case here looks at. */
void
disk_set_table(
	struct disk *disk,
	const char *table)
{
	(void)disk;
	(void)table;
}

/* The kernel's memory, from the host. */
void *
kern_malloc(
	size_t bytes)
{
	return malloc(bytes);
}

/* The same, cleared. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Gives the memory back. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* Keeps the kernel's messages, which say which copy it took. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(kernel_log + kernel_log_used, sizeof(kernel_log) - kernel_log_used, format, arguments);
	va_end(arguments);
	if (length > 0 && kernel_log_used + (size_t)length < sizeof(kernel_log))
		kernel_log_used += (size_t)length;
}

/* Keeps the diagnostic records in the same buffer: they say which copy it took too. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	(void)log_class;
	va_start(arguments, format);
	length = vsnprintf(kernel_log + kernel_log_used, sizeof(kernel_log) - kernel_log_used, format, arguments);
	va_end(arguments);
	if (length > 0 && kernel_log_used + (size_t)length < sizeof(kernel_log))
		kernel_log_used += (size_t)length;
}

/* --- small helpers ------------------------------------------------------ */

/* Counts one check and reports a failed one. */
static void
expect(
	int condition,
	const char *label,
	const char *what)
{
	checks++;
	if (condition)
		return;
	failures++;
	if (failures <= 60U)
		printf("FAIL: %s: %s\n", label, what);
}

static uint32_t
get32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t
get64(
	const uint8_t *bytes)
{
	return (uint64_t)get32(bytes) | ((uint64_t)get32(bytes + 4) << 32);
}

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

static void
put64(
	uint8_t *bytes,
	uint64_t value)
{
	put32(bytes, (uint32_t)value);
	put32(bytes + 4, (uint32_t)(value >> 32));
}

/* The reflected CRC-32 of the GPT, from a table built once. */
static uint32_t
checksum(
	const uint8_t *bytes,
	size_t size)
{
	static uint32_t table[256];
	static int built;
	uint32_t crc;
	uint32_t value;
	unsigned index;
	unsigned bit;

	if (!built) {
		for (index = 0; index < 256U; index++) {
			value = index;
			for (bit = 0; bit < 8U; bit++)
				value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
			table[index] = value;
		}
		built = 1;
	}
	crc = 0xffffffffU;
	while (size-- != 0U)
		crc = table[(crc ^ *bytes++) & 0xffU] ^ (crc >> 8);
	return ~crc;
}

/* A pseudo-random number, the same on every run. */
static uint64_t
next_random(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return random_state;
}

static uint32_t
below(
	uint32_t limit)
{
	return (uint32_t)(next_random() % limit);
}

/* The bytes of block lba, marked as written. */
static uint8_t *
touch(
	uint64_t lba)
{
	static uint8_t sink[BLOCK];

	if (lba >= CARD_MAX)
		return sink;
	dirty[lba] = 1;
	return image + lba * BLOCK;
}

/* Marks a range of blocks as written. */
static void
touch_range(
	uint64_t lba,
	uint64_t blocks)
{
	uint64_t index;

	for (index = 0; index < blocks; index++)
		(void)touch(lba + index);
}

/* Empties the disk for a new case. */
static void
reset(
	uint32_t blocks)
{
	uint32_t lba;

	for (lba = 0; lba < CARD_MAX; lba++) {
		if (dirty[lba]) {
			memset(image + (size_t)lba * BLOCK, 0, BLOCK);
			dirty[lba] = 0;
		}
	}
	card_blocks = blocks;
	unreadable = UINT64_MAX;
}

/* --- the builder -------------------------------------------------------- */

/* The blocks of the table of a shape. */
static uint32_t
table_blocks(
	const struct shape *shape)
{
	return (shape->count * shape->bytes + BLOCK - 1U) / BLOCK;
}

/* The room a table takes on the disk: at least 32 blocks. */
static uint32_t
table_room(
	const struct shape *shape)
{
	uint32_t blocks = table_blocks(shape);

	return blocks < 32U ? 32U : blocks;
}

/* Where the builder puts the backup table. */
static uint32_t
backup_table_at(
	const struct shape *shape)
{
	return shape->blocks - 1U - table_room(shape);
}

/* Writes the entry at index of the table at table_lba. */
static void
entry_put(
	const struct shape *shape,
	uint64_t table_lba,
	uint32_t index,
	const uint8_t *type,
	uint64_t first,
	uint64_t last)
{
	uint8_t *entry;
	uint32_t at = index * shape->bytes;

	entry = touch(table_lba + at / BLOCK) + at % BLOCK;
	memcpy(entry, type, 16);
	memset(entry + 16, 0x40, 16);
	put32(entry + 16, index + 1U);
	put64(entry + 32, first);
	put64(entry + 40, last);
	put64(entry + 48, 0);
}

/* Writes one header of the shape, without its checksums. */
static void
header_put(
	const struct shape *shape,
	uint64_t at,
	uint64_t alternate,
	uint64_t table)
{
	uint8_t *header = touch(at);

	memset(header, 0, BLOCK);
	memcpy(header, "EFI PART", 8);
	put32(header + 8, 0x00010000U);
	put32(header + 12, 92);
	put64(header + 24, at);
	put64(header + 32, alternate);
	put64(header + 40, shape->first_usable);
	put64(header + 48, backup_table_at(shape) - 1U);
	memset(header + 56, 0x5a, 16);
	put64(header + 72, table);
	put32(header + 80, shape->count);
	put32(header + 84, shape->bytes);
}

/* Recomputes the checksums of the header at lba from what it says. */
static void
reseal(
	uint64_t lba)
{
	uint8_t *header;
	uint64_t table;
	uint64_t bytes;
	uint32_t size;

	if (lba >= CARD_MAX)
		return;
	header = touch(lba);
	table = get64(header + 72);
	bytes = (uint64_t)get32(header + 80) * get32(header + 84);
	if (bytes != 0 && bytes <= 4U * 1024U * 1024U && table < CARD_MAX && table * BLOCK + bytes <= (uint64_t)CARD_MAX * BLOCK)
		put32(header + 88, checksum(image + table * BLOCK, (size_t)bytes));
	size = get32(header + 12);
	if (size < 92U || size > BLOCK)
		size = 92;
	put32(header + 16, 0);
	put32(header + 16, checksum(header, size));
}

/* Writes the protective MBR. */
static void
mbr_put(
	uint32_t slot,
	uint8_t boot,
	uint8_t type,
	uint32_t start,
	uint32_t count)
{
	uint8_t *sector = touch(0);
	uint8_t *entry = sector + 446 + 16 * slot;

	memset(entry, 0, 16);
	entry[0] = boot;
	entry[4] = type;
	put32(entry + 8, start);
	put32(entry + 12, count);
	sector[510] = 0x55;
	sector[511] = 0xaa;
}

/* Builds a GPT of a shape: the MBR, both headers and both tables. */
static void
build(
	const struct shape *shape)
{
	uint32_t backup_table = backup_table_at(shape);

	mbr_put(0, 0, 0xee, 1, shape->blocks - 1U);
	touch_range(2, table_blocks(shape));
	touch_range(backup_table, table_blocks(shape));
	header_put(shape, 1, shape->blocks - 1U, 2);
	header_put(shape, shape->blocks - 1U, 1, backup_table);
}

/* Puts the standard partitions of the hand-made disk in both tables. */
static void
standard_partitions(
	const struct shape *shape)
{
	uint64_t tables[2];
	unsigned copy;

	tables[0] = 2;
	tables[1] = backup_table_at(shape);
	for (copy = 0; copy < 2U; copy++) {
		entry_put(shape, tables[copy], 0, type_basic, 2048, 6143);
		entry_put(shape, tables[copy], 1, type_ufs, 6144, 8191);
		entry_put(shape, tables[copy], 2, type_swap, 8192, 10239);
		entry_put(shape, tables[copy], 3, type_esp, 10240, 12287);
	}
}

/* The shape of the hand-made disk. */
static struct shape
hand_shape(void)
{
	struct shape shape;

	shape.blocks = HAND_BLOCKS;
	shape.count = 128;
	shape.bytes = 128;
	shape.first_usable = 2048;
	shape.used = 4;
	return shape;
}

/* Builds the standard disk, ready for a case to damage it. */
static void
standard(
	struct shape *shape)
{
	reset(HAND_BLOCKS);
	*shape = hand_shape();
	build(shape);
	standard_partitions(shape);
	reseal(1);
	reseal(shape->blocks - 1U);
}

/* --- running the two readers -------------------------------------------- */

/* The loader's block read. */
static int
loader_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	(void)context;

	loader_reads++;
	if (lba >= card_blocks || blocks > card_blocks - lba)
		return 1;
	if (unreadable >= lba && unreadable < lba + blocks)
		return 1;
	loader_read_map[lba] = 1;
	memcpy(buffer, image + lba * BLOCK, (size_t)blocks * BLOCK);
	return 0;
}

/* Reads the disk as the loader does. */
static void
run_loader(
	struct outcome *out)
{
	static struct zbl_gpt gpt;
	uint32_t block[128];
	uint32_t first;
	uint32_t blocks;
	enum zbl_fat32_result result;

	memset(out, 0, sizeof(*out));
	memset(loader_read_map, 0, card_blocks);
	loader_reads = 0;
	out->opened = ZBL_FAT32_INVALID_ARGUMENT;
	out->end = ZBL_FAT32_INVALID_ARGUMENT;
	if (loader_read(NULL, 0, 1, block) != 0)
		return;
	out->present = zbl_gpt_present((const uint8_t *)block);
	if (!out->present)
		return;

	/* The state starts as rubbish: the reader must fill what it uses. */
	memset(&gpt, 0xa5, sizeof(gpt));
	loader_reads = 0;
	out->opened = zbl_gpt_open(&gpt, (const uint8_t *)block, loader_read, NULL);
	out->reads = loader_reads;
	if (out->opened != ZBL_FAT32_OK) {
		/* A table that was not opened has no partition to give. */
		result = zbl_gpt_next_fat(&gpt, &first, &blocks);
		expect(result == ZBL_FAT32_NO_PARTITION, "a walk after a failed open", zbl_fat32_result_name(result));
		return;
	}
	out->backup = (int)gpt.backup;

	for (;;) {
		result = zbl_gpt_next_fat(&gpt, &first, &blocks);
		if (result != ZBL_FAT32_OK)
			break;
		if (out->candidates < 40U) {
			out->first[out->candidates] = first;
			out->blocks[out->candidates] = blocks;
		}
		out->candidates++;
	}
	out->end = result;
}

/* Reads the disk as the kernel does. */
static void
run_kernel(
	struct kernel_outcome *out)
{
	struct disk disk;

	memset(&disk, 0, sizeof(disk));
	disk.d_block_size = BLOCK;
	disk.d_block_count = card_blocks;
	memset(out, 0, sizeof(*out));
	kernel_log_used = 0;
	kernel_log[0] = '\0';
	out->result = drv_partition_scheme_pcat_auto.scan(&drv_partition_scheme_pcat_auto, &disk, out->entries, CAPACITY);
}

/* --- the agreement ------------------------------------------------------ */

/* The header block the kernel took its table from. */
static uint64_t
kernel_header(void)
{
	const char *found;

	found = strstr(kernel_log, "using backup at LBA ");
	if (found != NULL)
		return strtoull(found + 20, NULL, 10);
	if (strstr(kernel_log, "primary damaged") != NULL)
		return get64(image + BLOCK + 32);
	return 1;
}

/* Whether a type may hold FAT32. */
static int
type_is_fat(
	const uint8_t *type)
{
	return memcmp(type, type_basic, 16) == 0 || memcmp(type, type_esp, 16) == 0;
}

/* Writes the disk of a failure to the work directory. */
static void
dump(
	const char *label)
{
	char path[1200];
	FILE *stream;
	uint32_t lba;

	snprintf(path, sizeof(path), "%s/fail-%s.img", work, label);
	stream = fopen(path, "wb");
	if (stream == NULL)
		return;
	for (lba = 0; lba < card_blocks && lba < CARD_MAX; lba++) {
		if (dirty[lba]) {
			fseek(stream, (long)lba * (long)BLOCK, SEEK_SET);
			fwrite(image + (size_t)lba * BLOCK, 1, BLOCK, stream);
		}
	}
	fseek(stream, (long)card_blocks * (long)BLOCK - 1L, SEEK_SET);
	fputc(image[(size_t)card_blocks * BLOCK - 1U], stream);
	fclose(stream);
	printf("disk written to %s (%u blocks, unreadable %llu)\nkernel said: %s\n", path, card_blocks,
	       (unsigned long long)unreadable, kernel_log);
}

/*
 * Checks the disk's two readings against each other, allowing only X1 to X4.
 * Both readers have just run.
 */
static void
agree(
	const struct outcome *loader,
	const struct kernel_outcome *kernel,
	const char *label)
{
	int loader_opened;
	int kernel_opened;
	uint64_t header;
	uint64_t table;
	uint64_t alternate;
	uint32_t entry_bytes;
	unsigned long before = failures;
	unsigned index;
	unsigned other;
	unsigned fat;
	int found;
	int x2;

	if (!loader->present)
		return;
	loader_opened = loader->opened == ZBL_FAT32_OK;
	kernel_opened = kernel->result >= 0;
	alternate = get64(image + BLOCK + 32);
	x2 = loader_opened && !loader->backup && alternate >= card_blocks;

	if (loader_opened && !kernel_opened) {
		if (strstr(kernel_log, "contradictory") != NULL)
			seen_x1++;
		else if (x2)
			seen_x2++;
		else
			expect(0, label, "the loader starts a disk the kernel refuses");
	}

	if (!loader_opened && kernel_opened) {
		header = kernel_header();
		entry_bytes = header < card_blocks ? get32(image + header * BLOCK + 84) : 0;
		if (header < card_blocks && (uint64_t)get32(image + header * BLOCK + 80) * entry_bytes > 1048576U)
			seen_x4++;
		else if (strstr(kernel_log, "using backup at LBA ") != NULL && header == card_blocks - 1U && !loader_read_map[header])
			seen_x3++;
		else
			expect(0, label, "the kernel reads a disk the loader refuses");
	}

	if (!loader_opened && !kernel_opened)
		both_refuse++;

	if (loader_opened && kernel_opened) {
		both_open++;
		header = kernel_header();
		table = get64(image + header * BLOCK + 72);
		entry_bytes = get32(image + header * BLOCK + 84);

		/* Each partition the loader gives is one the kernel has. */
		found = 1;
		for (index = 0; index < loader->candidates && index < 40U; index++) {
			found = 0;
			for (other = 0; other < (unsigned)kernel->result; other++) {
				if (kernel->entries[other].p_start_block == loader->first[index] &&
				    kernel->entries[other].p_block_count == loader->blocks[index])
					found = 1;
			}
			if (!found)
				break;
		}

		/* The kernel's table has the same number of candidates. */
		fat = 0;
		for (other = 0; other < (unsigned)kernel->result; other++) {
			const uint8_t *entry = image + table * BLOCK + (uint64_t)kernel->entries[other].p_index * entry_bytes;

			if (type_is_fat(entry) &&
			    kernel->entries[other].p_start_block + kernel->entries[other].p_block_count - 1U <= 0xffffffffULL)
				fat++;
		}
		if (x2 && (!found || fat != loader->candidates)) {
			seen_x2++;
		} else {
			expect(found, label, "a partition of the loader is not the kernel's");
			expect(fat == loader->candidates, label, "the candidates' count differs");
		}
	}
	if (failures != before)
		dump(label);
}

/* --- the hand-made cases ------------------------------------------------ */

/* Writes the partitions of an outcome as "first+blocks ...". */
static void
render(
	const struct outcome *out,
	char *text,
	size_t size)
{
	size_t used = 0;
	unsigned index;

	text[0] = '\0';
	for (index = 0; index < out->candidates && index < 40U; index++)
		used += (size_t)snprintf(text + used, size - used, "%s%u+%u", index ? " " : "", out->first[index], out->blocks[index]);
}

/*
 * Reads the disk of a case with both readers, and checks what the loader made
 * of it.  opened is the result of the open, backup which copy was used and
 * list the candidates, the last two looked at only when the open succeeds.
 */
static void
verify(
	const char *label,
	enum zbl_fat32_result opened,
	int backup,
	const char *list)
{
	static struct outcome loader;
	static struct kernel_outcome kernel;
	char text[600];
	char message[800];

	run_loader(&loader);
	run_kernel(&kernel);
	render(&loader, text, sizeof(text));
	snprintf(message, sizeof(message), "present %d open %s backup %d list '%s'", loader.present,
		 zbl_fat32_result_name(loader.opened), loader.backup, text);
	expect(loader.present && loader.opened == opened, label, message);
	if (opened == ZBL_FAT32_OK) {
		expect(loader.backup == backup, label, message);
		expect(strcmp(text, list) == 0, label, message);
		expect(loader.end == ZBL_FAT32_NO_PARTITION, label, "the walk ends with no partition");
	}
	expect(loader.reads <= OPEN_READS_MAX, label, "too many reads");
	agree(&loader, &kernel, label);
}

/* The standard disk's candidates. */
#define STANDARD_LIST "2048+4096 10240+2048"

/* The header of the primary or of the backup of the standard disk. */
static uint8_t *
header_of(
	const struct shape *shape,
	unsigned copy)
{
	return touch(copy == 1U ? 1U : shape->blocks - 1U);
}

/* The table of one copy of the standard disk. */
static uint64_t
table_of(
	const struct shape *shape,
	unsigned copy)
{
	return copy == 1U ? 2U : backup_table_at(shape);
}

/* A change of one header field: offset, width and value. */
struct field_case {
	const char *label;
	uint32_t offset;
	uint32_t width;
	uint64_t value;
};

static void
poke(
	uint8_t *bytes,
	uint32_t width,
	uint64_t value)
{
	uint32_t index;

	for (index = 0; index < width; index++)
		bytes[index] = (uint8_t)(value >> (8U * index));
}

/* Each header field bad: both copies refuse it, one copy leaves the other. */
static void
test_header_fields(void)
{
	static const struct field_case cases[] = {
		{"signature", 0, 1, 'e'},
		{"revision", 8, 4, 0x00010001U},
		{"header size 91", 12, 4, 91},
		{"header size 513", 12, 4, 513},
		{"reserved", 20, 4, 1},
		{"self", 24, 8, 3},
		{"self past 2^32", 24, 8, 0x100000001ULL},
		{"disk guid zero", 56, 0, 0},
		{"byte 93", 93, 1, 1},
		{"byte 511", 511, 1, 1},
		{"entry size 64", 84, 4, 64},
		{"entry size 192", 84, 4, 192},
		{"entry size 8192", 84, 4, 8192},
		{"entry count 0", 80, 4, 0},
		{"entry count 4097", 80, 4, 4097},
		{"table over 1 MiB", 80, 4, 4096},
		{"first usable above last", 40, 8, 40000},
		{"first usable 1", 40, 8, 1},
	};
	struct shape shape;
	uint8_t *header;
	char label[100];
	unsigned index;
	unsigned which;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (which = 1; which <= 3U; which++) {
			unsigned copy;

			standard(&shape);
			for (copy = 1; copy <= 2U; copy++) {
				if ((which & copy) == 0)
					continue;
				header = header_of(&shape, copy);
				if (strcmp(cases[index].label, "disk guid zero") == 0)
					memset(header + 56, 0, 16);
				else
					poke(header + cases[index].offset, cases[index].width, cases[index].value);
				/* 4096 entries of 512 bytes are over 1 MiB. */
				if (strcmp(cases[index].label, "table over 1 MiB") == 0)
					put32(header + 84, 512);
				reseal(copy == 1U ? 1U : shape.blocks - 1U);
			}
			snprintf(label, sizeof(label), "%s on %u", cases[index].label, which);
			if (which == 3U)
				verify(label, ZBL_FAT32_BAD_GPT, 0, "");
			else if (which == 1U)
				verify(label, ZBL_FAT32_OK, 1, STANDARD_LIST);
			else
				verify(label, ZBL_FAT32_OK, 0, STANDARD_LIST);
		}
	}
}

/* Where the table lies: the primary's and the backup's limits. */
static void
test_table_places(void)
{
	static const struct {
		const char *label;
		uint64_t table;
		uint64_t first_usable;
		enum zbl_fat32_result expected;
		int backup;
	} cases[] = {
		{"table at 1", 1, 2048, ZBL_FAT32_OK, 1},
		{"table at the first usable block", 2048, 2048, ZBL_FAT32_OK, 1},
		{"table 32 before the first usable", 2016, 2048, ZBL_FAT32_OK, 0},
		{"table 31 before the first usable", 2017, 2048, ZBL_FAT32_OK, 1},
		{"table at 2^32", 0x100000000ULL, 2048, ZBL_FAT32_OK, 1},
		{"table near 2^64", 0xfffffffffffffff0ULL, 2048, ZBL_FAT32_OK, 1},
		{"first usable at 34", 2, 34, ZBL_FAT32_OK, 0},
		{"first usable at 33", 2, 33, ZBL_FAT32_OK, 1},
	};
	struct shape shape;
	uint8_t *header;
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		standard(&shape);
		header = header_of(&shape, 1);
		if (cases[index].table > 2 && cases[index].table < HAND_BLOCKS) {
			memcpy(touch(cases[index].table), image + 2 * BLOCK, BLOCK);
			touch_range(cases[index].table, 32);
			memcpy(image + cases[index].table * BLOCK, image + 2 * BLOCK, 32U * BLOCK);
		}
		put64(header + 72, cases[index].table);
		put64(header + 40, cases[index].first_usable);
		reseal(1);
		verify(cases[index].label, cases[index].expected, cases[index].backup, STANDARD_LIST);
	}

	/*
	 * A primary table that would cross block 2^32, which an SD command cannot
	 * ask for: it is refused from the header, and no block of it is read.
	 */
	standard(&shape);
	header = header_of(&shape, 1);
	put64(header + 32, 0x100000300ULL);
	put64(header + 40, 0x100000100ULL);
	put64(header + 48, 0x100000200ULL);
	put64(header + 72, 0xfffffff0ULL);
	reseal(1);
	header_of(&shape, 2)[0] = 'e';
	verify("a primary table across 2^32", ZBL_FAT32_BAD_GPT, 0, "");

	/* A backup table with a gap before its header, as sgdisk -e leaves it. */
	standard(&shape);
	memcpy(touch(32600), image + backup_table_at(&shape) * (size_t)BLOCK, BLOCK);
	touch_range(32600, 32);
	memcpy(image + 32600U * (size_t)BLOCK, image + backup_table_at(&shape) * (size_t)BLOCK, 32U * BLOCK);
	header = header_of(&shape, 2);
	put64(header + 72, 32600);
	put64(header + 48, 32599);
	reseal(shape.blocks - 1U);
	header = header_of(&shape, 1);
	put64(header + 48, 32599);
	reseal(1);
	header_of(&shape, 1)[0] = 'e';
	verify("a backup table with a gap", ZBL_FAT32_OK, 1, STANDARD_LIST);

	/* A backup table that reaches its header, or lies over the usable blocks. */
	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	header = header_of(&shape, 2);
	put64(header + 48, 32736);
	reseal(shape.blocks - 1U);
	verify("a backup table inside the usable blocks", ZBL_FAT32_BAD_GPT, 0, "");

	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	header = header_of(&shape, 2);
	put64(header + 72, shape.blocks - 32U);
	reseal(shape.blocks - 1U);
	verify("a backup table 31 blocks before its header", ZBL_FAT32_BAD_GPT, 0, "");

	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	header = header_of(&shape, 2);
	put64(header + 32, 2);
	reseal(shape.blocks - 1U);
	verify("a backup that does not name block 1", ZBL_FAT32_BAD_GPT, 0, "");

	/* The primary's alternate inside the usable blocks: its header is refused. */
	standard(&shape);
	put64(header_of(&shape, 1) + 32, 3000);
	reseal(1);
	verify("alternate inside the usable blocks", ZBL_FAT32_OK, 1, STANDARD_LIST);
}

/* Changes one byte range of an entry in one copy. */
static void
entry_poke(
	const struct shape *shape,
	unsigned copy,
	uint32_t index,
	uint32_t offset,
	uint32_t width,
	uint64_t value)
{
	uint32_t at = index * shape->bytes + offset;
	uint8_t *bytes = touch(table_of(shape, copy) + at / BLOCK) + at % BLOCK;

	poke(bytes, width, value);
}

/* Every way an entry can be bad, on both copies and on the primary alone. */
static void
test_entries(void)
{
	static const struct {
		const char *label;
		uint32_t entry;
		uint32_t offset;
		uint32_t width;
		uint64_t value;
		int bad;
	} cases[] = {
		{"first below the usable blocks", 1, 32, 8, 2047, 1},
		{"last above the usable blocks", 3, 40, 8, 32735, 1},
		{"last at the usable blocks' end", 3, 40, 8, 32734, 0},
		{"first after last", 1, 32, 8, 9000, 1},
		{"overlap", 1, 32, 8, 6143, 1},
		{"touching is no overlap", 1, 32, 8, 6144, 0},
		{"attribute bit 0", 0, 48, 8, 1, 0},
		{"attribute bit 1", 0, 48, 8, 2, 0},
		{"attribute bit 2", 0, 48, 8, 4, 0},
		{"attribute bit 3", 0, 48, 8, 8, 1},
		{"attribute bit 47", 0, 48, 8, 0x0000800000000000ULL, 1},
		{"attribute bit 48", 0, 48, 8, 0x0001000000000000ULL, 0},
		{"attribute bit 60", 0, 48, 8, 0x1000000000000000ULL, 0},
		{"attribute bit 63", 0, 48, 8, 0x8000000000000000ULL, 0},
		{"name of a high surrogate alone", 0, 56, 2, 0xd800, 1},
		{"name of a low surrogate", 0, 56, 2, 0xdc00, 1},
		{"name of a surrogate pair", 0, 56, 4, 0xdc00d800ULL, 0},
		{"a high surrogate before a letter", 0, 56, 4, 0x0041d800ULL, 1},
		{"a high surrogate last of the name", 0, 126, 2, 0xd800, 1},
		{"a surrogate after the name's end", 0, 58, 2, 0xd800, 0},
	};
	struct shape shape;
	char label[100];
	unsigned index;
	unsigned which;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (which = 1; which <= 3U; which++) {
			unsigned copy;

			if (which == 2U)
				continue;
			standard(&shape);
			/* The last-unit cases need a name that reaches the end. */
			if (strcmp(cases[index].label, "a high surrogate last of the name") == 0) {
				for (copy = 1; copy <= 2U; copy++) {
					uint32_t unit;

					if ((which & copy) == 0)
						continue;
					for (unit = 0; unit < 36U; unit++)
						entry_poke(&shape, copy, 0, 56 + unit * 2U, 2, 'a');
				}
			}
			for (copy = 1; copy <= 2U; copy++) {
				if ((which & copy) == 0)
					continue;
				entry_poke(&shape, copy, cases[index].entry, cases[index].offset, cases[index].width, cases[index].value);
				reseal(copy == 1U ? 1U : shape.blocks - 1U);
			}
			snprintf(label, sizeof(label), "entry: %s on %u", cases[index].label, which);
			if (!cases[index].bad) {
				verify(label, ZBL_FAT32_OK, 0, cases[index].entry == 3U ?
				       "2048+4096 10240+22495" : STANDARD_LIST);
				continue;
			}
			if (which == 3U)
				verify(label, ZBL_FAT32_BAD_GPT, 0, "");
			else
				verify(label, ZBL_FAT32_OK, 1, STANDARD_LIST);
		}
	}

	/* The same GUID in two entries, a GUID of zeros. */
	for (which = 1; which <= 3U; which += 2U) {
		unsigned copy;

		standard(&shape);
		for (copy = 1; copy <= 2U; copy++) {
			if ((which & copy) == 0)
				continue;
			entry_poke(&shape, copy, 1, 16, 4, 1);
			reseal(copy == 1U ? 1U : shape.blocks - 1U);
		}
		if (which == 3U)
			verify("entry: the same GUID twice", ZBL_FAT32_BAD_GPT, 0, "");
		else
			verify("entry: the same GUID twice, primary", ZBL_FAT32_OK, 1, STANDARD_LIST);

		standard(&shape);
		for (copy = 1; copy <= 2U; copy++) {
			if ((which & copy) == 0)
				continue;
			entry_poke(&shape, copy, 2, 16, 8, 0);
			entry_poke(&shape, copy, 2, 24, 8, 0);
			reseal(copy == 1U ? 1U : shape.blocks - 1U);
		}
		if (which == 3U)
			verify("entry: a GUID of zeros", ZBL_FAT32_BAD_GPT, 0, "");
		else
			verify("entry: a GUID of zeros, primary", ZBL_FAT32_OK, 1, STANDARD_LIST);
	}

	/* An unused entry with rubbish in it is not looked at, but its tail is. */
	standard(&shape);
	entry_poke(&shape, 1, 7, 48, 8, 8);
	entry_poke(&shape, 1, 7, 32, 8, 5);
	reseal(1);
	verify("entry: rubbish in an unused entry", ZBL_FAT32_OK, 0, STANDARD_LIST);
}

/* Entries of 256 bytes: everything after 128 must be zero. */
static void
test_large_entries(void)
{
	struct shape shape;
	uint64_t tables[2];
	unsigned copy;
	uint32_t size;

	for (size = 256; size <= 4096U; size *= 16U) {
		reset(HAND_BLOCKS);
		shape = hand_shape();
		shape.bytes = size;
		shape.count = 8;
		build(&shape);
		tables[0] = 2;
		tables[1] = backup_table_at(&shape);
		for (copy = 0; copy < 2U; copy++) {
			entry_put(&shape, tables[copy], 0, type_basic, 2048, 6143);
			entry_put(&shape, tables[copy], 1, type_esp, 6144, 8191);
			entry_put(&shape, tables[copy], 7, type_basic, 8192, 8192);
		}
		reseal(1);
		reseal(shape.blocks - 1U);
		verify("large entries", ZBL_FAT32_OK, 0, "2048+4096 6144+2048 8192+1");

		/* A byte after the first 128 of an unused entry. */
		entry_poke(&shape, 1, 3, size - 1U, 1, 1);
		reseal(1);
		verify("large entries: a tail byte on the primary", ZBL_FAT32_OK, 1, "2048+4096 6144+2048 8192+1");
		entry_poke(&shape, 2, 1, 128, 1, 1);
		reseal(shape.blocks - 1U);
		verify("large entries: tail bytes on both", ZBL_FAT32_BAD_GPT, 0, "");
	}

	/* An entry of three times 128 bytes is not 128 times a power of two. */
	reset(HAND_BLOCKS);
	shape = hand_shape();
	shape.bytes = 384;
	build(&shape);
	standard_partitions(&shape);
	reseal(1);
	reseal(shape.blocks - 1U);
	verify("entries of 384 bytes", ZBL_FAT32_BAD_GPT, 0, "");
}

/* Tables of one, five and 128 entries, some ending inside a block. */
static void
test_counts(void)
{
	static const uint32_t counts[] = {1, 5, 128};
	struct shape shape;
	unsigned index;
	uint32_t slot;

	for (index = 0; index < 3U; index++) {
		reset(HAND_BLOCKS);
		shape = hand_shape();
		shape.count = counts[index];
		build(&shape);
		slot = counts[index] - 1U;
		entry_put(&shape, 2, slot, type_basic, 2048, 4095);
		entry_put(&shape, backup_table_at(&shape), slot, type_basic, 2048, 4095);
		reseal(1);
		reseal(shape.blocks - 1U);
		verify("entry counts", ZBL_FAT32_OK, 0, "2048+2048");
	}
}

/* Sixteen partitions are taken, seventeen are not. */
static void
test_sixteen(void)
{
	struct shape shape;
	uint64_t tables[2];
	unsigned copy;
	unsigned count;
	uint32_t slot;
	char list[600];
	size_t used;

	for (count = 16; count <= 17U; count++) {
		reset(HAND_BLOCKS);
		shape = hand_shape();
		build(&shape);
		tables[0] = 2;
		tables[1] = backup_table_at(&shape);
		used = 0;
		for (slot = 0; slot < count; slot++) {
			for (copy = 0; copy < 2U; copy++)
				entry_put(&shape, tables[copy], slot, type_basic, 2048U + slot * 100U, 2048U + slot * 100U + 99U);
			used += (size_t)snprintf(list + used, sizeof(list) - used, "%s%u+100", slot ? " " : "", 2048U + slot * 100U);
		}
		reseal(1);
		reseal(shape.blocks - 1U);
		if (count == 16U)
			verify("16 partitions", ZBL_FAT32_OK, 0, list);
		else
			verify("17 partitions", ZBL_FAT32_BAD_GPT, 0, "");
	}
}

/* Candidates: types, order, the ends of the usable range and 2^32. */
static void
test_candidates(void)
{
	struct shape shape;
	uint8_t *header;
	static const uint8_t type_other[16] = {0x11, 0x22};
	static const uint8_t type_none[16] = {0};
	uint64_t tables[2];
	unsigned copy;

	/* An EFI system partition, basic data, other types and unused entries, in table order. */
	reset(HAND_BLOCKS);
	shape = hand_shape();
	build(&shape);
	tables[0] = 2;
	tables[1] = backup_table_at(&shape);
	for (copy = 0; copy < 2U; copy++) {
		entry_put(&shape, tables[copy], 1, type_esp, 5000, 5999);
		entry_put(&shape, tables[copy], 2, type_other, 6000, 6999);
		entry_put(&shape, tables[copy], 3, type_none, 0, 0);
		entry_put(&shape, tables[copy], 9, type_basic, 2048, 4999);
	}
	reseal(1);
	reseal(shape.blocks - 1U);
	verify("candidates in table order", ZBL_FAT32_OK, 0, "5000+1000 2048+2952");

	/* A large usable range: the partitions past the 32-bit numbers are passed over. */
	reset(HAND_BLOCKS);
	shape = hand_shape();
	build(&shape);
	entry_put(&shape, 2, 0, type_basic, 2048, 4095);
	entry_put(&shape, 2, 1, type_basic, 0x100000001ULL, 0x100000100ULL);
	entry_put(&shape, 2, 2, type_basic, 0xfffffff0ULL, 0x100000000ULL);
	entry_put(&shape, 2, 3, type_basic, 0xfffff000ULL, 0xffffffefULL);
	header = header_of(&shape, 1);
	put64(header + 48, 0x200000000ULL);
	put64(header + 32, 0x200000100ULL);
	reseal(1);
	verify("partitions past 2^32", ZBL_FAT32_OK, 0, "2048+2048 4294963200+4080");

	/* A last usable block of 2^33 and an alternate beyond it: not refused. */
	standard(&shape);
	header = header_of(&shape, 1);
	put64(header + 48, 0x200000000ULL);
	put64(header + 32, 0x200000001ULL);
	reseal(1);
	verify("large usable range", ZBL_FAT32_OK, 0, STANDARD_LIST);
}

/* The protective MBR, and disks that have no GPT. */
static void
test_protective(void)
{
	struct shape shape;
	static struct outcome loader;

	/* An MBR without a protective entry, with old GPT blocks left behind. */
	standard(&shape);
	mbr_put(0, 0, 0x0c, 2048, 4096);
	run_loader(&loader);
	expect(!loader.present, "no protective entry", "the disk is not GPT");

	/* No signature at all. */
	standard(&shape);
	touch(0)[510] = 0;
	run_loader(&loader);
	expect(!loader.present, "no signature", "the disk is not GPT");

	/* A hybrid MBR is a GPT disk. */
	standard(&shape);
	mbr_put(1, 0, 0x0c, 2048, 4096);
	verify("hybrid MBR", ZBL_FAT32_OK, 0, STANDARD_LIST);

	/* The protective entry may stand in any slot. */
	standard(&shape);
	mbr_put(3, 0, 0xee, 1, HAND_BLOCKS - 1U);
	memset(touch(0) + 446, 0, 16);
	verify("protective entry in the fourth slot", ZBL_FAT32_OK, 0, STANDARD_LIST);

	standard(&shape);
	mbr_put(1, 0, 0xee, 1, HAND_BLOCKS - 1U);
	verify("two protective entries", ZBL_FAT32_BAD_GPT, 0, "");

	standard(&shape);
	mbr_put(0, 0, 0xee, 2, HAND_BLOCKS - 1U);
	verify("protective entry from block 2", ZBL_FAT32_BAD_GPT, 0, "");

	standard(&shape);
	mbr_put(0, 0, 0xee, 1, 0);
	verify("protective entry of no size", ZBL_FAT32_BAD_GPT, 0, "");

	standard(&shape);
	mbr_put(0, 0x80, 0xee, 1, HAND_BLOCKS - 1U);
	verify("bootable protective entry", ZBL_FAT32_BAD_GPT, 0, "");
}

/* Grows the card and leaves a table of one other partition at its end. */
static void
old_table_at_end(
	const struct shape *shape)
{
	uint32_t at;
	uint32_t table;

	card_blocks = HAND_BLOCKS + 4096U;
	at = card_blocks - 1U;
	table = at - 32U;
	entry_put(shape, table, 0, type_basic, 4096, 8191);
	header_put(shape, at, 1, table);
	put64(touch(at) + 48, table - 1U);
	reseal(at);
}

/* A table larger than 1 MiB, which only the kernel reads. */
static void
test_large_table(void)
{
	struct shape shape;

	reset(HAND_BLOCKS);
	shape = hand_shape();
	shape.count = 4096;
	shape.bytes = 512;
	shape.first_usable = 8192;
	build(&shape);
	entry_put(&shape, 2, 0, type_basic, 8192, 12287);
	entry_put(&shape, backup_table_at(&shape), 0, type_basic, 8192, 12287);
	reseal(1);
	reseal(shape.blocks - 1U);
	verify("a table of 2 MiB", ZBL_FAT32_BAD_GPT, 0, "");
}

/*
 * The disk changes between the open and the walk over the table: the walk
 * gives no partition outside the usable blocks, and reports a block that
 * cannot be read.
 */
static void
test_changed_disk(void)
{
	static struct zbl_gpt gpt;
	struct shape shape;
	uint32_t block[128];
	uint32_t first = 0;
	uint32_t blocks = 0;
	enum zbl_fat32_result result;

	standard(&shape);
	expect(loader_read(NULL, 0, 1, block) == 0, "changed disk", "block 0 reads");
	result = zbl_gpt_open(&gpt, (const uint8_t *)block, loader_read, NULL);
	expect(result == ZBL_FAT32_OK, "changed disk", "the disk opens");

	/* Below the usable blocks, ending before its start, and past them. */
	entry_put(&shape, 2, 0, type_basic, 100, 6143);
	entry_put(&shape, 2, 1, type_basic, 8000, 7000);
	entry_put(&shape, 2, 2, type_basic, 8192, 40000);

	result = zbl_gpt_next_fat(&gpt, &first, &blocks);
	expect(result == ZBL_FAT32_OK, "changed disk", "the good partition is given");
	expect(first == 10240U && blocks == 2048U, "changed disk", "the good partition's blocks");
	result = zbl_gpt_next_fat(&gpt, &first, &blocks);
	expect(result == ZBL_FAT32_NO_PARTITION, "changed disk", "no further partition");

	/* The table's block cannot be read on the walk. */
	standard(&shape);
	result = zbl_gpt_open(&gpt, (const uint8_t *)block, loader_read, NULL);
	expect(result == ZBL_FAT32_OK, "changed disk", "the disk opens again");
	unreadable = 2;
	result = zbl_gpt_next_fat(&gpt, &first, &blocks);
	expect(result == ZBL_FAT32_IO, "changed disk", "the walk reports the read");
}

/* Which copy is used, and what is reported when none can be. */
static void
test_copies(void)
{
	struct shape shape;

	standard(&shape);
	header_of(&shape, 1)[16] ^= 1;
	verify("primary header checksum", ZBL_FAT32_OK, 1, STANDARD_LIST);

	standard(&shape);
	entry_poke(&shape, 1, 0, 100, 1, 1);
	verify("primary table checksum", ZBL_FAT32_OK, 1, STANDARD_LIST);

	/* The table is bad and the protective size is wrong: found by the alternate. */
	standard(&shape);
	entry_poke(&shape, 1, 0, 100, 1, 1);
	mbr_put(0, 0, 0xee, 1, 100);
	verify("table bad, protective size wrong", ZBL_FAT32_OK, 1, STANDARD_LIST);

	/* The header is bad and the protective size is wrong: nothing is left to look at. */
	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	mbr_put(0, 0, 0xee, 1, 100);
	verify("header bad, protective size wrong", ZBL_FAT32_BAD_GPT, 0, "");

	/* The protective size may be the unknown one. */
	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	mbr_put(0, 0, 0xee, 1, 0xffffffffU);
	verify("protective size all ones", ZBL_FAT32_BAD_GPT, 0, "");

	/* The backup at the size the protective entry names. */
	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	verify("primary header gone", ZBL_FAT32_OK, 1, STANDARD_LIST);

	standard(&shape);
	unreadable = 1;
	verify("primary header unreadable", ZBL_FAT32_OK, 1, STANDARD_LIST);

	standard(&shape);
	unreadable = 5;
	verify("primary table unreadable", ZBL_FAT32_OK, 1, STANDARD_LIST);

	/* Neither copy can be read: an I/O error. */
	standard(&shape);
	unreadable = 1;
	header_of(&shape, 2)[0] = 'e';
	verify("primary unreadable, backup bad", ZBL_FAT32_IO, 0, "");

	/* The primary was read and is bad, the backup cannot be read: the GPT is to be repaired. */
	standard(&shape);
	header_of(&shape, 1)[0] = 'e';
	unreadable = shape.blocks - 1U;
	verify("primary bad, backup unreadable", ZBL_FAT32_BAD_GPT, 0, "");

	/*
	 * A bad entry, and a later block of the same table that cannot be read:
	 * the primary could not be read.
	 */
	standard(&shape);
	entry_poke(&shape, 1, 0, 48, 1, 8);
	unreadable = 20;
	header_of(&shape, 2)[0] = 'e';
	verify("a bad entry before an unreadable block", ZBL_FAT32_IO, 0, "");

	/* A card smaller than the disk the table was made for. */
	standard(&shape);
	card_blocks = HAND_BLOCKS - 100U;
	verify("card smaller than the image", ZBL_FAT32_OK, 0, STANDARD_LIST);

	/*
	 * A larger card with an older, different table left at its end: a good
	 * primary is used, and once it is gone the copy the protective entry
	 * names is, while the kernel sees two that disagree.
	 */
	standard(&shape);
	old_table_at_end(&shape);
	verify("larger card with an older table", ZBL_FAT32_OK, 0, STANDARD_LIST);
	header_of(&shape, 1)[0] = 'e';
	verify("larger card with an older table, primary gone", ZBL_FAT32_OK, 1, STANDARD_LIST);

	/* Only the card's last block holds a good copy, which the loader does not know. */
	header_of(&shape, 2)[0] = 'e';
	verify("only the card's end is good", ZBL_FAT32_BAD_GPT, 0, "");

	/* Both copies good but different. */
	standard(&shape);
	entry_poke(&shape, 2, 0, 40, 8, 5000);
	reseal(shape.blocks - 1U);
	verify("copies disagree", ZBL_FAT32_OK, 0, STANDARD_LIST);
}

/* The primary table moved to block 2016, as gdisk's repair writes it. */
static void
test_table_at_2016(void)
{
	struct shape shape;

	standard(&shape);
	touch_range(2016, 32);
	memcpy(image + 2016U * BLOCK, image + 2U * BLOCK, 32U * BLOCK);
	put64(header_of(&shape, 1) + 72, 2016);
	reseal(1);
	verify("primary table at 2016", ZBL_FAT32_OK, 0, STANDARD_LIST);
}

/* The bound of the reads: three tables of 1 MiB, all of them bad. */
static void
test_read_bound(void)
{
	static struct outcome loader;
	struct shape shape;
	uint8_t *header;

	reset(HAND_BLOCKS);
	shape = hand_shape();
	shape.count = 4096;
	shape.bytes = 256;
	shape.first_usable = 2050;
	build(&shape);
	/* A third copy, at blocks of its own, which the protective entry names. */
	header_put(&shape, 28000, 1, 25000);
	put64(touch(28000) + 48, 24999);
	mbr_put(0, 0, 0xee, 1, 28000);
	reseal(1);
	reseal(shape.blocks - 1U);
	reseal(28000);
	header = touch(1);
	header[88] ^= 1;
	put32(header + 16, 0);
	put32(header + 16, checksum(header, 92));
	header = touch(shape.blocks - 1U);
	header[88] ^= 1;
	put32(header + 16, 0);
	put32(header + 16, checksum(header, 92));
	header = touch(28000);
	header[88] ^= 1;
	put32(header + 16, 0);
	put32(header + 16, checksum(header, 92));
	run_loader(&loader);
	expect(loader.opened == ZBL_FAT32_BAD_GPT, "read bound", "the disk is bad");
	expect(loader.reads == OPEN_READS_MAX, "read bound", "three copies of 1 header and 2048 blocks");
}

/* Disks the partitioning tools made, when they are given. */
static void
test_tool_image(
	const char *path,
	const char *label,
	const char *list)
{
	static struct outcome loader;
	static struct kernel_outcome kernel;
	FILE *stream;
	long size;
	char text[600];
	char message[800];

	stream = fopen(path, "rb");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}
	fseek(stream, 0, SEEK_END);
	size = ftell(stream);
	fseek(stream, 0, SEEK_SET);
	reset((uint32_t)(size / (long)BLOCK));
	if (card_blocks > CARD_MAX || fread(image, BLOCK, card_blocks, stream) != card_blocks) {
		fprintf(stderr, "%s: not a small disk\n", path);
		exit(2);
	}
	memset(dirty, 1, card_blocks);
	fclose(stream);

	run_loader(&loader);
	run_kernel(&kernel);
	render(&loader, text, sizeof(text));
	snprintf(message, sizeof(message), "present %d open %s list '%s', kernel %d", loader.present,
		 zbl_fat32_result_name(loader.opened), text, kernel.result);
	expect(loader.present && loader.opened == ZBL_FAT32_OK && !loader.backup, label, message);
	expect(strcmp(text, list) == 0, label, message);
	expect(kernel.result == 3, label, message);
	agree(&loader, &kernel, label);
}

/* --- random damage ------------------------------------------------------ */

/* The shapes the random disks are drawn from. */
static void
random_shape(
	struct shape *shape)
{
	static const uint32_t counts[] = {20, 20, 20, 5, 1, 17, 4, 128};
	static const uint32_t sizes[] = {128, 128, 128, 128, 128, 256, 4096, 128};
	uint32_t which = below(8);
	uint32_t limit;

	shape->blocks = RANDOM_BLOCKS;
	shape->count = counts[which];
	shape->bytes = sizes[which];
	shape->first_usable = 2U + table_room(shape);
	limit = shape->count < 17U ? shape->count : 17U;
	shape->used = 1U + below(limit);
	if (below(4) != 0U && shape->used > 4U)
		shape->used = 4;
}

/* The partitions of a random disk, 100 blocks each, the types cycling. */
static void
random_partitions(
	const struct shape *shape)
{
	static const uint8_t *const types[4] = {type_basic, type_esp, type_ufs, type_swap};
	uint64_t tables[2];
	unsigned copy;
	uint32_t slot;
	uint64_t first;

	tables[0] = 2;
	tables[1] = backup_table_at(shape);
	for (slot = 0; slot < shape->used; slot++) {
		first = 40U + (uint64_t)slot * 200U;
		for (copy = 0; copy < 2U; copy++)
			entry_put(shape, tables[copy], slot, types[(slot + shape->used) % 4U], first, first + 99U);
	}
}

/* A value at the edges of what a field may hold, or any value. */
static uint64_t
edge_value(
	const struct shape *shape)
{
	uint64_t last_usable = backup_table_at(shape) - 1U;
	uint64_t values[] = {0, 1, 2, 3, 31, 32, 33, 34, 35, 39, 40, 41, 139, 140, 239, 240,
			     shape->first_usable - 1U, shape->first_usable, shape->first_usable + 1U,
			     last_usable - 1U, last_usable, last_usable + 1U,
			     shape->blocks - 2U, shape->blocks - 1U, shape->blocks, shape->blocks + 1U,
			     2048, 4095, 4096, 4097, 8192, 0xffffffffULL, 0x100000000ULL, 0x200000000ULL,
			     0xfffffffffffffff0ULL, 0xffffffffffffffffULL};

	if (below(5) == 0U)
		return next_random();
	if (below(6) == 0U)
		return below(8192);
	return values[below((uint32_t)(sizeof(values) / sizeof(values[0])))];
}

/* Draws one change. */
static void
random_damage(
	struct damage *damage,
	const struct shape *shape)
{
	static const unsigned weights[] = {30, 40, 8, 8, 4, 6, 4};
	unsigned total = 0;
	unsigned draw;
	unsigned kind;

	for (kind = 0; kind < DAMAGE_KINDS; kind++)
		total += weights[kind];
	draw = below(total);
	for (kind = 0; kind < DAMAGE_KINDS; kind++) {
		if (draw < weights[kind])
			break;
		draw -= weights[kind];
	}
	damage->kind = kind;
	damage->target = 1U + below(3);
	damage->field = below(16);
	damage->index = below(shape->count < 17U ? shape->count : 17U);
	if (below(3) != 0U && shape->used != 0U)
		damage->index = below(shape->used);
	damage->value = edge_value(shape);
}

/* The header block of one copy of the random disk. */
static uint64_t
copy_header(
	const struct shape *shape,
	unsigned copy)
{
	return copy == 1U ? 1U : shape->blocks - 1U;
}

/* Applies one change to one copy's header. */
static void
apply_header(
	const struct damage *damage,
	const struct shape *shape,
	unsigned copy)
{
	uint8_t *header = touch(copy_header(shape, copy));
	uint64_t value = damage->value;

	switch (damage->field) {
	case 0:
		header[value % 8U] ^= (uint8_t)(1U << (value % 7U));
		break;
	case 1:
		put32(header + 8, (uint32_t)(0x00010000U + (value % 3U)));
		break;
	case 2: {
		static const uint32_t sizes[] = {0, 91, 92, 93, 511, 512, 513, 100};

		put32(header + 12, sizes[value % 8U]);
		break;
	}
	case 3:
		put32(header + 20, (uint32_t)(value % 4U));
		break;
	case 4:
		put64(header + 24, value);
		break;
	case 5:
		put64(header + 32, value);
		break;
	case 6:
		put64(header + 40, value);
		break;
	case 7:
		put64(header + 48, value);
		break;
	case 8:
		memset(header + 56, (int)(value % 3U), 16);
		break;
	case 9:
		put64(header + 72, value);
		break;
	case 10:
		put32(header + 80, (uint32_t)value);
		break;
	case 11: {
		static const uint32_t sizes[] = {0, 64, 128, 192, 256, 512, 4096, 8192};

		put32(header + 84, sizes[value % 8U]);
		break;
	}
	case 12:
		header[92 + value % 420U] = (uint8_t)(1U + value % 255U);
		break;
	case 13:
		put32(header + 80, shape->count + (uint32_t)(value % 3U) - 1U);
		break;
	default:
		put64(header + 32 + 8U * (damage->field - 14U), value);
		break;
	}
}

/* Applies one change to one copy's entry. */
static void
apply_entry(
	const struct damage *damage,
	const struct shape *shape,
	unsigned copy)
{
	uint64_t table = table_of(shape, copy);
	uint32_t at = damage->index * shape->bytes;
	uint8_t *entry = touch(table + at / BLOCK) + at % BLOCK;
	uint64_t value = damage->value;
	static const uint8_t *const types[4] = {type_basic, type_esp, type_ufs, type_swap};

	switch (damage->field % 8U) {
	case 0:
		if (value % 3U == 0U)
			memset(entry, 0, 16);
		else if (value % 3U == 1U)
			memcpy(entry, types[value % 4U], 16);
		else
			entry[value % 16U] ^= 0x10U;
		break;
	case 1:
		if (value % 3U == 0U) {
			memset(entry + 16, 0, 16);
		} else if (value % 3U == 1U) {
			/* The GUID of another entry. */
			memset(entry + 16, 0x40, 16);
			put32(entry + 16, (uint32_t)(value % (shape->used + 1U)) + 1U);
		} else {
			put32(entry + 16 + (value % 4U) * 4U, (uint32_t)next_random());
		}
		break;
	case 2:
		put64(entry + 32, value);
		break;
	case 3:
		put64(entry + 40, value);
		break;
	case 4:
		put64(entry + 48, value % 2U == 0U ? (uint64_t)1U << (value / 2U % 64U) : value);
		break;
	case 5: {
		uint32_t unit = (uint32_t)(value % 36U);
		uint32_t code = (value % 5U == 0U) ? 0x0041U : 0xd7feU + (uint32_t)(value % 2050U);

		put32(entry + 56 + (unit < 35U ? unit : 34U) * 2U, code | (code << 16));
		if (value % 2U == 0U)
			put32(entry + 56, 0x00410041U);
		break;
	}
	case 6:
		if (shape->bytes > 128U)
			entry[128U + value % (shape->bytes - 128U < 300U ? shape->bytes - 128U : 300U)] = 1;
		else
			put64(entry + 32, value);
		break;
	default:
		/* Moves a partition onto or next to another one. */
		put64(entry + 32, 40U + (value % 20U) * 100U);
		put64(entry + 40, 40U + (value % 20U) * 100U + (value % 7U) * 30U);
		break;
	}
}

/* Writes a copy of the backup at the card's last block. */
static void
end_copy(
	const struct shape *shape)
{
	uint64_t at = card_blocks - 1U;
	uint64_t room = table_room(shape);
	uint64_t table = at - room;
	uint64_t source = backup_table_at(shape);
	uint32_t blocks = table_blocks(shape);

	if (card_blocks <= shape->blocks + room + 1U || card_blocks > CARD_MAX)
		return;
	touch_range(table, blocks);
	memcpy(image + table * BLOCK, image + source * BLOCK, (size_t)blocks * BLOCK);
	memcpy(touch(at), image + (size_t)(shape->blocks - 1U) * BLOCK, BLOCK);
	put64(image + at * BLOCK + 24, at);
	put64(image + at * BLOCK + 32, 1);
	put64(image + at * BLOCK + 72, table);
}

/* Applies one change to the disk. */
static void
apply(
	const struct damage *damage,
	const struct shape *shape)
{
	unsigned copy;
	uint8_t *sector;
	uint64_t value = damage->value;
	uint64_t from;
	uint64_t to;

	switch (damage->kind) {
	case DAMAGE_HEADER:
		for (copy = 1; copy <= 2U; copy++) {
			if (damage->target & copy)
				apply_header(damage, shape, copy);
		}
		break;
	case DAMAGE_ENTRY:
		for (copy = 1; copy <= 2U; copy++) {
			if (damage->target & copy)
				apply_entry(damage, shape, copy);
		}
		break;
	case DAMAGE_MBR:
		sector = touch(0);
		switch (damage->field % 7U) {
		case 0:
			sector[446] = (uint8_t)(value % 2U ? 0x80 : 0);
			break;
		case 1:
			put32(sector + 454, (uint32_t)(value % 3U));
			break;
		case 2:
			put32(sector + 458, (uint32_t)value);
			break;
		case 3:
			mbr_put(1, 0, 0xee, 1, (uint32_t)value);
			break;
		case 4:
			mbr_put(1, 0, 0x0c, 40, 100);
			break;
		case 5:
			sector[450] = (uint8_t)value;
			break;
		default:
			sector[510] ^= (uint8_t)(value % 2U);
			break;
		}
		break;
	case DAMAGE_CARD:
		if (value % 3U == 0U)
			card_blocks = shape->blocks - 1U - (uint32_t)(value / 3U % 200U);
		else if (value % 3U == 1U)
			card_blocks = shape->blocks + (uint32_t)(value / 3U % 2000U);
		else
			card_blocks = shape->blocks + (uint32_t)(value / 3U % 3U);
		break;
	case DAMAGE_MOVE:
		copy = 1U + (damage->target & 1U);
		from = get64(image + copy_header(shape, copy) * BLOCK + 72);
		to = copy == 1U ? 2U + value % 40U : backup_table_at(shape) - 3U + value % 40U;
		if (from < RANDOM_BLOCKS && to < RANDOM_BLOCKS - 1U && to + table_blocks(shape) < RANDOM_BLOCKS - 1U &&
		    from + table_blocks(shape) < RANDOM_BLOCKS) {
			touch_range(to, table_blocks(shape));
			memmove(image + to * BLOCK, image + from * BLOCK, (size_t)table_blocks(shape) * BLOCK);
			put64(touch(copy_header(shape, copy)) + 72, to);
		}
		break;
	case DAMAGE_END_COPY:
		end_copy(shape);
		break;
	case DAMAGE_UNREADABLE:
	default:
		if (value % 3U == 0U)
			unreadable = 1U + value / 3U % 40U;
		else if (value % 3U == 1U)
			unreadable = shape->blocks - 1U;
		else
			unreadable = backup_table_at(shape) + value / 3U % 33U;
		break;
	}
}

/* Builds the disk of a round with its changes, leaving out entries on request. */
static void
make_round(
	const struct shape *shape,
	const struct damage *damage,
	unsigned count,
	int fix,
	int without_entries)
{
	unsigned index;
	uint64_t state = random_state;

	reset(RANDOM_BLOCKS);
	/* The changes are made from a copy of the generator, the same both times. */
	random_state = 0x123456789ULL + state;
	build(shape);
	random_partitions(shape);
	for (index = 0; index < count; index++) {
		if (without_entries && damage[index].kind == DAMAGE_ENTRY)
			continue;
		apply(&damage[index], shape);
	}
	if (fix) {
		reseal(1);
		reseal(shape->blocks - 1U);
		if (card_blocks > shape->blocks && card_blocks <= CARD_MAX && memcmp(image + (size_t)(card_blocks - 1U) * BLOCK, "EFI PART", 8) == 0)
			reseal(card_blocks - 1U);
	}
	random_state = state;
}

/* Random damage of the disk, read by both. */
static void
test_random(void)
{
	static struct outcome loader;
	static struct kernel_outcome kernel;
	static struct outcome again;
	struct shape shape;
	struct damage damage[4];
	unsigned long round;
	unsigned long refused_entries = 0;
	unsigned long worst = 0;
	unsigned long before;
	unsigned count;
	unsigned index;
	int fix;
	char label[60];

	for (round = 0; round < RANDOM_ROUNDS; round++) {
		random_shape(&shape);
		count = 1U + below(4);
		for (index = 0; index < count; index++)
			random_damage(&damage[index], &shape);
		fix = below(10) != 0U;

		make_round(&shape, damage, count, fix, 0);
		run_loader(&loader);
		run_kernel(&kernel);
		if (loader.reads > worst)
			worst = loader.reads;
		snprintf(label, sizeof(label), "random-%lu", round);
		before = failures;
		agree(&loader, &kernel, label);
		if (failures != before && failures > 200U) {
			printf("too many failures; stopping\n");
			return;
		}

		/* A refusal that goes away without the entry changes is the entries'. */
		if (loader.present && loader.opened != ZBL_FAT32_OK && kernel.result < 0) {
			make_round(&shape, damage, count, fix, 1);
			run_loader(&again);
			if (again.present && again.opened == ZBL_FAT32_OK)
				refused_entries++;
		}
		next_random();
	}
	printf("random: %lu rounds, seed 488014: both open %lu, both refuse %lu, refused by the entries %lu\n",
	       (unsigned long)RANDOM_ROUNDS, both_open, both_refuse, refused_entries);
	printf("random: exceptions X1 %lu, X2 %lu, X3 %lu, X4 %lu; most reads of one open %lu\n",
	       seen_x1, seen_x2, seen_x3, seen_x4, worst);
	expect(both_open >= 10000U, "random", "at least 10000 disks both read");
	expect(refused_entries >= 10000U, "random", "at least 10000 disks refused by their entries");
	expect(worst <= OPEN_READS_MAX, "random", "the reads of one open are bounded");
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2 && argc != 4) {
		fprintf(stderr, "usage: %s WORKDIR [SGDISK_IMAGE SFDISK_IMAGE]\n", argv[0]);
		return 2;
	}
	work = argv[1];

	test_protective();
	test_header_fields();
	test_table_places();
	test_entries();
	test_large_entries();
	test_counts();
	test_sixteen();
	test_candidates();
	test_copies();
	test_table_at_2016();
	test_large_table();
	test_changed_disk();
	test_read_bound();
	if (argc == 4) {
		if (strcmp(argv[2], "-") != 0)
			test_tool_image(argv[2], "sgdisk disk", "2048+4096");
		if (strcmp(argv[3], "-") != 0)
			test_tool_image(argv[3], "sfdisk disk", "2048+4096");
	}
	printf("hand-made cases: exceptions X1 %lu, X2 %lu, X3 %lu, X4 %lu\n", seen_x1, seen_x2, seen_x3, seen_x4);
	seen_x1 = 0;
	seen_x2 = 0;
	seen_x3 = 0;
	seen_x4 = 0;
	both_open = 0;
	both_refuse = 0;
	test_random();

	printf("%lu checks, %lu failed\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
