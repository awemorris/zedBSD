/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names the boot loader's command line gives disks and partitions: the
 * paths made from the firmware's device paths, the names a person types, and
 * the words for a partition's kind and a size.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_DEVICE_H
#define KERN_BOOTLOADER_COMMON_OK_DEVICE_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/ok-prompt.h"

/* How many disks and partitions are kept, and the room of their texts, the NUL included. */
#define ZBL_OK_DISK_MAX			16U
#define ZBL_OK_PARTITION_MAX		128U
#define ZBL_OK_PATH_SIZE		81U
#define ZBL_OK_MODEL_SIZE		64U
#define ZBL_OK_UUID_SIZE		37U
#define ZBL_OK_LABEL_SIZE		37U
#define ZBL_OK_SIZE_TEXT_SIZE		16U
#define ZBL_OK_TYPE_TEXT_SIZE		12U

/* The kinds of partition that are named. */
enum zbl_ok_partition_type {
	ZBL_OK_PARTITION_UNKNOWN = 0,
	ZBL_OK_PARTITION_OTHER,
	ZBL_OK_PARTITION_EFI,
	ZBL_OK_PARTITION_ZEDBSD_UFS,
	ZBL_OK_PARTITION_ZEDBSD_SWAP,
	ZBL_OK_PARTITION_BASIC_DATA,
	ZBL_OK_PARTITION_MS_RESERVED,
	ZBL_OK_PARTITION_RECOVERY,
	ZBL_OK_PARTITION_LINUX,
	ZBL_OK_PARTITION_LINUX_SWAP,
	ZBL_OK_PARTITION_FREEBSD,
	ZBL_OK_PARTITION_APFS,
	ZBL_OK_PARTITION_MBR
};

/* Where a disk is: its path, how much of it names the controller, and its place there. */
struct zbl_ok_disk_path {
	char text[ZBL_OK_PATH_SIZE];
	unsigned controller_length;
	uint32_t target;
	uint32_t unit;
};

/* One disk; its partitions are partition_count of the table from partition_first on.  model may be empty. */
struct zbl_ok_disk {
	struct zbl_ok_disk_path path;
	uint64_t size;
	uint32_t block_size;
	int removable;
	int read_only;
	char model[ZBL_OK_MODEL_SIZE];
	unsigned partition_first;
	unsigned partition_count;
};

/* One partition; start and size are in bytes, mbr_type is set for MBR only, and uuid is empty when there is none. */
struct zbl_ok_partition {
	uint64_t start;
	uint64_t size;
	uint32_t number;
	enum zbl_ok_partition_type type;
	uint8_t mbr_type;
	char uuid[ZBL_OK_UUID_SIZE];
	char label[ZBL_OK_LABEL_SIZE];
};

/* The disks, the loader's own one first; cut says that there were more, incomplete that some could not be read. */
struct zbl_ok_devices {
	struct zbl_ok_disk disks[ZBL_OK_DISK_MAX];
	unsigned disk_count;
	struct zbl_ok_partition partitions[ZBL_OK_PARTITION_MAX];
	unsigned partition_count;
	int cut;
	int incomplete;
};

/* What a text named. */
enum zbl_ok_place_result {
	ZBL_OK_PLACE_OK = 0,
	ZBL_OK_PLACE_NOT_A_DEVICE,
	ZBL_OK_PLACE_NO_DISK,
	ZBL_OK_PLACE_NO_PARTITION
};

/* A place that was named: a disk, a partition of the table or ZBL_OK_PARTITION_MAX for none, and a file. */
struct zbl_ok_place {
	unsigned disk;
	unsigned partition;
	struct zbl_ok_text file;
};

/* Writes the path of a disk; returns 0, with an empty text, when it cannot be named. */
int zbl_ok_disk_path_make(const uint8_t *path, size_t size, struct zbl_ok_disk_path *made);

/* Reads a name; the place's disk is set for OK and NO_PARTITION, the rest for OK only. */
enum zbl_ok_place_result zbl_ok_place_read(const struct zbl_ok_devices *devices, const char *text, size_t length, struct zbl_ok_place *place);

/* The kind of a GPT partition from the 16 bytes of its type, and the word for a partition's kind. */
enum zbl_ok_partition_type zbl_ok_partition_type_of(const uint8_t type[16]);
void zbl_ok_partition_type_text(const struct zbl_ok_partition *partition, char text[ZBL_OK_TYPE_TEXT_SIZE]);

/* Writes a size as the lists show it. */
void zbl_ok_size_text(uint64_t size, char text[ZBL_OK_SIZE_TEXT_SIZE]);

#endif
