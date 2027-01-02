/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of unzip and what they share.
 *
 * end.c finds the end record, directory.c reads the central directory (Zip64
 * and the extra fields included), names.c turns the recorded names into
 * UTF-8 and refuses the ones that would leave the destination, extract.c
 * reads the bytes of one entry, place.c puts them into the destination,
 * open.c opens an archive named by a path and main.c reads the command line.
 * The format is the one of PKWARE's APPNOTE; only the stored and deflated
 * methods are read.
 *
 * end.c, directory.c and names.c touch no descriptor and write no message:
 * they take the archive's bytes from its source and report what went wrong
 * by value, so that other programs can be built from them.
 */

#ifndef USERLAND_UNZIP_H
#define USERLAND_UNZIP_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

/*
 * The exit statuses.  A run ends with the worst thing that happened; see
 * unzip_worse for the order.
 */
#define UNZIP_SUCCESS		0
#define UNZIP_WARNING		1
#define UNZIP_BROKEN		2
#define UNZIP_FAILED		3
#define UNZIP_NO_ARCHIVE	9
#define UNZIP_USAGE		10
#define UNZIP_DISK_FULL		50

/* The character sets of names that do not say they are UTF-8. */
#define UNZIP_CHARSET_AUTO	0
#define UNZIP_CHARSET_UTF8	1
#define UNZIP_CHARSET_CP932	2
#define UNZIP_CHARSET_CP437	3

/* What unzip_load reports. */
#define UNZIP_LOAD_OK		0
#define UNZIP_LOAD_NONE		1	/* not a ZIP archive, or damaged */
#define UNZIP_LOAD_SPLIT	2
#define UNZIP_LOAD_LARGE	3	/* more than central_max or count_max, or than this machine can hold */
#define UNZIP_LOAD_MEMORY	4
#define UNZIP_LOAD_READ		5	/* the central directory cannot be read */
#define UNZIP_LOAD_DAMAGED	6
#define UNZIP_LOAD_OVERLAP	7

/* What unzip_entry_place reports. */
#define UNZIP_PLACE_OK		0
#define UNZIP_PLACE_BROKEN	1	/* the entry does not lie where the directory says; it is marked broken */
#define UNZIP_PLACE_UNREAD	2	/* its header could not be read; nothing changed */

/* What unzip_entry_read reports. */
#define UNZIP_READ_OK		0
#define UNZIP_READ_ENCRYPTED	1
#define UNZIP_READ_METHOD	2
#define UNZIP_READ_DATA		3
#define UNZIP_READ_SINK		4
#define UNZIP_READ_ARCHIVE	5
#define UNZIP_READ_MEMORY	6

/* The two compression methods that are read. */
#define UNZIP_METHOD_STORED	0U
#define UNZIP_METHOD_DEFLATED	8U

/* The longest name of one part of a path. */
#define UNZIP_PART_MAX		255U

/*
 * One member of an archive, as its central directory record says.
 *
 * raw and unicode point into the archive's copy of the central directory.
 * name is the converted name, owned by the entry and set by unzip_names.
 * The positions and the packed length lie within the file, and so fit an
 * off_t; the expanded length is what the archive claims, kept in 64 bits
 * so that a claim past a 32-bit off_t is not cut short.  data, where the
 * bytes begin, is not known while unplaced is set.
 */
struct unzip_entry {
	const unsigned char *raw;
	size_t raw_length;
	const unsigned char *unicode;
	size_t unicode_length;
	char *name;
	unsigned int flags;
	unsigned int method;
	unsigned int host;
	uint32_t crc;
	uint32_t external;
	off_t packed;
	uint64_t size;
	off_t local;
	off_t data;
	time_t mtime;
	int broken;
	int unplaced;
	int nul;
	int directory;
};

/* Reads exactly size bytes of the archive at position; nonzero when it cannot. */
typedef int (*unzip_source)(void *context, void *buffer, size_t size, off_t position);

/*
 * One open archive: where its bytes come from, its length, how much of it may
 * be held, where the central directory starts, the copy of it and the entries
 * read from it.  Whoever calls unzip_load sets the first six; central_max is
 * the most bytes of the central directory and count_max the most entries that
 * are taken, 0 for no bound.  With later 0 each entry's local header is read
 * with the directory; with later 1 it is read when unzip_entry_place asks for
 * it, which spares a slow source one reading for every entry.
 */
struct unzip_archive {
	unzip_source source;
	void *context;
	off_t length;
	size_t central_max;
	size_t count_max;
	int later;
	off_t directory_start;
	unsigned char *central;
	size_t central_size;
	struct unzip_entry *entries;
	size_t count;
};

/* The options that change how entries are put into the destination. */
struct unzip_options {
	int overwrite;
	int junk;
	int quiet;
};

/*
 * The destination of one extraction.
 *
 * made lists the directories this run created (only those are given the
 * archive's mode and time), directories the ones whose attributes wait until
 * the end, and links the symbolic links that are made after every file.
 */
struct unzip_place {
	int root;
	mode_t mask;
	const struct unzip_options *options;
	char **made;
	size_t made_count;
	size_t made_room;
	struct unzip_attributes *directories;
	size_t directory_count;
	size_t directory_room;
	struct unzip_link *links;
	size_t link_count;
	size_t link_room;
	unsigned long sequence;
};

/* Takes the bytes of an entry as they are expanded; nonzero stops the reading. */
typedef int (*unzip_sink)(void *context, const unsigned char *bytes, size_t count);

int unzip_open(struct unzip_archive *archive, const char *path);
void unzip_close(struct unzip_archive *archive);
int unzip_load(struct unzip_archive *archive);
void unzip_unload(struct unzip_archive *archive);
int unzip_entry_place(const struct unzip_archive *archive, struct unzip_entry *entry);
int unzip_read(const struct unzip_archive *archive, void *buffer, size_t size, off_t position);

int unzip_charset_parse(const char *word, int *charset);
int unzip_names(struct unzip_archive *archive, int charset);
int unzip_name_clean(const char *name, char **clean);

int unzip_entry_read(const struct unzip_archive *archive, const struct unzip_entry *entry, unzip_sink sink, void *context);
const char *unzip_read_reason(int result);

int unzip_place_open(struct unzip_place *place, const char *directory, const struct unzip_options *options);
int unzip_place_entry(struct unzip_place *place, const struct unzip_archive *archive, const struct unzip_entry *entry, const char *path);
int unzip_place_finish(struct unzip_place *place);
void unzip_place_close(struct unzip_place *place);

int unzip_worse(int status, int other);
void unzip_print_name(FILE *stream, const char *name);
void unzip_report(const char *name, const char *reason);

#endif
