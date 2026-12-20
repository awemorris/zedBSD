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
 * memcpy, memset, strlen, the four conversion functions of <uchar.h> (mbrtoc16, c16rtomb, mbrtoc32 and c32rtomb, for the
 * C locale with UTF-8 characters), feraiseexcept (which drops the flags: the tree's software floating point calls it) and
 * __urun_tls_pointer, the helper of __m68k_read_tp (sys-m68k.s), which builds the block of thread-local storage from
 * the program's PT_TLS segment, and the nine atomic functions of 8 bytes (__atomic_load_8, __atomic_store_8,
 * __atomic_exchange_8, __atomic_compare_exchange_8 and the five __atomic_fetch_*_8), which the compiler calls for an
 * 8-byte atomic object because the 68030 and the 68040 have no instruction for one.  The program has one thread, so each is
 * a plain read and write and the memory order is not looked at.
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

/*
 * How an atomic function is named: the plain name for the compiler tools' own cc, which calls these functions by their plain
 * names.  A compiler that knows these names as builtins of other types (gcc and clang) is given a prefixed name, since a
 * definition of a builtin's name with another type is refused; the host's unit test defines the macro itself.
 */
#ifndef URUN_ATOMIC_NAME
#if defined(__GNUC__) || defined(__clang__)
#define URUN_ATOMIC_NAME(name) urun_##name
#else
#define URUN_ATOMIC_NAME(name) name
#endif
#endif

/* The function that writes a byte range to a descriptor, and the function that ends the process. */
#ifndef URUN_WRITE
#define URUN_WRITE __urun_write
#endif
#ifndef URUN_EXIT
#define URUN_EXIT __urun_exit
#endif

/*
 * How the address of the thread-local template is turned into a pointer: the address as it is, unless the including file
 * says otherwise (the host's unit test has no 32-bit address of its own to give).
 */
#ifndef URUN_TLS_SOURCE
#define URUN_TLS_SOURCE(address) ((const unsigned char *)(unsigned long)(address))
#endif

/*
 * The places of the fields of an ELF32 file the thread-local setup reads, in bytes from the start of the ELF header or of
 * a program header, and the values that matter.  The fields are big endian.
 *
 * Values referenced: [GABI] "ELF Header" (e_phoff at 28, e_phentsize at 42, e_phnum at 44 in a 32-bit file) and
 * "Program Header" (p_type at 0, p_vaddr at 8, p_filesz at 16, p_memsz at 20, p_align at 28; PT_TLS is 7).
 */
#define URUN_EHDR_PHOFF 28UL
#define URUN_EHDR_PHENTSIZE 42UL
#define URUN_EHDR_PHNUM 44UL
#define URUN_PHDR_TYPE 0UL
#define URUN_PHDR_VADDR 8UL
#define URUN_PHDR_FILESZ 16UL
#define URUN_PHDR_MEMSZ 20UL
#define URUN_PHDR_ALIGN 28UL
#define URUN_PT_TLS 7UL

/*
 * The distance from the start of the thread-local block up to the m68k thread pointer, and the largest alignment of a
 * block.
 *
 * Values referenced: include/uapi/tls.h and src/libc/m68k-read-tp.c (variant I, 0x7000), ld/ld_tls.c (the linker's
 * offsets are counted from the same place) and the loader's limit of one page for the alignment of the segment.
 */
#define URUN_TLS_BIAS 0x7000UL
#define URUN_TLS_ALIGN_MAX 4096UL

/* The bits of a 32-bit word of an 8-byte value, whatever the width of unsigned long. */
#define URUN_WORD_MASK 0xffffffffUL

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
 * An 8-byte integer as two words of 32 bits, the high one first, which is the image of the integer in the memory of this
 * big endian machine.
 *
 * Both the compiler's convention for this machine (a structure of two words is 8 bytes that are aligned to 2 and are passed in two
 * words of the stack and returned in d0, the high word, and d1) and the way an 8-byte atomic function takes and gives its
 * value agree, so a function that takes and returns this structure by value is called as the compiler calls it.  The words
 * are 32 bits wide whatever the width of unsigned long, which is kept by masking.
 */
struct urun_pair {
	unsigned long high;
	unsigned long low;
};

/*
 * The storage malloc hands out.
 *
 * It is zero at the start of the process, is never returned to, and lives as long as the process.
 */
static unsigned char urun_heap[URUN_HEAP_SIZE];

/* How many bytes of urun_heap malloc has handed out; it only grows. */
static unsigned long urun_heap_used;

/* The thread pointer of the one thread, once the block of thread-local storage is built; a null pointer before that. */
static unsigned char *urun_tls_thread_pointer;

/* The function that writes bytes to a descriptor, and the one that ends the process, from sys-m68k.s. */
long URUN_WRITE(int descriptor, const void *buffer, unsigned long count);
void URUN_EXIT(int status);

static unsigned long urun_read_big_endian(const unsigned char *bytes, unsigned count);
static struct urun_pair urun_pair_make(unsigned long high, unsigned long low);
static struct urun_pair urun_pair_add(struct urun_pair left, struct urun_pair right);
static struct urun_pair urun_pair_sub(struct urun_pair left, struct urun_pair right);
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
 * The conversion state of the functions of <uchar.h>.
 *
 * It is laid out as the C library's mbstate_t, which a program passes in (a zeroed one is the initial state).  A value
 * of needed from 1 to 3 is the number of continuation bytes of a UTF-8 character still to come, with the bits read
 * so far in value and the number of bytes read in seen; URUN_STATE_LOW says that value is a low surrogate that
 * mbrtoc16 has still to give, and URUN_STATE_HIGH that value is a high surrogate that c16rtomb has taken.
 */
struct urun_mbstate {
	unsigned int value;
	unsigned char needed;
	unsigned char seen;
	unsigned char lower;
	unsigned char pad;
};

/* The values of needed that stand for a surrogate, not for the bytes of a character. */
#define URUN_STATE_LOW 0xffU
#define URUN_STATE_HIGH 0xfeU

/* The results of the conversion functions that are not a count: no valid character, the character is not complete, a stored unit. */
#define URUN_MB_ERROR ((unsigned long)-1)
#define URUN_MB_INCOMPLETE ((unsigned long)-2)
#define URUN_MB_STORED ((unsigned long)-3)

/*
 * Puts a conversion state back to the initial state.
 */
static void
urun_mbstate_reset(
	struct urun_mbstate *state)
{
	state->value = 0U;
	state->needed = 0;
	state->seen = 0;
}

/*
 * Reads the bytes of one UTF-8 character, which may be given in several calls.
 *
 * Returns the number of bytes of this call that the character used (0 for the null character), the incomplete result when
 * the bytes ran out in the middle of a character (the state keeps them), or the error result for a sequence that is no
 * character: an invalid first byte, a continuation that is none, an overlong form, a surrogate or a value above 0x10ffff.
 */
unsigned long
URUN_NAME(mbrtoc32)(
	unsigned int *out,
	const char *text,
	unsigned long count,
	struct urun_mbstate *state)
{
	static struct urun_mbstate internal;
	const unsigned char *bytes;
	unsigned long index;
	unsigned int byte;
	unsigned int value;
	unsigned int length;

	/* A call without a state uses the one of the function. */
	if (state == (struct urun_mbstate *)0)
		state = &internal;

	/* A null text puts the state back to the initial one and stores nothing. */
	if (text == (const char *)0) {
		urun_mbstate_reset(state);
		return 0UL;
	}

	/* A surrogate kept for the other conversion functions is not a half of a UTF-8 character. */
	if (state->needed > 3)
		urun_mbstate_reset(state);

	/* No byte cannot complete anything. */
	if (count == 0UL)
		return URUN_MB_INCOMPLETE;

	/* Reads the bytes one at a time until a character is complete. */
	bytes = (const unsigned char *)text;
	for (index = 0UL; index < count; index++) {
		byte = (unsigned int)bytes[index];

		/* The first byte of a character: one of a single byte, or the length of the sequence. */
		if (state->needed == 0) {
			if (byte < 0x80U) {
				if (out != (unsigned int *)0)
					*out = byte;
				return byte == 0U ? 0UL : index + 1UL;
			}
			if (byte >= 0xc2U && byte <= 0xdfU) {
				state->value = byte & 0x1fU;
				state->needed = 1;
			} else if (byte >= 0xe0U && byte <= 0xefU) {
				state->value = byte & 0x0fU;
				state->needed = 2;
			} else if (byte >= 0xf0U && byte <= 0xf4U) {
				state->value = byte & 0x07U;
				state->needed = 3;
			} else {
				return URUN_MB_ERROR;
			}
			state->seen = 1;
			continue;
		}

		/* A continuation byte has the bits 10 in front of six bits of the value. */
		if ((byte & 0xc0U) != 0x80U) {
			urun_mbstate_reset(state);
			return URUN_MB_ERROR;
		}
		state->value = (state->value << 6) | (byte & 0x3fU);
		state->needed--;
		state->seen++;
		if (state->needed != 0)
			continue;

		/* The character is complete; the shortest form must have been used, and the value must be a scalar value. */
		value = state->value;
		length = (unsigned int)state->seen;
		urun_mbstate_reset(state);
		if ((length == 3U && value < 0x800U) || (length == 4U && (value < 0x10000U || value > 0x10ffffU)) ||
		    (value >= 0xd800U && value <= 0xdfffU))
			return URUN_MB_ERROR;
		if (out != (unsigned int *)0)
			*out = value;
		return index + 1UL;
	}

	/* The bytes ran out in the middle of a character. */
	return URUN_MB_INCOMPLETE;
}

/*
 * Writes the UTF-8 bytes of one character.
 *
 * Returns the number of bytes stored, or the error result for a value that is no character.  A null destination puts the
 * state back to the initial one and returns 1.
 */
unsigned long
URUN_NAME(c32rtomb)(
	char *destination,
	unsigned int character,
	struct urun_mbstate *state)
{
	static struct urun_mbstate internal;

	/* A call without a state uses the one of the function. */
	if (state == (struct urun_mbstate *)0)
		state = &internal;

	/* A null destination asks for the initial state. */
	if (destination == (char *)0) {
		urun_mbstate_reset(state);
		return 1UL;
	}

	/* The bytes by the size of the value; a surrogate and a value above 0x10ffff are no characters. */
	if (character < 0x80U) {
		destination[0] = (char)character;
		return 1UL;
	}
	if (character < 0x800U) {
		destination[0] = (char)(0xc0U | (character >> 6));
		destination[1] = (char)(0x80U | (character & 0x3fU));
		return 2UL;
	}
	if (character >= 0xd800U && character <= 0xdfffU)
		return URUN_MB_ERROR;
	if (character < 0x10000U) {
		destination[0] = (char)(0xe0U | (character >> 12));
		destination[1] = (char)(0x80U | ((character >> 6) & 0x3fU));
		destination[2] = (char)(0x80U | (character & 0x3fU));
		return 3UL;
	}
	if (character > 0x10ffffU)
		return URUN_MB_ERROR;
	destination[0] = (char)(0xf0U | (character >> 18));
	destination[1] = (char)(0x80U | ((character >> 12) & 0x3fU));
	destination[2] = (char)(0x80U | ((character >> 6) & 0x3fU));
	destination[3] = (char)(0x80U | (character & 0x3fU));
	return 4UL;
}

/*
 * Reads one UTF-16 unit of the next character: a character above 0xffff comes as two units, from two calls, the second of
 * which uses no byte (the stored result).
 */
unsigned long
URUN_NAME(mbrtoc16)(
	unsigned short *out,
	const char *text,
	unsigned long count,
	struct urun_mbstate *state)
{
	static struct urun_mbstate internal;
	unsigned long result;
	unsigned int character;

	/* A call without a state uses the one of the function. */
	if (state == (struct urun_mbstate *)0)
		state = &internal;

	/* The low surrogate of the character the last call began. */
	if (state->needed == URUN_STATE_LOW) {
		if (out != (unsigned short *)0)
			*out = (unsigned short)state->value;
		urun_mbstate_reset(state);
		return URUN_MB_STORED;
	}

	/* The character itself. */
	character = 0U;
	result = URUN_NAME(mbrtoc32)(&character, text, count, state);
	if (result == URUN_MB_ERROR || result == URUN_MB_INCOMPLETE || text == (const char *)0)
		return result;

	/* A character of the basic plane is one unit. */
	if (character <= 0xffffU) {
		if (out != (unsigned short *)0)
			*out = (unsigned short)character;
		return result;
	}

	/* Any other is a high surrogate now and a low one at the next call. */
	character -= 0x10000U;
	if (out != (unsigned short *)0)
		*out = (unsigned short)(0xd800U + (character >> 10));
	state->value = 0xdc00U + (character & 0x3ffU);
	state->needed = URUN_STATE_LOW;
	return result;
}

/*
 * Takes one UTF-16 unit of a character and writes its UTF-8 bytes once the character is complete: a high surrogate is kept
 * (no byte is written, the result is 0) until the low one comes.
 */
unsigned long
URUN_NAME(c16rtomb)(
	char *destination,
	unsigned short unit,
	struct urun_mbstate *state)
{
	static struct urun_mbstate internal;
	unsigned int character;

	/* A call without a state uses the one of the function. */
	if (state == (struct urun_mbstate *)0)
		state = &internal;

	/* A null destination asks for the initial state. */
	if (destination == (char *)0) {
		urun_mbstate_reset(state);
		return 1UL;
	}

	/* A high surrogate waits for its low one, and cannot follow another. */
	if (unit >= 0xd800U && unit <= 0xdbffU) {
		if (state->needed == URUN_STATE_HIGH) {
			urun_mbstate_reset(state);
			return URUN_MB_ERROR;
		}
		state->value = (unsigned int)unit;
		state->needed = URUN_STATE_HIGH;
		return 0UL;
	}

	/* The low surrogate that completes the character. */
	if (state->needed == URUN_STATE_HIGH) {
		if (unit < 0xdc00U || unit > 0xdfffU) {
			urun_mbstate_reset(state);
			return URUN_MB_ERROR;
		}
		character = 0x10000U + ((state->value - 0xd800U) << 10) + ((unsigned int)unit - 0xdc00U);
		urun_mbstate_reset(state);
		return URUN_NAME(c32rtomb)(destination, character, state);
	}

	/* A low surrogate on its own is no character. */
	if (unit >= 0xdc00U && unit <= 0xdfffU)
		return URUN_MB_ERROR;
	return URUN_NAME(c32rtomb)(destination, (unsigned int)unit, state);
}

/*
 * Makes an 8-byte value of two words, each cut to 32 bits.
 */
static struct urun_pair
urun_pair_make(
	unsigned long high,
	unsigned long low)
{
	struct urun_pair value;

	/* Keeps the low 32 bits of each word. */
	value.high = high & URUN_WORD_MASK;
	value.low = low & URUN_WORD_MASK;
	return value;
}

/*
 * Adds two 8-byte values, wrapping at 64 bits.
 */
static struct urun_pair
urun_pair_add(
	struct urun_pair left,
	struct urun_pair right)
{
	unsigned long low;
	unsigned long carry;

	/* The low words first; the sum is smaller than a word of it when the addition carried. */
	low = (left.low + right.low) & URUN_WORD_MASK;
	carry = 0UL;
	if (low < (left.low & URUN_WORD_MASK))
		carry = 1UL;

	return urun_pair_make(left.high + right.high + carry, low);
}

/*
 * Subtracts an 8-byte value from another, wrapping at 64 bits.
 */
static struct urun_pair
urun_pair_sub(
	struct urun_pair left,
	struct urun_pair right)
{
	unsigned long low;
	unsigned long borrow;

	/* The low words first; the difference borrows when the first is the smaller. */
	borrow = 0UL;
	if ((left.low & URUN_WORD_MASK) < (right.low & URUN_WORD_MASK))
		borrow = 1UL;

	low = (left.low - right.low) & URUN_WORD_MASK;
	return urun_pair_make(left.high - right.high - borrow, low);
}

/*
 * Reads an 8-byte atomic object.  The memory order is not looked at: the program has one thread.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_load_8)(
	const struct urun_pair *object,
	int order)
{
	/* A plain read. */
	(void)order;
	return urun_pair_make(object->high, object->low);
}

/*
 * Writes an 8-byte atomic object.
 */
void
URUN_ATOMIC_NAME(__atomic_store_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	/* A plain write. */
	(void)order;
	object->high = value.high & URUN_WORD_MASK;
	object->low = value.low & URUN_WORD_MASK;
}

/*
 * Writes an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_exchange_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;

	/* Reads the old value, then writes the new one. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	object->high = value.high & URUN_WORD_MASK;
	object->low = value.low & URUN_WORD_MASK;
	return old;
}

/*
 * Writes the desired value when the object holds the expected value; otherwise writes the object's value where the expected
 * value was.
 *
 * Returns 1 for an exchange that was done and 0 for one that was not.
 */
unsigned char
URUN_ATOMIC_NAME(__atomic_compare_exchange_8)(
	struct urun_pair *object,
	struct urun_pair *expected,
	struct urun_pair desired,
	int success,
	int failure)
{
	/* The two orders are not looked at. */
	(void)success;
	(void)failure;

	/* A different value is reported by writing it back to the expected place. */
	if ((object->high & URUN_WORD_MASK) != (expected->high & URUN_WORD_MASK) ||
	    (object->low & URUN_WORD_MASK) != (expected->low & URUN_WORD_MASK)) {
		expected->high = object->high & URUN_WORD_MASK;
		expected->low = object->low & URUN_WORD_MASK;
		return 0;
	}

	/* An equal one is replaced. */
	object->high = desired.high & URUN_WORD_MASK;
	object->low = desired.low & URUN_WORD_MASK;
	return 1;
}

/*
 * Adds a value to an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_fetch_add_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;
	struct urun_pair result;

	/* The new value is the sum, and the old one is the result. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	result = urun_pair_add(old, value);
	object->high = result.high;
	object->low = result.low;
	return old;
}

/*
 * Subtracts a value from an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_fetch_sub_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;
	struct urun_pair result;

	/* The new value is the difference, and the old one is the result. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	result = urun_pair_sub(old, value);
	object->high = result.high;
	object->low = result.low;
	return old;
}

/*
 * Ands a value into an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_fetch_and_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;

	/* Each word is anded with the word of the value. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	object->high = old.high & value.high & URUN_WORD_MASK;
	object->low = old.low & value.low & URUN_WORD_MASK;
	return old;
}

/*
 * Ors a value into an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_fetch_or_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;

	/* Each word is ored with the word of the value. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	object->high = (old.high | value.high) & URUN_WORD_MASK;
	object->low = (old.low | value.low) & URUN_WORD_MASK;
	return old;
}

/*
 * Exclusive-ors a value into an 8-byte atomic object and returns the value it held.
 */
struct urun_pair
URUN_ATOMIC_NAME(__atomic_fetch_xor_8)(
	struct urun_pair *object,
	struct urun_pair value,
	int order)
{
	struct urun_pair old;

	/* Each word is exclusive-ored with the word of the value. */
	(void)order;
	old = urun_pair_make(object->high, object->low);
	object->high = (old.high ^ value.high) & URUN_WORD_MASK;
	object->low = (old.low ^ value.low) & URUN_WORD_MASK;
	return old;
}

/*
 * Reads a big endian unsigned number of count bytes (1 to 4).
 */
static unsigned long
urun_read_big_endian(
	const unsigned char *bytes,
	unsigned count)
{
	unsigned long value;
	unsigned index;

	/* The most significant byte comes first. */
	value = 0UL;
	for (index = 0; index < count; index++)
		value = (value << 8) | (unsigned long)bytes[index];

	/* Reports the number. */
	return value;
}

/*
 * Builds the block of thread-local storage of the program and returns the thread pointer; a null pointer when the
 * program has none or its headers are not usable.
 *
 * This is what the entry __m68k_read_tp (sys-m68k.s) asks for, with the address of the program's ELF header (the
 * symbol __ehdr_start the linker defines).  The first call finds the PT_TLS program header, makes a block of the
 * segment's alignment, copies the initialized part of the template (the .tdata image, at the segment's address) into it
 * and leaves the rest (.tbss) zero, and returns the thread pointer; later calls return the same pointer.  The linker
 * counts the offset of a symbol from the thread pointer as its distance from the start of the template less 0x7000, with
 * the template placed after the padding that keeps its address modulo its alignment, so the thread pointer is 0x7000 above
 * the aligned start of the block and the template starts that padding after the aligned start.  The block comes from the
 * heap of malloc, which is never returned to.
 */
void *
URUN_NAME(__urun_tls_pointer)(
	const unsigned char *header)
{
	const unsigned char *program;
	unsigned long program_offset;
	unsigned long program_size;
	unsigned long program_count;
	unsigned long index;
	unsigned long address;
	unsigned long file_size;
	unsigned long memory_size;
	unsigned long align;
	unsigned long padding;
	unsigned long start;
	unsigned char *raw;
	int found;

	/* The block is built once. */
	if (urun_tls_thread_pointer != (unsigned char *)0)
		return (void *)urun_tls_thread_pointer;

	/* The headers must be those of an ELF file. */
	if (header[0] != 0x7fU || header[1] != 'E' || header[2] != 'L' || header[3] != 'F')
		return (void *)0;

	/* Looks through the program headers for the thread-local segment. */
	program_offset = urun_read_big_endian(header + URUN_EHDR_PHOFF, 4);
	program_size = urun_read_big_endian(header + URUN_EHDR_PHENTSIZE, 2);
	program_count = urun_read_big_endian(header + URUN_EHDR_PHNUM, 2);
	program = (const unsigned char *)0;
	found = 0;
	for (index = 0UL; index < program_count && !found; index++) {
		program = header + program_offset + index * program_size;
		if (urun_read_big_endian(program + URUN_PHDR_TYPE, 4) == URUN_PT_TLS)
			found = 1;
	}

	/* A program without thread-local storage has no thread pointer to give. */
	if (!found)
		return (void *)0;

	/* The segment: where the template is, how much of it is initialized, how big the block is and how it is aligned. */
	address = urun_read_big_endian(program + URUN_PHDR_VADDR, 4);
	file_size = urun_read_big_endian(program + URUN_PHDR_FILESZ, 4);
	memory_size = urun_read_big_endian(program + URUN_PHDR_MEMSZ, 4);
	align = urun_read_big_endian(program + URUN_PHDR_ALIGN, 4);
	if (align == 0UL)
		align = 1UL;

	/* The loader refuses an alignment that is no power of two or over a page, and an image larger than the block. */
	if (align > URUN_TLS_ALIGN_MAX || (align & (align - 1UL)) != 0UL || file_size > memory_size)
		return (void *)0;

	/* Gets room for the padding, the template and the rounding of the start up to the alignment. */
	padding = address & (align - 1UL);
	raw = (unsigned char *)URUN_NAME(malloc)(padding + memory_size + align);
	if (raw == (unsigned char *)0)
		return (void *)0;

	/* The aligned start of the block; the template follows the padding, with the .tdata image copied and the rest zero. */
	start = ((unsigned long)raw + align - 1UL) & ~(align - 1UL);
	URUN_NAME(memset)((void *)start, 0, padding + memory_size);
	URUN_NAME(memcpy)((void *)(start + padding), URUN_TLS_SOURCE(address), file_size);

	/* Succeeded: the thread pointer, 0x7000 above the start of the block. */
	urun_tls_thread_pointer = (unsigned char *)(start + URUN_TLS_BIAS);
	return (void *)urun_tls_thread_pointer;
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
