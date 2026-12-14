/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ndbm implementation.
 *
 * The .pag format is little-endian ZDBM v1:
 *  - u8 magic[8]
 *  - u32 count
 *  - then repeated:
 *    - u32 key-size
 *    - u32 value-size
 *    - and bytes.
 *
 * The companion .dir file holds the same 8 byte magic.  It identifies the
 * format and prevents accidental use of an incompatible host DBM database.
 *
 * dbm_open follows the access and creation rules of open:
 *  - O_RDONLY opens the two files for reading.  O_WRONLY and O_RDWR open
 *    them for reading and writing, because the records are read whole.
 *  - O_CREAT creates a missing file with the given mode (the umask is
 *    applied by the kernel).  With O_EXCL both files must be new: when the
 *    second one already exists, the first one that this call created is
 *    removed again.
 *  - O_TRUNC empties .pag in place, so its inode, mode and owner stay.
 *    It is applied only after both files have been recognized as ZDBM files,
 *    so a database of another format is never damaged.
 *  - O_CLOEXEC is given to every file the database opens, including the
 *    temporary file of a later store.
 *  - O_SYNC, O_DSYNC and O_RSYNC are not passed to open.  Every store and
 *    delete ends with fsync, which already completes the write with
 *    synchronized I/O integrity.  The records are read whole by dbm_open, so
 *    O_RSYNC changes nothing for a read.
 *  - Any other flag is ignored.
 *
 * No file stays open between calls.  Each store writes the whole database to
 * <name>.pag.new, gives it the mode of <name>.pag, and renames it over
 * <name>.pag.  Because the rename makes a new inode, <name>.pag belongs to
 * the user who stored last; the owner is kept only by O_TRUNC, which works on
 * the same inode.  A user who may write <name>.pag but not its directory can
 * open the database for writing and then fail to store, because the
 * temporary file cannot be created.
 *
 * Processes are not kept apart: concurrent writers can lose each other's
 * changes, as the standard says for these functions.
 */

#include <errno.h>
#include <fcntl.h>
#include <ndbm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most records a database may hold; a larger file is refused. */
#define DBM_MAX_RECORDS 1048576U

/* The most bytes in one key or one value that a file may hold. */
#define DBM_MAX_FIELD 16777216U

/* The size of the magic that starts both files. */
#define DBM_MAGIC_SIZE 8

/* The size of the start of .pag: the magic and the record count. */
#define DBM_PAGE_HEADER_SIZE 12

/* The permission bits that a file mode carries over to the new .pag. */
#define DBM_MODE_MASK 07777U

/* The mode of the temporary file before it takes the mode of .pag. */
#define DBM_TEMPORARY_MODE 0600

/*
 * One key and its value inside an open database.
 *
 * The bytes belong to the record and are freed with it.  A record exists
 * only inside the table of one DBM.
 */
struct dbm_record {
	unsigned char *key;
	unsigned char *value;
	uint32_t key_size;
	uint32_t value_size;
};

/*
 * One open database.
 *
 * It holds every record in memory and no file descriptor; each call that
 * touches a file opens it and closes it again.  It lives from dbm_open to
 * dbm_close.
 */
struct __kern_dbm {
	char *base;
	struct dbm_record *records;
	size_t count;
	size_t capacity;
	size_t iteration;
	int writable;
	int cloexec;
	int error;
};

/*
 * The magic at the start of .pag and of .dir.
 *
 * It is read-only and lives as long as the program.
 */
static const unsigned char magic[DBM_MAGIC_SIZE] = { 'Z', 'D', 'B', 'M', 1, 0, 0, 0 };

static void put32(unsigned char out[4], uint32_t value);
static uint32_t get32(const unsigned char in[4]);
static char *suffix_name(const char *base, const char *suffix);
static int find_record(DBM *database, datum key);
static int write_all(int fd, const unsigned char *data, size_t length);
static int read_all(int fd, unsigned char *data, size_t length);
static int write_records(DBM *database, int fd);
static int fill_page_file(DBM *database, int fd, const char *page);
static int write_page_file(DBM *database, const char *page, const char *temporary);
static int write_database(DBM *database);
static int load_records(DBM *database, int fd);
static int read_magic(int fd, int *empty);
static int open_member(const char *path, int open_flags, int flags, mode_t mode, int *created);
static int prepare_database(DBM *database, int dir_fd, int page_fd, int flags);
static int attach_files(DBM *database, const char *page, const char *directory, int flags, mode_t mode);

/*
 * Opens a database, creating or emptying it as the flags ask.
 *
 * The files are <name>.dir and <name>.pag; the second holds the records and
 * is read whole.  Returns NULL with errno set on failure.
 */
DBM *
dbm_open(
	const char *name,
	int flags,
	mode_t mode)
{
	DBM *database;
	char *page;
	char *directory;
	int status;
	int saved_errno;

	/* Refuses a missing name. */
	if (name == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Allocates the database object. */
	database = calloc(1, sizeof(*database));
	if (database == NULL)
		return NULL;

	/* Keeps the name for the later writes. */
	database->base = strdup(name);
	if (database->base == NULL) {
		free(database);
		return NULL;
	}

	/* Builds the name of the file that holds the records. */
	page = suffix_name(name, ".pag");
	if (page == NULL) {
		dbm_close(database);
		return NULL;
	}

	/* Builds the name of the marker file. */
	directory = suffix_name(name, ".dir");
	if (directory == NULL) {
		free(page);
		dbm_close(database);
		return NULL;
	}

	/* Opens, creates and reads the two files. */
	status = attach_files(database, page, directory, flags, mode);
	saved_errno = errno;

	/* Releases the file names; the database keeps only the base name. */
	free(page);
	free(directory);

	/* Discards the database when the files could not be attached. */
	if (status != 0) {
		dbm_close(database);
		errno = saved_errno;
		return NULL;
	}

	/* Succeeded: the caller owns the open database. */
	return database;
}

/*
 * Frees a database.
 *
 * Nothing is written, because every store and delete is already on disk.
 */
void
dbm_close(
	DBM *database)
{
	size_t index;

	/* Accepts a null database, as free does. */
	if (database == NULL)
		return;

	/* Frees the bytes of every record. */
	for (index = 0;
	     index < database->count;
	     index++) {
		free(database->records[index].key);
		free(database->records[index].value);
	}

	/* Frees the table, the name and the database itself. */
	free(database->records);
	free(database->base);
	free(database);
}

/*
 * Looks up the value stored under a key.
 *
 * The result points into the database; a missing key gives a null pointer.
 */
datum
dbm_fetch(
	DBM *database,
	datum key)
{
	datum result;
	int index;

	/* Starts with the answer for a key that is not stored. */
	result.dptr = NULL;
	result.dsize = 0;

	/* Refuses a missing database. */
	if (database == NULL) {
		errno = EINVAL;
		return result;
	}

	/* Finds the record of the key. */
	index = find_record(database, key);
	if (index < 0)
		return result;

	/* Points the result at the stored value. */
	result.dptr = (char *)database->records[index].value;
	result.dsize = (int)database->records[index].value_size;

	/* Succeeded: the value of the key. */
	return result;
}

/*
 * Stores a value under a key and writes the database to disk.
 *
 * Returns 0 when stored, 1 when the key exists and DBM_INSERT was given, and
 * -1 on failure.
 */
int
dbm_store(
	DBM *database,
	datum key,
	datum value,
	int flags)
{
	int index;
	unsigned char *new_key;
	unsigned char *new_value;
	size_t new_capacity;
	void *table;
	size_t size;
	int status;

	/* Refuses a missing or read-only database. */
	if (database == NULL || !database->writable) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses a negative size. */
	if (key.dsize < 0 || value.dsize < 0) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses a key that has bytes but no pointer. */
	if (key.dsize != 0 && key.dptr == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses a value that has bytes but no pointer. */
	if (value.dsize != 0 && value.dptr == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Finds out whether the key is already stored. */
	index = find_record(database, key);

	/* Leaves an existing record alone when only an insert was asked. */
	if (index >= 0 && flags == DBM_INSERT)
		return 1;

	/* Allocates a copy of the value; an empty value still gets one byte. */
	size = (size_t)value.dsize;
	if (size == 0)
		size = 1;

	/* Takes the memory for the copy. */
	new_value = malloc(size);
	if (new_value == NULL)
		return -1;

	/* Copies the bytes of the value. */
	if (value.dsize != 0)
		memcpy(new_value, value.dptr, (size_t)value.dsize);

	/* Adds a record for a new key. */
	if (index < 0) {
		/* Grows the table when it is full. */
		if (database->count == database->capacity) {
			new_capacity = 8;
			if (database->capacity != 0)
				new_capacity = database->capacity * 2;

			/* Takes the memory for the larger table. */
			table = reallocarray(database->records,
					     new_capacity,
					     sizeof(*database->records));
			if (table == NULL) {
				free(new_value);
				return -1;
			}

			/* Switches to the larger table. */
			database->records = table;
			database->capacity = new_capacity;
		}

		/* Allocates a copy of the key; an empty key still gets one byte. */
		size = (size_t)key.dsize;
		if (size == 0)
			size = 1;

		/* Takes the memory for the copy. */
		new_key = malloc(size);
		if (new_key == NULL) {
			free(new_value);
			return -1;
		}

		/* Copies the bytes of the key. */
		if (key.dsize != 0)
			memcpy(new_key, key.dptr, (size_t)key.dsize);

		/* Appends the record with no value yet. */
		index = (int)database->count;
		database->count++;
		database->records[index].key = new_key;
		database->records[index].key_size = (uint32_t)key.dsize;
		database->records[index].value = NULL;
	}

	/* Replaces the value of the record. */
	free(database->records[index].value);
	database->records[index].value = new_value;
	database->records[index].value_size = (uint32_t)value.dsize;

	/* Writes the whole database to disk. */
	status = write_database(database);
	if (status != 0)
		return -1;

	/* Succeeded: the record is stored and on disk. */
	return 0;
}

/*
 * Removes the record of a key and writes the database to disk.
 *
 * Returns 0 when removed, and -1 when the key is missing or on failure.
 */
int
dbm_delete(
	DBM *database,
	datum key)
{
	int index;
	size_t after;
	int status;

	/* Refuses a missing or read-only database. */
	if (database == NULL || !database->writable) {
		errno = EINVAL;
		return -1;
	}

	/* Finds the record; a missing key is not an error with an errno. */
	index = find_record(database, key);
	if (index < 0)
		return -1;

	/* Frees the bytes of the record. */
	free(database->records[index].key);
	free(database->records[index].value);

	/* Closes the gap in the table. */
	after = database->count - (size_t)index - 1;
	if (after != 0) {
		memmove(&database->records[index],
			&database->records[index + 1],
			after * sizeof(*database->records));
	}

	/* Forgets the removed record. */
	database->count--;

	/* Restarts a walk, because the positions moved. */
	database->iteration = 0;

	/* Writes the whole database to disk. */
	status = write_database(database);
	if (status != 0)
		return -1;

	/* Succeeded: the record is gone and the file is written. */
	return 0;
}

/*
 * Starts a walk over the keys and returns the first one.
 *
 * The keys come in the order in which they were stored.
 */
datum
dbm_firstkey(
	DBM *database)
{
	datum result;

	/* Restarts the walk. */
	if (database != NULL)
		database->iteration = 0;

	/* Reads the first key through the next-key step. */
	result = dbm_nextkey(database);

	/* Succeeded: the first key, or a null pointer for an empty database. */
	return result;
}

/*
 * Returns the next key of the walk.
 *
 * A null pointer in the result means that no key is left.
 */
datum
dbm_nextkey(
	DBM *database)
{
	datum result;
	struct dbm_record *record;

	/* Starts with the answer for the end of the walk. */
	result.dptr = NULL;
	result.dsize = 0;

	/* Refuses a missing database. */
	if (database == NULL)
		return result;

	/* Reports the end of the walk. */
	if (database->iteration >= database->count)
		return result;

	/* Points the result at the next key and moves the walk on. */
	record = &database->records[database->iteration];
	database->iteration++;
	result.dptr = (char *)record->key;
	result.dsize = (int)record->key_size;

	/* Succeeded: the next key. */
	return result;
}

/*
 * Reports whether a write of the database has failed.
 *
 * A missing database counts as an error.
 */
int
dbm_error(
	DBM *database)
{
	/* Reports a missing database as an error. */
	if (database == NULL)
		return 1;

	/* Reports the error that the last failed write left. */
	return database->error;
}

/*
 * Clears the error condition of a database.
 */
int
dbm_clearerr(
	DBM *database)
{
	/* Forgets a failed write. */
	if (database != NULL)
		database->error = 0;

	/* Succeeded: the call cannot fail. */
	return 0;
}

/* Stores a 32-bit value as four little-endian bytes. */
static void
put32(
	unsigned char out[4],
	uint32_t value)
{
	out[0] = (unsigned char)value;
	out[1] = (unsigned char)(value >> 8);
	out[2] = (unsigned char)(value >> 16);
	out[3] = (unsigned char)(value >> 24);
}

/* Reads a 32-bit value from four little-endian bytes. */
static uint32_t
get32(
	const unsigned char in[4])
{
	uint32_t value;

	/* Joins the four bytes, lowest first. */
	value = (uint32_t)in[0];
	value |= (uint32_t)in[1] << 8;
	value |= (uint32_t)in[2] << 16;
	value |= (uint32_t)in[3] << 24;

	/* Succeeded: the joined value. */
	return value;
}

/* Builds a new string that is the base name followed by the suffix. */
static char *
suffix_name(
	const char *base,
	const char *suffix)
{
	size_t length;
	size_t extra;
	char *name;

	/* Measures both parts. */
	length = strlen(base);
	extra = strlen(suffix);

	/* Allocates room for both parts and the terminator. */
	name = malloc(length + extra + 1);
	if (name == NULL)
		return NULL;

	/* Copies the parts one after the other. */
	memcpy(name, base, length);
	memcpy(name + length, suffix, extra + 1);

	/* Succeeded: the caller frees the name. */
	return name;
}

/* Finds the index of the record of a key, or -1 when it is not stored. */
static int
find_record(
	DBM *database,
	datum key)
{
	size_t index;
	int different;

	/* Refuses a negative size. */
	if (key.dsize < 0)
		return -1;

	/* Refuses a key that has bytes but no pointer. */
	if (key.dsize != 0 && key.dptr == NULL)
		return -1;

	/* Compares the key with every record in turn. */
	for (index = 0;
	     index < database->count;
	     index++) {
		/* Skips a record whose key has another size. */
		if (database->records[index].key_size != (uint32_t)key.dsize)
			continue;

		/* Compares the bytes; two empty keys are the same. */
		different = 0;
		if (key.dsize != 0) {
			different = memcmp(database->records[index].key,
					   key.dptr,
					   (size_t)key.dsize);
		}

		/* Answers with the record whose bytes are the same. */
		if (different == 0)
			return (int)index;
	}

	/* The key is not stored. */
	return -1;
}

/* Writes all the bytes to a file descriptor, continuing after a short write. */
static int
write_all(
	int fd,
	const unsigned char *data,
	size_t length)
{
	size_t done;
	ssize_t written;

	/* Writes until every byte is out. */
	done = 0;
	while (done < length) {
		/* Writes what is left. */
		written = write(fd, data + done, length - done);
		if (written < 0)
			return -1;

		/* Refuses a write that makes no progress. */
		if (written == 0) {
			errno = EIO;
			return -1;
		}

		/* Moves past the bytes that went out. */
		done += (size_t)written;
	}

	/* Succeeded: every byte is written. */
	return 0;
}

/*
 * Reads exactly the number of bytes from a file descriptor.
 *
 * A file that ends first fails with EIO.
 */
static int
read_all(
	int fd,
	unsigned char *data,
	size_t length)
{
	size_t done;
	ssize_t got;

	/* Reads until every byte has come. */
	done = 0;
	while (done < length) {
		/* Reads what is left. */
		got = read(fd, data + done, length - done);
		if (got < 0)
			return -1;

		/* Refuses a file that ends early. */
		if (got == 0) {
			errno = EIO;
			return -1;
		}

		/* Moves past the bytes that came. */
		done += (size_t)got;
	}

	/* Succeeded: every byte is read. */
	return 0;
}

/* Writes the magic, the count and every record of the database to a file. */
static int
write_records(
	DBM *database,
	int fd)
{
	unsigned char header[DBM_PAGE_HEADER_SIZE];
	unsigned char words[8];
	struct dbm_record *record;
	size_t index;
	int status;

	/* Writes the magic and the number of records. */
	memcpy(header, magic, DBM_MAGIC_SIZE);
	put32(header + DBM_MAGIC_SIZE, (uint32_t)database->count);
	status = write_all(fd, header, sizeof(header));
	if (status != 0)
		return -1;

	/* Writes every record: its two sizes, then the key and the value. */
	for (index = 0;
	     index < database->count;
	     index++) {
		/* Writes the two sizes. */
		record = &database->records[index];
		put32(words, record->key_size);
		put32(words + 4, record->value_size);
		status = write_all(fd, words, sizeof(words));
		if (status != 0)
			return -1;

		/* Writes the key. */
		status = write_all(fd, record->key, record->key_size);
		if (status != 0)
			return -1;

		/* Writes the value. */
		status = write_all(fd, record->value, record->value_size);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the file holds the whole database. */
	return 0;
}

/*
 * Gives the temporary file the mode of .pag, writes the database and syncs it.
 *
 * The mode is copied so that a store does not change the mode that dbm_open
 * gave the database.
 */
static int
fill_page_file(
	DBM *database,
	int fd,
	const char *page)
{
	struct stat info;
	int status;

	/* Reads the mode of the file that this one replaces. */
	status = stat(page, &info);
	if (status != 0)
		return -1;

	/* Gives the temporary file that mode. */
	status = fchmod(fd, (mode_t)(info.st_mode & DBM_MODE_MASK));
	if (status != 0)
		return -1;

	/* Writes the database. */
	status = write_records(database, fd);
	if (status != 0)
		return -1;

	/* Forces the bytes to disk before they replace the old file. */
	status = fsync(fd);
	if (status != 0)
		return -1;

	/* Succeeded: the temporary file is complete. */
	return 0;
}

/* Writes the database to the temporary file and renames it over .pag. */
static int
write_page_file(
	DBM *database,
	const char *page,
	const char *temporary)
{
	int open_flags;
	int fd;
	int status;
	int saved_errno;

	/* Chooses close-on-exec for the temporary file when the database has it. */
	open_flags = O_WRONLY | O_CREAT | O_TRUNC;
	if (database->cloexec)
		open_flags |= O_CLOEXEC;

	/* Creates the temporary file. */
	fd = open(temporary, open_flags, DBM_TEMPORARY_MODE);
	if (fd < 0)
		return -1;

	/* Fills the temporary file. */
	status = fill_page_file(database, fd, page);
	if (status != 0) {
		saved_errno = errno;
		(void)close(fd);
		errno = saved_errno;
		return -1;
	}

	/* Closes the temporary file; a failed close can lose written bytes. */
	status = close(fd);
	if (status != 0)
		return -1;

	/* Replaces .pag in one step, so a reader sees the old or the new file. */
	status = rename(temporary, page);
	if (status != 0)
		return -1;

	/* Succeeded: .pag holds the new database. */
	return 0;
}

/*
 * Writes the database to disk.
 *
 * A failure leaves the old .pag in place and records the error for
 * dbm_error.
 */
static int
write_database(
	DBM *database)
{
	char *page;
	char *temporary;
	int status;
	int saved_errno;

	/* Builds the name of the file that holds the records. */
	page = suffix_name(database->base, ".pag");
	if (page == NULL) {
		errno = ENOMEM;
		database->error = 1;
		return -1;
	}

	/* Builds the name of the temporary file. */
	temporary = suffix_name(database->base, ".pag.new");
	if (temporary == NULL) {
		free(page);
		errno = ENOMEM;
		database->error = 1;
		return -1;
	}

	/* Writes the temporary file and renames it over .pag. */
	status = write_page_file(database, page, temporary);
	if (status != 0) {
		/* Removes the unfinished temporary file and records the error. */
		saved_errno = errno;
		(void)unlink(temporary);
		database->error = 1;
		free(page);
		free(temporary);
		errno = saved_errno;
		return -1;
	}

	/* Releases the file names. */
	free(page);
	free(temporary);

	/* Succeeded: the database is on disk. */
	return 0;
}

/*
 * Reads the records of .pag after its magic into the database.
 *
 * A damaged file fails with EIO, and one with too many records with EFBIG.
 */
static int
load_records(
	DBM *database,
	int fd)
{
	unsigned char word[4];
	unsigned char words[8];
	uint32_t count;
	uint32_t index;
	struct dbm_record *record;
	size_t size;
	int status;

	/* Reads the number of records. */
	status = read_all(fd, word, sizeof(word));
	if (status != 0)
		return -1;

	/* Decodes the number of records. */
	count = get32(word);

	/* Refuses a file with too many records. */
	if (count > DBM_MAX_RECORDS) {
		errno = EFBIG;
		return -1;
	}

	/* Allocates the table of records. */
	if (count != 0) {
		database->records = calloc(count, sizeof(*database->records));
		if (database->records == NULL)
			return -1;

		/* Remembers how many slots the table has. */
		database->capacity = count;
	}

	/*
	 * Reads every record.  A record counts as soon as its slot is taken, so
	 * dbm_close frees what a failed read had already allocated.
	 */
	for (index = 0;
	     index < count;
	     index++) {
		record = &database->records[index];
		database->count++;

		/* Reads the two sizes of the record. */
		status = read_all(fd, words, sizeof(words));
		if (status != 0) {
			errno = EIO;
			return -1;
		}

		/* Decodes the two sizes. */
		record->key_size = get32(words);
		record->value_size = get32(words + 4);

		/* Refuses a size that no store could have written. */
		if (record->key_size > DBM_MAX_FIELD ||
		    record->value_size > DBM_MAX_FIELD) {
			errno = EIO;
			return -1;
		}

		/* Allocates the key; an empty key still gets one byte. */
		size = record->key_size;
		if (size == 0)
			size = 1;

		/* Takes the memory for the key. */
		record->key = malloc(size);
		if (record->key == NULL)
			return -1;

		/* Allocates the value; an empty value still gets one byte. */
		size = record->value_size;
		if (size == 0)
			size = 1;

		/* Takes the memory for the value. */
		record->value = malloc(size);
		if (record->value == NULL)
			return -1;

		/* Reads the key. */
		status = read_all(fd, record->key, record->key_size);
		if (status != 0) {
			errno = EIO;
			return -1;
		}

		/* Reads the value. */
		status = read_all(fd, record->value, record->value_size);
		if (status != 0) {
			errno = EIO;
			return -1;
		}
	}

	/* Succeeded: the database holds every record of the file. */
	return 0;
}

/*
 * Checks that a file is empty or starts with the magic.
 *
 * An empty file sets *empty and reads nothing.  Otherwise the magic is read,
 * so the file position is after it; a file of another format, or one shorter
 * than the magic, fails with EINVAL.
 */
static int
read_magic(
	int fd,
	int *empty)
{
	struct stat info;
	unsigned char start[DBM_MAGIC_SIZE];
	size_t done;
	ssize_t got;
	int status;
	int different;

	/* Measures the file. */
	status = fstat(fd, &info);
	if (status != 0)
		return -1;

	/* Reports an empty file; a new database starts like this. */
	*empty = 0;
	if (info.st_size == 0) {
		*empty = 1;
		return 0;
	}

	/* Reads the first bytes of the file, however many reads that takes. */
	done = 0;
	while (done < sizeof(start)) {
		got = read(fd, start + done, sizeof(start) - done);
		if (got < 0)
			return -1;

		/* Refuses a file too short to hold the magic. */
		if (got == 0) {
			errno = EINVAL;
			return -1;
		}

		/* Moves past the bytes that came. */
		done += (size_t)got;
	}

	/* Refuses a file of another format. */
	different = memcmp(start, magic, sizeof(magic));
	if (different != 0) {
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: the file is a ZDBM file. */
	return 0;
}

/*
 * Opens one file of the database as open_flags and flags ask.
 *
 * Without O_CREAT the file must exist.  With O_CREAT and O_EXCL it must not
 * exist, and this call creates it.  With O_CREAT alone an existing file is
 * opened as it is and a missing one is created; *created tells which, so a
 * later failure can remove only what this call made.
 */
static int
open_member(
	const char *path,
	int open_flags,
	int flags,
	mode_t mode,
	int *created)
{
	int fd;

	/* Starts by assuming that no file is made. */
	*created = 0;

	/* Opens a file that is not to be created. */
	if ((flags & O_CREAT) == 0) {
		fd = open(path, open_flags);
		return fd;
	}

	/* Creates a file that must be new. */
	if ((flags & O_EXCL) != 0) {
		fd = open(path, open_flags | O_CREAT | O_EXCL, mode);
		if (fd >= 0)
			*created = 1;

		/* Reports the descriptor, or the failure that open left in errno. */
		return fd;
	}

	/* Opens an existing file as it is. */
	fd = open(path, open_flags);
	if (fd >= 0)
		return fd;

	/* Fails for any reason other than a missing file. */
	if (errno != ENOENT)
		return -1;

	/* Creates the missing file; O_EXCL tells which call made it. */
	fd = open(path, open_flags | O_CREAT | O_EXCL, mode);
	if (fd >= 0) {
		*created = 1;
		return fd;
	}

	/* Fails for any reason other than another process making it first. */
	if (errno != EEXIST)
		return -1;

	/* Opens the file that another process made in the meantime. */
	fd = open(path, open_flags);
	return fd;
}

/*
 * Checks the two open files, starts a new database in them and reads it.
 *
 * Both files are checked before anything is changed, so a database of another
 * format is never emptied or written to.
 */
static int
prepare_database(
	DBM *database,
	int dir_fd,
	int page_fd,
	int flags)
{
	int dir_empty;
	int page_empty;
	int status;
	off_t position;

	/* Checks that .dir is empty or starts with the magic. */
	status = read_magic(dir_fd, &dir_empty);
	if (status != 0)
		return -1;

	/* Checks that .pag is empty or starts with the magic. */
	status = read_magic(page_fd, &page_empty);
	if (status != 0)
		return -1;

	/* Writes only when the database is writable. */
	if (database->writable) {
		/* Marks an empty .dir. */
		if (dir_empty) {
			status = write_all(dir_fd, magic, sizeof(magic));
			if (status != 0)
				return -1;
		}

		/*
		 * Empties .pag in place, so that its inode, mode and owner stay.
		 * The file position is after the magic that was read, so it goes
		 * back to the start for the new header.
		 */
		if ((flags & O_TRUNC) != 0 && !page_empty) {
			status = ftruncate(page_fd, 0);
			if (status != 0)
				return -1;

			/* Goes back to the start of the file. */
			position = lseek(page_fd, 0, SEEK_SET);
			if (position != 0)
				return -1;

			/* Treats the file as new from here on. */
			page_empty = 1;
		}

		/* Starts an empty .pag with the magic and a count of 0. */
		if (page_empty) {
			status = write_records(database, page_fd);
			if (status != 0)
				return -1;

			/* Succeeded: the new database has no records to read. */
			return 0;
		}
	}

	/* Takes an empty read-only .pag as an empty database. */
	if (page_empty)
		return 0;

	/* Reads the records of the file. */
	status = load_records(database, page_fd);
	if (status != 0)
		return -1;

	/* Succeeded: the database holds the records of the files. */
	return 0;
}

/*
 * Opens the two files of a database and reads its records.
 *
 * Files that this call created are removed again when it fails, so a failed
 * dbm_open leaves nothing behind.
 */
static int
attach_files(
	DBM *database,
	const char *page,
	const char *directory,
	int flags,
	mode_t mode)
{
	int access_mode;
	int open_flags;
	int dir_fd;
	int page_fd;
	int dir_created;
	int page_created;
	int status;
	int saved_errno;

	/* Refuses an access mode that open does not have. */
	access_mode = flags & O_ACCMODE;
	if (access_mode == O_ACCMODE) {
		errno = EINVAL;
		return -1;
	}

	/*
	 * Opens the files for reading and writing when the database may be
	 * written, because the standard says O_WRONLY opens them for both.
	 * Only O_CLOEXEC is passed on from the other flags.
	 */
	database->writable = 0;
	open_flags = O_RDONLY;
	if (access_mode != O_RDONLY) {
		database->writable = 1;
		open_flags = O_RDWR;
	}

	/* Passes close-on-exec to every file and remembers it for the writes. */
	if ((flags & O_CLOEXEC) != 0) {
		database->cloexec = 1;
		open_flags |= O_CLOEXEC;
	}

	/* Opens .dir. */
	dir_fd = open_member(directory, open_flags, flags, mode, &dir_created);
	if (dir_fd < 0)
		return -1;

	/* Opens .pag; when it fails, takes back the .dir that this call made. */
	page_fd = open_member(page, open_flags, flags, mode, &page_created);
	if (page_fd < 0) {
		saved_errno = errno;
		(void)close(dir_fd);
		if (dir_created)
			(void)unlink(directory);

		/* Reports the failure of .pag, not of the clean up. */
		errno = saved_errno;
		return -1;
	}

	/* Checks the files, starts a new database in them and reads it. */
	status = prepare_database(database, dir_fd, page_fd, flags);
	saved_errno = errno;

	/* Closes both files; nothing stays open between calls. */
	(void)close(dir_fd);
	(void)close(page_fd);

	/* Takes back the files that this call made when it failed. */
	if (status != 0) {
		if (dir_created)
			(void)unlink(directory);

		/* Removes .pag as well when this call made it. */
		if (page_created)
			(void)unlink(page);

		/* Reports the failure of the preparation, not of the clean up. */
		errno = saved_errno;
		return -1;
	}

	/* Succeeded: the database is read and the files are closed. */
	return 0;
}
