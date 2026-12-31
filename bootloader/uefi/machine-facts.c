/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the machine for the first screen: the SMBIOS tables found among the
 * firmware's configuration tables, the processor's brand string from CPUID
 * and the permanent address of an Ethernet interface the firmware offers.
 */

#include "machine-facts.h"

#include "bootloader/common/start-screen.h"

/* The most configuration tables looked at; more is taken for a broken list. */
#define FACTS_TABLES_MAX	1024U

/* The CPUID leaf that reports the highest extended leaf, and the brand's leaves. */
#define FACTS_CPUID_EXTENDED	0x80000000U
#define FACTS_CPUID_BRAND_FIRST	0x80000002U
#define FACTS_CPUID_BRAND_LAST	0x80000004U

/* The bytes one brand leaf returns and the bytes of the whole brand. */
#define FACTS_BRAND_LEAF_BYTES	16U
#define FACTS_BRAND_BYTES	48U

/* An Ethernet interface's address size and hardware type (IfType as in RFC 3232). */
#define FACTS_ETHERNET_SIZE	6U
#define FACTS_ETHERNET_TYPE	1U

static int facts_guid_equal(const EFI_GUID *left, const EFI_GUID *right);
static const void *facts_table_find(const EFI_SYSTEM_TABLE *system, const EFI_GUID *guid);
static int facts_smbios_read(const EFI_SYSTEM_TABLE *system, const EFI_GUID *guid, struct zbl_smbios_facts *smbios);
static void facts_cpuid(uint32_t leaf, uint32_t *registers);
static void facts_cpu_read(char *name);
static int facts_address_usable(const EFI_SIMPLE_NETWORK_MODE *mode);

/*
 * Reads the SMBIOS tables, 3.0's entry first and 2.x's where that one cannot
 * be used, and the processor's name, shortened for the screen.
 */
void
zbl_uefi_facts_read(
	const EFI_SYSTEM_TABLE *system,
	struct zbl_uefi_machine_facts *facts)
{
	unsigned index;
	int read;

	/* Nothing is known until it was read. */
	facts->smbios.maker[0] = '\0';
	facts->smbios.product[0] = '\0';
	facts->smbios.memory_megabytes = 0U;
	facts->cpu[0] = '\0';
	for (index = 0U; index < sizeof(facts->ethernet); index++)
		facts->ethernet[index] = 0U;
	facts->ethernet_known = 0;

	/* The newer entry point, and the older one where it cannot be used. */
	read = facts_smbios_read(system, &EFI_SMBIOS3_TABLE_GUID, &facts->smbios);
	if (!read)
		facts_smbios_read(system, &EFI_SMBIOS_TABLE_GUID, &facts->smbios);

	/* The processor's name. */
	facts_cpu_read(facts->cpu);
}

/*
 * Takes the permanent address of the first Ethernet interface among those the
 * firmware already offers.  Nothing is connected and no function of an
 * interface is called.
 */
void
zbl_uefi_facts_ethernet(
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_machine_facts *facts)
{
	EFI_SIMPLE_NETWORK_PROTOCOL *network;
	EFI_HANDLE *handles;
	EFI_STATUS status;
	UINTN count;
	UINTN index;
	unsigned byte;
	void *interface;
	int usable;

	/* No address until one was taken. */
	facts->ethernet_known = 0;
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_SIMPLE_NETWORK_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0)
		return;

	/* The first interface that is an Ethernet with an address. */
	for (index = 0U; index < count && !facts->ethernet_known; index++) {
		interface = 0;
		status = boot->HandleProtocol(handles[index], &EFI_SIMPLE_NETWORK_PROTOCOL_GUID, &interface);
		if (EFI_ERROR(status) || interface == 0)
			continue;
		network = (EFI_SIMPLE_NETWORK_PROTOCOL *)interface;
		if (network->Mode == 0)
			continue;
		usable = facts_address_usable(network->Mode);
		if (!usable)
			continue;
		for (byte = 0U; byte < FACTS_ETHERNET_SIZE; byte++)
			facts->ethernet[byte] = network->Mode->PermanentAddress.Addr[byte];
		facts->ethernet_known = 1;
	}

	/* The list of handles is the firmware's pool. */
	boot->FreePool(handles);
}

/* Reports whether two GUIDs are equal. */
static int
facts_guid_equal(
	const EFI_GUID *left,
	const EFI_GUID *right)
{
	const uint8_t *a;
	const uint8_t *b;
	size_t index;

	/* Compares the GUIDs byte by byte. */
	a = (const void *)left;
	b = (const void *)right;
	for (index = 0U; index < sizeof(*left); index++) {
		if (a[index] != b[index])
			return 0;
	}

	/* Succeeded: the GUIDs are equal. */
	return 1;
}

/* Finds a configuration table by its identifier; NULL where there is none. */
static const void *
facts_table_find(
	const EFI_SYSTEM_TABLE *system,
	const EFI_GUID *guid)
{
	UINTN index;
	int same;

	/* Refuses a missing or unbounded table list. */
	if (system->ConfigurationTable == 0 || system->NumberOfTableEntries > FACTS_TABLES_MAX)
		return 0;

	/* Looks at each configuration table. */
	for (index = 0U; index < system->NumberOfTableEntries; index++) {
		same = facts_guid_equal(&system->ConfigurationTable[index].VendorGuid, guid);
		if (same)
			return system->ConfigurationTable[index].VendorTable;
	}

	/* Succeeded: the list holds no such table. */
	return 0;
}

/* Reads the tables an entry point of one identifier names; returns 0 when it cannot be used. */
static int
facts_smbios_read(
	const EFI_SYSTEM_TABLE *system,
	const EFI_GUID *guid,
	struct zbl_smbios_facts *smbios)
{
	const uint8_t *entry;
	uint64_t address;
	uint32_t length;
	int valid;

	/* The entry point among the configuration tables. */
	entry = facts_table_find(system, guid);
	if (entry == 0)
		return 0;
	valid = zbl_smbios_entry(entry, &address, &length);
	if (!valid)
		return 0;

	/* The firmware's memory is mapped where it lies. */
	zbl_smbios_read((const uint8_t *)(uintptr_t)address, length, smbios);

	/* Succeeded: the tables were read. */
	return 1;
}

/* Runs CPUID for a leaf; the registers come back as EAX, EBX, ECX and EDX. */
static void
facts_cpuid(
	uint32_t leaf,
	uint32_t *registers)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	/* The instruction leaves its report in the four registers. */
	eax = leaf;
	__asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
	registers[0] = eax;
	registers[1] = ebx;
	registers[2] = ecx;
	registers[3] = edx;
}

/* Reads the processor's brand string where the processor has one, shortened. */
static void
facts_cpu_read(
	char *name)
{
	uint32_t registers[4];
	uint32_t leaf;
	unsigned index;
	unsigned byte;
	char character;

	/* A processor without the brand's leaves has no name here. */
	facts_cpuid(FACTS_CPUID_EXTENDED, registers);
	if (registers[0] < FACTS_CPUID_BRAND_LAST)
		return;

	/* Three leaves of sixteen characters, the lowest byte of a register first. */
	byte = 0U;
	for (leaf = FACTS_CPUID_BRAND_FIRST; leaf <= FACTS_CPUID_BRAND_LAST; leaf++) {
		facts_cpuid(leaf, registers);
		for (index = 0U; index < FACTS_BRAND_LEAF_BYTES; index++) {
			character = (char)((registers[index / 4U] >> (8U * (index % 4U))) & 0xffU);
			if (character != '\0' && (character < 0x20 || character > 0x7e))
				character = ' ';
			name[byte] = character;
			byte++;
		}
	}
	name[FACTS_BRAND_BYTES] = '\0';

	/* The marks of trade and the clock are not shown. */
	zbl_start_cpu_shorten(name);
}

/* Reports whether an interface is an Ethernet with a permanent address that names it. */
static int
facts_address_usable(
	const EFI_SIMPLE_NETWORK_MODE *mode)
{
	unsigned index;
	unsigned zeros;
	unsigned ones;

	/* Another kind of interface, or an address of another size. */
	if (mode->HwAddressSize != FACTS_ETHERNET_SIZE || mode->IfType != FACTS_ETHERNET_TYPE)
		return 0;

	/* An address of all zeros or all ones names no interface. */
	zeros = 0U;
	ones = 0U;
	for (index = 0U; index < FACTS_ETHERNET_SIZE; index++) {
		if (mode->PermanentAddress.Addr[index] == 0x00U)
			zeros++;
		if (mode->PermanentAddress.Addr[index] == 0xffU)
			ones++;
	}
	if (zeros == FACTS_ETHERNET_SIZE || ones == FACTS_ETHERNET_SIZE)
		return 0;

	/* Succeeded: the address can be shown. */
	return 1;
}
