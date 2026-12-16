/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ACPI property reader of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-acpi.h"

/*
 * Reads the SoundWire manager, link 0 and peripheral properties.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_acpi_read(
	uint32_t pci_adr,
	struct ace_acpi_config *config)
{
	(void)pci_adr;
	(void)config;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
