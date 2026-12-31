/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading what the firmware's SMBIOS tables say of the machine: its maker,
 * its product and the memory installed.  Serial numbers and other marks of
 * the single machine are not read.
 *
 * Value referenced: DMTF System Management BIOS Reference Specification
 * (DSP0134): the 2.1 and 3.0 entry points, the structures of type 1, 17
 * and 127 and their strings.
 */

#ifndef ZBL_SMBIOS_H
#define ZBL_SMBIOS_H

#include <stdint.h>

/* What the tables say of the machine; an empty text or a memory of 0 is not known. */
struct zbl_smbios_facts {
	char maker[48];
	char product[64];
	uint64_t memory_megabytes;
};

/* Finds the structures an entry point names; bytes holds at least 32.  Returns 0 for one that is not valid. */
int zbl_smbios_entry(const uint8_t *bytes, uint64_t *address, uint32_t *length);

/* Reads the facts of the structures; every read stays inside length. */
void zbl_smbios_read(const uint8_t *table, uint32_t length, struct zbl_smbios_facts *facts);

#endif
