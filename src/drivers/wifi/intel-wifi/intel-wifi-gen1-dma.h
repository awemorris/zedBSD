/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: the DMA memory of one boot.
 *
 * The 8000 and 9000 families read and write host memory through addresses of
 * at most 36 bits.  One boot (epoch) owns:
 *
 * - a TFD ring of 256 TFDs (32 KiB, 256-byte aligned) for each of the four
 *   queues the driver uses: the command queue 0 and the data queues 1, 4 and
 *   5;
 * - the scheduler's byte-count table, 320 16-bit entries for each of the 31
 *   queues (19840 bytes, 1 KiB aligned);
 * - the keep-warm page (4 KiB, 4 KiB aligned);
 * - the command queue's 32 slots of 324 bytes (an 8-byte wide header and up to
 *   316 payload bytes) and one 4 KiB buffer for a longer payload;
 * - for each data queue, 32 frame slots of 4 KiB (128 KiB, 4 KiB aligned): the
 *   first 128 bytes of a slot hold the frame's transmit command (its header,
 *   the command and the 802.11 header), the rest the frame body;
 * - the receive side, whose shape follows the device's receive format: the
 *   8000 family's ring of 256 32-bit descriptors and 256 buffers, or the 9000
 *   family's free ring of 512 64-bit descriptors, its used ring of 512 32-bit
 *   descriptors and 512 buffers; both rings 256-byte aligned, the receive
 *   status 16 bytes (16-byte aligned), each buffer 4 KiB (4 KiB aligned);
 * - while a firmware image loads, one 128 KiB bounce buffer (16-byte aligned)
 *   each section chunk passes through;
 * - while the runtime image runs, its paging memory: a 4 KiB block for the
 *   signature section and one 32 KiB block for every eight 4 KiB pages of the
 *   paged image, at most 32, each 4 KiB aligned.
 *
 * Every buffer is zeroed when it is allocated and scrubbed when it is freed.
 * The memory must not be freed while the device may still reach it: the
 * caller releases it only after the device's bus mastering has stopped.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_GEN1_DMA_H
#define KERN_DRIVERS_INTEL_WIFI_GEN1_DMA_H

#include <drivers/generic/dma.h>

#include "intel-wifi-gen1-regs.h"

#include <stddef.h>
#include <stdint.h>

/* The queues the driver uses, and how many of them carry data. */
#define INTEL_WIFI_GEN1_DMA_QUEUES		4U
#define INTEL_WIFI_GEN1_DATA_QUEUES		3U
#define INTEL_WIFI_GEN1_COMMAND_QUEUE		0U

/*
 * The sizes and alignments named above.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (TFD_QUEUE_SIZE_MAX, TFD_QUEUE_BC_SIZE, IWL_KW_SIZE, RX_QUEUE_SIZE and
 * FH_MEM_TB_MAX_LENGTH), iwl-config.h (IWL_NUM_RBDS_NON_HE, the 9000
 * family's 512 buffers), iwl-trans.h (DEF_CMD_PAYLOAD_SIZE),
 * fw/api/txq.h (IWL_CMD_QUEUE_SIZE), fw/api/paging.h
 * (NUM_OF_FW_PAGING_BLOCKS) and fw/img.h (PAGING_BLOCK_SIZE); the ring,
 * table and status alignments from pcie/gen1_2/tx.c (iwl_pcie_tx_alloc) and
 * pcie/gen1_2/rx.c (iwl_pcie_rx_alloc).
 */
#define INTEL_WIFI_GEN1_TFD_RING_BYTES						\
	(INTEL_WIFI_GEN1_TFD_RING_SIZE * INTEL_WIFI_GEN1_TFD_SIZE)
#define INTEL_WIFI_GEN1_TFD_RING_ALIGN		256U
#define INTEL_WIFI_GEN1_BYTE_COUNT_QUEUE_BYTES				\
	(INTEL_WIFI_GEN1_BYTE_COUNT_ENTRIES * 2U)
#define INTEL_WIFI_GEN1_BYTE_COUNT_BYTES					\
	(INTEL_WIFI_GEN1_BYTE_COUNT_QUEUES * INTEL_WIFI_GEN1_BYTE_COUNT_QUEUE_BYTES)
#define INTEL_WIFI_GEN1_BYTE_COUNT_ALIGN	1024U
#define INTEL_WIFI_GEN1_KEEP_WARM_SIZE		4096U
#define INTEL_WIFI_GEN1_COMMAND_SLOTS		32U
#define INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE	324U
#define INTEL_WIFI_GEN1_COMMAND_INLINE_MAX	316U
#define INTEL_WIFI_GEN1_COMMAND_EXTERNAL_SIZE	4096U
#define INTEL_WIFI_GEN1_DATA_SLOTS		32U
/*
 * The data queue that may aggregate (queue 4, the station's QoS data of
 * TID 0) has a frame slot for every TFD of its ring, so a block-ack window
 * of 64 frames fits with room behind it; the other data queues keep
 * INTEL_WIFI_GEN1_DATA_SLOTS.  Queue 4 uses its extra slots only while it
 * aggregates (intel-wifi-trans-gen1.h).  INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX is the
 * most slots any data queue has.
 */
#define INTEL_WIFI_GEN1_AGGREGATE_QUEUE		4U
#define INTEL_WIFI_GEN1_AGGREGATE_SLOTS		256U
#define INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX	INTEL_WIFI_GEN1_AGGREGATE_SLOTS
#define INTEL_WIFI_GEN1_DATA_SLOT_SIZE		4096U
#define INTEL_WIFI_GEN1_DATA_COMMAND_MAX	128U
#define INTEL_WIFI_GEN1_DATA_BODY_MAX						\
	(INTEL_WIFI_GEN1_DATA_SLOT_SIZE - INTEL_WIFI_GEN1_DATA_COMMAND_MAX)
#define INTEL_WIFI_GEN1_DATA_SLOTS_BYTES					\
	(INTEL_WIFI_GEN1_DATA_SLOTS * INTEL_WIFI_GEN1_DATA_SLOT_SIZE)
#define INTEL_WIFI_GEN1_RX_SINGLE_RING		256U
#define INTEL_WIFI_GEN1_RX_MULTI_RING		512U
#define INTEL_WIFI_GEN1_RX_RING_ALIGN		256U
#define INTEL_WIFI_GEN1_RX_STATUS_SIZE		16U
#define INTEL_WIFI_GEN1_BOUNCE_SIZE		INTEL_WIFI_GEN1_CHUNK_MAX
#define INTEL_WIFI_GEN1_BOUNCE_ALIGN		16U
#define INTEL_WIFI_GEN1_PAGE_SIZE		4096U
#define INTEL_WIFI_GEN1_PAGING_BLOCK_PAGES	8U
#define INTEL_WIFI_GEN1_PAGING_BLOCK_SIZE	32768U
#define INTEL_WIFI_GEN1_PAGING_BLOCKS_MAX	32U

/*
 * The DMA memory of one boot of a first-generation device.
 *
 * The transport owns one zero-initialized instance.  No buffer may be copied
 * out of it because the DMA mapper keeps its private data inside.
 *
 * tfd[n] is the ring of the n-th queue the driver uses (queues 0, 1, 4 and 5;
 * drv_intel_wifi_gen1_dma_queue_index maps them); data_slots[n - 1] holds the
 * frame slots of the same data queue.  rx_ring is the 8000
 * family's descriptor ring or the 9000 family's free ring; rx_used exists for
 * the 9000 family only.  rx_buffer_count is how many buffers are allocated,
 * paging_count how many paging blocks (the signature block included).
 */
struct intel_wifi_gen1_dma {
	struct drv_dma_device *device;
	struct drv_dma_buffer tfd[INTEL_WIFI_GEN1_DMA_QUEUES];
	struct drv_dma_buffer byte_count;
	struct drv_dma_buffer keep_warm;
	struct drv_dma_buffer command_slots;
	struct drv_dma_buffer command_external;
	struct drv_dma_buffer data_slots[INTEL_WIFI_GEN1_DATA_QUEUES];
	struct drv_dma_buffer rx_ring;
	struct drv_dma_buffer rx_used;
	struct drv_dma_buffer rx_status;
	struct drv_dma_buffer rx_buffer[INTEL_WIFI_GEN1_RX_MULTI_RING];
	size_t rx_buffer_count;
	struct drv_dma_buffer bounce;
	struct drv_dma_buffer paging[1U + INTEL_WIFI_GEN1_PAGING_BLOCKS_MAX];
	size_t paging_count;
	uint32_t paging_last_pages;
	uint8_t rx_format;
	uint8_t prepared;
};

/*
 * Allocates the rings, tables and receive buffers of one boot for a receive
 * format (enum intel_wifi_rx_format, single or multi queue) on a DMA device.
 * On failure every buffer allocated so far is released and dma is zero.
 */
int drv_intel_wifi_gen1_dma_prepare(struct intel_wifi_gen1_dma *dma, struct drv_dma_device *device, uint8_t rx_format);

/* Allocates the bounce buffer of a firmware load. */
int drv_intel_wifi_gen1_dma_bounce_allocate(struct intel_wifi_gen1_dma *dma);

/* Releases the bounce buffer once the load has ended. */
void drv_intel_wifi_gen1_dma_bounce_release(struct intel_wifi_gen1_dma *dma);

/*
 * Allocates the paging memory of a runtime image whose paged part is
 * paging_size bytes (a nonzero multiple of 4 KiB, at most 32 blocks).
 */
int drv_intel_wifi_gen1_dma_paging_allocate(struct intel_wifi_gen1_dma *dma, uint32_t paging_size);

/* Releases every buffer of the boot and returns dma to zero. */
void drv_intel_wifi_gen1_dma_release(struct intel_wifi_gen1_dma *dma);

/* Gives the tfd[] index of a queue the driver uses, or -1. */
int drv_intel_wifi_gen1_dma_queue_index(unsigned queue);

/*
 * Reports how many frame slots (of INTEL_WIFI_GEN1_DATA_SLOT_SIZE bytes)
 * the data queue queue has: INTEL_WIFI_GEN1_AGGREGATE_SLOTS for
 * INTEL_WIFI_GEN1_AGGREGATE_QUEUE, INTEL_WIFI_GEN1_DATA_SLOTS for the other
 * data queues (1 and 5), and 0 for the command queue and any queue the
 * driver does not use.  drv_intel_wifi_gen1_dma_prepare() sizes
 * data_slots[n - 1] by it.  Both counts are powers of two, so a TFD index
 * i uses slot i & (count - 1).
 */
size_t drv_intel_wifi_gen1_dma_data_slot_count(unsigned queue);

#endif
