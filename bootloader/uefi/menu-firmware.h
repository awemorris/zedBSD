/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware services the UEFI loader's boot menu uses besides files and
 * keys: the trial boot's variable, the way into the firmware's settings, the
 * reset and the watchdog.
 *
 * A firmware that lacks a table or a service is refused, never called.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_FIRMWARE_H
#define KERN_BOOTLOADER_UEFI_MENU_FIRMWARE_H

#include "include/uefi.h"

/* What a reset of the machine does. */
enum zbl_uefi_reset {
	ZBL_UEFI_RESET_RESTART = 0,
	ZBL_UEFI_RESET_POWER_OFF
};

EFI_STATUS zbl_uefi_try_variable_set(EFI_SYSTEM_TABLE *system, uint64_t hash);
EFI_STATUS zbl_uefi_try_variable_clear(EFI_SYSTEM_TABLE *system);
int zbl_uefi_settings_supported(EFI_SYSTEM_TABLE *system);
EFI_STATUS zbl_uefi_settings_request(EFI_SYSTEM_TABLE *system);
void zbl_uefi_reset_system(EFI_SYSTEM_TABLE *system, enum zbl_uefi_reset kind);
void zbl_uefi_watchdog_off(EFI_SYSTEM_TABLE *system);

#endif
