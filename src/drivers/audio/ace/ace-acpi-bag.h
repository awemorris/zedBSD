/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vendor properties of the SoundWire peripheral's functions, read from
 * ACPI into a plain array.
 *
 * A codec driver finds the values it understands in the array; the reader of
 * ACPI does not know their names.  The values are copied out of the
 * namespace, so no ACPI object outlives the read.  The module is private to
 * the driver.
 */

#ifndef ACE_ACPI_BAG_H
#define ACE_ACPI_BAG_H

#include <stdint.h>

#include "ace-fn.h"

/*
 * The most properties one bag holds.
 *
 * The functions of the peripheral on the first link of a real machine carry
 * a few dozen; a larger number is cut short and counted.
 */
#define ACE_ACPI_BAG_MAX	96U

/*
 * The integer properties of every function's expansion package of the
 * peripheral on link 0.
 *
 * One instance stands for the bag of one read.  count records of prop are
 * valid, each kept with the _ADR of the function it came from; dropped counts
 * the properties that did not fit or whose name was too long.  The array is
 * not an ACPI handle and stays valid as long as the instance does.
 */
struct ace_acpi_bag {
	/* fields: begin */
	struct ace_fn_prop prop[ACE_ACPI_BAG_MAX];
	unsigned count;
	unsigned dropped;
	/* fields: end */
};

/*
 * Reads the vendor properties of the peripheral on link 0.
 *
 * Input: pci_adr is the _ADR of the controller as for ace_acpi_read; bag is
 * not NULL.
 * Output: on success bag holds the integer properties of the expansion
 * package of every function of the peripheral, in the order of the functions
 * the namespace lists them and then of the package.  A function with no
 * expansion package adds none.  A property that does not fit the bag, or
 * whose name does not fit ACE_FN_PROP_KEY_MAX, is counted in dropped and
 * reported once in the log.  A manager with no peripheral on link 0 gives an
 * empty bag.  On error bag is unspecified.
 * Precondition: the ACPI namespace is loaded.
 * Errors: ENODEV when no SoundWire manager lies under the controller, EINVAL
 * when a package has the wrong shape, ENOMEM on allocation failure.  A
 * function whose properties cannot be read is skipped and logged.
 * Spec: ACPI Specification (_ADR, _DSD); UEFI Forum Device Properties UUID
 * for _DSD and Hierarchical Data Extension UUID for _DSD.
 * Untrusted input: property content comes from firmware; names are length
 * checked and values are only stored.
 * Locks: as for ace_acpi_read.
 */
int
ace_acpi_bag_read(
	uint32_t pci_adr,
	struct ace_acpi_bag *bag);

#endif
