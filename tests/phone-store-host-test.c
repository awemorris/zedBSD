/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of Phone's store: contacts changed and removed, the messages
 * kept through each, conflicts and failures.  Each case runs in its own
 * store under the directory given; after every operation the messages on
 * the disk must be the ones written before it, none lost and none changed.
 */

#include "phone.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT_ROOM	512
#define PATH_ROOM	2048
#define FILES_MAX	64
#define TEXT_ROOM	4096

/* The messages on the disk: each file's text, sorted. */
struct messages {
	char text[FILES_MAX][TEXT_ROOM];
	size_t count;
};

static const char *stores;
static char root[ROOT_ROOM];
static int failures;
static int checks;

/* Times and the days they are named by, from another time in a time zone. */
static const struct {
	const char *zone;
	time_t when;
	time_t now;
	const char *words;
	const char *what;
} day_cases[] = {
	{ "UTC0", (time_t)1798761540, (time_t)1798761600, "Yesterday", "31 December on 1 January" },
	{ "UTC0", (time_t)1798675200, (time_t)1798847940, "Yesterday", "31 December, its first minute, late on 1 January" },
	{ "UTC0", (time_t)1798675140, (time_t)1798761600, "Wed, 30 Dec", "30 December on 1 January" },
	{ "UTC0", (time_t)1767182400, (time_t)1798804800, "Wed, 31 Dec", "31 December of the year before on 1 January" },
	{ "UTC0", (time_t)1735646400, (time_t)1735732800, "Yesterday", "31 December of a leap year" },
	{ "UTC0", (time_t)1709208000, (time_t)1709294400, "Yesterday", "29 February on 1 March" },
	{ "UTC0", (time_t)1709121600, (time_t)1709294400, "Wed, 28 Feb", "28 February of a leap year on 1 March" },
	{ "UTC0", (time_t)1772280000, (time_t)1772366400, "Yesterday", "28 February on 1 March" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774654200, (time_t)1774819800, "Yesterday", "the day before a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775168100, "Sat, 28 Mar", "six days ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775254500, "Sat, 28 Mar", "a week ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792968600, "Today", "the two ends of a day of 25 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792969500, "Yesterday", "a day of 25 hours, the day after" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792878600, (time_t)1792969500, "Sat, 24 Oct", "two days ago over a day of 25 hours" },
	{ "UTC0", (time_t)1792843200, (time_t)1792760400, "Sat, 24 Oct", "tomorrow" }
};

/* Counts one check and reports it when it fails. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The store's log. */
void
ph_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Reads one file into a buffer (empty when it cannot be read). */
static void
read_file(
	const char *path,
	char *text,
	size_t size)
{
	FILE *file;
	size_t length;

	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return;
	length = fread(text, 1U, size - 1U, file);
	text[length] = '\0';
	(void)fclose(file);
}

/* Writes one file. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	check(file != NULL, "a test file opens");
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Tells whether a name ends with ".txt". */
static int
is_message(
	const char *name)
{
	size_t length;

	length = strlen(name);
	return length > 4U && strcmp(name + length - 4U, ".txt") == 0;
}

/* Orders two texts. */
static int
compare_texts(
	const void *left,
	const void *right)
{
	return strcmp(left, right);
}

/* Reads every message file under messages/, sorted by its text. */
static void
read_messages(
	struct messages *made)
{
	char path[PATH_ROOM];
	char folder_path[PATH_ROOM * 2];
	char file_path[PATH_ROOM * 3];
	struct dirent *folder_entry;
	struct dirent *entry;
	DIR *messages;
	DIR *folder;

	made->count = 0;
	(void)snprintf(path, sizeof(path), "%s/messages", root);
	messages = opendir(path);
	if (messages == NULL)
		return;
	for (;;) {
		folder_entry = readdir(messages);
		if (folder_entry == NULL)
			break;
		if (folder_entry->d_name[0] == '.')
			continue;
		(void)snprintf(folder_path, sizeof(folder_path), "%s/%s", path, folder_entry->d_name);
		folder = opendir(folder_path);
		if (folder == NULL)
			continue;
		for (;;) {
			entry = readdir(folder);
			if (entry == NULL)
				break;
			if (!is_message(entry->d_name) || made->count >= FILES_MAX)
				continue;
			(void)snprintf(file_path, sizeof(file_path), "%s/%s", folder_path, entry->d_name);
			read_file(file_path, made->text[made->count], TEXT_ROOM);
			made->count++;
		}
		(void)closedir(folder);
	}
	(void)closedir(messages);
	qsort(made->text, made->count, TEXT_ROOM, compare_texts);
}

/* Tells whether the messages on the disk are the ones read before. */
static int
same_messages(
	const struct messages *before)
{
	static struct messages now;
	size_t index;

	read_messages(&now);
	if (now.count != before->count)
		return 0;
	for (index = 0; index < now.count; index++) {
		if (strcmp(now.text[index], before->text[index]) != 0)
			return 0;
	}
	return 1;
}

/* Opens a fresh store for a case. */
static void
start(
	const char *name)
{
	(void)snprintf(root, sizeof(root), "%s/%s", stores, name);
	check(ph_store_open(root) == 0, "the store opens");
}

/* Closes the store and reads it again. */
static void
reopen(
	void)
{
	ph_store_close();
	check(ph_store_open(root) == 0, "the store opens again");
}

/* The row with this name, or -1. */
static long
row_named(
	const char *name)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t index;

	contacts = ph_contacts(&count);
	for (index = 0; index < count; index++) {
		if (strcmp(contacts[index].name, name) == 0)
			return (long)index;
	}
	return -1;
}

/* One row of the list (an empty one out of it, so that a failed step reports and goes on). */
static const struct ph_contact *
row(
	long index)
{
	static struct ph_item no_item;
	static struct ph_contact none;
	const struct ph_contact *contacts;
	size_t count;

	contacts = ph_contacts(&count);
	if (index >= 0 && (size_t)index < count)
		return &contacts[index];
	no_item.path = "";
	none.id = "";
	none.name = "";
	none.number = "";
	none.items = &no_item;
	check(0, "a row that should be there is missing");
	return &none;
}

/* How many rows the list has. */
static size_t
rows(
	void)
{
	size_t count;

	(void)ph_contacts(&count);
	return count;
}

/* Adds a text to a row. */
static void
add_text(
	long contact,
	time_t date,
	const char *words)
{
	size_t item;

	check(ph_store_add_item(contact, PH_TEXT, PH_SMS, 0, date, PH_STATE_READ, words, NULL, &item) == 0, "a message is kept");
}

/* Tells whether every item of a row has its file there. */
static int
files_there(
	long contact)
{
	const struct ph_contact *kept;
	size_t index;

	kept = row(contact);
	for (index = 0; index < kept->item_count; index++) {
		if (access(kept->items[index].path, F_OK) != 0)
			return 0;
	}
	return 1;
}

/* The text of a contact's file. */
static void
read_vcard(
	const char *id,
	char *text,
	size_t size)
{
	char path[PATH_ROOM * 2];

	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", root, id);
	read_file(path, text, size);
}

/* A name or a number changed alone, a number left empty, another's number. */
static void
check_change(
	void)
{
	static struct messages before;
	char vcard[TEXT_ROOM];
	char old[TEXT_ROOM];
	char id[64];
	long alice;
	long bob;
	long other;

	/* A contact with two messages. */
	start("change");
	check(ph_store_add_contact("Alice", "090-1111-2222", &alice) == 0, "a contact is added");
	add_text(alice, 1000, "one");
	add_text(alice, 2000, "two");
	check(ph_store_add_contact("Bob", "080-3333-4444", &bob) == 0, "another is added");
	read_messages(&before);
	(void)snprintf(id, sizeof(id), "%s", row(alice)->id);

	/* The name alone. */
	check(ph_store_change_contact(alice, "Alice B", "090-1111-2222") == 0, "the name changes");
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Alice B\r\nTEL:090-1111-2222\r\nEND:VCARD\r\n") == 0, "the file has the new name");
	check(strcmp(row(alice)->name, "Alice B") == 0, "the row has the new name");
	check(strcmp(row(alice)->initials, "AB") == 0, "the initials follow the name");
	check(same_messages(&before), "the name changed no message");

	/* The number alone; written another way it is the same number. */
	check(ph_store_change_contact(alice, "Alice B", "+819011112222") == 0, "the same number written another way is kept");
	check(ph_store_change_contact(alice, "Alice B", "090-5555-6666") == 0, "the number changes");
	read_vcard(id, vcard, sizeof(vcard));
	check(strstr(vcard, "TEL:090-5555-6666\r\n") != NULL, "the file has the new number");
	check(files_there(alice), "the items are there after the number changed");
	check(same_messages(&before), "the number changed no message");

	/* A line break in a name is a space. */
	check(ph_store_change_contact(alice, "Alice\r\nTEL:1", "090-5555-6666") == 0, "a name with line breaks is taken");
	read_vcard(id, vcard, sizeof(vcard));
	check(strstr(vcard, "FN:Alice  TEL:1\r\n") != NULL, "line breaks become spaces");
	check(ph_store_change_contact(alice, "Alice B", "090-5555-6666") == 0, "the name is put back");

	/* An empty number: refused, nothing changed. */
	read_vcard(id, old, sizeof(old));
	check(ph_store_change_contact(alice, "Zed", "") == EINVAL, "an empty number is refused");
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, old) == 0 && strcmp(row(alice)->name, "Alice B") == 0, "the refused empty number changed nothing");

	/* Another contact's number, written another way: refused. */
	check(ph_store_change_contact(alice, "Alice B", "+81 80 3333 4444") == EEXIST, "a contact's number is refused");
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, old) == 0 && strcmp(row(alice)->number, "090-5555-6666") == 0, "the refused number changed nothing");

	/* A number conversation's number: refused. */
	other = ph_store_conversation("070-7777-8888", NULL, 1);
	check(other >= 0, "a number's conversation");
	add_text(other, 3000, "three");
	read_messages(&before);
	check(ph_store_change_contact(alice, "Alice B", "07077778888") == EEXIST, "a conversation's number is refused");
	check(same_messages(&before), "the refused number moved no message");

	/* A conversation without a contact cannot be changed or removed. */
	check(ph_store_change_contact(other, "Carol", "070-7777-8888") == EINVAL, "a conversation is not changed");
	check(ph_store_remove_contact(other) == EINVAL, "a conversation is not removed");

	/* Read again: the changes are there, no message lost. */
	reopen();
	alice = row_named("Alice B");
	check(strcmp(row(alice)->number, "090-5555-6666") == 0, "the change survives reading again");
	check(row(alice)->item_count == 2U, "the contact keeps its messages");
	check(same_messages(&before), "reading again changed no message");
	ph_store_close();
}

/* A contact removed: its messages stay as the number's conversation. */
static void
check_remove(
	void)
{
	static struct messages before;
	char vcard[TEXT_ROOM];
	char id[64];
	long alice;
	long at;
	size_t count;

	/* A contact with two messages. */
	start("remove");
	check(ph_store_add_contact("Alice", "090-1111-2222", &alice) == 0, "a contact is added");
	add_text(alice, 1000, "one");
	add_text(alice, 2000, "two");
	read_messages(&before);
	(void)snprintf(id, sizeof(id), "%s", row(alice)->id);

	/* Removed: the row is the number's conversation. */
	check(ph_store_remove_contact(alice) == 0, "the contact is removed");
	check(row(alice)->conversation == 1, "the row is a conversation");
	check(strcmp(row(alice)->id, "n819011112222") == 0, "its ID is the number's folder");
	check(strcmp(row(alice)->name, "090-1111-2222") == 0, "it is named by the number");
	check(row(alice)->item_count == 2U && files_there(alice), "its messages are there");
	read_vcard(id, vcard, sizeof(vcard));
	check(vcard[0] == '\0', "the contact's file is gone");
	check(same_messages(&before), "removing changed no message");
	reopen();
	check(rows() == 1U, "one conversation after reading again");
	check(row(0)->conversation == 1 && row(0)->item_count == 2U, "the conversation keeps both messages");
	check(same_messages(&before), "reading again changed no message");

	/* A contact without a message goes from the list. */
	check(ph_store_add_contact("Empty", "080-0000-1111", &at) == 0, "a contact without messages");
	count = rows();
	check(ph_store_remove_contact(at) == 0, "it is removed");
	check(rows() == count - 1U && row_named("Empty") < 0 && row_named("080-0000-1111") < 0, "its row goes away");
	reopen();
	check(rows() == 1U, "it stays away after reading again");
	ph_store_close();
}

/* A conversation made a contact, then its number changed. */
static void
check_from_conversation(
	void)
{
	static struct messages before;
	long at;
	long dave;

	/* A conversation with two messages, then a contact of the same number. */
	start("conversation");
	at = ph_store_conversation("070-1234-5678", NULL, 1);
	check(at >= 0, "a number's conversation");
	add_text(at, 1000, "one");
	add_text(at, 2000, "two");
	check(ph_store_add_contact("Dave", "070-1234-5678", &dave) == 0 && dave == at, "the conversation becomes the contact");
	add_text(dave, 3000, "three");
	read_messages(&before);

	/* The number changes: the messages come along. */
	check(ph_store_change_contact(dave, "Dave", "070-9999-0000") == 0, "the number changes");
	check(files_there(dave) && row(dave)->item_count == 3U, "the messages are there");
	check(same_messages(&before), "no message changed");

	/* The old number's folder, now empty, makes no row. */
	reopen();
	check(rows() == 1U, "only the contact after reading again");
	check(row(row_named("Dave"))->item_count == 3U, "it keeps every message");
	check(same_messages(&before), "reading again changed no message");
	ph_store_close();
}

/* A file of the same name already in the folder stays; the moved one is renamed. */
static void
check_same_name(
	void)
{
	static struct messages before;
	char path[PATH_ROOM * 2];
	char name[256];
	char text[TEXT_ROOM];
	char id[64];
	const char *base;
	long at;
	long erin;

	/* A conversation's message, then the contact, then a file of the same name in the contact's folder. */
	start("samename");
	at = ph_store_conversation("070-2222-3333", NULL, 1);
	add_text(at, 1000, "moved");
	check(ph_store_add_contact("Erin", "070-2222-3333", &erin) == 0, "a contact");
	base = strrchr(row(erin)->items[0].path, '/') + 1;
	(void)snprintf(name, sizeof(name), "%.*s", (int)(strlen(base) - 4U), base);
	(void)snprintf(id, sizeof(id), "%s", row(erin)->id);
	(void)snprintf(path, sizeof(path), "%s/messages/%s/%s.txt", root, id, name);
	write_file(path, "Kind: text\nChannel: sms\nDirection: in\nDate: 1000\nState: read\n\nalready here\n");
	reopen();
	erin = row_named("Erin");
	read_messages(&before);
	check(before.count == 2U && row(erin)->item_count == 2U, "two files of one name");

	/* Removing moves both into the number's folder without overwriting. */
	check(ph_store_remove_contact(erin) == 0, "removed");
	check(same_messages(&before), "both messages kept as they were");
	(void)snprintf(path, sizeof(path), "%s/messages/n817022223333/%s-1.txt", root, name);
	read_file(path, text, sizeof(text));
	check(text[0] != '\0', "the second file took the name with -1");
	reopen();
	check(rows() == 1U && row(0)->item_count == 2U, "both are read in the conversation");
	ph_store_close();
}

/* Folders that cannot be written: nothing lost, nothing half done. */
static void
check_failures(
	void)
{
	static struct messages before;
	char path[PATH_ROOM * 2];
	char contacts[PATH_ROOM * 2];
	char second[PATH_ROOM];
	char vcard[TEXT_ROOM];
	char old[TEXT_ROOM];
	char first_path[PATH_ROOM];
	char id[64];
	long frank;

	/* Root writes through any permission, so these cannot be made to fail. */
	if (geteuid() == 0) {
		printf("phone-store: the unwritable cases are skipped for root\n");
		return;
	}

	/* A contact with a message of its own. */
	start("failures");
	check(ph_store_add_contact("Frank", "090-4444-5555", &frank) == 0, "a contact");
	add_text(frank, 1000, "mine");
	(void)snprintf(id, sizeof(id), "%s", row(frank)->id);
	(void)snprintf(contacts, sizeof(contacts), "%s/contacts", root);
	read_vcard(id, old, sizeof(old));
	read_messages(&before);

	/* The contact's file cannot be written: the change fails, nothing changed. */
	(void)chmod(contacts, 0500);
	check(ph_store_change_contact(frank, "Frank Z", "090-4444-5555") != 0, "an unwritable change fails");
	check(strcmp(row(frank)->name, "Frank") == 0, "the row keeps its name");

	/* Removing: the file cannot be unlinked, the messages go back. */
	(void)snprintf(first_path, sizeof(first_path), "%s", row(frank)->items[0].path);
	check(ph_store_remove_contact(frank) != 0, "an unwritable removal fails");
	check(row(frank)->conversation == 0 && strcmp(row(frank)->items[0].path, first_path) == 0, "the contact stays with its message where it was");
	check(files_there(frank), "the message file is where it was");
	(void)chmod(contacts, 0700);
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, old) == 0, "the contact's file is unchanged");
	check(same_messages(&before), "no message lost");

	/*
	 * A second folder of the same number that cannot give up its file: the
	 * file moved before it goes back.  "a3039..." is the words 09044445555.
	 */
	(void)snprintf(second, sizeof(second), "%s/messages/a3039303434343435353535", root);
	check(mkdir(second, 0700) == 0, "a second folder");
	(void)snprintf(path, sizeof(path), "%s/5000-9-in.txt", second);
	write_file(path, "Kind: text\nChannel: sms\nDirection: in\nDate: 5000\nState: read\n\nsecond\n");
	reopen();
	frank = row_named("Frank");
	check(row(frank)->item_count == 2U, "both folders are the contact's");
	read_messages(&before);
	(void)snprintf(first_path, sizeof(first_path), "%s", row(frank)->items[0].path);
	(void)chmod(second, 0500);
	check(ph_store_remove_contact(frank) != 0, "a move that fails fails the removal");
	check(strcmp(row(frank)->items[0].path, first_path) == 0 && files_there(frank), "the file moved first is back");
	(void)chmod(second, 0700);
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, old) == 0, "the contact's file is still there");
	check(same_messages(&before), "no message lost");
	reopen();
	frank = row_named("Frank");
	check(row(frank)->item_count == 2U, "the contact reads both after the failure");
	ph_store_close();
}

/* A contact's file brought from elsewhere keeps its other lines, and a contact without a folder can change its number. */
static void
check_other_lines(
	void)
{
	static struct messages before;
	static const char *const old =
	    "BEGIN:VCARD\r\nVERSION:3.0\r\nN:Grace;;;;\r\nFN:Gra\r\n ce\r\n"
	    "TEL;TYPE=cell:090-1111-0000\r\nEMAIL:g@example.org\r\nNOTE:long\r\n  note\r\n"
	    "TEL;TYPE=home:03-1111-0000\r\n  \r\nORG:Example\r\nEND:VCARD\r\n";
	static const char *const changed =
	    "BEGIN:VCARD\r\nVERSION:3.0\r\nN:Grace;;;;\r\nFN:Grace H\r\n"
	    "TEL;TYPE=cell:090-1111-0000\r\nEMAIL:g@example.org\r\nNOTE:long\r\n  note\r\n"
	    "TEL;TYPE=home:03-2222-0000\r\nORG:Example\r\nEND:VCARD\r\n";
	char path[PATH_ROOM * 2];
	char vcard[TEXT_ROOM];
	long grace;

	/* The file, written by hand with no folder of messages; a message of its number in the number's folder. */
	start("lines");
	(void)snprintf(path, sizeof(path), "%s/contacts/c100-1.vcf", root);
	write_file(path, old);
	(void)snprintf(path, sizeof(path), "%s/messages/n81311110000", root);
	check(mkdir(path, 0700) == 0, "the number's folder");
	(void)snprintf(path, sizeof(path), "%s/messages/n81311110000/1000-1-in.txt", root);
	write_file(path, "Kind: text\nChannel: sms\nDirection: in\nDate: 1000\nState: read\n\nhello\n");
	reopen();
	grace = row_named("Gra");
	check(strcmp(row(grace)->number, "03-1111-0000") == 0, "the last TEL is the number shown");
	check(row(grace)->item_count == 1U, "the number's message is the contact's");
	read_messages(&before);

	/* The change replaces the name and the shown number only. */
	check(ph_store_change_contact(grace, "Grace H", "03-2222-0000") == 0, "a contact without a folder changes its number");
	read_vcard("c100-1", vcard, sizeof(vcard));
	check(strcmp(vcard, changed) == 0, "the other lines stay");
	check(files_there(grace) && same_messages(&before), "the message is kept");
	reopen();
	grace = row_named("Grace H");
	check(strcmp(row(grace)->number, "03-2222-0000") == 0 && row(grace)->item_count == 1U, "the change is read again");
	check(rows() == 1U, "no row left for the old number");
	ph_store_close();
}

/* A contact's file that cannot be read, or is not a card, is not written over. */
static void
check_unkept(
	void)
{
	static struct messages before;
	static const char with_nul[] = "BEGIN:VCARD\r\nFN:Heidi\r\nTEL:090-1212-0000\r\nNOTE:a\0b\r\nEND:VCARD\r\n";
	static const char no_end[] = "BEGIN:VCARD\r\nFN:Heidi\r\nTEL:090-1212-0000\r\nEMAIL:h@example.org\r\n";
	char path[PATH_ROOM * 2];
	char vcard[TEXT_ROOM];
	char first_path[PATH_ROOM];
	char id[64];
	FILE *file;
	size_t length;
	long heidi;

	/* A contact with a message in its number's folder, so that a number change would move it. */
	start("unkept");
	heidi = ph_store_conversation("090-1212-0000", NULL, 1);
	add_text(heidi, 1000, "kept");
	check(ph_store_add_contact("Heidi", "090-1212-0000", &heidi) == 0, "a contact");
	(void)snprintf(id, sizeof(id), "%s", row(heidi)->id);
	(void)snprintf(path, sizeof(path), "%s/contacts/%s.vcf", root, id);
	(void)snprintf(first_path, sizeof(first_path), "%s", row(heidi)->items[0].path);
	read_messages(&before);

	/* A file with a NUL byte. */
	file = fopen(path, "wb");
	check(file != NULL, "the file opens");
	if (file == NULL)
		return;
	(void)fwrite(with_nul, 1U, sizeof(with_nul) - 1U, file);
	(void)fclose(file);
	check(ph_store_change_contact(heidi, "Heidi H", "090-3434-0000") == EILSEQ, "a NUL byte refuses the change");
	file = fopen(path, "rb");
	length = 0U;
	if (file != NULL) {
		length = fread(vcard, 1U, sizeof(vcard), file);
		(void)fclose(file);
	}
	check(length == sizeof(with_nul) - 1U && memcmp(vcard, with_nul, length) == 0, "the file with a NUL is byte for byte the same");
	check(strcmp(row(heidi)->items[0].path, first_path) == 0 && strcmp(row(heidi)->name, "Heidi") == 0, "nothing moved, nothing changed");

	/* A card without its end. */
	write_file(path, no_end);
	check(ph_store_change_contact(heidi, "Heidi H", "090-3434-0000") == EILSEQ, "a broken card refuses the change");
	read_vcard(id, vcard, sizeof(vcard));
	check(strcmp(vcard, no_end) == 0, "the broken card is the same");

	/* A file without permission to read it (root reads it anyway). */
	write_file(path, no_end);
	if (geteuid() != 0) {
		(void)chmod(path, 0000);
		check(ph_store_change_contact(heidi, "Heidi H", "090-3434-0000") == EACCES, "an unreadable file refuses the change");
		(void)chmod(path, 0600);
		read_vcard(id, vcard, sizeof(vcard));
		check(strcmp(vcard, no_end) == 0, "the unreadable file is the same");
	}
	check(strcmp(row(heidi)->items[0].path, first_path) == 0 && same_messages(&before), "no message moved or changed");
	ph_store_close();
}

/* The latest first, the chosen row followed. */
static void
check_order(
	void)
{
	long first;
	long second;
	long selected;

	start("order");
	check(ph_store_add_contact("Ivan", "090-1000-0001", &first) == 0, "a contact");
	add_text(first, 1000, "old");
	check(ph_store_add_contact("Judy", "090-1000-0002", &second) == 0, "another");
	add_text(second, 2000, "newer");
	selected = 0;
	ph_store_sort(&selected);
	check(row_named("Judy") == 0 && selected == 1, "the latest first, the chosen one followed");
	add_text(row_named("Ivan"), 3000, "newest");
	ph_store_sort(&selected);
	check(row_named("Ivan") == 0 && selected == 0, "a new message moves its row first, the choice with it");
	selected = -1;
	ph_store_sort(&selected);
	check(selected == -1, "no choice stays none");
	ph_store_close();
}

/* The days' words over the end of a year, in a leap year and over days of 23 and 25 hours. */
static void
check_days(
	void)
{
	const struct ph_item *item;
	long contact;
	size_t at;
	int differs;

	/* One message after another, each in its zone. */
	for (at = 0; at < sizeof(day_cases) / sizeof(day_cases[0]); at++) {
		(void)setenv("TZ", day_cases[at].zone, 1);
		tzset();
		start("days");
		check(ph_store_add_contact("Ken", "090-1000-0004", &contact) == 0, "a contact");
		add_text(contact, day_cases[at].when, "hello");
		(void)ph_store_redate(day_cases[at].now);
		item = &row(contact)->items[0];
		differs = strcmp(item->day, day_cases[at].words);
		if (differs != 0)
			printf("  \"%s\", not \"%s\"\n", item->day, day_cases[at].words);
		check(differs == 0, day_cases[at].what);
		ph_store_close();
	}

	/* The zone of the other cases. */
	(void)unsetenv("TZ");
	tzset();
}

/* The days' words follow the day and the zone while the store stays open. */
static void
check_redate(
	void)
{
	const struct ph_item *item;
	time_t now;
	long contact;
	int made;

	/* Noon of a day in the middle of a year, in a zone without summer time. */
	(void)setenv("TZ", "JST-9", 1);
	tzset();
	now = 1781578800;
	start("redate");
	check(ph_store_add_contact("Ken", "090-1000-0003", &contact) == 0, "a contact");
	add_text(contact, now - 3600, "lunch");

	/* The day of the message, a second time, and the day after. */
	made = ph_store_redate(now);
	item = &row(contact)->items[0];
	check(made == 1 && strcmp(item->day, "Today") == 0 && strcmp(item->time, "11:00") == 0, "the day's message is of today");
	made = ph_store_redate(now + 60);
	check(made == 0, "the same day makes nothing again");
	made = ph_store_redate(now + 43199);
	check(made == 0, "the last second of the day makes nothing again");
	made = ph_store_redate(now + 43200);
	check(made == 1 && strcmp(item->day, "Yesterday") == 0, "after midnight it is of yesterday");
	made = ph_store_redate(now + 43200 + 86400);
	check(made == 1 && strcmp(item->day, "Tue, 16 Jun") == 0, "a day later it has its date");

	/* Another zone on the same day. */
	(void)setenv("TZ", "UTC0", 1);
	tzset();
	made = ph_store_redate(now + 43200 + 86400 + 36000);
	check(made == 1 && strcmp(item->time, "02:00") == 0, "another zone gives the time there");
	made = ph_store_redate(now + 43200 + 86400 + 36000);
	check(made == 0, "the same zone makes nothing again");
	ph_store_close();
	(void)unsetenv("TZ");
	tzset();
}

/* Runs every case. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}
	stores = argv[1];
	ph_store_set_country("81");

	check_change();
	check_remove();
	check_from_conversation();
	check_same_name();
	check_failures();
	check_other_lines();
	check_unkept();
	check_order();
	check_days();
	check_redate();

	printf("phone-store: %d checks\n", checks);
	if (failures != 0) {
		printf("phone-store: FAIL (%d)\n", failures);
		return 1;
	}
	printf("phone-store: PASS\n");
	return 0;
}
