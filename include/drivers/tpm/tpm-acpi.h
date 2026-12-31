/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM 2.0 the ACPI firmware describes.
 */

#ifndef DRIVERS_TPM_TPM_ACPI_H
#define DRIVERS_TPM_TPM_ACPI_H

/*
 * Finds the TPM 2.0 in the firmware's TPM2 table, starts it and publishes
 * its node (drivers/generic/security.h).  Called once by the platform, after
 * the ACPI namespace is loaded and in thread context.  The chip is given two
 * seconds: one that does not answer by then is cancelled, which takes up to
 * two more, and published as STUCK, and the boot goes on.  Taking hold of a
 * command buffer interface comes before that, at most a second or so.
 *
 * Returns 0 when a node was published, ENODEV when the machine has no TPM
 * 2.0 (or one switched off in the firmware), EOPNOTSUPP for a way of
 * starting commands the driver does not know, or another errno value.
 */
int drv_tpm_acpi_attach(void);

#endif
