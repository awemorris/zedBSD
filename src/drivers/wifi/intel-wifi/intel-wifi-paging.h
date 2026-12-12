/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware paging of the two-image firmware (8000 and 9000
 * families).
 *
 * The runtime image of these devices does not fit the device's memory: the
 * part after the paged-image mark stays in host memory, and the firmware's
 * second CPU pages it in on demand.  That part is a signature section (at
 * most one page) and a paged section of the size the file's paging record
 * states.  The driver copies the signature into a 4 KiB block and the paged
 * section into 32 KiB blocks of eight pages each (the last block holds the
 * rest), and tells the running image where the blocks are with one command.
 * The blocks stay allocated while the runtime image runs.
 *
 * The layout is found from the image's section list; the copy and the
 * command work on the first-generation boot memory, whose paging blocks the
 * caller allocated for the same size.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_PAGING_H
#define KERN_DRIVERS_INTEL_WIFI_PAGING_H

#include "intel-wifi-gen1-dma.h"
#include "intel-wifi-internal.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The paging command: of the long command group, 144 bytes: the flags (the
 * pages of the last block, then the enabled and the secured bits), the block
 * size as a power of two (32 KiB), the number of paged blocks, and the
 * address of every block (the signature block first) in 4 KiB units, 33 in
 * all.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (FW_PAGING_BLOCK_CMD), fw/api/paging.h (struct
 * iwl_fw_paging_cmd, NUM_OF_FW_PAGING_BLOCKS) and fw/img.h
 * (PAGING_CMD_IS_SECURED, PAGING_CMD_IS_ENABLED, BLOCK_2_EXP_SIZE,
 * PAGE_2_EXP_SIZE).
 */
#define INTEL_WIFI_PAGING_COMMAND_OPCODE	0x4fU
#define INTEL_WIFI_PAGING_COMMAND_GROUP		1U
#define INTEL_WIFI_PAGING_COMMAND_SIZE		144U
#define INTEL_WIFI_PAGING_ADDRESS_SLOTS		33U
#define INTEL_WIFI_PAGING_FLAG_SECURED		0x00000200U
#define INTEL_WIFI_PAGING_FLAG_ENABLED		0x00000100U
#define INTEL_WIFI_PAGING_BLOCK_SHIFT		15U
#define INTEL_WIFI_PAGING_PAGE_SHIFT		12U

/* The results of the paging helpers. */
enum intel_wifi_paging_result {
	INTEL_WIFI_PAGING_OK = 0,
	INTEL_WIFI_PAGING_INVALID = 1,
	INTEL_WIFI_PAGING_MISSING = 2,
	INTEL_WIFI_PAGING_MALFORMED = 3,
	INTEL_WIFI_PAGING_MEMORY = 4
};

/*
 * Where the paged part of an image lies in the file: its signature and paged
 * sections, how many 32 KiB blocks the paged section fills and how many
 * pages the last of them holds.
 */
struct intel_wifi_paging_layout {
	struct intel_wifi_section signature;
	struct intel_wifi_section paged;
	uint32_t blocks;
	uint32_t last_pages;
};

/*
 * Finds the paged part of an image of count sections in a file of
 * file_length bytes whose paging record states paging_size.
 *
 * Reports MISSING when the image has no paged-image mark or fewer than two
 * sections after it, MALFORMED for a signature larger than a page, a paged
 * section whose length is not paging_size, a size that is zero, not whole
 * pages or more blocks than the command carries, and a section outside the
 * file, and INVALID for a missing object.
 */
int drv_intel_wifi_paging_layout(const struct intel_wifi_section *sections, size_t count, size_t file_length, uint32_t paging_size, struct intel_wifi_paging_layout *layout);

/*
 * Copies the signature and the paged section of a file into the paging
 * blocks of dma, which were allocated for the layout's size.
 *
 * Reports MEMORY when dma does not hold the layout's blocks.
 */
int drv_intel_wifi_paging_fill(struct intel_wifi_gen1_dma *dma, const uint8_t *file, const struct intel_wifi_paging_layout *layout);

/*
 * Encodes the paging command for the blocks of dma into bytes
 * (INTEL_WIFI_PAGING_COMMAND_SIZE of them).
 *
 * Reports MEMORY when dma holds no paging blocks or a block's address is not
 * page-aligned or does not fit the command's 32-bit page number.
 */
int drv_intel_wifi_paging_encode(const struct intel_wifi_gen1_dma *dma, uint8_t *bytes);

#endif
