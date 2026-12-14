/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi exact firmware-file loader.
 */

#include "intel-wifi-firmware.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>

#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/vfs.h"

/*
 * The running state of one SHA-256 computation.
 *
 * Procedure referenced: FIPS 180-4, 6.2 (the SHA-256 hash computation).
 */
struct iwifi_sha256_context {
	uint32_t state[8];
	uint64_t length;
	uint8_t block[64];
	size_t used;
};

/*
 * The 64 round constants of SHA-256.
 *
 * The loader hashes each firmware file before it parses it.
 *
 * Values referenced: FIPS 180-4, 4.2.2 (the first 32 bits of the fractional
 * parts of the cube roots of the first 64 primes).
 */
static const uint32_t iwifi_sha256_constants[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
	0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
	0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
	0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
	0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
	0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
	0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
	0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
	0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
	0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

/*
 * The files the driver accepts.
 *
 * The digests were measured by zedBSD on the files; a file with another path,
 * size or digest is not loaded.  The table holds the firmware image and the
 * PNVM file of the AX211, the split images of the 8265, the 9260 and the
 * 9560, and the images (and the Ma PNVM file) of the board variants.  The PNVM
 * file carries no API of its own, so its API and minor words are zero.
 *
 * Values referenced: linux-firmware 20260410 (commit
 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
 * intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode,
 * intel/iwlwifi/iwlwifi-so-a0-gf-a0.pnvm,
 * intel/iwlwifi/iwlwifi-8265-36.ucode,
 * intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode and
 * intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode (sizes and digests measured
 * by zedBSD; API and minor words read from the version record, type 36).
 * The loader length (13944 bytes, the loader record) and the command count
 * (217 entries with the end mark, the command-version record) of the AX211
 * image were read from the same file; the other entries are not checked
 * there (0).
 */
static const struct intel_wifi_firmware_image_id iwifi_firmware_images[] = {
	{
		INTEL_WIFI_FIRMWARE_PATH,
		INTEL_WIFI_FIRMWARE_SIZE,
		{
			0xc5U, 0x69U, 0xc4U, 0xb0U, 0xffU, 0xe2U, 0x05U, 0x4aU,
			0x1cU, 0xedU, 0xd5U, 0xafU, 0xfcU, 0xcfU, 0xf2U, 0xdaU,
			0x85U, 0x15U, 0x32U, 0x5eU, 0xebU, 0x23U, 0xf7U, 0x88U,
			0xc7U, 0xabU, 0xe9U, 0x46U, 0x3dU, 0x1aU, 0x15U, 0x14U},
		INTEL_WIFI_FIRMWARE_API,
		INTEL_WIFI_FIRMWARE_MINOR,
		13944U,
		217U
	},
	{
		INTEL_WIFI_PNVM_PATH,
		INTEL_WIFI_PNVM_FILE_SIZE,
		{
			0xefU, 0xa9U, 0x72U, 0x6dU, 0x4aU, 0x9dU, 0x44U, 0xb8U,
			0x3fU, 0xc9U, 0xa1U, 0x4cU, 0xedU, 0xcfU, 0x30U, 0x6aU,
			0x4eU, 0x43U, 0x9eU, 0x9dU, 0xe9U, 0x19U, 0x80U, 0x2eU,
			0xb9U, 0xe9U, 0x2dU, 0xf4U, 0xecU, 0x03U, 0x2bU, 0x2aU},
		0U,
		0U,
		0U,
		0U
	},
	{
		"intel/iwlwifi/iwlwifi-8265-36.ucode",
		2432528U,
		{
			0x13U, 0x36U, 0xafU, 0xcdU, 0x02U, 0x8eU, 0xd0U, 0x94U,
			0xd1U, 0xfeU, 0x33U, 0x89U, 0x3cU, 0x84U, 0xc2U, 0x73U,
			0xbbU, 0x57U, 0x11U, 0xbeU, 0x52U, 0x97U, 0x00U, 0x40U,
			0x34U, 0x4aU, 0x75U, 0xa1U, 0x2fU, 0x27U, 0x6dU, 0x56U},
		36U,
		0xc8e8e144U,
		0U,
		0U
	},
	{
		"intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode",
		1490508U,
		{
			0x05U, 0xf4U, 0xc1U, 0x25U, 0x14U, 0xfdU, 0xdfU, 0xd5U,
			0x6fU, 0xeaU, 0x66U, 0x0bU, 0x3dU, 0x2eU, 0xb6U, 0xb6U,
			0xe6U, 0xf4U, 0xa8U, 0x7aU, 0x32U, 0x4dU, 0x5dU, 0x40U,
			0x46U, 0x40U, 0x50U, 0x31U, 0x2dU, 0xdcU, 0xa9U, 0x11U},
		46U,
		0x7e3e4b69U,
		0U,
		0U
	},
	{
		"intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode",
		1519568U,
		{
			0x9aU, 0x0cU, 0x5dU, 0x93U, 0x86U, 0x46U, 0x94U, 0x2fU,
			0x97U, 0x98U, 0xe6U, 0x21U, 0x25U, 0x79U, 0xc2U, 0x57U,
			0x71U, 0xe4U, 0xbbU, 0x44U, 0x30U, 0x1cU, 0xd4U, 0x09U,
			0xb8U, 0x2aU, 0xbeU, 0x36U, 0x1cU, 0xa2U, 0xc3U, 0xe0U},
		46U,
		0x7e3e4b69U,
		0U,
		0U
	},
	/*
	 * The Ma image and PNVM file (board variant V1).
	 *
	 * Value referenced: linux-firmware 20260410 (commit
	 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
	 * intel/iwlwifi/iwlwifi-ma-b0-gf-a0-89.ucode and
	 * intel/iwlwifi/iwlwifi-ma-b0-gf-a0.pnvm (sizes and digests measured by
	 * zedBSD; API and minor words read from the version record).  The
	 * loader length and the command count were read from the same file.
	 */
	{
		"intel/iwlwifi/iwlwifi-ma-b0-gf-a0-89.ucode",
		1752712U,
		{
			0x99U, 0x84U, 0xb5U, 0x50U, 0xd7U, 0x8eU, 0xdeU, 0x69U,
			0x14U, 0x33U, 0xf6U, 0xdeU, 0x9dU, 0x19U, 0xc1U, 0x6cU,
			0xbfU, 0x85U, 0xe1U, 0xe2U, 0x80U, 0x6eU, 0xf4U, 0x29U,
			0x04U, 0xe7U, 0x90U, 0x85U, 0x3dU, 0x2aU, 0x42U, 0x27U},
		89U,
		0x735b75a4U,
		13944U,
		217U
	},
	{
		"intel/iwlwifi/iwlwifi-ma-b0-gf-a0.pnvm",
		55096U,
		{
			0x06U, 0x7fU, 0x24U, 0xf8U, 0xd6U, 0x01U, 0xe4U, 0xf0U,
			0x23U, 0x8dU, 0x53U, 0xb2U, 0xa7U, 0x69U, 0xf5U, 0xbdU,
			0x58U, 0xaaU, 0x26U, 0x19U, 0xc7U, 0x80U, 0xa3U, 0x34U,
			0xd9U, 0xdaU, 0x83U, 0xb5U, 0x14U, 0xdcU, 0x61U, 0x99U},
		0U,
		0U,
		0U,
		0U
	},
	/*
	 * The images of the Bz, Gl, Sc and Sc2 board variants (V2 to V9).
	 *
	 * Value referenced: linux-firmware 20261124 (commit
	 * c46910a4cbd8332ac45205424c5383dfbcb99ac5) intel/iwlwifi/ of each file
	 * named below (sizes and digests measured by zedBSD; API or core
	 * number and minor words read from the version record; the loader
	 * length and the command count read from the same file).
	 */
	{
		"intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode",
		2164040U,
		{
			0x75U, 0x11U, 0x7eU, 0x1bU, 0xc7U, 0x13U, 0x9eU, 0x1aU,
			0xaeU, 0x3aU, 0xffU, 0x8aU, 0xf2U, 0x4aU, 0x11U, 0x18U,
			0xadU, 0x3fU, 0x28U, 0x6eU, 0x94U, 0x73U, 0xb5U, 0x47U,
			0xbeU, 0xdfU, 0xdeU, 0x29U, 0x86U, 0x80U, 0x44U, 0xd1U},
		107U,
		0x15d0f7d3U,
		13944U,
		242U
	},
	{
		"intel/iwlwifi/iwlwifi-bz-b0-wh-b0-c107.ucode",
		2032316U,
		{
			0xf3U, 0x49U, 0x2aU, 0xa5U, 0xceU, 0xabU, 0x8dU, 0x5eU,
			0x5eU, 0xbfU, 0xcfU, 0xccU, 0xe3U, 0x18U, 0xceU, 0x26U,
			0xc7U, 0xcdU, 0x77U, 0xb6U, 0x6cU, 0x3eU, 0xd7U, 0x10U,
			0xf3U, 0x5bU, 0x48U, 0xf5U, 0x43U, 0xf1U, 0x01U, 0x5fU},
		107U,
		0x1b444747U,
		13944U,
		242U
	},
	{
		"intel/iwlwifi/iwlwifi-bz-b0-gf-a0-100.ucode",
		1837560U,
		{
			0xfaU, 0xc2U, 0xd6U, 0x60U, 0x9aU, 0x19U, 0x83U, 0xcbU,
			0xdeU, 0x71U, 0x5bU, 0xf0U, 0x30U, 0xf1U, 0x31U, 0x16U,
			0xacU, 0x7dU, 0x50U, 0x25U, 0x2cU, 0x22U, 0xedU, 0xc6U,
			0x2fU, 0xfdU, 0x26U, 0x0bU, 0xc6U, 0x55U, 0xcaU, 0x3eU},
		100U,
		0x25f6c331U,
		13944U,
		230U
	},
	{
		"intel/iwlwifi/iwlwifi-gl-c0-fm-c0-c107.ucode",
		2143296U,
		{
			0xcbU, 0x33U, 0xa3U, 0x83U, 0xc6U, 0x5fU, 0x3bU, 0xc3U,
			0xbbU, 0x19U, 0xdbU, 0x31U, 0x9fU, 0x50U, 0xeeU, 0xdcU,
			0xaeU, 0x07U, 0xc2U, 0xeaU, 0x2eU, 0x53U, 0xbfU, 0xb4U,
			0xc8U, 0x81U, 0x73U, 0xd0U, 0xb5U, 0x11U, 0x44U, 0xedU},
		107U,
		0x1b444747U,
		13944U,
		242U
	},
	{
		"intel/iwlwifi/iwlwifi-sc-a0-fm-c0-c107.ucode",
		2235656U,
		{
			0x57U, 0xbaU, 0x54U, 0x68U, 0x20U, 0xb2U, 0xebU, 0xb7U,
			0xf9U, 0xabU, 0x2eU, 0x69U, 0x49U, 0x85U, 0x5bU, 0x42U,
			0xfdU, 0xdaU, 0xd9U, 0xaeU, 0x00U, 0x2bU, 0xedU, 0x38U,
			0x19U, 0x2cU, 0x66U, 0x51U, 0xdeU, 0x10U, 0x13U, 0xa6U},
		107U,
		0x1b444747U,
		13944U,
		242U
	},
	{
		"intel/iwlwifi/iwlwifi-sc-a0-wh-b0-c107.ucode",
		2138140U,
		{
			0xc6U, 0x98U, 0x04U, 0x3bU, 0x38U, 0x7dU, 0x08U, 0x61U,
			0x4bU, 0xbcU, 0x0cU, 0x8cU, 0x7eU, 0xcdU, 0x31U, 0x1fU,
			0x92U, 0xc5U, 0x17U, 0xe1U, 0xfdU, 0x9cU, 0x14U, 0xe5U,
			0xafU, 0xaaU, 0xdfU, 0xf2U, 0x53U, 0x7bU, 0x68U, 0x6aU},
		107U,
		0x1b444747U,
		13944U,
		242U
	},
	{
		"intel/iwlwifi/iwlwifi-sc-a0-gf-a0-100.ucode",
		1811484U,
		{
			0x9eU, 0x66U, 0x0eU, 0x66U, 0x40U, 0x24U, 0xcaU, 0x4aU,
			0x32U, 0xd4U, 0xe3U, 0xd1U, 0x7cU, 0x11U, 0xb7U, 0x64U,
			0xc9U, 0x76U, 0xc4U, 0xc7U, 0x22U, 0xb0U, 0xf4U, 0x9dU,
			0x2dU, 0xf2U, 0x83U, 0x39U, 0x85U, 0x83U, 0x0dU, 0x77U},
		100U,
		0x25f6c331U,
		13944U,
		230U
	},
	{
		"intel/iwlwifi/iwlwifi-sc2-a0-wh-b0-c107.ucode",
		2268248U,
		{
			0x76U, 0x7dU, 0xbeU, 0xeeU, 0x1eU, 0x53U, 0xd6U, 0xb3U,
			0xf6U, 0xf6U, 0xadU, 0x5eU, 0x9aU, 0xfcU, 0x93U, 0x70U,
			0x3bU, 0xdcU, 0xd4U, 0xb5U, 0x24U, 0x21U, 0xbcU, 0x86U,
			0x80U, 0x29U, 0xd5U, 0xdbU, 0xfdU, 0x3eU, 0x94U, 0x9dU},
		107U,
		0xb9e887a2U,
		35896U,
		242U
	},
	/*
	 * The images of the board variants with an HR radio (V12 to V17).
	 *
	 * Value referenced: linux-firmware 20260410 (commit
	 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
	 * intel/iwlwifi/iwlwifi-ma-b0-hr-b0-89.ucode and
	 * intel/iwlwifi/iwlwifi-so-a0-hr-b0-89.ucode (sizes and digests
	 * measured by zedBSD; API and minor words read from the version record;
	 * the loader length and the command count read from the same file).
	 * Value referenced: linux-firmware 20261124 (commit
	 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
	 * intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode (measured the same way).
	 */
	{
		"intel/iwlwifi/iwlwifi-ma-b0-hr-b0-89.ucode",
		1539788U,
		{
			0xb9U, 0xbeU, 0xe7U, 0x66U, 0xcaU, 0x9aU, 0xb0U, 0xd2U,
			0xe7U, 0xd8U, 0xccU, 0x3eU, 0x95U, 0xcbU, 0x24U, 0x85U,
			0xb5U, 0x8aU, 0x00U, 0x47U, 0xa8U, 0x23U, 0x92U, 0xf6U,
			0x7bU, 0xafU, 0x51U, 0xf7U, 0x32U, 0x8dU, 0x42U, 0x91U},
		89U,
		0x735b75a4U,
		13944U,
		217U
	},
	{
		"intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode",
		1584768U,
		{
			0x58U, 0x9aU, 0xccU, 0x51U, 0xddU, 0x27U, 0x53U, 0xbeU,
			0x24U, 0xc0U, 0x35U, 0x5aU, 0xf8U, 0x07U, 0x4aU, 0x72U,
			0xa4U, 0x3dU, 0xbaU, 0xbcU, 0xbfU, 0x2aU, 0x34U, 0xd7U,
			0x09U, 0xf7U, 0xd8U, 0xaaU, 0xe4U, 0xffU, 0xc2U, 0xedU},
		100U,
		0x25f6c331U,
		13944U,
		230U
	},
	{
		"intel/iwlwifi/iwlwifi-so-a0-hr-b0-89.ucode",
		1526956U,
		{
			0x97U, 0xa4U, 0xe5U, 0x63U, 0x8eU, 0x57U, 0x9aU, 0xfeU,
			0xd5U, 0xe8U, 0x60U, 0x72U, 0xc5U, 0xb3U, 0x68U, 0x7fU,
			0x17U, 0x19U, 0xc5U, 0x16U, 0xcfU, 0x42U, 0x0aU, 0x7cU,
			0xf7U, 0xb6U, 0xeeU, 0xd3U, 0xb8U, 0xc5U, 0xceU, 0xeeU},
		89U,
		0x735b75a4U,
		13944U,
		217U
	}
};

/* The longest relative or absolute file path the loader builds. */
#define IWIFI_FIRMWARE_PATH_LIMIT 160U

/*
 * The longest PNVM payload the loader copies out of a firmware image: 1 MiB.
 * The largest pinned payload is 295956 bytes.
 */
#define IWIFI_EMBEDDED_PNVM_LIMIT 1048576U

static uint32_t iwifi_rotate_right(uint32_t value, unsigned amount);
static uint32_t iwifi_get_be32(const uint8_t *bytes);
static void iwifi_put_be32(uint8_t *bytes, uint32_t value);
static void iwifi_sha256_transform(struct iwifi_sha256_context *context, const uint8_t block[64]);
static void iwifi_sha256_init(struct iwifi_sha256_context *context);
static int iwifi_sha256_update(struct iwifi_sha256_context *context, const uint8_t *bytes, size_t length);
static void iwifi_sha256_final(struct iwifi_sha256_context *context, uint8_t digest[32]);
static int iwifi_sha256(const void *data, size_t length, uint8_t digest[32]);
static int iwifi_digest_matches(const uint8_t *bytes, size_t length, const uint8_t expected[32]);
static void iwifi_release_bytes(uint8_t **bytes, size_t exact_size);
static int iwifi_files_state(const struct intel_wifi_firmware_files *files, int *owned);
static int iwifi_read_exact_file(const char *path, size_t exact_size, const uint8_t digest[32], uint8_t **bytes);
static int iwifi_read_listed_file(const char *relative_path, uint8_t **bytes, size_t *size);
static int iwifi_read_image(const struct intel_wifi_device *device, uint8_t **bytes, size_t *size, const struct intel_wifi_firmware_image_id **image);
static int iwifi_parse_ucode(const uint8_t *bytes, size_t length, struct intel_wifi_firmware_manifest *manifest);
static int iwifi_inspect_pnvm(const uint8_t *bytes, size_t length, struct intel_wifi_pnvm_inventory *inventory);
static int iwifi_image_matches(const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_firmware_image_id *image);
static int iwifi_copy_embedded_pnvm(struct intel_wifi_firmware_files *candidate);

/*
 * Frees the two files and returns the set to its empty state.
 */
void
drv_intel_wifi_firmware_files_release(
	struct intel_wifi_firmware_files *files)
{
	/* Nothing to release without a set. */
	if (files == NULL)
		return;

	/* Clears and frees both buffers, then the bookkeeping. */
	iwifi_release_bytes(&files->ucode_bytes, files->ucode_size);
	iwifi_release_bytes(&files->pnvm_bytes, files->pnvm_size);
	kern_memset(files, 0, sizeof(*files));
}

/*
 * Finds the accepted file of a path relative to the firmware directory.
 */
const struct intel_wifi_firmware_image_id *
drv_intel_wifi_firmware_image_lookup(
	const char *path)
{
	size_t count;
	size_t image_index;
	int different;

	/* Refuses a missing path. */
	if (path == NULL)
		return NULL;

	/* Compares the path with every file the table names. */
	count = sizeof(iwifi_firmware_images) / sizeof(iwifi_firmware_images[0]);
	for (image_index = 0U; image_index < count; image_index++) {
		different = kern_strcmp(path, iwifi_firmware_images[image_index].path);
		if (different == 0)
			return &iwifi_firmware_images[image_index];
	}

	/* The table does not name the file. */
	return NULL;
}

/*
 * Loads, verifies and parses the firmware image of an adapter, and its PNVM
 * file when the row uses one.
 *
 * The names of the files come from the device row; only a file the table of
 * accepted files names is read.  The files are read into a candidate set
 * first; the caller's set is replaced only when every file was read, matched
 * its digest and parsed.
 */
int
drv_intel_wifi_firmware_files_load(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_device *device)
{
	struct intel_wifi_firmware_files candidate;
	const struct intel_wifi_firmware_image_id *image;
	char relative_path[IWIFI_FIRMWARE_PATH_LIMIT];
	int owned;
	int error;
	int parsed;

	/* Refuses a missing adapter, and a PNVM row without the file's name. */
	if (device == NULL)
		return EINVAL;
	if (device->uses_pnvm && device->pnvm_name == NULL)
		return EINVAL;

	/* Refuses a row whose firmware comes from a board variant. */
	if (device->chooses_variant != 0U)
		return EINVAL;

	/* Learns whether the caller's set holds an earlier load. */
	error = iwifi_files_state(files, &owned);
	if (error != 0)
		return error;

	/* Reads the firmware image the row allows and checks its digest. */
	kern_memset(&candidate, 0, sizeof(candidate));
	image = NULL;
	error = iwifi_read_image(device, &candidate.ucode_bytes,
				 &candidate.ucode_size, &image);

	/* Parses the image; a malformed image is an illegal byte sequence. */
	if (error == 0) {
		parsed = iwifi_parse_ucode(
			candidate.ucode_bytes, candidate.ucode_size,
			&candidate.ucode_manifest);
		if (parsed != INTEL_WIFI_SUCCESS)
			error = EILSEQ;
	}

	/* Refuses an image whose version is not the accepted file's. */
	if (error == 0 &&
	    (candidate.ucode_manifest.api_major != image->api ||
	     candidate.ucode_manifest.api_minor != image->minor)) {
		error = EILSEQ;
	}

	/* Reads the PNVM file the row names and checks its digest. */
	if (error == 0 && device->uses_pnvm) {
		kern_snprintf(relative_path, sizeof(relative_path), "%s%s",
			      INTEL_WIFI_FIRMWARE_DIRECTORY, device->pnvm_name);
		error = iwifi_read_listed_file(relative_path,
					       &candidate.pnvm_bytes,
					       &candidate.pnvm_size);
	}

	/*
	 * Inspects the PNVM file; a malformed file is an illegal byte sequence.
	 */
	if (error == 0 && device->uses_pnvm) {
		parsed = iwifi_inspect_pnvm(candidate.pnvm_bytes, candidate.pnvm_size,
					    &candidate.pnvm_inventory);
		if (parsed != INTEL_WIFI_SUCCESS)
			error = EILSEQ;
	}

	/* Discards the candidate and reports why it could not be loaded. */
	if (error != 0) {
		drv_intel_wifi_firmware_files_release(&candidate);
		return error;
	}

	/* Replaces an earlier load with the candidate. */
	if (owned)
		drv_intel_wifi_firmware_files_release(files);
	*files = candidate;

	/* Succeeded: the caller's set holds the verified files. */
	return 0;
}

/*
 * Loads, verifies and parses the firmware image of a board variant, and its
 * PNVM.
 *
 * The files are read into a candidate set first; the caller's set is replaced
 * only when the image matched its digest, parsed and agreed with the table's
 * version, loader length and command count, and the PNVM (a pinned file or the
 * copy of the image's own payload) holds a record for the variant's hardware.
 * A variant whose firmware takes no platform data has no PNVM: none is read,
 * copied or inspected, and the set holds no PNVM bytes.
 */
int
drv_intel_wifi_firmware_files_load_variant(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_variant *variant)
{
	struct intel_wifi_firmware_files candidate;
	const struct intel_wifi_firmware_image_id *image;
	char relative_path[IWIFI_FIRMWARE_PATH_LIMIT];
	int owned;
	int error;
	int parsed;
	int matches;

	/* Refuses a missing variant. */
	if (variant == NULL)
		return EINVAL;

	/* Learns whether the caller's set holds an earlier load. */
	error = iwifi_files_state(files, &owned);
	if (error != 0)
		return error;

	/* Builds the path of the variant's image. */
	error = drv_intel_wifi_variant_firmware_name(variant, relative_path,
						     sizeof(relative_path));
	if (error != 0)
		return EINVAL;

	/* Reads the image the table names and checks its digest. */
	kern_memset(&candidate, 0, sizeof(candidate));
	image = NULL;
	error = iwifi_read_listed_file(relative_path, &candidate.ucode_bytes,
				       &candidate.ucode_size);
	if (error == 0) {
		image = drv_intel_wifi_firmware_image_lookup(relative_path);
		if (image == NULL)
			error = ENOENT;
	}

	/* Parses the image; a malformed image is an illegal byte sequence. */
	if (error == 0) {
		parsed = iwifi_parse_ucode(
			candidate.ucode_bytes, candidate.ucode_size,
			&candidate.ucode_manifest);
		if (parsed != INTEL_WIFI_SUCCESS)
			error = EILSEQ;
	}

	/* Refuses an image that is not the accepted file's version or shape. */
	if (error == 0) {
		matches = iwifi_image_matches(&candidate.ucode_manifest, image);
		if (matches == 0)
			error = EILSEQ;
	}

	/* Reads the PNVM file of a variant whose platform data is a file. */
	if (error == 0 && variant->pnvm_source == INTEL_WIFI_PNVM_FILE) {
		error = drv_intel_wifi_variant_pnvm_name(variant, relative_path,
							 sizeof(relative_path));
		if (error != 0) {
			error = EINVAL;
		} else {
			error = iwifi_read_listed_file(relative_path,
						       &candidate.pnvm_bytes,
						       &candidate.pnvm_size);
		}
	} else if (error == 0 &&
		   variant->pnvm_source == INTEL_WIFI_PNVM_EMBEDDED) {
		/* Copies the platform data out of the image. */
		error = iwifi_copy_embedded_pnvm(&candidate);
	} else if (error == 0 &&
		   variant->pnvm_source != INTEL_WIFI_PNVM_NONE) {
		/* Refuses a variant whose platform data is not described. */
		error = EINVAL;
	}

	/* Inspects the PNVM for a record of the variant's hardware. */
	if (error == 0 && variant->pnvm_source != INTEL_WIFI_PNVM_NONE) {
		parsed = drv_intel_wifi_pnvm_inspect_hardware(
			candidate.pnvm_bytes, candidate.pnvm_size,
			variant->mac_type, variant->mac_type_alternate,
			variant->rf_type, &candidate.pnvm_inventory);
		if (parsed != INTEL_WIFI_SUCCESS)
			error = EILSEQ;
	}

	/* Refuses a PNVM without a record for the variant's hardware. */
	if (error == 0 &&
	    variant->pnvm_source != INTEL_WIFI_PNVM_NONE &&
	    candidate.pnvm_inventory.supported_hardware_type_count == 0U) {
		error = EILSEQ;
	}

	/* Discards the candidate and reports why it could not be loaded. */
	if (error != 0) {
		drv_intel_wifi_firmware_files_release(&candidate);
		return error;
	}

	/* Replaces an earlier load with the candidate. */
	if (owned)
		drv_intel_wifi_firmware_files_release(files);
	*files = candidate;

	/* Succeeded: the caller's set holds the verified files. */
	return 0;
}

/*
 * Finds the pinned image id of a board variant's firmware image.
 */
const struct intel_wifi_firmware_image_id *
drv_intel_wifi_firmware_variant_image(
	const struct intel_wifi_variant *variant)
{
	const struct intel_wifi_firmware_image_id *image;
	char relative_path[IWIFI_FIRMWARE_PATH_LIMIT];
	int error;

	/* Refuses a missing variant. */
	if (variant == NULL)
		return NULL;

	/* Builds the path of the variant's image. */
	error = drv_intel_wifi_variant_firmware_name(variant, relative_path,
						     sizeof(relative_path));
	if (error != 0)
		return NULL;

	/* Finds the table's entry of that path. */
	image = drv_intel_wifi_firmware_image_lookup(relative_path);

	/* Succeeded: the pinned entry, or NULL when the table lacks it. */
	return image;
}

#ifdef INTEL_WIFI_FIRMWARE_LOADER_HOST_TEST
/*
 * Computes the SHA-256 digest of a buffer for the host test.
 */
int
drv_intel_wifi_firmware_loader_test_sha256(
	const void *data,
	size_t length,
	uint8_t digest[32])
{
	int error;

	/* Computes the digest. */
	error = iwifi_sha256(data, length, digest);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
#endif

/* Rotates a 32-bit word right by the given number of bits. */
static uint32_t
iwifi_rotate_right(
	uint32_t value,
	unsigned amount)
{
	/*
	 * Combines the bits shifted out on the right with the bits shifted in
	 * on the left.
	 */
	return (value >> amount) | (value << (32U - amount));
}

/* Reads a 32-bit big-endian value. */
static uint32_t
iwifi_get_be32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, most significant first. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/* Stores a 32-bit value in big-endian byte order. */
static void
iwifi_put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

/* Mixes one 64-byte block into the hash state. */
static void
iwifi_sha256_transform(
	struct iwifi_sha256_context *context,
	const uint8_t block[64])
{
	uint32_t schedule_sigma0;
	uint32_t schedule_sigma1;
	uint32_t sum0;
	uint32_t sum1;
	uint32_t choose;
	uint32_t majority;
	uint32_t temporary1;
	uint32_t temporary2;
	uint32_t schedule[64];
	uint32_t a, b, c, d, e, f, g, h;
	unsigned index;

	/* Takes the first 16 words of the message schedule from the block. */
	for (index = 0; index < 16U; index++)
		schedule[index] = iwifi_get_be32(block + index * 4U);

	/* Extends the schedule to 64 words. */
	for (; index < 64U; index++) {
		schedule_sigma0 = iwifi_rotate_right(schedule[index - 15U], 7U) ^
				  iwifi_rotate_right(schedule[index - 15U], 18U) ^
				  (schedule[index - 15U] >> 3);
		schedule_sigma1 = iwifi_rotate_right(schedule[index - 2U], 17U) ^
				  iwifi_rotate_right(schedule[index - 2U], 19U) ^
				  (schedule[index - 2U] >> 10);
		schedule[index] = schedule[index - 16U] + schedule_sigma0 +
				  schedule[index - 7U] + schedule_sigma1;
	}

	/* Starts the eight working variables from the hash state. */
	a = context->state[0];
	b = context->state[1];
	c = context->state[2];
	d = context->state[3];
	e = context->state[4];
	f = context->state[5];
	g = context->state[6];
	h = context->state[7];

	/* Runs the 64 rounds of the compression function. */
	for (index = 0; index < 64U; index++) {
		sum1 = iwifi_rotate_right(e, 6U) ^
		       iwifi_rotate_right(e, 11U) ^
		       iwifi_rotate_right(e, 25U);
		choose = (e & f) ^ (~e & g);
		temporary1 = h + sum1 + choose +
			     iwifi_sha256_constants[index] +
			     schedule[index];
		sum0 = iwifi_rotate_right(a, 2U) ^
		       iwifi_rotate_right(a, 13U) ^
		       iwifi_rotate_right(a, 22U);
		majority = (a & b) ^ (a & c) ^ (b & c);
		temporary2 = sum0 + majority;
		h = g;
		g = f;
		f = e;
		e = d + temporary1;
		d = c;
		c = b;
		b = a;
		a = temporary1 + temporary2;
	}

	/* Adds the working variables into the hash state. */
	context->state[0] += a;
	context->state[1] += b;
	context->state[2] += c;
	context->state[3] += d;
	context->state[4] += e;
	context->state[5] += f;
	context->state[6] += g;
	context->state[7] += h;

	/* Clears the schedule, which holds message words. */
	drv_intel_wifi_scrub(schedule, sizeof(schedule));
}

/* Starts a SHA-256 computation from the initial hash values. */
static void
iwifi_sha256_init(
	struct iwifi_sha256_context *context)
{
	/* The initial hash values of SHA-256 (FIPS 180-4, 5.3.3). */
	static const uint32_t initial[8] = {
		0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
		0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

	/* Clears the state and loads the initial hash values. */
	kern_memset(context, 0, sizeof(*context));
	kern_memcpy(context->state, initial, sizeof(initial));
}

/* Adds bytes to a SHA-256 computation. */
static int
iwifi_sha256_update(
	struct iwifi_sha256_context *context,
	const uint8_t *bytes,
	size_t length)
{
	size_t available;
	size_t amount;
	size_t remaining = length;

	/* Refuses a missing buffer of nonzero length. */
	if (length != 0U && bytes == NULL)
		return EINVAL;

	/* Refuses a total length whose bit count overflows 64 bits. */
	if ((uint64_t)length > UINT64_MAX / 8U - context->length)
		return EOVERFLOW;

	/*
	 * Counts the bytes, then fills the block buffer and hashes each full
	 * block.
	 */
	context->length += (uint64_t)length;
	while (remaining != 0U) {
		available = sizeof(context->block) - context->used;
		amount = remaining < available ? remaining : available;
		kern_memcpy(context->block + context->used, bytes, amount);
		context->used += amount;
		bytes += amount;
		remaining -= amount;

		/* Hashes the block once it is full. */
		if (context->used == sizeof(context->block)) {
			iwifi_sha256_transform(context, context->block);
			context->used = 0U;
		}
	}

	/* Succeeded: the bytes are part of the computation. */
	return 0;
}

/* Pads the last block, hashes it and writes the digest. */
static void
iwifi_sha256_final(
	struct iwifi_sha256_context *context,
	uint8_t digest[32])
{
	uint64_t bit_length = context->length * 8U;
	unsigned index;

	/* Appends the one bit that ends the message. */
	context->block[context->used++] = 0x80U;

	/*
	 * Hashes the block first when the length no longer fits behind the end
	 * bit.
	 */
	if (context->used > 56U) {
		kern_memset(context->block + context->used, 0,
		       sizeof(context->block) - context->used);
		iwifi_sha256_transform(context, context->block);
		context->used = 0U;
	}

	/*
	 * Zero-fills up to the length field and stores the bit length
	 * big-endian.
	 */
	kern_memset(context->block + context->used, 0, 56U - context->used);
	for (index = 0; index < 8U; index++) {
		context->block[63U - index] =
			(uint8_t)(bit_length >> (index * 8U));
	}

	/* Hashes the last block. */
	iwifi_sha256_transform(context, context->block);

	/* Writes the digest big-endian and clears the state. */
	for (index = 0; index < 8U; index++)
		iwifi_put_be32(digest + index * 4U, context->state[index]);
	drv_intel_wifi_scrub(context, sizeof(*context));
}

/* Computes the SHA-256 digest of a buffer. */
static int
iwifi_sha256(
	const void *data,
	size_t length,
	uint8_t digest[32])
{
	struct iwifi_sha256_context context;
	int error;

	/*
	 * Refuses a missing digest buffer, or missing data of nonzero length.
	 */
	if (digest == NULL || (data == NULL && length != 0U))
		return EINVAL;

	/* Starts the computation. */
	iwifi_sha256_init(&context);

	/*
	 * Hashes the data, and finishes on success or clears the state on
	 * failure.
	 */
	error = iwifi_sha256_update(&context, data, length);
	if (error == 0) {
		iwifi_sha256_final(&context, digest);
	} else {
		drv_intel_wifi_scrub(&context, sizeof(context));
	}

	/* Reports why the data could not be hashed. */
	if (error != 0)
		return error;

	/* Succeeded: the digest is written. */
	return 0;
}

/*
 * Checks a buffer against its expected SHA-256 digest: 0 on a match, EILSEQ
 * otherwise.
 */
static int
iwifi_digest_matches(
	const uint8_t *bytes,
	size_t length,
	const uint8_t expected[32])
{
	uint8_t actual[32];
	uint8_t difference = 0U;
	unsigned index;
	int error;

	/* Computes the digest of the buffer. */
	error = iwifi_sha256(bytes, length, actual);
	if (error != 0)
		return error;

	/*
	 * Compares every byte, so the time taken does not depend on where they
	 * differ.
	 */
	for (index = 0; index < sizeof(actual); index++)
		difference |= (uint8_t)(actual[index] ^ expected[index]);

	/* Clears the computed digest. */
	drv_intel_wifi_scrub(actual, sizeof(actual));

	/* Refuses a buffer whose digest differs. */
	if (difference != 0U)
		return EILSEQ;

	/* Succeeded: the buffer is the expected file. */
	return 0;
}

/* Clears and frees a file buffer and forgets it. */
static void
iwifi_release_bytes(
	uint8_t **bytes,
	size_t exact_size)
{
	/* Only a buffer that is held is freed. */
	if (*bytes != NULL) {
		drv_intel_wifi_scrub(*bytes, exact_size);
		kern_free(*bytes);
		*bytes = NULL;
	}
}

/*
 * Learns whether a file set holds an earlier load: 0 and *owned set, or EINVAL.
 */
static int
iwifi_files_state(
	const struct intel_wifi_firmware_files *files,
	int *owned)
{
	int ucode_present;
	int pnvm_present;

	/* Refuses missing arguments. */
	if (files == NULL || owned == NULL)
		return EINVAL;

	/* Notes which of the two buffers are held. */
	ucode_present = 0;
	if (files->ucode_bytes != NULL)
		ucode_present = 1;
	pnvm_present = 0;
	if (files->pnvm_bytes != NULL)
		pnvm_present = 1;

	/* An empty set owns nothing, and its sizes must be zero too. */
	if (!ucode_present && !pnvm_present) {
		*owned = 0;
		if (files->ucode_size != 0U || files->pnvm_size != 0U)
			return EINVAL;
		return 0;
	}

	/* Refuses a set without its firmware image. */
	if (!ucode_present || files->ucode_size == 0U)
		return EINVAL;

	/* Refuses a PNVM buffer and size that disagree. */
	if (pnvm_present && files->pnvm_size == 0U)
		return EINVAL;
	if (!pnvm_present && files->pnvm_size != 0U)
		return EINVAL;

	/* Succeeded: the set owns an earlier load. */
	*owned = 1;
	return 0;
}

/*
 * Reads a file the table names, by its path relative to the firmware
 * directory, and checks its size and digest.
 */
static int
iwifi_read_listed_file(
	const char *relative_path,
	uint8_t **bytes,
	size_t *size)
{
	const struct intel_wifi_firmware_image_id *image;
	char path[IWIFI_FIRMWARE_PATH_LIMIT];
	int error;

	/* Refuses a file the table does not name. */
	image = drv_intel_wifi_firmware_image_lookup(relative_path);
	if (image == NULL)
		return ENOENT;

	/* Builds the absolute path in the firmware directory. */
	kern_snprintf(path, sizeof(path), "%s%s",
		      INTEL_WIFI_FIRMWARE_VFS_DIRECTORY, image->path);

	/* Reads the file and checks its digest. */
	error = iwifi_read_exact_file(path, image->size, image->sha256, bytes);
	if (error != 0)
		return error;

	/* Records the size of the verified file. */
	*size = image->size;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the newest firmware image of the row's API range that the table names
 * and the file system holds, and names its entry of the table.
 *
 * An image the table does not name, or that is not on disk, is skipped; any
 * other failure ends the search so a corrupt file is never passed over for an
 * older one.
 */
static int
iwifi_read_image(
	const struct intel_wifi_device *device,
	uint8_t **bytes,
	size_t *size,
	const struct intel_wifi_firmware_image_id **image)
{
	char relative_path[IWIFI_FIRMWARE_PATH_LIMIT];
	unsigned api;
	int error;

	/* Tries each API of the range, newest first. */
	error = ENOENT;
	for (api = device->api_max; api >= device->api_min && api != 0U; api--) {
		kern_snprintf(relative_path, sizeof(relative_path),
			      "%s%s-%u.ucode", INTEL_WIFI_FIRMWARE_DIRECTORY,
			      device->firmware_prefix, api);
		error = iwifi_read_listed_file(relative_path, bytes, size);
		if (error != ENOENT)
			break;
	}

	/* Reports the image, or why none could be read. */
	if (error != 0)
		return error;

	/* Names the accepted file that was read. */
	*image = drv_intel_wifi_firmware_image_lookup(relative_path);
	if (*image == NULL)
		return ENOENT;

	/* Succeeded. */
	return 0;
}

/* Reads a file of an exact size and checks its digest. */
static int
iwifi_read_exact_file(
	const char *path,
	size_t exact_size,
	const uint8_t digest[32],
	uint8_t **bytes)
{
	ssize_t count;
	struct file_content_lease lease;
	struct file *file = NULL;
	uint8_t *result = NULL;
	size_t offset = 0U;
	int lease_active = 0;
	int error;
	int close_error;

	/* Refuses missing arguments. */
	if (path == NULL || digest == NULL || bytes == NULL)
		return EINVAL;

	/* Opens the file and takes a lease on its content. */
	kern_memset(&lease, 0, sizeof(lease));
	error = file_openat(&kern_cwdinfo, path, O_RDONLY | O_NOFOLLOW, 0,
			    &file);
	if (error == 0) {
		error = file_content_lease_begin(file, &lease);
		if (error == 0)
			lease_active = 1;
	}

	/* Refuses a file of another size. */
	if (error == 0 &&
	    (lease.size < 0 || (uint64_t)lease.size != (uint64_t)exact_size))
		error = EINVAL;

	/* Allocates the buffer for the whole file. */
	if (error == 0) {
		result = kern_malloc(exact_size);
		if (result == NULL)
			error = ENOMEM;
	}

	/* Reads the file until the buffer is full. */
	while (error == 0 && offset < exact_size) {
		count = file_content_lease_pread(&lease, result + offset,
						 exact_size - offset,
						 (off_t)offset);

		/*
		 * A failed read, an empty read or an overlong read ends the
		 * loop.
		 */
		if (count < 0)
			error = (int)-count;
		else if (count == 0 || (size_t)count > exact_size - offset)
			error = EIO;
		else
			offset += (size_t)count;
	}

	/* Ends the lease. */
	if (lease_active)
		file_content_lease_end(&lease);

	/*
	 * Closes the file; a close error counts only when nothing failed
	 * before.
	 */
	if (file != NULL) {
		close_error = file_close(file);
		if (error == 0 && close_error != 0)
			error = close_error;
	}

	/* Checks the digest of what was read. */
	if (error == 0)
		error = iwifi_digest_matches(result, exact_size, digest);

	/* Frees the buffer on failure, or hands it to the caller. */
	if (error != 0)
		iwifi_release_bytes(&result, exact_size);
	else
		*bytes = result;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Parses the firmware image, through the host test's parser in the host build.
 */
static int
iwifi_parse_ucode(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_firmware_manifest *manifest)
{
	int error;

#ifdef INTEL_WIFI_FIRMWARE_LOADER_HOST_TEST

	/* Parses the image with the host test's parser. */
	error = intel_wifi_firmware_loader_host_parse(bytes, length, manifest);

	/* Reports the parser's result. */
	return error;

#else

	/* Parses the image. */
	error = drv_intel_wifi_firmware_parse(bytes, length, manifest);

	/* Reports the parser's result. */
	return error;

#endif
}

/* Inspects the PNVM file, through the host test's code in the host build. */
static int
iwifi_inspect_pnvm(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_pnvm_inventory *inventory)
{
	int error;

#ifdef INTEL_WIFI_FIRMWARE_LOADER_HOST_TEST

	/* Inspects the file with the host test's code. */
	error = intel_wifi_firmware_loader_host_inspect_pnvm(
		bytes, length, inventory);

	/* Reports the inspection's result. */
	return error;

#else

	/* Inspects the file. */
	error = drv_intel_wifi_pnvm_inspect(bytes, length, inventory);

	/* Reports the inspection's result. */
	return error;

#endif
}

/*
 * Reports whether a parsed image agrees with the table's entry of its file:
 * 1 when it does, 0 when not.
 *
 * The version record must equal the entry's API and minor words; the loader
 * length and the command-version table (in four-byte entries) must equal the
 * entry's, unless the entry holds 0 for them.
 */
static int
iwifi_image_matches(
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_firmware_image_id *image)
{
	size_t entries;

	/* Refuses another version record. */
	if (manifest->api_major != image->api ||
	    manifest->api_minor != image->minor) {
		return 0;
	}

	/* Refuses another loader length, when the entry names one. */
	if (image->iml_length != 0U &&
	    manifest->iml_length != image->iml_length) {
		return 0;
	}

	/* Refuses another number of command entries, when the entry names one. */
	entries = manifest->command_versions_length / 4U;
	if (image->command_count != 0U && entries != image->command_count)
		return 0;

	/* The image is the accepted file's. */
	return 1;
}

/*
 * Copies the PNVM payload of the parsed image into a new buffer of the
 * candidate set, and marks the set's PNVM as embedded.
 *
 * Refuses an image without a payload, a payload that is longer than the file
 * or than 1 MiB, with EILSEQ; EILSEQ also for an empty payload.
 */
static int
iwifi_copy_embedded_pnvm(
	struct intel_wifi_firmware_files *candidate)
{
	const struct intel_wifi_firmware_manifest *manifest;
	size_t offset;
	size_t length;

	/* Refuses a missing, empty or oversized payload. */
	manifest = &candidate->ucode_manifest;
	offset = manifest->pnvm_payload_offset;
	length = manifest->pnvm_payload_length;
	if (length == 0U || length > IWIFI_EMBEDDED_PNVM_LIMIT)
		return EILSEQ;

	/* Refuses a payload that does not lie inside the file. */
	if (offset > candidate->ucode_size ||
	    length > candidate->ucode_size - offset) {
		return EILSEQ;
	}

	/* Allocates the buffer that holds the copy. */
	candidate->pnvm_bytes = kern_malloc(length);
	if (candidate->pnvm_bytes == NULL)
		return ENOMEM;

	/*
	 * Copies the payload, so the copy outlives the image's buffer.  The set
	 * records the copy as embedded so its owner knows no file backs it.
	 */
	kern_memcpy(candidate->pnvm_bytes, candidate->ucode_bytes + offset,
		    length);
	candidate->pnvm_size = length;
	candidate->pnvm_embedded = 1U;

	/* Succeeded: the candidate holds the payload copy. */
	return 0;
}
