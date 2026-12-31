/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for IndexedDB key encoding/decoding (storage/indexed-key)
 * and serialized value validation/key-path extraction (storage/indexed-value).
 *
 * Built in three modes by tests/browser-indexed-value-host-test.sh:
 *   1. Default standalone mode (ASan + UBSan): ordering, round-trip,
 *      separator, golden sample, corrupted/fuzz inputs, key paths, and the
 *      nesting ceiling.
 *   2. INDEXED_TEST_ALLOC_HOOK mode (--wrap=malloc/calloc/realloc/free):
 *      memory-cap enforcement (64 * input + 64 KiB) on all corrupted/fuzz
 *      inputs and exhaustive N-th allocation OOM injection with zero leaks.
 *   3. INDEXED_TEST_REAL_ENGINE mode (linked with libbrowser engine objects):
 *      end-to-end bind_remote_write -> serialized value -> wb_idb_value_open
 *      -> bind_remote_deliver verification on many values, golden sample
 *      delivery, surviving 1-bit flip validation through bind_remote_read,
 *      real-JS key path / inject checks, the nesting ceiling and the
 *      agreement of arrays with structuredClone and history.state.
 */

#include "base/base.h"
#include "storage/indexed-key.h"
#include "storage/indexed-value.h"

#ifdef INDEXED_TEST_REAL_ENGINE
#include "bind/bind.h"
#include "bind/idb-value.h"
#include "bind/internal.h"
#include "page/page.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include <malloc.h>
#endif

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Counts of executed checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

#ifndef INDEXED_TEST_REAL_ENGINE
/* Deterministic xorshift64* PRNG state; single-threaded test harness only. */
static uint64_t test_rng_state = UINT64_C(0x2545f4914f6cdd1d);
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * Allocation header placed ahead of every wrapped heap allocation so
 * realloc and free can maintain exact live-byte and peak-byte counters.
 */
struct alloc_hdr {
	size_t size;
	size_t pad;
};

extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* Live allocation accounting and optional N-th failure trigger. */
static int alloc_hook_active;
static size_t alloc_live_count;
static size_t alloc_live_bytes;
static size_t alloc_peak_bytes;
static size_t alloc_total_bytes;
static size_t alloc_call_count;
static size_t alloc_fail_at;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);

/* Resets allocator counters and optionally sets the 1-based call to fail. */
static void
alloc_reset(
	size_t fail_at)
{
	/* Clears counters while keeping any baseline live allocations unchanged. */
	alloc_peak_bytes = alloc_live_bytes;
	alloc_total_bytes = 0;
	alloc_call_count = 0;
	alloc_fail_at = fail_at;
	alloc_hook_active = 1;
}

/* Stops intercepting fail triggers so test harness allocations succeed. */
static void
alloc_pause(void)
{
	/* Disables fault injection while keeping tracking consistent for frees. */
	alloc_fail_at = 0;
}

/* Wrapped malloc with exact size tracking and deterministic OOM injection. */
void *
__wrap_malloc(
	size_t size)
{
	struct alloc_hdr *hdr;
	size_t total;

	/* Injects allocation failure when the configured call index is reached. */
	if (alloc_hook_active) {
		alloc_call_count++;
		if (alloc_fail_at != 0 && alloc_call_count == alloc_fail_at)
			return NULL;
	}
	if (size > ((size_t)-1) - sizeof(*hdr))
		return NULL;
	total = sizeof(*hdr) + size;
	hdr = (struct alloc_hdr *)__real_malloc(total);
	if (hdr == NULL)
		return NULL;
	hdr->size = size;
	hdr->pad = 0x5a5a5a5aU;
	alloc_live_count++;
	alloc_live_bytes += size;
	alloc_total_bytes += size;
	if (alloc_live_bytes > alloc_peak_bytes)
		alloc_peak_bytes = alloc_live_bytes;
	return (void *)(hdr + 1);
}

/* Wrapped calloc with overflow checking and deterministic OOM injection. */
void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	void *ptr;
	size_t total;

	/* Computes byte count safely and delegates to wrapped malloc. */
	if (nmemb != 0 && size > ((size_t)-1) / nmemb)
		return NULL;
	total = nmemb * size;
	ptr = __wrap_malloc(total);
	if (ptr != NULL && total != 0)
		memset(ptr, 0, total);
	return ptr;
}

/* Wrapped realloc updating live and peak byte counters. */
void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	struct alloc_hdr *old_hdr;
	struct alloc_hdr *new_hdr;
	size_t old_size;
	size_t total;

	/* Delegates NULL realloc to malloc. */
	if (ptr == NULL)
		return __wrap_malloc(size);
	if (alloc_hook_active) {
		alloc_call_count++;
		if (alloc_fail_at != 0 && alloc_call_count == alloc_fail_at)
			return NULL;
	}
	if (size > ((size_t)-1) - sizeof(*new_hdr))
		return NULL;
	old_hdr = ((struct alloc_hdr *)ptr) - 1;
	old_size = old_hdr->size;
	total = sizeof(*new_hdr) + size;
	new_hdr = (struct alloc_hdr *)__real_realloc(old_hdr, total);
	if (new_hdr == NULL)
		return NULL;
	new_hdr->size = size;
	alloc_total_bytes += size;
	alloc_live_bytes = alloc_live_bytes - old_size + size;
	if (alloc_live_bytes > alloc_peak_bytes)
		alloc_peak_bytes = alloc_live_bytes;
	return (void *)(new_hdr + 1);
}

/* Wrapped free decrementing live counters. */
void
__wrap_free(
	void *ptr)
{
	struct alloc_hdr *hdr;

	/* Ignores NULL frees. */
	if (ptr == NULL)
		return;
	hdr = ((struct alloc_hdr *)ptr) - 1;
	alloc_live_count--;
	alloc_live_bytes -= hdr->size;
	__real_free(hdr);
}
#endif

/* Records one test assertion. */
static void
check(
	int ok,
	const char *what)
{
	/* Counts every check and logs failures immediately. */
	test_checks++;
	if (!ok) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

#ifndef INDEXED_TEST_REAL_ENGINE
/* Returns the next 64-bit pseudo-random number. */
static uint64_t
rng_next(void)
{
	uint64_t x;

	/* Advances xorshift64* deterministically. */
	x = test_rng_state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	test_rng_state = x;
	return x * UINT64_C(2685821657736338717);
}

/* Builds a double from raw IEEE 754 bits. */
static double
double_from_bits(
	uint64_t bits)
{
	double value;

	/* Copies bits safely without strict-aliasing violations. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Extracts raw IEEE 754 bits from a double. */
static uint64_t
double_to_bits(
	double value)
{
	uint64_t bits;

	/* Copies bits safely without strict-aliasing violations. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}
#endif

/*
 * Parses one sample of a .hex file into out, ignoring '#' comments and blanks.
 *
 * A line that starts with '@' begins the sample of that name; a section of
 * NULL takes the bytes before the first such line.
 */
static int
load_hex_file(
	const char *path,
	const char *section,
	struct wb_buffer *out)
{
	FILE *file;
	char name[64];
	size_t name_length;
	int ch;
	int hi;
	int nib;
	int active;
	int error;

	/* Opens the hex text file. */
	file = fopen(path, "r");
	if (file == NULL)
		return errno;

	/* Takes the digits of the wanted sample, two to a byte. */
	wb_buffer_clear(out);
	hi = -1;
	active = 0;
	if (section == NULL)
		active = 1;
	for (;;) {
		ch = fgetc(file);
		if (ch == EOF)
			break;

		/* A comment runs to the end of its line. */
		if (ch == '#') {
			while (ch != EOF && ch != '\n')
				ch = fgetc(file);
			continue;
		}

		/* A marker line names the sample that follows it. */
		if (ch == '@') {
			name_length = 0;
			for (;;) {
				ch = fgetc(file);
				if (ch == EOF || ch == '\n')
					break;
				if (name_length + 1U < sizeof(name)) {
					name[name_length] = (char)ch;
					name_length++;
				}
			}

			name[name_length] = '\0';
			active = 0;
			if (section != NULL && strcmp(name, section) == 0)
				active = 1;
			continue;
		}

		if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
			continue;
		if (ch >= '0' && ch <= '9') {
			nib = ch - '0';
		} else if (ch >= 'a' && ch <= 'f') {
			nib = ch - 'a' + 10;
		} else if (ch >= 'A' && ch <= 'F') {
			nib = ch - 'A' + 10;
		} else {
			fclose(file);
			return EINVAL;
		}

		/* The digits of the other samples are only checked. */
		if (!active)
			continue;
		if (hi < 0) {
			hi = nib;
		} else {
			error = wb_buffer_append_byte(out, (unsigned char)((hi << 4) | nib));
			if (error != 0) {
				fclose(file);
				return error;
			}

			hi = -1;
		}
	}

	/* A sample holds whole bytes. */
	fclose(file);
	if (hi >= 0)
		return EINVAL;

	/* Succeeded: out holds the sample. */
	return 0;
}

#ifndef INDEXED_TEST_REAL_ENGINE
/*
 * Appends one item to the value a buffer holds.  The tests' values are far
 * below the item ceiling, so each call may count from nothing.
 */
static int
put_item(
	struct wb_buffer *buf,
	const struct wb_idb_item *item)
{
	struct wb_idb_value_writer writer;

	writer.out = buf;
	writer.items = 0;
	return wb_idb_value_put(&writer, item);
}

/* Begins a value in a buffer. */
static int
put_begin(
	struct wb_buffer *buf)
{
	struct wb_idb_value_writer writer;

	return wb_idb_value_begin(&writer, buf);
}

/* Helper appending an ASCII string item to a serialized value buffer. */
static int
put_ascii(
	struct wb_buffer *buf,
	const char *text)
{
	uint16_t units[256];
	struct wb_idb_item item;
	size_t len;
	size_t i;

	/* Widens ASCII bytes into temporary UTF-16 storage and encodes them. */
	len = strlen(text);
	if (len > sizeof(units) / sizeof(units[0]))
		return EINVAL;
	for (i = 0; i < len; i++)
		units[i] = (uint16_t)(unsigned char)text[i];
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = len;
	return put_item(buf, &item);
}

/* Helper appending a UTF-16 string item to a serialized value buffer. */
static int
put_units(
	struct wb_buffer *buf,
	const uint16_t *units,
	size_t len)
{
	struct wb_idb_item item;

	/* Encodes the UTF-16 code units. */
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = len;
	return put_item(buf, &item);
}

/* Helper appending a bytes item to a serialized value buffer. */
static int
put_bytes(
	struct wb_buffer *buf,
	const void *bytes,
	size_t len)
{
	struct wb_idb_item item;

	/* Encodes the bytes. */
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_BYTES;
	item.bytes = (const unsigned char *)bytes;
	item.length = len;
	return put_item(buf, &item);
}

/* Helper appending a numeric item to a serialized value buffer. */
static int
put_number(
	struct wb_buffer *buf,
	double value)
{
	struct wb_idb_item item;

	/* Encodes the double item. */
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_NUMBER;
	item.number = value;
	return put_item(buf, &item);
}

/* Helper appending a boolean item to a serialized value buffer. */
static int
put_bool(
	struct wb_buffer *buf,
	int truth)
{
	struct wb_idb_item item;

	/* Encodes true or false. */
	memset(&item, 0, sizeof(item));
	item.type = truth ? WB_IDB_ITEM_TRUE : WB_IDB_ITEM_FALSE;
	return put_item(buf, &item);
}

/* Programmatically constructs the frozen version-1 golden sample containing all 28 letters. */
static int
build_golden_sample(
	struct wb_buffer *buf)
{
	static const uint16_t hiragana_a[1] = { 0x3042U };
	static const unsigned char ab_bytes[4] = { 1U, 2U, 3U, 4U };
	static const unsigned char dv_bytes[2] = { 5U, 6U };
	static const unsigned char img_bytes[4] = { 10U, 20U, 30U, 255U };
	double minus_zero;
	double nan_val;
	int err;

	/* Encodes version 1 and the root object with 30 properties covering every letter. */
	minus_zero = double_from_bits(UINT64_C(0x8000000000000000));
	nan_val = double_from_bits(UINT64_C(0x7ff8000000000001));
	err = put_begin(buf);
	if (err == 0) err = put_ascii(buf, "o");
	if (err == 0) err = put_number(buf, 30.0);
	if (err == 0) err = put_ascii(buf, "u");
	if (err == 0) err = put_ascii(buf, "u");
	if (err == 0) err = put_ascii(buf, "n");
	if (err == 0) err = put_ascii(buf, "n");
	if (err == 0) err = put_ascii(buf, "t");
	if (err == 0) err = put_ascii(buf, "t");
	if (err == 0) err = put_ascii(buf, "f");
	if (err == 0) err = put_ascii(buf, "f");
	if (err == 0) err = put_ascii(buf, "d0");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 42.0);
	if (err == 0) err = put_ascii(buf, "d1");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, minus_zero);
	if (err == 0) err = put_ascii(buf, "d2");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, nan_val);
	if (err == 0) err = put_ascii(buf, "s0");
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "z");
	if (err == 0) err = put_ascii(buf, "s1");
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "hi");
	if (err == 0) err = put_ascii(buf, "s2");
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_units(buf, hiragana_a, 1U);
	if (err == 0) err = put_ascii(buf, "bi");
	if (err == 0) err = put_ascii(buf, "i");
	if (err == 0) err = put_ascii(buf, "-12345678901234567890");
	if (err == 0) err = put_ascii(buf, "ar");
	if (err == 0) err = put_ascii(buf, "a");
	if (err == 0) err = put_number(buf, 3.0);
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "h");
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "");
	if (err == 0) err = put_ascii(buf, "dt");
	if (err == 0) err = put_ascii(buf, "D");
	if (err == 0) err = put_number(buf, 123456.0);
	if (err == 0) err = put_ascii(buf, "nm");
	if (err == 0) err = put_ascii(buf, "N");
	if (err == 0) err = put_number(buf, -2.5);
	if (err == 0) err = put_ascii(buf, "bt");
	if (err == 0) err = put_ascii(buf, "B");
	if (err == 0) err = put_bool(buf, 1);
	if (err == 0) err = put_ascii(buf, "bf");
	if (err == 0) err = put_ascii(buf, "B");
	if (err == 0) err = put_bool(buf, 0);
	if (err == 0) err = put_ascii(buf, "st");
	if (err == 0) err = put_ascii(buf, "S");
	if (err == 0) err = put_ascii(buf, "ab");
	if (err == 0) err = put_ascii(buf, "bj");
	if (err == 0) err = put_ascii(buf, "J");
	if (err == 0) err = put_ascii(buf, "99");
	if (err == 0) err = put_ascii(buf, "rx");
	if (err == 0) err = put_ascii(buf, "R");
	if (err == 0) err = put_ascii(buf, "ab");
	if (err == 0) err = put_ascii(buf, "gi");
	if (err == 0) err = put_ascii(buf, "qx");
	if (err == 0) err = put_ascii(buf, "Q");
	if (err == 0) err = put_ascii(buf, "bad");
	if (err == 0) err = put_ascii(buf, "AbortError");
	if (err == 0) err = put_ascii(buf, "er");
	if (err == 0) err = put_ascii(buf, "E");
	if (err == 0) err = put_ascii(buf, "TypeError");
	if (err == 0) err = put_ascii(buf, "boom");
	if (err == 0) err = put_ascii(buf, "ab");
	if (err == 0) err = put_ascii(buf, "X");
	if (err == 0) err = put_bytes(buf, ab_bytes, 4U);
	if (err == 0) err = put_ascii(buf, "ta");
	if (err == 0) err = put_ascii(buf, "V");
	if (err == 0) err = put_ascii(buf, "Int16Array");
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 11.0);
	if (err == 0) err = put_number(buf, 2.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "dv");
	if (err == 0) err = put_ascii(buf, "W");
	if (err == 0) err = put_ascii(buf, "X");
	if (err == 0) err = put_bytes(buf, dv_bytes, 2U);
	if (err == 0) err = put_number(buf, 0.0);
	if (err == 0) err = put_number(buf, 2.0);
	if (err == 0) err = put_ascii(buf, "mp");
	if (err == 0) err = put_ascii(buf, "M");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "k");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 7.0);
	if (err == 0) err = put_ascii(buf, "se");
	if (err == 0) err = put_ascii(buf, "T");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "gm");
	if (err == 0) err = put_ascii(buf, "G");
	if (err == 0) err = put_ascii(buf, "DOMRect");
	if (err == 0) err = put_number(buf, 4.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_number(buf, 2.0);
	if (err == 0) err = put_number(buf, 3.0);
	if (err == 0) err = put_number(buf, 4.0);
	if (err == 0) err = put_ascii(buf, "bb");
	if (err == 0) err = put_ascii(buf, "L");
	if (err == 0) err = put_ascii(buf, "text/plain");
	if (err == 0) err = put_bytes(buf, "xy", 2U);
	if (err == 0) err = put_ascii(buf, "fl");
	if (err == 0) err = put_ascii(buf, "F");
	if (err == 0) err = put_ascii(buf, "f.txt");
	if (err == 0) err = put_number(buf, 4321.0);
	if (err == 0) err = put_ascii(buf, "text/plain");
	if (err == 0) err = put_bytes(buf, "abc", 3U);
	if (err == 0) err = put_ascii(buf, "im");
	if (err == 0) err = put_ascii(buf, "I");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "srgb");
	if (err == 0) err = put_bytes(buf, img_bytes, 4U);
	return err;
}

/*
 * A TypedArray view of the second value sample and the size of its element.
 */
struct sample_view {
	const char *name;
	unsigned size;
};

/*
 * A geometry interface of the second value sample and how many numbers it has.
 */
struct sample_geometry {
	const char *name;
	unsigned count;
};

/* The twelve view names and element sizes; read-only, program lifetime. */
static const struct sample_view sample_views[] = {
	{ "Int8Array", 1U },
	{ "Uint8Array", 1U },
	{ "Uint8ClampedArray", 1U },
	{ "Int16Array", 2U },
	{ "Uint16Array", 2U },
	{ "Int32Array", 4U },
	{ "Uint32Array", 4U },
	{ "Float16Array", 2U },
	{ "Float32Array", 4U },
	{ "Float64Array", 8U },
	{ "BigInt64Array", 8U },
	{ "BigUint64Array", 8U }
};

/* The seven geometry names, each with one of its counts; read-only, program lifetime. */
static const struct sample_geometry sample_geometries[] = {
	{ "DOMRect", 4U },
	{ "DOMRectReadOnly", 4U },
	{ "DOMPoint", 4U },
	{ "DOMPointReadOnly", 4U },
	{ "DOMQuad", 16U },
	{ "DOMMatrix", 16U },
	{ "DOMMatrixReadOnly", 6U }
};

/* The seven error names a reader makes; read-only, program lifetime. */
static const char *const sample_errors[] = {
	"Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError"
};

/* Appends a property name, the letter of an array and its count. */
static int
put_array_property(
	struct wb_buffer *buf,
	const char *name,
	size_t count)
{
	int err;

	err = put_ascii(buf, name);
	if (err == 0)
		err = put_ascii(buf, "a");
	if (err == 0)
		err = put_number(buf, (double)count);
	return err;
}

/* Builds the views and the data view of the second sample, all over one buffer of 16 bytes. */
static int
build_sample_views(
	struct wb_buffer *buf)
{
	unsigned char sixteen[16];
	size_t i;
	int err;

	for (i = 0; i < sizeof(sixteen); i++)
		sixteen[i] = (unsigned char)i;

	err = put_array_property(buf, "views", 13U);

	/* The first view holds the buffer (object 3); the others refer to it. */
	for (i = 0; err == 0 && i < 12U; i++) {
		err = put_ascii(buf, "V");
		if (err == 0)
			err = put_ascii(buf, sample_views[i].name);
		if (err == 0 && i == 0) {
			err = put_ascii(buf, "X");
			if (err == 0)
				err = put_bytes(buf, sixteen, sizeof(sixteen));
		} else if (err == 0) {
			err = put_ascii(buf, "r");
			if (err == 0)
				err = put_number(buf, 3.0);
		}

		if (err == 0)
			err = put_number(buf, (double)sample_views[i].size);
		if (err == 0)
			err = put_number(buf, 1.0);
	}

	/* The data view of bytes 1 to 3. */
	if (err == 0)
		err = put_ascii(buf, "W");
	if (err == 0)
		err = put_ascii(buf, "r");
	if (err == 0)
		err = put_number(buf, 3.0);
	if (err == 0)
		err = put_number(buf, 1.0);
	if (err == 0)
		err = put_number(buf, 3.0);
	return err;
}

/* Builds the geometries and the errors of the second sample. */
static int
build_sample_interfaces(
	struct wb_buffer *buf)
{
	size_t i;
	unsigned n;
	int err;

	/* Each geometry's numbers count up from 0. */
	err = put_array_property(buf, "geometries", 7U);
	for (i = 0; err == 0 && i < 7U; i++) {
		err = put_ascii(buf, "G");
		if (err == 0)
			err = put_ascii(buf, sample_geometries[i].name);
		if (err == 0)
			err = put_number(buf, (double)sample_geometries[i].count);
		for (n = 0; err == 0 && n < sample_geometries[i].count; n++)
			err = put_number(buf, (double)n);
	}

	/* One error of each name. */
	if (err == 0)
		err = put_array_property(buf, "errors", 7U);
	for (i = 0; err == 0 && i < 7U; i++) {
		err = put_ascii(buf, "E");
		if (err == 0)
			err = put_ascii(buf, sample_errors[i]);
		if (err == 0)
			err = put_ascii(buf, "m");
	}

	return err;
}

/* Builds the numbers, strings and regular expressions of the second sample. */
static int
build_sample_scalars(
	struct wb_buffer *buf)
{
	static const double numbers[] = { -0.0, 0.0, 128.0, 127.0, -1.0, 0.0, 0.0 };
	uint16_t narrow[128];
	uint16_t wide[128];
	uint16_t mixed[2] = { 'a', 0x0100U };
	uint16_t single[6] = { 0x1fU, 0x20U, 0x7eU, 0x7fU, 0xffU, 0x0100U };
	double value;
	size_t i;
	int err;

	/* -0, NaN, 128, 127, -1, 0 and Infinity. */
	err = put_array_property(buf, "numbers", 7U);
	for (i = 0; err == 0 && i < 7U; i++) {
		value = numbers[i];
		if (i == 1U)
			value = double_from_bits(UINT64_C(0x7ff8000000000000));
		if (i == 6U)
			value = double_from_bits(UINT64_C(0x7ff0000000000000));
		err = put_ascii(buf, "d");
		if (err == 0)
			err = put_number(buf, value);
	}

	/* Strings whose length takes two bytes, in both widths, and the edges of the one-unit form. */
	for (i = 0; i < 128U; i++) {
		narrow[i] = 'a';
		wide[i] = 0x3042U;
	}

	if (err == 0)
		err = put_array_property(buf, "strings", 9U);
	if (err == 0)
		err = put_ascii(buf, "s");
	if (err == 0)
		err = put_units(buf, narrow, 128U);
	if (err == 0)
		err = put_ascii(buf, "s");
	if (err == 0)
		err = put_units(buf, wide, 128U);
	if (err == 0)
		err = put_ascii(buf, "s");
	if (err == 0)
		err = put_units(buf, mixed, 2U);
	for (i = 0; err == 0 && i < 6U; i++) {
		err = put_ascii(buf, "s");
		if (err == 0)
			err = put_units(buf, single + i, 1U);
	}

	/* Both ways the flags that exclude each other can be set. */
	if (err == 0)
		err = put_array_property(buf, "flags", 2U);
	if (err == 0)
		err = put_ascii(buf, "R");
	if (err == 0)
		err = put_ascii(buf, "x");
	if (err == 0)
		err = put_ascii(buf, "dgimsuy");
	if (err == 0)
		err = put_ascii(buf, "R");
	if (err == 0)
		err = put_ascii(buf, "x");
	if (err == 0)
		err = put_ascii(buf, "v");
	return err;
}

/* Builds the second value sample ("value-kinds" in the sample file). */
static int
build_kinds_sample(
	struct wb_buffer *buf)
{
	int err;

	err = put_begin(buf);
	if (err == 0)
		err = put_ascii(buf, "o");
	if (err == 0)
		err = put_number(buf, 6.0);
	if (err == 0)
		err = build_sample_views(buf);
	if (err == 0)
		err = build_sample_interfaces(buf);
	if (err == 0)
		err = build_sample_scalars(buf);
	return err;
}

/*
 * One item of the "items" sample: its kind, and its number or the length of
 * its string of 'b'.
 */
struct sample_item {
	int type;
	uint64_t bits;
	size_t length;
};

/* The items of the "items" sample, in order; read-only, program lifetime. */
static const struct sample_item sample_items[] = {
	{ WB_IDB_ITEM_UNDEFINED, 0, 0 },
	{ WB_IDB_ITEM_NULL, 0, 0 },
	{ WB_IDB_ITEM_FALSE, 0, 0 },
	{ WB_IDB_ITEM_TRUE, 0, 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x0000000000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x405fc00000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x4060000000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0xbff0000000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x8000000000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x7ff8000000000000), 0 },
	{ WB_IDB_ITEM_NUMBER, UINT64_C(0x3fe0000000000000), 0 },
	{ WB_IDB_ITEM_STRING, 0, 0 },
	{ WB_IDB_ITEM_STRING, 0, 129U }
};

/* Checks that the writer makes the "items" sample and the reader gives its items back. */
static void
test_item_sample(
	const char *hex_path)
{
	struct wb_buffer file_bytes;
	struct wb_buffer built;
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item item;
	struct wb_idb_item raw;
	uint16_t units[129];
	size_t i;
	size_t n;
	int same;
	int err;

	/* Loads the sample and writes the same items. */
	wb_buffer_init(&file_bytes);
	wb_buffer_init(&built);
	err = load_hex_file(hex_path, "items", &file_bytes);
	check(err == 0 && file_bytes.length > 0, "load the item sample");
	for (i = 0; i < 129U; i++)
		units[i] = 'b';
	err = put_begin(&built);
	for (i = 0; err == 0 && i < sizeof(sample_items) / sizeof(sample_items[0]); i++) {
		memset(&raw, 0, sizeof(raw));
		raw.type = sample_items[i].type;
		raw.number = double_from_bits(sample_items[i].bits);
		raw.units = units;
		raw.length = sample_items[i].length;
		err = put_item(&built, &raw);
	}

	check(err == 0, "encode the item sample");
	check(built.length == file_bytes.length && memcmp(built.data, file_bytes.data, built.length) == 0,
	      "the items are written as the item sample");

	/* Reads the sample's bytes back into the same items. */
	same = 1;
	err = wb_idb_value_reader_init(&reader, file_bytes.data, file_bytes.length);
	check(err == 0, "read the item sample");
	for (i = 0; err == 0 && i < sizeof(sample_items) / sizeof(sample_items[0]); i++) {
		err = wb_idb_value_reader_next(&reader, &item);
		if (err != 0 || item.type != sample_items[i].type) {
			same = 0;
			break;
		}

		if (item.type == WB_IDB_ITEM_NUMBER && double_to_bits(item.number) != sample_items[i].bits)
			same = 0;
		if (item.type != WB_IDB_ITEM_STRING)
			continue;
		if (item.length != sample_items[i].length || item.width != 1U)
			same = 0;
		for (n = 0; n < item.length; n++) {
			if (wb_idb_value_item_unit(&item, n) != 'b')
				same = 0;
		}
	}

	if (err == 0)
		err = wb_idb_value_reader_next(&reader, &item);
	check(same && err == 0 && item.type == WB_IDB_ITEM_DONE, "the item sample reads back as its items");
	wb_buffer_release(&built);
	wb_buffer_release(&file_bytes);
}

/* Checks that the writer makes the second value sample and the validator takes it. */
static void
test_kinds_sample(
	const char *hex_path)
{
	struct wb_buffer file_bytes;
	struct wb_buffer built;
	struct wb_idb_value val;
	int err;

	wb_buffer_init(&file_bytes);
	wb_buffer_init(&built);
	err = load_hex_file(hex_path, "value-kinds", &file_bytes);
	check(err == 0 && file_bytes.length > 0, "load the second value sample");
	err = build_kinds_sample(&built);
	check(err == 0, "encode the second value sample");
	check(built.length == file_bytes.length && memcmp(built.data, file_bytes.data, built.length) == 0,
	      "the second value is written as its sample");
	err = wb_idb_value_open(file_bytes.data, file_bytes.length, &val);
	check(err == 0 && val.object_count == 37U, "the second value sample opens with 37 numbered objects");
	wb_idb_value_close(&val);
	wb_buffer_release(&built);
	wb_buffer_release(&file_bytes);
}

/* Appends the File the third value sample's FileList holds. */
static int
build_later_file(
	struct wb_buffer *buf)
{
	static const unsigned char hi[2] = { 'h', 'i' };
	int err;

	err = put_ascii(buf, "F");
	if (err == 0)
		err = put_ascii(buf, "a");
	if (err == 0)
		err = put_number(buf, 7.0);
	if (err == 0)
		err = put_ascii(buf, "t/x");
	if (err == 0)
		err = put_bytes(buf, hi, sizeof(hi));
	return err;
}

/* Builds the third value sample ("later-kinds" in the sample file). */
static int
build_later_sample(
	struct wb_buffer *buf)
{
	static const unsigned char two[2] = { 1U, 2U };
	static const unsigned char one[1] = { 9U };
	int err;

	err = put_begin(buf);
	if (err == 0) err = put_ascii(buf, "o");
	if (err == 0) err = put_number(buf, 7.0);
	if (err == 0) err = put_ascii(buf, "z");
	if (err == 0) err = put_ascii(buf, "Z");
	if (err == 0) err = put_number(buf, 8.0);
	if (err == 0) err = put_bytes(buf, two, sizeof(two));
	if (err == 0) err = put_ascii(buf, "v");
	if (err == 0) err = put_ascii(buf, "V");
	if (err == 0) err = put_ascii(buf, "Uint8Array");
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "c");
	if (err == 0) err = put_ascii(buf, "C");
	if (err == 0) err = put_ascii(buf, "Error");
	if (err == 0) err = put_ascii(buf, "why");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 5.0);
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "C");
	if (err == 0) err = put_ascii(buf, "TypeError");
	if (err == 0) err = put_ascii(buf, "self");
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 4.0);
	if (err == 0) err = put_ascii(buf, "f");
	if (err == 0) err = put_ascii(buf, "Y");
	if (err == 0) err = put_number(buf, 2.0);
	if (err == 0) err = build_later_file(buf);
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 6.0);
	if (err == 0) err = put_ascii(buf, "x");
	if (err == 0) err = put_ascii(buf, "X");
	if (err == 0) err = put_bytes(buf, one, sizeof(one));
	if (err == 0) err = put_ascii(buf, "e");
	if (err == 0) err = put_ascii(buf, "X");
	if (err == 0) err = put_bytes(buf, NULL, 0U);
	return err;
}

/*
 * Builds the sample of an array with named properties ("array-properties" in
 * the sample file): the value the script
 *     var a = [1, , []]; a[2].k = 'v'; a.id = 7; a.ref = a[2];
 * makes.
 */
static int
build_named_array_sample(
	struct wb_buffer *buf)
{
	int err;

	err = put_begin(buf);
	if (err == 0) err = put_ascii(buf, "A");
	if (err == 0) err = put_number(buf, 3.0);
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "h");
	if (err == 0) err = put_ascii(buf, "A");
	if (err == 0) err = put_number(buf, 0.0);
	if (err == 0) err = put_number(buf, 1.0);
	if (err == 0) err = put_ascii(buf, "k");
	if (err == 0) err = put_ascii(buf, "s");
	if (err == 0) err = put_ascii(buf, "v");
	if (err == 0) err = put_number(buf, 2.0);
	if (err == 0) err = put_ascii(buf, "id");
	if (err == 0) err = put_ascii(buf, "d");
	if (err == 0) err = put_number(buf, 7.0);
	if (err == 0) err = put_ascii(buf, "ref");
	if (err == 0) err = put_ascii(buf, "r");
	if (err == 0) err = put_number(buf, 1.0);
	return err;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The key path helpers below, which the named-array sample uses first. */
static int eval_path_ascii(const struct wb_buffer *buf, const char *path_ascii, int multi_entry, const struct wb_idb_injected *injected, struct wb_idb_key_list *keys, int *status);
static int row_bytes_are(const unsigned char *bytes, size_t length, const char *digits);
#endif

/* Checks that the writer makes the named-array sample and the validator takes it. */
static void
test_named_array_sample(
	const char *hex_path)
{
	static const struct {
		const char *path;
		int status;
		const char *key;
	} rows[] = {
		{ "length", WB_IDB_KEY_FOUND, "10c008000000000000" },
		{ "id", WB_IDB_KEY_FOUND, "10c01c000000000000" },
		{ "ref.k", WB_IDB_KEY_FOUND, "307700" },
		{ "ref.length", WB_IDB_KEY_FOUND, "108000000000000000" },
		{ "no", WB_IDB_KEY_ABSENT, NULL },
		{ "", WB_IDB_KEY_INVALID, NULL }
	};
	struct wb_buffer file_bytes;
	struct wb_buffer built;
	struct wb_idb_value val;
	struct wb_idb_key_list keys;
	char what[96];
	size_t i;
	int st;
	int err;

	wb_buffer_init(&file_bytes);
	wb_buffer_init(&built);
	wb_idb_key_list_init(&keys);
	err = load_hex_file(hex_path, "array-properties", &file_bytes);
	check(err == 0 && file_bytes.length > 0, "load the named-array sample");
	err = build_named_array_sample(&built);
	check(err == 0, "encode the named-array sample");
	check(built.length == file_bytes.length && memcmp(built.data, file_bytes.data, built.length) == 0,
	      "the named array is written as its sample");
	err = wb_idb_value_open(file_bytes.data, file_bytes.length, &val);
	check(err == 0 && val.object_count == 2U, "the named-array sample opens with 2 numbered objects");
	wb_idb_value_close(&val);
#ifndef INDEXED_TEST_ALLOC_HOOK
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		snprintf(what, sizeof(what), "the named-array sample's '%s'", rows[i].path);
		st = -1;
		err = eval_path_ascii(&file_bytes, rows[i].path, 0, NULL, &keys, &st);
		check(err == 0 && st == rows[i].status, what);
		if (rows[i].key != NULL)
			check(keys.count == 1U &&
			      row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, rows[i].key), what);
	}
#else
	(void)rows;
	(void)what;
	(void)i;
	(void)st;
#endif
	wb_idb_key_list_release(&keys);
	wb_buffer_release(&built);
	wb_buffer_release(&file_bytes);
}

/* Checks that the writer makes the third value sample and the validator takes it. */
static void
test_later_sample(
	const char *hex_path)
{
	struct wb_buffer file_bytes;
	struct wb_buffer built;
	struct wb_idb_value val;
	struct wb_idb_item raw;
	struct wb_idb_value_writer writer;
	int err;

	wb_buffer_init(&file_bytes);
	wb_buffer_init(&built);
	err = load_hex_file(hex_path, "later-kinds", &file_bytes);
	check(err == 0 && file_bytes.length > 0, "load the third value sample");
	err = build_later_sample(&built);
	check(err == 0, "encode the third value sample");
	check(built.length == file_bytes.length && memcmp(built.data, file_bytes.data, built.length) == 0,
	      "the third value is written as its sample");
	err = wb_idb_value_open(file_bytes.data, file_bytes.length, &val);
	check(err == 0 && val.object_count == 9U, "the third value sample opens with 9 numbered objects");
	wb_idb_value_close(&val);

	/* Bytes that are not there are refused, with nothing written. */
	wb_buffer_clear(&built);
	err = wb_idb_value_begin(&writer, &built);
	memset(&raw, 0, sizeof(raw));
	raw.type = WB_IDB_ITEM_BYTES;
	raw.length = 1U;
	check(err == 0 && wb_idb_value_put(&writer, &raw) == EINVAL && built.length == 1U, "bytes with no memory are refused");
	wb_buffer_release(&built);
	wb_buffer_release(&file_bytes);
}

/* Generates a random double covering edge values (+/-0, +/-Inf, subnormals, etc.). */
static double
gen_random_double(void)
{
	static const uint64_t specials[] = {
		UINT64_C(0xfff0000000000000),
		UINT64_C(0xffefffffffffffff),
		UINT64_C(0xc000000000000000),
		UINT64_C(0xbff0000000000000),
		UINT64_C(0x8010000000000000),
		UINT64_C(0x800fffffffffffff),
		UINT64_C(0x8000000000000001),
		UINT64_C(0x8000000000000000),
		UINT64_C(0x0000000000000000),
		UINT64_C(0x0000000000000001),
		UINT64_C(0x000fffffffffffff),
		UINT64_C(0x0010000000000000),
		UINT64_C(0x3ff0000000000000),
		UINT64_C(0x4000000000000000),
		UINT64_C(0x7fefffffffffffff),
		UINT64_C(0x7ff0000000000000)
	};
	uint64_t r;
	uint64_t bits;

	/* Half the time picks an edge case; otherwise generates a random non-NaN bit pattern. */
	r = rng_next();
	if ((r & 1U) == 0U)
		return double_from_bits(specials[(r >> 1) % (sizeof(specials) / sizeof(specials[0]))]);
	for (;;) {
		bits = rng_next();
		if ((bits & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000) &&
		    (bits & UINT64_C(0x000fffffffffffff)) != 0U)
			continue;
		return double_from_bits(bits);
	}
}

/* Generates a random UTF-16 code unit emphasizing encoding boundaries and surrogates. */
static uint16_t
gen_random_unit(void)
{
	static const uint16_t edges[] = {
		0x0000U, 0x0001U, 0x0020U, 0x007dU, 0x007eU, 0x007fU, 0x0080U,
		0x00feU, 0x00ffU, 0x0100U, 0x407dU, 0x407eU, 0x407fU, 0x4080U,
		0xd7ffU, 0xd800U, 0xdbffU, 0xdc00U, 0xdfffU, 0xe000U, 0xfffeU, 0xffffU
	};
	uint64_t r;

	/* Mixes boundary units with uniform 16-bit code units. */
	r = rng_next();
	if ((r & 3U) != 0U)
		return edges[(r >> 2) % (sizeof(edges) / sizeof(edges[0]))];
	return (uint16_t)(r >> 16);
}

/* Generates a random binary byte emphasizing 0x00/0x7E/0x7F/0xFF boundaries. */
static unsigned char
gen_random_byte(void)
{
	static const unsigned char edges[] = {
		0x00U, 0x01U, 0x7dU, 0x7eU, 0x7fU, 0x80U, 0x81U, 0xfeU, 0xffU
	};
	uint64_t r;

	/* Mixes boundary bytes with uniform 8-bit bytes. */
	r = rng_next();
	if ((r & 3U) != 0U)
		return edges[(r >> 2) % (sizeof(edges) / sizeof(edges[0]))];
	return (unsigned char)(r >> 8);
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/*
 * Naive IndexedDB key AST used as an independent reference oracle for
 * IndexedDB 3.0 section 2.4 key comparison and round-trip testing.
 */
enum ref_key_type {
	REF_NUMBER = 0,
	REF_DATE = 1,
	REF_STRING = 2,
	REF_BINARY = 3,
	REF_ARRAY = 4
};

struct ref_key {
	int type;
	double number;
	uint16_t *units;
	unsigned char *bytes;
	struct ref_key *elems;
	size_t length;
};

/* Frees a reference key AST recursively (bounded depth <= 8 in tests). */
static void
ref_key_free(
	struct ref_key *key)
{
	size_t i;

	/* Releases owned payloads and child elements. */
	if (key->type == REF_STRING)
		free(key->units);
	else if (key->type == REF_BINARY)
		free(key->bytes);
	else if (key->type == REF_ARRAY) {
		for (i = 0; i < key->length; i++)
			ref_key_free(&key->elems[i]);
		free(key->elems);
	}
	memset(key, 0, sizeof(*key));
}

/* Generates a random reference key AST up to max_depth. */
static void
ref_key_gen(
	struct ref_key *key,
	unsigned depth)
{
	uint64_t r;
	size_t i;

	/* Picks a key type (disallowing nested arrays past depth 4). */
	memset(key, 0, sizeof(*key));
	r = rng_next();
	if (depth >= 4U)
		key->type = (int)(r % 4U);
	else
		key->type = (int)(r % 5U);
	switch (key->type) {
	case REF_NUMBER:
		key->number = gen_random_double();
		break;
	case REF_DATE:
		key->number = gen_random_double();
		if (double_to_bits(key->number) == UINT64_C(0x8000000000000000))
			key->number = 0.0;
		break;
	case REF_STRING:
		key->length = (size_t)(rng_next() % 8U);
		if (key->length != 0) {
			key->units = (uint16_t *)malloc(key->length * sizeof(uint16_t));
			for (i = 0; i < key->length; i++)
				key->units[i] = gen_random_unit();
		}
		break;
	case REF_BINARY:
		key->length = (size_t)(rng_next() % 8U);
		if (key->length != 0) {
			key->bytes = (unsigned char *)malloc(key->length);
			for (i = 0; i < key->length; i++)
				key->bytes[i] = gen_random_byte();
		}
		break;
	case REF_ARRAY:
		key->length = (size_t)(rng_next() % 4U);
		if (key->length != 0) {
			key->elems = (struct ref_key *)calloc(key->length, sizeof(struct ref_key));
			for (i = 0; i < key->length; i++)
				ref_key_gen(&key->elems[i], depth + 1U);
		}
		break;
	}
}

/* Clones a reference key AST and mutates one leaf/tail to exercise shared prefixes. */
static void
ref_key_clone_mutate(
	const struct ref_key *src,
	struct ref_key *dst,
	unsigned depth)
{
	size_t i;
	size_t new_len;

	/* Copies structure, occasionally extending or truncating to create common prefixes. */
	memset(dst, 0, sizeof(*dst));
	dst->type = src->type;
	switch (src->type) {
	case REF_NUMBER:
		dst->number = (rng_next() & 1U) ? src->number : gen_random_double();
		break;
	case REF_DATE:
		dst->number = (rng_next() & 1U) ? src->number : gen_random_double();
		if (double_to_bits(dst->number) == UINT64_C(0x8000000000000000))
			dst->number = 0.0;
		break;
	case REF_STRING:
		new_len = src->length;
		if ((rng_next() & 1U) && new_len > 0)
			new_len--;
		else
			new_len++;
		dst->length = new_len;
		if (new_len != 0) {
			dst->units = (uint16_t *)malloc(new_len * sizeof(uint16_t));
			for (i = 0; i < new_len; i++) {
				if (i < src->length)
					dst->units[i] = src->units[i];
				else
					dst->units[i] = gen_random_unit();
			}
		}
		break;
	case REF_BINARY:
		new_len = src->length;
		if ((rng_next() & 1U) && new_len > 0)
			new_len--;
		else
			new_len++;
		dst->length = new_len;
		if (new_len != 0) {
			dst->bytes = (unsigned char *)malloc(new_len);
			for (i = 0; i < new_len; i++) {
				if (i < src->length)
					dst->bytes[i] = src->bytes[i];
				else
					dst->bytes[i] = gen_random_byte();
			}
		}
		break;
	case REF_ARRAY:
		new_len = src->length;
		if ((rng_next() & 1U) && new_len > 0)
			new_len--;
		else
			new_len++;
		dst->length = new_len;
		if (new_len != 0) {
			dst->elems = (struct ref_key *)calloc(new_len, sizeof(struct ref_key));
			for (i = 0; i < new_len; i++) {
				if (i < src->length)
					ref_key_clone_mutate(&src->elems[i], &dst->elems[i], depth + 1U);
				else
					ref_key_gen(&dst->elems[i], depth + 1U);
			}
		}
		break;
	}
}

/* Naive IndexedDB 3.0 section 2.4 comparator over reference key ASTs. */
static int
ref_key_compare(
	const struct ref_key *a,
	const struct ref_key *b)
{
	size_t min_len;
	size_t i;
	int cmp;

	/* Type precedence: number < date < string < binary < array. */
	if (a->type < b->type)
		return -1;
	if (a->type > b->type)
		return 1;
	switch (a->type) {
	case REF_NUMBER:
	case REF_DATE:
		if (a->number < b->number)
			return -1;
		if (a->number > b->number)
			return 1;
		return 0;
	case REF_STRING:
		min_len = a->length < b->length ? a->length : b->length;
		for (i = 0; i < min_len; i++) {
			if (a->units[i] < b->units[i])
				return -1;
			if (a->units[i] > b->units[i])
				return 1;
		}
		if (a->length < b->length)
			return -1;
		if (a->length > b->length)
			return 1;
		return 0;
	case REF_BINARY:
		min_len = a->length < b->length ? a->length : b->length;
		for (i = 0; i < min_len; i++) {
			if (a->bytes[i] < b->bytes[i])
				return -1;
			if (a->bytes[i] > b->bytes[i])
				return 1;
		}
		if (a->length < b->length)
			return -1;
		if (a->length > b->length)
			return 1;
		return 0;
	case REF_ARRAY:
		min_len = a->length < b->length ? a->length : b->length;
		for (i = 0; i < min_len; i++) {
			cmp = ref_key_compare(&a->elems[i], &b->elems[i]);
			if (cmp != 0)
				return cmp;
		}
		if (a->length < b->length)
			return -1;
		if (a->length > b->length)
			return 1;
		return 0;
	}
	return 0;
}

/* Encodes a reference key AST into a wb_idb_key_writer. */
static int
ref_key_encode(
	const struct ref_key *key,
	struct wb_idb_key_writer *writer)
{
	size_t i;
	int err;

	/* Emits the key and all nested array elements. */
	switch (key->type) {
	case REF_NUMBER:
		return wb_idb_key_writer_number(writer, key->number);
	case REF_DATE:
		return wb_idb_key_writer_date(writer, key->number);
	case REF_STRING:
		return wb_idb_key_writer_string(writer, key->units, key->length);
	case REF_BINARY:
		return wb_idb_key_writer_binary(writer, key->bytes, key->length);
	case REF_ARRAY:
		err = wb_idb_key_writer_array_open(writer);
		if (err != 0)
			return err;
		for (i = 0; i < key->length; i++) {
			err = ref_key_encode(&key->elems[i], writer);
			if (err != 0)
				return err;
		}
		return wb_idb_key_writer_array_close(writer);
	}
	return EINVAL;
}

/* Verifies that streaming tokens from reader match the reference key AST. */
static int
ref_key_verify_reader(
	const struct ref_key *key,
	struct wb_idb_key_reader *reader,
	int check_minus_zero_bit)
{
	struct wb_idb_key_token token;
	uint64_t got_bits;
	uint64_t want_bits;
	size_t i;
	int err;

	/* Reads the next token and matches it against the expected AST node. */
	err = wb_idb_key_reader_next(reader, &token);
	if (err != 0)
		return 0;
	switch (key->type) {
	case REF_NUMBER:
		if (token.kind != WB_IDB_KEY_NUMBER)
			return 0;
		got_bits = double_to_bits(token.number);
		want_bits = double_to_bits(key->number);
		if (!check_minus_zero_bit && want_bits == UINT64_C(0x8000000000000000))
			want_bits = 0U;
		return got_bits == want_bits;
	case REF_DATE:
		if (token.kind != WB_IDB_KEY_DATE)
			return 0;
		return double_to_bits(token.number) == double_to_bits(key->number);
	case REF_STRING:
		if (token.kind != WB_IDB_KEY_STRING || token.length != key->length)
			return 0;
		if (key->length != 0 && memcmp(token.units, key->units, key->length * sizeof(uint16_t)) != 0)
			return 0;
		return 1;
	case REF_BINARY:
		if (token.kind != WB_IDB_KEY_BINARY || token.length != key->length)
			return 0;
		if (key->length != 0 && memcmp(token.bytes, key->bytes, key->length) != 0)
			return 0;
		return 1;
	case REF_ARRAY:
		if (token.kind != WB_IDB_KEY_ARRAY_OPEN)
			return 0;
		for (i = 0; i < key->length; i++) {
			if (!ref_key_verify_reader(&key->elems[i], reader, check_minus_zero_bit))
				return 0;
		}
		err = wb_idb_key_reader_next(reader, &token);
		return err == 0 && token.kind == WB_IDB_KEY_ARRAY_CLOSE;
	}
	return 0;
}

/* Suite 1: ordering against the 15 Chromium keys and 100,000 random key pairs. */
static void
test_key_order(void)
{
	static const int expected_order[15] = {
		9, 10, 11, 14, 8, 4, 5, 3, 6, 7, 13, 12, 0, 2, 1
	};
	struct wb_idb_key_writer writers[15];
	int indices[15];
	uint16_t u_a[1] = { 'a' };
	uint16_t u_b[1] = { 'b' };
	uint16_t u_nul[1] = { 0x0000U };
	uint16_t u_sur[1] = { 0xd800U };
	uint16_t u_max[1] = { 0xffffU };
	unsigned char bin_12[2] = { 1U, 255U };
	struct ref_key ka;
	struct ref_key kb;
	struct wb_idb_key_writer wa;
	struct wb_idb_key_writer wb;
	struct wb_idb_key_writer w_zero;
	int i;
	int j;
	int tmp;
	int cmp_got;
	int cmp_want;
	int mismatches;
	unsigned pair;

	/* Encodes the 15 reference keys in the exact source order. */
	for (i = 0; i < 15; i++) {
		wb_idb_key_writer_begin(&writers[i]);
		indices[i] = i;
	}
	/* 0: [] */
	check(wb_idb_key_writer_array_open(&writers[0]) == 0 &&
	      wb_idb_key_writer_array_close(&writers[0]) == 0 &&
	      wb_idb_key_writer_end(&writers[0]) == 0, "order key 0");
	/* 1: ['a'] */
	check(wb_idb_key_writer_array_open(&writers[1]) == 0 &&
	      wb_idb_key_writer_string(&writers[1], u_a, 1U) == 0 &&
	      wb_idb_key_writer_array_close(&writers[1]) == 0 &&
	      wb_idb_key_writer_end(&writers[1]) == 0, "order key 1");
	/* 2: [1, [2]] */
	check(wb_idb_key_writer_array_open(&writers[2]) == 0 &&
	      wb_idb_key_writer_number(&writers[2], 1.0) == 0 &&
	      wb_idb_key_writer_array_open(&writers[2]) == 0 &&
	      wb_idb_key_writer_number(&writers[2], 2.0) == 0 &&
	      wb_idb_key_writer_array_close(&writers[2]) == 0 &&
	      wb_idb_key_writer_array_close(&writers[2]) == 0 &&
	      wb_idb_key_writer_end(&writers[2]) == 0, "order key 2");
	/* 3: 'b' */
	check(wb_idb_key_writer_string(&writers[3], u_b, 1U) == 0 &&
	      wb_idb_key_writer_end(&writers[3]) == 0, "order key 3");
	/* 4: '' */
	check(wb_idb_key_writer_string(&writers[4], NULL, 0U) == 0 &&
	      wb_idb_key_writer_end(&writers[4]) == 0, "order key 4");
	/* 5: '\u0000' */
	check(wb_idb_key_writer_string(&writers[5], u_nul, 1U) == 0 &&
	      wb_idb_key_writer_end(&writers[5]) == 0, "order key 5");
	/* 6: '\ud800' */
	check(wb_idb_key_writer_string(&writers[6], u_sur, 1U) == 0 &&
	      wb_idb_key_writer_end(&writers[6]) == 0, "order key 6");
	/* 7: '\uffff' */
	check(wb_idb_key_writer_string(&writers[7], u_max, 1U) == 0 &&
	      wb_idb_key_writer_end(&writers[7]) == 0, "order key 7");
	/* 8: Date(0) */
	check(wb_idb_key_writer_date(&writers[8], 0.0) == 0 &&
	      wb_idb_key_writer_end(&writers[8]) == 0, "order key 8");
	/* 9: -Infinity */
	check(wb_idb_key_writer_number(&writers[9], double_from_bits(UINT64_C(0xfff0000000000000))) == 0 &&
	      wb_idb_key_writer_end(&writers[9]) == 0, "order key 9");
	/* 10: -0 */
	check(wb_idb_key_writer_number(&writers[10], double_from_bits(UINT64_C(0x8000000000000000))) == 0 &&
	      wb_idb_key_writer_end(&writers[10]) == 0, "order key 10");
	/* 11: 1 */
	check(wb_idb_key_writer_number(&writers[11], 1.0) == 0 &&
	      wb_idb_key_writer_end(&writers[11]) == 0, "order key 11");
	/* 12: Uint8Array([1, 255]) */
	check(wb_idb_key_writer_binary(&writers[12], bin_12, 2U) == 0 &&
	      wb_idb_key_writer_end(&writers[12]) == 0, "order key 12");
	/* 13: Uint8Array([]) */
	check(wb_idb_key_writer_binary(&writers[13], NULL, 0U) == 0 &&
	      wb_idb_key_writer_end(&writers[13]) == 0, "order key 13");
	/* 14: 1e308 */
	check(wb_idb_key_writer_number(&writers[14], 1e308) == 0 &&
	      wb_idb_key_writer_end(&writers[14]) == 0, "order key 14");

	/* Sorts the 15 indices using wb_idb_key_compare and checks the order. */
	for (i = 0; i < 15; i++) {
		for (j = i + 1; j < 15; j++) {
			cmp_got = wb_idb_key_compare(writers[indices[i]].key.data,
						     writers[indices[i]].key.length,
						     writers[indices[j]].key.data,
						     writers[indices[j]].key.length);
			if (cmp_got > 0) {
				tmp = indices[i];
				indices[i] = indices[j];
				indices[j] = tmp;
			}
		}
	}
	mismatches = 0;
	for (i = 0; i < 15; i++) {
		if (indices[i] != expected_order[i])
			mismatches++;
	}
	check(mismatches == 0, "15 reference keys sort in exact spec order");

	/* Verifies -0 compares equal to +0 while preserving -0 in original bytes. */
	wb_idb_key_writer_begin(&w_zero);
	check(wb_idb_key_writer_number(&w_zero, 0.0) == 0 && wb_idb_key_writer_end(&w_zero) == 0, "+0 key");
	check(writers[10].minus_zero == 1, "-0 sets minus_zero");
	check(w_zero.minus_zero == 0 && w_zero.original.data == NULL, "+0 allocates no original buffer");
	check(wb_idb_key_compare(writers[10].key.data, writers[10].key.length, w_zero.key.data, w_zero.key.length) == 0, "-0 equals +0 in compare");
	wb_idb_key_writer_release(&w_zero);
	for (i = 0; i < 15; i++)
		wb_idb_key_writer_release(&writers[i]);

	/* Compares 100,000 random key pairs against the naive spec comparator. */
	mismatches = 0;
	for (pair = 0; pair < 100000U; pair++) {
		ref_key_gen(&ka, 0U);
		if ((pair & 1U) == 0U)
			ref_key_gen(&kb, 0U);
		else
			ref_key_clone_mutate(&ka, &kb, 0U);
		wb_idb_key_writer_begin(&wa);
		wb_idb_key_writer_begin(&wb);
		if (ref_key_encode(&ka, &wa) != 0 || wb_idb_key_writer_end(&wa) != 0 ||
		    ref_key_encode(&kb, &wb) != 0 || wb_idb_key_writer_end(&wb) != 0) {
			mismatches++;
		} else {
			cmp_got = wb_idb_key_compare(wa.key.data, wa.key.length, wb.key.data, wb.key.length);
			cmp_want = ref_key_compare(&ka, &kb);
			if (cmp_got != cmp_want)
				mismatches++;
		}
		wb_idb_key_writer_release(&wa);
		wb_idb_key_writer_release(&wb);
		ref_key_free(&ka);
		ref_key_free(&kb);
	}
	check(mismatches == 0, "100,000 random key pairs match naive spec comparator");
}

/* Suite 2: key round-trip, -0 handling, composite key splitting, and canonical rejections. */
static void
test_key_roundtrip(void)
{
	struct ref_key ka;
	struct ref_key kb;
	struct wb_idb_key_writer wa;
	struct wb_idb_key_writer wb;
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	struct wb_buffer combo;
	unsigned char bad_overlong_str[] = { 0x30U, 0xc0U, 0x40U, 0x7eU, 0x00U };
	unsigned char bad_high_str[] = { 0x30U, 0xc1U, 0x00U, 0x00U, 0x00U };
	unsigned char bad_bin_tail[] = { 0x40U, 0x80U, 0x81U, 0x00U };
	unsigned char bad_bin_lead[] = { 0x40U, 0x81U, 0x00U, 0x00U };
	unsigned char bad_nan_num[] = { 0x10U, 0xffU, 0xf8U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	unsigned char bad_mzero_date[] = { 0x20U, 0x7fU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
	unsigned char mzero_num[] = { 0x10U, 0x7fU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
	unsigned char *big_buf;
	size_t used1;
	size_t used2;
	unsigned i;
	int err;
	int failures_here;

	/* Round-trips 5,000 random keys and composite index+primary splits. */
	failures_here = 0;
	wb_buffer_init(&combo);
	for (i = 0; i < 5000U; i++) {
		ref_key_gen(&ka, 0U);
		ref_key_gen(&kb, 0U);
		wb_idb_key_writer_begin(&wa);
		wb_idb_key_writer_begin(&wb);
		if (ref_key_encode(&ka, &wa) != 0 || wb_idb_key_writer_end(&wa) != 0 ||
		    ref_key_encode(&kb, &wb) != 0 || wb_idb_key_writer_end(&wb) != 0) {
			failures_here++;
		} else {
			/* Checks comparison bytes round-trip. */
			wb_idb_key_reader_init(&reader, wa.key.data, wa.key.length, 0);
			if (!ref_key_verify_reader(&ka, &reader, 0) ||
			    wb_idb_key_reader_next(&reader, &token) != 0 ||
			    token.kind != WB_IDB_KEY_DONE)
				failures_here++;
			wb_idb_key_reader_release(&reader);

			/* Checks original bytes round-trip when -0 was present. */
			if (wa.minus_zero) {
				if (wb_idb_key_measure(wa.original.data, wa.original.length, 0, &used1) != EINVAL)
					failures_here++;
				if (wb_idb_key_measure(wa.original.data, wa.original.length, 1, &used1) != 0 ||
				    used1 != wa.original.length)
					failures_here++;
				wb_idb_key_reader_init(&reader, wa.original.data, wa.original.length, 1);
				if (!ref_key_verify_reader(&ka, &reader, 1) ||
				    wb_idb_key_reader_next(&reader, &token) != 0 ||
				    token.kind != WB_IDB_KEY_DONE)
					failures_here++;
				wb_idb_key_reader_release(&reader);
			}

			/* Concatenates index key + primary key and splits via measure. */
			wb_buffer_clear(&combo);
			(void)wb_buffer_append(&combo, wa.key.data, wa.key.length);
			(void)wb_buffer_append(&combo, wb.key.data, wb.key.length);
			if (wb_idb_key_measure(combo.data, combo.length, 0, &used1) != 0 || used1 != wa.key.length)
				failures_here++;
			if (wb_idb_key_measure(combo.data + used1, combo.length - used1, 0, &used2) != 0 || used2 != wb.key.length)
				failures_here++;
		}
		wb_idb_key_writer_release(&wa);
		wb_idb_key_writer_release(&wb);
		ref_key_free(&ka);
		ref_key_free(&kb);
	}
	wb_buffer_release(&combo);
	check(failures_here == 0, "5,000 random key round-trips and composite key splits");

	/* Verifies -0 nested inside an array preserves prefix bytes and -0 sign. */
	wb_idb_key_writer_begin(&wa);
	check(wb_idb_key_writer_array_open(&wa) == 0 &&
	      wb_idb_key_writer_number(&wa, 7.0) == 0 &&
	      wb_idb_key_writer_number(&wa, double_from_bits(UINT64_C(0x8000000000000000))) == 0 &&
	      wb_idb_key_writer_array_close(&wa) == 0 &&
	      wb_idb_key_writer_end(&wa) == 0, "nested -0 write");
	check(wa.minus_zero == 1 && wa.original.length == wa.key.length, "nested -0 original buffer length");
	wb_idb_key_reader_init(&reader, wa.original.data, wa.original.length, 1);
	check(wb_idb_key_reader_next(&reader, &token) == 0 && token.kind == WB_IDB_KEY_ARRAY_OPEN, "nested -0 open");
	check(wb_idb_key_reader_next(&reader, &token) == 0 && token.kind == WB_IDB_KEY_NUMBER && token.number == 7.0, "nested -0 first elem");
	check(wb_idb_key_reader_next(&reader, &token) == 0 && token.kind == WB_IDB_KEY_NUMBER &&
	      double_to_bits(token.number) == UINT64_C(0x8000000000000000), "nested -0 keeps sign bit");
	check(wb_idb_key_reader_next(&reader, &token) == 0 && token.kind == WB_IDB_KEY_ARRAY_CLOSE, "nested -0 close");
	check(wb_idb_key_reader_next(&reader, &token) == 0 && token.kind == WB_IDB_KEY_DONE, "nested -0 done");
	wb_idb_key_reader_release(&reader);
	wb_idb_key_writer_release(&wa);

	/* Verifies non-canonical and invalid key encodings are rejected. */
	check(wb_idb_key_measure(bad_overlong_str, sizeof(bad_overlong_str), 0, &used1) == EINVAL, "reject overlong 0xc0 string");
	check(wb_idb_key_measure(bad_high_str, sizeof(bad_high_str), 0, &used1) == EINVAL, "reject 0xc1 string");
	check(wb_idb_key_measure(bad_bin_tail, sizeof(bad_bin_tail), 0, &used1) == EINVAL, "reject binary 0x80 0x81");
	check(wb_idb_key_measure(bad_bin_lead, sizeof(bad_bin_lead), 0, &used1) == EINVAL, "reject binary 0x81");
	check(wb_idb_key_measure(bad_nan_num, sizeof(bad_nan_num), 1, &used1) == EINVAL, "reject NaN number");
	check(wb_idb_key_measure(bad_mzero_date, sizeof(bad_mzero_date), 1, &used1) == EINVAL, "reject -0 date");
	check(wb_idb_key_measure(mzero_num, sizeof(mzero_num), 0, &used1) == EINVAL, "reject -0 num when original=0");
	check(wb_idb_key_measure(mzero_num, sizeof(mzero_num), 1, &used1) == 0 && used1 == 9U, "accept -0 num when original=1");

	/* Verifies writer rejects NaN, empty key, unclosed array, double root, and depth 65. */
	wb_idb_key_writer_begin(&wa);
	check(wb_idb_key_writer_number(&wa, double_from_bits(UINT64_C(0x7ff8000000000000))) == EINVAL, "writer rejects NaN number");
	wb_idb_key_writer_release(&wa);
	wb_idb_key_writer_begin(&wa);
	check(wb_idb_key_writer_date(&wa, double_from_bits(UINT64_C(0x7ff8000000000000))) == EINVAL, "writer rejects NaN date");
	wb_idb_key_writer_release(&wa);
	wb_idb_key_writer_begin(&wa);
	check(wb_idb_key_writer_end(&wa) == EINVAL, "writer rejects empty key");
	wb_idb_key_writer_release(&wa);
	wb_idb_key_writer_begin(&wa);
	check(wb_idb_key_writer_number(&wa, 1.0) == 0 && wb_idb_key_writer_number(&wa, 2.0) == EINVAL, "writer rejects second root");
	wb_idb_key_writer_release(&wa);

	/* Verifies exact depth 64 succeeds and depth 65 returns E2BIG. */
	wb_idb_key_writer_begin(&wa);
	err = 0;
	for (i = 0; i < 64U && err == 0; i++)
		err = wb_idb_key_writer_array_open(&wa);
	check(err == 0, "depth 64 open succeeds");
	check(wb_idb_key_writer_array_open(&wa) == E2BIG, "depth 65 open returns E2BIG");
	wb_idb_key_writer_release(&wa);
	wb_idb_key_writer_begin(&wa);
	err = 0;
	for (i = 0; i < 64U && err == 0; i++)
		err = wb_idb_key_writer_array_open(&wa);
	for (i = 0; i < 64U && err == 0; i++)
		err = wb_idb_key_writer_array_close(&wa);
	if (err == 0)
		err = wb_idb_key_writer_end(&wa);
	check(err == 0 && wb_idb_key_measure(wa.key.data, wa.key.length, 0, &used1) == 0 && used1 == 128U, "depth 64 closes and measures");
	wb_idb_key_writer_release(&wa);

	/* Verifies exact 1 MiB key succeeds and 1 MiB + 1 returns E2BIG. */
	big_buf = (unsigned char *)malloc(WB_IDB_KEY_MAX);
	check(big_buf != NULL, "alloc 1 MiB test buffer");
	if (big_buf != NULL) {
		memset(big_buf, 0x41, WB_IDB_KEY_MAX);
		wb_idb_key_writer_begin(&wa);
		check(wb_idb_key_writer_binary(&wa, big_buf, WB_IDB_KEY_MAX - 2U) == 0 &&
		      wb_idb_key_writer_end(&wa) == 0 && wa.key.length == WB_IDB_KEY_MAX, "exact 1 MiB binary key succeeds");
		check(wb_idb_key_measure(wa.key.data, wa.key.length, 0, &used1) == 0 && used1 == WB_IDB_KEY_MAX, "exact 1 MiB key measures");
		wb_idb_key_writer_release(&wa);
		wb_idb_key_writer_begin(&wa);
		check(wb_idb_key_writer_binary(&wa, big_buf, WB_IDB_KEY_MAX - 1U) == E2BIG, "1 MiB + 1 binary key returns E2BIG");
		wb_idb_key_writer_release(&wa);
		free(big_buf);
	}
}

/* Suite 3: shortest prefix separator on 100,000 random pairs. */
static void
test_key_separator(void)
{
	struct wb_buffer sep;
	unsigned char a[32];
	unsigned char b[32];
	size_t alen;
	size_t blen;
	size_t i;
	size_t common;
	unsigned iter;
	int cmp;
	int errs;

	/* Verifies empty before yields empty separator and unordered inputs fail. */
	wb_buffer_init(&sep);
	a[0] = 0x10U;
	a[1] = 0x80U;
	check(wb_idb_key_separator(NULL, 0U, a, 2U, &sep) == 0 && sep.length == 0, "empty before yields empty separator");
	check(wb_idb_key_separator(a, 2U, a, 2U, &sep) == EINVAL, "equal keys rejected by separator");
	b[0] = 0x05U;
	check(wb_idb_key_separator(a, 2U, b, 1U, &sep) == EINVAL, "before > at rejected by separator");

	/* Tests 100,000 random ordered pairs (before < at). */
	errs = 0;
	for (iter = 0; iter < 100000U; iter++) {
		alen = 1U + (size_t)(rng_next() % 24U);
		blen = 1U + (size_t)(rng_next() % 24U);
		common = (size_t)(rng_next() % (alen < blen ? alen + 1U : blen + 1U));
		for (i = 0; i < alen; i++)
			a[i] = (unsigned char)(rng_next() & 0xffU);
		for (i = 0; i < blen; i++)
			b[i] = i < common ? a[i] : (unsigned char)(rng_next() & 0xffU);
		cmp = wb_idb_key_compare(a, alen, b, blen);
		if (cmp == 0) {
			if (blen < sizeof(b))
				b[blen++] = 0x00U;
			else
				continue;
			cmp = -1;
		}
		if (cmp > 0) {
			/* Swaps a and b so a < b. */
			unsigned char tmp_buf[32];
			size_t tmp_len;

			memcpy(tmp_buf, a, alen);
			memcpy(a, b, blen);
			memcpy(b, tmp_buf, alen);
			tmp_len = alen;
			alen = blen;
			blen = tmp_len;
		}
		if (wb_idb_key_separator(a, alen, b, blen, &sep) != 0) {
			errs++;
			continue;
		}
		if (sep.length == 0 || sep.length > blen || memcmp(sep.data, b, sep.length) != 0)
			errs++;
		if (!(wb_idb_key_compare(a, alen, sep.data, sep.length) < 0))
			errs++;
		if (!(wb_idb_key_compare(sep.data, sep.length, b, blen) <= 0))
			errs++;
		if (wb_idb_key_compare(a, alen, sep.data, sep.length - 1U) < 0)
			errs++;
	}
	wb_buffer_release(&sep);
	check(errs == 0, "100,000 random separator pairs satisfy before < x <= at and minimality");
}

#endif /* !INDEXED_TEST_ALLOC_HOOK */

/* Suite 4: golden sample verification and canonical wire-format checks. */
static void
test_value_sample(
	const char *hex_path,
	struct wb_buffer *golden_out)
{
	struct wb_buffer built;
	struct wb_buffer tmp;
	struct wb_idb_value val;
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item item;
	struct wb_idb_item raw_item;
	unsigned char bad_leb[] = { 0x01U, 0x05U, 0x80U, 0x00U };
	unsigned char bad_num_small[] = { 0x01U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	unsigned char bad_nan[] = { 0x01U, 0x04U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0xf8U, 0x7fU };
	unsigned char bad_ascii_s1[] = { 0x01U, 0x05U, 0x01U, 0x61U };
	unsigned char bad_narrow_s2[] = { 0x01U, 0x06U, 0x01U, 0x61U, 0x00U };
	unsigned char bad_port[] = { 0x01U, 0x50U, 0x80U };
	unsigned char bad_hole_root[] = { 0x01U, 0x68U };
	unsigned char bad_version[] = { 0x02U, 0x75U };
	int err;

	/* Loads frozen sample from disk and checks byte-for-byte match against encoder. */
	wb_buffer_init(&built);
	err = load_hex_file(hex_path, NULL, golden_out);
	check(err == 0 && golden_out->length > 0, "load golden sample .hex");
	err = build_golden_sample(&built);
	check(err == 0, "encode golden sample");
	check(built.length == golden_out->length &&
	      memcmp(built.data, golden_out->data, built.length) == 0,
	      "encoded sample matches frozen tests/data/browser-indexed-value-1.hex byte-for-byte");
	wb_buffer_release(&built);

	/* Opens the frozen sample and verifies exact object count (21 objects: ids 0..20). */
	err = wb_idb_value_open(golden_out->data, golden_out->length, &val);
	check(err == 0 && val.object_count == 21U, "golden sample opens with 21 numbered objects");
	wb_idb_value_close(&val);

	/* Verifies raw item round-trip for undefined, null, false, true, -0, NaN, small int, 128. */
	wb_buffer_init(&tmp);
	check(put_begin(&tmp) == 0, "raw begin");
	memset(&raw_item, 0, sizeof(raw_item));
	raw_item.type = WB_IDB_ITEM_UNDEFINED;
	check(put_item(&tmp, &raw_item) == 0, "put undefined");
	raw_item.type = WB_IDB_ITEM_NULL;
	check(put_item(&tmp, &raw_item) == 0, "put null");
	raw_item.type = WB_IDB_ITEM_FALSE;
	check(put_item(&tmp, &raw_item) == 0, "put false");
	raw_item.type = WB_IDB_ITEM_TRUE;
	check(put_item(&tmp, &raw_item) == 0, "put true");
	raw_item.type = WB_IDB_ITEM_NUMBER;
	raw_item.number = 127.0;
	check(put_item(&tmp, &raw_item) == 0, "put 127");
	raw_item.number = 128.0;
	check(put_item(&tmp, &raw_item) == 0, "put 128");
	check(wb_idb_value_reader_init(&reader, tmp.data, tmp.length) == 0, "raw reader init");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_UNDEFINED, "read undefined");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_NULL, "read null");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_FALSE, "read false");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_TRUE, "read true");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_NUMBER && item.number == 127.0, "read 127");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_NUMBER && item.number == 128.0, "read 128");
	check(wb_idb_value_reader_next(&reader, &item) == 0 && item.type == WB_IDB_ITEM_DONE, "read done");
	wb_buffer_release(&tmp);

	/* Verifies non-canonical item encodings, port tag, root hole, and bad version are rejected. */
	check(wb_idb_value_reader_init(&reader, bad_leb, sizeof(bad_leb)) == 0 &&
	      wb_idb_value_reader_next(&reader, &item) == EINVAL, "reject overlong LEB128");
	check(wb_idb_value_reader_init(&reader, bad_num_small, sizeof(bad_num_small)) == 0 &&
	      wb_idb_value_reader_next(&reader, &item) == EINVAL, "reject non-minimal +0 as 0x04");
	check(wb_idb_value_reader_init(&reader, bad_nan, sizeof(bad_nan)) == 0 &&
	      wb_idb_value_reader_next(&reader, &item) == EINVAL, "reject non-canonical NaN");
	check(wb_idb_value_reader_init(&reader, bad_ascii_s1, sizeof(bad_ascii_s1)) == 0 &&
	      wb_idb_value_reader_next(&reader, &item) == EINVAL, "reject 1-char ASCII as 0x05");
	check(wb_idb_value_reader_init(&reader, bad_narrow_s2, sizeof(bad_narrow_s2)) == 0 &&
	      wb_idb_value_reader_next(&reader, &item) == EINVAL, "reject Latin-1 string as 0x06");
	check(wb_idb_value_open(bad_port, sizeof(bad_port), &val) == EINVAL, "reject P (MessagePort)");
	check(wb_idb_value_open(bad_hole_root, sizeof(bad_hole_root), &val) == EINVAL, "reject h outside array");
	check(wb_idb_value_open(bad_version, sizeof(bad_version), &val) == ENOTSUP, "refuse unknown version 2");
	check(wb_idb_value_reader_init(&reader, bad_version, sizeof(bad_version)) == ENOTSUP, "the reader does not know version 2");
	bad_version[0] = 0x00U;
	check(wb_idb_value_open(bad_version, sizeof(bad_version), &val) == ENOTSUP, "refuse unknown version 0");
	check(wb_idb_value_open(bad_version, 0U, &val) == EINVAL, "no bytes are no value of any version");
}

/* The most objects a generated value numbers. */
#define FUZZ_OBJECTS		512U

/* The values the grammar fuzz makes, and the mutated copies it tries of each. */
#define FUZZ_VALUES		5000U
#define FUZZ_MUTATIONS		6U
#define FUZZ_PATHS		4U

/*
 * One value the grammar generator is writing: its bytes, the letter and the
 * buffer size of each object it has numbered, and how often it used 'r'.
 */
struct fuzz_value {
	struct wb_buffer bytes;
	unsigned char letters[FUZZ_OBJECTS];
	unsigned char sizes[FUZZ_OBJECTS];
	unsigned objects;
	unsigned references;
};

/*
 * How far the fuzz reached: what opened and what each kind of evaluation gave.
 */
struct fuzz_counts {
	unsigned values;
	unsigned mutants_opened;
	unsigned single_found;
	unsigned sequence_found;
	unsigned multi_found;
	unsigned multi_several;
	unsigned invalid;
	unsigned absent;
	unsigned injected_calls;
	unsigned injected_found;
	unsigned keys_checked;
	unsigned violations;
	unsigned cap_violations;
};

/* The property names of generated objects and paths; read-only, program lifetime. */
static const char *const fuzz_names[] = {
	"a", "b", "id", "length", "size", "name", "type", "message", "lastModified", "lastIndex", "cause"
};

/* How many names there are. */
#define FUZZ_NAMES		(sizeof(fuzz_names) / sizeof(fuzz_names[0]))

/* Gives a random number below limit. */
static unsigned
fuzz_below(
	unsigned limit)
{
	return (unsigned)((rng_next() >> 16) % limit);
}

/* Picks a name's place in the table, mostly among the first four so that paths often meet them. */
static unsigned
fuzz_name(void)
{
	if (fuzz_below(4U) != 0U)
		return fuzz_below(4U);
	return fuzz_below((unsigned)FUZZ_NAMES);
}

/* Appends the letter that begins a value. */
static void
fuzz_letter(
	struct fuzz_value *made,
	char letter)
{
	char text[2];

	text[0] = letter;
	text[1] = '\0';
	(void)put_ascii(&made->bytes, text);
}

/* Appends a string of up to seven units of any of the three widths, now and then a long one. */
static void
fuzz_string(
	struct fuzz_value *made)
{
	uint16_t units[160];
	size_t length;
	size_t i;
	unsigned kind;

	length = fuzz_below(8U);
	if (fuzz_below(64U) == 0U)
		length = 126U + fuzz_below(8U);
	kind = fuzz_below(3U);
	for (i = 0; i < length; i++) {
		if (kind == 0U)
			units[i] = (uint16_t)(0x20U + fuzz_below(0x5fU));
		else if (kind == 1U)
			units[i] = (uint16_t)fuzz_below(256U);
		else
			units[i] = gen_random_unit();
	}

	(void)put_units(&made->bytes, units, length);
}

/* Appends a byte string of length bytes. */
static void
fuzz_bytes(
	struct fuzz_value *made,
	size_t length)
{
	unsigned char bytes[64];
	size_t i;

	for (i = 0; i < length; i++)
		bytes[i] = gen_random_byte();

	(void)put_bytes(&made->bytes, bytes, length);
}

/* Appends a number item of any kind a key or a count is made of. */
static void
fuzz_number(
	struct fuzz_value *made)
{
	double value;

	value = gen_random_double();
	if (fuzz_below(2U) == 0U)
		value = (double)fuzz_below(200U);
	if (fuzz_below(32U) == 0U)
		value = double_from_bits(UINT64_C(0x7ff8000000000000));
	(void)put_number(&made->bytes, value);
}

/* Appends the time of a Date: NaN, one of its ends, or a whole number near 0, never -0. */
static void
fuzz_date(
	struct fuzz_value *made)
{
	double value;
	unsigned kind;

	kind = fuzz_below(8U);
	value = (double)fuzz_below(2000000U) - 1000000.0;
	if (kind == 0U)
		value = double_from_bits(UINT64_C(0x7ff8000000000000));
	else if (kind == 1U)
		value = fuzz_below(2U) == 0U ? 8.64e15 : -8.64e15;
	(void)put_number(&made->bytes, value);
}

/* Numbers the object whose letter is about to be written. */
static unsigned
fuzz_object(
	struct fuzz_value *made,
	char letter)
{
	unsigned id;

	id = made->objects;
	made->letters[id] = (unsigned char)letter;
	made->sizes[id] = 0;
	made->objects++;
	return id;
}

/* Appends the buffer of a view: an earlier one by reference, or a new one. */
static size_t
fuzz_buffer(
	struct fuzz_value *made)
{
	unsigned tries;
	unsigned id;
	size_t length;

	for (tries = 0; made->objects > 0U && tries < 8U; tries++) {
		id = fuzz_below(made->objects);
		if (made->letters[id] != 'X' && made->letters[id] != 'Z')
			continue;
		fuzz_letter(made, 'r');
		(void)put_number(&made->bytes, (double)id);
		made->references++;
		return made->sizes[id];
	}

	length = 8U * fuzz_below(4U);
	if (fuzz_below(4U) == 0U) {
		id = fuzz_object(made, 'Z');
		fuzz_letter(made, 'Z');
		(void)put_number(&made->bytes, (double)(length + fuzz_below(9U)));
	} else {
		id = fuzz_object(made, 'X');
		fuzz_letter(made, 'X');
	}

	made->sizes[id] = (unsigned char)length;
	fuzz_bytes(made, length);
	return length;
}

/* Appends a File. */
static void
fuzz_file(
	struct fuzz_value *made)
{
	(void)fuzz_object(made, 'F');
	fuzz_letter(made, 'F');
	fuzz_string(made);
	(void)put_number(&made->bytes, (double)fuzz_below(1000000U));
	fuzz_string(made);
	fuzz_bytes(made, fuzz_below(20U));
}

/* Appends a FileList of up to three Files, some of them earlier Files by reference. */
static void
fuzz_files(
	struct fuzz_value *made)
{
	unsigned count;
	unsigned i;
	unsigned id;

	(void)fuzz_object(made, 'Y');
	fuzz_letter(made, 'Y');
	count = fuzz_below(4U);
	(void)put_number(&made->bytes, (double)count);
	for (i = 0; i < count; i++) {
		id = fuzz_below(made->objects);
		if (made->letters[id] == 'F' && fuzz_below(2U) == 0U) {
			fuzz_letter(made, 'r');
			(void)put_number(&made->bytes, (double)id);
			made->references++;
		} else {
			fuzz_file(made);
		}
	}
}

/* Appends one value of the grammar. */
static void
fuzz_generate(
	struct fuzz_value *made,
	unsigned depth,
	int in_array)
{
	static const char letters[] = "untfddddssssirrrhaaaaaooooDNBSJRQEXVWMTGLFIZZCCCYYAAAA";
	char letter;
	char digits[32];
	size_t length;
	size_t offset;
	unsigned count;
	unsigned first;
	unsigned i;
	unsigned n;

	/* Picks a letter the place allows. */
	letter = letters[fuzz_below((unsigned)(sizeof(letters) - 1U))];
	if (depth == 0U && fuzz_below(4U) != 0U)
		letter = "oaA"[fuzz_below(3U)];
	if (depth > 4U && strchr("aoMTCA", letter) != NULL)
		letter = 'd';
	if (letter == 'h' && !in_array)
		letter = 'u';
	if (letter == 'r' && made->objects == 0U)
		letter = 'n';
	if (made->objects + 8U > FUZZ_OBJECTS)
		letter = 'n';

	/* Writes the letter and what follows it. */
	switch (letter) {
	case 'u':
	case 'n':
	case 't':
	case 'f':
	case 'h':
		fuzz_letter(made, letter);
		break;

	case 'd':
		fuzz_letter(made, letter);
		fuzz_number(made);
		break;

	case 's':
		fuzz_letter(made, letter);
		fuzz_string(made);
		break;

	case 'i':
	case 'J':
		if (letter == 'J')
			(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		n = fuzz_below(1000000U);
		snprintf(digits, sizeof(digits), "%s%u", fuzz_below(2U) == 0U && n != 0U ? "-" : "", n);
		(void)put_ascii(&made->bytes, digits);
		break;

	case 'r':
		fuzz_letter(made, letter);
		(void)put_number(&made->bytes, (double)fuzz_below(made->objects));
		made->references++;
		break;

	case 'a':
	case 'o':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		count = fuzz_below(5U);
		(void)put_number(&made->bytes, (double)count);
		first = fuzz_name();
		for (i = 0; i < count; i++) {
			if (letter == 'o')
				(void)put_ascii(&made->bytes, fuzz_names[(first + i) % FUZZ_NAMES]);
			fuzz_generate(made, depth + 1U, letter == 'a');
		}

		break;

	case 'A':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		count = fuzz_below(4U);
		(void)put_number(&made->bytes, (double)count);
		for (i = 0; i < count; i++)
			fuzz_generate(made, depth + 1U, 1);

		/* One to three names, none of them length. */
		count = 1U + fuzz_below(3U);
		(void)put_number(&made->bytes, (double)count);
		first = fuzz_name();
		n = 0;
		for (i = 0; n < count; i++) {
			if (strcmp(fuzz_names[(first + i) % FUZZ_NAMES], "length") == 0)
				continue;
			(void)put_ascii(&made->bytes, fuzz_names[(first + i) % FUZZ_NAMES]);
			fuzz_generate(made, depth + 1U, 0);
			n++;
		}

		break;

	case 'D':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_date(made);
		break;

	case 'N':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_number(made);
		break;

	case 'B':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		(void)put_bool(&made->bytes, (int)fuzz_below(2U));
		break;

	case 'S':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_string(made);
		break;

	case 'R':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		(void)put_ascii(&made->bytes, "a+b");
		(void)put_ascii(&made->bytes, fuzz_below(2U) == 0U ? "gi" : "dgimsuy");
		break;

	case 'Q':
	case 'E':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_string(made);
		fuzz_string(made);
		break;

	case 'X':
	case 'Z':
		i = fuzz_object(made, letter);
		fuzz_letter(made, letter);
		length = 8U * fuzz_below(4U);
		made->sizes[i] = (unsigned char)length;
		if (letter == 'Z')
			(void)put_number(&made->bytes, (double)(length + fuzz_below(9U)));
		fuzz_bytes(made, length);
		break;

	case 'C':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_string(made);
		fuzz_string(made);
		fuzz_generate(made, depth + 1U, 0);
		break;

	case 'Y':
		fuzz_files(made);
		break;

	case 'V':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		n = fuzz_below(12U);
		(void)put_ascii(&made->bytes, sample_views[n].name);
		length = fuzz_buffer(made);
		offset = sample_views[n].size * fuzz_below((unsigned)(length / sample_views[n].size) + 1U);
		(void)put_number(&made->bytes, (double)offset);
		(void)put_number(&made->bytes, (double)fuzz_below((unsigned)((length - offset) / sample_views[n].size) + 1U));
		break;

	case 'W':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		length = fuzz_buffer(made);
		offset = fuzz_below((unsigned)length + 1U);
		(void)put_number(&made->bytes, (double)offset);
		(void)put_number(&made->bytes, (double)fuzz_below((unsigned)(length - offset) + 1U));
		break;

	case 'M':
	case 'T':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		count = fuzz_below(4U);
		(void)put_number(&made->bytes, (double)count);
		for (i = 0; i < count; i++) {
			fuzz_generate(made, depth + 1U, 0);
			if (letter == 'M')
				fuzz_generate(made, depth + 1U, 0);
		}

		break;

	case 'G':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		n = fuzz_below(7U);
		(void)put_ascii(&made->bytes, sample_geometries[n].name);
		(void)put_number(&made->bytes, (double)sample_geometries[n].count);
		for (i = 0; i < sample_geometries[n].count; i++)
			fuzz_number(made);
		break;

	case 'L':
		(void)fuzz_object(made, letter);
		fuzz_letter(made, letter);
		fuzz_string(made);
		fuzz_bytes(made, fuzz_below(20U));
		break;

	case 'F':
		fuzz_file(made);
		break;

	default:
		(void)fuzz_object(made, 'I');
		fuzz_letter(made, 'I');
		count = 1U + fuzz_below(3U);
		n = 1U + fuzz_below(3U);
		(void)put_number(&made->bytes, (double)count);
		(void)put_number(&made->bytes, (double)n);
		(void)put_ascii(&made->bytes, "srgb");
		fuzz_bytes(made, count * n * 4U);
		break;
	}
}

/* Makes a path of no to three names; gives its length in units. */
static size_t
fuzz_path(
	uint16_t *units)
{
	const char *name;
	size_t length;
	unsigned segments;
	unsigned i;

	/* No name at all (the value itself) one time in eight, mostly one name. */
	length = 0;
	segments = "01111223"[fuzz_below(8U)] - '0';
	for (i = 0; i < segments; i++) {
		if (i != 0U)
			units[length++] = '.';
		for (name = fuzz_names[fuzz_name()]; *name != '\0'; name++)
			units[length++] = (uint16_t)(unsigned char)*name;
	}

	return length;
}

/* Checks that a key the value gave is whole and canonical, in both its forms. */
static int
fuzz_key_is_sound(
	const struct wb_idb_key_writer *key)
{
	size_t used;

	if (!key->ended || key->failed)
		return 0;
	if (wb_idb_key_measure(key->key.data, key->key.length, 0, &used) != 0 || used != key->key.length)
		return 0;
	if (!key->minus_zero)
		return 1;

	/* The original form has the same length and holds a -0. */
	if (key->original.length != key->key.length)
		return 0;
	if (wb_idb_key_measure(key->original.data, key->original.length, 1, &used) != 0 || used != key->original.length)
		return 0;
	return wb_idb_key_measure(key->original.data, key->original.length, 0, &used) != 0;
}

/* Writes one of the keys the fuzz injects. */
static int
fuzz_injected_key(
	struct wb_idb_key_writer *key)
{
	static const uint16_t ab[2] = { 'a', 'b' };
	double minus_zero;
	unsigned kind;
	int err;

	minus_zero = double_from_bits(UINT64_C(0x8000000000000000));
	kind = fuzz_below(4U);
	if (kind == 0U) {
		err = wb_idb_key_writer_number(key, minus_zero);
	} else if (kind == 1U) {
		err = wb_idb_key_writer_number(key, 7.0);
	} else if (kind == 2U) {
		err = wb_idb_key_writer_string(key, ab, 2U);
	} else {
		err = wb_idb_key_writer_array_open(key);
		if (err == 0)
			err = wb_idb_key_writer_number(key, 3.0);
		if (err == 0)
			err = wb_idb_key_writer_number(key, minus_zero);
		if (err == 0)
			err = wb_idb_key_writer_number(key, 3.0);
		if (err == 0)
			err = wb_idb_key_writer_array_close(key);
	}

	if (err != 0)
		return err;
	return wb_idb_key_writer_end(key);
}

/* Evaluates one random key path, plain, in a sequence, multiEntry or with a key injected. */
static void
fuzz_evaluate(
	const struct wb_idb_value *val,
	unsigned references,
	struct fuzz_counts *counts)
{
	static uint16_t units[3][64];
	static uint16_t inject_units[64];
	struct wb_idb_path_string paths[3];
	struct wb_idb_key_path path;
	struct wb_idb_injected injected;
	struct wb_idb_key_writer key;
	struct wb_idb_key_list keys;
	size_t i;
	int injecting;
	int result;
	int err;

	for (i = 0; i < 3U; i++) {
		paths[i].units = units[i];
		paths[i].length = fuzz_path(units[i]);
	}

	path.items = paths;
	path.count = 1U;
	path.is_sequence = 0;
	path.multi_entry = 0;
	if (fuzz_below(4U) == 0U) {
		path.is_sequence = 1;
		path.count = 1U + fuzz_below(3U);
	} else {
		path.multi_entry = (int)fuzz_below(2U);
	}

	/* Half the time a key is injected at a path the value takes it at. */
	memset(&injected, 0, sizeof(injected));
	wb_idb_key_writer_begin(&key);
	injecting = (int)fuzz_below(2U);
	if (injecting) {
		injected.path = inject_units;
		injected.path_length = fuzz_path(inject_units);
		if (!wb_idb_value_injectable(val, inject_units, injected.path_length))
			injecting = 0;
	}

	if (injecting && fuzz_injected_key(&key) != 0) {
		counts->violations++;
		injecting = 0;
	}

	if (injecting) {
		injected.key = key.key.data;
		injected.key_length = key.key.length;
		if (key.minus_zero) {
			injected.original = key.original.data;
			injected.original_length = key.original.length;
		}

		counts->injected_calls++;
	}

	/* Every key that comes out is sound, and multiEntry keys ascend strictly. */
	wb_idb_key_list_init(&keys);
	result = -1;
	err = wb_idb_value_keys(val, &path, injecting ? &injected : NULL, &keys, &result);
	if (err != 0) {
		counts->violations++;
	} else if (result == WB_IDB_KEY_FOUND) {
		if (path.is_sequence)
			counts->sequence_found++;
		else if (path.multi_entry)
			counts->multi_found++;
		else
			counts->single_found++;
		if (keys.count > 1U)
			counts->multi_several++;
		if (!path.multi_entry && keys.count != 1U)
			counts->violations++;
		for (i = 0; i < keys.count; i++) {
			counts->keys_checked++;
			if (!fuzz_key_is_sound(&keys.items[i]))
				counts->violations++;
			if (i != 0U && wb_idb_key_compare(keys.items[i - 1U].key.data, keys.items[i - 1U].key.length,
							  keys.items[i].key.data, keys.items[i].key.length) >= 0)
				counts->violations++;
		}
	} else {
		if (result == WB_IDB_KEY_INVALID)
			counts->invalid++;
		else
			counts->absent++;
		if (keys.count != 0U)
			counts->violations++;
	}

	/* Without references, the injected path finds exactly the injected key. */
	if (injecting && references == 0U) {
		paths[0].units = inject_units;
		paths[0].length = injected.path_length;
		path.count = 1U;
		path.is_sequence = 0;
		path.multi_entry = 0;
		err = wb_idb_value_keys(val, &path, &injected, &keys, &result);
		if (err != 0 || result != WB_IDB_KEY_FOUND || keys.count != 1U ||
		    keys.items[0].key.length != key.key.length ||
		    memcmp(keys.items[0].key.data, key.key.data, key.key.length) != 0 ||
		    keys.items[0].minus_zero != key.minus_zero)
			counts->violations++;
		else
			counts->injected_found++;
	}

	wb_idb_key_list_release(&keys);
	wb_idb_key_writer_release(&key);
}

/* Checks that the items of an opened value, written again, are the same bytes. */
static int
fuzz_is_canonical(
	const unsigned char *bytes,
	size_t length)
{
	static uint16_t units[65536];
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item item;
	struct wb_idb_value_writer writer;
	struct wb_idb_item again;
	struct wb_buffer out;
	size_t i;
	int same;

	if (wb_idb_value_reader_init(&reader, bytes, length) != 0)
		return 0;
	wb_buffer_init(&out);
	same = 0;
	if (wb_idb_value_begin(&writer, &out) != 0)
		return 0;
	for (;;) {
		if (wb_idb_value_reader_next(&reader, &item) != 0)
			break;
		if (item.type == WB_IDB_ITEM_DONE) {
			if (out.length == length && memcmp(out.data, bytes, length) == 0)
				same = 1;
			break;
		}

		memset(&again, 0, sizeof(again));
		again.type = item.type;
		again.number = item.number;
		if (item.type == WB_IDB_ITEM_STRING) {
			if (item.length > sizeof(units) / sizeof(units[0]))
				break;
			for (i = 0; i < item.length; i++)
				units[i] = wb_idb_value_item_unit(&item, i);
			again.units = units;
			again.length = item.length;
		}

		if (item.type == WB_IDB_ITEM_BYTES) {
			again.bytes = item.bytes;
			again.length = item.length;
		}

		if (wb_idb_value_put(&writer, &again) != 0)
			break;
	}

	wb_buffer_release(&out);
	return same;
}

/* Changes one to three places of the bytes past the version; gives the new length. */
static size_t
fuzz_mutate(
	unsigned char *bytes,
	size_t length)
{
	unsigned changes;
	size_t at;

	changes = 1U + fuzz_below(3U);
	while (changes > 0U && length > 2U) {
		changes--;
		at = 1U + (size_t)fuzz_below((unsigned)(length - 1U));
		switch (fuzz_below(5U)) {
		case 0:
			bytes[at] ^= (unsigned char)(1U << fuzz_below(8U));
			break;
		case 1:
			bytes[at] = gen_random_byte();
			break;
		case 2:
			bytes[at] = (unsigned char)(0x80U + fuzz_below(20U));
			break;
		case 3:
			length = at + 1U;
			break;
		default:
			memmove(bytes + at, bytes + at + 1U, length - at - 1U);
			length--;
			break;
		}
	}

	return length;
}

/* Opens bytes, watching what the validator allocates when the allocator is wrapped. */
static int
fuzz_open(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_value *val,
	struct fuzz_counts *counts)
{
	int err;
#ifdef INDEXED_TEST_ALLOC_HOOK
	size_t base_live;

	base_live = alloc_live_bytes;
	alloc_reset(0U);
	err = wb_idb_value_open(bytes, length, val);
	alloc_pause();
	if (alloc_peak_bytes - base_live > length * 64U + 65536U)
		counts->cap_violations++;
#else
	(void)counts;
	err = wb_idb_value_open(bytes, length, val);
#endif
	return err;
}

/*
 * Makes values from the grammar, checks each is taken as made, and breaks
 * copies of each: what still opens must be canonical and give sound keys.
 */
static void
test_grammar_fuzz(void)
{
	static struct fuzz_value made;
	struct fuzz_counts counts;
	struct wb_idb_value val;
	struct wb_idb_key_reader kreader;
	struct wb_idb_key_token ktoken;
	unsigned char *copy;
	size_t length;
	size_t used;
	unsigned iteration;
	unsigned mutation;
	unsigned i;
	int err;
#ifdef INDEXED_TEST_ALLOC_HOOK
	size_t base_count;
	size_t base_bytes;
	unsigned leaks;

	leaks = 0;
#endif

	memset(&counts, 0, sizeof(counts));
	for (iteration = 0; iteration < FUZZ_VALUES; iteration++) {
#ifdef INDEXED_TEST_ALLOC_HOOK
		base_count = alloc_live_count;
		base_bytes = alloc_live_bytes;
#endif
		/* A value of the grammar opens, with the objects numbered as they were made. */
		wb_buffer_init(&made.bytes);
		made.objects = 0;
		made.references = 0;
		(void)put_begin(&made.bytes);
		fuzz_generate(&made, 0U, 0);
		err = fuzz_open(made.bytes.data, made.bytes.length, &val, &counts);
		if (err != 0 || val.object_count != made.objects) {
			counts.violations++;
		} else {
			counts.values++;
			for (i = 0; i < made.objects; i++) {
				if (val.bytes[val.objects[i].start] != made.letters[i])
					counts.violations++;
			}

			for (i = 0; i < FUZZ_PATHS; i++)
				fuzz_evaluate(&val, made.references, &counts);
			wb_idb_value_close(&val);
		}

		/* Broken copies, each in a block of its own length so that a read past it is seen. */
		for (mutation = 0; mutation < FUZZ_MUTATIONS; mutation++) {
			copy = (unsigned char *)malloc(made.bytes.length);
			if (copy == NULL)
				break;
			memcpy(copy, made.bytes.data, made.bytes.length);
			length = fuzz_mutate(copy, made.bytes.length);
			err = fuzz_open(copy, length, &val, &counts);
			if (err == 0) {
				counts.mutants_opened++;
				if (!fuzz_is_canonical(copy, length))
					counts.violations++;
				for (i = 0; i < FUZZ_PATHS; i++)
					fuzz_evaluate(&val, 1U, &counts);
				wb_idb_value_close(&val);
			}

			/* The same bytes read as a key, from a place inside them. */
			used = fuzz_below((unsigned)length);
			wb_idb_key_reader_init(&kreader, copy + used, length - used, (int)(mutation & 1U));
			while (wb_idb_key_reader_next(&kreader, &ktoken) == 0 && ktoken.kind != WB_IDB_KEY_DONE)
				;
			wb_idb_key_reader_release(&kreader);
			(void)wb_idb_key_measure(copy + used, length - used, (int)(mutation & 1U), &used);
			free(copy);
		}

		wb_buffer_release(&made.bytes);
#ifdef INDEXED_TEST_ALLOC_HOOK
		if (alloc_live_count != base_count || alloc_live_bytes != base_bytes)
			leaks++;
#endif
	}

	printf("info: grammar fuzz: values=%u mutants_opened=%u found single=%u sequence=%u multi=%u several=%u "
	       "invalid=%u absent=%u injected=%u at_own_path=%u keys=%u\n",
	       counts.values, counts.mutants_opened, counts.single_found, counts.sequence_found, counts.multi_found,
	       counts.multi_several, counts.invalid, counts.absent, counts.injected_calls, counts.injected_found,
	       counts.keys_checked);
	check(counts.violations == 0, "grammar fuzz: every value and every key is as made");
	check(counts.values == FUZZ_VALUES && counts.mutants_opened > 1000U, "grammar fuzz opens made and broken values");
	check(counts.single_found > 1000U && counts.sequence_found > 100U && counts.multi_found > 500U &&
	      counts.multi_several > 50U, "grammar fuzz reaches plain, sequence and multiEntry keys");
	check(counts.injected_calls > 1000U && counts.injected_found > 200U, "grammar fuzz reaches injected keys");
	check(counts.cap_violations == 0, "grammar fuzz stays within 64*len+64KiB memory cap");
#ifdef INDEXED_TEST_ALLOC_HOOK
	check(leaks == 0, "grammar fuzz leaks 0 bytes");
#endif
}

/* Suite 6: 1-bit flips and prefix truncations of the frozen sample. */
static void
test_corrupted_and_fuzz(
	const struct wb_buffer *golden,
	const char *flip_dump_path,
	const char *dump_mode)
{
	struct wb_idb_value val;
	struct wb_idb_key_list keys;
	struct wb_idb_path_string pstr;
	struct wb_idb_key_path kpath;
	unsigned char *copy;
	FILE *dump_file;
	size_t byte_i;
	size_t bit_i;
	size_t len;
	unsigned passing_flips;
	unsigned cap_violations;
	unsigned leak_violations;
	unsigned trunc_accepted;
	int res;
	int err;
#ifndef INDEXED_TEST_ALLOC_HOOK
	uint32_t rec_len;
#else
	(void)dump_mode;
#endif

	/* Prepares copy buffer and optional passing-flips dump file for Part 2. */
	copy = (unsigned char *)malloc(golden->length);
	check(copy != NULL, "alloc flip buffer");
	if (copy == NULL)
		return;
	dump_file = NULL;
	if (flip_dump_path != NULL && flip_dump_path[0] != '\0')
		dump_file = fopen(flip_dump_path, dump_mode);
	cap_violations = 0;
	leak_violations = 0;
	passing_flips = 0;
	pstr.units = NULL;
	pstr.length = 0;
	kpath.items = &pstr;
	kpath.count = 1U;
	kpath.is_sequence = 0;
	kpath.multi_entry = 0;
	wb_idb_key_list_init(&keys);

	/* Tests every single 1-bit flip of the golden sample. */
	for (byte_i = 0; byte_i < golden->length; byte_i++) {
		for (bit_i = 0; bit_i < 8U; bit_i++) {
			memcpy(copy, golden->data, golden->length);
			copy[byte_i] ^= (unsigned char)(1U << bit_i);
#ifdef INDEXED_TEST_ALLOC_HOOK
			{
				size_t base_live = alloc_live_bytes;
				size_t base_cnt = alloc_live_count;
				size_t cap = golden->length * 64U + 65536U;

				alloc_reset(0U);
				err = wb_idb_value_open(copy, golden->length, &val);
				if (alloc_peak_bytes - base_live > cap)
					cap_violations++;
				if (err == 0) {
					(void)wb_idb_value_keys(&val, &kpath, NULL, &keys, &res);
					wb_idb_key_list_release(&keys);
					wb_idb_value_close(&val);
					passing_flips++;
				}
				alloc_pause();
				if (alloc_live_count != base_cnt || alloc_live_bytes != base_live)
					leak_violations++;
			}
#else
			err = wb_idb_value_open(copy, golden->length, &val);
			if (err == 0) {
				(void)wb_idb_value_keys(&val, &kpath, NULL, &keys, &res);
				wb_idb_key_list_clear(&keys);
				wb_idb_value_close(&val);
				passing_flips++;
				if (dump_file != NULL) {
					rec_len = (uint32_t)golden->length;
					fwrite(&rec_len, sizeof(rec_len), 1U, dump_file);
					fwrite(copy, 1U, golden->length, dump_file);
				}
			}
#endif
		}
	}
	if (dump_file != NULL)
		fclose(dump_file);
	free(copy);
	wb_idb_key_list_release(&keys);
	check(cap_violations == 0, "1-bit flips stay within 64*len+64KiB memory cap");
	check(leak_violations == 0, "1-bit flips leak 0 bytes");
	printf("info: 1-bit flips tested=%zu, passed_open=%u\n", golden->length * 8U, passing_flips);

	/* Tests every prefix truncation of the golden sample; none may pass. */
	trunc_accepted = 0;
	for (len = 0; len < golden->length; len++) {
#ifdef INDEXED_TEST_ALLOC_HOOK
		size_t base_live = alloc_live_bytes;
		size_t base_cnt = alloc_live_count;
		size_t cap = len * 64U + 65536U;

		alloc_reset(0U);
		err = wb_idb_value_open(golden->data, len, &val);
		if (alloc_peak_bytes - base_live > cap)
			cap_violations++;
		if (err == 0) {
			trunc_accepted++;
			wb_idb_value_close(&val);
		}
		alloc_pause();
		if (alloc_live_count != base_cnt || alloc_live_bytes != base_live)
			leak_violations++;
#else
		err = wb_idb_value_open(golden->data, len, &val);
		if (err == 0) {
			trunc_accepted++;
			wb_idb_value_close(&val);
		}
#endif
	}
	check(trunc_accepted == 0, "all prefix truncations of golden sample are rejected");
	check(cap_violations == 0, "truncations stay within 64*len+64KiB memory cap");
	check(leak_violations == 0, "truncations leak 0 bytes");
}

/* Runs the corruption suite over the third value sample, adding its surviving flips to the dump. */
static void
test_corrupted_later(
	const char *hex_path,
	const char *flip_dump_path)
{
	struct wb_buffer later;
	int err;

	wb_buffer_init(&later);
	err = load_hex_file(hex_path, "later-kinds", &later);
	check(err == 0 && later.length > 0, "load the third sample to corrupt");
	if (err == 0)
		test_corrupted_and_fuzz(&later, flip_dump_path, "ab");
	err = load_hex_file(hex_path, "array-properties", &later);
	check(err == 0 && later.length > 0, "load the named-array sample to corrupt");
	if (err == 0)
		test_corrupted_and_fuzz(&later, flip_dump_path, "ab");
	wb_buffer_release(&later);
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/* Helper checking whether a single key in keys matches a numeric value. */
static int
key_is_number(
	const struct wb_idb_key_writer *kw,
	double want,
	int check_minus_zero)
{
	struct wb_idb_key_reader r;
	struct wb_idb_key_token tok;
	struct wb_idb_key_token end_tok;
	const unsigned char *bytes;
	size_t len;
	int ok;

	/* Reads the single numeric token and compares IEEE 754 bits. */
	bytes = check_minus_zero && kw->minus_zero ? kw->original.data : kw->key.data;
	len = check_minus_zero && kw->minus_zero ? kw->original.length : kw->key.length;
	wb_idb_key_reader_init(&r, bytes, len, check_minus_zero);
	ok = wb_idb_key_reader_next(&r, &tok) == 0 &&
	     tok.kind == WB_IDB_KEY_NUMBER &&
	     double_to_bits(tok.number) == double_to_bits(want) &&
	     wb_idb_key_reader_next(&r, &end_tok) == 0 &&
	     end_tok.kind == WB_IDB_KEY_DONE;
	wb_idb_key_reader_release(&r);
	return ok;
}

/* Helper evaluating a single ASCII key path on a serialized value buffer. */
static int
eval_path_ascii(
	const struct wb_buffer *buf,
	const char *path_ascii,
	int multi_entry,
	const struct wb_idb_injected *injected,
	struct wb_idb_key_list *keys,
	int *status)
{
	uint16_t units[128];
	struct wb_idb_path_string pstr;
	struct wb_idb_key_path kpath;
	struct wb_idb_value val;
	size_t len;
	size_t i;
	int err;

	/* Opens buf, evaluates path_ascii, and closes val. */
	len = strlen(path_ascii);
	for (i = 0; i < len; i++)
		units[i] = (uint16_t)(unsigned char)path_ascii[i];
	pstr.units = units;
	pstr.length = len;
	kpath.items = &pstr;
	kpath.count = 1U;
	kpath.is_sequence = 0;
	kpath.multi_entry = multi_entry;
	err = wb_idb_value_open(buf->data, buf->length, &val);
	if (err != 0)
		return err;
	err = wb_idb_value_keys(&val, &kpath, injected, keys, status);
	wb_idb_value_close(&val);
	return err;
}

/* Helper checking whether a single key in keys matches an ASCII string. */
static int
key_is_ascii(
	const struct wb_idb_key_writer *kw,
	const char *want)
{
	struct wb_idb_key_reader r;
	struct wb_idb_key_token tok;
	struct wb_idb_key_token end_tok;
	size_t len;
	size_t i;
	int ok;

	/* Reads the single string token and compares each code unit. */
	len = strlen(want);
	wb_idb_key_reader_init(&r, kw->key.data, kw->key.length, 0);
	ok = wb_idb_key_reader_next(&r, &tok) == 0 &&
	     tok.kind == WB_IDB_KEY_STRING &&
	     tok.length == len;
	for (i = 0; ok && i < len; i++) {
		if (tok.units[i] != (uint16_t)(unsigned char)want[i])
			ok = 0;
	}
	if (ok)
		ok = wb_idb_key_reader_next(&r, &end_tok) == 0 && end_tok.kind == WB_IDB_KEY_DONE;
	wb_idb_key_reader_release(&r);
	return ok;
}

/* Helper checking injectable on a serialized value buffer for an ASCII path. */
static int
check_injectable_ascii(
	const struct wb_buffer *buf,
	const char *path_ascii)
{
	uint16_t units[128];
	struct wb_idb_value val;
	size_t len;
	size_t i;
	int ans;

	/* Opens buf, queries wb_idb_value_injectable, and closes val. */
	len = strlen(path_ascii);
	for (i = 0; i < len; i++)
		units[i] = (uint16_t)(unsigned char)path_ascii[i];
	if (wb_idb_value_open(buf->data, buf->length, &val) != 0)
		return -1;
	ans = wb_idb_value_injectable(&val, units, len);
	wb_idb_value_close(&val);
	return ans;
}

/*
 * One frozen key of the sample file and the key it stands for, as words:
 * '[' and ']' open and close an array, n and d take the 16 hex digits of a
 * number or a date, s takes four digits a code unit and b two a byte.
 */
struct frozen_key {
	const char *name;
	const char *words;
	const char *read_words;
};

/*
 * One line of the key sample file.
 */
struct frozen_line {
	char name[32];
	unsigned char bytes[160];
	size_t length;
};

/* Eight arrays opening or closing, for the key nested as deeply as a key may be. */
#define FROZEN_OPEN_8	"[ [ [ [ [ [ [ [ "
#define FROZEN_CLOSE_8	"] ] ] ] ] ] ] ] "

/*
 * Every frozen key; read_words are set where the comparison bytes read
 * differently from what was written (-0 reads as +0).  Read-only, program
 * lifetime.
 */
static const struct frozen_key frozen_keys[] = {
	{ "neg-infinity", "nfff0000000000000", NULL },
	{ "minus-one", "nbff0000000000000", NULL },
	{ "minus-zero", "n8000000000000000", "n0000000000000000" },
	{ "one", "n3ff0000000000000", NULL },
	{ "infinity", "n7ff0000000000000", NULL },
	{ "date", "d40fe240000000000", NULL },
	{ "string-empty", "s", NULL },
	{ "string-units", "s00610000007e007f3042407e407fd800", NULL },
	{ "binary-empty", "b", NULL },
	{ "binary-edges", "b007e7fff", NULL },
	{ "view-int16", "b0304", NULL },
	{ "view-data", "b0506", NULL },
	{ "array-empty", "[ ]", NULL },
	{ "array-nested", "[ [ ] n8000000000000000 ]", "[ [ ] n0000000000000000 ]" },
	{ "array-deep",
	  FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8 FROZEN_OPEN_8
	  FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8 FROZEN_CLOSE_8,
	  NULL }
};

/* Gives the value of one lowercase hex digit. */
static unsigned
frozen_digit(
	char ch)
{
	if (ch >= '0' && ch <= '9')
		return (unsigned)(ch - '0');
	return (unsigned)(ch - 'a' + 10);
}

/* Reads count hex digits of a word as one number. */
static uint64_t
frozen_hex(
	const char *text,
	size_t count)
{
	uint64_t value;
	size_t i;

	value = 0;
	for (i = 0; i < count; i++)
		value = (value << 4) | (uint64_t)frozen_digit(text[i]);
	return value;
}

/* Gives the length of the word at text, and in next the start of the one after it. */
static size_t
frozen_word(
	const char *text,
	const char **next)
{
	size_t length;

	length = 0;
	while (text[length] != '\0' && text[length] != ' ')
		length++;
	*next = text + length;
	while (**next == ' ')
		(*next)++;
	return length;
}

/* Writes the key the words stand for. */
static int
frozen_write(
	struct wb_idb_key_writer *writer,
	const char *words)
{
	const char *next;
	uint16_t units[16];
	unsigned char bytes[16];
	size_t length;
	size_t count;
	size_t i;
	int err;

	/* Writes each word through the key writer. */
	err = 0;
	while (err == 0 && *words != '\0') {
		length = frozen_word(words, &next);
		if (words[0] == '[') {
			err = wb_idb_key_writer_array_open(writer);
		} else if (words[0] == ']') {
			err = wb_idb_key_writer_array_close(writer);
		} else if (words[0] == 'n') {
			err = wb_idb_key_writer_number(writer, double_from_bits(frozen_hex(words + 1, 16U)));
		} else if (words[0] == 'd') {
			err = wb_idb_key_writer_date(writer, double_from_bits(frozen_hex(words + 1, 16U)));
		} else if (words[0] == 's') {
			count = (length - 1U) / 4U;
			for (i = 0; i < count; i++)
				units[i] = (uint16_t)frozen_hex(words + 1 + i * 4U, 4U);
			err = wb_idb_key_writer_string(writer, units, count);
		} else {
			count = (length - 1U) / 2U;
			for (i = 0; i < count; i++)
				bytes[i] = (unsigned char)frozen_hex(words + 1 + i * 2U, 2U);
			err = wb_idb_key_writer_binary(writer, bytes, count);
		}

		words = next;
	}

	if (err != 0)
		return err;
	return wb_idb_key_writer_end(writer);
}

/* Reports whether one token of the reader is the one the word stands for. */
static int
frozen_token_is(
	const struct wb_idb_key_token *token,
	const char *word,
	size_t length)
{
	size_t count;
	size_t i;

	if (word[0] == '[')
		return token->kind == WB_IDB_KEY_ARRAY_OPEN;
	if (word[0] == ']')
		return token->kind == WB_IDB_KEY_ARRAY_CLOSE;
	if (word[0] == 'n')
		return token->kind == WB_IDB_KEY_NUMBER && double_to_bits(token->number) == frozen_hex(word + 1, 16U);
	if (word[0] == 'd')
		return token->kind == WB_IDB_KEY_DATE && double_to_bits(token->number) == frozen_hex(word + 1, 16U);
	if (word[0] == 's') {
		count = (length - 1U) / 4U;
		if (token->kind != WB_IDB_KEY_STRING || token->length != count)
			return 0;
		for (i = 0; i < count; i++) {
			if (token->units[i] != (uint16_t)frozen_hex(word + 1 + i * 4U, 4U))
				return 0;
		}

		return 1;
	}

	count = (length - 1U) / 2U;
	if (token->kind != WB_IDB_KEY_BINARY || token->length != count)
		return 0;
	for (i = 0; i < count; i++) {
		if (token->bytes[i] != (unsigned char)frozen_hex(word + 1 + i * 2U, 2U))
			return 0;
	}

	return 1;
}

/* Reports whether the sample's bytes read as the key the words stand for, and no more. */
static int
frozen_reads_as(
	const struct frozen_line *line,
	int original,
	const char *words)
{
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	const char *next;
	size_t length;
	size_t used;
	int same;
	int err;

	/* The measure takes the whole line. */
	used = 0;
	if (wb_idb_key_measure(line->bytes, line->length, original, &used) != 0 || used != line->length)
		return 0;

	/* Matches each token against its word. */
	same = 1;
	wb_idb_key_reader_init(&reader, line->bytes, line->length, original);
	while (same && *words != '\0') {
		length = frozen_word(words, &next);
		err = wb_idb_key_reader_next(&reader, &token);
		if (err != 0 || !frozen_token_is(&token, words, length))
			same = 0;
		words = next;
	}

	if (same) {
		err = wb_idb_key_reader_next(&reader, &token);
		if (err != 0 || token.kind != WB_IDB_KEY_DONE)
			same = 0;
	}

	wb_idb_key_reader_release(&reader);
	return same;
}

/* Reads the lines of the key sample file. */
static size_t
load_key_sample(
	const char *path,
	struct frozen_line *lines,
	size_t capacity)
{
	FILE *file;
	char text[1024];
	char *at;
	size_t count;
	size_t length;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* Each line is a name, then the bytes in hex. */
	count = 0;
	while (count < capacity && fgets(text, sizeof(text), file) != NULL) {
		if (text[0] == '#' || text[0] == '\n')
			continue;
		at = strchr(text, ' ');
		if (at == NULL || (size_t)(at - text) >= sizeof(lines[count].name))
			break;
		memcpy(lines[count].name, text, (size_t)(at - text));
		lines[count].name[at - text] = '\0';
		length = 0;
		while (at[0] == ' ' && at[1] != '\0' && at[2] != '\0' && length < sizeof(lines[count].bytes)) {
			lines[count].bytes[length] = (unsigned char)frozen_hex(at + 1, 2U);
			length++;
			at += 3;
		}

		lines[count].length = length;
		count++;
	}

	fclose(file);
	return count;
}

/* Gives the line of the given name, or NULL. */
static const struct frozen_line *
frozen_find(
	const struct frozen_line *lines,
	size_t count,
	const char *name)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (strcmp(lines[i].name, name) == 0)
			return &lines[i];
	}

	return NULL;
}

/* Reports whether the bytes are exactly the sample line's. */
static int
frozen_same(
	const struct frozen_line *line,
	const unsigned char *bytes,
	size_t length)
{
	if (line == NULL || line->length != length)
		return 0;
	return memcmp(line->bytes, bytes, length) == 0;
}

/*
 * Checks the frozen keys: the writer makes the sample's bytes, the bytes read
 * as the same key, and the sample's lines are in ascending key order.
 */
static void
test_frozen_keys(
	const char *keys_path,
	const struct wb_buffer *golden)
{
	static struct frozen_line lines[32];
	const struct frozen_line *line;
	const struct frozen_line *original_line;
	const struct frozen_line *previous;
	struct wb_idb_key_writer writer;
	struct wb_idb_key_list keys;
	char original_name[48];
	char what[96];
	size_t line_count;
	size_t originals;
	size_t shared;
	size_t i;
	int order;
	int st;
	int err;

	line_count = load_key_sample(keys_path, lines, sizeof(lines) / sizeof(lines[0]));
	originals = 0;
	for (i = 0; i < sizeof(frozen_keys) / sizeof(frozen_keys[0]); i++) {
		line = frozen_find(lines, line_count, frozen_keys[i].name);
		snprintf(what, sizeof(what), "frozen key %s has a sample line", frozen_keys[i].name);
		check(line != NULL, what);
		if (line == NULL)
			continue;
		snprintf(original_name, sizeof(original_name), "%s.original", frozen_keys[i].name);
		original_line = frozen_find(lines, line_count, original_name);
		if (original_line != NULL)
			originals++;

		/* The writer's bytes are the sample's, and it keeps original bytes only where the sample has them. */
		wb_idb_key_writer_begin(&writer);
		err = frozen_write(&writer, frozen_keys[i].words);
		snprintf(what, sizeof(what), "frozen key %s is written as its sample", frozen_keys[i].name);
		check(err == 0 && frozen_same(line, writer.key.data, writer.key.length), what);
		snprintf(what, sizeof(what), "frozen key %s original bytes", frozen_keys[i].name);
		if (frozen_keys[i].read_words != NULL) {
			check(err == 0 && writer.minus_zero && frozen_same(original_line, writer.original.data, writer.original.length), what);
		} else {
			check(original_line == NULL && !writer.minus_zero, what);
		}

		wb_idb_key_writer_release(&writer);

		/* The sample's bytes read as the key. */
		snprintf(what, sizeof(what), "frozen key %s reads back", frozen_keys[i].name);
		if (frozen_keys[i].read_words != NULL) {
			check(frozen_reads_as(line, 0, frozen_keys[i].read_words), what);
			check(original_line != NULL && frozen_reads_as(original_line, 1, frozen_keys[i].words), what);
		} else {
			check(frozen_reads_as(line, 0, frozen_keys[i].words), what);
		}
	}

	/* No line of the file is left out, and the lines are in ascending order. */
	check(line_count == sizeof(frozen_keys) / sizeof(frozen_keys[0]) + originals, "every key sample line is checked");
	previous = NULL;
	for (i = 0; i < line_count; i++) {
		if (strstr(lines[i].name, ".original") != NULL)
			continue;
		if (previous != NULL) {
			shared = previous->length;
			if (lines[i].length < shared)
				shared = lines[i].length;
			order = memcmp(previous->bytes, lines[i].bytes, shared);
			if (order == 0 && previous->length < lines[i].length)
				order = -1;
			snprintf(what, sizeof(what), "frozen key %.32s sorts after %.32s", lines[i].name, previous->name);
			check(order < 0 && wb_idb_key_compare(previous->bytes, previous->length, lines[i].bytes, lines[i].length) == -1, what);
		}

		previous = &lines[i];
	}

	/* The keys a view of the frozen value gives are its sample lines. */
	wb_idb_key_list_init(&keys);
	err = eval_path_ascii(golden, "ta", 0, NULL, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U &&
	      frozen_same(frozen_find(lines, line_count, "view-int16"), keys.items[0].key.data, keys.items[0].key.length),
	      "the key of the frozen Int16Array");
	err = eval_path_ascii(golden, "dv", 0, NULL, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U &&
	      frozen_same(frozen_find(lines, line_count, "view-data"), keys.items[0].key.data, keys.items[0].key.length),
	      "the key of the frozen DataView");
	wb_idb_key_list_release(&keys);
}

/* Suite 7: key paths, multiEntry, injectable, and injected overlay checks. */
static void
test_key_paths(void)
{
	struct wb_buffer buf;
	struct wb_idb_key_list keys;
	struct wb_idb_value val;
	struct wb_idb_path_string seq[2];
	struct wb_idb_key_path kpath;
	struct wb_idb_key_writer inj_kw;
	struct wb_idb_injected inj;
	uint16_t p_a[1] = { 'a' };
	uint16_t p_b[1] = { 'b' };
	uint16_t p_abc[5] = { 'a', '.', 'b', '.', 'c' };
	uint16_t p_xid[4] = { 'x', '.', 'i', 'd' };
	uint16_t p_id[2] = { 'i', 'd' };
	unsigned char img4[4] = { 1U, 2U, 3U, 255U };
	unsigned char u8_3[3] = { 0U, 0U, 0U };
	int st;

	wb_buffer_init(&buf);
	wb_idb_key_list_init(&keys);

	/* 1. path('length', 'abc') -> [3] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "s");
	(void)put_ascii(&buf, "abc");
	check(eval_path_ascii(&buf, "length", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 3.0, 0),
	      "path('length', 'abc') == 3");

	/* 2. path('length', [1, 2]) -> [2] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 2.0);
	check(eval_path_ascii(&buf, "length", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 2.0, 0),
	      "path('length', [1, 2]) == 2");

	/* 3 & 4. path('a.length', {a:'xy'}) -> [2]; path('a.length.b', {a:'xy'}) -> ABSENT */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "s");
	(void)put_ascii(&buf, "xy");
	check(eval_path_ascii(&buf, "a.length", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 2.0, 0),
	      "path('a.length', {a:'xy'}) == 2");
	check(eval_path_ascii(&buf, "a.length.b", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_ABSENT && keys.count == 0U,
	      "path('a.length.b', {a:'xy'}) == ABSENT");

	/* 5. path('length', new String('abcd')) -> [4] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "S");
	(void)put_ascii(&buf, "abcd");
	check(eval_path_ascii(&buf, "length", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 4.0, 0),
	      "path('length', new String('abcd')) == 4");
	check(eval_path_ascii(&buf, "", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
	      "path('', new String('abcd')) == INVALID");

	/* 6 & 7. path('message', new Error('m')) -> ['m']; path('name', new Error('m')) -> ABSENT */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "E");
	(void)put_ascii(&buf, "Error");
	(void)put_ascii(&buf, "m");
	check(eval_path_ascii(&buf, "message", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_ascii(&keys.items[0], "m"),
	      "path('message', Error('m')) == 'm'");
	check(eval_path_ascii(&buf, "name", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "path('name', Error('m')) == ABSENT");

	/* 8. path('lastIndex', /a/) -> [0] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "R");
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "");
	check(eval_path_ascii(&buf, "lastIndex", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 0.0, 0),
	      "path('lastIndex', /a/) == 0");

	/* 9 & 10. Blob size & type */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "L");
	(void)put_ascii(&buf, "t/x");
	(void)put_bytes(&buf, "abc", 3U);
	check(eval_path_ascii(&buf, "size", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 3.0, 0), "Blob.size == 3");
	check(eval_path_ascii(&buf, "type", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_ascii(&keys.items[0], "t/x"), "Blob.type == 't/x'");

	/* 11 & 12. File name & lastModified */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "F");
	(void)put_ascii(&buf, "fn");
	(void)put_number(&buf, 5.0);
	(void)put_ascii(&buf, "");
	(void)put_bytes(&buf, "a", 1U);
	check(eval_path_ascii(&buf, "name", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_ascii(&keys.items[0], "fn"), "File.name == 'fn'");
	check(eval_path_ascii(&buf, "lastModified", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 5.0, 0), "File.lastModified == 5");
	check(eval_path_ascii(&buf, "size", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 1.0, 0), "File.size == 1");

	/* 13. Map.size -> ABSENT */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "M");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 2.0);
	check(eval_path_ascii(&buf, "size", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT, "Map.size == ABSENT");

	/* 14. Uint8Array.byteLength -> ABSENT */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "V");
	(void)put_ascii(&buf, "Uint8Array");
	(void)put_ascii(&buf, "X");
	(void)put_bytes(&buf, u8_3, 3U);
	(void)put_number(&buf, 0.0);
	(void)put_number(&buf, 3.0);
	check(eval_path_ascii(&buf, "byteLength", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "Uint8Array.byteLength == ABSENT");

	/* 15. Shared object reference sh={x:o, y:o}, path('y.a', sh) -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "x");
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "y");
	(void)put_ascii(&buf, "r");
	(void)put_number(&buf, 1.0);
	check(eval_path_ascii(&buf, "y.a", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 1.0, 0), "shared ref y.a == 1");

	/* 16 & 17. Compound key paths ['a','b'] on {a:1} (ABSENT) and {a:1,b:[2]} (FOUND) */
	seq[0].units = p_a;
	seq[0].length = 1U;
	seq[1].units = p_b;
	seq[1].length = 1U;
	kpath.items = seq;
	kpath.count = 2U;
	kpath.is_sequence = 1;
	kpath.multi_entry = 0;

	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	check(wb_idb_value_open(buf.data, buf.length, &val) == 0 &&
	      wb_idb_value_keys(&val, &kpath, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_ABSENT, "['a','b'] on {a:1} == ABSENT");
	/* multiEntry + sequence is EINVAL. */
	kpath.multi_entry = 1;
	check(wb_idb_value_keys(&val, &kpath, NULL, &keys, &st) == EINVAL, "sequence + multiEntry == EINVAL");
	kpath.multi_entry = 0;
	wb_idb_value_close(&val);

	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "b");
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 2.0);
	check(wb_idb_value_open(buf.data, buf.length, &val) == 0 &&
	      wb_idb_value_keys(&val, &kpath, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U, "['a','b'] on {a:1,b:[2]} == FOUND");
	wb_idb_value_close(&val);

	/* 18. path('', 7) -> 7 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 7.0);
	check(eval_path_ascii(&buf, "", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 7.0, 0), "path('', 7) == 7");

	/* 19. path('__proto__.a', {"__proto__":{"a":4}}) -> 4 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "__proto__");
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 4.0);
	check(eval_path_ascii(&buf, "__proto__.a", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 4.0, 0), "__proto__.a == 4");

	/*
	 * 20 & 21. DOMRect.width and ImageData.data: intentionally ABSENT in the
	 * pure value path evaluator (DOMRect.width is also absent in Chromium;
	 * ImageData.data is intentionally left out of the C path table).
	 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "G");
	(void)put_ascii(&buf, "DOMRect");
	(void)put_number(&buf, 4.0);
	(void)put_number(&buf, 1.0);
	(void)put_number(&buf, 2.0);
	(void)put_number(&buf, 3.0);
	(void)put_number(&buf, 4.0);
	check(eval_path_ascii(&buf, "width", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "DOMRect.width == ABSENT");

	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "I");
	(void)put_number(&buf, 1.0);
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "srgb");
	(void)put_bytes(&buf, img4, 4U);
	check(eval_path_ascii(&buf, "data", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "ImageData.data == ABSENT");

	/* 22. multiEntry [10, 20, null, 30, 20] -> [10, 20, 30] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 5.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 10.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 20.0);
	(void)put_ascii(&buf, "n");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 30.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 20.0);
	check(eval_path_ascii(&buf, "", 1, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 3U &&
	      key_is_number(&keys.items[0], 10.0, 0) &&
	      key_is_number(&keys.items[1], 20.0, 0) &&
	      key_is_number(&keys.items[2], 30.0, 0),
	      "multiEntry [10,20,null,30,20] -> [10,20,30]");

	/* 23. multiEntry [[1], [1], {}, 'a'] -> ['a', [1]] */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 4.0);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 0.0);
	(void)put_ascii(&buf, "s");
	(void)put_ascii(&buf, "a");
	check(eval_path_ascii(&buf, "", 1, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 2U &&
	      key_is_ascii(&keys.items[0], "a") &&
	      keys.items[1].key.data[0] == WB_IDB_KEY_TAG_ARRAY,
	      "multiEntry [[1],[1],{},'a'] -> ['a',[1]]");

	/* 24. multiEntry sparse array with hole -> INVALID */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 3.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "h");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 3.0);
	check(eval_path_ascii(&buf, "", 1, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_INVALID && keys.count == 0U, "multiEntry hole -> INVALID");
	check(eval_path_ascii(&buf, "", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_INVALID, "non-multiEntry hole -> INVALID");

	/* 25 & 26. multiEntry scalar 5 -> [5], empty array [] -> FOUND with 0 keys */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 5.0);
	check(eval_path_ascii(&buf, "", 1, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U && key_is_number(&keys.items[0], 5.0, 0),
	      "multiEntry 5 -> [5]");

	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 0.0);
	check(eval_path_ascii(&buf, "", 1, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 0U, "multiEntry [] -> FOUND 0 keys");

	/* 27-29. {a:[]}, {a:hole}, {a:-0} */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, double_from_bits(UINT64_C(0x8000000000000000)));
	check(eval_path_ascii(&buf, "a", 0, NULL, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U &&
	      keys.items[0].minus_zero == 1 &&
	      key_is_number(&keys.items[0], double_from_bits(UINT64_C(0x8000000000000000)), 1),
	      "path('a', {a:-0}) keeps -0 in original");

	/* Shared non-cyclic array [a, a] -> FOUND; cyclic array c.push(c) -> INVALID. */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "r");
	(void)put_number(&buf, 1.0);
	check(eval_path_ascii(&buf, "", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_FOUND,
	      "shared non-cyclic array [a, a] -> FOUND");

	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "r");
	(void)put_number(&buf, 0.0);
	check(eval_path_ascii(&buf, "", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
	      "cyclic array c=[1,c] -> INVALID");

	/* A name twice in one object, which no writer makes, is refused. */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 2.0);
	check(eval_path_ascii(&buf, "a", 0, NULL, &keys, &st) == EINVAL, "duplicate property in 'o' is refused");

	/* All 16 inject cases matching keys.out. */
	/* 1, 2, 11: {} with 'a', 'a.b', 'length' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 0.0);
	check(check_injectable_ascii(&buf, "a") == 1, "inject 'a' on {}");
	check(check_injectable_ascii(&buf, "a.b") == 1, "inject 'a.b' on {}");
	check(check_injectable_ascii(&buf, "length") == 1, "inject 'length' on {}");

	/* 3: {a:1} with 'a.b' -> 0 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	check(check_injectable_ascii(&buf, "a.b") == 0, "inject 'a.b' on {a:1} -> 0");

	/* 4: {a:'s'} with 'a.b' -> 0 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "s");
	(void)put_ascii(&buf, "s");
	check(check_injectable_ascii(&buf, "a.b") == 0, "inject 'a.b' on {a:'s'} -> 0");

	/* 5: {a:new Date()} with 'a.b' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "D");
	(void)put_number(&buf, 0.0);
	check(check_injectable_ascii(&buf, "a.b") == 1, "inject 'a.b' on {a:Date} -> 1");

	/* 6, 10: {a:[1]} with 'a.b' and 'a.length' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	check(check_injectable_ascii(&buf, "a.b") == 1, "inject 'a.b' on {a:[1]} -> 1");
	check(check_injectable_ascii(&buf, "a.length") == 1, "inject 'a.length' on {a:[1]} -> 1");
	check(check_injectable_ascii(&buf, "a.length.c") == 0, "inject 'a.length.c' on {a:[1]} -> 0");

	/* 7: new Date() with 'a' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "D");
	(void)put_number(&buf, 0.0);
	check(check_injectable_ascii(&buf, "a") == 1, "inject 'a' on Date -> 1");

	/* 8, 16: new Blob([]) with 'a' and 'size' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "L");
	(void)put_ascii(&buf, "");
	(void)put_bytes(&buf, "", 0U);
	check(check_injectable_ascii(&buf, "a") == 1, "inject 'a' on Blob -> 1");
	check(check_injectable_ascii(&buf, "size") == 1, "inject 'size' on Blob -> 1");

	/* 9, 13: [1] with 'length' and 'a' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 1.0);
	check(check_injectable_ascii(&buf, "length") == 1, "inject 'length' on [1] -> 1");
	check(check_injectable_ascii(&buf, "a") == 1, "inject 'a' on [1] -> 1");

	/* 12: new Map() with 'a' -> 1 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "M");
	(void)put_number(&buf, 0.0);
	check(check_injectable_ascii(&buf, "a") == 1, "inject 'a' on Map -> 1");

	/* 14: {a: undefined} -> key path 'a' returns INVALID before injectable is even called */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "u");
	check(eval_path_ascii(&buf, "a", 0, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
	      "{a:undefined} evaluates to INVALID (DataError before inject)");
	check(check_injectable_ascii(&buf, "a.b") == 0, "inject 'a.b' on {a:undefined} -> 0");

	/* 15: {a: null} with 'a.b' -> 0 */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "n");
	check(check_injectable_ascii(&buf, "a.b") == 0, "inject 'a.b' on {a:null} -> 0");

	/* Primitive root 5 -> not injectable */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 5.0);
	check(check_injectable_ascii(&buf, "a") == 0, "inject 'a' on primitive 5 -> 0");

	/* Injected overlay tests: missing intermediates, P itself, prefix, .length, alias path. */
	/* Case A: value = {}, P = "a.b.c", K = "hello" (string of length 5). */
	wb_idb_key_writer_begin(&inj_kw);
	{
		uint16_t hello_u[5] = { 'h', 'e', 'l', 'l', 'o' };

		(void)wb_idb_key_writer_string(&inj_kw, hello_u, 5U);
		(void)wb_idb_key_writer_end(&inj_kw);
	}
	memset(&inj, 0, sizeof(inj));
	inj.path = p_abc;
	inj.path_length = 5U;
	inj.key = inj_kw.key.data;
	inj.key_length = inj_kw.key.length;
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 0.0);
	check(eval_path_ascii(&buf, "a", 0, &inj, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
	      "injected missing intermediates: 'a' -> INVALID");
	check(eval_path_ascii(&buf, "a.b", 0, &inj, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
	      "injected missing intermediates: 'a.b' -> INVALID");
	check(eval_path_ascii(&buf, "a.b.c", 0, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_ascii(&keys.items[0], "hello"),
	      "injected missing intermediates: 'a.b.c' -> 'hello'");
	check(eval_path_ascii(&buf, "a.b.c.length", 0, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 5.0, 0),
	      "injected missing intermediates: 'a.b.c.length' -> 5");
	check(eval_path_ascii(&buf, "a.b.c.length.x", 0, &inj, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "injected missing intermediates: 'a.b.c.length.x' -> ABSENT");
	check(eval_path_ascii(&buf, "a.b.d", 0, &inj, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "injected missing intermediates: 'a.b.d' -> ABSENT");
	wb_idb_key_writer_release(&inj_kw);

	/* Case B: alias path sh={x:o, y:o}, P="x.id", K=[10, 20, 10] -> y.id, y.id.length, multiEntry. */
	wb_idb_key_writer_begin(&inj_kw);
	(void)wb_idb_key_writer_array_open(&inj_kw);
	(void)wb_idb_key_writer_number(&inj_kw, 20.0);
	(void)wb_idb_key_writer_number(&inj_kw, 10.0);
	(void)wb_idb_key_writer_number(&inj_kw, 20.0);
	(void)wb_idb_key_writer_array_close(&inj_kw);
	(void)wb_idb_key_writer_end(&inj_kw);
	memset(&inj, 0, sizeof(inj));
	inj.path = p_xid;
	inj.path_length = 4U;
	inj.key = inj_kw.key.data;
	inj.key_length = inj_kw.key.length;
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 2.0);
	(void)put_ascii(&buf, "x");
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 0.0);
	(void)put_ascii(&buf, "y");
	(void)put_ascii(&buf, "r");
	(void)put_number(&buf, 1.0);
	check(eval_path_ascii(&buf, "y.id", 0, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.items[0].key.data[0] == WB_IDB_KEY_TAG_ARRAY,
	      "injected alias path 'y.id' finds array K");
	check(eval_path_ascii(&buf, "y.id.length", 0, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && key_is_number(&keys.items[0], 3.0, 0),
	      "injected alias path 'y.id.length' == 3");
	check(eval_path_ascii(&buf, "y.id", 1, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 2U &&
	      key_is_number(&keys.items[0], 10.0, 0) &&
	      key_is_number(&keys.items[1], 20.0, 0),
	      "injected multiEntry array deduplicates and sorts [10, 20]");
	wb_idb_key_writer_release(&inj_kw);

	/* Case C: injected numeric key K = 99 at P = "id" on {a: 7} with compound path ['id', 'a']. */
	wb_idb_key_writer_begin(&inj_kw);
	(void)wb_idb_key_writer_number(&inj_kw, 99.0);
	(void)wb_idb_key_writer_end(&inj_kw);
	memset(&inj, 0, sizeof(inj));
	inj.path = p_id;
	inj.path_length = 2U;
	inj.key = inj_kw.key.data;
	inj.key_length = inj_kw.key.length;
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "a");
	(void)put_ascii(&buf, "d");
	(void)put_number(&buf, 7.0);
	check(eval_path_ascii(&buf, "id.length", 0, &inj, &keys, &st) == 0 && st == WB_IDB_KEY_ABSENT,
	      "injected number K has no .length (ABSENT)");
	seq[0].units = p_id;
	seq[0].length = 2U;
	seq[1].units = p_a;
	seq[1].length = 1U;
	kpath.items = seq;
	kpath.count = 2U;
	kpath.is_sequence = 1;
	kpath.multi_entry = 0;
	check(wb_idb_value_open(buf.data, buf.length, &val) == 0 &&
	      wb_idb_value_keys(&val, &kpath, &inj, &keys, &st) == 0 &&
	      st == WB_IDB_KEY_FOUND && keys.count == 1U,
	      "compound path ['id', 'a'] with injected 'id' succeeds");
	wb_idb_value_close(&val);
	wb_idb_key_writer_release(&inj_kw);

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/*
 * One row of the table tests: a value written as words and whether the
 * validator takes it.
 *
 * The words are: 'text a string; #number a number (#-0, #inf, #nan); T and F
 * a boolean; xHH.. a string of those bytes; bHH.. a bytes item of those
 * bytes; uHHHH.. a string of those units;
 * @HH.. bytes put into the value as they are.
 */
struct value_row {
	const char *what;
	const char *words;
	int want;
};

/*
 * One row of the key table: a value, a key path into it, what comes of it and
 * the key's bytes (and original bytes) when it is one.
 */
struct key_row {
	const char *what;
	const char *words;
	const char *path;
	int multi_entry;
	int result;
	const char *key;
	const char *original;
};

/* The values the validator refuses and the ones at the edge of what it takes; read-only. */
static const struct value_row value_rows[] = {
	/* The root and the letters. */
	{ "a value that is only a letter", "'u", 0 },
	{ "bytes after the root", "'u 'u", EINVAL },
	{ "a raw byte after the root", "'u @00", EINVAL },
	{ "an unknown letter", "'z", EINVAL },
	{ "a port", "'P #0", EINVAL },
	{ "a letter of two units", "'ab", EINVAL },
	{ "a number where a letter is due", "#1", EINVAL },
	{ "a hole at the root", "'h", EINVAL },
	{ "a hole in an array", "'a #1 'h", 0 },
	{ "a hole as a property", "'o #1 'a 'h", EINVAL },
	{ "a hole in a set", "'T #1 'h", EINVAL },

	/* Counts and references. */
	{ "a count with a fraction", "'a #1.5 'u", EINVAL },
	{ "a count of -0", "'a #-0", EINVAL },
	{ "a count that is a string", "'a 'u", EINVAL },
	{ "a count past the rest of the value", "'a #2 'u", EINVAL },
	{ "a property name that is no string", "'o #1 #1 'u", EINVAL },
	{ "a reference to the array holding it", "'a #1 'r #0", 0 },
	{ "a reference to the next number", "'a #1 'r #1", EINVAL },
	{ "a reference before any object", "'r #0", EINVAL },

	/* The payload of each letter. */
	{ "d without a number", "'d 'x", EINVAL },
	{ "s without a string", "'s #1", EINVAL },
	{ "B without a boolean", "'B 'x", EINVAL },
	{ "D without a number", "'D 'x", EINVAL },
	{ "Q with a number", "'Q #1 'a", EINVAL },
	{ "E with a number", "'E 'TypeError #1", EINVAL },

	/* BigInt digits. */
	{ "a BigInt of -0", "'i '-0", EINVAL },
	{ "a BigInt of 0", "'i '0", 0 },
	{ "a BigInt below zero", "'i '-70", 0 },
	{ "a BigInt with a leading zero", "'i '007", EINVAL },
	{ "a negative BigInt with a leading zero", "'i '-07", EINVAL },
	{ "a boxed BigInt of -0", "'J '-0", EINVAL },
	{ "a boxed BigInt with a leading zero", "'J '00", EINVAL },
	{ "a BigInt of a sign alone", "'i '-", EINVAL },
	{ "a BigInt of nothing", "'i '", EINVAL },
	{ "a BigInt with a letter", "'i '12a", EINVAL },
	{ "a BigInt with a plus", "'i '+1", EINVAL },
	{ "a boxed BigInt with a letter", "'J 'x", EINVAL },

	/* Regular expression flags. */
	{ "no flags", "'R 'a '", 0 },
	{ "flags dgimsuy", "'R 'a 'dgimsuy", 0 },
	{ "flag v", "'R 'a 'v", 0 },
	{ "a flag twice", "'R 'a 'gg", EINVAL },
	{ "flags u and v", "'R 'a 'uv", EINVAL },
	{ "an unknown flag", "'R 'a 'x", EINVAL },
	{ "a capital flag", "'R 'a 'G", EINVAL },
	{ "flags of two-byte units", "'R 'a u0100", EINVAL },

	/* Strings and the length that leads them. */
	{ "a two-byte string one byte short", "'s @060142", EINVAL },
	{ "a length of more than 32 bits", "'s @058080808010", EINVAL },
	{ "a fifth length byte of nothing", "'s @058080808000", EINVAL },
	{ "a fifth length byte that goes on", "'s @05808080808001", EINVAL },
	{ "a length with a last byte of nothing", "'s @058000", EINVAL },
	{ "a length past the value", "'s @050561", EINVAL },

	/* A buffer and its views. */
	{ "a buffer of two-byte units", "'X u0100", EINVAL },
	{ "a buffer of a one-byte string", "'X x0102", EINVAL },
	{ "a resizable buffer of a one-byte string", "'Z #8 x0102", EINVAL },
	{ "a Blob of a one-byte string", "'L 't x6162", EINVAL },
	{ "a File of a one-byte string", "'F 'n #0 't x61", EINVAL },
	{ "an image of a one-byte string", "'I #1 #1 'srgb x00000000", EINVAL },
	{ "a view over a two-byte string", "'V 'Int8Array 'X u0100 #0 #0", EINVAL },
	{ "a view over a string value", "'V 'Int8Array 's 'a #0 #0", EINVAL },
	{ "a view of an unknown name", "'V 'Float8Array 'X b00 #0 #0", EINVAL },
	{ "a view of a whole buffer", "'V 'Int16Array 'X b00000000 #0 #2", 0 },
	{ "an empty view at the end", "'V 'Int16Array 'X b00000000 #4 #0", 0 },
	{ "a view offset inside an element", "'V 'Int16Array 'X b00000000 #1 #1", EINVAL },
	{ "a view one element too long", "'V 'Int16Array 'X b00000000 #2 #2", EINVAL },
	{ "a view offset past the buffer", "'V 'Int8Array 'X b00 #2 #0", EINVAL },
	{ "a view length that would overflow", "'V 'BigInt64Array 'X b0000000000000000 #0 #9007199254740991", EINVAL },
	{ "one Uint32Array element in four bytes", "'V 'Uint32Array 'X b00000000 #0 #1", 0 },
	{ "two Uint32Array elements in four bytes", "'V 'Uint32Array 'X b00000000 #0 #2", EINVAL },
	{ "a view referring past the objects", "'V 'Int8Array 'r #1 #0 #0", EINVAL },
	{ "a view referring to a String object", "'a #2 'S 'abcd 'V 'Int8Array 'r #1 #0 #0", EINVAL },
	{ "a data view to the end", "'W 'X b0000 #1 #1", 0 },
	{ "a data view past the end", "'W 'X b0000 #1 #2", EINVAL },

	/* Image data: four bytes a pixel, width times height pixels. */
	{ "an image of two by one", "'I #2 #1 'srgb b0000000000000000", 0 },
	{ "an image with half its pixels", "'I #2 #2 'srgb b0000000000000000", EINVAL },
	{ "an image of one pixel with the bytes of two", "'I #1 #1 'srgb b0000000000000000", EINVAL },
	{ "an image taller than its bytes", "'I #1 #2 'srgb b00000000", EINVAL },
	{ "an image of no width", "'I #0 #1 'srgb b", EINVAL },
	{ "an image of no height", "'I #1 #0 'srgb b", EINVAL },
	{ "an image width with a fraction", "'I #1.5 #1 'srgb b00000000", EINVAL },
	{ "image bytes not four a pixel", "'I #1 #1 'srgb b000000", EINVAL },
	{ "an image in another color space", "'I #1 #1 'display-p3 b00000000", EINVAL },
	{ "image bytes of two-byte units", "'I #1 #1 'srgb u0100010001000100", EINVAL },

	/* Geometries. */
	{ "a DOMRect of four", "'G 'DOMRect #4 #0 #0 #0 #0", 0 },
	{ "a DOMRect of three", "'G 'DOMRect #3 #0 #0 #0", EINVAL },
	{ "a DOMRect of five", "'G 'DOMRect #5 #0 #0 #0 #0 #0", EINVAL },
	{ "a DOMMatrix of six", "'G 'DOMMatrix #6 #0 #0 #0 #0 #0 #0", 0 },
	{ "a DOMMatrix of four", "'G 'DOMMatrix #4 #0 #0 #0 #0", EINVAL },
	{ "a DOMQuad of six", "'G 'DOMQuad #6 #0 #0 #0 #0 #0 #0", EINVAL },
	{ "a geometry of an unknown name", "'G 'DOMCircle #4 #0 #0 #0 #0", EINVAL },
	{ "a geometry with a letter for a number", "'G 'DOMPoint #4 #0 #0 #0 'a", EINVAL },

	/* Blobs and files. */
	{ "a Blob of two-byte bytes", "'L 't u0100", EINVAL },
	{ "a File of two-byte bytes", "'F 'n #0 't u0100", EINVAL },
	{ "a File of a large time", "'F 'n #-1e308 't b", 0 },
	{ "a File of an infinite time", "'F 'n #inf 't b", EINVAL },
	{ "a File of no time", "'F 'n #nan 't b", EINVAL },

	/* The bytes item, where bytes go and nowhere else. */
	{ "a buffer of a bytes item", "'X @070100", 0 },
	{ "a buffer of no bytes", "'X @0700", 0 },
	{ "a Blob of a bytes item", "'L 't @07026162", 0 },
	{ "a File of a bytes item", "'F 'n #0 't @0700", 0 },
	{ "an image of a bytes item", "'I #1 #1 'srgb @070400000000", 0 },
	{ "a bytes item cut short", "'X @070200", EINVAL },
	{ "bytes where a letter is due", "@070161", EINVAL },
	{ "bytes where a name is due", "'o #1 @070161 'u", EINVAL },
	{ "bytes where a string is due", "'s @070161", EINVAL },
	{ "bytes for flags", "'R 'a @070167", EINVAL },
	{ "bytes for a BigInt", "'i @070131", EINVAL },
	{ "bytes for a Blob's type", "'L @070161 @0700", EINVAL },
	{ "bytes for a File's name", "'F @070161 #0 't '", EINVAL },
	{ "bytes for a view's name", "'V @070161 'X x00 #0 #0", EINVAL },
	{ "bytes for a color space", "'I #1 #1 @070473726762 b00000000", EINVAL },
	{ "bytes for an Error's message", "'E 'Error @070161", EINVAL },

	/* Resizable buffers. */
	{ "a resizable buffer", "'Z #8 b0102", 0 },
	{ "a resizable buffer at its most", "'Z #2 b0102", 0 },
	{ "a resizable buffer past its most", "'Z #1 b0102", EINVAL },
	{ "a most with a fraction", "'Z #1.5 b", EINVAL },
	{ "a most past 2^53-1", "'Z #9007199254740992 b", EINVAL },
	{ "a resizable buffer with no most", "'Z x0102", EINVAL },
	{ "a view of a resizable buffer", "'V 'Int8Array 'Z #4 b0000 #1 #1", 0 },
	{ "a view past a resizable buffer's length", "'V 'Int8Array 'Z #4 b0000 #0 #3", EINVAL },
	{ "a view referring to a resizable buffer", "'a #2 'Z #4 b0000 'V 'Int8Array 'r #1 #0 #2", 0 },

	/* Errors with a cause. */
	{ "an Error with a cause", "'C 'Error 'm 'u", 0 },
	{ "an Error that is its own cause", "'C 'Error 'm 'r #0", 0 },
	{ "an Error with nothing after C", "'C 'Error 'm", EINVAL },
	{ "a hole as a cause", "'C 'Error 'm 'h", EINVAL },
	{ "an Error with a cause and a number for a message", "'C 'Error #1 'u", EINVAL },

	/* FileLists. */
	{ "an empty FileList", "'Y #0", 0 },
	{ "a FileList of a File", "'Y #1 'F 'n #0 't b", 0 },
	{ "a FileList naming a File twice", "'Y #2 'F 'n #0 't b 'r #1", 0 },
	{ "a FileList holding a string", "'Y #1 's 'a", EINVAL },
	{ "a FileList holding a Blob", "'Y #1 'L 't b", EINVAL },
	{ "a FileList referring to a Blob", "'a #2 'L 't b 'Y #1 'r #1", EINVAL },
	{ "a FileList referring to itself", "'Y #1 'r #0", EINVAL },
	{ "a FileList shorter than its count", "'Y #2 'F 'n #0 't b", EINVAL },

	{ "a most of 1 GiB", "'Z #1073741824 b0102", 0 },
	{ "a most past 1 GiB", "'Z #1073741825 b0102", EINVAL },

	/* A Date is NaN or a whole number of milliseconds within 8.64e15, and never -0. */
	{ "a Date of nothing", "'D #nan", 0 },
	{ "the latest Date", "'D #8640000000000000", 0 },
	{ "the earliest Date", "'D #-8640000000000000", 0 },
	{ "a Date past the latest", "'D #8640000000000001", EINVAL },
	{ "a Date before the earliest", "'D #-8640000000000001", EINVAL },
	{ "a Date of -0", "'D #-0", EINVAL },
	{ "a Date with a fraction", "'D #1.5", EINVAL },
	{ "a Date of infinity", "'D #inf", EINVAL },
	{ "a number of -0 is a number", "'d #-0", 0 },

	/* A File's time is whole, and not -0. */
	{ "a File of a -0 time", "'F 'n #-0 't b", EINVAL },
	{ "a File of a time of -infinity", "'F 'n #-inf 't b", EINVAL },
	{ "a File of a fraction of a time", "'F 'n #1.5 't b", EINVAL },
	{ "a File of a small fraction of a time", "'F 'n #-0.5 't b", EINVAL },

	/* One name once. */
	{ "two properties of different names", "'o #2 'a 'u 'b 'u", 0 },
	{ "two properties of one name", "'o #2 'a 'u 'a 'u", EINVAL },
	{ "two properties of one name, others between", "'o #3 'id 'u 'x 'u 'id 'u", EINVAL },
	{ "two properties of one long name", "'o #2 'name 'u 'name 'u", EINVAL },
	{ "two properties of one two-byte name", "'o #2 u0100 'u u0100 'u", EINVAL },
	{ "a name in an object and in one inside it", "'o #1 'a 'o #1 'a 'u", 0 },
	{ "one name twice in an inner object", "'o #1 'a 'o #2 'b 'u 'b 'u", EINVAL },

	/* An Array with named properties. */
	{ "a named array", "'A #1 'u #1 'k 'u", 0 },
	{ "a named array of no elements", "'A #0 #1 'k 'u", 0 },
	{ "a hole in a named array", "'A #1 'h #1 'k 'u", 0 },
	{ "a hole as a named value", "'A #0 #1 'k 'h", EINVAL },
	{ "a named array of no names", "'A #1 'u #0", EINVAL },
	{ "a named array of no elements and no names", "'A #0 #0", EINVAL },
	{ "a named array ending at its elements", "'A #1 'u", EINVAL },
	{ "a named array short of a name", "'A #0 #2 'k 'u", EINVAL },
	{ "a named array short of an element", "'A #5 'u #1 'k 'u", EINVAL },
	{ "a number for a name", "'A #0 #1 #1 'u", EINVAL },
	{ "an index for a name", "'A #0 #1 '0 'u", EINVAL },
	{ "an index past the length for a name", "'A #0 #1 '7 'u", EINVAL },
	{ "the last index for a name", "'A #0 #1 '4294967294 'u", EINVAL },
	{ "a numeral past the indices for a name", "'A #0 #1 '4294967295 'u", 0 },
	{ "a numeral with a leading zero for a name", "'A #0 #1 '01 'u", 0 },
	{ "a negative numeral for a name", "'A #0 #1 '-0 'u", 0 },
	{ "length for a name", "'A #0 #1 'length #0", EINVAL },
	{ "__proto__ for a name", "'A #0 #1 '__proto__ 'u", 0 },
	{ "one name twice in a named array", "'A #0 #2 'k 'u 'k 'u", EINVAL },
	{ "a named array referring to itself", "'A #0 #1 'k 'r #0", 0 },
	{ "an element referring to the named array", "'A #1 'r #0 #1 'k 'u", 0 },

	/* Pictures and canvases are not stored. */
	{ "an ImageBitmap", "'K 'u", EINVAL },
	{ "an OffscreenCanvas", "'O 'u #0", EINVAL }
};

/* Keys a value gives, at the places no other test looks; read-only. */
static const struct key_row key_rows[] = {
	/* Views give the bytes they see. */
	{ "a data view's bytes", "'W 'X b000102030405060708 #3 #4", "", 0, WB_IDB_KEY_FOUND, "400405060700", NULL },
	{ "an empty view", "'V 'Int8Array 'X b0001 #2 #0", "", 0, WB_IDB_KEY_FOUND, "4000", NULL },

	/* A File's name and type are its own. */
	{ "a File's name", "'F 'n #1 't b616263", "name", 0, WB_IDB_KEY_FOUND, "306f00", NULL },
	{ "a File's type", "'F 'n #1 't b616263", "type", 0, WB_IDB_KEY_FOUND, "307500", NULL },
	{ "a File's size", "'F 'n #1 't b616263", "size", 0, WB_IDB_KEY_FOUND, "10c008000000000000", NULL },
	{ "a File's time", "'F 'n #1 't b616263", "lastModified", 0, WB_IDB_KEY_FOUND, "10bff0000000000000", NULL },

	/*
	 * A string's units above 0x7e take two or three bytes: 0x7f is 80 00 and
	 * 0xe9 is 80 6a from a one-byte string; 0x3042 is af c3 and 0x8000 is
	 * c0 80 00 from a two-byte one.
	 */
	{ "a one-byte string's high bytes", "'s xe97f", "", 0, WB_IDB_KEY_FOUND, "30806a800000", NULL },
	{ "a two-byte string's units", "'s u30428000", "", 0, WB_IDB_KEY_FOUND, "30afc3c0800000", NULL },

	{ "the date 0", "'D #0", "", 0, WB_IDB_KEY_FOUND, "208000000000000000", NULL },

	/* multiEntry keeps the first of two keys that compare equal. */
	{ "multiEntry 0 then -0", "'a #2 'd #0 'd #-0", "", 1, WB_IDB_KEY_FOUND, "108000000000000000", NULL },
	{ "multiEntry -0 then 0", "'a #2 'd #-0 'd #0", "", 1, WB_IDB_KEY_FOUND, "108000000000000000", "107fffffffffffffff" },
	{ "multiEntry [-0] then [0]", "'a #2 'a #1 'd #-0 'a #1 'd #0", "", 1, WB_IDB_KEY_FOUND,
	  "5010800000000000000000", "50107fffffffffffffff00" },
	{ "multiEntry an array, a repeat of it and [0]", "'a #3 'a #1 'd #-0 'r #1 'a #1 'd #0", "", 1, WB_IDB_KEY_FOUND,
	  "5010800000000000000000", "50107fffffffffffffff00" },

	/* Bytes items, resizable buffers, an Error with a cause and a FileList. */
	{ "a bytes item's buffer", "'X @07020102", "", 0, WB_IDB_KEY_FOUND, "40020300", NULL },
	{ "a view of a bytes item", "'V 'Uint8Array 'X @070401020304 #2 #2", "", 0, WB_IDB_KEY_FOUND, "40040500", NULL },
	{ "a resizable buffer's bytes", "'Z #8 b0102", "", 0, WB_IDB_KEY_FOUND, "40020300", NULL },
	{ "a view of a resizable buffer's bytes", "'V 'Uint8Array 'Z #8 b010203 #1 #2", "", 0, WB_IDB_KEY_FOUND, "40030400", NULL },
	{ "a resizable buffer's byteLength", "'Z #8 b01", "byteLength", 0, WB_IDB_KEY_ABSENT, NULL, NULL },
	{ "the message of an Error with a cause", "'C 'Error 'hi 'u", "message", 0, WB_IDB_KEY_FOUND, "30696a00", NULL },
	{ "a FileList's length", "'Y #2 'F 'n #0 't b 'r #1", "length", 0, WB_IDB_KEY_ABSENT, NULL, NULL },

	/* An Error's cause is a property of its own. */
	{ "an Error's cause", "'C 'Error 'm 'd #5", "cause", 0, WB_IDB_KEY_FOUND, "10c014000000000000", NULL },
	{ "an Error's cause's property", "'C 'Error 'm 'o #1 'id 'd #3", "cause.id", 0, WB_IDB_KEY_FOUND, "10c008000000000000", NULL },
	{ "the message of an Error that is its own cause", "'C 'Error 'm 'r #0", "cause.cause.message", 0, WB_IDB_KEY_FOUND, "306e00", NULL },
	{ "a cause of undefined", "'C 'Error 'm 'u", "cause", 0, WB_IDB_KEY_INVALID, NULL, NULL },
	{ "a property of a cause of undefined", "'C 'Error 'm 'u", "cause.id", 0, WB_IDB_KEY_ABSENT, NULL, NULL },
	{ "an Error with no cause", "'E 'Error 'm", "cause", 0, WB_IDB_KEY_ABSENT, NULL, NULL },
	{ "a cause that is no key", "'C 'Error 'm 'o #0", "cause", 0, WB_IDB_KEY_INVALID, NULL, NULL },

	/* A named Array: its names are properties, and its key is its elements. */
	{ "a named array's name", "'A #1 'u #1 'id 'd #7", "id", 0, WB_IDB_KEY_FOUND, "10c01c000000000000", NULL },
	{ "a named array's name after two elements", "'A #2 'o #1 'id 'd #1 'u #1 'id 'd #7", "id", 0, WB_IDB_KEY_FOUND, "10c01c000000000000", NULL },
	{ "a named array's length", "'A #1 'u #1 'id 'd #7", "length", 0, WB_IDB_KEY_FOUND, "10bff0000000000000", NULL },
	{ "a named array without the name", "'A #1 'u #1 'id 'd #7", "x", 0, WB_IDB_KEY_ABSENT, NULL, NULL },
	{ "a named array as a key", "'A #2 'd #1 'd #2 #1 'id 'd #7", "", 0, WB_IDB_KEY_FOUND, "5010bff000000000000010c00000000000000000", NULL },
	{ "a named array inside an array key", "'a #1 'A #1 'd #1 #1 'id 'd #7", "", 0, WB_IDB_KEY_FOUND, "505010bff00000000000000000", NULL },
	{ "a named array with a hole as a key", "'A #1 'h #1 'id 'd #7", "", 0, WB_IDB_KEY_INVALID, NULL, NULL },
	{ "multiEntry over a named array", "'A #1 'd #2 #1 'id 'd #7", "", 1, WB_IDB_KEY_FOUND, "10c000000000000000", NULL },
	{ "a named array's property of a property", "'o #1 'a 'A #1 'd #3 #1 'id 'd #7", "a.id", 0, WB_IDB_KEY_FOUND, "10c01c000000000000", NULL },

	/* Depth 64 is a key, 65 is none. */
	{ "a key of depth 64", NULL, "", 0, WB_IDB_KEY_FOUND, NULL, NULL },
	{ "a key of depth 65", NULL, "", 0, WB_IDB_KEY_INVALID, NULL, NULL }
};

/* Appends the string of the hex digits, two or four to a unit. */
static int
row_units(
	struct wb_buffer *buf,
	const char *digits,
	size_t count,
	size_t width)
{
	uint16_t units[64];
	size_t length;
	size_t i;

	length = count / width;
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)frozen_hex(digits + i * width, width);
	return put_units(buf, units, length);
}

/* Builds the value the words of a row stand for. */
static int
row_value(
	struct wb_buffer *buf,
	const char *words)
{
	const char *next;
	unsigned char data[32];
	char text[64];
	size_t length;
	size_t i;
	double number;
	int err;

	wb_buffer_clear(buf);
	err = put_begin(buf);
	while (err == 0 && *words != '\0') {
		length = frozen_word(words, &next);
		if (words[0] == '\'') {
			memcpy(text, words + 1, length - 1U);
			text[length - 1U] = '\0';
			err = put_ascii(buf, text);
		} else if (words[0] == '#') {
			memcpy(text, words + 1, length - 1U);
			text[length - 1U] = '\0';
			number = strtod(text, NULL);
			if (strcmp(text, "nan") == 0)
				number = double_from_bits(UINT64_C(0x7ff8000000000000));
			err = put_number(buf, number);
		} else if (words[0] == 'T' || words[0] == 'F') {
			err = put_bool(buf, words[0] == 'T');
		} else if (words[0] == 'x') {
			err = row_units(buf, words + 1, length - 1U, 2U);
		} else if (words[0] == 'b') {
			for (i = 0; 2U * i + 1U < length - 1U && i < sizeof(data); i++)
				data[i] = (unsigned char)frozen_hex(words + 1U + 2U * i, 2U);
			err = put_bytes(buf, data, i);
		} else if (words[0] == 'u') {
			err = row_units(buf, words + 1, length - 1U, 4U);
		} else {
			for (i = 1; err == 0 && i + 1U < length; i += 2U)
				err = wb_buffer_append_byte(buf, (unsigned char)frozen_hex(words + i, 2U));
		}

		words = next;
	}

	return err;
}

/* Reports whether the bytes are the ones the hex digits spell. */
static int
row_bytes_are(
	const unsigned char *bytes,
	size_t length,
	const char *digits)
{
	size_t i;

	if (strlen(digits) != length * 2U)
		return 0;
	for (i = 0; i < length; i++) {
		if (bytes[i] != (unsigned char)frozen_hex(digits + i * 2U, 2U))
			return 0;
	}

	return 1;
}

/* The key paths of the third value sample. */
static void
test_later_keys(
	const char *hex_path)
{
	static const struct {
		const char *path;
		int status;
		const char *key;
	} rows[] = {
		{ "z", WB_IDB_KEY_FOUND, "40020300" },
		{ "v", WB_IDB_KEY_FOUND, "400300" },
		{ "c.message", WB_IDB_KEY_FOUND, "3078697a00" },
		{ "s.message", WB_IDB_KEY_FOUND, "3074666d6700" },
		{ "f.length", WB_IDB_KEY_ABSENT, NULL },
		{ "x", WB_IDB_KEY_FOUND, "400a00" },
		{ "e", WB_IDB_KEY_FOUND, "4000" },
		{ "z.byteLength", WB_IDB_KEY_ABSENT, NULL }
	};
	struct wb_buffer file_bytes;
	struct wb_idb_key_list keys;
	char what[96];
	size_t i;
	int st;
	int err;

	wb_buffer_init(&file_bytes);
	wb_idb_key_list_init(&keys);
	err = load_hex_file(hex_path, "later-kinds", &file_bytes);
	check(err == 0 && file_bytes.length > 0, "load the third value sample for its keys");
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		snprintf(what, sizeof(what), "the third value sample's %s", rows[i].path);
		st = -1;
		err = eval_path_ascii(&file_bytes, rows[i].path, 0, NULL, &keys, &st);
		check(err == 0 && st == rows[i].status, what);
		if (rows[i].key != NULL)
			check(keys.count == 1U &&
			      row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, rows[i].key), what);
	}

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&file_bytes);
}

/* Every value of the table is taken or refused as the grammar says. */
static void
test_value_rows(void)
{
	struct wb_buffer buf;
	struct wb_idb_value val;
	char what[96];
	size_t i;
	int err;

	wb_buffer_init(&buf);
	for (i = 0; i < sizeof(value_rows) / sizeof(value_rows[0]); i++) {
		err = row_value(&buf, value_rows[i].words);
		if (err == 0)
			err = wb_idb_value_open(buf.data, buf.length, &val);
		else
			err = -1;
		if (err == 0)
			wb_idb_value_close(&val);
		snprintf(what, sizeof(what), "value table: %s", value_rows[i].what);
		check(err == value_rows[i].want, what);
	}

	wb_buffer_release(&buf);
}

/* A BigInt takes 1,048,576 characters and no more. */
static void
test_bigint_edge(void)
{
	static uint16_t digits[1048577];
	struct wb_buffer buf;
	struct wb_idb_value val;
	size_t i;
	int err;

	for (i = 0; i < 1048577U; i++)
		digits[i] = '7';
	wb_buffer_init(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "i");
	(void)put_units(&buf, digits, 1048576U);
	err = wb_idb_value_open(buf.data, buf.length, &val);
	check(err == 0, "a BigInt of 1,048,576 characters");
	wb_idb_value_close(&val);
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "i");
	(void)put_units(&buf, digits, 1048577U);
	err = wb_idb_value_open(buf.data, buf.length, &val);
	check(err == EINVAL, "a BigInt of 1,048,577 characters");
	wb_idb_value_close(&val);
	wb_buffer_release(&buf);
}

/* The reader refuses items that are cut short or have no form. */
static void
test_reader_rows(void)
{
	static const char *const bad[] = {
		"01050561", "0106026100", "01040000", "0107", "011f", "017f", "01058080808010"
	};
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item item;
	unsigned char bytes[16];
	char what[64];
	size_t length;
	size_t i;
	size_t n;
	int err;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		length = strlen(bad[i]) / 2U;
		for (n = 0; n < length; n++)
			bytes[n] = (unsigned char)frozen_hex(bad[i] + n * 2U, 2U);
		err = wb_idb_value_reader_init(&reader, bytes, length);
		if (err == 0)
			err = wb_idb_value_reader_next(&reader, &item);
		snprintf(what, sizeof(what), "the reader refuses %s", bad[i]);
		check(err == EINVAL, what);
	}
}

/* Runs the key table. */
static void
test_key_rows(void)
{
	struct wb_buffer buf;
	struct wb_idb_key_list keys;
	const struct key_row *row;
	char what[96];
	size_t depth;
	size_t i;
	size_t n;
	int st;
	int err;

	wb_buffer_init(&buf);
	wb_idb_key_list_init(&keys);
	for (i = 0; i < sizeof(key_rows) / sizeof(key_rows[0]); i++) {
		row = &key_rows[i];
		snprintf(what, sizeof(what), "key table: %s", row->what);
		if (row->words != NULL) {
			err = row_value(&buf, row->words);
		} else {
			/* Arrays one inside the other round a number. */
			depth = 64U;
			if (row->result == WB_IDB_KEY_INVALID)
				depth = 65U;
			wb_buffer_clear(&buf);
			err = put_begin(&buf);
			for (n = 0; n < depth; n++) {
				(void)put_ascii(&buf, "a");
				(void)put_number(&buf, 1.0);
			}

			(void)put_ascii(&buf, "d");
			(void)put_number(&buf, 1.0);
		}

		check(err == 0, what);
		st = -1;
		err = eval_path_ascii(&buf, row->path, row->multi_entry, NULL, &keys, &st);
		check(err == 0 && st == row->result, what);
		if (err != 0 || row->key == NULL)
			continue;
		check(keys.count == 1U && row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, row->key), what);
		if (keys.count != 1U)
			continue;
		if (row->original == NULL)
			check(!keys.items[0].minus_zero, what);
		else
			check(keys.items[0].minus_zero &&
			      row_bytes_are(keys.items[0].original.data, keys.items[0].original.length, row->original), what);
	}

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/* multiEntry takes a key from each of several different objects, in key order. */
static void
test_distinct_elements(void)
{
	struct wb_buffer buf;
	struct wb_idb_key_list keys;
	int st;
	int err;

	/* [["b"], ["a"], ["b"]] gives ["a"] and ["b"]. */
	wb_buffer_init(&buf);
	wb_idb_key_list_init(&keys);
	err = row_value(&buf, "'a #3 'a #1 's 'b 'a #1 's 'a 'a #1 's 'b");
	check(err == 0, "several arrays for multiEntry");
	st = -1;
	err = eval_path_ascii(&buf, "", 1, NULL, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 2U &&
	      row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, "5030620000") &&
	      row_bytes_are(keys.items[1].key.data, keys.items[1].key.length, "5030630000"),
	      "multiEntry over different arrays keeps each key");
	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/* A view's key starts at its offset and has its length times its element's size. */
static void
test_view_keys(void)
{
	struct wb_buffer buf;
	struct wb_idb_key_list keys;
	unsigned char bytes[32];
	unsigned char want[32];
	char what[96];
	size_t size;
	size_t length;
	size_t i;
	size_t n;
	int st;
	int err;

	for (i = 0; i < sizeof(bytes); i++)
		bytes[i] = (unsigned char)i;
	wb_buffer_init(&buf);
	wb_idb_key_list_init(&keys);
	for (i = 0; i < sizeof(sample_views) / sizeof(sample_views[0]); i++) {
		/* Two elements, one element in: bytes size to 3 * size, each written as itself plus one. */
		size = sample_views[i].size;
		wb_buffer_clear(&buf);
		(void)put_begin(&buf);
		(void)put_ascii(&buf, "V");
		(void)put_ascii(&buf, sample_views[i].name);
		(void)put_ascii(&buf, "X");
		(void)put_bytes(&buf, bytes, sizeof(bytes));
		(void)put_number(&buf, (double)size);
		(void)put_number(&buf, 2.0);
		length = 0;
		want[length++] = 0x40U;
		for (n = size; n < 3U * size; n++)
			want[length++] = (unsigned char)(n + 1U);
		want[length++] = 0x00U;
		st = -1;
		err = eval_path_ascii(&buf, "", 0, NULL, &keys, &st);
		snprintf(what, sizeof(what), "the key of a %s", sample_views[i].name);
		check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U && keys.items[0].key.length == length &&
		      memcmp(keys.items[0].key.data, want, length) == 0, what);
	}

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/*
 * multiEntry drops its repeats while it is still gathering, and the first of two
 * equal keys is kept however far apart in the array they stand.
 */
static void
test_multi_entry_repeats(void)
{
	static unsigned char body[100000];
	struct wb_buffer buf;
	struct wb_buffer want;
	struct wb_idb_key_list keys;
	double minus_zero;
	size_t i;
	int zeros_first;
	int st;
	int err;

	/*
	 * [-0, [-0], [buffer], [the buffer] 15 times, 0, [0], [the buffer] 24
	 * times], and the same with the two zeros changing places.  The arrays
	 * round the one buffer make enough repeated bytes for them to be dropped
	 * several times on the way, both before and after the later zeros.
	 */
	minus_zero = double_from_bits(UINT64_C(0x8000000000000000));
	memset(body, 1, sizeof(body));
	for (zeros_first = 0; zeros_first < 2; zeros_first++) {
		wb_buffer_init(&buf);
		(void)put_begin(&buf);
		(void)put_ascii(&buf, "a");
		(void)put_number(&buf, 44.0);
		(void)put_ascii(&buf, "d");
		(void)put_number(&buf, zeros_first != 0 ? 0.0 : minus_zero);
		(void)put_ascii(&buf, "a");
		(void)put_number(&buf, 1.0);
		(void)put_ascii(&buf, "d");
		(void)put_number(&buf, zeros_first != 0 ? 0.0 : minus_zero);
		(void)put_ascii(&buf, "a");
		(void)put_number(&buf, 1.0);
		(void)put_ascii(&buf, "X");
		(void)put_bytes(&buf, body, sizeof(body));
		for (i = 0; i < 39U; i++) {
			/* The later zeros stand among the wrappers. */
			if (i == 15U) {
				(void)put_ascii(&buf, "d");
				(void)put_number(&buf, zeros_first != 0 ? minus_zero : 0.0);
				(void)put_ascii(&buf, "a");
				(void)put_number(&buf, 1.0);
				(void)put_ascii(&buf, "d");
				(void)put_number(&buf, zeros_first != 0 ? minus_zero : 0.0);
			}

			(void)put_ascii(&buf, "a");
			(void)put_number(&buf, 1.0);
			(void)put_ascii(&buf, "r");
			(void)put_number(&buf, 3.0);
		}

		/* The key of [buffer]: an array holding binary of ones, each written as itself plus one. */
		wb_buffer_init(&want);
		(void)wb_buffer_append_byte(&want, 0x50U);
		(void)wb_buffer_append_byte(&want, 0x40U);
		for (i = 0; i < sizeof(body); i++)
			(void)wb_buffer_append_byte(&want, 0x02U);
		(void)wb_buffer_append_byte(&want, 0x00U);
		(void)wb_buffer_append_byte(&want, 0x00U);

		wb_idb_key_list_init(&keys);
		st = -1;
		err = eval_path_ascii(&buf, "", 1, NULL, &keys, &st);
		check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 3U, "multiEntry repeats leave three keys");
		if (err == 0 && keys.count == 3U) {
			check(row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, "108000000000000000") &&
			      row_bytes_are(keys.items[1].key.data, keys.items[1].key.length, "5010800000000000000000"),
			      "multiEntry repeats leave the zero and the array of zero");
			check(keys.items[2].key.length == want.length &&
			      memcmp(keys.items[2].key.data, want.data, want.length) == 0,
			      "multiEntry repeats leave the array of the buffer once");
		}

		if (err == 0 && keys.count == 3U && zeros_first == 0) {
			check(keys.items[0].minus_zero &&
			      row_bytes_are(keys.items[0].original.data, keys.items[0].original.length, "107fffffffffffffff") &&
			      keys.items[1].minus_zero &&
			      row_bytes_are(keys.items[1].original.data, keys.items[1].original.length, "50107fffffffffffffff00"),
			      "multiEntry keeps a -0 the array held first");
		} else if (err == 0 && keys.count == 3U) {
			check(!keys.items[0].minus_zero && keys.items[0].original.data == NULL &&
			      !keys.items[1].minus_zero && keys.items[1].original.data == NULL,
			      "multiEntry keeps a 0 the array held first");
		}

		wb_idb_key_list_release(&keys);
		wb_buffer_release(&want);
		wb_buffer_release(&buf);
	}
}

/* Injected keys holding -0 keep it, alone, as an array and over multiEntry. */
static void
test_injected_minus_zero(void)
{
	static const uint16_t id[2] = { 'i', 'd' };
	struct wb_buffer buf;
	struct wb_idb_key_writer key;
	struct wb_idb_injected injected;
	struct wb_idb_key_list keys;
	double minus_zero;
	int st;
	int err;

	minus_zero = double_from_bits(UINT64_C(0x8000000000000000));
	wb_buffer_init(&buf);
	(void)row_value(&buf, "'o #0");
	wb_idb_key_list_init(&keys);
	memset(&injected, 0, sizeof(injected));
	injected.path = id;
	injected.path_length = 2U;

	/* The number -0. */
	wb_idb_key_writer_begin(&key);
	(void)wb_idb_key_writer_number(&key, minus_zero);
	(void)wb_idb_key_writer_end(&key);
	injected.key = key.key.data;
	injected.key_length = key.key.length;
	injected.original = key.original.data;
	injected.original_length = key.original.length;
	err = eval_path_ascii(&buf, "id", 0, &injected, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U &&
	      row_bytes_are(keys.items[0].key.data, keys.items[0].key.length, "108000000000000000") &&
	      keys.items[0].minus_zero &&
	      row_bytes_are(keys.items[0].original.data, keys.items[0].original.length, "107fffffffffffffff"),
	      "an injected -0 keeps its sign");
	wb_idb_key_writer_release(&key);

	/* [-0, 0] over multiEntry: the first of the equal two is kept. */
	wb_idb_key_writer_begin(&key);
	(void)wb_idb_key_writer_array_open(&key);
	(void)wb_idb_key_writer_number(&key, minus_zero);
	(void)wb_idb_key_writer_number(&key, 0.0);
	(void)wb_idb_key_writer_array_close(&key);
	(void)wb_idb_key_writer_end(&key);
	injected.key = key.key.data;
	injected.key_length = key.key.length;
	injected.original = key.original.data;
	injected.original_length = key.original.length;
	err = eval_path_ascii(&buf, "id", 0, &injected, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U &&
	      row_bytes_are(keys.items[0].original.data, keys.items[0].original.length,
			    "50107fffffffffffffff10800000000000000000"),
	      "an injected [-0, 0] is its own bytes");
	err = eval_path_ascii(&buf, "id", 1, &injected, &keys, &st);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U && keys.items[0].minus_zero &&
	      row_bytes_are(keys.items[0].original.data, keys.items[0].original.length, "107fffffffffffffff"),
	      "multiEntry over an injected [-0, 0] keeps the -0");
	wb_idb_key_writer_release(&key);

	/* A trailing byte makes an injected key no key. */
	wb_idb_key_writer_begin(&key);
	(void)wb_idb_key_writer_number(&key, 1.0);
	(void)wb_idb_key_writer_end(&key);
	(void)wb_buffer_append_byte(&key.key, 0);
	memset(&injected, 0, sizeof(injected));
	injected.path = id;
	injected.path_length = 2U;
	injected.key = key.key.data;
	injected.key_length = key.key.length;
	err = eval_path_ascii(&buf, "id", 0, &injected, &keys, &st);
	check(err == EINVAL, "an injected key with a byte after it is refused");

	wb_idb_key_writer_release(&key);
	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/* A key is at most 1 MiB (1,048,576 bytes), writing, reading and coming out of a value. */
static void
test_key_size_edge(void)
{
	static unsigned char raw[1048578];
	static unsigned char zeros[1048576];
	static uint16_t units[1048576];
	static const unsigned char bad_unit[] = { 0x30U, 0xc1U, 0x41U, 0x00U, 0x00U };
	static const unsigned char date_minus_zero[] = { 0x20U, 0x7fU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
	struct wb_idb_key_writer key;
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	struct wb_buffer buf;
	struct wb_idb_key_list keys;
	struct wb_idb_item item;
	size_t used;
	size_t i;
	int st;
	int err;

	/* A binary and a string of 1,048,574 zeros are each a key of exactly 1 MiB. */
	wb_idb_key_writer_begin(&key);
	err = wb_idb_key_writer_binary(&key, zeros, 1048574U);
	check(err == 0 && key.key.length == 1048576U, "a binary key of exactly 1 MiB");
	wb_idb_key_writer_release(&key);
	wb_idb_key_writer_begin(&key);
	check(wb_idb_key_writer_binary(&key, zeros, 1048575U) == E2BIG, "a binary key of 1 MiB and a byte");
	wb_idb_key_writer_release(&key);
	wb_idb_key_writer_begin(&key);
	err = wb_idb_key_writer_string(&key, units, 1048574U);
	check(err == 0 && key.key.length == 1048576U, "a string key of exactly 1 MiB");
	wb_idb_key_writer_release(&key);
	wb_idb_key_writer_begin(&key);
	check(wb_idb_key_writer_string(&key, units, 1048575U) == E2BIG, "a string key of 1 MiB and a byte");
	wb_idb_key_writer_release(&key);

	/* A number inside an array must leave room for the array's end. */
	wb_idb_key_writer_begin(&key);
	(void)wb_idb_key_writer_array_open(&key);
	(void)wb_idb_key_writer_binary(&key, zeros, 1048563U);
	err = wb_idb_key_writer_number(&key, 1.0);
	check(err == 0, "a number that just fits in an array");
	err = wb_idb_key_writer_array_close(&key);
	check(err == 0 && key.key.length == 1048576U, "an array key of exactly 1 MiB");
	wb_idb_key_writer_release(&key);
	wb_idb_key_writer_begin(&key);
	(void)wb_idb_key_writer_array_open(&key);
	(void)wb_idb_key_writer_binary(&key, zeros, 1048564U);
	check(wb_idb_key_writer_number(&key, 1.0) == E2BIG, "a number that leaves no room for the array's end");
	wb_idb_key_writer_release(&key);

	/* The same edge when the bytes are read. */
	raw[0] = 0x40U;
	for (i = 1; i < 1048575U; i++)
		raw[i] = 0x01U;
	raw[1048575] = 0x00U;
	check(wb_idb_key_measure(raw, 1048576U, 0, &used) == 0 && used == 1048576U, "1 MiB of key bytes is measured");
	raw[1048575] = 0x01U;
	raw[1048576] = 0x00U;
	check(wb_idb_key_measure(raw, 1048577U, 0, &used) != 0, "1 MiB and a byte of key bytes is refused");
	wb_idb_key_reader_init(&reader, raw, 1048577U, 0);
	check(wb_idb_key_reader_next(&reader, &token) != 0, "the reader refuses 1 MiB and a byte");
	wb_idb_key_reader_release(&reader);

	/* A unit of the three-byte form that is not canonical for its lead byte. */
	check(wb_idb_key_measure(bad_unit, sizeof(bad_unit), 0, &used) == EINVAL, "a lead byte past the three-byte one");
	check(wb_idb_key_measure(date_minus_zero, sizeof(date_minus_zero), 1, &used) == EINVAL, "no date of -0 in original bytes");
	wb_idb_key_reader_init(&reader, date_minus_zero, sizeof(date_minus_zero), 1);
	check(wb_idb_key_reader_next(&reader, &token) == EINVAL, "the reader has no date of -0");
	wb_idb_key_reader_release(&reader);

	/* A buffer in a value: a key at 1 MiB, none past it. */
	wb_buffer_init(&buf);
	wb_idb_key_list_init(&keys);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_BYTES;
	item.bytes = zeros;
	for (i = 1048574U; i <= 1048575U; i++) {
		item.length = i;
		wb_buffer_clear(&buf);
		(void)put_begin(&buf);
		(void)put_ascii(&buf, "X");
		(void)put_item(&buf, &item);
		st = -1;
		err = eval_path_ascii(&buf, "", 0, NULL, &keys, &st);
		if (i == 1048574U)
			check(err == 0 && st == WB_IDB_KEY_FOUND, "a buffer whose key is 1 MiB");
		else
			check(err == 0 && st == WB_IDB_KEY_INVALID, "a buffer whose key would pass 1 MiB");
	}

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&buf);
}

/*
 * A value holds 4,194,304 items and no more, and is at most 1 GiB.  The byte
 * ceiling is only tried from the refusing side, with a length that no memory
 * stands behind.
 */
static void
test_value_ceilings(void)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_value val;
	struct wb_idb_value_reader reader;
	struct wb_idb_item item;
	struct wb_buffer buf;
	struct wb_buffer full;
	unsigned char one[1] = { 0x01U };
	uint16_t units[2] = { 'a', 'b' };
	size_t puts;
	size_t length;
	size_t i;
	int err;

	/* The writer takes 4,194,304 items and writes nothing for the next. */
	wb_buffer_init(&buf);
	err = wb_idb_value_begin(&writer, &buf);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_UNDEFINED;
	puts = 0;
	while (err == 0 && puts <= 4194304U) {
		err = wb_idb_value_put(&writer, &item);
		if (err == 0)
			puts++;
	}

	check(err == E2BIG && puts == 4194304U && buf.length == 4194305U, "the writer stops at 4,194,304 items");
	wb_buffer_release(&buf);

	/* A value of exactly 4,194,304 items ('a', its count and the elements) opens; one more does not. */
	for (i = 4194302U; i <= 4194303U; i++) {
		wb_buffer_init(&buf);
		(void)put_begin(&buf);
		(void)put_ascii(&buf, "a");
		(void)put_number(&buf, (double)i);
		for (length = 0; length < i; length++)
			(void)wb_buffer_append_byte(&buf, 'u');
		err = wb_idb_value_open(buf.data, buf.length, &val);
		if (i == 4194302U)
			check(err == 0, "a value of 4,194,304 items opens");
		else
			check(err == E2BIG, "a value of 4,194,305 items does not open");
		wb_idb_value_close(&val);
		wb_buffer_release(&buf);
	}

	/* A length past 1 GiB is refused before it is read. */
	check(wb_idb_value_reader_init(&reader, one, 1073741825U) == E2BIG, "a value past 1 GiB is refused");
	full.data = NULL;
	full.length = 1073741824U;
	full.capacity = 0;
	check(wb_idb_value_begin(&writer, &full) == E2BIG, "no value begins in a full buffer");
	writer.out = &full;
	writer.items = 0;
	check(wb_idb_value_put(&writer, &item) == E2BIG, "no item goes past 1 GiB");
	item.type = WB_IDB_ITEM_NUMBER;
	item.number = 1.0;
	check(wb_idb_value_put(&writer, &item) == E2BIG, "no small number goes past 1 GiB");
	full.length = 1073741824U - 3U;
	item.number = 0.5;
	check(wb_idb_value_put(&writer, &item) == E2BIG, "no number goes past 1 GiB");
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = 2U;
	check(wb_idb_value_put(&writer, &item) == E2BIG && full.data == NULL, "no string goes past 1 GiB");
}

/* The edges and refusals no other test reaches. */
static void
test_table(void)
{
	test_value_rows();
	test_bigint_edge();
	test_reader_rows();
	test_view_keys();
	test_key_rows();
	test_distinct_elements();
	test_multi_entry_repeats();
	test_injected_minus_zero();
	test_key_size_edge();
	test_value_ceilings();
}

#endif /* !INDEXED_TEST_ALLOC_HOOK */

#ifndef INDEXED_TEST_ALLOC_HOOK

/*
 * Builds containers one inside the other, n of them, round 'u'.  The kinds:
 * 'a' Arrays, 'o' objects, 'M' Maps, 'T' Sets, 'C' Errors' causes, 'p' named
 * Arrays through a property and 'e' named Arrays through an element.
 */
static int
build_nest(
	struct wb_buffer *buf,
	char kind,
	size_t n)
{
	char letter[2];
	size_t i;
	int err;

	letter[0] = kind == 'p' || kind == 'e' ? 'A' : kind;
	letter[1] = '\0';
	wb_buffer_clear(buf);
	err = put_begin(buf);
	for (i = 0; err == 0 && i < n; i++) {
		err = put_ascii(buf, letter);
		if (err != 0)
			break;
		if (kind == 'C') {
			err = put_ascii(buf, "Error");
			if (err == 0)
				err = put_ascii(buf, "m");
			continue;
		}

		if (kind == 'p') {
			err = put_number(buf, 0.0);
			if (err == 0)
				err = put_number(buf, 1.0);
			if (err == 0)
				err = put_ascii(buf, "k");
			continue;
		}

		err = put_number(buf, 1.0);
		if (err == 0 && kind == 'o')
			err = put_ascii(buf, "k");
		if (err == 0 && kind == 'M')
			err = put_ascii(buf, "u");
	}

	if (err == 0)
		err = put_ascii(buf, "u");
	for (i = 0; err == 0 && kind == 'e' && i < n; i++) {
		err = put_number(buf, 1.0);
		if (err == 0)
			err = put_ascii(buf, "k");
		if (err == 0)
			err = put_ascii(buf, "u");
	}

	return err;
}

/* A value nests as deep as the ceiling and no deeper, whatever holds what. */
static void
test_depth_ceiling(void)
{
	static const char kinds[] = "aoMTCpe";
	struct wb_buffer buf;
	struct wb_idb_value val;
	char what[96];
	size_t i;
	size_t n;
	size_t k;
	int err;

	wb_buffer_init(&buf);
	for (k = 0; kinds[k] != '\0'; k++) {
		for (n = WB_IDB_VALUE_DEPTH_MAX; n <= WB_IDB_VALUE_DEPTH_MAX + 1U; n++) {
			err = build_nest(&buf, kinds[k], n);
			if (err == 0)
				err = wb_idb_value_open(buf.data, buf.length, &val);
			if (err == 0)
				wb_idb_value_close(&val);
			snprintf(what, sizeof(what), "%zu containers of kind %c", n, kinds[k]);
			check(err == (n <= WB_IDB_VALUE_DEPTH_MAX ? 0 : E2BIG), what);
		}
	}

	/* A FileList counts as a container of its Files. */
	for (i = 0; i < 2U; i++) {
		err = build_nest(&buf, 'a', WB_IDB_VALUE_DEPTH_MAX - 1U + i);
		if (err == 0) {
			buf.length--;
			err = put_ascii(&buf, "Y");
		}

		if (err == 0)
			err = put_number(&buf, 1.0);
		if (err == 0)
			err = build_later_file(&buf);
		if (err == 0)
			err = wb_idb_value_open(buf.data, buf.length, &val);
		if (err == 0)
			wb_idb_value_close(&val);
		check(err == (i == 0U ? 0 : E2BIG), "a FileList at the depth ceiling");
	}

	wb_buffer_release(&buf);
}
#endif

/* Suite 8: a value of 1,000,000 nested arrays (no stack overflow) and exhaustive N-th OOM checks. */
static void
test_depth_and_oom(
	const struct wb_buffer *golden)
{
	struct wb_idb_value val;
	struct wb_idb_key_list keys;
	struct wb_idb_path_string pstr;
	struct wb_idb_key_path kpath;
	unsigned char *deep;
	size_t deep_len;
	size_t i;
	int st;
	int err;

	/* Builds depth 1,000,000 nested array: 0x01 + ('a', 1) * 1,000,000 + 'u'. */
	deep_len = 1U + 1000000U * 2U + 1U;
	deep = (unsigned char *)malloc(deep_len);
	check(deep != NULL, "alloc depth 1,000,000 buffer");
	if (deep != NULL) {
		deep[0] = WB_IDB_VALUE_VERSION;
		for (i = 0; i < 1000000U; i++) {
			deep[1U + i * 2U] = 'a';
			deep[1U + i * 2U + 1U] = 0x81U;
		}
		deep[deep_len - 1U] = 'u';
		err = wb_idb_value_open(deep, deep_len, &val);
		check(err == E2BIG, "depth 1,000,000 is refused without stack overflow");
		if (err == 0)
			wb_idb_value_close(&val);

		/* The deepest value that opens is no key. */
		deep[1U + (size_t)WB_IDB_VALUE_DEPTH_MAX * 2U] = 'u';
		err = wb_idb_value_open(deep, 2U + (size_t)WB_IDB_VALUE_DEPTH_MAX * 2U, &val);
		check(err == 0 && val.object_count == WB_IDB_VALUE_DEPTH_MAX, "the deepest value opens");
		if (err == 0) {
			wb_idb_key_list_init(&keys);
			pstr.units = NULL;
			pstr.length = 0U;
			kpath.items = &pstr;
			kpath.count = 1U;
			kpath.is_sequence = 0;
			kpath.multi_entry = 0;
			check(wb_idb_value_keys(&val, &kpath, NULL, &keys, &st) == 0 && st == WB_IDB_KEY_INVALID,
			      "the deepest value->key cleanly returns INVALID");
			wb_idb_key_list_release(&keys);
			wb_idb_value_close(&val);
		}
		free(deep);
	}

#ifdef INDEXED_TEST_ALLOC_HOOK
	/* Exhaustive N-th allocation failure tests on golden sample, key writer/reader, and keys. */
	{
		size_t n;
		size_t base_cnt;
		size_t base_bytes;
		unsigned oom_leaks;
		unsigned oom_wrong_err;
		struct wb_buffer out_buf;
		struct wb_idb_key_writer kw;
		struct wb_idb_key_reader kr;
		struct wb_idb_key_token kt;
		uint16_t s_units[8] = { 'a', 'b', 0x3042U, 0xd800U, 'x', 'y', 'z', '!' };
		unsigned char b_bytes[4] = { 0x00U, 0x7fU, 0x80U, 0xffU };
		struct wb_idb_path_string ps_ar[2];
		uint16_t u_ar[2] = { 'a', 'r' };
		uint16_t u_s1[2] = { 's', '1' };
		uint16_t u_d0[2] = { 'd', '0' };

		oom_leaks = 0;
		oom_wrong_err = 0;

		/* 1. wb_idb_value_open on golden sample for every N = 1, 2, ... */
		for (n = 1U; ; n++) {
			base_cnt = alloc_live_count;
			base_bytes = alloc_live_bytes;
			alloc_reset(n);
			err = wb_idb_value_open(golden->data, golden->length, &val);
			alloc_pause();
			if (err == 0) {
				wb_idb_value_close(&val);
				if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
					oom_leaks++;
				break;
			}
			if (err != ENOMEM)
				oom_wrong_err++;
			if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
				oom_leaks++;
		}
		check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
		      "OOM injection on wb_idb_value_open (all N): ENOMEM and 0 leaks");

		/* 2. build_golden_sample (wb_idb_value_begin + _put) for every N. */
		for (n = 1U; ; n++) {
			base_cnt = alloc_live_count;
			base_bytes = alloc_live_bytes;
			wb_buffer_init(&out_buf);
			alloc_reset(n);
			err = build_golden_sample(&out_buf);
			alloc_pause();
			wb_buffer_release(&out_buf);
			if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
				oom_leaks++;
			if (err == 0)
				break;
			if (err != ENOMEM)
				oom_wrong_err++;
		}
		check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
		      "OOM injection on wb_idb_value_put (all N): ENOMEM and 0 leaks");

		/* 3. wb_idb_value_keys (compound & multiEntry) on opened golden sample for every N. */
		check(wb_idb_value_open(golden->data, golden->length, &val) == 0, "open golden for OOM keys");
		ps_ar[0].units = u_d0;
		ps_ar[0].length = 2U;
		ps_ar[1].units = u_s1;
		ps_ar[1].length = 2U;
		kpath.items = ps_ar;
		kpath.count = 2U;
		kpath.is_sequence = 1;
		kpath.multi_entry = 0;
		for (n = 1U; ; n++) {
			base_cnt = alloc_live_count;
			base_bytes = alloc_live_bytes;
			wb_idb_key_list_init(&keys);
			alloc_reset(n);
			err = wb_idb_value_keys(&val, &kpath, NULL, &keys, &st);
			alloc_pause();
			wb_idb_key_list_release(&keys);
			if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
				oom_leaks++;
			if (err == 0)
				break;
			if (err != ENOMEM)
				oom_wrong_err++;
		}
		check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
		      "OOM injection on wb_idb_value_keys compound (all N): ENOMEM and 0 leaks");

		/* A named array, whose names are checked against each other, opened and read for every N. */
		{
			static const uint16_t id[2] = { 'i', 'd' };

			wb_buffer_init(&out_buf);
			check(build_named_array_sample(&out_buf) == 0, "build a named array for OOM");
			ps_ar[0].units = id;
			ps_ar[0].length = 2U;
			kpath.items = ps_ar;
			kpath.count = 1U;
			kpath.is_sequence = 0;
			kpath.multi_entry = 0;
			wb_idb_value_close(&val);
			for (n = 1U; ; n++) {
				base_cnt = alloc_live_count;
				base_bytes = alloc_live_bytes;
				wb_idb_key_list_init(&keys);
				alloc_reset(n);
				err = wb_idb_value_open(out_buf.data, out_buf.length, &val);
				if (err == 0) {
					err = wb_idb_value_keys(&val, &kpath, NULL, &keys, &st);
					wb_idb_value_close(&val);
				}

				alloc_pause();
				wb_idb_key_list_release(&keys);
				if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
					oom_leaks++;
				if (err == 0)
					break;
				if (err != ENOMEM)
					oom_wrong_err++;
			}

			check(n > 3U && oom_wrong_err == 0 && oom_leaks == 0,
			      "OOM injection on a named array (all N): ENOMEM and 0 leaks");
			wb_buffer_release(&out_buf);
			check(wb_idb_value_open(golden->data, golden->length, &val) == 0, "open golden again");
		}

		/* Also exercise multiEntry OOM on a fresh multi-element array. */
		wb_buffer_init(&out_buf);
		(void)put_begin(&out_buf);
		(void)put_ascii(&out_buf, "a");
		(void)put_number(&out_buf, 4.0);
		(void)put_ascii(&out_buf, "d");
		(void)put_number(&out_buf, 3.0);
		(void)put_ascii(&out_buf, "s");
		(void)put_ascii(&out_buf, "hello");
		(void)put_ascii(&out_buf, "d");
		(void)put_number(&out_buf, 1.0);
		(void)put_ascii(&out_buf, "d");
		(void)put_number(&out_buf, 3.0);
		wb_idb_value_close(&val);
		check(wb_idb_value_open(out_buf.data, out_buf.length, &val) == 0, "open array for OOM multiEntry");
		ps_ar[0].units = u_ar;
		ps_ar[0].length = 0U;
		kpath.items = ps_ar;
		kpath.count = 1U;
		kpath.is_sequence = 0;
		kpath.multi_entry = 1;
		for (n = 1U; ; n++) {
			base_cnt = alloc_live_count;
			base_bytes = alloc_live_bytes;
			wb_idb_key_list_init(&keys);
			alloc_reset(n);
			err = wb_idb_value_keys(&val, &kpath, NULL, &keys, &st);
			alloc_pause();
			wb_idb_key_list_release(&keys);
			if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
				oom_leaks++;
			if (err == 0)
				break;
			if (err != ENOMEM)
				oom_wrong_err++;
		}
		wb_idb_value_close(&val);
		wb_buffer_release(&out_buf);
		check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
		      "OOM injection on wb_idb_value_keys multiEntry (all N): ENOMEM and 0 leaks");

		/* The same over an injected array key holding -0, which is split from its original bytes. */
		{
			static const uint16_t id[2] = { 'i', 'd' };
			struct wb_idb_injected injected;
			struct wb_idb_key_writer source;

			wb_idb_key_writer_begin(&source);
			(void)wb_idb_key_writer_array_open(&source);
			(void)wb_idb_key_writer_number(&source, double_from_bits(UINT64_C(0x8000000000000000)));
			(void)wb_idb_key_writer_string(&source, s_units, 8U);
			(void)wb_idb_key_writer_number(&source, 1.0);
			(void)wb_idb_key_writer_array_close(&source);
			(void)wb_idb_key_writer_end(&source);
			memset(&injected, 0, sizeof(injected));
			injected.path = id;
			injected.path_length = 2U;
			injected.key = source.key.data;
			injected.key_length = source.key.length;
			injected.original = source.original.data;
			injected.original_length = source.original.length;
			wb_buffer_init(&out_buf);
			(void)put_begin(&out_buf);
			(void)put_ascii(&out_buf, "o");
			(void)put_number(&out_buf, 0.0);
			check(wb_idb_value_open(out_buf.data, out_buf.length, &val) == 0, "open object for OOM injected keys");
			ps_ar[0].units = id;
			ps_ar[0].length = 2U;
			kpath.items = ps_ar;
			kpath.count = 1U;
			kpath.is_sequence = 0;
			kpath.multi_entry = 1;
			for (n = 1U; ; n++) {
				base_cnt = alloc_live_count;
				base_bytes = alloc_live_bytes;
				wb_idb_key_list_init(&keys);
				st = -1;
				alloc_reset(n);
				err = wb_idb_value_keys(&val, &kpath, &injected, &keys, &st);
				alloc_pause();
				if (err == 0)
					check(st == WB_IDB_KEY_FOUND && keys.count == 3U, "injected multiEntry keys once memory holds");
				wb_idb_key_list_release(&keys);
				if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
					oom_leaks++;
				if (err == 0)
					break;
				if (err != ENOMEM)
					oom_wrong_err++;
			}

			wb_idb_value_close(&val);
			wb_buffer_release(&out_buf);
			wb_idb_key_writer_release(&source);
			check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
			      "OOM injection on injected multiEntry (all N): ENOMEM and 0 leaks");
		}

		/* 4. wb_idb_key_writer (with -0 shadow buffer) + reader for every N. */
		for (n = 1U; ; n++) {
			base_cnt = alloc_live_count;
			base_bytes = alloc_live_bytes;
			wb_idb_key_writer_begin(&kw);
			alloc_reset(n);
			err = wb_idb_key_writer_array_open(&kw);
			if (err == 0) err = wb_idb_key_writer_string(&kw, s_units, 8U);
			if (err == 0) err = wb_idb_key_writer_number(&kw, double_from_bits(UINT64_C(0x8000000000000000)));
			if (err == 0) err = wb_idb_key_writer_binary(&kw, b_bytes, 4U);
			if (err == 0) err = wb_idb_key_writer_array_close(&kw);
			if (err == 0) err = wb_idb_key_writer_end(&kw);
			if (err == 0) {
				wb_idb_key_reader_init(&kr, kw.original.data, kw.original.length, 1);
				while (err == 0) {
					err = wb_idb_key_reader_next(&kr, &kt);
					if (err == 0 && kt.kind == WB_IDB_KEY_DONE)
						break;
				}
				wb_idb_key_reader_release(&kr);
			}
			alloc_pause();
			wb_idb_key_writer_release(&kw);
			if (alloc_live_count != base_cnt || alloc_live_bytes != base_bytes)
				oom_leaks++;
			if (err == 0)
				break;
			if (err != ENOMEM)
				oom_wrong_err++;
		}
		check(n > 1U && oom_wrong_err == 0 && oom_leaks == 0,
		      "OOM injection on key writer (-0) and reader (all N): ENOMEM and 0 leaks");
	}
#else
	(void)golden;
#endif
}

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * Runs multiEntry over a value and checks that everything it asked the
 * allocator for, taken together, stays within 64 times the value plus 64 KiB.
 */
static void
check_multi_cost(
	const struct wb_buffer *buf,
	size_t want_keys,
	const char *what)
{
	struct wb_idb_value val;
	struct wb_idb_key_list keys;
	struct wb_idb_path_string path;
	struct wb_idb_key_path kpath;
	size_t cap;
	size_t total;
	int st;
	int err;

	/* Evaluates the root with multiEntry while the allocator counts. */
	path.units = NULL;
	path.length = 0;
	kpath.items = &path;
	kpath.count = 1U;
	kpath.is_sequence = 0;
	kpath.multi_entry = 1;
	err = wb_idb_value_open(buf->data, buf->length, &val);
	check(err == 0, what);
	if (err != 0)
		return;
	wb_idb_key_list_init(&keys);
	alloc_reset(0U);
	err = wb_idb_value_keys(&val, &kpath, NULL, &keys, &st);
	total = alloc_total_bytes;
	alloc_pause();
	cap = buf->length * 64U + 65536U;
	printf("info: %s: input=%zu, allocated=%zu, cap=%zu\n", what, buf->length, total, cap);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == want_keys, what);
	check(total <= cap, what);
	wb_idb_key_list_release(&keys);
	wb_idb_value_close(&val);
}

/*
 * One object referred to many times must be converted once: a buffer whose
 * key is large, and an array that fails to be a key only at its end.
 */
static void
test_multi_entry_cost(void)
{
	static unsigned char body[500000];
	struct wb_buffer buf;
	struct wb_idb_item item;
	size_t i;

	/* [buffer, the same buffer 4,000 times]: one key. */
	memset(body, 0, sizeof(body));
	wb_buffer_init(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 4001.0);
	(void)put_ascii(&buf, "X");
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_BYTES;
	item.bytes = body;
	item.length = sizeof(body);
	(void)put_item(&buf, &item);
	for (i = 0; i < 4000U; i++) {
		(void)put_ascii(&buf, "r");
		(void)put_number(&buf, 1.0);
	}

	check_multi_cost(&buf, 1U, "multiEntry over 4,000 references to one buffer");

	/* [array of 10,000 numbers and an object, the same array 4,000 times]: no key. */
	wb_buffer_clear(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 4001.0);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 10001.0);
	for (i = 0; i < 10000U; i++) {
		(void)put_ascii(&buf, "d");
		(void)put_number(&buf, 1.0);
	}

	(void)put_ascii(&buf, "o");
	(void)put_number(&buf, 0.0);
	for (i = 0; i < 4000U; i++) {
		(void)put_ascii(&buf, "r");
		(void)put_number(&buf, 1.0);
	}

	check_multi_cost(&buf, 0U, "multiEntry over 4,000 references to an array that is no key");
	wb_buffer_release(&buf);
}

/*
 * One large buffer inside each of 1,000 separate arrays makes 1,000 equal keys.
 * What is held at any one time must stay near what the one distinct key needs:
 * within 64 times the value plus 64 KiB.
 */
static void
test_multi_entry_held(void)
{
	static unsigned char body[500000];
	struct wb_buffer buf;
	struct wb_idb_value val;
	struct wb_idb_key_list keys;
	struct wb_idb_path_string path;
	struct wb_idb_key_path kpath;
	size_t before;
	size_t peak;
	size_t total;
	size_t cap;
	size_t i;
	int st;
	int err;

	/* [[buffer], [the same buffer] 999 times]. */
	memset(body, 0, sizeof(body));
	wb_buffer_init(&buf);
	(void)put_begin(&buf);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1000.0);
	(void)put_ascii(&buf, "a");
	(void)put_number(&buf, 1.0);
	(void)put_ascii(&buf, "X");
	(void)put_bytes(&buf, body, sizeof(body));
	for (i = 1; i < 1000U; i++) {
		(void)put_ascii(&buf, "a");
		(void)put_number(&buf, 1.0);
		(void)put_ascii(&buf, "r");
		(void)put_number(&buf, 2.0);
	}

	/* Evaluates the root with multiEntry while the allocator counts. */
	path.units = NULL;
	path.length = 0;
	kpath.items = &path;
	kpath.count = 1U;
	kpath.is_sequence = 0;
	kpath.multi_entry = 1;
	err = wb_idb_value_open(buf.data, buf.length, &val);
	check(err == 0, "open 1,000 wrappers of one buffer");
	if (err != 0) {
		wb_buffer_release(&buf);
		return;
	}

	wb_idb_key_list_init(&keys);
	before = alloc_live_bytes;
	alloc_reset(0U);
	err = wb_idb_value_keys(&val, &kpath, NULL, &keys, &st);
	peak = alloc_peak_bytes - before;
	total = alloc_total_bytes;
	alloc_pause();
	cap = buf.length * 64U + 65536U;
	printf("info: 1,000 wrappers of one buffer: input=%zu, held at most=%zu, cap=%zu, allocated in all=%zu\n",
	       buf.length, peak, cap, total);
	check(err == 0 && st == WB_IDB_KEY_FOUND && keys.count == 1U, "1,000 wrappers of one buffer give one key");
	check(peak <= cap, "1,000 wrappers of one buffer hold within the cap");
	wb_idb_key_list_release(&keys);
	wb_idb_value_close(&val);
	wb_buffer_release(&buf);
}
#endif

int
main(
	int argc,
	char **argv)
{
	struct wb_buffer golden;
	const char *hex_path;
	const char *flip_dump_path;
	const char *keys_path;

	/* Reads the value sample path, the optional passing-flips output path and the key sample path. */
	hex_path = argc > 1 ? argv[1] : "tests/data/browser-indexed-value-1.hex";
	flip_dump_path = argc > 2 ? argv[2] : NULL;
	keys_path = argc > 3 ? argv[3] : "tests/data/browser-indexed-key-1.hex";
	(void)flip_dump_path;
	(void)keys_path;
	wb_buffer_init(&golden);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_value_sample(hex_path, &golden);
	test_kinds_sample(hex_path);
	test_item_sample(hex_path);
	test_corrupted_and_fuzz(&golden, NULL, "wb");
	test_later_sample(hex_path);
	test_named_array_sample(hex_path);
	test_corrupted_later(hex_path, NULL);
	test_grammar_fuzz();
	test_depth_and_oom(&golden);
	test_multi_entry_cost();
	test_multi_entry_held();
#else
	test_key_order();
	test_key_roundtrip();
	test_key_separator();
	test_value_sample(hex_path, &golden);
	test_kinds_sample(hex_path);
	test_item_sample(hex_path);
	test_frozen_keys(keys_path, &golden);
	test_table();
	test_later_keys(hex_path);
	test_corrupted_and_fuzz(&golden, flip_dump_path, "wb");
	test_later_sample(hex_path);
	test_named_array_sample(hex_path);
	test_corrupted_later(hex_path, flip_dump_path);
	test_grammar_fuzz();
	test_key_paths();
	test_depth_ceiling();
	test_depth_and_oom(&golden);
#endif

	wb_buffer_release(&golden);
	printf("%u checks, %u failures\n%s\n", test_checks, test_failures, test_failures == 0U ? "PASS" : "FAIL");
	return test_failures == 0U ? 0 : 1;
}

#else /* INDEXED_TEST_REAL_ENGINE */

/* Evaluates an ASCII script snippet in page->window and settles microtasks. */
static int
run_script_ascii(
	struct page *page,
	const char *script)
{
	uint16_t *units;
	size_t len;
	size_t i;
	int err;

	/* Widens ASCII script to UTF-16 and runs it in the window. */
	len = strlen(script);
	units = (uint16_t *)malloc((len + 1U) * sizeof(uint16_t));
	if (units == NULL)
		return ENOMEM;
	for (i = 0; i < len; i++)
		units[i] = (uint16_t)(unsigned char)script[i];
	err = bind_run_script(page->window, units, len, "test");
	free(units);
	if (err == 0)
		(void)page_checkpoint(page);
	return err;
}

/* Reads a named property of window's global object. */
static int
global_get(
	struct page *page,
	const char *name,
	vm_value *out)
{
	struct vm_string *atom;

	/* Interns the ASCII property name and reads it from the global object. */
	atom = vm_atom_from_ascii(page->realm->heap, name);
	if (atom == NULL)
		return ENOMEM;
	return vm_get(page->realm, vm_value_cell(page->realm->global), vm_value_cell(atom), out);
}

/* Writes the value of a script expression and compares the bytes of the stored value. */
static void
check_real_bytes(
	struct page *page,
	const char *expression,
	const unsigned char *want,
	size_t want_length,
	const char *what)
{
	struct bind_tape tape;
	struct wb_buffer encoded;
	vm_value js_val;
	char script[1024];
	int err;

	wb_buffer_init(&encoded);
	bind_tape_init(&tape);
	snprintf(script, sizeof(script), "window.__cur = (%s);", expression);
	err = run_script_ascii(page, script);
	js_val = VM_VALUE_UNDEFINED;
	if (err == 0)
		err = global_get(page, "__cur", &js_val);
	if (err == 0)
		err = bind_remote_write(page->realm, page->window, &js_val, 1U, &tape);
	if (err == 0)
		err = bind_idb_value_write(&tape, &encoded);
	check(err == 0 && encoded.length == want_length && memcmp(encoded.data, want, want_length) == 0, what);
	bind_tape_release(&tape);
	wb_buffer_release(&encoded);
}

/* An Error is stored with one of the seven names a reader makes. */
static void
test_real_engine_error_names(
	struct page *page)
{
	/* 'E', the name as a string of one byte a unit, the message "m". */
	static const unsigned char plain[] = { 0x01, 0x45, 0x05, 0x05, 'E', 'r', 'r', 'o', 'r', 0x6d };
	static const unsigned char typed[] = { 0x01, 0x45, 0x05, 0x09, 'T', 'y', 'p', 'e', 'E', 'r', 'r', 'o', 'r', 0x6d };

	check_real_bytes(page, "(function () { var e = new Error('m'); e.name = 'Custom'; return e; })()",
			 plain, sizeof(plain), "a name of the page's own is stored as Error");
	check_real_bytes(page, "(function () { var e = new TypeError('m'); e.name = 'AggregateError'; return e; })()",
			 plain, sizeof(plain), "AggregateError is stored as Error");
	check_real_bytes(page, "(function () { var e = new Error('m'); e.name = 'TypeError'; return e; })()",
			 typed, sizeof(typed), "one of the seven names is kept");
	check_real_bytes(page, "new TypeError('m')", typed, sizeof(typed), "a TypeError is stored as one");
}

/*
 * A File's -0 time is stored as 0, a property a getter deleted is left out,
 * and a typed array outside its shrunken buffer is refused, by each way a
 * value is copied.
 */
static void
test_real_engine_changed(
	struct page *page)
{
	/* 'F', the name "n", the time 0, no type and the bytes; 'o' of the one name "a" and the number 1. */
	static const unsigned char file[] = { 0x01, 0x46, 0x6e, 0x80, 0x05, 0x00, 0x07, 0x02, 'x', 'y' };
	static const unsigned char object[] = { 0x01, 0x6f, 0x81, 0x61, 0x64, 0x81 };
	static const char setup_js[] =
		"window.__deleting = function () { return { get a() { delete this.b; return 1; }, b: 2 }; };\n"
		"window.__outside = function (at, n) {\n"
		"  var b = new ArrayBuffer(8, { maxByteLength: 8 }), v = n < 0 ? new Uint8Array(b, at) : new Uint8Array(b, at, n);\n"
		"  b.resize(4); return v;\n"
		"};\n"
		"window.__refuses = function (f) { try { f(); } catch (e) { return e.name === 'DataCloneError' && e.message.indexOf('#<Uint8Array>') >= 0; } return false; };\n";
	static const char *const conditions[] = {
		"Object.is(structuredClone(new File(['xy'], 'n', { lastModified: -0 })).lastModified, 0)",
		"Object.keys(structuredClone(__deleting())).join() === 'a'",
		"(history.replaceState(__deleting(), ''), Object.keys(history.state).join() === 'a')",
		"__refuses(function () { structuredClone(__outside(6, 2)); })",
		"__refuses(function () { structuredClone(__outside(2, 4)); })",
		"__refuses(function () { structuredClone(__outside(6, -1)); })",
		"__refuses(function () { postMessage(__outside(6, 2), '*'); })",
		"__refuses(function () { history.replaceState([__outside(2, 4)], ''); })",
		"structuredClone(__outside(2, 2)).length === 2 && structuredClone(__outside(4, -1)).length === 0",
		"structuredClone(__outside(2, -1)).length === 2"
	};
	struct bind_tape tape;
	vm_value value;
	char script[256];
	size_t i;

	check(run_script_ascii(page, setup_js) == 0, "install the changed values");
	check_real_bytes(page, "new File(['xy'], 'n', { lastModified: -0 })", file, sizeof(file), "a File's -0 time is stored as 0");
	check_real_bytes(page, "__deleting()", object, sizeof(object), "a deleted property is not stored");

	/* What the page sees of each way to copy. */
	for (i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++) {
		snprintf(script, sizeof(script), "window.__ok = false; window.__ok = %s;", conditions[i]);
		value = VM_VALUE_FALSE;
		check(run_script_ascii(page, script) == 0 && global_get(page, "__ok", &value) == 0 && value == VM_VALUE_TRUE, conditions[i]);
	}

	/* The writer of a stored value refuses the array too. */
	check(run_script_ascii(page, "window.__cur = __outside(6, 2);") == 0, "make the array outside");
	value = VM_VALUE_UNDEFINED;
	check(global_get(page, "__cur", &value) == 0, "get the array outside");
	bind_tape_init(&tape);
	check(bind_remote_write(page->realm, page->window, &value, 1U, &tape) != 0, "an array outside its buffer is not stored");
	bind_tape_release(&tape);
}

/* A stored value of the earlier form, bytes as a string, is read by neither the validator nor the reader. */
static void
test_real_engine_earlier_form(
	struct page *page)
{
	/* 'X', 'Z' with a most of 8, 'L', 'F' and 'I', each with its bytes as a string of one byte a unit. */
	static const unsigned char buffer[] = { 0x01, 0x58, 0x05, 0x02, 0x01, 0x02 };
	static const unsigned char resizable[] = { 0x01, 0x5a, 0x88, 0x05, 0x02, 0x01, 0x02 };
	static const unsigned char blob[] = { 0x01, 0x4c, 0x05, 0x00, 0x05, 0x02, 'x', 'y' };
	static const unsigned char file[] = { 0x01, 0x46, 0x6e, 0x80, 0x05, 0x00, 0x05, 0x02, 'x', 'y' };
	static const unsigned char picture[] = {
		0x01, 0x49, 0x81, 0x81, 0x05, 0x04, 's', 'r', 'g', 'b', 0x05, 0x04, 0x01, 0x02, 0x03, 0x04
	};
	static const struct {
		const unsigned char *bytes;
		size_t length;
		const char *what;
	} forms[] = {
		{ buffer, sizeof(buffer), "a buffer of a string" },
		{ resizable, sizeof(resizable), "a resizable buffer of a string" },
		{ blob, sizeof(blob), "a Blob of a string" },
		{ file, sizeof(file), "a File of a string" },
		{ picture, sizeof(picture), "an image of a string" }
	};
	struct wb_idb_value opened;
	struct bind_tape tape;
	struct vm_cell *holder;
	vm_value value;
	vm_value ports;
	char what[96];
	size_t i;
	int err;

	for (i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
		snprintf(what, sizeof(what), "the validator refuses %s", forms[i].what);
		err = wb_idb_value_open(forms[i].bytes, forms[i].length, &opened);
		check(err == EINVAL, what);
		if (err == 0)
			wb_idb_value_close(&opened);

		/* The reader is handed the items all the same, and fails on the string. */
		bind_tape_init(&tape);
		check(bind_idb_value_read(forms[i].bytes, forms[i].length, &tape) == 0, "the items of the earlier form");
		holder = NULL;
		value = VM_VALUE_UNDEFINED;
		ports = VM_VALUE_UNDEFINED;
		err = bind_remote_read(page->window, &tape, &holder, &value, &ports);
		snprintf(what, sizeof(what), "the reader refuses %s", forms[i].what);
		check(err == 0 && holder == NULL, what);
		bind_tape_release(&tape);
	}
}

/*
 * The real writer writes a value as deep as the ceiling, the validator takes
 * it and the real reader reads it; one container more is refused.
 */
static void
test_real_engine_depth(
	struct page *page)
{
	static const char setup_js[] =
		"window.__nest = function (kind, n) {\n"
		"  var v = 0, i, a;\n"
		"  for (i = 0; i < n; i++) {\n"
		"    if (kind === 'a') v = [v];\n"
		"    else if (kind === 'o') v = { a: v };\n"
		"    else if (kind === 'M') v = new Map([[0, v]]);\n"
		"    else if (kind === 'T') v = new Set([v]);\n"
		"    else if (kind === 'C') v = new Error('m', { cause: v });\n"
		"    else if (kind === 'p') { a = []; a.a = v; v = a; }\n"
		"    else { a = [v]; a.a = 0; v = a; }\n"
		"  }\n"
		"  return v;\n"
		"};\n"
		"window.__depth = function (v) {\n"
		"  var n = 0;\n"
		"  for (;;) {\n"
		"    if (Array.isArray(v)) v = v.length ? v[0] : v.a;\n"
		"    else if (v instanceof Map) v = v.get(0);\n"
		"    else if (v instanceof Set) v = v.values().next().value;\n"
		"    else if (v instanceof Error) v = v.cause;\n"
		"    else if (typeof v === 'object' && v !== null) v = v.a;\n"
		"    else return v === 0 ? n : -1;\n"
		"    n++;\n"
		"  }\n"
		"};\n";
	static const char kinds[] = "aoMTCpe";
	struct bind_tape tape;
	struct bind_tape read_back;
	struct bind_remote_source from;
	struct wb_buffer encoded;
	struct wb_idb_value opened;
	vm_value js_val;
	vm_value ok;
	char script[256];
	char what[96];
	size_t n;
	size_t k;
	int err;

	wb_buffer_init(&encoded);
	memset(&from, 0, sizeof(from));
	from.kind = BIND_REMOTE_NOBODY;
	check(run_script_ascii(page, setup_js) == 0, "install the nested values");
	for (k = 0; kinds[k] != '\0'; k++) {
		for (n = WB_IDB_VALUE_DEPTH_MAX; n <= WB_IDB_VALUE_DEPTH_MAX + 1U; n++) {
			snprintf(script, sizeof(script),
				 "window.__cur = __nest('%c', %zu); window.__ok = false;"
				 "window.__check = function (v) { window.__ok = __depth(v) === %zu; };"
				 "window.onmessage = function (e) { __check(e.data); };", kinds[k], n, n);
			snprintf(what, sizeof(what), "%zu containers of kind %c made", n, kinds[k]);
			check(run_script_ascii(page, script) == 0, what);
			js_val = VM_VALUE_UNDEFINED;
			check(global_get(page, "__cur", &js_val) == 0, "read the nested value");
			bind_tape_init(&tape);
			err = bind_remote_write(page->realm, page->window, &js_val, 1U, &tape);
			snprintf(what, sizeof(what), "%zu containers of kind %c written", n, kinds[k]);
			check(err == 0, what);
			if (err == 0)
				err = bind_idb_value_write(&tape, &encoded);
			bind_tape_release(&tape);
			check(err == 0, what);
			if (err != 0)
				continue;
			err = wb_idb_value_open(encoded.data, encoded.length, &opened);
			snprintf(what, sizeof(what), "%zu containers of kind %c opened (%d)", n, kinds[k], err);
			check(err == (n <= WB_IDB_VALUE_DEPTH_MAX ? 0 : E2BIG), what);
			if (err != 0)
				continue;
			wb_idb_value_close(&opened);
			bind_tape_init(&read_back);
			err = bind_idb_value_read(encoded.data, encoded.length, &read_back);
			if (err == 0)
				err = bind_remote_deliver(page->window, &read_back, "http://127.0.0.1", "*", &from);
			(void)page_checkpoint(page);
			ok = VM_VALUE_FALSE;
			(void)global_get(page, "__ok", &ok);
			snprintf(what, sizeof(what), "%zu containers of kind %c read", n, kinds[k]);
			check(err == 0 && ok == VM_VALUE_TRUE, what);
			bind_tape_release(&read_back);
		}
	}

	check(run_script_ascii(page, "window.__cur = 0; window.onmessage = null;") == 0, "let the nested values go");
	wb_buffer_release(&encoded);
}

/*
 * An array with other properties comes out the same of structuredClone, of
 * history.state and of a stored value; and a value that fails part way leaves
 * no half-made copy behind.
 */
static void
test_real_engine_clone_paths(
	struct page *page)
{
	static const char setup_js[] =
		"window.__arrays = [\n"
		"  [function () { var a = [1, , 3]; a.id = 7; a['01'] = 'z'; a.sub = [2]; a.sub.x = 1; return a; },\n"
		"   function (v) { return v.length === 3 && !(1 in v) && v[2] === 3 && v.id === 7 && v.sub.x === 1 && Object.keys(v).join() === '0,2,id,01,sub'; }],\n"
		"  [function () { var a = []; a.x = a; return a; }, function (v) { return v.length === 0 && v.x === v; }],\n"
		"  [function () { var a = [1]; a['4294967295'] = 2; a['-0'] = 4; return a; },\n"
		"   function (v) { return v.length === 1 && v['4294967295'] === 2 && v['-0'] === 4; }],\n"
		"  [function () { var a = [1]; Object.defineProperty(a, 'h', { value: 3 }); Object.defineProperty(a, '__proto__', { value: 5, enumerable: true }); return a; },\n"
		"   function (v) { return !('h' in v) && Object.getPrototypeOf(v) === Array.prototype && Object.getOwnPropertyDescriptor(v, '__proto__').value === 5; }],\n"
		"  [function () { var a = [1]; a.x = 0; a.y = 2; Object.defineProperty(a, 'x', { enumerable: true, configurable: true, get: function () { delete a.y; return 7; } }); return a; },\n"
		"   function (v) { return v.x === 7 && Object.keys(v).join() === '0,x'; }],\n"
		"  [function () { var a = [0]; a.y = 2; Object.defineProperty(a, 0, { enumerable: true, configurable: true, get: function () { delete a.y; return 7; } }); return a; },\n"
		"   function (v) { return v[0] === 7 && Object.keys(v).join() === '0'; }],\n"
		"  [function () { var a = [0]; Object.defineProperty(a, 0, { enumerable: true, configurable: true, get: function () { a.z = 1; return 7; } }); return a; },\n"
		"   function (v) { return v[0] === 7 && Object.keys(v).join() === '0'; }],\n"
		"  [function () { return 'ab12'.match(/(\\d)(\\d)/); },\n"
		"   function (v) { return v.length === 3 && v[0] === '12' && v.index === 2 && v.input === 'ab12' && Object.keys(v).join() === '0,1,2,index,input,groups'; }]\n"
		"];\n"
		"window.__copies = function () {\n"
		"  return __arrays.every(function (c) {\n"
		"    if (!c[1](structuredClone(c[0]()))) return false;\n"
		"    history.pushState(c[0](), '');\n"
		"    return c[1](history.state);\n"
		"  });\n"
		"};\n"
		"window.__broken = [\n"
		"  [function () { var a = [1, {}]; a.id = 7; Object.defineProperty(a, 'x', { enumerable: true, get: function () { throw new RangeError('stop'); } }); return a; }, 'RangeError'],\n"
		"  [function () { var a = [1, {}]; a.id = 7; a.f = function () {}; return a; }, 'DataCloneError'],\n"
		"  [function () { var a = [1, function () {}]; a.id = 7; return a; }, 'DataCloneError']\n"
		"];\n"
		"window.__values = __broken.map(function (c) { return c[0](); });\n"
		"window.__refused = function () {\n"
		"  var leaks = 0, held;\n"
		"  history.replaceState('kept', '');\n"
		"  Object.defineProperty(Array.prototype, 'id', { configurable: true, set: function () { leaks++; } });\n"
		"  held = __broken.every(function (c, i) {\n"
		"    var copy = 'none', names = [];\n"
		"    try { copy = structuredClone(__values[i]); } catch (e) { names.push(e.name); }\n"
		"    try { history.pushState(__values[i], ''); } catch (e) { names.push(e.name); }\n"
		"    return copy === 'none' && history.state === 'kept' && names.join() === c[1] + ',' + c[1];\n"
		"  });\n"
		"  delete Array.prototype.id;\n"
		"  return held && leaks === 0;\n"
		"};\n";
	struct bind_tape tape;
	struct bind_tape read_back;
	struct bind_remote_source from;
	struct wb_buffer encoded;
	struct wb_idb_value opened;
	vm_value js_val;
	vm_value ok;
	char script[512];
	char what[96];
	size_t i;
	int err;

	wb_buffer_init(&encoded);
	memset(&from, 0, sizeof(from));
	from.kind = BIND_REMOTE_NOBODY;
	check(run_script_ascii(page, setup_js) == 0, "install the arrays of the three paths");

	/* structuredClone and history.state. */
	check(run_script_ascii(page, "window.__ok = __copies();") == 0, "clone the arrays");
	ok = VM_VALUE_FALSE;
	(void)global_get(page, "__ok", &ok);
	check(ok == VM_VALUE_TRUE, "structuredClone and history.state keep an array's properties");

	/* A stored value: the writer, the bytes, the validator and the reader. */
	for (i = 0; i < 8U; i++) {
		snprintf(script, sizeof(script),
			 "window.__cur = __arrays[%zu][0](); window.__ok = false; window.__check = __arrays[%zu][1];"
			 "window.onmessage = function (e) { try { window.__ok = !!window.__check(e.data); } catch (err) {} };", i, i);
		snprintf(what, sizeof(what), "a stored value keeps array %zu", i);
		check(run_script_ascii(page, script) == 0, what);
		js_val = VM_VALUE_UNDEFINED;
		check(global_get(page, "__cur", &js_val) == 0, what);
		bind_tape_init(&tape);
		err = bind_remote_write(page->realm, page->window, &js_val, 1U, &tape);
		if (err == 0)
			err = bind_idb_value_write(&tape, &encoded);
		bind_tape_release(&tape);
		if (err == 0)
			err = wb_idb_value_open(encoded.data, encoded.length, &opened);
		check(err == 0, what);
		if (err != 0)
			continue;
		wb_idb_value_close(&opened);
		bind_tape_init(&read_back);
		err = bind_idb_value_read(encoded.data, encoded.length, &read_back);
		if (err == 0)
			err = bind_remote_deliver(page->window, &read_back, "http://127.0.0.1", "*", &from);
		(void)page_checkpoint(page);
		ok = VM_VALUE_FALSE;
		(void)global_get(page, "__ok", &ok);
		check(err == 0 && ok == VM_VALUE_TRUE, what);
		bind_tape_release(&read_back);
	}

	/* A value that fails part way: nothing is returned, kept or written. */
	check(run_script_ascii(page, "window.__ok = __refused();") == 0, "clone the broken arrays");
	ok = VM_VALUE_FALSE;
	(void)global_get(page, "__ok", &ok);
	check(ok == VM_VALUE_TRUE, "a broken array leaves no copy in structuredClone or history.state");
	for (i = 0; i < 3U; i++) {
		snprintf(script, sizeof(script), "window.__cur = __values[%zu];", i);
		snprintf(what, sizeof(what), "a broken array %zu is not written", i);
		check(run_script_ascii(page, script) == 0, what);
		js_val = VM_VALUE_UNDEFINED;
		check(global_get(page, "__cur", &js_val) == 0, what);
		bind_tape_init(&tape);
		err = bind_remote_write(page->realm, page->window, &js_val, 1U, &tape);
		check(err != 0 && tape.items.count == 0U, what);
		bind_tape_release(&tape);
	}

	wb_buffer_release(&encoded);
}

/* Suite 5: round-trips 68 real JS values through bind_remote_write -> value bytes -> bind_remote_deliver. */
static void
test_real_engine_values(
	struct page *page,
	const char *hex_path,
	const char *flip_dump_path)
{
	static const char setup_js[] =
		"window.__cases = (function () {\n"
		"  function bufOf(a) { var b = new ArrayBuffer(a.length), u = new Uint8Array(b); for (var i = 0; i < a.length; i++) u[i] = a[i]; return b; }\n"
		"  var shBuf = bufOf([5, 6, 7, 8]);\n"
		"  var cyc = { v: 1 }; cyc.self = cyc;\n"
		"  var A = { tag: 'A' }, B = { tag: 'B', a: A }; A.b = B;\n"
		"  var baPair = { b: B, a: A };\n"
		"  var ca = [1]; ca.push(ca);\n"
		"  var sa = [1]; var sharedArr = [sa, sa];\n"
		"  var cm = new Map(); cm.set(cm, 'm');\n"
		"  var cs = new Set(); cs.add(cs);\n"
		"  var sparse = [1, , 3];\n"
		"  var protoObj = JSON.parse('{\"__proto__\":{\"a\":4},\"x\":2}');\n"
		"  var dvBuf = bufOf([1, 2, 3, 4]);\n"
		"  var rsab = new ArrayBuffer(2, { maxByteLength: 8 }); new Uint8Array(rsab).set([1, 2]);\n"
		"  var selfCause = new TypeError('self'); selfCause.cause = selfCause;\n"
		"  var given = new File(['hi'], 'a', { type: 't/x', lastModified: 7 });\n"
		"  var twice = new DataTransfer(); twice.items.add(given); twice.items.add(given);\n"
		"  return [\n"
		"    ['undef', undefined, function (v) { return v === undefined; }],\n"
		"    ['null', null, function (v) { return v === null; }],\n"
		"    ['true', true, function (v) { return v === true; }],\n"
		"    ['false', false, function (v) { return v === false; }],\n"
		"    ['pzero', 0, function (v) { return Object.is(v, 0); }],\n"
		"    ['mzero', -0, function (v) { return Object.is(v, -0); }],\n"
		"    ['int42', 42, function (v) { return v === 42; }],\n"
		"    ['int127', 127, function (v) { return v === 127; }],\n"
		"    ['int128', 128, function (v) { return v === 128; }],\n"
		"    ['neg1', -1, function (v) { return v === -1; }],\n"
		"    ['pi', 3.141592653589793, function (v) { return v === 3.141592653589793; }],\n"
		"    ['nan', NaN, function (v) { return Number.isNaN(v); }],\n"
		"    ['pinf', Infinity, function (v) { return v === Infinity; }],\n"
		"    ['ninf', -Infinity, function (v) { return v === -Infinity; }],\n"
		"    ['empty_s', '', function (v) { return v === ''; }],\n"
		"    ['char_s', 'z', function (v) { return v === 'z'; }],\n"
		"    ['ascii_s', 'hello world', function (v) { return v === 'hello world'; }],\n"
		"    ['latin1_s', '\\x00\\x01\\x7f\\xff', function (v) { return v.length === 4 && v.charCodeAt(0) === 0 && v.charCodeAt(3) === 255; }],\n"
		"    ['utf16_s', '\\u3042\\u4e00\\ud83d\\ude00', function (v) { return v === '\\u3042\\u4e00\\ud83d\\ude00'; }],\n"
		"    ['surr_s', '\\ud800\\udfff', function (v) { return v.length === 2 && v.charCodeAt(0) === 0xd800 && v.charCodeAt(1) === 0xdfff; }],\n"
		"    ['bi0', 0n, function (v) { return v === 0n; }],\n"
		"    ['bip', 123456789012345678901234567890n, function (v) { return v === 123456789012345678901234567890n; }],\n"
		"    ['bin', -900719925474099312345n, function (v) { return v === -900719925474099312345n; }],\n"
		"    ['wboolt', Object(true), function (v) { return v instanceof Boolean && v.valueOf() === true; }],\n"
		"    ['wboolf', Object(false), function (v) { return v instanceof Boolean && v.valueOf() === false; }],\n"
		"    ['wnum', Object(42), function (v) { return v instanceof Number && v.valueOf() === 42; }],\n"
		"    ['wnumnan', Object(NaN), function (v) { return v instanceof Number && Number.isNaN(v.valueOf()); }],\n"
		"    ['wstr', Object('hi'), function (v) { return v instanceof String && v.valueOf() === 'hi'; }],\n"
		"    ['wbig', Object(1n), function (v) { return v instanceof BigInt && v.valueOf() === 1n; }],\n"
		"    ['wbigneg', Object(-900719925474099312345n), function (v) { return v instanceof BigInt && v.valueOf() === -900719925474099312345n; }],\n"
		"    ['date', new Date(123456), function (v) { return v instanceof Date && v.getTime() === 123456; }],\n"
		"    ['datenan', new Date(NaN), function (v) { return v instanceof Date && Number.isNaN(v.getTime()); }],\n"
		"    ['re', /ab/gi, function (v) { return v instanceof RegExp && v.source === 'ab' && v.flags === 'gi'; }],\n"
		"    ['reempty', new RegExp('', ''), function (v) { return v instanceof RegExp && v.source === '(?:)' && v.flags === ''; }],\n"
		"    ['map', new Map([['k', 7], [1, 'v']]), function (v) { return v instanceof Map && v.size === 2 && v.get('k') === 7 && v.get(1) === 'v'; }],\n"
		"    ['set', new Set([3, 4, 'x']), function (v) { return v instanceof Set && v.size === 3 && v.has(3) && v.has('x'); }],\n"
		"    ['sparse', sparse, function (v) { return Array.isArray(v) && v.length === 3 && (0 in v) && v[0] === 1 && !(1 in v) && (2 in v) && v[2] === 3; }],\n"
		"    ['empty_arr', [], function (v) { return Array.isArray(v) && v.length === 0; }],\n"
		"    ['empty_obj', {}, function (v) { return typeof v === 'object' && v !== null && Object.keys(v).length === 0; }],\n"
		"    ['proto', protoObj, function (v) { return Object.prototype.hasOwnProperty.call(v, '__proto__') && v['__proto__'].a === 4 && v.x === 2; }],\n"
		"    ['ab', bufOf([9, 8, 7, 6]), function (v) { var u = new Uint8Array(v); return v instanceof ArrayBuffer && u.length === 4 && u[0] === 9 && u[3] === 6; }],\n"
		"    ['ab0', new ArrayBuffer(0), function (v) { return v instanceof ArrayBuffer && v.byteLength === 0; }],\n"
		"    ['i8', new Int8Array([-128, 0, 127]), function (v) { return v instanceof Int8Array && v[0] === -128 && v[2] === 127; }],\n"
		"    ['u8', new Uint8Array([0, 128, 255]), function (v) { return v instanceof Uint8Array && v[1] === 128 && v[2] === 255; }],\n"
		"    ['u8c', new Uint8ClampedArray([0, 200, 255]), function (v) { return v instanceof Uint8ClampedArray && v[1] === 200; }],\n"
		"    ['i16', new Int16Array([10, -20]), function (v) { return v instanceof Int16Array && v[0] === 10 && v[1] === -20; }],\n"
		"    ['u16', new Uint16Array([0x0201, 0xffff]), function (v) { return v instanceof Uint16Array && v[0] === 0x0201 && v[1] === 0xffff; }],\n"
		"    ['i32', new Int32Array([-100000, 100000]), function (v) { return v instanceof Int32Array && v[0] === -100000 && v[1] === 100000; }],\n"
		"    ['u32', new Uint32Array([0, 0xffffffff]), function (v) { return v instanceof Uint32Array && v[1] === 0xffffffff; }],\n"
		"    ['f16', new Float16Array([1.5, -2.25]), function (v) { return v instanceof Float16Array && v[0] === 1.5 && v[1] === -2.25; }],\n"
		"    ['f32', new Float32Array([1.5, -0.25]), function (v) { return v instanceof Float32Array && v[0] === 1.5 && v[1] === -0.25; }],\n"
		"    ['f64', new Float64Array([1e100, -0]), function (v) { return v instanceof Float64Array && v[0] === 1e100 && Object.is(v[1], -0); }],\n"
		"    ['bi64', new BigInt64Array([-1n, 2n]), function (v) { return v instanceof BigInt64Array && v[0] === -1n && v[1] === 2n; }],\n"
		"    ['bu64', new BigUint64Array([0n, 18446744073709551615n]), function (v) { return v instanceof BigUint64Array && v[1] === 18446744073709551615n; }],\n"
		"    ['dv', new DataView(dvBuf, 1, 2), function (v) { return v instanceof DataView && v.byteOffset === 1 && v.byteLength === 2 && v.getUint8(0) === 2 && v.getUint8(1) === 3; }],\n"
		"    ['shared_views', { u: new Uint8Array(shBuf, 0, 2), d: new DataView(shBuf, 2, 2), i: new Int16Array(shBuf, 2, 1) }, function (v) { return v.u.buffer === v.d.buffer && v.d.buffer === v.i.buffer && v.u[0] === 5 && v.d.getUint8(1) === 8; }],\n"
		"    ['err', new Error('plain'), function (v) { return v instanceof Error && v.message === 'plain'; }],\n"
		"    ['terr', new TypeError('boom'), function (v) { return v instanceof TypeError && v.message === 'boom'; }],\n"
		"    ['rerr', new RangeError('rng'), function (v) { return v instanceof RangeError && v.message === 'rng'; }],\n"
		"    ['exc', new DOMException('bad', 'AbortError'), function (v) { return v instanceof DOMException && v.name === 'AbortError' && v.message === 'bad'; }],\n"
		"    ['blob', new Blob(['xy'], { type: 'text/plain' }), function (v) { return v instanceof Blob && !(v instanceof File) && v.size === 2 && v.type === 'text/plain'; }],\n"
		"    ['file', new File(['abc'], 'hello.txt', { type: 'text/plain', lastModified: 4321 }), function (v) { return v instanceof File && v.name === 'hello.txt' && v.type === 'text/plain' && v.lastModified === 4321 && v.size === 3; }],\n"
		"    ['img', new ImageData(new Uint8ClampedArray([10, 20, 30, 255]), 1, 1), function (v) { return v instanceof ImageData && v.width === 1 && v.height === 1 && v.colorSpace === 'srgb' && v.data[0] === 10 && v.data[3] === 255; }],\n"
		"    ['rect', new DOMRect(1, 2, 3, 4), function (v) { return v instanceof DOMRect && v.x === 1 && v.y === 2 && v.width === 3 && v.height === 4; }],\n"
		"    ['rectro', new DOMRectReadOnly(5, 6, 7, 8), function (v) { return !(v instanceof DOMRect) && v instanceof DOMRectReadOnly && v.x === 5 && v.height === 8; }],\n"
		"    ['pt', new DOMPoint(1, 2, 3, 4), function (v) { return v instanceof DOMPoint && v.x === 1 && v.w === 4; }],\n"
		"    ['ptro', new DOMPointReadOnly(5, 6, 7, 8), function (v) { return !(v instanceof DOMPoint) && v instanceof DOMPointReadOnly && v.x === 5 && v.w === 8; }],\n"
		"    ['quad', new DOMQuad({x:1,y:2},{x:3,y:4},{x:5,y:6},{x:7,y:8}), function (v) { return v instanceof DOMQuad && v.p1.x === 1 && v.p4.y === 8; }],\n"
		"    ['mx2d', new DOMMatrix([1, 2, 3, 4, 5, 6]), function (v) { return v instanceof DOMMatrix && v.is2D === true && v.a === 1 && v.f === 6; }],\n"
		"    ['mx3d', new DOMMatrixReadOnly([1,0,0,0,0,1,0,0,0,0,2,0,0,0,0,1]), function (v) { return !(v instanceof DOMMatrix) && v instanceof DOMMatrixReadOnly && v.is2D === false && v.m33 === 2; }],\n"
		"    ['cyc', cyc, function (v) { return v !== cyc && v.v === 1 && v.self === v; }],\n"
		"    ['cycle_ba', baPair, function (v) { return v.b.tag === 'B' && v.a.tag === 'A' && v.b.a === v.a && v.a.b === v.b; }],\n"
		"    ['cyc_arr', ca, function (v) { return Array.isArray(v) && v.length === 2 && v[0] === 1 && v[1] === v; }],\n"
		"    ['sh_arr', sharedArr, function (v) { return Array.isArray(v) && v.length === 2 && v[0] === v[1] && v[0][0] === 1; }],\n"
		"    ['cyc_map', cm, function (v) { return v instanceof Map && v.get(v) === 'm'; }],\n"
		"    ['cyc_set', cs, function (v) { return v instanceof Set && v.has(v); }],\n"
		"    ['rsab', rsab, function (v) { var u = new Uint8Array(v); return v instanceof ArrayBuffer && v.resizable === true && v.maxByteLength === 8 && v.byteLength === 2 && u[0] === 1 && u[1] === 2; }],\n"
		"    ['rsab0', new ArrayBuffer(0, { maxByteLength: 0 }), function (v) { return v.resizable === true && v.byteLength === 0 && v.maxByteLength === 0; }],\n"
		"    ['rsview', { u: new Uint8Array(rsab, 1, 1), b: rsab }, function (v) { return v.u.buffer === v.b && v.b.resizable === true && v.u.byteOffset === 1 && v.u.length === 1 && v.u[0] === 2; }],\n"
		"    ['ab1', bufOf([200]), function (v) { return v instanceof ArrayBuffer && v.resizable === false && v.byteLength === 1 && new Uint8Array(v)[0] === 200; }],\n"
		"    ['u8one', new Uint8Array([7]), function (v) { return v instanceof Uint8Array && v.length === 1 && v[0] === 7; }],\n"
		"    ['noblob', new Blob([]), function (v) { return v instanceof Blob && !(v instanceof File) && v.size === 0 && v.type === ''; }],\n"
		"    ['nocause', new Error('n'), function (v) { return v instanceof Error && !('cause' in v); }],\n"
		"    ['cause', new Error('why', { cause: 5 }), function (v) { return v instanceof Error && v.message === 'why' && v.cause === 5; }],\n"
		"    ['causeundef', new RangeError('u', { cause: undefined }), function (v) { return v instanceof RangeError && ('cause' in v) && v.cause === undefined; }],\n"
		"    ['causeself', selfCause, function (v) { return v instanceof TypeError && v.message === 'self' && v.cause === v; }],\n"
		"    ['causeobj', new Error('o', { cause: { a: [1] } }), function (v) { return v.cause.a[0] === 1; }],\n"
		"    ['files', twice.files, function (v) { return v instanceof FileList && v.length === 2 && v[0] === v[1] && v[0] instanceof File && v[0].name === 'a' && v[0].lastModified === 7 && v[0].size === 2; }],\n"
		"    ['nofiles', new DataTransfer().files, function (v) { return v instanceof FileList && v.length === 0; }],\n"
		"    ['datezero', new Date(-0), function (v) { return Object.is(v.getTime(), 0); }],\n"
		"    ['errname', (function () { var e = new Error('m'); e.name = 'Custom'; return e; })(), function (v) { return v.name === 'Error' && v.message === 'm'; }],\n"
		"    ['named', (function () { var a = [1, , 3]; a.id = 7; a['01'] = 'z'; a.sub = [2]; a.sub.x = 1; return a; })(), function (v) { return Array.isArray(v) && v.length === 3 && !(1 in v) && v[2] === 3 && v.id === 7 && v['01'] === 'z' && v.sub.x === 1 && Object.keys(v).join() === '0,2,id,01,sub'; }],\n"
		"    ['namedfirst', (function () { var a = []; a.x = 1; a[0] = 2; return a; })(), function (v) { return v[0] === 2 && v.x === 1 && v.length === 1; }],\n"
		"    ['nameonly', (function () { var a = []; a.x = a; return a; })(), function (v) { return Array.isArray(v) && v.length === 0 && v.x === v; }],\n"
		"    ['bignames', (function () { var a = [1]; a['4294967295'] = 2; a['-0'] = 4; return a; })(), function (v) { return v.length === 1 && v['4294967295'] === 2 && v['-0'] === 4; }],\n"
		"    ['protoname', (function () { var a = [1]; Object.defineProperty(a, '__proto__', { value: 5, enumerable: true, writable: true, configurable: true }); return a; })(), function (v) { return Object.getPrototypeOf(v) === Array.prototype && Object.getOwnPropertyDescriptor(v, '__proto__').value === 5; }],\n"
		"    ['hiddenname', (function () { var a = [1]; Object.defineProperty(a, 'h', { value: 3 }); a.v = 2; return a; })(), function (v) { return Object.keys(v).join() === '0,v' && !('h' in v); }],\n"
		"    ['getname', (function () { var a = [1]; Object.defineProperty(a, 'g', { enumerable: true, get: function () { return 9; } }); return a; })(), function (v) { return Object.getOwnPropertyDescriptor(v, 'g').value === 9; }],\n"
		"    ['dellater', (function () { var a = [1]; a.x = 0; a.y = 2; Object.defineProperty(a, 'x', { enumerable: true, configurable: true, get: function () { delete a.y; return 7; } }); return a; })(), function (v) { return Object.keys(v).join() === '0,x' && v.x === 7; }],\n"
		"    ['elemdel', (function () { var a = [0]; a.y = 2; Object.defineProperty(a, 0, { enumerable: true, configurable: true, get: function () { delete a.y; return 7; } }); return a; })(), function (v) { return Object.keys(v).join() === '0' && v[0] === 7; }],\n"
		"    ['elemadd', (function () { var a = [0]; Object.defineProperty(a, 0, { enumerable: true, configurable: true, get: function () { a.z = 1; return 7; } }); return a; })(), function (v) { return Object.keys(v).join() === '0' && v[0] === 7; }]\n"
		"  ];\n"
		"})();\n"
		"window.__ok = false;\n"
		"window.__check = null;\n"
		"window.onmessage = function (e) {\n"
		"  try { window.__ok = !!window.__check(e.data); } catch (err) { window.__ok = false; }\n"
		"};\n";
	static const char golden_check_js[] =
		"window.__ok = false;\n"
		"window.__check = function (v) {\n"
		"  return v && v.u === undefined && v.n === null && v.t === true && v.f === false &&\n"
		"    v.d0 === 42 && Object.is(v.d1, -0) && Number.isNaN(v.d2) &&\n"
		"    v.s0 === 'z' && v.s1 === 'hi' && v.s2 === '\\u3042' &&\n"
		"    v.bi === -12345678901234567890n &&\n"
		"    Array.isArray(v.ar) && v.ar.length === 3 && v.ar[0] === 1 && !(1 in v.ar) && v.ar[2] === '' &&\n"
		"    v.dt instanceof Date && v.dt.getTime() === 123456 &&\n"
		"    v.nm instanceof Number && v.nm.valueOf() === -2.5 &&\n"
		"    v.bt instanceof Boolean && v.bt.valueOf() === true &&\n"
		"    v.bf instanceof Boolean && v.bf.valueOf() === false &&\n"
		"    v.st instanceof String && v.st.valueOf() === 'ab' &&\n"
		"    v.bj instanceof BigInt && v.bj.valueOf() === 99n &&\n"
		"    v.rx instanceof RegExp && v.rx.source === 'ab' && v.rx.flags === 'gi' &&\n"
		"    v.qx instanceof DOMException && v.qx.message === 'bad' && v.qx.name === 'AbortError' &&\n"
		"    v.er instanceof TypeError && v.er.message === 'boom' &&\n"
		"    v.ab instanceof ArrayBuffer && v.ab.byteLength === 4 && new Uint8Array(v.ab)[3] === 4 &&\n"
		"    v.ta instanceof Int16Array && v.ta.buffer === v.ab && v.ta.byteOffset === 2 && v.ta.length === 1 &&\n"
		"    v.dv instanceof DataView && v.dv.byteLength === 2 && v.dv.getUint8(0) === 5 && v.dv.getUint8(1) === 6 &&\n"
		"    v.mp instanceof Map && v.mp.get('k') === 7 &&\n"
		"    v.se instanceof Set && v.se.has(v.ar) &&\n"
		"    v.gm instanceof DOMRect && v.gm.x === 1 && v.gm.height === 4 &&\n"
		"    v.bb instanceof Blob && v.bb.size === 2 && v.bb.type === 'text/plain' &&\n"
		"    v.fl instanceof File && v.fl.name === 'f.txt' && v.fl.lastModified === 4321 && v.fl.size === 3 &&\n"
		"    v.im instanceof ImageData && v.im.width === 1 && v.im.height === 1 && v.im.data[3] === 255;\n"
		"};\n";
	static const char kinds_check_js[] =
		"window.__ok = false; window.__check = function (v) {\n"
		"  var views = ['Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array',\n"
		"    'Uint32Array', 'Float16Array', 'Float32Array', 'Float64Array', 'BigInt64Array', 'BigUint64Array'];\n"
		"  var sizes = [1, 1, 1, 2, 2, 4, 4, 2, 4, 8, 8, 8], i, w, buffer = v.views[0].buffer;\n"
		"  if (buffer.byteLength !== 16 || v.views.length !== 13) return false;\n"
		"  for (i = 0; i < 12; i++) {\n"
		"    w = v.views[i];\n"
		"    if (!(w instanceof window[views[i]]) || w.buffer !== buffer || w.byteOffset !== sizes[i] || w.length !== 1) return false;\n"
		"  }\n"
		"  w = v.views[12];\n"
		"  if (!(w instanceof DataView) || w.buffer !== buffer || w.byteOffset !== 1 || w.byteLength !== 3) return false;\n"
		"  var shapes = ['DOMRect', 'DOMRectReadOnly', 'DOMPoint', 'DOMPointReadOnly', 'DOMQuad', 'DOMMatrix', 'DOMMatrixReadOnly'];\n"
		"  for (i = 0; i < 7; i++) if (Object.getPrototypeOf(v.geometries[i]) !== window[shapes[i]].prototype) return false;\n"
		"  if (v.geometries[0].height !== 3 || v.geometries[6].f !== 5 || v.geometries[5].m44 !== 15) return false;\n"
		"  var errors = ['Error', 'EvalError', 'RangeError', 'ReferenceError', 'SyntaxError', 'TypeError', 'URIError'];\n"
		"  for (i = 0; i < 7; i++)\n"
		"    if (Object.getPrototypeOf(v.errors[i]) !== window[errors[i]].prototype || v.errors[i].message !== 'm') return false;\n"
		"  var n = v.numbers;\n"
		"  if (!Object.is(n[0], -0) || !Number.isNaN(n[1]) || n[2] !== 128 || n[3] !== 127 || n[4] !== -1 ||\n"
		"      !Object.is(n[5], 0) || n[6] !== Infinity) return false;\n"
		"  var s = v.strings, codes = [31, 32, 126, 127, 255, 256];\n"
		"  if (s[0] !== 'a'.repeat(128) || s[1] !== String.fromCharCode(0x3042).repeat(128) ||\n"
		"      s[2] !== 'a' + String.fromCharCode(256)) return false;\n"
		"  for (i = 0; i < 6; i++) if (s[3 + i] !== String.fromCharCode(codes[i])) return false;\n"
		"  return v.flags[0].flags === 'dgimsuy' && v.flags[1].flags === 'v' && v.flags[0].source === 'x';\n"
		"};\n";
	static const char later_check_js[] =
		"window.__ok = false; window.__check = function (v) {\n"
		"  var z = v.z, f = v.f;\n"
		"  if (!(z instanceof ArrayBuffer) || z.resizable !== true || z.maxByteLength !== 8 || z.byteLength !== 2) return false;\n"
		"  if (new Uint8Array(z)[0] !== 1 || new Uint8Array(z)[1] !== 2) return false;\n"
		"  if (!(v.v instanceof Uint8Array) || v.v.buffer !== z || v.v.byteOffset !== 1 || v.v.length !== 1) return false;\n"
		"  if (!(v.c instanceof Error) || v.c.message !== 'why' || v.c.cause !== 5) return false;\n"
		"  if (!(v.s instanceof TypeError) || v.s.message !== 'self' || v.s.cause !== v.s) return false;\n"
		"  if (!(f instanceof FileList) || f.length !== 2 || f[0] !== f[1] || f[0].name !== 'a' || f[0].lastModified !== 7 ||\n"
		"      f[0].type !== 't/x' || f[0].size !== 2) return false;\n"
		"  if (!(v.x instanceof ArrayBuffer) || v.x.resizable !== false || v.x.byteLength !== 1 || new Uint8Array(v.x)[0] !== 9) return false;\n"
		"  return v.e instanceof ArrayBuffer && v.e.byteLength === 0;\n"
		"};\n";
	struct bind_tape src_tape;
	struct bind_tape dst_tape;
	struct bind_remote_source from;
	struct wb_buffer encoded;
	struct wb_buffer golden;
	struct wb_idb_value opened;
	vm_value val_ok;
	vm_value js_val;
	vm_value cases_arr;
	vm_value len_val;
	struct vm_cell *holder;
	vm_value read_val;
	vm_value read_ports;
	double count_d;
	size_t count;
	size_t i;
	char label[128];
	char cmd[256];
	FILE *flip_file;
	uint32_t flip_len;
	unsigned char flip_buf[1024];
	unsigned flip_total;
	unsigned flip_bad;
	int err;

	/* Installs the 76 test cases and onmessage receiver in the page window. */
	check(run_script_ascii(page, setup_js) == 0, "install 76 real-engine test cases");
	check(bind_remote_ready(page->window) == 0, "bind_remote_ready");
	wb_buffer_init(&encoded);
	memset(&from, 0, sizeof(from));
	from.kind = BIND_REMOTE_NOBODY;

	/* Reads the number of JS cases. */
	count_d = 0.0;
	check(global_get(page, "__cases", &cases_arr) == 0, "get __cases");
	check(vm_get(page->realm, cases_arr, vm_value_cell(vm_atom_from_ascii(page->realm->heap, "length")), &len_val) == 0 &&
	      vm_to_number(page->realm, len_val, &count_d) == 0, "get __cases.length");
	count = (size_t)count_d;
	check(count >= 60U, "at least 60 real-engine cases");

	/* Runs every value through write -> serialize -> open -> deserialize -> deliver -> JS check. */
	for (i = 0; i < count; i++) {
		snprintf(cmd, sizeof(cmd), "window.__ok = false; window.__cur = window.__cases[%zu][1]; window.__check = window.__cases[%zu][2];", i, i);
		err = run_script_ascii(page, cmd);
		check(err == 0, "select JS case");
		js_val = VM_VALUE_UNDEFINED;
		check(global_get(page, "__cur", &js_val) == 0, "read __cur");
		bind_tape_init(&src_tape);
		err = bind_remote_write(page->realm, page->window, &js_val, 1U, &src_tape);
		snprintf(label, sizeof(label), "real case %zu bind_remote_write", i);
		check(err == 0, label);
		if (err == 0) {
			err = bind_idb_value_write(&src_tape, &encoded);
			snprintf(label, sizeof(label), "real case %zu encode", i);
			check(err == 0, label);
		}
		bind_tape_release(&src_tape);
		if (err == 0) {
			err = wb_idb_value_open(encoded.data, encoded.length, &opened);
			snprintf(label, sizeof(label), "real case %zu wb_idb_value_open", i);
			check(err == 0, label);
			if (err == 0)
				wb_idb_value_close(&opened);
		}
		if (err == 0) {
			bind_tape_init(&dst_tape);
			err = bind_idb_value_read(encoded.data, encoded.length, &dst_tape);
			snprintf(label, sizeof(label), "real case %zu decode to tape", i);
			check(err == 0, label);
			if (err == 0) {
				err = bind_remote_deliver(page->window, &dst_tape, "http://127.0.0.1", "*", &from);
				snprintf(label, sizeof(label), "real case %zu bind_remote_deliver", i);
				check(err == 0, label);
				(void)page_checkpoint(page);
				val_ok = VM_VALUE_FALSE;
				(void)global_get(page, "__ok", &val_ok);
				snprintf(label, sizeof(label), "real case %zu JS equality check", i);
				check(val_ok == VM_VALUE_TRUE, label);
			}
			bind_tape_release(&dst_tape);
		}
	}

	/* Delivers the frozen golden sample to JS and validates all 30 fields. */
	wb_buffer_init(&golden);
	check(load_hex_file(hex_path, NULL, &golden) == 0, "load golden sample in real engine");
	check(run_script_ascii(page, golden_check_js) == 0, "install golden JS checker");
	check(wb_idb_value_open(golden.data, golden.length, &opened) == 0, "open golden in real engine");
	wb_idb_value_close(&opened);
	bind_tape_init(&dst_tape);
	err = bind_idb_value_read(golden.data, golden.length, &dst_tape);
	check(err == 0, "decode golden to tape");
	if (err == 0) {
		check(bind_remote_deliver(page->window, &dst_tape, "http://127.0.0.1", "*", &from) == 0,
		      "deliver golden sample");
		(void)page_checkpoint(page);
		val_ok = VM_VALUE_FALSE;
		(void)global_get(page, "__ok", &val_ok);
		check(val_ok == VM_VALUE_TRUE, "golden sample JS equality check (all 30 fields)");
	}
	bind_tape_release(&dst_tape);
	wb_buffer_release(&golden);

	/* Delivers the second value sample: the real reader makes every view, geometry and error of it. */
	wb_buffer_init(&golden);
	check(load_hex_file(hex_path, "value-kinds", &golden) == 0, "load the second sample in real engine");
	check(run_script_ascii(page, kinds_check_js) == 0, "install the second sample's checker");
	bind_tape_init(&dst_tape);
	err = bind_idb_value_read(golden.data, golden.length, &dst_tape);
	check(err == 0, "decode the second sample to tape");
	if (err == 0) {
		check(bind_remote_deliver(page->window, &dst_tape, "http://127.0.0.1", "*", &from) == 0,
		      "deliver the second sample");
		(void)page_checkpoint(page);
		val_ok = VM_VALUE_FALSE;
		(void)global_get(page, "__ok", &val_ok);
		check(val_ok == VM_VALUE_TRUE, "second sample JS equality check");
	}

	bind_tape_release(&dst_tape);
	wb_buffer_release(&golden);

	/* Delivers the later sample: blocks of bytes, a resizable buffer, causes and a FileList. */
	wb_buffer_init(&golden);
	check(load_hex_file(hex_path, "later-kinds", &golden) == 0, "load the later sample in real engine");
	check(run_script_ascii(page, later_check_js) == 0, "install the later sample's checker");
	bind_tape_init(&dst_tape);
	err = bind_idb_value_read(golden.data, golden.length, &dst_tape);
	check(err == 0, "decode the later sample to tape");
	if (err == 0) {
		check(bind_remote_deliver(page->window, &dst_tape, "http://127.0.0.1", "*", &from) == 0,
		      "deliver the later sample");
		(void)page_checkpoint(page);
		val_ok = VM_VALUE_FALSE;
		(void)global_get(page, "__ok", &val_ok);
		check(val_ok == VM_VALUE_TRUE, "later sample JS equality check");
	}
	bind_tape_release(&dst_tape);
	wb_buffer_release(&golden);

	/* The writer makes the named-array sample of its script, and the reader makes the array again. */
	wb_buffer_init(&golden);
	check(load_hex_file(hex_path, "array-properties", &golden) == 0, "load the named-array sample in real engine");
	check_real_bytes(page, "(function () { var a = [1, , []]; a[2].k = 'v'; a.id = 7; a.ref = a[2]; return a; })()",
			 golden.data, golden.length, "the writer makes the named-array sample");
	check(run_script_ascii(page, "window.__ok = false; window.__check = function (v) {\n"
			       "  return Array.isArray(v) && v.length === 3 && v[0] === 1 && !(1 in v) && Array.isArray(v[2]) &&\n"
			       "    v[2].k === 'v' && v.id === 7 && v.ref === v[2] && Object.keys(v).join() === '0,2,id,ref'; };") == 0,
	      "install the named-array checker");
	bind_tape_init(&dst_tape);
	err = bind_idb_value_read(golden.data, golden.length, &dst_tape);
	check(err == 0, "decode the named-array sample to tape");
	if (err == 0) {
		check(bind_remote_deliver(page->window, &dst_tape, "http://127.0.0.1", "*", &from) == 0,
		      "deliver the named-array sample");
		(void)page_checkpoint(page);
		val_ok = VM_VALUE_FALSE;
		(void)global_get(page, "__ok", &val_ok);
		check(val_ok == VM_VALUE_TRUE, "named-array sample JS equality check");
	}

	bind_tape_release(&dst_tape);
	wb_buffer_release(&golden);

	/* Verifies every 1-bit flip accepted by wb_idb_value_open is readable by bind_remote_read. */
	if (flip_dump_path != NULL && flip_dump_path[0] != '\0') {
		flip_file = fopen(flip_dump_path, "rb");
		check(flip_file != NULL, "open passing 1-bit flips file");
		flip_total = 0;
		flip_bad = 0;
		if (flip_file != NULL) {
			while (fread(&flip_len, sizeof(flip_len), 1U, flip_file) == 1U) {
				if (flip_len > sizeof(flip_buf) || fread(flip_buf, 1U, flip_len, flip_file) != flip_len) {
					flip_bad++;
					break;
				}
				flip_total++;
				bind_tape_init(&dst_tape);
				if (bind_idb_value_read(flip_buf, flip_len, &dst_tape) != 0) {
					flip_bad++;
				} else {
					holder = NULL;
					read_val = VM_VALUE_UNDEFINED;
					read_ports = VM_VALUE_UNDEFINED;
					err = bind_remote_read(page->window, &dst_tape, &holder, &read_val, &read_ports);
					if (err != 0 || holder == NULL)
						flip_bad++;
					bind_tape_release(&dst_tape);
				}
			}
			fclose(flip_file);
		}
		printf("info: real reader checked %u passing 1-bit flips, bad=%u\n", flip_total, flip_bad);
		check(flip_total > 0U && flip_bad == 0U, "all passing 1-bit flips readable by real bind_remote_read");
	}

	wb_buffer_release(&encoded);
}

/*
 * A value holding a port, an ImageBitmap or an OffscreenCanvas is refused, and
 * so are bytes cut short; neither leaves memory behind.
 */
static void
test_real_engine_refused(
	struct page *page)
{
	static const char setup_js[] =
		"window.__refused = (function () {\n"
		"  var drawn = new OffscreenCanvas(1, 1); drawn.getContext('2d');\n"
		"  var picture = drawn.transferToImageBitmap();\n"
		"  var drawn2 = new OffscreenCanvas(1, 1); drawn2.getContext('2d');\n"
		"  var canvas = new OffscreenCanvas(1, 1);\n"
		"  return [[picture, []], [{ a: drawn2.transferToImageBitmap() }, []], [canvas, [canvas]]];\n"
		"})();\n";
	static const unsigned char cut[] = { 0x01, 0x61, 0x82, 0x07, 0x02, 0x10, 0x11, 0x05, 0x05, 0x41 };
	struct bind_tape tape;
	struct bind_tape_item item;
	struct wb_buffer encoded;
	char label[64];
	struct mallinfo2 before;
	struct mallinfo2 after;
	vm_value list;
	vm_value pair;
	vm_value vals[2];
	size_t i;
	size_t j;
	int err;

	wb_buffer_init(&encoded);
	check(run_script_ascii(page, setup_js) == 0, "install the refused values");
	check(global_get(page, "__refused", &list) == 0, "get __refused");

	/* Each of them writes to a tape and not to a value. */
	for (i = 0; i < 3U; i++) {
		pair = VM_VALUE_UNDEFINED;
		check(vm_get(page->realm, list, vm_value_int32((int32_t)i), &pair) == 0, "get a refused pair");
		for (j = 0; j < 2U; j++)
			check(vm_get(page->realm, pair, vm_value_int32((int32_t)j), &vals[j]) == 0, "get a refused argument");
		bind_tape_init(&tape);
		err = bind_remote_write(page->realm, page->window, vals, 2U, &tape);
		snprintf(label, sizeof(label), "write refused value %zu to a tape (%d)", i, err);
		check(err == 0, label);
		check(bind_idb_value_write(&tape, &encoded) == EINVAL && encoded.length == 0U, "a picture or canvas is not stored");

		/* A failed write keeps nothing. */
		before = mallinfo2();
		for (j = 0; j < 4096U; j++)
			(void)bind_idb_value_write(&tape, &encoded);
		after = mallinfo2();
		check(after.uordblks < before.uordblks + 65536U, "refused writes leak nothing");
		bind_tape_release(&tape);
	}

	/* A tape that carries a port: its head counts one and names it. */
	bind_tape_init(&tape);
	memset(&item, 0, sizeof(item));
	item.type = BIND_TAPE_NUMBER;
	item.number = 1.0;
	check(wb_vector_push(&tape.items, &item) == 0, "push a head of one port");
	item.number = 7.0;
	check(wb_vector_push(&tape.items, &item) == 0, "push the port's number");
	item.type = BIND_TAPE_NULL;
	check(wb_vector_push(&tape.items, &item) == 0, "push a value beside the port");
	check(bind_idb_value_write(&tape, &encoded) == EINVAL && encoded.length == 0U, "a port is not stored");
	bind_tape_release(&tape);

	/* Bytes cut short after a block leave an empty tape, and nothing behind. */
	bind_tape_init(&tape);
	err = bind_idb_value_read(cut, sizeof(cut), &tape);
	check(err == EINVAL && tape.items.count == 0U, "cut bytes read into no tape");
	before = mallinfo2();
	for (j = 0; j < 4096U; j++)
		(void)bind_idb_value_read(cut, sizeof(cut), &tape);
	after = mallinfo2();
	check(after.uordblks < before.uordblks + 65536U, "failed reads leak nothing");
	bind_tape_release(&tape);
	wb_buffer_release(&encoded);
}

/* Verifies real JS values produced by bind_remote_write match key-path and inject results. */
static void
test_real_engine_key_paths(
	struct page *page)
{
	static const struct {
		const char *expr;
		const char *path;
		int multi;
		int want_status;
		size_t want_count;
	} path_cases[] = {
		{ "'abc'", "length", 0, WB_IDB_KEY_FOUND, 1U },
		{ "[1, 2]", "length", 0, WB_IDB_KEY_FOUND, 1U },
		{ "({a: 'xy'})", "a.length", 0, WB_IDB_KEY_FOUND, 1U },
		{ "({a: 'xy'})", "a.length.b", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "new String('abcd')", "length", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Error('m')", "message", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Error('m')", "name", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "/a/", "lastIndex", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Blob(['abc'], {type: 't/x'})", "size", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Blob(['abc'], {type: 't/x'})", "type", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new File(['a'], 'fn', {lastModified: 5})", "name", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new File(['a'], 'fn', {lastModified: 5})", "lastModified", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Map([[1, 2]])", "size", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "new Uint8Array(3)", "byteLength", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "(function(){var o={a:1};return {x:o,y:o};})()", "y.a", 0, WB_IDB_KEY_FOUND, 1U },
		{ "7", "", 0, WB_IDB_KEY_FOUND, 1U },
		{ "JSON.parse('{\"__proto__\":{\"a\":4}}')", "__proto__.a", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new DOMRect(1,2,3,4)", "width", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "new ImageData(1,1)", "data", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "[10, 20, null, 30, 20]", "", 1, WB_IDB_KEY_FOUND, 3U },
		{ "[[1], [1], {a:1}, 'a']", "", 1, WB_IDB_KEY_FOUND, 2U },
		{ "(function(){var h=[1];h[2]=3;return h;})()", "", 1, WB_IDB_KEY_INVALID, 0U },
		{ "5", "", 1, WB_IDB_KEY_FOUND, 1U },
		{ "[]", "", 1, WB_IDB_KEY_FOUND, 0U },
		{ "({a: []})", "a", 0, WB_IDB_KEY_FOUND, 1U },
		{ "(function(){var h=[1];h[2]=3;return {a:h};})()", "a", 0, WB_IDB_KEY_INVALID, 0U },
		{ "({a: -0})", "a", 0, WB_IDB_KEY_FOUND, 1U },
		{ "({a: undefined})", "a", 0, WB_IDB_KEY_INVALID, 0U },
		{ "new Error('m', {cause: 5})", "cause", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Error('m', {cause: {id: 3}})", "cause.id", 0, WB_IDB_KEY_FOUND, 1U },
		{ "new Error('m')", "cause", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "new Error('m', {cause: undefined})", "cause", 0, WB_IDB_KEY_INVALID, 0U },
		{ "new Error('m', {cause: {}})", "cause", 0, WB_IDB_KEY_INVALID, 0U },
		{ "new DataTransfer().files", "length", 0, WB_IDB_KEY_ABSENT, 0U },
		{ "(function(){var a=[1];a.id=7;return a;})()", "id", 0, WB_IDB_KEY_FOUND, 1U },
		{ "(function(){var a=[1];a.id=7;return a;})()", "length", 0, WB_IDB_KEY_FOUND, 1U },
		{ "(function(){var a=[1];a.id=7;return a;})()", "", 0, WB_IDB_KEY_FOUND, 1U },
		{ "(function(){var a=[1,2];a.id=7;return {a:a};})()", "a", 1, WB_IDB_KEY_FOUND, 2U }
	};
	static const struct {
		const char *expr;
		const char *path;
		int want_injectable;
	} inject_cases[] = {
		{ "({})", "a", 1 },
		{ "({})", "a.b", 1 },
		{ "({a: 1})", "a.b", 0 },
		{ "({a: 's'})", "a.b", 0 },
		{ "({a: new Date()})", "a.b", 1 },
		{ "({a: [1]})", "a.b", 1 },
		{ "new Date()", "a", 1 },
		{ "new Blob([])", "a", 1 },
		{ "[1]", "length", 1 },
		{ "({a: []})", "a.length", 1 },
		{ "({})", "length", 1 },
		{ "new Map()", "a", 1 },
		{ "[1]", "a", 1 },
		{ "({a: null})", "a.b", 0 },
		{ "new Blob([])", "size", 1 },
		{ "new Error('m', {cause: {x: 1}})", "cause.id", 1 },
		{ "new Error('m', {cause: 5})", "cause.id", 0 },
		{ "new Error('m')", "cause.id", 1 },
		{ "new DataTransfer().files", "length", 1 },
		{ "[1]", "id", 1 },
		{ "(function(){var a=[1];a.a=[2];return a;})()", "a.id", 1 },
		{ "(function(){var a=[1];a.a=5;return a;})()", "a.id", 0 }
	};
	struct bind_tape tape;
	struct wb_buffer encoded;
	struct wb_idb_value opened;
	struct wb_idb_key_list keys;
	struct wb_idb_path_string pstr;
	struct wb_idb_key_path kpath;
	uint16_t units[64];
	vm_value js_val;
	char script[256];
	char label[128];
	size_t i;
	size_t j;
	size_t plen;
	int st;
	int inj_ok;

	wb_buffer_init(&encoded);
	wb_idb_key_list_init(&keys);

	/* Verifies all real-JS key path cases. */
	for (i = 0; i < sizeof(path_cases) / sizeof(path_cases[0]); i++) {
		snprintf(script, sizeof(script), "window.__cur = (%s);", path_cases[i].expr);
		check(run_script_ascii(page, script) == 0, "eval JS path case");
		js_val = VM_VALUE_UNDEFINED;
		check(global_get(page, "__cur", &js_val) == 0, "get JS path value");
		bind_tape_init(&tape);
		check(bind_remote_write(page->realm, page->window, &js_val, 1U, &tape) == 0, "write JS path tape");
		check(bind_idb_value_write(&tape, &encoded) == 0, "encode JS path tape");
		bind_tape_release(&tape);
		check(wb_idb_value_open(encoded.data, encoded.length, &opened) == 0, "open JS path value");
		plen = strlen(path_cases[i].path);
		for (j = 0; j < plen; j++)
			units[j] = (uint16_t)(unsigned char)path_cases[i].path[j];
		pstr.units = units;
		pstr.length = plen;
		kpath.items = &pstr;
		kpath.count = 1U;
		kpath.is_sequence = 0;
		kpath.multi_entry = path_cases[i].multi;
		snprintf(label, sizeof(label), "real JS path case %zu (%s)", i, path_cases[i].path);
		check(wb_idb_value_keys(&opened, &kpath, NULL, &keys, &st) == 0 &&
		      st == path_cases[i].want_status && keys.count == path_cases[i].want_count,
		      label);
		wb_idb_value_close(&opened);
	}

	/* Verifies all real-JS injectability cases. */
	for (i = 0; i < sizeof(inject_cases) / sizeof(inject_cases[0]); i++) {
		snprintf(script, sizeof(script), "window.__cur = (%s);", inject_cases[i].expr);
		check(run_script_ascii(page, script) == 0, "eval JS inject case");
		js_val = VM_VALUE_UNDEFINED;
		check(global_get(page, "__cur", &js_val) == 0, "get JS inject value");
		bind_tape_init(&tape);
		check(bind_remote_write(page->realm, page->window, &js_val, 1U, &tape) == 0, "write JS inject tape");
		check(bind_idb_value_write(&tape, &encoded) == 0, "encode JS inject tape");
		bind_tape_release(&tape);
		check(wb_idb_value_open(encoded.data, encoded.length, &opened) == 0, "open JS inject value");
		plen = strlen(inject_cases[i].path);
		for (j = 0; j < plen; j++)
			units[j] = (uint16_t)(unsigned char)inject_cases[i].path[j];
		inj_ok = wb_idb_value_injectable(&opened, units, plen);
		snprintf(label, sizeof(label), "real JS inject case %zu (%s)", i, inject_cases[i].path);
		check(inj_ok == inject_cases[i].want_injectable, label);
		wb_idb_value_close(&opened);
	}

	wb_idb_key_list_release(&keys);
	wb_buffer_release(&encoded);
}

int
main(
	int argc,
	char **argv)
{
	static const char html[] = "<!doctype html><meta charset=utf-8><title>idb</title><body></body>";
	const char *hex_path;
	const char *flip_dump_path;
	struct page *page;
	const void *stack_top;
	int err;

	/* Sets up threads and opens one real browser page/window. */
	stack_top = PORTABLE_FRAME_ADDRESS();
	hex_path = argc > 1 ? argv[1] : "tests/data/browser-indexed-value-1.hex";
	flip_dump_path = argc > 2 ? argv[2] : NULL;
	err = browser_threads_set(browser_threads_posix());
	check(err == 0, "browser_threads_set");
	page = NULL;
	err = page_create(&page, stack_top);
	check(err == 0 && page != NULL, "page_create");
	if (err == 0 && page != NULL) {
		err = page_load_bytes(page, (const unsigned char *)html, sizeof(html) - 1U, "http://127.0.0.1/", "text/html", 9);
		check(err == 0 && page->window != NULL, "page_load_bytes");
		if (err == 0 && page->window != NULL) {
			test_real_engine_values(page, hex_path, flip_dump_path);
			test_real_engine_key_paths(page);
			test_real_engine_error_names(page);
			test_real_engine_changed(page);
			test_real_engine_earlier_form(page);
			test_real_engine_depth(page);
			test_real_engine_clone_paths(page);
			test_real_engine_refused(page);
		}
		page_destroy(page);
	}

	printf("%u checks, %u failures\n%s\n", test_checks, test_failures, test_failures == 0U ? "PASS" : "FAIL");
	return test_failures == 0U ? 0 : 1;
}

#endif /* INDEXED_TEST_REAL_ENGINE */
