/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the library does about errors and warnings until a program replaces it.
 *
 * The messages are formats that come from a table, and a program may supply a
 * table of its own.  They are therefore not handed to printf.  Each conversion
 * of a format is read, checked against the small set that is understood, built
 * again from its parts, and only then printed with the one argument it takes.
 *
 * The functions of the error manager reach each other through its members, so
 * that a program which replaces one of them is obeyed by all the others.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "error_manager.h"
#include "notice.h"

/* The flags of a conversion, one bit each. */
#define ERROR_FLAG_LEFT 0x01
#define ERROR_FLAG_SIGN 0x02
#define ERROR_FLAG_SPACE 0x04
#define ERROR_FLAG_ALTERNATE 0x08
#define ERROR_FLAG_ZERO 0x10

/*
 * Room for a rebuilt conversion: the percent sign, five flags, "*.*", the
 * conversion letter and the terminating zero.
 */
#define ERROR_PATTERN_SIZE 11

/*
 * The characters that are flags.  A character's place here is the number of its
 * ERROR_FLAG_ bit, both when a format is read and when a conversion is rebuilt.
 */
static const char error_flag_characters[] = "-+ #0";

/*
 * One conversion of a message, as read from its format.
 *
 * It lives only while the conversion is being printed.
 */
struct error_conversion {
	/* The ERROR_FLAG_ bits that were written. */
	int flags;

	/* The least number of characters, zero when none was written. */
	int width;

	/* The precision, negative when none was written. */
	int precision;

	/* The conversion letter. */
	char letter;
};

static void error_standard_exit(j_common_ptr cinfo);
static void error_default_message(j_common_ptr cinfo, int msg_level);
static void error_standard_output(j_common_ptr cinfo);
static void error_standard_format(j_common_ptr cinfo, char *buffer);
static void error_standard_reset(j_common_ptr cinfo);
static const char *error_table_text(const struct jpeg_error_mgr *err, int code);
static size_t error_read_conversion(const char *after_percent, int limit, struct error_conversion *conversion);
static size_t error_read_count(const char *digits, int limit, int *count);
static int error_print_conversion(const struct error_conversion *conversion, int number, const char *text, size_t text_size, char *output, size_t room);
static int error_allowed_flags(char letter);

/*
 * Makes the standard error manager.
 *
 * Every member is filled in, and the argument is returned.
 */
struct jpeg_error_mgr *
jpeg_std_error(
	struct jpeg_error_mgr *err)
{
	/* Installs the five standard functions. */
	err->error_exit = error_standard_exit;
	err->emit_message = error_default_message;
	err->output_message = error_standard_output;
	err->format_message = error_standard_format;
	err->reset_error_mgr = error_standard_reset;

	/* Starts with no message, no warnings and no trace. */
	err->msg_code = 0;
	memset(&err->msg_parm, 0, sizeof(err->msg_parm));
	err->trace_level = 0;
	err->num_warnings = 0;

	/* Gives the library's own texts, and no texts of the program. */
	err->jpeg_message_table = zjpeg_notice_text;
	err->last_jpeg_message = ZJPEG_NOTICE_COUNT - 1;
	err->addon_message_table = NULL;
	err->first_addon_message = 0;
	err->last_addon_message = 0;

	/* Succeeded: the program's structure is ready to be used. */
	return err;
}

/*
 * Writes a message.
 *
 * The format is not trusted, so only the conversions that are understood are
 * printed and everything else is copied as text.
 */
void
zjpeg_error_format(
	const char *format,
	const int *numbers,
	const char *text,
	size_t text_size,
	char *output,
	size_t size)
{
	struct error_conversion conversion;
	const char *at;
	size_t used;
	size_t room;
	size_t length;
	int limit;
	int taken;
	int number;
	int written;

	/* A buffer of no size cannot even hold the terminating zero. */
	if (size == 0)
		return;

	/* Keeps widths and precisions within what the buffer could show. */
	if (size > (size_t)INT_MAX)
		limit = INT_MAX;
	else
		limit = (int)size;

	/* Walks the format until it ends or the buffer is full. */
	at = format;
	used = 0;
	taken = 0;
	while (*at != '\0' && used < size - 1) {
		/* Copies an ordinary character. */
		if (*at != '%') {
			output[used] = *at;
			used++;
			at++;
			continue;
		}

		/* Writes one percent sign for two. */
		if (at[1] == '%') {
			output[used] = '%';
			used++;
			at += 2;
			continue;
		}

		/* Reads the conversion that the percent sign opens. */
		length = error_read_conversion(at + 1, limit, &conversion);
		if (length == 0) {
			/* It is not understood: the sign stays, and what follows is read as text. */
			output[used] = '%';
			used++;
			at++;
			continue;
		}

		/* Passes over the percent sign and the conversion. */
		at += 1 + length;

		/* A number conversion takes the next number, or zero after the last. */
		number = 0;
		if (conversion.letter != 's' && taken < ZJPEG_ERROR_NUMBERS) {
			number = numbers[taken];
			taken++;
		}

		/* Prints the conversion into the room that is left. */
		room = size - used;
		written = error_print_conversion(&conversion, number, text, text_size, output + used, room);
		if (written < 0)
			break;

		/* Counts what arrived; a longer result was cut off. */
		if ((size_t)written >= room)
			used = size - 1;
		else
			used += (size_t)written;
	}

	/* Ends the message, which is always possible because used is below size. */
	output[used] = '\0';
}

/*
 * Ends the program after an error, for programs that set no error_exit.
 *
 * The caller cannot go on after an error, so this must not return.  The message is
 * shown through output_message first, while everything it may refer to still
 * exists.  Then jpeg_destroy gives back the object's memory, and the process exits
 * with EXIT_FAILURE.
 *
 * The same procedure is also found in libjpeg-turbo 3.1.0 (based on the
 * Independent JPEG Group's software), src/jerror.c,
 * error_exit().
 */
static void
error_standard_exit(
	j_common_ptr cinfo)
{
	/* Shows why the program is about to end. */
	(*cinfo->err->output_message)(cinfo);

	/* Releases the object; its error manager is not looked at again. */
	jpeg_destroy(cinfo);

	/* Ends the process with a failure. */
	exit(EXIT_FAILURE);
}

/*
 * Handles a message that does not stop the decoder.
 *
 * A negative msg_level marks a warning: the data is damaged.  One damaged place
 * often leads to many warnings, so only the first is shown, that is the one that
 * finds num_warnings at 0, unless trace_level is 3 or more, which shows them all.
 * Every warning is counted in num_warnings after that decision, shown or not.  The
 * count stays at LONG_MAX once it is there.
 *
 * Any other msg_level belongs to a trace message.  It is shown if trace_level is
 * at least msg_level, and it is never counted.
 *
 * Showing means calling the output_message of the error manager, which the program
 * may have replaced.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jerror.c,
 * emit_message().
 */
static void
error_default_message(
	j_common_ptr cinfo,
	int msg_level)
{
	struct jpeg_error_mgr *err;

	err = cinfo->err;

	/* Shows a trace message that the program asked to see; it is not counted. */
	if (msg_level >= 0) {
		if (err->trace_level >= msg_level)
			(*err->output_message)(cinfo);

		return;
	}

	/* Shows the first warning, and every one when tracing is detailed. */
	if (err->num_warnings == 0 || err->trace_level >= 3)
		(*err->output_message)(cinfo);

	/* Counts the warning, without running past the largest value. */
	if (err->num_warnings < LONG_MAX)
		err->num_warnings++;
}

/*
 * Shows the current message to the user.
 *
 * The text comes from format_message, which the program may have replaced, and has
 * at most JMSG_LENGTH_MAX bytes with its terminator.  It is written to the standard
 * error stream as one line.  Programs that have no such stream, or that show
 * messages in their own way, replace this function.
 *
 * The same procedure is also found in libjpeg-turbo 3.1.0 (based on the
 * Independent JPEG Group's software), src/jerror.c,
 * output_message().
 */
static void
error_standard_output(
	j_common_ptr cinfo)
{
	char buffer[JMSG_LENGTH_MAX];

	/* Asks for the text, and ends it even if a replaced formatter did not. */
	buffer[0] = '\0';
	(*cinfo->err->format_message)(cinfo, buffer);
	buffer[JMSG_LENGTH_MAX - 1] = '\0';

	/* Writes the message as one line. */
	fprintf(stderr, "%s\n", buffer);
}

/* Writes the text of the current message into a buffer of JMSG_LENGTH_MAX characters. */
static void
error_standard_format(
	j_common_ptr cinfo,
	char *buffer)
{
	const struct jpeg_error_mgr *err;
	const char *format;
	int numbers[ZJPEG_ERROR_NUMBERS];

	err = cinfo->err;

	/* Writes the text of the number, with its own parameters. */
	format = error_table_text(err, err->msg_code);
	if (format != NULL) {
		zjpeg_error_format(format, err->msg_parm.i, err->msg_parm.s, JMSG_STR_PARM_MAX, buffer, JMSG_LENGTH_MAX);
		return;
	}

	/* The number has no text, so the number itself becomes the parameter of entry 0. */
	memset(numbers, 0, sizeof(numbers));
	numbers[0] = err->msg_code;

	/* Takes entry 0 of the program's table, when it has one. */
	if (err->jpeg_message_table != NULL && err->last_jpeg_message >= 0)
		format = err->jpeg_message_table[ZJPEG_NOTICE_UNKNOWN];

	/* Falls back to the library's own entry 0. */
	if (format == NULL)
		format = zjpeg_notice_text[ZJPEG_NOTICE_UNKNOWN];

	/* Writes the stand-in text with the number. */
	zjpeg_error_format(format, numbers, err->msg_parm.s, JMSG_STR_PARM_MAX, buffer, JMSG_LENGTH_MAX);
}

/* Forgets the last message and the warnings, and keeps the trace level. */
static void
error_standard_reset(
	j_common_ptr cinfo)
{
	/* Starts the next image with no warning and no message. */
	cinfo->err->num_warnings = 0;
	cinfo->err->msg_code = 0;
}

/* Finds the text of a number in the two tables, or returns null. */
static const char *
error_table_text(
	const struct jpeg_error_mgr *err,
	int code)
{
	/* A number of the main table is looked up only there. */
	if (code >= 0 && code <= err->last_jpeg_message) {
		if (err->jpeg_message_table == NULL)
			return NULL;

		/* Reports the entry, which may itself be empty. */
		return err->jpeg_message_table[code];
	}

	/* Without a table of its own the program has no more numbers. */
	if (err->addon_message_table == NULL)
		return NULL;

	/* The number lies before the program's range. */
	if (code < err->first_addon_message)
		return NULL;

	/* The number lies after the program's range. */
	if (code > err->last_addon_message)
		return NULL;

	/*
	 * Reports the program's entry.  The distance is computed without sign,
	 * because the two numbers may lie far apart.
	 */
	return err->addon_message_table[(unsigned int)code - (unsigned int)err->first_addon_message];
}

/*
 * Reads one conversion that follows a percent sign.
 *
 * The flags, the width, the precision and the conversion letters are those of
 * fprintf (ISO/IEC 9899:1999, 7.19.6.1).  Returns the number of characters
 * read, or 0 when the text is not a conversion that is understood.
 */
static size_t
error_read_conversion(
	const char *after_percent,
	int limit,
	struct error_conversion *conversion)
{
	static const char letters[] = "diuoxXcs";
	const char *at;
	const char *found;
	size_t length;

	at = after_percent;

	/* Collects the flags, each character naming the bit of its place in the list. */
	conversion->flags = 0;
	while (*at != '\0') {
		/* The first character that is not a flag ends the flags. */
		found = strchr(error_flag_characters, *at);
		if (found == NULL)
			break;

		/* Records the flag. */
		conversion->flags |= 1 << (found - error_flag_characters);
		at++;
	}

	/* Reads the width, which is zero when there are no digits. */
	length = error_read_count(at, limit, &conversion->width);
	at += length;

	/* Reads the precision; a period with no digits means zero. */
	conversion->precision = -1;
	if (*at == '.') {
		at++;
		length = error_read_count(at, limit, &conversion->precision);
		at += length;
	}

	/* Passes over the length letters, because the argument is always an int. */
	while (*at == 'h' || *at == 'l')
		at++;

	/* The format ends inside the conversion. */
	if (*at == '\0')
		return 0;

	/* The conversion letter must be one that takes an int or a string. */
	found = strchr(letters, *at);
	if (found == NULL)
		return 0;

	conversion->letter = *at;
	at++;

	/* Succeeded: reports how much of the format the conversion used. */
	return (size_t)(at - after_percent);
}

/* Reads decimal digits into a count of at most `limit`, and returns how many there were. */
static size_t
error_read_count(
	const char *digits,
	int limit,
	int *count)
{
	const char *at;
	int digit;
	int value;

	/* Takes every digit, holding the value at the limit once it gets there. */
	at = digits;
	value = 0;
	while (*at >= '0' && *at <= '9') {
		digit = *at - '0';

		/* Multiplies only when the result stays within the limit. */
		if (value > limit / 10 || value * 10 > limit - digit)
			value = limit;
		else
			value = value * 10 + digit;

		/* Goes on to the next character. */
		at++;
	}

	/* Gives the value to the caller. */
	*count = value;

	/* Reports the number of digits read. */
	return (size_t)(at - digits);
}

/*
 * Prints one conversion with its argument, as snprintf does.
 *
 * The pattern is rebuilt from the parsed parts, keeping only the flags and the
 * precision that the conversion letter is defined for.
 */
static int
error_print_conversion(
	const struct error_conversion *conversion,
	int number,
	const char *text,
	size_t text_size,
	char *output,
	size_t room)
{
	char pattern[ERROR_PATTERN_SIZE];
	size_t length;
	int flags;
	int bit;
	int most;
	int written;

	flags = conversion->flags & error_allowed_flags(conversion->letter);

	/* Starts the pattern with the percent sign. */
	length = 0;
	pattern[length++] = '%';

	/* Adds the flags that apply. */
	for (bit = 0; error_flag_characters[bit] != '\0'; bit++) {
		if ((flags & (1 << bit)) != 0)
			pattern[length++] = error_flag_characters[bit];
	}

	/* The width comes as an argument, and so does the precision, except for a character. */
	pattern[length++] = '*';
	if (conversion->letter != 'c') {
		pattern[length++] = '.';
		pattern[length++] = '*';
	}

	/* Ends the pattern with the letter. */
	pattern[length++] = conversion->letter;
	pattern[length] = '\0';

	/* Prints with the argument of the type the letter asks for. */
	switch (conversion->letter) {
	case 'c':
		written = snprintf(output, room, pattern, conversion->width, number);
		break;
	case 's':
		/* Reads no more of the text than its size, terminated or not. */
		most = conversion->precision;
		if (most < 0)
			most = INT_MAX;

		/* The size of the text bounds what may be read. */
		if ((size_t)most > text_size)
			most = (int)text_size;

		/* With nothing to read, the pointer need not be valid. */
		if (most == 0)
			text = "";

		/* Prints at most that many characters. */
		written = snprintf(output, room, pattern, conversion->width, most, text);
		break;
	case 'd':
	case 'i':
		written = snprintf(output, room, pattern, conversion->width, conversion->precision, number);
		break;
	default:
		written = snprintf(output, room, pattern, conversion->width, conversion->precision, (unsigned int)number);
		break;
	}

	/* Reports the length of the whole result, or a negative value on failure. */
	return written;
}

/* Gives the flags that fprintf defines for a conversion letter. */
static int
error_allowed_flags(
	char letter)
{
	/* Signed numbers take the sign flags; only octal and hexadecimal have an alternate form. */
	switch (letter) {
	case 'd':
	case 'i':
		return ERROR_FLAG_LEFT | ERROR_FLAG_SIGN | ERROR_FLAG_SPACE | ERROR_FLAG_ZERO;
	case 'u':
		return ERROR_FLAG_LEFT | ERROR_FLAG_ZERO;
	case 'o':
	case 'x':
	case 'X':
		return ERROR_FLAG_LEFT | ERROR_FLAG_ALTERNATE | ERROR_FLAG_ZERO;
	default:
		break;
	}

	/* A character and a string can only be moved to the left. */
	return ERROR_FLAG_LEFT;
}
