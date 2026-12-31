/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the SMBIOS tables.  The tables come from the firmware and are
 * taken as data from outside: no length or number in them is used before it
 * is checked, and no value is read through a pointer wider than a byte.
 * Nothing here calls the firmware or a C library.
 */

#include "smbios.h"

#include <stddef.h>

/* The most bytes of the structures an entry point may name. */
#define SMBIOS_TABLE_MAX	(1024U * 1024U)

/* The most structures walked. */
#define SMBIOS_STRUCTURES_MAX	4096U

/* The structures read: the system, a memory device and the last one. */
#define SMBIOS_TYPE_SYSTEM	1U
#define SMBIOS_TYPE_MEMORY	17U
#define SMBIOS_TYPE_END		127U

/* The sizes of a memory device that stand for something else. */
#define SMBIOS_MEMORY_UNKNOWN	0xffffU
#define SMBIOS_MEMORY_EXTENDED	0x7fffU

/* The bytes of the version kept while it is chosen for the product. */
#define SMBIOS_VERSION_SIZE	64U

/* The texts firmware writes where nothing was filled in; each counts as no text. */
static const char *const smbios_placeholders[] = {
	"To Be Filled By O.E.M.",
	"Default string",
	"System Product Name",
	"System Manufacturer",
	"System Version",
	"Not Specified",
	"Not Applicable",
	"Unknown",
	"None",
	"INVALID",
	"OEM",
	"O.E.M."
};

static uint16_t smbios_get16(const uint8_t *bytes);
static uint32_t smbios_get32(const uint8_t *bytes);
static uint64_t smbios_get64(const uint8_t *bytes);
static int smbios_sum_is_zero(const uint8_t *bytes, unsigned length);
static int smbios_matches(const uint8_t *bytes, const char *text);
static int smbios_same_text(const char *left, const char *right);
static char smbios_lower(char character);
static void smbios_system_read(const uint8_t *table, size_t start, size_t size, size_t end, struct zbl_smbios_facts *facts);
static void smbios_text(const uint8_t *table, size_t first, size_t last, unsigned number, char *text, size_t text_size);
static uint64_t smbios_memory_kilobytes(const uint8_t *table, size_t start, size_t size);

/*
 * Finds the structures an entry point names.  The 3.0 entry ("_SM3_") and
 * the 2.x one ("_SM_" with "_DMI_") are read; an entry with a wrong length or
 * checksum, without an address or with no or too much table is refused.
 */
int
zbl_smbios_entry(
	const uint8_t *bytes,
	uint64_t *address,
	uint32_t *length)
{
	uint64_t found_address;
	uint32_t found_length;
	unsigned entry_length;
	int matched;
	int sum_zero;

	matched = smbios_matches(bytes, "_SM3_");
	if (matched) {
		/* The 3.0 entry: its length, its checksum, then the table. */
		entry_length = bytes[6];
		if (entry_length < 24U || entry_length > 32U)
			return 0;
		sum_zero = smbios_sum_is_zero(bytes, entry_length);
		if (!sum_zero)
			return 0;
		found_length = smbios_get32(bytes + 0x0c);
		found_address = smbios_get64(bytes + 0x10);
	} else {
		/* The 2.x entry: its mark, its length and checksum, then the part that names the table. */
		matched = smbios_matches(bytes, "_SM_");
		if (!matched)
			return 0;
		entry_length = bytes[5];
		if (entry_length < 30U || entry_length > 32U)
			return 0;
		sum_zero = smbios_sum_is_zero(bytes, entry_length);
		if (!sum_zero)
			return 0;
		matched = smbios_matches(bytes + 0x10, "_DMI_");
		if (!matched)
			return 0;
		found_length = smbios_get16(bytes + 0x16);
		found_address = smbios_get32(bytes + 0x18);
	}

	/* A table that is not there or is too large is not read. */
	if (found_address == 0U || found_length == 0U || found_length > SMBIOS_TABLE_MAX)
		return 0;
	*address = found_address;
	*length = found_length;

	/* Succeeded: the structures were found. */
	return 1;
}

/*
 * Walks the structures and keeps what the first system structure says and
 * the sum of the memory devices.  The walk ends at the last structure, at one
 * that does not fit or has no end to its strings, and after many of them.
 */
void
zbl_smbios_read(
	const uint8_t *table,
	uint32_t length,
	struct zbl_smbios_facts *facts)
{
	uint64_t kilobytes;
	size_t offset;
	size_t end;
	size_t size;
	unsigned count;
	unsigned type;
	int system_seen;

	/* Nothing is known until it was read. */
	facts->maker[0] = '\0';
	facts->product[0] = '\0';
	facts->memory_megabytes = 0U;
	kilobytes = 0U;
	system_seen = 0;

	/* Each structure: a header, a formatted part and its strings ended by two zeros. */
	offset = 0U;
	for (count = 0U; count < SMBIOS_STRUCTURES_MAX && length - offset >= 4U; count++) {
		type = table[offset];
		size = table[offset + 1U];
		if (size < 4U || size > length - offset)
			break;

		/* The two zeros after the strings, which must lie within the table. */
		end = offset + size;
		while (end + 1U < length && (table[end] != 0U || table[end + 1U] != 0U))
			end++;
		if (end + 1U >= length)
			break;
		if (type == SMBIOS_TYPE_END)
			break;

		/* The first system structure and every memory device. */
		if (type == SMBIOS_TYPE_SYSTEM && !system_seen) {
			system_seen = 1;
			smbios_system_read(table, offset, size, end, facts);
		} else if (type == SMBIOS_TYPE_MEMORY) {
			kilobytes += smbios_memory_kilobytes(table, offset, size);
		}
		offset = end + 2U;
	}

	/* The memory of all the devices, in megabytes. */
	facts->memory_megabytes = kilobytes / 1024U;
}

/* Reads a 16-bit value stored with its low byte first. */
static uint16_t
smbios_get16(
	const uint8_t *bytes)
{
	/* Succeeded: the two bytes together. */
	return (uint16_t)((unsigned)bytes[0] | (unsigned)bytes[1] << 8);
}

/* Reads a 32-bit value stored with its low byte first. */
static uint32_t
smbios_get32(
	const uint8_t *bytes)
{
	uint32_t low;
	uint32_t high;

	/* The two halves. */
	low = smbios_get16(bytes);
	high = smbios_get16(bytes + 2);

	/* Succeeded: the halves together. */
	return low | high << 16;
}

/* Reads a 64-bit value stored with its low byte first. */
static uint64_t
smbios_get64(
	const uint8_t *bytes)
{
	uint64_t low;
	uint64_t high;

	/* The two halves. */
	low = smbios_get32(bytes);
	high = smbios_get32(bytes + 4);

	/* Succeeded: the halves together. */
	return low | high << 32;
}

/* Reports whether the bytes add up to zero, as an entry point's checksum makes them. */
static int
smbios_sum_is_zero(
	const uint8_t *bytes,
	unsigned length)
{
	unsigned index;
	unsigned sum;

	/* The sum of the bytes, of which only the low eight bits count. */
	sum = 0U;
	for (index = 0U; index < length; index++)
		sum += bytes[index];
	if ((sum & 0xffU) != 0U)
		return 0;

	/* Succeeded: the checksum holds. */
	return 1;
}

/* Reports whether the bytes hold the characters of a mark. */
static int
smbios_matches(
	const uint8_t *bytes,
	const char *text)
{
	unsigned index;

	/* Each character of the mark. */
	for (index = 0U; text[index] != '\0'; index++) {
		if (bytes[index] != (uint8_t)text[index])
			return 0;
	}

	/* Succeeded: the mark is there. */
	return 1;
}

/* Reports whether two texts are the same, whatever the letters' case. */
static int
smbios_same_text(
	const char *left,
	const char *right)
{
	size_t index;
	char first;
	char second;

	/* Each character up to the end of either text. */
	for (index = 0U; left[index] != '\0' || right[index] != '\0'; index++) {
		first = smbios_lower(left[index]);
		second = smbios_lower(right[index]);
		if (first != second)
			return 0;
	}

	/* Succeeded: the texts are the same. */
	return 1;
}

/* Reports the lower case of an ASCII letter and any other character as it is. */
static char
smbios_lower(
	char character)
{
	/* Only the capital letters change. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');

	/* Succeeded: the character has no other case. */
	return character;
}

/*
 * Keeps the maker and the product of the system structure.  A field past the
 * structure's length is not read.  Lenovo names the machine in the version,
 * so its version takes the product's place when it has one.
 */
static void
smbios_system_read(
	const uint8_t *table,
	size_t start,
	size_t size,
	size_t end,
	struct zbl_smbios_facts *facts)
{
	char version[SMBIOS_VERSION_SIZE];
	size_t index;
	size_t strings;
	int lenovo;

	/* The strings follow the formatted part. */
	strings = start + size;

	/* The maker's and the product's names. */
	if (size > 0x04U)
		smbios_text(table, strings, end, table[start + 0x04U], facts->maker, sizeof(facts->maker));
	if (size > 0x05U)
		smbios_text(table, strings, end, table[start + 0x05U], facts->product, sizeof(facts->product));

	/* The version in the product's place for Lenovo. */
	version[0] = '\0';
	if (size > 0x06U)
		smbios_text(table, strings, end, table[start + 0x06U], version, sizeof(version));
	lenovo = smbios_same_text(facts->maker, "LENOVO");
	if (lenovo && version[0] != '\0') {
		for (index = 0U; index + 1U < sizeof(facts->product) && version[index] != '\0'; index++)
			facts->product[index] = version[index];
		facts->product[index] = '\0';
	}
}

/*
 * Copies string number of the set that runs from first to the zero at last:
 * bytes that are not printable ASCII become spaces and the spaces at both
 * ends are dropped.  A number past the set, the number 0 and a text that was
 * never filled in give an empty text.
 */
static void
smbios_text(
	const uint8_t *table,
	size_t first,
	size_t last,
	unsigned number,
	char *text,
	size_t text_size)
{
	size_t position;
	size_t length;
	unsigned current;
	unsigned entry;
	char character;
	int filler;

	/* No string is named by 0. */
	text[0] = '\0';
	if (number == 0U)
		return;

	/* Skips the strings before it; the set ends at its last zero. */
	position = first;
	for (current = 1U; current < number; current++) {
		while (table[position] != 0U)
			position++;
		position++;
		if (position > last)
			return;
	}

	/* The bytes of the string, printable and without spaces in front. */
	length = 0U;
	while (table[position] != 0U) {
		character = (char)table[position];
		if (table[position] < 0x20U || table[position] > 0x7eU)
			character = ' ';
		position++;
		if (length == 0U && character == ' ')
			continue;
		if (length + 1U < text_size) {
			text[length] = character;
			length++;
		}
	}
	while (length != 0U && text[length - 1U] == ' ')
		length--;
	text[length] = '\0';

	/* A text the firmware left as it came is no text. */
	for (entry = 0U; entry < sizeof(smbios_placeholders) / sizeof(smbios_placeholders[0]); entry++) {
		filler = smbios_same_text(text, smbios_placeholders[entry]);
		if (filler)
			text[0] = '\0';
	}
}

/* Reports the size of a memory device in kilobytes; an empty or unknown one is 0. */
static uint64_t
smbios_memory_kilobytes(
	const uint8_t *table,
	size_t start,
	size_t size)
{
	uint64_t megabytes;
	unsigned value;

	/* The size stands after the first twelve bytes. */
	if (size < 0x0eU)
		return 0U;
	value = smbios_get16(table + start + 0x0cU);
	if (value == 0U || value == SMBIOS_MEMORY_UNKNOWN)
		return 0U;

	/* A device too large for the field gives its size in megabytes further on. */
	if (value == SMBIOS_MEMORY_EXTENDED) {
		if (size < 0x20U)
			return 0U;
		megabytes = smbios_get32(table + start + 0x1cU) & 0x7fffffffU;
		return megabytes * 1024U;
	}

	/* The top bit says the size is in kilobytes. */
	if ((value & 0x8000U) != 0U)
		return value & 0x7fffU;

	/* Succeeded: the size was in megabytes. */
	return (uint64_t)value * 1024U;
}
