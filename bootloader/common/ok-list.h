/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the lists of disks and partitions the boot loader's command
 * line shows.  A row is made by its number, so that a list paused at the end
 * of a page goes on from where it stopped with nothing kept but the number.
 */

#ifndef KERN_BOOTLOADER_COMMON_OK_LIST_H
#define KERN_BOOTLOADER_COMMON_OK_LIST_H

#include "bootloader/common/ok-device.h"

/* The room of a row, the NUL included; the screen folds what is wider than it. */
#define ZBL_OK_LIST_ROW_SIZE 161U

/* The lists that are shown of the disks. */
enum zbl_ok_list {
	ZBL_OK_LIST_PROBE = 0,
	ZBL_OK_LIST_PARTITIONS,
	ZBL_OK_LIST_PARTITION,
	ZBL_OK_LIST_SHOW_DISKS,
	ZBL_OK_LIST_ALIASES,
	ZBL_OK_LIST_DEVICES
};

/*
 * Which list is wanted.
 *
 * disk narrows PARTITIONS to one disk, ZBL_OK_DISK_MAX for all; partition is
 * the one PARTITION tells of; marked is the partition of the next start, or
 * ZBL_OK_PARTITION_MAX.
 */
struct zbl_ok_list_request {
	enum zbl_ok_list list;
	unsigned disk;
	unsigned partition;
	unsigned marked;
};

/* Writes one row of a list, from 0; returns 0 after the last one. */
int zbl_ok_list_row(const struct zbl_ok_devices *devices, const struct zbl_ok_list_request *request, unsigned index, char text[ZBL_OK_LIST_ROW_SIZE]);

#endif
