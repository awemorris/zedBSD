/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the block device identity in src/kern/block/block-identity.c:
 * the partition table's fields survive contents that cannot be identified,
 * and the cached identity follows the physical device's write frontier.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/block-identity-host-test.c -o <out> && <out>
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/blkid.h>

/* Host stubs for the kernel headers block-identity.c includes. */
#define KERN_KERN_DISK_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_MOUNT_H
#define KERN_KERN_PARTITION_H
#define KERN_KERN_SWAP_H
#define KERN_KERN_KCRT_H

#define DISK_PARTITION		0x00000004U
#define DISK_FILE_BACKED	0x00000010U
#define DISK_IDENTITY_TEXT_MAX	64U

#define PARTITION_HAS_LABEL	0x0002U
#define PARTITION_HAS_UUID	0x0004U
#define PARTITION_LABEL_MAX	109U
#define PARTITION_UUID_MAX	64U

#define SWAP_PAGE_SIZE		4096U
#define KERN_SWAP_HEADER_SIZE	64U

struct spinlock {
	int locked;
};

struct partition {
	unsigned p_flags;
	char p_label[PARTITION_LABEL_MAX];
	char p_uuid[PARTITION_UUID_MAX];
};

struct swap_header_info {
	char label[20];
};

struct disk_write_frontier {
	uint64_t writes;
	uint64_t media_epoch;
	int settled;
};

struct disk {
	uint32_t d_flags;
	uint32_t d_block_size;
	uint64_t d_block_count;
	void *d_data;
	struct disk *d_parent;
	struct spinlock d_lock;
	unsigned d_identity_valid;
	int d_identity_content_error;
	uint64_t d_identity_writes;
	uint64_t d_identity_media_epoch;
	uint32_t d_identity_flags;
	char d_identity_type[16];
	char d_identity_uuid[DISK_IDENTITY_TEXT_MAX];
	char d_identity_label[DISK_IDENTITY_TEXT_MAX];
	char d_identity_partuuid[DISK_IDENTITY_TEXT_MAX];
	char d_identity_partlabel[DISK_IDENTITY_TEXT_MAX];

	/* What the fixture's device holds and how often it was probed. */
	int fs_error;
	const char *fs_type;
	const char *fs_uuid;
	int swap;
	int read_error;
	unsigned probes;

	/* The physical device's counts (used on a disk without a parent). */
	uint64_t writes;
	uint64_t completed;
	uint64_t media_epoch;
};

#define kern_malloc(size)	malloc(size)
#define kern_free(pointer)	free(pointer)
#define kern_memset		memset
#define kern_memcpy		memcpy
#define kern_memcmp		memcmp
#define kern_strcpy		strcpy
#define kern_strncmp		strncmp
#define kern_strchr		strchr

static struct disk *fixture_disks[8];
static unsigned fixture_disk_count;

static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	/* Refuses a nested acquisition the kernel's lock would deadlock on. */
	if (lock->locked) {
		fprintf(stderr, "FAIL: nested d_lock\n");
		exit(1);
	}
	lock->locked = 1;

	/* Reports no saved interrupt state. */
	return 0;
}

static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;
	lock->locked = 0;
}

static void
disk_write_frontier_sample(
	struct disk *disk,
	struct disk_write_frontier *frontier)
{
	/* Counts on the physical device, as the kernel's disk_leaf() finds it. */
	while (disk->d_parent != NULL)
		disk = disk->d_parent;
	frontier->writes = disk->writes;
	frontier->media_epoch = disk->media_epoch;
	frontier->settled = disk->completed == disk->writes;
}

static int
disk_read_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data)
{
	(void)count;

	/* Fails the read when the fixture's device does. */
	if (disk->read_error != 0)
		return disk->read_error;

	/* Gives a swap signature in the first block of a swap disk. */
	memset(data, 0, disk->d_block_size);
	if (disk->swap && block == 0)
		memcpy(data, "ZEDSWAP2", 8);

	/* Succeeded. */
	return 0;
}

static int
filesystem_identify(
	struct disk *disk,
	struct block_identity *identity)
{
	disk->probes++;
	memset(identity, 0, sizeof(*identity));

	/* Reports the fixture's probe failure or absence of a filesystem. */
	if (disk->fs_error != 0)
		return disk->fs_error;
	if (disk->fs_type == NULL)
		return EOPNOTSUPP;

	/* Describes the fixture's filesystem. */
	strcpy(identity->type, disk->fs_type);
	identity->flags = KERN_BLKID_TYPE;
	if (disk->fs_uuid != NULL) {
		strcpy(identity->uuid, disk->fs_uuid);
		identity->flags |= KERN_BLKID_UUID;
	}

	/* Succeeded. */
	return 0;
}

static int
swap_header_parse(
	const uint8_t *header,
	uint64_t backing_bytes,
	struct swap_header_info *result)
{
	(void)header;
	(void)backing_bytes;
	memset(result, 0, sizeof(*result));
	return 0;
}

static int
swap_header_uuid_format(
	const struct swap_header_info *header,
	char *output,
	size_t capacity)
{
	(void)header;
	snprintf(output, capacity, "SWAP-UUID");
	return 0;
}

static unsigned
disk_count(void)
{
	return fixture_disk_count;
}

static struct disk *
disk_at(
	unsigned index)
{
	return fixture_disks[index];
}

static void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

static struct disk *
disk_find(
	const char *name)
{
	(void)name;
	return NULL;
}

#include "../src/kern/block/block-identity.c"

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static struct partition table_entry = {
	PARTITION_HAS_UUID | PARTITION_HAS_LABEL,
	"EFI system",
	"5d6c0d8e-1111-4222-8333-944455556666",
};

/* Builds a whole disk and one partition of it. */
static void
make_disks(
	struct disk *whole,
	struct disk *part)
{
	memset(whole, 0, sizeof(*whole));
	whole->d_block_size = 512U;
	whole->d_block_count = 1U << 20;

	memset(part, 0, sizeof(*part));
	part->d_flags = DISK_PARTITION;
	part->d_block_size = 512U;
	part->d_block_count = 1U << 16;
	part->d_data = &table_entry;
	part->d_parent = whole;

	fixture_disks[0] = whole;
	fixture_disks[1] = part;
	fixture_disk_count = 2;
}

/* A stale FAT larger than its partition still gives the table's fields. */
static void
test_content_error_keeps_partition(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	part.fs_error = EINVAL;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(identity.flags == (KERN_BLKID_PARTUUID | KERN_BLKID_PARTLABEL | KERN_BLKID_CONTENT_ERROR));
	CHECK(strcmp(identity.partuuid, table_entry.p_uuid) == 0);
	CHECK(strcmp(identity.partlabel, "EFI system") == 0);
	CHECK(identity.type[0] == '\0');
	CHECK(identity.uuid[0] == '\0');
	CHECK(identity.reserved == 0U);

	/* The same answer comes from the cache. */
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 1U);
	CHECK((identity.flags & KERN_BLKID_CONTENT_ERROR) != 0U);
}

/* A filesystem and a swap header at once are ambiguous contents. */
static void
test_ambiguous_contents(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	part.fs_type = "ufs";
	part.swap = 1;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(identity.flags == (KERN_BLKID_PARTUUID | KERN_BLKID_PARTLABEL | KERN_BLKID_CONTENT_ERROR));

	/* Without table fields, the whole disk reports the ambiguity. */
	whole.fs_type = "ufs";
	whole.swap = 1;
	error = block_identity_get(&whole, &identity);
	CHECK(error == EEXIST);
}

/* A whole disk without table fields reports why its contents are unknown. */
static void
test_whole_disk_error(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	whole.fs_error = EINVAL;
	error = block_identity_get(&whole, &identity);
	CHECK(error == EINVAL);

	/* Nothing at all is ENOENT. */
	whole.fs_error = 0;
	error = block_identity_get(&whole, &identity);
	CHECK(error == ENOENT);
}

/* A failed read is the device's failure, not unknown contents. */
static void
test_read_error(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	part.fs_error = EIO;
	error = block_identity_get(&part, &identity);
	CHECK(error == EIO);
	CHECK(part.d_identity_valid == 0U);
}

/* A write to the device makes every cached identity on it stale. */
static void
test_write_invalidates(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	part.fs_error = EINVAL;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	error = block_identity_get(&whole, &identity);
	CHECK(error == ENOENT);
	CHECK(part.probes == 1U);

	/* mkfs writes the partition; the next query reads the new header. */
	part.fs_error = 0;
	part.fs_type = "ufs";
	part.fs_uuid = "0123456789abcdef";
	whole.writes = 3;
	whole.completed = 3;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 2U);
	CHECK(identity.flags == (KERN_BLKID_TYPE | KERN_BLKID_UUID | KERN_BLKID_PARTUUID | KERN_BLKID_PARTLABEL));
	CHECK(strcmp(identity.type, "ufs") == 0);
	CHECK(strcmp(identity.uuid, "0123456789abcdef") == 0);

	/* Served from the cache until the next write. */
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 2U);

	/* mkswap replaces it. */
	part.fs_type = NULL;
	part.fs_uuid = NULL;
	part.swap = 1;
	whole.writes = 4;
	whole.completed = 4;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(strcmp(identity.type, "swap") == 0);
	CHECK(strcmp(identity.uuid, "SWAP-UUID") == 0);

	/* A new medium does too. */
	part.swap = 0;
	part.fs_type = "vfat";
	whole.media_epoch = 1;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(strcmp(identity.type, "vfat") == 0);
}

/* An identity read while a write was in flight is not cached. */
static void
test_unsettled_not_cached(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	part.fs_type = "ufs";
	whole.writes = 2;
	whole.completed = 1;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 2U);
	CHECK(part.d_identity_valid == 0U);

	/* Once the write completes, the next composition is cached. */
	whole.completed = 2;
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 3U);
}

/* A file-backed disk keeps the identity it had when it was attached. */
static void
test_file_backed_fixed(void)
{
	struct disk whole;
	struct disk part;
	struct block_identity identity;
	int error;

	make_disks(&whole, &part);
	whole.d_flags = DISK_FILE_BACKED;
	part.fs_type = "ufs";
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	whole.writes = 9;
	whole.completed = 8;
	part.fs_type = "vfat";
	error = block_identity_get(&part, &identity);
	CHECK(error == 0);
	CHECK(part.probes == 1U);
	CHECK(strcmp(identity.type, "ufs") == 0);
}

/* Selectors: PARTUUID= finds a partition with unknown contents, UUID= does not. */
static void
test_resolve(void)
{
	struct disk whole;
	struct disk part;
	struct disk *match;
	char selector[96];
	int error;

	make_disks(&whole, &part);
	part.fs_error = EINVAL;
	snprintf(selector, sizeof(selector), "PARTUUID=%s", table_entry.p_uuid);
	error = block_identity_resolve(selector, &match);
	CHECK(error == 0);
	CHECK(match == &part);

	/* The unknown contents stay the first failure of a missing UUID. */
	error = block_identity_resolve("UUID=0123", &match);
	CHECK(error == EINVAL);
	CHECK(match == NULL);
}

/*
 * Runs the block identity host tests.
 */
int
main(void)
{
	test_content_error_keeps_partition();
	test_ambiguous_contents();
	test_whole_disk_error();
	test_read_error();
	test_write_invalidates();
	test_unsettled_not_cached();
	test_file_backed_fixed();
	test_resolve();

	/* Reports the outcome. */
	if (failures != 0) {
		fprintf(stderr, "block-identity-host-test: %d failure(s)\n", failures);
		return 1;
	}
	printf("block-identity-host-test: PASS\n");
	return 0;
}
