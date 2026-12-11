/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport (8000 and 9000 families).
 *
 * The host powers the device up, loads the firmware's sections through the
 * service DMA channel, feeds TFD rings the scheduler reads and takes packets
 * from 4 KiB receive buffers (intel-wifi-gen1-regs.h).  The power, ownership
 * and reset steps are the shared MMIO layer's (intel-wifi-mmio.c); this
 * transport adds what the two families need around them.  Every function runs
 * under the controller's lifecycle lock and none is called from the interrupt
 * handler.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TRANS_GEN1_H
#define KERN_DRIVERS_INTEL_WIFI_TRANS_GEN1_H

#include "intel-wifi-devices.h"
#include "intel-wifi-gen1-dma.h"
#include "intel-wifi-gen1-regs.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Why the last stop or start step failed, for the log: which wait ran out
 * (INTEL_WIFI_GEN1_WAIT_*) and the register it read last.
 */
#define INTEL_WIFI_GEN1_WAIT_NONE	0U
#define INTEL_WIFI_GEN1_WAIT_TX_IDLE	1U
#define INTEL_WIFI_GEN1_WAIT_RX_IDLE	2U
#define INTEL_WIFI_GEN1_WAIT_FW_CHUNK	3U

/*
 * One transmit queue's host bookkeeping over its TFD ring (256 TFDs): the
 * oldest TFD the device still owns, the next TFD the host fills, and how many
 * TFDs are outstanding.  active is set while the queue may take frames.
 */
struct intel_wifi_gen1_txq {
	uint16_t read_ptr;
	uint16_t write_ptr;
	uint16_t used;
	uint8_t active;
};

/* An RB index that names no receive buffer. */
#define INTEL_WIFI_GEN1_RB_NONE		0xffffU

/*
 * The first-generation transport of one controller.
 *
 * dma is the memory of the running boot, set before the receive side starts.
 * The receive side (intel-wifi-trans-gen1-rx.c) keeps:
 * - rx_read: the next ring entry the host takes (the 8000 family's descriptor
 *   ring, the 9000 family's used ring);
 * - rx_write: the next ring entry the host fills (the descriptor ring, or the
 *   free ring); rx_published the write index last given to the device, a
 *   multiple of 8;
 * - rx_device_owned: how many buffers the device holds, at most the ring size
 *   less one so a full ring is never mistaken for an empty one;
 * - rx_slot_rb: the 8000 family's buffer in each descriptor slot;
 * - rx_free, rx_free_head, rx_free_count: the buffers the host holds, in the
 *   order it gives them back;
 * - rx_owner: 1 for each buffer the device holds;
 * - rx_current_rb and rx_current_offset: the buffer whose packets the host is
 *   reading, and where its next packet starts.
 * The command queue (intel-wifi-trans-gen1-tx.c) keeps its TFD bookkeeping in
 * command; command_prepared_index is the TFD of the command prepared but not
 * yet rung, command_external_index the TFD whose command lives in the
 * external buffer; command_reset_required is set when a doorbell write failed
 * and only a device reset can tell whether it reached the device, and
 * command_reset_completed when such a reset emptied the queue.  quiesced is
 * set once the transport stopped taking work.
 */
struct intel_wifi_trans_gen1 {
	struct intel_wifi_mmio *mmio;
	const struct intel_wifi_device *device;
	struct intel_wifi_gen1_dma *dma;
	uint32_t last_wait;
	uint32_t last_register;
	uint16_t rx_ring_size;
	uint16_t rx_read;
	uint16_t rx_write;
	uint16_t rx_published;
	uint16_t rx_device_owned;
	uint16_t rx_free_head;
	uint16_t rx_free_count;
	uint16_t rx_current_rb;
	size_t rx_current_offset;
	uint16_t rx_slot_rb[INTEL_WIFI_GEN1_RX_MULTI_RING];
	uint16_t rx_free[INTEL_WIFI_GEN1_RX_MULTI_RING];
	uint8_t rx_owner[INTEL_WIFI_GEN1_RX_MULTI_RING];
	uint8_t rx_started;
	struct intel_wifi_gen1_txq command;
	uint16_t command_prepared_index;
	uint16_t command_external_index;
	uint8_t command_prepared;
	uint8_t command_external_active;
	uint8_t command_reset_required;
	uint8_t command_reset_completed;
	uint8_t quiesced;
	uint8_t hardware_started;
	uint8_t rf_disabled;
	uint8_t failed;
};

/* Prepares the transport of a device on its MMIO layer. */
int drv_intel_wifi_trans_gen1_init(struct intel_wifi_trans_gen1 *gen1, struct intel_wifi_mmio *mmio, const struct intel_wifi_device *device);

/*
 * Powers the device up: ownership, the 9000 family's persistence bit, reset,
 * ownership again, the power-up, the 9000 family's MSI, interrupts off and
 * acknowledged, and the radio switch.  Reports FAILED when the switch turns
 * the radio off (rf_disabled) or the persistence bit is write-protected.
 */
int drv_intel_wifi_trans_gen1_start_hw(struct intel_wifi_trans_gen1 *gen1);

/*
 * Stops the device: the transmit FIFOs and channels, the receive DMA, the
 * interrupts, then the shared stop (master stop and reset).  Every stage runs
 * even after an earlier one failed; the first failure is reported.
 */
int drv_intel_wifi_trans_gen1_stop_device(struct intel_wifi_trans_gen1 *gen1);

/*
 * Starts the receive side on the memory of the running boot: the rings and
 * status in the device's registers (the device held awake), the interrupt
 * coalescing, and every buffer but one given to the device.
 */
int drv_intel_wifi_trans_gen1_rx_init(struct intel_wifi_trans_gen1 *gen1);

/*
 * Copies the next received packet (its first word included) into bytes and
 * its length into *length.  Reports STALE when nothing arrived, FULL when the
 * packet is longer than capacity (the packet is dropped), and FAILED when the
 * device names a buffer it does not hold (the receive side stops).  A buffer
 * goes back to the device once its last packet has been taken.
 */
int drv_intel_wifi_trans_gen1_rx_next_packet(struct intel_wifi_trans_gen1 *gen1, uint8_t *bytes, size_t capacity, size_t *length);

/*
 * The command queue (queue 0): 32 slots over the queue's 256 TFDs.  A command
 * of up to 316 payload bytes lives in the slot of its TFD (index & 31), a
 * longer one (up to 4088 bytes) in the single external buffer.  Its first 20
 * bytes are the TFD's first buffer and the rest its second.  The header is
 * the 4-byte form for group 0 and the 8-byte form otherwise; the sequence is
 * queue << 8 | TFD index.  Commands are prepared, rung and completed in order,
 * at most 31 outstanding; only the newest prepared one may be aborted.  The
 * functions report the transport's results (INTEL_WIFI_TRANS_*).
 */
int drv_intel_wifi_trans_gen1_command_init(struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_command_ring_ready(const struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_command_prepare(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_command_id *command, const void *payload, size_t payload_length, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen1_command_publish(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen1_command_abort_prepared(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen1_command_complete(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_ring_token *token);
size_t drv_intel_wifi_trans_gen1_command_pending_count(const struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_command_oldest(const struct intel_wifi_trans_gen1 *gen1, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_gen1_command_after_device_reset(struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_command_reset_take(struct intel_wifi_trans_gen1 *gen1);

/* Reads or writes one CSR through the MMIO layer's backend. */
int drv_intel_wifi_trans_gen1_csr_read(struct intel_wifi_trans_gen1 *gen1, uint32_t offset, uint32_t *value);
int drv_intel_wifi_trans_gen1_csr_write(struct intel_wifi_trans_gen1 *gen1, uint32_t offset, uint32_t value);

/* Maps a result of the MMIO layer to the transport's. */
int drv_intel_wifi_trans_gen1_from_mmio(int result);

#endif
