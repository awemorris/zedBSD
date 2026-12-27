/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "src/libc/locale-db.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOCALE_CACHE_COUNT 16U

struct zed_locale_record {
	char name[64];
	unsigned char *data;
	size_t size;
	const char *values[KERN_LOCALE_KEY_COUNT];
	const unsigned char *blobs[KERN_LOCALE_BLOB_LIMIT -
				   KERN_LOCALE_BLOB_FIRST];
	uint32_t blob_sizes[KERN_LOCALE_BLOB_LIMIT - KERN_LOCALE_BLOB_FIRST];
	unsigned utf8;
	unsigned used;
	unsigned ctype_state;
	unsigned collate_state;
	uint32_t collate_max;
};

/*
 * Set when a loaded record carries character class tables and never cleared.
 *
 * The ctype functions read it to know that a locale may have tables at all;
 * until then they answer from their fixed rules at no cost.
 */
unsigned zed_locale_ctype_tables;

static struct zed_locale_record locale_cache[LOCALE_CACHE_COUNT];
static volatile uint32_t locale_cache_lock;

static const int key_categories[KERN_LOCALE_KEY_COUNT] = {
    [KERN_LOCALE_KEY_INVALID] = -1,
#define KERN_LOCALE_CATEGORY(name, category, keyword, c_value, utf8_value)   \
	[KERN_LOCALE_KEY_##name] = category,
    KERN_LOCALE_KEYS(KERN_LOCALE_CATEGORY)
#undef KERN_LOCALE_CATEGORY
};

static const char *const c_values[KERN_LOCALE_KEY_COUNT] = {
    [KERN_LOCALE_KEY_INVALID] = "",
#define KERN_LOCALE_C_VALUE(name, category, keyword, c_value, utf8_value)    \
	[KERN_LOCALE_KEY_##name] = c_value,
    KERN_LOCALE_KEYS(KERN_LOCALE_C_VALUE)
#undef KERN_LOCALE_C_VALUE
};

static const char *const utf8_values[KERN_LOCALE_KEY_COUNT] = {
    [KERN_LOCALE_KEY_INVALID] = "",
#define KERN_LOCALE_UTF8_VALUE(name, category, keyword, c_value, utf8_value) \
	[KERN_LOCALE_KEY_##name] = utf8_value,
    KERN_LOCALE_KEYS(KERN_LOCALE_UTF8_VALUE)
#undef KERN_LOCALE_UTF8_VALUE
};

static struct zed_locale_record locale_c = {
    .name = "C",
};
static struct zed_locale_record locale_utf8 = {
    .name = "C.UTF-8",
    .utf8 = 1,
};

static size_t utf8_codeset_length(const char *text);
static int name_is_utf8_language(const char *name);
static struct zed_locale_record *record_keep(struct zed_locale_record *loaded);

static void
cache_lock(void)
{
	while (__atomic_exchange_n(&locale_cache_lock, 1U, __ATOMIC_ACQUIRE) !=
	       0)
		;
}

static void
cache_unlock(void)
{
	__atomic_store_n(&locale_cache_lock, 0U, __ATOMIC_RELEASE);
}

int
zed_locale_key_category(enum kern_locale_key key)
{
	return key > KERN_LOCALE_KEY_INVALID && key < KERN_LOCALE_KEY_COUNT
		   ? key_categories[key]
		   : -1;
}

const char *
zed_locale_record_name(const struct zed_locale_record *record)
{
	return record->name;
}

const char *
zed_locale_record_value(const struct zed_locale_record *record,
			enum kern_locale_key key)
{
	if (key <= KERN_LOCALE_KEY_INVALID || key >= KERN_LOCALE_KEY_COUNT)
		return "";
	if (record->values[key] != NULL)
		return record->values[key];
	return record->utf8 ? utf8_values[key] : c_values[key];
}

unsigned
zed_locale_record_utf8(const struct zed_locale_record *record)
{
	return record->utf8;
}

/* Returns what the reader of the class tables found out about a record. */
unsigned
zed_locale_record_ctype_state(const struct zed_locale_record *record)
{
	return __atomic_load_n(&record->ctype_state, __ATOMIC_ACQUIRE);
}

/* Keeps what the reader of the class tables found out about a record. */
void
zed_locale_record_set_ctype_state(struct zed_locale_record *record,
				  unsigned state)
{
	__atomic_store_n(&record->ctype_state, state, __ATOMIC_RELEASE);
}

/*
 * Returns what the reader of the collation tables found out about a record,
 * and the largest weight of the tables when they are well formed.
 */
unsigned
zed_locale_record_collate_state(const struct zed_locale_record *record,
				uint32_t *maximum)
{
	unsigned state;

	state = __atomic_load_n(&record->collate_state, __ATOMIC_ACQUIRE);
	*maximum = __atomic_load_n(&record->collate_max, __ATOMIC_RELAXED);
	return state;
}

/* Keeps what the reader of the collation tables found out about a record. */
void
zed_locale_record_set_collate_state(struct zed_locale_record *record,
				    unsigned state, uint32_t maximum)
{
	__atomic_store_n(&record->collate_max, maximum, __ATOMIC_RELAXED);
	__atomic_store_n(&record->collate_state, state, __ATOMIC_RELEASE);
}

/*
 * Returns a binary table of the record and its size in bytes, or NULL when
 * the record holds no such table.  Only the size and the 4-byte alignment of
 * the words are checked here; the reader of a table checks its shape.
 */
const unsigned char *
zed_locale_record_blob(const struct zed_locale_record *record,
		       enum kern_locale_blob blob, uint32_t *size)
{
	unsigned index;

	if (size != NULL)
		*size = 0;
	if (blob < KERN_LOCALE_BLOB_FIRST || blob >= KERN_LOCALE_BLOB_LIMIT)
		return NULL;
	index = (unsigned)blob - (unsigned)KERN_LOCALE_BLOB_FIRST;
	if (record->blobs[index] == NULL)
		return NULL;
	if (size != NULL)
		*size = record->blob_sizes[index];
	return record->blobs[index];
}

/* Returns the category a binary table belongs to, or -1 for a bad key. */
static int
blob_category(uint32_t key)
{
	if (key >= KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES &&
	    key <= KERN_LOCALE_BLOB_CTYPE_TOLOWER)
		return LC_CTYPE;
	if (key >= KERN_LOCALE_BLOB_COLLATE_HEADER &&
	    key <= KERN_LOCALE_BLOB_COLLATE_ELEMENTS)
		return LC_COLLATE;
	return -1;
}

static int
range_valid(size_t size, uint32_t offset, uint32_t length)
{
	return offset <= size && length <= size - offset;
}

static int
record_validate(struct zed_locale_record *record)
{
	const unsigned char *data = record->data;
	uint32_t count;
	uint32_t entries;
	uint32_t strings;
	uint32_t index;
	uint32_t previous = 0;
	uint32_t version;

	if (record->size < KERN_LOCALE_HEADER_SIZE ||
	    memcmp(data, KERN_LOCALE_MAGIC, KERN_LOCALE_MAGIC_SIZE) != 0)
		return 0;
	version = kern_locale_get32(data + 8U);
	if (version < KERN_LOCALE_VERSION_MIN || version > KERN_LOCALE_VERSION ||
	    kern_locale_get32(data + 12U) != KERN_LOCALE_HEADER_SIZE)
		return 0;
	count = kern_locale_get32(data + 16U);
	entries = kern_locale_get32(data + 20U);
	strings = kern_locale_get32(data + 24U);
	if (count > UINT32_MAX / KERN_LOCALE_ENTRY_SIZE ||
	    !range_valid(record->size, entries,
			 count * KERN_LOCALE_ENTRY_SIZE) ||
	    strings < entries + count * KERN_LOCALE_ENTRY_SIZE ||
	    strings > record->size)
		return 0;
	for (index = 0; index < count; index++) {
		const unsigned char *entry =
		    data + entries + index * KERN_LOCALE_ENTRY_SIZE;
		uint32_t key = kern_locale_get32(entry);
		uint32_t category = kern_locale_get32(entry + 4U);
		uint32_t offset = kern_locale_get32(entry + 8U);
		uint32_t length = kern_locale_get32(entry + 12U);

		if (key <= previous)
			return 0;
		if (key >= KERN_LOCALE_BLOB_FIRST) {
			/* A binary table: only a version 2 record has them. */
			if (version < 2U || key >= KERN_LOCALE_BLOB_LIMIT ||
			    category != (uint32_t)blob_category(key) ||
			    length % 4U != 0 || offset < strings ||
			    !range_valid(record->size, offset, length))
				return 0;
			record->blobs[key - KERN_LOCALE_BLOB_FIRST] =
			    data + offset;
			record->blob_sizes[key - KERN_LOCALE_BLOB_FIRST] =
			    length;
			previous = key;
			continue;
		}
		if (key >= KERN_LOCALE_KEY_COUNT ||
		    category != (uint32_t)key_categories[key] ||
		    offset < strings || length == UINT32_MAX ||
		    !range_valid(record->size, offset, length + 1U) ||
		    data[offset + length] != '\0' ||
		    memchr(data + offset, '\0', length) != NULL)
			return 0;
		record->values[key] = (const char *)data + offset;
		previous = key;
	}
	if (strcmp(zed_locale_record_value(record, KERN_LOCALE_KEY_CODESET),
		   "UTF-8") == 0)
		record->utf8 = 1;
	else if (strcmp(
		     zed_locale_record_value(record, KERN_LOCALE_KEY_CODESET),
		     "US-ASCII") != 0)
		return 0;
	return 1;
}

static int
path_copy(char *path, size_t capacity, const char *directory, const char *name)
{
	int length = snprintf(path, capacity, "%s/%s", directory, name);

	return length >= 0 && (size_t)length < capacity;
}

static int
path_copy_record(char *path, size_t capacity, const char *directory,
		 const char *name)
{
	int length = snprintf(path, capacity, "%s/%s/locale.zloc", directory,
			      name);

	return length >= 0 && (size_t)length < capacity;
}

/* Tells whether path names a readable regular file (not a directory). */
static int
path_is_readable_file(const char *path)
{
	struct stat status;

	if (stat(path, &status) != 0 || !S_ISREG(status.st_mode))
		return 0;
	return access(path, R_OK) == 0;
}

static int
locale_path(char path[PATH_MAX + 1U], const char *name)
{
	const char *locations;
	const char *begin;

	if (strchr(name, '/') != NULL) {
		if (strlen(name) > PATH_MAX)
			return 0;
		(void)strcpy(path, name);
		return 1;
	}
	locations = secure_getenv("LOCPATH");
	if (locations != NULL) {
		begin = locations;
		for (;;) {
			const char *end = strchr(begin, ':');
			size_t length =
			    end != NULL ? (size_t)(end - begin) : strlen(begin);
			char directory[PATH_MAX + 1U];

			if (length <= PATH_MAX) {
				if (length == 0)
					(void)strcpy(directory, ".");
				else {
					memcpy(directory, begin, length);
					directory[length] = '\0';
				}

				/*
				 * The same layout as the default: the
				 * directory holds one directory for each
				 * locale, and that holds locale.zloc.
				 */
				if (path_copy_record(path, PATH_MAX + 1U,
						     directory, name) &&
				    path_is_readable_file(path))
					return 1;

				/*
				 * The older layout: the directory holds the
				 * compiled file itself, named for the locale.
				 */
				if (path_copy(path, PATH_MAX + 1U, directory,
					      name) &&
				    path_is_readable_file(path))
					return 1;
			}
			if (end == NULL)
				break;
			begin = end + 1;
		}
	}
	{
		int length = snprintf(path, PATH_MAX + 1U,
				      "/usr/share/locale/%s/locale.zloc", name);

		return length >= 0 && (size_t)length <= PATH_MAX;
	}
}

static struct zed_locale_record *
record_find_locked(const char *name)
{
	unsigned index;

	for (index = 0; index < LOCALE_CACHE_COUNT; index++)
		if (locale_cache[index].used &&
		    strcmp(locale_cache[index].name, name) == 0)
			return &locale_cache[index];
	return NULL;
}

/*
 * Returns how many characters at the start of a text spell the UTF-8 codeset
 * (utf8 in any case, with or without a hyphen before the 8), or 0.
 */
static size_t
utf8_codeset_length(
	const char *text)
{
	/* Refuses anything but the letters U, T and F first, in either case. */
	if (text[0] != 'U' && text[0] != 'u')
		return 0;
	if (text[1] != 'T' && text[1] != 't')
		return 0;
	if (text[2] != 'F' && text[2] != 'f')
		return 0;

	/* The 8 follows, with or without a hyphen. */
	if (text[3] == '8')
		return 4;
	if (text[3] == '-' && text[4] == '8')
		return 5;

	/* Anything else is another codeset. */
	return 0;
}

/*
 * Tells whether a name spells the built-in C.UTF-8 locale: "C." and then a
 * codeset that spells UTF-8, and nothing after it.
 */
int
zed_locale_name_is_c_utf8(
	const char *name)
{
	size_t length;

	/* Takes "C." in these letters only. */
	if (name[0] != 'C' || name[1] != '.')
		return 0;

	/* The codeset must spell UTF-8 to the end of the name. */
	length = utf8_codeset_length(name + 2);
	if (length == 0 || name[2 + length] != '\0')
		return 0;

	/* Succeeded: the name is C.UTF-8. */
	return 1;
}

/*
 * Tells whether name is a locale name that is taken as a UTF-8 locale with no
 * record of its own: a language of two or three small letters, then
 * optionally _ and a territory of two capital letters, . and a codeset that
 * spells UTF-8, and @ and a modifier of small letters and digits.  A name
 * without a codeset is taken as UTF-8, a choice XBD 8.2 leaves to the
 * implementation.
 */
static int
name_is_utf8_language(
	const char *name)
{
	size_t length;

	/* Takes the language. */
	length = 0;
	while (name[length] >= 'a' && name[length] <= 'z')
		length++;
	if (length < 2 || length > 3)
		return 0;
	name += length;

	/* Takes the territory. */
	if (name[0] == '_') {
		if (name[1] < 'A' || name[1] > 'Z')
			return 0;
		if (name[2] < 'A' || name[2] > 'Z')
			return 0;
		name += 3;
	}

	/* Takes the codeset, which must be UTF-8. */
	if (name[0] == '.') {
		length = utf8_codeset_length(name + 1);
		if (length == 0)
			return 0;
		name += length + 1;
	}

	/* Takes the modifier. */
	if (name[0] == '@') {
		length = 1;
		while ((name[length] >= 'a' && name[length] <= 'z') ||
		       (name[length] >= '0' && name[length] <= '9'))
			length++;
		if (length == 1)
			return 0;
		name += length;
	}

	/* Refuses anything after the parts. */
	if (name[0] != '\0')
		return 0;

	/* Succeeded: the name has the form. */
	return 1;
}

/*
 * Puts a loaded record in the cache and returns the cached record of its
 * name.  The cache takes over the data of loaded; it is freed when another
 * load of the name came first or when the cache is full, which returns NULL
 * with ENOMEM.
 */
static struct zed_locale_record *
record_keep(
	struct zed_locale_record *loaded)
{
	struct zed_locale_record *record;
	unsigned index;

	/* Takes a free entry unless the name is cached already. */
	cache_lock();

	record = record_find_locked(loaded->name);
	if (record == NULL) {
		for (index = 0; index < LOCALE_CACHE_COUNT; index++) {
			if (!locale_cache[index].used) {
				record = &locale_cache[index];
				*record = *loaded;
				record->used = 1;
				break;
			}
		}
	}

	cache_unlock();

	/* The data of a record that was not kept is freed. */
	if (record != NULL && record->data != loaded->data)
		free(loaded->data);
	if (record == NULL) {
		free(loaded->data);
		errno = ENOMEM;
	}

	/* Succeeded, or NULL for a full cache: the cached record. */
	return record;
}

struct zed_locale_record *
zed_locale_record_load(const char *name)
{
	struct zed_locale_record loaded;
	struct zed_locale_record *record;
	struct stat status;
	char path[PATH_MAX + 1U];
	off_t end;
	size_t done = 0;
	int descriptor;
	int known;

	if (name == NULL)
		return NULL;
	if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0)
		return &locale_c;
	if (zed_locale_name_is_c_utf8(name) || strcmp(name, "UTF-8") == 0)
		return &locale_utf8;
	/*
	 * A program that runs with the privilege of another user (AT_SECURE)
	 * does not read a record from a path its caller or its environment
	 * names: the name is a path when it holds a '/', and LOCPATH is not read
	 * (locale_path).  This is the one place all of setlocale, newlocale and
	 * the names of the environment come to, and it is before the cache so
	 * that a record the program loaded earlier by a path is not given out.
	 */
	if (strchr(name, '/') != NULL && issetugid() != 0) {
		errno = ENOENT;
		return NULL;
	}
	if (strlen(name) >= sizeof(loaded.name) || !locale_path(path, name)) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	cache_lock();
	record = record_find_locked(name);
	cache_unlock();
	if (record != NULL)
		return record;
	/* O_NONBLOCK and O_NOCTTY so that opening a FIFO or a terminal does not wait. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
				    O_NOCTTY);
	if (descriptor < 0) {
		/* Only a record that is not there may be replaced by the name. */
		if (errno != ENOENT)
			return NULL;
		known = name_is_utf8_language(name);
		if (!known)
			return NULL;

		/*
		 * A usual locale name is a UTF-8 locale whose other values are
		 * those of the C locale.  It gets a record of its own, so the
		 * locale keeps the name it was asked for.
		 */
		memset(&loaded, 0, sizeof(loaded));
		(void)strcpy(loaded.name, name);
		loaded.utf8 = 1;
		record = record_keep(&loaded);
		return record;
	}
	memset(&loaded, 0, sizeof(loaded));
	if (fstat(descriptor, &status) != 0 || !S_ISREG(status.st_mode))
		goto invalid;
	(void)strcpy(loaded.name, name);
	end = lseek(descriptor, 0, SEEK_END);
	if (end < 0 || (uint64_t)end > UINT32_MAX ||
	    lseek(descriptor, 0, SEEK_SET) != 0)
		goto invalid;
	loaded.size = (size_t)end;
	loaded.data = malloc(loaded.size != 0 ? loaded.size : 1U);
	if (loaded.data == NULL)
		goto failed;
	while (done < loaded.size) {
		ssize_t count =
		    read(descriptor, loaded.data + done, loaded.size - done);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			goto invalid;
		done += (size_t)count;
	}
	if (close(descriptor) != 0) {
		descriptor = -1;
		goto failed;
	}
	descriptor = -1;
	if (!record_validate(&loaded))
		goto invalid;
	if (loaded.blobs[KERN_LOCALE_BLOB_CTYPE_CLASSES -
			 KERN_LOCALE_BLOB_FIRST] != NULL)
		__atomic_store_n(&zed_locale_ctype_tables, 1U,
				 __ATOMIC_RELEASE);
	record = record_keep(&loaded);
	return record;

invalid:
	errno = EINVAL;
failed:
	if (descriptor >= 0)
		(void)close(descriptor);
	free(loaded.data);
	return NULL;
}

void __locale_db_fork_lock(void);
void __locale_db_fork_unlock(void);

/*
 * Acquires the locale database cache spin lock before fork().
 */
void
__locale_db_fork_lock(
	void)
{
	/* Holds locale_cache_lock across fork() so the child sees a consistent cache. */
	cache_lock();
}

/*
 * Releases the locale database cache spin lock after fork().
 */
void
__locale_db_fork_unlock(
	void)
{
	/* Gives locale_cache_lock back in both parent and child. */
	cache_unlock();
}
