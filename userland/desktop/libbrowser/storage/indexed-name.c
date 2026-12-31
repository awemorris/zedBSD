/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names of storage/indexed-name.h, written and read.
 */

#include "storage/indexed-name.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The digits H and K are written with, and the most a number has (64 bits). */
#define NAME_FIXED_DIGITS	16U

/* A text no name begins with: '?' is not a character of a storage key. */
#define NAME_NOTHING		"?"

static int name_fields_of(char kind);
static size_t name_write_fields(const struct wb_idb_name *name, int fields, char *out);
static size_t name_write_fixed(char *out, size_t at, uint64_t value);
static size_t name_write_number(char *out, size_t at, uint64_t value);
static int name_digit(char character);
static int name_read_fixed(const char *text, size_t *at, uint64_t *value);
static int name_read_number(const char *text, size_t *at, uint64_t *value);

/*
 * Writes the name of a record.
 */
void
wb_idb_name_write(
	const struct wb_idb_name *name,
	char *out)
{
	size_t at;
	int fields;

	/* An unknown kind has no name. */
	fields = name_fields_of(name->kind);
	if (fields == 0) {
		out[0] = '\0';
		return;
	}

	/* The kind, H, K and the database, as far as the kind has them. */
	at = name_write_fields(name, fields, out);

	/* The number of a catalogue, a leaf, a log record or a value. */
	if (name->kind != 'b') {
		out[at] = '-';
		at++;
		at = name_write_number(out, at, name->number);
	}

	/* The part of a value. */
	if (name->kind == 'e') {
		out[at] = '-';
		at++;
		at = name_write_number(out, at, name->part);
	}

	/* Ends the text. */
	out[at] = '\0';
}

/*
 * Reads the name of a record.
 */
int
wb_idb_name_read(
	const char *text,
	struct wb_idb_name *name)
{
	struct wb_idb_name read;
	size_t at;
	int fields;
	int error;

	/* Refuses a missing argument. */
	if (text == NULL || name == NULL)
		return EINVAL;

	/* The kind, one of the five letters. */
	memset(&read, 0, sizeof(read));
	read.kind = text[0];
	fields = name_fields_of(read.kind);
	if (fields == 0)
		return EINVAL;

	/* H. */
	at = 1;
	error = name_read_fixed(text, &at, &read.h);
	if (error != 0)
		return error;

	/* K and the database, which a catalogue does not have. */
	if (fields >= 3) {
		error = name_read_fixed(text, &at, &read.k);
		if (error != 0)
			return error;
		error = name_read_number(text, &at, &read.database);
		if (error != 0)
			return error;
	}

	/* The number of a catalogue, a leaf, a log record or a value. */
	if (read.kind != 'b') {
		error = name_read_number(text, &at, &read.number);
		if (error != 0)
			return error;
	}

	/* The part of a value. */
	if (read.kind == 'e') {
		error = name_read_number(text, &at, &read.part);
		if (error != 0)
			return error;
	}

	/* Nothing may follow. */
	if (text[at] != '\0')
		return EINVAL;

	/* Succeeded: the name is what the text says. */
	*name = read;
	return 0;
}

/*
 * Writes the beginning of the names under some fields.
 */
void
wb_idb_name_prefix(
	const struct wb_idb_name *name,
	int fields,
	char *out)
{
	size_t at;
	int kind_fields;

	/* Fields the kind does not have give a text that matches nothing. */
	kind_fields = name_fields_of(name->kind);
	if (fields < 1 || fields > kind_fields) {
		memcpy(out, NAME_NOTHING, sizeof(NAME_NOTHING));
		return;
	}

	/* The kind and the fields asked for, ending in '-'. */
	at = name_write_fields(name, fields, out);
	out[at] = '-';
	out[at + 1U] = '\0';
}

/* Gives the fields a prefix of a kind can have (H, K, database), 0 for an unknown kind. */
static int
name_fields_of(
	char kind)
{
	/* A catalogue has H only; the others H, K and a database. */
	switch (kind) {
	case 'c':
		return 1;
	case 'b':
	case 'd':
	case 'a':
	case 'e':
		return 3;
	default:
		break;
	}

	/* An unknown kind has none. */
	return 0;
}

/* Writes the kind and the first fields, each after a '-', and gives where it stopped. */
static size_t
name_write_fields(
	const struct wb_idb_name *name,
	int fields,
	char *out)
{
	size_t at;

	/* The kind and H. */
	out[0] = name->kind;
	out[1] = '-';
	at = name_write_fixed(out, 2, name->h);

	/* K. */
	if (fields >= 2) {
		out[at] = '-';
		at++;
		at = name_write_fixed(out, at, name->k);
	}

	/* The database. */
	if (fields >= 3) {
		out[at] = '-';
		at++;
		at = name_write_number(out, at, name->database);
	}

	/* Succeeded: the place after the last field. */
	return at;
}

/* Writes a number as 16 hexadecimal digits at at, and gives where it stopped. */
static size_t
name_write_fixed(
	char *out,
	size_t at,
	uint64_t value)
{
	static const char digits[] = "0123456789abcdef";
	unsigned index;

	/* The highest digit first. */
	for (index = 0; index < NAME_FIXED_DIGITS; index++)
		out[at + index] = digits[(value >> (60U - 4U * index)) & 0xfU];

	/* Succeeded: the place after the digits. */
	return at + NAME_FIXED_DIGITS;
}

/* Writes a number as hexadecimal digits with no leading zero at at, and gives where it stopped. */
static size_t
name_write_number(
	char *out,
	size_t at,
	uint64_t value)
{
	static const char digits[] = "0123456789abcdef";
	char reversed[NAME_FIXED_DIGITS];
	size_t count;

	/* Gathers the digits, lowest first; zero has one. */
	count = 0;
	do {
		reversed[count] = digits[value & 0xfU];
		value >>= 4;
		count++;
	} while (value != 0);

	/* Writes them highest first. */
	while (count > 0) {
		count--;
		out[at] = reversed[count];
		at++;
	}

	/* Succeeded: the place after the digits. */
	return at;
}

/* Gives the value of a lowercase hexadecimal digit, -1 for another character. */
static int
name_digit(
	char character)
{
	/* The two runs of digits a name may hold. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;

	/* Anything else is not one. */
	return -1;
}

/* Reads a '-' and exactly 16 digits at *at. */
static int
name_read_fixed(
	const char *text,
	size_t *at,
	uint64_t *value)
{
	uint64_t result;
	unsigned index;
	int digit;

	/* The separator. */
	if (text[*at] != '-')
		return EINVAL;
	(*at)++;

	/* Sixteen digits, no fewer. */
	result = 0;
	for (index = 0; index < NAME_FIXED_DIGITS; index++) {
		digit = name_digit(text[*at]);
		if (digit < 0)
			return EINVAL;
		result = (result << 4) | (uint64_t)digit;
		(*at)++;
	}

	/* Succeeded: the number read. */
	*value = result;
	return 0;
}

/* Reads a '-' and a number with no leading zero at *at. */
static int
name_read_number(
	const char *text,
	size_t *at,
	uint64_t *value)
{
	uint64_t result;
	unsigned count;
	int digit;

	/* The separator. */
	if (text[*at] != '-')
		return EINVAL;
	(*at)++;

	/* A zero stands alone. */
	if (text[*at] == '0') {
		digit = name_digit(text[*at + 1U]);
		if (digit >= 0)
			return EINVAL;
	}

	/* Gathers the digits; more than 16 do not fit in 64 bits. */
	result = 0;
	count = 0;
	for (;;) {
		digit = name_digit(text[*at]);
		if (digit < 0)
			break;
		if (count >= NAME_FIXED_DIGITS)
			return EINVAL;
		result = (result << 4) | (uint64_t)digit;
		count++;
		(*at)++;
	}

	/* A number has at least one digit. */
	if (count == 0)
		return EINVAL;

	/* Succeeded: the number read. */
	*value = result;
	return 0;
}
