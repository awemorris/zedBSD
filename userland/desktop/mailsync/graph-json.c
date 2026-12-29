/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph's JSON of mail as the records of an account's table
 * (graph-json.h).
 *
 * A change from the service may carry only the fields that changed, so what
 * is read is laid over the record that is there: a field that is missing
 * stays, and a null empties a text or a person.  An element is read whole
 * before anything is changed, so a refused one changes nothing.
 */

#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of the words of a search. */
#define MG_SEARCH_MAX		200U

/*
 * The fields one element carries, before they are laid over a record.  has_
 * tells that the element said the field, so that an emptied one is told from
 * one that is not there.  Every text is owned until it moves into the record.
 */
struct mg_fields {
	char *subject;
	char *message_id;
	char *preview;
	char *folder;
	struct mb_person from;
	struct mb_person *to;
	struct mb_person *cc;
	size_t to_count;
	size_t cc_count;
	int64_t date;
	int read;
	int draft;
	int file;
	int has_subject;
	int has_message_id;
	int has_preview;
	int has_from;
	int has_to;
	int has_cc;
	int has_date;
	int has_read;
	int has_draft;
	int has_file;
};

static int fields_read(struct mj_value *json, struct mg_fields *fields, int *whole);
static void fields_move(struct mg_fields *fields, struct mb_item *item);
static void fields_clear(struct mg_fields *fields);
static int value_is_null(const struct mj_value *value);
static int field_text(struct mj_value *object, const char *key, char **text, int *has);
static int field_flag(struct mj_value *object, const char *key, int *flag, int *has);
static int field_date(struct mj_value *json, struct mg_fields *fields, int *whole);
static int field_sender(struct mj_value *json, struct mg_fields *fields);
static int field_receivers(struct mj_value *json, const char *key, struct mb_person **people, size_t *count, int *has);
static int person_read(struct mj_value *wrapper, struct mb_person *person, int *there);
static void person_clear(struct mb_person *person);
static void people_clear(struct mb_person *people, size_t count);
static int link_of(struct mj_value *page, const char *key, const char *base, char **link);
static int link_allowed(const char *link, const char *base);

/*
 * Reads the id of one element of a page of messages, and whether it tells of
 * a message that is gone.  The id is json's.  Returns 0, or EINVAL when
 * there is no id that can be used.
 */
int
mg_message_id(
	struct mj_value *json,
	const char **id,
	int *removed)
{
	struct mj_value *gone;
	const char *text;
	size_t length;
	int null;

	/* Nothing yet. */
	*id = NULL;
	*removed = 0;
	if (json == NULL || json->type != MJ_OBJECT)
		return EINVAL;

	/* The id, a text that is not too long. */
	text = ol_json_text(json, "id");
	if (text == NULL || text[0] == '\0')
		return EINVAL;
	length = strlen(text);
	if (length > MG_ID_MAX)
		return EINVAL;

	/* A removed message says so. */
	gone = mj_get(json, "@removed");
	if (gone != NULL) {
		null = value_is_null(gone);
		if (!null)
			*removed = 1;
	}

	/* Succeeded: the id is read. */
	*id = text;
	return 0;
}

/*
 * Lays the fields an element has over a record; the others stay.  whole tells
 * that the element says enough for a message that is not known yet, and
 * folder receives the id of the folder it is in (the caller's) or NULL.
 * Returns 0, EINVAL for a field of a wrong type (the record is as it was), or
 * ENOMEM.
 */
int
mg_message_read(
	struct mj_value *json,
	struct mb_item *item,
	int *whole,
	char **folder)
{
	struct mg_fields fields;
	int error;

	/* Nothing yet. */
	*whole = 0;
	*folder = NULL;
	if (json == NULL || json->type != MJ_OBJECT)
		return EINVAL;

	/* Everything the element says, before the record is touched. */
	memset(&fields, 0, sizeof(fields));
	error = fields_read(json, &fields, whole);
	if (error != 0) {
		fields_clear(&fields);
		*whole = 0;
		return error;
	}

	/* The folder is the caller's, the rest moves into the record. */
	*folder = fields.folder;
	fields.folder = NULL;
	fields_move(&fields, item);
	fields_clear(&fields);

	/* Succeeded: the record holds what the element said. */
	return 0;
}

/*
 * Reads one element of a list of folders into a folder whose role and parent
 * the caller sets.  parent_id is json's or NULL, children how many folders are
 * inside.  Returns 0 (the caller frees the folder's id and name), EINVAL or
 * ENOMEM.
 */
int
mg_folder_read(
	struct mj_value *json,
	struct mb_folder *folder,
	const char **parent_id,
	int64_t *children)
{
	struct mj_value *value;
	const char *id;
	const char *name;
	const char *parent;
	size_t length;
	int64_t number;
	int null;
	int error;

	/* Nothing yet. */
	memset(folder, 0, sizeof(*folder));
	folder->unread = -1;
	*parent_id = NULL;
	*children = 0;
	if (json == NULL || json->type != MJ_OBJECT)
		return EINVAL;

	/* A folder needs an id. */
	id = ol_json_text(json, "id");
	if (id == NULL || id[0] == '\0')
		return EINVAL;
	length = strlen(id);
	if (length > MG_ID_MAX)
		return EINVAL;

	/* Its name is a text, or none. */
	name = NULL;
	value = mj_get(json, "displayName");
	if (value != NULL) {
		null = value_is_null(value);
		if (!null && value->type != MJ_STRING)
			return EINVAL;
		if (!null && value->text[0] != '\0')
			name = value->text;
	}

	/* The unread count, when told. */
	value = mj_get(json, "unreadItemCount");
	if (value != NULL) {
		null = value_is_null(value);
		if (!null) {
			error = ol_json_integer(json, "unreadItemCount", &number);
			if (error != 0)
				return EINVAL;
			if (number >= 0)
				folder->unread = number;
		}
	}

	/* How many folders are inside, none when not told. */
	value = mj_get(json, "childFolderCount");
	if (value != NULL) {
		null = value_is_null(value);
		if (!null) {
			error = ol_json_integer(json, "childFolderCount", &number);
			if (error != 0)
				return EINVAL;
			if (number > 0)
				*children = number;
		}
	}

	/* The folder it is in, when told. */
	parent = NULL;
	value = mj_get(json, "parentFolderId");
	if (value != NULL) {
		null = value_is_null(value);
		if (!null && value->type != MJ_STRING)
			return EINVAL;
		if (!null)
			parent = value->text;
	}

	/* The name of its stream comes from its id. */
	error = mb_stream(id, folder->stream);
	if (error != 0)
		return error;

	/* The texts the folder owns. */
	folder->id = strdup(id);
	if (folder->id == NULL)
		return ENOMEM;
	if (name != NULL) {
		folder->name = strdup(name);
		if (folder->name == NULL) {
			free(folder->id);
			folder->id = NULL;
			return ENOMEM;
		}
	}

	/* Succeeded: the folder is read. */
	*parent_id = parent;
	return 0;
}

/*
 * Reads where a page goes on (next) or the mark for the next time (delta).
 * A link is taken only when it goes to the same scheme, host and port as
 * base.  Returns 0 (each result is the caller's, at most one set), EBADMSG or
 * ENOMEM.
 */
int
mg_links(
	struct mj_value *page,
	const char *base,
	char **next,
	char **delta)
{
	int error;

	/* Nothing yet. */
	*next = NULL;
	*delta = NULL;
	if (page == NULL || page->type != MJ_OBJECT || base == NULL)
		return EBADMSG;

	/* The next page, which is all that counts while there is one. */
	error = link_of(page, "@odata.nextLink", base, next);
	if (error != 0)
		return error;
	if (*next != NULL)
		return 0;

	/* Else the mark for the next time. */
	error = link_of(page, "@odata.deltaLink", base, delta);
	if (error != 0)
		return error;

	/* Succeeded: the links are read. */
	return 0;
}

/*
 * Writes a text with every byte but A-Z a-z 0-9 - . _ ~ as %XX.  Returns 0,
 * or EMSGSIZE when it does not fit.
 */
int
mg_encode(
	const char *text,
	char *encoded,
	size_t room)
{
	static const char digits[] = "0123456789ABCDEF";
	const unsigned char *byte;
	size_t used;
	int kept;

	/* Room for at least the end. */
	if (room == 0U)
		return EMSGSIZE;

	/* Each byte as itself or as its two digits. */
	used = 0;
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		/* The letters and digits, and the four marks that need no escape. */
		kept = 0;
		if ((*byte >= 'A' && *byte <= 'Z') || (*byte >= 'a' && *byte <= 'z') || (*byte >= '0' && *byte <= '9'))
			kept = 1;
		else if (*byte == '-' || *byte == '.' || *byte == '_' || *byte == '~')
			kept = 1;

		/* Kept as it is. */
		if (kept) {
			if (used + 1U >= room)
				return EMSGSIZE;
			encoded[used] = (char)*byte;
			used++;
			continue;
		}

		/* Escaped. */
		if (used + 3U >= room)
			return EMSGSIZE;
		encoded[used] = '%';
		encoded[used + 1U] = digits[*byte >> 4];
		encoded[used + 2U] = digits[*byte & 0x0fU];
		used += 3U;
	}

	/* Succeeded: the text is made. */
	encoded[used] = '\0';
	return 0;
}

/*
 * Makes the words of a search: trimmed and cut, in quotes, quotes and
 * backslashes escaped, encoded for a URL.  Returns 0, EINVAL when there is
 * nothing to look for, EMSGSIZE or ENOMEM.
 */
int
mg_search_words(
	const char *text,
	char *encoded,
	size_t room)
{
	char quoted[MG_SEARCH_MAX * 2U + 3U];
	const char *start;
	const char *first;
	char *clean;
	size_t length;
	size_t used;
	size_t at;
	int error;

	/* Without the spaces and line ends around it. */
	start = text;
	while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
		start++;
	length = strlen(start);
	while (length > 0U && (start[length - 1U] == ' ' || start[length - 1U] == '\t' || start[length - 1U] == '\r' || start[length - 1U] == '\n'))
		length--;

	/* Fit for a text of at most MG_SEARCH_MAX bytes. */
	error = mb_text_clean(start, length, MG_SEARCH_MAX, &clean);
	if (error != 0)
		return error;

	/* What cleaning and cutting left at either end goes too. */
	first = clean;
	while (*first == ' ')
		first++;
	length = strlen(first);
	while (length > 0U && first[length - 1U] == ' ')
		length--;

	/* Nothing to look for. */
	if (length == 0U) {
		free(clean);
		return EINVAL;
	}

	/* In quotes, with its quotes and backslashes escaped. */
	used = 0;
	quoted[used] = '"';
	used++;
	for (at = 0; at < length; at++) {
		if (first[at] == '"' || first[at] == '\\') {
			quoted[used] = '\\';
			used++;
		}

		/* The byte itself. */
		quoted[used] = first[at];
		used++;
	}

	/* The closing quote and the end. */
	quoted[used] = '"';
	used++;
	quoted[used] = '\0';
	free(clean);

	/* Fit for a URL. */
	error = mg_encode(quoted, encoded, room);
	if (error != 0)
		return error;

	/* Succeeded: the words are ready. */
	return 0;
}

/* Reads every field an element carries. */
static int
fields_read(
	struct mj_value *json,
	struct mg_fields *fields,
	int *whole)
{
	int has_folder;
	int error;

	/* The texts. */
	error = field_text(json, "subject", &fields->subject, &fields->has_subject);
	if (error != 0)
		return error;
	error = field_text(json, "internetMessageId", &fields->message_id, &fields->has_message_id);
	if (error != 0)
		return error;
	error = field_text(json, "bodyPreview", &fields->preview, &fields->has_preview);
	if (error != 0)
		return error;

	/* The flags. */
	error = field_flag(json, "isRead", &fields->read, &fields->has_read);
	if (error != 0)
		return error;
	error = field_flag(json, "isDraft", &fields->draft, &fields->has_draft);
	if (error != 0)
		return error;
	error = field_flag(json, "hasAttachments", &fields->file, &fields->has_file);
	if (error != 0)
		return error;

	/* The date, the people and the folder. */
	error = field_date(json, fields, whole);
	if (error != 0)
		return error;
	error = field_sender(json, fields);
	if (error != 0)
		return error;
	error = field_receivers(json, "toRecipients", &fields->to, &fields->to_count, &fields->has_to);
	if (error != 0)
		return error;
	error = field_receivers(json, "ccRecipients", &fields->cc, &fields->cc_count, &fields->has_cc);
	if (error != 0)
		return error;
	error = field_text(json, "parentFolderId", &fields->folder, &has_folder);
	if (error != 0)
		return error;

	/* A subject that is said at all is enough for a new message too. */
	if (fields->has_subject)
		*whole = 1;

	/* Succeeded: the fields are read. */
	return 0;
}

/* Replaces in a record every field the element said. */
static void
fields_move(
	struct mg_fields *fields,
	struct mb_item *item)
{
	/* The texts. */
	if (fields->has_subject) {
		free(item->subject);
		item->subject = fields->subject;
		fields->subject = NULL;
	}

	/* The Message-ID. */
	if (fields->has_message_id) {
		free(item->message_id);
		item->message_id = fields->message_id;
		fields->message_id = NULL;
	}

	/* The start of the words. */
	if (fields->has_preview) {
		free(item->preview);
		item->preview = fields->preview;
		fields->preview = NULL;
	}

	/* The sender. */
	if (fields->has_from) {
		person_clear(&item->from);
		item->from = fields->from;
		fields->from.name = NULL;
		fields->from.address = NULL;
	}

	/* The receivers. */
	if (fields->has_to) {
		people_clear(item->to, item->to_count);
		item->to = fields->to;
		item->to_count = fields->to_count;
		fields->to = NULL;
		fields->to_count = 0;
	}

	/* Those in copy. */
	if (fields->has_cc) {
		people_clear(item->cc, item->cc_count);
		item->cc = fields->cc;
		item->cc_count = fields->cc_count;
		fields->cc = NULL;
		fields->cc_count = 0;
	}

	/* The date and the flags. */
	if (fields->has_date)
		item->date = fields->date;
	if (fields->has_read)
		item->read = fields->read;
	if (fields->has_draft)
		item->draft = fields->draft;
	if (fields->has_file)
		item->file = fields->file;
}

/* Releases what of the fields has not moved. */
static void
fields_clear(
	struct mg_fields *fields)
{
	/* The texts. */
	free(fields->subject);
	free(fields->message_id);
	free(fields->preview);
	free(fields->folder);

	/* The people. */
	person_clear(&fields->from);
	people_clear(fields->to, fields->to_count);
	people_clear(fields->cc, fields->cc_count);
}

/* Tells whether a value is JSON's null. */
static int
value_is_null(
	const struct mj_value *value)
{
	int differs;

	/* Null is a literal of that word. */
	if (value->type != MJ_LITERAL || value->text == NULL)
		return 0;
	differs = strcmp(value->text, "null");
	if (differs != 0)
		return 0;

	/* It is null. */
	return 1;
}

/*
 * Reads a text field: missing leaves has 0, null or "" gives no text, a value
 * of another type is EINVAL.
 */
static int
field_text(
	struct mj_value *object,
	const char *key,
	char **text,
	int *has)
{
	struct mj_value *value;
	int null;

	/* Not there. */
	*has = 0;
	value = mj_get(object, key);
	if (value == NULL)
		return 0;

	/* Null empties it. */
	null = value_is_null(value);
	if (null) {
		*has = 1;
		return 0;
	}

	/* Anything but a text is wrong. */
	if (value->type != MJ_STRING || value->text == NULL)
		return EINVAL;

	/* The text, or none when it is empty. */
	if (value->text[0] != '\0') {
		*text = strdup(value->text);
		if (*text == NULL)
			return ENOMEM;
	}

	/* Succeeded: the field is said. */
	*has = 1;
	return 0;
}

/* Reads a true-or-false field: missing or null leaves has 0, another value is EINVAL. */
static int
field_flag(
	struct mj_value *object,
	const char *key,
	int *flag,
	int *has)
{
	struct mj_value *value;
	int null;
	int error;

	/* Not there, or null: the record keeps what it has. */
	*has = 0;
	value = mj_get(object, key);
	if (value == NULL)
		return 0;
	null = value_is_null(value);
	if (null)
		return 0;

	/* True or false. */
	error = ol_json_boolean(object, key, flag);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the flag is said. */
	*has = 1;
	return 0;
}

/* Reads when the message was received; a date says the element is whole. */
static int
field_date(
	struct mj_value *json,
	struct mg_fields *fields,
	int *whole)
{
	struct mj_value *value;
	int64_t seconds;
	int nanoseconds;
	int null;
	int error;

	/* Not there, or null: the record keeps its date. */
	value = mj_get(json, "receivedDateTime");
	if (value == NULL)
		return 0;
	null = value_is_null(value);
	if (null)
		return 0;

	/* A text of a time. */
	if (value->type != MJ_STRING || value->text == NULL)
		return EINVAL;
	error = ol_json_time(value->text, &seconds, &nanoseconds);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the date is said. */
	fields->date = seconds;
	fields->has_date = 1;
	*whole = 1;
	return 0;
}

/*
 * Reads the sender: "from", else "sender".  A null "from" means no sender; a
 * "from" without an address object gives way to "sender".
 */
static int
field_sender(
	struct mj_value *json,
	struct mg_fields *fields)
{
	struct mj_value *from;
	struct mj_value *sender;
	int there;
	int null;
	int error;

	/* Neither: the record keeps its sender. */
	from = mj_get(json, "from");
	sender = mj_get(json, "sender");
	if (from == NULL && sender == NULL)
		return 0;

	/* A null "from" (or, without "from", a null "sender") empties it. */
	fields->has_from = 1;
	if (from != NULL) {
		null = value_is_null(from);
		if (null)
			return 0;
		error = person_read(from, &fields->from, &there);
		if (error != 0)
			return error;
		if (there)
			return 0;
	}

	/* The sender of "sender". */
	if (sender == NULL)
		return 0;
	null = value_is_null(sender);
	if (null)
		return 0;
	error = person_read(sender, &fields->from, &there);
	if (error != 0)
		return error;

	/* Succeeded: the sender is read. */
	return 0;
}

/*
 * Reads a list of receivers, leaving out those without an address: missing
 * leaves has 0, null gives no one, a value of another type is EINVAL.
 */
static int
field_receivers(
	struct mj_value *json,
	const char *key,
	struct mb_person **people,
	size_t *count,
	int *has)
{
	struct mj_value *list;
	struct mj_value *element;
	struct mb_person person;
	size_t elements;
	size_t used;
	int there;
	int null;
	int error;

	/* Not there. */
	*has = 0;
	list = mj_get(json, key);
	if (list == NULL)
		return 0;

	/* Null: no one. */
	null = value_is_null(list);
	if (null) {
		*has = 1;
		return 0;
	}

	/* A list. */
	if (list->type != MJ_ARRAY)
		return EINVAL;

	/* Room for every element of it. */
	elements = 0;
	for (element = list->child; element != NULL; element = element->next)
		elements++;
	if (elements != 0U) {
		*people = calloc(elements, sizeof(**people));
		if (*people == NULL)
			return ENOMEM;
	}

	/* Each receiver with an address. */
	used = 0;
	for (element = list->child; element != NULL; element = element->next) {
		null = value_is_null(element);
		if (null)
			continue;
		memset(&person, 0, sizeof(person));
		error = person_read(element, &person, &there);
		if (error != 0) {
			*count = used;
			return error;
		}

		/* One without an address is passed over. */
		if (!there || person.address == NULL) {
			person_clear(&person);
			continue;
		}

		/* One more receiver. */
		(*people)[used] = person;
		used++;
	}

	/* No one with an address. */
	if (used == 0U) {
		free(*people);
		*people = NULL;
	}

	/* Succeeded: the receivers are read. */
	*count = used;
	*has = 1;
	return 0;
}

/*
 * Reads {"emailAddress":{"name":...,"address":...}} into a person.  there
 * tells that the address object is present.
 */
static int
person_read(
	struct mj_value *wrapper,
	struct mb_person *person,
	int *there)
{
	struct mj_value *email;
	int has;
	int null;
	int error;

	/* A wrapper is an object. */
	*there = 0;
	if (wrapper->type != MJ_OBJECT)
		return EINVAL;

	/* The address object, when there is one. */
	email = mj_get(wrapper, "emailAddress");
	if (email == NULL)
		return 0;
	null = value_is_null(email);
	if (null)
		return 0;
	if (email->type != MJ_OBJECT)
		return EINVAL;

	/* The name and the address. */
	error = field_text(email, "name", &person->name, &has);
	if (error != 0)
		return error;
	error = field_text(email, "address", &person->address, &has);
	if (error != 0) {
		person_clear(person);
		return error;
	}

	/* Succeeded: the person is read. */
	*there = 1;
	return 0;
}

/* Releases a person's texts and empties it. */
static void
person_clear(
	struct mb_person *person)
{
	/* Both texts. */
	free(person->name);
	free(person->address);
	person->name = NULL;
	person->address = NULL;
}

/* Releases a list of people. */
static void
people_clear(
	struct mb_person *people,
	size_t count)
{
	size_t index;

	/* Nothing to release. */
	if (people == NULL)
		return;

	/* Each person, then the list. */
	for (index = 0; index < count; index++)
		person_clear(&people[index]);
	free(people);
}

/* Reads one link of a page; missing or null gives NULL. */
static int
link_of(
	struct mj_value *page,
	const char *key,
	const char *base,
	char **link)
{
	struct mj_value *value;
	int null;
	int allowed;

	/* Not there. */
	value = mj_get(page, key);
	if (value == NULL)
		return 0;
	null = value_is_null(value);
	if (null)
		return 0;

	/* A text that goes where the service is. */
	if (value->type != MJ_STRING || value->text == NULL)
		return EBADMSG;
	allowed = link_allowed(value->text, base);
	if (!allowed)
		return EBADMSG;

	/* The caller's copy. */
	*link = strdup(value->text);
	if (*link == NULL)
		return ENOMEM;

	/* Succeeded: the link is taken. */
	return 0;
}

/*
 * Tells whether a link may be asked for: not too long, without spaces or
 * other than printable ASCII, and with the scheme, host and port of base.
 */
static int
link_allowed(
	const char *link,
	const char *base)
{
	const unsigned char *byte;
	const char *authority;
	const char *path;
	size_t length;
	size_t origin;
	int differs;

	/* Not longer than a request takes. */
	length = strlen(link);
	if (length > OL_HTTP_URL_MAX)
		return 0;

	/* Only printable ASCII without spaces. */
	for (byte = (const unsigned char *)link; *byte != '\0'; byte++) {
		if (*byte <= 0x20U || *byte >= 0x7fU)
			return 0;
	}

	/* The base's scheme, host and port: up to the first slash after "://". */
	authority = strstr(base, "://");
	if (authority == NULL)
		return 0;
	authority += 3;
	path = strchr(authority, '/');
	origin = strlen(base);
	if (path != NULL)
		origin = (size_t)(path - base);

	/* The link starts with them, and its path or query follows. */
	differs = strncmp(link, base, origin);
	if (differs != 0)
		return 0;
	if (link[origin] != '/' && link[origin] != '?')
		return 0;

	/* It goes where the service is. */
	return 1;
}
