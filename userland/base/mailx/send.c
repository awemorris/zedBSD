/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sending a message with the mailx utility.
 *
 * A message is made from a draft: the recipients are written out from their
 * aliases, each must be an address on this machine, the header fields are
 * written in front of the body, and the whole is handed to the delivery
 * helper, which is the only program that writes the system mailboxes.  A
 * message that could not be sent is kept in the dead letter file when the
 * variables allow it, and a message that was sent is added to the record file
 * when there is one.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void sanitize(char *text);
static void append_header(struct mx_buf *out, const char *name, const char *value);
static void append_list_header(struct mx_buf *out, const char *name, const struct mx_list *list);
static void mbox_format(struct mx_buf *out, const char *sender, time_t when, const char *message, size_t length);
static int deliver_message(const struct mx_list *logins, const char *message, size_t length);
static int write_all(int descriptor, const char *data, size_t length);
static char *folder_directory(void);
static void write_draft_text(FILE *stream, const struct mx_draft *draft);

/*
 * Releases a draft and everything it holds.
 */
void
mx_draft_free(
	struct mx_draft *draft)
{
	/* Gives back the subject, the lists and the body. */
	free(draft->subject);
	draft->subject = NULL;
	mx_list_free(&draft->to);
	mx_list_free(&draft->cc);
	mx_list_free(&draft->bcc);
	mx_buf_free(&draft->body);
}

/*
 * Runs Send Mode.
 *
 * The addresses on the command line are the recipients, and standard input is
 * the message.  A message with no body is dropped when discard_empty is set.
 * Gives the exit status: 0 if the message was sent or dropped on purpose, and
 * 1 if it was not sent.
 */
int
mx_send_main(
	const char *subject,
	int discard_empty,
	int argc,
	char **argv)
{
	struct mx_draft draft;
	enum mx_collect_result how;
	char *login;
	char *record;
	size_t index;
	int status;
	int per_recipient;

	/* Makes the draft with the recipients from the command line and the subject. */
	memset(&draft, 0, sizeof(draft));
	mx_buf_reset(&draft.body);
	for (index = 0;
	     index < (size_t)argc;
	     index++)
		mx_address_parse(argv[index], &draft.to);

	/* Takes the subject from the command line. */
	if (subject != NULL)
		draft.subject = mx_strdup(subject);

	/* Takes in the message from standard input. */
	how = mx_collect(&draft, stdin);

	/* Saves a message that was interrupted, and gives it up. */
	if (how == MX_COLLECT_ABORT_SAVE) {
		mx_dead_save(&draft);
		mx_draft_free(&draft);
		return 1;
	}

	/* Gives up a message that was dropped. */
	if (how == MX_COLLECT_ABORT) {
		mx_draft_free(&draft);
		return 1;
	}

	/* Drops a message with no body when asked to. */
	if (discard_empty && draft.body.length == 0) {
		mx_draft_free(&draft);
		return 0;
	}

	/* Finds the file to record the message in: named after the first recipient, or the one the variable gives. */
	per_recipient = (mx_var_get(".F") != NULL);
	record = NULL;
	if (per_recipient && draft.to.count > 0) {
		login = mx_address_login(draft.to.item[0]);
		record = mx_record_path(login);
		free(login);
	} else if (!per_recipient) {
		record = mx_record_path(NULL);
	}

	/* Sends the message. */
	status = mx_draft_send(&draft, record);
	free(record);
	mx_draft_free(&draft);

	/* Reports a message that was not sent. */
	if (status != 0)
		return 1;

	/* Succeeded: the message was sent. */
	return 0;
}

/*
 * Sends a draft, and records it.
 *
 * The recipients are taken from their aliases.  If there are none, or any is
 * not on this machine, nothing is sent and the draft is saved in the dead
 * letter file.  The same happens when the delivery helper fails.  With the
 * debug variable set nothing is sent; the message is written instead.  A
 * message that was sent is added to the record file when one is named.  Gives
 * 0 if the message was sent or written, and 1 if it was not sent.
 */
int
mx_draft_send(
	struct mx_draft *draft,
	const char *record)
{
	struct mx_list to;
	struct mx_list cc;
	struct mx_list bcc;
	struct mx_list logins;
	struct mx_buf message;
	char login[MX_LOGIN_MAX + 1];
	struct mx_list *lists[3];
	char date[48];
	time_t now;
	size_t list_index;
	size_t index;
	int status;
	int remote;
	int position;
	int result;
	int debug;

	/* Starts with empty lists. */
	memset(&to, 0, sizeof(to));
	memset(&cc, 0, sizeof(cc));
	memset(&bcc, 0, sizeof(bcc));
	memset(&logins, 0, sizeof(logins));

	/* Takes the aliases out of the recipients. */
	mx_alias_expand(&draft->to, &to);
	mx_alias_expand(&draft->cc, &cc);
	mx_alias_expand(&draft->bcc, &bcc);
	lists[0] = &to;
	lists[1] = &cc;
	lists[2] = &bcc;
	result = 1;

	/* Refuses a message with no recipients. */
	if (to.count + cc.count + bcc.count == 0) {
		fprintf(stderr, "mailx: no recipients\n");
		mx_dead_save(draft);
		mx_list_free(&to);
		mx_list_free(&cc);
		mx_list_free(&bcc);
		return 1;
	}

	/* Finds the login name of each recipient, and refuses every address that is not on this machine. */
	remote = 0;
	for (list_index = 0;
	     list_index < 3;
	     list_index++) {
		for (index = 0;
		     index < lists[list_index]->count;
		     index++) {
			status = mx_address_local(lists[list_index]->item[index], login);
			if (status != 0) {
				fprintf(stderr, "mailx: %s: remote delivery is not supported\n", lists[list_index]->item[index]);
				remote = 1;
				continue;
			}

			/* Keeps the login name once, however often it is named. */
			position = mx_list_find(&logins, login, 0);
			if (position < 0)
				mx_list_add(&logins, login);
		}
	}

	/* Sends nothing when any recipient is not on this machine. */
	if (remote) {
		mx_dead_save(draft);
		mx_list_free(&to);
		mx_list_free(&cc);
		mx_list_free(&bcc);
		mx_list_free(&logins);
		return 1;
	}

	/* Writes the header fields of the message. */
	message.data = NULL;
	message.length = 0;
	message.capacity = 0;
	mx_buf_reset(&message);
	now = time(NULL);
	mx_date_rfc5322(now, date);
	append_header(&message, "Date", date);
	append_header(&message, "From", mx_login());
	append_list_header(&message, "To", &to);
	append_list_header(&message, "Cc", &cc);
	if (draft->subject != NULL && draft->subject[0] != '\0')
		append_header(&message, "Subject", draft->subject);

	/* Writes the empty line that ends the header and then the body. */
	mx_buf_add(&message, "\n", 1);
	mx_buf_add(&message, draft->body.data, draft->body.length);

	/* With debug set, writes the message instead of sending it. */
	debug = (mx_var_get("debug") != NULL);
	if (debug) {
		fwrite(message.data, 1, message.length, stdout);
		fflush(stdout);
		result = 0;
	} else {
		/* Hands the message to the delivery helper. */
		status = deliver_message(&logins, message.data, message.length);
		if (status != 0) {
			fprintf(stderr, "mailx: delivery failed\n");
			mx_dead_save(draft);
		} else {
			result = 0;
		}
	}

	/* Adds a message that was sent to the record file. */
	if (result == 0 && record != NULL && !debug) {
		status = mx_mbox_append(record, message.data, message.length, mx_login());
		if (status != 0)
			fprintf(stderr, "mailx: %s: not recorded\n", record);
	}

	/* Gives back the lists and the message. */
	mx_list_free(&to);
	mx_list_free(&cc);
	mx_list_free(&bcc);
	mx_list_free(&logins);
	mx_buf_free(&message);

	/* Reports whether the message was sent. */
	return result;
}

/*
 * Saves a draft in the dead letter file.
 *
 * It is saved only when the save variable is set and the body is not empty,
 * and the file is the one DEAD names or dead.letter in the home directory.  An
 * earlier dead letter is replaced.  Gives 0, also when there was nothing to
 * save, and -1 after a diagnostic if the file could not be written.
 */
int
mx_dead_save(
	const struct mx_draft *draft)
{
	const char *named;
	char *path;
	FILE *stream;
	int descriptor;
	int closed;

	/* Saves nothing when saving is off or the body is empty. */
	named = mx_var_get("save");
	if (named == NULL)
		return 0;

	/* An empty message is not worth saving. */
	if (draft->body.length == 0)
		return 0;

	/* Finds the file. */
	named = mx_var_get("DEAD");
	path = NULL;
	if (named != NULL && named[0] != '\0')
		path = mx_strdup(named);
	else
		path = mx_home_path("dead.letter");

	/* Saves nothing when there is no place for the file. */
	if (path == NULL)
		return 0;

	/* Opens the file, replacing what it held. */
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		free(path);
		return -1;
	}

	/* Makes a stream of the descriptor. */
	stream = fdopen(descriptor, "w");
	if (stream == NULL) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		close(descriptor);
		free(path);
		return -1;
	}

	/* Writes the header fields the draft has and the body. */
	write_draft_text(stream, draft);
	closed = fclose(stream);
	if (closed != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		free(path);
		return -1;
	}

	/* Succeeded: the draft is in the dead letter file. */
	free(path);
	return 0;
}

/*
 * Appends a message to a mailbox file.
 *
 * The file is made if there is none, and is locked while it is written.  The
 * message is written in the form of the OUTPUT FILES section: a From line
 * with the sender and the local time, the message with a greater-than sign in
 * front of every line that begins with From and a newline at the end if it had
 * none, and an empty line.  Gives 0, or -1 after a diagnostic.
 */
int
mx_mbox_append(
	const char *path,
	const char *message,
	size_t length,
	const char *sender)
{
	struct mx_buf text;
	struct flock lock;
	struct stat info;
	char tail[2];
	char last;
	char before_last;
	ssize_t got;
	int have;
	int needs;
	int descriptor;
	int status;
	int error;

	/* Opens the file for appending, making it private to the user if it is new. */
	descriptor = open(path, O_RDWR | O_APPEND | O_CREAT, 0600);
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		return -1;
	}

	/* Takes the lock on the whole file, waiting for whoever has it. */
	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_WRLCK;
	lock.l_whence = SEEK_SET;
	status = fcntl(descriptor, F_SETLKW, &lock);
	while (status != 0 && errno == EINTR)
		status = fcntl(descriptor, F_SETLKW, &lock);

	/* Refuses to go on without the lock. */
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		close(descriptor);
		return -1;
	}

	/* Looks at the last bytes of the file, if it has any, to see whether the last message ends properly. */
	text.data = NULL;
	text.length = 0;
	text.capacity = 0;
	mx_buf_reset(&text);
	have = 0;
	last = 0;
	before_last = 0;
	status = fstat(descriptor, &info);
	if (status == 0 && info.st_size >= 2) {
		got = pread(descriptor, tail, 2, info.st_size - 2);
		if (got == 2) {
			have = 2;
			before_last = tail[0];
			last = tail[1];
		}
	} else if (status == 0 && info.st_size == 1) {
		got = pread(descriptor, tail, 1, 0);
		if (got == 1) {
			have = 1;
			last = tail[0];
		}
	}

	/* Makes the last message end with an empty line: a file of one newline and one that ends with two need nothing. */
	needs = 2;
	if (status != 0 || info.st_size == 0)
		needs = 0;
	else if (have == 2 && last == '\n' && before_last == '\n')
		needs = 0;
	else if (have == 1 && last == '\n')
		needs = 0;
	else if (last == '\n')
		needs = 1;

	/* Adds the newlines it needs. */
	if (needs == 1)
		mx_buf_add(&text, "\n", 1);
	else if (needs == 2)
		mx_buf_add(&text, "\n\n", 2);

	/* Writes the message after it, in the form of a mailbox. */
	mbox_format(&text, sender, time(NULL), message, length);
	error = write_all(descriptor, text.data, text.length);
	if (error != 0)
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));

	/* Closes the file, which gives up the lock. */
	mx_buf_free(&text);
	status = close(descriptor);
	if (status != 0 && error == 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		error = -1;
	}

	/* Reports a message that could not be written. */
	if (error != 0)
		return -1;

	/* Succeeded: the message is in the file. */
	return 0;
}

/*
 * Gives the file to record a sent message in.
 *
 * With a name (the login name of the first recipient) the name is the file,
 * placed in the folder directory when outfolder is set.  Without a name the
 * record variable gives the file, in the usual way of a file name.  Gives NULL
 * when no record is to be made.  The caller frees the result.
 */
char *
mx_record_path(
	const char *name)
{
	const char *text;
	char *directory;
	char *joined;
	char *path;
	size_t length;
	int use_folder;

	/* Takes the name given, or the value of the record variable. */
	text = name;
	if (text == NULL)
		text = mx_var_get("record");

	/* Records nothing when there is no name. */
	if (text == NULL)
		return NULL;

	/* An empty name means no record either. */
	if (text[0] == '\0')
		return NULL;

	/* Decides whether the file goes in the folder directory: when outfolder is set and the name is a plain one. */
	use_folder = (mx_var_get("outfolder") != NULL);
	if (text[0] == '/' || text[0] == '+')
		use_folder = 0;

	/* Finds the folder directory when it is to be used. */
	directory = NULL;
	if (use_folder)
		directory = folder_directory();

	/* Puts the name in the folder directory. */
	if (directory != NULL) {
		length = strlen(directory) + strlen(text) + 2;
		joined = mx_alloc(length);
		snprintf(joined, length, "%s/%s", directory, text);
		free(directory);

		/* A name from the variable is a file name as the user wrote it; the name of a recipient is not. */
		if (name != NULL)
			return joined;

		/* Gives the name as the user wrote it the usual expansions. */
		path = mx_expand_file(joined);
		free(joined);
		return path;
	}

	/* The name of a recipient is used as it is. */
	if (name != NULL)
		return mx_strdup(text);

	/* The value of the variable is a file name as the user wrote it. */
	path = mx_expand_file(text);

	/* Succeeded: the caller owns the path. */
	return path;
}

/* Changes a carriage return or a newline in a string into a blank, so that it cannot end a header field. */
static void
sanitize(
	char *text)
{
	size_t index;

	/* Looks at each character. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] == '\n' || text[index] == '\r')
			text[index] = ' ';
	}
}

/* Appends a header field with a value, whose line breaks are made blanks. */
static void
append_header(
	struct mx_buf *out,
	const char *name,
	const char *value)
{
	char *copy;

	/* Writes the field. */
	copy = mx_strdup(value);
	sanitize(copy);
	mx_buf_addstr(out, name);
	mx_buf_addstr(out, ": ");
	mx_buf_addstr(out, copy);
	mx_buf_add(out, "\n", 1);
	free(copy);
}

/* Appends a header field with the addresses of a list, unless the list is empty. */
static void
append_list_header(
	struct mx_buf *out,
	const char *name,
	const struct mx_list *list)
{
	struct mx_buf joined;
	size_t index;

	/* Writes nothing for an empty list. */
	if (list->count == 0)
		return;

	/* Joins the addresses with a comma and a blank. */
	joined.data = NULL;
	joined.length = 0;
	joined.capacity = 0;
	mx_buf_reset(&joined);
	for (index = 0;
	     index < list->count;
	     index++) {
		if (index > 0)
			mx_buf_addstr(&joined, ", ");

		/* Adds one address. */
		mx_buf_addstr(&joined, list->item[index]);
	}

	/* Writes the field. */
	append_header(out, name, joined.data);
	mx_buf_free(&joined);
}

/*
 * Appends a message to a buffer in the form of a mailbox.
 *
 * The From line comes first.  Every line of the message that begins with
 * From has a greater-than sign put before it, so that it cannot be taken for
 * the start of another message.  The message ends with a newline, and an empty
 * line follows.
 */
static void
mbox_format(
	struct mx_buf *out,
	const char *sender,
	time_t when,
	const char *message,
	size_t length)
{
	char date[32];
	size_t position;
	size_t end;
	const char *newline;
	int is_from;

	/* Writes the From line. */
	mx_date_ctime(when, date);
	mx_buf_addstr(out, "From ");
	mx_buf_addstr(out, sender);
	mx_buf_add(out, " ", 1);
	mx_buf_addstr(out, date);
	mx_buf_add(out, "\n", 1);

	/* Writes the message a line at a time. */
	position = 0;
	while (position < length) {
		newline = memchr(message + position, '\n', length - position);
		if (newline == NULL)
			end = length;
		else
			end = (size_t)(newline - message) + 1;

		/* Puts the greater-than sign before a line that looks like a From line. */
		is_from = mx_line_is_from(message + position, end - position);
		if (is_from)
			mx_buf_add(out, ">", 1);

		/* Writes the line. */
		mx_buf_add(out, message + position, end - position);
		position = end;
	}

	/* Ends the last line if it had no newline. */
	if (length > 0 && message[length - 1] != '\n')
		mx_buf_add(out, "\n", 1);

	/* Writes the empty line that ends the message. */
	mx_buf_add(out, "\n", 1);
}

/* Starts the delivery helper with the login names, gives it the message, and waits; gives 0 if it succeeded. */
static int
deliver_message(
	const struct mx_list *logins,
	const char *message,
	size_t length)
{
	struct sigaction ignore;
	struct sigaction old_action;
	char **argv;
	pid_t child;
	pid_t waited;
	size_t index;
	int pipe_descriptors[2];
	int status;
	int error;
	int exited;
	int exit_status;

	/* Makes the pipe the message goes through. */
	status = pipe(pipe_descriptors);
	if (status != 0) {
		fprintf(stderr, "mailx: pipe: %s\n", strerror(errno));
		return -1;
	}

	/* Makes the arguments of the helper: its name and the login names. */
	argv = mx_alloc((logins->count + 2) * sizeof(*argv));
	argv[0] = "mail-deliver";
	for (index = 0;
	     index < logins->count;
	     index++)
		argv[index + 1] = logins->item[index];

	/* Ends the list of arguments. */
	argv[logins->count + 1] = NULL;

	/* Starts the helper. */
	fflush(stdout);
	fflush(stderr);
	child = fork();
	if (child < 0) {
		fprintf(stderr, "mailx: fork: %s\n", strerror(errno));
		close(pipe_descriptors[0]);
		close(pipe_descriptors[1]);
		free(argv);
		return -1;
	}

	/* In the child: takes the pipe as standard input and becomes the helper. */
	if (child == 0) {
		close(pipe_descriptors[1]);
		dup2(pipe_descriptors[0], STDIN_FILENO);
		close(pipe_descriptors[0]);
		execv(MAILX_DELIVER_PATH, argv);
		fprintf(stderr, "mailx: %s: %s\n", MAILX_DELIVER_PATH, strerror(errno));
		_exit(127);
	}

	/* Writes the message to the helper, ignoring a broken pipe while doing so. */
	close(pipe_descriptors[0]);
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	sigaction(SIGPIPE, &ignore, &old_action);
	error = write_all(pipe_descriptors[1], message, length);
	close(pipe_descriptors[1]);
	sigaction(SIGPIPE, &old_action, NULL);
	free(argv);

	/* Waits for the helper to end, going on after an interrupted wait. */
	status = 0;
	waited = waitpid(child, &status, 0);
	while (waited < 0 && errno == EINTR)
		waited = waitpid(child, &status, 0);

	/* Reports a wait that failed. */
	if (waited < 0)
		return -1;

	/* Reports a helper that did not end with success. */
	exited = WIFEXITED(status);
	exit_status = WEXITSTATUS(status);
	if (!exited || exit_status != 0)
		return -1;

	/* The helper succeeded, but a message that could not be written to it was not delivered whole. */
	if (error != 0)
		return -1;

	/* Succeeded: the message was delivered. */
	return 0;
}

/* Writes all of the data to a descriptor, going on after a short write; gives 0, or -1 with errno set. */
static int
write_all(
	int descriptor,
	const char *data,
	size_t length)
{
	size_t done;
	ssize_t wrote;

	/* Writes what is left until it is all written. */
	done = 0;
	while (done < length) {
		wrote = write(descriptor, data + done, length - done);
		if (wrote < 0 && errno == EINTR)
			continue;

		/* Gives up on a write that failed. */
		if (wrote < 0)
			return -1;

		/* Counts what was written. */
		done += (size_t)wrote;
	}

	/* Succeeded: everything was written. */
	return 0;
}

/* Gives the folder directory as a path, or NULL when the folder variable is not set; the caller frees it. */
static char *
folder_directory(void)
{
	const char *folder;
	const char *home;
	char *path;
	size_t length;

	/* Takes the value of the variable. */
	folder = mx_var_get("folder");
	if (folder == NULL)
		return NULL;

	/* An empty value is no directory. */
	if (folder[0] == '\0')
		return NULL;

	/* Puts the home directory in front of a directory that is not absolute. */
	home = getenv("HOME");
	if (folder[0] != '/' && home != NULL && home[0] != '\0') {
		length = strlen(home) + strlen(folder) + 2;
		path = mx_alloc(length);
		snprintf(path, length, "%s/%s", home, folder);
		return path;
	}

	/* Succeeded: the directory as it was set. */
	return mx_strdup(folder);
}

/* Writes the header fields a draft has, an empty line, and the body to a stream. */
static void
write_draft_text(
	FILE *stream,
	const struct mx_draft *draft)
{
	struct mx_buf text;

	/* Writes the recipients and the subject, the fields the draft has. */
	text.data = NULL;
	text.length = 0;
	text.capacity = 0;
	mx_buf_reset(&text);
	append_list_header(&text, "To", &draft->to);
	append_list_header(&text, "Cc", &draft->cc);
	append_list_header(&text, "Bcc", &draft->bcc);
	if (draft->subject != NULL && draft->subject[0] != '\0')
		append_header(&text, "Subject", draft->subject);

	/* Writes the empty line and the body. */
	mx_buf_add(&text, "\n", 1);
	mx_buf_add(&text, draft->body.data, draft->body.length);
	fwrite(text.data, 1, text.length, stream);
	mx_buf_free(&text);
}
