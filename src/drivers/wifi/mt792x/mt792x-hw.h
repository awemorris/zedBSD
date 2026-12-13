/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x driver's hardware-facing functions, shared between its files.
 *
 * Every function here runs in thread context with the controller's
 * lifecycle lock held unless its comment says otherwise, returns 0 or a
 * positive errno, and finishes within the bound its comment states (radio
 * methods of the WLAN layer must return promptly).  The file that defines
 * each group is named in the group's comment.
 *
 * Reports to the WLAN layer follow two rules:
 *   - Latching reports (wlan_station_report_scan_channel_ready,
 *     _scan_channel_complete, _scan_error, _tx_ba, _rx_ba) may be made
 *     anywhere, the lifecycle lock held or not.
 *   - Reports that take the station's control gate (wlan_station_report_
 *     frame, _scan_frame, _tx_complete, _link_loss) are only queued
 *     (mt792x-report.h) and are delivered by
 *     drv_mt792x_txrx_report_flush(), which the poll calls with no driver
 *     lock held.  A radio method never delivers them (the WLAN layer may
 *     hold the gate while it calls the method).
 * The poll (net_device poll_receive) is the only caller of the flush and of
 * drv_mt792x_recover_run(); it reschedules itself while tokens, async
 * commands, parked sequence numbers or reports are outstanding, so the
 * watchdogs below run without a timer of their own.
 */

#ifndef KERN_DRIVERS_MT792X_HW_H
#define KERN_DRIVERS_MT792X_HW_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-internal.h"

/*
 * mt792x-mmio.c: register access through the remap rules.
 */

/* Binds the MMIO state to a mapped BAR and a layout.  No lock needed. */
int drv_mt792x_mmio_init(struct mt792x_mmio *mmio, volatile void *base,
	size_t size, const struct mt792x_remap_layout *layout);

/*
 * Reads or writes one 32-bit logical register.  A remapped access writes
 * the remap register (only when its cached value differs), reads it back,
 * then accesses the window, all under the MMIO lock.  An address no rule
 * covers is not accessed: the read returns 0xffffffff, the write does
 * nothing, and one log line per second is printed.  Callable from the
 * interrupt handler for direct addresses only.
 */
uint32_t drv_mt792x_mmio_read32(struct mt792x_mmio *mmio, uint32_t address);
void drv_mt792x_mmio_write32(struct mt792x_mmio *mmio, uint32_t address,
	uint32_t value);
void drv_mt792x_mmio_rmw32(struct mt792x_mmio *mmio, uint32_t address,
	uint32_t clear, uint32_t set);

/*
 * Waits until (register & mask) == value, reading every 10 us up to
 * timeout_us, sleeping (not spinning) when timeout_us is above 1000.
 * Returns 0; ETIMEDOUT.
 */
int drv_mt792x_mmio_poll(struct mt792x_mmio *mmio, uint32_t address,
	uint32_t mask, uint32_t value, uint32_t timeout_us);

/*
 * mt792x-pci.c: power ownership and reset.
 */

/*
 * Takes the chip from the firmware: clear-own on the host own register and
 * wait for the sync bit to clear (2 ms after each request when the link
 * may be in a low-power state), up to 10 tries; connac2 then also sets
 * driver-own in the top low-power register and waits 500 ms for
 * firmware-own to clear.  ETIMEDOUT.
 */
int drv_mt792x_driver_own(struct mt792x_controller *controller);
/* Gives the chip back to the firmware (set-own, up to 10 tries).  ETIMEDOUT. */
int drv_mt792x_firmware_own(struct mt792x_controller *controller);
/* Resets the Wi-Fi subsystem by the row's reset kind.  ETIMEDOUT. */
int drv_mt792x_wfsys_reset(struct mt792x_controller *controller);

/*
 * mt792x-dma.c: ring memory and the WFDMA engine.
 */

/*
 * Allocates (first call) or clears (later calls) every ring of the row's
 * layout, the MCU and FWDL slot buffers, the receive buffers and the token
 * buffers; arms every receive descriptor; writes each ring's base, count
 * and indexes.  Every DMA buffer must lie below 4 GiB (its device address
 * plus size): EIO otherwise.  ENOMEM; the partial allocation is kept for
 * the next call or for drv_mt792x_dma_free().
 */
int drv_mt792x_dma_setup(struct mt792x_controller *controller);
/*
 * Enables the WFDMA (prefetch, index reset, global configuration), writes
 * the PCIe MAC interrupt enable (0xff) and the host interrupt mask of every
 * present ring and the MCU notice (whose wake bit alone is enabled).  The
 * rings must be set up.
 */
int drv_mt792x_dma_enable(struct mt792x_controller *controller);
/*
 * Disables the WFDMA and waits up to 100 ms for it to go idle; with force,
 * also resets its logic.  ETIMEDOUT when it stays busy (the caller treats
 * that as fatal).
 */
int drv_mt792x_dma_disable(struct mt792x_controller *controller, int force);
/* Frees all ring memory.  Only with the DMA disabled and the chip reset. */
void drv_mt792x_dma_free(struct mt792x_controller *controller);
/*
 * Queues one MCU command or firmware piece: copies head (head_length) and
 * body (body_length) into the next slot buffer of the MCU or FWDL ring,
 * writes its descriptor and the CPU index.  EINVAL for the data ring or a
 * total above the slot size; ENOBUFS when the ring is full.
 */
int drv_mt792x_dma_tx_copy(struct mt792x_controller *controller,
	enum mt792x_ring_role role, const uint8_t *head, size_t head_length,
	const uint8_t *body, size_t body_length);
/*
 * Queues one data-ring descriptor for token's buffer (TXD, TXP and frame
 * already written there), length bytes of TXD and TXP.  The buffer is the
 * one of the slot drv_mt792x_token_slot() names; EINVAL when the token is
 * not out.  ENOBUFS when full.
 */
int drv_mt792x_dma_tx_token(struct mt792x_controller *controller,
	uint16_t token, uint16_t length);
/*
 * Reclaims a transmit ring up to the chip's DMA index (never past it).
 * ERANGE for an index outside the window (counted in index_refusals; the
 * second in a row latches MT792X_FATAL_RING_INDEX).  The data ring's slots
 * free only their descriptor: the TXD, TXP and frame stay with the token.
 */
int drv_mt792x_dma_tx_reclaim(struct mt792x_controller *controller,
	enum mt792x_ring_role role);

/*
 * mt792x-mcuq.c: the MCU transport.
 */

/*
 * Sends one command and waits for its answer.  Sequence numbers still held
 * (an outstanding or orphaned command, or a quiet number) are skipped.
 * While waiting it services the rings itself by calling
 * drv_mt792x_txrx_poll() (interrupts may stay masked): events go to
 * drv_mt792x_mcuq_event(), which matches the answer or queues unsolicited
 * events (MT792X_MCU_EVENT_QUEUE_MAX, the oldest dropped and counted);
 * TX-free notices go to the tokens and their completions to the report
 * queue; frames are queued as reports.  Nothing is delivered to the WLAN
 * layer from here, and the queued events are not drained here.
 * On the answer: the payload is copied to answer (truncated to capacity),
 * *status holds the answer's status (0 for payload answers), returns 0.
 * When deadline_ticks (the caller's, e.g. a radio method's) passes first:
 * EINPROGRESS; the command is parked as an orphan async slot until its
 * answer (dropped) or the firmware limit; not fatal.  When the firmware
 * limit (MT792X_MCU_TIMEOUT_MS from the send) passes: ETIMEDOUT and
 * MT792X_FATAL_COMMAND_TIMEOUT is latched.  EIO immediately when halted;
 * EBUSY when a waited command is already outstanding; ENOBUFS when no
 * sequence number is free.  answer may be NULL.
 */
int drv_mt792x_mcuq_send_wait(struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command, const uint8_t *payload,
	size_t length, uint64_t deadline_ticks, uint8_t *answer,
	size_t capacity, size_t *answer_length, int32_t *status);
/*
 * Sends one command without waiting.  A command with an answer kind other
 * than NONE takes an async slot with purpose and tid until its answer (given
 * to drv_mt792x_radio_async_done() unless the purpose is IGNORE) or the
 * firmware limit (fatal, except for purpose IGNORE: see
 * drv_mt792x_mcuq_expire()).  A command with answer NONE takes no slot; its
 * sequence number stays unused for MT792X_MCU_SEQ_QUIET_MS, and an answer
 * that arrives with a parked number (the firmware acknowledges EXT commands
 * even when the driver does not wait) is dropped and counted, not treated
 * as unmatched.  EIO when halted; ENOBUFS when the slots or sequence
 * numbers are exhausted.
 */
int drv_mt792x_mcuq_send_async(struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command, const uint8_t *payload,
	size_t length, uint8_t purpose, uint8_t tid);
/*
 * Sends a firmware body in pieces of MT792X_SCATTER_MAX on the FWDL ring,
 * reclaiming the ring while it is full, until deadline_ticks (ETIMEDOUT).
 */
int drv_mt792x_mcuq_scatter(struct mt792x_controller *controller,
	const uint8_t *bytes, size_t length, uint64_t deadline_ticks);
/*
 * Hands one event packet from a receive ring to the transport: an answer is
 * matched by sequence number to the waited command, an async slot, an
 * orphan or a parked number (dropped and counted when nothing matches); an
 * unsolicited event is always queued, never handed to the radio here.
 */
void drv_mt792x_mcuq_event(struct mt792x_controller *controller,
	const uint8_t *packet, size_t length);
/*
 * Gives the queued unsolicited events to drv_mt792x_radio_event(), oldest
 * first.  Called by the poll after drv_mt792x_txrx_poll(), never while a
 * command is waited for.
 */
void drv_mt792x_mcuq_drain_events(struct mt792x_controller *controller);
/*
 * Expires async slots at the firmware limit: ETIMEDOUT (and the fatal
 * latch) when one passed it.  A slot of purpose IGNORE that passed the
 * limit is only freed and counted (one log line per second): the reference
 * driver sends those commands without waiting, so a missing answer is not
 * taken as a dead firmware.
 */
int drv_mt792x_mcuq_expire(struct mt792x_controller *controller,
	uint64_t now_ticks);
/* Whether async slots or parked numbers are outstanding (poll reschedule). */
int drv_mt792x_mcuq_busy(const struct mt792x_controller *controller);
/* From now on every send fails with EIO at once (the firmware is dead). */
void drv_mt792x_mcuq_halt(struct mt792x_controller *controller);
/* Forgets every wait, slot, number and queued event; clears halted. */
void drv_mt792x_mcuq_reset(struct mt792x_controller *controller);

/*
 * mt792x-fwimage.c: firmware files.
 */

/* One firmware file in kernel memory. */
struct mt792x_fwimage {
	uint8_t *bytes;
	size_t size;
};

/*
 * Reads /lib/firmware/<file->path> and accepts it only when its size and
 * SHA-256 equal the row's.  ENOENT when missing or refused (logged:
 * "mt792x: firmware <path> refused (size|digest)"); ENOMEM.  No lock held
 * (it may sleep on the file system).
 */
int drv_mt792x_fwimage_load(const struct mt792x_firmware_file *file,
	struct mt792x_fwimage *image);
void drv_mt792x_fwimage_release(struct mt792x_fwimage *image);

/*
 * mt792x-fwload.c: one firmware epoch's start.
 */

/*
 * Brings up the firmware of the controller's row: driver own, subsystem
 * reset, rings and DMA (with the PCIe MAC interrupt enable), power, patch
 * (skipped without giving the lock back when the chip already has it), RAM
 * image, ready wait, NIC capability, efuse hardware type, CLC, efuse mode,
 * MAC setup, MAC enable, channel domain, transmit power, receive path and
 * the radio LED, logging one line per stage.  The files are loaded before
 * the lock is taken and released when it returns.  On success the
 * controller is RUNNING with ram_info, patch_info, nic, hw_type and
 * firmware_cnm filled.  EIO, ETIMEDOUT, ENOENT; on failure the DMA is
 * disabled and the chip reset.
 */
int drv_mt792x_fwload_run(struct mt792x_controller *controller,
	uint64_t deadline_ticks);

/*
 * mt792x-txrx.c: the data paths.
 */

/*
 * Copies one 802.11 frame into a token buffer after its TXD and TXP and
 * queues it.  protect strips the CCMP header first.  ENOBUFS when tokens or
 * ring slots are out; EINVAL for a malformed frame.
 */
int drv_mt792x_txrx_send(struct mt792x_controller *controller,
	const uint8_t *frame, size_t length, const struct mt792x_token_owner *owner,
	int protect, int fixed_rate);
/*
 * Services the receive rings and transmit reclaim for at most budget
 * packets: frames and completions to the report queue, events to the
 * transport (drv_mt792x_mcuq_event()), TX-free notices to the tokens.  A
 * notice entry whose token the table refuses (ERANGE, ENOENT or ESTALE from
 * drv_mt792x_token_release()) frees and reports nothing; it is counted by
 * reason and logged at most once per second.  Stops early when the report queue has no frame slot.  Called by the poll
 * and by drv_mt792x_mcuq_send_wait() while it waits.  Returns the packets
 * handled.
 */
unsigned drv_mt792x_txrx_poll(struct mt792x_controller *controller,
	unsigned budget);
/*
 * Delivers the report queue to the WLAN layer.  Called by the poll with no
 * driver lock held and outside every radio method: it takes the lifecycle
 * lock to take one report, drops it to deliver, retakes it to release.
 * After a link-loss report it requests the restart when restart_pending is
 * set (and clears it).  Returns the reports delivered.
 */
unsigned drv_mt792x_txrx_report_flush(struct mt792x_controller *controller);
/*
 * The transmit watchdogs: ETIMEDOUT when the data ring holds descriptors and
 * its DMA index has not moved for 2500 ms, or when the oldest token has been
 * out for MT792X_TOKEN_STALL_MS.  Also ends a block-ack preparation whose
 * deadline passed (FAILED, ETIMEDOUT).
 */
int drv_mt792x_txrx_watchdog(struct mt792x_controller *controller,
	uint64_t now_ticks);
/*
 * Returns every token without reporting it; the WLAN layer gives the
 * generation's packets back itself.  Only with the device stopped.
 */
void drv_mt792x_txrx_forget(struct mt792x_controller *controller);

/*
 * mt792x-radio.c: the WLAN radio methods and their event hooks.
 */

/* The radio methods given to wlan_station_attach(). */
extern const struct wlan_radio_ops drv_mt792x_radio_ops;
/*
 * An unsolicited MCU event (scan finished, ROC granted, beacon lost).
 * Latching reports are made here; a beacon loss is queued as a link-loss
 * report.
 */
void drv_mt792x_radio_event(struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event);
/* The answer (or ETIMEDOUT/EIO) of an async command. */
void drv_mt792x_radio_async_done(struct mt792x_controller *controller,
	const struct mt792x_mcu_async *slot, int error, int32_t status);
/*
 * A transmit completion of a TID with a block-ack preparation pending:
 * reports PREPARED when the TID's last token came back.
 */
void drv_mt792x_radio_tid_drained(struct mt792x_controller *controller,
	uint8_t tid);
/* Forgets the connection copy without commands (session stopped). */
void drv_mt792x_radio_forget(struct mt792x_controller *controller);

/*
 * mt792x-recover.c: the fatal path.
 */

/*
 * Records the first fatal cause, halts the transport and schedules the
 * poll (net_device_schedule_poll) so the recovery runs even when the chip
 * raises no interrupt.  Lock held.
 */
void drv_mt792x_recover_latch(struct mt792x_controller *controller,
	enum mt792x_fatal cause, int detail);
/*
 * Stops the device, forgets the host state without commands, queues the
 * link-loss report and sets restart_pending; the flush requests the restart
 * (wlan_station_restart_request) right after it delivered that report.
 * Called from the poll with the lock held, before the report flush.
 * Returns 0 when the device was stopped (restart pending); EIO when it
 * could not be stopped (quarantined, retirement retry armed).
 */
int drv_mt792x_recover_run(struct mt792x_controller *controller);
/*
 * Stops the device for any reason (close, recovery, detach, shutdown,
 * suspend): interrupts masked, DMA disabled, subsystem reset, rings
 * forgotten.  EIO when the reset could not be confirmed.
 */
int drv_mt792x_device_stop(struct mt792x_controller *controller);

#endif
