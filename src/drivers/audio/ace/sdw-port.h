/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire data ports: the transport parameters on both sides of the
 * link, the mirror of every port's intended state, and the bank switch that
 * applies a change.
 *
 * The mirror records the target state of each port; a failed hardware write
 * never rolls it back.  Every public function takes the bus lock inside and
 * uses only the bus's locked entry points, never its public ones.  Every
 * operation first compares the bus epoch with the one it remembers and, when
 * it changed, resets the mirror to idle and realigns the banks.
 */

#ifndef SDW_PORT_H
#define SDW_PORT_H

#include "sdw-alloc.h"
#include "sdw-bus.h"

/*
 * The data port mirror.
 *
 * One instance stands for the two data port pairs, playback and recording,
 * of the one bus.  It is initialised by sdw_port_init, is guarded by the bus
 * lock and lives as long as the controller.
 */
struct sdw_ports {
	/* fields: begin */
	struct sdw_bus *bus;

	/* The fixed layout of each pair; index 0 is playback, index 1 recording. */
	struct sdw_dp_layout layout[2];

	/*
	 * The target state of each pair: idle, prepared or enabled.  It is what
	 * the driver wants, and a failed register write never takes it back.
	 */
	unsigned state[2];

	/* The register bank that is active on both sides of the link, 0 or 1. */
	unsigned curr;

	/* The bus epoch the state and the bank above were worked out for. */
	unsigned epoch;
	/* fields: end */
};

/*
 * Initialises the mirror with the fixed layouts.
 *
 * Input: ports, bus, play and capture are not NULL; the layouts come from
 * sdw_alloc_fixed.
 * Output: on success every port is idle and the layouts are remembered.
 * Precondition: called once from attach, before any other function.
 * Errors: EINVAL for a NULL argument or an inconsistent layout.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without any lock.
 */
int
sdw_port_init(
	struct sdw_ports *ports,
	struct sdw_bus *bus,
	const struct sdw_dp_layout *play,
	const struct sdw_dp_layout *capture);

/*
 * Prepares the ports of one direction.
 *
 * Input: ports is initialised; capture is nonzero for the recording pair.
 * Output: on success the mirror state is PREPARED, the transport parameters
 * and a zero channel enable for every disabled port are written to the
 * inactive bank, the banks are switched, and the peripheral's channel is
 * prepared and acknowledged.  On error the mirror state is IDLE.
 * Precondition: the mirror state is IDLE or PREPARED.
 * Errors: EBUSY when the pair is enabled, EIO and ETIMEDOUT for a failed
 * access or a prepare that is not acknowledged within 100 ms.  A peripheral
 * that is not initialised is skipped and only the manager is written.
 * Spec: MIPI SoundWire 1.2 data port prepare and bank switch.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex; the caller may hold ctl_mutex, amp_mutex and
 * codec_mutex, and holds no sdw_mutex or irq_lock.
 */
int
sdw_port_prepare(
	struct sdw_ports *ports,
	int capture);

/*
 * Enables the ports of one direction.
 *
 * Input: ports is initialised; capture is nonzero for the recording pair.
 * Output: on success the mirror state is ENABLED, and the channel enables of
 * every enabled pair, including the other direction's, are written to the
 * inactive bank, which is then switched in.  On error the mirror state is
 * PREPARED.
 * Precondition: the mirror state is PREPARED.
 * Errors: EIO when the mirror state is IDLE (nothing is touched); 0 when it is
 * already ENABLED; otherwise as sdw_port_prepare.
 * Spec: MIPI SoundWire 1.2 bank switch.
 * Untrusted input: not applicable.
 * Locks: as sdw_port_prepare.
 */
int
sdw_port_enable(
	struct sdw_ports *ports,
	int capture);

/*
 * Disables the ports of one direction, as far as the hardware allows.
 *
 * Input: ports is initialised; capture is nonzero for the recording pair.
 * Output: the mirror state is PREPARED when it was ENABLED (and unchanged
 * otherwise) even if a write fails.  The channel enables of the pair are
 * zero in both banks; when the bank switch fails the active bank is written
 * directly.
 * Precondition: none.
 * Errors: the first hardware error is returned for logging only; the
 * operation continues past it.
 * Spec: MIPI SoundWire 1.2 bank switch.
 * Untrusted input: not applicable.
 * Locks: as sdw_port_prepare.
 */
int
sdw_port_disable(
	struct sdw_ports *ports,
	int capture);

/*
 * Releases the ports of one direction, as far as the hardware allows.
 *
 * Input: ports is initialised; capture is nonzero for the recording pair.
 * Output: the mirror state is IDLE even if a write fails; an enabled pair is
 * disabled first; the peripheral's channel is deprepared.
 * Precondition: none.
 * Errors: the first hardware error is returned for logging only; the
 * operation continues past it.
 * Spec: MIPI SoundWire 1.2 data port prepare.
 * Untrusted input: not applicable.
 * Locks: as sdw_port_prepare.
 */
int
sdw_port_deprepare(
	struct sdw_ports *ports,
	int capture);

/*
 * Brings the banks of the manager and the peripheral back into step.
 *
 * Input: ports is initialised.
 * Output: on success the mirror is idle, both banks hold zero channel
 * enables for every known port, and bank 0 is the active bank of both sides.
 * Precondition: no pair is enabled.
 * Errors: EIO and ETIMEDOUT for a failed access.
 * Spec: MIPI SoundWire 1.2 bank switch.
 * Untrusted input: not applicable.
 * Locks: as sdw_port_prepare.
 */
int
sdw_port_realign(
	struct sdw_ports *ports);

#endif
