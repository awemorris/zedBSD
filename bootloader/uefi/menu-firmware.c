/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware services the UEFI loader's boot menu uses besides files and
 * keys.
 *
 * A firmware may lack a table or a service; each function looks before it
 * calls and refuses.
 */

#include "menu-firmware.h"

#include "bootloader/common/boot-files.h"

/* The size of OsIndications and of OsIndicationsSupported. */
#define MENU_INDICATIONS_SIZE 8U

/* The attributes of the trial's mark: it lives until the power goes. */
#define MENU_TRY_ATTRIBUTES (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

/* The attributes of OsIndications, which must survive the reset. */
#define MENU_INDICATIONS_ATTRIBUTES (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

/*
 * The vendor of the trial's mark, ZBL_BOOT_TRY_SPACE.  The other loader
 * variables share it.
 */
static const EFI_GUID menu_try_space = {
	0x7a656442U, 0x5344U, 0x4b65U,
	{ 0x72U, 0x6eU, 0x65U, 0x6cU, 0x30U, 0x31U, 0x00U, 0x01U }
};

/* The name of the trial's mark, ZBL_BOOT_TRY_VARIABLE; the firmware takes a name it may write to. */
static CHAR16 menu_try_name[] = {
	'Z', 'e', 'd', 'b', 's', 'd', 'B', 'o', 'o', 't', 'T', 'r', 'y', 0
};

_Static_assert(sizeof(menu_try_name) / sizeof(menu_try_name[0]) == sizeof(ZBL_BOOT_TRY_VARIABLE), "the variable's name differs from boot-files.h");

/* The name of the variable that says what the firmware can be asked. */
static CHAR16 menu_supported_name[] = {
	'O', 's', 'I', 'n', 'd', 'i', 'c', 'a', 't', 'i', 'o', 'n', 's',
	'S', 'u', 'p', 'p', 'o', 'r', 't', 'e', 'd', 0
};

/* The name of the variable that asks the firmware something at the next start. */
static CHAR16 menu_indications_name[] = {
	'O', 's', 'I', 'n', 'd', 'i', 'c', 'a', 't', 'i', 'o', 'n', 's', 0
};

static int variables_usable(const EFI_SYSTEM_TABLE *system);
static uint64_t little_endian(const uint8_t *bytes);
static void put_little_endian(uint8_t *bytes, uint64_t value);

/*
 * Records that this boot tries the trial configuration of that hash.
 *
 * The variable is read back, and removed when it is not what was written.
 */
EFI_STATUS
zbl_uefi_try_variable_set(
	EFI_SYSTEM_TABLE *system,
	uint64_t hash)
{
	EFI_RUNTIME_SERVICES *runtime;
	EFI_STATUS status;
	UINT32 attributes;
	UINTN size;
	uint64_t read_hash;
	uint8_t written[ZBL_BOOT_TRY_SIZE];
	uint8_t stored[ZBL_BOOT_TRY_SIZE * 2U];
	int usable;

	/* Refuses a firmware without variables. */
	usable = variables_usable(system);
	if (!usable)
		return EFI_UNSUPPORTED;

	/* Sets the variable to the hash, low byte first. */
	runtime = system->RuntimeServices;
	put_little_endian(written, hash);
	status = runtime->SetVariable(menu_try_name, &menu_try_space, MENU_TRY_ATTRIBUTES, ZBL_BOOT_TRY_SIZE, written);
	if (EFI_ERROR(status))
		return status;

	/* Reads it back, into room for more so that a wrong size shows. */
	attributes = 0U;
	size = sizeof(stored);
	status = runtime->GetVariable(menu_try_name, &menu_try_space, &attributes, &size, stored);
	if (!EFI_ERROR(status) && size != ZBL_BOOT_TRY_SIZE)
		status = EFI_DEVICE_ERROR;

	/* Compares the value that stands. */
	if (!EFI_ERROR(status)) {
		read_hash = little_endian(stored);
		if (read_hash != hash)
			status = EFI_DEVICE_ERROR;
	}

	/* A mark that is not the one written is removed, so no boot is taken for a trial. */
	if (EFI_ERROR(status)) {
		(void)zbl_uefi_try_variable_clear(system);
		return status;
	}

	/* Succeeded: the variable names the trial. */
	return EFI_SUCCESS;
}

/*
 * Removes the trial's mark.  A mark that is not there is already removed.
 */
EFI_STATUS
zbl_uefi_try_variable_clear(
	EFI_SYSTEM_TABLE *system)
{
	EFI_STATUS status;
	int usable;

	/* Refuses a firmware without variables. */
	usable = variables_usable(system);
	if (!usable)
		return EFI_UNSUPPORTED;

	/* Setting no bytes deletes the variable. */
	status = system->RuntimeServices->SetVariable(menu_try_name, &menu_try_space, MENU_TRY_ATTRIBUTES, 0U, 0);
	if (status == EFI_NOT_FOUND)
		return EFI_SUCCESS;
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: no variable names a trial. */
	return EFI_SUCCESS;
}

/*
 * Reports whether the firmware can be asked to stop in its settings.
 */
int
zbl_uefi_settings_supported(
	EFI_SYSTEM_TABLE *system)
{
	EFI_STATUS status;
	UINT32 attributes;
	UINTN size;
	uint64_t supported;
	uint8_t bytes[MENU_INDICATIONS_SIZE];
	int usable;

	/* A firmware without variables cannot be asked. */
	usable = variables_usable(system);
	if (!usable)
		return 0;

	/* Reads what the firmware says it can do. */
	attributes = 0U;
	size = sizeof(bytes);
	status = system->RuntimeServices->GetVariable(menu_supported_name, &EFI_GLOBAL_VARIABLE_GUID, &attributes, &size, bytes);
	if (EFI_ERROR(status) || size != sizeof(bytes))
		return 0;

	/* Stopping in the settings is one bit of it. */
	supported = little_endian(bytes);
	if ((supported & EFI_OS_INDICATIONS_BOOT_TO_FW_UI) == 0U)
		return 0;

	/* The firmware can be asked. */
	return 1;
}

/*
 * Asks the firmware to stop in its settings at the next start.
 *
 * The other bits of OsIndications stay.  The caller resets the machine.
 */
EFI_STATUS
zbl_uefi_settings_request(
	EFI_SYSTEM_TABLE *system)
{
	EFI_STATUS status;
	UINT32 attributes;
	UINTN size;
	uint64_t indications;
	uint8_t bytes[MENU_INDICATIONS_SIZE];
	int supported;

	/* Refuses a firmware that cannot do it. */
	supported = zbl_uefi_settings_supported(system);
	if (!supported)
		return EFI_UNSUPPORTED;

	/* Reads the requests already made; none is the same as all clear. */
	attributes = 0U;
	size = sizeof(bytes);
	status = system->RuntimeServices->GetVariable(menu_indications_name, &EFI_GLOBAL_VARIABLE_GUID, &attributes, &size, bytes);
	indications = 0U;
	if (status != EFI_NOT_FOUND) {
		if (EFI_ERROR(status))
			return status;

		/* A value of another size is not one this loader can keep. */
		if (size != sizeof(bytes))
			return EFI_DEVICE_ERROR;

		indications = little_endian(bytes);
	}

	/* Adds the request and writes the value back. */
	indications |= EFI_OS_INDICATIONS_BOOT_TO_FW_UI;
	put_little_endian(bytes, indications);
	status = system->RuntimeServices->SetVariable(menu_indications_name, &EFI_GLOBAL_VARIABLE_GUID, MENU_INDICATIONS_ATTRIBUTES, sizeof(bytes), bytes);
	if (EFI_ERROR(status))
		return status;

	/* Succeeded: the next start stops in the settings. */
	return EFI_SUCCESS;
}

/*
 * Restarts or turns off the machine.  It returns only when the firmware
 * cannot do it.
 */
void
zbl_uefi_reset_system(
	EFI_SYSTEM_TABLE *system,
	enum zbl_uefi_reset kind)
{
	int type;

	/* Without the service there is nothing to call. */
	if (system == 0 ||
	    system->RuntimeServices == 0 ||
	    system->RuntimeServices->ResetSystem == 0)
		return;

	/* A restart starts the firmware over; power off turns the machine off. */
	type = EfiResetCold;
	if (kind == ZBL_UEFI_RESET_POWER_OFF)
		type = EfiResetShutdown;

	/* Resets the machine. */
	system->RuntimeServices->ResetSystem(type, EFI_SUCCESS, 0U, 0);
}

/*
 * Stops the firmware's watchdog, which would reset the machine five minutes
 * after it started the loader.  A failure is ignored.
 */
void
zbl_uefi_watchdog_off(
	EFI_SYSTEM_TABLE *system)
{
	/* Without the service there is no watchdog to stop. */
	if (system == 0 ||
	    system->BootServices == 0 ||
	    system->BootServices->SetWatchdogTimer == 0)
		return;

	/* A time of zero disables the timer. */
	(void)system->BootServices->SetWatchdogTimer(0U, 0U, 0U, 0);
}

/* Reports whether the variable services can be read and written. */
static int
variables_usable(
	const EFI_SYSTEM_TABLE *system)
{
	/* A table that is not there offers nothing. */
	if (system == 0 || system->RuntimeServices == 0)
		return 0;

	/* Both services are needed: what is written is read back. */
	if (system->RuntimeServices->GetVariable == 0 || system->RuntimeServices->SetVariable == 0)
		return 0;

	/* The variables can be used. */
	return 1;
}

/* Reads eight bytes, the low one first. */
static uint64_t
little_endian(
	const uint8_t *bytes)
{
	uint64_t value;
	unsigned index;

	/* Takes each byte in its place. */
	value = 0U;
	for (index = 0U; index < 8U; index++)
		value |= (uint64_t)bytes[index] << (8U * index);

	/* Reports the number. */
	return value;
}

/* Writes eight bytes, the low one first. */
static void
put_little_endian(
	uint8_t *bytes,
	uint64_t value)
{
	unsigned index;

	/* Puts each byte in its place. */
	for (index = 0U; index < 8U; index++)
		bytes[index] = (uint8_t)(value >> (8U * index));
}
