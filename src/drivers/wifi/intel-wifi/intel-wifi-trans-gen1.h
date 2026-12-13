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
 * The step of a firmware load, for the log of a failure: the NIC
 * configuration and the receive and transmit registers, the handshake bits and
 * the load interrupt, the bounce buffer, the CPU reset release, the extended
 * address range, a chunk's programming, its wait and its acknowledgement, a
 * section's load status, and a CPU's end of load.
 */
#define INTEL_WIFI_GEN1_LOAD_NONE		0U
#define INTEL_WIFI_GEN1_LOAD_SETUP		1U
#define INTEL_WIFI_GEN1_LOAD_HANDSHAKE		2U
#define INTEL_WIFI_GEN1_LOAD_BOUNCE		3U
#define INTEL_WIFI_GEN1_LOAD_CPU_RESET		4U
#define INTEL_WIFI_GEN1_LOAD_EXTENDED		5U
#define INTEL_WIFI_GEN1_LOAD_CHUNK_PROGRAM	6U
#define INTEL_WIFI_GEN1_LOAD_CHUNK_WAIT		7U
#define INTEL_WIFI_GEN1_LOAD_CHUNK_ACK		8U
#define INTEL_WIFI_GEN1_LOAD_SECTION_STATUS	9U
#define INTEL_WIFI_GEN1_LOAD_CPU_DONE		10U
#define INTEL_WIFI_GEN1_LOAD_COMPLETE		11U

/*
 * The registers a failed firmware load reads for the log, in the order of
 * registers[] in the load trace.
 */
#define INTEL_WIFI_GEN1_TRACE_INT		0U
#define INTEL_WIFI_GEN1_TRACE_INT_MASK		1U
#define INTEL_WIFI_GEN1_TRACE_FH_INT		2U
#define INTEL_WIFI_GEN1_TRACE_GP_CONTROL	3U
#define INTEL_WIFI_GEN1_TRACE_RESET		4U
#define INTEL_WIFI_GEN1_TRACE_LOAD_STATUS	5U
#define INTEL_WIFI_GEN1_TRACE_TX_CONFIG		6U
#define INTEL_WIFI_GEN1_TRACE_TX_BUFFER		7U
#define INTEL_WIFI_GEN1_TRACE_TX_STATUS		8U
#define INTEL_WIFI_GEN1_TRACE_TX_ERROR		9U
#define INTEL_WIFI_GEN1_TRACE_LMPM_CHICK	10U
#define INTEL_WIFI_GEN1_TRACE_CPU_RESET		11U
#define INTEL_WIFI_GEN1_TRACE_REGISTERS		12U

/*
 * Where the last firmware load got to.
 *
 * step is the step running (INTEL_WIFI_GEN1_LOAD_*), COMPLETE once the load
 * ended well; result its transport result.  section is the index of the
 * section in the image's list, offset, destination and length the chunk
 * within it; chunks counts the chunks the device took.  wait and
 * wait_register are the transport's wait that ran out and the register it
 * read last, and waited_us how long the last chunk was waited for.  After a
 * failure registers[] holds the values read right then: the CSRs are read
 * without a hold (registers_read), the FH and periphery registers with one
 * (held_read), which a device that does not wake leaves unread.
 * bounce_address is the device address of the bounce buffer.
 */
struct intel_wifi_gen1_load_trace {
	uint32_t step;
	int32_t result;
	uint32_t section;
	uint32_t offset;
	uint32_t destination;
	uint32_t length;
	uint32_t chunks;
	uint32_t wait;
	uint32_t wait_register;
	uint32_t waited_us;
	uint32_t registers[INTEL_WIFI_GEN1_TRACE_REGISTERS];
	uint64_t bounce_address;
	uint8_t registers_read;
	uint8_t held_read;
};

/*
 * One transmit queue's host bookkeeping over its TFD ring (256 TFDs): the
 * oldest TFD the device still owns, the next TFD the host fills, and how many
 * TFDs are outstanding.  active is set while the queue may take frames.
 *
 * slot_count is the number of frame slots of a data queue
 * (drv_intel_wifi_gen1_dma_data_slot_count(), set by tx_init; 0 for the
 * command queue): an aggregating queue holds at most slot_count - 1
 * frames, any other data queue at most INTEL_WIFI_GEN1_DATA_SLOTS - 1.
 * read_sequence and next_sequence are the 12-bit sequence numbers of the
 * oldest outstanding frame and of the next frame; txq_enable sets both to
 * the start it reports, every frame queued adds one to next_sequence and
 * every frame retired adds one to read_sequence (modulo 4096), so their
 * low eight bits are read_ptr and write_ptr.  aggregate is set while the
 * scheduler builds aggregates from the queue (txq_aggregate): the transport
 * then writes next_sequence into each QoS data frame it queues, refuses
 * any other frame, and a firmware position (a 12-bit sequence number)
 * retires frames only when (position - read_sequence) mod 4096 is between
 * 1 and used.  The driver turns aggregation on once per QoS connection,
 * while the queue is still empty, and txq_enable and txq_disable turn it
 * off.
 */
struct intel_wifi_gen1_txq {
	uint16_t read_ptr;
	uint16_t write_ptr;
	uint16_t used;
	uint8_t active;
	uint8_t aggregate;
	uint16_t slot_count;
	uint16_t read_sequence;
	uint16_t next_sequence;
};

/*
 * The data frame in one slot of a data queue: the caller's cookie and the
 * station whose byte-count entry the frame wrote.  active is set while the
 * device may read the frame.  The data transmit path also records the
 * frame's connection, key, packet number, deadline and length there.
 */
struct intel_wifi_gen1_tx_slot {
	uint64_t cookie;
	uint64_t connection_generation;
	uint64_t key_generation;
	uint64_t packet_number;
	uint64_t deadline;
	uint16_t frame_length;
	uint8_t station;
	uint8_t active;
};

/*
 * A data frame as the caller built it.
 *
 * command holds the bytes the TFD's first two buffers carry: the 4-byte
 * command header, the transmit command and the 802.11 header (with the pad
 * that aligns it), more than 20 and at most 128 bytes.  body is the rest of
 * the frame (none, or at most 3968 bytes).  frame_length is the length the
 * transmit command names, which the byte-count entry counts together with the
 * CCMP MIC when ccmp is nonzero; station is the entry's station (0 to 15).
 * cookie comes back when the frame is retired.
 */
struct intel_wifi_gen1_tx_frame {
	const uint8_t *command;
	size_t command_length;
	const uint8_t *body;
	size_t body_length;
	size_t frame_length;
	uint64_t cookie;
	uint8_t station;
	uint8_t ccmp;
};

/*
 * One firmware image as the transport loads it: the whole file (not copied),
 * the image's sections in file order with their marks, and the PHY SKU value
 * of the file, which the NIC configuration needs.
 */
struct intel_wifi_gen1_image {
	const uint8_t *file;
	size_t file_length;
	const struct intel_wifi_section *sections;
	size_t section_count;
	uint32_t phy_config;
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
 * command_reset_completed when such a reset emptied the queue.  The data
 * queues 1, 4 and 5 keep theirs in data[n - 1] and data_slot[n - 1] (n the
 * queue's index in the boot memory); data_reset_required is set when one of
 * their doorbell writes failed.  tx_hardware_generation and
 * tx_connection_generation name the firmware epoch and connection whose frames
 * the data transmit path takes; tx_poisoned is set once a frame's fate became
 * unknown (a failed doorbell, a timeout) and holds until the queues are
 * emptied.  interrupt_mask is the interrupt mask the
 * transport enabled (0 while interrupts are off).  quiesced is set once the
 * transport stopped taking work.  scheduler_base is the scheduler's SRAM base
 * the device reported when the firmware came alive, and
 * scheduler_base_alive the one the ALIVE notification named (they differ
 * only on a broken device; the device's value is used).  alive_done is set
 * once the transmit side runs on the alive firmware.  load_trace records
 * where the last firmware load got to; a stop leaves it as it is.
 * stop_idle_timeouts says which DMA of the last stop did not report idle in
 * time (bit 0 the transmit channels, bit 1 the receive DMA) and
 * stop_idle_register the status register read last; the reset of the stop
 * halted that DMA all the same.  stop_dma_skipped is set when the last stop
 * found the device already reset and so had no DMA to stop.
 */
struct intel_wifi_trans_gen1 {
	struct intel_wifi_mmio *mmio;
	const struct intel_wifi_device *device;
	struct intel_wifi_gen1_dma *dma;
	uint32_t last_wait;
	uint32_t last_register;
	struct intel_wifi_gen1_load_trace load_trace;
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
	struct intel_wifi_gen1_txq data[INTEL_WIFI_GEN1_DATA_QUEUES];
	struct intel_wifi_gen1_tx_slot data_slot[INTEL_WIFI_GEN1_DATA_QUEUES][INTEL_WIFI_GEN1_DATA_QUEUE_SLOTS_MAX];
	uint8_t data_reset_required[INTEL_WIFI_GEN1_DATA_QUEUES];
	uint64_t tx_connection_generation;
	uint32_t tx_hardware_generation;
	uint8_t tx_poisoned;
	uint32_t interrupt_mask;
	uint32_t scheduler_base;
	uint32_t scheduler_base_alive;
	uint8_t alive_done;
	uint8_t quiesced;
	uint8_t hardware_started;
	uint8_t rf_disabled;
	uint8_t failed;
	uint8_t stop_idle_timeouts;
	uint8_t stop_dma_skipped;
	uint32_t stop_idle_register;
};

/* The DMA of a stop that did not report idle in time (stop_idle_timeouts). */
#define INTEL_WIFI_GEN1_STOP_IDLE_TX	0x01U
#define INTEL_WIFI_GEN1_STOP_IDLE_RX	0x02U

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
 *
 * A DMA that does not report idle in time is not a failure once the shared
 * stop succeeded, since its reset halts the DMA; stop_idle_timeouts records
 * it for the log.  A device the shared stop already reset (its clock is not
 * running, so it cannot be held awake) has no DMA left to stop: a retried
 * stop skips that stage, sets stop_dma_skipped and runs the rest.
 */
int drv_intel_wifi_trans_gen1_stop_device(struct intel_wifi_trans_gen1 *gen1);

/*
 * Loads a firmware image on a powered device whose boot memory is prepared:
 * the NIC configuration, the receive and transmit sides, then the image's
 * sections through the service channel, the first CPU's up to the first
 * mark and the second CPU's up to the next one (the paged sections after
 * the paging mark are not loaded here), each section split into chunks of at
 * most 128 KiB through the bounce buffer.  Each chunk waits at most 5 s.  On
 * return the firmware runs and its ALIVE notification is due; the
 * interrupts of the running firmware are enabled.
 */
int drv_intel_wifi_trans_gen1_load_firmware(struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_gen1_image *image);

/*
 * Starts the transmit side once the firmware reported ALIVE with the
 * scheduler's SRAM base (scheduler_base): the data queues and the command
 * queue emptied, the scheduler's queue contexts, status and translation
 * table cleared, the byte-count table's base, the command queue (queue 0 on
 * FIFO 7) enabled at index 0, every FIFO and transmit channel on, and the
 * scheduler's automatic retry.  The device is held awake throughout.  A
 * failure leaves the transport failed: only a stop and a new boot recover.
 */
int drv_intel_wifi_trans_gen1_after_alive(struct intel_wifi_trans_gen1 *gen1, uint32_t scheduler_base);

/*
 * Stops taking work before the device is reset: no new command or frame,
 * interrupts masked and acknowledged, and the receive DMA stopped and idle
 * (the device held awake).  Reports FAILED, the transport failed, when a
 * command was still outstanding; it is retired by the device reset
 * (command_after_device_reset).  A transport already quiesced with its
 * receive DMA stopped has nothing to do.
 */
int drv_intel_wifi_trans_gen1_quiesce(struct intel_wifi_trans_gen1 *gen1);

/*
 * The interrupts.  enable_interrupts enables the causes of the firmware load
 * (runtime 0) or of the running firmware; disable_interrupts masks and
 * acknowledges every cause.  interrupt_claim masks the device's interrupt,
 * reads and acknowledges the causes, rearms the periodic receive interrupt
 * when the receive side has work, and reports the causes; interrupt_rearm
 * restores the enabled mask, so a cause still pending raises a new interrupt.
 * The claim reports IO when the device reads as all ones (it is gone).
 */
int drv_intel_wifi_trans_gen1_enable_interrupts(struct intel_wifi_trans_gen1 *gen1, int runtime);
int drv_intel_wifi_trans_gen1_disable_interrupts(struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_interrupt_claim(struct intel_wifi_trans_gen1 *gen1, struct intel_wifi_trans_causes *causes);
int drv_intel_wifi_trans_gen1_interrupt_rearm(struct intel_wifi_trans_gen1 *gen1);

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

/*
 * The data queues 1, 4 and 5: 32 frame slots over each queue's 256 TFDs, at
 * most 31 frames outstanding.  A frame's command bytes are the TFD's first
 * buffer (20 bytes) and second buffer (the rest), its body the third; the
 * scheduler's byte-count entry of the TFD gets the frame's length.  The
 * functions report the transport's results (INTEL_WIFI_TRANS_*).
 *
 * tx_init empties every data queue of a new boot.  txq_enable starts a queue
 * at a sequence number (0 to 4095), the queue's first TFD being ssn & 255;
 * the firmware sets up the scheduler for it afterwards.  On the 8000 family
 * the scheduler stalls when its write index moves by a nonzero multiple of 64,
 * so the queue then starts one later; *start is the sequence number the queue
 * starts at, which the scheduler's setup must name.  txq_disable drops the
 * frames still outstanding.  tx_submit fills the next TFD and rings the
 * doorbell; *index is the frame's TFD.  tx_reclaim retires the frames before
 * the TFD ssn & 255 names, oldest first.  txq_disable and tx_reclaim give the
 * cookies of the frames they drop or retire in cookies, at most capacity of
 * them, and their number in *count.
 */
int drv_intel_wifi_trans_gen1_tx_init(struct intel_wifi_trans_gen1 *gen1);
int drv_intel_wifi_trans_gen1_txq_enable(struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint16_t ssn, uint16_t *start);
int drv_intel_wifi_trans_gen1_txq_disable(struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint64_t *cookies, size_t capacity, size_t *count);
int drv_intel_wifi_trans_gen1_tx_submit(struct intel_wifi_trans_gen1 *gen1, unsigned queue, const struct intel_wifi_gen1_tx_frame *frame, uint8_t *index);
int drv_intel_wifi_trans_gen1_tx_reclaim(struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint16_t ssn, uint64_t *cookies, size_t capacity, size_t *count);
size_t drv_intel_wifi_trans_gen1_tx_pending_count(const struct intel_wifi_trans_gen1 *gen1, unsigned queue);

/*
 * Turns aggregation of a running data queue on (aggregate 1) or off (0),
 * as the scheduler's queue setup is about to say.
 *
 * gen1: a running transport.  queue: INTEL_WIFI_GEN1_AGGREGATE_QUEUE (no
 * other queue aggregates).  The queue must be active and hold no frame:
 * the sequence numbers keep running from next_sequence, which is the
 * sequence number the scheduler's setup must name as the queue's start.
 * Output: txq->aggregate; *next_sequence (may be NULL) the queue's
 * next_sequence.  Nothing changes on an error.
 * Errors: INTEL_WIFI_TRANS_INVALID for a missing transport, another queue
 * or aggregate above 1; INTEL_WIFI_TRANS_ORDER for a queue that is not
 * active or holds frames.
 */
int drv_intel_wifi_trans_gen1_txq_aggregate(struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint8_t aggregate, uint16_t *next_sequence);

/*
 * Retires the oldest frame of a data queue when a firmware position has
 * passed it, and describes it as the data transmit path's handle.
 *
 * sequence is the 12-bit sequence number before which the firmware is done
 * with the queue's frames (a block-ack notification's scheduler sequence,
 * or the scheduler sequence of a transmit response).  With
 * d = (sequence - read_sequence) mod 4096: d = 0 retires nothing
 * (INTEL_WIFI_TX_RING_PENDING); 1 <= d <= used retires the oldest frame
 * and reports it in *retired with acknowledged 1 (INTEL_WIFI_TX_RING_OK);
 * d > used retires nothing (INTEL_WIFI_TX_RING_STALE: the position is not
 * one in flight).  A caller retires every frame before the position by
 * calling until the result is not OK.
 * Errors: INTEL_WIFI_TX_RING_INVALID for missing arguments, a queue that
 * carries no data or a sequence above 4095; INTEL_WIFI_TX_RING_NOT_READY
 * without a bound connection or for a queue that is not active;
 * INTEL_WIFI_TX_RING_POISONED for a path that lost track of a frame;
 * INTEL_WIFI_TX_RING_MALFORMED for an oldest slot that holds no frame.
 * Untrusted input: sequence comes from the firmware; any value is handled
 * by the window check above, and nothing outside the queue is read.
 */
int drv_intel_wifi_trans_gen1_path_retire_before(struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint16_t sequence, struct intel_wifi_tx_ring_retired *retired);


/*
 * Tells the next TFD index of a running data queue and the device address of
 * its slot, where the command the next frame carries starts.
 */
int drv_intel_wifi_trans_gen1_tx_next(const struct intel_wifi_trans_gen1 *gen1, unsigned queue, uint8_t *index, uint64_t *address);

/*
 * Names the firmware epoch and the connection whose frames the data transmit
 * path takes (both nonzero), or clears them (both zero).
 */
int drv_intel_wifi_trans_gen1_tx_bind(struct intel_wifi_trans_gen1 *gen1, uint32_t hardware_generation, uint64_t connection_generation);

/* Reads or writes one CSR through the MMIO layer's backend. */
int drv_intel_wifi_trans_gen1_csr_read(struct intel_wifi_trans_gen1 *gen1, uint32_t offset, uint32_t *value);
int drv_intel_wifi_trans_gen1_csr_write(struct intel_wifi_trans_gen1 *gen1, uint32_t offset, uint32_t value);

/* Maps a result of the MMIO layer to the transport's. */
int drv_intel_wifi_trans_gen1_from_mmio(int result);

/*
 * Binds trans to a first-generation transport, and finds the transport
 * behind a trans (NULL when trans is of another generation).
 */
void drv_intel_wifi_trans_gen1_bind(struct intel_wifi_trans *trans, struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_device *device);
struct intel_wifi_trans_gen1 *drv_intel_wifi_trans_gen1_of(struct intel_wifi_trans *trans);

/*
 * The data transmit path over the data queues; the path state is the
 * struct intel_wifi_trans_gen1.
 */
const struct intel_wifi_tx_path_ops *drv_intel_wifi_trans_gen1_tx_path_ops(void);

#endif
