/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The enumeration of the peripherals of one link against the set of
 * peripherals the firmware lists for it.
 *
 * The firmware lists the peripherals of a link in the order of their
 * addresses.  The peripheral listed at index i gets the device number i + 1;
 * a peripheral the firmware does not list gets a number from the top of the
 * range, so the numbers the firmware's peripherals will get are never taken.
 *
 * The functions here take the bus lock inside and must be called without it.
 */

#ifndef SDW_BUS_SET_H
#define SDW_BUS_SET_H

#include <stdint.h>

#include "ace-io.h"
#include "sdw-bus.h"
#include "sdw-cmd.h"

/*
 * Set in the flags of sdw_bus_enumerate_set: a peripheral no listed entry
 * matches is given a number from the top of the range instead of ending the
 * enumeration with an error.
 */
#define SDW_ENUM_NUMBER_UNKNOWN	0x1U

/*
 * The most peripherals one enumeration lists.
 */
#define SDW_ENUM_LISTED_MAX	8U

/*
 * Compares the identity a peripheral reports with the one the firmware lists.
 *
 * Input: expected and id are not NULL; unique_matters is nonzero when the
 * unique number is to be compared.
 * Output: returns 0 when they match.  The manufacturer, the part and the
 * class are compared; the version is not, and the unique number only when
 * unique_matters is nonzero.
 * Precondition: none.
 * Errors: ENODEV when they differ, EINVAL for a NULL argument.
 * Spec: MIPI SoundWire 1.2 device identification; the rule is the one of
 * Linux 7.1 drivers/soundwire/bus.c (sdw_compare_devid).
 * Untrusted input: the identity is arbitrary and is only compared.
 * Locks: none; the function is pure.
 */
int
sdw_devid_match(
	const struct sdw_adr *expected,
	const struct sdw_devid *id,
	unsigned unique_matters);

/*
 * Enumerates the peripherals that attach at the default device number,
 * against the set the firmware lists.
 *
 * Input: bus is started; expected is count entries (1 to SDW_ENUM_LISTED_MAX)
 * and is not NULL; flags is 0 or SDW_ENUM_NUMBER_UNKNOWN; wait_mask has one
 * bit per device number (bit i + 1 for the entry i) and names the entries
 * that are waited for and initialised, and is not 0 and has no other bit;
 * timeout_ms is how long to wait for each attach; cancel may be NULL;
 * dev_num is count entries and found_mask is one value; neither is NULL.
 * Output: on success every peripheral that attached and matched an entry has
 * its number written, and a matched entry of wait_mask has been initialised
 * (its initial bus clash cleared, its interrupt mask and bus clock registers
 * set, and it is INITIALIZED, with its generation incremented).  A matched
 * entry that is not in wait_mask is only numbered.  The peripherals the
 * entries do not match are numbered and left alone when flags allows it.
 * dev_num[i] is the number of entry i when it was found and is not changed
 * otherwise; found_mask has the bit of every number that was found.  The
 * enumeration ends when every wait_mask number is found, when the time runs
 * out after at least one was found (0 is returned and found_mask tells which),
 * or when no number is left for an unlisted peripheral.
 * Precondition: called only from the worker.
 * Errors: ETIMEDOUT when nothing attached, ENODEV when a peripheral attached
 * that no entry matches and flags does not allow it, ECANCELED on a stop
 * request, EIO or ENODATA when a register access fails, EINVAL for a bad
 * argument.
 * Spec: MIPI SoundWire 1.2 enumeration, device identification and the device
 * number register.
 * Untrusted input: identity bytes are arbitrary and are only compared.
 * Locks: takes sdw_mutex for each access; the caller holds none.
 */
int
sdw_bus_enumerate_set(
	struct sdw_bus *bus,
	const struct sdw_adr *expected,
	unsigned count,
	unsigned flags,
	unsigned wait_mask,
	unsigned timeout_ms,
	const struct ace_cancel *cancel,
	unsigned *dev_num,
	unsigned *found_mask);

/*
 * Records the interrupt sources of its control port that the driver of a
 * peripheral wants on, besides the parity error and the bus clash.
 *
 * Input: bus is initialised; dev_num is a device number from 1 to 11;
 * int1_extra is the mask of the extra sources.
 * Output: the next initialisation of the peripheral enables them.  Nothing is
 * written to the bus.
 * Precondition: none.
 * Errors: EINVAL for a bad argument.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes sdw_mutex; the caller holds none.
 */
int
sdw_bus_dev_props(
	struct sdw_bus *bus,
	unsigned dev_num,
	uint8_t int1_extra);

#endif
