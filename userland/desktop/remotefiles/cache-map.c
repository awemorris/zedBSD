/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of one copy (cache-internal.h).  Beside the bytes "<number>" lies
 * the record "<number>.map": a header of text lines, an empty line and the bit
 * of each 64 KiB unit.  The record is written as "<number>.map.new" and
 * renamed, so that it is either whole or absent.  A record is checked line by
 * line and against its bytes, as a disk may hold anything.
 */

#include "userland/desktop/remotefiles/cache-internal.h"

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest header of a record: the escaped path and the other lines. */
#define CACHE_HEADER_MOST	(3U * RF_PATH_MOST + 512U)

static size_t cache_header_parse(const char *text, size_t length, struct rf_cache_record *record);

/*
 * Writes the path of a copy's file into out.
 */
void
rf_cache_file(
	const char *directory,
	uint64_t number,
	const char *tail,
	char *out)
{
	/* rf_cache_open checked that the directory leaves room for the name. */
	(void)snprintf(out, RF_CACHE_FILE_MOST, "%s/%016llx%s", directory, (unsigned long long)number, tail);
}

/*
 * Waits until the file or directory at path is on the disk.
 */
int
rf_cache_sync(
	const char *path)
{
	int opened;
	int flushed;
	int error;

	/* Opens it only to flush it. */
	opened = open(path, O_RDONLY | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* Flushes it. */
	error = 0;
	flushed = fsync(opened);
	if (flushed != 0)
		error = errno;
	(void)close(opened);

	/* Reports a flush that failed. */
	if (error != 0)
		return error;

	/* Succeeded: it is on the disk. */
	return 0;
}

/*
 * Writes the record of a copy beside its bytes, whole or not at all.
 */
int
rf_cache_map_write(
	const char *directory,
	const char *boot,
	const struct rf_copy *copy,
	int64_t used_s,
	int synced)
{
	char *text;
	char *path;
	char name[RF_CACHE_FILE_MOST];
	char fresh[RF_CACHE_FILE_MOST];
	size_t bytes;
	size_t length;
	size_t done;
	size_t told;
	ssize_t wrote;
	int header;
	int opened;
	int flushed;
	int closed;
	int renamed;
	int error;

	/* The escaped path, at most three bytes for each. */
	path = malloc(3U * RF_PATH_MOST + 1U);
	if (path == NULL)
		return ENOMEM;
	rf_cache_escape(copy->path, path);

	/* The header and the bits of the units. */
	bytes = (size_t)((copy->units.count + 7U) / 8U);
	text = malloc(CACHE_HEADER_MOST + bytes);
	if (text == NULL) {
		free(path);
		return ENOMEM;
	}

	/* The lines of the header, in the order the reader expects them. */
	header = snprintf(text, CACHE_HEADER_MOST, "rfmap 1\n");
	told = rf_cache_version_print(&copy->version, text + header, CACHE_HEADER_MOST - (size_t)header);
	header += (int)told;
	header += snprintf(text + header, CACHE_HEADER_MOST - (size_t)header,
			   "opened %lld\n"
			   "used %lld\n"
			   "boot %s\n"
			   "synced %d\n"
			   "path %s\n"
			   "units %llu\n"
			   "\n",
			   (long long)copy->opened_s,
			   (long long)used_s,
			   boot,
			   synced,
			   path,
			   (unsigned long long)copy->units.count);
	free(path);
	memcpy(text + header, copy->units.bits, bytes);
	length = (size_t)header + bytes;

	/* Writes the new record beside the old one. */
	rf_cache_file(directory, copy->number, ".map", name);
	rf_cache_file(directory, copy->number, ".map.new", fresh);
	opened = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (opened < 0) {
		error = errno;
		free(text);
		return error;
	}

	/* Writes all of it, in as many pieces as the disk takes. */
	error = 0;
	for (done = 0; done < length; done += (size_t)wrote) {
		wrote = write(opened, text + done, length - done);
		if (wrote <= 0) {
			error = EIO;
			if (wrote < 0)
				error = errno;
			break;
		}
	}
	free(text);

	/* A durable record is flushed before it takes the old one's place. */
	if (error == 0 && synced != 0) {
		flushed = fsync(opened);
		if (flushed != 0)
			error = errno;
	}

	/* A close can still report that a write failed. */
	closed = close(opened);
	if (closed != 0 && error == 0)
		error = errno;

	/* Puts it in place. */
	if (error == 0) {
		renamed = rename(fresh, name);
		if (renamed != 0)
			error = errno;
	}

	/* Flushes the name of a durable one. */
	if (error == 0 && synced != 0)
		error = rf_cache_sync(directory);
	if (error != 0) {
		(void)unlink(fresh);
		return error;
	}

	/* Succeeded: the record is in place. */
	return 0;
}

/*
 * Reads a record, checking it against the bytes; units, when not NULL, gets the units that are there.
 */
int
rf_cache_map_read(
	const char *directory,
	uint64_t number,
	struct rf_cache_record *record,
	struct rf_units *units)
{
	struct stat status;
	struct stat data;
	char name[RF_CACHE_FILE_MOST];
	char *text;
	size_t header;
	size_t bytes;
	size_t index;
	ssize_t got;
	uint64_t expected;
	unsigned byte;
	unsigned spare;
	int opened;
	int looked;
	int error;

	/* Opens the record. */
	rf_cache_file(directory, number, ".map", name);
	opened = open(name, O_RDONLY | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* The header is at most this long; the bits are read apart. */
	text = malloc(CACHE_HEADER_MOST);
	if (text == NULL) {
		(void)close(opened);
		return ENOMEM;
	}

	/* Reads the header's bytes and parses them. */
	got = pread(opened, text, CACHE_HEADER_MOST, 0);
	header = 0;
	if (got > 0)
		header = cache_header_parse(text, (size_t)got, record);
	free(text);

	/* The units, the record's length and the file of the bytes must agree with the size. */
	error = 0;
	expected = 0;
	if (header == 0)
		error = EINVAL;
	if (error == 0) {
		expected = record->version.size / RF_UNIT;
		if (record->version.size % RF_UNIT != 0)
			expected++;
		if (record->units != expected)
			error = EINVAL;
	}
	bytes = (size_t)((expected + 7U) / 8U);
	if (error == 0) {
		looked = fstat(opened, &status);
		if (looked != 0 || (uint64_t)status.st_size != (uint64_t)header + bytes)
			error = EINVAL;
	}

	/* The bytes are a plain file of the size the record names. */
	if (error == 0) {
		rf_cache_file(directory, number, "", name);
		looked = lstat(name, &data);
		if (looked != 0 || !S_ISREG(data.st_mode) || (uint64_t)data.st_size != record->version.size)
			error = EINVAL;
	}

	/* Reads the bits when the caller wants them. */
	if (error == 0 && units != NULL) {
		error = rf_units_open(units, record->version.size);
		if (error == 0) {
			got = 0;
			if (bytes != 0)
				got = pread(opened, units->bits, bytes, (off_t)header);
			if (got != (ssize_t)bytes)
				error = EINVAL;

			/* The bits past the last unit are 0. */
			spare = (unsigned)(expected % 8U);
			if (error == 0 && spare != 0 && (units->bits[bytes - 1U] >> spare) != 0)
				error = EINVAL;

			/* Counts the units that are there. */
			for (index = 0; error == 0 && index < bytes; index++) {
				for (byte = units->bits[index]; byte != 0; byte >>= 1)
					units->present += byte & 1U;
			}
			if (error != 0)
				rf_units_close(units);
		}
	}
	(void)close(opened);
	if (error != 0)
		return error;

	/* Succeeded: the record says what the copy holds. */
	return 0;
}

/*
 * Tells the value of a hexadecimal digit, -1 when it is not one.
 */
int
rf_cache_hex(
	char digit)
{
	/* The three ranges of digits. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Reports a character that is not a digit. */
	return -1;
}

/*
 * Writes the lines of a version, which every record of a remote file holds.
 */
size_t
rf_cache_version_print(
	const struct rf_version *version,
	char *out,
	size_t size)
{
	int length;

	/* One field a line, in the order rf_cache_version_parse reads them. */
	length = snprintf(out, size,
			  "size %llu\n"
			  "known %u\n"
			  "modified %lld.%09ld\n"
			  "changed %lld.%09ld\n"
			  "change %llu\n"
			  "id %llu\n",
			  (unsigned long long)version->size,
			  version->known,
			  (long long)version->modified.tv_sec, (long)version->modified.tv_nsec,
			  (long long)version->changed.tv_sec, (long)version->changed.tv_nsec,
			  (unsigned long long)version->change,
			  (unsigned long long)version->id);

	/* Reports the bytes written; the caller's buffer is large enough for them. */
	return (size_t)length;
}

/*
 * Reads the lines of a version; 1 when all of them are there and are numbers.
 */
int
rf_cache_version_parse(
	const char **cursor,
	const char *end,
	struct rf_version *version)
{
	static const char *const keys[] = {
		"size", "known", "modified", "changed", "change", "id"
	};
	const char *values[6];
	size_t lengths[6];
	uint64_t known;
	unsigned index;
	int good;

	/* Every line, in its order. */
	for (index = 0; index < 6U; index++) {
		good = rf_cache_line(cursor, end, keys[index], &values[index], &lengths[index]);
		if (good == 0)
			return 0;
	}

	/* The size and what the server told. */
	good = rf_cache_decimal(values[0], lengths[0], RF_CACHE_SIZE_MOST, &version->size);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[1], lengths[1], UINT32_MAX, &known);
	if (good == 0)
		return 0;

	/* The two times. */
	good = rf_cache_time(values[2], lengths[2], &version->modified);
	if (good == 0)
		return 0;
	good = rf_cache_time(values[3], lengths[3], &version->changed);
	if (good == 0)
		return 0;

	/* The server's count and identity. */
	good = rf_cache_decimal(values[4], lengths[4], UINT64_MAX, &version->change);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[5], lengths[5], UINT64_MAX, &version->id);
	if (good == 0)
		return 0;

	/* Succeeded: the version. */
	version->known = (unsigned)known;
	return 1;
}

/*
 * Takes the value of the next line of a record, which must be of key; 1 when it is.
 */
int
rf_cache_line(
	const char **cursor,
	const char *end,
	const char *key,
	const char **value,
	size_t *length)
{
	const char *start;
	const char *newline;
	size_t key_length;
	int compared;

	/* The line starts with its key and a space. */
	start = *cursor;
	key_length = strlen(key);
	if ((size_t)(end - start) <= key_length)
		return 0;
	compared = memcmp(start, key, key_length);
	if (compared != 0 || start[key_length] != ' ')
		return 0;

	/* The value goes up to the newline. */
	start += key_length + 1U;
	newline = memchr(start, '\n', (size_t)(end - start));
	if (newline == NULL)
		return 0;

	/* Succeeded: the next line starts after the newline. */
	*value = start;
	*length = (size_t)(newline - start);
	*cursor = newline + 1;
	return 1;
}

/*
 * Parses decimal digits of at most most; 1 when the value is such a number.
 */
int
rf_cache_decimal(
	const char *value,
	size_t length,
	uint64_t most,
	uint64_t *number)
{
	uint64_t total;
	uint64_t digit;
	size_t index;

	/* At least one digit. */
	if (length == 0)
		return 0;

	/* Adds digit by digit, refusing what would pass the limit. */
	total = 0;
	for (index = 0; index < length; index++) {
		if (value[index] < '0' || value[index] > '9')
			return 0;
		digit = (uint64_t)(value[index] - '0');
		if (digit > most || total > (most - digit) / 10U)
			return 0;
		total = total * 10U + digit;
	}

	/* Succeeded: the number. */
	*number = total;
	return 1;
}

/*
 * Parses "seconds.nanoseconds", the seconds perhaps negative; 1 when it is such a time.
 */
int
rf_cache_time(
	const char *value,
	size_t length,
	struct timespec *time_value)
{
	const char *dot;
	uint64_t seconds;
	uint64_t nanoseconds;
	size_t start;
	size_t whole;
	int negative;
	int good;

	/* A time before 1970 has a sign. */
	negative = 0;
	start = 0;
	if (length != 0 && value[0] == '-') {
		negative = 1;
		start = 1;
	}

	/* The point parts the two numbers. */
	dot = memchr(value + start, '.', length - start);
	if (dot == NULL)
		return 0;
	whole = (size_t)(dot - value);
	good = rf_cache_decimal(value + start, whole - start, INT64_MAX, &seconds);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(dot + 1, length - whole - 1U, 999999999U, &nanoseconds);
	if (good == 0)
		return 0;

	/* Succeeded: the time. */
	time_value->tv_sec = (time_t)seconds;
	if (negative != 0)
		time_value->tv_sec = -time_value->tv_sec;
	time_value->tv_nsec = (long)nanoseconds;
	return 1;
}

/*
 * Undoes the escaping of a path into path, which has RF_PATH_MOST + 1 bytes; 1 when it is one.
 */
int
rf_cache_unescape(
	const char *value,
	size_t length,
	char *path)
{
	size_t index;
	size_t out;
	int high;
	int low;
	unsigned char byte;

	/* Each byte is itself or "%XX". */
	out = 0;
	for (index = 0; index < length; index++) {
		byte = (unsigned char)value[index];
		if (byte < 0x21U || byte > 0x7eU)
			return 0;
		if (byte == '%') {
			if (length - index < 3U)
				return 0;
			high = rf_cache_hex(value[index + 1U]);
			low = rf_cache_hex(value[index + 2U]);
			if (high < 0 || low < 0)
				return 0;
			byte = (unsigned char)(high * 16 + low);
			index += 2U;
		}

		/* A path has no NUL and is not longer than a path can be. */
		if (byte == 0 || out >= RF_PATH_MOST)
			return 0;
		path[out] = (char)byte;
		out++;
	}
	path[out] = '\0';

	/* Succeeded: the path. */
	return 1;
}

/*
 * Writes a path as printable ASCII into out, which has 3 * RF_PATH_MOST + 1 bytes.
 */
void
rf_cache_escape(
	const char *path,
	char *out)
{
	static const char digits[] = "0123456789ABCDEF";
	const unsigned char *byte;

	/* Spaces, "%", control bytes and bytes past ASCII become "%XX". */
	for (byte = (const unsigned char *)path; *byte != 0; byte++) {
		if (*byte >= 0x21U && *byte <= 0x7eU && *byte != '%') {
			*out++ = (char)*byte;
		} else {
			*out++ = '%';
			*out++ = digits[*byte >> 4];
			*out++ = digits[*byte & 0x0fU];
		}
	}
	*out = '\0';
}

/* Parses the header of a record; returns its length, or 0 when it is not one. */
static size_t
cache_header_parse(
	const char *text,
	size_t length,
	struct rf_cache_record *record)
{
	static const char *const keys[] = {
		"opened", "used", "boot", "synced", "path", "units"
	};
	const char *values[6];
	size_t lengths[6];
	const char *cursor;
	const char *end;
	const char *value;
	size_t value_length;
	uint64_t format;
	uint64_t opened;
	uint64_t used;
	uint64_t synced;
	unsigned index;
	int digit;
	int good;

	/* Nothing is told of a header that is not whole. */
	memset(record, 0, sizeof(*record));

	/* The format's line, which only the first format is read of. */
	cursor = text;
	end = text + length;
	good = rf_cache_line(&cursor, end, "rfmap", &value, &value_length);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(value, value_length, 1U, &format);
	if (good == 0 || format != 1U)
		return 0;

	/* The lines of the version. */
	good = rf_cache_version_parse(&cursor, end, &record->version);
	if (good == 0)
		return 0;

	/* Every other line, in its order. */
	for (index = 0; index < 6U; index++) {
		good = rf_cache_line(&cursor, end, keys[index], &values[index], &lengths[index]);
		if (good == 0)
			return 0;
	}

	/* The empty line that ends the header. */
	if (cursor == end || *cursor != '\n')
		return 0;
	cursor++;

	/* The numbers. */
	good = rf_cache_decimal(values[0], lengths[0], INT64_MAX, &opened);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[1], lengths[1], INT64_MAX, &used);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[3], lengths[3], 1U, &synced);
	if (good == 0)
		return 0;
	good = rf_cache_decimal(values[5], lengths[5], RF_CACHE_SIZE_MOST, &record->units);
	if (good == 0)
		return 0;

	/* The boot mark is 32 hexadecimal digits. */
	if (lengths[2] != 32U)
		return 0;
	for (index = 0; index < 32U; index++) {
		digit = rf_cache_hex(values[2][index]);
		if (digit < 0)
			return 0;
	}
	memcpy(record->boot, values[2], 32U);

	/* The path. */
	good = rf_cache_unescape(values[4], lengths[4], record->path);
	if (good == 0)
		return 0;

	/* Succeeded: the record holds the header. */
	record->opened_s = (int64_t)opened;
	record->used_s = (int64_t)used;
	record->synced = (int)synced;
	return (size_t)(cursor - text);
}
