/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security chips' class (the node's interface is <uapi/security.h>,
 * the whole in docs/architecture/security.md).
 *
 * A chip driver (drivers/tpm) registers a chip with what it is and its
 * operations.  The class publishes securityN and owns everything that does
 * not depend on the chip: who has it open, the claim, the copies of the
 * commands and responses, the time limits, the state a program sees, the
 * generation, and the order in which a chip is stopped before the system
 * sleeps or goes down.  The driver owns the registers, the list of allowed
 * commands and what the chip itself is told.
 *
 * Two locks: the operations mutex of the node is held around every
 * operation, and may be held for seconds; the node's spinlock guards the
 * claim, the generation and the state, so SECURITY_GET_INFO never waits for
 * a command.  A driver may take the firmware's own locks under the
 * operations mutex; nothing there comes back to a security node.
 */

#ifndef DRIVERS_GENERIC_SECURITY_H
#define DRIVERS_GENERIC_SECURITY_H

#include <stddef.h>
#include <stdint.h>

#include <uapi/security.h>

struct drv_security;

/* The most chips published at once. */
#define DRV_SECURITY_MAX		4U

/* How long the unloading of the leftovers may take when a claim begins and when it ends, in milliseconds. */
#define DRV_SECURITY_FLUSH_MS		2000U

/*
 * How long the sleep, the wake and the shutdown may take for one chip, all
 * of it, in milliseconds.  DRV_SECURITY_STOP_MS is the part of the sleep's
 * and the shutdown's time that waits for a command under way to stop.
 */
#define DRV_SECURITY_STOP_MS		3000U
#define DRV_SECURITY_SUSPEND_MS		5000U
#define DRV_SECURITY_RESUME_MS		3000U
#define DRV_SECURITY_SHUTDOWN_MS	3000U

/*
 * What a chip driver does for its node.  Every operation runs in thread
 * context with the node's operations mutex held, so a driver sees one call
 * at a time, and sleeps while it waits.  deadline is a clock_ticks() time.
 *
 *   check     tells whether a program may send the command: 0, EINVAL (its
 *             form) or EPERM (the command or a handle is not allowed).
 *             Reads the bytes only, never the chip.
 *   transmit  sends one command and takes its response.  Returns 0, EINTR,
 *             ETIMEDOUT, EMSGSIZE, EIO, EAGAIN or ENXIO.  While it waits it
 *             looks at three things: the deadline, a fatal signal of the
 *             process (EINTR), and drv_security_stopping().  When it sees
 *             SUSPENDED, it cancels the command just as for a fatal signal
 *             and returns EAGAIN; the response is dropped.  An ordinary
 *             signal does not stop it.
 *   flush     unloads every key and session left in the chip.  Called when a
 *             claim begins and when it ends, also while the process dies, so
 *             it does not look at signals; it does look at
 *             drv_security_stopping().  One given up there does no harm: the
 *             next claim unloads again before anybody gets the chip.
 *   recover   brings a chip that did not answer back to where it takes a
 *             command.  Called by a claim that finds the chip STUCK; 0 makes
 *             it READY with a new generation.
 *   suspend   saves the chip's state before the system sleeps.
 *   resume    starts the chip after the sleep and says whether the loaded
 *             keys and sessions were lost (*lost 1), which gives the node a
 *             new generation.  A chip that went to sleep STUCK is started
 *             too: one that answers is READY again, with *lost 1.
 *   shutdown  tells the chip that the power goes away.
 *
 * suspend, resume and shutdown run while the node is SUSPENDED or DOWN, so
 * they do not ask drv_security_stopping(); only their deadline ends them.
 */
struct drv_security_ops {
	int (*check)(void *context, const uint8_t *command, size_t size);
	int (*transmit)(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, uint64_t deadline);
	int (*flush)(void *context, uint64_t deadline);
	int (*recover)(void *context, uint64_t deadline);
	int (*suspend)(void *context, uint64_t deadline);
	int (*resume)(void *context, int *lost, uint64_t deadline);
	void (*shutdown)(void *context, uint64_t deadline);
};

/*
 * Publishes /dev/securityN for a chip.  info gives the fixed values and the
 * state the chip begins with (READY, STUCK or FAILED); its flags and
 * generation are not read.  The node lives as long as the system: there is
 * no unregister.  Returns 0 with the node in *security, EINVAL for a missing
 * part, ENOSPC when every number is taken, ENOMEM, or the error of
 * publishing the device.
 */
int drv_security_register(const struct drv_security_ops *ops, void *context, const struct security_info *info, struct drv_security **security);

/*
 * Asks, from inside transmit, flush or recover, whether the system wants the
 * chip to stop: 0, EAGAIN while the node is SUSPENDED, or ENXIO once it is
 * DOWN.  Takes the node's spinlock only.
 */
int drv_security_stopping(struct drv_security *security);

/*
 * Reports the chip's own condition, from inside an operation: READY, STUCK
 * (it did not stop when told to) or FAILED (it said that it is broken, which
 * lasts until a restart).  The class keeps it apart from the sleep and the
 * shutdown: what a program sees is DOWN, else SUSPENDED, else this
 * condition, so a chip that got stuck on the way to sleep is still STUCK
 * after the wake.
 */
void drv_security_condition(struct drv_security *security, uint32_t condition);

/*
 * The system's sleep, wake and shutdown.  The kernel calls these three
 * weakly, so a kernel without a chip driver links.  They return nothing: a
 * chip that fails is written to the log and never stops the sleep or the
 * shutdown.
 *
 * suspend_all and shutdown_all take one chip after the other in this order,
 * which must not change:
 *
 *   1. the state becomes SUSPENDED (DOWN for the shutdown) first, so that
 *      no new command begins;
 *   2. a command under way sees it (drv_security_stopping()) and is
 *      cancelled;
 *   3. the operations mutex is waited for, at most DRV_SECURITY_STOP_MS
 *      (3 seconds);
 *   4. a chip that did not stop in that time becomes STUCK, is told nothing,
 *      and the system goes on; one that stopped gets the operation, with
 *      what is left of the whole time.
 *
 * Waiting without the first two steps would hold the machine awake for as
 * long as a command may take, up to SECURITY_TRANSMIT_MAX_MS, because a
 * thread inside a system call is not frozen before it returns to user mode.
 */

/*
 * Before the system sleeps, ahead of the PCI devices.  At most
 * DRV_SECURITY_SUSPEND_MS (5 seconds) for one chip, the 3 seconds of the
 * stop included.
 */
void drv_security_suspend_all(void);

/*
 * After the system woke, behind the PCI devices, and at the end of every way
 * back out of a sleep that did not happen.  Not called while the system goes
 * straight back to sleep after a spurious wake.  At most
 * DRV_SECURITY_RESUME_MS (3 seconds) for one chip: its resume operation, the
 * new generation when the state was lost, and then the end of SUSPENDED.  A
 * node that is not SUSPENDED is left alone, so an extra call does nothing.
 */
void drv_security_resume_all(void);

/*
 * After the disks were flushed and before the PCI devices stop.  At most
 * DRV_SECURITY_SHUTDOWN_MS (3 seconds) for one chip, all of it: a command
 * that takes the whole time to stop leaves none for the shutdown operation.
 * There is no way back from here.
 */
void drv_security_shutdown_all(void);

#endif
