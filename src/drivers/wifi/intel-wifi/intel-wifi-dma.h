/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private DMA ownership.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_DMA_H
#define KERN_DRIVERS_INTEL_WIFI_DMA_H

#include <drivers/generic/dma.h>

#include "intel-wifi-internal.h"

/*
 * The sizes of the DMA areas prepared for one boot.
 *
 * - The scratch area is 1660 bytes; the firmware is told its size in words
 *   at its byte 4 (415).
 * - The status page is one 4 KiB page owned by the firmware; the transmit
 *   and completion tail arrays live inside it (intel-wifi-internal.h).
 * - The interrupt cause table (4 KiB, 4 KiB aligned) is allocated but never
 *   given to the device: the table is the legacy interrupt path, and this
 *   driver runs in MSI-X mode only.
 * - The command ring, its byte-count table, its slots and the external
 *   command buffer, and the two receive rings, have the sizes given in
 *   intel-wifi-trans-gen2.c.  The device's completion index is one 16-bit
 *   word, and each receive buffer is 4 KiB, which the scratch area's
 *   control flags announce.
 * - The PNVM address table holds the 64-bit address of each PNVM section
 *   copied for the running board, at most 64 entries in 512 bytes.
 * - The image loader is the 13944-byte loader record of the pinned image,
 *   and no runtime section of that image exceeds 32 KiB, which the loader
 *   checks before it copies one into DMA memory.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/pcie/iwl-context-info-v2.h (the scratch
 * area, struct iwl_prph_scratch, and the status page),
 * drivers/net/wireless/intel/iwlwifi/iwl-fh.h (rings and the 4 KiB receive
 * buffers) and drivers/net/wireless/intel/iwlwifi/fw/file.h (the image loader
 * record).
 */
#define INTEL_WIFI_SCRATCH_AREA_SIZE 1660U
#define INTEL_WIFI_STATUS_PAGE_SIZE 4096U
#define INTEL_WIFI_INTERRUPT_TABLE_SIZE 4096U
#define INTEL_WIFI_COMMAND_TFD_RING_SIZE 65536U
#define INTEL_WIFI_COMMAND_LENGTH_TABLE_SIZE 2048U
#define INTEL_WIFI_COMMAND_SLOTS_SIZE 82944U
#define INTEL_WIFI_COMMAND_EXTERNAL_SIZE 4096U
#define INTEL_WIFI_RX_TRANSFER_RING_SIZE 8192U
#define INTEL_WIFI_RX_COMPLETION_RING_SIZE 16384U
#define INTEL_WIFI_RX_STATUS_SIZE 2U
#define INTEL_WIFI_RX_BUFFER_SIZE 4096U
#define INTEL_WIFI_PNVM_ADDRESS_TABLE_SIZE 512U
#define INTEL_WIFI_LOADER_IMAGE_SIZE 13944U
#define INTEL_WIFI_FIRMWARE_SECTION_SIZE_MAX 32768U

/*
 * The sizes that differ on the generations after the AX210 family.
 *
 * - The receive completion ring of the BZ register set holds 512 completions
 *   of 4 bytes (2048 bytes) instead of 512 of 32.
 * - The image loader of the pinned images is at most 64 KiB; the exact
 *   length of each comes from its pinned image id (iml_length).
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h (struct
 * iwl_rx_completion_desc_bz) and iwl-fh.h (RX_QUEUE_SIZE).
 */
#define INTEL_WIFI_RX_COMPLETION_RING_SIZE_BZ 2048U
#define INTEL_WIFI_LOADER_IMAGE_MAX 65536U

struct intel_wifi_device;

/*
 * The three groups of runtime sections, in the order the firmware file
 * lists them between its two marks; each group has its own address list in
 * the scratch area.
 */
enum intel_wifi_dma_image_class {
	INTEL_WIFI_DMA_IMAGE_LMAC = 1,
	INTEL_WIFI_DMA_IMAGE_UMAC = 2,
	INTEL_WIFI_DMA_IMAGE_PAGING = 3
};

/* One runtime section of the image, copied into its own DMA buffer. */
struct intel_wifi_dma_image {
	struct drv_dma_buffer buffer;
	uint32_t destination;
	uint8_t image_class;
	uint8_t reserved[3];
};

/*
 * Every DMA buffer one boot of the device uses.
 *
 * The PCI transport owns one zero-initialized instance.  No member may be
 * copied after preparation because private_data belongs to the DMA mapper.
 */
struct intel_wifi_dma_resources {
	struct drv_dma_device *device;
	struct drv_dma_buffer context;
	struct drv_dma_buffer scratch;
	struct drv_dma_buffer status_page;
	struct drv_dma_buffer ict;
	struct drv_dma_buffer command_tfd;
	struct drv_dma_buffer command_byte_count;
	struct drv_dma_buffer command_slots;
	struct drv_dma_buffer command_external;
	struct drv_dma_buffer rx_transfer;
	struct drv_dma_buffer rx_completion;
	struct drv_dma_buffer rx_status;
	struct drv_dma_buffer iml;
	struct intel_wifi_dma_image firmware[INTEL_WIFI_FIRMWARE_SECTION_LIMIT];
	size_t firmware_count;
	struct drv_dma_buffer rx_buffer[INTEL_WIFI_RX_RING_SIZE];
	size_t rx_buffer_count;
	struct drv_dma_buffer pnvm_table;
	struct drv_dma_buffer pnvm[INTEL_WIFI_PNVM_SECTION_LIMIT];
	size_t pnvm_count;
	size_t pnvm_total_length;
	uint8_t boot_prepared;
	uint8_t pnvm_prepared;
	uint8_t boot_images_released;
	uint8_t reserved;

	/*
	 * 1 when drv_intel_wifi_dma_prepare_pnvm_empty() prepared a boot
	 * without PNVM sections (the scratch PNVM base and size stay 0); the
	 * PNVM doorbell is still rung.  Cleared by drv_intel_wifi_dma_release().
	 */
	uint8_t pnvm_empty;
};

/*
 * The exact sizes and the MAC types one pinned image is prepared with.
 *
 * firmware_length and loader_length are the exact lengths of the pinned
 * image and of its loader record (the pinned image id's size and
 * iml_length); completion_ring_size is
 * drv_intel_wifi_dma_rx_completion_ring_size() of the row; mac_type and
 * mac_type_alternate are the variant's (or the AX211 row's) MAC types for the
 * silicon check (mac_type_alternate 0 when there is none).  A value the
 * caller builds on its stack for one call; it owns nothing.
 */
struct intel_wifi_dma_image_limits {
	size_t firmware_length;
	size_t loader_length;
	size_t completion_ring_size;
	uint16_t mac_type;
	uint16_t mac_type_alternate;
};

/*
 * Prepares every DMA area of one boot of the AX211's pinned image: the
 * wrapper of drv_intel_wifi_dma_prepare_boot_limits() with the AX211 values
 * (image length INTEL_WIFI_FIRMWARE_SIZE, loader length
 * INTEL_WIFI_LOADER_IMAGE_SIZE, completion ring
 * INTEL_WIFI_RX_COMPLETION_RING_SIZE, MAC So or SoF) and the revision
 * widened to 32 bits.
 */
int
drv_intel_wifi_dma_prepare_boot(
	struct drv_dma_device *device,
	const uint8_t *firmware_bytes,
	size_t firmware_length,
	const struct intel_wifi_firmware_manifest *manifest,
	uint16_t hardware_revision,
	struct intel_wifi_dma_resources *resources);

/*
 * PNVM preparation is admitted only after release_boot_images records
 * an accepted ALIVE generation.  The wrapper of
 * drv_intel_wifi_dma_prepare_pnvm_length() with the AX211's PNVM file length
 * (INTEL_WIFI_PNVM_FILE_SIZE).
 */
int
drv_intel_wifi_dma_prepare_pnvm(
	const uint8_t *pnvm_bytes,
	size_t pnvm_length,
	const struct intel_wifi_pnvm_manifest *manifest,
	struct intel_wifi_dma_resources *resources);

/*
 * Reports the size of a row's receive completion ring.
 *
 * Input: row (NULL allowed).
 * Output: row->rx_ring_size x row->rx_completion_bytes (16384 for the AX211
 * row, 2048 for a BZ row); 0 for NULL or a row without completion ring
 * (rx_completion_bytes 0, the 8000 and 9000 rows).
 * Preconditions: none.  Pure.
 * Errors: none (0 is the refusal).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h
 * (struct iwl_rx_completion_desc and struct iwl_rx_completion_desc_bz).
 * Untrusted input: the product of two 16-bit fields is computed in size_t.
 */
size_t
drv_intel_wifi_dma_rx_completion_ring_size(
	const struct intel_wifi_device *row);

/*
 * Prepares every DMA area of one boot of a pinned image with the image's own
 * sizes.
 *
 * Input: device is the DMA device (must not be NULL); firmware_bytes and
 * firmware_length are the loaded image (length must equal
 * limits->firmware_length); manifest is its parse (must not be NULL; its
 * loader record must be limits->loader_length long, at most
 * INTEL_WIFI_LOADER_IMAGE_MAX); hardware_revision is the revision written as
 * the scratch MAC id (drv_intel_wifi_device_effective_revision() for Bz and
 * Bz-W); its bits 15:4 must be limits->mac_type or a non-zero
 * limits->mac_type_alternate; limits (must not be NULL); resources is a
 * zero-initialised instance (must not be NULL).
 * Output: 0 with every area of the boot prepared exactly as
 * drv_intel_wifi_dma_prepare_boot() prepares it today, except that the
 * completion ring is limits->completion_ring_size long and the scratch MAC id
 * is the le16 (uint16_t)hardware_revision at scratch byte 0 with 0 at byte 2.
 * The TOP-reset flag (bit 30 of the scratch control flags) is clear.  On
 * error every area prepared so far is released and resources is zero again.
 * Preconditions: resources owns nothing.
 * Errors: EINVAL for NULL arguments, resources that already own areas, a
 * length or loader length that differs from the limits, a loader longer than
 * INTEL_WIFI_LOADER_IMAGE_MAX, a completion ring size of 0, a section laid
 * out unlike the AX211 image's rules, or a MAC type the limits do not name;
 * EOVERFLOW for a scratch field the values do not fit; the error of a DMA
 * allocation or synchronisation (ENOMEM, EIO) otherwise.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/ctxt-info-v2.c
 * (iwl_pcie_ctxt_info_v2_alloc, the scratch area) and
 * pcie/iwl-context-info-v2.h (struct iwl_prph_scratch_version, the le16 MAC
 * id).
 * Untrusted input: every section offset and length of the manifest is checked
 * against firmware_length before a copy.
 */
int
drv_intel_wifi_dma_prepare_boot_limits(
	struct drv_dma_device *device,
	const uint8_t *firmware_bytes,
	size_t firmware_length,
	const struct intel_wifi_firmware_manifest *manifest,
	uint32_t hardware_revision,
	const struct intel_wifi_dma_image_limits *limits,
	struct intel_wifi_dma_resources *resources);

/*
 * Copies the PNVM sections of the running board into DMA memory, for a PNVM
 * of a given length.
 *
 * Input: pnvm_bytes and pnvm_length are the PNVM (a .pnvm file, or the copy
 * of the firmware file's embedded payload); expected_length is the length it
 * must have (the pinned file's size, or the embedded payload's length);
 * manifest is the selection of drv_intel_wifi_pnvm_select() (must not be
 * NULL); resources (must not be NULL).
 * Output: 0 with the sections copied and the scratch PNVM address table
 * written, as drv_intel_wifi_dma_prepare_pnvm() does today.  On error no
 * PNVM area is left prepared.
 * Preconditions: as drv_intel_wifi_dma_prepare_pnvm(): admitted only after
 * drv_intel_wifi_dma_release_boot_images() recorded an accepted ALIVE.
 * Errors: EINVAL for NULL arguments, pnvm_length != expected_length, an
 * empty section, a section outside the bytes or too many sections, a boot not
 * prepared or its boot images not yet released, or PNVM already prepared
 * (empty or not); the error of a DMA allocation or synchronisation (ENOMEM,
 * EIO) otherwise.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_pnvm_load) and pcie/ctxt-info-v2.c
 * (iwl_trans_pcie_ctx_info_v2_load_pnvm).
 * Untrusted input: every section offset and length is checked against
 * pnvm_length before a copy.
 */
int
drv_intel_wifi_dma_prepare_pnvm_length(
	const uint8_t *pnvm_bytes,
	size_t pnvm_length,
	size_t expected_length,
	const struct intel_wifi_pnvm_manifest *manifest,
	struct intel_wifi_dma_resources *resources);

/*
 * Sets or clears the TOP-reset request in the prepared scratch area.
 *
 * Input: resources (must not be NULL, with a prepared boot); enable non-zero
 * sets, zero clears bit 30 of the scratch control flags.
 * Output: 0 with the flag written and the scratch synchronised for the
 * device.  Nothing changes on error.
 * Preconditions: the boot of resources is prepared and not yet exposed to the
 * device for this pass.
 * Errors: EINVAL for a NULL resources or no prepared scratch.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/iwl-context-info-v2.h
 * (IWL_PRPH_SCRATCH_TOP_RESET) and pcie/ctxt-info-v2.c (where the flag
 * is set).
 * Untrusted input: none.
 */
int
drv_intel_wifi_dma_scratch_top_reset(
	struct intel_wifi_dma_resources *resources,
	int enable);

/*
 * Prepares a boot whose firmware gets no PNVM sections.
 *
 * Input: resources (must not be NULL).
 * Output: 0 with pnvm_empty = 1 and the scratch PNVM base and size left 0;
 * the PNVM doorbell is rung as usual afterwards.  Nothing changes on error.
 * Preconditions: a prepared boot (scratch present) and no PNVM sections
 * prepared.
 * Errors: EINVAL for a NULL resources, no prepared scratch, or PNVM sections
 * already prepared.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_pnvm_load, which rings the doorbell without a loaded section).
 * Untrusted input: none.
 */
int
drv_intel_wifi_dma_prepare_pnvm_empty(
	struct intel_wifi_dma_resources *resources);

/*
 * Call only after the exact ALIVE notification has been accepted.  This
 * retires IML and LMAC/UMAC images; paging and runtime rings remain owned.
 */
void
drv_intel_wifi_dma_release_boot_images(
	struct intel_wifi_dma_resources *resources);

void
drv_intel_wifi_dma_release(
	struct intel_wifi_dma_resources *resources);

#ifdef INTEL_WIFI_DMA_HOST_TEST
void
intel_wifi_dma_host_scrub(
	void *memory,
	size_t length);
#endif

#endif
