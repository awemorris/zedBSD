/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry points of the bus for a caller that already holds the bus lock.
 *
 * Only the data port module and the bus itself may include this header: the
 * data port layer must make a whole bank switch under one lock hold and a
 * second lock would deadlock, because a mutex is not recursive.  The skeleton
 * check refuses an include of this header from any other file.
 */

#ifndef SDW_BUS_LOCKED_H
#define SDW_BUS_LOCKED_H

#include <stdint.h>

#include "sdw-bus.h"

/*
 * Takes the bus lock.
 *
 * Input: bus is initialised.
 * Output: the caller holds sdw_mutex.
 * Precondition: the caller holds neither sdw_mutex nor irq_lock.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex; the caller may hold ctl_mutex, amp_mutex,
 * codec_mutex and spi_mutex.
 */
void
sdw_bus_lock(
	struct sdw_bus *bus);

/*
 * Releases the bus lock.
 *
 * Input: bus is initialised.
 * Output: the caller no longer holds sdw_mutex.
 * Precondition: the caller holds sdw_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: releases sdw_mutex.
 */
void
sdw_bus_unlock(
	struct sdw_bus *bus);

/*
 * Reads one byte of a peripheral register that needs no paging.
 *
 * Input: bus is started; dev_num is a numbered peripheral; address is below
 * 0x8000; value is not NULL.
 * Output: on success *value is the byte.
 * Precondition: the caller holds sdw_mutex.
 * Errors: EINVAL for a paged address; EIO, ENODATA or ETIMEDOUT as for
 * sdw_bus_read8.
 * Spec: MIPI SoundWire 1.2 register access.
 * Untrusted input: the address is range checked.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_bus_read8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t *value);

/*
 * Writes one byte of a peripheral register that needs no paging.
 *
 * Input: as sdw_bus_read8_locked, with value the byte to write.
 * Output: on success the byte is written.
 * Precondition: the caller holds sdw_mutex.
 * Errors: as sdw_bus_read8_locked.
 * Spec: MIPI SoundWire 1.2 register access.
 * Untrusted input: the address is range checked.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_bus_write8_locked(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint32_t address,
	uint8_t value);

/*
 * Writes a byte to every peripheral at once.
 *
 * Input: bus is started; address is below 0x8000; value is the byte; ssp is
 * nonzero to issue the command at the next stream sync point.
 * Output: the broadcast write was sent.
 * Precondition: the caller holds sdw_mutex.
 * Errors: ENODATA when nobody acknowledged (a normal outcome for a
 * broadcast), EIO on a negative acknowledge, ETIMEDOUT on a manager timeout,
 * EINVAL for a bad address.
 * Spec: MIPI SoundWire 1.2 broadcast device number.
 * Untrusted input: the address is range checked.
 * Locks: sdw_mutex held by the caller.
 */
int
sdw_bus_broadcast_locked(
	struct sdw_bus *bus,
	uint32_t address,
	uint8_t value,
	int ssp);

/*
 * Reads the state of a peripheral.
 *
 * Input: bus is initialised; dev_num is a peripheral number.
 * Output: returns the state, ABSENT for an out-of-range number.
 * Precondition: the caller holds sdw_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: an out-of-range number returns ABSENT.
 * Locks: sdw_mutex held by the caller.
 */
enum sdw_dev_state
sdw_bus_dev_state_locked(
	struct sdw_bus *bus,
	unsigned dev_num);

/*
 * Reads the epoch of the bus.
 *
 * Input: bus is initialised.
 * Output: returns a counter that increases when the manager starts, when a
 * peripheral becomes absent and when a peripheral is given a device number.
 * A holder of an older value must forget its mirror of the data ports.
 * Precondition: the caller holds sdw_mutex.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: sdw_mutex held by the caller.
 */
unsigned
sdw_bus_epoch_locked(
	struct sdw_bus *bus);

/*
 * Borrows the manager so the data port layer can write its port registers.
 *
 * Input: bus is initialised.
 * Output: returns the manager, never NULL.
 * Precondition: the caller holds sdw_mutex and uses the manager only until
 * it releases the lock.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: sdw_mutex held by the caller.
 */
struct sdw_cdns *
sdw_bus_cdns_locked(
	struct sdw_bus *bus);

#endif
