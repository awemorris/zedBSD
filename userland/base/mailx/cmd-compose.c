/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that compose messages, and the hooks Receive
 * Mode gives to composing.
 *
 * The commands are mail, which writes a new message, and reply and followup,
 * which write a message answering messages of the mailbox.  The hooks let the
 * command escapes of the message being typed insert messages of the mailbox
 * and run mail commands (XCU mailx, Command Escapes).
 */

#include "userland/base/mailx/mailx.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int is_reply_capital(const char *name);
static int compose_reply(const char *arguments, const char *name, int followup);
static int add_header_addresses(size_t index, const char *field, struct mx_list *out);
static void add_sender(size_t index, struct mx_list *out);
static int has_text(const char *text);
static void clean_recipients(struct mx_list *list, const struct mx_list *exclude, int drop_me);
static int is_same_address(const char *first, const char *second);
static char *reply_subject(size_t index);
static char *record_for_login(const char *login);
static int finish_draft(struct mx_draft *draft, const char *author);
static int insert_hook(struct mx_draft *draft, const char *msglist, int indent, int all_fields);
static int command_hook(const char *line);

/*
 * The hooks composing uses for the escapes that need a mailbox.
 *
 * Receive Mode sets them as the hooks of the mode in use, so that the escapes
 * that insert messages and run mail commands work while a message is typed.
 */
const struct mx_receive_hooks mx_compose_hooks = {
	insert_hook,
	command_hook
};

/*
 * Writes a new message to the addresses given.
 *
 * The message is typed from standard input and sent as in Send Mode.
 */
int
mx_cmd_mail(
	const char *arguments,
	const char *name)
{
	struct mx_draft draft;
	int status;
	int has_address;

	/* A message needs at least one address. */
	has_address = has_text(arguments);
	if (!has_address) {
		fprintf(stderr, "mailx: %s: no recipients given\n", name);
		return 1;
	}

	/* Makes the draft, with the addresses of the command as its recipients. */
	memset(&draft, 0, sizeof(draft));
	mx_buf_reset(&draft.body);
	mx_address_parse(arguments, &draft.to);

	/* Takes in the message and sends it. */
	status = finish_draft(&draft, NULL);
	mx_draft_free(&draft);

	/* Reports whether the message was sent. */
	return status;
}

/*
 * Writes a reply to a message or to a list of messages.
 *
 * The lowercase forms answer one message and the capital forms answer a list
 * of messages; the variable flipr swaps them.
 */
int
mx_cmd_reply(
	const char *arguments,
	const char *name)
{
	int status;

	/* Answers the messages, and records the answer as the variable record says. */
	status = compose_reply(arguments, name, 0);

	/* Reports whether the reply was sent. */
	return status;
}

/*
 * Writes a reply that is recorded in a file named after the author.
 *
 * The forms are the same as those of reply; the variable record is not used.
 */
int
mx_cmd_followup(
	const char *arguments,
	const char *name)
{
	int status;

	/* Answers the messages, and records the answer under the name of the author. */
	status = compose_reply(arguments, name, 1);

	/* Reports whether the reply was sent. */
	return status;
}

/* Tells whether the form of a reply command is the one that takes a list of messages. */
static int
is_reply_capital(
	const char *name)
{
	int capital;
	int flipped;

	/* The capital letter is what makes the typed form a list form. */
	capital = (name[0] >= 'A' && name[0] <= 'Z');

	/* With flipr set the meanings of the forms are exchanged. */
	flipped = (mx_var_get("flipr") != NULL);
	if (flipped)
		capital = !capital;

	/* Reports which form to act as. */
	return capital;
}

/* Runs reply and followup; gives 0 if the message was sent, or 1. */
static int
compose_reply(
	const char *arguments,
	const char *name,
	int followup)
{
	struct mx_draft draft;
	size_t *list;
	size_t count;
	size_t index;
	char *author;
	char *author_login;
	int capital;
	int status;
	int flags;
	int metoo;

	/* Needs a mailbox with something to answer. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Takes one message for the lowercase form and a list for the capital form. */
	capital = is_reply_capital(name);
	flags = 0;
	if (!capital)
		flags = MX_LIST_SINGLE;

	/* Reads the list. */
	status = mx_msglist(arguments, flags, &list, &count, NULL);
	if (status != 0)
		return 1;

	/* A list with nothing in it has nothing to answer. */
	if (count == 0) {
		fprintf(stderr, "mailx: %s: no applicable messages\n", name);
		free(list);
		return 1;
	}

	/* Makes the draft, and takes the recipients from the header of each message. */
	memset(&draft, 0, sizeof(draft));
	mx_buf_reset(&draft.body);
	for (index = 0;
	     index < count;
	     index++) {
		/* The sender, or the address the message asks to be answered at. */
		add_sender(list[index], &draft.to);

		/* The capital form answers the sender only. */
		if (capital)
			continue;

		/* The lowercase form answers everyone the message was written to or copied to. */
		add_header_addresses(list[index], "To", &draft.to);
		add_header_addresses(list[index], "Cc", &draft.cc);
	}

	/* Takes the user out of the recipients, unless metoo is set, and removes the repeats. */
	metoo = (mx_var_get("metoo") != NULL);
	clean_recipients(&draft.to, NULL, !metoo);
	clean_recipients(&draft.cc, &draft.to, !metoo);

	/* Makes the subject from the first message. */
	draft.subject = reply_subject(list[0]);

	/* Counts the messages as read, and makes the last the current one. */
	for (index = 0;
	     index < count;
	     index++)
		mx_box_mark_read(list[index]);
	mx_box_set_current(list[count - 1]);
	mx_box.current_shown = 1;

	/* A followup is recorded under the name of the author of the first message. */
	author = NULL;
	author_login = NULL;
	if (followup) {
		author = mx_box_author(list[0]);
		author_login = mx_address_login(author);
	}

	/* The list is not needed any more. */
	free(list);

	/* Takes in the message and sends it. */
	status = finish_draft(&draft, author_login);
	mx_draft_free(&draft);

	/* Gives back the names of the author. */
	free(author);
	free(author_login);

	/* Reports whether the reply was sent. */
	return status;
}

/* Adds the addresses of a header field of a message to a list; gives 1 if there were any, or 0. */
static int
add_header_addresses(
	size_t index,
	const char *field,
	struct mx_list *out)
{
	struct mx_buf value;
	int status;
	int added;
	int filled;

	/* Reads the field, which a message may not have. */
	value.data = NULL;
	value.length = 0;
	value.capacity = 0;
	mx_buf_reset(&value);
	status = mx_box_header(index, field, &value);

	/* Tells whether the field has something in it. */
	added = 0;
	filled = 0;
	if (status == 1)
		filled = has_text(value.data);

	/* Takes the addresses of a field that has something in it. */
	if (filled) {
		mx_address_parse(value.data, out);
		added = 1;
	}

	/* Gives back the text of the field. */
	mx_buf_free(&value);

	/* Reports whether there were addresses. */
	return added;
}

/* Adds to a list the address a message is answered at: Reply-To, else From, else the name on the first line. */
static void
add_sender(
	size_t index,
	struct mx_list *out)
{
	char *author;
	int added;

	/* The Reply-To field is where the sender asks for the answer. */
	added = add_header_addresses(index, "Reply-To", out);
	if (added)
		return;

	/* Otherwise the From field is. */
	added = add_header_addresses(index, "From", out);
	if (added)
		return;

	/* A message with neither has the name on its first line. */
	author = mx_box_author(index);
	if (author[0] != '\0')
		mx_list_add(out, author);

	/* Gives back the name. */
	free(author);
}

/* Tells whether a text has a character that is not a blank. */
static int
has_text(
	const char *text)
{
	size_t index;

	/* Looks for a character that is not a blank. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] != ' ' && text[index] != '\t' && text[index] != '\n' && text[index] != '\r')
			return 1;
	}

	/* There is none. */
	return 0;
}

/*
 * Leaves in a list each address once.
 *
 * Addresses that are in the exclude list are left out, as are the user's own
 * addresses when drop_me is set.  The order of the rest is kept.
 */
static void
clean_recipients(
	struct mx_list *list,
	const struct mx_list *exclude,
	int drop_me)
{
	struct mx_list kept;
	size_t index;
	size_t other;
	int skip;
	int same;
	int is_me;

	/* Starts with nothing kept. */
	kept.item = NULL;
	kept.count = 0;
	kept.capacity = 0;

	/* Looks at each address in turn. */
	for (index = 0;
	     index < list->count;
	     index++) {
		skip = 0;

		/* The user is taken out of the recipients unless metoo is set. */
		is_me = 0;
		if (drop_me)
			is_me = mx_is_me(list->item[index]);

		/* Leaves the user out. */
		if (is_me)
			skip = 1;

		/* An address already kept is a repeat. */
		for (other = 0;
		     other < kept.count && !skip;
		     other++) {
			same = is_same_address(kept.item[other], list->item[index]);
			if (same)
				skip = 1;
		}

		/* An address of the other list is not named twice. */
		for (other = 0;
		     exclude != NULL && other < exclude->count && !skip;
		     other++) {
			same = is_same_address(exclude->item[other], list->item[index]);
			if (same)
				skip = 1;
		}

		/* Keeps the address that stays. */
		if (!skip)
			mx_list_add(&kept, list->item[index]);
	}

	/* Replaces the list by what was kept. */
	mx_list_free(list);
	*list = kept;
}

/* Tells whether two addresses name the same recipient: the same login name for local ones, else the same address. */
static int
is_same_address(
	const char *first,
	const char *second)
{
	char first_login[MX_LOGIN_MAX + 1];
	char second_login[MX_LOGIN_MAX + 1];
	char *first_bare;
	char *second_bare;
	int first_on_host;
	int second_on_host;
	int same;

	/* Two addresses on this machine are the same when their login names are. */
	first_on_host = mx_address_local(first, first_login);
	second_on_host = mx_address_local(second, second_login);
	if (first_on_host == 0 && second_on_host == 0) {
		same = (strcmp(first_login, second_login) == 0);
		return same;
	}

	/* Other addresses are the same when what is written is, whatever the case. */
	first_bare = mx_address_bare(first);
	second_bare = mx_address_bare(second);
	same = (mx_casecmp(first_bare, second_bare) == 0);
	free(first_bare);
	free(second_bare);

	/* Reports whether they are the same. */
	return same;
}

/* Makes the subject of a reply from the subject of a message; the caller frees it, and NULL means none. */
static char *
reply_subject(
	size_t index)
{
	struct mx_buf value;
	char *subject;
	size_t length;
	int status;
	int same;
	int filled;

	/* Reads the subject, which a message may not have. */
	value.data = NULL;
	value.length = 0;
	value.capacity = 0;
	mx_buf_reset(&value);
	status = mx_box_header(index, "Subject", &value);
	filled = 0;
	if (status == 1)
		filled = has_text(value.data);

	/* A message with no subject gives none. */
	if (!filled) {
		mx_buf_free(&value);
		return NULL;
	}

	/* A subject that already begins with the mark is used as it is. */
	same = mx_casencmp(value.data, "Re: ", 4);
	if (same == 0) {
		subject = mx_strdup(value.data);
		mx_buf_free(&value);
		return subject;
	}

	/* Otherwise puts the mark before the subject. */
	length = value.length + 5;
	subject = mx_alloc(length);
	snprintf(subject, length, "Re: %s", value.data);
	mx_buf_free(&value);

	/* Succeeded: the caller owns the subject. */
	return subject;
}

/*
 * Makes the name of the file a message is recorded in for a login name.
 *
 * The login name may come from a message that was received, so a name that
 * could lead outside the folder is refused.  The caller frees the name; NULL
 * means the message is not recorded.
 */
static char *
record_for_login(
	const char *login)
{
	char *path;
	int has_slash;

	/* Refuses a name that is empty or leads elsewhere than a plain file name. */
	has_slash = (strchr(login, '/') != NULL);
	if (login[0] == '\0' || login[0] == '.' || has_slash) {
		fprintf(stderr, "mailx: %s: not recorded: not a plain file name\n", login);
		return NULL;
	}

	/* Puts the name in the folder, if outfolder asks for it. */
	path = mx_record_path(login);

	/* Succeeded: the caller owns the name. */
	return path;
}

/*
 * Takes in a draft and sends it; gives 0 if it was sent or dropped, or 1.
 *
 * The author is the login name of the author of a followup, which the message
 * is recorded under in place of the variable record; it is NULL for the other
 * commands.
 */
static int
finish_draft(
	struct mx_draft *draft,
	const char *author)
{
	enum mx_collect_result how;
	char *login;
	char *record;
	int per_recipient;
	int status;

	/* Takes in the message from standard input. */
	how = mx_collect(draft, stdin);

	/* Saves a message that was interrupted, and gives it up. */
	if (how == MX_COLLECT_ABORT_SAVE) {
		mx_dead_save(draft);
		return 1;
	}

	/* Gives up a message that was dropped. */
	if (how == MX_COLLECT_ABORT)
		return 1;

	/* A followup is recorded under the name of the author. */
	record = NULL;
	if (author != NULL) {
		record = record_for_login(author);
	} else {
		/* Otherwise by the variable record, or under the name of the first recipient with -F. */
		per_recipient = (mx_var_get(".F") != NULL);
		if (per_recipient && draft->to.count > 0) {
			login = mx_address_login(draft->to.item[0]);
			record = record_for_login(login);
			free(login);
		} else if (!per_recipient) {
			record = mx_record_path(NULL);
		}
	}

	/* Sends the message. */
	status = mx_draft_send(draft, record);
	free(record);

	/* Reports whether the message was sent. */
	if (status != 0)
		return 1;

	/* Succeeded: the message was sent. */
	return 0;
}

/* Inserts messages of the mailbox into the body of a draft; gives 0 or -1 after a diagnostic. */
static int
insert_hook(
	struct mx_draft *draft,
	const char *msglist,
	int indent,
	int all_fields)
{
	size_t *list;
	size_t count;
	size_t index;
	size_t got;
	FILE *stream;
	char *path;
	char block[4096];
	const char *prefix;
	int how;
	int status;

	/* Needs a mailbox with messages in it. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return -1;
	}

	/* Reads the list of messages; none given is the current message. */
	status = mx_msglist(msglist, 0, &list, &count, NULL);
	if (status != 0)
		return -1;

	/* Works out how the messages are written: with every header field or the usual ones. */
	how = MX_OUT_NOLABEL;
	if (all_fields)
		how |= MX_OUT_ALL;

	/* The prefix is put before each line when the messages are indented. */
	prefix = NULL;
	if (indent)
		prefix = mx_var_get("indentprefix");

	/* Writes the messages to a file that is not kept. */
	stream = mx_tempfile(&path);
	if (stream == NULL) {
		free(list);
		return -1;
	}

	/* Removes the name of the file, which is read through the stream. */
	unlink(path);
	free(path);

	/* Writes each message, which counts as read. */
	status = 0;
	for (index = 0;
	     index < count && status == 0;
	     index++) {
		status = mx_message_write(stream, list[index], how, prefix);
		mx_box_mark_read(list[index]);
	}

	/* The list is not needed any more. */
	free(list);
	if (status != 0) {
		fclose(stream);
		return -1;
	}

	/* Adds what was written to the body. */
	fflush(stream);
	rewind(stream);
	got = fread(block, 1, sizeof(block), stream);
	while (got > 0) {
		mx_buf_add(&draft->body, block, got);
		got = fread(block, 1, sizeof(block), stream);
	}

	/* Closes the file, which goes away with it. */
	fclose(stream);

	/* Succeeded: the messages are in the body. */
	return 0;
}

/* Runs a mail command typed in the message being composed; gives what the command gives. */
static int
command_hook(
	const char *line)
{
	int status;

	/* The line is a command as it would be typed at the prompt. */
	status = mx_command_line(line, 0);

	/* Reports what the command gave. */
	return status;
}
