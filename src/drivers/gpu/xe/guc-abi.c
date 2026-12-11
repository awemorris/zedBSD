/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GuC firmware's interface (see guc-abi.h): reading an image's header,
 * splitting the WOPCM, building the minimal ADS and reading the start
 * status.
 */

#include "guc-abi.h"

#include <uapi/errno.h>

/* The kernel states that mean the GuC failed to start. */
static const uint8_t xe_guc_kernel_failures[] = {
	0x02U, 0x03U, 0x04U, 0x07U, 0x08U, 0x60U, 0x70U, 0x71U,
	0x73U, 0x74U, 0x75U, 0x76U
};

/* The boot ROM states that mean the GuC failed to start. */
static const uint8_t xe_guc_boot_failures[] = {
	0x13U, 0x2bU, 0x50U, 0x73U, 0x74U, 0x75U, 0x77U, 0x79U,
	0x7aU, 0x7eU
};

static uint32_t xe_guc_abi_read32(const uint8_t *bytes, size_t offset);
static void xe_guc_abi_write32(uint8_t *bytes, size_t offset, uint32_t value);
static void xe_guc_abi_version(uint32_t word, unsigned *major, unsigned *minor, unsigned *patch);

/*
 * Reads a GuC image's header and checks that the image holds what it
 * describes.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (parse_css_header(), guc_read_css_info()).
 */
int
drv_xe_guc_image_parse(
	const uint8_t *image,
	size_t bytes,
	struct xe_guc_image_info *info)
{
	uint32_t header_words;
	uint32_t module_words;
	uint32_t key_words;
	uint32_t modulus_words;
	uint32_t exponent_words;
	uint32_t version;
	uint32_t kernel_info;
	uint64_t needed;

	/* The header must be there to be read. */
	if (bytes < XE_CSS_HEADER_BYTES)
		return EINVAL;

	/* The header's size less the key's parts is the fixed header. */
	header_words = xe_guc_abi_read32(image, XE_CSS_HEADER_WORDS);
	key_words = xe_guc_abi_read32(image, XE_CSS_KEY_WORDS);
	modulus_words = xe_guc_abi_read32(image, XE_CSS_MODULUS_WORDS);
	exponent_words = xe_guc_abi_read32(image, XE_CSS_EXPONENT_WORDS);
	if ((uint64_t)key_words + modulus_words + exponent_words > header_words)
		return EINVAL;
	if ((uint64_t)(header_words - key_words - modulus_words - exponent_words) * 4U != XE_CSS_HEADER_BYTES)
		return EINVAL;

	/* The code is the module less its header; the key follows the code. */
	module_words = xe_guc_abi_read32(image, XE_CSS_MODULE_WORDS);
	if (module_words < header_words)
		return EINVAL;
	info->code_bytes = (module_words - header_words) * 4U;
	info->rsa_bytes = key_words * 4U;

	/* The image must hold the header, the code and the key. */
	needed = (uint64_t)XE_CSS_HEADER_BYTES + info->code_bytes + info->rsa_bytes;
	if (needed > bytes)
		return EINVAL;

	/* The release's version and the submission interface's. */
	version = xe_guc_abi_read32(image, XE_CSS_RELEASE_VERSION);
	xe_guc_abi_version(version, &info->major, &info->minor, &info->patch);
	version = xe_guc_abi_read32(image, XE_CSS_SUBMISSION_VERSION);
	xe_guc_abi_version(version, &info->interface_major, &info->interface_minor, &info->interface_patch);

	/* The private data the GuC needs, and the build type. */
	info->private_data_bytes = xe_guc_abi_read32(image, XE_CSS_PRIVATE_DATA_BYTES);
	kernel_info = xe_guc_abi_read32(image, XE_CSS_KERNEL_INFO);
	info->build_type = (kernel_info >> XE_CSS_BUILD_TYPE_SHIFT) & XE_CSS_BUILD_TYPE_MASK;

	/* A release older than the interface here describes is refused. */
	if (info->major != XE_GUC_OLDEST_MAJOR)
		return ENOTSUP;
	if (info->minor < XE_GUC_OLDEST_MINOR)
		return ENOTSUP;
	if (info->minor == XE_GUC_OLDEST_MINOR && info->patch < XE_GUC_OLDEST_PATCH)
		return ENOTSUP;

	/* Succeeded: the header describes the image. */
	return 0;
}

/*
 * Splits the WOPCM between the HuC and the GuC.
 *
 * The HuC sits at the bottom with room above it; the GuC takes the aligned
 * rest up to the part kept at the end.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (xe_wopcm_init()).
 */
int
drv_xe_wopcm_partition(
	uint32_t wopcm_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes,
	uint32_t *guc_base,
	uint32_t *guc_bytes)
{
	uint64_t base;
	int error;

	/* A WOPCM smaller than its fixed end part has no room at all. */
	if (wopcm_bytes <= XE_WOPCM_END_BYTES)
		return E2BIG;

	/* The GuC starts on an aligned boundary above the HuC and its margin. */
	base = (uint64_t)huc_upload_bytes + XE_WOPCM_ABOVE_HUC_BYTES;
	base = (base + XE_WOPCM_GUC_BASE_ALIGNMENT - 1U) & ~((uint64_t)XE_WOPCM_GUC_BASE_ALIGNMENT - 1U);
	if (base > wopcm_bytes - XE_WOPCM_END_BYTES)
		base = wopcm_bytes - XE_WOPCM_END_BYTES;

	/* The GuC takes the whole pages left below the fixed end part. */
	*guc_base = (uint32_t)base;
	*guc_bytes = (uint32_t)(wopcm_bytes - XE_WOPCM_END_BYTES - base) & XE_WOPCM_GUC_SIZE_MASK;

	/* The split must hold both images. */
	error = drv_xe_wopcm_check(wopcm_bytes, *guc_base, *guc_bytes, guc_upload_bytes, huc_upload_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the GuC's base and size. */
	return 0;
}

/*
 * Checks that a GuC part of the WOPCM holds the GuC and leaves room for
 * the HuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (__check_layout()).
 */
int
drv_xe_wopcm_check(
	uint32_t wopcm_bytes,
	uint32_t guc_base,
	uint32_t guc_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes)
{
	uint64_t usable;
	uint64_t needed;

	/* The GuC's part must end before the fixed end part. */
	if (wopcm_bytes <= XE_WOPCM_END_BYTES)
		return E2BIG;
	usable = (uint64_t)wopcm_bytes - XE_WOPCM_END_BYTES;
	if (guc_base >= usable)
		return E2BIG;
	if (guc_bytes > usable - guc_base)
		return E2BIG;

	/* It must hold the GuC's image, its head and its stack. */
	needed = (uint64_t)guc_upload_bytes + XE_WOPCM_GUC_HEAD_BYTES + XE_WOPCM_GUC_STACK_BYTES;
	if (guc_bytes < needed)
		return E2BIG;

	/* Below it must be the HuC's image and its margin. */
	needed = (uint64_t)huc_upload_bytes + XE_WOPCM_ABOVE_HUC_BYTES;
	if (guc_base < needed)
		return E2BIG;

	/* Succeeded: both fit. */
	return 0;
}

/*
 * Writes a minimal ADS blob, without engines.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (xe_guc_ads_populate_minimal(), guc_policies_init(),
 * guc_mapping_table_init_invalid(), guc_doorbell_init()).
 */
void
drv_xe_ads_build_minimal(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	uint32_t private_offset,
	uint32_t doorbells)
{
	size_t index;

	/* Starts from nothing: no register lists, no golden contexts, no capture lists. */
	for (index = 0U; index < bytes; index++)
		blob[index] = 0U;

	/* The scheduling policies, marked valid. */
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_PROMOTE_TIME, XE_ADS_PROMOTE_TIME_US);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_WORK_ITEMS, XE_ADS_WORK_ITEMS);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_FLAGS, 0U);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_VALID, 1U);

	/* No engine is mapped: every entry of the mapping table holds the instance count. */
	for (index = 0U; index < XE_ADS_CLASSES * XE_ADS_INSTANCES; index++)
		blob[XE_ADS_SYSTEM_INFO + XE_ADS_INFO_MAPPING + index] = (uint8_t)XE_ADS_UNMAPPED;

	/* The doorbells each SQIDI has. */
	xe_guc_abi_write32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_DOORBELLS, doorbells);

	/* The GGTT addresses of the policies, the system information and the private data. */
	xe_guc_abi_write32(blob, XE_ADS_POLICIES_ADDRESS, ads_address + XE_ADS_POLICIES);
	xe_guc_abi_write32(blob, XE_ADS_SYSTEM_INFO_ADDRESS, ads_address + XE_ADS_SYSTEM_INFO);
	xe_guc_abi_write32(blob, XE_ADS_PRIVATE_DATA_ADDRESS, ads_address + private_offset);
}

/*
 * Classifies a status register value of a starting GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_load_done()).
 */
int
drv_xe_guc_status_done(
	uint32_t status)
{
	unsigned kernel;
	unsigned boot;
	size_t index;

	/* The kernel's state decides first: ready, or a failure it reported. */
	kernel = (status >> XE_GUC_STATUS_KERNEL_SHIFT) & XE_GUC_STATUS_KERNEL_MASK;
	if (kernel == XE_GUC_KERNEL_READY)
		return 1;

	for (index = 0U; index < sizeof(xe_guc_kernel_failures); index++) {
		if (kernel == xe_guc_kernel_failures[index])
			return -1;
	}

	/* Then the boot ROM's: a failure before the kernel ran. */
	boot = (status >> XE_GUC_STATUS_BOOT_SHIFT) & XE_GUC_STATUS_BOOT_MASK;
	for (index = 0U; index < sizeof(xe_guc_boot_failures); index++) {
		if (boot == xe_guc_boot_failures[index])
			return -1;
	}

	/* Anything else is a step on the way. */
	return 0;
}

/* Reads a little-endian 32-bit word at a byte offset. */
static uint32_t
xe_guc_abi_read32(
	const uint8_t *bytes,
	size_t offset)
{
	uint32_t value;

	/* Assembles the word from its bytes, lowest first. */
	value = (uint32_t)bytes[offset];
	value |= (uint32_t)bytes[offset + 1U] << 8;
	value |= (uint32_t)bytes[offset + 2U] << 16;
	value |= (uint32_t)bytes[offset + 3U] << 24;

	/* The word. */
	return value;
}

/* Writes a little-endian 32-bit word at a byte offset. */
static void
xe_guc_abi_write32(
	uint8_t *bytes,
	size_t offset,
	uint32_t value)
{
	/* Stores the word's bytes, lowest first. */
	bytes[offset] = (uint8_t)value;
	bytes[offset + 1U] = (uint8_t)(value >> 8);
	bytes[offset + 2U] = (uint8_t)(value >> 16);
	bytes[offset + 3U] = (uint8_t)(value >> 24);
}

/* Splits a version word into its major (bits 23:16), minor (15:8) and patch (7:0). */
static void
xe_guc_abi_version(
	uint32_t word,
	unsigned *major,
	unsigned *minor,
	unsigned *patch)
{
	/* Each part is one byte. */
	*major = (word >> 16) & 0xffU;
	*minor = (word >> 8) & 0xffU;
	*patch = word & 0xffU;
}
