/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names of the boot configuration's files and of the variable that
 * marks a trial boot, shared by the loader and the system that starts from
 * it.
 */

#ifndef KERN_BOOTLOADER_COMMON_BOOT_FILES_H
#define KERN_BOOTLOADER_COMMON_BOOT_FILES_H

/* The names at the top of the volume that holds the configuration. */
#define ZBL_BOOT_NAME_ZEDBSD "zedbsd.cfg"
#define ZBL_BOOT_NAME_BACKUP "zedbsd.bak"
#define ZBL_BOOT_NAME_TRIAL "zedtry.cfg"
#define ZBL_BOOT_NAME_MARK "zedtry.ok"

/* An unusable zedbsd.cfg a save replaced; the system keeps it for a person, and the loader never reads it. */
#define ZBL_BOOT_NAME_BROKEN "zedbsd.bad"

/*
 * The firmware variable that says this boot tries zedtry.cfg: eight bytes,
 * the hash of the file, little endian.  It is gone at a power cycle.
 */
#define ZBL_BOOT_TRY_VARIABLE "ZedbsdBootTry"
#define ZBL_BOOT_TRY_SPACE "7a656442-5344-4b65-726e-656c30310001"
#define ZBL_BOOT_TRY_SIZE 8U

#endif
