/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block device table query for /dev/system.
 *
 * Exposes disk and partition geometry, transport kind, and cached identity
 * to all callers without issuing disk I/O or opening 0600 block nodes.
 */

#include <kern/block-identity.h>
#include <kern/disk.h>
#include <kern/kcrt.h>
#include <uapi/blkid.h>
#include <uapi/block.h>
#include <uapi/errno.h>
#include <uapi/system.h>

static uint32_t block_table_transport(const struct disk *disk);
static int block_table_request_valid(const struct system_block_info *request);

/*
 * Describes the live disk or partition at request->index.
 *
 * Walks the registry under the disk registry lock, takes a reference, and
 * releases the lock before sampling geometry and cached identity.
 */
int
block_table_describe(
	const struct system_block_info *request,
	struct system_block_info *response)
{
	struct disk *disk;
	struct kern_block_info info;
	struct block_identity identity;
	uint32_t generation;
	uint32_t transport;
	int identity_error;
	int error;

	/* Rejects missing request or output storage. */
	if (request == NULL || response == NULL)
		return EINVAL;

	/* Validates the caller's version, size, and reserved fields. */
	error = block_table_request_valid(request);
	if (error != 0)
		return error;

	/* Zeroes the output before filling so unused bytes stay zero. */
	kern_memset(response, 0, sizeof(*response));

	/* Walks the live list under the registry lock and retains the entry. */
	generation = 0U;
	disk = disk_at_generation(request->index, &generation);
	if (disk == NULL)
		return ENOENT;

	/* Reads the device geometry through the standard block info helper. */
	kern_memset(&info, 0, sizeof(info));
	info.version = KERN_BLOCK_VERSION;
	info.struct_size = sizeof(info);
	error = disk_block_info(disk, &info);
	if (error != 0) {
		disk_release(disk);
		kern_memset(response, 0, sizeof(*response));
		return error;
	}

	/* Samples the transport kind and any current cached identity without disk I/O. */
	transport = block_table_transport(disk);
	kern_memset(&identity, 0, sizeof(identity));
	identity_error = block_identity_get_cached(disk, &identity);

	/* Drops the registry reference once all fields have been sampled. */
	disk_release(disk);

	/* Fills the versioned response record. */
	response->index = request->index;
	response->version = KERN_SYSTEM_BLOCK_VERSION;
	response->struct_size = sizeof(*response);
	response->transport = transport;
	response->info = info;
	if (identity_error == 0) {
		response->identity = identity;
		response->identity_known = 1U;
	}
	response->generation = generation;

	/* Succeeded: the block device entry is described. */
	return 0;
}

/* Finds the transport kind on the disk itself or its ancestor chain. */
static uint32_t
block_table_transport(
	const struct disk *disk)
{
	unsigned depth;

	/* Walks up through parent disks until a transport kind is found. */
	for (depth = 0U; disk != NULL && depth < DISK_MAX; depth++) {
		if (disk->d_stats_kind != 0U)
			return disk->d_stats_kind;
		disk = disk->d_parent;
	}

	/* Reports no transport when neither the disk nor its parents have one. */
	return 0U;
}

/* Validates the caller's versioned query header. */
static int
block_table_request_valid(
	const struct system_block_info *request)
{
	unsigned i;

	/* Checks the version and structure size against the current ABI. */
	if (request->version != KERN_SYSTEM_BLOCK_VERSION ||
	    request->struct_size != sizeof(*request))
		return EINVAL;

	/* Rejects nonzero reserved words so future inputs stay backwards-compatible. */
	for (i = 0U; i < 4U; i++) {
		if (request->reserved[i] != 0U)
			return EINVAL;
	}

	/* Succeeded: the query header is valid. */
	return 0;
}
