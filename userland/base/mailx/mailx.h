/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The internal interface shared by the files of the mailx utility.
 *
 * The files fall into a few groups.  util.c, vars.c, header.c and alias.c are
 * the foundation: memory, strings, the internal variables, header fields,
 * addresses and aliases.  cmd.c reads and runs commands, collect.c takes in a
 * message being typed, and send.c hands a finished message to the delivery
 * helper.  The Receive Mode files (receive.c, box.c, msglist.c, msgout.c and
 * the cmd-*.c files) read a mailbox and answer the commands about it.
 */

#ifndef MAILX_H
#define MAILX_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

/* The directory of the system mailboxes, one file per login name. */
#ifndef MAILX_SPOOL_DIR
#define MAILX_SPOOL_DIR "/var/mail"
#endif

/* The program that appends a message to system mailboxes on behalf of the sender. */
#ifndef MAILX_DELIVER_PATH
#define MAILX_DELIVER_PATH "/usr/libexec/mail-deliver"
#endif

/* The start-up file read before the user's own, unless -n is given. */
#ifndef MAILX_SYSTEM_RC
#define MAILX_SYSTEM_RC "/etc/mailx.rc"
#endif

/* The longest login name, in bytes, that mailx will deliver to. */
#define MX_LOGIN_MAX 32

/* How deeply source commands may nest. */
#define MX_SOURCE_DEPTH 8

/* How deeply if commands may nest. */
#define MX_IF_DEPTH 16

/* How deeply an alias may be expanded inside another alias. */
#define MX_ALIAS_DEPTH 16

/*
 * A growing byte string.
 *
 * The data is always ended by a NUL byte that the length does not count, so
 * it can be handed to the string functions as it is.
 */
struct mx_buf {
	char *data;
	size_t length;
	size_t capacity;
};

/*
 * A growing list of strings.
 *
 * The list owns copies of its items.
 */
struct mx_list {
	char **item;
	size_t count;
	size_t capacity;
};

/* util.c */

/* Allocates memory, ending the program with a message if there is none. */
void *mx_alloc(size_t size);

/* Resizes memory, ending the program with a message if there is none. */
void *mx_realloc(void *old, size_t size);

/* Copies a string into new memory. */
char *mx_strdup(const char *text);

/* Appends bytes to a buffer. */
void mx_buf_add(struct mx_buf *buf, const char *data, size_t length);

/* Appends a string to a buffer. */
void mx_buf_addstr(struct mx_buf *buf, const char *text);

/* Empties a buffer but keeps its memory. */
void mx_buf_reset(struct mx_buf *buf);

/* Releases the memory of a buffer. */
void mx_buf_free(struct mx_buf *buf);

/* Appends a copy of a string to a list. */
void mx_list_add(struct mx_list *list, const char *text);

/* Finds a string in a list; gives its position or -1. */
int mx_list_find(const struct mx_list *list, const char *text, int nocase);

/* Releases a list and the strings in it. */
void mx_list_free(struct mx_list *list);

/* Compares strings, ignoring the case of ASCII letters. */
int mx_casecmp(const char *a, const char *b);

/* Compares at most a number of bytes of two strings, ignoring the case of ASCII letters. */
int mx_casencmp(const char *a, const char *b, size_t length);

/* Tells whether a string holds a word, ignoring the case of ASCII letters; 1 if it does. */
int mx_casefind(const char *text, const char *word);

/* Makes a temporary file in TMPDIR or /tmp, mode 0600; the caller frees the path. */
FILE *mx_tempfile(char **path);

/* Makes a path inside the home directory; NULL if there is no home directory. */
char *mx_home_path(const char *name);

/* Turns a file name as the user typed it into a path (+folder, then shell word expansion); NULL on error. */
char *mx_expand_file(const char *name);

/* Runs a command with the shell; -1 for a descriptor means the program's own; gives the wait status or -1. */
int mx_shell_run(const char *command, int input, int output);

/* Runs the editor named by a variable, or the fallback, on a file; gives the wait status or -1. */
int mx_editor_run(const char *variable, const char *fallback, const char *path);

/* Tells whether standard input is a terminal. */
int mx_interactive(void);

/* Replaces the unescaped ! of a command with the previous command when bang is set, and remembers the result. */
const char *mx_bang_expand(const char *command);

/* vars.c */

/* Sets every variable to its default. */
void mx_var_defaults(void);

/* Takes DEAD, EDITOR, MBOX, LISTER, PAGER, SHELL and VISUAL from the environment. */
void mx_var_import_environment(void);

/* Gives the value of a variable, "" for a set Boolean, NULL if it is unset. */
const char *mx_var_get(const char *name);

/* Sets a variable; gives 0, or -1 after a diagnostic. */
int mx_var_set(const char *name, const char *value);

/* Unsets a variable; gives 0 even if it was not set. */
int mx_var_unset(const char *name);

/* Gives the value of a numeric variable, or the fallback if it is not a number of 0 or more. */
long mx_var_number(const char *name, long fallback);

/* Writes every variable that is set, one per line, in the order of the names. */
void mx_var_list(FILE *out);

/* header.c */

/* Finds a header field in the text of a header; gives 1 with its unfolded value, or 0. */
int mx_header_get(const char *header, size_t length, const char *field, struct mx_buf *value);

/* Tells whether a line starts a header field; gives 1 and the length of the field name. */
int mx_header_name(const char *line, size_t length, size_t *name_length);

/* Tells whether a line is the From line that begins a message. */
int mx_line_is_from(const char *line, size_t length);

/* Splits text into addresses and adds them to a list. */
void mx_address_parse(const char *text, struct mx_list *out);

/* Gives the address proper of a written address; the caller frees it. */
char *mx_address_bare(const char *address);

/* Gives the login name part of an address; the caller frees it. */
char *mx_address_login(const char *address);

/* Tells whether an address is for this machine; gives 0 and the login name, or -1. */
int mx_address_local(const char *address, char login[MX_LOGIN_MAX + 1]);

/* Writes a time in the form of the From line of a mailbox. */
void mx_date_ctime(time_t when, char text[32]);

/* Turns the date of a From line into the local time, to be shown; gives 0, or -1 when it is no date. */
int mx_date_local(const char *text, char shown[17]);

/* Writes a time in the form of a Date header field. */
void mx_date_rfc5322(time_t when, char text[48]);

/* Adds a header field name to the list of those not written. */
void mx_field_ignore(const char *name);

/* Adds a header field name to the list of those always written. */
void mx_field_retain(const char *name);

/* Tells whether a header field is written, by the ignore and retain lists. */
int mx_field_shown(const char *name, size_t length);

/* Writes the list of ignored or retained field names. */
void mx_field_list(FILE *out, int retained);

/* alias.c */

/* Adds addresses to an alias, making it if it is new. */
void mx_alias_add(const char *name, const struct mx_list *addresses);

/* Removes an alias. */
void mx_alias_remove(const char *name);

/* Writes one alias, or all if the name is NULL; gives 1 if the named alias does not exist. */
int mx_alias_list(FILE *out, const char *name);

/* Replaces aliases in a list of addresses. */
void mx_alias_expand(const struct mx_list *in, struct mx_list *out);

/* Adds a name to the alternate addresses of the user. */
void mx_alternate_add(const char *name);

/* Writes the alternate addresses on one line. */
void mx_alternates_list(FILE *out);

/* Tells whether an address is the user's own or one of the alternates. */
int mx_is_me(const char *address);

/* Gives the login name of the user running the program. */
const char *mx_login(void);

/* cmd.c */

/* The form of every command: its argument text and the word it was typed as; gives 0 or 1 on error. */
typedef int mx_command_fn(const char *arguments, const char *name);

/* Runs one command line; gives what the command gives, 0 for an empty line. */
int mx_command_line(const char *line, int startup);

/* Runs the commands of a file; a missing file is no error when missing_ok is set. */
int mx_source(const char *path, int startup, int missing_ok);

/* Reads the system start-up file, unless told not to, and then the user's. */
void mx_startup(int no_system_rc);

/* Splits command arguments by the quoting rules; gives 0 or -1 for a quote not closed. */
int mx_split_arguments(const char *text, struct mx_list *out);

/* Tells whether quit or exit was asked for. */
int mx_quit_pending(void);

/* Tells whether the request to end was a quit, which saves the mailbox, and not an exit. */
int mx_quit_saves(void);

/* Asks for the end of the program; save is 1 for quit and 0 for exit. */
void mx_request_quit(int save);

/* 1 when running in Receive Mode, which is what if r tests. */
extern int mx_receive_mode;

/* collect.c */

/*
 * A message being composed.
 *
 * The body is kept as typed.  The header fields the user can change while
 * typing are the subject and the three lists of addresses.
 */
struct mx_draft {
	char *subject;
	struct mx_list to;
	struct mx_list cc;
	struct mx_list bcc;
	struct mx_buf body;
};

/* How the typing of a message ended. */
enum mx_collect_result {
	MX_COLLECT_SEND,
	MX_COLLECT_ABORT_SAVE,
	MX_COLLECT_ABORT
};

/* Takes in the body of a message from a stream, with the command escapes when it is a terminal. */
enum mx_collect_result mx_collect(struct mx_draft *draft, FILE *input);

/*
 * What Receive Mode adds to composing.
 *
 * Send Mode has no hooks, so the escapes that need a mailbox are refused there.
 */
struct mx_receive_hooks {
	int (*insert)(struct mx_draft *draft, const char *msglist, int indent, int all_fields);
	int (*command)(const char *line);
};

/* The hooks of the mode in use; NULL in Send Mode. */
extern const struct mx_receive_hooks *mx_receive_hooks;

/* send.c */

/* Releases a draft. */
void mx_draft_free(struct mx_draft *draft);

/* Runs Send Mode: takes the message from standard input and delivers it; gives the exit status. */
int mx_send_main(const char *subject, int discard_empty, int argc, char **argv);

/* Delivers a draft, then records it; gives 0 if it was sent or dropped, 1 if it failed (the dead letter is kept). */
int mx_draft_send(struct mx_draft *draft, const char *record);

/* Saves a draft in the dead letter file if the variables allow it. */
int mx_dead_save(const struct mx_draft *draft);

/* Appends a message to a mailbox file in the form of the OUTPUT FILES section. */
int mx_mbox_append(const char *path, const char *message, size_t length, const char *sender);

/* Gives the file to record a sent message in, or NULL for none; the caller frees it. */
char *mx_record_path(const char *name);

/* receive.c */

/*
 * Runs Receive Mode; gives the exit status.
 *
 * The options string holds the letters of the options given (e, f, F, H, i,
 * N, n and u).  For u, argv[0] is the user; for f, argv[0] is the file when
 * one was given.
 */
int mx_receive_main(int argc, char **argv, const char *options);

/* box.c */

/* The state of a message; it decides how the message is shown and kept. */
enum mx_state {
	MX_NEW,
	MX_UNREAD,
	MX_READ,
	MX_DELETED,
	MX_PRESERVED,
	MX_SAVED
};

/* One message of the open mailbox, found in the private copy of the file. */
struct mx_message {
	off_t offset;
	size_t size;
	size_t lines;
	size_t header_size;
	enum mx_state state;
	int to_mbox;
	int was_read;
};

/* The open mailbox: a private copy of the file and what is known of its messages. */
struct mx_box {
	char *path;
	int system;
	FILE *copy;
	off_t original_size;
	struct mx_message *message;
	size_t count;
	size_t current;
	int current_shown;
	int modified;
};

/* The mailbox that is open. */
extern struct mx_box mx_box;

/* Opens a mailbox; gives 0 (also for a file that is missing or empty) or -1. */
int mx_box_open(const char *path, int system);

/* Closes the open mailbox; save is 1 for quit and 0 for exit. */
int mx_box_close(int save);

/* Gives the whole text of a message, From line included. */
int mx_box_text(size_t index, struct mx_buf *out);

/* Gives the value of one header field of a message. */
int mx_box_header(size_t index, const char *field, struct mx_buf *value);

/* Gives the address a header summary shows for a message; the caller frees it. */
char *mx_box_author(size_t index);

/* Makes a message the current one. */
void mx_box_set_current(size_t index);

/* Marks a new or unread message as read. */
void mx_box_mark_read(size_t index);

/* Gives the path of the system mailbox of a user; the caller frees it. */
char *mx_system_mailbox(const char *user);

/* msglist.c */

/* Select the deleted messages rather than the others. */
#define MX_LIST_UNDELETE 1

/* Select one message only. */
#define MX_LIST_SINGLE 2

/* Reads a list of messages; gives 0 or -1 after a diagnostic. */
int mx_msglist(const char *text, int flags, size_t **out, size_t *count, const char **rest);

/* msgout.c */

/* Write every header field. */
#define MX_OUT_ALL 1

/* Write no header. */
#define MX_OUT_BODY 2

/* Write only the top lines of the body. */
#define MX_OUT_TOP 4

/* Do not write the "Message N:" line. */
#define MX_OUT_NOLABEL 8

/* Writes a message, each line after a prefix. */
int mx_message_write(FILE *out, size_t index, int how, const char *prefix);

/* Opens the pager when the output is long enough, else gives standard output. */
FILE *mx_pager_open(size_t lines);

/* Closes what mx_pager_open gave. */
void mx_pager_close(FILE *out);

/* Writes the header summary line of a message. */
void mx_summary_line(FILE *out, size_t index);

/* Gives the page of header summaries that holds a message. */
int mx_summary_page(size_t index);

/* cmd-box.c, cmd-msg.c and cmd-compose.c: the commands, all of the form mx_command_fn. */
mx_command_fn mx_cmd_quit, mx_cmd_exit, mx_cmd_file, mx_cmd_folders, mx_cmd_headers, mx_cmd_from,
    mx_cmd_scroll, mx_cmd_number, mx_cmd_print, mx_cmd_delete, mx_cmd_undelete, mx_cmd_hold,
    mx_cmd_mbox, mx_cmd_touch, mx_cmd_next;
mx_command_fn mx_cmd_top, mx_cmd_dp, mx_cmd_save, mx_cmd_copy, mx_cmd_write, mx_cmd_pipe,
    mx_cmd_size, mx_cmd_edit, mx_cmd_shell_command, mx_cmd_shell, mx_cmd_help, mx_cmd_list;
mx_command_fn mx_cmd_mail, mx_cmd_reply, mx_cmd_followup;

/* The hooks Receive Mode gives the composing of a message. */
extern const struct mx_receive_hooks mx_compose_hooks;

#endif
