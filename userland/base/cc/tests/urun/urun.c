/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The runtime of the m68k test programs: a few C library functions and the process's end, for programs that
 * the compiler tools built (tests/c90/ and the programs of gen-expr) to be linked and run without the
 * tree's libc.
 *
 * This is a test tool only; no program of the tree links it.  It is compiled by the compiler tools' own cc
 * for the m68k target (C89, no header but <stdarg.h>), and it is also compiled by the host's compiler for
 * its unit test.
 *
 * What it provides: putchar, printf (the conversions d i u x X c s % with the flags - and 0, a width or *,
 * and the length l), exit, abort, malloc (a bump allocator over a static array), free (does nothing),
 * memcpy, memset, strlen and feraiseexcept (which drops the flags: the tree's software floating point calls it).
 * What it does not provide: stdio streams, a buffer that outlives one printf
 * call, errno, the floating-point conversions, a precision, or any other function.  An unknown conversion
 * is written as it stands, without taking an argument.
 *
 * The external names of the functions all go through URUN_NAME, a macro whose default is the plain name.  The
 * host's unit test defines it to add the prefix urun_ before including this file, so that the functions do not
 * meet the host's own C library.  The two functions that reach the operating system, the write of a byte
 * range to a descriptor and the end of the process, are named by URUN_WRITE and URUN_EXIT; sys-m68k.s
 * defines the defaults and the unit test replaces them.
 */

#include <stdarg.h>

/* How an external function is named: the plain name unless the including file says otherwise. */
#ifndef URUN_NAME
#define URUN_NAME(name) name
#endif

/* The function that writes a byte range to a descriptor, and the function that ends the process. */
#ifndef URUN_WRITE
#define URUN_WRITE __urun_write
#endif
#ifndef URUN_EXIT
#define URUN_EXIT __urun_exit
#endif

/* How many bytes the heap of malloc holds. */
#define URUN_HEAP_SIZE 1048576UL

/* The alignment of every block malloc returns. */
#define URUN_HEAP_ALIGN 8UL

/* How many bytes printf collects before it writes them out. */
#define URUN_OUT_SIZE 128

/* The most characters the digits of one number take: a 64-bit number in base 10 needs 20. */
#define URUN_DIGITS_MAX 24

/* The status abort ends the process with, which is what a shell reports for a process killed by SIGABRT. */
#define URUN_ABORT_STATUS 134

/* The file descriptor of the standard output. */
#define URUN_STDOUT 1

/*
 * The characters printf has collected for one call.
 *
 * One instance lives in a printf call.  It is written out when it is full and when the call ends, so the output of
 * two calls never mixes.
 */
struct urun_out {
	char buffer[URUN_OUT_SIZE];
	int used;
	int total;
};

/*
 * One conversion specification of printf, after its flags, width and length have been read.
 */
struct urun_spec {
	int left;
	int zero;
	int width;
	int is_long;
};

/*
 * The storage malloc hands out.
 *
 * It is zero at the start of the process, is never returned to, and lives as long as the process.
 */
static unsigned char urun_heap[URUN_HEAP_SIZE];

/* How many bytes of urun_heap malloc has handed out; it only grows. */
static unsigned long urun_heap_used;

/* The function that writes bytes to a descriptor, and the one that ends the process, from sys-m68k.s. */
long URUN_WRITE(int descriptor, const void *buffer, unsigned long count);
void URUN_EXIT(int status);

static void urun_out_flush(struct urun_out *out);
static void urun_out_char(struct urun_out *out, int character);
static void urun_out_pad(struct urun_out *out, int character, int count);
static void urun_out_field(struct urun_out *out, const struct urun_spec *spec, const char *sign, const char *text, int length);
static void urun_out_number(struct urun_out *out, const struct urun_spec *spec, int negative, unsigned long magnitude, unsigned long base, int upper);
static const char *urun_read_spec(const char *format, va_list *arguments, struct urun_spec *spec);

/*
 * Writes one character to the standard output.
 *
 * Returns the character, or -1 when it could not be written.
 */
int
URUN_NAME(putchar)(
	int character)
{
	unsigned char byte;
	long written;

	/* Writes the one byte straight to the descriptor. */
	byte = (unsigned char)character;
	written = URUN_WRITE(URUN_STDOUT, &byte, 1UL);
	if (written != 1)
		return -1;

	/* Succeeded: the character that was written. */
	return (int)byte;
}

/*
 * Ends the process with a status.
 *
 * It does not return, and nothing is flushed: printf has already written everything it was given.
 */
void
URUN_NAME(exit)(
	int status)
{
	/* Ends the process through the operating system. */
	URUN_EXIT(status);

	/* The end of the process never comes back; a stray return would run on into other code. */
	for (;;)
		;
}

/*
 * Drops the floating point exception flags the software floating point of the tree raises.
 *
 * The test programs never read the flags, so nothing is kept.  Returns 0, the value of success.
 */
int
URUN_NAME(feraiseexcept)(
	int exceptions)
{
	/* The flags are not kept. */
	(void)exceptions;

	/* Succeeded: every flag was raised, and none is recorded. */
	return 0;
}

/*
 * Ends the process the way a killed one ends.
 *
 * It does not return.
 */
void
URUN_NAME(abort)(void)
{
	/* Ends the process with the status a shell reports for SIGABRT. */
	URUN_EXIT(URUN_ABORT_STATUS);

	/* The end of the process never comes back. */
	for (;;)
		;
}

/*
 * Allocates a block from the static heap.
 *
 * The blocks are carved one after another and never reused.  Returns a null pointer when the heap cannot hold the
 * request, and also for a request of zero bytes.
 */
void *
URUN_NAME(malloc)(
	unsigned long size)
{
	unsigned long start;
	unsigned long rounded;

	/* Refuses an empty request. */
	if (size == 0UL)
		return (void *)0;

	/* Refuses a request so large that rounding it up would wrap. */
	if (size > URUN_HEAP_SIZE)
		return (void *)0;

	/* Rounds the request up to the alignment of a block. */
	rounded = (size + URUN_HEAP_ALIGN - 1UL) & ~(URUN_HEAP_ALIGN - 1UL);

	/* Refuses a request the rest of the heap cannot hold. */
	if (rounded > URUN_HEAP_SIZE - urun_heap_used)
		return (void *)0;

	/* Takes the block from the start of the unused rest. */
	start = urun_heap_used;
	urun_heap_used = urun_heap_used + rounded;

	/* Succeeded: the block, which is zero because the heap has not been written before. */
	return (void *)(urun_heap + start);
}

/*
 * Releases a block; the bump allocator never takes a block back, so this does nothing.
 */
void
URUN_NAME(free)(
	void *block)
{
	/* The block stays in the heap until the process ends. */
	(void)block;
}

/*
 * Copies count bytes from source to destination (the two must not overlap).
 *
 * Returns destination.
 */
void *
URUN_NAME(memcpy)(
	void *destination,
	const void *source,
	unsigned long count)
{
	unsigned char *to;
	const unsigned char *from;
	unsigned long index;

	/* Copies the bytes one at a time, in order. */
	to = (unsigned char *)destination;
	from = (const unsigned char *)source;
	for (index = 0UL; index < count; index++)
		to[index] = from[index];

	/* Reports the destination, as the C library does. */
	return destination;
}

/*
 * Sets count bytes of a block to one value.
 *
 * Returns the block.
 */
void *
URUN_NAME(memset)(
	void *block,
	int value,
	unsigned long count)
{
	unsigned char *bytes;
	unsigned long index;

	/* Stores the value, converted to a byte, over the whole range. */
	bytes = (unsigned char *)block;
	for (index = 0UL; index < count; index++)
		bytes[index] = (unsigned char)value;

	/* Reports the block, as the C library does. */
	return block;
}

/*
 * Counts the characters of a string before its terminating zero.
 */
unsigned long
URUN_NAME(strlen)(
	const char *text)
{
	unsigned long length;

	/* Walks to the terminating zero. */
	length = 0UL;
	while (text[length] != '\0')
		length++;

	/* Reports how many characters came before it. */
	return length;
}

/*
 * Writes formatted text to the standard output.
 *
 * Returns how many characters were produced.  See the top of the file for the conversions it knows.
 */
int
URUN_NAME(printf)(
	const char *format,
	...)
{
	va_list arguments;
	struct urun_out out;
	struct urun_spec spec;
	const char *cursor;
	const char *text;
	char one[2];
	long signed_value;
	unsigned long unsigned_value;
	int integer_value;
	int length;
	int negative;

	/* Starts with nothing collected. */
	out.used = 0;
	out.total = 0;
	va_start(arguments, format);

	/* Walks the format, copying ordinary characters and converting each specification. */
	cursor = format;
	while (*cursor != '\0') {
		/* An ordinary character goes out as it is. */
		if (*cursor != '%') {
			urun_out_char(&out, *cursor);
			cursor++;
			continue;
		}

		/* Reads the flags, the width and the length after the percent sign. */
		cursor = urun_read_spec(cursor + 1, &arguments, &spec);

		/* Converts according to the conversion character. */
		switch (*cursor) {
		case 'd':
		case 'i':
			if (spec.is_long) {
				signed_value = va_arg(arguments, long);
			} else {
				integer_value = va_arg(arguments, int);
				signed_value = (long)integer_value;
			}
			negative = 0;
			unsigned_value = (unsigned long)signed_value;
			if (signed_value < 0L) {
				negative = 1;
				unsigned_value = 0UL - unsigned_value;
			}
			urun_out_number(&out, &spec, negative, unsigned_value, 10UL, 0);
			break;
		case 'u':
		case 'x':
		case 'X':
			if (spec.is_long) {
				unsigned_value = va_arg(arguments, unsigned long);
			} else {
				unsigned_value = (unsigned long)va_arg(arguments, unsigned int);
			}
			if (*cursor == 'u')
				urun_out_number(&out, &spec, 0, unsigned_value, 10UL, 0);
			else
				urun_out_number(&out, &spec, 0, unsigned_value, 16UL, *cursor == 'X');
			break;
		case 'c':
			one[0] = (char)va_arg(arguments, int);
			one[1] = '\0';
			urun_out_field(&out, &spec, "", one, 1);
			break;
		case 's':
			text = va_arg(arguments, const char *);
			if (text == (const char *)0)
				text = "(null)";
			length = (int)URUN_NAME(strlen)(text);
			urun_out_field(&out, &spec, "", text, length);
			break;
		case '%':
			urun_out_char(&out, '%');
			break;
		case '\0':
			/* A format that ends inside a specification ends the output. */
			cursor--;
			break;
		default:
			/* An unknown conversion is written as it stands, without taking an argument. */
			urun_out_char(&out, '%');
			urun_out_char(&out, *cursor);
			break;
		}
		cursor++;
	}

	/* Writes out what is left and ends the argument list. */
	urun_out_flush(&out);
	va_end(arguments);

	/* Reports how many characters were produced. */
	return out.total;
}

/*
 * Writes the collected characters to the standard output and empties the collection.
 */
static void
urun_out_flush(
	struct urun_out *out)
{
	/* Does nothing for an empty collection. */
	if (out->used == 0)
		return;

	/* Hands the collected bytes to the operating system. */
	URUN_WRITE(URUN_STDOUT, out->buffer, (unsigned long)out->used);
	out->used = 0;
}

/*
 * Adds one character to the output, writing the collection out first when it is full.
 */
static void
urun_out_char(
	struct urun_out *out,
	int character)
{
	/* Makes room when the collection is full. */
	if (out->used == URUN_OUT_SIZE)
		urun_out_flush(out);

	/* Adds the character and counts it. */
	out->buffer[out->used] = (char)character;
	out->used++;
	out->total++;
}

/*
 * Adds count copies of one character to the output.
 */
static void
urun_out_pad(
	struct urun_out *out,
	int character,
	int count)
{
	int index;

	/* Adds the copies one at a time. */
	for (index = 0; index < count; index++)
		urun_out_char(out, character);
}

/*
 * Adds a field whose text is length characters, padded to the width.
 *
 * The sign (empty, or a minus sign) comes first.  With the 0 flag the zeros go between the sign and the text; with
 * the - flag the spaces go after the text and the 0 flag has no effect; otherwise the spaces go before the sign.
 */
static void
urun_out_field(
	struct urun_out *out,
	const struct urun_spec *spec,
	const char *sign,
	const char *text,
	int length)
{
	int sign_length;
	int padding;
	int index;

	/* Works out how many characters of padding the width asks for. */
	sign_length = 0;
	while (sign[sign_length] != '\0')
		sign_length++;
	padding = spec->width - sign_length - length;
	if (padding < 0)
		padding = 0;

	/* Right-aligned with spaces: the spaces come first. */
	if (!spec->left && !spec->zero)
		urun_out_pad(out, ' ', padding);

	/* The sign, then the zeros of the 0 flag. */
	for (index = 0; index < sign_length; index++)
		urun_out_char(out, sign[index]);
	if (!spec->left && spec->zero)
		urun_out_pad(out, '0', padding);

	/* The text itself. */
	for (index = 0; index < length; index++)
		urun_out_char(out, text[index]);

	/* Left-aligned: the spaces come last. */
	if (spec->left)
		urun_out_pad(out, ' ', padding);
}

/*
 * Writes a number of the given base as a field.
 *
 * The magnitude is the absolute value; negative says whether a minus sign goes in front.
 */
static void
urun_out_number(
	struct urun_out *out,
	const struct urun_spec *spec,
	int negative,
	unsigned long magnitude,
	unsigned long base,
	int upper)
{
	char digits[URUN_DIGITS_MAX];
	const char *alphabet;
	int count;
	int digit;
	int index;
	char text[URUN_DIGITS_MAX];

	/* The digits above nine are letters, in the case the conversion asks for. */
	alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	/* Takes the digits from the lowest, so zero needs one digit of its own. */
	count = 0;
	do {
		digit = (int)(magnitude % base);
		digits[count] = alphabet[digit];
		count++;
		magnitude = magnitude / base;
	} while (magnitude != 0UL);

	/* Turns them around into reading order. */
	for (index = 0; index < count; index++)
		text[index] = digits[count - 1 - index];

	/* Writes the field. */
	urun_out_field(out, spec, negative ? "-" : "", text, count);
}

/*
 * Reads the flags, the width and the length of a specification.
 *
 * format points just after the percent sign.  Returns the conversion character's position.
 */
static const char *
urun_read_spec(
	const char *format,
	va_list *arguments,
	struct urun_spec *spec)
{
	const char *cursor;
	int width;

	/* Starts from no flags, no width and an int argument. */
	spec->left = 0;
	spec->zero = 0;
	spec->width = 0;
	spec->is_long = 0;

	/* The flags - and 0, in any order. */
	cursor = format;
	while (*cursor == '-' || *cursor == '0') {
		if (*cursor == '-')
			spec->left = 1;
		else
			spec->zero = 1;
		cursor++;
	}

	/* The width: digits, or * for an int argument; a negative * width is the - flag. */
	if (*cursor == '*') {
		width = va_arg(*arguments, int);
		if (width < 0) {
			spec->left = 1;
			width = -width;
		}
		spec->width = width;
		cursor++;
	} else {
		width = 0;
		while (*cursor >= '0' && *cursor <= '9') {
			width = width * 10 + (*cursor - '0');
			cursor++;
		}
		spec->width = width;
	}

	/* The length l makes the argument a long. */
	if (*cursor == 'l') {
		spec->is_long = 1;
		cursor++;
	}

	/* Reports where the conversion character is. */
	return cursor;
}
