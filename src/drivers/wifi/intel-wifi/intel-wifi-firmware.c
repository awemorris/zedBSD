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
 * PNVM file of the AX211, and the split images of the 8265, the 9260 and the
 * 9560.  The PNVM file carries no API of its own, so its API and minor words
 * are zero.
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
	}
};

/* The longest relative or absolute file path the loader builds. */
#define IWIFI_FIRMWARE_PATH_LIMIT 160U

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
 * Not implemented yet: loads nothing and leaves the caller's set unchanged.
 */
int
drv_intel_wifi_firmware_files_load_variant(
	struct intel_wifi_firmware_files *files,
	const struct intel_wifi_variant *variant)
{
	(void)files;
	(void)variant;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Finds the pinned image id of a board variant's firmware image.
 *
 * Not implemented yet: no variant image is pinned.
 */
const struct intel_wifi_firmware_image_id *
drv_intel_wifi_firmware_variant_image(
	const struct intel_wifi_variant *variant)
{
	(void)variant;

	/* Not implemented yet. */
	return NULL;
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
