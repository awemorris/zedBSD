/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private firmware-file contract.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_FIRMWARE_H
#define KERN_DRIVERS_INTEL_WIFI_FIRMWARE_H

#include "intel-wifi-devices.h"
#include "intel-wifi-internal.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The directory firmware files are read from and the directory of the Intel
 * files inside it.  A file's name inside the second directory is built from a
 * device table row.
 */
#define INTEL_WIFI_FIRMWARE_VFS_DIRECTORY "/lib/firmware/"
#define INTEL_WIFI_FIRMWARE_DIRECTORY "intel/iwlwifi/"
#define INTEL_WIFI_FIRMWARE_VFS_PATH INTEL_WIFI_FIRMWARE_VFS_DIRECTORY INTEL_WIFI_FIRMWARE_PATH
#define INTEL_WIFI_PNVM_VFS_PATH INTEL_WIFI_FIRMWARE_VFS_DIRECTORY INTEL_WIFI_PNVM_PATH

/*
 * One firmware or PNVM file the driver accepts, by exact size and digest.
 *
 * The driver reads only files named in its table, and each must match the
 * size and SHA-256 digest the table holds, because the command layouts it
 * speaks were checked against those exact images and no others.  An instance
 * is a constant element of the table and lives as long as the driver.
 */
struct intel_wifi_firmware_image_id {
	const char *path;
	size_t size;
	uint8_t sha256[32];
	uint8_t api;
	uint32_t minor;
};

/*
 * The pinned firmware image and, when the adapter uses one, its PNVM file,
 * loaded into memory and parsed.
 *
 * A zero-initialized instance owns nothing; a successful load fills every
 * field, and the release frees both buffers and returns the instance to zero.
 */
struct intel_wifi_firmware_files {
	uint8_t *ucode_bytes;
	size_t ucode_size;
	struct intel_wifi_firmware_manifest ucode_manifest;
	uint8_t *pnvm_bytes;
	size_t pnvm_size;
	struct intel_wifi_pnvm_inventory pnvm_inventory;
};

/*
 * files must be zero initialized or own one previous successful load.  The
 * device row names the file prefix and the API range of the image and the
 * PNVM file of the adapter.
 */
int
drv_intel_wifi_firmware_files_load(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_device *device);

/*
 * Finds the accepted file of a path relative to the firmware directory, or
 * NULL when the table does not name it.
 */
const struct intel_wifi_firmware_image_id *
drv_intel_wifi_firmware_image_lookup(
	const char *path);

void
drv_intel_wifi_firmware_files_release(
	struct intel_wifi_firmware_files *files);

#ifdef INTEL_WIFI_FIRMWARE_LOADER_HOST_TEST
int
intel_wifi_firmware_loader_host_parse(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_firmware_manifest *manifest);

int
intel_wifi_firmware_loader_host_inspect_pnvm(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_pnvm_inventory *inventory);

int
drv_intel_wifi_firmware_loader_test_sha256(
	const void *data,
	size_t length,
	uint8_t digest[32]);
#endif

#endif
