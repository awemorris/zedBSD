/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fonts of the system by name, for the local() sources of @font-face
 * rules: the full names and PostScript names (the name table) of the files of
 * the default fonts (text_default_path), read once for the process.  A font
 * the system does not bundle is not looked for.
 */

#include "base/os-file.h"
#include "text/text.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The name table's records: a full name and a PostScript name, and the platforms read. */
#define LOCAL_NAME_FULL		4U
#define LOCAL_NAME_POSTSCRIPT	6U
#define LOCAL_PLATFORM_MAC	1U
#define LOCAL_PLATFORM_WINDOWS	3U

/* One name of one font's file (the path is text_default_path's, kept for the program's life). */
struct local_name {
	uint16_t *units;
	size_t length;
	const char *path;
};

/* The names, made on the first question and read only after. */
static struct wb_once local_once = WB_ONCE_INIT;
static struct wb_vector local_names;

static void local_make(void *argument);
static void local_file(const char *path);
static void local_table(const unsigned char *table, size_t size, const char *path);
static void local_add(const unsigned char *bytes, size_t length, int wide, const char *path);
static uint16_t local_fold(uint16_t unit);
static const struct local_name *local_find(const uint16_t *units, size_t length);
static unsigned local_u16(const unsigned char *bytes);

/*
 * Finds the bundled font's file whose full name or PostScript name is a name,
 * ignoring ASCII case.  Returns 0 and the file's path, kept for the program's
 * life, or ENOENT.
 */
int
text_local_font(
	const uint16_t *name,
	size_t length,
	const char **path)
{
	const struct local_name *found;

	/* The names of the system's files, read once. */
	wb_once_run(&local_once, local_make, NULL);
	found = local_find(name, length);
	if (found == NULL)
		return ENOENT;

	/* Succeeded: the file of the face. */
	*path = found->path;
	return 0;
}

/* Reads the names of every default font's file. */
static void
local_make(
	void *argument)
{
	const char *path;
	int face;

	UNUSED_PARAMETER(argument);
	wb_vector_init(&local_names, sizeof(struct local_name));
	for (face = TEXT_FACE_SANS; face < TEXT_PATHS; face++) {
		path = text_default_path(face);
		if (path == NULL || path[0] == '\0')
			continue;
		local_file(path);
	}
}

/* Takes the names of one font's file, mapped for the reading (a file that cannot be mapped is read); one that is not there adds none. */
static void
local_file(
	const char *path)
{
	struct wb_buffer data;
	const unsigned char *table;
	void *view;
	size_t size;
	size_t length;
	int mapped;
	int error;

	wb_buffer_init(&data);
	mapped = 0;
	error = wb_os_file_map(path, &view, &length);
	if (error == 0) {
		data.data = view;
		data.length = length;
		data.capacity = length;
		mapped = 1;
	} else {
		error = wb_file_read(path, &data);
		if (error != 0) {
			wb_buffer_release(&data);
			return;
		}
	}

	/* The name table, when the file has one. */
	table = text_font_table(&data, "name", 6U, &size);
	if (table != NULL)
		local_table(table, size, path);

	/* The names were copied: the file is let go. */
	if (mapped)
		wb_os_file_unmap(view, length);
	else
		wb_buffer_release(&data);
}

/* Takes the full and PostScript names of a name table, of every language, on the Windows (UTF-16BE) and Macintosh Roman (ASCII only) platforms. */
static void
local_table(
	const unsigned char *table,
	size_t size,
	const char *path)
{
	const unsigned char *record;
	size_t count;
	size_t strings;
	size_t index;
	size_t offset;
	size_t length;
	unsigned platform;
	unsigned encoding;
	unsigned name;

	/* The records, and where their strings start; both are inside the table or not read. */
	count = local_u16(table + 2);
	strings = local_u16(table + 4);
	for (index = 0; index < count && 6U + (index + 1U) * 12U <= size; index++) {
		record = table + 6U + index * 12U;
		platform = local_u16(record);
		encoding = local_u16(record + 2);
		name = local_u16(record + 6);
		length = local_u16(record + 8);
		offset = strings + local_u16(record + 10);
		if (name != LOCAL_NAME_FULL && name != LOCAL_NAME_POSTSCRIPT)
			continue;
		if (offset > size || length > size - offset)
			continue;

		/* The two encodings read. */
		if (platform == LOCAL_PLATFORM_WINDOWS && (encoding == 1U || encoding == 10U))
			local_add(table + offset, length, 1, path);
		else if (platform == LOCAL_PLATFORM_MAC && encoding == 0U)
			local_add(table + offset, length, 0, path);
	}
}

/*
 * Keeps one name of a file (wide: big-endian UTF-16, else one byte a
 * character, whose non-ASCII names are passed by).  A name kept already, an
 * empty one and one there is no memory for are not.
 */
static void
local_add(
	const unsigned char *bytes,
	size_t length,
	int wide,
	const char *path)
{
	const struct local_name *kept;
	struct local_name made;
	uint16_t *units;
	size_t count;
	size_t index;
	int error;

	count = wide ? length / 2U : length;
	if (count == 0U)
		return;
	units = malloc(count * sizeof(*units));
	if (units == NULL)
		return;
	for (index = 0; index < count; index++) {
		if (wide) {
			units[index] = (uint16_t)local_u16(bytes + index * 2U);
		} else if (bytes[index] < 0x80U) {
			units[index] = bytes[index];
		} else {
			free(units);
			return;
		}
	}

	/* The first file of a name keeps it. */
	kept = local_find(units, count);
	if (kept != NULL) {
		free(units);
		return;
	}
	made.units = units;
	made.length = count;
	made.path = path;
	error = wb_vector_push(&local_names, &made);
	if (error != 0)
		free(units);
}

/* An ASCII upper-case letter as its lower case. */
static uint16_t
local_fold(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return (uint16_t)(unit + 0x20U);
	return unit;
}

/* Gives the kept name that is these units, ignoring ASCII case, or NULL. */
static const struct local_name *
local_find(
	const uint16_t *units,
	size_t length)
{
	const struct local_name *name;
	size_t index;
	size_t at;

	for (index = 0; index < local_names.count; index++) {
		name = wb_vector_at(&local_names, index);
		if (name->length != length)
			continue;
		for (at = 0; at < length; at++) {
			if (local_fold(name->units[at]) != local_fold(units[at]))
				break;
		}
		if (at == length)
			return name;
	}

	/* No file has the name. */
	return NULL;
}

/* Reads a big-endian 16-bit number. */
static unsigned
local_u16(
	const unsigned char *bytes)
{
	return ((unsigned)bytes[0] << 8) | (unsigned)bytes[1];
}
