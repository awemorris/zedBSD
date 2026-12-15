/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware paging of the two-image firmware (8000 and 9000
 * families): finds the paged part of the runtime image, copies it into the
 * paging blocks and encodes the command that hands the blocks to the
 * running image.
 */

#include "intel-wifi-paging.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/* The highest page number the command's 32-bit address words carry. */
#define IWIFI_PAGING_PAGE_LIMIT		0x100000000ULL

static int iwifi_paging_section_fits(const struct intel_wifi_section *section, size_t file_length);
static void iwifi_paging_put_le32(uint8_t *bytes, uint32_t value);

/*
 * Finds the paged part of an image.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * paging.c (iwl_alloc_fw_paging_mem and iwl_fill_paging_mem: the signature
 * section follows the paged-image mark and the paged section follows it; the
 * size of the paging record makes the blocks, and the last block holds the
 * pages that remain).
 */
int
drv_intel_wifi_paging_layout(
	const struct intel_wifi_section *sections,
	size_t count,
	size_t file_length,
	uint32_t paging_size,
	struct intel_wifi_paging_layout *layout)
{
	uint32_t pages;
	uint32_t blocks;
	size_t index;
	int fits;

	/* Refuses missing objects. */
	if (sections == NULL || layout == NULL)
		return INTEL_WIFI_PAGING_INVALID;

	/* Refuses a size that is empty or not whole pages. */
	if (paging_size == 0U || paging_size % INTEL_WIFI_GEN1_PAGE_SIZE != 0U)
		return INTEL_WIFI_PAGING_MALFORMED;

	/* Refuses more blocks than the command has addresses for. */
	pages = paging_size / INTEL_WIFI_GEN1_PAGE_SIZE;
	blocks = (pages + INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES - 1U) / INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES;
	if (blocks > INTEL_WIFI_GEN1_PAGING_BLOCKS_MAX)
		return INTEL_WIFI_PAGING_MALFORMED;

	/* Finds the paged-image mark. */
	for (index = 0U; index < count; index++) {
		if (sections[index].destination == INTEL_WIFI_PAGED_IMAGE_MARK)
			break;
	}

	/* Requires the signature and the paged section after the mark. */
	if (index >= count || count - index < 3U)
		return INTEL_WIFI_PAGING_MISSING;

	/* Refuses sections outside the file. */
	fits = iwifi_paging_section_fits(&sections[index + 1U], file_length);
	if (!fits)
		return INTEL_WIFI_PAGING_MALFORMED;
	fits = iwifi_paging_section_fits(&sections[index + 2U], file_length);
	if (!fits)
		return INTEL_WIFI_PAGING_MALFORMED;

	/*
	 * Refuses a signature larger than its block and a paged section that
	 * does not fill exactly the stated pages.
	 */
	if (sections[index + 1U].length > INTEL_WIFI_GEN1_PAGE_SIZE ||
	    sections[index + 2U].length != (size_t)paging_size) {
		return INTEL_WIFI_PAGING_MALFORMED;
	}

	/* Succeeded: the two sections and the blocks they fill. */
	layout->signature = sections[index + 1U];
	layout->paged = sections[index + 2U];
	layout->blocks = blocks;
	layout->last_pages = pages - INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES * (blocks - 1U);
	return INTEL_WIFI_PAGING_OK;
}

/*
 * Copies the signature and the paged section into the paging blocks.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * paging.c (iwl_fill_paging_mem: the signature into the first block, the
 * paged section block by block, the last block taking what remains).
 */
int
drv_intel_wifi_paging_fill(
	struct intel_wifi_gen1_dma *dma,
	const uint8_t *file,
	const struct intel_wifi_paging_layout *layout)
{
	size_t offset;
	size_t length;
	size_t index;

	/* Refuses missing objects. */
	if (dma == NULL || file == NULL || layout == NULL)
		return INTEL_WIFI_PAGING_INVALID;

	/* Requires the blocks of the layout's size. */
	if (dma->paging_count != (size_t)layout->blocks + 1U ||
	    dma->paging_last_pages != layout->last_pages) {
		return INTEL_WIFI_PAGING_MEMORY;
	}

	/* Copies the signature into the first block, zero after it. */
	kern_memset(dma->paging[0].address, 0, INTEL_WIFI_GEN1_PAGE_SIZE);
	kern_memcpy(dma->paging[0].address, file + layout->signature.file_offset, layout->signature.length);

	/* Copies the paged section, a full block at a time but the last. */
	offset = 0U;
	for (index = 1U; index <= layout->blocks; index++) {
		/* The last block takes the pages that remain. */
		length = INTEL_WIFI_GEN1_PAGING_BLOCK_SIZE;
		if (index == layout->blocks)
			length = (size_t)layout->last_pages * INTEL_WIFI_GEN1_PAGE_SIZE;

		/* Copies the block's part and clears the rest of the block. */
		kern_memset(dma->paging[index].address, 0, INTEL_WIFI_GEN1_PAGING_BLOCK_SIZE);
		kern_memcpy(dma->paging[index].address, file + layout->paged.file_offset + offset, length);
		offset += length;
	}

	/* Succeeded: the blocks hold the image's paged part. */
	return INTEL_WIFI_PAGING_OK;
}

/*
 * Encodes the paging command for the blocks of dma.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * paging.c (iwl_send_paging_cmd: the secured and enabled flags with the
 * pages of the last block, the block size, the paged blocks, and each
 * block's address shifted by the page size, the signature block first).
 */
int
drv_intel_wifi_paging_encode(
	const struct intel_wifi_gen1_dma *dma,
	uint8_t *bytes)
{
	uint64_t page;
	uint32_t flags;
	size_t index;

	/* Refuses missing objects. */
	if (dma == NULL || bytes == NULL)
		return INTEL_WIFI_PAGING_INVALID;

	/* Requires the signature block and at least one paged block. */
	if (dma->paging_count < 2U || dma->paging_count > INTEL_WIFI_PAGING_ADDRESS_SLOTS)
		return INTEL_WIFI_PAGING_MEMORY;

	/* Writes the flags, the block size and the number of paged blocks. */
	kern_memset(bytes, 0, INTEL_WIFI_PAGING_COMMAND_SIZE);
	flags = INTEL_WIFI_PAGING_FLAG_SECURED | INTEL_WIFI_PAGING_FLAG_ENABLED | dma->paging_last_pages;
	iwifi_paging_put_le32(bytes, flags);
	iwifi_paging_put_le32(bytes + 4U, INTEL_WIFI_PAGING_BLOCK_SHIFT);
	iwifi_paging_put_le32(bytes + 8U, (uint32_t)(dma->paging_count - 1U));

	/* Writes the page number of every block; each must be page-aligned. */
	for (index = 0U; index < dma->paging_count; index++) {
		/* Refuses an address the command cannot carry. */
		if ((dma->paging[index].device_address & (INTEL_WIFI_GEN1_PAGE_SIZE - 1U)) != 0U)
			return INTEL_WIFI_PAGING_MEMORY;
		page = dma->paging[index].device_address >> INTEL_WIFI_PAGING_PAGE_SHIFT;
		if (page >= IWIFI_PAGING_PAGE_LIMIT)
			return INTEL_WIFI_PAGING_MEMORY;

		/* Writes the page number into the block's slot. */
		iwifi_paging_put_le32(bytes + 12U + index * 4U, (uint32_t)page);
	}

	/* Succeeded: the command describes every block. */
	return INTEL_WIFI_PAGING_OK;
}

/* Tells whether a section lies inside a file of file_length bytes. */
static int
iwifi_paging_section_fits(
	const struct intel_wifi_section *section,
	size_t file_length)
{
	/* The section starts in the file and its bytes end in it. */
	if (section->file_offset > file_length ||
	    section->length > file_length - section->file_offset) {
		return 0;
	}

	/* The section lies inside the file. */
	return 1;
}

/* Writes a little-endian 32-bit word. */
static void
iwifi_paging_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}
