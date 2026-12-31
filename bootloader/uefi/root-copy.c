/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search for the copy of the usual configuration on the zedBSD
 * partitions of the boot disk.
 *
 * A copy counts when it passes the loader's parsers and its rootpart= names
 * the partition that holds it, so that a copy carried over from another
 * system is never taken.  Exactly one has to count: with two the loader
 * cannot tell which system is meant.  Nothing is written.
 */

#include "root-copy.h"

/* The path of the copy on a zedBSD partition. */
#define ROOT_COPY_PATH		"/boot/zedbsd.cfg"

/* What the rootpart= of a copy starts with, and the whole value's length. */
#define ROOT_COPY_PREFIX	"PARTUUID="
#define ROOT_COPY_PREFIX_LENGTH	9U
#define ROOT_COPY_VALUE_LENGTH	(ROOT_COPY_PREFIX_LENGTH + ZBL_UEFI_PARTUUID_SIZE - 1U)

/*
 * The copy read last, kept apart from the one found so that a second match
 * does not spoil it; it is too large for the stack.
 */
static struct zbl_config candidate;

static int root_copy_read(struct zbl_ufs_volume *volume, struct zbl_config *config);
static int root_copy_names(const struct zbl_config *config, const char *partuuid);

/*
 * Finds the one partition whose /boot/zedbsd.cfg names that partition as the
 * root.
 *
 * uuid is the boot volume's XXXX-XXXX serial, which the parsers take.  work
 * is page aligned storage for a mount and workspace is room for the check;
 * both are free again after the call.  Returns 1 with the bytes in copy, 0
 * when there is none or more than one.  A partition that does not mount, or
 * whose copy cannot be read, is passed over.  A table that is not whole gives
 * 0, since a second copy could be on a partition that is not in it.
 */
int
zbl_uefi_root_copy_find(
	const struct zbl_uefi_partitions *partitions,
	const char *uuid,
	struct zbl_ufs_work *work,
	struct zbl_config_workspace *workspace,
	struct zbl_config *copy)
{
	struct zbl_uefi_partition_device reader;
	struct zbl_ufs_volume volume;
	struct zbl_config_report report;
	enum zbl_ufs_result mounted;
	unsigned index;
	unsigned found;
	size_t at;
	int held;
	int usable;
	int named;

	/* A disk that could not be read whole may hold a copy nobody saw. */
	if (partitions->incomplete)
		return 0;

	/* Looks at one partition after another through the same work storage. */
	found = 0U;
	for (index = 0U; index < partitions->count; index++) {
		/* A partition that does not mount now holds no copy that is known. */
		mounted = zbl_uefi_partition_mount(partitions->blocks[index], &reader, work, &volume);
		if (mounted != ZBL_UFS_OK)
			continue;

		/* Nor does one without a whole file of the bytes a configuration may have. */
		held = root_copy_read(&volume, &candidate);
		if (!held)
			continue;

		/* The copy has to pass the parsers a usual file passes. */
		usable = zbl_config_check(candidate.text, candidate.size, ZBL_CONFIG_FOR_BOOT, uuid, workspace, &report);
		if (!usable)
			continue;

		/* It has to name the partition it is on. */
		named = root_copy_names(&candidate, partitions->table[index].partuuid);
		if (!named)
			continue;

		/* A second one leaves the choice to a person. */
		found++;
		if (found > 1U)
			return 0;

		/* Keeps the bytes of the first one. */
		copy->size = candidate.size;
		for (at = 0U; at < candidate.size; at++)
			copy->text[at] = candidate.text[at];
	}

	/* Reports whether exactly one was found. */
	return found == 1U;
}

/* Reads a partition's copy whole; returns 0 when there is none that could be. */
static int
root_copy_read(
	struct zbl_ufs_volume *volume,
	struct zbl_config *config)
{
	struct zbl_ufs_file file;
	enum zbl_ufs_result result;

	/* Only a regular file is taken. */
	result = zbl_ufs_lookup(volume, ROOT_COPY_PATH, &file);
	if (result != ZBL_UFS_OK)
		return 0;

	/* An empty or longer file is no configuration. */
	if (file.size == 0U || file.size > sizeof(config->text))
		return 0;

	/* Reads every byte of it. */
	result = zbl_ufs_read(volume, &file, 0U, config->text, (size_t)file.size);
	if (result != ZBL_UFS_OK)
		return 0;

	/* Succeeded: the file's bytes are here. */
	config->size = (size_t)file.size;
	return 1;
}

/* Reports whether rootpart= names the partition with this PARTUUID, whatever the case of its digits. */
static int
root_copy_names(
	const struct zbl_config *config,
	const char *partuuid)
{
	const char *value;
	size_t length;
	size_t at;
	char letter;

	/* The value is PARTUUID= and the whole PARTUUID. */
	length = zbl_config_get(config, "rootpart", 0U, &value);
	if (length != ROOT_COPY_VALUE_LENGTH)
		return 0;
	for (at = 0U; at < ROOT_COPY_PREFIX_LENGTH; at++) {
		if (value[at] != ROOT_COPY_PREFIX[at])
			return 0;
	}

	/* The partition's text is in lower case. */
	for (at = 0U; at < ROOT_COPY_VALUE_LENGTH - ROOT_COPY_PREFIX_LENGTH; at++) {
		letter = value[ROOT_COPY_PREFIX_LENGTH + at];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != partuuid[at])
			return 0;
	}

	/* The copy is this partition's. */
	return 1;
}
