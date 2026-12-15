/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: the receive side.
 *
 * The 8000 family has one receive queue: a ring of 256 descriptors, each the
 * address of a 4 KiB buffer, which the device fills in ring order and closes
 * by advancing the 12-bit closed index of the receive status.  The 9000
 * family's queue 0 has two rings of 512: the host gives buffers through the
 * free ring (address | buffer id), and the device names each filled buffer
 * by its id in the used ring, whose closed index the receive status holds.
 *
 * The host keeps every buffer it does not give to the device in a FIFO and
 * gives buffers back as soon as their packets have been read, so the device
 * holds at most the ring size less one.  It tells the device the new write
 * index in steps of 8, as the device reads descriptors 8 at a time.  A
 * buffer holds one or more packets (intel-wifi-gen1-desc.c).
 */

#include "intel-wifi-gen1-desc.h"
#include "intel-wifi-trans-gen1.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The 9000 family's receive configuration: the DMA enabled with 4 KiB
 * buffers, the 4-to-8 minimum fill, large frames dropped and 512
 * descriptors; snooping of the receive and service DMA with queue 0 the
 * default, and 128-byte chunks on a discrete device; queue 0 active and its
 * interrupt enabled.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (RFH_DMA_EN_ENABLE_VAL, RFH_RXF_DMA_RB_SIZE_4K, RFH_RXF_DMA_MIN_RB_4_8,
 * RFH_RXF_DMA_DROP_TOO_LARGE_MASK, RFH_RXF_DMA_RBDCB_SIZE_512,
 * RFH_GEN_CFG_RFH_DMA_SNOOP, RFH_GEN_CFG_SERVICE_DMA_SNOOP and
 * RFH_GEN_CFG_RB_CHUNK_SIZE) and pcie/gen1_2/rx.c (iwl_pcie_rx_mq_hw_init:
 * the active queue and its interrupt).
 */
#define IWIFI_GEN1_RX_DMA_CONFIG						\
	(0x80000000U | 0x00040000U | 0x03000000U | 0x04000000U | 0x00900000U)
#define IWIFI_GEN1_RX_GENERAL_SNOOP		0x00000003U
#define IWIFI_GEN1_RX_GENERAL_CHUNK_128		0x00000010U
#define IWIFI_GEN1_RX_ACTIVE_QUEUE0		0x00010001U

/* The low byte of the dword holding the interrupt coalescing register. */
#define IWIFI_GEN1_COALESCING_BYTE		0x000000ffU

/* The address of the receive status in the 8000 family's register (>> 4). */
#define IWIFI_GEN1_RX_STATUS_SHIFT		4U
#define IWIFI_GEN1_RX_RING_SHIFT		8U

/*
 * The write index the device is told is a multiple of 8.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rxq_inc_wr_ptr: the index rounded down to 8).
 */
#define IWIFI_GEN1_RX_WRITE_STEP_MASK		0xfff8U

static int iwifi_gen1_rx_registers(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_rx_single_registers(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_rx_multi_registers(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_rx_prph_write64(struct intel_wifi_trans_gen1 *gen1, uint32_t address, uint64_t value);
static int iwifi_gen1_rx_coalescing(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_rx_replenish(struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_rx_take(struct intel_wifi_trans_gen1 *gen1);
static void iwifi_gen1_rx_give_back(struct intel_wifi_trans_gen1 *gen1, uint16_t rb);

/*
 * Starts the receive side on the memory of the running boot.
 */
int
drv_intel_wifi_trans_gen1_rx_init(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_gen1_dma *dma;
	uint16_t rb;
	int result;

	/* Refuses an unprepared transport and memory of another format. */
	if (gen1 == NULL || gen1->mmio == NULL || gen1->device == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	dma = gen1->dma;
	if (dma == NULL || !dma->prepared || dma->rx_format != gen1->device->rx_format)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a powered device. */
	if (!gen1->hardware_started)
		return INTEL_WIFI_TRANS_ORDER;

	/* Every buffer starts with the host, in order; the rings start empty. */
	gen1->rx_started = 0U;
	gen1->rx_ring_size = (uint16_t)dma->rx_buffer_count;
	gen1->rx_read = 0U;
	gen1->rx_write = 0U;
	gen1->rx_published = 0U;
	gen1->rx_device_owned = 0U;
	gen1->rx_free_head = 0U;
	gen1->rx_free_count = gen1->rx_ring_size;
	gen1->rx_current_rb = INTEL_WIFI_GEN1_RB_NONE;
	gen1->rx_current_offset = 0U;

	/* Lists every buffer as the host's. */
	for (rb = 0U; rb < gen1->rx_ring_size; rb++) {
		gen1->rx_free[rb] = rb;
		gen1->rx_owner[rb] = 0U;
		gen1->rx_slot_rb[rb] = INTEL_WIFI_GEN1_RB_NONE;
	}

	/* Clears the rings and the status the device writes. */
	kern_memset(dma->rx_ring.address, 0, dma->rx_ring.size);
	if (dma->rx_used.address != NULL)
		kern_memset(dma->rx_used.address, 0, dma->rx_used.size);
	kern_memset(dma->rx_status.address, 0, dma->rx_status.size);

	/* Tells the device where the rings are. */
	result = iwifi_gen1_rx_registers(gen1);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Sets the interrupt coalescing. */
	result = iwifi_gen1_rx_coalescing(gen1);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Gives the device every buffer it may hold. */
	gen1->rx_started = 1U;
	result = iwifi_gen1_rx_replenish(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->rx_started = 0U;
		return result;
	}

	/* Succeeded: the device may fill the buffers. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Copies the next received packet.
 */
int
drv_intel_wifi_trans_gen1_rx_next_packet(
	struct intel_wifi_trans_gen1 *gen1,
	uint8_t *bytes,
	size_t capacity,
	size_t *length)
{
	const uint8_t *buffer;
	size_t packet_offset;
	size_t packet_length;
	unsigned steps;
	int result;

	/* Refuses missing arguments. */
	if (gen1 == NULL || bytes == NULL || capacity == 0U || length == NULL)
		return INTEL_WIFI_TRANS_INVALID;
	*length = 0U;

	/* Requires a started receive side that has not failed. */
	if (gen1->failed)
		return INTEL_WIFI_TRANS_FAILED;
	if (!gen1->rx_started)
		return INTEL_WIFI_TRANS_ORDER;

	/*
	 * Reads packets from the current buffer, gives used-up buffers back and
	 * takes the next closed one; the steps are bounded so a device that keeps
	 * closing empty buffers cannot hold the caller.
	 */
	for (steps = 0U; steps <= 2U * (unsigned)gen1->rx_ring_size; steps++) {
		/* Takes the next closed buffer when none is being read. */
		if (gen1->rx_current_rb == INTEL_WIFI_GEN1_RB_NONE) {
			result = iwifi_gen1_rx_take(gen1);
			if (result != INTEL_WIFI_TRANS_OK)
				return result;
		}

		/* Finds the next packet of the buffer. */
		buffer = gen1->dma->rx_buffer[gen1->rx_current_rb].address;
		result = drv_intel_wifi_gen1_rb_next(buffer,
						     INTEL_WIFI_GEN1_RX_BUFFER_SIZE,
						     &gen1->rx_current_offset,
						     &packet_offset,
						     &packet_length);

		/* The buffer is used up: back to the device. */
		if (result == INTEL_WIFI_MISSING) {
			iwifi_gen1_rx_give_back(gen1, gen1->rx_current_rb);
			gen1->rx_current_rb = INTEL_WIFI_GEN1_RB_NONE;
			result = iwifi_gen1_rx_replenish(gen1);
			if (result != INTEL_WIFI_TRANS_OK)
				return result;
			continue;
		}
		if (result != INTEL_WIFI_SUCCESS)
			return INTEL_WIFI_TRANS_IO;

		/* Drops a packet longer than the caller's room. */
		if (packet_length > capacity)
			return INTEL_WIFI_TRANS_FULL;

		/* Succeeded: bytes holds the packet. */
		kern_memcpy(bytes, buffer + packet_offset, packet_length);
		*length = packet_length;
		return INTEL_WIFI_TRANS_OK;
	}

	/* Nothing more this time; the next call goes on. */
	return INTEL_WIFI_TRANS_STALE;
}

/* Writes the receive registers of the device's format, the device held awake. */
static int
iwifi_gen1_rx_registers(
	struct intel_wifi_trans_gen1 *gen1)
{
	int release_result;
	int result;

	/* Holds the device awake. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Writes the registers of the format. */
	if (gen1->device->rx_format == INTEL_WIFI_RX_MULTI_QUEUE)
		result = iwifi_gen1_rx_multi_registers(gen1);
	else
		result = iwifi_gen1_rx_single_registers(gen1);

	/* Lets the device sleep again. */
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);

	/* Reports the first failure. */
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	release_result = drv_intel_wifi_trans_gen1_from_mmio(release_result);
	if (release_result != INTEL_WIFI_TRANS_OK)
		return release_result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * The 8000 family: the channel stopped, its indices and flush cleared, the
 * ring and the status given, then the channel started.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rx_hw_init: the order of the writes).
 */
static int
iwifi_gen1_rx_single_registers(
	struct intel_wifi_trans_gen1 *gen1)
{
	static const uint32_t cleared[] = {
		INTEL_WIFI_GEN1_RX_CONFIG,
		INTEL_WIFI_GEN1_RX_CONFIG_WRITE,
		INTEL_WIFI_GEN1_RX_FLUSH,
		INTEL_WIFI_GEN1_RX_READ,
		INTEL_WIFI_GEN1_RX_WRITE
	};
	const struct intel_wifi_gen1_dma *dma;
	size_t index;
	int result;

	/* Stops the channel and clears its indices. */
	for (index = 0U; index < sizeof(cleared) / sizeof(cleared[0]); index++) {
		result = drv_intel_wifi_trans_gen1_csr_write(gen1, cleared[index], 0U);
		if (result != INTEL_WIFI_TRANS_OK)
			return result;
	}

	/* Gives the ring and the status. */
	dma = gen1->dma;
	result = drv_intel_wifi_trans_gen1_csr_write(
		gen1, INTEL_WIFI_GEN1_RX_RING_BASE,
		(uint32_t)(dma->rx_ring.device_address >> IWIFI_GEN1_RX_RING_SHIFT));
	if (result != INTEL_WIFI_TRANS_OK)
		return result;
	result = drv_intel_wifi_trans_gen1_csr_write(
		gen1, INTEL_WIFI_GEN1_RX_STATUS_POINTER,
		(uint32_t)(dma->rx_status.device_address >> IWIFI_GEN1_RX_STATUS_SHIFT));
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Starts the channel. */
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_RX_CONFIG,
						     INTEL_WIFI_GEN1_RX_CONFIG_RUNNING);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * The 9000 family: the DMA and the queue stopped, the three rings given and
 * their indices cleared, then the DMA, the general configuration and the
 * queue started.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rx_mq_hw_init: the order of the writes).
 */
static int
iwifi_gen1_rx_multi_registers(
	struct intel_wifi_trans_gen1 *gen1)
{
	static const uint32_t cleared[] = {
		INTEL_WIFI_GEN1_PRPH_RX_FREE_WRITE,
		INTEL_WIFI_GEN1_PRPH_RX_FREE_READ,
		INTEL_WIFI_GEN1_PRPH_RX_USED_WRITE
	};
	const struct intel_wifi_gen1_dma *dma;
	uint32_t general;
	size_t index;
	int result;

	/* Stops the DMA and the queue. */
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio,
						  INTEL_WIFI_GEN1_PRPH_RX_DMA, 0U);
	if (result == INTEL_WIFI_MMIO_OK) {
		result = drv_intel_wifi_mmio_prph_write32(
			gen1->mmio, INTEL_WIFI_GEN1_PRPH_RX_ACTIVE, 0U);
	}
	result = drv_intel_wifi_trans_gen1_from_mmio(result);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Gives the free ring, the used ring and the status. */
	dma = gen1->dma;
	result = iwifi_gen1_rx_prph_write64(gen1, INTEL_WIFI_GEN1_PRPH_RX_FREE_BASE,
					    dma->rx_ring.device_address);
	if (result == INTEL_WIFI_TRANS_OK) {
		result = iwifi_gen1_rx_prph_write64(gen1,
						    INTEL_WIFI_GEN1_PRPH_RX_USED_BASE,
						    dma->rx_used.device_address);
	}
	if (result == INTEL_WIFI_TRANS_OK) {
		result = iwifi_gen1_rx_prph_write64(gen1,
						    INTEL_WIFI_GEN1_PRPH_RX_STATUS_BASE,
						    dma->rx_status.device_address);
	}
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Clears the indices. */
	for (index = 0U; index < sizeof(cleared) / sizeof(cleared[0]); index++) {
		result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, cleared[index], 0U);
		if (result != INTEL_WIFI_MMIO_OK)
			return drv_intel_wifi_trans_gen1_from_mmio(result);
	}

	/* Starts the DMA; a discrete device moves 128-byte chunks. */
	general = IWIFI_GEN1_RX_GENERAL_SNOOP;
	if (!gen1->device->integrated)
		general |= IWIFI_GEN1_RX_GENERAL_CHUNK_128;
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_RX_DMA,
						  IWIFI_GEN1_RX_DMA_CONFIG);
	if (result == INTEL_WIFI_MMIO_OK) {
		result = drv_intel_wifi_mmio_prph_write32(
			gen1->mmio, INTEL_WIFI_GEN1_PRPH_RX_GENERAL, general);
	}
	if (result == INTEL_WIFI_MMIO_OK) {
		result = drv_intel_wifi_mmio_prph_write32(
			gen1->mmio, INTEL_WIFI_GEN1_PRPH_RX_ACTIVE,
			IWIFI_GEN1_RX_ACTIVE_QUEUE0);
	}
	result = drv_intel_wifi_trans_gen1_from_mmio(result);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/* Writes a 64-bit periphery register, the low word first. */
static int
iwifi_gen1_rx_prph_write64(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t address,
	uint64_t value)
{
	int result;

	/* Writes the two words. */
	result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, address, (uint32_t)value);
	if (result == INTEL_WIFI_MMIO_OK) {
		result = drv_intel_wifi_mmio_prph_write32(gen1->mmio, address + 4U,
							  (uint32_t)(value >> 32));
	}
	result = drv_intel_wifi_trans_gen1_from_mmio(result);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Sets the interrupt coalescing byte; the MMIO layer writes whole dwords, so
 * the other bytes of its dword are written back as read.
 */
static int
iwifi_gen1_rx_coalescing(
	struct intel_wifi_trans_gen1 *gen1)
{
	uint32_t value;
	int result;

	/* Reads the dword. */
	result = drv_intel_wifi_trans_gen1_csr_read(gen1, INTEL_WIFI_GEN1_INT_COALESCING,
						    &value);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Writes the coalescing byte into it. */
	value = (value & ~IWIFI_GEN1_COALESCING_BYTE) |
		INTEL_WIFI_GEN1_INT_COALESCING_DEFAULT;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_INT_COALESCING,
						     value);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Gives the device the host's buffers while it holds fewer than the ring size
 * less one, and tells it the write index rounded down to 8 when that moved.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rxq_restock and iwl_pcie_rxmq_restock).
 */
static int
iwifi_gen1_rx_replenish(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_gen1_dma *dma;
	uint8_t *ring;
	uint32_t write_register;
	uint16_t mask;
	uint16_t published;
	uint16_t rb;
	int result;

	/* Fills one ring entry per buffer, oldest buffer first. */
	dma = gen1->dma;
	ring = dma->rx_ring.address;
	mask = (uint16_t)(gen1->rx_ring_size - 1U);
	while (gen1->rx_free_count != 0U &&
	       gen1->rx_device_owned < gen1->rx_ring_size - 1U) {
		/* Takes the oldest buffer the host holds. */
		rb = gen1->rx_free[gen1->rx_free_head];
		gen1->rx_free_head = (uint16_t)((gen1->rx_free_head + 1U) & mask);
		gen1->rx_free_count--;

		/* The 9000 family's free entry carries the buffer's id, its index + 1. */
		if (gen1->device->rx_format == INTEL_WIFI_RX_MULTI_QUEUE) {
			result = drv_intel_wifi_gen1_free_encode(
				ring + 8U * (size_t)gen1->rx_write,
				dma->rx_buffer[rb].device_address, (uint16_t)(rb + 1U));
		} else {
			result = drv_intel_wifi_gen1_rbd_encode(
				ring + 4U * (size_t)gen1->rx_write,
				dma->rx_buffer[rb].device_address);
		}
		if (result != INTEL_WIFI_SUCCESS) {
			gen1->failed = 1U;
			return INTEL_WIFI_TRANS_IO;
		}

		/* The device holds the buffer now. */
		gen1->rx_slot_rb[gen1->rx_write] = rb;
		gen1->rx_owner[rb] = 1U;
		gen1->rx_device_owned++;
		gen1->rx_write = (uint16_t)((gen1->rx_write + 1U) & mask);
	}

	/* The device reads descriptors 8 at a time: nothing to tell before 8 more. */
	published = (uint16_t)(gen1->rx_write & IWIFI_GEN1_RX_WRITE_STEP_MASK);
	if (published == gen1->rx_published)
		return INTEL_WIFI_TRANS_OK;

	/* Tells the device the new write index. */
	write_register = INTEL_WIFI_GEN1_RX_WRITE;
	if (gen1->device->rx_format == INTEL_WIFI_RX_MULTI_QUEUE)
		write_register = INTEL_WIFI_GEN1_RX_MULTI_WRITE;
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, write_register, published);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded: the device knows the index. */
	gen1->rx_published = published;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Takes the next buffer the device closed as the current one.  Reports STALE
 * when the device closed none, and FAILED when it names a buffer it does not
 * hold.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/rx.c
 * (iwl_pcie_rx_handle and iwl_pcie_get_rxb: the closed index masked by the
 * ring size, and the buffer id checks of the used ring).
 */
static int
iwifi_gen1_rx_take(
	struct intel_wifi_trans_gen1 *gen1)
{
	const struct intel_wifi_gen1_dma *dma;
	const uint8_t *used;
	uint16_t closed;
	uint16_t mask;
	uint16_t id;
	uint16_t rb;

	/* The closed index, masked by the ring size: it counts up to 4095. */
	dma = gen1->dma;
	mask = (uint16_t)(gen1->rx_ring_size - 1U);
	closed = drv_intel_wifi_gen1_rx_status_closed(dma->rx_status.address);
	closed = (uint16_t)(closed & mask);
	if (gen1->rx_read == closed)
		return INTEL_WIFI_TRANS_STALE;

	/* The 9000 family names the buffer by its id in the used ring. */
	if (gen1->device->rx_format == INTEL_WIFI_RX_MULTI_QUEUE) {
		used = dma->rx_used.address;
		id = drv_intel_wifi_gen1_used_decode(used + 4U * (size_t)gen1->rx_read);
		rb = INTEL_WIFI_GEN1_RB_NONE;
		if (id != 0U && id <= gen1->rx_ring_size)
			rb = (uint16_t)(id - 1U);
	} else {
		/* The 8000 family's buffer is the one in the descriptor slot. */
		rb = gen1->rx_slot_rb[gen1->rx_read];
	}

	/* A buffer the device does not hold stops the receive side. */
	if (rb == INTEL_WIFI_GEN1_RB_NONE || !gen1->rx_owner[rb]) {
		gen1->failed = 1U;
		gen1->last_register = ((uint32_t)gen1->rx_read << 16) | closed;
		return INTEL_WIFI_TRANS_FAILED;
	}

	/* Succeeded: the host reads the buffer from its start. */
	gen1->rx_owner[rb] = 0U;
	gen1->rx_device_owned--;
	gen1->rx_read = (uint16_t)((gen1->rx_read + 1U) & mask);
	gen1->rx_current_rb = rb;
	gen1->rx_current_offset = 0U;
	return INTEL_WIFI_TRANS_OK;
}

/* Puts a buffer the host has read at the end of the host's FIFO. */
static void
iwifi_gen1_rx_give_back(
	struct intel_wifi_trans_gen1 *gen1,
	uint16_t rb)
{
	uint16_t tail;

	/* Appends the buffer. */
	tail = (uint16_t)((gen1->rx_free_head + gen1->rx_free_count) &
			  (gen1->rx_ring_size - 1U));
	gen1->rx_free[tail] = rb;
	gen1->rx_free_count++;
}
