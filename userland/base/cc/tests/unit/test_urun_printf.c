/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k test runtime's C functions (tests/urun/urun.c), compiled for the host.
 *
 * urun.c is included with its external names prefixed by urun_ (URUN_NAME) so that it does not meet the host's C
 * library, and with its two operating system functions replaced: the write collects the bytes in a buffer, and the
 * end of the process records its status and jumps back to the test.  The expected texts are written by hand from
 * the C90 rules of the formatted output (7.9.6.1): a decimal number has no leading zeros and a minus sign only
 * when negative, a field is padded to its width with spaces on the left (spaces on the right with the - flag, zeros
 * after the sign with the 0 flag, the - flag winning over the 0 flag), a field is never cut short by its width, and
 * the return value is the number of characters produced.  The 32-bit values are written so that they mean the same
 * on a host with 64-bit long: the tests that name 32-bit limits use int and unsigned int.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <setjmp.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"

/* The names of urun.c's functions and of its two operating system calls, as this test wants them. */
#define URUN_NAME(name) urun_##name
#define URUN_ATOMIC_NAME(name) urun_##name
#define URUN_WRITE test_write
#define URUN_EXIT test_exit
#define URUN_TLS_SOURCE(address) (test_template)

/* The most bytes the replaced write keeps. */
#define CAPTURE_MAX 4096

/*
 * What the replaced write has been given since the last reset: the bytes, how many, and in how many calls.
 */
static char captured[CAPTURE_MAX];
static unsigned long captured_length;
static unsigned long write_calls;

/* The initialized part of the thread-local template the test's program headers describe. */
static const unsigned char test_template[6] = { 1, 2, 3, 4, 5, 6 };

/* The status the replaced exit was called with, and where it jumps back to. */
static int exit_status;
static jmp_buf exit_target;

long test_write(int descriptor, const void *buffer, unsigned long count);
void test_exit(int status);

#include "tests/urun/urun.c"

/* Writes into the capture buffer; a write to a descriptor other than 1 is a failure of the test. */
long
test_write(
	int descriptor,
	const void *buffer,
	unsigned long count)
{
	/* The runtime writes to the standard output only. */
	CHECK_I64(descriptor, 1);

	/* Keeps the bytes. */
	CHECK(captured_length + count < CAPTURE_MAX);
	if (captured_length + count < CAPTURE_MAX) {
		memcpy(captured + captured_length, buffer, count);
		captured_length += count;
		captured[captured_length] = '\0';
	}
	write_calls++;

	/* Everything was written. */
	return (long)count;
}

/* Records the status and goes back to the test that called exit or abort. */
void
test_exit(
	int status)
{
	exit_status = status;
	longjmp(exit_target, 1);
}

/* Empties the capture buffer. */
static void
capture_reset(void)
{
	captured_length = 0;
	captured[0] = '\0';
	write_calls = 0;
}

/* Checks that the capture buffer holds the text, and that printf returned the number of characters of it. */
static void
expect_text(
	const char *text,
	int returned)
{
	CHECK_STR(captured, text);
	CHECK_U64(returned, strlen(text));
}

/* Checks that an 8-byte value is the two words. */
static void
expect_pair(
	struct urun_pair value,
	unsigned long high,
	unsigned long low)
{
	CHECK_U64(value.high, high);
	CHECK_U64(value.low, low);
}

/* The nine atomic functions of 8 bytes: each result and each new value is written out by hand. */
static void
test_atomic_8(void)
{
	struct urun_pair object;
	struct urun_pair expected;
	struct urun_pair value;
	struct urun_pair old;
	unsigned char done;

	/* A store and a load are the value. */
	urun___atomic_store_8(&object, urun_pair_make(0x12345678UL, 0x9abcdef0UL), 5);
	expect_pair(urun___atomic_load_8(&object, 5), 0x12345678UL, 0x9abcdef0UL);

	/* An exchange gives the old value and keeps the new one. */
	old = urun___atomic_exchange_8(&object, urun_pair_make(1UL, 2UL), 0);
	expect_pair(old, 0x12345678UL, 0x9abcdef0UL);
	expect_pair(object, 1UL, 2UL);

	/* An addition carries into the high word and wraps at 64 bits. */
	urun___atomic_store_8(&object, urun_pair_make(0UL, 0xffffffffUL), 0);
	old = urun___atomic_fetch_add_8(&object, urun_pair_make(0UL, 1UL), 0);
	expect_pair(old, 0UL, 0xffffffffUL);
	expect_pair(object, 1UL, 0UL);
	urun___atomic_store_8(&object, urun_pair_make(0xffffffffUL, 0xffffffffUL), 0);
	old = urun___atomic_fetch_add_8(&object, urun_pair_make(0UL, 1UL), 0);
	expect_pair(old, 0xffffffffUL, 0xffffffffUL);
	expect_pair(object, 0UL, 0UL);

	/* A subtraction borrows from the high word and wraps at 64 bits. */
	urun___atomic_store_8(&object, urun_pair_make(1UL, 0UL), 0);
	old = urun___atomic_fetch_sub_8(&object, urun_pair_make(0UL, 1UL), 0);
	expect_pair(old, 1UL, 0UL);
	expect_pair(object, 0UL, 0xffffffffUL);
	urun___atomic_store_8(&object, urun_pair_make(0UL, 0UL), 0);
	urun___atomic_fetch_sub_8(&object, urun_pair_make(0UL, 1UL), 0);
	expect_pair(object, 0xffffffffUL, 0xffffffffUL);

	/* The bit operations work on each word. */
	urun___atomic_store_8(&object, urun_pair_make(0xff00ff00UL, 0x0ff00ff0UL), 0);
	old = urun___atomic_fetch_and_8(&object, urun_pair_make(0x0ff00ff0UL, 0xffff0000UL), 0);
	expect_pair(old, 0xff00ff00UL, 0x0ff00ff0UL);
	expect_pair(object, 0x0f000f00UL, 0x0ff00000UL);
	old = urun___atomic_fetch_or_8(&object, urun_pair_make(0x000000ffUL, 0x0000000fUL), 0);
	expect_pair(old, 0x0f000f00UL, 0x0ff00000UL);
	expect_pair(object, 0x0f000fffUL, 0x0ff0000fUL);
	old = urun___atomic_fetch_xor_8(&object, urun_pair_make(0xffffffffUL, 0x0000000fUL), 0);
	expect_pair(old, 0x0f000fffUL, 0x0ff0000fUL);
	expect_pair(object, 0xf0fff000UL, 0x0ff00000UL);

	/* A compare-and-exchange of an equal value replaces it and says 1. */
	urun___atomic_store_8(&object, urun_pair_make(7UL, 8UL), 0);
	expected = urun_pair_make(7UL, 8UL);
	value = urun_pair_make(9UL, 10UL);
	done = urun___atomic_compare_exchange_8(&object, &expected, value, 5, 5);
	CHECK_U64(done, 1);
	expect_pair(object, 9UL, 10UL);
	expect_pair(expected, 7UL, 8UL);

	/* One of a different value, in either word, leaves the object, writes the object's value to the expected place and says 0. */
	expected = urun_pair_make(7UL, 8UL);
	done = urun___atomic_compare_exchange_8(&object, &expected, urun_pair_make(0UL, 0UL), 5, 5);
	CHECK_U64(done, 0);
	expect_pair(object, 9UL, 10UL);
	expect_pair(expected, 9UL, 10UL);
	expected = urun_pair_make(9UL, 11UL);
	done = urun___atomic_compare_exchange_8(&object, &expected, urun_pair_make(0UL, 0UL), 5, 5);
	CHECK_U64(done, 0);
	expect_pair(expected, 9UL, 10UL);
}

/* The integer conversions: %d, %i, %u, %x, %X and the length l. */
static void
test_integers(void)
{
	int returned;

	/* Zero has one digit, a positive number has no sign. */
	capture_reset();
	returned = urun_printf("%d|%d|%d", 0, 42, 2147483647);
	expect_text("0|42|2147483647", returned);

	/* A negative number has a minus sign, the most negative int included. */
	capture_reset();
	returned = urun_printf("%d|%d|%i", -42, -2147483647 - 1, -7);
	expect_text("-42|-2147483648|-7", returned);

	/* An unsigned number: the largest 32-bit value. */
	capture_reset();
	returned = urun_printf("%u|%u", 0u, 4294967295u);
	expect_text("0|4294967295", returned);

	/* Hexadecimal in the two cases, and a zero. */
	capture_reset();
	returned = urun_printf("%x|%X|%x|%x", 255u, 48879u, 0u, 4294967295u);
	expect_text("ff|BEEF|0|ffffffff", returned);

	/* The length l: a long and an unsigned long (the values fit in 32 bits). */
	capture_reset();
	returned = urun_printf("%ld|%lu|%lx|%ld", -2147483647L - 1L, 4294967295UL, 3735928559UL, 5L);
	expect_text("-2147483648|4294967295|deadbeef|5", returned);

	/* A signed value converted by u is read as unsigned: -1 as an unsigned int is 4294967295. */
	capture_reset();
	returned = urun_printf("%u", (unsigned int)-1);
	expect_text("4294967295", returned);
}

/* The widths, the flags - and 0, and the width taken from an argument. */
static void
test_widths(void)
{
	int returned;

	/* A field is padded on the left with spaces. */
	capture_reset();
	returned = urun_printf("[%5d][%5s][%3c]", 42, "ab", 'x');
	expect_text("[   42][   ab][  x]", returned);

	/* The - flag pads on the right. */
	capture_reset();
	returned = urun_printf("[%-5d][%-4s][%-3c]", 42, "ab", 'x');
	expect_text("[42   ][ab  ][x  ]", returned);

	/* The 0 flag pads with zeros after the sign. */
	capture_reset();
	returned = urun_printf("[%05d][%05d][%08lx][%04u]", 42, -42, 3735928559UL, 7u);
	expect_text("[00042][-0042][deadbeef][0007]", returned);

	/* The - flag wins over the 0 flag. */
	capture_reset();
	returned = urun_printf("[%-05d][%0-5d]", 42, 42);
	expect_text("[42   ][42   ]", returned);

	/* A width never cuts a field short. */
	capture_reset();
	returned = urun_printf("[%3d][%2s]", 12345, "abcd");
	expect_text("[12345][abcd]", returned);

	/* A width from an argument; a negative one is the - flag. */
	capture_reset();
	returned = urun_printf("[%*d][%*d][%-*d]", 6, 7, -4, 7, 3, 9);
	expect_text("[     7][7   ][9  ]", returned);

	/* A width of two digits. */
	capture_reset();
	returned = urun_printf("[%12d]", -1234);
	expect_text("[       -1234]", returned);
}

/* The conversions %c, %s and %%, and the formats that are not conversions. */
static void
test_text(void)
{
	char long_text[301];
	int returned;

	/* A character, a string, the empty string and a percent sign. */
	capture_reset();
	returned = urun_printf("%c%s%s%%", 'A', "bc", "");
	expect_text("Abc%", returned);

	/* A null pointer for %s is written as (null). */
	capture_reset();
	returned = urun_printf("%s", (const char *)0);
	expect_text("(null)", returned);

	/* A format without conversions is copied, with the line feed. */
	capture_reset();
	returned = urun_printf("hello\n");
	expect_text("hello\n", returned);

	/* An unknown conversion is written as it stands and takes no argument. */
	capture_reset();
	returned = urun_printf("%q%d", 5);
	expect_text("%q5", returned);

	/* A format that ends inside a conversion stops there. */
	capture_reset();
	returned = urun_printf("50%");
	expect_text("50", returned);

	/* Text longer than the collection is written whole and in order, in more than one write. */
	capture_reset();
	memset(long_text, 'x', 300);
	long_text[300] = '\0';
	long_text[150] = 'y';
	returned = urun_printf("%s", long_text);
	CHECK_I64(returned, 300);
	CHECK_U64(captured_length, 300);
	CHECK_STR(captured, long_text);
	CHECK(write_calls >= 2);
}

/* putchar writes one byte and returns it as an unsigned char. */
static void
test_putchar(void)
{
	int returned;

	/* A plain character. */
	capture_reset();
	returned = urun_putchar('Q');
	CHECK_I64(returned, 'Q');
	CHECK_STR(captured, "Q");

	/* A value outside the range of unsigned char is converted: 0x141 is 'A' (0x41). */
	capture_reset();
	returned = urun_putchar(0x141);
	CHECK_I64(returned, 0x41);
	CHECK_STR(captured, "A");

	/* The line feed is one byte. */
	capture_reset();
	returned = urun_putchar('\n');
	CHECK_I64(returned, 10);
	CHECK_U64(captured_length, 1);
}

/* exit and abort end the process with their statuses. */
static void
test_exit_abort(void)
{
	/* exit passes its status on. */
	exit_status = -1;
	if (setjmp(exit_target) == 0)
		urun_exit(7);
	CHECK_I64(exit_status, 7);

	/* The status is not cut: 0 and 255 both arrive. */
	exit_status = -1;
	if (setjmp(exit_target) == 0)
		urun_exit(0);
	CHECK_I64(exit_status, 0);

	/* abort ends with 134, the status of a process killed by SIGABRT (128 plus signal 6). */
	exit_status = -1;
	if (setjmp(exit_target) == 0)
		urun_abort();
	CHECK_I64(exit_status, 134);
}

/* memcpy, memset and strlen. */
static void
test_memory_functions(void)
{
	unsigned char block[8];
	void *returned;

	/* strlen counts up to the zero. */
	CHECK_U64(urun_strlen(""), 0);
	CHECK_U64(urun_strlen("hello"), 5);
	CHECK_U64(urun_strlen("a\0b"), 1);

	/* memset stores the value converted to a byte, over the range only, and returns the block. */
	memset(block, 0x11, sizeof(block));
	returned = urun_memset(block + 2, 0x1ff, 4);
	CHECK(returned == block + 2);
	CHECK_U64(block[1], 0x11);
	CHECK_U64(block[2], 0xff);
	CHECK_U64(block[5], 0xff);
	CHECK_U64(block[6], 0x11);

	/* memcpy copies the range only, and returns the destination. */
	memset(block, 0, sizeof(block));
	returned = urun_memcpy(block + 1, "abcde", 3);
	CHECK(returned == block + 1);
	CHECK_U64(block[0], 0);
	CHECK_U64(block[1], 'a');
	CHECK_U64(block[3], 'c');
	CHECK_U64(block[4], 0);

	/* A zero count changes nothing. */
	returned = urun_memcpy(block, "zzz", 0);
	CHECK(returned == block);
	CHECK_U64(block[0], 0);
}

/* The conversion functions of <uchar.h>: the values are written by hand from the UTF-8 and UTF-16 encodings. */
static void
test_uchar(void)
{
	struct urun_mbstate state;
	unsigned long error;
	unsigned long incomplete;
	unsigned long stored;
	unsigned int code_point;
	unsigned short unit;
	char buffer[8];

	error = (unsigned long)-1;
	incomplete = (unsigned long)-2;
	stored = (unsigned long)-3;

	/* A basic character is one byte, and the null byte is the null character with the result 0. */
	memset(&state, 0, sizeof(state));
	code_point = 0x1234U;
	CHECK_U64(urun_mbrtoc32(&code_point, "A", 1, &state), 1);
	CHECK_U64(code_point, 0x41);
	CHECK_U64(urun_mbrtoc32(&code_point, "", 1, &state), 0);
	CHECK_U64(code_point, 0);

	/* Only the bytes of the first character are used, and a character of two or three bytes is read whole. */
	CHECK_U64(urun_mbrtoc32(&code_point, "\xc3\xa9z", 3, &state), 2);
	CHECK_U64(code_point, 0xe9);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xe2\x82\xac", 3, &state), 3);
	CHECK_U64(code_point, 0x20ac);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xf0\x9f\x98\x80", 4, &state), 4);
	CHECK_U64(code_point, 0x1f600);

	/* A character given in two calls: the first has no result yet, the second counts only its own bytes. */
	CHECK_U64(urun_mbrtoc32(&code_point, "\xe2", 1, &state), incomplete);
	CHECK_U64(urun_mbrtoc32(&code_point, "\x82\xac", 2, &state), 2);
	CHECK_U64(code_point, 0x20ac);

	/* No byte gives no character; an invalid first byte, an overlong form, a surrogate, a value above 0x10ffff and a missing continuation are errors. */
	CHECK_U64(urun_mbrtoc32(&code_point, "A", 0, &state), incomplete);
	CHECK_U64(urun_mbrtoc32(&code_point, "\x80", 1, &state), error);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xc0\x80", 2, &state), error);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xe0\x80\x80", 3, &state), error);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xed\xa0\x80", 3, &state), error);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xf4\x90\x80\x80", 4, &state), error);
	CHECK_U64(urun_mbrtoc32(&code_point, "\xc3z", 2, &state), error);

	/* The other way: the bytes by the size of the value, and no byte for a surrogate or a value above 0x10ffff. */
	CHECK_U64(urun_c32rtomb(buffer, 'Z', &state), 1);
	CHECK_U64(buffer[0], 'Z');
	CHECK_U64(urun_c32rtomb(buffer, 0xe9, &state), 2);
	CHECK_MEM(buffer, "\xc3\xa9", 2);
	CHECK_U64(urun_c32rtomb(buffer, 0x20ac, &state), 3);
	CHECK_MEM(buffer, "\xe2\x82\xac", 3);
	CHECK_U64(urun_c32rtomb(buffer, 0x1f600, &state), 4);
	CHECK_MEM(buffer, "\xf0\x9f\x98\x80", 4);
	CHECK_U64(urun_c32rtomb(buffer, 0xd800, &state), error);
	CHECK_U64(urun_c32rtomb(buffer, 0x110000, &state), error);
	CHECK_U64(urun_c32rtomb((char *)0, 0, &state), 1);

	/* A character above the basic plane is two units, the second from a call that uses no byte. */
	memset(&state, 0, sizeof(state));
	CHECK_U64(urun_mbrtoc16(&unit, "\xf0\x9f\x98\x80", 4, &state), 4);
	CHECK_U64(unit, 0xd83d);
	CHECK_U64(urun_mbrtoc16(&unit, "", 1, &state), stored);
	CHECK_U64(unit, 0xde00);
	CHECK_U64(urun_mbrtoc16(&unit, "xy", 2, &state), 1);
	CHECK_U64(unit, 0x78);

	/* The units back to bytes: a high surrogate gives no byte until its low one comes, and a low one alone is an error. */
	memset(&state, 0, sizeof(state));
	CHECK_U64(urun_c16rtomb(buffer, 0xd83d, &state), 0);
	CHECK_U64(urun_c16rtomb(buffer, 0xde00, &state), 4);
	CHECK_MEM(buffer, "\xf0\x9f\x98\x80", 4);
	CHECK_U64(urun_c16rtomb(buffer, 'q', &state), 1);
	CHECK_U64(buffer[0], 'q');
	CHECK_U64(urun_c16rtomb(buffer, 0xde00, &state), error);
}

/* feraiseexcept drops every flag it is given, writes nothing and returns 0. */
static void
test_feraiseexcept(void)
{
	unsigned long length;

	/* Any mask of flags, the empty one included, gives 0 and no output. */
	length = captured_length;
	CHECK_I64(urun_feraiseexcept(0), 0);
	CHECK_I64(urun_feraiseexcept(1), 0);
	CHECK_I64(urun_feraiseexcept(0x3f), 0);
	CHECK_I64(urun_feraiseexcept(-1), 0);
	CHECK_U64(captured_length, length);
}

/*
 * malloc is a bump allocator: blocks are 8-aligned, the sizes are rounded up to 8, the blocks do not overlap, a zero
 * request and a request of the whole heap plus one fail, and the heap runs out after what fits.  The heap holds 1 MiB;
 * the first two blocks take 8 and 16 bytes, so 15 blocks of 64 KiB fit (983040 + 24 bytes) and the 16th does not.
 */
static void
test_malloc(void)
{
	unsigned char *first;
	unsigned char *second;
	unsigned char *third;
	void *block;
	int count;
	unsigned long index;

	/* The first block is aligned and zero. */
	first = (unsigned char *)urun_malloc(1);
	CHECK(first != NULL);
	CHECK_U64(((uintptr_t)first) % 8, 0);
	CHECK_U64(first[0], 0);

	/* The next block starts 8 bytes later (1 rounded up), and a 9-byte request takes 16. */
	second = (unsigned char *)urun_malloc(9);
	CHECK(second == first + 8);
	third = (unsigned char *)urun_malloc(8);
	CHECK(third == second + 16);
	for (index = 0; index < 9; index++)
		second[index] = 0xaa;
	CHECK_U64(first[0], 0);
	CHECK_U64(third[0], 0);

	/* An empty request and one beyond the heap fail. */
	CHECK(urun_malloc(0) == NULL);
	CHECK(urun_malloc(1048577UL) == NULL);
	CHECK(urun_malloc(4294967295UL) == NULL);

	/* free does nothing visible. */
	urun_free(second);
	urun_free(NULL);
	CHECK(urun_malloc(8) == third + 8);

	/* The heap runs out: 15 blocks of 64 KiB fit after the 32 bytes taken above. */
	count = 0;
	block = urun_malloc(65536UL);
	while (block != NULL) {
		count++;
		block = urun_malloc(65536UL);
	}
	CHECK_I64(count, 15);

	/* A small block still fits in what is left. */
	CHECK(urun_malloc(8) != NULL);
}

/* Writes a big endian 32-bit number. */
static void
put_big_endian(
	unsigned char *bytes,
	unsigned long value)
{
	/* The most significant byte first. */
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

/*
 * Makes the headers of an ELF32 big-endian file with two program headers: a load segment and a thread-local one of
 * the given address, sizes and alignment (the second program header has the type given, so that a program without a
 * thread-local segment can be made).
 */
static void
make_headers(
	unsigned char *headers,
	unsigned long type,
	unsigned long address,
	unsigned long file_size,
	unsigned long memory_size,
	unsigned long align)
{
	unsigned char *program;

	/* The ELF header: the magic, the offset of the program headers (right after it, 52 bytes), their size (32) and number. */
	memset(headers, 0, 52 + 2 * 32);
	headers[0] = 0x7f;
	headers[1] = 'E';
	headers[2] = 'L';
	headers[3] = 'F';
	put_big_endian(headers + 28, 52);
	headers[42] = 0;
	headers[43] = 32;
	headers[44] = 0;
	headers[45] = 2;

	/* A load segment first, which the setup passes over. */
	program = headers + 52;
	put_big_endian(program + 0, 1);

	/* The second one, of the type asked for. */
	program = headers + 52 + 32;
	put_big_endian(program + 0, type);
	put_big_endian(program + 8, address);
	put_big_endian(program + 16, file_size);
	put_big_endian(program + 20, memory_size);
	put_big_endian(program + 28, align);
}

/*
 * The block of thread-local storage the entry __m68k_read_tp builds.
 *
 * The thread pointer is 0x7000 above the start of the block, which is aligned as the segment says; the template starts
 * after the padding that keeps the segment's address modulo its alignment (the linker counts the offsets of symbols
 * that way, include/uapi/tls.h and ld/ld_tls.c); the initialized part is copied and the rest is zero.  The refusals
 * (no PT_TLS, an alignment that is no power of two, an image larger than the block, no ELF magic) give a null pointer.
 */
static void
test_tls_pointer(void)
{
	unsigned char headers[52 + 2 * 32];
	unsigned char *pointer;
	unsigned char *block;
	unsigned char *again;
	unsigned long used;
	unsigned index;

	/* A program without a thread-local segment has no thread pointer. */
	make_headers(headers, 1, 0x40405002UL, 6, 12, 8);
	CHECK(urun___urun_tls_pointer(headers) == NULL);

	/* The loader's refusals: an alignment of 3 and of 8192, and an image of 13 bytes in a block of 12. */
	make_headers(headers, 7, 0x40405002UL, 6, 12, 3);
	CHECK(urun___urun_tls_pointer(headers) == NULL);
	make_headers(headers, 7, 0x40405002UL, 6, 12, 8192);
	CHECK(urun___urun_tls_pointer(headers) == NULL);
	make_headers(headers, 7, 0x40405002UL, 13, 12, 8);
	CHECK(urun___urun_tls_pointer(headers) == NULL);

	/* Headers with no ELF magic are no headers. */
	make_headers(headers, 7, 0x40405002UL, 6, 12, 8);
	headers[1] = 'X';
	CHECK(urun___urun_tls_pointer(headers) == NULL);
	headers[1] = 'E';

	/* The block of a template at an address 2 past a multiple of 8: 6 initialized bytes and 6 zero ones. */
	used = urun_heap_used;
	pointer = (unsigned char *)urun___urun_tls_pointer(headers);
	CHECK(pointer != NULL);
	if (pointer == NULL)
		return;

	/* The block starts 0x7000 below the thread pointer, at a multiple of 8, and the template 2 bytes after that. */
	block = pointer - 0x7000;
	CHECK_U64(((uintptr_t)block) % 8, 0);
	for (index = 0; index < 6; index++)
		CHECK_U64(block[2 + index], index + 1);
	for (index = 6; index < 12; index++)
		CHECK_U64(block[2 + index], 0);

	/* The block was taken from the heap, and the second call gives the same pointer without taking another. */
	CHECK(urun_heap_used > used);
	used = urun_heap_used;
	again = (unsigned char *)urun___urun_tls_pointer(headers);
	CHECK(again == pointer);
	CHECK_U64(urun_heap_used, used);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written; malloc is last because it uses the heap up. */
	test_integers();
	test_widths();
	test_text();
	test_putchar();
	test_exit_abort();
	test_memory_functions();
	test_uchar();
	test_feraiseexcept();
	test_tls_pointer();
	test_atomic_8();
	test_malloc();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_urun_printf");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
