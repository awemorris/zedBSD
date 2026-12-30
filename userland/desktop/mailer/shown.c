/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turns what Mail reads of one account the resident keeps (account-read.h)
 * into the form the window shows: the account's name, its folders in the
 * order of the sidebar and the messages of one folder with the words of
 * their rows.
 *
 * Nothing here touches the window or the store, so it may run on any
 * thread; what it makes holds no part of the view it was made from.
 */

#include "mailer.h"
#include "account-read.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How deep a folder may stand under another; a deeper one stands at the top. */
#define SHOWN_DEPTH_MAX		10U

/* The words of the folders that play a part, by enum mb_role (NONE has none). */
static const char *const shown_roles[] = { "", "Inbox", "Sent", "Drafts", "Archive", "Trash", "Junk" };

static int shown_name(const struct ol_card *card, char **name);
static int shown_places(const struct mr_view *view, struct ml_shown *shown);
static int shown_is_root(const struct mr_view *view, size_t index);
static int shown_walk(const struct mr_view *view, struct ml_shown *shown, unsigned char *placed, size_t index, unsigned depth);
static int shown_place(struct ml_shown *shown, const struct mb_folder *folder, const char *name, unsigned depth);
static int shown_messages(const struct mr_view *view, time_t now, struct ml_shown *shown);
static int shown_message(const struct mr_line *line, time_t now, struct ml_message *message);
static int shown_people(const struct mb_person *people, size_t count, int64_t more, char **text);
static int shown_copy(const char *text, char **copy);

/*
 * Makes the shown form of an account and of the messages of one of its
 * folders.  Nothing of view is kept.  Returns 0 or ENOMEM.
 */
int
ml_shown_make(
	const struct mr_view *view,
	time_t now,
	struct ml_shown **shown)
{
	struct ml_shown *made;
	int error;

	/* Nothing until everything is made. */
	*shown = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The account and whose messages these are. */
	(void)snprintf(made->id, sizeof(made->id), "%s", view->card.id);
	(void)snprintf(made->stream, sizeof(made->stream), "%s", view->stream);

	/* What the service can do; where it can move messages they may be changed.  Nothing is sent yet. */
	made->can = view->can;
	made->allowed = 0U;
	if ((view->can & MB_CAN_MOVE) != 0U)
		made->allowed = ML_ALLOW_CHANGE;

	/* Its words, its folders and its messages. */
	error = shown_name(&view->card, &made->name);
	if (error == 0)
		error = shown_copy(view->card.address, &made->address);
	if (error == 0)
		error = shown_places(view, made);
	if (error == 0)
		error = shown_messages(view, now, made);
	if (error != 0) {
		ml_shown_free(made);
		return error;
	}

	/* Succeeded: the caller's. */
	*shown = made;
	return 0;
}

/*
 * Frees what ml_shown_make made (NULL is allowed).
 */
void
ml_shown_free(
	struct ml_shown *shown)
{
	size_t index;

	/* Nothing. */
	if (shown == NULL)
		return;

	/* The folders' names. */
	for (index = 0; index < shown->place_count; index++)
		free(shown->places[index].name);

	/* The messages' words. */
	for (index = 0; index < shown->message_count; index++)
		ml_message_free(&shown->messages[index]);

	/* The arrays and the account's words. */
	free(shown->places);
	free(shown->messages);
	free(shown->name);
	free(shown->address);
	free(shown);
}

/* Gives the name an account is shown under: its service's, else its address. */
static int
shown_name(
	const struct ol_card *card,
	char **name)
{
	const char *words;
	int error;

	/* The service's name. */
	switch (card->service) {
	case KL_ONLINE_SERVICE_MICROSOFT_WORK:
		words = "Microsoft 365";
		break;
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		words = "Outlook.com";
		break;
	case KL_ONLINE_SERVICE_GOOGLE:
		words = "Google";
		break;
	case KL_ONLINE_SERVICE_APPLE:
		words = "iCloud";
		break;
	default:
		words = card->address;
		break;
	}

	/* A copy of it. */
	error = shown_copy(words, name);
	return error;
}

/*
 * Lists the folders: those that play a part first, in the order of enum
 * mb_role, then the others as a tree, each after the one it is in; a folder
 * the tree does not reach (too deep, or in a ring) comes at the end, at the
 * top.
 */
static int
shown_places(
	const struct mr_view *view,
	struct ml_shown *shown)
{
	const struct mb_folder *folder;
	unsigned char *placed;
	size_t count;
	size_t index;
	unsigned role;
	int root;
	int error;

	/* Room for every folder. */
	count = view->folder_count;
	if (count == 0U)
		return 0;
	shown->places = calloc(count, sizeof(shown->places[0]));
	if (shown->places == NULL)
		return ENOMEM;
	placed = calloc(count, 1U);
	if (placed == NULL)
		return ENOMEM;

	/* The folders that play a part, by their part. */
	error = 0;
	for (role = MB_ROLE_INBOX; role <= MB_ROLE_JUNK; role++) {
		for (index = 0; index < count && error == 0; index++) {
			folder = &view->folders[index];
			if ((unsigned)folder->role != role)
				continue;
			placed[index] = 1U;
			error = shown_place(shown, folder, shown_roles[role], 0U);
		}
	}

	/* The others, each one that stands at the top with those in it. */
	for (index = 0; index < count && error == 0; index++) {
		if (placed[index] != 0U)
			continue;
		root = shown_is_root(view, index);
		if (root)
			error = shown_walk(view, shown, placed, index, 0U);
	}

	/* The rest the tree did not reach, at the top. */
	for (index = 0; index < count && error == 0; index++) {
		if (placed[index] != 0U)
			continue;
		placed[index] = 1U;
		folder = &view->folders[index];
		error = shown_place(shown, folder, folder->name, 0U);
	}

	/* The marks of those placed. */
	free(placed);
	if (error != 0)
		return error;

	/* Succeeded: every folder is listed once. */
	return 0;
}

/* Tells whether a folder of the user's stands at the top: in none, in one that plays a part, or in one not listed. */
static int
shown_is_root(
	const struct mr_view *view,
	size_t index)
{
	const char *parent;
	size_t other;
	int differs;

	/* In no folder. */
	parent = view->folders[index].parent;
	if (parent[0] == '\0')
		return 1;

	/* In a folder listed: a top one only when that one plays a part. */
	for (other = 0; other < view->folder_count; other++) {
		differs = strcmp(view->folders[other].stream, parent);
		if (differs != 0)
			continue;
		if (view->folders[other].role >= MB_ROLE_INBOX && view->folders[other].role <= MB_ROLE_JUNK)
			return 1;
		return 0;
	}

	/* In a folder not listed. */
	return 1;
}

/* Lists a folder at a depth, then those in it, as deep as folders are shown. */
static int
shown_walk(
	const struct mr_view *view,
	struct ml_shown *shown,
	unsigned char *placed,
	size_t index,
	unsigned depth)
{
	const struct mb_folder *folder;
	const struct mb_folder *other;
	size_t child;
	int differs;
	int error;

	/* The folder itself. */
	folder = &view->folders[index];
	placed[index] = 1U;
	error = shown_place(shown, folder, folder->name, depth);
	if (error != 0)
		return error;

	/* Deeper than this stands at the top, after the tree. */
	if (depth == SHOWN_DEPTH_MAX)
		return 0;

	/* Those in it, in the order they came. */
	for (child = 0; child < view->folder_count; child++) {
		other = &view->folders[child];
		if (placed[child] != 0U)
			continue;
		if (other->role >= MB_ROLE_INBOX && other->role <= MB_ROLE_JUNK)
			continue;
		differs = strcmp(other->parent, folder->stream);
		if (differs != 0)
			continue;
		error = shown_walk(view, shown, placed, child, depth + 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the folder and those in it are listed. */
	return 0;
}

/* Adds one folder at the end of the list. */
static int
shown_place(
	struct ml_shown *shown,
	const struct mb_folder *folder,
	const char *name,
	unsigned depth)
{
	struct ml_place *place;
	int error;

	/* The next place of the list. */
	place = &shown->places[shown->place_count];
	error = shown_copy(name, &place->name);
	if (error != 0)
		return error;

	/* What it is. */
	(void)snprintf(place->stream, sizeof(place->stream), "%s", folder->stream);
	place->role = 0U;
	if (folder->role >= MB_ROLE_INBOX && folder->role <= MB_ROLE_JUNK)
		place->role = (unsigned)folder->role;
	place->depth = depth;
	place->unread = (long)folder->unread;
	shown->place_count++;

	/* Succeeded: listed. */
	return 0;
}

/* Makes the words of each message of the folder, in the order they came (the newest first). */
static int
shown_messages(
	const struct mr_view *view,
	time_t now,
	struct ml_shown *shown)
{
	size_t index;
	int error;

	/* Room for every message. */
	if (view->count == 0U)
		return 0;
	shown->messages = calloc(view->count, sizeof(shown->messages[0]));
	if (shown->messages == NULL)
		return ENOMEM;

	/* Each one; a half made one is counted so that it is freed with the rest. */
	for (index = 0; index < view->count; index++) {
		shown->message_count = index + 1U;
		error = shown_message(&view->lines[index], now, &shown->messages[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every message. */
	return 0;
}

/* Makes the words of one message. */
static int
shown_message(
	const struct mr_line *line,
	time_t now,
	struct ml_message *message)
{
	const struct mb_item *item;
	const char *sender;
	const char *address;
	const char *subject;
	char date_short[32];
	char date_long[96];
	int error;

	/* Who it is from: the name, else the address. */
	item = &line->item;
	address = "";
	if (item->from.address != NULL)
		address = item->from.address;
	sender = address;
	if (item->from.name != NULL)
		sender = item->from.name;

	/* Its subject, or the words for none. */
	subject = "(No subject)";
	if (item->subject != NULL && item->subject[0] != '\0')
		subject = item->subject;

	/* It is of no account by hand and of none of their folders. */
	message->account = -1;
	message->folder = ML_FOLDERS;
	message->date = (time_t)item->date;
	message->color = ml_message_color(address);
	message->marks = line->marks;
	message->body_state = MB_BODY_NOT_ASKED;
	if (!item->read)
		message->flags |= ML_UNREAD;
	if (item->file)
		message->flags |= ML_ATTACHMENT;

	/* Its dates as words. */
	ml_message_dates(message->date, now, date_short, sizeof(date_short), date_long, sizeof(date_long));

	/* Each of its words. */
	error = shown_copy(line->key, &message->key);
	if (error == 0)
		error = shown_copy(sender, &message->from_name);
	if (error == 0)
		error = shown_copy(address, &message->from_address);
	if (error == 0)
		error = shown_people(item->to, item->to_count, item->more, &message->to);
	if (error == 0)
		error = shown_people(item->cc, item->cc_count, 0, &message->cc);
	if (error == 0)
		error = shown_copy(subject, &message->subject);
	if (error == 0)
		error = shown_copy(date_short, &message->date_short);
	if (error == 0)
		error = shown_copy(date_long, &message->date_long);
	if (error == 0)
		error = shown_copy(item->preview, &message->preview);

	/* The reader shows the preview until the body comes. */
	if (error == 0)
		error = shown_copy(item->preview, &message->body);
	if (error == 0 && item->message_id != NULL)
		error = shown_copy(item->message_id, &message->message_id);
	if (error != 0)
		return error;

	/* Succeeded: the message is whole. */
	return 0;
}

/* Joins receivers as "name <address>, ..." and, when some were left out, " and N more". */
static int
shown_people(
	const struct mb_person *people,
	size_t count,
	int64_t more,
	char **text)
{
	const char *name;
	const char *address;
	const char *between;
	char *words;
	size_t room;
	size_t at;
	size_t index;
	int written;

	/* The room the words take at most: each with its marks, and the count of the others. */
	room = 64U;
	for (index = 0; index < count; index++) {
		if (people[index].name != NULL)
			room += strlen(people[index].name);
		if (people[index].address != NULL)
			room += strlen(people[index].address);
		room += 5U;
	}

	/* The words. */
	words = malloc(room);
	if (words == NULL)
		return ENOMEM;
	words[0] = '\0';

	/* Each receiver: both, or the one there is. */
	at = 0;
	between = "";
	for (index = 0; index < count; index++) {
		name = people[index].name;
		address = people[index].address;
		if (name != NULL && address != NULL)
			written = snprintf(words + at, room - at, "%s%s <%s>", between, name, address);
		else if (name != NULL)
			written = snprintf(words + at, room - at, "%s%s", between, name);
		else if (address != NULL)
			written = snprintf(words + at, room - at, "%s%s", between, address);
		else
			continue;
		if (written < 0 || (size_t)written >= room - at)
			break;
		at += (size_t)written;
		between = ", ";
	}

	/* How many more there are. */
	if (more > 0)
		(void)snprintf(words + at, room - at, " and %lld more", (long long)more);

	/* Succeeded: the caller's. */
	*text = words;
	return 0;
}

/* Copies words; NULL becomes empty words. */
static int
shown_copy(
	const char *text,
	char **copy)
{
	const char *words;
	size_t length;
	char *made;

	/* Empty for none. */
	words = "";
	if (text != NULL)
		words = text;

	/* The copy, with its end. */
	length = strlen(words);
	made = malloc(length + 1U);
	if (made == NULL)
		return ENOMEM;
	memcpy(made, words, length + 1U);

	/* Succeeded. */
	*copy = made;
	return 0;
}
