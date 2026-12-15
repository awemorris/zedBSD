/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: allocation and release of the
 * DMA memory of one boot (the layout and its sizes are in
 * intel-wifi-gen1-dma.h).
 */

#include "intel-wifi-gen1-dma.h"
#include "intel-wifi-devices.h"
#include "intel-wifi-internal.h"
#include "intel-wifi-trans.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/* The queue numbers behind tfd[0] to tfd[3]. */
static const uint8_t iwifi_gen1_dma_queues[INTEL_WIFI_GEN1_DMA_QUEUES] = {
	0U, 1U, 4U, 5U
};

static int iwifi_gen1_dma_allocate(struct intel_wifi_gen1_dma *dma, struct drv_dma_buffer *buffer, size_t size, size_t alignment);
static int iwifi_gen1_dma_rings_allocate(struct intel_wifi_gen1_dma *dma);
static int iwifi_gen1_dma_rx_allocate(struct intel_wifi_gen1_dma *dma);
static void iwifi_gen1_dma_free(struct intel_wifi_gen1_dma *dma, struct drv_dma_buffer *buffer);
static void iwifi_gen1_dma_paging_free(struct intel_wifi_gen1_dma *dma);

/*
 * Allocates the rings, tables and receive buffers of one boot.
 */
int
drv_intel_wifi_gen1_dma_prepare(
	struct intel_wifi_gen1_dma *dma,
	struct drv_dma_device *device,
	uint8_t rx_format)
{
	int result;

	/* Refuses missing objects and a receive format of another transport. */
	if (dma == NULL || device == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	if (rx_format != INTEL_WIFI_RX_SINGLE_QUEUE &&
	    rx_format != INTEL_WIFI_RX_MULTI_QUEUE) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Refuses memory that is still held. */
	if (dma->device != NULL)
		return INTEL_WIFI_TRANS_ORDER;

	/* Starts from no buffer at all. */
	kern_memset(dma, 0, sizeof(*dma));
	dma->device = device;
	dma->rx_format = rx_format;

	/* Allocates the transmit side and the command slots. */
	result = iwifi_gen1_dma_rings_allocate(dma);
	if (result != INTEL_WIFI_TRANS_OK) {
		drv_intel_wifi_gen1_dma_release(dma);
		return result;
	}

	/* Allocates the receive side. */
	result = iwifi_gen1_dma_rx_allocate(dma);
	if (result != INTEL_WIFI_TRANS_OK) {
		drv_intel_wifi_gen1_dma_release(dma);
		return result;
	}

	/* Succeeded: the boot's memory is held until the release. */
	dma->prepared = 1U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Allocates the bounce buffer of a firmware load.
 */
int
drv_intel_wifi_gen1_dma_bounce_allocate(
	struct intel_wifi_gen1_dma *dma)
{
	int result;

	/* Requires prepared memory and no bounce buffer yet. */
	if (dma == NULL || !dma->prepared)
		return INTEL_WIFI_TRANS_INVALID;
	if (dma->bounce.address != NULL)
		return INTEL_WIFI_TRANS_ORDER;

	/* Allocates the buffer. */
	result = iwifi_gen1_dma_allocate(dma, &dma->bounce,
					 INTEL_WIFI_GEN1_BOUNCE_SIZE,
					 INTEL_WIFI_GEN1_BOUNCE_ALIGN);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Releases the bounce buffer once the load has ended.
 */
void
drv_intel_wifi_gen1_dma_bounce_release(
	struct intel_wifi_gen1_dma *dma)
{
	/* Nothing to release without prepared memory. */
	if (dma == NULL || dma->device == NULL)
		return;

	/* Scrubs and frees the buffer. */
	iwifi_gen1_dma_free(dma, &dma->bounce);
}

/*
 * Allocates the paging memory of a runtime image.
 */
int
drv_intel_wifi_gen1_dma_paging_allocate(
	struct intel_wifi_gen1_dma *dma,
	uint32_t paging_size)
{
	uint32_t pages;
	uint32_t blocks;
	size_t index;
	int result;

	/* Requires prepared memory without paging memory yet. */
	if (dma == NULL || !dma->prepared)
		return INTEL_WIFI_TRANS_INVALID;
	if (dma->paging_count != 0U)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses an empty paged part, a partial page and too many blocks. */
	if (paging_size == 0U || paging_size % INTEL_WIFI_GEN1_PAGE_SIZE != 0U)
		return INTEL_WIFI_TRANS_INVALID;
	pages = paging_size / INTEL_WIFI_GEN1_PAGE_SIZE;
	blocks = (pages + INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES - 1U) /
		 INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES;
	if (blocks > INTEL_WIFI_GEN1_PAGING_BLOCKS_MAX)
		return INTEL_WIFI_TRANS_INVALID;

	/* Allocates the signature block. */
	result = iwifi_gen1_dma_allocate(dma, &dma->paging[0],
					 INTEL_WIFI_GEN1_PAGE_SIZE,
					 INTEL_WIFI_GEN1_PAGE_SIZE);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	dma->paging_count = 1U;

	/* Allocates one full block for every eight pages, the last one too. */
	for (index = 1U; index <= blocks; index++) {
		result = iwifi_gen1_dma_allocate(dma, &dma->paging[index],
						 INTEL_WIFI_GEN1_PAGING_BLOCK_SIZE,
						 INTEL_WIFI_GEN1_PAGE_SIZE);
		if (result != INTEL_WIFI_TRANS_OK) {
			iwifi_gen1_dma_paging_free(dma);
			return result;
		}

		dma->paging_count = index + 1U;
	}

	/* Succeeded: the pages the last block holds are kept for the command. */
	dma->paging_last_pages = pages - INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES * (blocks - 1U);
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Releases every buffer of the boot and returns dma to zero.
 */
void
drv_intel_wifi_gen1_dma_release(
	struct intel_wifi_gen1_dma *dma)
{
	size_t count;
	size_t index;

	/* Nothing to release without memory. */
	if (dma == NULL)
		return;

	/* Memory without a device holds no buffer. */
	if (dma->device == NULL) {
		kern_memset(dma, 0, sizeof(*dma));
		return;
	}

	/* Releases the paging blocks and the bounce buffer. */
	iwifi_gen1_dma_paging_free(dma);
	iwifi_gen1_dma_free(dma, &dma->bounce);

	/* Releases the receive buffers, last first. */
	count = dma->rx_buffer_count;
	while (count != 0U) {
		count--;
		iwifi_gen1_dma_free(dma, &dma->rx_buffer[count]);
	}

	/* Releases the receive rings and status. */
	iwifi_gen1_dma_free(dma, &dma->rx_status);
	iwifi_gen1_dma_free(dma, &dma->rx_used);
	iwifi_gen1_dma_free(dma, &dma->rx_ring);

	/* Releases the frame slots of the data queues, last first. */
	index = INTEL_WIFI_GEN1_DATA_QUEUES;
	while (index != 0U) {
		index--;
		iwifi_gen1_dma_free(dma, &dma->data_slots[index]);
	}

	/* Releases the command buffers, the tables and the TFD rings. */
	iwifi_gen1_dma_free(dma, &dma->command_external);
	iwifi_gen1_dma_free(dma, &dma->command_slots);
	iwifi_gen1_dma_free(dma, &dma->keep_warm);
	iwifi_gen1_dma_free(dma, &dma->byte_count);

	/* Releases every TFD ring, last first. */
	index = INTEL_WIFI_GEN1_DMA_QUEUES;
	while (index != 0U) {
		index--;
		iwifi_gen1_dma_free(dma, &dma->tfd[index]);
	}

	/* Forgets the device. */
	kern_memset(dma, 0, sizeof(*dma));
}

/*
 * Gives the tfd[] index of a queue the driver uses, or -1.
 */
int
drv_intel_wifi_gen1_dma_queue_index(
	unsigned queue)
{
	unsigned index;

	/* Finds the queue among the four. */
	for (index = 0U; index < INTEL_WIFI_GEN1_DMA_QUEUES; index++) {
		if (iwifi_gen1_dma_queues[index] == queue)
			return (int)index;
	}

	/* The driver does not use this queue. */
	return -1;
}

/*
 * Reports the frame slot count of a data queue (see the header for the
 * contract).
 */
size_t
drv_intel_wifi_gen1_dma_data_slot_count(
	unsigned queue)
{
	int index;

	/* The command queue and a queue the driver does not use have no frame slot. */
	index = drv_intel_wifi_gen1_dma_queue_index(queue);
	if (index < 1)
		return 0U;

	/* The queue that may aggregate has a slot for every TFD of its ring. */
	if (queue == INTEL_WIFI_GEN1_AGGREGATE_QUEUE)
		return INTEL_WIFI_GEN1_AGGREGATE_SLOTS;

	/* Every other data queue keeps the base number. */
	return INTEL_WIFI_GEN1_DATA_SLOTS;
}

/*
 * Allocates one zeroed coherent buffer of an exact size and alignment that
 * the device reaches with 36 address bits.
 */
static int
iwifi_gen1_dma_allocate(
	struct intel_wifi_gen1_dma *dma,
	struct drv_dma_buffer *buffer,
	size_t size,
	size_t alignment)
{
	uint64_t limit;
	int error;

	/* Allocates the buffer. */
	error = drv_dma_alloc_coherent(dma->device, size, alignment, buffer);
	if (error != 0) {
		kern_memset(buffer, 0, sizeof(*buffer));
		return INTEL_WIFI_TRANS_FULL;
	}

	/*
	 * Frees a buffer of another size, misaligned, or ending beyond what 36
	 * address bits reach.
	 */
	limit = (uint64_t)1U << INTEL_WIFI_GEN1_ADDRESS_BITS;
	if (buffer->address == NULL ||
	    buffer->size != size ||
	    buffer->device_address >= limit ||
	    limit - buffer->device_address < (uint64_t)size ||
	    (buffer->device_address & (uint64_t)(alignment - 1U)) != 0U) {
		/* Clears what was allocated before it is freed. */
		if (buffer->address != NULL && buffer->size != 0U)
			drv_intel_wifi_scrub(buffer->address, buffer->size);
		drv_dma_free_coherent(dma->device, buffer);
		kern_memset(buffer, 0, sizeof(*buffer));
		return INTEL_WIFI_TRANS_IO;
	}

	/* Succeeded: the buffer starts zeroed. */
	kern_memset(buffer->address, 0, buffer->size);
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Allocates the four TFD rings, the byte-count table, the keep-warm page, the
 * command queue's buffers and the data queues' frame slots.
 */
static int
iwifi_gen1_dma_rings_allocate(
	struct intel_wifi_gen1_dma *dma)
{
	size_t index;
	size_t slots;
	int result;

	/* Allocates one TFD ring for each queue the driver uses. */
	for (index = 0U; index < INTEL_WIFI_GEN1_DMA_QUEUES; index++) {
		result = iwifi_gen1_dma_allocate(dma, &dma->tfd[index],
						 INTEL_WIFI_GEN1_TFD_RING_BYTES,
						 INTEL_WIFI_GEN1_TFD_RING_ALIGN);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Allocates the byte-count table. */
	result = iwifi_gen1_dma_allocate(dma, &dma->byte_count,
					 INTEL_WIFI_GEN1_BYTE_COUNT_BYTES,
					 INTEL_WIFI_GEN1_BYTE_COUNT_ALIGN);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Allocates the keep-warm page. */
	result = iwifi_gen1_dma_allocate(dma, &dma->keep_warm,
					 INTEL_WIFI_GEN1_KEEP_WARM_SIZE,
					 INTEL_WIFI_GEN1_KEEP_WARM_SIZE);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Allocates the command slots and the buffer of a longer payload. */
	result = iwifi_gen1_dma_allocate(dma, &dma->command_slots,
					 INTEL_WIFI_GEN1_COMMAND_SLOTS *
					 INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE,
					 INTEL_WIFI_GEN1_BOUNCE_ALIGN);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	result = iwifi_gen1_dma_allocate(dma, &dma->command_external,
					 INTEL_WIFI_GEN1_COMMAND_EXTERNAL_SIZE,
					 INTEL_WIFI_GEN1_PAGE_SIZE);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/*
	 * Allocates the frame slots of each data queue, as many as the queue
	 * has (drv_intel_wifi_gen1_dma_data_slot_count).
	 *
	 * Values referenced: Linux 7.2
	 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
	 * (iwl_pcie_txq_alloc: a data queue keeps one entry and one first
	 * buffer for each slot of its window).
	 */
	for (index = 0U; index < INTEL_WIFI_GEN1_DATA_QUEUES; index++) {
		/* data_slots[n] belongs to the queue of tfd[n + 1]. */
		slots = drv_intel_wifi_gen1_dma_data_slot_count(
			iwifi_gen1_dma_queues[index + 1U]);
		result = iwifi_gen1_dma_allocate(dma, &dma->data_slots[index],
						 slots * INTEL_WIFI_GEN1_DATA_SLOT_SIZE,
						 INTEL_WIFI_GEN1_PAGE_SIZE);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Allocates the receive rings, the receive status and the receive buffers of
 * the device's receive format.
 */
static int
iwifi_gen1_dma_rx_allocate(
	struct intel_wifi_gen1_dma *dma)
{
	size_t buffers;
	size_t index;
	int result;

	/* Allocates the 8000 family's descriptor ring. */
	if (dma->rx_format == INTEL_WIFI_RX_SINGLE_QUEUE) {
		buffers = INTEL_WIFI_GEN1_RX_SINGLE_RING;
		result = iwifi_gen1_dma_allocate(dma, &dma->rx_ring,
						 INTEL_WIFI_GEN1_RX_SINGLE_RING * 4U,
						 INTEL_WIFI_GEN1_RX_RING_ALIGN);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	} else {
		/* Allocates the 9000 family's free and used rings. */
		buffers = INTEL_WIFI_GEN1_RX_MULTI_RING;
		result = iwifi_gen1_dma_allocate(dma, &dma->rx_ring,
						 INTEL_WIFI_GEN1_RX_MULTI_RING * 8U,
						 INTEL_WIFI_GEN1_RX_RING_ALIGN);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
		result = iwifi_gen1_dma_allocate(dma, &dma->rx_used,
						 INTEL_WIFI_GEN1_RX_MULTI_RING * 4U,
						 INTEL_WIFI_GEN1_RX_RING_ALIGN);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Allocates the receive status. */
	result = iwifi_gen1_dma_allocate(dma, &dma->rx_status,
					 INTEL_WIFI_GEN1_RX_STATUS_SIZE,
					 INTEL_WIFI_GEN1_RX_STATUS_SIZE);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Allocates every receive buffer; the count says how many to free. */
	for (index = 0U; index < buffers; index++) {
		result = iwifi_gen1_dma_allocate(dma, &dma->rx_buffer[index],
						 INTEL_WIFI_GEN1_RX_BUFFER_SIZE,
						 INTEL_WIFI_GEN1_RX_BUFFER_SIZE);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;

		dma->rx_buffer_count = index + 1U;
	}

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Scrubs and frees one buffer, and forgets it.
 */
static void
iwifi_gen1_dma_free(
	struct intel_wifi_gen1_dma *dma,
	struct drv_dma_buffer *buffer)
{
	/* Only an allocated buffer is scrubbed and freed. */
	if (buffer->address != NULL) {
		drv_intel_wifi_scrub(buffer->address, buffer->size);
		drv_dma_free_coherent(dma->device, buffer);
	}

	/* Forgets the buffer. */
	kern_memset(buffer, 0, sizeof(*buffer));
}

/*
 * Frees the paging blocks, last first.
 */
static void
iwifi_gen1_dma_paging_free(
	struct intel_wifi_gen1_dma *dma)
{
	size_t count;

	/* Frees every allocated block. */
	count = dma->paging_count;
	while (count != 0U) {
		count--;
		iwifi_gen1_dma_free(dma, &dma->paging[count]);
	}

	/* No paging memory is held any longer. */
	dma->paging_count = 0U;
	dma->paging_last_pages = 0U;
}
