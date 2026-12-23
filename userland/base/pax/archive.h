/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The archive engine pax and tar share.
 *
 * The engine writes ustar members from the file system and reads ustar
 * and pax archives (with GNU long names) back, listing or extracting
 * them.  pax's main and tar's front end both set the variables below and
 * call the functions after them; the archive itself is archive_file.
 */

#ifndef USERLAND_BASE_PAX_ARCHIVE_H
#define USERLAND_BASE_PAX_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

/* The archive being written or read; the command opens and closes it. */
extern FILE *archive_file;

/* The exit status so far: 1 once a member could not be handled. */
extern int exit_status;

/* Whether members are named as they are handled (-v), and the stream the names go to. */
extern int verbose;
extern FILE *verbose_stream;

/*
 * What extracted members are given of what the archive holds: the mode
 * bits, the modification time, the access time and the owner, and whether
 * the set-ID bits are kept when the owner is not.
 */
extern int preserve_mode;
extern int preserve_time;
extern int preserve_access_time;
extern int preserve_owner;
extern int keep_set_id;

/* The name the engine's messages start with. */
extern const char *program_name;

/* Whether a listing shows each member at length (tar -tv). */
extern int list_long;

/* Whether regular members go to standard output instead of the file system (tar -O). */
extern int extract_to_stdout;

/* Whether a pattern also selects the member whose name it is, whatever special characters it holds (tar). */
extern int pattern_is_name;

/* Whether a directory is taken as its own entry only, without what lies under it (pax -d, tar --no-recursion). */
extern int write_no_descent;

/* How many leading components of each member's name are dropped on reading. */
extern unsigned strip_components;

/* Runs tar's command line on the engine. */
int tar_main(int argc, char **argv);

/* Archives a file, and everything under it when it is a directory, under a stored name. */
int write_tree(const char *filesystem_name, const char *stored_name);

/* Reports the name a path is stored under: without what is up to its last .. part, and its leading slashes and ./ parts. */
const char *portable_name(const char *name);

/* Ends an archive with its two zero blocks. */
int finish_archive(void);

/* Lists or extracts the members of archive_file that match the patterns; returns 0, 1 when a pattern matched none, or -1 when the archive is bad. */
int read_archive(int extract, char **patterns, int pattern_count);

/* Places a file opened for update just before the end of the archive it holds. */
int position_for_append(FILE *file);

/* Reports an operation on a path that failed, from errno, and records the failure. */
void warn_path(const char *operation, const char *path);

/* Reports names or data written to standard output that did not reach it, and records the failure. */
void check_standard_output(void);

/* The size of one block of an archive. */
#define BLOCK_SIZE 512U

/*
 * One header block of a ustar or pax archive, as it lies in the archive.
 *
 * One instance is read from or written to the archive a block at a time;
 * the numeric fields hold octal text and the strings are not always
 * terminated.
 */
struct tar_header {
	char name[100];
	char mode[8];
	char uid[8];
	char gid[8];
	char size[12];
	char mtime[12];
	char checksum[8];
	char type;
	char linkname[100];
	char magic[6];
	char version[2];
	char uname[32];
	char gname[32];
	char devmajor[8];
	char devminor[8];
	char prefix[155];
	char padding[12];
};

/*
 * One keyword and its value, as an extended header record or a -o option
 * gives them.
 *
 * Records are kept in a list in the order they were first given; giving a
 * keyword again replaces its value, as a later record does in an archive.
 * The value is terminated, and its length is kept because it may hold
 * any octet.
 */
struct keyword_record {
	char *keyword;
	char *value;
	size_t value_length;
	struct keyword_record *next;
};

/*
 * The owner fields -o replaces in every member header written.
 *
 * One instance is filled while the command line is parsed and read while
 * members are written.  A field with no "have" flag is taken from the file
 * as usual.
 */
struct owner_override {
	int any;		/* some keyword was given */
	int have_uid;
	uint64_t uid;
	int have_gid;
	uint64_t gid;
	int have_uname;
	char uname[32];
	int have_gname;
	char gname[32];
};

/* What -o invalid= says to do with a name that cannot be translated. */
enum invalid_action {
	INVALID_BYPASS,
	INVALID_BINARY,
	INVALID_RENAME,
	INVALID_UTF8,
	INVALID_WRITE
};

/*
 * What the -o options of the command line asked for.
 *
 * It is filled while the command line is parsed and is read for the rest
 * of the run.  The record lists hold what -o keyword=value (global) and
 * -o keyword:=value (forced) gave, the other members the special keywords.
 */
struct pax_options {
	struct keyword_record *global_records;
	struct keyword_record *forced_records;
	char *exthdr_name;
	char *globexthdr_name;
	int invalid_action;
	int link_data;
	int record_times;
	char *listopt;
	int pax_only_given;	/* a keyword that only the pax format has was given */
};

/*
 * A growing buffer of extended header records, ready to be the body of an
 * extended header: each record is "LENGTH keyword=value\n".
 */
struct record_buffer {
	char *data;
	size_t length;
	size_t capacity;
};

/*
 * One member of an archive as a list format sees it: its header, the
 * extended header records in effect for it, and the values the reader
 * resolved from both.
 */
struct list_member {
	const struct tar_header *header;
	const struct keyword_record *records;
	const char *name;
	const char *linkname;
	uint64_t size;
	uint64_t mode;
	uint64_t mtime;
};

/* The owner fields -o replaced, all zero when it replaced none. */
extern struct owner_override owner_override;

/* What the -o options asked for. */
extern struct pax_options pax_options;

/* Takes the argument of one -o; returns 0, or -1 after reporting why it is refused. */
int parse_pax_option(const char *argument);

/* Tells whether -o delete= removes a keyword from the records. */
int keyword_is_deleted(const char *keyword);

/* Tells whether a keyword is one of the four owner fields. */
int is_owner_keyword(const char *keyword);

/* Finds the record of a keyword in a list, or NULL. */
const struct keyword_record *find_record(const struct keyword_record *list, const char *keyword);

/* Gives a keyword a value in a list, replacing the one it had; returns 0, or -1 when memory ran out. */
int set_record(struct keyword_record **list, const char *keyword, const char *value, size_t value_length);

/* Frees a list of records and leaves it empty. */
void free_records(struct keyword_record **list);

/* Adds the record of a keyword to a buffer unless -o delete= removes it; returns 0, or -1 when memory ran out. */
int append_record(struct record_buffer *buffer, const char *keyword, const char *value, size_t value_length);

/* Frees a buffer of records and leaves it empty. */
void free_record_buffer(struct record_buffer *buffer);

/* Makes the ustar name of an extended header from the -o exthdr.name or globexthdr.name format. */
char *expand_header_name(const char *format, int global, unsigned sequence, const char *path);

/* Tells whether a name is well formed UTF-8, the encoding extended header records use. */
int name_is_translatable(const char *name);

/* Writes a member by a -o listopt format, or only checks the format when the member is NULL; returns 0, or -1 for a bad format. */
int listopt_render(const char *format, const struct list_member *member, FILE *output);

/* The size of the header of one member of a cpio archive. */
#define CPIO_HEADER_SIZE 76U

/*
 * One member of a cpio archive as the reader hands it on: the type as the
 * ustar letter, the numbers of its header, its name, and, for a link, what
 * it names.  The size is what still follows in the archive.
 */
struct cpio_member {
	char type;
	uint64_t mode;
	uint64_t uid;
	uint64_t gid;
	uint64_t mtime;
	uint64_t size;
	char *name;
	char *linkname;
};

/* Writes bytes to a stream, counting what goes to the archive; returns 0, or -1. */
int write_all(FILE *file, const void *buffer, size_t length);

/* Reads exactly length bytes; returns 1, 0 at the end of the file, or -1 on error. */
int read_all(FILE *file, void *buffer, size_t length);

/* Copies length bytes from one stream to another; returns 0, or -1. */
int copy_stream(FILE *input, FILE *output, uint64_t length);

/* Writes the length bytes a file has to the archive, zeros for what cannot be read; returns 0, or -1. */
int copy_file_contents(FILE *input, const char *name, uint64_t length);

/* Tells whether 76 bytes are the header of a cpio archive's member. */
int cpio_header_is_valid(const unsigned char *bytes);

/* Forgets what the archive last read or written held. */
void cpio_reset(void);

/* Writes one member of a cpio archive; returns 0, 1 when the file is left out, or -1 when the archive cannot be written. */
int cpio_write_member(const char *name, const struct stat *status, char type, const char *link_target, FILE *input, uint64_t size);

/* Writes the member that ends a cpio archive; returns 0, or -1. */
int cpio_write_trailer(void);

/* Reads the next member of a cpio archive; returns 1, 0 at the trailer, or -1. */
int cpio_read_member(const unsigned char *header_bytes, struct cpio_member *member);

/* Places a file opened for update just before the trailer of the cpio archive it holds; returns 0, or -1. */
int cpio_position_for_append(FILE *file);

#endif
