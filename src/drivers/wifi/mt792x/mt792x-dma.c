/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x ring memory and the WFDMA engine.
 *
 * Declared in mt792x-hw.h.
 *
 * The chip moves data through rings of 16-byte descriptors that live in
 * host memory.  This file owns that memory: the descriptors of every ring,
 * the slot buffers the MCU and firmware download rings point at, the
 * receive buffers and the token buffers the data ring points at.  All of it
 * is coherent DMA memory below 4 GiB.  The bookkeeping of which slot the
 * driver may write and which the chip has consumed lives in
 * mt792x-ring.c; this file adds the memory, the register writes and the
 * ordering between them.
 *
 * A transmit slot is written first, then a write barrier, then the CPU
 * index register: the chip must never see the new index before it can see
 * the descriptor.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>

#include "mt792x-hw.h"
#include "mt792x-regs.h"

/*
 * The global configuration bits the WFDMA is enabled with (everything but
 * the two engine enables, which are set last), and the engine enables.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt792x_dma_enable) and mt792x_regs.h
 * (MT_WFDMA0_GLO_CFG_*).
 */
#define MT792X_DMA_CONFIG_BITS \
	(MT792X_DMA_GLOBAL_TX_WRITEBACK_DONE | \
	 MT792X_DMA_GLOBAL_FIFO_LITTLE_ENDIAN | \
	 MT792X_DMA_GLOBAL_CLOCK_GATE_DISABLE | \
	 MT792X_DMA_GLOBAL_OMIT_TX_INFO | \
	 (3U << MT792X_DMA_GLOBAL_DMA_SIZE_SHIFT) | \
	 MT792X_DMA_GLOBAL_FIFO_NO_CHECK | \
	 MT792X_DMA_GLOBAL_RX_WRITEBACK_DONE | \
	 MT792X_DMA_GLOBAL_DISPATCH_BASE_CHAIN | \
	 MT792X_DMA_GLOBAL_OMIT_RX_INFO_PREFETCH2)
#define MT792X_DMA_ENGINE_BITS \
	(MT792X_DMA_GLOBAL_TX_DMA_ENABLE | MT792X_DMA_GLOBAL_RX_DMA_ENABLE)

/*
 * The global configuration bits the disable clears: the engines, the
 * dispatch chain and the two omit-info bits.  The busy bits tell when the
 * engines have stopped.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt792x_dma_disable).
 */
#define MT792X_DMA_DISABLE_BITS \
	(MT792X_DMA_GLOBAL_TX_DMA_ENABLE | \
	 MT792X_DMA_GLOBAL_RX_DMA_ENABLE | \
	 MT792X_DMA_GLOBAL_DISPATCH_BASE_CHAIN | \
	 MT792X_DMA_GLOBAL_OMIT_TX_INFO | \
	 MT792X_DMA_GLOBAL_OMIT_RX_INFO | \
	 MT792X_DMA_GLOBAL_OMIT_RX_INFO_PREFETCH2)
#define MT792X_DMA_BUSY_BITS \
	(MT792X_DMA_GLOBAL_TX_DMA_BUSY | MT792X_DMA_GLOBAL_RX_DMA_BUSY)

/* How long the engines may take to go idle, in microseconds. */
#define MT792X_DMA_IDLE_TIMEOUT_US 100000U

/* The PCIe MAC interrupt enable value that lets every cause through. */
#define MT792X_DMA_PCIE_INT_ALL 0x000000ffU

/* The value that resets every ring index of a direction. */
#define MT792X_DMA_RESET_ALL 0xffffffffU

/* The alignment of descriptor memory and of slot and token buffers. */
#define MT792X_DMA_ALIGN 64U

/* The alignment of a receive buffer block. */
#define MT792X_DMA_RX_ALIGN 4096U

/* The first byte above the range the chip's descriptors can address. */
#define MT792X_DMA_LIMIT 0x100000000ULL

/* How often a refused ring index is logged, in milliseconds. */
#define MT792X_DMA_REFUSAL_LOG_MS 1000U

/* The largest index register value a ring can hold. */
#define MT792X_DMA_INDEX_MAX 0xffffU

/* How many entries the row's prefetch list can hold. */
#define MT792X_DMA_PREFETCH_MAX 16U

static int dma_buffer_prepare(struct mt792x_controller *controller, struct drv_dma_buffer *buffer, size_t size, size_t alignment);
static void dma_buffer_release(struct mt792x_controller *controller, struct drv_dma_buffer *buffer);
static int dma_tx_memory(struct mt792x_controller *controller, enum mt792x_ring_role role);
static int dma_rx_memory(struct mt792x_controller *controller, enum mt792x_rx_role role);
static void dma_tx_layout(const struct mt792x_ring_layout *layout, enum mt792x_ring_role role, uint8_t *hw_index, uint16_t *count);
static void dma_rx_layout(const struct mt792x_ring_layout *layout, enum mt792x_rx_role role, uint8_t *hw_index, uint16_t *count);
static void dma_ring_registers(struct mt792x_controller *controller, uint32_t ring_base, const struct drv_dma_buffer *descriptors, uint16_t count, uint16_t cpu_index);
static uint32_t dma_interrupt_mask(const struct mt792x_controller *controller);
static void dma_prefetch_write(struct mt792x_controller *controller);
static void dma_connac3_enable(struct mt792x_controller *controller);
static void dma_tx_queue(struct mt792x_controller *controller, struct mt792x_tx_ring *ring);
static void dma_index_refused(struct mt792x_tx_ring *ring, uint32_t value);

/*
 * Allocates or clears every ring and buffer and writes the rings' registers.
 *
 * The first call allocates; later calls clear what is there.  Every receive
 * descriptor is armed with its buffer, the token table is emptied, and each
 * ring's base, count and indexes are written.  A buffer the chip could not
 * address (above 4 GiB) is refused with EIO.
 */
int
drv_mt792x_dma_setup(
	struct mt792x_controller *controller)
{
	enum mt792x_ring_role tx_role;
	enum mt792x_rx_role rx_role;
	struct mt792x_tx_ring *tx_ring;
	struct mt792x_rx_ring *rx_ring;
	size_t token_size;
	int error;

	/* Refuses a controller that is not attached to a chip. */
	if (controller == NULL)
		return EINVAL;
	if (controller->row == NULL)
		return EINVAL;

	/* Finds the DMA owner of the function the first time. */
	if (controller->dma == NULL) {
		if (controller->pci == NULL)
			return ENODEV;

		controller->dma = drv_pci_device_dma(controller->pci);
		if (controller->dma == NULL)
			return ENODEV;
	}

	/* Makes the memory of every transmit ring. */
	for (tx_role = MT792X_RING_TX_DATA;
	     tx_role < MT792X_RING_TX_COUNT;
	     tx_role++) {
		error = dma_tx_memory(controller, tx_role);
		if (error != 0)
			return error;
	}

	/* Makes the memory of every receive ring and arms its descriptors. */
	for (rx_role = MT792X_RING_RX_EVENT;
	     rx_role < MT792X_RING_RX_COUNT;
	     rx_role++) {
		error = dma_rx_memory(controller, rx_role);
		if (error != 0)
			return error;
	}

	/* Makes the buffers the data ring's descriptors point into. */
	token_size = (size_t)MT792X_TX_TOKEN_COUNT * MT792X_TX_TOKEN_BUFFER_SIZE;
	error = dma_buffer_prepare(controller, &controller->token_buffers,
				   token_size, MT792X_DMA_ALIGN);
	if (error != 0)
		return error;

	/* Empties the token table, so no token is out for the new rings. */
	error = drv_mt792x_token_init(&controller->tokens, MT792X_TX_TOKEN_COUNT);
	if (error != 0)
		return error;

	/*
	 * The descriptors and buffers must be visible to the chip before it
	 * learns where the rings are.
	 */
	kern_io_write_barrier();

	/* Tells the chip where each transmit ring is and that it is empty. */
	for (tx_role = MT792X_RING_TX_DATA;
	     tx_role < MT792X_RING_TX_COUNT;
	     tx_role++) {
		tx_ring = &controller->tx[tx_role];
		if (tx_ring->present == 0U)
			continue;

		dma_ring_registers(controller,
				   MT792X_REG_TX_RING_BASE(tx_ring->hw_index),
				   &tx_ring->descriptors, tx_ring->state.count,
				   tx_ring->state.cpu);
	}

	/* Tells the chip where each receive ring is and how much it may fill. */
	for (rx_role = MT792X_RING_RX_EVENT;
	     rx_role < MT792X_RING_RX_COUNT;
	     rx_role++) {
		rx_ring = &controller->rx[rx_role];
		if (rx_ring->present == 0U)
			continue;

		dma_ring_registers(controller,
				   MT792X_REG_RX_RING_BASE(rx_ring->hw_index),
				   &rx_ring->descriptors, rx_ring->state.count,
				   drv_mt792x_rx_ring_cpu_index(&rx_ring->state));
	}

	/* Succeeded: the rings are armed and the chip knows them. */
	return 0;
}

/*
 * Enables the WFDMA: prefetch, index reset, configuration and interrupts.
 *
 * The ring registers are those dma_setup wrote.  The host interrupt mask
 * the poll writes back after each interrupt is kept in irq_mask.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt792x_dma_enable).
 */
int
drv_mt792x_dma_enable(
	struct mt792x_controller *controller)
{
	enum mt792x_rx_role rx_role;
	struct mt792x_rx_ring *rx_ring;
	struct mt792x_mmio *mmio;
	uint32_t mask;

	/* Refuses a controller whose rings are not set up. */
	if (controller == NULL)
		return EINVAL;
	if (controller->row == NULL)
		return EINVAL;
	if (controller->tx[MT792X_RING_TX_MCU].descriptors.address == NULL)
		return EINVAL;
	if (controller->tx[MT792X_RING_TX_FWDL].descriptors.address == NULL)
		return EINVAL;

	mmio = &controller->mmio;

	/* Writes the prefetch depth of every ring. */
	dma_prefetch_write(controller);

	/* Resets the transmit ring indexes the chip keeps. */
	drv_mt792x_mmio_write32(mmio, MT792X_REG_DMA_RESET_TX_INDEX,
				MT792X_DMA_RESET_ALL);

	/*
	 * The connac3 chips reset the receive indexes too, which also resets
	 * the CPU index of each receive ring, so it is written again.
	 */
	if (controller->row->gen == MT792X_GEN_CONNAC3) {
		drv_mt792x_mmio_write32(mmio, MT792X_REG_DMA_RESET_RX_INDEX,
					MT792X_DMA_RESET_ALL);

		for (rx_role = MT792X_RING_RX_EVENT;
		     rx_role < MT792X_RING_RX_COUNT;
		     rx_role++) {
			rx_ring = &controller->rx[rx_role];
			if (rx_ring->present == 0U)
				continue;

			drv_mt792x_mmio_write32(mmio,
				MT792X_REG_RX_RING_BASE(rx_ring->hw_index) +
				MT792X_RING_OFFSET_CPU_INDEX,
				drv_mt792x_rx_ring_cpu_index(&rx_ring->state));
		}
	}

	/* Turns the delayed interrupt off, so every completion interrupts. */
	drv_mt792x_mmio_write32(mmio, MT792X_REG_DMA_DELAY_INTERRUPT, 0U);

	/* Sets the global configuration, then starts both engines. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_GLOBAL, 0U,
			      MT792X_DMA_CONFIG_BITS);
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_GLOBAL, 0U,
			      MT792X_DMA_ENGINE_BITS);

	/* Applies what the connac3 chips need on top of that. */
	dma_connac3_enable(controller);

	/* Tells the firmware the host has to initialize the DMA again. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_DUMMY, 0U,
			      MT792X_DMA_DUMMY_NEED_REINIT);

	/* Lets the PCIe MAC raise every cause. */
	drv_mt792x_mmio_write32(mmio, MT792X_REG_PCIE_MAC_INT_ENABLE,
				MT792X_DMA_PCIE_INT_ALL);

	/* Enables the interrupt of every present ring and the MCU notice. */
	mask = dma_interrupt_mask(controller);
	controller->irq_mask = mask;
	drv_mt792x_mmio_write32(mmio, MT792X_REG_HOST_INT_ENABLE, mask);

	/* Of the MCU notice's causes only the wake-up one is enabled. */
	drv_mt792x_mmio_write32(mmio, MT792X_REG_MCU_TO_HOST_ENABLE,
				MT792X_MCU_TO_HOST_WAKE_RX);

	/* Succeeded: the chip moves data through the rings. */
	return 0;
}

/*
 * Disables the WFDMA and waits for it to go idle.
 *
 * With force the DMA logic and scheduler are reset too.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt792x_dma_disable).
 */
int
drv_mt792x_dma_disable(
	struct mt792x_controller *controller,
	int force)
{
	struct mt792x_mmio *mmio;
	int error;

	/* Refuses a controller without a chip. */
	if (controller == NULL)
		return EINVAL;
	if (controller->row == NULL)
		return EINVAL;

	mmio = &controller->mmio;

	/* Stops both engines and the dispatch chain. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_GLOBAL,
			      MT792X_DMA_DISABLE_BITS, 0U);

	/* Waits for the engines to finish what they hold. */
	error = drv_mt792x_mmio_poll(mmio, MT792X_REG_DMA_GLOBAL,
				     MT792X_DMA_BUSY_BITS, 0U,
				     MT792X_DMA_IDLE_TIMEOUT_US);
	if (error != 0)
		return ETIMEDOUT;

	/* The MT7927 also resets its ring indexes here. */
	if (controller->row->family == MT792X_FAMILY_MT7927) {
		drv_mt792x_mmio_write32(mmio, MT792X_REG_DMA_RESET_TX_INDEX,
					MT792X_DMA_RESET_ALL);
		drv_mt792x_mmio_write32(mmio, MT792X_REG_DMA_RESET_RX_INDEX,
					MT792X_DMA_RESET_ALL);
	}

	/* Switches the scheduler off and lets traffic bypass it. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_EXTENDED0,
			      MT792X_DMA_EXTENDED0_TX_SCHEDULER_ENABLE, 0U);
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_SCHEDULER_CONTROL, 0U,
			      MT792X_SCHEDULER_BYPASS);

	/* Resets the DMA logic and the scheduler when asked to. */
	if (force != 0) {
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_RESET,
				      MT792X_DMA_RESET_LOGIC |
				      MT792X_DMA_RESET_SCHEDULER, 0U);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_RESET, 0U,
				      MT792X_DMA_RESET_LOGIC |
				      MT792X_DMA_RESET_SCHEDULER);
	}

	/* Succeeded: the engines are idle. */
	return 0;
}

/*
 * Frees all ring memory.
 *
 * Only with the DMA disabled and the chip reset, so the chip no longer
 * reads or writes the memory.
 */
void
drv_mt792x_dma_free(
	struct mt792x_controller *controller)
{
	enum mt792x_ring_role tx_role;
	enum mt792x_rx_role rx_role;

	/* Ignores a controller that was never set up. */
	if (controller == NULL)
		return;

	/* Frees the transmit rings' descriptors and slot buffers. */
	for (tx_role = MT792X_RING_TX_DATA;
	     tx_role < MT792X_RING_TX_COUNT;
	     tx_role++) {
		dma_buffer_release(controller, &controller->tx[tx_role].descriptors);
		dma_buffer_release(controller, &controller->tx[tx_role].slots);
		controller->tx[tx_role].present = 0U;
	}

	/* Frees the receive rings' descriptors and buffers. */
	for (rx_role = MT792X_RING_RX_EVENT;
	     rx_role < MT792X_RING_RX_COUNT;
	     rx_role++) {
		dma_buffer_release(controller, &controller->rx[rx_role].descriptors);
		dma_buffer_release(controller, &controller->rx[rx_role].buffers);
		controller->rx[rx_role].present = 0U;
	}

	/* Frees the token buffers. */
	dma_buffer_release(controller, &controller->token_buffers);
}

/*
 * Queues one MCU command or firmware piece.
 *
 * The head and the body are copied one after the other into the next slot
 * buffer of the ring, so a command's headers and payload need not be joined
 * by the caller.
 */
int
drv_mt792x_dma_tx_copy(
	struct mt792x_controller *controller,
	enum mt792x_ring_role role,
	const uint8_t *head,
	size_t head_length,
	const uint8_t *body,
	size_t body_length)
{
	struct mt792x_tx_ring *ring;
	uint8_t *buffer;
	uint8_t *descriptor;
	uint64_t address;
	size_t total;
	uint16_t slot;
	int error;

	/* Refuses the data ring, which carries token buffers instead. */
	if (controller == NULL)
		return EINVAL;
	if (role != MT792X_RING_TX_MCU && role != MT792X_RING_TX_FWDL)
		return EINVAL;

	ring = &controller->tx[role];
	if (ring->present == 0U)
		return EINVAL;
	if (ring->slots.address == NULL)
		return EINVAL;

	/* Refuses a missing part and an empty or oversized total. */
	if (head == NULL && head_length != 0U)
		return EINVAL;
	if (body == NULL && body_length != 0U)
		return EINVAL;
	if (head_length > ring->slot_size)
		return EINVAL;
	if (body_length > ring->slot_size)
		return EINVAL;

	total = head_length + body_length;
	if (total == 0U)
		return EINVAL;
	if (total > ring->slot_size)
		return EINVAL;

	/* Takes the next slot, or says the ring is full. */
	error = drv_mt792x_tx_ring_reserve(&ring->state, &slot);
	if (error != 0)
		return error;

	/* Copies the head and then the body into the slot's buffer. */
	buffer = (uint8_t *)ring->slots.address + (size_t)slot * ring->slot_size;
	if (head_length != 0U)
		kern_memcpy(buffer, head, head_length);
	if (body_length != 0U)
		kern_memcpy(buffer + head_length, body, body_length);

	/* Writes the descriptor that points at the slot's buffer. */
	descriptor = (uint8_t *)ring->descriptors.address +
		(size_t)slot * MT792X_DESC_SIZE;
	address = ring->slots.device_address + (uint64_t)slot * ring->slot_size;
	error = drv_mt792x_desc_tx_encode(descriptor, (uint32_t)address,
					  (uint16_t)total);
	if (error != 0)
		return EIO;

	/* Starts the chip on the new slot and notes when it was queued. */
	dma_tx_queue(controller, ring);

	/* Succeeded: the chip has been told about the slot. */
	return 0;
}

/*
 * Queues one data-ring descriptor for a token's buffer.
 *
 * The TXD, TXP and frame are already in the buffer; the descriptor covers
 * the TXD and TXP.  The token and its ring slot are remembered together.
 */
int
drv_mt792x_dma_tx_token(
	struct mt792x_controller *controller,
	uint16_t token,
	uint16_t length)
{
	struct mt792x_tx_ring *ring;
	uint8_t *descriptor;
	uint64_t address;
	uint16_t token_slot;
	uint16_t slot;
	int error;

	/* Refuses a controller whose data ring is not set up. */
	if (controller == NULL)
		return EINVAL;

	ring = &controller->tx[MT792X_RING_TX_DATA];
	if (ring->present == 0U)
		return EINVAL;
	if (controller->token_buffers.address == NULL)
		return EINVAL;

	/* Refuses a length the token buffer cannot hold. */
	if (length == 0U)
		return EINVAL;
	if (length > MT792X_TX_TOKEN_BUFFER_SIZE)
		return EINVAL;

	/* Finds the buffer of the token, which must be out. */
	error = drv_mt792x_token_slot(&controller->tokens, token, &token_slot);
	if (error != 0)
		return EINVAL;

	/* Takes the next ring slot, or says the ring is full. */
	error = drv_mt792x_tx_ring_reserve(&ring->state, &slot);
	if (error != 0)
		return error;

	/* Writes the descriptor that points at the token's buffer. */
	descriptor = (uint8_t *)ring->descriptors.address +
		(size_t)slot * MT792X_DESC_SIZE;
	address = controller->token_buffers.device_address +
		(uint64_t)token_slot * MT792X_TX_TOKEN_BUFFER_SIZE;
	error = drv_mt792x_desc_tx_encode(descriptor, (uint32_t)address, length);
	if (error != 0)
		return EIO;

	/* Remembers which token the slot carries until it is reclaimed. */
	ring->slot_token[slot] = token;

	/* Starts the chip on the new slot and notes when it was queued. */
	dma_tx_queue(controller, ring);

	/* Succeeded: the chip has been told about the slot. */
	return 0;
}

/*
 * Reclaims a transmit ring up to the chip's DMA index.
 *
 * An index outside the window the ring allows reclaims nothing; the second
 * refusal in a row is a dead or confused chip and is latched as fatal.
 */
int
drv_mt792x_dma_tx_reclaim(
	struct mt792x_controller *controller,
	enum mt792x_ring_role role)
{
	struct mt792x_tx_ring *ring;
	uint32_t value;
	uint16_t first;
	uint16_t reclaimed;
	uint16_t index;
	uint16_t slot;
	uint16_t done;
	int error;

	/* Refuses a role without a ring. */
	if (controller == NULL)
		return EINVAL;
	if (role >= MT792X_RING_TX_COUNT)
		return EINVAL;

	ring = &controller->tx[role];
	if (ring->present == 0U)
		return EINVAL;

	/* Reads how far the chip has consumed the ring. */
	value = drv_mt792x_mmio_read32(&controller->mmio,
		MT792X_REG_TX_RING_BASE(ring->hw_index) +
		MT792X_RING_OFFSET_DMA_INDEX);

	/* A value wider than any ring is not an index; it is refused below. */
	index = MT792X_DMA_INDEX_MAX;
	if (value <= MT792X_DMA_INDEX_MAX)
		index = (uint16_t)value;

	/* Reclaims the slots the chip consumed, if the index is believable. */
	error = drv_mt792x_tx_ring_reclaim_to(&ring->state, index, &first,
					      &reclaimed);
	if (error != 0) {
		/*
		 * Counts the refusal; two in a row mean the chip's index
		 * cannot be trusted any more.
		 */
		if (ring->index_refusals < 0xffU)
			ring->index_refusals++;

		dma_index_refused(ring, value);

		if (ring->index_refusals >= 2U) {
			drv_mt792x_recover_latch(controller,
						 MT792X_FATAL_RING_INDEX,
						 (int)value);
		}

		return ERANGE;
	}

	/* A good index ends a run of refusals. */
	ring->index_refusals = 0U;

	/* Forgets the tokens of the freed slots and notes the progress. */
	if (reclaimed != 0U) {
		slot = first;
		for (done = 0U;
		     done < reclaimed;
		     done++) {
			ring->slot_token[slot] = 0U;
			slot++;
			if (slot >= ring->state.count)
				slot = 0U;
		}

		ring->last_progress_ticks = clock_ticks();
	}

	/* Succeeded: the consumed slots are free again. */
	return 0;
}

/*
 * Makes one DMA buffer ready: allocates it, or clears it if it exists.
 *
 * The buffer must lie below 4 GiB.  A buffer that cannot be used stays
 * allocated, to be reused by the next call or freed by dma_free.
 */
static int
dma_buffer_prepare(
	struct mt792x_controller *controller,
	struct drv_dma_buffer *buffer,
	size_t size,
	size_t alignment)
{
	uint64_t end;
	int error;

	/* Frees a buffer of another size, which cannot be reused. */
	if (buffer->address != NULL && buffer->size != size)
		dma_buffer_release(controller, buffer);

	/* Allocates the buffer the first time. */
	if (buffer->address == NULL) {
		kern_memset(buffer, 0, sizeof(*buffer));

		error = drv_dma_alloc_coherent(controller->dma, size, alignment,
					       buffer);
		if (error != 0)
			return error;

		if (buffer->address == NULL)
			return ENOMEM;
	}

	/* Refuses memory the chip's 32-bit descriptors cannot address. */
	end = buffer->device_address + (uint64_t)size;
	if (end > MT792X_DMA_LIMIT || end < buffer->device_address) {
		kern_logf("mt792x: dma buffer at %llx size %u is above 4 GiB\n",
			  (unsigned long long)buffer->device_address,
			  (unsigned)size);
		return EIO;
	}

	/* Clears what a previous use left, so no old descriptor is read. */
	kern_memset(buffer->address, 0, size);

	/* Succeeded: the buffer is zero and reachable by the chip. */
	return 0;
}

/* Frees one DMA buffer if it is allocated and forgets it. */
static void
dma_buffer_release(
	struct mt792x_controller *controller,
	struct drv_dma_buffer *buffer)
{
	/* Frees the memory only if there is any. */
	if (buffer->address != NULL)
		drv_dma_free_coherent(controller->dma, buffer);

	/* Forgets the buffer, so a later setup allocates again. */
	kern_memset(buffer, 0, sizeof(*buffer));
}

/*
 * Makes the memory of one transmit ring: its descriptors and, for the MCU
 * and firmware download rings, one buffer per slot.
 */
static int
dma_tx_memory(
	struct mt792x_controller *controller,
	enum mt792x_ring_role role)
{
	struct mt792x_tx_ring *ring;
	size_t slot_size;
	uint16_t count;
	uint8_t hw_index;
	int error;

	ring = &controller->tx[role];

	/* Looks up where the row puts the ring and how long it is. */
	dma_tx_layout(&controller->row->rings, role, &hw_index, &count);
	if (hw_index == MT792X_RING_NONE || count == 0U) {
		ring->present = 0U;
		return 0;
	}

	/* Starts the ring empty. */
	error = drv_mt792x_tx_ring_init(&ring->state, count);
	if (error != 0)
		return EINVAL;

	ring->hw_index = hw_index;
	ring->present = 1U;
	ring->index_refusals = 0U;
	ring->last_progress_ticks = 0U;
	ring->index_log_ticks = 0U;
	kern_memset(ring->slot_token, 0, sizeof(ring->slot_token));

	/* Makes the descriptors. */
	error = dma_buffer_prepare(controller, &ring->descriptors,
				   (size_t)count * MT792X_DESC_SIZE,
				   MT792X_DMA_ALIGN);
	if (error != 0)
		return error;

	/* The data ring points into the token buffers and has no slots. */
	if (role == MT792X_RING_TX_DATA) {
		ring->slot_size = 0U;
		return 0;
	}

	/* Makes one buffer per slot of an MCU or firmware download ring. */
	slot_size = MT792X_FWDL_SLOT_SIZE;
	if (role == MT792X_RING_TX_MCU)
		slot_size = MT792X_MCU_SLOT_SIZE;

	ring->slot_size = (uint32_t)slot_size;
	error = dma_buffer_prepare(controller, &ring->slots,
				   (size_t)count * slot_size, MT792X_DMA_ALIGN);
	if (error != 0)
		return error;

	/* Succeeded: the ring has memory for every slot. */
	return 0;
}

/*
 * Makes the memory of one receive ring and arms every descriptor with its
 * buffer.
 */
static int
dma_rx_memory(
	struct mt792x_controller *controller,
	enum mt792x_rx_role role)
{
	struct mt792x_rx_ring *ring;
	uint8_t *descriptor;
	uint64_t address;
	uint16_t count;
	uint16_t slot;
	uint8_t hw_index;
	int error;

	ring = &controller->rx[role];

	/* Looks up where the row puts the ring and how long it is. */
	dma_rx_layout(&controller->row->rings, role, &hw_index, &count);
	if (hw_index == MT792X_RING_NONE || count == 0U) {
		ring->present = 0U;
		return 0;
	}

	/* Starts the ring at slot 0. */
	error = drv_mt792x_rx_ring_init(&ring->state, count);
	if (error != 0)
		return EINVAL;

	ring->hw_index = hw_index;
	ring->present = 1U;

	/* Makes the descriptors. */
	error = dma_buffer_prepare(controller, &ring->descriptors,
				   (size_t)count * MT792X_DESC_SIZE,
				   MT792X_DMA_ALIGN);
	if (error != 0)
		return error;

	/* Makes one receive buffer per descriptor. */
	error = dma_buffer_prepare(controller, &ring->buffers,
				   (size_t)count * MT792X_RX_BUFFER_SIZE,
				   MT792X_DMA_RX_ALIGN);
	if (error != 0)
		return error;

	/* Hands every buffer to the chip by arming its descriptor. */
	for (slot = 0U;
	     slot < count;
	     slot++) {
		descriptor = (uint8_t *)ring->descriptors.address +
			(size_t)slot * MT792X_DESC_SIZE;
		address = ring->buffers.device_address +
			(uint64_t)slot * MT792X_RX_BUFFER_SIZE;

		error = drv_mt792x_desc_rx_arm(descriptor, (uint32_t)address,
					       MT792X_RX_BUFFER_SIZE);
		if (error != 0)
			return EIO;
	}

	/* Succeeded: every receive buffer is armed. */
	return 0;
}

/* Reports the WFDMA ring number and descriptor count the row gives a role. */
static void
dma_tx_layout(
	const struct mt792x_ring_layout *layout,
	enum mt792x_ring_role role,
	uint8_t *hw_index,
	uint16_t *count)
{
	/* Picks the row's values for the role. */
	switch (role) {
	case MT792X_RING_TX_DATA:
		*hw_index = layout->tx_data;
		*count = layout->tx_data_count;
		break;
	case MT792X_RING_TX_MCU:
		*hw_index = layout->tx_mcu;
		*count = layout->tx_mcu_count;
		break;
	case MT792X_RING_TX_FWDL:
		*hw_index = layout->tx_fwdl;
		*count = layout->tx_fwdl_count;
		break;
	default:
		*hw_index = MT792X_RING_NONE;
		*count = 0U;
		break;
	}
}

/* Reports the WFDMA ring number and descriptor count the row gives a role. */
static void
dma_rx_layout(
	const struct mt792x_ring_layout *layout,
	enum mt792x_rx_role role,
	uint8_t *hw_index,
	uint16_t *count)
{
	/* Picks the row's values for the role. */
	switch (role) {
	case MT792X_RING_RX_EVENT:
		*hw_index = layout->rx_event;
		*count = layout->rx_event_count;
		break;
	case MT792X_RING_RX_EVENT2:
		*hw_index = layout->rx_event2;
		*count = layout->rx_event2_count;
		break;
	case MT792X_RING_RX_DATA:
		*hw_index = layout->rx_data;
		*count = layout->rx_data_count;
		break;
	case MT792X_RING_RX_DATA2:
		*hw_index = layout->rx_data2;
		*count = layout->rx_data2_count;
		break;
	default:
		*hw_index = MT792X_RING_NONE;
		*count = 0U;
		break;
	}
}

/*
 * Writes one ring's four registers: where its descriptors are, how many
 * there are, the CPU index, and a DMA index of 0 (the chip's side starts
 * at the first slot).
 */
static void
dma_ring_registers(
	struct mt792x_controller *controller,
	uint32_t ring_base,
	const struct drv_dma_buffer *descriptors,
	uint16_t count,
	uint16_t cpu_index)
{
	struct mt792x_mmio *mmio;

	mmio = &controller->mmio;

	/* Gives the chip the ring's address and length. */
	drv_mt792x_mmio_write32(mmio, ring_base + MT792X_RING_OFFSET_DESCRIPTORS,
				(uint32_t)descriptors->device_address);
	drv_mt792x_mmio_write32(mmio, ring_base + MT792X_RING_OFFSET_COUNT,
				(uint32_t)count);

	/* Starts both indexes where the driver's bookkeeping starts. */
	drv_mt792x_mmio_write32(mmio, ring_base + MT792X_RING_OFFSET_CPU_INDEX,
				(uint32_t)cpu_index);
	drv_mt792x_mmio_write32(mmio, ring_base + MT792X_RING_OFFSET_DMA_INDEX,
				0U);
}

/* Builds the host interrupt mask of every present ring and the MCU notice. */
static uint32_t
dma_interrupt_mask(
	const struct mt792x_controller *controller)
{
	const struct mt792x_ring_layout *layout;
	uint32_t mask;

	layout = &controller->row->rings;

	/* The MCU notice's interrupt is always on. */
	mask = layout->irq_mcu_command;

	/* Adds the transmit rings that exist. */
	if (controller->tx[MT792X_RING_TX_DATA].present != 0U)
		mask |= layout->irq_tx_data;
	if (controller->tx[MT792X_RING_TX_MCU].present != 0U)
		mask |= layout->irq_tx_mcu;
	if (controller->tx[MT792X_RING_TX_FWDL].present != 0U)
		mask |= layout->irq_tx_fwdl;

	/* Adds the receive rings that exist. */
	if (controller->rx[MT792X_RING_RX_EVENT].present != 0U)
		mask |= layout->irq_rx_event;
	if (controller->rx[MT792X_RING_RX_EVENT2].present != 0U)
		mask |= layout->irq_rx_event2;
	if (controller->rx[MT792X_RING_RX_DATA].present != 0U)
		mask |= layout->irq_rx_data;
	if (controller->rx[MT792X_RING_RX_DATA2].present != 0U)
		mask |= layout->irq_rx_data2;

	/* Reports the interrupts to enable. */
	return mask;
}

/*
 * Writes the row's prefetch list in order.
 *
 * The MT7927 first writes its prefetch control register back with its own
 * value, as the reference driver does.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt7927_dma_prefetch_setup).
 */
static void
dma_prefetch_write(
	struct mt792x_controller *controller)
{
	const struct mt792x_ring_layout *layout;
	struct mt792x_mmio *mmio;
	uint32_t current;
	unsigned count;
	unsigned entry;

	layout = &controller->row->rings;
	mmio = &controller->mmio;

	/* Writes the MT7927's control register back unchanged. */
	if (controller->row->family == MT792X_FAMILY_MT7927) {
		current = drv_mt792x_mmio_read32(mmio, MT792X_REG_PREFETCH_CONTROL);
		drv_mt792x_mmio_write32(mmio, MT792X_REG_PREFETCH_CONTROL, current);
	}

	/* Takes no more entries than the list holds. */
	count = layout->prefetch_count;
	if (count > MT792X_DMA_PREFETCH_MAX)
		count = MT792X_DMA_PREFETCH_MAX;

	/* Writes every register of the list. */
	for (entry = 0U;
	     entry < count;
	     entry++) {
		drv_mt792x_mmio_write32(mmio,
					layout->prefetch[entry].register_offset,
					layout->prefetch[entry].value);
	}
}

/*
 * Applies the settings the connac3 chips need after the engines start: the
 * MT7927's address extension and scheduler bypass, the extended
 * configuration bit and the interrupt priorities.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_dma.c (mt7925_wfdma_setup, mt7927_wfdma_setup).
 */
static void
dma_connac3_enable(
	struct mt792x_controller *controller)
{
	struct mt792x_mmio *mmio;

	mmio = &controller->mmio;

	/* The MT7925's extended configuration lives in the unified block. */
	if (controller->row->family == MT792X_FAMILY_MT7925) {
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_UNIFIED_DMA_EXTENDED1, 0U,
				      MT792X_DMA_EXTENDED1_CONNAC3_SETUP);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_RX_PRIORITY, 0U,
				      MT792X_DMA_RX_PRIORITY_CONNAC3);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_TX_PRIORITY, 0U,
				      MT792X_DMA_TX_PRIORITY_CONNAC3);
	}

	/* The MT7927 also extends addresses and bypasses the scheduler. */
	if (controller->row->family == MT792X_FAMILY_MT7927) {
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_GLOBAL, 0U,
				      MT792X_DMA_GLOBAL_ADDRESS_EXTENSION |
				      MT792X_DMA_GLOBAL_FW_DOWNLOAD_BYPASS_SCHEDULER);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_GLOBAL,
				      MT792X_DMA_GLOBAL_LOOPBACK_RX_QUEUE_SELECT,
				      0U);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_EXTENDED1, 0U,
				      MT792X_DMA_EXTENDED1_CONNAC3_SETUP);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_RX_PRIORITY, 0U,
				      MT792X_DMA_RX_PRIORITY_CONNAC3);
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_DMA_TX_PRIORITY, 0U,
				      MT792X_DMA_TX_PRIORITY_CONNAC3);
	}
}

/*
 * Tells the chip about a slot the driver has written: orders the
 * descriptor ahead of the CPU index write, writes the index, and starts the
 * stall clock when the ring was idle.
 */
static void
dma_tx_queue(
	struct mt792x_controller *controller,
	struct mt792x_tx_ring *ring)
{
	uint16_t used;

	/* A ring that was idle starts its stall clock with this slot. */
	used = drv_mt792x_tx_ring_used(&ring->state);
	if (used == 1U)
		ring->last_progress_ticks = clock_ticks();

	/* The chip must see the descriptor before the new index. */
	kern_io_write_barrier();

	/* Moves the CPU index past the slot. */
	drv_mt792x_mmio_write32(&controller->mmio,
				MT792X_REG_TX_RING_BASE(ring->hw_index) +
				MT792X_RING_OFFSET_CPU_INDEX,
				(uint32_t)ring->state.cpu);
}

/* Logs a refused ring index, at most once a second per ring. */
static void
dma_index_refused(
	struct mt792x_tx_ring *ring,
	uint32_t value)
{
	uint64_t interval;
	uint64_t now;

	/* Limits the log to one line a second per ring. */
	now = clock_ticks();
	interval = kern_ms_to_ticks(MT792X_DMA_REFUSAL_LOG_MS);
	if (ring->index_log_ticks != 0U && now - ring->index_log_ticks < interval)
		return;

	/* Remembers when the line was written; 0 is reserved for "never". */
	ring->index_log_ticks = now;
	if (ring->index_log_ticks == 0U)
		ring->index_log_ticks = 1U;

	kern_logf("mt792x: tx ring %u dma index %u refused (ring has %u slots, cpu %u, reclaimed %u)\n",
		  (unsigned)ring->hw_index, (unsigned)value,
		  (unsigned)ring->state.count, (unsigned)ring->state.cpu,
		  (unsigned)ring->state.reclaimed);
}
