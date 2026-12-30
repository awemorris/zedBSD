/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TPM 2.0 the ACPI firmware describes (drivers/tpm/tpm-acpi.h): the TPM2
 * table says which interface the chip has and where, the device MSFT0101
 * whether it is there and, on some machines, how a command is started.
 *
 * Not implemented yet: no machine's chip is looked for.
 */

#include <drivers/tpm/tpm-acpi.h>

#include "tpm2.h"

#include <uapi/errno.h>

/*
 * The TPM2 table: the offsets of its fields, the smallest table, the one that
 * has the log's fields, and where the FIFO's registers are when the control
 * area's address is 0.  Every field is little endian.
 *
 * Values referenced: TCG ACPI Specification, version 1.4, Table 7; PC Client
 * Platform TPM Profile for TPM 2.0, version 1.06, Table 16.
 */
#define TPM_TABLE_CONTROL		40U
#define TPM_TABLE_START_METHOD		48U
#define TPM_TABLE_LOG_SIZE		68U
#define TPM_TABLE_LOG_ADDRESS		72U
#define TPM_TABLE_SIZE_MIN		52U
#define TPM_TABLE_SIZE_LOG		80U
#define TPM_FIFO_ADDRESS		0xfed40000U

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * Finds the machine's TPM 2.0, starts it and publishes its node.
 */
int
drv_tpm_acpi_attach(void)
{
	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads the firmware's TPM2 table.
 */
int
tpm_acpi_table_decode(
	const uint8_t *data,
	size_t size,
	struct tpm_table *table)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(table);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Starts the command in the CRB's buffer through the device's _DSM.
 */
int
tpm_acpi_start(
	struct tpm_chip *chip)
{
	UNUSED_PARAMETER(chip);

	/* Not implemented yet. */
	return ENOSYS;
}
