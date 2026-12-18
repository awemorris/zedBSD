/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 PC/AT RSDP, root-table, MADT, and MCFG discovery path.
 */

#include <hal/hal.h>
#include "acpi.h"
#include "../space.h"
#include "../debug-log.h"

struct rsdp {
	char signature[8];
	uint8_t checksum;
	char oem[6];
	uint8_t revision;
	uint32_t rsdt;
	uint32_t length;
	uint64_t xsdt;
	uint8_t extended_checksum;
	uint8_t reserved[3];
} __attribute__((packed));

struct sdt {
	char signature[4];
	uint32_t length;
	uint8_t revision;
	uint8_t checksum;
	char oem_id[6];
	char oem_table_id[8];
	uint32_t oem_revision;
	uint32_t creator_id;
	uint32_t creator_revision;
} __attribute__((packed));

struct madt {
	struct sdt header;
	uint32_t lapic_address;
	uint32_t flags;
} __attribute__((packed));

/*
 * The parts of an LPIT native C-state descriptor discovery reads (ACPI's
 * Low Power Idle Table): its type and length, its flags (bit 0 says the
 * state is disabled), and its entry trigger, a generic address whose
 * address field is the MWAIT hint when its space is functional fixed
 * hardware.
 */
struct lpit_native_cstate {
	uint32_t type;
	uint32_t length;
	uint16_t unique_id;
	uint16_t reserved;
	uint32_t flags;
	uint8_t trigger_space;
	uint8_t trigger_bit_width;
	uint8_t trigger_bit_offset;
	uint8_t trigger_access_size;
	uint64_t trigger_address;
} __attribute__((packed));

/* An LPIT descriptor's type for a native C-state, its disabled flag, and functional fixed hardware's space. */
#define LPIT_TYPE_NATIVE_CSTATE	0U
#define LPIT_FLAG_DISABLED	0x1U
#define ACPI_SPACE_FFIXEDHW	0x7fU

/*
 * The physical address of the RSDP that discovery accepted.
 *
 * It is written once, by the boot processor during discovery, before the
 * kernel starts, and never changes afterwards.  Zero means that no valid
 * RSDP was found; the kernel's ACPI interpreter then stays disabled.
 */
static uint64_t discovered_rsdp_physical;

/*
 * The DMAR's layout: the table header, then the host address width, the
 * flags and ten reserved bytes before the first remapping structure.  A
 * structure starts with its type and length; a DRHD (type 0) gives the
 * register base of one DMA remapping unit at offset 8 (Intel
 * Virtualization Technology for Directed I/O, the DMA Remapping Reporting
 * structure).
 */
#define DMAR_STRUCTURES_OFFSET	48U
#define DMAR_FLAGS_OFFSET	37U
#define DMAR_TYPE_DRHD		0U
#define DMAR_DRHD_BASE_OFFSET	8U
#define DMAR_DRHD_LENGTH_MIN	16U
#define AMD64_DMAR_UNITS_MAX	8U

/*
 * The register bases of the DMA remapping units the DMAR lists.  Discovery
 * writes them once, on the boot processor before the kernel starts; they
 * never change afterwards.
 */
static uint64_t discovered_dmar_units[AMD64_DMAR_UNITS_MAX];
static unsigned discovered_dmar_count;

/* Every DRHD the DMAR lists, more than the bases kept when it has more units than room. */
static unsigned discovered_dmar_total;

static struct amd64_acpi_ecam discovered_ecam[AMD64_ECAM_MAX];
static uint8_t *discovered_ecam_virtual[AMD64_ECAM_MAX];
static unsigned discovered_ecam_count;

static int bytes_equal(const void *left, const char *right, size_t size);
static int checksum_ok(const void *data, size_t size);
static uint16_t load_u16(const void *data);
static uint32_t load_u32(const void *data);
static uint64_t load_u64(const void *data);
static const void *map_physical(uint64_t physical, size_t size);
static const struct rsdp *scan_rsdp(uintptr_t start, uintptr_t end, hal_physaddr_t *found);
static const struct rsdp *rsdp_at(hal_physaddr_t physical);
static const struct rsdp *find_rsdp(hal_physaddr_t supplied, hal_physaddr_t *found);
static const struct sdt *map_sdt_header(uint64_t physical);
static const struct sdt *map_sdt(uint64_t physical);
static const struct sdt *find_sdt(const struct rsdp *root_pointer, const char signature[4], size_t minimum, int report_root);
static int discover_mcfg(struct amd64_acpi_info *result, const struct rsdp *root_pointer);
static void discover_lpit(struct amd64_acpi_info *result, const struct rsdp *root_pointer);
static void discover_dmar(const struct rsdp *root_pointer);
static int add_cpu(struct amd64_acpi_info *result, uint32_t apic_id);

/*
 * Discovers amd64 ACPI CPU, interrupt, and PCI topology.
 */
int
prekern_amd64_acpi_discover(
	struct amd64_acpi_info *result,
	hal_physaddr_t rsdp_address)
{
	const struct rsdp *root_pointer;
	hal_physaddr_t rsdp_found;
	const struct madt *madt;
	const uint8_t *entry;
	struct amd64_acpi_ioapic *ioapic;
	struct amd64_acpi_iso *override;
	uint64_t address;
	uint32_t flags;
	uint32_t apic_id;
	size_t remaining;
	size_t ecam_size;
	uint8_t type;
	uint8_t length;
	uint8_t legacy_apic_id;
	unsigned index;
	int error;

	/* Requires a destination for discovered topology. */
	if (result == NULL)
		return HAL_ERR_INVALID;

	/* Initializes the result and identity ISA routing defaults. */
	hal_memset(result, 0, sizeof(*result));
	for (index = 0; index < 16; index++) {
		result->isa[index].source = (uint8_t)index;
		result->isa[index].gsi = index;
	}

	/* Locates and validates the supplied or firmware-scanned RSDP. */
	root_pointer = find_rsdp(rsdp_address, &rsdp_found);
	if (root_pointer == NULL) {
		hal_puts("hal: the ACPI RSDP is missing or invalid\n");
		return HAL_ERR_UNSUPPORTED;
	}
	amd64_hal_debugf(
		"hal: ACPI RSDP rev=%u rsdt=%08X xsdt=%08X:%08X\n",
		root_pointer->revision,
		root_pointer->rsdt,
		(uint32_t)(root_pointer->xsdt >> 32),
		(uint32_t)root_pointer->xsdt);

	/* Keeps the accepted RSDP address for the kernel's ACPI interpreter. */
	discovered_rsdp_physical = rsdp_found;

	/* Locates and validates the interrupt-controller table. */
	madt = (const struct madt *)find_sdt(
		root_pointer,
		"APIC",
		sizeof(struct madt),
		1);
	if (madt == NULL) {
		hal_puts("hal: the ACPI MADT is missing or invalid\n");
		return HAL_ERR_UNSUPPORTED;
	}
	amd64_hal_debugf(
		"hal: ACPI MADT length=%u lapic=%08X\n",
		madt->header.length,
		madt->lapic_address);

	/* Discovers optional PCI enhanced-configuration regions. */
	error = discover_mcfg(result, root_pointer);
	if (error != HAL_OK) {
		hal_printf("hal: ACPI MCFG failed (error %d)\n", error);
		return error;
	}
	amd64_hal_debugf("hal: ACPI MCFG regions=%u\n", result->ecam_count);

	/* Finds the low-power S0 idle state the optional LPIT names (ws052-p006). */
	discover_lpit(result, root_pointer);

	/* Finds the DMA remapping units the optional DMAR lists. */
	discover_dmar(root_pointer);

	/* Parses every complete MADT record in firmware order. */
	result->lapic_address = madt->lapic_address;
	entry = (const uint8_t *)madt + sizeof(*madt);
	remaining = madt->header.length - sizeof(*madt);
	while (remaining != 0) {
		/* Requires a complete common MADT entry header. */
		if (remaining < 2)
			return HAL_ERR_INVALID;
		type = entry[0];
		length = entry[1];

		/* Requires a bounded nonempty MADT record. */
		if (length < 2 || length > remaining)
			return HAL_ERR_INVALID;

		/* Applies the selected supported MADT record type. */
		if (type == 0 && length >= 8) {
			flags = load_u32(entry + 4);
			legacy_apic_id = entry[3];

			/* Adds enabled or online-capable legacy APIC records. */
			if ((flags & 3U) != 0) {
				/* Adds this APIC identifier and checks topology capacity. */
				error = add_cpu(result, legacy_apic_id);
				if (error != HAL_OK)
					return error;
			}
		} else if (type == 1 &&
		    length >= 12 &&
		    result->ioapic_count < AMD64_IOAPIC_MAX) {
			ioapic = &result->ioapics[result->ioapic_count++];
			ioapic->id = entry[2];
			ioapic->address = load_u32(entry + 4);
			ioapic->gsi_base = load_u32(entry + 8);
		} else if (type == 2 &&
		    length >= 10 &&
		    entry[2] == 0 &&
		    entry[3] < 16) {
			override = &result->isa[entry[3]];
			override->source = entry[3];
			override->gsi = load_u32(entry + 4);
			override->flags = load_u16(entry + 8);
			override->present = 1;
		} else if (type == 5 && length >= 12) {
			address = load_u64(entry + 4);

			/* Rejects a local APIC override beyond xAPIC MMIO width. */
			if (address > UINT32_MAX)
				return HAL_ERR_UNSUPPORTED;
			result->lapic_address = (uint32_t)address;
		} else if (type == 9 && length >= 16) {
			apic_id = load_u32(entry + 4);
			flags = load_u32(entry + 8);

			/* Adds enabled or online-capable x2APIC records. */
			if ((flags & 3U) != 0) {
				/* Adds this APIC identifier and checks topology capacity. */
				error = add_cpu(result, apic_id);
				if (error != HAL_OK)
					return error;
			}
		}

		/* Advances by the validated record length. */
		entry += length;
		remaining -= length;
	}

	/* Requires a usable CPU and interrupt-controller topology. */
	if (result->cpu_count == 0 ||
	    result->ioapic_count == 0 ||
	    result->lapic_address == 0) {
		hal_printf(
			"hal: the ACPI topology is invalid: cpus=%u ioapics=%u lapic=%08X\n",
			result->cpu_count,
			result->ioapic_count,
			result->lapic_address);
		return HAL_ERR_UNSUPPORTED;
	}

	/* Maps every discovered ECAM region into a persistent virtual window. */
	discovered_ecam_count = result->ecam_count;
	for (index = 0; index < result->ecam_count; index++) {
		ecam_size = ((size_t)result->ecam[index].end_bus -
		    result->ecam[index].start_bus + 1U) << 20;
		discovered_ecam[index] = result->ecam[index];

		/* Maps this region and checks persistent-window capacity. */
		error = amd64_mmio_map_ecam(
			result->ecam[index].address,
			ecam_size,
			(void **)&discovered_ecam_virtual[index]);
		if (error != HAL_OK) {
			hal_printf(
				"hal: ACPI ECAM region %u could not be mapped\n",
				index);
			return HAL_ERR_UNSUPPORTED;
		}
	}

	/* Reports the completely validated and mapped topology. */
	hal_printf(
		"hal: ACPI is ready; CPUs: %u, I/O APICs: %u, PCI configuration regions: %u\n",
		result->cpu_count,
		result->ioapic_count,
		result->ecam_count);

	/* Reports successful ACPI discovery. */
	return HAL_OK;
}

/*
 * Returns the accepted RSDP address as a boot handoff object.
 *
 * The object is the HAL-owned physical address of the RSDP that discovery
 * validated, or NULL when discovery found none.
 */
uint64_t *
amd64_acpi_rsdp_handoff(
	void)
{
	/* Reports that no RSDP was accepted. */
	if (discovered_rsdp_physical == 0)
		return NULL;

	/* Succeeded: the address stays valid for the life of the system. */
	return &discovered_rsdp_physical;
}

/*
 * Resolves one PCI function to its physical ECAM page.
 */
int
amd64_acpi_ecam_address(
	uint16_t segment,
	uint8_t bus,
	uint8_t device,
	uint8_t function,
	paddr_t *result)
{
	const struct amd64_acpi_ecam *region;
	unsigned index;

	/* Validates the destination and PCI function geometry. */
	if (result == NULL || device >= 32U || function >= 8U)
		return HAL_ERR_INVALID;

	/* Searches the discovered regions for this segment and bus. */
	for (index = 0; index < discovered_ecam_count; index++) {
		region = &discovered_ecam[index];

		/* Selects the region containing the requested function. */
		if (region->segment == segment &&
		    bus >= region->start_bus &&
		    bus <= region->end_bus) {
			*result = region->address +
			    ((paddr_t)(bus - region->start_bus) << 20) +
			    ((paddr_t)device << 15) +
			    ((paddr_t)function << 12);

			/* Reports a resolved ECAM address. */
			return HAL_OK;
		}
	}

	/* Reports a PCI bus outside every discovered region. */
	return HAL_ERR_UNSUPPORTED;
}

/*
 * Resolves one PCI function to its mapped ECAM page.
 */
int
amd64_acpi_ecam_pointer(
	uint16_t segment,
	uint8_t bus,
	uint8_t device,
	uint8_t function,
	volatile uint8_t **result)
{
	const struct amd64_acpi_ecam *region;
	unsigned index;

	/* Validates the destination and PCI function geometry. */
	if (result == NULL || device >= 32U || function >= 8U)
		return HAL_ERR_INVALID;

	/* Searches the mapped regions for this segment and bus. */
	for (index = 0; index < discovered_ecam_count; index++) {
		region = &discovered_ecam[index];

		/* Selects the region containing the requested function. */
		if (region->segment == segment &&
		    bus >= region->start_bus &&
		    bus <= region->end_bus) {
			*result = discovered_ecam_virtual[index] +
			    ((size_t)(bus - region->start_bus) << 20) +
			    ((size_t)device << 15) +
			    ((size_t)function << 12);

			/* Reports a resolved ECAM pointer. */
			return HAL_OK;
		}
	}

	/* Reports a PCI bus outside every mapped region. */
	return HAL_ERR_UNSUPPORTED;
}

/*
 * Reports the register base of one DMA remapping unit the DMAR lists:
 * 1 with the base, 0 past the last unit, and -1 for a unit whose base is
 * not known (a short DRHD, or more units than discovery keeps).
 */
int
amd64_acpi_dmar_unit(
	unsigned index,
	uint64_t *base)
{
	/* Reports an index past the units found. */
	if (index >= discovered_dmar_total)
		return 0;

	/* Reports a unit whose register base was not kept, or no destination for it. */
	if (index >= discovered_dmar_count || base == NULL)
		return -1;

	/* Succeeded: the unit's register base. */
	*base = discovered_dmar_units[index];
	return 1;
}

/* Compares one byte range with a fixed character sequence. */
static int
bytes_equal(
	const void *left,
	const char *right,
	size_t size)
{
	const uint8_t *bytes;
	size_t index;

	/* Compares every byte in ascending order. */
	bytes = left;
	for (index = 0; index < size; index++) {
		/* Stops at the first different byte. */
		if (bytes[index] != (uint8_t)right[index])
			return 0;
	}

	/* Reports identical byte sequences. */
	return 1;
}

/* Validates an ACPI byte-range checksum. */
static int
checksum_ok(
	const void *data,
	size_t size)
{
	const uint8_t *bytes;
	uint8_t sum;

	/* Accumulates every byte modulo 256. */
	bytes = data;
	sum = 0;
	while (size-- != 0)
		sum = (uint8_t)(sum + *bytes++);

	/* Accepts the ACPI-required zero sum. */
	if (sum == 0)
		return 1;

	/* Rejects a nonzero checksum. */
	return 0;
}

/* Loads one potentially unaligned 16-bit firmware value. */
static uint16_t
load_u16(
	const void *data)
{
	uint16_t value;

	/* Copies without imposing host alignment on firmware data. */
	hal_memcpy(&value, data, sizeof(value));

	/* Returns the copied value. */
	return value;
}

/* Loads one potentially unaligned 32-bit firmware value. */
static uint32_t
load_u32(
	const void *data)
{
	uint32_t value;

	/* Copies without imposing host alignment on firmware data. */
	hal_memcpy(&value, data, sizeof(value));

	/* Returns the copied value. */
	return value;
}

/* Loads one potentially unaligned 64-bit firmware value. */
static uint64_t
load_u64(
	const void *data)
{
	uint64_t value;

	/* Copies without imposing host alignment on firmware data. */
	hal_memcpy(&value, data, sizeof(value));

	/* Returns the copied value. */
	return value;
}

/* Maps one bounded physical firmware range. */
static const void *
map_physical(
	uint64_t physical,
	size_t size)
{
	const void *result;

	/* Rejects empty, unrepresentable, and wrapping host ranges. */
	if (physical > UINTPTR_MAX ||
	    size == 0 ||
	    size - 1U > UINTPTR_MAX - (uintptr_t)physical)
		return NULL;

	/* Maps the validated range through the persistent ACPI window. */
	result = amd64_acpi_map_physical((paddr_t)physical, size);

	/* Returns the mapper result unchanged. */
	return result;
}

/* Scans one 16-byte-aligned physical range for a valid RSDP. */
static const struct rsdp *
scan_rsdp(
	uintptr_t start,
	uintptr_t end,
	hal_physaddr_t *found)
{
	const struct rsdp *candidate;
	uintptr_t address;

	/* Tests every complete legacy RSDP slot in ascending order. */
	for (address = start; address + 20U <= end; address += 16U) {
		candidate = rsdp_at(address);

		/* Accepts legacy or range-contained extended RSDPs. */
		if (candidate != NULL &&
		    (candidate->revision < 2 ||
		    candidate->length <= end - address)) {
			*found = address;
			return candidate;
		}
	}

	/* Reports no valid RSDP in the scanned range. */
	return NULL;
}

/* Validates an RSDP at one physical address. */
static const struct rsdp *
rsdp_at(
	hal_physaddr_t physical)
{
	const struct rsdp *candidate;
	uint32_t length;
	int equal;
	int checksum;

	/* Maps the legacy RSDP prefix. */
	candidate = map_physical(physical, 20U);
	if (candidate == NULL)
		return NULL;

	/* Validates the legacy signature before its checksum. */
	equal = bytes_equal(candidate->signature, "RSD PTR ", 8);
	if (!equal)
		return NULL;
	checksum = checksum_ok(candidate, 20);
	if (!checksum)
		return NULL;

	/* Validates the complete extended RSDP when advertised. */
	if (candidate->revision >= 2) {
		/* Maps and requires the extended length prefix. */
		candidate = map_physical(physical, 24U);
		if (candidate == NULL)
			return NULL;

		/* Bounds the advertised complete RSDP length. */
		length = candidate->length;
		if (length < sizeof(*candidate) || length > 4096U)
			return NULL;

		/* Maps and requires the complete extended RSDP. */
		candidate = map_physical(physical, length);
		if (candidate == NULL)
			return NULL;

		/* Requires a valid checksum across the complete record. */
		checksum = checksum_ok(candidate, length);
		if (!checksum)
			return NULL;
	}

	/* Returns the complete validated RSDP mapping. */
	return candidate;
}

/* Finds the supplied or firmware-scanned RSDP. */
static const struct rsdp *
find_rsdp(
	hal_physaddr_t supplied,
	hal_physaddr_t *found)
{
	const uint16_t *ebda_segment;
	const struct rsdp *result;
	uintptr_t ebda;

	/* Uses an explicitly supplied handoff address when present. */
	result = NULL;
	*found = supplied;
	if (supplied != 0) {
		result = rsdp_at(supplied);

		/* Returns the supplied-address validation result. */
		return result;
	}

	/* Reads the BIOS data-area EBDA segment. */
	ebda_segment = map_physical(0x40eU, sizeof(*ebda_segment));
	if (ebda_segment == NULL)
		return NULL;

	/* Converts the segment to the EBDA's physical address. */
	ebda = (uintptr_t)*ebda_segment << 4;

	/* Searches a plausible EBDA first. */
	if (ebda >= 0x400U && ebda < 0xa0000U)
		result = scan_rsdp(ebda, ebda + 1024U, found);

	/* Falls back to the high BIOS area when the EBDA holds none. */
	if (result == NULL)
		result = scan_rsdp(0xe0000U, 0x100000U, found);

	/* Reports a firmware without a valid RSDP. */
	if (result == NULL)
		return NULL;

	/* Returns the first valid firmware RSDP. */
	return result;
}

/* Maps and bounds one ACPI system-description-table header. */
static const struct sdt *
map_sdt_header(
	uint64_t physical)
{
	const struct sdt *table;

	/* Maps the fixed header before trusting its length. */
	table = map_physical(physical, sizeof(*table));
	if (table == NULL ||
	    table->length < sizeof(*table) ||
	    table->length > 0x100000U)
		return NULL;

	/* Returns the bounded header mapping. */
	return table;
}

/* Maps and checksums one complete ACPI system-description table. */
static const struct sdt *
map_sdt(
	uint64_t physical)
{
	const struct sdt *table;
	uint32_t length;
	int checksum;

	/* Maps and validates the fixed header. */
	table = map_sdt_header(physical);
	if (table == NULL)
		return NULL;

	/* Remaps and checksums the declared complete table. */
	length = table->length;
	table = map_physical(physical, length);
	if (table == NULL)
		return NULL;
	checksum = checksum_ok(table, length);
	if (!checksum)
		return NULL;

	/* Returns the complete validated table mapping. */
	return table;
}

/* Finds one ACPI table through the selected root table. */
static const struct sdt *
find_sdt(
	const struct rsdp *root_pointer,
	const char signature[4],
	size_t minimum,
	int report_root)
{
	const struct sdt *root;
	const struct sdt *table;
	const uint8_t *entries;
	const uint8_t *entry;
	const char *root_name;
	uint64_t physical;
	unsigned width;
	unsigned count;
	unsigned index;
	int equal;

	/* Selects XSDT when available, otherwise the legacy RSDT. */
	if (root_pointer->revision >= 2 && root_pointer->xsdt != 0) {
		/* Maps the XSDT and records its entry width. */
		root = map_sdt(root_pointer->xsdt);
		width = 8;
		if (root == NULL) {
			hal_printf(
				"hal: the ACPI XSDT at %08X:%08X could not be mapped\n",
				(uint32_t)(root_pointer->xsdt >> 32),
				(uint32_t)root_pointer->xsdt);
			return NULL;
		}

		/* Requires the canonical XSDT signature. */
		equal = bytes_equal(root->signature, "XSDT", 4);
		if (!equal)
			return NULL;
	} else {
		/* Maps the RSDT and records its entry width. */
		root = map_sdt(root_pointer->rsdt);
		width = 4;
		if (root == NULL) {
			hal_printf(
				"hal: the ACPI RSDT at %08X could not be mapped\n",
				root_pointer->rsdt);
			return NULL;
		}

		/* Requires the canonical RSDT signature. */
		equal = bytes_equal(root->signature, "RSDT", 4);
		if (!equal)
			return NULL;
	}

	/* Validates and counts the fixed-width root entries. */
	if ((root->length - sizeof(*root)) % width != 0)
		return NULL;
	count = (root->length - sizeof(*root)) / width;

	/* Reports the selected root table when requested. */
	if (report_root) {
		/* Selects the name matching the root entry width. */
		if (width == 8)
			root_name = "XSDT";
		else
			root_name = "RSDT";
		amd64_hal_debugf(
			"hal: ACPI root %s length=%u entries=%u\n",
			root_name,
			root->length,
			count);
	}

	/* Searches every root entry for a matching bounded table. */
	entries = (const uint8_t *)root + sizeof(*root);
	for (index = 0; index < count; index++) {
		entry = entries + (size_t)index * width;

		/* Loads this entry through the selected root-table width. */
		if (width == 8)
			physical = load_u64(entry);
		else
			physical = load_u32(entry);
		table = map_sdt_header(physical);

		/* Remaps only a matching table with the required minimum size. */
		if (table != NULL) {
			/* Tests the candidate signature and minimum length. */
			equal = bytes_equal(table->signature, signature, 4);
			if (equal && table->length >= minimum) {
				/* Returns only a successfully mapped complete table. */
				table = map_sdt(physical);
				if (table != NULL)
					return table;
			}
		}
	}

	/* Reports no matching valid table in the selected root. */
	return NULL;
}

/* Discovers and parses the optional MCFG table. */
static int
discover_mcfg(
	struct amd64_acpi_info *result,
	const struct rsdp *root_pointer)
{
	const struct sdt *mcfg;
	int error;

	/* Looks up the optional MCFG table. */
	mcfg = find_sdt(
		root_pointer,
		"MCFG",
		sizeof(struct sdt) + 8U,
		0);
	if (mcfg == NULL)
		return HAL_OK;

	/* Parses every validated allocation entry. */
	error = amd64_acpi_parse_mcfg(
		mcfg,
		mcfg->length,
		result->ecam,
		&result->ecam_count);

	/* Returns the parser result unchanged. */
	return error;
}

/*
 * Finds the optional LPIT's first enabled native C-state whose entry
 * trigger is functional fixed hardware, and keeps its MWAIT hint.  A
 * missing or malformed table leaves lpit_found at 0 (no suspend idle).
 */
static void
discover_lpit(
	struct amd64_acpi_info *result,
	const struct rsdp *root_pointer)
{
	const struct sdt *lpit;
	const struct lpit_native_cstate *state;
	const uint8_t *entry;
	size_t remaining;
	uint32_t length;
	uint32_t type;

	/* The optional table. */
	lpit = find_sdt(
		root_pointer,
		"LPIT",
		sizeof(struct sdt),
		0);
	if (lpit == NULL) {
		amd64_hal_debugf("hal: ACPI has no usable LPIT\n");
		return;
	}

	/* Each descriptor, as long as a whole one remains. */
	entry = (const uint8_t *)lpit + sizeof(struct sdt);
	remaining = lpit->length - sizeof(struct sdt);
	while (remaining >= 8U) {
		/* Its length, which must hold it and stay inside the table. */
		length = load_u32(entry + 4U);
		if (length < 8U || length > remaining)
			break;

		/* A native C-state descriptor that is whole, enabled and triggered by functional fixed hardware. */
		state = (const struct lpit_native_cstate *)entry;
		type = load_u32(entry);
		if (length >= sizeof(*state) &&
		    type == LPIT_TYPE_NATIVE_CSTATE &&
		    (state->flags & LPIT_FLAG_DISABLED) == 0U &&
		    state->trigger_space == ACPI_SPACE_FFIXEDHW) {
			result->lpit_mwait_hint = (uint32_t)state->trigger_address;
			result->lpit_found = 1U;
			amd64_hal_debugf("hal: ACPI LPIT hint=%02X\n", result->lpit_mwait_hint);
			return;
		}

		/* The next descriptor. */
		entry += length;
		remaining -= length;
	}

	/* No usable state. */
	amd64_hal_debugf("hal: ACPI has no usable LPIT\n");
}

/*
 * Records the register base of each DMA remapping unit the optional DMAR
 * lists, so that the PCI host can see whether the firmware left one
 * translating or protecting memory.  A missing or malformed table records
 * none.
 */
static void
discover_dmar(
	const struct rsdp *root_pointer)
{
	const struct sdt *dmar;
	const uint8_t *entry;
	size_t remaining;
	uint16_t length;
	uint16_t type;
	unsigned flags;

	/* The optional table. */
	dmar = find_sdt(
		root_pointer,
		"DMAR",
		DMAR_STRUCTURES_OFFSET,
		0);
	if (dmar == NULL) {
		amd64_hal_debugf("hal: ACPI has no DMAR\n");
		return;
	}

	/*
	 * The table's flags byte (interrupt remapping, x2APIC opt-out, DMA
	 * control opt-in), which follows the host address width byte.
	 */
	flags = ((const uint8_t *)dmar)[DMAR_FLAGS_OFFSET];

	/* Each remapping structure, as long as a whole header remains. */
	entry = (const uint8_t *)dmar + DMAR_STRUCTURES_OFFSET;
	remaining = dmar->length - DMAR_STRUCTURES_OFFSET;
	while (remaining >= 4U) {
		/* Its length, which must hold its header and stay inside the table. */
		type = load_u16(entry);
		length = load_u16(entry + 2U);
		if (length < 4U || length > remaining)
			break;

		/* Each DRHD counts; its register base is kept while there is room. */
		if (type == DMAR_TYPE_DRHD) {
			discovered_dmar_total++;

			/* A DRHD too short for its base is kept as a unit whose base is unknown. */
			if (length >= DMAR_DRHD_LENGTH_MIN && discovered_dmar_count < AMD64_DMAR_UNITS_MAX) {
				discovered_dmar_units[discovered_dmar_count] = load_u64(entry + DMAR_DRHD_BASE_OFFSET);
				discovered_dmar_count++;
			}
		}

		/* The next structure. */
		entry += length;
		remaining -= length;
	}

	/* Tells how many units were found. */
	amd64_hal_debugf("hal: ACPI DMAR units=%u known=%u flags=%02X\n", discovered_dmar_total, discovered_dmar_count, flags);
}

/* Adds one unique xAPIC-width processor identifier. */
static int
add_cpu(
	struct amd64_acpi_info *result,
	uint32_t apic_id)
{
	unsigned index;

	/* Rejects identifiers that xAPIC delivery cannot address. */
	if (apic_id > 255U) {
		hal_printf("hal: ACPI CPU APIC id %u is beyond the xAPIC limit of 255\n", apic_id);
		return HAL_ERR_UNSUPPORTED;
	}

	/* Rejects duplicate firmware processor identifiers. */
	for (index = 0; index < result->cpu_count; index++) {
		/* Rejects the first matching identifier. */
		if (result->cpus[index].apic_id == apic_id)
			return HAL_ERR_INVALID;
	}

	/* Rejects processor counts beyond the per-CPU storage limit. */
	if (result->cpu_count >= AMD64_SMP_MAX_CPUS)
		return HAL_ERR_UNSUPPORTED;

	/* Appends the processor in firmware discovery order. */
	result->cpus[result->cpu_count++].apic_id = apic_id;

	/* Reports a successfully added processor. */
	return HAL_OK;
}
