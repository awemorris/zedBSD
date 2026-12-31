/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of the index of one directory of licenses (licenses.h).
 *
 * The index is lines of key=value; an empty line ends an item, and a line
 * that begins with # is a comment.  The reader copies the bytes, cuts the
 * copy into lines, keys and names in place, and keeps the items whose
 * every line and every named file is right.  What the items do not name is
 * reported separately, so that a mistake in an index shows as a file of no
 * item and not as a missing text.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "licenses.h"

/* The keys of an item that the reader knows; any other key is passed over. */
enum license_key {
	LICENSE_KEY_NAME,
	LICENSE_KEY_VERSION,
	LICENSE_KEY_LICENSE,
	LICENSE_KEY_WWW,
	LICENSE_KEY_NOTE,
	LICENSE_KEY_FILES,
	LICENSE_KEY_EXTRA,
	LICENSE_KEYS
};

/*
 * One name of the directory while its index is read: the last block that
 * named it (0 for none), and whether an item that was kept names it.
 */
struct license_seen {
	const struct se_license_entry *entry;
	size_t block;
	int listed;
};

/*
 * The lines of the item being read, up to the next empty line.  keys holds
 * every key of the block, to find one given twice.  number counts the
 * blocks that have a line of their own, from 1; blocks of comments alone
 * are not counted.
 */
struct license_block {
	char *values[LICENSE_KEYS];
	const char **keys;
	size_t key_count;
	size_t key_room;
	size_t number;
	int started;
	int faulty;
};

/* The state of one reading of an index. */
struct license_reader {
	struct se_license_table *table;
	struct license_seen *seen;
	size_t seen_count;
	struct license_block block;
};

/* The spelling of each known key, in the order of enum license_key. */
static const char *const license_key_names[LICENSE_KEYS] = {
	"name",
	"version",
	"license",
	"www",
	"note",
	"files",
	"extra"
};

static int license_index_usable(const char *bytes, size_t length);
static int license_utf8_valid(const char *bytes, size_t length);
static int license_read_table(struct license_reader *reader, const char *index, size_t length);
static int license_sort_entries(struct license_reader *reader, const struct se_license_entry *entries, size_t entry_count);
static int license_compare_seen(const void *left, const void *right);
static int license_compare_name(const void *name, const void *seen);
static struct license_seen *license_find(struct license_reader *reader, const char *name);
static int license_read_lines(struct license_reader *reader, size_t length);
static int license_read_line(struct license_reader *reader, char *line, size_t length);
static int license_add_key(struct license_block *block, const char *key);
static int license_end_block(struct license_reader *reader);
static int license_key_repeats(struct license_block *block);
static int license_compare_key(const void *left, const void *right);
static int license_take_item(struct license_reader *reader);
static int license_value_blank(const char *value);
static int license_take_names(struct license_reader *reader, char *value, struct se_license_entry **names, size_t *name_count);
static int license_name_allowed(const char *name);
static void license_mark_listed(struct license_reader *reader, const struct se_license_entry *names, size_t name_count);
static void license_drop_items(struct se_license_table *table);
static int license_collect_others(struct license_reader *reader, int index_read);

/*
 * Reads one directory of licenses into a table.
 *
 * The items come from the index, the others from the names of the
 * directory that no kept item names.
 */
int
se_license_table_read(
	struct se_license_table *table,
	const char *index,
	size_t length,
	const struct se_license_entry *entries,
	size_t entry_count)
{
	struct license_reader reader;
	int error;

	/* Starts from an empty table and a reader that holds nothing. */
	memset(table, 0, sizeof(*table));
	memset(&reader, 0, sizeof(reader));
	reader.table = table;

	/* Orders the names of the directory, to find the ones the index gives. */
	error = license_sort_entries(&reader, entries, entry_count);
	if (error != 0)
		return error;

	/* Takes the items and the names of no item into the table. */
	error = license_read_table(&reader, index, length);

	/* Frees what the reading alone used. */
	free(reader.seen);
	free(reader.block.keys);

	/* Leaves nothing behind for the caller when the reading failed. */
	if (error != 0) {
		se_license_table_free(table);
		return error;
	}

	/* Succeeded: the table holds the directory. */
	return 0;
}

/*
 * Frees what a table holds and leaves it empty.
 */
void
se_license_table_free(
	struct se_license_table *table)
{
	/* Frees the items with their lists of names. */
	license_drop_items(table);

	/* Frees the other names and the strings they and the items point into. */
	free(table->others);
	free(table->names);
	free(table->text);

	/* Leaves the table empty, so that freeing it again does nothing. */
	memset(table, 0, sizeof(*table));
}

/*
 * Tells whether two items are shown as one.
 *
 * Every field a person sees must agree, and so must the bytes of the texts.
 */
int
se_license_item_same(
	const struct se_license_item *item,
	const struct se_license_text *texts,
	const struct se_license_item *other,
	const struct se_license_text *other_texts)
{
	size_t i;
	int compared;

	/* The names shown must be the same. */
	compared = strcmp(item->name, other->name);
	if (compared != 0)
		return 0;

	/* The versions must be the same. */
	compared = strcmp(item->version, other->version);
	if (compared != 0)
		return 0;

	/* The license expressions must be the same. */
	compared = strcmp(item->license, other->license);
	if (compared != 0)
		return 0;

	/* The pages of the origin must be the same. */
	compared = strcmp(item->www, other->www);
	if (compared != 0)
		return 0;

	/* The sentences the licenses require must be the same. */
	compared = strcmp(item->note, other->note);
	if (compared != 0)
		return 0;

	/* An item with extra files keeps its own line. */
	if (item->extra_count != 0 || other->extra_count != 0)
		return 0;

	/* The items must have as many texts as each other. */
	if (item->file_count != other->file_count)
		return 0;

	/* Compares the texts pair by pair; a text that was not read agrees with none. */
	for (i = 0; i < item->file_count; i++) {
		if (texts[i].bytes == NULL || other_texts[i].bytes == NULL)
			return 0;

		/* Texts of different lengths differ. */
		if (texts[i].length != other_texts[i].length)
			return 0;

		/* Compares the bytes of the two texts. */
		compared = memcmp(texts[i].bytes, other_texts[i].bytes, texts[i].length);
		if (compared != 0)
			return 0;
	}

	/* Succeeded: one line stands for both. */
	return 1;
}

/* Tells whether the bytes can be an index at all: size, encoding, no NUL, no byte order mark. */
static int
license_index_usable(
	const char *bytes,
	size_t length)
{
	const void *nul;
	int compared;
	int valid;

	/* Refuses an index longer than the form allows. */
	if (length > SE_LICENSE_INDEX_MAX)
		return 0;

	/* Refuses a NUL byte, which no text holds. */
	nul = memchr(bytes, '\0', length);
	if (nul != NULL)
		return 0;

	/* Refuses a byte order mark at the start. */
	if (length >= 3) {
		compared = memcmp(bytes, "\xef\xbb\xbf", 3);
		if (compared == 0)
			return 0;
	}

	/* Refuses bytes that are not UTF-8. */
	valid = license_utf8_valid(bytes, length);
	if (!valid)
		return 0;

	/* Succeeded: the bytes may be read line by line. */
	return 1;
}

/* Tells whether the bytes are UTF-8: no overlong form, no surrogate, nothing above U+10FFFF. */
static int
license_utf8_valid(
	const char *bytes,
	size_t length)
{
	const unsigned char *next;
	const unsigned char *end;
	unsigned char lead;
	unsigned char low;
	unsigned char high;
	int follow;
	int i;

	/* Walks the bytes as unsigned values. */
	next = (const unsigned char *)bytes;
	end = next + length;

	/* Checks one character after another. */
	while (next < end) {
		lead = *next;
		next++;

		/* One byte of ASCII is a whole character. */
		if (lead < 0x80)
			continue;

		/* The first byte says how many follow and what the second may be. */
		low = 0x80;
		high = 0xbf;
		if (lead >= 0xc2 && lead <= 0xdf) {
			follow = 1;
		} else if (lead >= 0xe0 && lead <= 0xef) {
			follow = 2;
			if (lead == 0xe0)
				low = 0xa0;

			/* After 0xed, a second byte above 0x9f would name a surrogate. */
			if (lead == 0xed)
				high = 0x9f;
		} else if (lead >= 0xf0 && lead <= 0xf4) {
			follow = 3;
			if (lead == 0xf0)
				low = 0x90;

			/* After 0xf4, a second byte above 0x8f would pass U+10FFFF. */
			if (lead == 0xf4)
				high = 0x8f;
		} else {
			return 0;
		}

		/* A character cut short by the end of the bytes is wrong. */
		if (end - next < follow)
			return 0;

		/* The second byte keeps to the narrowed range. */
		if (*next < low || *next > high)
			return 0;

		/* Goes past the second byte. */
		next++;

		/* The bytes after it are plain continuation bytes. */
		for (i = 1; i < follow; i++) {
			if ((*next & 0xc0) != 0x80)
				return 0;

			/* Goes past the continuation byte. */
			next++;
		}
	}

	/* Succeeded: every byte belongs to a character. */
	return 1;
}

/* Fills the table of a reader whose names are listed; returns 0 or ENOMEM. */
static int
license_read_table(
	struct license_reader *reader,
	const char *index,
	size_t length)
{
	struct se_license_table *table;
	struct license_seen *own;
	int usable;
	int given;
	int error;

	/* The table being filled. */
	table = reader->table;

	/* An index that is not there, or is a link or unreadable, is not used. */
	usable = 1;
	if (index == NULL)
		usable = 0;

	/* Finds what the directory says the index is. */
	own = license_find(reader, SE_LICENSE_INDEX_NAME);
	if (own != NULL && own->entry->kind != SE_LICENSE_FILE)
		usable = 0;

	/* Refuses an index whose bytes are not the text of an index. */
	if (usable)
		usable = license_index_usable(index, length);

	/* Keeps a copy of the text, which the items' strings will point into. */
	if (usable) {
		table->text = malloc(length + 1);
		if (table->text == NULL)
			return ENOMEM;

		/* Copies the index and ends the copy as a string. */
		memcpy(table->text, index, length);
		table->text[length] = '\0';
	}

	/* Takes the items; too many of them make the whole index unusable. */
	if (usable) {
		error = license_read_lines(reader, length);
		if (error == E2BIG) {
			license_drop_items(table);
			table->dropped_count = 0;
		} else if (error != 0) {
			return error;
		}
	}

	/* An index with no item left is no index, and its copy is not needed. */
	table->indexed = 1;
	if (table->item_count == 0) {
		table->indexed = 0;
		license_drop_items(table);
		free(table->text);
		table->text = NULL;
	}

	/* Reports the names that no item holds, knowing whether the index was read. */
	given = 0;
	if (index != NULL)
		given = 1;

	/* Collects the names of no item into the table. */
	error = license_collect_others(reader, given);
	if (error != 0)
		return error;

	/* Succeeded: the table is filled. */
	return 0;
}

/* Lists the names of the directory in the order of their bytes. */
static int
license_sort_entries(
	struct license_reader *reader,
	const struct se_license_entry *entries,
	size_t entry_count)
{
	size_t i;

	/* A directory that holds nothing needs no list. */
	if (entry_count == 0)
		return 0;

	/* Allocates one element for each name. */
	reader->seen = calloc(entry_count, sizeof(*reader->seen));
	if (reader->seen == NULL)
		return ENOMEM;

	/* Takes every name, not yet named by any block. */
	for (i = 0; i < entry_count; i++)
		reader->seen[i].entry = &entries[i];

	/* Keeps the number of names listed. */
	reader->seen_count = entry_count;

	/* Orders them, so that a name of the index is found quickly. */
	qsort(reader->seen, reader->seen_count, sizeof(*reader->seen), license_compare_seen);

	/* Succeeded: the names are in order. */
	return 0;
}

/* Orders two names of the directory by their bytes. */
static int
license_compare_seen(
	const void *left,
	const void *right)
{
	const struct license_seen *first;
	const struct license_seen *second;
	int compared;

	/* Compares the names of the two elements. */
	first = left;
	second = right;
	compared = strcmp(first->entry->name, second->entry->name);

	/* Reports which name comes first. */
	return compared;
}

/* Compares a name looked for with a name of the directory. */
static int
license_compare_name(
	const void *name,
	const void *seen)
{
	const struct license_seen *element;
	int compared;

	/* Compares the name with the element's. */
	element = seen;
	compared = strcmp(name, element->entry->name);

	/* Reports on which side of the element the name lies. */
	return compared;
}

/* Finds a name of the directory; NULL when the directory does not hold it. */
static struct license_seen *
license_find(
	struct license_reader *reader,
	const char *name)
{
	struct license_seen *found;

	/* Nothing is found in an empty directory. */
	if (reader->seen_count == 0)
		return NULL;

	/* Searches the ordered names. */
	found = bsearch(name, reader->seen, reader->seen_count, sizeof(*reader->seen), license_compare_name);

	/* Reports the element, or NULL. */
	return found;
}

/* Cuts the copy of the index into lines and takes the items they make. */
static int
license_read_lines(
	struct license_reader *reader,
	size_t length)
{
	char *line;
	char *stop;
	char *next;
	char *end;
	int error;

	/* Starts at the first byte of the copy. */
	line = reader->table->text;
	end = line + length;

	/* Takes one line after another; the last one may lack its newline. */
	while (line < end) {
		/* Cuts off the line at its newline. */
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL) {
			stop = end;
			next = end;
		} else {
			next = stop + 1;
		}

		/* Ends the line as a string. */
		*stop = '\0';

		/* An empty line ends an item, a comment says nothing, the rest is the item's. */
		error = 0;
		if (stop == line) {
			error = license_end_block(reader);
		} else if (line[0] != '#') {
			error = license_read_line(reader, line, (size_t)(stop - line));
		}

		/* Stops the reading at a failure of the line. */
		if (error != 0)
			return error;

		/* Goes on after the newline. */
		line = next;
	}

	/* The end of the index ends the last item. */
	error = license_end_block(reader);
	if (error != 0)
		return error;

	/* Succeeded: every item that is right is in the table. */
	return 0;
}

/* Takes one line of an item; a wrong line makes its item wrong. */
static int
license_read_line(
	struct license_reader *reader,
	char *line,
	size_t length)
{
	struct license_block *block;
	unsigned char byte;
	char *equals;
	char *value;
	size_t i;
	int compared;
	int error;
	int key;

	/* The block now has a line of its own, so it counts as an item. */
	block = &reader->block;
	block->started = 1;

	/* A block already wrong needs no further reading. */
	if (block->faulty)
		return 0;

	/* Refuses a line longer than the form allows. */
	if (length > SE_LICENSE_LINE_MAX) {
		block->faulty = 1;
		return 0;
	}

	/* Refuses a control character, a tab and a carriage return among them. */
	for (i = 0; i < length; i++) {
		byte = (unsigned char)line[i];
		if (byte < 0x20 || byte == 0x7f) {
			block->faulty = 1;
			return 0;
		}
	}

	/* Refuses a line with no = and one with nothing before it. */
	equals = strchr(line, '=');
	if (equals == NULL || equals == line) {
		block->faulty = 1;
		return 0;
	}

	/* Splits at the first =; a later one belongs to the value. */
	*equals = '\0';
	value = equals + 1;

	/* Remembers the key, to find one given twice. */
	error = license_add_key(block, line);
	if (error != 0)
		return error;

	/* Keeps the value of a key the reader knows. */
	for (key = 0; key < LICENSE_KEYS; key++) {
		compared = strcmp(line, license_key_names[key]);
		if (compared == 0)
			block->values[key] = value;
	}

	/* Succeeded: the line is part of the item. */
	return 0;
}

/* Adds a key to the keys of the block. */
static int
license_add_key(
	struct license_block *block,
	const char *key)
{
	const char **keys;
	size_t room;

	/* Grows the list when it is full. */
	if (block->key_count == block->key_room) {
		room = block->key_room * 2 + 8;
		keys = realloc(block->keys, room * sizeof(*keys));
		if (keys == NULL)
			return ENOMEM;

		/* Takes the longer list into the block. */
		block->keys = keys;
		block->key_room = room;
	}

	/* Appends the key. */
	block->keys[block->key_count] = key;
	block->key_count++;

	/* Succeeded: the key is on the list. */
	return 0;
}

/* Ends the block being read: keeps its item if it is right, and starts the next. */
static int
license_end_block(
	struct license_reader *reader)
{
	struct license_block *block;
	int repeats;
	int error;
	int key;

	/* Empty lines and comments alone make no item. */
	block = &reader->block;
	if (!block->started)
		return 0;

	/* Counts the item, right or wrong, and refuses one too many. */
	block->number++;
	if (block->number > SE_LICENSE_ITEM_MAX)
		return E2BIG;

	/* A key given twice makes the item wrong. */
	if (!block->faulty) {
		repeats = license_key_repeats(block);
		if (repeats)
			block->faulty = 1;
	}

	/* Keeps the item of a block with no wrong line; EINVAL says it is dropped. */
	error = EINVAL;
	if (!block->faulty)
		error = license_take_item(reader);

	/*
	 * Counts a dropped item; the count stays within the limit on blocks
	 * checked above.  Only a lack of memory stops the reading.
	 */
	if (error == EINVAL) {
		reader->table->dropped_count++;
	} else if (error != 0) {
		return error;
	}

	/* Empties the block for the next item. */
	for (key = 0; key < LICENSE_KEYS; key++)
		block->values[key] = NULL;

	/* Forgets the keys and the state of the block. */
	block->key_count = 0;
	block->started = 0;
	block->faulty = 0;

	/* Succeeded: the block is done. */
	return 0;
}

/* Tells whether a key of the block is there twice. */
static int
license_key_repeats(
	struct license_block *block)
{
	size_t i;
	int compared;

	/* One key cannot repeat. */
	if (block->key_count < 2)
		return 0;

	/* Orders the keys, so that two alike stand together. */
	qsort(block->keys, block->key_count, sizeof(*block->keys), license_compare_key);

	/* Compares each key with the one before it. */
	for (i = 1; i < block->key_count; i++) {
		compared = strcmp(block->keys[i - 1], block->keys[i]);
		if (compared == 0)
			return 1;
	}

	/* Reports that every key is there once. */
	return 0;
}

/* Orders two keys by their bytes. */
static int
license_compare_key(
	const void *left,
	const void *right)
{
	const char *const *first;
	const char *const *second;
	int compared;

	/* Compares the two keys. */
	first = left;
	second = right;
	compared = strcmp(*first, *second);

	/* Reports which key comes first. */
	return compared;
}

/*
 * Puts the item of a block into the table.  Returns EINVAL, adding nothing,
 * when a key or a file of it is wrong, and ENOMEM.
 */
static int
license_take_item(
	struct license_reader *reader)
{
	struct license_block *block;
	struct se_license_table *table;
	struct se_license_item item;
	struct se_license_item *items;
	int blank;
	int error;

	/* The block read, and the table that takes its item. */
	block = &reader->block;
	table = reader->table;

	/* The name, the license and the list of texts must be given. */
	if (block->values[LICENSE_KEY_NAME] == NULL ||
	    block->values[LICENSE_KEY_LICENSE] == NULL ||
	    block->values[LICENSE_KEY_FILES] == NULL)
		return EINVAL;

	/* The name must say something. */
	blank = license_value_blank(block->values[LICENSE_KEY_NAME]);
	if (blank)
		return EINVAL;

	/* The license must say something. */
	blank = license_value_blank(block->values[LICENSE_KEY_LICENSE]);
	if (blank)
		return EINVAL;

	/* A note may be left out, but one that is given must say something. */
	if (block->values[LICENSE_KEY_NOTE] != NULL) {
		blank = license_value_blank(block->values[LICENSE_KEY_NOTE]);
		if (blank)
			return EINVAL;
	}

	/* Fills the fields, with "" for those the index leaves out. */
	memset(&item, 0, sizeof(item));
	item.name = block->values[LICENSE_KEY_NAME];
	item.license = block->values[LICENSE_KEY_LICENSE];
	item.version = "";
	if (block->values[LICENSE_KEY_VERSION] != NULL)
		item.version = block->values[LICENSE_KEY_VERSION];

	/* The page of the origin, when one is given. */
	item.www = "";
	if (block->values[LICENSE_KEY_WWW] != NULL)
		item.www = block->values[LICENSE_KEY_WWW];

	/* The sentence the license requires, when one is given. */
	item.note = "";
	if (block->values[LICENSE_KEY_NOTE] != NULL)
		item.note = block->values[LICENSE_KEY_NOTE];

	/* Takes the texts, which the directory must hold. */
	error = license_take_names(reader, block->values[LICENSE_KEY_FILES], &item.files, &item.file_count);

	/* Takes the files beside them, which the directory must hold too. */
	if (error == 0 && block->values[LICENSE_KEY_EXTRA] != NULL)
		error = license_take_names(reader, block->values[LICENSE_KEY_EXTRA], &item.extras, &item.extra_count);

	/* A wrong name or a lack of memory leaves nothing of the item. */
	if (error != 0) {
		free(item.files);
		free(item.extras);
		return error;
	}

	/* Makes room for the item. */
	items = realloc(table->items, (table->item_count + 1) * sizeof(*items));
	if (items == NULL) {
		free(item.files);
		free(item.extras);
		return ENOMEM;
	}

	/* Takes the longer array into the table. */
	table->items = items;

	/* Adds the item; the files it names are no longer files of no item. */
	table->items[table->item_count] = item;
	table->item_count++;
	license_mark_listed(reader, item.files, item.file_count);
	license_mark_listed(reader, item.extras, item.extra_count);

	/* Succeeded: the item is in the table. */
	return 0;
}

/* Tells whether a value is empty or holds only spaces. */
static int
license_value_blank(
	const char *value)
{
	size_t length;

	/* Counts the spaces the value begins with. */
	length = strspn(value, " ");

	/* A value of nothing but spaces says nothing. */
	if (value[length] == '\0')
		return 1;

	/* Reports that the value says something. */
	return 0;
}

/*
 * Splits a value into the names of files and looks each up in the
 * directory.  Returns EINVAL for a name that may not be written, is not
 * there or stands twice in the item, and ENOMEM; the caller frees *names
 * in both cases.
 */
static int
license_take_names(
	struct license_reader *reader,
	char *value,
	struct se_license_entry **names,
	size_t *name_count)
{
	struct license_seen *found;
	char *name;
	char *next;
	size_t count;
	size_t i;
	int allowed;

	/* Counts the words between the spaces. */
	count = 0;
	for (i = 0; value[i] != '\0'; i++) {
		if (value[i] != ' ' &&
		    (i == 0 ||
		     value[i - 1] == ' '))
			count++;
	}

	/* An empty list names nothing. */
	if (count == 0)
		return 0;

	/* Allocates one element for each name. */
	*names = calloc(count, sizeof(**names));
	if (*names == NULL)
		return ENOMEM;

	/* Cuts the value at the spaces and checks each name. */
	next = value;
	for (i = 0; i < count; i++) {
		while (*next == ' ')
			next++;

		/* The name begins here. */
		name = next;
		while (*next != ' ' && *next != '\0')
			next++;

		/* Ends the name at the space after it. */
		if (*next == ' ') {
			*next = '\0';
			next++;
		}

		/* Refuses a name that is not one of the directory's own files. */
		allowed = license_name_allowed(name);
		if (!allowed)
			return EINVAL;

		/* Refuses a file that the directory does not hold. */
		found = license_find(reader, name);
		if (found == NULL)
			return EINVAL;

		/* Refuses a name that the item has given already. */
		if (found->block == reader->block.number)
			return EINVAL;

		/* Remembers that this item has given the name. */
		found->block = reader->block.number;

		/* Adds the name with what the directory says it is. */
		(*names)[i].name = name;
		(*names)[i].kind = found->entry->kind;
		(*name_count)++;
	}

	/* Succeeded: every name is a file of the directory. */
	return 0;
}

/* Tells whether a name may stand in files or extra: a plain name, not the index. */
static int
license_name_allowed(
	const char *name)
{
	const char *slash;
	int compared;

	/* Refuses a path: the files are in the directory itself. */
	slash = strchr(name, '/');
	if (slash != NULL)
		return 0;

	/* Refuses the directory itself. */
	compared = strcmp(name, ".");
	if (compared == 0)
		return 0;

	/* Refuses the directory above. */
	compared = strcmp(name, "..");
	if (compared == 0)
		return 0;

	/* Refuses the index, which is not a license text. */
	compared = strcmp(name, SE_LICENSE_INDEX_NAME);
	if (compared == 0)
		return 0;

	/* Succeeded: the name may be written. */
	return 1;
}

/* Marks the names of an item that was kept. */
static void
license_mark_listed(
	struct license_reader *reader,
	const struct se_license_entry *names,
	size_t name_count)
{
	struct license_seen *found;
	size_t i;

	/* Every name of a kept item was found when it was taken. */
	for (i = 0; i < name_count; i++) {
		found = license_find(reader, names[i].name);
		if (found != NULL)
			found->listed = 1;
	}
}

/* Frees the items of a table and their lists of names. */
static void
license_drop_items(
	struct se_license_table *table)
{
	size_t i;

	/* Frees the lists of each item. */
	for (i = 0; i < table->item_count; i++) {
		free(table->items[i].files);
		free(table->items[i].extras);
	}

	/* Frees the array and leaves the table with no item. */
	free(table->items);
	table->items = NULL;
	table->item_count = 0;
}

/*
 * Fills the others of the table with the names that no item holds, or with
 * every name when there is no index.  index_read tells whether the caller
 * had the bytes of the index; an index that is a file but was not read is
 * reported as unreadable.
 */
static int
license_collect_others(
	struct license_reader *reader,
	int index_read)
{
	struct se_license_table *table;
	struct license_seen *seen;
	struct se_license_entry *other;
	char *next;
	size_t count;
	size_t bytes;
	size_t length;
	size_t i;
	int compared;

	/* The table the names go into. */
	table = reader->table;

	/* Counts the names to report and the bytes they take. */
	count = 0;
	bytes = 0;
	for (i = 0; i < reader->seen_count; i++) {
		seen = &reader->seen[i];
		compared = strcmp(seen->entry->name, SE_LICENSE_INDEX_NAME);
		if (table->indexed &&
		    (seen->listed ||
		     compared == 0))
			continue;
		count++;
		bytes += strlen(seen->entry->name) + 1;
	}

	/* Nothing to report leaves the list empty. */
	if (count == 0)
		return 0;

	/* Allocates the list. */
	table->others = calloc(count, sizeof(*table->others));
	if (table->others == NULL)
		return ENOMEM;

	/* Allocates the room for the copies of the names. */
	table->names = malloc(bytes);
	if (table->names == NULL)
		return ENOMEM;

	/* Copies each name that no item holds, in the order of the names. */
	next = table->names;
	for (i = 0; i < reader->seen_count; i++) {
		seen = &reader->seen[i];
		compared = strcmp(seen->entry->name, SE_LICENSE_INDEX_NAME);
		if (table->indexed &&
		    (seen->listed ||
		     compared == 0))
			continue;

		/* Copies the name and what it is into the list. */
		length = strlen(seen->entry->name) + 1;
		memcpy(next, seen->entry->name, length);
		other = &table->others[table->other_count];
		other->name = next;
		other->kind = seen->entry->kind;
		next += length;
		table->other_count++;

		/* An index file the caller could not read is shown as unreadable. */
		if (compared == 0 &&
		    !index_read &&
		    other->kind == SE_LICENSE_FILE)
			other->kind = SE_LICENSE_UNREADABLE;
	}

	/* Succeeded: the names of no item are reported. */
	return 0;
}
