/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of the installed packages: ROOT/var/pkg/db/NAME/.
 *
 *   +META       the package's description, as the package gave it
 *   +MANIFEST   the files and links installed, with their SHA-256
 *   +DIRS       the directories the install made (the uninstall removes
 *               the ones that are empty), one path a line
 *   +SOURCE     where the package came from: ports:ORIGIN or repo:URL
 *   +DEPENDS    the names of the packages it needs, one a line
 *
 * A record is written whole into a hidden directory next to the others and
 * renamed to its name, so a reader never sees half of one, and a record is
 * removed by renaming it away first.  A record is replaced by renaming the
 * old one aside and the new one into its place.  A name beginning with a
 * dot in the database directory is such a leftover and is not a package.
 */

#include "pkg.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Where the database is, below the root. */
#define DB_DIRECTORY		"/var/pkg/db"

static int db_write_hidden(const struct pkg_conf *conf, const char *name, const struct pkg_record *record, char *hidden, size_t capacity);
static int db_write_files(const char *directory, const struct pkg_record *record);
static int db_hidden_path(const struct pkg_conf *conf, const char *name, const char *suffix, char *output, size_t capacity);
static int db_text_has_line(const char *text, const char *line);

/*
 * Gives the path of a package's record, or of a file in it.
 *
 * file is NULL for the record's directory.  A name that cannot be a
 * package's is refused with EINVAL.
 */
int
db_record_path(
	const struct pkg_conf *conf,
	const char *name,
	const char *file,
	char *output,
	size_t capacity)
{
	int length;
	int valid;

	/* The name is one plain path component. */
	valid = pkg_name_valid(name);
	if (!valid) {
		pkg_error("'%s' is not a package name", name);
		return EINVAL;
	}

	/* Joins the root, the database, the name and the file. */
	if (file == NULL)
		length = snprintf(output, capacity, "%s%s/%s", conf->root, DB_DIRECTORY, name);
	else
		length = snprintf(output, capacity, "%s%s/%s/%s", conf->root, DB_DIRECTORY, name, file);
	if (length < 0 || (size_t)length >= capacity) {
		pkg_error("%s: path too long", name);
		return ENAMETOOLONG;
	}

	/* Succeeded: the path is in the buffer. */
	return 0;
}

/*
 * Tells whether a package is installed.
 *
 * Returns 1 when its record is there and 0 when it is not (a name that
 * cannot be a package's is not installed).
 */
int
db_exists(
	const struct pkg_conf *conf,
	const char *name)
{
	char path[PKG_PATH_MAX];
	struct stat status;
	int valid;
	int error;

	/* Names the record. */
	valid = pkg_name_valid(name);
	if (!valid)
		return 0;
	error = db_record_path(conf, name, NULL, path, sizeof(path));
	if (error != 0)
		return 0;

	/* Looks for it. */
	error = lstat(path, &status);
	if (error != 0)
		return 0;
	if (!S_ISDIR(status.st_mode))
		return 0;

	/* The record is there. */
	return 1;
}

/*
 * Lists the installed packages' names in order.
 *
 * A system with no database has none installed, which is not an error.
 */
int
db_list(
	const struct pkg_conf *conf,
	struct pkg_names *names)
{
	char path[PKG_PATH_MAX];
	struct dirent *entry;
	DIR *directory;
	int valid;
	int error;

	/* Names the database directory. */
	error = pkg_join(path, sizeof(path), conf->root, DB_DIRECTORY);
	if (error != 0)
		return error;

	/* Opens it; a missing one is an empty database. */
	directory = opendir(path);
	if (directory == NULL) {
		if (errno == ENOENT)
			return 0;
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}

	/* Adds each entry that is a package's name. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* A leftover or a hidden name is not a package. */
		if (entry->d_name[0] == '.')
			continue;
		valid = pkg_name_valid(entry->d_name);
		if (!valid)
			continue;
		error = pkg_names_add(names, entry->d_name);
		if (error != 0) {
			(void)closedir(directory);
			return error;
		}
	}

	/* Closes the directory. */
	(void)closedir(directory);

	/* Puts the names in order. */
	pkg_names_sort(names);

	/* Succeeded: the names are listed. */
	return 0;
}

/*
 * Reads one file of a package's record whole.
 *
 * The text is NUL-terminated and the caller frees it.
 */
int
db_read_file(
	const struct pkg_conf *conf,
	const char *name,
	const char *file,
	char **text,
	size_t *length)
{
	char path[PKG_PATH_MAX];
	int error;

	/* Names the file. */
	error = db_record_path(conf, name, file, path, sizeof(path));
	if (error != 0)
		return error;

	/* Reads it. */
	error = pkg_read_file(path, PKG_RECORD_FILE_MAX, text, length);
	if (error != 0)
		return error;

	/* Succeeded: the file is read. */
	return 0;
}

/*
 * Reads a package's +META from its record.
 */
int
db_load_meta(
	const struct pkg_conf *conf,
	const char *name,
	struct pkg_meta *meta)
{
	char *text;
	size_t length;
	int difference;
	int error;

	/* Reads the file. */
	error = db_read_file(conf, name, "+META", &text, &length);
	if (error != 0)
		return error;

	/* Parses it. */
	error = meta_parse(text, length, meta);
	free(text);
	if (error != 0) {
		pkg_error("%s: the record's +META is damaged (repair: sysinst remove -f %s, then sysinst install %s)", name, name, name);
		return error;
	}

	/* The record is filed under the name its +META gives. */
	difference = strcmp(meta->name, name);
	if (difference != 0) {
		pkg_error("%s: the record's +META names '%s'", name, meta->name);
		return EINVAL;
	}

	/* Succeeded: the +META is read. */
	return 0;
}

/*
 * Reads a package's +MANIFEST from its record.
 */
int
db_load_manifest(
	const struct pkg_conf *conf,
	const char *name,
	struct pkg_manifest *manifest)
{
	char *text;
	size_t length;
	int error;

	/* Reads the file. */
	error = db_read_file(conf, name, "+MANIFEST", &text, &length);
	if (error != 0)
		return error;

	/* Parses it; the install checked its paths against the prefix. */
	error = manifest_parse(text, length, NULL, manifest);
	free(text);
	if (error != 0) {
		pkg_error("%s: the record's +MANIFEST is damaged", name);
		return error;
	}

	/* Succeeded: the manifest is read. */
	return 0;
}

/*
 * Reads the directories a package's install made, from its +DIRS.
 *
 * Each line that is a plain absolute path is added to the list; a line
 * that is not is passed over, as the removal does, because a damaged
 * record must not make the tool remove what the record does not name.
 */
int
db_load_dirs(
	const struct pkg_conf *conf,
	const char *name,
	struct pkg_names *dirs)
{
	char *text;
	char *line;
	char *newline;
	size_t length;
	int error;

	/* Reads the file. */
	error = db_read_file(conf, name, "+DIRS", &text, &length);
	if (error != 0)
		return error;

	/* Takes each line that is a plain path. */
	line = text;
	while (*line != '\0') {
		newline = strchr(line, '\n');
		if (newline != NULL)
			*newline = '\0';
		error = pkg_path_plain(line);
		if (error == 0) {
			error = pkg_names_add(dirs, line);
			if (error != 0) {
				free(text);
				return error;
			}
		}
		if (newline == NULL)
			break;
		line = newline + 1;
	}

	/* Frees the text. */
	free(text);

	/* Succeeded: the directories are listed. */
	return 0;
}

/*
 * Writes a package's record.
 *
 * The record is made whole under a hidden name and renamed to the
 * package's, so that it appears all at once.  A record already there is
 * not replaced.
 */
int
db_write(
	const struct pkg_conf *conf,
	const char *name,
	const struct pkg_record *record)
{
	char hidden[PKG_PATH_MAX];
	char final[PKG_PATH_MAX];
	int error;

	/* Makes the whole record under its hidden name. */
	error = db_write_hidden(conf, name, record, hidden, sizeof(hidden));
	if (error != 0)
		return error;

	/* Names the final directory. */
	error = db_record_path(conf, name, NULL, final, sizeof(final));
	if (error != 0) {
		(void)pkg_remove_tree(hidden);
		return error;
	}

	/* Publishes the record by renaming the directory. */
	error = rename(hidden, final);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", final, strerror(error));
		(void)pkg_remove_tree(hidden);
		return error;
	}

	/* Succeeded: the record is written. */
	return 0;
}

/*
 * Replaces a package's record with a new one.
 *
 * The new record is made whole under a hidden name first.  The old one is
 * then renamed aside and the new one renamed into its place; if that
 * second rename fails the old record is put back, so a failure leaves the
 * package with the record it had.  Only after the new record is in place
 * is the old one removed.
 */
int
db_replace(
	const struct pkg_conf *conf,
	const char *name,
	const struct pkg_record *record)
{
	char hidden[PKG_PATH_MAX];
	char final[PKG_PATH_MAX];
	char previous[PKG_PATH_MAX];
	struct stat status;
	int error;
	int saved;

	/* Makes the whole new record under its hidden name. */
	error = db_write_hidden(conf, name, record, hidden, sizeof(hidden));
	if (error != 0)
		return error;

	/* Names the record and the place the old one is kept. */
	error = db_record_path(conf, name, NULL, final, sizeof(final));
	if (error != 0) {
		(void)pkg_remove_tree(hidden);
		return error;
	}
	error = db_hidden_path(conf, name, ".prev", previous, sizeof(previous));
	if (error != 0) {
		(void)pkg_remove_tree(hidden);
		return error;
	}

	/* A leftover of an earlier replacement is cleared. */
	error = lstat(previous, &status);
	if (error == 0) {
		error = pkg_remove_tree(previous);
		if (error != 0) {
			(void)pkg_remove_tree(hidden);
			return error;
		}
	}

	/* Sets the old record aside. */
	error = rename(final, previous);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", final, strerror(error));
		(void)pkg_remove_tree(hidden);
		return error;
	}

	/* Puts the new record in its place, or the old one back. */
	error = rename(hidden, final);
	if (error != 0) {
		saved = errno;
		pkg_error("%s: %s", final, strerror(saved));
		error = rename(previous, final);
		if (error != 0)
			pkg_error("%s: the old record could not be put back: %s (it is in %s)", final, strerror(errno), previous);
		(void)pkg_remove_tree(hidden);
		return saved;
	}

	/* The old record is no longer needed; a failure to remove it only leaves a hidden directory. */
	error = pkg_remove_tree(previous);
	if (error != 0)
		pkg_warning("%s: the old record could not be removed", previous);

	/* Succeeded: the new record is the package's. */
	return 0;
}

/*
 * Removes a package's record.
 *
 * The record is renamed to a hidden name first, so that it is gone for a
 * reader at once, and then its files are removed.
 */
int
db_remove(
	const struct pkg_conf *conf,
	const char *name)
{
	char hidden[PKG_PATH_MAX];
	char final[PKG_PATH_MAX];
	struct stat status;
	int error;

	/* Names the record and the hidden name. */
	error = db_record_path(conf, name, NULL, final, sizeof(final));
	if (error != 0)
		return error;
	error = db_hidden_path(conf, name, ".old", hidden, sizeof(hidden));
	if (error != 0)
		return error;

	/* A hidden directory an earlier removal left is cleared. */
	error = lstat(hidden, &status);
	if (error == 0) {
		error = pkg_remove_tree(hidden);
		if (error != 0)
			return error;
	}

	/* Takes the record out of sight. */
	error = rename(final, hidden);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", final, strerror(error));
		return error;
	}

	/* Removes what is left. */
	error = pkg_remove_tree(hidden);
	if (error != 0)
		return error;

	/* Succeeded: the record is gone. */
	return 0;
}

/*
 * Lists the installed packages that need a package.
 *
 * A package needs another when the other's name is a line of its +DEPENDS.
 * A record with no +DEPENDS needs nothing.  The package itself is not
 * listed.
 */
int
db_dependents(
	const struct pkg_conf *conf,
	const char *name,
	struct pkg_names *dependents)
{
	char path[PKG_PATH_MAX];
	struct pkg_names installed;
	struct stat status;
	char *text;
	size_t length;
	size_t i;
	int found;
	int difference;
	int error;

	/* Lists every installed package. */
	memset(&installed, 0, sizeof(installed));
	error = db_list(conf, &installed);
	if (error != 0) {
		pkg_names_free(&installed);
		return error;
	}

	/* Looks in each record but the package's own. */
	for (i = 0; i < installed.count; i++) {
		difference = strcmp(installed.item[i], name);
		if (difference == 0)
			continue;

		/* A record without +DEPENDS needs nothing. */
		error = db_record_path(conf, installed.item[i], "+DEPENDS", path, sizeof(path));
		if (error != 0)
			continue;
		error = lstat(path, &status);
		if (error != 0)
			continue;

		/* Reads the record's needs. */
		error = pkg_read_file(path, PKG_RECORD_FILE_MAX, &text, &length);
		if (error != 0) {
			pkg_names_free(&installed);
			return error;
		}

		/* Lists the package when the name is one of the lines. */
		found = db_text_has_line(text, name);
		if (found) {
			error = pkg_names_add(dependents, installed.item[i]);
			if (error != 0) {
				free(text);
				pkg_names_free(&installed);
				return error;
			}
		}
		free(text);
	}

	/* Frees the list of packages. */
	pkg_names_free(&installed);

	/* Succeeded: the dependents are listed. */
	return 0;
}

/*
 * Makes a record whole under its hidden name.
 *
 * The hidden directory is ".NAME.tmp" next to the records; one an earlier
 * failure left is cleared first.  Its path is given back in hidden.
 */
static int
db_write_hidden(
	const struct pkg_conf *conf,
	const char *name,
	const struct pkg_record *record,
	char *hidden,
	size_t capacity)
{
	struct stat status;
	int error;

	/* Makes sure the database directory is there. */
	error = pkg_mkdir_p(conf->root, DB_DIRECTORY, NULL);
	if (error != 0)
		return error;

	/* Names the hidden directory. */
	error = db_hidden_path(conf, name, ".tmp", hidden, capacity);
	if (error != 0)
		return error;

	/* A hidden directory a failed install left is cleared. */
	error = lstat(hidden, &status);
	if (error == 0) {
		error = pkg_remove_tree(hidden);
		if (error != 0)
			return error;
	}

	/* Makes the hidden directory and writes the record's files in it. */
	error = mkdir(hidden, 0755);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", hidden, strerror(error));
		return error;
	}
	error = db_write_files(hidden, record);
	if (error != 0) {
		(void)pkg_remove_tree(hidden);
		return error;
	}

	/* Succeeded: the record is whole under its hidden name. */
	return 0;
}

/* Writes the five files of a record into a directory. */
static int
db_write_files(
	const char *directory,
	const struct pkg_record *record)
{
	static const char *const files[] = { "+META", "+MANIFEST", "+DIRS", "+SOURCE", "+DEPENDS" };
	const char *texts[5];
	size_t lengths[5];
	char path[PKG_PATH_MAX];
	unsigned i;
	int length;
	int error;

	/* Pairs each file with its contents. */
	texts[0] = record->meta;
	lengths[0] = record->meta_length;
	texts[1] = record->manifest;
	lengths[1] = record->manifest_length;
	texts[2] = record->dirs;
	lengths[2] = record->dirs_length;
	texts[3] = record->source;
	lengths[3] = record->source_length;
	texts[4] = record->depends;
	lengths[4] = record->depends_length;

	/* Writes each file. */
	for (i = 0; i < 5U; i++) {
		length = snprintf(path, sizeof(path), "%s/%s", directory, files[i]);
		if (length < 0 || (size_t)length >= sizeof(path)) {
			pkg_error("%s/%s: path too long", directory, files[i]);
			return ENAMETOOLONG;
		}
		error = pkg_write_file(path, texts[i], lengths[i], 0644);
		if (error != 0)
			return error;
	}

	/* Succeeded: the record's files are written. */
	return 0;
}

/* Gives the hidden name of a record: a dot, the name, and a suffix. */
static int
db_hidden_path(
	const struct pkg_conf *conf,
	const char *name,
	const char *suffix,
	char *output,
	size_t capacity)
{
	int length;
	int valid;

	/* The name is one plain path component. */
	valid = pkg_name_valid(name);
	if (!valid) {
		pkg_error("'%s' is not a package name", name);
		return EINVAL;
	}

	/* Joins the root, the database and the hidden name. */
	length = snprintf(output, capacity, "%s%s/.%s%s", conf->root, DB_DIRECTORY, name, suffix);
	if (length < 0 || (size_t)length >= capacity) {
		pkg_error("%s: path too long", name);
		return ENAMETOOLONG;
	}

	/* Succeeded: the path is in the buffer. */
	return 0;
}

/* Tells whether a text has a line that is exactly the given one. */
static int
db_text_has_line(
	const char *text,
	const char *line)
{
	const char *start;
	const char *newline;
	size_t length;
	size_t line_length;
	int difference;

	/* Compares each line of the text. */
	line_length = strlen(line);
	start = text;
	while (*start != '\0') {
		newline = strchr(start, '\n');
		if (newline == NULL)
			length = strlen(start);
		else
			length = (size_t)(newline - start);

		/* A line of the right length is compared byte for byte. */
		if (length == line_length) {
			difference = memcmp(start, line, length);
			if (difference == 0)
				return 1;
		}
		if (newline == NULL)
			break;
		start = newline + 1;
	}

	/* No line is the given one. */
	return 0;
}
