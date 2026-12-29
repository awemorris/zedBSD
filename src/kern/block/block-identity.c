/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block device filesystem and partition identity.
 *
 * A disk's identity combines the partition table's UUID and label with the
 * type, UUID, and label read from a filesystem or swap header.  The table's
 * fields do not depend on what the partition holds: when its contents
 * cannot be identified (a damaged or partly overwritten header, or both a
 * filesystem and a swap header), the identity still carries them, with
 * KERN_BLKID_CONTENT_ERROR and no content fields.  Selectors of the UUID=,
 * LABEL=, PARTUUID=, and PARTLABEL= forms resolve against it.
 *
 * A composed identity is cached on the disk together with the write
 * frontier of its physical device.  Any write to that device, through any
 * of its disks, moves the frontier and so makes the cache of the whole
 * disk and of every partition on it stale; the next query reads the
 * headers again.  The write path pays nothing for this: it already counts
 * its writes.  A file-backed disk keeps the identity composed when it was
 * attached, because reading it later could re-enter the filesystem that
 * holds its backing file.
 */

#include <kern/block-identity.h>
#include <kern/kmem.h>
#include <kern/mount.h>
#include <kern/partition.h>
#include <kern/swap.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>

static int identity_get(struct disk *disk, struct block_identity *identity, int *content_error);
static int identity_compose(struct disk *disk, struct block_identity *identity, int *content_error);
static int content_error_is_device(int error);
static int identity_fixed(const struct disk *disk);
static int read_bytes(struct disk *disk, uint64_t offset, size_t length, uint8_t *output);
static void partition_identity_fill(struct disk *disk, struct block_identity *identity);
static int swap_identify(struct disk *disk, struct block_identity *identity);
static void identity_merge_filesystem(struct block_identity *identity, const struct block_identity *filesystem);
static int identity_load_cached(struct disk *disk, struct block_identity *identity, int *content_error);
static void identity_store_cached(struct disk *disk, const struct block_identity *identity, int content_error, const struct disk_write_frontier *frontier);
static int equal_fold(const char *left, const char *right);
static const char *identity_field(const struct block_identity *identity, unsigned required);

/*
 * Composes the identity of a disk.
 *
 * Contents that cannot be identified leave the partition table's fields
 * with KERN_BLKID_CONTENT_ERROR; a disk without such fields reports why
 * instead (EEXIST for both a filesystem and a swap header).  A disk with
 * no recognized contents and no partition identity is reported as ENOENT.
 * A failure to read the disk is reported as it is.
 */
int
block_identity_get(
	struct disk *disk,
	struct block_identity *identity)
{
	int content_error;
	int error;

	/* Rejects a missing disk or result. */
	if (disk == NULL || identity == NULL)
		return EINVAL;

	/* Serves the cached identity or composes a new one. */
	error = identity_get(disk, identity, &content_error);
	if (error != 0)
		return error;

	/* Succeeded: the identity is the disk's as of now. */
	return 0;
}

/*
 * Returns the cached identity of a disk without issuing disk I/O.
 *
 * Returns ENOENT when no current cached identity is present.
 */
int
block_identity_get_cached(
	struct disk *disk,
	struct block_identity *identity)
{
	int content_error;
	int cached;

	/* Rejects a missing disk or result. */
	if (disk == NULL || identity == NULL)
		return EINVAL;

	/* Serves only an identity composed since the device was last written. */
	cached = identity_load_cached(disk, identity, &content_error);
	if (!cached)
		return ENOENT;

	/* Rejects a cached record that carries no usable identity fields. */
	if (identity->flags == 0U) {
		if (content_error != 0)
			return content_error;
		return ENOENT;
	}

	/* Succeeded: the cached identity is current. */
	return 0;
}

/*
 * Resolves a device selector to a referenced disk.
 *
 * A plain name looks up the disk directly.  A UUID=, LABEL=, PARTUUID=, or
 * PARTLABEL= selector scans every disk and must match exactly one.
 *
 * ENOENT means that no disk has the selector, and the boot may go on without
 * such a disk; a disk that could not be read or identified while the
 * selector was looked for is therefore reported by its own error instead.
 */
int
block_identity_resolve(
	const char *selector,
	struct disk **result)
{
	struct block_identity identity;
	struct disk *disks[DISK_MAX];
	struct disk *match;
	struct disk *candidate;
	const char *value;
	unsigned required;
	unsigned count;
	unsigned i;
	unsigned j;
	int first_error;
	int content_error;
	int error;

	match = NULL;
	first_error = 0;

	/* Rejects a missing selector or result. */
	if (selector == NULL || result == NULL)
		return EINVAL;

	*result = NULL;

	/* A plain device name is looked up directly. */
	if (kern_strncmp(selector, "/dev/", 5U) == 0)
		selector += 5U;
	if (kern_strchr(selector, '=') == NULL) {
		match = disk_find(selector);
		if (match == NULL)
			return ENOENT;
		*result = match;
		return 0;
	}

	/* Splits an identity selector into the field and the value. */
	if (kern_strncmp(selector, "UUID=", 5U) == 0) {
		required = KERN_BLKID_UUID;
		value = selector + 5U;
	} else if (kern_strncmp(selector, "LABEL=", 6U) == 0) {
		required = KERN_BLKID_LABEL;
		value = selector + 6U;
	} else if (kern_strncmp(selector, "PARTUUID=", 9U) == 0) {
		required = KERN_BLKID_PARTUUID;
		value = selector + 9U;
	} else if (kern_strncmp(selector, "PARTLABEL=", 10U) == 0) {
		required = KERN_BLKID_PARTLABEL;
		value = selector + 10U;
	} else {
		return EINVAL;
	}

	if (*value == '\0')
		return EINVAL;

	/*
	 * Takes a single-lock snapshot of every live disk before any I/O so
	 * that a disk detached mid-scan cannot shift later entries past the
	 * walk.  The registry holds at most DISK_MAX disks, so every live
	 * disk fits.
	 */
	count = disk_snapshot(disks, DISK_MAX);
	for (i = 0; i < count; i++) {
		candidate = disks[i];

		/* A partition field needs no header read. */
		content_error = 0;
		if (required == KERN_BLKID_PARTUUID ||
		    required == KERN_BLKID_PARTLABEL) {
			kern_memset(&identity, 0, sizeof(identity));
			partition_identity_fill(candidate, &identity);
			if (identity.flags != 0U)
				error = 0;
			else
				error = ENOENT;
		} else {
			error = identity_get(candidate, &identity, &content_error);
		}

		/*
		 * Remembers the first real failure and moves on.  Contents
		 * that could not be identified count as the failure that
		 * identifying them gave, though the partition's fields do not
		 * match a filesystem selector.
		 */
		if (error == 0 && content_error != 0)
			error = content_error;
		if (error != 0) {
			if (first_error == 0 &&
			    error != ENOENT &&
			    error != EOPNOTSUPP)
				first_error = error;
			disk_release(candidate);
			continue;
		}

		/* Keeps a match, refusing a second one. */
		if ((identity.flags & required) != 0U &&
		    equal_fold(identity_field(&identity, required), value)) {
			if (match != NULL) {
				disk_release(candidate);
				disk_release(match);
				for (j = i + 1U; j < count; j++)
					disk_release(disks[j]);
				return EEXIST;
			}

			match = candidate;
		} else {
			disk_release(candidate);
		}
	}

	/* Without a match, reports the first failure or a missing disk. */
	if (match == NULL) {
		if (first_error != 0)
			return first_error;
		return ENOENT;
	}

	*result = match;

	/* Reports the matched disk. */
	return 0;
}

/*
 * Serves the cached identity of a disk, or composes and caches a new one.
 *
 * *content_error is 0, or why the contents could not be identified.
 */
static int
identity_get(
	struct disk *disk,
	struct block_identity *identity,
	int *content_error)
{
	struct disk_write_frontier frontier;
	int cached;
	int fixed;
	int error;

	/* Serves an identity composed since the device was last written. */
	cached = identity_load_cached(disk, identity, content_error);
	if (cached)
		return 0;

	/* Samples the write frontier before any header is read. */
	disk_write_frontier_sample(disk, &frontier);

	/* Reads the headers and composes the identity. */
	error = identity_compose(disk, identity, content_error);
	if (error != 0)
		return error;

	/*
	 * Caches it unless a write was in flight while the headers were
	 * read: such a write could land after the read and leave the
	 * frontier where it was sampled.  A write admitted later moves the
	 * frontier past the recorded one.  A disk whose identity is fixed
	 * caches what it has.
	 */
	fixed = identity_fixed(disk);
	if (frontier.settled || fixed)
		identity_store_cached(disk, identity, *content_error, &frontier);

	/* Succeeded: the identity is the disk's as of the sample. */
	return 0;
}

/* Composes a disk's identity from its partition record and its headers. */
static int
identity_compose(
	struct disk *disk,
	struct block_identity *identity,
	int *content_error)
{
	struct block_identity filesystem;
	struct block_identity swap;
	int filesystem_error;
	int swap_error;
	int error;
	int device;

	*content_error = 0;

	/* Starts from the partition identity. */
	kern_memset(identity, 0, sizeof(*identity));
	partition_identity_fill(disk, identity);

	/* Probes for a filesystem and for a swap header. */
	kern_memset(&filesystem, 0, sizeof(filesystem));
	kern_memset(&swap, 0, sizeof(swap));
	filesystem_error = filesystem_identify(disk, &filesystem);
	swap_error = swap_identify(disk, &swap);

	/* Merges whichever was found, or notes why the contents are unknown. */
	error = 0;
	if (filesystem_error == 0 && swap_error == 0) {
		/* Both headers at once make the contents ambiguous. */
		error = EEXIST;
	} else if (filesystem_error == 0) {
		identity_merge_filesystem(identity, &filesystem);
	} else if (swap_error == 0) {
		identity_merge_filesystem(identity, &swap);
	} else if (filesystem_error != EOPNOTSUPP) {
		error = filesystem_error;
	} else if (swap_error != EOPNOTSUPP) {
		error = swap_error;
	}

	/* A disk that could not be read reports that, not its table's fields. */
	device = content_error_is_device(error);
	if (device)
		return error;

	/*
	 * Contents that cannot be identified do not hide the partition
	 * table's fields; without them the disk has nothing to report.
	 */
	if (error != 0) {
		if (identity->flags == 0U)
			return error;
		*content_error = error;
		identity->flags |= KERN_BLKID_CONTENT_ERROR;
	}

	/* Refuses a disk with neither contents nor a partition identity. */
	if (identity->flags == 0U)
		return ENOENT;

	/* Succeeded: the identity is composed. */
	return 0;
}

/*
 * Tells whether a probe failed to read the disk rather than to make sense
 * of what it read.  Such a failure says nothing about the contents.
 */
static int
content_error_is_device(
	int error)
{
	/* Picks out the errors of the device and of the kernel's resources. */
	switch (error) {
	case EIO:
	case ENOMEM:
	case ENXIO:
	case ESTALE:
	case EINTR:
	case EAGAIN:
	case EBUSY:
		return 1;
	default:
		break;
	}

	/* Anything else is about the contents, or is no failure at all. */
	return 0;
}

/*
 * Tells whether a disk keeps the identity composed when it was attached.
 *
 * A file-backed disk's contents change through its backing file, which
 * the write frontier does not see, and reading them again could re-enter
 * the filesystem that holds that file.
 */
static int
identity_fixed(
	const struct disk *disk)
{
	/* Looks for a file-backed disk among the disk and its parents. */
	while (disk != NULL) {
		if ((disk->d_flags & DISK_FILE_BACKED) != 0U)
			return 1;
		disk = disk->d_parent;
	}

	/* The disk's identity follows its physical device's writes. */
	return 0;
}

/* Reads bytes from a disk at any byte offset, bypassing the buffer cache. */
static int
read_bytes(
	struct disk *disk,
	uint64_t offset,
	size_t length,
	uint8_t *output)
{
	uint8_t *block;
	uint64_t bytes;
	size_t block_size;
	size_t within;
	size_t amount;
	int error;

	error = 0;

	/* Rejects a missing operand or a disk whose size overflows. */
	if (disk == NULL ||
	    output == NULL ||
	    disk->d_block_size == 0U ||
	    disk->d_block_count > UINT64_MAX / disk->d_block_size)
		return EINVAL;

	/* Rejects a range past the end of the disk. */
	block_size = disk->d_block_size;
	bytes = disk->d_block_count * disk->d_block_size;
	if (offset > bytes || length > bytes - offset)
		return EIO;

	/* Reads one block at a time through a bounce buffer. */
	block = kern_malloc(block_size);
	if (block == NULL)
		return ENOMEM;
	while (length != 0U) {
		within = (size_t)(offset % block_size);
		amount = block_size - within;
		if (amount > length)
			amount = length;

		/*
		 * Identity reads bypass bufcache.  A loop disk may be backed
		 * by a file on the disk whose identity is being composed.
		 */
		if (disk_read_direct(disk, offset / block_size, 1U, block) != 0) {
			error = EIO;
			break;
		}

		/* Copies the overlapping bytes and advances the cursor. */
		kern_memcpy(output, block + within, amount);
		output += amount;
		offset += amount;
		length -= amount;
	}

	kern_free(block);

	/* Reports why the read failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Copies the partition table's UUID and label into an identity. */
static void
partition_identity_fill(
	struct disk *disk,
	struct block_identity *identity)
{
	const struct partition *part;

	/* Uses the immutable record pinned by the referenced partition disk. */
	part = disk->d_data;
	if ((disk->d_flags & DISK_PARTITION) == 0U || part == NULL)
		return;

	/* Copies the UUID without traversing tables another disk may reload. */
	if ((part->p_flags & PARTITION_HAS_UUID) != 0U) {
		kern_memcpy(identity->partuuid, part->p_uuid, sizeof(identity->partuuid));
		identity->partuuid[sizeof(identity->partuuid) - 1U] = '\0';
		identity->flags |= KERN_BLKID_PARTUUID;
	}

	/* Copies the label supplied by the same pinned record. */
	if ((part->p_flags & PARTITION_HAS_LABEL) != 0U) {
		kern_memcpy(identity->partlabel, part->p_label, sizeof(identity->partlabel));
		identity->partlabel[sizeof(identity->partlabel) - 1U] = '\0';
		identity->flags |= KERN_BLKID_PARTLABEL;
	}
}

/* Identifies a disk that carries a swap header. */
static int
swap_identify(
	struct disk *disk,
	struct block_identity *identity)
{
	uint8_t header[KERN_SWAP_HEADER_SIZE];
	struct swap_header_info info;
	uint64_t bytes;
	int error;

	/* Rejects a missing disk or result. */
	if (disk == NULL || identity == NULL)
		return EINVAL;

	/* A disk too small or oddly sized for swap cannot carry a header. */
	if (disk->d_block_size == 0U ||
	    disk->d_block_count > UINT64_MAX / disk->d_block_size)
		return EOPNOTSUPP;
	bytes = disk->d_block_count * disk->d_block_size;
	if (bytes < SWAP_PAGE_SIZE * 2ULL ||
	    bytes % SWAP_PAGE_SIZE != 0U ||
	    bytes < sizeof(header))
		return EOPNOTSUPP;

	/* Reads and recognizes the header. */
	error = read_bytes(disk, 0U, sizeof(header), header);
	if (error != 0)
		return error;
	if (kern_memcmp(header, "ZEDSWAP1", 8U) != 0 &&
	    kern_memcmp(header, "ZEDSWAP2", 8U) != 0)
		return EOPNOTSUPP;
	error = swap_header_parse(header, bytes, &info);
	if (error != 0)
		return error;

	/* Describes the swap area by type, UUID, and label. */
	kern_memset(identity, 0, sizeof(*identity));
	kern_strcpy(identity->type, "swap");
	identity->flags = KERN_BLKID_TYPE;
	if (swap_header_uuid_format(&info, identity->uuid, sizeof(identity->uuid)) == 0)
		identity->flags |= KERN_BLKID_UUID;
	if (info.label[0] != '\0') {
		kern_strcpy(identity->label, info.label);
		identity->flags |= KERN_BLKID_LABEL;
	}

	/* Reports the swap identity. */
	return 0;
}

/* Merges the type, UUID, and label of a filesystem identity. */
static void
identity_merge_filesystem(
	struct block_identity *identity,
	const struct block_identity *filesystem)
{
	/* Copies each field the filesystem provides. */
	if ((filesystem->flags & KERN_BLKID_TYPE) != 0U) {
		kern_memcpy(identity->type, filesystem->type, sizeof(identity->type));
		identity->flags |= KERN_BLKID_TYPE;
	}

	if ((filesystem->flags & KERN_BLKID_UUID) != 0U) {
		kern_memcpy(identity->uuid, filesystem->uuid, sizeof(identity->uuid));
		identity->flags |= KERN_BLKID_UUID;
	}

	if ((filesystem->flags & KERN_BLKID_LABEL) != 0U) {
		kern_memcpy(identity->label, filesystem->label, sizeof(identity->label));
		identity->flags |= KERN_BLKID_LABEL;
	}
}

/*
 * Loads the identity cached on a disk while it is current.
 *
 * Returns 1 with the identity and its content error, or 0 when the cache
 * is empty or the physical device has been written since it was filled.
 */
static int
identity_load_cached(
	struct disk *disk,
	struct block_identity *identity,
	int *content_error)
{
	struct disk_write_frontier frontier;
	unsigned long irq;
	int fixed;
	int current;

	/* Samples the frontier the cache is compared with. */
	fixed = identity_fixed(disk);
	disk_write_frontier_sample(disk, &frontier);

	/* Copies the cache out when it was filled at this frontier. */
	irq = spin_lock_irqsave(&disk->d_lock);

	current = 0;
	if (disk->d_identity_valid != 0U &&
	    (fixed ||
	     (disk->d_identity_writes == frontier.writes &&
	      disk->d_identity_media_epoch == frontier.media_epoch)))
		current = 1;
	if (current) {
		kern_memset(identity, 0, sizeof(*identity));
		identity->flags = disk->d_identity_flags;
		kern_memcpy(identity->type, disk->d_identity_type, sizeof(identity->type));
		kern_memcpy(identity->uuid, disk->d_identity_uuid, sizeof(identity->uuid));
		kern_memcpy(identity->label, disk->d_identity_label, sizeof(identity->label));
		kern_memcpy(identity->partuuid, disk->d_identity_partuuid, sizeof(identity->partuuid));
		kern_memcpy(identity->partlabel, disk->d_identity_partlabel, sizeof(identity->partlabel));
		*content_error = disk->d_identity_content_error;
	}

	spin_unlock_irqrestore(&disk->d_lock, irq);

	/* Reports whether the cache served the identity. */
	return current;
}

/* Caches an identity on a disk with the frontier it was composed at. */
static void
identity_store_cached(
	struct disk *disk,
	const struct block_identity *identity,
	int content_error,
	const struct disk_write_frontier *frontier)
{
	unsigned long irq;

	/* Replaces the cache as one record, so a reader never sees half of it. */
	irq = spin_lock_irqsave(&disk->d_lock);

	disk->d_identity_flags = identity->flags;
	kern_memcpy(disk->d_identity_type, identity->type, sizeof(disk->d_identity_type));
	kern_memcpy(disk->d_identity_uuid, identity->uuid, sizeof(disk->d_identity_uuid));
	kern_memcpy(disk->d_identity_label, identity->label, sizeof(disk->d_identity_label));
	kern_memcpy(disk->d_identity_partuuid, identity->partuuid, sizeof(disk->d_identity_partuuid));
	kern_memcpy(disk->d_identity_partlabel, identity->partlabel, sizeof(disk->d_identity_partlabel));
	disk->d_identity_content_error = content_error;
	disk->d_identity_writes = frontier->writes;
	disk->d_identity_media_epoch = frontier->media_epoch;
	disk->d_identity_valid = 1U;

	spin_unlock_irqrestore(&disk->d_lock, irq);
}

/* Compares two strings ignoring ASCII case. */
static int
equal_fold(
	const char *left,
	const char *right)
{
	char a;
	char b;

	/* Compares byte by byte in upper case until a difference or the end. */
	for (;;) {
		a = *left++;
		b = *right++;
		if (a >= 'a' && a <= 'z')
			a = (char)(a - 'a' + 'A');
		if (b >= 'a' && b <= 'z')
			b = (char)(b - 'a' + 'A');
		if (a != b)
			return 0;
		if (a == '\0')
			return 1;
	}
}

/* Selects the identity field a selector kind compares against. */
static const char *
identity_field(
	const struct block_identity *identity,
	unsigned required)
{
	/* Maps each selector kind onto its field. */
	if (required == KERN_BLKID_UUID)
		return identity->uuid;
	if (required == KERN_BLKID_LABEL)
		return identity->label;
	if (required == KERN_BLKID_PARTUUID)
		return identity->partuuid;

	/* The remaining kind is the partition label. */
	return identity->partlabel;
}
