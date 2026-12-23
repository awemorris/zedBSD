/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Word expansion (POSIX.1-2024 XSH wordexp and wordfree).
 *
 * wordexp does not expand words itself.  It checks the text for the
 * characters and expansions that the standard refuses, then runs the shell
 * (/bin/sh) as a child with the text as one argument and reads back the words
 * the shell made.  The text is never part of the shell's script: it is the
 * argument "$1" that the script evaluates, so no text can end the script and
 * start another command.
 *
 * Limits of this implementation:
 * - The check of the text before the shell runs reads $( ... ) as a command
 *   up to its closing parenthesis with a count of the parentheses inside.  A
 *   case pattern such as "a)" in the command closes the command early, and
 *   the characters after it may then be refused as WRDE_BADCHAR.
 * - $(( is always read as the start of an arithmetic expansion.  A command
 *   substitution that begins with a subshell must have a space between the
 *   two parentheses.
 * - The quotes, braces and parentheses of the text may nest 128 deep; a text
 *   that nests deeper is refused as WRDE_SYNTAX.
 * - WRDE_NOCMD is decided by the check of the text alone.  The shell does not
 *   evaluate the result of an expansion again, so a variable whose value
 *   holds "$(" runs no command.
 */

#include <errno.h>
#include <fcntl.h>
#include <paths.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

/* The wait of posix.c which is not a cancellation point. */
extern pid_t __waitpid_nocancel(pid_t pid, int *status, int options);

/* How many nested quotes, braces and parentheses the check of the text follows. */
#define WORDEXP_STACK_MAX 128

/* How many bytes of the shell's output one read takes. */
#define WORDEXP_CHUNK 512

/* The shell's exit status when it could not run (the child's exec failed). */
#define WORDEXP_EXEC_FAILED 127

/*
 * The places the check of the text can be in.
 *
 * The check keeps a stack of them, because each place reads the same byte in
 * its own way: a quote that ends one place starts another.
 */
enum wordexp_context {
	WORDEXP_TOP,
	WORDEXP_DQUOTE,
	WORDEXP_PARAM,
	WORDEXP_CMDSUB,
	WORDEXP_BACKQ,
	WORDEXP_ARITH
};

/*
 * The stack of places for one check of a text.
 *
 * It lives on the stack of wordexp_scan for the length of the check.  top is
 * the index of the place the check is in now; entry 0 is always the top level
 * of the text.  parens is the depth of the parentheses opened inside a command
 * or an arithmetic expansion.
 */
struct wordexp_stack {
	int context[WORDEXP_STACK_MAX];
	int parens[WORDEXP_STACK_MAX];
	int top;
};

/*
 * The bytes the shell has printed so far.
 *
 * It lives on the stack of wordexp_run.  data is NULL until the first byte
 * arrives; used is how many bytes it holds and capacity how many it has room
 * for.
 */
struct wordexp_buffer {
	char *data;
	size_t used;
	size_t capacity;
};

/*
 * The shell script that expands the words, without WRDE_UNDEF.
 *
 * The text arrives as $1.  The script prints the number of words and then
 * each word, every one followed by a NUL byte.  The array is not const only
 * because execve takes a char *; nothing writes to it.
 */
static char wordexp_script[] = "eval \"set -- $1\" && printf '%s\\0' \"$#\" \"$@\"";

/*
 * The shell script that expands the words, with WRDE_UNDEF.
 *
 * It is the script above with set -u in front, which makes the shell fail on
 * an unset variable.  Nothing writes to it.
 */
static char wordexp_script_undef[] = "set -u; eval \"set -- $1\" && printf '%s\\0' \"$#\" \"$@\"";

/* The name the shell is run under.  Nothing writes to it. */
static char wordexp_name[] = "sh";

/* The option that gives the shell a script.  Nothing writes to it. */
static char wordexp_option[] = "-c";

static int wordexp_push(struct wordexp_stack *stack, int context);
static int wordexp_scan(const char *words, int flags);
static int wordexp_scan_dollar(struct wordexp_stack *stack, const char *words, size_t *index, int flags);
static int wordexp_scan_plain(struct wordexp_stack *stack, const char *words, size_t *index, int byte);
static int wordexp_scan_step(struct wordexp_stack *stack, const char *words, size_t *index, int flags);
static void wordexp_child(char *const argv[], const int fds[2], int flags);
static int wordexp_append(struct wordexp_buffer *buffer, const char *bytes, size_t count);
static int wordexp_read(int descriptor, struct wordexp_buffer *buffer);
static int wordexp_run(const char *words, int flags, char **output, size_t *length, int *status_known, int *status);
static int wordexp_check_output(const char *output, size_t length, size_t *count);
static int wordexp_decode(const char *output, size_t length, int status_known, int status, int flags, size_t *count);
static int wordexp_store(const char *output, size_t count, wordexp_t *pwordexp, int flags);
static void wordexp_reset(wordexp_t *pwordexp, int flags);

/*
 * Expands a text the way the shell expands the words of a command.
 *
 * It returns 0 and the words in pwordexp, or one of the WRDE_ errors.  After
 * an error without WRDE_APPEND, pwordexp holds no words and is safe to give
 * to wordfree.
 */
int
wordexp(
	const char *words,
	wordexp_t *pwordexp,
	int flags)
{
	char *output;
	size_t length;
	size_t count;
	int status_known;
	int status;
	int error;

	/* Refuses a missing text or a missing result. */
	if (words == NULL || pwordexp == NULL)
		return WRDE_SYNTAX;

	/*
	 * Frees the words of an earlier call first; the rest of the call then
	 * works as a first call.
	 */
	if ((flags & WRDE_REUSE) != 0) {
		wordfree(pwordexp);
		flags &= ~(WRDE_REUSE | WRDE_APPEND);
	}

	/* Refuses the characters and the commands the standard does not allow. */
	error = wordexp_scan(words, flags);
	if (error != 0) {
		wordexp_reset(pwordexp, flags);
		return error;
	}

	/* Runs the shell and reads the words it prints. */
	error = wordexp_run(words, flags, &output, &length, &status_known, &status);
	if (error != 0) {
		wordexp_reset(pwordexp, flags);
		return error;
	}

	/* Decides from the shell's exit and its output whether the expansion worked. */
	error = wordexp_decode(output, length, status_known, status, flags, &count);
	if (error != 0) {
		free(output);
		wordexp_reset(pwordexp, flags);
		return error;
	}

	/* Moves the words from the shell's output into the result. */
	error = wordexp_store(output, count, pwordexp, flags);
	free(output);

	/* Reports the words that could not all be stored; the result says which were. */
	if (error != 0)
		return error;

	/* Succeeded: the result holds every word. */
	return 0;
}

/*
 * Frees the words that wordexp made.
 *
 * The result is left with no words.  errno is not changed.
 */
void
wordfree(
	wordexp_t *pwordexp)
{
	size_t index;
	int saved_errno;

	/* Keeps errno, which the standard says wordfree never changes. */
	saved_errno = errno;

	/* Does nothing for a missing result. */
	if (pwordexp == NULL)
		return;

	/* Does nothing for a result that holds no array. */
	if (pwordexp->we_wordv == NULL)
		return;

	/* Frees each word; the first we_offs entries of the array are not words. */
	for (index = 0; index < pwordexp->we_wordc; index++)
		free(pwordexp->we_wordv[pwordexp->we_offs + index]);

	/* Frees the array and leaves the result empty. */
	free(pwordexp->we_wordv);
	pwordexp->we_wordv = NULL;
	pwordexp->we_wordc = 0;

	/* Gives errno back as it was. */
	errno = saved_errno;
}

/* Puts a place on the stack, or reports that the text nests too deep. */
static int
wordexp_push(
	struct wordexp_stack *stack,
	int context)
{
	/* Refuses a text that nests deeper than the stack. */
	if (stack->top + 1 >= WORDEXP_STACK_MAX)
		return WRDE_SYNTAX;

	/* Enters the new place with no parentheses open in it. */
	stack->top++;
	stack->context[stack->top] = context;
	stack->parens[stack->top] = 0;

	/* Succeeded: the check is now in the new place. */
	return 0;
}

/*
 * Checks a text before the shell runs it.
 *
 * It returns 0, WRDE_BADCHAR for an unquoted character the standard refuses,
 * WRDE_CMDSUB for a command with WRDE_NOCMD, or WRDE_SYNTAX for an unfinished
 * quote or expansion.  Which error comes first is decided by the first byte
 * that is wrong.
 */
static int
wordexp_scan(
	const char *words,
	int flags)
{
	struct wordexp_stack stack;
	size_t index;
	int error;

	/* Starts at the top level of the text. */
	stack.top = 0;
	stack.context[0] = WORDEXP_TOP;
	stack.parens[0] = 0;

	/* Reads the text one byte or one construct at a time. */
	index = 0;
	while (words[index] != '\0') {
		error = wordexp_scan_step(&stack, words, &index, flags);
		if (error != 0)
			return error;
	}

	/* Refuses a text that ends inside a quote, a command or an expansion. */
	if (stack.top != 0)
		return WRDE_SYNTAX;

	/* Succeeded: the text is one the shell may run. */
	return 0;
}

/*
 * Reads the construct that starts with a dollar sign.
 *
 * It starts an arithmetic expansion, a command, a parameter in braces, or
 * nothing at all, and moves index past what it read.
 */
static int
wordexp_scan_dollar(
	struct wordexp_stack *stack,
	const char *words,
	size_t *index,
	int flags)
{
	int next;
	int error;

	/* Looks at the byte after the dollar sign. */
	next = (unsigned char)words[*index + 1];

	/* Starts an arithmetic expansion, which is always read before a command. */
	if (next == '(' && words[*index + 2] == '(') {
		error = wordexp_push(stack, WORDEXP_ARITH);
		if (error != 0)
			return error;

		/* Steps over the three bytes that open it. */
		*index += 3;
		return 0;
	}

	/* Starts a command, which WRDE_NOCMD refuses. */
	if (next == '(') {
		if ((flags & WRDE_NOCMD) != 0)
			return WRDE_CMDSUB;

		/* Enters the command. */
		error = wordexp_push(stack, WORDEXP_CMDSUB);
		if (error != 0)
			return error;

		/* Steps over the two bytes that open it. */
		*index += 2;
		return 0;
	}

	/* Starts a parameter in braces. */
	if (next == '{') {
		error = wordexp_push(stack, WORDEXP_PARAM);
		if (error != 0)
			return error;

		/* Steps over the two bytes that open it. */
		*index += 2;
		return 0;
	}

	/* Any other dollar sign is an ordinary byte. */
	*index += 1;
	return 0;
}

/*
 * Reads a byte that opens no quote, command or expansion.
 *
 * What the byte means depends on the place the check is in: the top level
 * refuses the characters of the shell's syntax, a parameter ends at a closing
 * brace, and a command or an arithmetic expansion counts its parentheses.
 */
static int
wordexp_scan_plain(
	struct wordexp_stack *stack,
	const char *words,
	size_t *index,
	int byte)
{
	const char *found;
	int context;
	int next;

	/* Finds the place the check is in. */
	context = stack->context[stack->top];

	/* The top level refuses the characters of the shell's syntax. */
	if (context == WORDEXP_TOP) {
		found = strchr("\n|&;<>(){}", byte);
		if (found != NULL)
			return WRDE_BADCHAR;
	}

	/* A closing brace ends a parameter in braces. */
	if (context == WORDEXP_PARAM && byte == '}')
		stack->top--;

	/* A parenthesis inside a command is counted until the one that ends it. */
	if (context == WORDEXP_CMDSUB && byte == '(') {
		stack->parens[stack->top]++;
	} else if (context == WORDEXP_CMDSUB && byte == ')') {
		if (stack->parens[stack->top] == 0)
			stack->top--;
		else
			stack->parens[stack->top]--;
	}

	/* A parenthesis inside an arithmetic expansion; two closing ones end it. */
	if (context == WORDEXP_ARITH && byte == '(') {
		stack->parens[stack->top]++;
	} else if (context == WORDEXP_ARITH && byte == ')') {
		if (stack->parens[stack->top] > 0) {
			stack->parens[stack->top]--;
		} else {
			next = (unsigned char)words[*index + 1];
			if (next != ')')
				return WRDE_SYNTAX;

			/* Steps over the first of the two closing parentheses. */
			stack->top--;
			*index += 1;
		}
	}

	/* Steps over the byte. */
	*index += 1;
	return 0;
}

/*
 * Reads one byte or one construct of the text and moves index past it.
 *
 * A backslash quotes the next byte in every place, and a backquoted command
 * has no other meaning than the backquote that ends it.  The other bytes are
 * read as the place the check is in says.
 */
static int
wordexp_scan_step(
	struct wordexp_stack *stack,
	const char *words,
	size_t *index,
	int flags)
{
	const char *closing;
	int context;
	int byte;
	int next;
	int error;
	int skips_single;

	/* Finds the byte and the place the check is in. */
	byte = (unsigned char)words[*index];
	context = stack->context[stack->top];

	/* A backslash makes the next byte an ordinary one in every place. */
	if (byte == '\\') {
		next = (unsigned char)words[*index + 1];
		if (next == '\0')
			return WRDE_SYNTAX;

		/* Steps over the backslash and the byte it quotes. */
		*index += 2;
		return 0;
	}

	/* A backquoted command ends at the next backquote and has no other meaning. */
	if (context == WORDEXP_BACKQ) {
		if (byte == '`')
			stack->top--;

		/* Steps over the byte. */
		*index += 1;
		return 0;
	}

	/* A single quote hides everything up to the next one, except where it is an ordinary byte. */
	if (byte == '\'') {
		skips_single = 0;
		if (context == WORDEXP_TOP)
			skips_single = 1;
		else if (context == WORDEXP_PARAM)
			skips_single = 1;
		else if (context == WORDEXP_CMDSUB)
			skips_single = 1;

		/* Steps over a quote that is an ordinary byte. */
		if (skips_single == 0) {
			*index += 1;
			return 0;
		}

		/* Finds the quote that ends the hidden text. */
		closing = strchr(words + *index + 1, '\'');
		if (closing == NULL)
			return WRDE_SYNTAX;

		/* Steps over the hidden text and its two quotes. */
		*index = (size_t)(closing - words) + 1;
		return 0;
	}

	/* A double quote ends the quoted text it is in, or starts one. */
	if (byte == '"') {
		if (context == WORDEXP_DQUOTE) {
			stack->top--;
		} else {
			error = wordexp_push(stack, WORDEXP_DQUOTE);
			if (error != 0)
				return error;
		}

		/* Steps over the quote. */
		*index += 1;
		return 0;
	}

	/* A dollar sign starts an expansion, or is an ordinary byte. */
	if (byte == '$') {
		error = wordexp_scan_dollar(stack, words, index, flags);
		if (error != 0)
			return error;

		/* Succeeded: index is past the construct. */
		return 0;
	}

	/* A backquote starts a command, which WRDE_NOCMD refuses. */
	if (byte == '`') {
		if ((flags & WRDE_NOCMD) != 0)
			return WRDE_CMDSUB;

		/* Enters the command. */
		error = wordexp_push(stack, WORDEXP_BACKQ);
		if (error != 0)
			return error;

		/* Steps over the backquote. */
		*index += 1;
		return 0;
	}

	/* Reads the byte as the place the check is in says. */
	error = wordexp_scan_plain(stack, words, index, byte);
	if (error != 0)
		return error;

	/* Succeeded: index is past the byte. */
	return 0;
}

/*
 * Becomes the shell, in the child process.
 *
 * It makes the pipe the shell's standard output, hides the shell's error
 * messages unless WRDE_SHOWERR is set, and runs /bin/sh.  It does not return.
 * It calls only functions that are safe in a forked child.
 */
static void
wordexp_child(
	char *const argv[],
	const int fds[2],
	int flags)
{
	int null_descriptor;
	int error;
	sigset_t empty;
	sighandler_t previous;

	/* A pipe end that is already descriptor 1 must not close on exec. */
	if (fds[1] == 1) {
		error = fcntl(1, F_SETFD, 0);
		if (error < 0)
			_exit(WORDEXP_EXEC_FAILED);
	}

	/* Makes the pipe the shell's standard output. */
	error = dup2(fds[1], 1);
	if (error < 0)
		_exit(WORDEXP_EXEC_FAILED);

	/* Hides the shell's error messages unless the caller asked for them. */
	if ((flags & WRDE_SHOWERR) == 0) {
		null_descriptor = open("/dev/null", O_WRONLY);
		if (null_descriptor < 0)
			_exit(WORDEXP_EXEC_FAILED);

		/* Makes the empty device the shell's standard error. */
		error = dup2(null_descriptor, 2);
		if (error < 0)
			_exit(WORDEXP_EXEC_FAILED);

		/* Closes the extra descriptor, unless it is the standard error itself. */
		if (null_descriptor != 2)
			close(null_descriptor);
	}

	/*
	 * Gives the shell a default SIGCHLD and an empty signal mask.
	 *
	 * An exec keeps an ignored signal and the signal mask, so a caller that
	 * ignores or blocks SIGCHLD would otherwise break the wait of the shell
	 * for the children of a command substitution.
	 */
	previous = signal(SIGCHLD, SIG_DFL);
	if (previous == SIG_ERR)
		_exit(WORDEXP_EXEC_FAILED);

	/* Starts from the empty set. */
	error = sigemptyset(&empty);
	if (error < 0)
		_exit(WORDEXP_EXEC_FAILED);

	/* Unblocks every signal. */
	error = sigprocmask(SIG_SETMASK, &empty, NULL);
	if (error < 0)
		_exit(WORDEXP_EXEC_FAILED);

	/* Runs the shell. */
	execve(_PATH_BSHELL, argv, environ);

	/* Reports that the shell could not be run. */
	_exit(WORDEXP_EXEC_FAILED);
}

/*
 * Adds bytes to the end of the shell's output, growing the buffer by doubling.
 *
 * It returns 0, or -1 when the buffer cannot grow; the buffer is then freed.
 */
static int
wordexp_append(
	struct wordexp_buffer *buffer,
	const char *bytes,
	size_t count)
{
	char *grown;
	size_t wanted;
	size_t capacity;

	/* Counts the bytes the buffer must hold afterwards. */
	wanted = buffer->used + count;
	capacity = buffer->capacity;

	/* Grows the buffer when the bytes do not fit. */
	if (wanted > capacity) {
		if (capacity == 0)
			capacity = WORDEXP_CHUNK;

		/* Doubles the room until it is enough. */
		while (capacity < wanted) {
			if (capacity > SIZE_MAX / 2)
				break;

			/* Doubles the room. */
			capacity *= 2;
		}

		/* Gives up when the room could not be counted. */
		if (capacity < wanted) {
			free(buffer->data);
			buffer->data = NULL;
			buffer->used = 0;
			buffer->capacity = 0;
			return -1;
		}

		/* Makes the room. */
		grown = realloc(buffer->data, capacity);
		if (grown == NULL) {
			free(buffer->data);
			buffer->data = NULL;
			buffer->used = 0;
			buffer->capacity = 0;
			return -1;
		}

		/* Keeps the bigger buffer. */
		buffer->data = grown;
		buffer->capacity = capacity;
	}

	/* Copies the bytes to the end. */
	memcpy(buffer->data + buffer->used, bytes, count);
	buffer->used += count;

	/* Succeeded: the bytes are in the buffer. */
	return 0;
}

/*
 * Reads everything from a descriptor into a buffer.
 *
 * It returns 0, or WRDE_NOSPACE when the buffer could not hold it all.  The
 * rest is then read and thrown away, so that the child never blocks on a full
 * pipe.
 */
static int
wordexp_read(
	int descriptor,
	struct wordexp_buffer *buffer)
{
	char chunk[WORDEXP_CHUNK];
	ssize_t got;
	int exhausted;
	int error;

	/* Reads until the writer closes the pipe. */
	exhausted = 0;
	for (;;) {
		got = read(descriptor, chunk, sizeof(chunk));

		/* Reads again after an interrupted read; any other failure ends the output. */
		if (got < 0) {
			if (errno == EINTR)
				continue;

			break;
		}

		/* The writer closed the pipe. */
		if (got == 0)
			break;

		/* Throws the bytes away when the buffer is already lost. */
		if (exhausted != 0)
			continue;

		/* Keeps the bytes. */
		error = wordexp_append(buffer, chunk, (size_t)got);
		if (error != 0)
			exhausted = 1;
	}

	/* Reports that some of the output was lost. */
	if (exhausted != 0)
		return WRDE_NOSPACE;

	/* Succeeded: the buffer holds all of the output. */
	return 0;
}

/*
 * Runs the shell on a text and reads what it prints.
 *
 * On 0, output is a buffer of length bytes (or NULL for none) that the caller
 * frees.  status_known is 0 when the exit status could not be had because the
 * caller ignores SIGCHLD, and status is the wait status otherwise.  It
 * returns WRDE_NOSPACE when the child or the buffer could not be made.
 */
static int
wordexp_run(
	const char *words,
	int flags,
	char **output,
	size_t *length,
	int *status_known,
	int *status)
{
	char *argv[6];
	struct wordexp_buffer buffer;
	int fds[2];
	pid_t pid;
	pid_t reaped;
	int error;
	int read_error;

	/* Reports nothing until the shell has run. */
	*output = NULL;
	*length = 0;
	*status_known = 0;
	*status = 0;

	/*
	 * Builds the arguments before the fork, because the child may call only
	 * a few functions.  The text is the one argument after the shell's name,
	 * and the script reads it as "$1".
	 */
	argv[0] = wordexp_name;
	argv[1] = wordexp_option;
	if ((flags & WRDE_UNDEF) != 0) {
		argv[2] = wordexp_script_undef;
	} else {
		argv[2] = wordexp_script;
	}

	/* Gives the shell its own name again as $0 of the script, then the text as $1. */
	argv[3] = wordexp_name;
	argv[4] = (char *)words;
	argv[5] = NULL;

	/* Makes the pipe the shell prints into; it closes on exec, so only the child's copy stays. */
	error = pipe2(fds, O_CLOEXEC);
	if (error != 0)
		return WRDE_NOSPACE;

	/* Starts the child. */
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return WRDE_NOSPACE;
	}

	/* The child becomes the shell and does not come back. */
	if (pid == 0)
		wordexp_child(argv, fds, flags);

	/* Keeps only the read end; the shell's end is the child's alone. */
	close(fds[1]);

	/* Reads everything the shell prints. */
	buffer.data = NULL;
	buffer.used = 0;
	buffer.capacity = 0;
	read_error = wordexp_read(fds[0], &buffer);

	/* Closes the read end, which ends the child if it is still writing. */
	close(fds[0]);

	/*
	 * Waits for the child.  When the caller ignores SIGCHLD the wait fails
	 * with ECHILD after the child is gone, and its status is not known.
	 * A cancellation here would leak the output read and the child, so the
	 * wait is not a cancellation point.
	 */
	for (;;) {
		reaped = __waitpid_nocancel(pid, status, 0);
		if (reaped >= 0) {
			*status_known = 1;
			break;
		}

		/* Waits again after an interrupted wait. */
		if (errno == EINTR)
			continue;

		/* The child is gone and its status was not kept. */
		*status_known = 0;
		*status = 0;
		break;
	}

	/* Reports an output that could not be kept whole. */
	if (read_error != 0)
		return WRDE_NOSPACE;

	/* Succeeded: hands the output to the caller. */
	*output = buffer.data;
	*length = buffer.used;
	return 0;
}

/*
 * Checks that the shell's output has the form the script prints.
 *
 * The form is a decimal count, then that many words, every one ended by a NUL
 * byte, and nothing after the last.  It returns 0 and the count, or -1.
 */
static int
wordexp_check_output(
	const char *output,
	size_t length,
	size_t *count)
{
	size_t position;
	size_t value;
	size_t digit;
	size_t index;
	size_t word_length;

	/* Refuses an output that is empty. */
	if (output == NULL)
		return -1;

	/* Refuses an output that is empty. */
	if (length == 0)
		return -1;

	/* Refuses an output that does not end with a NUL byte. */
	if (output[length - 1] != '\0')
		return -1;

	/* Reads the count, which is the first string. */
	value = 0;
	position = 0;
	while (output[position] != '\0') {
		if (output[position] < '0' || output[position] > '9')
			return -1;

		/* Adds the digit, refusing a count too big for a size. */
		digit = (size_t)(output[position] - '0');
		if (value > (SIZE_MAX - digit) / 10)
			return -1;

		/* Keeps the digit. */
		value = value * 10 + digit;
		position++;
	}

	/* Refuses a count with no digits. */
	if (position == 0)
		return -1;

	/* Steps over the NUL byte that ends the count. */
	position++;

	/* Refuses a count that cannot be true: every word needs at least its NUL byte. */
	if (value > length)
		return -1;

	/* Steps over the words, each of which must lie inside the output. */
	for (index = 0; index < value; index++) {
		if (position >= length)
			return -1;

		/* Steps over the word and its NUL byte. */
		word_length = strlen(output + position);
		position += word_length + 1;
	}

	/* Refuses an output with something after the last word. */
	if (position != length)
		return -1;

	/* Succeeded: the output holds the words the count says. */
	*count = value;
	return 0;
}

/*
 * Decides whether the shell's work can be taken as words.
 *
 * It returns 0 and the number of words when the shell succeeded and printed
 * a well formed output.  A shell that could not run is WRDE_NOSPACE.  Any
 * other failure of the shell, after the check of the text passed, is an
 * unset variable under WRDE_UNDEF (WRDE_BADVAL) or a mistake of the expansion
 * itself, such as ${x?} (WRDE_SYNTAX).
 */
static int
wordexp_decode(
	const char *output,
	size_t length,
	int status_known,
	int status,
	int flags,
	size_t *count)
{
	int failure;
	int exited;
	int exit_code;
	int bad_form;

	/* Chooses the error for a shell that failed after the text passed the check. */
	failure = WRDE_SYNTAX;
	if ((flags & WRDE_UNDEF) != 0)
		failure = WRDE_BADVAL;

	/* Reads the exit status, when the wait could report it. */
	if (status_known != 0) {
		exited = WIFEXITED(status);
		exit_code = WEXITSTATUS(status);

		/* A shell that was killed failed. */
		if (exited == 0)
			return failure;

		/* A shell that could not be run printed nothing and left 127. */
		if (exit_code == WORDEXP_EXEC_FAILED && length == 0)
			return WRDE_NOSPACE;

		/* A shell that left a failure status failed. */
		if (exit_code != 0)
			return failure;
	}

	/* Takes the output apart; without a status it must be complete. */
	bad_form = wordexp_check_output(output, length, count);
	if (bad_form != 0)
		return failure;

	/* Succeeded: the output holds the words. */
	return 0;
}

/*
 * Copies the words of the shell's output into the result.
 *
 * It returns 0 or WRDE_NOSPACE.  When a word cannot be copied, the words that
 * were copied stay in the result.
 */
static int
wordexp_store(
	const char *output,
	size_t count,
	wordexp_t *pwordexp,
	int flags)
{
	char **vector;
	char **old_vector;
	const char *cursor;
	char *word;
	size_t offs;
	size_t old_count;
	size_t slots;
	size_t bytes;
	size_t word_length;
	size_t index;
	int ran_out;

	/* Counts the empty entries at the front of the array the caller asked for. */
	offs = 0;
	if ((flags & WRDE_DOOFFS) != 0)
		offs = pwordexp->we_offs;

	/* Finds the words an earlier call left, which this call adds to. */
	old_vector = NULL;
	old_count = 0;
	if ((flags & WRDE_APPEND) != 0) {
		old_vector = pwordexp->we_wordv;
		if (old_vector != NULL)
			old_count = pwordexp->we_wordc;
	}

	/* Refuses an offset and old words that together cannot be counted. */
	slots = offs;
	if (old_count > SIZE_MAX - slots) {
		wordexp_reset(pwordexp, flags);
		return WRDE_NOSPACE;
	}

	/* Adds the old words. */
	slots += old_count;

	/* Refuses new words that cannot be counted. */
	if (count > SIZE_MAX - slots) {
		wordexp_reset(pwordexp, flags);
		return WRDE_NOSPACE;
	}

	/* Adds the new words. */
	slots += count;

	/* Refuses a count that leaves no room for the NULL that ends the array. */
	if (slots > SIZE_MAX - 1) {
		wordexp_reset(pwordexp, flags);
		return WRDE_NOSPACE;
	}

	/* Adds the NULL that ends the array. */
	slots += 1;

	/* Refuses an array too big to measure in bytes. */
	if (slots > SIZE_MAX / sizeof(char *)) {
		wordexp_reset(pwordexp, flags);
		return WRDE_NOSPACE;
	}

	/* Measures the array. */
	bytes = slots * sizeof(char *);

	/* Makes the array; the array of an earlier call grows in place of a new one. */
	if (old_vector != NULL) {
		vector = realloc(old_vector, bytes);
	} else {
		vector = malloc(bytes);
	}

	/* Refuses to go on without the array; an earlier call's words stay as they were. */
	if (vector == NULL) {
		wordexp_reset(pwordexp, flags);
		return WRDE_NOSPACE;
	}

	/*
	 * Publishes the array.  Without WRDE_DOOFFS there are no empty entries,
	 * and wordfree reads we_offs, so it must say 0.  The array ends in NULL
	 * from now on, so a partial result is still a whole one.
	 */
	pwordexp->we_wordv = vector;
	pwordexp->we_offs = offs;
	pwordexp->we_wordc = old_count;
	vector[offs + old_count] = NULL;

	/* Leaves the empty entries at the front NULL, unless an earlier call already did. */
	if (old_vector == NULL) {
		for (index = 0; index < offs; index++)
			vector[index] = NULL;
	}

	/* Copies each word of the output, after the count at the front. */
	cursor = output + strlen(output) + 1;
	ran_out = 0;
	for (index = 0; index < count; index++) {
		word_length = strlen(cursor);
		word = malloc(word_length + 1);
		if (word == NULL) {
			ran_out = 1;
			break;
		}

		/* Keeps the word and moves the end of the array behind it. */
		memcpy(word, cursor, word_length + 1);
		vector[offs + old_count + index] = word;
		vector[offs + old_count + index + 1] = NULL;
		pwordexp->we_wordc = old_count + index + 1;
		cursor += word_length + 1;
	}

	/* Reports that the words that fit are in the result and the rest are missing. */
	if (ran_out != 0)
		return WRDE_NOSPACE;

	/* Succeeded: every word is in the result. */
	return 0;
}

/*
 * Gives a failed call's result its empty form.
 *
 * A call that adds to earlier words leaves them as they were.  Any other call
 * leaves no words, in a form that wordfree accepts.
 */
static void
wordexp_reset(
	wordexp_t *pwordexp,
	int flags)
{
	/* Leaves the words of an earlier call alone. */
	if ((flags & WRDE_APPEND) != 0)
		return;

	/* Empties the result. */
	pwordexp->we_wordc = 0;
	pwordexp->we_wordv = NULL;
}
