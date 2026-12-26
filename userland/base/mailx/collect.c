/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Input mode of the mailx utility: taking in a message as it is typed.
 *
 * When standard input is not a terminal the whole input is the body of the
 * message.  When it is a terminal, a line that begins with the escape
 * character (the tilde unless the escape variable says otherwise) is a
 * command escape that changes the message being composed, and a line of one
 * period may end the message.  Only a terminal gets this treatment, so the
 * output of a program sent through a pipe, such as the output of an at job,
 * can never run a command by having a line that begins with a tilde.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* How many ends of file in a row are taken to mean that the terminal is gone for good. */
#define MX_EOF_LIMIT 25

/*
 * What the processing of one typed line asks the loop to do.
 */
enum line_action {
	LINE_CONTINUE,
	LINE_SEND,
	LINE_ABORT_SAVE,
	LINE_ABORT
};

/*
 * The hooks of Receive Mode.
 *
 * They are NULL in Send Mode, where the escapes that need a mailbox are
 * refused.  Receive Mode sets them before it composes anything.
 */
const struct mx_receive_hooks *mx_receive_hooks;

/*
 * Set by the interrupt handler when the interrupt key is typed.
 *
 * The reading loop looks at it when a read is cut short.
 */
static volatile sig_atomic_t interrupted;

/*
 * The stream the message is read from.
 *
 * The escapes that ask a question (the ~h escape) read their answers from it
 * too.  It is set while a message is being collected.
 */
static FILE *collect_input;

static void interrupt_handler(int signal_number);
static int escape_character(void);
static void body_add_line(struct mx_draft *draft, const char *text, size_t length);
static void body_add_text(struct mx_draft *draft, const char *text, size_t length);
static void strip_newline(char *line, ssize_t *length);
static enum line_action collect_line(struct mx_draft *draft, char *line);
static enum line_action run_escape(struct mx_draft *draft, char command, const char *arguments);
static void escape_help(void);
static void escape_insert_variable(struct mx_draft *draft, const char *name);
static void escape_read_dead(struct mx_draft *draft);
static void escape_edit(struct mx_draft *draft, const char *variable, const char *fallback);
static void escape_headers(struct mx_draft *draft);
static void escape_print(const struct mx_draft *draft);
static void escape_read(struct mx_draft *draft, const char *arguments);
static void escape_write(const struct mx_draft *draft, const char *arguments);
static void escape_pipe(struct mx_draft *draft, const char *arguments);
static void escape_subject(struct mx_draft *draft, const char *arguments);
static void escape_forward(struct mx_draft *draft, char command, const char *arguments);
static void escape_command(char command, const char *arguments);
static void read_stream_into_body(struct mx_draft *draft, FILE *stream, size_t *lines, size_t *bytes);
static void joined_addresses(const struct mx_list *list, struct mx_buf *out);
static enum line_action ask_subject(struct mx_draft *draft);
static enum line_action ask_copies(const char *label, struct mx_list *list);
static void prompt_for_list(const char *label, struct mx_list *list);
static char *read_answer(const char *prompt);
static void print_list_field(FILE *out, const char *label, const struct mx_list *list);

/*
 * Takes in the body of a message from a stream.
 *
 * When standard input is not a terminal the stream is read to its end and is
 * the body.  On a terminal the subject is asked for when it is wanted, lines
 * are taken in with the command escapes done, and the interrupt key is
 * handled as the manual says.  Gives how the typing ended: to be sent, to be
 * dropped and saved in the dead letter, or to be dropped.
 */
enum mx_collect_result
mx_collect(
	struct mx_draft *draft,
	FILE *input)
{
	struct sigaction action;
	struct sigaction old_action;
	enum line_action what;
	char *line;
	size_t capacity;
	ssize_t got;
	size_t bytes;
	char block[4096];
	int interactive;
	int interrupt_seen;
	int eof_count;
	int ignoring;
	int wanted;

	/* Makes sure the body is a string that can be added to. */
	if (draft->body.data == NULL)
		mx_buf_reset(&draft->body);

	/* Takes the whole input as the body when it is not a terminal. */
	interactive = mx_interactive();
	if (!interactive) {
		bytes = fread(block, 1, sizeof(block), input);
		while (bytes > 0) {
			mx_buf_add(&draft->body, block, bytes);
			bytes = fread(block, 1, sizeof(block), input);
		}

		/* Succeeded: the input is the body. */
		return MX_COLLECT_SEND;
	}

	/* Takes the interrupt key, without restarting the read it cuts short. */
	collect_input = input;
	memset(&action, 0, sizeof(action));
	action.sa_handler = interrupt_handler;
	sigemptyset(&action.sa_mask);
	sigaction(SIGINT, &action, &old_action);
	interrupted = 0;

	/* Asks for the subject when none was given and the variable asks for it. */
	what = LINE_CONTINUE;
	wanted = (mx_var_get("asksub") != NULL);
	if (draft->subject == NULL && wanted)
		what = ask_subject(draft);

	/* Reads lines until the message ends. */
	line = NULL;
	capacity = 0;
	interrupt_seen = 0;
	eof_count = 0;
	while (what == LINE_CONTINUE) {
		got = getline(&line, &capacity, input);

		/* Handles the interrupt key, which cuts the read short. */
		if (got < 0 && interrupted) {
			interrupted = 0;
			clearerr(input);
			ignoring = (mx_var_get("ignore") != NULL);

			/* With ignore set, drops the line being typed and goes on. */
			if (ignoring) {
				fputs("@\n", stdout);
				fflush(stdout);
				continue;
			}

			/* A second interrupt with nothing typed between ends the message, to be saved. */
			if (interrupt_seen) {
				what = LINE_ABORT_SAVE;
				continue;
			}

			/* The first interrupt asks for another. */
			fputs("(Interrupt -- one more to kill letter)\n", stdout);
			fflush(stdout);
			interrupt_seen = 1;
			continue;
		}

		/* Handles the end of the input, which ends the message unless ignoreeof is set. */
		if (got < 0) {
			eof_count++;
			wanted = (mx_var_get("ignoreeof") != NULL);
			if (wanted && eof_count < MX_EOF_LIMIT) {
				clearerr(input);
				fputs("Use \".\" to terminate letter\n", stdout);
				fflush(stdout);
				continue;
			}

			/* Ends the message, but not the questions and the commands that are read after it. */
			clearerr(input);
			what = LINE_SEND;
			continue;
		}

		/* A line typed means the interrupt before it is forgotten. */
		interrupt_seen = 0;
		eof_count = 0;
		strip_newline(line, &got);

		/* Takes in the line, which may be a command escape. */
		what = collect_line(draft, line);
	}

	/* Gives back the memory for lines. */
	free(line);

	/* Asks for the lists of copies when the variables ask for them, after a message that is to be sent. */
	if (what == LINE_SEND) {
		wanted = (mx_var_get("askcc") != NULL);
		if (wanted)
			what = ask_copies("Cc: ", &draft->cc);

		/* Does the same for the blind copies, unless the message was given up. */
		wanted = (mx_var_get("askbcc") != NULL);
		if (wanted && what == LINE_SEND)
			what = ask_copies("Bcc: ", &draft->bcc);
	}

	/* Gives back the interrupt handling, now that nothing more is read. */
	sigaction(SIGINT, &old_action, NULL);

	/* Reports a message that is to be sent. */
	if (what == LINE_SEND)
		return MX_COLLECT_SEND;

	/* Reports a message that is to be dropped but saved. */
	if (what == LINE_ABORT_SAVE)
		return MX_COLLECT_ABORT_SAVE;

	/* Reports a message that is to be dropped. */
	return MX_COLLECT_ABORT;
}

/* Notes that the interrupt key was typed. */
static void
interrupt_handler(
	int signal_number)
{
	UNUSED_PARAMETER(signal_number);

	/* Leaves a note for the reading loop; nothing more is safe to do here. */
	interrupted = 1;
}

/* Gives the escape character, or 0 when command escapes are turned off. */
static int
escape_character(void)
{
	const char *value;

	/* Without a value the escape character is the tilde. */
	value = mx_var_get("escape");
	if (value == NULL)
		return '~';

	/* An empty value turns the escapes off. */
	if (value[0] == '\0')
		return 0;

	/* Succeeded: the first character of the value. */
	return (unsigned char)value[0];
}

/* Adds text to the body and ends it with a newline unless it ends with one. */
static void
body_add_line(
	struct mx_draft *draft,
	const char *text,
	size_t length)
{
	/* Adds the text. */
	mx_buf_add(&draft->body, text, length);

	/* Ends the line when the text did not. */
	if (length == 0 || text[length - 1] != '\n')
		mx_buf_add(&draft->body, "\n", 1);
}

/* Adds text to the body as it is. */
static void
body_add_text(
	struct mx_draft *draft,
	const char *text,
	size_t length)
{
	/* Adds the text without any change. */
	mx_buf_add(&draft->body, text, length);
}

/* Takes the newline, and a carriage return before it, off the end of a line. */
static void
strip_newline(
	char *line,
	ssize_t *length)
{
	/* Takes off the newline. */
	if (*length > 0 && line[*length - 1] == '\n') {
		(*length)--;
		line[*length] = '\0';
	}

	/* Takes off the carriage return a terminal in raw mode adds. */
	if (*length > 0 && line[*length - 1] == '\r') {
		(*length)--;
		line[*length] = '\0';
	}
}

/*
 * Processes one line typed on a terminal.
 *
 * A line that begins with the escape character is a command escape, except
 * that two escape characters stand for one at the start of a line of text.  A
 * line of one period ends the message when dot is set, or when ignoreeof is
 * set.  Any other line is text for the body.
 */
static enum line_action
collect_line(
	struct mx_draft *draft,
	char *line)
{
	const char *arguments;
	int escape;
	int dot;
	char command;

	/* Looks at the first character for the escape. */
	escape = escape_character();
	if (escape != 0 && (unsigned char)line[0] == escape) {
		/* A doubled escape character is the escape character as text. */
		if ((unsigned char)line[1] == escape) {
			body_add_line(draft, line + 1, strlen(line + 1));
			return LINE_CONTINUE;
		}

		/* Splits the escape into its letter and its arguments, which follow the blanks after the letter. */
		command = line[1];
		if (command == '\0') {
			fprintf(stderr, "mailx: unknown escape: %c\n", escape);
			return LINE_CONTINUE;
		}

		/* Skips the blanks between the letter and the arguments. */
		arguments = line + 2;
		while (arguments[0] == ' ' || arguments[0] == '\t')
			arguments++;

		/* Runs the escape. */
		return run_escape(draft, command, arguments);
	}

	/* A period alone ends the message when dot or ignoreeof is set. */
	dot = (mx_var_get("dot") != NULL || mx_var_get("ignoreeof") != NULL);
	if (dot && line[0] == '.' && line[1] == '\0')
		return LINE_SEND;

	/* Any other line is text. */
	body_add_line(draft, line, strlen(line));

	/* Succeeded: the line is in the body. */
	return LINE_CONTINUE;
}

/* Runs the command escape with the given letter and arguments. */
static enum line_action
run_escape(
	struct mx_draft *draft,
	char command,
	const char *arguments)
{
	const char *expanded;

	/* Chooses what the letter asks for. */
	switch (command) {
	case '!':
		/* Runs a shell command, with the exclamation marks changed when bang is set. */
		expanded = mx_bang_expand(arguments);
		mx_shell_run(expanded, -1, -1);
		fputs("!\n", stdout);
		return LINE_CONTINUE;

	case '.':
		/* Ends the message. */
		return LINE_SEND;

	case ':':
	case '_':
		/* Gives a command to Receive Mode. */
		escape_command(command, arguments);
		return LINE_CONTINUE;

	case '?':
		/* Lists the escapes. */
		escape_help();
		return LINE_CONTINUE;

	case 'A':
		/* Inserts the variable Sign. */
		escape_insert_variable(draft, "Sign");
		return LINE_CONTINUE;

	case 'a':
		/* Inserts the variable sign. */
		escape_insert_variable(draft, "sign");
		return LINE_CONTINUE;

	case 'b':
		/* Adds to the blind copies. */
		mx_address_parse(arguments, &draft->bcc);
		return LINE_CONTINUE;

	case 'c':
		/* Adds to the copies. */
		mx_address_parse(arguments, &draft->cc);
		return LINE_CONTINUE;

	case 't':
		/* Adds to the recipients. */
		mx_address_parse(arguments, &draft->to);
		return LINE_CONTINUE;

	case 'd':
		/* Reads in the dead letter. */
		escape_read_dead(draft);
		return LINE_CONTINUE;

	case 'e':
		/* Edits the message with the editor. */
		escape_edit(draft, "EDITOR", "ed");
		return LINE_CONTINUE;

	case 'v':
		/* Edits the message with the screen editor. */
		escape_edit(draft, "VISUAL", "vi");
		return LINE_CONTINUE;

	case 'f':
	case 'F':
	case 'm':
	case 'M':
		/* Inserts messages of the mailbox. */
		escape_forward(draft, command, arguments);
		return LINE_CONTINUE;

	case 'h':
		/* Asks for the header fields again. */
		escape_headers(draft);

		/* An interrupt at a question ended that question, and is not one of the text typed next. */
		interrupted = 0;
		return LINE_CONTINUE;

	case 'i':
		/* Inserts the value of a variable. */
		escape_insert_variable(draft, arguments);
		return LINE_CONTINUE;

	case 'p':
		/* Writes the message so far. */
		escape_print(draft);
		return LINE_CONTINUE;

	case 'q':
		/* Drops the message, saving it in the dead letter. */
		return LINE_ABORT_SAVE;

	case 'x':
		/* Drops the message. */
		return LINE_ABORT;

	case 'r':
	case '<':
		/* Reads in a file or the output of a command. */
		escape_read(draft, arguments);
		return LINE_CONTINUE;

	case 's':
		/* Changes the subject. */
		escape_subject(draft, arguments);
		return LINE_CONTINUE;

	case 'w':
		/* Writes the body to a file. */
		escape_write(draft, arguments);
		return LINE_CONTINUE;

	case '|':
		/* Passes the body through a command. */
		escape_pipe(draft, arguments);
		return LINE_CONTINUE;

	default:
		/* Refuses a letter that is no escape. */
		fprintf(stderr, "mailx: unknown escape: ~%c\n", command);
		return LINE_CONTINUE;
	}
}

/* Writes the list of the command escapes. */
static void
escape_help(void)
{
	/* Writes one line for each escape. */
	fputs("~!command  run a shell command\n", stdout);
	fputs("~.         end the message\n", stdout);
	fputs("~:command  run a mail command\n", stdout);
	fputs("~?         write this list\n", stdout);
	fputs("~A         insert the variable Sign\n", stdout);
	fputs("~a         insert the variable sign\n", stdout);
	fputs("~b names   add to the blind copy list\n", stdout);
	fputs("~c names   add to the copy list\n", stdout);
	fputs("~d         read in the dead letter\n", stdout);
	fputs("~e         edit the message\n", stdout);
	fputs("~f list    forward messages\n", stdout);
	fputs("~F list    forward messages with every header field\n", stdout);
	fputs("~h         edit the header fields\n", stdout);
	fputs("~i name    insert the value of a variable\n", stdout);
	fputs("~m list    insert messages, indented\n", stdout);
	fputs("~M list    insert messages, indented, with every header field\n", stdout);
	fputs("~p         write the message\n", stdout);
	fputs("~q         drop the message, saving it\n", stdout);
	fputs("~r file    read in a file\n", stdout);
	fputs("~s text    set the subject\n", stdout);
	fputs("~t names   add to the recipients\n", stdout);
	fputs("~v         edit the message with the screen editor\n", stdout);
	fputs("~w file    write the body to a file\n", stdout);
	fputs("~x         drop the message\n", stdout);
	fputs("~|command  pass the body through a command\n", stdout);
}

/* Inserts the value of the named variable and a newline into the body; sign and Sign mean tab and newline by \t and \n. */
static void
escape_insert_variable(
	struct mx_draft *draft,
	const char *name)
{
	const char *value;
	size_t index;
	int is_sign;
	int different;

	/* Does nothing for a variable that is not set or is empty. */
	value = mx_var_get(name);
	if (value == NULL || value[0] == '\0')
		return;

	/* Finds out whether the value is a signature, whose backslash sequences are read. */
	is_sign = 0;
	different = strcmp(name, "sign");
	if (different == 0)
		is_sign = 1;

	/* The other name of a signature has a capital. */
	different = strcmp(name, "Sign");
	if (different == 0)
		is_sign = 1;

	/* Adds the value, reading \t and \n in a signature. */
	for (index = 0;
	     value[index] != '\0';
	     index++) {
		if (is_sign && value[index] == '\\' && value[index + 1] == 't') {
			body_add_text(draft, "\t", 1);
			index++;
		} else if (is_sign && value[index] == '\\' && value[index + 1] == 'n') {
			body_add_text(draft, "\n", 1);
			index++;
		} else {
			body_add_text(draft, value + index, 1);
		}
	}

	/* Ends the line. */
	body_add_text(draft, "\n", 1);
}

/* Reads the dead letter into the body. */
static void
escape_read_dead(
	struct mx_draft *draft)
{
	const char *named;
	char *path;
	FILE *stream;
	size_t lines;
	size_t bytes;

	/* Finds the dead letter. */
	named = mx_var_get("DEAD");
	path = NULL;
	if (named != NULL && named[0] != '\0')
		path = mx_strdup(named);
	else
		path = mx_home_path("dead.letter");

	/* Refuses when there is no place for a dead letter. */
	if (path == NULL) {
		fprintf(stderr, "mailx: no dead letter\n");
		return;
	}

	/* Opens it. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		free(path);
		return;
	}

	/* Adds what it holds to the body. */
	read_stream_into_body(draft, stream, &lines, &bytes);
	fclose(stream);
	free(path);
}

/* Edits the body in a temporary file with the editor a variable names, and takes the result back if the editor succeeded. */
static void
escape_edit(
	struct mx_draft *draft,
	const char *variable,
	const char *fallback)
{
	struct mx_buf edited;
	char *path;
	FILE *stream;
	char block[4096];
	size_t got;
	int status;

	/* Writes the body to a temporary file. */
	stream = mx_tempfile(&path);
	if (stream == NULL)
		return;

	/* Writes the body, which the editor is to start with. */
	fwrite(draft->body.data, 1, draft->body.length, stream);
	fclose(stream);

	/* Runs the editor on it. */
	status = mx_editor_run(variable, fallback, path);
	if (status != 0) {
		fprintf(stderr, "mailx: the editor did not end well; the message is as it was\n");
		unlink(path);
		free(path);
		return;
	}

	/* Reads the edited text back. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		unlink(path);
		free(path);
		return;
	}

	/* Reads the whole of it. */
	edited.data = NULL;
	edited.length = 0;
	edited.capacity = 0;
	mx_buf_reset(&edited);
	got = fread(block, 1, sizeof(block), stream);
	while (got > 0) {
		mx_buf_add(&edited, block, got);
		got = fread(block, 1, sizeof(block), stream);
	}

	/* Replaces the body with it. */
	mx_buf_reset(&draft->body);
	mx_buf_add(&draft->body, edited.data, edited.length);

	/* Gives back the temporary file and the memory. */
	mx_buf_free(&edited);
	fclose(stream);
	unlink(path);
	free(path);

	/* Tells the user that typing goes on. */
	fputs("(continue)\n", stdout);
}

/* Asks for the subject and the lists of recipients again, showing what they are. */
static void
escape_headers(
	struct mx_draft *draft)
{
	char *answer;
	struct mx_buf shown;

	/* Asks for the subject. */
	shown.data = NULL;
	shown.length = 0;
	shown.capacity = 0;
	mx_buf_reset(&shown);
	mx_buf_addstr(&shown, "Subject: ");
	if (draft->subject != NULL)
		mx_buf_addstr(&shown, draft->subject);

	/* Asks, and takes the answer unless it is empty. */
	answer = read_answer(shown.data);
	if (answer != NULL && answer[0] != '\0') {
		free(draft->subject);
		draft->subject = answer;
	} else {
		free(answer);
	}

	/* Asks for each list. */
	mx_buf_free(&shown);
	prompt_for_list("To: ", &draft->to);
	prompt_for_list("Cc: ", &draft->cc);
	prompt_for_list("Bcc: ", &draft->bcc);
}

/* Writes the message as it is so far. */
static void
escape_print(
	const struct mx_draft *draft)
{
	FILE *out;
	size_t lines;
	size_t index;

	/* Counts the lines, so that a message longer than the screen goes through the pager. */
	lines = 4;
	for (index = 0;
	     index < draft->body.length;
	     index++) {
		if (draft->body.data[index] == '\n')
			lines++;
	}

	/* Opens the pager when the message is long. */
	out = mx_pager_open(lines);

	/* Writes the heading. */
	fputs("-------\nMessage contains:\n", out);

	/* Writes the header fields the message has. */
	print_list_field(out, "To", &draft->to);
	print_list_field(out, "Cc", &draft->cc);
	print_list_field(out, "Bcc", &draft->bcc);
	if (draft->subject != NULL)
		fprintf(out, "Subject: %s\n", draft->subject);

	/* Writes the body after an empty line. */
	fputs("\n", out);
	fwrite(draft->body.data, 1, draft->body.length, out);
	fputs("(continue)\n", out);
	mx_pager_close(out);
}

/* Reads a file, or the output of a command if the argument begins with an exclamation mark, into the body. */
static void
escape_read(
	struct mx_draft *draft,
	const char *arguments)
{
	char *path;
	char *temp_path;
	FILE *stream;
	size_t lines;
	size_t bytes;
	int status;

	/* Refuses a missing file name. */
	if (arguments[0] == '\0') {
		fprintf(stderr, "mailx: ~r: file name required\n");
		return;
	}

	/* Takes the output of a command: runs it with its output in a temporary file. */
	path = NULL;
	temp_path = NULL;
	if (arguments[0] == '!') {
		stream = mx_tempfile(&temp_path);
		if (stream == NULL)
			return;

		/* Runs the command, its output going to the temporary file. */
		fflush(stream);
		status = mx_shell_run(arguments + 1, -1, fileno(stream));
		if (status != 0)
			fprintf(stderr, "mailx: %s: did not end well\n", arguments + 1);

		/* Goes back to the start of the output to read it. */
		rewind(stream);
	} else {
		/* Takes a file: finds it and opens it. */
		path = mx_expand_file(arguments);
		if (path == NULL)
			return;

		/* Opens the file. */
		stream = fopen(path, "r");
		if (stream == NULL) {
			fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
			free(path);
			return;
		}
	}

	/* Adds what it holds to the body and tells how much that was. */
	read_stream_into_body(draft, stream, &lines, &bytes);
	fprintf(stdout, "\"%s\" %lu/%lu\n", arguments, (unsigned long)lines, (unsigned long)bytes);

	/* Gives back the file and the paths. */
	fclose(stream);
	if (temp_path != NULL) {
		unlink(temp_path);
		free(temp_path);
	}

	/* The path of the file, if there was one, is no longer needed. */
	free(path);
}

/* Appends the body, without a header, to a file, making it if there is none. */
static void
escape_write(
	const struct mx_draft *draft,
	const char *arguments)
{
	char *path;
	FILE *stream;
	size_t written;

	/* Refuses a missing file name. */
	if (arguments[0] == '\0') {
		fprintf(stderr, "mailx: ~w: file name required\n");
		return;
	}

	/* Finds the file and opens it for appending. */
	path = mx_expand_file(arguments);
	if (path == NULL)
		return;

	/* Opens the file for appending. */
	stream = fopen(path, "a");
	if (stream == NULL) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		free(path);
		return;
	}

	/* Writes the body. */
	written = fwrite(draft->body.data, 1, draft->body.length, stream);
	if (written != draft->body.length)
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));

	/* Closes the file and gives back its path. */
	fclose(stream);
	free(path);
}

/* Passes the body through a command, and replaces it by the output if the command succeeded. */
static void
escape_pipe(
	struct mx_draft *draft,
	const char *arguments)
{
	struct mx_buf result;
	char *input_path;
	char *output_path;
	FILE *input;
	FILE *output;
	char block[4096];
	size_t got;
	int status;

	/* Refuses a missing command. */
	if (arguments[0] == '\0') {
		fprintf(stderr, "mailx: ~|: command required\n");
		return;
	}

	/* Writes the body to a temporary file, to be the command's input. */
	input = mx_tempfile(&input_path);
	if (input == NULL)
		return;

	/* Makes the temporary file for the command's output. */
	output = mx_tempfile(&output_path);
	if (output == NULL) {
		fclose(input);
		unlink(input_path);
		free(input_path);
		return;
	}

	/* Fills the input file and rewinds it. */
	fwrite(draft->body.data, 1, draft->body.length, input);
	fflush(input);
	rewind(input);
	fflush(output);

	/* Runs the command with the files as its input and output. */
	status = mx_shell_run(arguments, fileno(input), fileno(output));

	/* Replaces the body with the output when the command succeeded, and says why not when it did not. */
	if (status != 0) {
		if (status > 0 && (status & 0x7f) == 0)
			fprintf(stderr, "mailx: %s: exit status %d\n", arguments, (status >> 8) & 0xff);
		else
			fprintf(stderr, "mailx: %s: did not end well\n", arguments);
	} else {
		rewind(output);
		result.data = NULL;
		result.length = 0;
		result.capacity = 0;
		mx_buf_reset(&result);
		got = fread(block, 1, sizeof(block), output);
		while (got > 0) {
			mx_buf_add(&result, block, got);
			got = fread(block, 1, sizeof(block), output);
		}

		/* Takes the output as the body. */
		mx_buf_reset(&draft->body);
		mx_buf_add(&draft->body, result.data, result.length);
		mx_buf_free(&result);
	}

	/* Gives back the temporary files. */
	fclose(input);
	fclose(output);
	unlink(input_path);
	unlink(output_path);
	free(input_path);
	free(output_path);
}

/* Sets the subject to the rest of the line. */
static void
escape_subject(
	struct mx_draft *draft,
	const char *arguments)
{
	/* Replaces the subject. */
	free(draft->subject);
	draft->subject = mx_strdup(arguments);
}

/* Inserts messages of the mailbox, which only Receive Mode can do. */
static void
escape_forward(
	struct mx_draft *draft,
	char command,
	const char *arguments)
{
	int indent;
	int all_fields;
	int status;

	/* Refuses the escape in Send Mode, which has no mailbox. */
	if (mx_receive_hooks == NULL || mx_receive_hooks->insert == NULL) {
		fprintf(stderr, "mailx: ~%c: not in Receive Mode\n", command);
		return;
	}

	/* Works out what the letter asks for: indented or not, and every header field or the usual ones. */
	indent = (command == 'm' || command == 'M');
	all_fields = (command == 'F' || command == 'M');

	/* Has Receive Mode insert the messages. */
	status = mx_receive_hooks->insert(draft, arguments, indent, all_fields);
	if (status != 0)
		fprintf(stderr, "mailx: ~%c: failed\n", command);
}

/* Gives a mail command to Receive Mode, which only it can run. */
static void
escape_command(
	char command,
	const char *arguments)
{
	int status;

	/* Refuses the escape in Send Mode. */
	if (mx_receive_hooks == NULL || mx_receive_hooks->command == NULL) {
		fprintf(stderr, "mailx: ~%c: not in Receive Mode\n", command);
		return;
	}

	/* Has Receive Mode run the command. */
	status = mx_receive_hooks->command(arguments);
	if (status != 0)
		fprintf(stderr, "mailx: ~%c: failed\n", command);
}

/* Appends everything in a stream to the body, ended by a newline, and counts its lines and bytes. */
static void
read_stream_into_body(
	struct mx_draft *draft,
	FILE *stream,
	size_t *lines,
	size_t *bytes)
{
	char block[4096];
	size_t got;
	size_t index;
	char last;

	/* Reads the stream a block at a time, counting. */
	*lines = 0;
	*bytes = 0;
	last = '\n';
	got = fread(block, 1, sizeof(block), stream);
	while (got > 0) {
		mx_buf_add(&draft->body, block, got);
		*bytes += got;
		for (index = 0;
		     index < got;
		     index++) {
			if (block[index] == '\n')
				(*lines)++;
		}

		/* Remembers the last byte, to know whether the text ended with a newline. */
		last = block[got - 1];
		got = fread(block, 1, sizeof(block), stream);
	}

	/* Ends the last line when the stream did not, and counts it. */
	if (last != '\n') {
		mx_buf_add(&draft->body, "\n", 1);
		(*lines)++;
	}
}

/* Joins the addresses of a list with a comma and a blank between them. */
static void
joined_addresses(
	const struct mx_list *list,
	struct mx_buf *out)
{
	size_t index;

	/* Writes each address after a separator, but the first. */
	for (index = 0;
	     index < list->count;
	     index++) {
		if (index > 0)
			mx_buf_addstr(out, ", ");

		/* Writes one address. */
		mx_buf_addstr(out, list->item[index]);
	}
}

/*
 * Asks for the subject before the body is read.
 *
 * The interrupt key does here what it does in the text and at the copy
 * questions: with ignore set the question is asked again, and otherwise a
 * second interrupt with no answer between them gives the message up.  Gives
 * LINE_CONTINUE or LINE_ABORT_SAVE.
 */
static enum line_action
ask_subject(
	struct mx_draft *draft)
{
	char *answer;
	int interrupt_seen;
	int ignoring;

	/* Asks until an interrupt does not cut the question short. */
	interrupt_seen = 0;
	answer = read_answer("Subject: ");
	while (interrupted) {
		/* The interrupt is handled here, and is not seen again by what reads next. */
		interrupted = 0;
		free(answer);

		/* A second interrupt gives the message up. */
		ignoring = (mx_var_get("ignore") != NULL);
		if (interrupt_seen && !ignoring)
			return LINE_ABORT_SAVE;

		/* With ignore set, drops the answer being typed; otherwise asks for another interrupt. */
		if (ignoring) {
			fputs("@\n", stdout);
		} else {
			fputs("(Interrupt -- one more to kill letter)\n", stdout);
			interrupt_seen = 1;
		}

		/* Asks again. */
		answer = read_answer("Subject: ");
	}

	/* Keeps the subject when one was given. */
	if (answer != NULL)
		draft->subject = answer;

	/* Succeeded: the question was answered, or left with an end of file. */
	return LINE_CONTINUE;
}

/*
 * Asks for a list of copies at the end of a message.
 *
 * The interrupt key does here what it does in the text: with ignore set the
 * question is asked again, and otherwise a second interrupt with no answer
 * between them gives the message up, to be saved.  Gives LINE_SEND or
 * LINE_ABORT_SAVE.
 */
static enum line_action
ask_copies(
	const char *label,
	struct mx_list *list)
{
	int interrupt_seen;
	int ignoring;

	/* Asks until an interrupt does not cut the question short. */
	interrupt_seen = 0;
	prompt_for_list(label, list);
	while (interrupted) {
		/* The interrupt is handled here, and is not seen again by what reads next. */
		interrupted = 0;

		/* A second interrupt gives the message up. */
		ignoring = (mx_var_get("ignore") != NULL);
		if (interrupt_seen && !ignoring)
			return LINE_ABORT_SAVE;

		/* With ignore set, drops the answer being typed; otherwise asks for another interrupt. */
		if (ignoring) {
			fputs("@\n", stdout);
		} else {
			fputs("(Interrupt -- one more to kill letter)\n", stdout);
			interrupt_seen = 1;
		}

		/* Asks again. */
		prompt_for_list(label, list);
	}

	/* Succeeded: the question was answered, or left with an end of file. */
	return LINE_SEND;
}

/* Asks for a list of addresses, showing the present ones, and replaces the list by the answer if it is not empty. */
static void
prompt_for_list(
	const char *label,
	struct mx_list *list)
{
	struct mx_buf shown;
	char *answer;

	/* Makes the question: the label and the present value. */
	shown.data = NULL;
	shown.length = 0;
	shown.capacity = 0;
	mx_buf_reset(&shown);
	mx_buf_addstr(&shown, label);
	joined_addresses(list, &shown);

	/* Asks. */
	answer = read_answer(shown.data);
	mx_buf_free(&shown);
	if (answer == NULL)
		return;

	/* An empty answer leaves the list as it is. */
	if (answer[0] == '\0') {
		free(answer);
		return;
	}

	/* Replaces the list by the addresses in the answer. */
	mx_list_free(list);
	mx_address_parse(answer, list);
	free(answer);
}

/* Writes a prompt and reads a line of answer, without its newline; gives NULL at the end of the input or an interrupt. */
static char *
read_answer(
	const char *prompt)
{
	char *line;
	char *answer;
	size_t capacity;
	ssize_t got;

	/* Writes the prompt.  Only an interrupt from here on belongs to this question. */
	interrupted = 0;
	fputs(prompt, stdout);
	fflush(stdout);

	/* Reads the answer. */
	line = NULL;
	capacity = 0;
	got = getline(&line, &capacity, collect_input);

	/* An end typed here ends the answer, with text before it or without, and not the message after it. */
	clearerr(collect_input);
	if (got < 0 || interrupted) {
		free(line);
		return NULL;
	}

	/* Takes the newline off and keeps the answer. */
	strip_newline(line, &got);
	answer = mx_strdup(line);
	free(line);

	/* Succeeded: the caller owns the answer. */
	return answer;
}

/* Writes a header field with a list of addresses, if the list has any. */
static void
print_list_field(
	FILE *out,
	const char *label,
	const struct mx_list *list)
{
	struct mx_buf joined;

	/* Writes nothing for an empty list. */
	if (list->count == 0)
		return;

	/* Writes the field. */
	joined.data = NULL;
	joined.length = 0;
	joined.capacity = 0;
	mx_buf_reset(&joined);
	joined_addresses(list, &joined);
	fprintf(out, "%s: %s\n", label, joined.data);
	mx_buf_free(&joined);
}
