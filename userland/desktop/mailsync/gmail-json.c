/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Gmail's JSON of one message.  The headers come as the lines of the mail's
 * head: the words of RFC 2047 are decoded and lists of people are split
 * here.  The snippet comes in HTML's way of writing.  A label is a folder of
 * the account; the messages of no place of the service's own are in the
 * archive.
 */

#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailer/mime-internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The headers taken, each the first of its name. */
#define SEEN_FROM	1U
#define SEEN_TO		2U
#define SEEN_CC		4U
#define SEEN_SUBJECT	8U
#define SEEN_MESSAGE_ID	16U
#define SEEN_TYPE	32U
#define SEEN_DATE	64U

/* The longest entity of a snippet that is read, its & and ; in. */
#define ENTITY_MAX	12U

/* A list of people as it is read. */
struct people_list {
	struct mb_person *people;
	size_t count;
	size_t room;
	int named_too;		/* keep a person who has a name but no address */
};

static int record_copy(const struct mb_item *from, struct mb_item *to);
static int text_copy(const char *from, char **to);
static int people_copy(const struct mb_person *from, size_t count, struct mb_person **to, size_t *copied);
static int numbers_read(struct mj_value *json, struct gm_message *message);
static int labels_read(struct mj_value *json, struct gm_message *message);
static int headers_read(struct mj_value *json, struct gm_message *message);
static int header_take(struct gm_message *message, const char *name, const char *value, unsigned *seen);
static unsigned header_seen(const char *name);
static int header_words(const char *value, char **text);
static int header_date(const char *value, int64_t *date);
static int sender_read(const char *value, struct mb_person *person);
static int people_parse(const char *text, struct people_list *list);
static int person_add(const char *segment, size_t length, struct people_list *list);
static int person_parts(const char *segment, struct mb_person *person);
static int name_of(const char *text, size_t length, char **name);
static void comments_strip(const char *segment, size_t length, char *out);
static void list_free(struct people_list *list);
static int snippet_read(struct mj_value *json, struct gm_message *message);
static size_t entity_read(const char *at, char *out, size_t *written);
static int entity_number(const char *digits, size_t length, unsigned long *code);
static size_t utf8_put(unsigned long code, char *out);
static int piece_copy(const char *text, size_t length, char **copy);
static void piece_trim(const char **text, size_t *length);

/*
 * Reads one message of the service (format=metadata, or any format that has
 * the same fields) into message, which holds nothing on failure.  Returns
 * EINVAL when there is no id that can be used and ENOMEM.
 */
int
gm_message_read(
	struct mj_value *json,
	struct gm_message *message)
{
	const char *id;
	const char *thread;
	int good;
	int error;

	/* Nothing yet. */
	memset(message, 0, sizeof(*message));
	mb_item_init(&message->item);
	if (json == NULL || json->type != MJ_OBJECT)
		return EINVAL;

	/* The id that names the message in every request. */
	id = ol_json_text(json, "id");
	good = gm_id_good(id);
	if (!good)
		return EINVAL;
	message->id = strdup(id);
	if (message->id == NULL)
		return ENOMEM;

	/* The conversation it belongs to. */
	thread = ol_json_text(json, "threadId");
	if (thread != NULL && thread[0] != '\0') {
		message->item.thread = strdup(thread);
		if (message->item.thread == NULL) {
			gm_message_clear(message);
			return ENOMEM;
		}
	}

	/* The labels, the numbers, the head and the snippet. */
	error = labels_read(json, message);
	if (error == 0)
		error = numbers_read(json, message);
	if (error == 0)
		error = headers_read(json, message);
	if (error == 0)
		error = snippet_read(json, message);
	if (error != 0) {
		gm_message_clear(message);
		return error;
	}

	/* The marks of reading and writing are labels too. */
	message->item.read = 1;
	good = gm_message_has(message, "UNREAD");
	if (good)
		message->item.read = 0;
	message->item.draft = gm_message_has(message, "DRAFT");

	/* Succeeded: the message is read. */
	return 0;
}

/*
 * Releases what gm_message_read made; message holds nothing after it.
 */
void
gm_message_clear(
	struct gm_message *message)
{
	size_t index;

	/* The id and the labels. */
	free(message->id);
	for (index = 0U; index < message->label_count; index++)
		free(message->labels[index]);
	free(message->labels);

	/* The record. */
	mb_item_clear(&message->item);

	/* Empty. */
	message->id = NULL;
	message->labels = NULL;
	message->label_count = 0U;
	message->history = 0;
}

/*
 * Copies a message and all it owns into to, which holds nothing on failure.
 * Returns 0 or ENOMEM.
 */
int
gm_message_copy(
	const struct gm_message *from,
	struct gm_message *to)
{
	size_t index;
	int error;

	/* Nothing yet. */
	memset(to, 0, sizeof(*to));
	mb_item_init(&to->item);
	to->history = from->history;

	/* The id and the labels. */
	error = text_copy(from->id, &to->id);
	if (error == 0 && from->label_count != 0U) {
		to->labels = calloc(from->label_count, sizeof(*to->labels));
		if (to->labels == NULL)
			error = ENOMEM;
	}
	for (index = 0U; index < from->label_count && error == 0; index++) {
		error = text_copy(from->labels[index], &to->labels[index]);
		if (error == 0)
			to->label_count++;
	}

	/* The record. */
	if (error == 0)
		error = record_copy(&from->item, &to->item);
	if (error != 0) {
		gm_message_clear(to);
		return error;
	}

	/* Succeeded: to holds the same as from. */
	return 0;
}

/*
 * Whether the message has the label.
 */
int
gm_message_has(
	const struct gm_message *message,
	const char *label)
{
	size_t index;
	int differs;

	/* Each label. */
	for (index = 0U; index < message->label_count; index++) {
		differs = strcmp(message->labels[index], label);
		if (differs == 0)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/*
 * Whether the message is in the folder of that id (a label's id, or
 * GM_ARCHIVE).  A chat is in none; a message in the bin or in the junk is
 * only there; the others are in each of their labels, and in the archive
 * when they are not in the inbox, among the sent or the drafts.
 */
int
gm_message_in(
	const struct gm_message *message,
	const char *folder_id)
{
	static const char *const marks[] = { "IMPORTANT", "STARRED", "UNREAD" };
	size_t index;
	int has;
	int differs;

	/* A chat is not mail. */
	has = gm_message_has(message, "CHAT");
	if (has)
		return 0;

	/* The bin and the junk keep their messages to themselves. */
	has = gm_message_has(message, "TRASH");
	if (has) {
		differs = strcmp(folder_id, "TRASH");
		return differs == 0;
	}
	has = gm_message_has(message, "SPAM");
	if (has) {
		differs = strcmp(folder_id, "SPAM");
		return differs == 0;
	}

	/* The archive is what is nowhere else of the service's. */
	differs = strcmp(folder_id, GM_ARCHIVE);
	if (differs == 0) {
		has = gm_message_has(message, "INBOX") || gm_message_has(message, "SENT") || gm_message_has(message, "DRAFT");
		return !has;
	}

	/* Marks and categories are labels but not folders. */
	differs = strncmp(folder_id, "CATEGORY_", 9U);
	if (differs == 0)
		return 0;
	for (index = 0U; index < sizeof(marks) / sizeof(marks[0]); index++) {
		differs = strcmp(folder_id, marks[index]);
		if (differs == 0)
			return 0;
	}

	/* Succeeded: any other folder holds what has its label. */
	has = gm_message_has(message, folder_id);
	return has;
}

/*
 * Whether a text can stand in a URL as it is, as the service's names of
 * messages, labels and pages do.
 */
int
gm_id_good(
	const char *id)
{
	size_t length;
	char byte;

	/* A text that is not empty. */
	if (id == NULL || id[0] == '\0')
		return 0;

	/* Letters, digits, '-' and '_' only, and not too long. */
	for (length = 0U; id[length] != '\0'; length++) {
		byte = id[length];
		if (length >= GM_ID_MAX)
			return 0;
		if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9'))
			continue;
		if (byte != '-' && byte != '_')
			return 0;
	}

	/* Succeeded: the text can be used. */
	return 1;
}

/*
 * Reads a list of people as a header has it (RFC 5322: quoted names,
 * comments, angle addresses and groups), with the words of RFC 2047 decoded.
 * One without an address is left out.  The list and its texts are the
 * caller's.  Returns 0 or ENOMEM.
 */
int
gm_people_read(
	const char *text,
	struct mb_person **people,
	size_t *count)
{
	struct people_list list;
	int error;

	/* Nothing yet. */
	*people = NULL;
	*count = 0U;

	/* Each person with an address. */
	memset(&list, 0, sizeof(list));
	error = people_parse(text, &list);
	if (error != 0) {
		list_free(&list);
		return error;
	}

	/* Succeeded: the caller owns the list. */
	*people = list.people;
	*count = list.count;
	return 0;
}

/* Copies what a record of this adapter holds. */
static int
record_copy(
	const struct mb_item *from,
	struct mb_item *to)
{
	int error;

	/* The numbers and the marks. */
	to->more = from->more;
	to->date = from->date;
	to->size = from->size;
	to->read = from->read;
	to->draft = from->draft;
	to->file = from->file;

	/* The texts and the people. */
	error = text_copy(from->from.name, &to->from.name);
	if (error == 0)
		error = text_copy(from->from.address, &to->from.address);
	if (error == 0)
		error = people_copy(from->to, from->to_count, &to->to, &to->to_count);
	if (error == 0)
		error = people_copy(from->cc, from->cc_count, &to->cc, &to->cc_count);
	if (error == 0)
		error = text_copy(from->subject, &to->subject);
	if (error == 0)
		error = text_copy(from->message_id, &to->message_id);
	if (error == 0)
		error = text_copy(from->preview, &to->preview);
	if (error == 0)
		error = text_copy(from->thread, &to->thread);
	return error;
}

/* Copies a text that may not be there. */
static int
text_copy(
	const char *from,
	char **to)
{
	*to = NULL;
	if (from == NULL)
		return 0;
	*to = strdup(from);
	if (*to == NULL)
		return ENOMEM;

	/* Succeeded: the copy is the caller's. */
	return 0;
}

/* Copies a list of people; copied counts what to holds, for its release. */
static int
people_copy(
	const struct mb_person *from,
	size_t count,
	struct mb_person **to,
	size_t *copied)
{
	size_t index;
	int error;

	/* Room for all. */
	if (count == 0U)
		return 0;
	*to = calloc(count, sizeof(**to));
	if (*to == NULL)
		return ENOMEM;

	/* Each person. */
	for (index = 0U; index < count; index++) {
		*copied = index + 1U;
		error = text_copy(from[index].name, &(*to)[index].name);
		if (error == 0)
			error = text_copy(from[index].address, &(*to)[index].address);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list is copied. */
	return 0;
}

/* The date, the size and the history number; each stays unknown when it is not told. */
static int
numbers_read(
	struct mj_value *json,
	struct gm_message *message)
{
	int64_t number;
	int error;

	/* The date in milliseconds. */
	error = ol_json_integer(json, "internalDate", &number);
	if (error == 0 && number > 0)
		message->item.date = number / 1000;

	/* The size of the whole message. */
	error = ol_json_integer(json, "sizeEstimate", &number);
	if (error == 0 && number >= 0)
		message->item.size = number;

	/* The last change the message had. */
	error = ol_json_integer(json, "historyId", &number);
	if (error == 0 && number > 0)
		message->history = number;

	/* Succeeded: the numbers that are told are kept. */
	return 0;
}

/* The ids of the labels; an element that is no text is left out. */
static int
labels_read(
	struct mj_value *json,
	struct gm_message *message)
{
	struct mj_value *list;
	struct mj_value *element;
	size_t elements;

	/* No list: no label. */
	list = ol_json_array(json, "labelIds");
	if (list == NULL)
		return 0;

	/* Room for every element. */
	elements = 0U;
	for (element = list->child; element != NULL; element = element->next)
		elements++;
	if (elements == 0U)
		return 0;
	message->labels = calloc(elements, sizeof(*message->labels));
	if (message->labels == NULL)
		return ENOMEM;

	/* Each text. */
	for (element = list->child; element != NULL; element = element->next) {
		if (element->type != MJ_STRING || element->text == NULL || element->text[0] == '\0')
			continue;
		message->labels[message->label_count] = strdup(element->text);
		if (message->labels[message->label_count] == NULL)
			return ENOMEM;
		message->label_count++;
	}

	/* Succeeded: the labels are kept. */
	return 0;
}

/* The headers of the message's head that the record holds. */
static int
headers_read(
	struct mj_value *json,
	struct gm_message *message)
{
	struct mj_value *payload;
	struct mj_value *list;
	struct mj_value *element;
	const char *name;
	const char *value;
	unsigned seen;
	int error;

	/* A message with no head has no field of it. */
	payload = ol_json_object(json, "payload");
	list = ol_json_array(payload, "headers");
	if (list == NULL)
		return 0;

	/* One pass over the head. */
	seen = 0U;
	for (element = list->child; element != NULL; element = element->next) {
		name = ol_json_text(element, "name");
		value = ol_json_text(element, "value");
		if (name == NULL || value == NULL)
			continue;
		error = header_take(message, name, value, &seen);
		if (error != 0)
			return error;
	}

	/* Succeeded: the head is read. */
	return 0;
}

/* Takes one header into the record when it is the first of a name the record holds. */
static int
header_take(
	struct gm_message *message,
	const char *name,
	const char *value,
	unsigned *seen)
{
	const char *start;
	size_t length;
	unsigned which;
	int differs;
	int error;

	/* Only the first of each. */
	which = header_seen(name);
	if (which == 0U || (*seen & which) != 0U)
		return 0;
	*seen |= which;

	/* The sender, the receivers and the subject. */
	error = 0;
	switch (which) {
	case SEEN_FROM:
		error = sender_read(value, &message->item.from);
		break;
	case SEEN_TO:
		error = gm_people_read(value, &message->item.to, &message->item.to_count);
		break;
	case SEEN_CC:
		error = gm_people_read(value, &message->item.cc, &message->item.cc_count);
		break;
	case SEEN_SUBJECT:
		error = header_words(value, &message->item.subject);
		break;
	case SEEN_MESSAGE_ID:
		start = value;
		length = strlen(value);
		piece_trim(&start, &length);
		if (length != 0U)
			error = piece_copy(start, length, &message->item.message_id);
		break;
	case SEEN_DATE:
		/* The mail's own time serves when the service tells none. */
		if (message->item.date == 0)
			error = header_date(value, &message->item.date);
		break;
	default:
		/* A message of parts that are not alternatives carries a file. */
		start = value;
		length = strlen(value);
		piece_trim(&start, &length);
		differs = strncasecmp(start, "multipart/mixed", 15U);
		if (differs == 0)
			message->item.file = 1;
		break;
	}
	return error;
}

/* Which header of the record a name is; 0 for another. */
static unsigned
header_seen(
	const char *name)
{
	static const struct {
		const char *name;
		unsigned which;
	} headers[] = {
		{ "From", SEEN_FROM },
		{ "To", SEEN_TO },
		{ "Cc", SEEN_CC },
		{ "Subject", SEEN_SUBJECT },
		{ "Message-ID", SEEN_MESSAGE_ID },
		{ "Content-Type", SEEN_TYPE },
		{ "Date", SEEN_DATE }
	};
	size_t index;
	int differs;

	/* Names of headers have no case. */
	for (index = 0U; index < sizeof(headers) / sizeof(headers[0]); index++) {
		differs = strcasecmp(name, headers[index].name);
		if (differs == 0)
			return headers[index].which;
	}
	return 0U;
}

/* The time of a Date header's text; left as it is when it cannot be read. */
static int
header_date(
	const char *value,
	int64_t *date)
{
	struct ml_parsed *parsed;
	char *head;
	size_t room;
	int length;
	int error;

	/* The mail reader reads it as the head of a message. */
	room = strlen(value) + sizeof("Date: \r\n\r\n");
	head = malloc(room);
	parsed = malloc(sizeof(*parsed));
	if (head == NULL || parsed == NULL) {
		free(head);
		free(parsed);
		return ENOMEM;
	}
	length = snprintf(head, room, "Date: %s\r\n\r\n", value);
	error = 0;
	if (length > 0 && (size_t)length < room)
		error = ml_mime_parse(head, (size_t)length, parsed);
	else
		memset(parsed, 0, sizeof(*parsed));
	if (error == 0) {
		if (parsed->date > 0)
			*date = parsed->date;
		ml_mime_release(parsed);
	}
	free(head);
	free(parsed);
	return error;
}

/* A header's text with its encoded words decoded and no space around it; NULL when empty. */
static int
header_words(
	const char *value,
	char **text)
{
	const char *start;
	const char *result;
	char *trimmed;
	char *decoded;
	size_t length;
	size_t room;
	int error;

	/* Without the space around it. */
	*text = NULL;
	start = value;
	length = strlen(value);
	piece_trim(&start, &length);
	if (length == 0U)
		return 0;
	error = piece_copy(start, length, &trimmed);
	if (error != 0)
		return error;

	/* Room for the decoded text, which some charsets make longer. */
	room = length * 3U + 1U;
	decoded = malloc(room);
	if (decoded == NULL) {
		free(trimmed);
		return ENOMEM;
	}
	error = ml_mime_words(trimmed, decoded, room);
	if (error == ENOMEM) {
		free(trimmed);
		free(decoded);
		return ENOMEM;
	}

	/* A word that cannot be read leaves the text as it came. */
	result = decoded;
	if (error != 0)
		result = trimmed;
	length = strlen(result);
	piece_trim(&result, &length);
	error = 0;
	if (length != 0U)
		error = piece_copy(result, length, text);
	free(trimmed);
	free(decoded);
	return error;
}

/* The first person of the From header, who may have a name and no address. */
static int
sender_read(
	const char *value,
	struct mb_person *person)
{
	struct people_list list;
	int error;

	/* Every person, the unaddressed too. */
	memset(&list, 0, sizeof(list));
	list.named_too = 1;
	error = people_parse(value, &list);
	if (error != 0) {
		list_free(&list);
		return error;
	}

	/* The first is the sender; its texts move to the record. */
	if (list.count != 0U) {
		*person = list.people[0];
		list.people[0].name = NULL;
		list.people[0].address = NULL;
	}
	list_free(&list);

	/* Succeeded: the sender is read. */
	return 0;
}

/*
 * Splits a list at its ',' and ';', which do not split inside a quoted name,
 * a comment, angle brackets or a bracketed domain.  A group's name, up to its
 * ':', is left out.
 */
static int
people_parse(
	const char *text,
	struct people_list *list)
{
	size_t at;
	size_t start;
	unsigned depth;
	int quoted;
	int angle;
	int bracket;
	int error;
	char byte;

	/* One byte after another. */
	start = 0U;
	depth = 0U;
	quoted = 0;
	angle = 0;
	bracket = 0;
	for (at = 0U; text[at] != '\0'; at++) {
		byte = text[at];

		/* Inside a quoted name or a comment a '\' takes the next byte with it. */
		if (byte == '\\' && (quoted || depth != 0U) && text[at + 1U] != '\0') {
			at++;
			continue;
		}
		if (quoted) {
			if (byte == '"')
				quoted = 0;
			continue;
		}
		if (depth != 0U) {
			if (byte == '(')
				depth++;
			if (byte == ')')
				depth--;
			continue;
		}

		/* What starts and ends a quote, a comment and the brackets. */
		if (byte == '"')
			quoted = 1;
		if (byte == '(')
			depth = 1U;
		if (byte == '<')
			angle = 1;
		if (byte == '>')
			angle = 0;
		if (byte == '[')
			bracket = 1;
		if (byte == ']')
			bracket = 0;
		if (angle || bracket)
			continue;

		/* A group's name ends at its colon. */
		if (byte == ':')
			start = at + 1U;

		/* A comma or a semicolon ends one person. */
		if (byte == ',' || byte == ';') {
			error = person_add(text + start, at - start, list);
			if (error != 0)
				return error;
			start = at + 1U;
		}
	}

	/* Succeeded: the last person too. */
	error = person_add(text + start, at - start, list);
	return error;
}

/* Adds the person of one piece of a list, if there is one. */
static int
person_add(
	const char *segment,
	size_t length,
	struct people_list *list)
{
	struct mb_person person;
	struct mb_person *grown;
	char *clean;
	size_t room;
	int error;

	/* Without its comments. */
	clean = malloc(length + 1U);
	if (clean == NULL)
		return ENOMEM;
	comments_strip(segment, length, clean);

	/* The name and the address. */
	memset(&person, 0, sizeof(person));
	error = person_parts(clean, &person);
	free(clean);
	if (error != 0)
		return error;

	/* Nobody, or someone who cannot be written to where that is not wanted. */
	if (person.address == NULL && (person.name == NULL || !list->named_too)) {
		free(person.name);
		return 0;
	}

	/* One more, with more room when there is none. */
	if (list->count == list->room) {
		room = list->room * 2U + 4U;
		grown = realloc(list->people, room * sizeof(*grown));
		if (grown == NULL) {
			free(person.name);
			free(person.address);
			return ENOMEM;
		}
		list->people = grown;
		list->room = room;
	}
	list->people[list->count] = person;
	list->count++;

	/* Succeeded: the person is in the list. */
	return 0;
}

/*
 * Reads "name <address>" or a bare address; a piece with neither angle
 * brackets nor '@' is a name.  person is empty on failure.
 */
static int
person_parts(
	const char *segment,
	struct mb_person *person)
{
	const char *open;
	const char *close;
	const char *address;
	const char *mark;
	size_t length;
	size_t index;
	int quoted;
	int error;

	/* The '<' that is not inside the quoted name. */
	open = NULL;
	quoted = 0;
	for (index = 0U; segment[index] != '\0'; index++) {
		if (segment[index] == '\\' && quoted && segment[index + 1U] != '\0') {
			index++;
			continue;
		}
		if (segment[index] == '"')
			quoted = !quoted;
		if (segment[index] == '<' && !quoted) {
			open = segment + index;
			break;
		}
	}

	/* The address is inside the brackets, or is the whole piece. */
	if (open != NULL) {
		address = open + 1;
		close = strchr(address, '>');
		length = strlen(address);
		if (close != NULL)
			length = (size_t)(close - address);
		error = name_of(segment, (size_t)(open - segment), &person->name);
		if (error != 0)
			return error;
	} else {
		address = segment;
		length = strlen(segment);
	}
	piece_trim(&address, &length);

	/* An address has an '@'. */
	mark = NULL;
	if (length != 0U)
		mark = memchr(address, '@', length);
	if (mark != NULL) {
		error = piece_copy(address, length, &person->address);
		if (error != 0) {
			free(person->name);
			person->name = NULL;
			return error;
		}
		return 0;
	}

	/* A piece that is no address and has no brackets is a name. */
	if (open == NULL)
		return name_of(address, length, &person->name);

	/* Succeeded: the name alone is kept. */
	return 0;
}

/* A display name: its quotes and '\' taken off, its encoded words decoded. */
static int
name_of(
	const char *text,
	size_t length,
	char **name)
{
	char *plain;
	size_t at;
	size_t used;
	int error;

	/* Without the space around it. */
	*name = NULL;
	piece_trim(&text, &length);
	if (length == 0U)
		return 0;
	plain = malloc(length + 1U);
	if (plain == NULL)
		return ENOMEM;

	/* A name in quotes: the quotes go, and each '\' gives the byte after it. */
	used = 0U;
	if (length >= 2U && text[0] == '"' && text[length - 1U] == '"') {
		for (at = 1U; at < length - 1U; at++) {
			if (text[at] == '\\' && at + 1U < length - 1U)
				at++;
			plain[used] = text[at];
			used++;
		}
	} else {
		memcpy(plain, text, length);
		used = length;
	}
	plain[used] = '\0';

	/* The words of another charset. */
	error = header_words(plain, name);
	free(plain);
	return error;
}

/* Copies a piece without its comments; a comment leaves a space.  out holds length + 1 bytes. */
static void
comments_strip(
	const char *segment,
	size_t length,
	char *out)
{
	size_t at;
	size_t used;
	unsigned depth;
	int quoted;
	char byte;

	/* The quoted name keeps its parentheses. */
	used = 0U;
	depth = 0U;
	quoted = 0;
	for (at = 0U; at < length; at++) {
		byte = segment[at];
		if (byte == '\\' && (quoted || depth != 0U) && at + 1U < length) {
			if (quoted) {
				out[used] = byte;
				out[used + 1U] = segment[at + 1U];
				used += 2U;
			}
			at++;
			continue;
		}
		if (depth != 0U) {
			if (byte == '(')
				depth++;
			if (byte == ')')
				depth--;
			continue;
		}
		if (byte == '(' && !quoted) {
			depth = 1U;
			out[used] = ' ';
			used++;
			continue;
		}
		if (byte == '"')
			quoted = !quoted;
		out[used] = byte;
		used++;
	}
	out[used] = '\0';
}

/* Releases a list and its people. */
static void
list_free(
	struct people_list *list)
{
	size_t index;

	/* Each person, then the list. */
	for (index = 0U; index < list->count; index++) {
		free(list->people[index].name);
		free(list->people[index].address);
	}
	free(list->people);
	list->people = NULL;
	list->count = 0U;
	list->room = 0U;
}

/* The snippet as text: HTML's entities become their characters, once. */
static int
snippet_read(
	struct mj_value *json,
	struct gm_message *message)
{
	const char *snippet;
	char *text;
	size_t length;
	size_t at;
	size_t used;
	size_t taken;
	size_t written;

	/* No snippet, no preview. */
	snippet = ol_json_text(json, "snippet");
	if (snippet == NULL || snippet[0] == '\0')
		return 0;

	/* No entity is shorter than its character. */
	length = strlen(snippet);
	text = malloc(length + 1U);
	if (text == NULL)
		return ENOMEM;

	/* One pass, so that what an entity gives is not read again. */
	used = 0U;
	for (at = 0U; at < length; at += taken) {
		taken = 0U;
		if (snippet[at] == '&')
			taken = entity_read(snippet + at, text + used, &written);
		if (taken == 0U) {
			text[used] = snippet[at];
			written = 1U;
			taken = 1U;
		}
		used += written;
	}
	text[used] = '\0';
	message->item.preview = text;

	/* Succeeded: the preview is read. */
	return 0;
}

/*
 * The entity that starts at at ('&'): writes its character into out and
 * returns how many bytes of the snippet it was; 0 for none that is known.
 */
static size_t
entity_read(
	const char *at,
	char *out,
	size_t *written)
{
	static const struct {
		const char *name;
		const char *character;
	} entities[] = {
		{ "amp", "&" },
		{ "lt", "<" },
		{ "gt", ">" },
		{ "quot", "\"" },
		{ "apos", "'" },
		{ "nbsp", "\xc2\xa0" }
	};
	const char *end;
	unsigned long code;
	size_t length;
	size_t index;
	size_t name_length;
	int differs;
	int good;

	/* Up to the ';', which is close. */
	*written = 0U;
	end = NULL;
	for (length = 1U; length < ENTITY_MAX && at[length] != '\0'; length++) {
		if (at[length] == ';') {
			end = at + length;
			break;
		}
	}
	if (end == NULL || length == 1U)
		return 0U;

	/* A character by its number. */
	if (at[1] == '#') {
		good = entity_number(at + 2, length - 2U, &code);
		if (!good)
			return 0U;
		*written = utf8_put(code, out);
		return length + 1U;
	}

	/* A character by its name. */
	for (index = 0U; index < sizeof(entities) / sizeof(entities[0]); index++) {
		name_length = strlen(entities[index].name);
		if (name_length != length - 1U)
			continue;
		differs = memcmp(at + 1, entities[index].name, name_length);
		if (differs != 0)
			continue;
		*written = strlen(entities[index].character);
		memcpy(out, entities[index].character, *written);
		return length + 1U;
	}
	return 0U;
}

/* The number of "&#...;" (decimal, or hexadecimal after 'x'); 0 for one that is no character. */
static int
entity_number(
	const char *digits,
	size_t length,
	unsigned long *code)
{
	unsigned long value;
	unsigned long base;
	unsigned long digit;
	size_t at;
	char byte;

	/* The base. */
	base = 10UL;
	if (length != 0U && (digits[0] == 'x' || digits[0] == 'X')) {
		base = 16UL;
		digits++;
		length--;
	}
	if (length == 0U)
		return 0;

	/* Each digit, stopping at what is past the last character. */
	value = 0UL;
	for (at = 0U; at < length; at++) {
		byte = digits[at];
		if (byte >= '0' && byte <= '9')
			digit = (unsigned long)(byte - '0');
		else if (base == 16UL && byte >= 'a' && byte <= 'f')
			digit = (unsigned long)(byte - 'a') + 10UL;
		else if (base == 16UL && byte >= 'A' && byte <= 'F')
			digit = (unsigned long)(byte - 'A') + 10UL;
		else
			return 0;
		value = value * base + digit;
		if (value > 0x10ffffUL)
			return 0;
	}

	/* NUL and the halves of a pair are no characters. */
	if (value == 0UL || (value >= 0xd800UL && value <= 0xdfffUL))
		return 0;

	/* Succeeded: a character. */
	*code = value;
	return 1;
}

/* Writes a character as UTF-8; the bytes written. */
static size_t
utf8_put(
	unsigned long code,
	char *out)
{
	/* One byte to four. */
	if (code < 0x80UL) {
		out[0] = (char)code;
		return 1U;
	}
	if (code < 0x800UL) {
		out[0] = (char)(0xc0UL | (code >> 6));
		out[1] = (char)(0x80UL | (code & 0x3fUL));
		return 2U;
	}
	if (code < 0x10000UL) {
		out[0] = (char)(0xe0UL | (code >> 12));
		out[1] = (char)(0x80UL | ((code >> 6) & 0x3fUL));
		out[2] = (char)(0x80UL | (code & 0x3fUL));
		return 3U;
	}
	out[0] = (char)(0xf0UL | (code >> 18));
	out[1] = (char)(0x80UL | ((code >> 12) & 0x3fUL));
	out[2] = (char)(0x80UL | ((code >> 6) & 0x3fUL));
	out[3] = (char)(0x80UL | (code & 0x3fUL));
	return 4U;
}

/* A copy of length bytes of a text. */
static int
piece_copy(
	const char *text,
	size_t length,
	char **copy)
{
	char *made;

	/* Room for the bytes and their end. */
	made = malloc(length + 1U);
	if (made == NULL)
		return ENOMEM;
	memcpy(made, text, length);
	made[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	*copy = made;
	return 0;
}

/* Takes the spaces, tabs and line ends off both ends of a piece. */
static void
piece_trim(
	const char **text,
	size_t *length)
{
	const char *start;
	size_t left;
	char byte;

	/* The front. */
	start = *text;
	left = *length;
	while (left != 0U) {
		byte = start[0];
		if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n')
			break;
		start++;
		left--;
	}

	/* The back. */
	while (left != 0U) {
		byte = start[left - 1U];
		if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n')
			break;
		left--;
	}
	*text = start;
	*length = left;
}
