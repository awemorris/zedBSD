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

#include "intel-wifi-internal.h"

#include <stddef.h>
#include <stdint.h>

#define INTEL_WIFI_FIRMWARE_VFS_PATH "/lib/firmware/" INTEL_WIFI_FIRMWARE_PATH
#define INTEL_WIFI_PNVM_VFS_PATH "/lib/firmware/" INTEL_WIFI_PNVM_PATH

/*
 * The pinned firmware image and PNVM file, loaded into memory and parsed.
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
 * files must be zero initialized or own one previous successful load.
 */
int
drv_intel_wifi_firmware_files_load(
	struct intel_wifi_firmware_files *files);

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
