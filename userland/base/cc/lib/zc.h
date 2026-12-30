/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared base of the C compiler tools: diagnostics, checked
 * allocation, arenas, growable buffers and arrays, string tables, interning,
 * and file and path helpers.
 *
 * Conventions every part of the tools follows:
 * - an error in the user's input (source, assembly, object) is reported
 *   through a struct zc_diag, and the function returns its failure mark;
 * - running out of memory is reported by the zc_x* functions, which exit(2),
 *   so no caller handles it;
 * - a broken internal invariant calls zc_internal_error, which aborts;
 * - what is "in an arena" is freed all at once by zc_arena_free.
 */

#ifndef ZCC_LIB_ZC_H
#define ZCC_LIB_ZC_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The version of the tools: cc, cpp, as and ld are one set and share it. */
#define ZC_VERSION_MAJOR	0
#define ZC_VERSION_MINOR	1

/* The digits of a version number as a string literal. */
#define ZC_DIGITS_OF(number)	#number
#define ZC_DIGITS(number)	ZC_DIGITS_OF(number)

/* The version as --version prints it. */
#define ZC_VERSION	ZC_DIGITS(ZC_VERSION_MAJOR) "." ZC_DIGITS(ZC_VERSION_MINOR)

/*
 * Diagnostics
 */

/*
 * A position in a source: the file, line and column a message points at.
 */
struct zc_loc {
	const char *file;		/* interned path, or NULL for a command-line origin */
	unsigned long line;		/* 1-based; 0 when unknown */
	unsigned long column;		/* 1-based; 0 when unknown */
};

/*
 * The diagnostic sink of one tool run: where messages go, how many errors
 * and warnings were written, and the -Werror and -w switches.  The driver
 * turns error_count into the exit status.
 */
struct zc_diag {
	const char *program;		/* name printed when no location is known */
	FILE *stream;			/* where messages go; stderr by default */
	unsigned long error_count;
	unsigned long warning_count;
	int warnings_are_errors;	/* -Werror */
	int warnings_suppressed;	/* -w */
	int notes_dropped;		/* the last message was a suppressed warning, so the notes that add to it are dropped too */
	int muted;			/* count errors and warnings but write nothing (a trial pass of the assembler) */
};

/*
 * Initializes a diagnostic sink.
 *
 * program must outlive diag; stream NULL means stderr.  The counts and the
 * switches (muted included) start at 0.  The program name is also remembered for messages
 * written where no sink is at hand (zc_diag_program).
 */
void zc_diag_init(struct zc_diag *diag, const char *program, FILE *stream);

/*
 * Writes one error message and counts it.
 *
 * The line is "file:line:column: error: message", dropping the column when
 * it is 0, the line and column when the line is 0, and using the program
 * name when loc or loc->file is NULL.  format does not end in a newline;
 * the function adds it.  A muted sink counts the error and writes nothing.
 */
void zc_error(struct zc_diag *diag, const struct zc_loc *loc, const char *format, ...);

/*
 * Writes one warning message and counts it.
 *
 * Nothing is written or counted under -w; under -Werror the message says
 * "error" and counts as an error.  The line has the form of zc_error.  A
 * muted sink counts the warning and writes nothing.
 */
void zc_warning(struct zc_diag *diag, const struct zc_loc *loc, const char *format, ...);

/*
 * Writes one note that adds to the message just written; not counted.  A
 * muted sink writes nothing, and neither does a note after a suppressed
 * warning.
 */
void zc_note(struct zc_diag *diag, const struct zc_loc *loc, const char *format, ...);

/*
 * Reports a broken internal invariant and aborts.
 *
 * Writes "<program>: internal error: <file>:<line>: <message>" to stderr,
 * flushes it and calls abort().  It never returns.
 */
void zc_internal_error(const char *file, int line, const char *message);

/*
 * Returns the program name of the most recent zc_diag_init, or "cc" when
 * there was none, for messages written with no sink at hand.
 */
const char *zc_diag_program(void);

/* The body of a function not written yet: stops at once if reached. */
#define ZC_STUB() zc_internal_error(__FILE__, __LINE__, "not implemented")

/* Marks a parameter the body does not read. */
#define ZC_UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Marks a static function whose body is not written yet.  An unwritten
 * static function has no caller, and the compilers would warn about it; the
 * mark is removed when the body is written.
 */
#if defined(__GNUC__)
#define ZC_STUB_STATIC __attribute__((__unused__))
#else
#define ZC_STUB_STATIC
#endif

/* Number of elements of a C array. */
#define ZC_COUNTOF(array) (sizeof(array) / sizeof((array)[0]))

/*
 * Allocation
 */

/*
 * Allocates size bytes, or exits.
 *
 * A size of 0 allocates one byte, so that a NULL from malloc(0) is never
 * taken for a failure.  On exhaustion it prints "<program>: out of memory"
 * and calls exit(2).  The contents are undefined; the caller frees them.
 */
void *zc_xmalloc(size_t size);

/*
 * Allocates count * size zero-filled bytes, or exits.
 *
 * An overflowing product exits as exhaustion does.
 */
void *zc_xcalloc(size_t count, size_t size);

/*
 * Resizes old to count * size bytes, or exits.
 *
 * old may be NULL.  The product is checked for overflow; a new size of 0
 * keeps one byte.
 */
void *zc_xrealloc(void *old, size_t count, size_t size);

/*
 * Returns a malloc'd copy of the NUL-terminated text (not NULL), or exits.
 */
char *zc_xstrdup(const char *text);

/*
 * Returns a malloc'd copy of the first length bytes of text plus a NUL.
 *
 * NUL bytes inside the range are copied as they are; text must have length
 * readable bytes.
 */
char *zc_xstrndup(const char *text, size_t length);

/*
 * Rounds value up to a multiple of align.
 *
 * align is a power of two (0 is an internal error).  Returns 0 when the
 * rounding would overflow, which the caller reports.
 */
uint64_t zc_align_up(uint64_t value, uint64_t align);

/*
 * Tells whether value is a power of two (0 is not): 1 or 0.
 */
int zc_is_power_of_two(uint64_t value);

struct zc_arena_chunk;

/*
 * A region allocator: many small zero-filled allocations that live until
 * the whole arena is freed, typically one translation unit's worth.
 */
struct zc_arena {
	struct zc_arena_chunk *chunks;	/* newest first */
	size_t chunk_size;		/* default size of a new chunk */
};

/*
 * Initializes an empty arena.
 *
 * chunk_size 0 means 65536.  No chunk is allocated until the first
 * allocation.
 */
void zc_arena_init(struct zc_arena *arena, size_t chunk_size);

/*
 * Allocates size zero-filled bytes aligned to align from the arena.
 *
 * align is a power of two from 1 to 16 (others are an internal error).  A
 * size of 0 still returns a distinct non-NULL pointer.  A request larger
 * than the chunk size gets a chunk of its own.
 */
void *zc_arena_alloc(struct zc_arena *arena, size_t size, size_t align);

/*
 * Copies length bytes of text and a NUL into the arena.
 */
char *zc_arena_strndup(struct zc_arena *arena, const char *text, size_t length);

/*
 * Frees every chunk of the arena; it may be allocated from again.
 */
void zc_arena_free(struct zc_arena *arena);

/*
 * Growable byte buffer
 */

/*
 * A growable run of bytes: object images, assembly text, string tables.
 */
struct zc_buf {
	unsigned char *data;		/* malloc'd; NULL while empty */
	size_t length;
	size_t capacity;
};

/*
 * Initializes an empty buffer.
 */
void zc_buf_init(struct zc_buf *buf);

/*
 * Frees the buffer's bytes and makes it empty again.
 */
void zc_buf_free(struct zc_buf *buf);

/*
 * Empties the buffer and keeps its capacity.
 */
void zc_buf_reset(struct zc_buf *buf);

/*
 * Appends size bytes from data.
 *
 * size 0 does nothing (data may then be NULL).  The capacity grows to the
 * largest of 16, twice the old capacity and the new length; an overflowing
 * length exits as exhaustion does.
 */
void zc_buf_append(struct zc_buf *buf, const void *data, size_t size);

/*
 * Appends the low eight bits of byte.
 */
void zc_buf_putc(struct zc_buf *buf, int byte);

/*
 * Appends the NUL-terminated text without its NUL.
 */
void zc_buf_puts(struct zc_buf *buf, const char *text);

/*
 * Appends printf-formatted text.
 *
 * The NUL vsnprintf writes is not counted in length; data[length] is NUL
 * only right after this call.  A negative vsnprintf result is an internal
 * error.
 */
void zc_buf_printf(struct zc_buf *buf, const char *format, ...);

/*
 * Appends size zero bytes.
 */
void zc_buf_zero(struct zc_buf *buf, size_t size);

/*
 * Appends fill bytes until length is a multiple of align (a power of two).
 */
void zc_buf_align(struct zc_buf *buf, size_t align, int fill);

/*
 * Appends the low size bytes of value, least significant first.
 *
 * size is 1, 2, 4 or 8; others are an internal error.
 */
void zc_buf_put_le(struct zc_buf *buf, uint64_t value, unsigned size);

/*
 * Overwrites size bytes at offset with value, least significant first.
 *
 * offset + size must not pass length (an internal error otherwise).
 */
void zc_buf_patch_le(struct zc_buf *buf, size_t offset, uint64_t value, unsigned size);

/*
 * Reads a little-endian value of size bytes (1, 2, 4 or 8) from bytes.
 *
 * Built byte by byte, so it depends on neither the host's byte order nor
 * its alignment.
 */
uint64_t zc_get_le(const unsigned char *bytes, unsigned size);

/*
 * Writes value as size little-endian bytes (1, 2, 4 or 8) at bytes.
 */
void zc_put_le(unsigned char *bytes, uint64_t value, unsigned size);

/*
 * Reads a value of size bytes (1, 2, 4 or 8) in the given byte order from bytes.
 *
 * With big_endian 0 the result is zc_get_le's.
 */
uint64_t zc_get_endian(const unsigned char *bytes, unsigned size, int big_endian);

/*
 * Writes value as size bytes (1, 2, 4 or 8) in the given byte order at bytes.
 *
 * With big_endian 0 the bytes are zc_put_le's.
 */
void zc_put_endian(unsigned char *bytes, uint64_t value, unsigned size, int big_endian);

/*
 * Appends the low size bytes of value (1, 2, 4 or 8) in the given byte order.
 */
void zc_buf_put_endian(struct zc_buf *buf, uint64_t value, unsigned size, int big_endian);

/*
 * Overwrites size bytes (1, 2, 4 or 8) at offset with value in the given
 * byte order.
 *
 * offset + size must not pass length (an internal error otherwise).
 */
void zc_buf_patch_endian(struct zc_buf *buf, size_t offset, uint64_t value, unsigned size, int big_endian);

/*
 * Reverses the order of size bytes in place.
 */
void zc_bytes_reverse(unsigned char *bytes, size_t size);

/*
 * Tells whether the buffer holds exactly the size bytes at data: 1 or 0.
 */
int zc_buf_equal(const struct zc_buf *buf, const void *data, size_t size);

/*
 * Growable array of fixed-size items
 */

/*
 * A growable array of items of one size.  Pointers into it are invalidated
 * by the next push, so callers keep indexes.
 */
struct zc_vec {
	void *items;
	size_t count;
	size_t capacity;
	size_t item_size;
};

/*
 * Initializes an empty array of items of item_size bytes (1 or more).
 */
void zc_vec_init(struct zc_vec *vec, size_t item_size);

/*
 * Frees the items; count and capacity become 0, item_size stays.
 */
void zc_vec_free(struct zc_vec *vec);

/*
 * Appends one zero-filled item and returns it.
 *
 * The returned pointer and every earlier one may be invalidated by the next
 * push.
 */
void *zc_vec_push(struct zc_vec *vec);

/*
 * Returns the item at index; index >= count is an internal error.
 */
void *zc_vec_at(const struct zc_vec *vec, size_t index);

/*
 * Drops the items from count on; a count above the current one is an
 * internal error.  The capacity stays.
 */
void zc_vec_truncate(struct zc_vec *vec, size_t count);

/*
 * String-keyed table
 */

/*
 * One key and its value in a struct zc_hash.
 */
struct zc_hash_entry {
	const char *key;		/* not copied: the caller keeps it alive (interned or arena) */
	size_t key_length;
	void *value;
};

/*
 * A table from byte strings to non-NULL values.  Iteration is in insertion
 * order, so output built from it is deterministic.  Keys are never removed.
 */
struct zc_hash {
	struct zc_vec entries;		/* struct zc_hash_entry, insertion order */
	size_t *slots;			/* open addressing over entries; index + 1, 0 = empty */
	size_t slot_count;		/* power of two */
};

/*
 * Initializes an empty table.
 */
void zc_hash_init(struct zc_hash *hash);

/*
 * Frees the table's own memory (not the keys or the values).
 */
void zc_hash_free(struct zc_hash *hash);

/*
 * Returns the value stored for the key_length bytes at key, or NULL.
 */
void *zc_hash_get(const struct zc_hash *hash, const char *key, size_t key_length);

/*
 * Stores value (not NULL) for the key, replacing an existing value in place.
 *
 * The key bytes are not copied; the caller keeps them alive as long as the
 * table.
 */
void zc_hash_put(struct zc_hash *hash, const char *key, size_t key_length, void *value);

/*
 * Returns the number of keys in the table.
 */
size_t zc_hash_count(const struct zc_hash *hash);

/*
 * Returns the entry inserted index-th (insertion order).
 */
const struct zc_hash_entry *zc_hash_entry_at(const struct zc_hash *hash, size_t index);

/*
 * Interning
 */

/*
 * A table of unique spellings: equal spellings give the same pointer, so
 * names compare with ==.
 */
struct zc_intern {
	struct zc_hash table;
	struct zc_arena arena;
};

/*
 * Initializes an empty intern table.
 */
void zc_intern_init(struct zc_intern *intern);

/*
 * Frees the table; every pointer it returned becomes invalid.
 */
void zc_intern_free(struct zc_intern *intern);

/*
 * Returns the unique NUL-terminated copy of the length bytes at text.
 *
 * text may contain NUL bytes.  The copy lives in the intern table's arena.
 */
const char *zc_intern_text(struct zc_intern *intern, const char *text, size_t length);

/*
 * Files and paths
 */

/*
 * Appends the whole contents of the file at path to contents.
 *
 * path "-" reads the standard input.  Returns 0, or an errno value (EIO
 * when errno was 0), in which case contents is back at its old length.
 */
int zc_file_read(const char *path, struct zc_buf *contents);

/*
 * Writes size bytes to path with the given mode.
 *
 * A regular file, or a path that does not exist yet, is written atomically:
 * the bytes go to "<path>.tmp<pid>", which is renamed over path.  A path
 * that exists and is not a regular file (a device such as /dev/null, a pipe,
 * a terminal) is written in place, with no temporary file and no mode
 * change.  Path "-" writes the standard output.  Returns 0, or an errno
 * value after removing the temporary file, if one was made.
 */
int zc_file_write(const char *path, const void *data, size_t size, unsigned mode);

/*
 * Tells whether the file at path can be opened for reading: 1 or 0.
 */
int zc_file_exists(const char *path);

/*
 * Joins a directory and a name into a malloc'd path.
 *
 * An absolute name is copied as it is; a directory of "" or "." gives a
 * copy of name (no "./" prefix, so line markers do not depend on the host);
 * otherwise one '/' separates the two.
 */
char *zc_path_join(const char *directory, const char *name);

/*
 * Returns the part of path after its last '/', or path itself.
 */
const char *zc_path_basename(const char *path);

/*
 * Returns a malloc'd copy of path up to its last '/'.
 *
 * "a.c" gives ".", "/a.c" gives "/".
 */
char *zc_path_dirname(const char *path);

/*
 * Returns a malloc'd basename of path with its suffix replaced.
 *
 * "dir/a.c" with ".o" gives "a.o"; a basename without a suffix gets suffix
 * appended.  A leading '.' of the basename is not a suffix.
 */
char *zc_path_with_suffix(const char *path, const char *suffix);

/*
 * Returns the suffix of path's basename from its last '.', or "".
 *
 * A leading '.' of the basename (".profile") is not a suffix.
 */
const char *zc_path_suffix(const char *path);

#endif
