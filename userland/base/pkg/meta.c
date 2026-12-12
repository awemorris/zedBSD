/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A package's +META, and the order of two versions.
 *
 * +META is a list of KEY=value lines, one key a line (the package builder
 * writes it, and the ports framework's meta.sh is its definition):
 *
 *   name version origin arch abi prefix comment www license depends flatsize
 *   base-abi
 *
 * name, version, arch, abi and prefix are required.  A key the tool does
 * not know is passed over, so that a later builder may add one; a key given
 * twice is refused.  depends is the names of the packages needed, separated
 * by spaces.  base-abi is the base ABI version (a positive integer) the
 * package was built for; a package without it is taken to run on any base.
 *
 * A version is DISTVERSION, then _N when the package was made again from
 * the same release (the revision).  Two versions are compared piece by
 * piece: runs of digits as numbers (so 1.10 is newer than 1.9), runs of
 * letters as words, the revision last.
 *
 * A repository's INDEX is read here too.  It is a text of lines, one a
 * package, fields separated by a vertical bar:
 *
 *   name|version|origin|comment|depends|file|size|sha256|abi[|base-abi]
 *
 * origin and comment may be empty.  depends is package names separated by
 * spaces.  file is the package's file name, size and sha256 are what that
 * file must be, abi is the ABI the package is made for.  base-abi, when
 * present and not empty, is the base ABI version the package needs, a
 * positive integer; empty or absent means the package states no need.
 *
 * A line has nine fields or more.  A field after the ones this tool knows
 * is ignored, so that a later repository can add a field without making
 * this tool refuse the whole INDEX (the rule that lets the format grow).
 * A line with fewer fields, a field that cannot be what it is, or a name
 * given twice makes the whole INDEX unusable: it is not read in part.
 */

#include "pkg.h"

#include "../../desktop/installer/admin/index.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest key a line may have. */
#define META_KEY_MAX		32U

/* How many keys of +META the tool reads. */
#define META_KEY_COUNT		10U

/* The bit of the set of keys seen that base-abi has (the one past flatsize). */
#define META_BASE_ABI_BIT	(META_KEY_COUNT + 1U)

/*
 * The fields of an INDEX line: the fewest a line has, the most this tool
 * reads (fields past these are ignored), and the longest decimal number its
 * size may be.
 */
#define META_INDEX_FIELDS	9U
#define META_INDEX_KNOWN	10U
#define META_INDEX_SIZE_DIGITS	12U

/* What kind of piece a version is cut into. */
enum version_kind {
	VERSION_NUMBER,
	VERSION_WORD
};

/*
 * One key of +META that holds a string: where the value goes in the
 * structure, how much room it has, and whether the package must give it.
 */
struct meta_key {
	const char *name;
	size_t offset;
	size_t capacity;
	int required;
};

/*
 * The string keys of +META, in the order meta_format writes them.  Each
 * key's position in this table is its bit in the set of keys seen, which
 * is how a key given twice is found.  flatsize is a number and has its own
 * place in meta_parse.
 */
static const struct meta_key meta_keys[] = {
	{ "name", offsetof(struct pkg_meta, name), PKG_NAME_MAX, 1 },
	{ "version", offsetof(struct pkg_meta, version), PKG_VERSION_MAX, 1 },
	{ "origin", offsetof(struct pkg_meta, origin), PKG_FIELD_MAX, 0 },
	{ "arch", offsetof(struct pkg_meta, arch), PKG_FIELD_MAX, 1 },
	{ "abi", offsetof(struct pkg_meta, abi), PKG_FIELD_MAX, 1 },
	{ "prefix", offsetof(struct pkg_meta, prefix), PKG_PATH_MAX, 1 },
	{ "comment", offsetof(struct pkg_meta, comment), PKG_FIELD_MAX, 0 },
	{ "www", offsetof(struct pkg_meta, www), PKG_FIELD_MAX, 0 },
	{ "license", offsetof(struct pkg_meta, license), PKG_FIELD_MAX, 0 },
	{ "depends", offsetof(struct pkg_meta, depends), PKG_DEPENDS_MAX, 0 }
};

static int meta_set_line(struct pkg_meta *meta, const char *line, size_t length, unsigned *seen);
static int meta_set_flatsize(struct pkg_meta *meta, const char *value, size_t length, unsigned *seen);
static int meta_set_base_abi(struct pkg_meta *meta, const char *value, size_t length, unsigned *seen);
static int meta_version_valid(const char *version);
static int meta_index_line(struct pkg_index *index, const char *line, size_t length, unsigned number);
static int meta_index_fill(struct pkg_index_entry *entry, char **field, unsigned number);
static int meta_index_store(char *target, size_t capacity, const char *value, const char *what, unsigned number);
static int meta_index_file_valid(const char *file);
static int meta_index_grow(struct pkg_index *index);
static int version_compare_base(const char *first, size_t first_length, const char *second, size_t second_length);
static int version_next_piece(const char **cursor, const char *end, enum version_kind *kind, const char **start, size_t *size);
static int version_compare_numbers(const char *first, size_t first_size, const char *second, size_t second_size);
static int version_pre_release(const char *start, size_t size);
static size_t version_split_revision(const char *version, const char **revision);

/*
 * Reads a +META into a structure.
 *
 * Returns EINVAL, after saying why, for a line that is not KEY=value, a
 * key given twice, a value that does not fit, a missing required key, a
 * name or version that cannot be one, or a prefix that is not a plain
 * absolute path.
 */
int
meta_parse(
	const char *text,
	size_t length,
	struct pkg_meta *meta)
{
	const struct meta_key *key;
	const char *line;
	const char *newline;
	const char *end;
	size_t line_length;
	unsigned seen;
	unsigned i;
	int valid;
	int error;

	/* Clears the structure. */
	memset(meta, 0, sizeof(*meta));

	/* Reads each line. */
	seen = 0;
	line = text;
	end = text + length;
	while (line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		line_length = (size_t)(newline - line);

		/* A carriage return before the line feed is not part of the value. */
		if (line_length > 0U && line[line_length - 1U] == '\r')
			line_length--;

		/* An empty line says nothing. */
		if (line_length > 0U) {
			error = meta_set_line(meta, line, line_length, &seen);
			if (error != 0)
				return error;
		}
		line = newline + 1;
	}

	/* Every required key must have been given. */
	for (i = 0; i < sizeof(meta_keys) / sizeof(meta_keys[0]); i++) {
		key = &meta_keys[i];
		if (key->required && (seen & (1U << i)) == 0U) {
			pkg_error("+META: no %s", key->name);
			return EINVAL;
		}
	}

	/* The name is one path component, and the version is usable in a file name. */
	valid = pkg_name_valid(meta->name);
	if (!valid) {
		pkg_error("+META: bad name '%s'", meta->name);
		return EINVAL;
	}
	valid = meta_version_valid(meta->version);
	if (!valid) {
		pkg_error("+META: bad version '%s'", meta->version);
		return EINVAL;
	}

	/* The prefix is where the files go, so it is a plain absolute path. */
	error = pkg_path_plain(meta->prefix);
	if (error != 0) {
		pkg_error("+META: bad prefix '%s'", meta->prefix);
		return EINVAL;
	}

	/* Succeeded: the +META is read. */
	return 0;
}

/*
 * Writes a structure as a +META.
 *
 * The keys come in the order the builder writes them.  The output has a
 * NUL after its length; a result that does not fit is refused with
 * ENAMETOOLONG.
 */
int
meta_format(
	const struct pkg_meta *meta,
	char *output,
	size_t capacity,
	size_t *length)
{
	const struct meta_key *key;
	const char *value;
	size_t used;
	unsigned i;
	int written;

	/* Writes each string key, with flatsize after the last of them. */
	used = 0;
	for (i = 0; i < sizeof(meta_keys) / sizeof(meta_keys[0]); i++) {
		key = &meta_keys[i];
		value = (const char *)meta + key->offset;
		written = snprintf(output + used, capacity - used, "%s=%s\n", key->name, value);
		if (written < 0 || (size_t)written >= capacity - used)
			return ENAMETOOLONG;
		used += (size_t)written;
	}

	/* Writes the base ABI version when the package has one. */
	if (meta->base_abi != 0U) {
		written = snprintf(output + used, capacity - used, "base-abi=%u\n", meta->base_abi);
		if (written < 0 || (size_t)written >= capacity - used)
			return ENAMETOOLONG;
		used += (size_t)written;
	}

	/* Writes the size of the files. */
	written = snprintf(output + used, capacity - used, "flatsize=%llu\n", (unsigned long long)meta->flatsize);
	if (written < 0 || (size_t)written >= capacity - used)
		return ENAMETOOLONG;
	used += (size_t)written;

	/* Reports how much was written. */
	*length = used;

	/* Succeeded: the +META is written. */
	return 0;
}

/*
 * Takes the next package name of a depends value.
 *
 * The cursor moves past the name given.  Returns 1 with a name, 0 when the
 * value has no more, and -1 for a word that is not a package name.
 */
int
meta_next_depend(
	const char **cursor,
	char *name,
	size_t capacity)
{
	const char *start;
	size_t size;
	int valid;

	/* Skips the spaces before the word. */
	start = *cursor;
	while (*start == ' ' || *start == '\t')
		start++;

	/* No more words. */
	if (*start == '\0') {
		*cursor = start;
		return 0;
	}

	/* Measures the word. */
	size = 0;
	while (start[size] != '\0' &&
	       start[size] != ' ' &&
	       start[size] != '\t')
		size++;

	/* A word too long to be a name is not one. */
	if (size >= capacity || size >= PKG_NAME_MAX)
		return -1;

	/* Copies the word and moves past it. */
	memcpy(name, start, size);
	name[size] = '\0';
	*cursor = start + size;

	/* The word has to be usable as a name. */
	valid = pkg_name_valid(name);
	if (!valid)
		return -1;

	/* Succeeded: a name is given. */
	return 1;
}

/*
 * Reads a repository's INDEX into a structure.
 *
 * The index is empty when the text has no lines.  Returns EINVAL, after
 * saying which line was wrong, for a line of fewer than nine fields, a field
 * that is not what it should be, or a package name given twice, and
 * EFBIG for more packages than the tool holds.  The caller frees the index
 * with meta_index_free, also after a failure.
 */
int
meta_index_parse(
	const char *text,
	size_t length,
	struct pkg_index *index)
{
	const char *line;
	const char *newline;
	const char *end;
	size_t line_length;
	unsigned number;
	int error;

	/* Starts with no packages. */
	memset(index, 0, sizeof(*index));

	/* Reads each line. */
	number = 0;
	line = text;
	end = text + length;
	while (line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		line_length = (size_t)(newline - line);
		number++;

		/* A carriage return before the line feed is not part of the line. */
		if (line_length > 0U && line[line_length - 1U] == '\r')
			line_length--;

		/* An empty line says nothing. */
		if (line_length > 0U) {
			error = meta_index_line(index, line, line_length, number);
			if (error != 0)
				return error;
		}
		line = newline + 1;
	}

	/* Succeeded: the index is read. */
	return 0;
}

/*
 * Frees an index and empties it.
 */
void
meta_index_free(
	struct pkg_index *index)
{
	/* Frees the entries. */
	free(index->entry);
	index->entry = NULL;
	index->count = 0;
	index->capacity = 0;
}

/*
 * Finds a package in an index by its name.
 *
 * Returns the entry, or NULL when the repository has no such package.  The
 * entry belongs to the index.
 */
const struct pkg_index_entry *
meta_index_find(
	const struct pkg_index *index,
	const char *name)
{
	size_t i;
	int difference;

	/* Compares the name with each entry's. */
	for (i = 0; i < index->count; i++) {
		difference = strcmp(index->entry[i].name, name);
		if (difference == 0)
			return &index->entry[i];
	}

	/* The repository has no such package. */
	return NULL;
}

/*
 * Compares two versions.
 *
 * Returns a negative number when the first is older, zero when they are
 * the same, a positive number when the first is newer.  The revision (the
 * number after the last underscore) is compared only when the rest is the
 * same.  Of the rest, runs of digits compare as numbers and runs of letters
 * as words; a number is newer than a word, and a version that goes on with
 * alpha, beta, rc or pre is older than the one that stops there.
 */
int
version_compare(
	const char *first,
	const char *second)
{
	const char *first_revision;
	const char *second_revision;
	size_t first_length;
	size_t second_length;
	size_t first_size;
	size_t second_size;
	int order;

	/* Cuts each version into its release and its revision. */
	first_length = version_split_revision(first, &first_revision);
	second_length = version_split_revision(second, &second_revision);

	/* A difference in the release decides. */
	order = version_compare_base(first, first_length, second, second_length);
	if (order != 0)
		return order;

	/* A missing revision is revision 0. */
	if (first_revision == NULL)
		first_revision = "0";
	if (second_revision == NULL)
		second_revision = "0";

	/* Compares the revisions as numbers. */
	first_size = strlen(first_revision);
	second_size = strlen(second_revision);
	order = version_compare_numbers(first_revision, first_size, second_revision, second_size);

	/* Reports the order of the revisions. */
	return order;
}

/* Reads one KEY=value line into the structure. */
static int
meta_set_line(
	struct pkg_meta *meta,
	const char *line,
	size_t length,
	unsigned *seen)
{
	const struct meta_key *key;
	const char *equals;
	const char *value;
	char name[META_KEY_MAX];
	size_t key_length;
	size_t value_length;
	unsigned i;
	int difference;
	int error;

	/* Splits the key from the value at the first equals sign. */
	equals = memchr(line, '=', length);
	if (equals == NULL) {
		pkg_error("+META: line without '='");
		return EINVAL;
	}
	key_length = (size_t)(equals - line);
	value = equals + 1;
	value_length = length - key_length - 1U;

	/* A key too long to be one of the tool's is passed over. */
	if (key_length == 0U || key_length >= sizeof(name))
		return 0;
	memcpy(name, line, key_length);
	name[key_length] = '\0';

	/* The size of the files is a number. */
	difference = strcmp(name, "flatsize");
	if (difference == 0) {
		error = meta_set_flatsize(meta, value, value_length, seen);
		if (error != 0)
			return error;
		return 0;
	}

	/* The base ABI version is a positive number. */
	difference = strcmp(name, "base-abi");
	if (difference == 0) {
		error = meta_set_base_abi(meta, value, value_length, seen);
		if (error != 0)
			return error;
		return 0;
	}

	/* Looks for the key among the strings. */
	for (i = 0; i < sizeof(meta_keys) / sizeof(meta_keys[0]); i++) {
		key = &meta_keys[i];
		difference = strcmp(name, key->name);
		if (difference != 0)
			continue;

		/* A key given twice is refused. */
		if ((*seen & (1U << i)) != 0U) {
			pkg_error("+META: %s given twice", name);
			return EINVAL;
		}
		*seen |= 1U << i;

		/* The value and its NUL must fit. */
		if (value_length >= key->capacity) {
			pkg_error("+META: %s is too long", name);
			return EINVAL;
		}

		/* Stores the value. */
		memcpy((char *)meta + key->offset, value, value_length);
		((char *)meta)[key->offset + value_length] = '\0';

		/* Succeeded: the key is stored. */
		return 0;
	}

	/* A key the tool does not know is left to a later version of it. */
	return 0;
}

/* Reads the flatsize value, a decimal number of bytes. */
static int
meta_set_flatsize(
	struct pkg_meta *meta,
	const char *value,
	size_t length,
	unsigned *seen)
{
	uint64_t number;
	size_t i;

	/* Only one flatsize may be given (its bit is the one past the string keys). */
	if ((*seen & (1U << META_KEY_COUNT)) != 0U) {
		pkg_error("+META: flatsize given twice");
		return EINVAL;
	}
	*seen |= 1U << META_KEY_COUNT;

	/* Digits only, and not so many that the number overflows. */
	if (length == 0U || length > 19U) {
		pkg_error("+META: bad flatsize");
		return EINVAL;
	}
	number = 0;
	for (i = 0; i < length; i++) {
		if (value[i] < '0' || value[i] > '9') {
			pkg_error("+META: bad flatsize");
			return EINVAL;
		}
		number = number * 10U + (uint64_t)(value[i] - '0');
	}

	/* Stores the number. */
	meta->flatsize = number;

	/* Succeeded: the size is stored. */
	return 0;
}

/* Reads the base-abi value, a positive decimal number. */
static int
meta_set_base_abi(
	struct pkg_meta *meta,
	const char *value,
	size_t length,
	unsigned *seen)
{
	unsigned number;
	int error;

	/* Only one base-abi may be given. */
	if ((*seen & (1U << META_BASE_ABI_BIT)) != 0U) {
		pkg_error("+META: base-abi given twice");
		return EINVAL;
	}
	*seen |= 1U << META_BASE_ABI_BIT;

	/* A value that is not a positive integer makes the package malformed. */
	error = pkg_parse_positive(value, length, &number);
	if (error != 0) {
		pkg_error("+META: bad base-abi");
		return EINVAL;
	}

	/* Stores the number. */
	meta->base_abi = number;

	/* Succeeded: the version is stored. */
	return 0;
}

/* Tells whether a version is usable in a file name: no space, slash or control character. */
static int
meta_version_valid(
	const char *version)
{
	size_t i;

	/* A version is not empty. */
	if (version[0] == '\0')
		return 0;

	/* Looks at each character. */
	for (i = 0; version[i] != '\0'; i++) {
		if (version[i] <= ' ' ||
		    version[i] == '/' ||
		    version[i] == 0x7f)
			return 0;
	}

	/* The version is usable. */
	return 1;
}

/*
 * Cuts the revision off a version.
 *
 * Returns the length of the release; revision is the digits after the last
 * underscore when the version ends in an underscore and digits, and NULL
 * otherwise.
 */
static size_t
version_split_revision(
	const char *version,
	const char **revision)
{
	const char *underscore;
	size_t i;

	/* Looks for the last underscore. */
	*revision = NULL;
	underscore = strrchr(version, '_');
	if (underscore == NULL)
		return strlen(version);

	/* What follows has to be digits and nothing else. */
	if (underscore[1] == '\0')
		return strlen(version);
	for (i = 1; underscore[i] != '\0'; i++) {
		if (underscore[i] < '0' || underscore[i] > '9')
			return strlen(version);
	}

	/* The revision is the digits. */
	*revision = underscore + 1;

	/* The release is what comes before. */
	return (size_t)(underscore - version);
}

/* Compares two releases piece by piece. */
static int
version_compare_base(
	const char *first,
	size_t first_length,
	const char *second,
	size_t second_length)
{
	enum version_kind first_kind = VERSION_NUMBER;
	enum version_kind second_kind = VERSION_NUMBER;
	const char *first_end;
	const char *second_end;
	const char *first_start;
	const char *second_start;
	size_t first_size;
	size_t second_size;
	size_t common;
	int first_more;
	int second_more;
	int pre_release;
	int order;

	/* Walks both releases a piece at a time. */
	first_end = first + first_length;
	second_end = second + second_length;
	for (;;) {
		first_more = version_next_piece(&first, first_end, &first_kind, &first_start, &first_size);
		second_more = version_next_piece(&second, second_end, &second_kind, &second_start, &second_size);

		/* Both ended together: the releases are the same. */
		if (!first_more && !second_more)
			return 0;

		/*
		 * One ended first.  The longer release is newer unless what it
		 * adds is a pre-release word (1.0rc1 comes before 1.0).
		 */
		if (!first_more) {
			if (second_kind == VERSION_WORD) {
				pre_release = version_pre_release(second_start, second_size);
				if (pre_release)
					return 1;
			}
			return -1;
		}
		if (!second_more) {
			if (first_kind == VERSION_WORD) {
				pre_release = version_pre_release(first_start, first_size);
				if (pre_release)
					return -1;
			}
			return 1;
		}

		/* A number is newer than a word. */
		if (first_kind != second_kind) {
			if (first_kind == VERSION_NUMBER)
				return 1;
			return -1;
		}

		/* Two numbers compare as numbers. */
		if (first_kind == VERSION_NUMBER) {
			order = version_compare_numbers(first_start, first_size, second_start, second_size);
			if (order != 0)
				return order;
			continue;
		}

		/* Two words compare by their letters, a shorter word first when it is the start of the other. */
		common = first_size;
		if (second_size < common)
			common = second_size;
		order = memcmp(first_start, second_start, common);
		if (order != 0)
			return order;
		if (first_size < second_size)
			return -1;
		if (first_size > second_size)
			return 1;
	}
}

/*
 * Takes the next piece of a release: a run of digits or a run of letters.
 *
 * Separators between pieces (dots, hyphens and every other mark) are
 * skipped.  Returns 1 with the piece and 0 at the end.
 */
static int
version_next_piece(
	const char **cursor,
	const char *end,
	enum version_kind *kind,
	const char **start,
	size_t *size)
{
	const char *position;
	char character;

	/* Skips what is not a digit or a letter. */
	position = *cursor;
	while (position < end) {
		character = *position;
		if (character >= '0' && character <= '9')
			break;
		if (character >= 'a' && character <= 'z')
			break;
		if (character >= 'A' && character <= 'Z')
			break;
		position++;
	}

	/* The release ended. */
	if (position >= end) {
		*cursor = position;
		return 0;
	}

	/* Takes the run of the same kind. */
	*start = position;
	character = *position;
	if (character >= '0' && character <= '9') {
		*kind = VERSION_NUMBER;
		while (position < end &&
		       *position >= '0' &&
		       *position <= '9')
			position++;
	} else {
		*kind = VERSION_WORD;
		while (position < end &&
		       ((*position >= 'a' && *position <= 'z') ||
			(*position >= 'A' && *position <= 'Z')))
			position++;
	}
	*size = (size_t)(position - *start);
	*cursor = position;

	/* A piece is given. */
	return 1;
}

/* Compares two runs of digits as numbers of any size. */
static int
version_compare_numbers(
	const char *first,
	size_t first_size,
	const char *second,
	size_t second_size)
{
	int order;

	/* Leading zeros do not count. */
	while (first_size > 1U && first[0] == '0') {
		first++;
		first_size--;
	}
	while (second_size > 1U && second[0] == '0') {
		second++;
		second_size--;
	}

	/* The longer number is larger. */
	if (first_size < second_size)
		return -1;
	if (first_size > second_size)
		return 1;

	/* Numbers of one length compare by their digits. */
	order = memcmp(first, second, first_size);

	/* Reports the order. */
	return order;
}

/* Tells whether a word marks a pre-release: alpha, beta, rc or pre. */
static int
version_pre_release(
	const char *start,
	size_t size)
{
	static const char *const words[] = { "alpha", "beta", "rc", "pre" };
	size_t length;
	unsigned i;
	int difference;

	/* Compares the word with each. */
	for (i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
		length = strlen(words[i]);
		if (length != size)
			continue;
		difference = memcmp(start, words[i], size);
		if (difference == 0)
			return 1;
	}

	/* The word is no pre-release mark. */
	return 0;
}

/* Reads one INDEX line and adds its package to the index. */
static int
meta_index_line(
	struct pkg_index *index,
	const char *line,
	size_t length,
	unsigned number)
{
	char buffer[PKG_INDEX_LINE_MAX + 1U];
	char *field[META_INDEX_KNOWN];
	struct pkg_index_entry *entry;
	const struct pkg_index_entry *twin;
	unsigned count;
	size_t i;
	int error;

	/* A line too long to be a package's is refused. */
	if (length > PKG_INDEX_LINE_MAX) {
		pkg_error("INDEX line %u: too long", number);
		return EINVAL;
	}

	/*
	 * Copies the line, cutting it into fields at each bar.  A field the
	 * line lacks points at the end of the line and so reads as empty.
	 */
	memcpy(buffer, line, length);
	buffer[length] = '\0';
	for (i = 0; i < META_INDEX_KNOWN; i++)
		field[i] = buffer + length;
	field[0] = buffer;
	count = 1;
	for (i = 0; i < length; i++) {
		/* A control character cannot be in a field of a line that is shown on a terminal. */
		if ((unsigned char)buffer[i] < 0x20U ||
		    (unsigned char)buffer[i] == 0x7fU) {
			pkg_error("INDEX line %u: a control character", number);
			return EINVAL;
		}

		/* A bar ends a field and starts the next. */
		if (buffer[i] == '|') {
			buffer[i] = '\0';

			/* A field past the ones this tool knows is counted and left unread. */
			if (count < META_INDEX_KNOWN)
				field[count] = buffer + i + 1U;
			count++;
		}
	}

	/* Nine fields make a package; more are allowed and the extra ones are ignored. */
	if (count < META_INDEX_FIELDS) {
		pkg_error("INDEX line %u: %u fields, not %u or more", number, count, META_INDEX_FIELDS);
		return EINVAL;
	}

	/* Makes room for the package. */
	error = meta_index_grow(index);
	if (error != 0)
		return error;

	/* Reads the fields into the new entry. */
	entry = &index->entry[index->count];
	memset(entry, 0, sizeof(*entry));
	error = meta_index_fill(entry, field, number);
	if (error != 0)
		return error;

	/* A name given twice is not one package. */
	twin = meta_index_find(index, entry->name);
	if (twin != NULL) {
		pkg_error("INDEX line %u: %s is given twice", number, entry->name);
		return EINVAL;
	}

	/* The entry is part of the index now. */
	index->count++;

	/* Succeeded: the package is in the index. */
	return 0;
}

/* Checks and stores the fields of an INDEX line that this tool knows. */
static int
meta_index_fill(
	struct pkg_index_entry *entry,
	char **field,
	unsigned number)
{
	char word[PKG_NAME_MAX];
	const char *cursor;
	uint64_t size;
	size_t length;
	size_t i;
	int valid;
	int more;
	int error;

	/* The name is a package name. */
	error = meta_index_store(entry->name, sizeof(entry->name), field[0], "name", number);
	if (error != 0)
		return error;
	valid = pkg_name_valid(entry->name);
	if (!valid) {
		pkg_error("INDEX line %u: '%s' is not a package name", number, entry->name);
		return EINVAL;
	}

	/* The version is usable in a file name. */
	error = meta_index_store(entry->version, sizeof(entry->version), field[1], "version", number);
	if (error != 0)
		return error;
	valid = meta_version_valid(entry->version);
	if (!valid) {
		pkg_error("INDEX line %u: bad version '%s'", number, entry->version);
		return EINVAL;
	}

	/* The origin and the comment are free text, and may be empty. */
	error = meta_index_store(entry->origin, sizeof(entry->origin), field[2], "origin", number);
	if (error != 0)
		return error;
	error = meta_index_store(entry->comment, sizeof(entry->comment), field[3], "comment", number);
	if (error != 0)
		return error;

	/* What the package needs is a list of package names. */
	error = meta_index_store(entry->depends, sizeof(entry->depends), field[4], "depends", number);
	if (error != 0)
		return error;
	cursor = entry->depends;
	for (;;) {
		more = meta_next_depend(&cursor, word, sizeof(word));
		if (more < 0) {
			pkg_error("INDEX line %u: %s: depends has a word that is not a package name", number, entry->name);
			return EINVAL;
		}
		if (more == 0)
			break;
	}

	/* The file name is one plain component, never a path. */
	error = meta_index_store(entry->file, sizeof(entry->file), field[5], "file", number);
	if (error != 0)
		return error;
	valid = meta_index_file_valid(entry->file);
	if (!valid) {
		pkg_error("INDEX line %u: %s: bad file name '%s'", number, entry->name, entry->file);
		return EINVAL;
	}

	/* The size is a decimal number of bytes the tool will take. */
	length = strlen(field[6]);
	if (length == 0U || length > META_INDEX_SIZE_DIGITS) {
		pkg_error("INDEX line %u: %s: bad size", number, entry->name);
		return EINVAL;
	}
	size = 0;
	for (i = 0; i < length; i++) {
		if (field[6][i] < '0' || field[6][i] > '9') {
			pkg_error("INDEX line %u: %s: bad size", number, entry->name);
			return EINVAL;
		}
		size = size * 10U + (uint64_t)(field[6][i] - '0');
	}
	if (size == 0U || size > PKG_PACKAGE_FILE_MAX) {
		pkg_error("INDEX line %u: %s: size %s is not one a package can have", number, entry->name, field[6]);
		return EINVAL;
	}
	entry->size = size;

	/* The SHA-256 is 64 hexadecimal digits. */
	error = index_hex_digest(field[7], entry->digest);
	if (error != 0) {
		pkg_error("INDEX line %u: %s: bad sha256", number, entry->name);
		return EINVAL;
	}

	/* The ABI is named. */
	error = meta_index_store(entry->abi, sizeof(entry->abi), field[8], "abi", number);
	if (error != 0)
		return error;
	if (entry->abi[0] == '\0') {
		pkg_error("INDEX line %u: %s: no abi", number, entry->name);
		return EINVAL;
	}

	/*
	 * The base ABI is a positive integer, or empty for no need.  An unused
	 * field points at the end of the line, which is empty.
	 */
	entry->base_abi = 0U;
	length = strlen(field[9]);
	if (length != 0U) {
		error = pkg_parse_positive(field[9], length, &entry->base_abi);
		if (error != 0) {
			pkg_error("INDEX line %u: %s: bad base-abi", number, entry->name);
			return EINVAL;
		}
	}

	/* Succeeded: the entry is filled in. */
	return 0;
}

/* Copies a field of an INDEX line into its place, refusing one that does not fit. */
static int
meta_index_store(
	char *target,
	size_t capacity,
	const char *value,
	const char *what,
	unsigned number)
{
	size_t length;

	/* The value and its NUL must fit. */
	length = strlen(value);
	if (length >= capacity) {
		pkg_error("INDEX line %u: %s is too long", number, what);
		return EINVAL;
	}

	/* Copies the value. */
	memcpy(target, value, length + 1U);

	/* Succeeded: the field is stored. */
	return 0;
}

/*
 * Tells whether a package file name is usable: a package name's characters,
 * no ".." and the ending .tar.gz, so that it is one component of a path
 * and never names another place.
 */
static int
meta_index_file_valid(
	const char *file)
{
	size_t length;
	size_t i;
	char character;
	int difference;

	/* The name is long enough to have the ending and something before it. */
	length = strlen(file);
	if (length <= 7U)
		return 0;

	/* It ends as a package file does. */
	difference = strcmp(file + length - 7U, ".tar.gz");
	if (difference != 0)
		return 0;

	/* It is one plain component: no slash, and no ".." anywhere. */
	for (i = 0; i < length; i++) {
		character = file[i];
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (i == 0U)
			return 0;
		if (character == '_' ||
		    character == '+' ||
		    character == '-')
			continue;
		if (character == '.' && file[i - 1U] != '.')
			continue;
		return 0;
	}

	/* The file name is usable. */
	return 1;
}

/* Makes room in the index for one more entry. */
static int
meta_index_grow(
	struct pkg_index *index)
{
	struct pkg_index_entry *bigger;
	size_t capacity;

	/* There is room already. */
	if (index->count < index->capacity)
		return 0;

	/* The tool holds only so many packages. */
	if (index->count >= PKG_INDEX_ENTRIES_MAX) {
		pkg_error("INDEX: more than %u packages", PKG_INDEX_ENTRIES_MAX);
		return EFBIG;
	}

	/* Doubles the room, from 64 entries. */
	capacity = index->capacity * 2U;
	if (capacity == 0U)
		capacity = 64U;
	bigger = realloc(index->entry, capacity * sizeof(index->entry[0]));
	if (bigger == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	index->entry = bigger;
	index->capacity = capacity;

	/* Succeeded: there is room. */
	return 0;
}
