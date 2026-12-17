/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire manager hardware: its start-up sequence, command batches,
 * peripheral status, interrupt service, data port registers and bank
 * state.
 *
 * The module knows only the register window it is given; it knows nothing of
 * the audio controller around it.  The manager's registers fall into two
 * spaces, the base space and the IP space, and the module touches each
 * through its own helper.
 *
 * Every function except sdw_cdns_bind must be called by the bus layer with
 * its bus lock (sdw_mutex) held; the module takes no lock of its own and
 * checks the lock on entry.
 */

#ifndef SDW_CDNS_H
#define SDW_CDNS_H

#include <stdint.h>

#include <drivers/kapi/lock.h>

#include "ace-io.h"
#include "sdw-alloc.h"

/*
 * The most command words a batch may carry.
 */
#define SDW_CDNS_BATCH_MAX 8U

/*
 * The Cadence manager.
 *
 * One instance stands for the manager of the one SoundWire link.  It is
 * initialised once by sdw_cdns_bind and is used only under the bus lock; it
 * lives as long as the controller.
 */
struct sdw_cdns {
	/* fields: begin */
	const struct drv_ace_io *io;
	uint32_t base;
	struct mutex *bus_lock;

	/* The number of the link the manager serves, for the log lines. */
	unsigned link;
	unsigned fifo_level;
	unsigned batches;
	unsigned stale_responses;
	unsigned timeouts;
	unsigned parity_errors;
	unsigned ctrl_clashes;
	unsigned data_clashes;
	/* fields: end */
};

/*
 * The events the manager reports to the bus layer.
 *
 * One instance is filled by one call of sdw_cdns_service; it counts the error
 * interrupts that were seen and records the per-peripheral status.
 */
struct sdw_cdns_events {
	/* fields: begin */
	unsigned reserved;
	uint32_t intstat;
	uint32_t slave_status;
	unsigned slave_event;
	unsigned parity;
	unsigned ctrl_clash;
	unsigned data_clash;
	/* fields: end */
};

/*
 * Binds a manager to its register window and to the lock that guards it.
 *
 * Input: cdns is not NULL; io is not NULL and outlives cdns; base is the
 * offset of the manager's window; bus_lock is the bus layer's mutex and is
 * not NULL.
 * Output: cdns is initialised and does not touch the hardware.
 * Precondition: called once, before any other function, from attach, with
 * no other thread or interrupt using cdns.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without the bus lock.
 */
void
sdw_cdns_bind(
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t base,
	struct mutex *bus_lock);

/*
 * Starts the manager and brings the link out of reset.
 *
 * Input: cdns is bound; shape describes the frame.
 * Output: on success the manager runs in normal mode with the frame shape,
 * clock divider and stream sync period set, its interrupts unmasked except
 * the command-response one, the self-clearing bits verified clear, and the
 * command FIFO level remembered.  The hardware reset has been released.
 * Precondition: the link is powered and the bus lock is held.
 * Errors: ETIMEDOUT when a configuration update does not complete, EINVAL
 * for a NULL argument or an unsupported shape.
 * Spec: Cadence manager programming sequence (vendor specific).
 * Untrusted input: every wait is bounded; a hardware reset bit that does not
 * clear is logged, not waited for.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_cdns_setup(
	struct sdw_cdns *cdns,
	const struct sdw_bus_shape *shape);

/*
 * Masks every manager interrupt.
 *
 * Input: cdns is bound.
 * Output: the interrupt masks are zero.
 * Precondition: the bus lock is held.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: sdw_mutex held by the caller.
 */
void
sdw_cdns_stop(
	struct sdw_cdns *cdns);

/*
 * Sends one batch of commands and collects the responses.
 *
 * Input: words is an array of count command words, count is 1 to
 * SDW_CDNS_BATCH_MAX; responses is an array of count words.
 * Output: on success responses holds the response word of each command.  A
 * response left over from an earlier timed-out batch is discarded first.  On
 * a timeout the FIFOs are flushed.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: ETIMEDOUT when the responses do not arrive within 10 ms, EINVAL for
 * a bad count or NULL pointer.
 * Spec: Cadence manager command FIFO (vendor specific).
 * Untrusted input: register content is arbitrary; at most count words are
 * read and the wait is bounded.
 * Locks: sdw_mutex held by the caller; the call may sleep.
 */
int
sdw_cdns_xfer(
	struct sdw_cdns *cdns,
	const uint32_t *words,
	unsigned count,
	uint32_t *responses);

/*
 * Reads the status of every peripheral.
 *
 * Input: cdns is bound.
 * Output: returns the raw status word of the manager, two bits per
 * peripheral.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: none.
 * Spec: Cadence manager status register (vendor specific).
 * Untrusted input: the word is only returned.
 * Locks: sdw_mutex held by the caller.
 */
uint32_t
sdw_cdns_slave_status(
	struct sdw_cdns *cdns);

/*
 * Services the manager's interrupt causes.
 *
 * Input: cdns is bound; events is not NULL.
 * Output: on success the pending causes are cleared and described in
 * events; parity, clash and error causes are counted.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: EINVAL for a NULL argument.
 * Spec: Cadence manager interrupt registers (vendor specific).
 * Untrusted input: register content is arbitrary; the work is bounded.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_cdns_service(
	struct sdw_cdns *cdns,
	struct sdw_cdns_events *events);

/*
 * Configures a manager data interface.
 *
 * Input: cdns is bound; pdi is the interface number; channels is 1 to 8;
 * capture is nonzero for the recording direction.
 * Output: on success the interface's direction and channel mask are set and
 * its port is the interface number.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: EINVAL for a bad interface number or channel count.
 * Spec: Cadence manager PDI registers (vendor specific).
 * Untrusted input: arguments are range checked before they are shifted.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_cdns_pdi_config(
	struct sdw_cdns *cdns,
	unsigned pdi,
	unsigned channels,
	int capture);

/*
 * Writes the transport parameters of a manager data port into one bank.
 *
 * Input: cdns is bound; port is the manager's port number; layout is not
 * NULL; bank is 0 or 1.
 * Output: on success the port's word length, flow mode, data mode, sample
 * interval, offsets and columns are written to the register bank.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: EINVAL for a bad port, bank or layout.
 * Spec: Cadence manager port registers (vendor specific); MIPI SoundWire 1.2
 * data port transport parameters.
 * Untrusted input: layout fields are range checked before they are shifted.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_cdns_port_write(
	struct sdw_cdns *cdns,
	unsigned port,
	const struct sdw_dp_layout *layout,
	unsigned bank);

/*
 * Writes the channel enable mask of a manager data port into one bank.
 *
 * Input: cdns is bound; port is the manager's port number; bank is 0 or 1;
 * channel_mask is the mask, 0 disables the port.
 * Output: the bank's channel-enable register holds the mask.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: none; an out-of-range port or bank is ignored.
 * Spec: Cadence manager port registers (vendor specific).
 * Untrusted input: port and bank are range checked.
 * Locks: sdw_mutex held by the caller.
 */
void
sdw_cdns_channel_enable(
	struct sdw_cdns *cdns,
	unsigned port,
	unsigned bank,
	uint8_t channel_mask);

/*
 * Reads which register bank is active.
 *
 * Input: cdns is bound.
 * Output: returns 0 or 1.
 * Precondition: the manager is started and the bus lock is held.
 * Errors: none.
 * Spec: Cadence manager status register (vendor specific).
 * Untrusted input: the bit is only returned.
 * Locks: sdw_mutex held by the caller.
 */
unsigned
sdw_cdns_active_bank(
	struct sdw_cdns *cdns);

#endif
