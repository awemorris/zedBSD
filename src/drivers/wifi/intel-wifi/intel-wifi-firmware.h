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
 *
 * api and minor are the first two words of the image's version record (0 for
 * a PNVM file).  iml_length is the length the image's loader record must have
 * and command_count the number of entries of its command-version table,
 * including the zero end mark; 0 means "not checked" (the 8000 and 9000
 * images and PNVM files).  The AX211 image has 13944 and 217.
 */
struct intel_wifi_firmware_image_id {
	const char *path;
	size_t size;
	uint8_t sha256[32];
	uint8_t api;
	uint32_t minor;
	uint32_t iml_length;
	uint16_t command_count;
};

/*
 * The pinned firmware image and, when the adapter uses one, its PNVM file,
 * loaded into memory and parsed.
 *
 * A zero-initialized instance owns nothing; a successful load fills every
 * field, and the release frees both buffers and returns the instance to zero.
 * pnvm_embedded is 1 when pnvm_bytes is a copy of the image's PNVM payload
 * record (type 74) rather than a .pnvm file; the copy is owned and freed like
 * a file's bytes.
 */
struct intel_wifi_firmware_files {
	uint8_t *ucode_bytes;
	size_t ucode_size;
	struct intel_wifi_firmware_manifest ucode_manifest;
	uint8_t *pnvm_bytes;
	size_t pnvm_size;
	struct intel_wifi_pnvm_inventory pnvm_inventory;
	uint8_t pnvm_embedded;
};

/*
 * files must be zero initialized or own one previous successful load.  The
 * device row names the file prefix and the API range of the image and the
 * PNVM file of the adapter.  A row with chooses_variant set is refused with
 * EINVAL (its files come from drv_intel_wifi_firmware_files_load_variant()).
 */
int
drv_intel_wifi_firmware_files_load(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_device *device);

/*
 * Loads, verifies and parses the firmware image of a board variant, and its
 * PNVM.
 *
 * Input: files (must not be NULL) is zero-initialised or owns one previous
 * successful load; variant (must not be NULL) is the board's variant.
 * Output: 0 with files holding the image read from the path of
 * drv_intel_wifi_variant_firmware_name(), its parse, and the PNVM: for
 * INTEL_WIFI_PNVM_FILE the pinned file of drv_intel_wifi_variant_pnvm_name();
 * for INTEL_WIFI_PNVM_EMBEDDED a new buffer holding a copy of the manifest's
 * type-74 payload, with pnvm_embedded = 1.  Both are inspected with
 * drv_intel_wifi_pnvm_inspect_hardware() for the variant's MAC, alternate MAC
 * and radio.  For INTEL_WIFI_PNVM_NONE the image is read, verified and parsed
 * as for the other sources, and no PNVM is read, copied or inspected:
 * pnvm_bytes is NULL, pnvm_size 0 and pnvm_embedded 0.  The files are read
 * into a candidate set first; the caller's set is replaced (and its old
 * buffers freed) only on success and left unchanged on error.
 * Preconditions: called from a context that may sleep (file reads, heap).
 * Errors: EINVAL for NULL arguments, a variant whose names cannot be built, or
 * a pnvm_source other than INTEL_WIFI_PNVM_NONE, INTEL_WIFI_PNVM_FILE and
 * INTEL_WIFI_PNVM_EMBEDDED; ENOENT when a file the table names is missing;
 * EILSEQ for a file that is not pinned (size or SHA-256), a parse failure, a
 * version record, loader length or command count that differs from the pinned
 * image id (drv_intel_wifi_firmware_variant_image()), an embedded payload that
 * is absent or longer than 1 MiB, or a PNVM without a supported hardware
 * record; ENOMEM when a buffer cannot be allocated; the error of a file read
 * otherwise.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/iwl-drv.c (the image
 * request), fw/pnvm.c (iwl_select_pnvm_source, the embedded payload, and no
 * PNVM for the AX210 family with a radio other than GF) and fw/file.h
 * (IWL_UCODE_TLV_PNVM_DATA).
 * Untrusted input: only pinned files are parsed; every record is bounded by
 * the file length and the copy by the 1 MiB limit.
 */
int
drv_intel_wifi_firmware_files_load_variant(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_variant *variant);

/*
 * Finds the pinned image id of a board variant's firmware image.
 *
 * Input: variant (NULL allowed).
 * Output: the table entry whose path is
 * drv_intel_wifi_variant_firmware_name() of the variant, or NULL for a NULL
 * variant, a name that cannot be built, or a path the table does not name.
 * Preconditions: none.  Pure: reads only the static table.
 * Errors: none (NULL is the refusal).
 * Spec: the pinned table of this file.
 * Untrusted input: none.
 */
const struct intel_wifi_firmware_image_id *
drv_intel_wifi_firmware_variant_image(
	const struct intel_wifi_variant *variant);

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
