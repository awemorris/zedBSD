/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form of the browser's bookmarks and the changes made to them (see
 * bookmark.h).  The items are kept in one array, a folder before what is in
 * it and one folder's items in their order, which is also the order of the
 * file's lines.
 */

#include "shell/bookmark.h"

#include "shell/history.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The start of a bookmarks file's header, and its length. */
#define BOOKMARK_MAGIC		"keiland-bookmarks "
#define BOOKMARK_MAGIC_LENGTH	18U

/* The largest id. */
#define BOOKMARK_ID_MOST	0x7fffffffU

/* The most fields a line has, and the fields of a folder's and a page's line. */
#define BOOKMARK_FIELDS_MOST	6U
#define BOOKMARK_FIELDS_FOLDER	5U
#define BOOKMARK_FIELDS_PAGE	6U

/* The room of items a list begins with. */
#define BOOKMARK_ROOM_FIRST	64U

/* The room the header's line needs at most. */
#define BOOKMARK_HEADER_MAX	128U

/* Where an id that is not there is found. */
#define BOOKMARK_NONE		((size_t)-1)

/* An id and where its item is, sorted by id for looking up. */
struct bookmark_slot {
	uint32_t id;
	size_t index;
};

/* What is known of the tree of a list: the ids, each item's depth, and which are one item or in it. */
struct bookmark_tree {
	struct bookmark_slot *slots;
	uint8_t *depth;
	uint8_t *under;
};

static int bookmark_header(struct bookmark_list *list, const char *data, size_t length, size_t *used);
static int bookmark_number(const char *start, const char *end, uint64_t most, uint64_t *value);
static int bookmark_url_fits(const char *url, size_t length);
static char *bookmark_copy(const char *start, size_t length);
static char *bookmark_title_copy(const char *title, size_t length);
static int bookmark_parse_line(struct bookmark_list *list, const char *line, size_t length);
static int bookmark_reserve(struct bookmark_list *list);
static int bookmark_settle(struct bookmark_list *list);
static int bookmark_slots(const struct bookmark_list *list, struct bookmark_slot **slots);
static size_t bookmark_slot_find(const struct bookmark_slot *slots, size_t count, uint32_t id);
static int bookmark_slot_order(const void *first, const void *second);
static int bookmark_tree_read(const struct bookmark_list *list, uint32_t id, struct bookmark_tree *tree);
static void bookmark_tree_release(struct bookmark_tree *tree);
static size_t bookmark_index_of(const struct bookmark_list *list, uint32_t id);
static unsigned bookmark_depth_at(const struct bookmark_list *list, size_t index);
static int bookmark_parent_check(const struct bookmark_list *list, uint32_t parent);
static int bookmark_place(const struct bookmark_list *list, uint32_t parent, uint32_t before, size_t *position);
static int bookmark_add(struct bookmark_list *list, struct bookmark_change *change);
static int bookmark_edit(struct bookmark_list *list, const struct bookmark_change *change);
static int bookmark_move(struct bookmark_list *list, const struct bookmark_change *change);
static int bookmark_remove(struct bookmark_list *list, const struct bookmark_change *change);
static void bookmark_item_release(struct bookmark *item);

/*
 * Reads a file's bytes into a list.
 */
int
bookmark_parse(
	struct bookmark_list *list,
	const char *data,
	size_t length)
{
	const char *line;
	const char *newline;
	size_t used;
	size_t line_length;
	int error;

	/* An empty file is an empty tree. */
	list->next_id = 1U;
	if (length == 0U)
		return 0;

	/* The header says the version, the next id and what is shown. */
	error = bookmark_header(list, data, length, &used);
	if (error != 0)
		return error;

	/* Reads the lines one by one; one with no end is not read. */
	line = data + used;
	while (line < data + length) {
		newline = memchr(line, '\n', (size_t)(data + length - line));
		if (newline == NULL) {
			list->skipped++;
			break;
		}

		/* Takes one line. */
		line_length = (size_t)(newline - line);
		error = bookmark_parse_line(list, line, line_length);
		if (error != 0)
			return error;

		/* Goes on to the next line. */
		line = newline + 1;
	}

	/* Leaves out what does not fit the tree. */
	error = bookmark_settle(list);
	if (error != 0)
		return error;

	/* Succeeded: the tree is read. */
	return 0;
}

/*
 * Writes a list as a whole file's bytes.
 */
int
bookmark_text(
	const struct bookmark_list *list,
	char **text,
	size_t *length)
{
	const struct bookmark *item;
	char header[BOOKMARK_HEADER_MAX];
	char *out;
	size_t total;
	size_t used;
	size_t i;
	int written;

	/* The header comes first. */
	written = snprintf(header, sizeof(header), BOOKMARK_MAGIC "%u %llu %d %u %u\n", BOOKMARK_VERSION,
	    (unsigned long long)list->generation, list->bar, (unsigned)list->last_folder, (unsigned)list->next_id);
	if (written < 0 || (size_t)written >= sizeof(header))
		return ENOMEM;

	/* Counts the whole length before asking for the room once. */
	total = (size_t)written;
	for (i = 0U; i < list->count; i++) {
		item = &list->items[i];
		if (item->url == NULL)
			written = snprintf(NULL, 0U, "F\t%u\t%u\t%lld\t%s\n", (unsigned)item->id, (unsigned)item->parent, (long long)item->added_ms, item->title);
		else
			written = snprintf(NULL, 0U, "B\t%u\t%u\t%lld\t%s\t%s\n", (unsigned)item->id, (unsigned)item->parent, (long long)item->added_ms, item->url, item->title);

		/* Adds the line's length. */
		total += (size_t)written;
	}

	/* Holds all the lines at once. */
	out = malloc(total + 1U);
	if (out == NULL)
		return ENOMEM;

	/* Writes the header and then a line per item. */
	used = strlen(header);
	memcpy(out, header, used);
	for (i = 0U; i < list->count; i++) {
		item = &list->items[i];
		if (item->url == NULL)
			written = snprintf(out + used, total + 1U - used, "F\t%u\t%u\t%lld\t%s\n", (unsigned)item->id, (unsigned)item->parent, (long long)item->added_ms, item->title);
		else
			written = snprintf(out + used, total + 1U - used, "B\t%u\t%u\t%lld\t%s\t%s\n", (unsigned)item->id, (unsigned)item->parent, (long long)item->added_ms, item->url, item->title);

		/* Goes past the line written. */
		used += (size_t)written;
	}

	/* Ends the bytes. */
	out[used] = '\0';

	/* Succeeded: the bytes are the caller's. */
	*text = out;
	*length = used;
	return 0;
}

/*
 * Makes one change.
 */
int
bookmark_apply(
	struct bookmark_list *list,
	struct bookmark_change *change)
{
	int error;

	/* Each kind of change is its own work. */
	error = EINVAL;
	switch (change->kind) {
	case BOOKMARK_ADD:
		error = bookmark_add(list, change);
		break;
	case BOOKMARK_EDIT:
		error = bookmark_edit(list, change);
		break;
	case BOOKMARK_MOVE:
		error = bookmark_move(list, change);
		break;
	case BOOKMARK_REMOVE:
		error = bookmark_remove(list, change);
		break;
	case BOOKMARK_BAR:
		if (change->bar == 0 || change->bar == 1) {
			list->bar = change->bar;
			error = 0;
		}

		break;
	default:
		break;
	}

	/* Reports why the change could not be made. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Gives the bookmark or folder of an id.
 */
const struct bookmark *
bookmark_find(
	const struct bookmark_list *list,
	uint32_t id)
{
	size_t index;

	/* The root has no item. */
	index = bookmark_index_of(list, id);
	if (index == BOOKMARK_NONE)
		return NULL;

	/* Succeeded: the item. */
	return &list->items[index];
}

/*
 * Gives the first bookmark of a URL.
 */
const struct bookmark *
bookmark_of_url(
	const struct bookmark_list *list,
	const char *url)
{
	size_t i;
	int same;

	/* Folders have no URL. */
	for (i = 0U; i < list->count; i++) {
		if (list->items[i].url == NULL)
			continue;

		/* Compares the two URLs. */
		same = strcmp(list->items[i].url, url);
		if (same == 0)
			return &list->items[i];
	}

	/* Failed: no bookmark of it. */
	return NULL;
}

/*
 * Frees what a list holds.
 */
void
bookmark_release(
	struct bookmark_list *list)
{
	size_t i;

	/* Frees each item's texts, then the items. */
	for (i = 0U; i < list->count; i++)
		bookmark_item_release(&list->items[i]);

	/* Frees the array and empties the list. */
	free(list->items);
	memset(list, 0, sizeof(*list));
}

/* Reads the header's line and gives where the other lines begin; a file without one is counted and read as lines. */
static int
bookmark_header(
	struct bookmark_list *list,
	const char *data,
	size_t length,
	size_t *used)
{
	uint64_t value[4];
	const char *newline;
	const char *start;
	const char *space;
	const char *end;
	uint64_t version;
	size_t i;
	int number;
	int same;

	/* A file that does not begin as one is read line by line, and counts as damaged. */
	*used = 0U;
	same = 1;
	if (length >= BOOKMARK_MAGIC_LENGTH)
		same = memcmp(data, BOOKMARK_MAGIC, BOOKMARK_MAGIC_LENGTH);

	/* A file of another name is not read, and counts as skipped. */
	if (same != 0) {
		list->skipped++;
		return 0;
	}

	/* Another version is neither read nor written over. */
	newline = memchr(data, '\n', length);
	end = newline;
	if (end == NULL)
		end = data + length;

	/* The version follows the name. */
	start = data + BOOKMARK_MAGIC_LENGTH;
	space = start;
	while (space < end && *space != ' ')
		space++;

	/* Takes only the version this program writes. */
	number = bookmark_number(start, space, UINT64_MAX, &version);
	if (!number || version != BOOKMARK_VERSION)
		return ENOTSUP;

	/* A header cut off before its end is damaged. */
	if (newline == NULL) {
		list->skipped++;
		*used = length;
		return 0;
	}

	/* The items begin after the header. */
	*used = (size_t)(newline + 1 - data);

	/* The generation, the bar, the last folder and the next id. */
	for (i = 0U; i < 4U; i++) {
		if (space >= end) {
			list->skipped++;
			return 0;
		}

		/* Takes the next number. */
		start = space + 1;
		space = start;
		while (space < end && *space != ' ')
			space++;

		/* A header with a number that cannot be read counts as skipped. */
		number = bookmark_number(start, space, UINT64_MAX, &value[i]);
		if (!number) {
			list->skipped++;
			return 0;
		}
	}

	/* The numbers of the header. */
	list->generation = value[0];
	if (value[1] == 1U)
		list->bar = 1;

	/* A last folder or next id beyond the most is not taken. */
	if (value[2] <= BOOKMARK_ID_MOST)
		list->last_folder = (uint32_t)value[2];

	/* A next id of zero, or beyond the most, is not taken. */
	if (value[3] > 0U && value[3] <= BOOKMARK_ID_MOST)
		list->next_id = (uint32_t)value[3];

	/* Succeeded: the header is read. */
	return 0;
}

/* Reads the digits from start to end as a number of at most most. */
static int
bookmark_number(
	const char *start,
	const char *end,
	uint64_t most,
	uint64_t *value)
{
	const char *scan;
	uint64_t total;
	uint64_t digit;

	/* No digits are no number. */
	if (start >= end)
		return 0;

	/* Takes every byte as a digit, without going past the most. */
	total = 0U;
	for (scan = start; scan < end; scan++) {
		if (*scan < '0' || *scan > '9')
			return 0;

		/* Refuses a number above the most. */
		digit = (uint64_t)(*scan - '0');
		if (total > (most - digit) / 10U)
			return 0;

		/* Takes the digit in. */
		total = total * 10U + digit;
	}

	/* Succeeded: the number. */
	*value = total;
	return 1;
}

/* Tells whether a URL is not empty, short enough and holds no control byte. */
static int
bookmark_url_fits(
	const char *url,
	size_t length)
{
	size_t i;
	unsigned char byte;

	/* Refuses an empty URL and one longer than a line takes. */
	if (length == 0U || length > HISTORY_URL_MAX)
		return 0;

	/* Refuses a byte that would break a line. */
	for (i = 0U; i < length; i++) {
		byte = (unsigned char)url[i];
		if (byte < 0x20U || byte == 0x7fU)
			return 0;
	}

	/* Succeeded: it fits. */
	return 1;
}

/* Copies length bytes and ends them. */
static char *
bookmark_copy(
	const char *start,
	size_t length)
{
	char *copy;

	/* The bytes and their end. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;

	/* Ends the copy. */
	memcpy(copy, start, length);
	copy[length] = '\0';

	/* Succeeded: the copy is the caller's. */
	return copy;
}

/* Copies a title made clean the way a line holds it. */
static char *
bookmark_title_copy(
	const char *title,
	size_t length)
{
	char cleaned[HISTORY_TITLE_MAX];
	char *copy;
	char *result;
	size_t cleaned_length;

	/* The title as its own string. */
	copy = bookmark_copy(title, length);
	if (copy == NULL)
		return NULL;

	/* Cleans it as a line holds it. */
	history_title_clean(copy, cleaned, sizeof(cleaned));
	free(copy);

	/* Keeps the cleaned title. */
	cleaned_length = strlen(cleaned);
	result = bookmark_copy(cleaned, cleaned_length);

	/* Succeeded: the caller's copy, or NULL without memory. */
	return result;
}

/* Reads one line, without its newline, into a list; a line that cannot be read is counted. */
static int
bookmark_parse_line(
	struct bookmark_list *list,
	const char *line,
	size_t length)
{
	const char *field[BOOKMARK_FIELDS_MOST];
	size_t size[BOOKMARK_FIELDS_MOST];
	struct bookmark *item;
	const char *start;
	const char *tab;
	const char *end;
	uint64_t id;
	uint64_t parent;
	uint64_t added;
	char *url;
	char *title;
	size_t most;
	size_t fields;
	int number_id;
	int number_parent;
	int number_added;
	int fits;
	int page;
	int error;

	/* The kind says how many fields a line has. */
	most = 0U;
	if (length >= 2U && line[1] == '\t') {
		if (line[0] == 'F')
			most = BOOKMARK_FIELDS_FOLDER;

		/* A page's line has one field more. */
		if (line[0] == 'B')
			most = BOOKMARK_FIELDS_PAGE;
	}

	/* A line of neither kind is skipped. */
	if (most == 0U) {
		list->skipped++;
		return 0;
	}

	/* Cuts the line at its tabs; the last field takes the rest. */
	end = line + length;
	start = line;
	fields = 0U;
	while (fields < most - 1U) {
		tab = memchr(start, '\t', (size_t)(end - start));
		if (tab == NULL)
			break;

		/* Takes the field and goes past its tab. */
		field[fields] = start;
		size[fields] = (size_t)(tab - start);
		fields++;
		start = tab + 1;
	}

	/* The last field ends with the line. */
	field[fields] = start;
	size[fields] = (size_t)(end - start);
	fields++;
	if (fields != most) {
		list->skipped++;
		return 0;
	}

	/* The id, the parent and the moment are numbers; a page's URL fits. */
	id = 0U;
	parent = 0U;
	added = 0U;
	number_id = bookmark_number(field[1], field[1] + size[1], BOOKMARK_ID_MOST, &id);
	number_parent = bookmark_number(field[2], field[2] + size[2], BOOKMARK_ID_MOST, &parent);
	number_added = bookmark_number(field[3], field[3] + size[3], INT64_MAX, &added);
	page = 0;
	if (most == BOOKMARK_FIELDS_PAGE)
		page = 1;

	/* Only a page has a URL to check. */
	fits = 1;
	if (page)
		fits = bookmark_url_fits(field[4], size[4]);

	/* A line with a field that cannot be read is skipped. */
	if (!number_id || !number_parent || !number_added || !fits || id == 0U) {
		list->skipped++;
		return 0;
	}

	/* Room for one more, then its texts. */
	error = bookmark_reserve(list);
	if (error != 0)
		return error;

	/* Copies a page's URL. */
	url = NULL;
	if (page) {
		url = bookmark_copy(field[4], size[4]);
		if (url == NULL)
			return ENOMEM;
	}

	/* Copies the title, the last field. */
	title = bookmark_title_copy(field[most - 1U], size[most - 1U]);
	if (title == NULL) {
		free(url);
		return ENOMEM;
	}

	/* Takes the next slot; whether it fits the tree is judged after all lines. */
	item = &list->items[list->count];
	item->id = (uint32_t)id;
	item->parent = (uint32_t)parent;
	item->added_ms = (int64_t)added;
	item->url = url;
	item->title = title;
	list->count++;

	/* Succeeded: the line is read. */
	return 0;
}

/* Makes room for one more item. */
static int
bookmark_reserve(
	struct bookmark_list *list)
{
	struct bookmark *grown;
	size_t room;

	/* There is room already. */
	if (list->count < list->room)
		return 0;

	/* Makes room for twice as many. */
	room = list->room * 2U;
	if (room == 0U)
		room = BOOKMARK_ROOM_FIRST;

	/* Takes a longer array. */
	grown = realloc(list->items, room * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* The list's array from here on. */
	list->items = grown;
	list->room = room;

	/* Succeeded: one more fits. */
	return 0;
}

/*
 * Takes out what does not fit the tree (the second of one id, an item whose
 * folder is not before it or is too deep, and those beyond the most), then
 * sets the folder added to and the next id right.
 */
static int
bookmark_settle(
	struct bookmark_list *list)
{
	struct bookmark_slot *slots;
	uint8_t *depth;
	uint8_t *out;
	const struct bookmark *folder;
	size_t i;
	size_t parent_at;
	size_t kept;
	uint32_t largest;
	int error;

	/* An empty tree has nothing to settle. */
	if (list->count == 0U) {
		list->last_folder = BOOKMARK_ROOT;
		return 0;
	}

	/* The ids in order, and room for each item's depth and whether it goes. */
	error = bookmark_slots(list, &slots);
	if (error != 0)
		return error;

	/* Holds each item's depth, and whether it is left out. */
	depth = calloc(list->count, sizeof(*depth));
	out = calloc(list->count, sizeof(*out));
	if (depth == NULL || out == NULL) {
		free(slots);
		free(depth);
		free(out);
		return ENOMEM;
	}

	/* Every item of an id after its first goes. */
	for (i = 1U; i < list->count; i++) {
		if (slots[i].id == slots[i - 1U].id)
			out[slots[i].index] = 1U;
	}

	/* In the order of the lines: the folder of an item is an earlier folder that stays. */
	kept = 0U;
	for (i = 0U; i < list->count; i++) {
		if (out[i])
			continue;

		/* An item in the root is one folder deep. */
		depth[i] = 1U;
		if (list->items[i].parent != BOOKMARK_ROOT) {
			parent_at = bookmark_slot_find(slots, list->count, list->items[i].parent);
			if (parent_at == BOOKMARK_NONE || parent_at >= i || out[parent_at] ||
			    list->items[parent_at].url != NULL || depth[parent_at] >= BOOKMARK_DEEPEST) {
				out[i] = 1U;
				continue;
			}

			/* One folder deeper than its parent. */
			depth[i] = (uint8_t)(depth[parent_at] + 1U);
		}

		/* Beyond the most items the rest are left out. */
		if (kept >= BOOKMARK_MOST) {
			out[i] = 1U;
			continue;
		}

		/* Counts the item kept. */
		kept++;
	}

	/* The slots and depths are done with. */
	free(slots);
	free(depth);

	/* Moves the ones that stay over the ones that go. */
	kept = 0U;
	largest = 0U;
	for (i = 0U; i < list->count; i++) {
		if (out[i]) {
			bookmark_item_release(&list->items[i]);
			list->skipped++;
			continue;
		}

		/* Finds the largest id kept. */
		if (list->items[i].id > largest)
			largest = list->items[i].id;

		/* Keeps the item in its new place. */
		list->items[kept] = list->items[i];
		kept++;
	}

	/* What is left. */
	list->count = kept;
	free(out);

	/* The folder added to is one that is there, and the next id is new. */
	folder = bookmark_find(list, list->last_folder);
	if (folder == NULL || folder->url != NULL)
		list->last_folder = BOOKMARK_ROOT;

	/* The next id is past every one in use. */
	if (list->next_id <= largest)
		list->next_id = largest + 1U;

	/* Succeeded: the tree holds together. */
	return 0;
}

/* Gives the ids of a list sorted, one of an id with the earlier first; the caller frees them. */
static int
bookmark_slots(
	const struct bookmark_list *list,
	struct bookmark_slot **slots)
{
	struct bookmark_slot *made;
	size_t i;

	/* One slot per item. */
	made = malloc(list->count * sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Takes each item's id and place. */
	for (i = 0U; i < list->count; i++) {
		made[i].id = list->items[i].id;
		made[i].index = i;
	}

	/* Sorts them by id. */
	qsort(made, list->count, sizeof(*made), bookmark_slot_order);

	/* Succeeded: the slots are the caller's. */
	*slots = made;
	return 0;
}

/* Gives where the first item of an id is, or BOOKMARK_NONE. */
static size_t
bookmark_slot_find(
	const struct bookmark_slot *slots,
	size_t count,
	uint32_t id)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The first slot of the id or after it. */
	low = 0U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (slots[middle].id < id)
			low = middle + 1U;
		else
			high = middle;
	}

	/* No slot holds the id. */
	if (low >= count || slots[low].id != id)
		return BOOKMARK_NONE;

	/* Succeeded: the item of it. */
	return slots[low].index;
}

/* Orders two slots by id and then by where they are. */
static int
bookmark_slot_order(
	const void *first,
	const void *second)
{
	const struct bookmark_slot *a;
	const struct bookmark_slot *b;

	/* The two slots. */
	a = first;
	b = second;
	if (a->id < b->id)
		return -1;

	/* The larger id sorts after. */
	if (a->id > b->id)
		return 1;

	/* Of one id, the earlier item sorts first. */
	if (a->index < b->index)
		return -1;

	/* Of one id, the later item sorts after. */
	if (a->index > b->index)
		return 1;

	/* Both are the same. */
	return 0;
}

/*
 * Reads the tree of a list whose folders come before what is in them: each
 * item's depth, and which are the item id or in it (none when id is 0).
 */
static int
bookmark_tree_read(
	const struct bookmark_list *list,
	uint32_t id,
	struct bookmark_tree *tree)
{
	size_t i;
	size_t parent_at;
	int error;

	/* Room for the ids and the two marks. */
	memset(tree, 0, sizeof(*tree));
	error = bookmark_slots(list, &tree->slots);
	if (error != 0)
		return error;

	/* Holds each item's depth and whether it is under the folder. */
	tree->depth = calloc(list->count, sizeof(*tree->depth));
	tree->under = calloc(list->count, sizeof(*tree->under));
	if (tree->depth == NULL || tree->under == NULL) {
		bookmark_tree_release(tree);
		return ENOMEM;
	}

	/* A folder is read before what is in it, so one pass is enough. */
	for (i = 0U; i < list->count; i++) {
		tree->depth[i] = 1U;
		if (id != BOOKMARK_ROOT && list->items[i].id == id)
			tree->under[i] = 1U;

		/* An item in the root is under nothing. */
		if (list->items[i].parent == BOOKMARK_ROOT)
			continue;

		/* Finds the parent's place. */
		parent_at = bookmark_slot_find(tree->slots, list->count, list->items[i].parent);
		if (parent_at == BOOKMARK_NONE)
			continue;

		/* One folder deeper than the parent, and under what the parent is under. */
		tree->depth[i] = (uint8_t)(tree->depth[parent_at] + 1U);
		if (tree->under[parent_at])
			tree->under[i] = 1U;
	}

	/* Succeeded: the tree is read. */
	return 0;
}

/* Frees what a tree's reading holds. */
static void
bookmark_tree_release(
	struct bookmark_tree *tree)
{
	free(tree->slots);
	free(tree->depth);
	free(tree->under);
	memset(tree, 0, sizeof(*tree));
}

/* Gives where the item of an id is, or BOOKMARK_NONE. */
static size_t
bookmark_index_of(
	const struct bookmark_list *list,
	uint32_t id)
{
	size_t i;

	/* The root has no item. */
	if (id == BOOKMARK_ROOT)
		return BOOKMARK_NONE;

	/* Looks for the item of that id. */
	for (i = 0U; i < list->count; i++) {
		if (list->items[i].id == id)
			return i;
	}

	/* Failed: not there. */
	return BOOKMARK_NONE;
}

/* Gives the depth of an item, whose folders all come before it (a child of the root is 1). */
static unsigned
bookmark_depth_at(
	const struct bookmark_list *list,
	size_t index)
{
	size_t i;
	uint32_t wanted;
	unsigned depth;

	/* Climbs to the root, looking back from the item for each folder. */
	depth = 1U;
	wanted = list->items[index].parent;
	for (i = index; i > 0U && wanted != BOOKMARK_ROOT; i--) {
		if (list->items[i - 1U].id != wanted)
			continue;

		/* One folder up. */
		wanted = list->items[i - 1U].parent;
		depth++;
	}

	/* Succeeded: how many folders hold the item. */
	return depth;
}

/* Tells whether a parent is the root or a folder that is there. */
static int
bookmark_parent_check(
	const struct bookmark_list *list,
	uint32_t parent)
{
	const struct bookmark *folder;

	/* The root is always there. */
	if (parent == BOOKMARK_ROOT)
		return 0;

	/* A folder that is gone is gone; a page holds nothing. */
	folder = bookmark_find(list, parent);
	if (folder == NULL)
		return ENOENT;

	/* A page holds nothing. */
	if (folder->url != NULL)
		return EINVAL;

	/* Succeeded: a folder. */
	return 0;
}

/* Gives where an item of a folder is put: before another of it, or last. */
static int
bookmark_place(
	const struct bookmark_list *list,
	uint32_t parent,
	uint32_t before,
	size_t *position)
{
	size_t i;
	size_t at;

	/* Before the one named, which must still be in the folder. */
	if (before != 0U) {
		at = bookmark_index_of(list, before);
		if (at == BOOKMARK_NONE || list->items[at].parent != parent)
			return ENOENT;

		/* Before that item. */
		*position = at;
		return 0;
	}

	/* Else after the folder's last item, or after the folder with none. */
	for (i = list->count; i > 0U; i--) {
		if (list->items[i - 1U].parent == parent) {
			*position = i;
			return 0;
		}
	}

	/* After the folder's last item, or at the end. */
	at = bookmark_index_of(list, parent);
	*position = 0U;
	if (at != BOOKMARK_NONE)
		*position = at + 1U;

	/* Succeeded: the last place. */
	return 0;
}

/* Adds a bookmark or folder. */
static int
bookmark_add(
	struct bookmark_list *list,
	struct bookmark_change *change)
{
	struct bookmark *item;
	char *url;
	char *title;
	const char *words;
	size_t position;
	size_t at;
	size_t length;
	uint32_t id;
	unsigned depth;
	int fits;
	int error;

	/* Refuses a tree already full and a moment before 1970. */
	if (list->count >= BOOKMARK_MOST)
		return ENOSPC;

	/* A moment before 1970 is refused. */
	if (change->when_ms < 0)
		return EINVAL;

	/* Refuses a URL that would not fit a line. */
	if (change->url != NULL) {
		length = strlen(change->url);
		fits = bookmark_url_fits(change->url, length);
		if (!fits)
			return EINVAL;
	}

	/* The folder it goes in, not too deep. */
	error = bookmark_parent_check(list, change->parent);
	if (error != 0)
		return error;

	/* The new item is one folder deeper than its parent. */
	depth = 1U;
	if (change->parent != BOOKMARK_ROOT) {
		at = bookmark_index_of(list, change->parent);
		depth = bookmark_depth_at(list, at) + 1U;
	}

	/* Refuses an item too deep. */
	if (depth > BOOKMARK_DEEPEST)
		return ENOSPC;

	/* Its place and its id. */
	error = bookmark_place(list, change->parent, change->before, &position);
	if (error != 0)
		return error;

	/* The next id, never zero. */
	id = list->next_id;
	if (id == 0U)
		id = 1U;

	/* Refuses when the ids are used up. */
	if (id > BOOKMARK_ID_MOST)
		return ENOSPC;

	/* Copies the words and makes the room before the list changes. */
	url = NULL;
	if (change->url != NULL) {
		length = strlen(change->url);
		url = bookmark_copy(change->url, length);
		if (url == NULL)
			return ENOMEM;
	}

	/* A change without a title gives the empty one. */
	words = "";
	if (change->title != NULL)
		words = change->title;

	/* Copies the title as a line holds it. */
	length = strlen(words);
	title = bookmark_title_copy(words, length);
	if (title == NULL) {
		free(url);
		return ENOMEM;
	}

	/* Makes room for the item. */
	error = bookmark_reserve(list);
	if (error != 0) {
		free(url);
		free(title);
		return error;
	}

	/* Puts it in its place. */
	memmove(&list->items[position + 1U], &list->items[position], (list->count - position) * sizeof(*list->items));
	item = &list->items[position];
	item->id = id;
	item->parent = change->parent;
	item->added_ms = change->when_ms;
	item->url = url;
	item->title = title;
	list->count++;
	list->next_id = id + 1U;
	list->last_folder = change->parent;
	change->id = id;

	/* Succeeded: it is in the tree. */
	return 0;
}

/* Writes a new title, and a new URL for a bookmark. */
static int
bookmark_edit(
	struct bookmark_list *list,
	const struct bookmark_change *change)
{
	struct bookmark *item;
	char *url;
	char *title;
	const char *words;
	size_t index;
	size_t length;
	int fits;

	/* The item, which may be gone. */
	index = bookmark_index_of(list, change->id);
	if (index == BOOKMARK_NONE)
		return ENOENT;

	/* The item being changed. */
	item = &list->items[index];

	/* A folder has no URL; a new one must fit a line. */
	if (change->url != NULL) {
		if (item->url == NULL)
			return EINVAL;

		/* Refuses a URL that does not fit a line. */
		length = strlen(change->url);
		fits = bookmark_url_fits(change->url, length);
		if (!fits)
			return EINVAL;
	}

	/* Copies the words before the item changes. */
	url = NULL;
	if (change->url != NULL) {
		length = strlen(change->url);
		url = bookmark_copy(change->url, length);
		if (url == NULL)
			return ENOMEM;
	}

	/* A change without a title gives the empty one. */
	words = "";
	if (change->title != NULL)
		words = change->title;

	/* Copies the title as a line holds it. */
	length = strlen(words);
	title = bookmark_title_copy(words, length);
	if (title == NULL) {
		free(url);
		return ENOMEM;
	}

	/* The new words take the old ones' place. */
	free(item->title);
	item->title = title;
	if (url != NULL) {
		free(item->url);
		item->url = url;
	}

	/* Succeeded: the item is edited. */
	return 0;
}

/* Moves an item, with all that is in it, to a folder. */
static int
bookmark_move(
	struct bookmark_list *list,
	const struct bookmark_change *change)
{
	struct bookmark_tree tree;
	struct bookmark *ordered;
	struct bookmark moved;
	size_t index;
	size_t parent_at;
	size_t position;
	size_t used;
	size_t i;
	uint8_t *depth;
	unsigned height;
	unsigned below;
	unsigned new_depth;
	unsigned level;
	int error;

	/* The item and the folder it goes to, which may be gone. */
	index = bookmark_index_of(list, change->id);
	if (index == BOOKMARK_NONE)
		return ENOENT;

	/* Checks the folder it goes into. */
	error = bookmark_parent_check(list, change->parent);
	if (error != 0)
		return error;

	/* Before itself is where it is. */
	if (change->before == change->id)
		return 0;

	/* The tree as it is, with what is in the item marked. */
	error = bookmark_tree_read(list, change->id, &tree);
	if (error != 0)
		return error;

	/* A folder cannot go into itself or what is in it. */
	new_depth = 1U;
	error = 0;
	if (change->parent != BOOKMARK_ROOT) {
		parent_at = bookmark_slot_find(tree.slots, list->count, change->parent);
		if (tree.under[parent_at])
			error = EINVAL;

		/* One folder deeper than the one it goes into. */
		new_depth = tree.depth[parent_at] + 1U;
	}

	/* What is in it must not go too deep. */
	height = 1U;
	for (i = 0U; i < list->count && error == 0; i++) {
		if (!tree.under[i])
			continue;

		/* How many folders deep the moved folder holds things. */
		below = tree.depth[i] - tree.depth[index] + 1U;
		if (below > height)
			height = below;
	}

	/* Refuses a move that would make the tree too deep. */
	if (error == 0 && new_depth + height - 1U > BOOKMARK_DEEPEST)
		error = ENOSPC;

	/* The one it goes before must still be in the folder. */
	if (error == 0 && change->before != 0U)
		error = bookmark_place(list, change->parent, change->before, &position);

	/* Refuses the move, and the tree is left as it was. */
	if (error != 0) {
		bookmark_tree_release(&tree);
		return error;
	}

	/* Room for the new order and each item's new depth, before anything changes. */
	ordered = malloc(list->room * sizeof(*ordered));
	depth = malloc(list->count * sizeof(*depth));
	if (ordered == NULL || depth == NULL) {
		free(ordered);
		free(depth);
		bookmark_tree_release(&tree);
		return ENOMEM;
	}

	/* Takes the item out, keeping its depth and those in it at their new depths. */
	for (i = 0U; i < list->count; i++) {
		depth[i] = tree.depth[i];
		if (tree.under[i])
			depth[i] = (uint8_t)(tree.depth[i] - tree.depth[index] + new_depth);
	}

	/* Takes the item out, with its new folder. */
	moved = list->items[index];
	moved.parent = change->parent;
	bookmark_tree_release(&tree);
	memmove(&list->items[index], &list->items[index + 1U], (list->count - index - 1U) * sizeof(*list->items));
	memmove(&depth[index], &depth[index + 1U], (list->count - index - 1U) * sizeof(*depth));
	list->count--;

	/* Puts it in its place, which was found above if it names another item. */
	(void)bookmark_place(list, change->parent, change->before, &position);
	memmove(&list->items[position + 1U], &list->items[position], (list->count - position) * sizeof(*list->items));
	memmove(&depth[position + 1U], &depth[position], (list->count - position) * sizeof(*depth));
	list->items[position] = moved;
	depth[position] = (uint8_t)new_depth;
	list->count++;

	/* By depth, keeping the order within each, so that folders come first again. */
	used = 0U;
	for (level = 1U; level <= BOOKMARK_DEEPEST; level++) {
		for (i = 0U; i < list->count; i++) {
			if (depth[i] == level) {
				ordered[used] = list->items[i];
				used++;
			}
		}
	}

	/* The new array takes the old one's place. */
	free(depth);
	free(list->items);
	list->items = ordered;

	/* Succeeded: it is in its new place. */
	return 0;
}

/* Removes an item with all that is in it. */
static int
bookmark_remove(
	struct bookmark_list *list,
	const struct bookmark_change *change)
{
	struct bookmark_tree tree;
	const struct bookmark *folder;
	size_t index;
	size_t kept;
	size_t i;
	int error;

	/* The item, which may be gone. */
	index = bookmark_index_of(list, change->id);
	if (index == BOOKMARK_NONE)
		return ENOENT;

	/* Marks it and what is in it. */
	error = bookmark_tree_read(list, change->id, &tree);
	if (error != 0)
		return error;

	/* Moves the ones that stay over the ones that go. */
	kept = 0U;
	for (i = 0U; i < list->count; i++) {
		if (tree.under[i]) {
			bookmark_item_release(&list->items[i]);
			continue;
		}

		/* Keeps the item in its new place. */
		list->items[kept] = list->items[i];
		kept++;
	}

	/* What is left. */
	list->count = kept;
	bookmark_tree_release(&tree);

	/* A folder added to that is gone gives way to the root. */
	folder = bookmark_find(list, list->last_folder);
	if (folder == NULL)
		list->last_folder = BOOKMARK_ROOT;

	/* Succeeded: they are gone. */
	return 0;
}

/* Frees one item's texts. */
static void
bookmark_item_release(
	struct bookmark *item)
{
	free(item->url);
	free(item->title);
}
