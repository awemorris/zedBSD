/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Phone's contacts and timelines on the disk, under a root
 * (~/Documents/Phone):
 *
 *   contacts/<id>.vcf          a contact: vCard 3.0's FN and TEL
 *   messages/<id>/<name>.txt   one item of its timeline: "Key: value"
 *                              lines (Kind, Channel, Direction, Date,
 *                              State, Detail; Source, Partial, Truncated
 *                              and Name for the paired phone's), an empty
 *                              line, the words
 *   sync/bt-<address>.state    how far the paired phone's messages were
 *                              brought in (messages_since, deep_at)
 *
 * The paired phone's messages go to the conversation of their number's key:
 * the contact whose number has that key, else a folder of the number alone
 * (messages/n<digits>, or messages/a<the sender's bytes in hexadecimal>),
 * read as the contact's once one is made.  A message with its key is kept
 * once, as s<key>.txt; one of this program's own sent texts, or one whose
 * time was not known, takes the key of the phone's copy when they match.
 * Header lines this program does not know are written back as they were.
 *
 * One file for each thing, so that a folder synchronized with the cloud
 * rarely has two machines write the same file; a change rewrites one
 * file, written beside it and renamed over it.  Everything is read when
 * the store opens: the contacts with the latest item first, each
 * timeline oldest first.  Only the window's thread touches the store.
 */

#include "phone.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest path, line and item file read, with its NUL. */
#define STORE_PATH_MAX		2048U
#define STORE_LINE_MAX		1024U
#define STORE_ROOT_MAX		512U
#define STORE_ITEM_MAX		65536U

/* The most contacts. */
#define STORE_CONTACTS_MAX	1024U

/* How far apart one's own text and the phone's copy of it may be (seconds), and the longest key and country code with their NULs. */
#define STORE_MATCH_SECONDS	600
#define STORE_KEY_MAX		17U
#define STORE_COUNTRY_MAX	8U

/* How many seconds a day has. */
#define STORE_DAY_SECONDS	86400L

/* The largest contact's file whose lines are kept through a change (a picture in it included). */
#define STORE_VCARD_MAX		4194304U

/* The most names tried for a file moved into a folder that has one of its name. */
#define STORE_MOVE_TRIES	1000U

/* One item's file moved into a contact's folder: the item and where it was (allocated). */
struct store_move {
	size_t item;
	char *from;
};

/* The words of the kinds, channels and states in the files, in their enums' orders. */
static const char *const store_kinds[] = { "text", "call", "photo", "file" };
static const char *const store_channels[] = { "sms", "mms", "rcs", "line", "voip" };
static const char *const store_channel_words[] = { "SMS", "MMS", "RCS", "Phone", "VoIP" };
static const char *const store_states[PH_STATES] = { "", "unread", "read", "sending", "sent", "delivered", "failed", "answered", "missed", "no-answer", "unknown" };

/* The days and months as words. */
static const char *const store_days[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const store_months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

/* The contacts' colors, chosen by their names. */
static const kl_color store_colors[8] = {
	KL_RGB(0xf2994a), KL_RGB(0x56ccf2), KL_RGB(0xeb5757), KL_RGB(0x6fcf97),
	KL_RGB(0xbb6bd9), KL_RGB(0x2d9cdb), KL_RGB(0x828282), KL_RGB(0xf2c94c)
};

/* The root folder (empty while the store is closed). */
static char store_root[STORE_ROOT_MAX];

/* The contacts (allocated), how many, and the room. */
static struct ph_contact *store_contacts;
static size_t store_contact_count;
static size_t store_contact_capacity;

/* The number in the next file's name, so that two made in one second differ. */
static unsigned long store_serial;

/* The number naming the next item kept, for this run. */
static unsigned long store_item_serial;

/* The country code a number written without one belongs to. */
static char store_country[STORE_COUNTRY_MAX] = PH_COUNTRY_DEFAULT;

/*
 * The local day the items' days and times were last made as words on
 * (store_day_number, -1 before ph_store_redate first made them) and how far
 * east of UTC it was, in seconds.
 */
static long store_words_day = -1;
static long store_words_east;

static int store_load_contacts(void);
static int store_load_contact(const char *id);
static int store_load_conversations(void);
static int store_folder_has_items(const char *folder_name);
static int store_load_items(long contact, const char *folder);
static void store_sort_items(long contact);
static int store_item_later(const struct ph_item *left, const struct ph_item *right);
static unsigned long store_path_serial(const char *path);
static int store_load_item(long contact, const char *path);
static int store_extra_add(char **extra, size_t *length, const char *key, const char *value);
static int store_append_contact(const char *id, const char *name, const char *number);
static int store_contact_text(const char *name, const char *number, char *text, size_t size, size_t *length);
static int store_vcard_kept(const char *path, const char *name, const char *number, char **text, size_t *length);
static int store_read_vcard(const char *path, char **text, size_t *length);
static size_t store_line_end(const char *text, size_t length, size_t start);
static int store_gather(long contact, const char *folder, struct store_move **moves, size_t *count);
static int store_move_item(struct ph_item *item, const char *prefix, char **from);
static void store_ungather(long contact, struct store_move *moves, size_t count);
static void store_free_moves(struct store_move *moves, size_t count);
static void store_drop_contact(long contact);
static int store_has_room(const char *id);
static int store_append_item(long contact, const struct ph_item *item);
static int store_write_item(const struct ph_item *item, const char *path);
static int store_put(char *text, size_t *used, const char *format, ...);
static int store_write_file(const char *path, const char *text, size_t length);
static int store_word(const char *const *words, size_t count, const char *word);
static int store_item_field(struct ph_item *item, const char *key, char *value);
static int store_key_folder(const char *key, char *folder, size_t size);
static int store_folder_key(const char *folder, char *key, size_t size);
static int store_key_valid(const char *key);
static int store_find_key(const char *source, const char *key, char prefix, long *contact, size_t *item);
static int store_load_reserved(const char *id, const char *name);
static long store_special_conversation(const char *id, const char *name, int create);
static int store_candidate(long contact, const struct ph_phone_message *message, int with_source, size_t *item);
static int store_same_words(const char *kept, const char *came);
static int store_overlay(long contact, size_t item, const struct ph_phone_message *message, size_t *placed);
static int store_new_message(long contact, const struct ph_phone_message *message, int partial, size_t *placed);
static size_t store_place_item(long contact, size_t item);
static void store_count_unread(long contact);
static void store_clean_line(const char *text, char *clean, size_t size);
static int store_sync_path(const char *address, char *path, size_t size);
static int store_is_mark_line(const char *line);
static int store_key_compare(const void *left, const void *right);
static void store_words(struct ph_item *item, time_t now);
static long store_day_number(const struct tm *day);
static void store_initials(const char *name, char *initials, size_t size);
static kl_color store_color(const char *name);
static void store_sort_contacts(void);
static time_t store_latest(const struct ph_contact *contact);
static void store_free_item(struct ph_item *item);
static char *store_copy(const char *text, int *failed);
static const char *store_direction(int outgoing);
static int store_is_named(const char *name, const char *suffix);

/*
 * Opens the store at a root folder (made when it is not there) and reads
 * every contact and item.  Returns 0 or an errno value.
 */
int
ph_store_open(
	const char *root)
{
	char path[STORE_PATH_MAX];
	int error;

	/* The folders. */
	ph_store_close();
	(void)snprintf(store_root, sizeof(store_root), "%s", root);
	(void)mkdir(store_root, 0700);
	(void)snprintf(path, sizeof(path), "%s/contacts", store_root);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/messages", store_root);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/sync", store_root);
	(void)mkdir(path, 0700);

	/* Preserves reserved histories regardless of directory iteration order at the bound. */
	error = store_load_reserved("o", "Other numbers");
	if (error != 0)
		return error;
	error = store_load_reserved("w", "No caller ID");
	if (error != 0)
		return error;

	/* Everything in them: the contacts, then the numbers' conversations. */
	error = store_load_contacts();
	if (error != 0)
		return error;
	error = store_load_conversations();
	if (error != 0)
		return error;

	/* Loads imported names without changing conversation membership. */
	error = ph_phonebook_open(store_root);
	if (error != 0)
		return error;
	ph_store_apply_phone_names();

	/* Succeeded: the latest contact first. */
	store_sort_contacts();
	return 0;
}

/*
 * Frees everything the store holds.
 */
void
ph_store_close(
	void)
{
	size_t contact;
	size_t item;

	/* Each contact and its items. */
	for (contact = 0; contact < store_contact_count; contact++) {
		for (item = 0; item < store_contacts[contact].item_count; item++)
			store_free_item(&store_contacts[contact].items[item]);
		free(store_contacts[contact].items);
		free(store_contacts[contact].id);
		free(store_contacts[contact].name);
		free(store_contacts[contact].number);
	}

	/* Releases the isolated imported copy and its lookup index. */
	ph_phonebook_close();

	/* The array. */
	free(store_contacts);
	store_contacts = NULL;
	store_contact_count = 0;
	store_contact_capacity = 0;
	store_root[0] = '\0';
}

/*
 * Sorts the contacts, the latest first; *selected follows its contact.
 */
void
ph_store_sort(
	long *selected)
{
	const char *id;
	size_t index;

	/* The chosen contact's ID, which moves with it. */
	id = NULL;
	if (*selected >= 0 && (size_t)*selected < store_contact_count)
		id = store_contacts[*selected].id;

	/* The order of the list. */
	store_sort_contacts();
	if (id == NULL)
		return;

	/* Where the chosen one is now. */
	for (index = 0U; index < store_contact_count; index++) {
		if (store_contacts[index].id == id)
			*selected = (long)index;
	}
}

/*
 * Makes every item's day and time as words again when today is another day
 * than the one they were made on ("Today" is then "Yesterday"), or the time
 * zone another.  Returns 1 when they were made, 0 when nothing changed.
 */
int
ph_store_redate(
	time_t now)
{
	struct tm today;
	size_t contact;
	size_t item;
	long day;

	/* The same day in the same zone: nothing changes. */
	(void)localtime_r(&now, &today);
	day = store_day_number(&today);
	if (day == store_words_day && today.tm_gmtoff == store_words_east)
		return 0;
	store_words_day = day;
	store_words_east = today.tm_gmtoff;

	/* Each item's words from today. */
	for (contact = 0; contact < store_contact_count; contact++) {
		for (item = 0; item < store_contacts[contact].item_count; item++)
			store_words(&store_contacts[contact].items[item], now);
	}

	/* Succeeded: the words are today's. */
	return 1;
}

/*
 * Reports the contacts and how many there are.
 */
const struct ph_contact *
ph_contacts(
	size_t *count)
{
	/* The contacts read and added. */
	*count = store_contact_count;
	return store_contacts;
}

/*
 * Adds a contact, its file written; *index is where it is.  A number's
 * conversation of the same number becomes the contact (its folder is read as
 * the contact's).  Line breaks and other control bytes of the name and the
 * number become spaces.  Returns 0, EINVAL for an empty number, or an errno
 * value.
 */
int
ph_store_add_contact(
	const char *name,
	const char *number,
	long *index)
{
	struct ph_contact *kept;
	char id[64];
	char path[STORE_PATH_MAX];
	char text[STORE_LINE_MAX * 2U];
	char clean_name[STORE_LINE_MAX];
	char clean_number[STORE_LINE_MAX];
	char *new_id;
	char *new_name;
	char *new_number;
	size_t length;
	long conversation;
	int failed;
	int room;
	int error;

	/* The words as one line each, as the file keeps them. */
	store_clean_line(name, clean_name, sizeof(clean_name));
	store_clean_line(number, clean_number, sizeof(clean_number));
	name = clean_name;
	number = clean_number;

	/* A number is needed; the name may be the number. */
	if (number[0] == '\0')
		return EINVAL;
	if (name[0] == '\0')
		name = number;
	conversation = ph_store_conversation(number, NULL, 0);
	if (conversation >= 0 && !store_contacts[conversation].conversation)
		conversation = -1;

	/* Its ID; a new row needs room (the file is not written without it). */
	store_serial++;
	(void)snprintf(id, sizeof(id), "c%lld-%lu", (long long)time(NULL), store_serial);
	room = store_has_room(id);
	if (conversation < 0 && !room)
		return ENOSPC;

	/* Its file. */
	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", store_root, id);
	error = store_contact_text(name, number, text, sizeof(text), &length);
	if (error != 0)
		return error;
	error = store_write_file(path, text, length);
	if (error != 0)
		return error;

	/* Its folder of items. */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, id);
	(void)mkdir(path, 0700);

	/* The number's conversation becomes the contact, its items where they are. */
	if (conversation >= 0) {
		failed = 0;
		new_id = store_copy(id, &failed);
		new_name = store_copy(name, &failed);
		new_number = store_copy(number, &failed);
		if (failed) {
			free(new_id);
			free(new_name);
			free(new_number);
			return ENOMEM;
		}

		/* Its names and picture. */
		kept = &store_contacts[conversation];
		free(kept->id);
		free(kept->name);
		free(kept->number);
		kept->id = new_id;
		kept->name = new_name;
		kept->number = new_number;
		kept->conversation = 0;
		store_initials(name, kept->initials, sizeof(kept->initials));
		kept->color = store_color(name);
		*index = conversation;
		return 0;
	}

	/* Kept at the end. */
	error = store_append_contact(id, name, number);
	if (error != 0)
		return error;

	/* Succeeded: the contact is the last. */
	*index = (long)store_contact_count - 1L;
	return 0;
}

/*
 * Changes a contact's name and number, its file written again with its other
 * lines kept.  When the number's key changes, the items kept in the old
 * number's folder are first moved into the contact's own.  Returns 0, EINVAL
 * without a number, EEXIST when another conversation has the number, or an
 * errno value (the contact unchanged).
 */
int
ph_store_change_contact(
	long contact,
	const char *name,
	const char *number)
{
	struct ph_contact *kept;
	struct store_move *moves;
	char path[STORE_PATH_MAX];
	char text[STORE_LINE_MAX * 2U];
	char clean_name[STORE_LINE_MAX];
	char clean_number[STORE_LINE_MAX];
	char key[PH_NUMBER_KEY_MAX];
	char old_key[PH_NUMBER_KEY_MAX];
	char *new_name;
	char *new_number;
	char *lines;
	const char *written;
	size_t length;
	size_t moved;
	long other;
	int changed;
	int failed;
	int status;
	int same;
	int error;

	/* A contact that is there. */
	if (contact < 0 || (size_t)contact >= store_contact_count)
		return EINVAL;
	if (store_contacts[contact].conversation)
		return EINVAL;
	kept = &store_contacts[contact];

	/* The words as one line each; a number is needed, the name may be the number. */
	store_clean_line(name, clean_name, sizeof(clean_name));
	store_clean_line(number, clean_number, sizeof(clean_number));
	name = clean_name;
	number = clean_number;
	error = ph_number_key(number, key, sizeof(key));
	if (error != 0)
		return EINVAL;
	if (name[0] == '\0')
		name = number;

	/* Whether the number changes; another conversation must not have the new one. */
	changed = 1;
	error = ph_number_key(kept->number, old_key, sizeof(old_key));
	if (error == 0) {
		same = strcmp(key, old_key);
		changed = same != 0;
	}

	/* The other side of the new number. */
	if (changed) {
		other = ph_store_conversation(number, NULL, 0);
		if (other >= 0 && other != contact)
			return EEXIST;
	}

	/* The new words, before anything on the disk changes: the file's own lines around them, else as a new contact's. */
	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", store_root, kept->id);
	error = store_vcard_kept(path, name, number, &lines, &length);
	if (error != 0)
		return error;
	written = lines;
	if (lines == NULL) {
		error = store_contact_text(name, number, text, sizeof(text), &length);
		if (error != 0)
			return error;
		written = text;
	}
	failed = 0;
	new_name = store_copy(name, &failed);
	new_number = store_copy(number, &failed);
	if (failed) {
		free(lines);
		free(new_name);
		free(new_number);
		return ENOMEM;
	}

	/* The items of the old number's folder come along into the contact's (made when it is not there), so that they stay its. */
	moves = NULL;
	moved = 0U;
	error = 0;
	if (changed) {
		(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, kept->id);
		status = mkdir(path, 0700);
		if (status != 0 && errno != EEXIST)
			error = errno;
		if (error == 0)
			error = store_gather(contact, kept->id, &moves, &moved);
	}

	/* The moved files stay in the contact's folder whether or not its file is written. */
	store_free_moves(moves, moved);
	if (error == 0) {
		(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", store_root, kept->id);
		error = store_write_file(path, written, length);
	}
	free(lines);
	if (error != 0) {
		free(new_name);
		free(new_number);
		return error;
	}

	/* Its names and picture. */
	free(kept->name);
	free(kept->number);
	kept->name = new_name;
	kept->number = new_number;
	kept->phone_named = 0;
	store_initials(new_name, kept->initials, sizeof(kept->initials));
	kept->color = store_color(new_name);

	/* Succeeded: the contact is changed. */
	return 0;
}

/*
 * Removes a contact's file and keeps its messages: they move into the
 * number's folder and the row becomes the number's conversation (a row
 * without messages goes away).  Returns 0, EINVAL for a conversation
 * without a contact, or an errno value (nothing changed).
 */
int
ph_store_remove_contact(
	long contact)
{
	struct ph_contact *kept;
	struct store_move *moves;
	char path[STORE_PATH_MAX];
	char key[PH_NUMBER_KEY_MAX];
	char folder[PH_NUMBER_KEY_MAX * 2U + 2U];
	char *new_id;
	char *new_name;
	size_t moved;
	int failed;
	int status;
	int error;

	/* A contact that is there. */
	if (contact < 0 || (size_t)contact >= store_contact_count)
		return EINVAL;
	if (store_contacts[contact].conversation)
		return EINVAL;
	kept = &store_contacts[contact];

	/* The number's folder. */
	error = ph_number_key(kept->number, key, sizeof(key));
	if (error != 0)
		return EINVAL;
	error = store_key_folder(key, folder, sizeof(folder));
	if (error != 0)
		return error;

	/* The conversation's words, before anything on the disk changes. */
	failed = 0;
	new_id = store_copy(folder, &failed);
	new_name = store_copy(kept->number, &failed);
	if (failed) {
		free(new_id);
		free(new_name);
		return ENOMEM;
	}

	/* The messages go into the number's folder (none makes no folder). */
	moves = NULL;
	moved = 0U;
	error = 0;
	if (kept->item_count > 0U) {
		(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, folder);
		status = mkdir(path, 0700);
		if (status != 0 && errno != EEXIST)
			error = errno;
		if (error == 0)
			error = store_gather(contact, folder, &moves, &moved);
	}

	/* The contact stays as it was. */
	if (error != 0) {
		free(new_id);
		free(new_name);
		return error;
	}

	/* The contact's file, last; without that the messages go back. */
	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", store_root, kept->id);
	status = unlink(path);
	if (status != 0) {
		error = errno;
		store_ungather(contact, moves, moved);
		free(new_id);
		free(new_name);
		return error;
	}

	/* The moves are done. */
	store_free_moves(moves, moved);

	/* The number's conversation, or no row without a message. */
	free(kept->id);
	free(kept->name);
	kept->id = new_id;
	kept->name = new_name;
	kept->conversation = 1;
	kept->phone_named = 0;
	store_initials(new_name, kept->initials, sizeof(kept->initials));
	kept->color = store_color(new_name);
	if (kept->item_count == 0U) {
		store_drop_contact(contact);
		return 0;
	}

	/* The phone's name for the number, if it has one. */
	ph_store_apply_phone_names();

	/* Succeeded: the messages are the number's. */
	return 0;
}

/*
 * Finds the contact or conversation of a number (their number keys compared);
 * its index, or -1.
 */
long
ph_store_find_number(
	const char *number)
{
	long found;

	/* The contact, never made. */
	found = ph_store_conversation(number, NULL, 0);
	if (found < 0)
		return -1;

	/* Succeeded: its index. */
	return found;
}

/*
 * Adds an item to a contact's timeline, its file written; *item is where
 * it is in the timeline.  Returns 0 or an errno value.
 */
int
ph_store_add_item(
	long contact,
	enum ph_kind kind,
	enum ph_channel channel,
	int outgoing,
	time_t date,
	enum ph_state state,
	const char *text,
	const char *detail,
	size_t *item)
{
	struct ph_item made;
	char path[STORE_PATH_MAX];
	int error;

	/* A contact that is there. */
	if (contact < 0 || (size_t)contact >= store_contact_count)
		return EINVAL;

	/* Its file's name: the time, the number of this run, and the direction. */
	store_serial++;
	(void)snprintf(path, sizeof(path), "%s/messages/%s/%lld-%lu-%s.txt", store_root, store_contacts[contact].id, (long long)date, store_serial, store_direction(outgoing));

	/* The item, written. */
	memset(&made, 0, sizeof(made));
	made.kind = kind;
	made.channel = channel;
	made.outgoing = outgoing;
	made.date = date;
	made.state = state;
	made.text = (char *)text;
	made.detail = (char *)detail;
	made.path = path;
	error = store_write_item(&made, path);
	if (error != 0)
		return error;

	/* Kept at the end of the timeline. */
	error = store_append_item(contact, &made);
	if (error != 0)
		return error;

	/* Succeeded: the item is the last. */
	*item = store_contacts[contact].item_count - 1U;
	return 0;
}

/*
 * Changes an item's state (and detail, unless NULL), its file written
 * again.
 */
int
ph_store_set_state(
	long contact,
	size_t item,
	enum ph_state state,
	const char *detail)
{
	struct ph_item *kept;
	char *copied;
	int failed;
	int error;

	/* An item that is there. */
	if (contact < 0 || (size_t)contact >= store_contact_count)
		return EINVAL;
	if (item >= store_contacts[contact].item_count)
		return EINVAL;
	kept = &store_contacts[contact].items[item];

	/* The new state and detail. */
	kept->state = state;
	if (detail != NULL) {
		failed = 0;
		copied = store_copy(detail, &failed);
		if (failed)
			return ENOMEM;
		free(kept->detail);
		kept->detail = copied;
	}

	/* Its file, written again. */
	error = store_write_item(kept, kept->path);
	if (error != 0)
		return error;

	/* The words shown. */
	store_words(kept, time(NULL));
	return 0;
}

/*
 * Marks a contact's unread messages read (their files written again).
 */
int
ph_store_mark_read(
	long contact)
{
	struct ph_contact *kept;
	size_t index;
	int error;

	/* A contact that is there. */
	if (contact < 0 || (size_t)contact >= store_contact_count)
		return EINVAL;
	kept = &store_contacts[contact];

	/* Each unread item. */
	for (index = 0; index < kept->item_count; index++) {
		if (kept->items[index].state != PH_STATE_UNREAD)
			continue;
		error = ph_store_set_state(contact, index, PH_STATE_READ, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: nothing unread. */
	kept->unread = 0;
	return 0;
}

/*
 * Reports a channel's name as the view shows it.
 */
const char *
ph_channel_word(
	enum ph_channel channel)
{
	/* A channel not known. */
	if ((unsigned)channel >= sizeof(store_channel_words) / sizeof(store_channel_words[0]))
		return "";

	/* Its name. */
	return store_channel_words[channel];
}

/*
 * Sets the country code a number written without one belongs to (digits: the
 * region's; PH_COUNTRY_DEFAULT until one is set).  A code that is not 1 to 4
 * digits leaves it as it is.
 */
void
ph_store_set_country(
	const char *code)
{
	size_t length;
	size_t span;

	/* One to four digits. */
	length = strlen(code);
	span = strspn(code, "0123456789");
	if (length == 0U || length > 4U || span != length)
		return;

	/* Kept. */
	(void)snprintf(store_country, sizeof(store_country), "%s", code);

	/* Reinterprets imported national numbers in the new region. */
	(void)ph_phonebook_reindex();
	ph_store_apply_phone_names();
}

/*
 * Makes a number's key: a sender with letters, or a number of fewer than six
 * digits, is its words trimmed and in lower case; another number is "+", its
 * country code and its digits.  Returns 0, or EINVAL for nothing or no room.
 */
int
ph_number_key(
	const char *number,
	char *key,
	size_t size)
{
	char stripped[PH_NUMBER_KEY_MAX];
	const char *separator;
	const char *start;
	const char *rest;
	size_t length;
	size_t used;
	size_t index;
	size_t span;
	unsigned digits;
	int letters;
	int written;
	int alpha;

	/* Its digits and whether it has letters (any byte of a character beyond ASCII counts as one). */
	digits = 0U;
	letters = 0;
	for (index = 0U; number[index] != '\0'; index++) {
		alpha = isalpha((unsigned char)number[index]);
		if (number[index] >= '0' && number[index] <= '9')
			digits++;
		else if (alpha || (unsigned char)number[index] >= 0x80U)
			letters = 1;
	}

	/* The separators out; anything else but the digits and a leading "+" makes it words. */
	used = 0U;
	for (index = 0U; number[index] != '\0' && used + 1U < sizeof(stripped); index++) {
		separator = strchr(" -.()", number[index]);
		if (separator != NULL)
			continue;
		stripped[used] = number[index];
		used++;
	}

	/* The end of what is left, and whether it is the digits after a "+" or none. */
	stripped[used] = '\0';
	rest = stripped;
	if (rest[0] == '+')
		rest++;
	span = strspn(rest, "0123456789");
	length = strlen(rest);
	if (span != length)
		letters = 1;

	/* Words: trimmed and in lower case. */
	if (letters || digits < 6U) {
		start = number;
		while (*start == ' ' || *start == '\t')
			start++;
		length = strlen(start);
		while (length > 0U && (start[length - 1U] == ' ' || start[length - 1U] == '\t'))
			length--;
		if (length == 0U || length >= size)
			return EINVAL;
		for (index = 0U; index < length; index++)
			key[index] = (char)tolower((unsigned char)start[index]);
		key[length] = '\0';
		return 0;
	}

	/* A number: "+" kept, "00" is "+", one "0" or none takes the country code. */
	if (stripped[0] == '+') {
		written = snprintf(key, size, "+%s", stripped + 1);
	} else if (stripped[0] == '0' && stripped[1] == '0') {
		written = snprintf(key, size, "+%s", stripped + 2);
	} else if (stripped[0] == '0') {
		written = snprintf(key, size, "+%s%s", store_country, stripped + 1);
	} else {
		written = snprintf(key, size, "+%s%s", store_country, stripped);
	}

	/* No room. */
	if (written < 0 || (size_t)written >= size)
		return EINVAL;

	/* Succeeded: the key. */
	return 0;
}

/*
 * Finds the conversation of a number: the contact whose number has its key,
 * or the number's conversation of its own, made (its folder too) when create
 * is 1 and there is none, named by name (the number when empty or NULL).
 * Returns its index, or -1.
 */
long
ph_store_conversation(
	const char *number,
	const char *name,
	int create)
{
	char key[PH_NUMBER_KEY_MAX];
	char other[PH_NUMBER_KEY_MAX];
	char folder[PH_NUMBER_KEY_MAX * 2U + 2U];
	char path[STORE_PATH_MAX];
	const char *shown;
	size_t index;
	int error;
	int same;

	/* The number's key and folder. */
	error = ph_number_key(number, key, sizeof(key));
	if (error != 0)
		return -1;
	error = store_key_folder(key, folder, sizeof(folder));
	if (error != 0)
		return -1;

	/* A contact of that number, or the number's own conversation. */
	for (index = 0U; index < store_contact_count; index++) {
		if (store_contacts[index].conversation) {
			same = strcmp(store_contacts[index].id, folder);
			if (same == 0)
				return (long)index;
			continue;
		}

		/* A contact's number by its key. */
		error = ph_number_key(store_contacts[index].number, other, sizeof(other));
		if (error != 0)
			continue;
		same = strcmp(other, key);
		if (same == 0)
			return (long)index;
	}

	/* None, and none to be made. */
	if (!create)
		return -1;

	/* Reserves one row for numbers arriving after the ordinary row limit. */
	if (store_contact_count >= STORE_CONTACTS_MAX - 1U) {
		error = (int)store_special_conversation("o", "Other numbers", 1);
		return (long)error;
	}

	/* The conversation, named as the phone names the other side. */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, folder);
	shown = number;
	if (name != NULL && name[0] != '\0')
		shown = name;
	error = store_append_contact(folder, shown, number);
	if (error != 0)
		return -1;
	store_contacts[store_contact_count - 1U].conversation = 1;

	/* Makes no orphan folder when the row cannot be allocated. */
	error = mkdir(path, 0700);
	if (error != 0 && errno != EEXIST)
		ph_log("STORE conversation-folder error=%d", errno);
	ph_store_apply_phone_names();

	/* Succeeded: the new conversation. */
	return (long)store_contact_count - 1L;
}

/*
 * Keeps one message of the paired phone: one the store has by its key changes
 * only to read when the phone read it; one with a key matches one of the
 * store's own without a source (the same number, direction and words, within
 * ten minutes), which takes the key; else it is a new file s<key>.txt.  A
 * message without a key (its time not known) is kept unless one like it is
 * there.  *contact and *item are where it is, *merge what was done
 * (PH_MERGE_*).  Returns 0, EINVAL, or an errno value.
 */
int
ph_store_phone_message(
	const struct ph_phone_message *message,
	long *contact,
	size_t *item,
	int *merge)
{
	struct ph_item *kept;
	char source[STORE_LINE_MAX];
	size_t found;
	size_t placed;
	long conversation;
	int partial;
	int matched;
	int same;
	int error;

	/* A message from a number, with words, and a key that names a file. */
	if (message->peer == NULL || message->peer[0] == '\0' || message->text == NULL || message->key == NULL ||
	    (message->channel != PH_SMS && message->channel != PH_MMS))
		return EINVAL;
	same = strcmp(message->key, "-");
	partial = 0;
	if (same == 0)
		partial = 1;
	if (!partial) {
		matched = store_key_valid(message->key);
		if (!matched)
			return EINVAL;
	}

	/* Step 1: a message the store has by its key; read when the phone read it. */
	if (!partial) {
		(void)snprintf(source, sizeof(source), "bt:%s:map:%s", message->address, message->key);
		matched = store_find_key(source, message->key, 's', contact, item);
		if (matched) {
			kept = &store_contacts[*contact].items[*item];
			if (!message->outgoing && message->read && kept->state == PH_STATE_UNREAD) {
				error = ph_store_set_state(*contact, *item, PH_STATE_READ, NULL);
				if (error != 0)
					return error;
				store_count_unread(*contact);
			}

			/* Succeeded: had it. */
			*merge = PH_MERGE_KNOWN;
			return 0;
		}
	}

	/* The conversation of its number. */
	conversation = ph_store_conversation(message->peer, message->name, 1);
	if (conversation < 0)
		return ENOMEM;
	*contact = conversation;

	/* Step 3: one without a key is kept unless one like it is there (with its key or not). */
	if (partial) {
		matched = store_candidate(conversation, message, 1, &found);
		if (matched) {
			*item = found;
			*merge = PH_MERGE_KNOWN;
			return 0;
		}

		/* A new file, marked partial. */
		error = store_new_message(conversation, message, 1, &placed);
		if (error != 0)
			return error;
		*item = placed;
		*merge = PH_MERGE_NEW;
		return 0;
	}

	/* Step 2: one of the store's own without its key takes it. */
	matched = store_candidate(conversation, message, 0, &found);
	if (matched) {
		error = store_overlay(conversation, found, message, &placed);
		if (error != 0)
			return error;
		*item = placed;
		*merge = PH_MERGE_OVERLAID;
		return 0;
	}

	/* A new file. */
	error = store_new_message(conversation, message, 0, &placed);
	if (error != 0)
		return error;

	/* Succeeded: kept. */
	*item = placed;
	*merge = PH_MERGE_NEW;
	return 0;
}

/*
 * Finds an item by its number for this run: 0 with its contact and index,
 * or ENOENT.
 */
int
ph_store_find_serial(
	unsigned long serial,
	long *contact,
	size_t *item)
{
	size_t index;
	size_t at;

	/* Each item of each contact. */
	for (index = 0U; index < store_contact_count; index++) {
		for (at = 0U; at < store_contacts[index].item_count; at++) {
			if (store_contacts[index].items[at].serial != serial)
				continue;
			*contact = (long)index;
			*item = at;
			return 0;
		}
	}

	/* None. */
	return ENOENT;
}

/*
 * Reads how far a paired phone was brought in (the contacts' and the calls'
 * marks): 0 with the marks (0 for a line not there), ENOENT when nothing was,
 * or EINVAL for an address that is not one.
 */
int
ph_store_sync_load(
	const char *address,
	struct ph_sync_marks *marks)
{
	char path[STORE_PATH_MAX];
	char line[STORE_LINE_MAX];
	long long value;
	char *read_line;
	FILE *file;
	int fields;
	int error;

	/* The file of the phone. */
	memset(marks, 0, sizeof(*marks));
	error = store_sync_path(address, path, sizeof(path));
	if (error != 0)
		return error;
	file = fopen(path, "r");
	if (file == NULL)
		return ENOENT;

	/* Each line it knows; another is left as it is. */
	for (;;) {
		read_line = fgets(line, (int)sizeof(line), file);
		if (read_line == NULL)
			break;

		/* The messages brought in since. */
		fields = sscanf(line, "messages_since %lld", &value);
		if (fields == 1) {
			marks->messages_since = (int64_t)value;
			continue;
		}

		/* The last deep synchronisation. */
		fields = sscanf(line, "deep_at %lld", &value);
		if (fields == 1) {
			marks->deep_at = (int64_t)value;
			continue;
		}

		/* The last whole reading of the contacts. */
		fields = sscanf(line, "contacts_at %lld", &value);
		if (fields == 1) {
			marks->contacts_at = (int64_t)value;
			continue;
		}

		/* The calls brought in since. */
		fields = sscanf(line, "calls_since %lld", &value);
		if (fields == 1)
			marks->calls_since = (int64_t)value;
	}

	/* Succeeded: read. */
	fclose(file);
	return 0;
}

/*
 * Writes how far a paired phone was brought in: every mark's line, and after
 * them the lines of the file this program does not know, as they were (minor
 * 6).  Returns 0, EINVAL for an address that is not one, or an errno value.
 */
int
ph_store_sync_save(
	const char *address,
	const struct ph_sync_marks *marks)
{
	char path[STORE_PATH_MAX];
	char line[STORE_LINE_MAX];
	char text[STORE_LINE_MAX * 4U];
	char *read_line;
	size_t used;
	size_t length;
	FILE *file;
	int written;
	int known;
	int error;

	/* The file of the phone and the marks' lines. */
	error = store_sync_path(address, path, sizeof(path));
	if (error != 0)
		return error;
	written = snprintf(text,
			   sizeof(text),
			   "messages_since %lld\ndeep_at %lld\ncontacts_at %lld\ncalls_since %lld\n",
			   (long long)marks->messages_since,
			   (long long)marks->deep_at,
			   (long long)marks->contacts_at,
			   (long long)marks->calls_since);
	if (written < 0 || (size_t)written >= sizeof(text))
		return E2BIG;
	used = (size_t)written;

	/* The lines of the old file not known here, after them (none when there is no file). */
	file = fopen(path, "r");
	while (file != NULL) {
		read_line = fgets(line, (int)sizeof(line), file);
		if (read_line == NULL)
			break;

		/* A mark's line is the new one. */
		known = store_is_mark_line(line);
		if (known)
			continue;

		/* Kept while there is room, with its newline. */
		length = strlen(line);
		if (length == 0U || line[length - 1U] != '\n')
			continue;
		if (used + length >= sizeof(text))
			continue;
		memcpy(text + used, line, length);
		used += length;
		text[used] = '\0';
	}

	/* The old file read. */
	if (file != NULL)
		fclose(file);

	/* Written. */
	error = store_write_file(path, text, used);
	if (error != 0)
		return error;

	/* Succeeded: kept. */
	return 0;
}

/*
 * Plans what a whole reading of the phone's contacts lets go of: current are
 * the keys of the copy, received those of the reading, missing those the last
 * reading did not have (received and missing sorted, ph_phonebook_sort_keys).
 * The reading counts only when it ended (complete), no page was capped, and
 * it brought one key at least and half of the copy's.  Then a key of the copy
 * not received is removed (remove[i] 1) when the last reading missed it too,
 * else it is missing from now on (missing_next[i] 1).  Returns 1 when the
 * reading counts, 0 when it does not (nothing to remove, the missing keys
 * kept as they were).
 */
int
ph_phonebook_prune_plan(
	const char *const *current,
	size_t current_count,
	const char *const *received,
	size_t received_count,
	const char *const *missing,
	size_t missing_count,
	int complete,
	unsigned capped,
	unsigned char *remove,
	unsigned char *missing_next)
{
	const void *found;
	size_t index;

	/* Nothing planned yet. */
	if (current_count > 0U) {
		memset(remove, 0, current_count);
		memset(missing_next, 0, current_count);
	}

	/* A reading that ended, with no page capped. */
	if (!complete)
		return 0;
	if (capped != 0U)
		return 0;

	/* One key at least, and half of the copy's (a phone that showed little for a while removes nothing). */
	if (received_count == 0U)
		return 0;
	if (received_count * 2U < current_count)
		return 0;

	/* Each key of the copy the reading did not bring. */
	for (index = 0U; index < current_count; index++) {
		found = bsearch(&current[index], received, received_count, sizeof(received[0]), store_key_compare);
		if (found != NULL)
			continue;

		/* Missed twice: removed; missed once: missing. */
		found = NULL;
		if (missing_count > 0U)
			found = bsearch(&current[index], missing, missing_count, sizeof(missing[0]), store_key_compare);
		if (found != NULL) {
			remove[index] = 1U;
		} else {
			missing_next[index] = 1U;
		}
	}

	/* Succeeded: the reading counts. */
	return 1;
}

/*
 * Sorts keys for ph_phonebook_prune_plan.
 */
void
ph_phonebook_sort_keys(
	const char **keys,
	size_t count)
{
	/* Nothing to sort. */
	if (count < 2U)
		return;

	/* By their bytes. */
	qsort(keys, count, sizeof(keys[0]), store_key_compare);
}

/*
 * Tells whether the copy of a phone's contacts (taken from the phone at
 * copy_address, "AA:BB:CC:DD:EE:FF") is to be let go of, from the link's
 * state: the record is
 * known and gone (record 1), or known and this user's (record 2, owner 1)
 * with the switch off for that phone or with another phone.  Not while the
 * record is not known (record 0), nor another user's.  Returns 1 to let it
 * go, 0 to keep it.
 */
int
ph_phonebook_forget(
	const char *copy_address,
	const struct kl_phone_link *link)
{
	int differs;

	/* No copy. */
	if (copy_address == NULL || copy_address[0] == '\0')
		return 0;

	/* The record not known: nothing to decide on. */
	if (link->record == 0U)
		return 0;

	/* The record gone (unpaired, forgotten). */
	if (link->record == 1U)
		return 1;

	/* Another user's record says nothing of this user's copy. */
	if (!link->owner)
		return 0;

	/* This user's record of another phone. */
	differs = strcasecmp(link->address, copy_address);
	if (link->address[0] != '\0' && differs != 0)
		return 1;

	/* This user's record of the same phone, its switch off (Stop using as phone). */
	if (differs == 0 && !link->enabled)
		return 1;

	/* Succeeded: kept. */
	return 0;
}

/*
 * Resolves an imported name only when no editable local contact owns the
 * number.
 */
const char *
ph_store_phone_name(
	const char *number)
{
	char key[PH_NUMBER_KEY_MAX];
	char other[PH_NUMBER_KEY_MAX];
	const char *name;
	size_t i;
	int error;
	int same;

	/* Compares local contacts by normalized number, excluding conversation rows. */
	error = ph_number_key(number, key, sizeof(key));
	if (error != 0)
		return NULL;
	for (i = 0U; i < store_contact_count; i++) {
		if (store_contacts[i].conversation)
			continue;
		error = ph_number_key(store_contacts[i].number, other, sizeof(other));
		if (error != 0)
			continue;
		same = strcmp(key, other);
		if (same == 0)
			return NULL;
	}

	/* Succeeded: only this number's imported name is eligible. */
	name = ph_phonebook_name(number);
	return name;
}

/*
 * Applies imported names without adding, removing or reordering rows.
 */
void
ph_store_apply_phone_names(
	void)
{
	struct ph_contact *contact;
	const char *name;
	char *copy;
	size_t i;

	/* Updates only dialable conversation rows; missing names remain as last shown. */
	for (i = 0U; i < store_contact_count; i++) {
		contact = &store_contacts[i];
		contact->phone_named = 0;
		if (!contact->conversation || contact->number[0] == '\0')
			continue;
		name = ph_store_phone_name(contact->number);
		if (name == NULL)
			continue;
		copy = strdup(name);
		if (copy == NULL)
			continue;
		free(contact->name);
		contact->name = copy;
		contact->phone_named = 1;
		store_initials(name, contact->initials, sizeof(contact->initials));
		contact->color = store_color(name);
	}
}

/*
 * Gets the reserved conversation for calls without a caller number.
 */
long
ph_store_withheld_conversation(
	int create)
{
	long contact;

	/* Finds or creates one stable row, never an empty normalized number. */
	contact = store_special_conversation("w", "No caller ID", create);
	if (contact < 0)
		return -1;

	/* Succeeded: the row has no dialable peer. */
	return contact;
}

/*
 * Imports one line call without notifying or rewriting a known call.
 */
int
ph_store_phone_call(
	const char *address,
	const struct kl_phone_item *call)
{
	struct ph_item made;
	char source[STORE_LINE_MAX];
	char path[STORE_PATH_MAX];
	char peer[STORE_LINE_MAX];
	char extra[STORE_LINE_MAX + 8U];
	long contact;
	size_t item;
	int valid;
	int known;
	int error;

	/* Rejects unsupported call identities before touching storage. */
	valid = store_key_valid(call->key);
	if (!valid || call->folder > 2U)
		return EINVAL;
	(void)snprintf(source, sizeof(source), "bt:%s:pbap:%s", address, call->key);
	known = store_find_key(source, call->key, 'c', &contact, &item);
	if (known)
		return 0;

	/* Withheld calls have their own reserved conversation. */
	if (call->peer[0] == '\0') {
		contact = ph_store_withheld_conversation(1);
	} else {
		contact = ph_store_conversation(call->peer, call->name, 1);
	}

	/* Reports when no row can retain this call. */
	if (contact < 0)
		return ENOSPC;

	/* Maps received, dialled and missed history onto the existing call timeline. */
	memset(&made, 0, sizeof(made));
	made.kind = PH_CALL;
	made.channel = PH_LINE;
	made.date = (time_t)call->time;
	made.state = PH_STATE_ANSWERED;
	if (call->folder == 1U) {
		made.outgoing = 1;
		made.state = PH_STATE_NONE;
	} else if (call->folder == 2U) {
		made.state = PH_STATE_MISSED;
	}

	/* Preserves the phone-qualified identity and available caller name. */
	made.source = source;
	if (call->name[0] != '\0')
		made.name = (char *)call->name;
	made.partial = call->partial;
	if (call->zone == 3U)
		made.partial = 1;
	(void)snprintf(path, sizeof(path), "%s/messages/%s/c%s.txt", store_root, store_contacts[contact].id, call->key);
	made.path = path;

	/* Preserves the actual peer in overflow and ordinary call files. */
	store_clean_line(call->peer, peer, sizeof(peer));
	(void)snprintf(extra, sizeof(extra), "Peer: %s\n", peer);
	made.extra = extra;
	error = store_write_item(&made, path);
	if (error != 0)
		return error;
	error = store_append_item(contact, &made);
	if (error != 0)
		return error;
	(void)store_place_item(contact, store_contacts[contact].item_count - 1U);

	/* Succeeded: call history is retained without an unread notification. */
	return 0;
}

/*
 * Persists permanent media paths beside the message, preserving its key and
 * caption.
 */
int
ph_store_media(
	long contact,
	size_t item,
	const struct ph_received *received)
{
	struct ph_item *kept;
	struct ph_item updated;
	size_t index;
	int error;

	/* All paths are completed imports, never temporary receive files. */
	if (received == NULL)
		return EINVAL;
	if (contact < 0 || (size_t)contact >= store_contact_count || item >= store_contacts[contact].item_count || received->count > PH_MEDIA_MAX)
		return EINVAL;

	/* Builds a replacement without taking ownership of the current paths. */
	kept = &store_contacts[contact].items[item];
	updated = *kept;
	memset(updated.media, 0, sizeof(updated.media));
	updated.media_count = 0U;
	error = 0;

	/* Copies each validated path before publishing any replacement. */
	for (index = 0U; index < received->count; index++) {
		/* Refuses an incomplete or temporary-relative attachment reference. */
		if (received->paths[index] == NULL || received->paths[index][0] != '/') {
			error = EINVAL;
			break;
		}

		/* Owns one path independently of the receiver and the old message. */
		updated.media[index] = strdup(received->paths[index]);
		if (updated.media[index] == NULL) {
			error = ENOMEM;
			break;
		}

		/* Counts only independently owned paths for failure cleanup. */
		updated.media_video[index] = received->video[index];
		updated.media_count++;
	}

	/* Commits only after every path copy succeeded. */
	if (error == 0)
		error = store_write_item(&updated, kept->path);

	/* A failed replacement leaves both the old file and its paths intact. */
	if (error != 0) {
		/* Releases only the newly copied prefix. */
		for (index = 0U; index < updated.media_count; index++)
			free(updated.media[index]);
		return error;
	}

	/* The atomic message write succeeded; replace the in-memory paths. */
	for (index = 0U; index < kept->media_count; index++)
		free(kept->media[index]);
	*kept = updated;

	/* Succeeded: the message file and in-memory attachment paths agree. */
	return 0;
}

/* Reads every editable local contact file. */
static int
store_load_contacts(
	void)
{
	char path[STORE_PATH_MAX];
	char id[256];
	struct dirent *entry;
	size_t length;
	DIR *folder;
	int named;
	int error;

	/* The folder. */
	(void)snprintf(path, sizeof(path), "%s/contacts", store_root);
	folder = opendir(path);
	if (folder == NULL)
		return errno;

	/* Each .vcf file. */
	error = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;

		/* Another file, or a name too long for an ID. */
		named = store_is_named(entry->d_name, ".vcf");
		length = strlen(entry->d_name);
		if (!named || length - 4U >= sizeof(id))
			continue;

		/* The contact of its ID. */
		memcpy(id, entry->d_name, length - 4U);
		id[length - 4U] = '\0';
		error = store_load_contact(id);
		if (error != 0)
			break;
	}

	/* The folder is read. */
	closedir(folder);

	/* A failure to keep one. */
	if (error != 0)
		return error;

	/* Succeeded: every contact is read. */
	return 0;
}

/* Reads one contact's file and its items. */
static int
store_load_contact(
	const char *id)
{
	char path[STORE_PATH_MAX];
	char line[STORE_LINE_MAX];
	char name[STORE_LINE_MAX];
	char number[STORE_LINE_MAX];
	char *colon;
	char *end;
	FILE *file;
	int same;
	int error;

	/* The file. */
	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", store_root, id);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* Its FN and TEL lines (a parameter after TEL, "TEL;TYPE=cell:", is allowed). */
	name[0] = '\0';
	number[0] = '\0';
	for (;;) {
		end = fgets(line, (int)sizeof(line), file);
		if (end == NULL)
			break;

		/* The line without its end, and its value after the colon. */
		line[strcspn(line, "\r\n")] = '\0';
		colon = strchr(line, ':');
		if (colon == NULL)
			continue;
		*colon = '\0';

		/* The name. */
		same = strcmp(line, "FN");
		if (same == 0) {
			(void)snprintf(name, sizeof(name), "%s", colon + 1);
			continue;
		}

		/* The number, with or without parameters. */
		same = strncmp(line, "TEL", 3U);
		if (same == 0)
			(void)snprintf(number, sizeof(number), "%s", colon + 1);
	}

	/* The file is read. */
	fclose(file);

	/* A contact without a number is not one. */
	if (number[0] == '\0')
		return 0;
	if (name[0] == '\0')
		(void)snprintf(name, sizeof(name), "%s", number);

	/* Kept, then its items. */
	error = store_append_contact(id, name, number);
	if (error == ENOSPC) {
		ph_log("STORE skipped local contact at row limit");
		return 0;
	}

	/* Reports an allocation failure while keeping existing contacts intact. */
	if (error != 0)
		return error;
	error = store_load_items((long)store_contact_count - 1L, id);
	if (error != 0)
		return error;

	/* Succeeded: the contact is read. */
	return 0;
}

/*
 * Reads the numbers' conversations: each folder of messages that is no
 * contact's, named for a number's key, is read as the contact's of that
 * number, or else as a conversation of its own.  A number's folder without a
 * message makes no row.
 */
static int
store_load_conversations(
	void)
{
	char path[STORE_PATH_MAX];
	char key[PH_NUMBER_KEY_MAX];
	struct dirent *entry;
	struct ph_contact *kept;
	size_t index;
	long contact;
	char *name;
	DIR *folder;
	int with_items;
	int decoded;
	int failed;
	int same;
	int error;

	/* The folder of the messages. */
	(void)snprintf(path, sizeof(path), "%s/messages", store_root);
	folder = opendir(path);
	if (folder == NULL)
		return 0;

	/* Each folder named for a number's key, not a contact's own. */
	error = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		decoded = store_folder_key(entry->d_name, key, sizeof(key));
		if (decoded != 0)
			continue;

		/* A contact's own folder was read with the contact. */
		same = 1;
		for (index = 0; index < store_contact_count; index++) {
			same = strcmp(store_contacts[index].id, entry->d_name);
			if (same == 0)
				break;
		}

		/* Read already. */
		if (same == 0)
			continue;

		/* A number's folder left without a message (its messages moved away, or none ever came) is no conversation. */
		if (entry->d_name[0] == 'n' || entry->d_name[0] == 'a') {
			with_items = store_folder_has_items(entry->d_name);
			if (!with_items)
				continue;
		}

		/* The contact of that number, or a conversation of its own named by the number. */
		contact = ph_store_conversation(key, NULL, 0);
		if (entry->d_name[0] == 'o' || entry->d_name[0] == 'w') {
			name = "Other numbers";
			if (entry->d_name[0] == 'w')
				name = "No caller ID";
			contact = store_special_conversation(entry->d_name, name, 1);
		}

		/* Older stores beyond the bound remain open; skipped rows are logged. */
		if (contact < 0) {
			error = store_append_contact(entry->d_name, key, key);
			if (error == ENOSPC) {
				ph_log("STORE skipped conversation at row limit");
				error = 0;
				continue;
			}

			/* Reports allocation failures rather than silently losing a readable row. */
			if (error != 0)
				break;
			contact = (long)store_contact_count - 1L;
			store_contacts[contact].conversation = 1;
		}

		/* Its items. */
		error = store_load_items(contact, entry->d_name);
		if (error != 0)
			break;

		/* A conversation of its own is named as the phone named the other side last. */
		kept = &store_contacts[contact];
		if (!kept->conversation || kept->number[0] == '\0')
			continue;
		for (index = kept->item_count; index > 0U; index--) {
			if (kept->items[index - 1U].name == NULL || kept->items[index - 1U].name[0] == '\0')
				continue;

			/* The name (the key stays without memory). */
			failed = 0;
			name = store_copy(kept->items[index - 1U].name, &failed);
			if (failed)
				break;
			free(kept->name);
			kept->name = name;
			store_initials(kept->items[index - 1U].name, kept->initials, sizeof(kept->initials));
			kept->color = store_color(kept->items[index - 1U].name);
			break;
		}
	}

	/* The folder is read. */
	closedir(folder);
	if (error != 0)
		return error;

	/* Succeeded: every conversation is read. */
	return 0;
}

/* Tells whether a folder of messages holds a message's file. */
static int
store_folder_has_items(
	const char *folder_name)
{
	char path[STORE_PATH_MAX];
	struct dirent *entry;
	DIR *folder;
	int named;

	/* The folder (none that cannot be read holds nothing). */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, folder_name);
	folder = opendir(path);
	if (folder == NULL)
		return 0;

	/* The first .txt file is enough. */
	named = 0;
	while (!named) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		named = store_is_named(entry->d_name, ".txt");
	}

	/* The folder is done with. */
	closedir(folder);

	/* Reports whether there was one. */
	return named;
}

/* Reads a contact's items of a folder (its own, or a number's read as its), oldest first. */
static int
store_load_items(
	long contact,
	const char *folder_name)
{
	char path[STORE_PATH_MAX];
	char item_path[STORE_PATH_MAX + 256U + 2U];
	struct dirent *entry;
	DIR *folder;
	int named;
	int error;

	/* The folder (a contact without one has no items). */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, folder_name);
	folder = opendir(path);
	if (folder == NULL)
		return 0;

	/* Each .txt file. */
	error = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		named = store_is_named(entry->d_name, ".txt");
		if (!named)
			continue;

		/* The item of the file. */
		(void)snprintf(item_path, sizeof(item_path), "%s/%s", path, entry->d_name);
		error = store_load_item(contact, item_path);
		if (error != 0)
			break;
	}

	/* The folder is read; a failure to keep an item ends the reading. */
	closedir(folder);
	if (error != 0)
		return error;

	/* Succeeded: the timeline is read, oldest first. */
	store_sort_items(contact);
	return 0;
}

/* Sorts a contact's timeline, oldest first. */
static void
store_sort_items(
	long contact)
{
	struct ph_contact *kept;
	struct ph_item moved;
	size_t i;
	size_t at;

	/* Each moved back past the newer ones before it. */
	kept = &store_contacts[contact];
	for (i = 1; i < kept->item_count; i++) {
		moved = kept->items[i];
		at = i;
		while (at > 0U && store_item_later(&kept->items[at - 1U], &moved)) {
			kept->items[at] = kept->items[at - 1U];
			at--;
		}

		/* Its place. */
		kept->items[at] = moved;
	}
}

/*
 * Whether one item goes after another in a timeline: by the time, then
 * for the same second by the serial in its file's name
 * (<date>-<serial>-<direction>.txt), so that a reopened store keeps the
 * order whatever order the folder is read in.
 */
static int
store_item_later(
	const struct ph_item *left,
	const struct ph_item *right)
{
	unsigned long left_serial;
	unsigned long right_serial;

	/* By the time. */
	if (left->date != right->date)
		return left->date > right->date;

	/* The same second: by the serial. */
	left_serial = store_path_serial(left->path);
	right_serial = store_path_serial(right->path);
	return left_serial > right_serial;
}

/* The serial in an item's file's name (0 for a name without one). */
static unsigned long
store_path_serial(
	const char *path)
{
	const char *name;
	const char *dash;

	/* The file's name and the number after its first '-'. */
	if (path == NULL)
		return 0UL;
	name = strrchr(path, '/');
	if (name == NULL)
		name = path;
	dash = strchr(name, '-');
	if (dash == NULL)
		return 0UL;
	return strtoul(dash + 1, NULL, 10);
}

/* Reads one item's file. */
static int
store_load_item(
	long contact,
	const char *path)
{
	struct ph_item item;
	char *extra;
	char *text;
	char *line;
	char *next;
	char *colon;
	char *body;
	size_t extra_length;
	size_t length;
	FILE *file;
	int known;
	int error;

	/* The file's bytes. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	text = malloc(STORE_ITEM_MAX);
	if (text == NULL) {
		fclose(file);
		return ENOMEM;
	}

	/* Up to the most an item keeps. */
	length = fread(text, 1U, STORE_ITEM_MAX - 1U, file);
	fclose(file);
	text[length] = '\0';

	/* The header's lines up to the empty one (those not known kept as they were). */
	memset(&item, 0, sizeof(item));
	item.path = (char *)path;
	body = NULL;
	extra = NULL;
	extra_length = 0U;
	error = 0;
	for (line = text; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		}

		/* Without a CR. */
		line[strcspn(line, "\r")] = '\0';

		/* The empty line: the words after it. */
		if (line[0] == '\0') {
			body = next;
			break;
		}

		/* A key and its value. */
		colon = strchr(line, ':');
		if (colon == NULL)
			continue;
		*colon = '\0';
		colon++;
		while (*colon == ' ')
			colon++;
		known = store_item_field(&item, line, colon);
		if (known)
			continue;

		/* A line of a later program's. */
		error = store_extra_add(&extra, &extra_length, line, colon);
		if (error != 0)
			break;
	}

	/* No memory for the lines not known. */
	if (error != 0) {
		free(extra);
		free(text);
		return error;
	}

	/* The words, without the line end at their end. */
	if (body != NULL) {
		length = strlen(body);
		while (length > 0U && (body[length - 1U] == '\n' || body[length - 1U] == '\r'))
			length--;
		body[length] = '\0';
		if (length != 0U)
			item.text = body;
	}

	/* Kept. */
	item.extra = extra;
	error = store_append_item(contact, &item);
	free(extra);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the item is read. */
	return 0;
}

/* Adds a header's line not known ("key: value") to those kept.  Returns 0 or ENOMEM. */
static int
store_extra_add(
	char **extra,
	size_t *length,
	const char *key,
	const char *value)
{
	char *grown;
	size_t added;

	/* Room for the line and the NUL. */
	added = strlen(key) + 2U + strlen(value) + 1U;
	grown = realloc(*extra, *length + added + 1U);
	if (grown == NULL)
		return ENOMEM;

	/* The line after the others. */
	(void)snprintf(grown + *length, added + 1U, "%s: %s\n", key, value);
	*extra = grown;
	*length += added;
	return 0;
}

/*
 * Whether a row of the given ID has room: the last row is left for the
 * conversation of other numbers ("o") until it is there.
 */
static int
store_has_room(
	const char *id)
{
	size_t index;
	int have_overflow;
	int reserved;
	int same;

	/* Leaves the last row available for the overflow conversation. */
	reserved = strcmp(id, "o");
	have_overflow = 0;
	for (index = 0U; index < store_contact_count; index++) {
		same = strcmp(store_contacts[index].id, "o");
		if (same == 0)
			have_overflow = 1;
	}

	/* Existing overflow already occupies the reservation, so other rows may use the remainder. */
	if (!have_overflow && reserved != 0 && store_contact_count >= STORE_CONTACTS_MAX - 1U)
		return 0;

	/* Room for one more. */
	return store_contact_count < STORE_CONTACTS_MAX;
}

/* Appends a contact (its strings copied, its initials and color made). */
static int
store_append_contact(
	const char *id,
	const char *name,
	const char *number)
{
	struct ph_contact *grown;
	struct ph_contact *kept;
	size_t capacity;
	int failed;
	int room;

	/* Room for one more. */
	room = store_has_room(id);
	if (!room)
		return ENOSPC;
	if (store_contact_count == store_contact_capacity) {
		capacity = store_contact_capacity * 2U;
		if (capacity == 0U)
			capacity = 16U;
		grown = realloc(store_contacts, capacity * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		store_contacts = grown;
		store_contact_capacity = capacity;
	}

	/* The contact. */
	kept = &store_contacts[store_contact_count];
	memset(kept, 0, sizeof(*kept));
	failed = 0;
	kept->id = store_copy(id, &failed);
	kept->name = store_copy(name, &failed);
	kept->number = store_copy(number, &failed);
	if (failed) {
		free(kept->id);
		free(kept->name);
		free(kept->number);
		return ENOMEM;
	}

	/* The picture standing for the person. */
	store_initials(name, kept->initials, sizeof(kept->initials));
	kept->color = store_color(name);

	/* Succeeded: one more contact. */
	store_contact_count++;
	return 0;
}

/* Appends an item to a contact's timeline (its strings copied, its words made). */
static int
store_append_item(
	long contact,
	const struct ph_item *item)
{
	struct ph_contact *kept;
	struct ph_item *grown;
	struct ph_item *added;
	size_t capacity;
	size_t i;
	int failed;

	/* Room for one more. */
	kept = &store_contacts[contact];
	if (kept->item_count == kept->item_capacity) {
		capacity = kept->item_capacity * 2U;
		if (capacity == 0U)
			capacity = 16U;
		grown = realloc(kept->items, capacity * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		kept->items = grown;
		kept->item_capacity = capacity;
	}

	/* The item, its strings of its own. */
	added = &kept->items[kept->item_count];
	*added = *item;
	added->day = NULL;
	added->time = NULL;
	failed = 0;
	added->text = store_copy(item->text, &failed);
	added->detail = store_copy(item->detail, &failed);
	added->path = store_copy(item->path, &failed);
	added->source = store_copy(item->source, &failed);
	added->name = store_copy(item->name, &failed);
	added->extra = store_copy(item->extra, &failed);

	/* Clears borrowed media pointers before any owned copy can fail. */
	for (i = 0U; i < PH_MEDIA_MAX; i++)
		added->media[i] = NULL;

	/* Copies attachments only while earlier allocations have succeeded. */
	for (i = 0U; i < item->media_count && !failed; i++)
		added->media[i] = store_copy(item->media[i], &failed);

	/* Failed copies must never leave borrowed paths in the retained item. */
	if (failed) {
		store_free_item(added);
		return ENOMEM;
	}

	/* Its number for this run, and the day and time as words. */
	store_item_serial++;
	added->serial = store_item_serial;
	store_words(added, time(NULL));

	/* Counted; an unread one is counted for the list's dot. */
	kept->item_count++;
	if (added->state == PH_STATE_UNREAD)
		kept->unread++;
	return 0;
}

/* Writes an item's file. */
static int
store_write_item(
	const struct ph_item *item,
	const char *path)
{
	char clean[STORE_LINE_MAX];
	const char *words;
	size_t used;
	size_t index;
	char *text;
	int error;

	/* Room for the header and the words. */
	text = malloc(STORE_ITEM_MAX);
	if (text == NULL)
		return ENOMEM;

	/* The header: the fields every item has. */
	used = 0U;
	error = store_put(text, &used, "Kind: %s\nChannel: %s\nDirection: %s\nDate: %lld\nState: %s\n", store_kinds[item->kind], store_channels[item->channel],
	    store_direction(item->outgoing), (long long)item->date, store_states[item->state]);

	/* The detail, and the paired phone's fields. */
	if (error == 0 && item->detail != NULL)
		error = store_put(text, &used, "Detail: %s\n", item->detail);
	if (error == 0 && item->source != NULL)
		error = store_put(text, &used, "Source: %s\n", item->source);
	if (error == 0 && item->partial)
		error = store_put(text, &used, "Partial: yes\n");
	if (error == 0 && item->truncated)
		error = store_put(text, &used, "Truncated: yes\n");
	if (error == 0 && item->name != NULL) {
		store_clean_line(item->name, clean, sizeof(clean));
		error = store_put(text, &used, "Name: %s\n", clean);
	}

	/* Originals belong to the library, independent of this message file. */
	for (index = 0U; index < item->media_count && error == 0; index++) {
		store_clean_line(item->media[index], clean, sizeof(clean));
		if (item->media_video[index]) {
			error = store_put(text, &used, "Media-Video: %s\n", clean);
		} else {
			error = store_put(text, &used, "Media-Photo: %s\n", clean);
		}
	}

	/* The lines a later program wrote, as they were. */
	if (error == 0 && item->extra != NULL)
		error = store_put(text, &used, "%s", item->extra);

	/* The empty line and the words. */
	words = "";
	if (item->text != NULL)
		words = item->text;
	if (error == 0)
		error = store_put(text, &used, "\n%s\n", words);

	/* An item larger than a file keeps. */
	if (error != 0) {
		free(text);
		return error;
	}

	/* Written. */
	error = store_write_file(path, text, used);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the item. */
	return 0;
}

/* Adds formatted text to an item's file being made.  Returns 0, or E2BIG when it does not fit. */
static int
store_put(
	char *text,
	size_t *used,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	/* The text after what is there. */
	va_start(arguments, format);
	length = vsnprintf(text + *used, STORE_ITEM_MAX - *used, format, arguments);
	va_end(arguments);

	/* Larger than the room left. */
	if (length < 0 || (size_t)length >= STORE_ITEM_MAX - *used)
		return E2BIG;

	/* Succeeded: added. */
	*used += (size_t)length;
	return 0;
}

/* Writes a file beside its place and renames it over it. */
static int
store_write_file(
	const char *path,
	const char *text,
	size_t length)
{
	char fresh[STORE_PATH_MAX + 8U];
	size_t written;
	FILE *file;
	int status;

	/* The new file. */
	(void)snprintf(fresh, sizeof(fresh), "%s.new", path);
	file = fopen(fresh, "w");
	if (file == NULL)
		return errno;
	written = fwrite(text, 1U, length, file);
	status = fclose(file);
	if (written != length || status != 0)
		return EIO;

	/* In place. */
	status = rename(fresh, path);
	if (status != 0)
		return errno;

	/* Succeeded: the file is written. */
	return 0;
}

/*
 * Sets an item's field from a header line's key and value (a value not
 * known is skipped).  Returns 1 for a key this program knows, 0 for one it
 * keeps as it was.
 */
static int
store_item_field(
	struct ph_item *item,
	const char *key,
	char *value)
{
	int found;
	int video;
	int same;

	/* Kind. */
	same = strcmp(key, "Kind");
	if (same == 0) {
		found = store_word(store_kinds, 4U, value);
		if (found >= 0)
			item->kind = (enum ph_kind)found;
		return 1;
	}

	/* Channel. */
	same = strcmp(key, "Channel");
	if (same == 0) {
		found = store_word(store_channels, 5U, value);
		if (found >= 0)
			item->channel = (enum ph_channel)found;
		return 1;
	}

	/* Direction. */
	same = strcmp(key, "Direction");
	if (same == 0) {
		same = strcmp(value, "out");
		item->outgoing = 0;
		if (same == 0)
			item->outgoing = 1;
		return 1;
	}

	/* Date. */
	same = strcmp(key, "Date");
	if (same == 0) {
		item->date = (time_t)strtoll(value, NULL, 10);
		return 1;
	}

	/* State. */
	same = strcmp(key, "State");
	if (same == 0) {
		found = store_word(store_states, PH_STATES, value);
		if (found >= 0)
			item->state = (enum ph_state)found;
		return 1;
	}

	/* Detail (the line's own text, copied when the item is kept). */
	same = strcmp(key, "Detail");
	if (same == 0) {
		item->detail = value;
		return 1;
	}

	/* The paired phone's message: where it came from. */
	same = strcmp(key, "Source");
	if (same == 0) {
		item->source = value;
		return 1;
	}

	/* Its time was not known. */
	same = strcmp(key, "Partial");
	if (same == 0) {
		same = strcmp(value, "yes");
		item->partial = 0;
		if (same == 0)
			item->partial = 1;
		return 1;
	}

	/* Its words were cut. */
	same = strcmp(key, "Truncated");
	if (same == 0) {
		same = strcmp(value, "yes");
		item->truncated = 0;
		if (same == 0)
			item->truncated = 1;
		return 1;
	}

	/* The other side's name as the phone gave it. */
	same = strcmp(key, "Name");
	if (same == 0) {
		item->name = value;
		return 1;
	}

	/* Repeated paths remain borrowed until store_append_item copies them. */
	video = strcmp(key, "Media-Video");
	same = strcmp(key, "Media-Photo");
	if ((same == 0 || video == 0) && item->media_count < PH_MEDIA_MAX && value[0] == '/') {
		item->media[item->media_count] = value;
		item->media_video[item->media_count] = 0U;
		if (video == 0)
			item->media_video[item->media_count] = 1U;
		item->media_count++;
		return 1;
	}

	/* A key of a later program's. */
	return 0;
}

/* Finds a word in a table; its index, or -1. */
static int
store_word(
	const char *const *words,
	size_t count,
	const char *word)
{
	size_t index;
	int same;

	/* Each word. */
	for (index = 0; index < count; index++) {
		same = strcmp(words[index], word);
		if (same == 0)
			return (int)index;
	}

	/* Not known. */
	return -1;
}

/* Makes an item's day and time as words ("Today", "Yesterday", "Sat, 3 Oct"; "09:41") and an outgoing message's detail from its state. */
static void
store_words(
	struct ph_item *item,
	time_t now)
{
	struct tm when;
	struct tm today;
	char day[32];
	char clock[16];
	const char *state;
	char *copied;
	long days;
	int failed;

	/* The date and today in the local time, and how many calendar days lie between them. */
	(void)localtime_r(&item->date, &when);
	(void)localtime_r(&now, &today);
	days = store_day_number(&today) - store_day_number(&when);

	/* The day. */
	if (days == 0)
		(void)snprintf(day, sizeof(day), "Today");
	else if (days == 1)
		(void)snprintf(day, sizeof(day), "Yesterday");
	else
		(void)snprintf(day, sizeof(day), "%s, %d %s", store_days[when.tm_wday], when.tm_mday, store_months[when.tm_mon]);
	(void)snprintf(clock, sizeof(clock), "%02d:%02d", when.tm_hour, when.tm_min);

	/* Kept (an old pair is freed). */
	failed = 0;
	free(item->day);
	free(item->time);
	item->day = store_copy(day, &failed);
	item->time = store_copy(clock, &failed);

	/* An outgoing message's detail is its state. */
	if (item->kind != PH_TEXT || !item->outgoing)
		return;
	state = NULL;
	if (item->state == PH_STATE_SENDING || item->state == PH_STATE_UNKNOWN)
		state = "Sending";
	else if (item->state == PH_STATE_SENT)
		state = "Sent";
	else if (item->state == PH_STATE_DELIVERED)
		state = "Delivered";
	else if (item->state == PH_STATE_FAILED)
		state = "Not delivered";
	if (state == NULL)
		return;
	copied = store_copy(state, &failed);
	if (copied == NULL)
		return;
	free(item->detail);
	item->detail = copied;
}

/* Numbers a calendar day, one more each day also from a year into the next one. */
static long
store_day_number(
	const struct tm *day)
{
	long years;

	/* The years before the day's, with their leap days, and the days of its own. */
	years = (long)day->tm_year + 1899L;
	return years * 365L + years / 4L - years / 100L + years / 400L + (long)day->tm_yday;
}

/* Writes a contact's vCard text.  Returns 0, or E2BIG without room. */
static int
store_contact_text(
	const char *name,
	const char *number,
	char *text,
	size_t size,
	size_t *length)
{
	int written;

	/* vCard 3.0 with the name and the number. */
	written = snprintf(text, size, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:%s\r\nTEL:%s\r\nEND:VCARD\r\n", name, number);
	if (written < 0 || (size_t)written >= size)
		return E2BIG;

	/* Succeeded: the text and its length. */
	*length = (size_t)written;
	return 0;
}

/*
 * Makes a contact's new vCard text from its file: the FN and TEL lines the
 * store reads (the last of each) take the new name and number, their folded
 * lines going with them, and every other line stays.  *text (allocated, or
 * NULL when there is no file) is that text.  Returns 0 or an errno value for
 * a file whose lines cannot be kept (unreadable, not a vCard, too large),
 * which is then not to be written over.
 */
static int
store_vcard_kept(
	const char *path,
	const char *name,
	const char *number,
	char **text,
	size_t *length)
{
	char *old;
	char *made;
	const char *colon;
	size_t size;
	size_t start;
	size_t end;
	size_t bound;
	size_t used;
	size_t name_at;
	size_t other_name_at;
	size_t number_at;
	size_t end_at;
	int prefix;
	int same;
	int skipping;
	int error;

	/* The file as it is. */
	*text = NULL;
	error = store_read_vcard(path, &old, &size);
	if (error != 0)
		return error;
	if (old == NULL)
		return 0;

	/* Where the name, the number and the card's end are (size: not there). */
	name_at = size;
	other_name_at = size;
	number_at = size;
	end_at = size;
	for (start = 0U; start < size; start = end) {
		end = store_line_end(old, size, start);
		colon = memchr(old + start, ':', end - start);
		if (colon == NULL)
			continue;
		same = strncmp(old + start, "FN:", 3U);
		if (same == 0)
			name_at = start;
		same = strncmp(old + start, "FN;", 3U);
		if (same == 0 && other_name_at == size)
			other_name_at = start;
		same = strncmp(old + start, "TEL", 3U);
		if (same == 0)
			number_at = start;
		same = strncasecmp(old + start, "END:VCARD", 9U);
		if (same == 0)
			end_at = start;
	}

	/* Only a whole card's lines can be kept. */
	same = strncasecmp(old, "BEGIN:VCARD", 11U);
	if (same != 0)
		same = strncasecmp(old, "\xef\xbb\xbf" "BEGIN:VCARD", 14U);
	if (same != 0 || end_at == size) {
		free(old);
		return EILSEQ;
	}
	if (name_at == size)
		name_at = other_name_at;

	/* The lines, the two replaced, a missing one added before the end. */
	bound = size + strlen(name) + strlen(number) + 32U;
	made = malloc(bound);
	if (made == NULL) {
		free(old);
		return ENOMEM;
	}
	used = 0U;
	skipping = 0;
	for (start = 0U; start < size; start = end) {
		end = store_line_end(old, size, start);

		/* A replaced line's folded continuations go with it. */
		if (skipping && (old[start] == ' ' || old[start] == '\t'))
			continue;
		skipping = 0;

		/* A missing name or number goes before the card's end. */
		if (start == end_at && name_at == size)
			used += (size_t)snprintf(made + used, bound - used, "FN:%s\r\n", name);
		if (start == end_at && number_at == size)
			used += (size_t)snprintf(made + used, bound - used, "TEL:%s\r\n", number);

		/* The name's line, or the number's (its parameters kept). */
		if (start == name_at) {
			used += (size_t)snprintf(made + used, bound - used, "FN:%s\r\n", name);
			skipping = 1;
			continue;
		}
		if (start == number_at) {
			colon = memchr(old + start, ':', end - start);
			prefix = (int)(colon - (old + start));
			used += (size_t)snprintf(made + used, bound - used, "%.*s:%s\r\n", prefix, old + start, number);
			skipping = 1;
			continue;
		}

		/* Every other line as it was. */
		memcpy(made + used, old + start, end - start);
		used += end - start;
	}
	free(old);

	/* Succeeded: the text with the new words. */
	*text = made;
	*length = used;
	return 0;
}

/*
 * Reads a whole contact's file, NUL-terminated (*text NULL when there is no
 * file).  Returns 0, or an errno value: E2BIG for a file too large, EILSEQ
 * for one with a NUL, or why it cannot be read.
 */
static int
store_read_vcard(
	const char *path,
	char **text,
	size_t *length)
{
	FILE *file;
	char *made;
	const void *nul;
	size_t size;
	int failed;

	/* The file (none: nothing to keep). */
	*text = NULL;
	*length = 0U;
	file = fopen(path, "rb");
	if (file == NULL && errno == ENOENT)
		return 0;
	if (file == NULL)
		return errno;

	/* All of it, one byte more to find a longer one. */
	made = malloc(STORE_VCARD_MAX + 2U);
	if (made == NULL) {
		fclose(file);
		return ENOMEM;
	}
	size = fread(made, 1U, STORE_VCARD_MAX + 1U, file);
	failed = ferror(file);
	fclose(file);
	if (size > STORE_VCARD_MAX) {
		free(made);
		return E2BIG;
	}

	/* One that could not be read whole, or is not text. */
	if (failed) {
		free(made);
		return EIO;
	}
	nul = memchr(made, '\0', size);
	if (nul != NULL) {
		free(made);
		return EILSEQ;
	}

	/* Succeeded: the file's text. */
	made[size] = '\0';
	*text = made;
	*length = size;
	return 0;
}

/* Reports where the line starting at start ends (past its '\n'). */
static size_t
store_line_end(
	const char *text,
	size_t length,
	size_t start)
{
	const char *newline;

	/* Up to the next '\n', or the text's end. */
	newline = memchr(text + start, '\n', length - start);
	if (newline == NULL)
		return length;

	/* Reports the byte after it. */
	return (size_t)(newline - text) + 1U;
}

/*
 * Moves a contact's items kept outside messages/<folder>/ into it, without
 * overwriting a file there.  *moves (allocated, *count of them) says where
 * each was, for store_ungather.  Returns 0 or an errno value (the moved
 * ones put back).
 */
static int
store_gather(
	long contact,
	const char *folder,
	struct store_move **moves,
	size_t *count)
{
	struct ph_contact *kept;
	struct store_move *made;
	char prefix[STORE_PATH_MAX];
	char *from;
	size_t length;
	size_t used;
	size_t index;
	int inside;
	int same;
	int error;

	/* Nothing to move. */
	*moves = NULL;
	*count = 0U;
	kept = &store_contacts[contact];
	if (kept->item_count == 0U)
		return 0;
	made = calloc(kept->item_count, sizeof(made[0]));
	if (made == NULL)
		return ENOMEM;

	/* Each item not already in the folder. */
	(void)snprintf(prefix, sizeof(prefix), "%s/messages/%s/", store_root, folder);
	length = strlen(prefix);
	used = 0U;
	for (index = 0U; index < kept->item_count; index++) {
		if (kept->items[index].path == NULL)
			continue;
		inside = 0;
		same = strncmp(kept->items[index].path, prefix, length);
		if (same == 0)
			inside = strchr(kept->items[index].path + length, '/') == NULL;
		if (inside)
			continue;

		/* Moved; on a failure the ones before go back. */
		error = store_move_item(&kept->items[index], prefix, &from);
		if (error != 0) {
			store_ungather(contact, made, used);
			return error;
		}

		/* Remembered. */
		made[used].item = index;
		made[used].from = from;
		used++;
	}

	/* Succeeded: every item is in the folder. */
	*moves = made;
	*count = used;
	return 0;
}

/*
 * Moves one item's file into a folder (prefix ends with '/'), under a name
 * not there; *from is where it was (the caller frees).  Returns 0 or an
 * errno value (the file where it was).
 */
static int
store_move_item(
	struct ph_item *item,
	const char *prefix,
	char **from)
{
	char target[STORE_PATH_MAX];
	struct stat status;
	const char *base;
	const char *dot;
	char *path;
	unsigned attempt;
	int failed;
	int stem;
	int written;
	int result;

	/* The file's name, and where its ".txt" starts. */
	base = strrchr(item->path, '/');
	if (base == NULL)
		base = item->path;
	else
		base++;
	dot = strrchr(base, '.');
	if (dot == NULL)
		dot = base + strlen(base);
	stem = (int)(dot - base);

	/* The first name not there: the file's own, then with -1, -2 and so on. */
	for (attempt = 0U; attempt < STORE_MOVE_TRIES; attempt++) {
		if (attempt == 0U)
			written = snprintf(target, sizeof(target), "%s%s", prefix, base);
		else
			written = snprintf(target, sizeof(target), "%s%.*s-%u%s", prefix, stem, base, attempt, dot);
		if (written < 0 || (size_t)written >= sizeof(target))
			return ENAMETOOLONG;
		result = lstat(target, &status);
		if (result != 0)
			break;
	}

	/* Only an absent name may be taken. */
	if (attempt >= STORE_MOVE_TRIES)
		return EEXIST;
	if (errno != ENOENT)
		return errno;

	/* The new path, before the file moves. */
	failed = 0;
	path = store_copy(target, &failed);
	if (failed)
		return ENOMEM;
	result = rename(item->path, target);
	if (result != 0) {
		result = errno;
		free(path);
		return result;
	}

	/* Succeeded: the item is in the folder. */
	*from = item->path;
	item->path = path;
	return 0;
}

/* Puts moved items back where they were, the last moved first, and frees the moves. */
static void
store_ungather(
	long contact,
	struct store_move *moves,
	size_t count)
{
	struct ph_item *item;
	size_t index;
	int status;

	/* Each, newest first; one that cannot go back stays where it now is. */
	for (index = count; index > 0U; index--) {
		item = &store_contacts[contact].items[moves[index - 1U].item];
		status = rename(item->path, moves[index - 1U].from);
		if (status != 0) {
			ph_log("STORE move-back error=%d", errno);
			continue;
		}

		/* The path as it was. */
		free(item->path);
		item->path = moves[index - 1U].from;
		moves[index - 1U].from = NULL;
	}

	/* The rest of the list. */
	store_free_moves(moves, count);
}

/* Frees a list of moves. */
static void
store_free_moves(
	struct store_move *moves,
	size_t count)
{
	size_t index;

	/* Each old path, then the list. */
	for (index = 0U; index < count; index++)
		free(moves[index].from);
	free(moves);
}

/* Takes a contact's row (without items) out of the list. */
static void
store_drop_contact(
	long contact)
{
	struct ph_contact *kept;
	size_t after;

	/* Its strings and timeline array. */
	kept = &store_contacts[contact];
	free(kept->items);
	free(kept->id);
	free(kept->name);
	free(kept->number);

	/* The rows after it move up. */
	after = store_contact_count - (size_t)contact - 1U;
	memmove(kept, kept + 1, after * sizeof(kept[0]));
	store_contact_count--;
}

/* Makes the initials of a name: the first character of its first and last words (one for one word). */
static void
store_initials(
	const char *name,
	char *initials,
	size_t size)
{
	const char *last;
	size_t first_length;
	size_t last_length;

	/* Empty names have no initial and no second byte to inspect. */
	if (size == 0U)
		return;
	initials[0] = '\0';
	if (name[0] == '\0')
		return;

	/* The first character (all of its UTF-8 bytes). */
	first_length = 1;
	while (name[first_length] != '\0' && ((unsigned char)name[first_length] & 0xc0U) == 0x80U)
		first_length++;

	/* The last word's first character, when there is a second word. */
	last = strrchr(name, ' ');
	last_length = 0;
	if (last != NULL && last[1] != '\0') {
		last++;
		last_length = 1;
		while (last[last_length] != '\0' && ((unsigned char)last[last_length] & 0xc0U) == 0x80U)
			last_length++;
	}

	/* Both, when they fit. */
	initials[0] = '\0';
	if (first_length + last_length >= size)
		return;
	memcpy(initials, name, first_length);
	if (last_length != 0U)
		memcpy(initials + first_length, last, last_length);
	initials[first_length + last_length] = '\0';
}

/* Chooses a contact's color by its name. */
static kl_color
store_color(
	const char *name)
{
	unsigned long hash;
	size_t index;

	/* A small hash of the name. */
	hash = 5381UL;
	for (index = 0; name[index] != '\0'; index++)
		hash = hash * 33UL + (unsigned char)name[index];

	/* One of the colors. */
	return store_colors[hash % 8UL];
}

/* Sorts the contacts by their latest item, the latest first (those without items last). */
static void
store_sort_contacts(
	void)
{
	struct ph_contact moved;
	time_t moved_latest;
	time_t before_latest;
	size_t i;
	size_t at;

	/* Each moved up past the older ones before it. */
	for (i = 1; i < store_contact_count; i++) {
		moved = store_contacts[i];
		at = i;
		moved_latest = store_latest(&moved);
		while (at > 0U) {
			/* A later one before it stays before it. */
			before_latest = store_latest(&store_contacts[at - 1U]);
			if (before_latest >= moved_latest)
				break;
			store_contacts[at] = store_contacts[at - 1U];
			at--;
		}

		/* Its place. */
		store_contacts[at] = moved;
	}
}

/* Reports the date of a contact's latest item (0 for none). */
static time_t
store_latest(
	const struct ph_contact *contact)
{
	/* No item. */
	if (contact->item_count == 0U)
		return 0;

	/* The last of the timeline. */
	return contact->items[contact->item_count - 1U].date;
}

/* Frees an item's strings. */
static void
store_free_item(
	struct ph_item *item)
{
	size_t index;

	/* Free paths only; originals remain in mediastorage. */
	for (index = 0U; index < item->media_count; index++)
		free(item->media[index]);

	/* Each string (free takes NULL). */
	free(item->day);
	free(item->time);
	free(item->text);
	free(item->detail);
	free(item->path);
	free(item->source);
	free(item->name);
	free(item->extra);
}

/* Copies a string (NULL stays NULL); a failure is noted. */
static char *
store_copy(
	const char *text,
	int *failed)
{
	char *copied;
	size_t length;

	/* Nothing to copy. */
	if (text == NULL)
		return NULL;

	/* The copy. */
	length = strlen(text);
	copied = malloc(length + 1U);
	if (copied == NULL) {
		*failed = 1;
		return NULL;
	}

	/* Its bytes and NUL. */
	memcpy(copied, text, length + 1U);
	return copied;
}

/* Reports the word of an item's direction in its file and name. */
static const char *
store_direction(
	int outgoing)
{
	/* Out. */
	if (outgoing)
		return "out";

	/* In. */
	return "in";
}

/* Tells whether a file's name ends with a suffix (and has something before it). */
static int
store_is_named(
	const char *name,
	const char *suffix)
{
	size_t length;
	size_t suffix_length;
	int same;

	/* Longer than the suffix. */
	length = strlen(name);
	suffix_length = strlen(suffix);
	if (length <= suffix_length)
		return 0;

	/* Ending with it. */
	same = strcmp(name + length - suffix_length, suffix);
	if (same != 0)
		return 0;

	/* Named so. */
	return 1;
}

/*
 * Names the folder of a number's key: "n" and the digits of "+<digits>" (at
 * least six) or of a short number, else "a" and the key's bytes in
 * hexadecimal.  Returns 0, or EINVAL without room.
 */
static int
store_key_folder(
	const char *key,
	char *folder,
	size_t size)
{
	size_t length;
	size_t span;
	size_t index;
	int written;

	/* "+" and six digits or more. */
	length = strlen(key);
	if (key[0] == '+') {
		span = strspn(key + 1, "0123456789");
		if (span == length - 1U && span >= 6U) {
			written = snprintf(folder, size, "n%s", key + 1);
			if (written < 0 || (size_t)written >= size)
				return EINVAL;
			return 0;
		}
	}

	/* A short number's digits. */
	span = strspn(key, "0123456789");
	if (length > 0U && span == length && length < 6U) {
		written = snprintf(folder, size, "n%s", key);
		if (written < 0 || (size_t)written >= size)
			return EINVAL;
		return 0;
	}

	/* Words: their bytes in hexadecimal. */
	if (length == 0U || 1U + length * 2U >= size)
		return EINVAL;
	folder[0] = 'a';
	for (index = 0U; index < length; index++)
		(void)snprintf(folder + 1U + index * 2U, 3U, "%02x", (unsigned char)key[index]);

	/* Succeeded: the folder's name. */
	return 0;
}

/*
 * Reads the number's key a folder is named for (store_key_folder's
 * inverse).  Returns 0, or EINVAL for a folder of another name.
 */
static int
store_folder_key(
	const char *folder,
	char *key,
	size_t size)
{
	unsigned value;
	size_t length;
	size_t span;
	size_t index;
	int fields;
	int written;

	/* Reserved conversations deliberately have no dialable number. */
	if (folder[0] == 'o' || folder[0] == 'w') {
		if (folder[1] != '\0')
			return EINVAL;
		key[0] = '\0';
		return 0;
	}

	/* The digits of a number. */
	length = strlen(folder);
	if (folder[0] == 'n') {
		span = strspn(folder + 1, "0123456789");
		if (length < 2U || span != length - 1U)
			return EINVAL;
		if (span < 6U) {
			/* A short number. */
			written = snprintf(key, size, "%s", folder + 1);
		} else {
			/* A number with its country code. */
			written = snprintf(key, size, "+%s", folder + 1);
		}

		/* No room. */
		if (written < 0 || (size_t)written >= size)
			return EINVAL;
		return 0;
	}

	/* The bytes of words in hexadecimal. */
	if (folder[0] != 'a' || length < 3U || (length - 1U) % 2U != 0U)
		return EINVAL;
	span = strspn(folder + 1, "0123456789abcdef");
	if (span != length - 1U || (length - 1U) / 2U >= size)
		return EINVAL;
	for (index = 0U; index < (length - 1U) / 2U; index++) {
		fields = sscanf(folder + 1U + index * 2U, "%2x", &value);
		if (fields != 1 || value == 0U)
			return EINVAL;
		key[index] = (char)value;
	}

	/* Its end. */
	key[(length - 1U) / 2U] = '\0';

	/* Succeeded: the key. */
	return 0;
}

/* Tells whether a message's key may name a file: 1 to 16 hexadecimal digits. */
static int
store_key_valid(
	const char *key)
{
	size_t length;
	size_t span;

	/* Hexadecimal digits alone, at most sixteen. */
	length = strlen(key);
	span = strspn(key, "0123456789abcdefABCDEF");
	if (length == 0U || length >= STORE_KEY_MAX || span != length)
		return 0;

	/* Succeeded: a key. */
	return 1;
}

/*
 * Finds the item of a message's key: its source ends with ":map:<key>",
 * or its file is s<key>.txt (a program that dropped the source).  Returns
 * 1 with its contact and index, or 0.
 */
static int
store_find_key(
	const char *source,
	const char *key,
	char prefix,
	long *contact,
	size_t *item)
{
	char file_name[STORE_KEY_MAX + 8U];
	const struct ph_item *kept;
	const char *base;
	size_t index;
	size_t at;
	int same;

	/* Matches a full phone-qualified identity, not another phone's key suffix. */
	(void)snprintf(file_name, sizeof(file_name), "%c%s.txt", prefix, key);
	for (index = 0U; index < store_contact_count; index++) {
		for (at = 0U; at < store_contacts[index].item_count; at++) {
			kept = &store_contacts[index].items[at];
			if (kept->source != NULL) {
				same = strcmp(kept->source, source);
				if (same != 0)
					continue;
			} else {
				/* Supports legacy files whose source header was lost. */
				if (kept->path == NULL)
					continue;
				base = strrchr(kept->path, '/');
				if (base == NULL) {
					base = kept->path;
				} else {
					base++;
				}

				/* Matches only source-less legacy files by their kind-specific filename. */
				same = strcmp(base, file_name);
				if (same != 0)
					continue;
			}

			/* Succeeded: reports the existing timeline item. */
			*contact = (long)index;
			*item = at;
			return 1;
		}
	}

	/* No matching item has been imported. */
	return 0;
}

/*
 * Finds the item of a conversation a message of the phone is (the candidates
 * for one message): a message the same way, of the same words, within ten
 * minutes, without a source unless with_source is 1, the nearest in time.
 * Returns 1 with its index, or 0.
 */
static int
store_candidate(
	long contact,
	const struct ph_phone_message *message,
	int with_source,
	size_t *item)
{
	const struct ph_item *kept;
	long long difference;
	long long best_difference;
	size_t index;
	int found;
	int same;

	/* Each message of the conversation. */
	found = 0;
	best_difference = 0;
	for (index = 0U; index < store_contacts[contact].item_count; index++) {
		kept = &store_contacts[contact].items[index];
		if (kept->kind != PH_TEXT || kept->outgoing != message->outgoing || kept->channel != message->channel)
			continue;
		if (kept->source != NULL && !with_source)
			continue;

		/* Within ten minutes. */
		difference = (long long)kept->date - (long long)message->date;
		if (difference < 0)
			difference = -difference;
		if (difference > STORE_MATCH_SECONDS)
			continue;

		/* The same words. */
		same = store_same_words(kept->text, message->text);
		if (!same)
			continue;

		/* The nearest in time. */
		if (found && difference >= best_difference)
			continue;
		found = 1;
		best_difference = difference;
		*item = index;
	}

	/* Found or not. */
	return found;
}

/*
 * Tells whether the words kept are those that came: byte for byte, a CR
 * before an LF aside, and the line ends at their ends aside (the file
 * keeps none).  NULL is no words.
 */
static int
store_same_words(
	const char *kept,
	const char *came)
{
	size_t kept_length;
	size_t came_length;
	size_t i;
	size_t j;

	/* Their lengths without the line ends at their ends. */
	if (kept == NULL)
		kept = "";
	kept_length = strlen(kept);
	while (kept_length > 0U && (kept[kept_length - 1U] == '\n' || kept[kept_length - 1U] == '\r'))
		kept_length--;
	came_length = strlen(came);
	while (came_length > 0U && (came[came_length - 1U] == '\n' || came[came_length - 1U] == '\r'))
		came_length--;

	/* Each byte, a CR before an LF skipped on either side. */
	i = 0U;
	j = 0U;
	while (i < kept_length && j < came_length) {
		if (kept[i] == '\r' && i + 1U < kept_length && kept[i + 1U] == '\n') {
			i++;
			continue;
		}

		/* A CR before an LF that came. */
		if (came[j] == '\r' && j + 1U < came_length && came[j + 1U] == '\n') {
			j++;
			continue;
		}

		/* A byte that differs. */
		if (kept[i] != came[j])
			return 0;
		i++;
		j++;
	}

	/* Both at their ends. */
	if (i != kept_length || j != came_length)
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/*
 * Gives one of the store's messages without a source the phone's key
 * (step 2): its source, the phone's time, no longer partial, one's own
 * sent (delivered stays), its file renamed s<key>.txt.  *placed is where
 * it is in the timeline after.  Returns 0 or an errno value.
 */
static int
store_overlay(
	long contact,
	size_t item,
	const struct ph_phone_message *message,
	size_t *placed)
{
	char source[STORE_LINE_MAX];
	char path[STORE_PATH_MAX];
	struct ph_item *kept;
	const char *slash;
	char *new_source;
	char *new_path;
	char *new_name;
	int failed;
	int status;
	int error;

	/* The source, and the file's new name beside the old. */
	kept = &store_contacts[contact].items[item];
	(void)snprintf(source, sizeof(source), "bt:%s:map:%s", message->address, message->key);
	slash = strrchr(kept->path, '/');
	if (slash == NULL)
		return EINVAL;
	(void)snprintf(path, sizeof(path), "%.*s/s%s.txt", (int)(slash - kept->path), kept->path, message->key);
	failed = 0;
	new_source = store_copy(source, &failed);
	new_path = store_copy(path, &failed);
	new_name = NULL;
	if (kept->name == NULL && message->name != NULL && message->name[0] != '\0')
		new_name = store_copy(message->name, &failed);
	if (failed) {
		free(new_source);
		free(new_path);
		free(new_name);
		return ENOMEM;
	}

	/* The item takes the phone's key and time; one's own sent text is sent (delivered stays). */
	free(kept->source);
	kept->source = new_source;
	if (new_name != NULL)
		kept->name = new_name;
	kept->date = message->date;
	kept->partial = 0;
	if (kept->outgoing && kept->state != PH_STATE_DELIVERED)
		kept->state = PH_STATE_SENT;

	/* Written, then renamed to its key's name. */
	error = store_write_item(kept, kept->path);
	if (error != 0) {
		free(new_path);
		return error;
	}

	/* The new name (the old one kept when it cannot be renamed). */
	status = rename(kept->path, path);
	if (status == 0) {
		free(kept->path);
		kept->path = new_path;
	} else {
		free(new_path);
	}

	/* Succeeded: its words and its place by its time. */
	store_words(kept, time(NULL));
	*placed = store_place_item(contact, item);
	return 0;
}

/*
 * Keeps a new message of the phone in a conversation: s<key>.txt with its
 * source, or (partial) a file of its time and this run's number, marked
 * partial.  *placed is where it is in the timeline.  Returns 0 or an errno
 * value.
 */
static int
store_new_message(
	long contact,
	const struct ph_phone_message *message,
	int partial,
	size_t *placed)
{
	struct ph_item made;
	char source[STORE_LINE_MAX];
	char peer[STORE_LINE_MAX];
	char extra[STORE_LINE_MAX + 8U];
	char path[STORE_PATH_MAX];
	int error;

	/* Its file's name and source. */
	memset(&made, 0, sizeof(made));
	if (partial) {
		store_serial++;
		(void)snprintf(path, sizeof(path), "%s/messages/%s/%lld-%lu-%s.txt", store_root, store_contacts[contact].id, (long long)message->date, store_serial,
			       store_direction(message->outgoing));
		made.partial = 1;
	} else {
		(void)snprintf(path, sizeof(path), "%s/messages/%s/s%s.txt", store_root, store_contacts[contact].id, message->key);
		(void)snprintf(source, sizeof(source), "bt:%s:map:%s", message->address, message->key);
		made.source = source;
	}

	/* The message: received unread unless the phone read it, one's own sent. */
	made.kind = PH_TEXT;
	made.channel = message->channel;
	made.outgoing = message->outgoing;
	made.date = message->date;
	made.state = PH_STATE_UNREAD;
	if (message->read)
		made.state = PH_STATE_READ;
	if (message->outgoing)
		made.state = PH_STATE_SENT;
	made.text = (char *)message->text;
	made.truncated = message->truncated;
	if (message->name != NULL && message->name[0] != '\0')
		made.name = (char *)message->name;
	made.path = path;

	/* Keeps the actual peer even when several numbers share the overflow row. */
	store_clean_line(message->peer, peer, sizeof(peer));
	(void)snprintf(extra, sizeof(extra), "Peer: %s\n", peer);
	if (store_contacts[contact].id[0] == 'o')
		made.extra = extra;

	/* Written. */
	error = store_write_item(&made, path);
	if (error != 0)
		return error;

	/* Kept, in its place by its time. */
	error = store_append_item(contact, &made);
	if (error != 0)
		return error;

	/* Succeeded: where it is. */
	*placed = store_place_item(contact, store_contacts[contact].item_count - 1U);
	return 0;
}

/* Moves an item to its place by its time in its timeline (oldest first; after those of the same time).  Returns its index. */
static size_t
store_place_item(
	long contact,
	size_t item)
{
	struct ph_contact *kept;
	struct ph_item moved;
	size_t at;

	/* Back past the later ones before it. */
	kept = &store_contacts[contact];
	moved = kept->items[item];
	at = item;
	while (at > 0U && kept->items[at - 1U].date > moved.date) {
		kept->items[at] = kept->items[at - 1U];
		at--;
	}

	/* Or, when it did not move back, on past the earlier ones after it. */
	if (at == item) {
		while (at + 1U < kept->item_count && kept->items[at + 1U].date <= moved.date) {
			kept->items[at] = kept->items[at + 1U];
			at++;
		}
	}

	/* Its place. */
	kept->items[at] = moved;
	return at;
}

/* Counts a contact's messages not read, for the list's dot. */
static void
store_count_unread(
	long contact)
{
	struct ph_contact *kept;
	size_t index;

	/* Each unread item. */
	kept = &store_contacts[contact];
	kept->unread = 0U;
	for (index = 0U; index < kept->item_count; index++) {
		if (kept->items[index].state == PH_STATE_UNREAD)
			kept->unread++;
	}
}

/* Copies a line's text with its line ends and other control characters as spaces. */
static void
store_clean_line(
	const char *text,
	char *clean,
	size_t size)
{
	size_t index;

	/* Each byte, while there is room. */
	for (index = 0U; text[index] != '\0' && index + 1U < size; index++) {
		clean[index] = text[index];
		if ((unsigned char)text[index] < 0x20U)
			clean[index] = ' ';
	}

	/* Its end. */
	clean[index] = '\0';
}

/* Tells whether a line of a phone's synchronisation file is one of the marks' (its word then a space). */
static int
store_is_mark_line(
	const char *line)
{
	static const char *const words[] = { "messages_since ", "deep_at ", "contacts_at ", "calls_since " };
	size_t index;
	int differs;

	/* Each mark's word. */
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++) {
		differs = strncmp(line, words[index], strlen(words[index]));
		if (differs == 0)
			return 1;
	}

	/* Another line. */
	return 0;
}

/* Compares two keys (pointers to strings) by their bytes, for qsort and bsearch. */
static int
store_key_compare(
	const void *left,
	const void *right)
{
	const char *const *left_key;
	const char *const *right_key;
	int order;

	/* The strings. */
	left_key = left;
	right_key = right;
	order = strcmp(*left_key, *right_key);

	/* Their order. */
	return order;
}

/* Names the file of a paired phone's synchronisation.  Returns 0, or EINVAL for an address that is not "AA:BB:CC:DD:EE:FF". */
static int
store_sync_path(
	const char *address,
	char *path,
	size_t size)
{
	size_t length;
	size_t span;

	/* Hexadecimal digits and colons, of an address's length. */
	length = strlen(address);
	span = strspn(address, "0123456789abcdefABCDEF:");
	if (length != 17U || span != length)
		return EINVAL;

	/* Its path. */
	(void)snprintf(path, size, "%s/sync/bt-%s.state", store_root, address);
	return 0;
}

/* Finds or creates a reserved row, making its directory only after allocation. */
static long
store_special_conversation(
	const char *id,
	const char *name,
	int create)
{
	char path[STORE_PATH_MAX];
	size_t i;
	int same;
	int error;

	/* Reuses the reserved row regardless of the ordinary row limit. */
	for (i = 0U; i < store_contact_count; i++) {
		same = strcmp(store_contacts[i].id, id);
		if (same == 0)
			return (long)i;
	}

	/* Leaves an absent reserved conversation uncreated for lookup-only callers. */
	if (!create)
		return -1;
	error = store_append_contact(id, name, "");
	if (error != 0)
		return -1;
	store_contacts[store_contact_count - 1U].conversation = 1;

	/* The row exists before its folder can become visible on the next open. */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, id);
	error = mkdir(path, 0700);
	if (error != 0 && errno != EEXIST)
		ph_log("STORE reserved-folder error=%d", errno);

	/* Succeeded: reports the reserved conversation. */
	return (long)store_contact_count - 1L;
}

/* Loads a reserved folder first when it exists, without creating empty rows on first use. */
static int
store_load_reserved(
	const char *id,
	const char *name)
{
	char path[STORE_PATH_MAX];
	struct stat status;
	long contact;
	int error;

	/* Absence means this reserved conversation has never been used. */
	(void)snprintf(path, sizeof(path), "%s/messages/%s", store_root, id);
	error = stat(path, &status);
	if (error != 0) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	/* Allocates the reserved row before ordinary rows consume their bounded capacity. */
	contact = store_special_conversation(id, name, 1);
	if (contact < 0)
		return ENOMEM;
	error = store_load_items(contact, id);
	if (error != 0)
		return error;

	/* Succeeded: its timeline is already loaded when the ordinary directory scan starts. */
	return 0;
}
