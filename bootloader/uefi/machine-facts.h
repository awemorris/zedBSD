/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the loader reads of the machine for its first screen: the SMBIOS
 * tables, the processor's name and the address of the first Ethernet
 * interface.  Nothing is connected or started to read them.
 */

#ifndef KERN_BOOTLOADER_UEFI_MACHINE_FACTS_H
#define KERN_BOOTLOADER_UEFI_MACHINE_FACTS_H

#include "bootloader/common/smbios.h"
#include "include/uefi.h"

/* The loader's version; a build that names none shows none. */
#ifndef ZEDBSD_VERSION
#define ZEDBSD_VERSION	""
#endif

/* What the first screen says of the machine; an empty text or 0 is not known. */
struct zbl_uefi_machine_facts {
	struct zbl_smbios_facts smbios;
	char cpu[49];
	uint8_t ethernet[6];
	int ethernet_known;
};

/* Reads the firmware's tables and the processor's name. */
void zbl_uefi_facts_read(const EFI_SYSTEM_TABLE *system, struct zbl_uefi_machine_facts *facts);

/* Takes the address of the first Ethernet interface the firmware already offers; connects nothing. */
void zbl_uefi_facts_ethernet(EFI_BOOT_SERVICES *boot, struct zbl_uefi_machine_facts *facts);

#endif
