/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail's store of the run (WS169 p004; mailer.h): the accounts, and the
 * messages the servers gave, each with its own copies of its strings.
 * Messages are only appended (a moved one is hidden by its folder
 * ML_FOLDERS), so that an index the view keeps names the same message for
 * the run; the list sorts them by date as it shows them.  Only the
 * window's thread touches the store.
 *
 * ws177-p015: the short dates are written again when the day changes
 * ("09:41" becomes "Yesterday"), and an account is changed or removed,
 * its messages going with it (the only times messages leave the store;
 * the view forgets the message it showed then).
 *
 * The accounts the resident keeps stand beside these: each as it was last
 * given (ml_shown_make), with the messages of one folder.  ml_messages and
 * ml_store_at give the side that was chosen (ml_online_choose); everything
 * the mail thread gives goes to the accounts by hand.
 */

#include "mailer.h"
#include "account-read.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The folders' names. */
static const char *const store_folders[ML_FOLDERS] = { "Inbox", "Sent", "Drafts", "Archive", "Trash" };

/* The days and months of the dates as words. */
static const char *const store_days[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const store_months[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };

/* The short ones, for the dates written in the window's language. */
static const char *const store_days_short[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const store_months_short[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

/* The senders' colors, chosen by their address. */
static const kl_color store_colors[8] = {
	KL_RGB(0x2d9cdb), KL_RGB(0xf2994a), KL_RGB(0x56ccf2), KL_RGB(0x6fcf97),
	KL_RGB(0xbb6bd9), KL_RGB(0xeb5757), KL_RGB(0x828282), KL_RGB(0x2f7cf6)
};

/* The accounts, in the order they were added (the thread's too); store_account_count of them are set. */
static struct ml_account_config store_accounts[ML_ACCOUNTS_MAX];
static size_t store_account_count;

/* The messages (allocated, grown as they come), how many there are, and the room. */
static struct ml_message *store_messages;
static size_t store_message_count;
static size_t store_message_capacity;

/*
 * The local day the dates were written for (store_day_number), -1 before
 * ml_store_redate first wrote them, and how far east of UTC the local time
 * was then; when today is another day or the time zone another they are
 * written again.
 */
static long store_dates_day = -1;
static long store_dates_east;

/* The accounts of the resident, in the order shown; the first store_online_count are set and owned. */
static struct ml_shown *store_online[ML_ONLINE_MAX];
static size_t store_online_count;

/* The side whose messages are given: the account of the resident ("": the accounts by hand) and its folder. */
static char store_chosen_id[33];
static char store_chosen_stream[17];

static char *store_copy(const char *text, int *failed);
static void store_drop(int account, int renumber);
static int store_today_moved(time_t now);
static long store_day_number(const struct tm *day);
static void store_redate_all(time_t now);
static void store_redate(struct ml_message *message, time_t now);
static void store_redetail(struct ml_message *message);
static void store_date_words(time_t date, time_t now, char *short_text, size_t short_size, char *long_text, size_t long_size);
static int store_english(void);
static void store_file_detail(size_t size, char *detail, size_t room);
static struct ml_shown *store_find_online(const char *id);
static int store_body_words(struct ml_message *message, const struct ml_parsed *parsed);
static int store_body_reason(struct ml_message *message, const char *word);

/*
 * Reports the accounts and how many there are.
 */
const struct ml_account_config *
ml_accounts(
	size_t *count)
{
	/* The accounts added. */
	*count = store_account_count;
	return store_accounts;
}

/*
 * Reports the messages of the side chosen and how many there are: those
 * of the accounts by hand, or those of the folder chosen of an account of
 * the resident (none while its messages are of another folder).
 */
const struct ml_message *
ml_messages(
	size_t *count)
{
	const struct ml_shown *shown;
	int differs;

	/* The accounts by hand. */
	if (store_chosen_id[0] == '\0') {
		*count = store_message_count;
		return store_messages;
	}

	/* None until the account and the folder's messages are there. */
	*count = 0;
	shown = store_find_online(store_chosen_id);
	if (shown == NULL)
		return NULL;
	differs = strcmp(shown->stream, store_chosen_stream);
	if (differs != 0)
		return NULL;

	/* The folder's messages. */
	*count = shown->message_count;
	return shown->messages;
}

/*
 * Reports a folder's name.
 */
const char *
ml_folder_name(
	enum ml_folder folder)
{
	/* A folder not known. */
	if ((unsigned)folder >= ML_FOLDERS)
		return "";

	/* Its name. */
	return store_folders[folder];
}

/*
 * Adds an account; returns its index, or -1 when there are already
 * ML_ACCOUNTS_MAX.
 */
int
ml_store_add_account(
	const struct ml_account_config *config)
{
	int index;

	/* No room. */
	if (store_account_count == ML_ACCOUNTS_MAX)
		return -1;

	/* The next. */
	index = (int)store_account_count;
	store_accounts[index] = *config;
	store_account_count++;
	return index;
}

/*
 * Changes an account's settings (its messages stay; the caller drops them
 * when they came from other servers).  Returns 0 or EINVAL.
 */
int
ml_store_set_account(
	int index,
	const struct ml_account_config *config)
{
	/* An account that is not there. */
	if (index < 0 || (size_t)index >= store_account_count)
		return EINVAL;

	/* Its new settings. */
	store_accounts[index] = *config;

	/* Succeeded: the account is changed. */
	return 0;
}

/*
 * Removes an account and its messages; the later accounts move up one
 * place, and their messages with them.  Returns 0 or EINVAL.
 */
int
ml_store_remove_account(
	int index)
{
	size_t at;

	/* An account that is not there. */
	if (index < 0 || (size_t)index >= store_account_count)
		return EINVAL;

	/* Its messages go, and the later accounts' messages are renumbered. */
	store_drop(index, 1);

	/* The later accounts move up, and the last place is wiped (its password goes). */
	for (at = (size_t)index; at + 1U < store_account_count; at++)
		store_accounts[at] = store_accounts[at + 1U];
	store_account_count--;
	memset(&store_accounts[store_account_count], 0, sizeof(store_accounts[0]));

	/* Succeeded: the account is gone. */
	return 0;
}

/*
 * Drops an account's messages (its settings changed: they are got again
 * from its servers).
 */
void
ml_store_drop_messages(
	int account)
{
	/* The account's messages, the others kept as they are. */
	store_drop(account, 0);
}

/*
 * Writes the dates of every message again when today is another day
 * than the one they were written for, or the time zone another.  Returns
 * 1 when they were written (the list is drawn again), 0 when nothing
 * changed.
 */
int
ml_store_redate(
	time_t now)
{
	int moved;

	/* The same day in the same zone: nothing changes. */
	moved = store_today_moved(now);
	if (!moved)
		return 0;

	/* Each message's dates from today. */
	store_redate_all(now);

	/* Succeeded: the dates are today's. */
	return 1;
}

/*
 * Writes every date and file line again in the language the window is in
 * now, after it changed.
 */
void
ml_store_words(
	time_t now)
{
	struct ml_shown *shown;
	size_t account;
	size_t index;

	/* The dates, written for today. */
	(void)store_today_moved(now);
	store_redate_all(now);

	/* The lines of the files, of the messages by hand and of the resident's. */
	for (index = 0; index < store_message_count; index++)
		store_redetail(&store_messages[index]);
	for (account = 0; account < store_online_count; account++) {
		shown = store_online[account];
		for (index = 0; index < shown->message_count; index++)
			store_redetail(&shown->messages[index]);
	}
}

/*
 * Keeps a message, its strings copied.  Returns 0 or ENOMEM.
 */
int
ml_store_insert(
	const struct ml_message *message)
{
	struct ml_message *grown;
	struct ml_message *kept;
	size_t capacity;
	int failed;

	/* Room for one more. */
	if (store_message_count == store_message_capacity) {
		capacity = store_message_capacity * 2U;
		if (capacity == 0U)
			capacity = 64U;
		grown = realloc(store_messages, capacity * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		store_messages = grown;
		store_message_capacity = capacity;
	}

	/* The message, then its strings of its own (NULL stays NULL). */
	kept = &store_messages[store_message_count];
	*kept = *message;
	failed = 0;
	kept->from_name = store_copy(message->from_name, &failed);
	kept->from_address = store_copy(message->from_address, &failed);
	kept->to = store_copy(message->to, &failed);
	kept->cc = store_copy(message->cc, &failed);
	kept->subject = store_copy(message->subject, &failed);
	kept->date_short = store_copy(message->date_short, &failed);
	kept->date_long = store_copy(message->date_long, &failed);
	kept->body = store_copy(message->body, &failed);
	kept->file_name = store_copy(message->file_name, &failed);
	kept->file_detail = store_copy(message->file_detail, &failed);
	kept->code = store_copy(message->code, &failed);
	kept->message_id = store_copy(message->message_id, &failed);
	kept->key = store_copy(message->key, &failed);
	kept->preview = store_copy(message->preview, &failed);
	kept->body_reason = store_copy(message->body_reason, &failed);
	if (failed) {
		ml_message_free(kept);
		return ENOMEM;
	}

	/* A message of an account by hand has its words. */
	if (kept->key == NULL)
		kept->body_state = MB_BODY_THERE;

	/* Succeeded: one more message. */
	store_message_count++;
	return 0;
}

/*
 * Keeps a message a server gave (read by mime.c): its dates as words from
 * now, its sender's color, its file's detail.  Returns 0 or ENOMEM.
 */
int
ml_store_add_parsed(
	int account,
	enum ml_folder folder,
	uint32_t uid,
	unsigned flags,
	const struct ml_parsed *parsed,
	time_t now)
{
	struct ml_message message;
	char date_short[32];
	char date_long[96];
	char detail[64];
	int english;
	int error;

	/* What the message is. */
	memset(&message, 0, sizeof(message));
	message.account = account;
	message.folder = folder;
	message.uid = uid;
	message.flags = flags;
	message.date = parsed->date;
	message.from_name = (char *)parsed->from_name;
	message.from_address = (char *)parsed->from_address;
	message.color = ml_message_color(parsed->from_address);
	message.to = (char *)parsed->to;
	message.cc = (char *)parsed->cc;
	message.subject = (char *)parsed->subject;
	message.body = parsed->body;
	message.message_id = (char *)parsed->message_id;

	/* Its dates as words. */
	ml_message_dates(parsed->date, now, date_short, sizeof(date_short), date_long, sizeof(date_long));
	message.date_short = date_short;
	message.date_long = date_long;

	/* The file it carries, with its size in KB or MB. */
	if (parsed->file_name[0] != '\0') {
		message.flags |= ML_ATTACHMENT;
		message.file_name = (char *)parsed->file_name;
		message.file_size = parsed->file_size;
		store_file_detail(parsed->file_size, detail, sizeof(detail));
		message.file_detail = detail;
	}

	/* The sign-in code. */
	if (parsed->code[0] != '\0')
		message.code = (char *)parsed->code;

	/* Kept. */
	error = ml_store_insert(&message);
	if (error != 0)
		return error;

	/* Its dates in the window's language. */
	english = store_english();
	if (!english)
		store_redate(&store_messages[store_message_count - 1U], now);

	/* Succeeded: the message is shown from the next frame. */
	return 0;
}

/*
 * Finds a message by its account, folder and UID; its index, or -1.
 */
long
ml_store_find(
	int account,
	enum ml_folder folder,
	uint32_t uid)
{
	size_t index;

	/* Each message. */
	for (index = 0; index < store_message_count; index++) {
		if (store_messages[index].account != account)
			continue;
		if (store_messages[index].folder != folder)
			continue;
		if (store_messages[index].uid == uid)
			return (long)index;
	}

	/* None. */
	return -1;
}

/*
 * Reports the highest UID kept of an account's folder (0 for none), after
 * which a fetch asks for new messages.
 */
uint32_t
ml_store_last_uid(
	int account,
	enum ml_folder folder)
{
	uint32_t highest;
	size_t index;

	/* Each message of the folder. */
	highest = 0;
	for (index = 0; index < store_message_count; index++) {
		if (store_messages[index].account != account)
			continue;
		if (store_messages[index].folder != folder)
			continue;
		if (store_messages[index].uid > highest)
			highest = store_messages[index].uid;
	}

	/* The highest. */
	return highest;
}

/*
 * Gives a message to change (its flags, its folder); NULL for an index
 * not there.
 */
struct ml_message *
ml_store_at(
	long index)
{
	const struct ml_message *messages;
	struct ml_shown *shown;
	size_t count;

	/* Not there on the side chosen. */
	messages = ml_messages(&count);
	if (index < 0 || (size_t)index >= count)
		return NULL;

	/* The message of the accounts by hand. */
	if (messages == store_messages)
		return &store_messages[index];

	/* Or of the account of the resident. */
	shown = store_find_online(store_chosen_id);
	return &shown->messages[index];
}

/*
 * Frees every message.
 */
void
ml_store_release(void)
{
	size_t index;

	/* Each message's strings, then the array. */
	for (index = 0; index < store_message_count; index++)
		ml_message_free(&store_messages[index]);
	free(store_messages);
	store_messages = NULL;
	store_message_count = 0;
	store_message_capacity = 0;
	store_account_count = 0;
	store_dates_day = -1;

	/* The resident's accounts, and the accounts by hand chosen again. */
	for (index = 0; index < store_online_count; index++) {
		ml_shown_free(store_online[index]);
		store_online[index] = NULL;
	}

	/* Nothing of the resident left. */
	store_online_count = 0;
	ml_online_choose("", "");
}

/*
 * Reports how many messages of a folder of an account by hand are unread,
 * whatever side is shown.
 */
size_t
ml_store_unread(
	int account,
	enum ml_folder folder)
{
	size_t found;
	size_t index;

	/* Each unread message of the folder. */
	found = 0;
	for (index = 0; index < store_message_count; index++) {
		if (store_messages[index].account != account || store_messages[index].folder != folder)
			continue;
		if ((store_messages[index].flags & ML_UNREAD) != 0U)
			found++;
	}

	/* The count. */
	return found;
}

/*
 * Reports how many accounts of the resident there are.
 */
size_t
ml_online_count(void)
{
	/* Those given. */
	return store_online_count;
}

/*
 * Reports an account of the resident; NULL past the last.
 */
const struct ml_shown *
ml_online(
	size_t index)
{
	/* Past the last. */
	if (index >= store_online_count)
		return NULL;

	/* The account. */
	return store_online[index];
}

/*
 * Takes an account of the resident as it is now, in place of the one of
 * the same id, else after the others; the store frees it later.  Returns 0,
 * or ENOSPC when there are ML_ONLINE_MAX already (it is freed then).
 */
int
ml_online_put(
	struct ml_shown *shown)
{
	time_t now;
	size_t index;
	int differs;
	int english;

	/* Its dates were written in English by the reader's thread; in another language, again. */
	english = store_english();
	if (!english) {
		now = time(NULL);
		for (index = 0; index < shown->message_count; index++)
			store_redate(&shown->messages[index], now);
	}

	/* In place of the one of the same id. */
	for (index = 0; index < store_online_count; index++) {
		differs = strcmp(store_online[index]->id, shown->id);
		if (differs != 0)
			continue;
		ml_shown_free(store_online[index]);
		store_online[index] = shown;
		return 0;
	}

	/* No room for another. */
	if (store_online_count == ML_ONLINE_MAX) {
		ml_shown_free(shown);
		return ENOSPC;
	}

	/* Succeeded: one more account. */
	store_online[store_online_count] = shown;
	store_online_count++;
	return 0;
}

/*
 * Keeps the accounts of the resident named, in their order; the others
 * are freed.
 */
void
ml_online_keep(
	const char (*ids)[33],
	size_t count)
{
	struct ml_shown *kept[ML_ONLINE_MAX];
	size_t kept_count;
	size_t named;
	size_t index;
	int differs;

	/* Each name's account, taken out of the old list. */
	kept_count = 0;
	for (named = 0; named < count && kept_count < ML_ONLINE_MAX; named++) {
		for (index = 0; index < store_online_count; index++) {
			if (store_online[index] == NULL)
				continue;
			differs = strcmp(store_online[index]->id, ids[named]);
			if (differs != 0)
				continue;
			kept[kept_count] = store_online[index];
			kept_count++;
			store_online[index] = NULL;
			break;
		}
	}

	/* Those not named go. */
	for (index = 0; index < store_online_count; index++) {
		ml_shown_free(store_online[index]);
		store_online[index] = NULL;
	}

	/* The new list. */
	for (index = 0; index < kept_count; index++)
		store_online[index] = kept[index];
	store_online_count = kept_count;
}

/*
 * Chooses the side ml_messages and ml_store_at give: the folder of an
 * account of the resident, or with an empty id the accounts by hand.
 */
void
ml_online_choose(
	const char *id,
	const char *stream)
{
	/* The account and its folder. */
	(void)snprintf(store_chosen_id, sizeof(store_chosen_id), "%s", id);
	(void)snprintf(store_chosen_stream, sizeof(store_chosen_stream), "%s", stream);
}

/*
 * Finds a message of the side chosen by its key; its index, or -1.
 */
long
ml_online_find(
	const char *key)
{
	const struct ml_message *messages;
	size_t count;
	size_t index;
	int differs;

	/* Each message with a key. */
	messages = ml_messages(&count);
	for (index = 0; index < count; index++) {
		if (messages[index].key == NULL)
			continue;
		differs = strcmp(messages[index].key, key);
		if (differs == 0)
			return (long)index;
	}

	/* None. */
	return -1;
}

/*
 * Gives a message of the folder chosen of the resident what is now known
 * of its body, copied.  Returns 0, ENOENT when it is not among them, or
 * ENOMEM (the message is as it was).
 */
int
ml_online_body(
	const char *key,
	const struct mr_body *body)
{
	struct ml_message *message;
	long index;
	int error;

	/* The message, of the resident's side. */
	index = ml_online_find(key);
	if (index < 0)
		return ENOENT;
	message = ml_store_at(index);

	/* Its words and file, or why they could not be got. */
	error = 0;
	if (body->state == MB_BODY_THERE || body->state == MB_BODY_TEXT)
		error = store_body_words(message, &body->parsed);
	else if (body->state == MB_BODY_FAILED)
		error = store_body_reason(message, body->word);
	if (error != 0)
		return error;

	/* Succeeded: the reader shows it from the next frame. */
	message->body_state = body->state;
	return 0;
}

/*
 * Takes a message of the side chosen, of an account of the resident, out of
 * its folder's list at once, before the resident's table tells so.  Returns
 * ENOENT when it is not among them.
 */
int
ml_online_hide(
	const char *key)
{
	struct ml_shown *shown;
	long index;
	size_t after;

	/* Only the resident's messages have keys. */
	shown = store_find_online(store_chosen_id);
	index = ml_online_find(key);
	if (shown == NULL || index < 0)
		return ENOENT;

	/* Its words go, and the ones after it move up. */
	ml_message_free(&shown->messages[index]);
	for (after = (size_t)index + 1U; after < shown->message_count; after++)
		shown->messages[after - 1U] = shown->messages[after];
	shown->message_count--;

	/* Succeeded: it is not listed any more. */
	return 0;
}

/*
 * Moves the unread number of a folder of the account chosen by step, at
 * once, before the resident's table tells so.  A number not told stays so.
 */
void
ml_online_unread(
	const char *stream,
	long step)
{
	struct ml_shown *shown;
	struct ml_place *place;
	size_t index;
	int differs;

	/* The account chosen. */
	shown = store_find_online(store_chosen_id);
	if (shown == NULL)
		return;

	/* Its folder of the stream. */
	for (index = 0; index < shown->place_count; index++) {
		place = &shown->places[index];
		differs = strcmp(place->stream, stream);
		if (differs != 0 || place->unread < 0)
			continue;
		place->unread += step;
		if (place->unread < 0)
			place->unread = 0;
		return;
	}
}

/*
 * Writes a date as words in the local time: short ("09:41" today,
 * "Yesterday", "Sat" this week, "Mon 28 Sep" this year, "28 Sep 2025"
 * before) and long ("Monday, 5 October 2026 at 09:41").
 */
void
ml_message_dates(
	time_t date,
	time_t now,
	char *short_text,
	size_t short_size,
	char *long_text,
	size_t long_size)
{
	struct tm when;
	struct tm today;
	long days;

	/* No date. */
	if (date == 0) {
		(void)snprintf(short_text, short_size, "%s", "");
		(void)snprintf(long_text, long_size, "%s", "");
		return;
	}

	/* The date and today in the local time. */
	(void)localtime_r(&date, &when);
	(void)localtime_r(&now, &today);

	/* How many calendar days ago. */
	days = store_day_number(&today) - store_day_number(&when);

	/* The long form. */
	(void)snprintf(long_text, long_size, "%s, %d %s %d at %02d:%02d",
	    store_days[when.tm_wday], when.tm_mday, store_months[when.tm_mon], when.tm_year + 1900, when.tm_hour, when.tm_min);

	/* Today: the time. */
	if (days == 0) {
		(void)snprintf(short_text, short_size, "%02d:%02d", when.tm_hour, when.tm_min);
		return;
	}

	/* Yesterday. */
	if (days == 1) {
		(void)snprintf(short_text, short_size, "Yesterday");
		return;
	}

	/* Within the week, before today's weekday comes again: the day's name. */
	if (days > 1 && days < 7) {
		(void)snprintf(short_text, short_size, "%.3s", store_days[when.tm_wday]);
		return;
	}

	/* This year, by its day and month; else with its year. */
	if (when.tm_year == today.tm_year)
		(void)snprintf(short_text, short_size, "%.3s %d %.3s", store_days[when.tm_wday], when.tm_mday, store_months[when.tm_mon]);
	else
		(void)snprintf(short_text, short_size, "%d %.3s %d", when.tm_mday, store_months[when.tm_mon], when.tm_year + 1900);
}

/*
 * Chooses a sender's color by its address.
 */
kl_color
ml_message_color(
	const char *address)
{
	unsigned long hash;
	size_t index;

	/* A small hash of the address. */
	hash = 5381UL;
	for (index = 0; address[index] != '\0'; index++)
		hash = hash * 33UL + (unsigned char)address[index];

	/* One of the colors. */
	return store_colors[hash % 8UL];
}

/*
 * Frees a message's strings.
 */
void
ml_message_free(
	struct ml_message *message)
{
	/* Each string (free takes NULL). */
	free(message->from_name);
	free(message->from_address);
	free(message->to);
	free(message->cc);
	free(message->subject);
	free(message->date_short);
	free(message->date_long);
	free(message->body);
	free(message->file_name);
	free(message->file_detail);
	free(message->code);
	free(message->message_id);
	free(message->key);
	free(message->preview);
	free(message->body_reason);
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

	/* The bytes and the NUL. */
	memcpy(copied, text, length + 1U);
	return copied;
}

/*
 * Frees an account's messages and closes the gaps they leave; with
 * renumber, the messages of the later accounts move to the account one
 * place before (the account is being removed).
 */
static void
store_drop(
	int account,
	int renumber)
{
	size_t kept;
	size_t index;

	/* Each message: the account's freed, the others moved down over the gaps. */
	kept = 0;
	for (index = 0; index < store_message_count; index++) {
		if (store_messages[index].account == account) {
			ml_message_free(&store_messages[index]);
			continue;
		}

		/* A later account's message, renumbered when that account moves up. */
		if (renumber && store_messages[index].account > account)
			store_messages[index].account--;

		/* Kept, in the next place. */
		store_messages[kept] = store_messages[index];
		kept++;
	}

	/* How many are left. */
	store_message_count = kept;
}

/* Keeps the local day and time zone the dates are written for; returns 1 when they are others than before, 0 when the same. */
static int
store_today_moved(
	time_t now)
{
	struct tm today;
	long day;

	/* The same day in the same zone. */
	(void)localtime_r(&now, &today);
	day = store_day_number(&today);
	if (day == store_dates_day && today.tm_gmtoff == store_dates_east)
		return 0;

	/* Kept: the dates are written for them. */
	store_dates_day = day;
	store_dates_east = today.tm_gmtoff;
	return 1;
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

/* Writes every message's dates again from now. */
static void
store_redate_all(
	time_t now)
{
	struct ml_shown *shown;
	size_t account;
	size_t index;

	/* Those of the accounts by hand. */
	for (index = 0; index < store_message_count; index++)
		store_redate(&store_messages[index], now);

	/* Those of the resident's accounts too. */
	for (account = 0; account < store_online_count; account++) {
		shown = store_online[account];
		for (index = 0; index < shown->message_count; index++)
			store_redate(&shown->messages[index], now);
	}
}

/* Writes a message's dates again from now (the old ones are kept when there is no memory). */
static void
store_redate(
	struct ml_message *message,
	time_t now)
{
	char date_short[64];
	char date_long[192];
	char *written_short;
	char *written_long;
	int failed;

	/* The date's words from today. */
	store_date_words(message->date, now, date_short, sizeof(date_short), date_long, sizeof(date_long));

	/* In place of the old ones. */
	failed = 0;
	written_short = store_copy(date_short, &failed);
	written_long = store_copy(date_long, &failed);
	if (failed) {
		free(written_short);
		free(written_long);
		return;
	}
	free(message->date_short);
	free(message->date_long);
	message->date_short = written_short;
	message->date_long = written_long;
}

/* Writes a message's file line again (the old one is kept when there is no memory). */
static void
store_redetail(
	struct ml_message *message)
{
	char detail[64];
	char *written;
	int failed;

	/* A message without a file has no line. */
	if (message->file_name == NULL)
		return;

	/* In place of the old one. */
	store_file_detail(message->file_size, detail, sizeof(detail));
	failed = 0;
	written = store_copy(detail, &failed);
	if (failed)
		return;
	free(message->file_detail);
	message->file_detail = written;
}

/*
 * Writes a date in the window's language, as ml_message_dates writes it
 * in English: the short one and the long one.
 */
static void
store_date_words(
	time_t date,
	time_t now,
	char *short_text,
	size_t short_size,
	char *long_text,
	size_t long_size)
{
	struct tm when;
	struct tm today;
	const char *weekday;
	const char *month;
	const char *pattern;
	char day[16];
	char year[16];
	char clock[16];
	long days;

	/* No date. */
	if (date == 0) {
		(void)snprintf(short_text, short_size, "%s", "");
		(void)snprintf(long_text, long_size, "%s", "");
		return;
	}

	/* The date and today in the local time, and its numbers. */
	(void)localtime_r(&date, &when);
	(void)localtime_r(&now, &today);
	(void)snprintf(day, sizeof(day), "%d", when.tm_mday);
	(void)snprintf(year, sizeof(year), "%d", when.tm_year + 1900);
	(void)snprintf(clock, sizeof(clock), "%02d:%02d", when.tm_hour, when.tm_min);

	/* How many calendar days ago. */
	days = store_day_number(&today) - store_day_number(&when);

	/* The long form. */
	weekday = kl_trc("weekday", store_days[when.tm_wday]);
	month = kl_trc("month", store_months[when.tm_mon]);
	pattern = kl_trc("message date", "{1}, {2} {3} {4} at {5}");
	(void)kl_tr_format(long_text, long_size, pattern, weekday, day, month, year, clock, (const char *)NULL);

	/* Today: the time. */
	if (days == 0) {
		(void)snprintf(short_text, short_size, "%s", clock);
		return;
	}

	/* Yesterday. */
	if (days == 1) {
		(void)snprintf(short_text, short_size, "%s", kl_tr("Yesterday"));
		return;
	}

	/* Within the week, before today's weekday comes again: the day's name. */
	weekday = kl_trc("weekday", store_days_short[when.tm_wday]);
	if (days > 1 && days < 7) {
		(void)snprintf(short_text, short_size, "%s", weekday);
		return;
	}

	/* This year, by its day and month; else with its year. */
	month = kl_trc("month", store_months_short[when.tm_mon]);
	if (when.tm_year == today.tm_year) {
		pattern = kl_trc("short date", "{1} {2} {3}");
		(void)kl_tr_format(short_text, short_size, pattern, weekday, day, month, (const char *)NULL);
	} else {
		pattern = kl_trc("short date with year", "{1} {2} {3}");
		(void)kl_tr_format(short_text, short_size, pattern, day, month, year, (const char *)NULL);
	}
}

/* Tells whether the window is in English, as the dates of shown.c already are. */
static int
store_english(void)
{
	const char *language;
	int differs;

	/* No catalog, or the English one. */
	language = kl_tr_language();
	if (language[0] == '\0')
		return 1;
	differs = strcmp(language, "en");
	return differs == 0;
}

/* Writes what a file is, with its size in KB or MB. */
static void
store_file_detail(
	size_t size,
	char *detail,
	size_t room)
{
	char number[32];

	/* A large one in MB. */
	if (size >= 1048576U) {
		(void)snprintf(number, sizeof(number), "%.1f", (double)size / 1048576.0);
		(void)kl_tr_format(detail, room, kl_tr("File, {1} MB"), number, (const char *)NULL);
		return;
	}

	/* A small one in KB, rounded up. */
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)((size + 1023U) / 1024U));
	(void)kl_tr_format(detail, room, kl_tr("File, {1} KB"), number, (const char *)NULL);
}

/* Finds an account of the resident by its id; NULL when it is not there. */
static struct ml_shown *
store_find_online(
	const char *id)
{
	size_t index;
	int differs;

	/* Each account. */
	for (index = 0; index < store_online_count; index++) {
		differs = strcmp(store_online[index]->id, id);
		if (differs == 0)
			return store_online[index];
	}

	/* Not there. */
	return NULL;
}

/* Puts a body's words, first file and sign-in code into a message, all or none. */
static int
store_body_words(
	struct ml_message *message,
	const struct ml_parsed *parsed)
{
	char detail[64];
	const char *words;
	char *body;
	char *file_name;
	char *file_detail;
	char *code;
	int failed;

	/* The file it carries, and the sign-in code, when it has them. */
	words = "";
	if (parsed->body != NULL)
		words = parsed->body;
	failed = 0;
	body = store_copy(words, &failed);
	file_name = NULL;
	file_detail = NULL;
	if (parsed->file_name[0] != '\0') {
		store_file_detail(parsed->file_size, detail, sizeof(detail));
		file_name = store_copy(parsed->file_name, &failed);
		file_detail = store_copy(detail, &failed);
	}

	/* The sign-in code. */
	code = NULL;
	if (parsed->code[0] != '\0')
		code = store_copy(parsed->code, &failed);
	if (failed) {
		free(body);
		free(file_name);
		free(file_detail);
		free(code);
		return ENOMEM;
	}

	/* In place of what it had. */
	free(message->body);
	free(message->file_name);
	free(message->file_detail);
	free(message->code);
	free(message->body_reason);
	message->body = body;
	message->file_name = file_name;
	message->file_detail = file_detail;
	message->file_size = parsed->file_size;
	message->code = code;
	message->body_reason = NULL;
	if (file_name != NULL)
		message->flags |= ML_ATTACHMENT;

	/* Succeeded. */
	return 0;
}

/* Keeps why a message's body could not be got. */
static int
store_body_reason(
	struct ml_message *message,
	const char *word)
{
	char *reason;
	int failed;

	/* The word, in place of an older one. */
	failed = 0;
	reason = store_copy(word, &failed);
	if (failed)
		return ENOMEM;
	free(message->body_reason);
	message->body_reason = reason;

	/* Succeeded. */
	return 0;
}
