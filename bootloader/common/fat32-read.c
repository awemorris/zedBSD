/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' read-only FAT32 reader.
 *
 * It takes a volume apart the way the FAT32 format lays it out: a boot
 * sector that describes it, one or two FATs that chain the clusters, and a
 * data area of clusters.  Every number it takes from the disk is checked
 * before it is used, and every walk over the chains is bounded by the size
 * of what is being walked, so a looping chain ends.
 */

#include "bootloader/common/fat32-read.h"
#include "bootloader/bios/fat-directory.h"

/* The boot sector's signature, which also ends an MBR. */
#define FAT32_SIGNATURE_OFFSET 510U

/*
 * The MBR partition table: where it starts and the shape of one entry.
 *
 * Values referenced: the classic PC master boot record layout (partition
 * table and FAT32 partition types 0x0b and 0x0c).
 */
#define MBR_TABLE_OFFSET 446U
#define MBR_ENTRY_SIZE 16U
#define MBR_ENTRY_COUNT 4U
#define MBR_ENTRY_TYPE 4U
#define MBR_ENTRY_START 8U
#define MBR_ENTRY_BLOCKS 12U

/* The partition types of a FAT32 volume, without and with LBA access. */
#define MBR_TYPE_FAT32 0x0bU
#define MBR_TYPE_FAT32_LBA 0x0cU

/*
 * The boot sector's fields the reader uses, by their byte offsets.
 *
 * Values referenced: Microsoft FAT32 File System Specification 1.03 (the
 * boot sector and BIOS parameter block, and the extended boot signature).
 */
#define BPB_BYTES_PER_SECTOR 11U
#define BPB_SECTORS_PER_CLUSTER 13U
#define BPB_RESERVED_SECTORS 14U
#define BPB_FAT_COUNT 16U
#define BPB_ROOT_ENTRIES 17U
#define BPB_TOTAL_SECTORS_16 19U
#define BPB_FAT_SECTORS_16 22U
#define BPB_TOTAL_SECTORS_32 32U
#define BPB_FAT_SECTORS_32 36U
#define BPB_EXTENDED_FLAGS 40U
#define BPB_VERSION 42U
#define BPB_ROOT_CLUSTER 44U
#define BPB_BOOT_SIGNATURE 66U
#define BPB_SERIAL 67U

/* The mark that says the boot sector carries a serial. */
#define BPB_BOOT_SIGNATURE_SERIAL 0x29U

/*
 * The extended flags: mirroring is off, and which FAT is then in use.
 *
 * Values referenced: Microsoft FAT32 File System Specification 1.03
 * (BPB_ExtFlags).
 */
#define BPB_FLAG_ONE_FAT 0x0080U
#define BPB_FLAG_ACTIVE_FAT 0x000fU

/*
 * A cluster chain: the first cluster number and the sizes of FAT32.
 *
 * Values referenced: Microsoft FAT32 File System Specification 1.03 (the
 * FAT type determination and the FAT data structure).
 */
#define FAT32_FIRST_CLUSTER 2U
#define FAT32_CLUSTERS_MIN 65525U
#define FAT32_CLUSTERS_MAX 0x0ffffff5U

/* The meaningful bits of a FAT entry, and the entries in one FAT sector. */
#define FAT32_ENTRY_MASK 0x0fffffffU
#define FAT32_END_MARK 0x0ffffff8U
#define FAT32_ENTRIES_PER_SECTOR (ZBL_FAT32_SECTOR_SIZE / 4U)

/* The longest path a lookup takes, which is also the longest name. */
#define FAT32_PATH_MAX 255U

/* The longest directory a lookup reads through: 2 MiB, or 65536 entries. */
#define FAT32_DIRECTORY_SECTORS 4096U

/*
 * The fields of a directory entry.
 *
 * Values referenced: Microsoft FAT32 File System Specification 1.03 (the
 * directory entry structure).
 */
#define DIR_ATTRIBUTE 11U
#define DIR_CLUSTER_HIGH 20U
#define DIR_CLUSTER_LOW 26U
#define DIR_SIZE 28U
#define DIR_ATTRIBUTE_DIRECTORY 0x10U

/*
 * What a directory lookup reports about one name: enough to descend into
 * it or to read it, copied out of the sector that will be reused.
 */
struct fat32_entry {
	uint32_t cluster;
	uint32_t size;
	uint8_t attribute;
};

static uint16_t get16(const uint8_t *bytes);
static uint32_t get32(const uint8_t *bytes);
static void copy_bytes(uint8_t *destination, const uint8_t *source, uint32_t length);
static int signature_present(const uint8_t *sector);
static int cluster_valid(const struct zbl_fat32_volume *volume, uint32_t cluster);
static uint32_t cluster_sector(const struct zbl_fat32_volume *volume, uint32_t cluster);
static enum zbl_fat32_result check_boot_sector(struct zbl_fat32_volume *volume, const uint8_t *sector, uint32_t blocks);
static enum zbl_fat32_result load_sector(struct zbl_fat32_volume *volume, uint32_t sector, uint32_t *words, uint32_t *cached);
static enum zbl_fat32_result next_cluster(struct zbl_fat32_volume *volume, uint32_t cluster, uint32_t *next);
static enum zbl_fat32_result check_path(const char *path);
static enum zbl_fat32_result find_entry(struct zbl_fat32_volume *volume, uint32_t cluster, const char *name, size_t length, struct fat32_entry *entry);
static enum zbl_fat32_result seek_cluster(struct zbl_fat32_volume *volume, struct zbl_fat32_file *file, uint32_t index);
static enum zbl_fat32_result extend_run(struct zbl_fat32_volume *volume, struct zbl_fat32_file *file, uint32_t sectors, uint32_t wanted, uint32_t *count);
static enum zbl_fat32_result check_chain_end(struct zbl_fat32_volume *volume, struct zbl_fat32_file *file);

/*
 * Finds the first FAT32 partition in an MBR's table.
 *
 * Entries that cannot be used (no start, no size, or an end beyond the
 * 32-bit block numbers) are passed over.
 */
enum zbl_fat32_result
zbl_mbr_find_fat32(
	const uint8_t sector[512],
	uint32_t *first,
	uint32_t *blocks)
{
	const uint8_t *record;
	uint32_t entry;
	uint32_t start;
	uint32_t size;
	uint8_t type;
	int signed_sector;

	/* Refuses a call without its objects. */
	if (sector == 0 || first == 0 || blocks == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Refuses a sector that is not an MBR. */
	signed_sector = signature_present(sector);
	if (!signed_sector)
		return ZBL_FAT32_BAD_MBR;

	/* Takes the first usable FAT32 entry, in the table's order. */
	for (entry = 0U; entry < MBR_ENTRY_COUNT; entry++) {
		/* Passes over an entry of another type. */
		record = sector + MBR_TABLE_OFFSET + entry * MBR_ENTRY_SIZE;
		type = record[MBR_ENTRY_TYPE];
		if (type != MBR_TYPE_FAT32 && type != MBR_TYPE_FAT32_LBA)
			continue;

		/* Reads where the partition starts and how long it is. */
		start = get32(record + MBR_ENTRY_START);
		size = get32(record + MBR_ENTRY_BLOCKS);

		/* Passes over an empty entry. */
		if (start == 0U || size == 0U)
			continue;

		/* Passes over a partition that ends beyond the block numbers. */
		if ((uint64_t)start + size > UINT64_C(0x100000000))
			continue;

		/* Succeeded: the partition is reported. */
		*first = start;
		*blocks = size;
		return ZBL_FAT32_OK;
	}

	/* Reports that the table names no usable FAT32 partition. */
	return ZBL_FAT32_BAD_MBR;
}

/*
 * Opens the FAT32 volume in a partition.
 *
 * The volume is usable only when this succeeds.
 */
enum zbl_fat32_result
zbl_fat32_open(
	struct zbl_fat32_volume *volume,
	int (*read)(void *context, uint64_t lba, uint32_t blocks, void *buffer),
	void *context,
	uint32_t first,
	uint32_t blocks)
{
	enum zbl_fat32_result result;
	int read_error;

	/* Refuses a call without its objects, and an empty partition. */
	if (volume == 0 || read == 0 || blocks == 0U)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Keeps the way to the disk, with nothing cached. */
	volume->read = read;
	volume->context = context;
	volume->first = first;
	volume->fat_cached = 0U;
	volume->spare_cached = 0U;

	/* Reads the boot sector. */
	read_error = volume->read(volume->context, volume->first, 1U, volume->spare_words);
	if (read_error != 0)
		return ZBL_FAT32_IO;

	/* Checks it and keeps the volume's shape. */
	result = check_boot_sector(volume, (const uint8_t *)volume->spare_words, blocks);
	if (result != ZBL_FAT32_OK)
		return result;

	/* Succeeded: the volume is ready for lookups. */
	return ZBL_FAT32_OK;
}

/*
 * Writes a volume's serial in the form XXXX-XXXX.
 *
 * A volume whose boot sector does not mark its serial has none, as the
 * kernel also takes it, so nothing could find the volume by the text.
 */
enum zbl_fat32_result
zbl_fat32_uuid(
	const struct zbl_fat32_volume *volume,
	char text[ZBL_FAT32_UUID_SIZE])
{
	static const char digits[] = "0123456789ABCDEF";
	uint32_t nibble;
	uint32_t position;
	uint32_t shift;

	/* Refuses a call without its objects. */
	if (volume == 0 || text == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Refuses a boot sector that does not say the number is a serial. */
	if (volume->serial_marked == 0U)
		return ZBL_FAT32_BAD_BPB;

	/* Renders the serial one digit at a time, high one first, skipping the dash's place. */
	for (nibble = 0U; nibble < 8U; nibble++) {
		/* The digits of the second group sit after the dash. */
		position = nibble;
		if (nibble >= 4U)
			position++;

		shift = 28U - nibble * 4U;
		text[position] = digits[(volume->serial >> shift) & 15U];
	}

	/* Adds the dash and the end mark. */
	text[4] = '-';
	text[9] = '\0';

	/* Succeeded: the text is written. */
	return ZBL_FAT32_OK;
}

/*
 * Finds the regular file at a path.
 *
 * Components are separated by '/', a leading '/' is optional, and "." and
 * ".." are not taken.
 */
enum zbl_fat32_result
zbl_fat32_lookup(
	struct zbl_fat32_volume *volume,
	const char *path,
	struct zbl_fat32_file *file)
{
	struct fat32_entry entry;
	enum zbl_fat32_result result;
	uint32_t directory;
	uint32_t needed;
	size_t position;
	size_t start;
	int valid;

	/* Refuses a call without its objects. */
	if (volume == 0 || path == 0 || file == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Refuses a path the lookup does not take, before anything is read. */
	result = check_path(path);
	if (result != ZBL_FAT32_OK)
		return result;

	/* Starts at the root directory, past the optional leading slash. */
	directory = volume->root_cluster;
	position = 0U;
	if (path[0] == '/')
		position = 1U;

	/* Walks the path one component at a time, down the directories. */
	for (;;) {
		/* Finds the end of this component. */
		start = position;
		while (path[position] != '\0' && path[position] != '/')
			position++;

		/* Looks the component up in the directory. */
		result = find_entry(volume, directory, path + start, position - start, &entry);
		if (result != ZBL_FAT32_OK)
			return result;

		/* The last component is the file. */
		if (path[position] == '\0')
			break;

		/* Refuses to go on through something that is not a directory. */
		if ((entry.attribute & DIR_ATTRIBUTE_DIRECTORY) == 0U)
			return ZBL_FAT32_WRONG_TYPE;

		/* Refuses a subdirectory that has no usable first cluster. */
		valid = cluster_valid(volume, entry.cluster);
		if (!valid)
			return ZBL_FAT32_BAD_CHAIN;

		/* Goes down into the directory, past the slash. */
		directory = entry.cluster;
		position++;
	}

	/* Refuses a directory where a file is wanted. */
	if ((entry.attribute & DIR_ATTRIBUTE_DIRECTORY) != 0U)
		return ZBL_FAT32_WRONG_TYPE;

	/* An empty file holds no cluster, so one that names a cluster is damaged. */
	if (entry.size == 0U && entry.cluster != 0U)
		return ZBL_FAT32_BAD_CHAIN;

	/*
	 * Refuses, before any of the chain is walked, a size that needs more
	 * clusters than the volume has.
	 */
	needed = 0U;
	if (entry.size != 0U)
		needed = (entry.size - 1U) / (volume->sectors_per_cluster * ZBL_FAT32_SECTOR_SIZE) + 1U;
	if (needed > volume->clusters)
		return ZBL_FAT32_BAD_CHAIN;

	/* Starts the file at the head of its chain. */
	file->first_cluster = entry.cluster;
	file->size = entry.size;
	file->cluster = entry.cluster;
	file->cluster_index = 0U;
	file->end_checked = 0U;

	/* Succeeded: the file is ready to be read. */
	return ZBL_FAT32_OK;
}

/*
 * Reads a range of a file.
 *
 * A range outside the file is refused before anything is read.  On any
 * other error the buffer's contents are not to be used.
 */
enum zbl_fat32_result
zbl_fat32_read(
	struct zbl_fat32_volume *volume,
	struct zbl_fat32_file *file,
	uint32_t offset,
	void *buffer,
	uint32_t bytes)
{
	enum zbl_fat32_result result;
	uint8_t *destination;
	uint32_t cluster_bytes;
	uint32_t done;
	uint32_t position;
	uint32_t remaining;
	uint32_t within;
	uint32_t sector_index;
	uint32_t skew;
	uint32_t sector;
	uint32_t wanted;
	uint32_t count;
	uint32_t part;
	int read_error;

	/* Refuses a call without its objects. */
	if (volume == 0 || file == 0)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Refuses bytes to read and nowhere to put them. */
	if (buffer == 0 && bytes != 0U)
		return ZBL_FAT32_INVALID_ARGUMENT;

	/* Refuses a range that starts past the file's end. */
	if (offset > file->size)
		return ZBL_FAT32_OUT_OF_RANGE;

	/* Refuses a range that runs past it, comparing without adding. */
	if (bytes > file->size - offset)
		return ZBL_FAT32_OUT_OF_RANGE;

	/* Reads nothing when nothing is asked, as for an empty file. */
	if (bytes == 0U)
		return ZBL_FAT32_OK;

	/* Copies the range a sector or a run of sectors at a time. */
	cluster_bytes = volume->sectors_per_cluster * ZBL_FAT32_SECTOR_SIZE;
	done = 0U;
	while (done < bytes) {
		/* Moves the chain to the cluster that holds the next byte. */
		position = offset + done;
		result = seek_cluster(volume, file, position / cluster_bytes);
		if (result != ZBL_FAT32_OK)
			return result;

		/* Finds the sector of that byte, and where in the sector it is. */
		within = position % cluster_bytes;
		sector_index = within / ZBL_FAT32_SECTOR_SIZE;
		skew = within % ZBL_FAT32_SECTOR_SIZE;
		sector = cluster_sector(volume, file->cluster) + sector_index;
		destination = (uint8_t *)buffer + done;
		remaining = bytes - done;

		/*
		 * A read that does not start or end on a sector, and one into a
		 * buffer the disk cannot be read into, goes through the cache.
		 */
		if (skew != 0U ||
		    remaining < ZBL_FAT32_SECTOR_SIZE ||
		    ((uintptr_t)destination & 3U) != 0U) {
			/* Reads the sector into the cache. */
			result = load_sector(volume, sector, volume->spare_words, &volume->spare_cached);
			if (result != ZBL_FAT32_OK)
				return result;

			/* Copies what the range takes of it. */
			part = ZBL_FAT32_SECTOR_SIZE - skew;
			if (part > remaining)
				part = remaining;
			copy_bytes(destination, (const uint8_t *)volume->spare_words + skew, part);
		} else {
			/* Limits the run to the whole sectors wanted and to one read. */
			wanted = remaining / ZBL_FAT32_SECTOR_SIZE;
			if (wanted > ZBL_FAT32_READ_BLOCKS_MAX)
				wanted = ZBL_FAT32_READ_BLOCKS_MAX;

			/* Takes in the clusters that follow directly on the disk. */
			result = extend_run(volume, file, volume->sectors_per_cluster - sector_index, wanted, &count);
			if (result != ZBL_FAT32_OK)
				return result;

			/* Reads the run straight into the caller's buffer. */
			read_error = volume->read(volume->context, volume->first + sector, count, destination);
			if (read_error != 0)
				return ZBL_FAT32_IO;

			/* Counts the bytes the run gave. */
			part = count * ZBL_FAT32_SECTOR_SIZE;
		}

		/* Moves past what was copied. */
		done += part;
	}

	/* Checks, once, where the chain ends when the read reached the file's last cluster. */
	result = check_chain_end(volume, file);
	if (result != ZBL_FAT32_OK)
		return result;

	/* Succeeded: the whole range is in the buffer. */
	return ZBL_FAT32_OK;
}

/*
 * Names a result in a few words, for the message a loader prints.
 */
const char *
zbl_fat32_result_name(
	enum zbl_fat32_result result)
{
	const char *name;

	/* Picks the words for the result. */
	switch (result) {
	case ZBL_FAT32_OK:
		name = "no error";
		break;
	case ZBL_FAT32_INVALID_ARGUMENT:
		name = "invalid argument";
		break;
	case ZBL_FAT32_IO:
		name = "read error";
		break;
	case ZBL_FAT32_BAD_MBR:
		name = "no FAT32 partition in the MBR";
		break;
	case ZBL_FAT32_NOT_FAT32:
		name = "not a FAT32 volume";
		break;
	case ZBL_FAT32_BAD_BPB:
		name = "bad FAT32 boot sector";
		break;
	case ZBL_FAT32_BAD_CHAIN:
		name = "bad cluster chain";
		break;
	case ZBL_FAT32_NOT_FOUND:
		name = "not found";
		break;
	case ZBL_FAT32_WRONG_TYPE:
		name = "file and directory mixed up";
		break;
	case ZBL_FAT32_OUT_OF_RANGE:
		name = "read past the end of the file";
		break;
	case ZBL_FAT32_BAD_GPT:
		name = "no usable GPT";
		break;
	case ZBL_FAT32_NO_PARTITION:
		name = "no FAT32 partition in the GPT";
		break;
	default:
		name = "unknown error";
		break;
	}

	/* Reports the words. */
	return name;
}

/* Reads a little-endian 16-bit value. */
static uint16_t
get16(
	const uint8_t *bytes)
{
	/* Combines the low byte and the high byte. */
	return (uint16_t)((uint16_t)bytes[0] | (uint16_t)((uint16_t)bytes[1] << 8U));
}

/* Reads a little-endian 32-bit value. */
static uint32_t
get32(
	const uint8_t *bytes)
{
	/* Combines the four bytes, low one first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8U) | ((uint32_t)bytes[2] << 16U) | ((uint32_t)bytes[3] << 24U);
}

/* Copies bytes, without the C library a loader does not have. */
static void
copy_bytes(
	uint8_t *destination,
	const uint8_t *source,
	uint32_t length)
{
	uint32_t index;

	/* Copies one byte at a time. */
	for (index = 0U; index < length; index++)
		destination[index] = source[index];
}

/* Reports whether a sector ends with the boot signature. */
static int
signature_present(
	const uint8_t *sector)
{
	/* Refuses a wrong first byte of the signature. */
	if (sector[FAT32_SIGNATURE_OFFSET] != 0x55U)
		return 0;

	/* Refuses a wrong second byte. */
	if (sector[FAT32_SIGNATURE_OFFSET + 1U] != 0xaaU)
		return 0;

	/* Succeeded: the signature is there. */
	return 1;
}

/* Reports whether a number names a cluster of the data area. */
static int
cluster_valid(
	const struct zbl_fat32_volume *volume,
	uint32_t cluster)
{
	/* Numbers below the first cluster are not clusters. */
	if (cluster < FAT32_FIRST_CLUSTER)
		return 0;

	/* The clusters are numbered up to their count plus one. */
	if (cluster > volume->clusters + 1U)
		return 0;

	/* Succeeded: the number names a cluster. */
	return 1;
}

/* Gives the first sector of a valid cluster, from the start of the volume. */
static uint32_t
cluster_sector(
	const struct zbl_fat32_volume *volume,
	uint32_t cluster)
{
	/* The data area begins with cluster 2. */
	return volume->data_start + (cluster - FAT32_FIRST_CLUSTER) * volume->sectors_per_cluster;
}

/* Checks the boot sector and keeps the volume's shape. */
static enum zbl_fat32_result
check_boot_sector(
	struct zbl_fat32_volume *volume,
	const uint8_t *sector,
	uint32_t blocks)
{
	uint64_t data_start;
	uint32_t reserved;
	uint32_t fats;
	uint32_t spc;
	uint32_t total;
	uint32_t fat_sectors;
	uint32_t clusters;
	uint32_t flags;
	uint32_t active;
	uint32_t root;
	uint16_t root_entries;
	uint16_t total_16;
	uint16_t fat_16;
	uint16_t sector_bytes;
	uint16_t version;
	int signed_sector;
	int valid;

	/* Refuses a sector that is no boot sector. */
	signed_sector = signature_present(sector);
	if (!signed_sector)
		return ZBL_FAT32_NOT_FAT32;

	/* A volume of FAT12 or FAT16 fills the fields FAT32 leaves zero. */
	root_entries = get16(sector + BPB_ROOT_ENTRIES);
	total_16 = get16(sector + BPB_TOTAL_SECTORS_16);
	fat_16 = get16(sector + BPB_FAT_SECTORS_16);
	if (root_entries != 0U || total_16 != 0U || fat_16 != 0U)
		return ZBL_FAT32_NOT_FAT32;

	/* Refuses sectors of another size than the disk's blocks. */
	sector_bytes = get16(sector + BPB_BYTES_PER_SECTOR);
	if (sector_bytes != ZBL_FAT32_SECTOR_SIZE)
		return ZBL_FAT32_BAD_BPB;

	/* A cluster is a power of two of sectors, at most 128. */
	spc = sector[BPB_SECTORS_PER_CLUSTER];
	if (spc == 0U || spc > 128U || (spc & (spc - 1U)) != 0U)
		return ZBL_FAT32_BAD_BPB;

	/* The boot sector itself is a reserved sector. */
	reserved = get16(sector + BPB_RESERVED_SECTORS);
	if (reserved == 0U)
		return ZBL_FAT32_BAD_BPB;

	/* A volume holds one FAT or two. */
	fats = sector[BPB_FAT_COUNT];
	if (fats < 1U || fats > 2U)
		return ZBL_FAT32_BAD_BPB;

	/* The volume must fit the partition that holds it. */
	total = get32(sector + BPB_TOTAL_SECTORS_32);
	if (total == 0U || total > blocks)
		return ZBL_FAT32_BAD_BPB;

	/* Only version 0 of the format is known. */
	version = get16(sector + BPB_VERSION);
	if (version != 0U)
		return ZBL_FAT32_BAD_BPB;

	/* The data area follows the reserved sectors and the FATs, inside the volume. */
	fat_sectors = get32(sector + BPB_FAT_SECTORS_32);
	data_start = reserved + (uint64_t)fats * fat_sectors;
	if (data_start >= total)
		return ZBL_FAT32_BAD_BPB;

	/* The count of clusters is what makes a volume FAT32. */
	clusters = (total - (uint32_t)data_start) / spc;
	if (clusters < FAT32_CLUSTERS_MIN)
		return ZBL_FAT32_NOT_FAT32;
	if (clusters > FAT32_CLUSTERS_MAX)
		return ZBL_FAT32_BAD_BPB;

	/* Every cluster needs its entry in one FAT. */
	if (((uint64_t)clusters + FAT32_FIRST_CLUSTER) * 4U > (uint64_t)fat_sectors * ZBL_FAT32_SECTOR_SIZE)
		return ZBL_FAT32_BAD_BPB;

	/* The root directory must start at a cluster of the data area. */
	volume->clusters = clusters;
	root = get32(sector + BPB_ROOT_CLUSTER);
	valid = cluster_valid(volume, root);
	if (!valid)
		return ZBL_FAT32_BAD_BPB;

	/* With mirroring off, only the FAT the flags name is kept up to date. */
	active = 0U;
	flags = get16(sector + BPB_EXTENDED_FLAGS);
	if ((flags & BPB_FLAG_ONE_FAT) != 0U) {
		active = flags & BPB_FLAG_ACTIVE_FAT;
		if (active >= fats)
			return ZBL_FAT32_BAD_BPB;
	}

	/* Keeps the shape of the volume. */
	volume->fat_start = reserved + active * fat_sectors;
	volume->data_start = (uint32_t)data_start;
	volume->sectors_per_cluster = spc;
	volume->root_cluster = root;
	volume->serial = get32(sector + BPB_SERIAL);
	volume->serial_marked = 0U;
	if (sector[BPB_BOOT_SIGNATURE] == BPB_BOOT_SIGNATURE_SERIAL)
		volume->serial_marked = 1U;

	/* Succeeded: the volume has a usable FAT32 shape. */
	return ZBL_FAT32_OK;
}

/* Fills a cache with a sector of the volume, unless it already holds it. */
static enum zbl_fat32_result
load_sector(
	struct zbl_fat32_volume *volume,
	uint32_t sector,
	uint32_t *words,
	uint32_t *cached)
{
	int read_error;

	/* Uses what the cache holds. */
	if (*cached == sector)
		return ZBL_FAT32_OK;

	/* A failed read leaves the cache holding nothing. */
	*cached = 0U;
	read_error = volume->read(volume->context, volume->first + sector, 1U, words);
	if (read_error != 0)
		return ZBL_FAT32_IO;

	/* Records which sector the cache now holds. */
	*cached = sector;

	/* Succeeded: the cache holds the sector. */
	return ZBL_FAT32_OK;
}

/* Reads the FAT entry of a valid cluster: the next one, or a mark. */
static enum zbl_fat32_result
next_cluster(
	struct zbl_fat32_volume *volume,
	uint32_t cluster,
	uint32_t *next)
{
	enum zbl_fat32_result result;
	const uint8_t *bytes;
	uint32_t sector;

	/* Reads the FAT sector that holds the cluster's entry. */
	sector = volume->fat_start + cluster / FAT32_ENTRIES_PER_SECTOR;
	result = load_sector(volume, sector, volume->fat_words, &volume->fat_cached);
	if (result != ZBL_FAT32_OK)
		return result;

	/* Takes the entry's meaningful bits. */
	bytes = (const uint8_t *)volume->fat_words + (cluster % FAT32_ENTRIES_PER_SECTOR) * 4U;
	*next = get32(bytes) & FAT32_ENTRY_MASK;

	/* Succeeded: the entry is read. */
	return ZBL_FAT32_OK;
}

/* Refuses a path with an empty, "." or ".." component, or too long. */
static enum zbl_fat32_result
check_path(
	const char *path)
{
	size_t length;
	size_t position;
	size_t start;
	size_t component;

	/* Measures the path, refusing a long one. */
	length = 0U;
	while (path[length] != '\0') {
		length++;
		if (length > FAT32_PATH_MAX)
			return ZBL_FAT32_INVALID_ARGUMENT;
	}

	/* Steps over the optional leading slash. */
	position = 0U;
	if (path[0] == '/')
		position = 1U;

	/* Checks each component between the slashes. */
	for (;;) {
		/* Finds the end of this component. */
		start = position;
		while (path[position] != '\0' && path[position] != '/')
			position++;

		/* Refuses an empty name, and the names of the directory itself and its parent. */
		component = position - start;
		if (component == 0U)
			return ZBL_FAT32_INVALID_ARGUMENT;
		if (component == 1U && path[start] == '.')
			return ZBL_FAT32_INVALID_ARGUMENT;
		if (component == 2U && path[start] == '.' && path[start + 1U] == '.')
			return ZBL_FAT32_INVALID_ARGUMENT;

		/* Stops after the last component. */
		if (path[position] == '\0')
			break;

		/* Steps over the slash. */
		position++;
	}

	/* Succeeded: the path can be walked. */
	return ZBL_FAT32_OK;
}

/* Finds a name in the directory that starts at a valid cluster. */
static enum zbl_fat32_result
find_entry(
	struct zbl_fat32_volume *volume,
	uint32_t cluster,
	const char *name,
	size_t length,
	struct fat32_entry *entry)
{
	struct zbl_bios_fat_directory_state state;
	enum zbl_fat32_result result;
	const uint8_t *bytes;
	const uint8_t *found;
	uint32_t visited;
	uint32_t limit;
	uint32_t index;
	uint32_t sector;
	uint32_t next;
	int offset;
	int valid;

	/* Starts with no long name under way; a run fills the name itself. */
	state.long_name_length = 0U;
	state.expected_ordinal = 0U;
	state.checksum = 0U;
	state.active = 0U;
	state.length_known = 0U;
	state.invalid = 0U;
	state.reserved = 0U;

	/* Reads the directory's clusters, at most 2 MiB of them. */
	limit = FAT32_DIRECTORY_SECTORS / volume->sectors_per_cluster;
	for (visited = 0U; visited < limit; visited++) {
		/* Searches the cluster's sectors for the name. */
		for (index = 0U; index < volume->sectors_per_cluster; index++) {
			/* Reads the sector. */
			sector = cluster_sector(volume, cluster) + index;
			result = load_sector(volume, sector, volume->spare_words, &volume->spare_cached);
			if (result != ZBL_FAT32_OK)
				return result;

			/* Searches it, carrying a long name over from the sector before. */
			bytes = (const uint8_t *)volume->spare_words;
			offset = zbl_bios_fat_directory_search(&state, bytes, ZBL_FAT32_SECTOR_SIZE, name, length);

			/* The directory's end mark means the name is not there. */
			if (offset == -2)
				return ZBL_FAT32_NOT_FOUND;

			/* Goes on to the next sector. */
			if (offset < 0)
				continue;

			/* Copies out what the entry says. */
			found = bytes + offset;
			entry->attribute = found[DIR_ATTRIBUTE];
			entry->cluster = ((uint32_t)get16(found + DIR_CLUSTER_HIGH) << 16U) | get16(found + DIR_CLUSTER_LOW);
			entry->size = get32(found + DIR_SIZE);

			/* Succeeded: the name is found. */
			return ZBL_FAT32_OK;
		}

		/* Follows the chain to the next cluster. */
		result = next_cluster(volume, cluster, &next);
		if (result != ZBL_FAT32_OK)
			return result;

		/* The end of the chain ends the directory. */
		if (next >= FAT32_END_MARK)
			return ZBL_FAT32_NOT_FOUND;

		/* Refuses a chain that leads outside the data area. */
		valid = cluster_valid(volume, next);
		if (!valid)
			return ZBL_FAT32_BAD_CHAIN;

		cluster = next;
	}

	/* Refuses a directory longer than any directory can be, such as a looping one. */
	return ZBL_FAT32_BAD_CHAIN;
}

/* Moves a file to the cluster at an index of its chain. */
static enum zbl_fat32_result
seek_cluster(
	struct zbl_fat32_volume *volume,
	struct zbl_fat32_file *file,
	uint32_t index)
{
	enum zbl_fat32_result result;
	uint32_t next;
	int valid;

	/* The chain only goes forward, so an earlier index starts over. */
	if (index < file->cluster_index) {
		file->cluster = file->first_cluster;
		file->cluster_index = 0U;
	}

	/* Refuses a file whose chain does not start in the data area. */
	valid = cluster_valid(volume, file->cluster);
	if (!valid)
		return ZBL_FAT32_BAD_CHAIN;

	/* Follows the chain, at most as far as the file's size reaches. */
	while (file->cluster_index < index) {
		/* Reads where the chain goes next. */
		result = next_cluster(volume, file->cluster, &next);
		if (result != ZBL_FAT32_OK)
			return result;

		/* Refuses a chain that ends, or leaves the data area, before the size. */
		valid = cluster_valid(volume, next);
		if (!valid)
			return ZBL_FAT32_BAD_CHAIN;

		/* Steps to that cluster. */
		file->cluster = next;
		file->cluster_index++;
	}

	/* Succeeded: the file is at the cluster. */
	return ZBL_FAT32_OK;
}

/* Counts the sectors that follow each other on the disk from where the file is. */
static enum zbl_fat32_result
extend_run(
	struct zbl_fat32_volume *volume,
	struct zbl_fat32_file *file,
	uint32_t sectors,
	uint32_t wanted,
	uint32_t *count)
{
	enum zbl_fat32_result result;
	uint32_t run;
	uint32_t next;

	/* Takes in the next cluster while it sits right after this one. */
	run = sectors;
	while (run < wanted) {
		/* Reads where the chain goes next. */
		result = next_cluster(volume, file->cluster, &next);
		if (result != ZBL_FAT32_OK)
			return result;

		/*
		 * Anything but the next cluster on the disk ends the run; a bad
		 * link is reported when the read gets to it.
		 */
		if (next != file->cluster + 1U)
			break;

		/* Refuses a number just past the last cluster. */
		if (next > volume->clusters + 1U)
			break;

		/* Steps to that cluster and counts its sectors. */
		file->cluster = next;
		file->cluster_index++;
		run += volume->sectors_per_cluster;
	}

	/* The read stops at what is wanted. */
	if (run > wanted)
		run = wanted;

	/* Gives the caller the count. */
	*count = run;

	/* Succeeded: the run is counted. */
	return ZBL_FAT32_OK;
}

/* Refuses a chain that goes on after the cluster the size ends in. */
static enum zbl_fat32_result
check_chain_end(
	struct zbl_fat32_volume *volume,
	struct zbl_fat32_file *file)
{
	enum zbl_fat32_result result;
	uint32_t last;
	uint32_t next;

	/* Has nothing to check before the last cluster, or after it was checked. */
	last = (file->size - 1U) / (volume->sectors_per_cluster * ZBL_FAT32_SECTOR_SIZE);
	if (file->cluster_index != last || file->end_checked != 0U)
		return ZBL_FAT32_OK;

	/* Reads what follows the last cluster. */
	result = next_cluster(volume, file->cluster, &next);
	if (result != ZBL_FAT32_OK)
		return result;

	/*
	 * Anything but an end mark is a chain longer than the file, or one that
	 * loops back on itself.
	 */
	if (next < FAT32_END_MARK)
		return ZBL_FAT32_BAD_CHAIN;

	/* Remembers that this file's chain ends well. */
	file->end_checked = 1U;

	/* Succeeded: the chain ends where the size says. */
	return ZBL_FAT32_OK;
}
