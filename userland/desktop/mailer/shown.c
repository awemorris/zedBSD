/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turns what Mail reads of one account the resident keeps (account-read.h)
 * into the form the window shows: the account's name, its folders in the
 * order of the sidebar (the Outbox first while anything is to be sent) and
 * the messages of one folder with the words of their rows.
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

/* The most bytes of a draft's text its row shows. */
#define SHOWN_PREVIEW_MAX	200U

/* The words of the folders that play a part, by enum mb_role (NONE has none). */
static const char *const shown_roles[] = { "", "Inbox", "Sent", "Drafts", "Archive", "Trash", "Junk" };

static int shown_sends(unsigned service);
static int shown_name(const struct ol_card *card, char **name);
static int shown_places(const struct mr_view *view, struct ml_shown *shown);
static int shown_is_root(const struct mr_view *view, size_t index);
static int shown_walk(const struct mr_view *view, struct ml_shown *shown, unsigned char *placed, size_t index, unsigned depth);
static int shown_place(struct ml_shown *shown, const struct mb_folder *folder, const char *name, unsigned depth);
static int shown_messages(const struct mr_view *view, time_t now, struct ml_shown *shown);
static int shown_has_role(const struct mr_view *view, unsigned role);
static int shown_drafts_folder(const struct mr_view *view);
static int shown_draft(const struct mb_draft *draft, int moving, time_t now, struct ml_message *message);
static int shown_preview(const char *body, char **preview);
static int shown_message(const struct mr_line *line, time_t now, struct ml_message *message);
static int shown_outbox(const struct mr_view *view, time_t now, struct ml_shown *shown);
static int shown_send(const struct mr_send *send, time_t now, struct ml_message *message);
static const char *shown_send_status(const struct mr_send *send);
static int shown_sends_copy(const struct mr_view *view, struct ml_shown *shown);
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
	int sends;
	int error;

	/* Nothing until everything is made. */
	*shown = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The account and whose messages these are. */
	(void)snprintf(made->id, sizeof(made->id), "%s", view->card.id);
	(void)snprintf(made->stream, sizeof(made->stream), "%s", view->stream);

	/*
	 * What the service can do; where it can move messages they may be
	 * changed, and once the resident told what a service it sends for can
	 * do, messages may be sent from it.
	 */
	made->can = view->can;
	made->allowed = 0U;
	if ((view->can & MB_CAN_MOVE) != 0U)
		made->allowed = ML_ALLOW_CHANGE;
	sends = shown_sends(view->card.service);
	if (view->can != 0U && sends)
		made->allowed |= ML_ALLOW_SEND;
	made->unsent = view->unsent;

	/* Its words, its folders and its messages. */
	error = shown_name(&view->card, &made->name);
	if (error == 0)
		error = shown_copy(view->card.address, &made->address);
	if (error == 0)
		error = shown_sends_copy(view, made);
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

	/* The messages still to be sent. */
	for (index = 0; index < shown->send_count; index++) {
		free(shown->sends[index].detail);
		free(shown->sends[index].to);
		free(shown->sends[index].subject);
	}

	/* The arrays and the account's words. */
	free(shown->sends);
	free(shown->places);
	free(shown->messages);
	free(shown->name);
	free(shown->address);
	free(shown);
}

/* Whether the resident sends for a service (mailsync's sender). */
static int
shown_sends(
	unsigned service)
{
	if (service == KL_ONLINE_SERVICE_MICROSOFT_WORK || service == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL)
		return 1;
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return 1;

	/* Its mail cannot be sent. */
	return 0;
}

/*
 * Gives the name an account is shown under: its service's, else its address.
 * It is the English, which the window translates as it draws (this may run
 * off the window's thread, where the translations are not to be used).
 */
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
		words = "Entra ID";
		break;
	case KL_ONLINE_SERVICE_MICROSOFT_PERSONAL:
		words = "Microsoft Account";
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
 * Lists the folders: the Outbox while anything is to be sent, then those that
 * play a part, in the order of enum mb_role (an account with drafts on this computer but no folder of them has
 * "Drafts" after them), then the others as a tree, each after the one it is
 * in; a folder the tree does not reach (too deep, or in a ring) comes at the
 * end, at the top.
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
	struct ml_place *place;
	unsigned role;
	int has;
	int root;
	int error;

	/* Room for every folder, and for the drafts' one. */
	count = view->folder_count;
	if (count == 0U && view->draft_count == 0U && view->send_count == 0U)
		return 0;
	shown->places = calloc(count + 2U, sizeof(shown->places[0]));
	if (shown->places == NULL)
		return ENOMEM;
	placed = calloc(count + 1U, 1U);
	if (placed == NULL)
		return ENOMEM;

	/* The Outbox, with how many are to be sent. */
	error = 0;
	if (view->send_count != 0U) {
		place = &shown->places[shown->place_count];
		error = shown_copy("Outbox", &place->name);
		if (error == 0) {
			(void)snprintf(place->stream, sizeof(place->stream), "%s", MR_OUTBOX);
			place->role = ML_ROLE_OUTBOX;
			place->unread = (long)view->send_count;
			shown->place_count++;
		}
	}

	/* The folders that play a part, by their part. */
	for (role = MB_ROLE_INBOX; role <= MB_ROLE_JUNK; role++) {
		for (index = 0; index < count && error == 0; index++) {
			folder = &view->folders[index];
			if ((unsigned)folder->role != role)
				continue;
			placed[index] = 1U;
			error = shown_place(shown, folder, shown_roles[role], 0U);
		}
	}

	/* The drafts on this computer, of an account without a folder of them. */
	has = shown_has_role(view, MB_ROLE_DRAFTS);
	if (error == 0 && !has && view->draft_count != 0U) {
		place = &shown->places[shown->place_count];
		error = shown_copy(shown_roles[MB_ROLE_DRAFTS], &place->name);
		if (error == 0) {
			(void)snprintf(place->stream, sizeof(place->stream), "%s", MR_LOCAL_DRAFTS);
			place->role = MB_ROLE_DRAFTS;
			place->unread = -1;
			shown->place_count++;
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

/*
 * Makes the words of each message of the folder, in the order they came (the
 * newest first); in the folder of drafts, those on this computer come first.
 */
static int
shown_messages(
	const struct mr_view *view,
	time_t now,
	struct ml_shown *shown)
{
	size_t drafts;
	size_t count;
	size_t index;
	int in_drafts;
	int differs;
	int error;

	/* The Outbox shows the messages still to be sent. */
	differs = strcmp(view->stream, MR_OUTBOX);
	if (differs == 0) {
		error = shown_outbox(view, now, shown);
		return error;
	}

	/* The drafts on this computer stand in the folder of drafts. */
	drafts = 0U;
	in_drafts = shown_drafts_folder(view);
	if (in_drafts)
		drafts = view->draft_count;

	/* Room for every message. */
	count = drafts + view->count;
	if (count == 0U)
		return 0;
	shown->messages = calloc(count, sizeof(shown->messages[0]));
	if (shown->messages == NULL)
		return ENOMEM;

	/* Each one; a half made one is counted so that it is freed with the rest. */
	for (index = 0; index < drafts; index++) {
		shown->message_count = index + 1U;
		error = shown_draft(&view->drafts[index], view->draft_moving[index], now, &shown->messages[index]);
		if (error != 0)
			return error;
	}
	for (index = 0; index < view->count; index++) {
		shown->message_count = drafts + index + 1U;
		error = shown_message(&view->lines[index], now, &shown->messages[drafts + index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every message. */
	return 0;
}

/* Whether the account has a folder that plays a part. */
static int
shown_has_role(
	const struct mr_view *view,
	unsigned role)
{
	size_t index;

	for (index = 0; index < view->folder_count; index++) {
		if ((unsigned)view->folders[index].role == role)
			return 1;
	}

	return 0;
}

/* Whether the folder whose messages are shown is the one of the drafts. */
static int
shown_drafts_folder(
	const struct mr_view *view)
{
	size_t index;
	int differs;

	/* The one of an account without such a folder. */
	differs = strcmp(view->stream, MR_LOCAL_DRAFTS);
	if (differs == 0)
		return 1;

	/* The folder that plays the drafts. */
	for (index = 0; index < view->folder_count; index++) {
		differs = strcmp(view->folders[index].stream, view->stream);
		if (differs == 0)
			return view->folders[index].role == MB_ROLE_DRAFTS;
	}

	return 0;
}

/* Makes the words of a draft's row: to whom it goes, its subject and the start of its text (or that it is moving here). */
static int
shown_draft(
	const struct mb_draft *draft,
	int moving,
	time_t now,
	struct ml_message *message)
{
	char key[MB_KEY_ROOM];
	char sender[ML_TEXT_MAX];
	const char *to;
	const char *cc;
	const char *subject;
	char date_short[32];
	char date_long[96];
	int error;

	/* To whom it goes, and its subject. */
	to = "";
	if (draft->to != NULL)
		to = draft->to;
	cc = "";
	if (draft->cc != NULL)
		cc = draft->cc;
	(void)snprintf(sender, sizeof(sender), "(No recipient)");
	if (to[0] != '\0')
		(void)snprintf(sender, sizeof(sender), "To: %s", to);
	subject = "(No subject)";
	if (draft->subject != NULL && draft->subject[0] != '\0')
		subject = draft->subject;
	(void)snprintf(key, sizeof(key), "d/%s", draft->uuid);

	/* It is of no account by hand, and nothing is waited for. */
	message->account = -1;
	message->folder = ML_FOLDERS;
	message->date = (time_t)draft->saved;
	message->color = ml_message_color(to);
	message->marks = MR_DRAFT;
	message->body_state = MB_BODY_THERE;
	if (draft->file_count != 0U)
		message->flags |= ML_ATTACHMENT;
	ml_message_dates(message->date, now, date_short, sizeof(date_short), date_long, sizeof(date_long));

	/* Each of its words. */
	error = shown_copy(key, &message->key);
	if (error == 0)
		error = shown_copy(sender, &message->from_name);
	if (error == 0)
		error = shown_copy("", &message->from_address);
	if (error == 0)
		error = shown_copy(to, &message->to);
	if (error == 0)
		error = shown_copy(cc, &message->cc);
	if (error == 0)
		error = shown_copy(subject, &message->subject);
	if (error == 0)
		error = shown_copy(date_short, &message->date_short);
	if (error == 0)
		error = shown_copy(date_long, &message->date_long);
	if (error == 0)
		error = shown_preview(draft->body, &message->preview);
	if (error == 0)
		error = shown_copy(message->preview, &message->body);

	/* One still being taken out of the Outbox says so in place of its words. */
	if (error == 0 && moving) {
		message->marks |= MR_MOVING;
		free(message->preview);
		message->preview = NULL;
		error = shown_copy("Moving to Drafts...", &message->preview);
	}
	if (error != 0)
		return error;

	/* Succeeded: the row is whole. */
	return 0;
}

/* Gives the start of a draft's text on one line, cut between characters. */
static int
shown_preview(
	const char *body,
	char **preview)
{
	char words[SHOWN_PREVIEW_MAX + 1U];
	const char *text;
	size_t length;
	size_t at;
	int error;

	text = "";
	if (body != NULL)
		text = body;

	/* No more than fits, not ending in the middle of a character. */
	length = strlen(text);
	if (length > SHOWN_PREVIEW_MAX) {
		length = SHOWN_PREVIEW_MAX;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(words, text, length);
	words[length] = '\0';

	/* The breaks of lines are spaces in the row. */
	for (at = 0U; at < length; at++) {
		if (words[at] == '\n' || words[at] == '\r' || words[at] == '\t')
			words[at] = ' ';
	}

	/* A copy of it. */
	error = shown_copy(words, preview);
	return error;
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

/* Makes the rows of the Outbox. */
static int
shown_outbox(
	const struct mr_view *view,
	time_t now,
	struct ml_shown *shown)
{
	size_t index;
	int error;

	/* Room for every message. */
	if (view->send_count == 0U)
		return 0;
	shown->messages = calloc(view->send_count, sizeof(shown->messages[0]));
	if (shown->messages == NULL)
		return ENOMEM;

	/* Each one; a half made one is counted so that it is freed with the rest. */
	for (index = 0; index < view->send_count; index++) {
		shown->message_count = index + 1U;
		error = shown_send(&view->sends[index], now, &shown->messages[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every row. */
	return 0;
}

/* Makes the words of a message to send: to whom it goes, its subject and how it stands. */
static int
shown_send(
	const struct mr_send *send,
	time_t now,
	struct ml_message *message)
{
	char key[MB_KEY_ROOM];
	char sender[ML_TEXT_MAX];
	const char *subject;
	const char *status;
	char date_short[32];
	char date_long[96];
	int error;

	/* To whom it goes, and its subject. */
	(void)snprintf(sender, sizeof(sender), "(No recipient)");
	if (send->to[0] != '\0')
		(void)snprintf(sender, sizeof(sender), "To: %s", send->to);
	subject = "(No subject)";
	if (send->subject[0] != '\0')
		subject = send->subject;
	(void)snprintf(key, sizeof(key), "s/%s", send->uuid);
	status = shown_send_status(send);

	/* It is of no account by hand and of none of their folders. */
	message->account = -1;
	message->folder = ML_FOLDERS;
	message->date = (time_t)send->added;
	message->color = ml_message_color(send->to);
	message->marks = MR_SENDING;
	if (send->state == MR_SEND_BLOCKED)
		message->marks |= MR_REFUSED;
	message->body_state = MB_BODY_NOT_ASKED;
	ml_message_dates(message->date, now, date_short, sizeof(date_short), date_long, sizeof(date_long));

	/* Each of its words; its text comes with its body. */
	error = shown_copy(key, &message->key);
	if (error == 0)
		error = shown_copy(sender, &message->from_name);
	if (error == 0)
		error = shown_copy("", &message->from_address);
	if (error == 0)
		error = shown_copy(send->to, &message->to);
	if (error == 0)
		error = shown_copy("", &message->cc);
	if (error == 0)
		error = shown_copy(subject, &message->subject);
	if (error == 0)
		error = shown_copy(date_short, &message->date_short);
	if (error == 0)
		error = shown_copy(date_long, &message->date_long);
	if (error == 0)
		error = shown_copy(status, &message->preview);
	if (error == 0)
		error = shown_copy("", &message->body);
	if (error != 0)
		return error;

	/* Succeeded: the row is whole. */
	return 0;
}

/* Says in a row's words why a message is not sent, or what happens with it. */
static const char *
shown_send_status(
	const struct mr_send *send)
{
	const char *reason;
	const char *next;

	/* One that waits for the user says why. */
	ml_send_reason(send, &reason, &next);
	if (send->state == MR_SEND_BLOCKED)
		return reason;

	/* One being looked for, one that could not be sent yet, one being sent. */
	if (send->state == MR_SEND_CHECKS)
		return "Checking whether it was sent...";
	if (send->word[0] != '\0')
		return reason;
	if (send->state == MR_SEND_AT_WORK)
		return "Sending...";

	/* One that waits its turn. */
	return "Waiting to be sent";
}

/* Copies the messages to send, which the window acts on. */
static int
shown_sends_copy(
	const struct mr_view *view,
	struct ml_shown *shown)
{
	const struct mr_send *from;
	struct mr_send *to;
	size_t index;
	int error;

	/* Room for every one. */
	if (view->send_count == 0U)
		return 0;
	shown->sends = calloc(view->send_count, sizeof(shown->sends[0]));
	if (shown->sends == NULL)
		return ENOMEM;

	/* Each one, its words copied; a half made one is counted so that it is freed with the rest. */
	for (index = 0; index < view->send_count; index++) {
		from = &view->sends[index];
		to = &shown->sends[index];
		*to = *from;
		to->detail = NULL;
		to->to = NULL;
		to->subject = NULL;
		shown->send_count = index + 1U;
		error = shown_copy(from->to, &to->to);
		if (error == 0)
			error = shown_copy(from->subject, &to->subject);
		if (error == 0 && from->detail != NULL)
			error = shown_copy(from->detail, &to->detail);
		if (error != 0)
			return error;
	}

	/* Succeeded: every one. */
	return 0;
}

/* Joins receivers as "name <address>, ..." and, when some were left out, " (+N)". */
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
		(void)snprintf(words + at, room - at, " (+%lld)", (long long)more);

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
