/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The small Forth of the boot loader's command line: its public functions,
 * the reading of lines and of the text given to evaluate, words and numbers,
 * definitions, flow words, the loader's commands and errors.
 *
 * A step reads one word or runs one cell of code.  All that a run needs is
 * in the interpreter, so it can stop after any step, and nothing recurses in
 * C: a word of the person's is run through the return stack, and a piece of
 * text given to evaluate is one more source on a stack of sources.
 *
 * A definition that is not finished stands after the kept code and text; an
 * error puts the used counts back, so it costs no room.  Flow words outside
 * a definition make a nameless one, which runs when its last word closes and
 * whose room is given back when the line is over.
 */

#include "bootloader/common/ok-forth-internal.h"

/* The most bytes a step writes. */
#define OK_STEP_OUT_MAX 80U

/* The most bytes of a message given to zbl_ok_forth_refuse(). */
#define OK_MESSAGE_MAX 64U

/* What zbl_ok_forth_stop() says. */
#define OK_STOPPED_TEXT "Stopped."

static void message_write(struct zbl_ok_forth *forth, const char *message);
static void text_write(struct zbl_ok_forth *forth, const char *text, size_t length);
static void string_write(struct zbl_ok_forth *forth, const char *string);
static void name_write(struct zbl_ok_forth *forth, const char *name, size_t length);
static void line_end(struct zbl_ok_forth *forth);
static int word_next(struct zbl_ok_source *source, const char **word, size_t *length);
static int separator(char byte);
static char lower(char byte);
static int name_equal(const char *word, size_t length, const char *name);
static int digit_value(char byte);
static int number_read(const char *word, size_t length, unsigned base, int64_t *number);
static int word_find(const struct zbl_ok_forth *forth, const char *word, size_t length);
static int builtin_find(const char *word, size_t length);
static int command_find(const struct zbl_ok_forth *forth, const char *word, size_t length);
static void word_do(struct zbl_ok_forth *forth, const char *word, size_t length);
static void user_do(struct zbl_ok_forth *forth, unsigned index);
static void builtin_do(struct zbl_ok_forth *forth, const struct ok_forth_builtin *builtin, const char *word, size_t length);
static void number_do(struct zbl_ok_forth *forth, int64_t number);
static void command_do(struct zbl_ok_forth *forth, unsigned command);
static void read_do(struct zbl_ok_forth *forth, unsigned which, const char *word, size_t length);
static int code_room(struct zbl_ok_forth *forth, uint32_t cells);
static void code_put(struct zbl_ok_forth *forth, int64_t cell);
static void emit_one(struct zbl_ok_forth *forth, unsigned kind);
static void emit_two(struct zbl_ok_forth *forth, unsigned kind, int64_t operand);
static int text_store(struct zbl_ok_forth *forth, const char *bytes, size_t length, uint32_t *offset);
static void compile_open(struct zbl_ok_forth *forth, unsigned kind);
static int name_new(struct zbl_ok_forth *forth, const char **name, size_t *length);
static void name_warn(struct zbl_ok_forth *forth, const char *name, size_t length);
static void word_store(struct zbl_ok_forth *forth, const char *name, size_t length, enum zbl_ok_word_kind kind);
static void definition_open(struct zbl_ok_forth *forth, const char *word, size_t length);
static void definition_close(struct zbl_ok_forth *forth, const char *word, size_t length);
static void constant_make(struct zbl_ok_forth *forth, enum zbl_ok_word_kind kind, const char *word, size_t length);
static void to_word(struct zbl_ok_forth *forth);
static void recurse_word(struct zbl_ok_forth *forth, const char *word, size_t length);
static void flow_word(struct zbl_ok_forth *forth, unsigned which, const char *word, size_t length);
static int control_push(struct zbl_ok_forth *forth, unsigned kind, uint32_t code);
static void flow_open(struct zbl_ok_forth *forth, unsigned which);
static void flow_close(struct zbl_ok_forth *forth, unsigned which, const char *word, size_t length);
static void temporary_run(struct zbl_ok_forth *forth);
static void string_word(struct zbl_ok_forth *forth, int print);
static void number_word(struct zbl_ok_forth *forth, unsigned base);
static void comment_word(struct zbl_ok_forth *forth, int whole_line);

/*
 * Empties the interpreter.
 *
 * The caller keeps the commands for as long as the interpreter is used.
 */
void
zbl_ok_forth_init(
	struct zbl_ok_forth *forth,
	const struct zbl_ok_command *commands,
	unsigned command_count)
{
	uint32_t index;

	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return;

	/* Takes the loader's commands. */
	forth->commands = commands;
	forth->command_count = command_count;
	if (commands == 0)
		forth->command_count = 0;

	/* Empties the stacks and the dictionary. */
	forth->depth = 0;
	forth->return_depth = 0;
	forth->code_used = 0;
	forth->code_kept = 0;
	forth->text_used = 0;
	forth->text_kept = 0;
	forth->word_count = 0;

	/* Clears the text storage, which a number typed by hand may point into. */
	for (index = 0; index < ZBL_OK_TEXT_MAX; index++)
		forth->text[index] = 0;

	/* Leaves nothing being read, compiled or run. */
	forth->line[0] = 0;
	forth->source_depth = 0;
	forth->compiling = OK_COMPILING_NONE;
	forth->compile_start = 0;
	forth->control_depth = 0;
	forth->place = ZBL_OK_NOWHERE;
	forth->base = 16;

	/* Leaves no output and no command. */
	forth->pending = OK_PENDING_NONE;
	forth->pending_offset = 0;
	forth->pending_length = 0;
	forth->command_set = 0;
	forth->command = 0;
	forth->argument.bytes = 0;
	forth->argument.length = 0;
	forth->out_length = 0;
	forth->out_open = 0;
}

/*
 * Gives the next line to an interpreter that is ready.
 *
 * The line is copied; what is past its limit is dropped.  A call for an
 * interpreter that still has something to do is ignored.
 */
void
zbl_ok_forth_line(
	struct zbl_ok_forth *forth,
	const char *line,
	size_t length)
{
	size_t index;

	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return;

	/* Ignores a line while the last one is not over. */
	if (forth->source_depth != 0 ||
	    forth->place != ZBL_OK_NOWHERE ||
	    forth->command_set != 0 ||
	    forth->pending != OK_PENDING_NONE)
		return;

	/* Takes no more than the line can hold. */
	if (line == 0)
		length = 0;
	if (length > ZBL_OK_LINE_MAX)
		length = ZBL_OK_LINE_MAX;

	/* Copies the line. */
	for (index = 0; index < length; index++)
		forth->line[index] = line[index];
	forth->line[length] = 0;

	/* The caller has ended the row of the line before. */
	forth->out_open = 0;

	/* Makes the line the source to read. */
	forth->sources[0].bytes = forth->line;
	forth->sources[0].length = length;
	forth->sources[0].position = 0;
	forth->sources[0].back = ZBL_OK_NOWHERE;
	forth->source_depth = 1;
}

/*
 * Goes on for at most a number of steps.
 *
 * It returns as soon as there is something for the caller to do.  Whatever
 * it returns, when text is waiting it returns ZBL_OK_OUTPUT, so that a loop
 * shows what it writes and the output of a command comes after what was
 * written before it.
 */
enum zbl_ok_state
zbl_ok_forth_step(
	struct zbl_ok_forth *forth,
	unsigned steps)
{
	const char *word;
	size_t length;
	unsigned cell;
	int busy;
	int read;

	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return ZBL_OK_READY;

	/* Does one thing at a time until the caller is needed. */
	for (;;) {
		/* Keeps room for what one step writes. */
		if (forth->out_length > ZBL_OK_OUT_MAX - OK_STEP_OUT_MAX)
			return ZBL_OK_OUTPUT;

		/* Writes the rest of a long output before anything else. */
		if (forth->pending != OK_PENDING_NONE) {
			ok_forth_pending_write(forth);
			continue;
		}

		/* Hands a command over, after the text written before it. */
		if (forth->command_set != 0) {
			if (forth->out_length != 0)
				return ZBL_OK_OUTPUT;
			forth->command_set = 0;
			return ZBL_OK_COMMAND;
		}

		/* Stops when the steps ran out while something is left. */
		busy = 0;
		if (forth->place != ZBL_OK_NOWHERE || forth->source_depth != 0)
			busy = 1;
		if (busy && steps == 0) {
			if (forth->out_length != 0)
				return ZBL_OK_OUTPUT;
			return ZBL_OK_RUNNING;
		}

		/* Runs the next cell of code; the place moves on before it runs. */
		if (forth->place != ZBL_OK_NOWHERE) {
			steps--;
			cell = (unsigned)forth->code[forth->place];
			forth->place++;
			ok_forth_cell_run(forth, cell);
			continue;
		}

		/* Ends the line when nothing is left to read. */
		if (forth->source_depth == 0) {
			line_end(forth);
			if (forth->out_length != 0)
				return ZBL_OK_OUTPUT;
			return ZBL_OK_READY;
		}

		/* Reads a word, or goes back to the code that asked for this text. */
		read = word_next(&forth->sources[forth->source_depth - 1], &word, &length);
		if (!read) {
			forth->source_depth--;
			forth->place = forth->sources[forth->source_depth].back;
			continue;
		}

		steps--;
		word_do(forth, word, length);
	}
}

/*
 * Returns the text to show.
 */
struct zbl_ok_text
zbl_ok_forth_output(
	const struct zbl_ok_forth *forth)
{
	struct zbl_ok_text text;

	/* Answers an empty text without an interpreter. */
	text.bytes = 0;
	text.length = 0;
	if (forth == 0)
		return text;

	/* Succeeded: the text is what is waiting. */
	text.bytes = forth->out;
	text.length = forth->out_length;
	return text;
}

/*
 * Takes away the bytes of the output the caller has shown.
 */
void
zbl_ok_forth_taken(
	struct zbl_ok_forth *forth,
	size_t length)
{
	size_t index;

	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return;

	/* A longer length means all of it. */
	if (length > forth->out_length)
		length = forth->out_length;

	/* Moves the rest to the front. */
	for (index = length; index < forth->out_length; index++)
		forth->out[index - length] = forth->out[index];
	forth->out_length -= length;
}

/*
 * Returns the number of the command to do and stores the text after it.
 */
unsigned
zbl_ok_forth_command(
	const struct zbl_ok_forth *forth,
	struct zbl_ok_text *argument)
{
	/* Answers an empty text without an interpreter. */
	if (forth == 0) {
		/* Stores it where the caller asked. */
		if (argument != 0) {
			argument->bytes = 0;
			argument->length = 0;
		}

		return 0;
	}

	/* Stores the text of the command. */
	if (argument != 0) {
		argument->bytes = forth->argument.bytes;
		argument->length = forth->argument.length;
	}

	/* Succeeded: reports which command it is. */
	return forth->command;
}

/*
 * Drops all that is left to do and writes a message, or nothing for NULL.
 */
void
zbl_ok_forth_refuse(
	struct zbl_ok_forth *forth,
	const char *message)
{
	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return;

	/* Drops the work and says why. */
	ok_forth_abort(forth);
	if (message != 0)
		message_write(forth, message);
}

/*
 * Drops all that is left to do because the person stopped it.
 */
void
zbl_ok_forth_stop(
	struct zbl_ok_forth *forth)
{
	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return;

	/* Drops the work and says that it was stopped. */
	ok_forth_abort(forth);
	message_write(forth, OK_STOPPED_TEXT);
}

/*
 * Tells whether a definition is open, so that the prompt is another one.
 */
int
zbl_ok_forth_compiling(
	const struct zbl_ok_forth *forth)
{
	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return 0;

	/* A nameless definition counts too. */
	if (forth->compiling != OK_COMPILING_NONE)
		return 1;

	/* Nothing is open. */
	return 0;
}

/*
 * Returns the name of a word by its number, or NULL after the last.
 *
 * The person's words come first, the newest before the older ones, then the
 * built-in words and then the commands.  A word being made is not among them.
 */
const char *
zbl_ok_forth_name(
	const struct zbl_ok_forth *forth,
	unsigned index)
{
	/* Refuses a call without its interpreter. */
	if (forth == 0)
		return 0;

	/* The person's words, the newest first. */
	if (index < forth->word_count)
		return forth->words[forth->word_count - 1 - index].name;
	index -= forth->word_count;

	/* Then the built-in words. */
	if (index < ok_forth_builtin_count)
		return ok_forth_builtins[index].name;
	index -= ok_forth_builtin_count;

	/* Then the commands of the loader. */
	if (index < forth->command_count)
		return forth->commands[index].name;

	/* There is no more name. */
	return 0;
}

/* Drops all that is left to do, without a message. */
void
ok_forth_abort(
	struct zbl_ok_forth *forth)
{
	/* Empties the stacks. */
	forth->depth = 0;
	forth->return_depth = 0;

	/* Forgets what was being read and run. */
	forth->source_depth = 0;
	forth->place = ZBL_OK_NOWHERE;
	forth->pending = OK_PENDING_NONE;
	forth->command_set = 0;

	/* Gives back the room of an unfinished definition. */
	forth->compiling = OK_COMPILING_NONE;
	forth->control_depth = 0;
	forth->code_used = forth->code_kept;
	forth->text_used = forth->text_kept;
}

/* Says what went wrong and drops all that is left to do. */
void
ok_forth_error(
	struct zbl_ok_forth *forth,
	const char *message)
{
	/* Drops the work, then writes the message on a line of its own. */
	ok_forth_abort(forth);
	if (forth->out_open != 0)
		ok_forth_put(forth, '\n');
	string_write(forth, message);
	ok_forth_put(forth, '\n');
}

/* Says what went wrong with a name and drops all that is left to do. */
void
ok_forth_error_name(
	struct zbl_ok_forth *forth,
	const char *name,
	size_t length,
	const char *suffix)
{
	/* Drops the work, then writes the name and what is wrong with it. */
	ok_forth_abort(forth);
	if (forth->out_open != 0)
		ok_forth_put(forth, '\n');
	name_write(forth, name, length);
	string_write(forth, suffix);
	ok_forth_put(forth, '\n');
}

/* Puts a number on the data stack; 0 when it was full, which is an error. */
int
ok_forth_push(
	struct zbl_ok_forth *forth,
	int64_t number)
{
	/* Refuses a number the stack has no room for. */
	if (forth->depth >= ZBL_OK_STACK_MAX) {
		ok_forth_error(forth, "Stack Overflow");
		return 0;
	}

	/* Puts it on top. */
	forth->stack[forth->depth] = number;
	forth->depth++;

	/* Succeeded: the number is on the stack. */
	return 1;
}

/* Takes a number from the data stack; 0 when it was empty, which is an error. */
int
ok_forth_pop(
	struct zbl_ok_forth *forth,
	int64_t *number)
{
	/* Refuses to take from an empty stack. */
	if (forth->depth == 0) {
		ok_forth_error(forth, "Stack Underflow");
		return 0;
	}

	/* Takes the top one. */
	forth->depth--;
	*number = forth->stack[forth->depth];

	/* Succeeded: the number is taken. */
	return 1;
}

/* Puts an entry on the return stack; 0 when it was full, which is an error. */
int
ok_forth_return_push(
	struct zbl_ok_forth *forth,
	enum zbl_ok_return_kind kind,
	uint32_t code,
	int64_t value,
	int64_t limit)
{
	struct zbl_ok_return *entry;

	/* Refuses an entry the stack has no room for. */
	if (forth->return_depth >= ZBL_OK_RETURN_MAX) {
		ok_forth_error(forth, "Return Stack Overflow");
		return 0;
	}

	/* Fills the entry. */
	entry = &forth->returns[forth->return_depth];
	entry->kind = kind;
	entry->code = code;
	entry->value = value;
	entry->limit = limit;
	forth->return_depth++;

	/* Succeeded: the entry is on the stack. */
	return 1;
}

/* Writes one byte, a '?' for one that cannot be shown. */
void
ok_forth_put(
	struct zbl_ok_forth *forth,
	char byte)
{
	unsigned char code;

	/* Writes only what the screen can show. */
	code = (unsigned char)byte;
	if (byte != '\n' && (code < 0x20U || code > 0x7eU))
		byte = '?';

	/* The room was kept for every step, so a full buffer drops the byte. */
	if (forth->out_length >= ZBL_OK_OUT_MAX)
		return;
	forth->out[forth->out_length] = byte;
	forth->out_length++;

	/* A line is open until its end is written. */
	forth->out_open = 1;
	if (byte == '\n')
		forth->out_open = 0;
}

/* Writes a message of the caller on a line of its own, making room in the buffer for it. */
static void
message_write(
	struct zbl_ok_forth *forth,
	const char *message)
{
	size_t length;
	size_t needed;

	/* Measures the message, which is cut at its limit. */
	for (length = 0; length < OK_MESSAGE_MAX; length++) {
		/* The end of the message is found. */
		if (message[length] == 0)
			break;
	}

	/* Drops what was not shown yet when the message and its two line ends would not fit. */
	needed = length + 2;
	if (forth->out_length > ZBL_OK_OUT_MAX - needed) {
		forth->out_length = ZBL_OK_OUT_MAX - needed;
		forth->out_open = 1;

		/* What is left may end a line. */
		if (forth->out[forth->out_length - 1] == '\n')
			forth->out_open = 0;
	}

	/* Writes the message. */
	if (forth->out_open != 0)
		ok_forth_put(forth, '\n');
	text_write(forth, message, length);
	ok_forth_put(forth, '\n');
}

/* Writes a number of bytes. */
static void
text_write(
	struct zbl_ok_forth *forth,
	const char *text,
	size_t length)
{
	size_t index;

	/* Writes each byte. */
	for (index = 0; index < length; index++)
		ok_forth_put(forth, text[index]);
}

/* Writes a string that ends with a NUL. */
static void
string_write(
	struct zbl_ok_forth *forth,
	const char *string)
{
	size_t index;

	/* Writes each byte. */
	for (index = 0; string[index] != 0; index++)
		ok_forth_put(forth, string[index]);
}

/* Writes a name, cut after its limit with "..." at the cut. */
static void
name_write(
	struct zbl_ok_forth *forth,
	const char *name,
	size_t length)
{
	/* A name within the limit is written whole. */
	if (length <= ZBL_OK_NAME_MAX) {
		text_write(forth, name, length);
		return;
	}

	/* A longer one is cut. */
	text_write(forth, name, ZBL_OK_NAME_MAX);
	string_write(forth, "...");
}

/* Gives back the room of temporary definitions when a line is over. */
static void
line_end(
	struct zbl_ok_forth *forth)
{
	/* An open definition goes on in the next line, so its room stays taken. */
	if (forth->compiling != OK_COMPILING_NONE)
		return;

	/* Gives back the code and text of the line and empties the return stack. */
	forth->code_used = forth->code_kept;
	forth->text_used = forth->text_kept;
	forth->return_depth = 0;
}

/* Finds the next word of a source; 0 when there is none. */
static int
word_next(
	struct zbl_ok_source *source,
	const char **word,
	size_t *length)
{
	size_t start;
	int blank;

	/* Skips the blanks before the word. */
	while (source->position < source->length) {
		blank = separator(source->bytes[source->position]);
		if (!blank)
			break;
		source->position++;
	}

	/* Refuses a source with no more words. */
	if (source->position >= source->length)
		return 0;

	/* Takes bytes up to the next blank, which stays unread. */
	start = source->position;
	while (source->position < source->length) {
		blank = separator(source->bytes[source->position]);
		if (blank)
			break;
		source->position++;
	}

	*word = source->bytes + start;
	*length = source->position - start;

	/* Succeeded: a word was found. */
	return 1;
}

/* Tells whether a byte separates words: a space and every byte below it. */
static int
separator(
	char byte)
{
	/* The bytes above the space are never blanks, whatever the sign of char. */
	if ((unsigned char)byte <= 0x20U)
		return 1;

	/* It is part of a word. */
	return 0;
}

/* Turns an ASCII capital into its small letter. */
static char
lower(
	char byte)
{
	/* Only the capitals change. */
	if (byte >= 'A' && byte <= 'Z')
		return (char)(byte - 'A' + 'a');

	/* Any other byte stays. */
	return byte;
}

/* Tells whether a word is a name, without looking at the case of letters. */
static int
name_equal(
	const char *word,
	size_t length,
	const char *name)
{
	size_t index;
	char first;
	char second;

	/* Compares byte by byte while the name goes on. */
	for (index = 0; index < length; index++) {
		if (name[index] == 0)
			return 0;
		first = lower(word[index]);
		second = lower(name[index]);
		if (first != second)
			return 0;
	}

	/* A longer name is another one. */
	if (name[length] != 0)
		return 0;

	/* Succeeded: they are the same name. */
	return 1;
}

/* Returns the value of a digit of any base, or -1. */
static int
digit_value(
	char byte)
{
	/* The digits are followed by the letters. */
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;

	/* It is no digit. */
	return -1;
}

/* Reads a word as a number in a base; 0 when it is none, also when it is too large. */
static int
number_read(
	const char *word,
	size_t length,
	unsigned base,
	int64_t *number)
{
	uint64_t magnitude;
	size_t index;
	int negative;
	int digit;

	/* One leading '-' makes the number negative. */
	negative = 0;
	index = 0;
	if (length > 1 && word[0] == '-') {
		negative = 1;
		index = 1;
	}

	/* A '-' alone or nothing is no number. */
	if (index >= length || word[index] == '-')
		return 0;

	/* Takes the digits, which must fit 64 bits without a sign. */
	magnitude = 0;
	for (; index < length; index++) {
		digit = digit_value(word[index]);
		if (digit < 0 || (unsigned)digit >= base)
			return 0;
		if (magnitude > (UINT64_MAX - (uint64_t)digit) / base)
			return 0;
		magnitude = magnitude * base + (uint64_t)digit;
	}

	/* A negative number wraps around. */
	if (negative)
		magnitude = 0 - magnitude;
	*number = (int64_t)magnitude;

	/* Succeeded: the word is a number. */
	return 1;
}

/* Returns the number of the person's newest word of a name, or -1. */
static int
word_find(
	const struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	unsigned index;
	int same;

	/* Looks from the newest word back. */
	for (index = forth->word_count; index > 0; index--) {
		same = name_equal(word, length, forth->words[index - 1].name);
		if (same)
			return (int)(index - 1);
	}

	/* No word of the person has the name. */
	return -1;
}

/* Returns the row of the built-in word of a name, or -1. */
static int
builtin_find(
	const char *word,
	size_t length)
{
	unsigned index;
	int same;

	/* Looks through the table. */
	for (index = 0; index < ok_forth_builtin_count; index++) {
		same = name_equal(word, length, ok_forth_builtins[index].name);
		if (same)
			return (int)index;
	}

	/* No built-in word has the name. */
	return -1;
}

/* Returns the number of the loader's command of a name, or -1. */
static int
command_find(
	const struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	unsigned index;
	int same;

	/* Looks through the commands. */
	for (index = 0; index < forth->command_count; index++) {
		same = name_equal(word, length, forth->commands[index].name);
		if (same)
			return (int)index;
	}

	/* No command has the name. */
	return -1;
}

/* Does or compiles a word: the person's, a built-in one, a command or a number. */
static void
word_do(
	struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	int64_t number;
	int index;
	int is_number;

	/* A word of the person comes first. */
	index = word_find(forth, word, length);
	if (index >= 0) {
		user_do(forth, (unsigned)index);
		return;
	}

	/* Then a built-in word. */
	index = builtin_find(word, length);
	if (index >= 0) {
		builtin_do(forth, &ok_forth_builtins[index], word, length);
		return;
	}

	/* Then a command of the loader. */
	index = command_find(forth, word, length);
	if (index >= 0) {
		command_do(forth, (unsigned)index);
		return;
	}

	/* Then a number. */
	is_number = number_read(word, length, forth->base, &number);
	if (is_number) {
		number_do(forth, number);
		return;
	}

	/* It is none of them. */
	ok_forth_error_name(forth, word, length, " ?");
}

/* Runs or compiles a word of the person. */
static void
user_do(
	struct zbl_ok_forth *forth,
	unsigned index)
{
	const struct zbl_ok_word *word;
	int fits;
	int pushed;

	/* Takes the word. */
	word = &forth->words[index];

	/* Inside a definition it becomes part of the code. */
	if (forth->compiling != OK_COMPILING_NONE) {
		fits = code_room(forth, 2);
		if (!fits)
			return;
		/* A definition is called; a constant or a value is read. */
		if (word->kind == ZBL_OK_WORD_COLON)
			emit_two(forth, OK_CELL_CALL, word->code);
		else
			emit_two(forth, OK_CELL_VALUE, index);
		return;
	}

	/* A constant or a value is put on the stack. */
	if (word->kind != ZBL_OK_WORD_COLON) {
		ok_forth_push(forth, word->value);
		return;
	}

	/* A definition is run; its end comes back to reading. */
	pushed = ok_forth_return_push(forth, ZBL_OK_RETURN_CALL, ZBL_OK_NOWHERE, 0, 0);
	if (!pushed)
		return;
	forth->place = word->code;
}

/* Does or compiles a built-in word. */
static void
builtin_do(
	struct zbl_ok_forth *forth,
	const struct ok_forth_builtin *builtin,
	const char *word,
	size_t length)
{
	int fits;

	/* A word that acts while it is read does so anywhere. */
	if ((builtin->flags & OK_BUILTIN_READ) != 0) {
		read_do(forth, builtin->cell, word, length);
		return;
	}

	/* Inside a definition it becomes part of the code. */
	if (forth->compiling != OK_COMPILING_NONE) {
		fits = code_room(forth, 1);
		if (!fits)
			return;
		emit_one(forth, builtin->cell);
		return;
	}

	/* Some words have a meaning only inside a definition. */
	if ((builtin->flags & OK_BUILTIN_DEFINITION) != 0) {
		ok_forth_error_name(forth, word, length, " is only for a definition");
		return;
	}

	/* Outside one it runs now. */
	ok_forth_cell_run(forth, builtin->cell);
}

/* Puts a number on the stack, or compiles it. */
static void
number_do(
	struct zbl_ok_forth *forth,
	int64_t number)
{
	int fits;

	/* Inside a definition it becomes part of the code. */
	if (forth->compiling != OK_COMPILING_NONE) {
		fits = code_room(forth, 2);
		if (!fits)
			return;
		emit_two(forth, OK_CELL_NUMBER, number);
		return;
	}

	/* Outside one it goes on the stack now. */
	ok_forth_push(forth, number);
}

/* Takes the text of a command of the loader and hands the command over, or compiles it. */
static void
command_do(
	struct zbl_ok_forth *forth,
	unsigned command)
{
	struct zbl_ok_source *source;
	const char *word;
	size_t word_length;
	size_t start;
	size_t end;
	uint32_t offset;
	int takes_line;
	int blank;
	int read;
	int fits;
	int stored;

	/* Takes the source being read and what the command wants of it. */
	source = &forth->sources[forth->source_depth - 1];
	takes_line = forth->commands[command].takes_line;

	/* Finds the text: the rest of the source, or in a definition up to a ';' that stands alone. */
	start = source->position;
	end = source->position;
	if (takes_line != 0) {
		end = source->length;
		/* In a definition the text stops before the ';', which is read next. */
		if (forth->compiling != OK_COMPILING_NONE) {
			read = word_next(source, &word, &word_length);
			while (read) {
				/* A ';' that stands alone ends the text. */
				if (word_length == 1 && word[0] == ';') {
					end = (size_t)(word - source->bytes);
					break;
				}

				read = word_next(source, &word, &word_length);
			}
		}

		source->position = end;
	}

	/* Takes away the blanks around the text. */
	while (start < end) {
		blank = separator(source->bytes[start]);
		/* The text starts at the first other byte. */
		if (!blank)
			break;
		start++;
	}

	while (end > start) {
		blank = separator(source->bytes[end - 1]);
		/* The text ends after the last other byte. */
		if (!blank)
			break;
		end--;
	}

	/* Outside a definition the command is done now. */
	if (forth->compiling == OK_COMPILING_NONE) {
		forth->command_set = 1;
		forth->command = command;
		forth->argument.bytes = source->bytes + start;
		forth->argument.length = end - start;
		return;
	}

	/* Keeps the text with the definition, which outlives the line. */
	fits = code_room(forth, 4);
	if (!fits)
		return;
	stored = text_store(forth, source->bytes + start, end - start, &offset);
	if (!stored)
		return;
	emit_two(forth, OK_CELL_COMMAND, command);
	code_put(forth, offset);
	code_put(forth, (int64_t)(end - start));
}

/* Does a word that acts while it is read. */
static void
read_do(
	struct zbl_ok_forth *forth,
	unsigned which,
	const char *word,
	size_t length)
{
	/* Each of these words reads more or changes what is compiled. */
	switch (which) {
	case OK_READ_COLON:
		definition_open(forth, word, length);
		break;
	case OK_READ_SEMICOLON:
		definition_close(forth, word, length);
		break;
	case OK_READ_CONSTANT:
		constant_make(forth, ZBL_OK_WORD_CONSTANT, word, length);
		break;
	case OK_READ_VALUE:
		constant_make(forth, ZBL_OK_WORD_VALUE, word, length);
		break;
	case OK_READ_TO:
		to_word(forth);
		break;
	case OK_READ_RECURSE:
		recurse_word(forth, word, length);
		break;
	case OK_READ_STRING:
		string_word(forth, 0);
		break;
	case OK_READ_PRINT:
		string_word(forth, 1);
		break;
	case OK_READ_DECIMAL_NUMBER:
		number_word(forth, 10);
		break;
	case OK_READ_HEX_NUMBER:
		number_word(forth, 16);
		break;
	case OK_READ_LINE_COMMENT:
		comment_word(forth, 1);
		break;
	case OK_READ_COMMENT:
		comment_word(forth, 0);
		break;
	default:
		flow_word(forth, which, word, length);
		break;
	}
}

/* Tells whether the code has room for a number of cells; a full one is an error. */
static int
code_room(
	struct zbl_ok_forth *forth,
	uint32_t cells)
{
	/* Refuses what the code cannot take. */
	if (cells > ZBL_OK_CODE_MAX - forth->code_used) {
		ok_forth_error(forth, "Dictionary full");
		return 0;
	}

	/* Succeeded: the cells fit. */
	return 1;
}

/* Appends one cell; the caller has seen that it fits. */
static void
code_put(
	struct zbl_ok_forth *forth,
	int64_t cell)
{
	/* Writes it at the end of the used cells. */
	forth->code[forth->code_used] = cell;
	forth->code_used++;
}

/* Appends an instruction without operands. */
static void
emit_one(
	struct zbl_ok_forth *forth,
	unsigned kind)
{
	/* Writes the kind alone. */
	code_put(forth, kind);
}

/* Appends an instruction with one operand. */
static void
emit_two(
	struct zbl_ok_forth *forth,
	unsigned kind,
	int64_t operand)
{
	/* Writes the kind and then the operand. */
	code_put(forth, kind);
	code_put(forth, operand);
}

/* Copies bytes to the text storage and stores where; 0 when they do not fit, which is an error. */
static int
text_store(
	struct zbl_ok_forth *forth,
	const char *bytes,
	size_t length,
	uint32_t *offset)
{
	size_t index;

	/* Refuses a text the storage cannot take. */
	if (length > ZBL_OK_TEXT_MAX - forth->text_used) {
		ok_forth_error(forth, "Dictionary full");
		return 0;
	}

	/* Copies the bytes; the source may be in the storage, below the free part. */
	for (index = 0; index < length; index++)
		forth->text[forth->text_used + index] = bytes[index];
	*offset = forth->text_used;
	forth->text_used += (uint32_t)length;

	/* Succeeded: the text is kept. */
	return 1;
}

/* Starts compiling a word or a nameless definition. */
static void
compile_open(
	struct zbl_ok_forth *forth,
	unsigned kind)
{
	/* With nothing running, the code of nameless definitions that have run is free again. */
	if (forth->return_depth == 0 && forth->source_depth <= 1)
		forth->code_used = forth->code_kept;

	/* The definition starts at the end of the code with no open word. */
	forth->compiling = kind;
	forth->compile_start = forth->code_used;
	forth->control_depth = 0;
}

/* Reads the name of a word to be made; 0 when there is none that may be made, which is an error. */
static int
name_new(
	struct zbl_ok_forth *forth,
	const char **name,
	size_t *length)
{
	int read;
	int builtin;
	int command;

	/* Takes the next word as the name. */
	read = word_next(&forth->sources[forth->source_depth - 1], name, length);
	if (!read) {
		ok_forth_error(forth, "A name is missing");
		return 0;
	}

	/* Refuses a name too long to keep. */
	if (*length > ZBL_OK_NAME_MAX) {
		ok_forth_error(forth, "The name is too long");
		return 0;
	}

	/* Refuses to hide a built-in word or a command. */
	builtin = builtin_find(*name, *length);
	command = command_find(forth, *name, *length);
	if (builtin >= 0 || command >= 0) {
		ok_forth_error_name(forth, *name, *length, " is built in");
		return 0;
	}

	/* Succeeded: the name may be made. */
	return 1;
}

/* Says so when the person already has a word of a name; the new one hides it from now on. */
static void
name_warn(
	struct zbl_ok_forth *forth,
	const char *name,
	size_t length)
{
	int index;

	/* Looks for an older word of the name. */
	index = word_find(forth, name, length);
	if (index < 0)
		return;

	/* Writes the warning, which is no error. */
	name_write(forth, name, length);
	string_write(forth, " isn't unique\n");
}

/* Fills the next word of the dictionary; the caller has seen that there is room, and counts it. */
static void
word_store(
	struct zbl_ok_forth *forth,
	const char *name,
	size_t length,
	enum zbl_ok_word_kind kind)
{
	struct zbl_ok_word *word;
	size_t index;

	/* Copies the name. */
	word = &forth->words[forth->word_count];
	for (index = 0; index < length; index++)
		word->name[index] = name[index];
	word->name[length] = 0;

	/* Sets what the word is. */
	word->kind = kind;
	word->code = forth->compile_start;
	word->value = 0;
}

/* Starts a definition with its name; the word is counted when ';' closes it. */
static void
definition_open(
	struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	const char *name;
	size_t name_length;
	int named;

	/* A definition cannot hold another one. */
	if (forth->compiling != OK_COMPILING_NONE) {
		ok_forth_error_name(forth, word, length, " cannot be used in a definition");
		return;
	}

	/* Takes the name. */
	named = name_new(forth, &name, &name_length);
	if (!named)
		return;
	if (forth->word_count >= ZBL_OK_WORD_MAX) {
		ok_forth_error(forth, "Dictionary full");
		return;
	}

	name_warn(forth, name, name_length);

	/* Opens the definition of the word that is not counted yet. */
	compile_open(forth, OK_COMPILING_WORD);
	word_store(forth, name, name_length, ZBL_OK_WORD_COLON);
}

/* Closes a definition and keeps it. */
static void
definition_close(
	struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	int fits;

	/* ';' means nothing outside a definition. */
	if (forth->compiling == OK_COMPILING_NONE) {
		ok_forth_error_name(forth, word, length, " is only for a definition");
		return;
	}

	/* A nameless definition is not closed by ';', nor one with an open flow word. */
	if (forth->compiling == OK_COMPILING_TEMPORARY || forth->control_depth != 0) {
		ok_forth_error_name(forth, word, length, " does not fit here");
		return;
	}

	/* Ends the code and keeps it with the word and its texts. */
	fits = code_room(forth, 1);
	if (!fits)
		return;
	emit_one(forth, OK_CELL_EXIT);
	forth->word_count++;
	forth->code_kept = forth->code_used;
	forth->text_kept = forth->text_used;
	forth->compiling = OK_COMPILING_NONE;
}

/* Makes a constant or a value from the number on the stack. */
static void
constant_make(
	struct zbl_ok_forth *forth,
	enum zbl_ok_word_kind kind,
	const char *word,
	size_t length)
{
	const char *name;
	size_t name_length;
	int named;

	/* A definition cannot make another word. */
	if (forth->compiling != OK_COMPILING_NONE) {
		ok_forth_error_name(forth, word, length, " cannot be used in a definition");
		return;
	}

	/* Takes the name and looks for the number and the room. */
	named = name_new(forth, &name, &name_length);
	if (!named)
		return;
	if (forth->depth == 0) {
		ok_forth_error(forth, "Stack Underflow");
		return;
	}

	if (forth->word_count >= ZBL_OK_WORD_MAX) {
		ok_forth_error(forth, "Dictionary full");
		return;
	}

	name_warn(forth, name, name_length);

	/* Makes the word with the number. */
	word_store(forth, name, name_length, kind);
	forth->depth--;
	forth->words[forth->word_count].value = forth->stack[forth->depth];
	forth->word_count++;
}

/* Changes a value, now or when the definition runs. */
static void
to_word(
	struct zbl_ok_forth *forth)
{
	const char *name;
	size_t name_length;
	int64_t number;
	int index;
	int read;
	int fits;
	int taken;

	/* Takes the name of the value. */
	read = word_next(&forth->sources[forth->source_depth - 1], &name, &name_length);
	if (!read) {
		ok_forth_error(forth, "A name is missing");
		return;
	}

	index = word_find(forth, name, name_length);
	if (index < 0 || forth->words[index].kind != ZBL_OK_WORD_VALUE) {
		ok_forth_error_name(forth, name, name_length, " ?");
		return;
	}

	/* Inside a definition the value changes when it runs. */
	if (forth->compiling != OK_COMPILING_NONE) {
		fits = code_room(forth, 2);
		if (!fits)
			return;
		emit_two(forth, OK_CELL_TO, index);
		return;
	}

	/* Outside one the value takes the number on the stack now. */
	taken = ok_forth_pop(forth, &number);
	if (!taken)
		return;
	forth->words[index].value = number;
}

/* Compiles a call of the word being made. */
static void
recurse_word(
	struct zbl_ok_forth *forth,
	const char *word,
	size_t length)
{
	int fits;

	/* 'recurse' means nothing outside a definition. */
	if (forth->compiling == OK_COMPILING_NONE) {
		ok_forth_error_name(forth, word, length, " is only for a definition");
		return;
	}

	/* A nameless definition has no name to call. */
	if (forth->compiling == OK_COMPILING_TEMPORARY) {
		ok_forth_error_name(forth, word, length, " does not fit here");
		return;
	}

	/* Calls the start of the word that is being made. */
	fits = code_room(forth, 2);
	if (!fits)
		return;
	emit_two(forth, OK_CELL_CALL, forth->words[forth->word_count].code);
}

/* Compiles a flow word; outside a definition the first one starts a nameless one. */
static void
flow_word(
	struct zbl_ok_forth *forth,
	unsigned which,
	const char *word,
	size_t length)
{
	/* The words that open may start a nameless definition; the others need an open one. */
	if (which == OK_READ_IF ||
	    which == OK_READ_DO ||
	    which == OK_READ_QUESTION_DO ||
	    which == OK_READ_BEGIN) {
		if (forth->compiling == OK_COMPILING_NONE)
			compile_open(forth, OK_COMPILING_TEMPORARY);
		flow_open(forth, which);
	} else if (forth->compiling == OK_COMPILING_NONE) {
		ok_forth_error_name(forth, word, length, " does not fit here");
		return;
	} else {
		flow_close(forth, which, word, length);
	}

	/* A nameless definition runs when its last word closes; an error left nothing open. */
	if (forth->compiling == OK_COMPILING_TEMPORARY && forth->control_depth == 0)
		temporary_run(forth);
}

/* Puts an entry on the control stack; 0 when it was full, which is an error. */
static int
control_push(
	struct zbl_ok_forth *forth,
	unsigned kind,
	uint32_t code)
{
	/* Refuses one more open word than the stack holds. */
	if (forth->control_depth >= ZBL_OK_CONTROL_MAX) {
		ok_forth_error(forth, "Too deep");
		return 0;
	}

	/* Remembers the word and its place in the code. */
	forth->control[forth->control_depth].kind = kind;
	forth->control[forth->control_depth].code = code;
	forth->control_depth++;

	/* Succeeded: the word is open. */
	return 1;
}

/* Compiles 'if', 'do', '?do' and 'begin', which open a construct. */
static void
flow_open(
	struct zbl_ok_forth *forth,
	unsigned which)
{
	unsigned kind;
	unsigned instruction;
	int fits;
	int pushed;

	/* 'begin' writes nothing: its words come back to here. */
	if (which == OK_READ_BEGIN) {
		control_push(forth, OK_CONTROL_BEGIN, forth->code_used);
		return;
	}

	/* The others write a jump whose place is filled in when they close. */
	kind = OK_CONTROL_DO;
	instruction = OK_CELL_DO;
	if (which == OK_READ_IF) {
		kind = OK_CONTROL_IF;
		instruction = OK_CELL_GO_IF_ZERO;
	} else if (which == OK_READ_QUESTION_DO) {
		instruction = OK_CELL_DO_MAYBE;
	}

	/* Writes the jump and notes where its place is to be filled in. */
	fits = code_room(forth, 2);
	if (!fits)
		return;
	pushed = control_push(forth, kind, forth->code_used + 1);
	if (!pushed)
		return;
	emit_two(forth, instruction, 0);
}

/* Compiles the words that close or continue a construct, which must fit the open one. */
static void
flow_close(
	struct zbl_ok_forth *forth,
	unsigned which,
	const char *word,
	size_t length)
{
	struct zbl_ok_control *top;
	unsigned kind;
	int fits;
	int pushed;
	int matches;

	/* Takes the innermost open word. */
	top = 0;
	kind = OK_CONTROL_WHILE + 1;
	if (forth->control_depth != 0) {
		top = &forth->control[forth->control_depth - 1];
		kind = top->kind;
	}

	/* Sees that the word closes what is open. */
	matches = 0;
	switch (which) {
	case OK_READ_ELSE:
		if (kind == OK_CONTROL_IF)
			matches = 1;
		break;
	case OK_READ_THEN:
		if (kind == OK_CONTROL_IF || kind == OK_CONTROL_ELSE)
			matches = 1;
		break;
	case OK_READ_LOOP:
	case OK_READ_PLUS_LOOP:
		if (kind == OK_CONTROL_DO)
			matches = 1;
		break;
	case OK_READ_UNTIL:
	case OK_READ_AGAIN:
	case OK_READ_WHILE:
		if (kind == OK_CONTROL_BEGIN)
			matches = 1;
		break;
	case OK_READ_REPEAT:
		if (kind == OK_CONTROL_WHILE &&
		    forth->control_depth >= 2 &&
		    forth->control[forth->control_depth - 2].kind == OK_CONTROL_BEGIN)
			matches = 1;
		break;
	default:
		break;
	}

	/* Refuses a word that does not close what is open. */
	if (!matches) {
		ok_forth_error_name(forth, word, length, " does not fit here");
		return;
	}

	/* Every one of them but 'then' writes a jump. */
	if (which != OK_READ_THEN) {
		fits = code_room(forth, 2);
		if (!fits)
			return;
	}

	/* Writes the jump and fills in the places that are now known. */
	switch (which) {
	case OK_READ_ELSE:
		emit_two(forth, OK_CELL_GO, 0);
		forth->code[top->code] = forth->code_used;
		top->kind = OK_CONTROL_ELSE;
		top->code = forth->code_used - 1;
		break;
	case OK_READ_THEN:
		forth->code[top->code] = forth->code_used;
		forth->control_depth--;
		break;
	case OK_READ_LOOP:
		emit_two(forth, OK_CELL_LOOP, top->code + 1);
		forth->code[top->code] = forth->code_used;
		forth->control_depth--;
		break;
	case OK_READ_PLUS_LOOP:
		emit_two(forth, OK_CELL_LOOP_BY, top->code + 1);
		forth->code[top->code] = forth->code_used;
		forth->control_depth--;
		break;
	case OK_READ_UNTIL:
		emit_two(forth, OK_CELL_GO_IF_ZERO, top->code);
		forth->control_depth--;
		break;
	case OK_READ_AGAIN:
		emit_two(forth, OK_CELL_GO, top->code);
		forth->control_depth--;
		break;
	case OK_READ_WHILE:
		pushed = control_push(forth, OK_CONTROL_WHILE, forth->code_used + 1);
		if (!pushed)
			return;
		emit_two(forth, OK_CELL_GO_IF_ZERO, 0);
		break;
	default:
		/* 'repeat' goes back to 'begin' and 'while' leaves past it. */
		emit_two(forth, OK_CELL_GO, forth->control[forth->control_depth - 2].code);
		forth->code[top->code] = forth->code_used;
		forth->control_depth -= 2;
		break;
	}
}

/* Runs the nameless definition that has just closed. */
static void
temporary_run(
	struct zbl_ok_forth *forth)
{
	int fits;
	int pushed;

	/* Ends the code. */
	fits = code_room(forth, 1);
	if (!fits)
		return;
	emit_one(forth, OK_CELL_EXIT);
	forth->compiling = OK_COMPILING_NONE;

	/* Runs it; its end comes back to reading. */
	pushed = ok_forth_return_push(forth, ZBL_OK_RETURN_CALL, ZBL_OK_NOWHERE, 0, 0);
	if (!pushed)
		return;
	forth->place = forth->compile_start;
}

/* Reads a string up to '"' and puts it on the stack, writes it or compiles either. */
static void
string_word(
	struct zbl_ok_forth *forth,
	int print)
{
	struct zbl_ok_source *source;
	size_t start;
	size_t length;
	uint32_t offset;
	int blank;
	int fits;
	int stored;

	/* Takes the source being read. */
	source = &forth->sources[forth->source_depth - 1];

	/* The one blank after the word is not part of the string. */
	if (source->position < source->length) {
		blank = separator(source->bytes[source->position]);
		/* A quote right after the word starts an empty string. */
		if (blank)
			source->position++;
	}

	/* Takes the bytes up to the closing quote. */
	start = source->position;
	while (source->position < source->length && source->bytes[source->position] != '"')
		source->position++;
	if (source->position >= source->length) {
		ok_forth_error(forth, "Unfinished string");
		return;
	}

	length = source->position - start;
	source->position++;

	/* Inside a definition the string is kept with it. */
	if (forth->compiling != OK_COMPILING_NONE) {
		fits = code_room(forth, 3);
		if (!fits)
			return;
		stored = text_store(forth, source->bytes + start, length, &offset);
		if (!stored)
			return;
		/* The instruction writes the string or puts it on the stack. */
		if (print)
			emit_two(forth, OK_CELL_PRINT, offset);
		else
			emit_two(forth, OK_CELL_STRING, offset);
		code_put(forth, (int64_t)length);
		return;
	}

	/* A string to write is written from where it is read. */
	if (print) {
		forth->pending = OK_PENDING_SOURCE;
		forth->pending_offset = (uint32_t)start;
		forth->pending_length = (uint32_t)length;
		return;
	}

	/* A string for the stack is kept until the line is over. */
	if (forth->depth + 2 > ZBL_OK_STACK_MAX) {
		ok_forth_error(forth, "Stack Overflow");
		return;
	}

	stored = text_store(forth, source->bytes + start, length, &offset);
	if (!stored)
		return;
	ok_forth_push(forth, offset);
	ok_forth_push(forth, (int64_t)length);
}

/* Reads the word after 'd#' or 'h#' as a number in that base. */
static void
number_word(
	struct zbl_ok_forth *forth,
	unsigned base)
{
	const char *word;
	size_t length;
	int64_t number;
	int read;
	int is_number;

	/* Takes the next word. */
	read = word_next(&forth->sources[forth->source_depth - 1], &word, &length);
	if (!read) {
		ok_forth_error(forth, "A name is missing");
		return;
	}

	is_number = number_read(word, length, base, &number);
	if (!is_number) {
		ok_forth_error_name(forth, word, length, " ?");
		return;
	}

	/* The number is used like one typed. */
	number_do(forth, number);
}

/* Skips the rest of the line for '\', or up to ')' for '('. */
static void
comment_word(
	struct zbl_ok_forth *forth,
	int whole_line)
{
	struct zbl_ok_source *source;

	/* Takes the source being read. */
	source = &forth->sources[forth->source_depth - 1];

	/* The comment to the end takes all that is left. */
	if (whole_line) {
		source->position = source->length;
		return;
	}

	/* The other one ends at ')', or at the end. */
	while (source->position < source->length && source->bytes[source->position] != ')')
		source->position++;
	/* Skips the ')' that was found. */
	if (source->position < source->length)
		source->position++;
}
