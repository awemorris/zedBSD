/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libsecurity's codec and templates
 * (userland/base/libsecurity/tpm2-codec.c, tpm2-template.c).  The expected
 * bytes are written out here from the TPM 2.0 Library's structures, and the
 * names are the SHA-256 of those bytes computed by another tool; nothing is
 * taken from the code under test.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/core_names.h>

/* The number of checks that failed, reported at the end. */
static int failures;

/* Fails one check with its line and keeps going. */
#define CHECK(condition) check_at((condition) != 0, __LINE__, #condition)

/* The point G of P-256 (FIPS 186-4, D.1.2.3), used as a public key's point. */
static const uint8_t point_x[32] = {
	0x6b, 0x17, 0xd1, 0xf2, 0xe1, 0x2c, 0x42, 0x47, 0xf8, 0xbc, 0xe6, 0xe5, 0x63, 0xa4, 0x40, 0xf2,
	0x77, 0x03, 0x7d, 0x81, 0x2d, 0xeb, 0x33, 0xa0, 0xf4, 0xa1, 0x39, 0x45, 0xd8, 0x98, 0xc2, 0x96
};
static const uint8_t point_y[32] = {
	0x4f, 0xe3, 0x42, 0xe2, 0xfe, 0x1a, 0x7f, 0x9b, 0x8e, 0xe7, 0xeb, 0x4a, 0x7c, 0x0f, 0x9e, 0x16,
	0x2b, 0xce, 0x33, 0x57, 0x6b, 0x31, 0x5e, 0xce, 0xcb, 0xb6, 0x40, 0x68, 0x37, 0xbf, 0x51, 0xf5
};

/* The names of the two public parts with the point G (000B and the SHA-256 of the TPMT_PUBLIC). */
static const char parent_name_hex[] = "000b61a72308dbf4f190e40130ca2f38432188422739ba99d64c24241efda8a7cb83";
static const char key_name_hex[] = "000b040b701346a6d08142d0a16f88e1aa8bb4af35550fdf1d099847ef4aea69c152";

static void check_at(int good, int line, const char *text);
static size_t from_hex(const char *hex, uint8_t *bytes, size_t capacity);
static uint8_t *exact_copy(const uint8_t *bytes, size_t size);
static size_t build_public(int kind, const uint8_t *x, size_t x_size, const uint8_t *y, size_t y_size, uint8_t *out);
static void test_writer(void);
static void test_reader(void);
static void test_response(void);
static void test_codes(void);
static void test_templates(void);
static void test_public(void);
static void test_short_points(void);
static void test_signature_read(void);
static void test_signature_check(void);
static int find_point(int want_x_zero, uint8_t *x, uint8_t *y);

int
main(void)
{
	test_writer();
	test_reader();
	test_response();
	test_codes();
	test_templates();
	test_public();
	test_short_points();
	test_signature_read();
	test_signature_check();

	if (failures != 0) {
		printf("%d checks failed\nFAIL\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Counts and reports one failed check. */
static void
check_at(
	int good,
	int line,
	const char *text)
{
	if (good)
		return;
	failures++;
	if (failures <= 40)
		printf("line %d: %s\n", line, text);
}

/* Reads hexadecimal digits, blanks allowed; returns the number of bytes. */
static size_t
from_hex(
	const char *hex,
	uint8_t *bytes,
	size_t capacity)
{
	size_t size;
	unsigned value;

	size = 0;
	while (*hex != '\0') {
		if (*hex == ' ') {
			hex++;
			continue;
		}
		if (size >= capacity || sscanf(hex, "%2x", &value) != 1)
			abort();
		bytes[size++] = (uint8_t)value;
		hex += 2;
	}
	return size;
}

/* A heap copy of exactly size bytes, so ASan sees any read past it. */
static uint8_t *
exact_copy(
	const uint8_t *bytes,
	size_t size)
{
	uint8_t *copy;

	copy = malloc(size != 0 ? size : 1);
	if (copy == NULL)
		abort();
	if (size != 0)
		memcpy(copy, bytes, size);
	return copy;
}

/* A TPM2B_PUBLIC of either template with a point of the given sizes, written out by hand. */
static size_t
build_public(
	int kind,
	const uint8_t *x,
	size_t x_size,
	const uint8_t *y,
	size_t y_size,
	uint8_t *out)
{
	uint8_t fixed[32];
	size_t fixed_size;
	size_t size;

	if (kind == TPM2_TEMPLATE_PARENT)
		fixed_size = from_hex("0023 000b 00030472 0000 0006 0080 0043 0010 0003 0010", fixed, sizeof(fixed));
	else
		fixed_size = from_hex("0023 000b 00040072 0000 0010 0018 000b 0003 0010", fixed, sizeof(fixed));

	size = 2;
	memcpy(out + size, fixed, fixed_size);
	size += fixed_size;
	out[size++] = (uint8_t)(x_size >> 8);
	out[size++] = (uint8_t)x_size;
	memcpy(out + size, x, x_size);
	size += x_size;
	out[size++] = (uint8_t)(y_size >> 8);
	out[size++] = (uint8_t)y_size;
	memcpy(out + size, y, y_size);
	size += y_size;
	out[0] = (uint8_t)((size - 2) >> 8);
	out[1] = (uint8_t)(size - 2);
	return size;
}

/* The writer: big endian, the first overflow stops everything, the command's size. */
static void
test_writer(void)
{
	struct tpm2_writer writer;
	uint8_t data[64];
	uint8_t expect[64];
	size_t expect_size;
	int error;

	memset(&writer, 0, sizeof(writer));
	writer.data = data;
	writer.capacity = sizeof(data);
	tpm2_write_u8(&writer, 0x12);
	tpm2_write_u16(&writer, 0x3456);
	tpm2_write_u32(&writer, 0x789abcdeU);
	tpm2_write_bytes(&writer, (const uint8_t *)"ab", 2);
	tpm2_write_sized(&writer, (const uint8_t *)"cde", 3);
	tpm2_write_sized(&writer, NULL, 0);
	tpm2_write_bytes(&writer, NULL, 0);
	expect_size = from_hex("12 3456 789abcde 6162 0003 636465 0000", expect, sizeof(expect));
	CHECK(writer.error == 0);
	CHECK(writer.size == expect_size);
	CHECK(memcmp(data, expect, expect_size) == 0);

	/* A write that does not fit writes nothing and every later one is nothing. */
	writer.size = 0;
	writer.capacity = 3;
	tpm2_write_u16(&writer, 0x0102);
	memset(data + 2, 0xee, 8);
	tpm2_write_u16(&writer, 0x0304);
	CHECK(writer.error != 0);
	CHECK(writer.size == 2);
	CHECK(data[2] == 0xee && data[3] == 0xee);
	tpm2_write_u8(&writer, 9);
	CHECK(writer.size == 2 && data[2] == 0xee);

	/* A sized buffer whose bytes do not fit writes not even its length. */
	writer.size = 0;
	writer.capacity = 4;
	writer.error = 0;
	memset(data, 0xee, sizeof(data));
	tpm2_write_sized(&writer, (const uint8_t *)"abcd", 4);
	CHECK(writer.error != 0);
	CHECK(writer.size == 0 && data[0] == 0xee);

	/* A length that 2 bytes cannot hold is refused. */
	writer.size = 0;
	writer.capacity = SIZE_MAX;
	writer.error = 0;
	tpm2_write_sized(&writer, data, 0x10000U);
	CHECK(writer.error != 0 && writer.size == 0);

	/* A command: tag, size, code, and the size put in at the end. */
	tpm2_command_begin(&writer, data, sizeof(data), TPM2_ST_NO_SESSIONS, TPM2_CC_GET_CAPABILITY);
	tpm2_write_u32(&writer, 6);
	error = tpm2_command_end(&writer);
	CHECK(error == 0);
	expect_size = from_hex("8001 0000000e 0000017a 00000006", expect, sizeof(expect));
	CHECK(writer.size == expect_size);
	CHECK(memcmp(data, expect, expect_size) == 0);

	/* A buffer too small for the header, or for the whole. */
	tpm2_command_begin(&writer, data, 9, TPM2_ST_NO_SESSIONS, TPM2_CC_SIGN);
	CHECK(tpm2_command_end(&writer) == EMSGSIZE);
	tpm2_command_begin(&writer, data, 12, TPM2_ST_SESSIONS, TPM2_CC_SIGN);
	tpm2_write_u32(&writer, 1);
	CHECK(tpm2_command_end(&writer) == EMSGSIZE);
}

/* The reader: sticky end, zeros, and the sized buffers' limits. */
static void
test_reader(void)
{
	struct tpm2_reader reader;
	uint8_t data[32];
	uint8_t bytes[8];
	const uint8_t *place;
	uint8_t *copy;
	size_t size;
	size_t sized;

	size = from_hex("12 3456 789abcde 6162 0002 6364", data, sizeof(data));
	copy = exact_copy(data, size);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size;
	CHECK(tpm2_read_u8(&reader) == 0x12);
	CHECK(tpm2_read_u16(&reader) == 0x3456);
	CHECK(tpm2_read_u32(&reader) == 0x789abcdeU);
	tpm2_read_bytes(&reader, bytes, 2);
	CHECK(bytes[0] == 'a' && bytes[1] == 'b');
	place = tpm2_read_sized(&reader, 2, &sized);
	CHECK(place == copy + 11 && sized == 2);
	CHECK(reader.error == 0 && reader.offset == size);

	/* Past the end: zeros from then on. */
	CHECK(tpm2_read_u8(&reader) == 0);
	CHECK(reader.error != 0);
	free(copy);

	/* Each read cut short gives zero, even when the next would fit. */
	copy = exact_copy(data, 3);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = 3;
	CHECK(tpm2_read_u32(&reader) == 0);
	CHECK(reader.error != 0);
	CHECK(tpm2_read_u8(&reader) == 0);
	memset(bytes, 0xee, sizeof(bytes));
	tpm2_read_bytes(&reader, bytes, 2);
	CHECK(bytes[0] == 0 && bytes[1] == 0);
	free(copy);

	copy = exact_copy(data, 1);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = 1;
	CHECK(tpm2_read_u16(&reader) == 0 && reader.error != 0);
	free(copy);

	/* A sized buffer longer than the limit, longer than the rest, and without its length. */
	size = from_hex("0003 616263", data, sizeof(data));
	copy = exact_copy(data, size);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size;
	sized = 99;
	CHECK(tpm2_read_sized(&reader, 2, &sized) == NULL && sized == 0 && reader.error != 0);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size - 1;
	CHECK(tpm2_read_sized(&reader, 3, &sized) == NULL && reader.error != 0);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = 1;
	CHECK(tpm2_read_sized(&reader, 3, &sized) == NULL && reader.error != 0);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size;
	place = tpm2_read_sized(&reader, 3, &sized);
	CHECK(place == copy + 2 && sized == 3 && reader.error == 0);
	free(copy);

	/* A length field as large as it can be. */
	size = from_hex("ffff 61", data, sizeof(data));
	copy = exact_copy(data, size);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size;
	CHECK(tpm2_read_sized(&reader, 0x10000U, &sized) == NULL && reader.error != 0);
	free(copy);
}

/* A response's header: its size and tag must be right, and every cut fails. */
static void
test_response(void)
{
	struct tpm2_reader reader;
	uint8_t data[32];
	uint8_t *copy;
	uint16_t tag;
	uint32_t code;
	size_t size;
	size_t cut;

	size = from_hex("8002 0000000e 00000000 deadbeef", data, sizeof(data));
	copy = exact_copy(data, size);
	CHECK(tpm2_response_open(&reader, copy, size, &tag, &code) == 0);
	CHECK(tag == TPM2_ST_SESSIONS && code == 0);
	CHECK(tpm2_read_u32(&reader) == 0xdeadbeefU && reader.error == 0);
	free(copy);

	for (cut = 0; cut < size; cut++) {
		copy = exact_copy(data, cut);
		CHECK(tpm2_response_open(&reader, copy, cut, &tag, &code) == EBADMSG);
		CHECK(tpm2_read_u8(&reader) == 0 && reader.error != 0);
		free(copy);
	}

	/* A size that says more or less than was received, and another tag. */
	size = from_hex("8001 0000000b 00000101", data, sizeof(data));
	CHECK(tpm2_response_open(&reader, data, size, &tag, &code) == EBADMSG);
	size = from_hex("8001 00000009 00000101", data, sizeof(data));
	CHECK(tpm2_response_open(&reader, data, size, &tag, &code) == EBADMSG);
	size = from_hex("8001 ffffffff 00000101", data, sizeof(data));
	CHECK(tpm2_response_open(&reader, data, size, &tag, &code) == EBADMSG);
	size = from_hex("8003 0000000a 00000101", data, sizeof(data));
	CHECK(tpm2_response_open(&reader, data, size, &tag, &code) == EBADMSG);

	/* An error response: the code is given. */
	size = from_hex("8001 0000000a 00000921", data, sizeof(data));
	CHECK(tpm2_response_open(&reader, data, size, &tag, &code) == 0);
	CHECK(tag == TPM2_ST_NO_SESSIONS && code == 0x921);
}

/* The whole table of the response codes, with and without the parameter numbers. */
static void
test_codes(void)
{
	static const uint32_t commands[] = {
		TPM2_CC_CREATE_PRIMARY, TPM2_CC_CREATE, TPM2_CC_LOAD, TPM2_CC_SIGN,
		TPM2_CC_FLUSH_CONTEXT, TPM2_CC_START_AUTH_SESSION, TPM2_CC_GET_CAPABILITY
	};
	static const uint32_t again[] = { 0x922, 0x908, 0x90a, 0x920 };
	static const uint32_t unfit[] = { 0x96, 0xa6, 0x81, 0x84 };
	/* The forms of a format-one code: plain, parameter 2 (P and number 2), session 1, handle 1. */
	static const uint32_t forms[] = { 0x000, 0x2c0, 0x900, 0x100 };
	uint32_t command;
	uint32_t form;
	size_t index;
	size_t form_index;
	size_t k;
	int unfit_command;
	int expect;

	for (index = 0; index < sizeof(commands) / sizeof(commands[0]); index++) {
		command = commands[index];

		CHECK(tpm2_code_result(command, 0) == TPM2_RESULT_OK);
		for (k = 0; k < sizeof(again) / sizeof(again[0]); k++)
			CHECK(tpm2_code_result(command, again[k]) == TPM2_RESULT_AGAIN);

		expect = TPM2_RESULT_LOCKED;
		if (command == TPM2_CC_SIGN)
			expect = TPM2_RESULT_UNSURE;
		CHECK(tpm2_code_result(command, 0x921) == expect);

		for (form_index = 0; form_index < 4; form_index++) {
			form = forms[form_index];

			expect = TPM2_RESULT_DEVICE;
			if (command == TPM2_CC_SIGN)
				expect = TPM2_RESULT_WRONG;
			CHECK(tpm2_code_result(command, 0x8e | form) == expect);

			expect = TPM2_RESULT_DEVICE;
			if (command == TPM2_CC_SIGN)
				expect = TPM2_RESULT_WRONG;
			if (command == TPM2_CC_CREATE_PRIMARY)
				expect = TPM2_RESULT_OWNED;
			CHECK(tpm2_code_result(command, 0xa2 | form) == expect);

			expect = TPM2_RESULT_DEVICE;
			if (command == TPM2_CC_CREATE_PRIMARY)
				expect = TPM2_RESULT_OWNED;
			CHECK(tpm2_code_result(command, 0x85 | form) == expect);

			expect = TPM2_RESULT_DEVICE;
			if (command == TPM2_CC_LOAD)
				expect = TPM2_RESULT_GONE;
			CHECK(tpm2_code_result(command, 0x9f | form) == expect);
			CHECK(tpm2_code_result(command, 0xa5 | form) == expect);

			unfit_command = 0;
			if (command == TPM2_CC_CREATE_PRIMARY || command == TPM2_CC_START_AUTH_SESSION || command == TPM2_CC_CREATE)
				unfit_command = 1;
			expect = TPM2_RESULT_DEVICE;
			if (unfit_command)
				expect = TPM2_RESULT_UNFIT;
			for (k = 0; k < sizeof(unfit) / sizeof(unfit[0]); k++)
				CHECK(tpm2_code_result(command, unfit[k] | form) == expect);
		}

		/* Object and session memory, the failure mode, an unknown one. */
		CHECK(tpm2_code_result(command, 0x902) == TPM2_RESULT_DEVICE);
		CHECK(tpm2_code_result(command, 0x903) == TPM2_RESULT_DEVICE);
		CHECK(tpm2_code_result(command, 0x101) == TPM2_RESULT_DEVICE);
		CHECK(tpm2_code_result(command, 0x143) == TPM2_RESULT_DEVICE);
		CHECK(tpm2_code_result(command, 0x0ff) == TPM2_RESULT_DEVICE);
	}
}

/* The two templates, byte for byte. */
static void
test_templates(void)
{
	static const uint8_t zeros[32];
	struct tpm2_writer writer;
	uint8_t data[128];
	uint8_t expect[128];
	size_t expect_size;

	memset(&writer, 0, sizeof(writer));
	writer.data = data;
	writer.capacity = sizeof(data);
	tpm2_template_write(&writer, TPM2_TEMPLATE_PARENT);
	expect_size = from_hex("005a 0023 000b 00030472 0000 0006 0080 0043 0010 0003 0010 0020", expect, sizeof(expect));
	memcpy(expect + expect_size, zeros, 32);
	expect_size += 32;
	expect_size += from_hex("0020", expect + expect_size, sizeof(expect) - expect_size);
	memcpy(expect + expect_size, zeros, 32);
	expect_size += 32;
	CHECK(writer.error == 0);
	CHECK(writer.size == expect_size);
	CHECK(memcmp(data, expect, expect_size) == 0);

	writer.size = 0;
	tpm2_template_write(&writer, TPM2_TEMPLATE_KEY);
	expect_size = from_hex("0018 0023 000b 00040072 0000 0010 0018 000b 0003 0010 0000 0000", expect, sizeof(expect));
	CHECK(writer.error == 0);
	CHECK(writer.size == expect_size);
	CHECK(memcmp(data, expect, expect_size) == 0);

	/* A buffer too small and a kind that does not exist give an error. */
	writer.size = 0;
	writer.capacity = 20;
	tpm2_template_write(&writer, TPM2_TEMPLATE_PARENT);
	CHECK(writer.error != 0 && writer.size <= 20);
	writer.size = 0;
	writer.capacity = sizeof(data);
	writer.error = 0;
	tpm2_template_write(&writer, 3);
	CHECK(writer.error != 0 && writer.size == 0);
}

/* Public parts: the name, every cut, surplus, lies of the sizes, each field, the point. */
static void
test_public(void)
{
	static const int kinds[] = { TPM2_TEMPLATE_PARENT, TPM2_TEMPLATE_KEY };
	struct tpm2_public result;
	uint8_t good[TPM2_PUBLIC_MAX + 8];
	uint8_t data[TPM2_PUBLIC_MAX + 8];
	uint8_t name[TPM2_NAME_SIZE];
	uint8_t long_x[33];
	uint8_t *copy;
	size_t size;
	size_t changed;
	size_t cut;
	size_t at;
	size_t i;
	size_t x_at;
	int kind;

	for (i = 0; i < 2; i++) {
		kind = kinds[i];
		size = build_public(kind, point_x, 32, point_y, 32, good);
		from_hex(kind == TPM2_TEMPLATE_PARENT ? parent_name_hex : key_name_hex, name, sizeof(name));

		memset(&result, 0xee, sizeof(result));
		copy = exact_copy(good, size);
		CHECK(tpm2_public_read(copy, size, kind, &result) == 0);
		free(copy);
		CHECK(result.size == size);
		CHECK(memcmp(result.bytes, good, size) == 0);
		CHECK(memcmp(result.x, point_x, 32) == 0);
		CHECK(memcmp(result.y, point_y, 32) == 0);
		CHECK(memcmp(result.name, name, sizeof(name)) == 0);

		/* The same place may give the bytes and take the result. */
		CHECK(tpm2_public_read(result.bytes, result.size, kind, &result) == 0);
		CHECK(result.size == size && memcmp(result.name, name, sizeof(name)) == 0);

		/* The other template does not accept it. */
		CHECK(tpm2_public_read(good, size, kind == TPM2_TEMPLATE_PARENT ? TPM2_TEMPLATE_KEY : TPM2_TEMPLATE_PARENT, &result) == EBADMSG);
		CHECK(tpm2_public_read(good, size, 0, &result) != 0);

		/* Every cut, as received and with the size field saying the cut size. */
		for (cut = 0; cut < size; cut++) {
			copy = exact_copy(good, cut);
			CHECK(tpm2_public_read(copy, cut, kind, &result) == EBADMSG);
			if (cut >= 2) {
				copy[0] = (uint8_t)((cut - 2) >> 8);
				copy[1] = (uint8_t)(cut - 2);
				CHECK(tpm2_public_read(copy, cut, kind, &result) == EBADMSG);
			}
			free(copy);
		}

		/* Surplus: behind the structure, and inside a size field that counts it. */
		memcpy(data, good, size);
		data[size] = 0;
		CHECK(tpm2_public_read(data, size + 1, kind, &result) == EBADMSG);
		data[1]++;
		CHECK(tpm2_public_read(data, size + 1, kind, &result) == EBADMSG);

		/* A size field that lies. */
		memcpy(data, good, size);
		data[1]--;
		CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
		data[0] = 0xff;
		data[1] = 0xff;
		CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);

		/* Each bit of every byte of the fixed fields. */
		x_at = size - 68;
		for (at = 0; at < x_at; at++) {
			for (changed = 0; changed < 8; changed++) {
				memcpy(data, good, size);
				data[at] ^= (uint8_t)(1U << changed);
				CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
			}
		}

		/* The coordinates' length fields: longer, shorter, the largest. */
		for (at = x_at; at <= x_at + 34; at += 34) {
			memcpy(data, good, size);
			data[at + 1] = 33;
			CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
			data[at + 1] = 31;
			CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
			data[at] = 0xff;
			data[at + 1] = 0xff;
			CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
		}

		/* A coordinate of 33 bytes, honestly counted. */
		long_x[0] = 0;
		memcpy(long_x + 1, point_x, 32);
		changed = build_public(kind, long_x, 33, point_y, 32, data);
		CHECK(tpm2_public_read(data, changed, kind, &result) == EBADMSG);

		/* A point that is not on the curve. */
		memcpy(data, good, size);
		data[size - 1] ^= 1;
		CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
		memcpy(data, good, size);
		data[x_at + 2] ^= 1;
		CHECK(tpm2_public_read(data, size, kind, &result) == EBADMSG);
		changed = build_public(kind, point_x, 0, point_y, 0, data);
		CHECK(tpm2_public_read(data, changed, kind, &result) == EBADMSG);
	}
}

/* Finds a point kG, k small, with a zero byte on the left of x or of y. */
static int
find_point(
	int want_x_zero,
	uint8_t *x,
	uint8_t *y)
{
	EC_GROUP *group;
	EC_POINT *point;
	BIGNUM *scalar;
	BIGNUM *bx;
	BIGNUM *by;
	unsigned k;
	int found;

	group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
	point = EC_POINT_new(group);
	scalar = BN_new();
	bx = BN_new();
	by = BN_new();
	found = 0;
	for (k = 1; k < 20000 && !found; k++) {
		BN_set_word(scalar, k);
		if (EC_POINT_mul(group, point, scalar, NULL, NULL, NULL) != 1)
			abort();
		if (EC_POINT_get_affine_coordinates(group, point, bx, by, NULL) != 1)
			abort();
		if (BN_num_bytes(want_x_zero ? bx : by) < 32) {
			BN_bn2binpad(bx, x, 32);
			BN_bn2binpad(by, y, 32);
			found = 1;
		}
	}
	BN_free(by);
	BN_free(bx);
	BN_free(scalar);
	EC_POINT_free(point);
	EC_GROUP_free(group);
	return found;
}

/* A coordinate the chip sends shorter than 32 bytes is padded; the name is over the bytes as sent. */
static void
test_short_points(void)
{
	struct tpm2_public result;
	uint8_t data[TPM2_PUBLIC_MAX];
	uint8_t x[32];
	uint8_t y[32];
	uint8_t hash[32];
	struct pk_crypto_part part;
	size_t skip_x;
	size_t skip_y;
	size_t size;
	int which;

	for (which = 0; which < 2; which++) {
		CHECK(find_point(which == 0, x, y));
		skip_x = 0;
		skip_y = 0;
		if (which == 0) {
			while (x[skip_x] == 0)
				skip_x++;
		} else {
			while (y[skip_y] == 0)
				skip_y++;
		}
		CHECK(skip_x + skip_y > 0);
		size = build_public(TPM2_TEMPLATE_KEY, x + skip_x, 32 - skip_x, y + skip_y, 32 - skip_y, data);
		CHECK(tpm2_public_read(data, size, TPM2_TEMPLATE_KEY, &result) == 0);
		CHECK(result.size == size);
		CHECK(memcmp(result.x, x, 32) == 0 && memcmp(result.y, y, 32) == 0);
		part.data = data + 2;
		part.size = size - 2;
		CHECK(pk_crypto_sha256(&part, 1, hash) == 0);
		CHECK(result.name[0] == 0 && result.name[1] == 0x0b);
		CHECK(memcmp(result.name + 2, hash, 32) == 0);
	}
}

/* TPMT_SIGNATURE: the scheme, the hash, the numbers, every cut. */
static void
test_signature_read(void)
{
	struct tpm2_signature signature;
	struct tpm2_reader reader;
	uint8_t data[128];
	uint8_t expect_r[32];
	uint8_t expect_s[32];
	uint8_t *copy;
	size_t size;
	size_t cut;
	size_t i;

	/* r of 32 bytes and s of 2, with the trailing bytes a response has behind it. */
	size = from_hex("0018 000b 0020", data, sizeof(data));
	for (i = 0; i < 32; i++)
		data[size + i] = (uint8_t)(i + 1);
	memcpy(expect_r, data + size, 32);
	size += 32;
	size += from_hex("0002 aabb", data + size, sizeof(data) - size);
	memset(expect_s, 0, 32);
	expect_s[30] = 0xaa;
	expect_s[31] = 0xbb;

	copy = exact_copy(data, size);
	memset(&reader, 0, sizeof(reader));
	reader.data = copy;
	reader.size = size;
	memset(&signature, 0xee, sizeof(signature));
	CHECK(tpm2_signature_read(&reader, &signature) == 0);
	CHECK(reader.offset == size && reader.error == 0);
	CHECK(memcmp(signature.r, expect_r, 32) == 0);
	CHECK(memcmp(signature.s, expect_s, 32) == 0);
	free(copy);

	for (cut = 0; cut < size; cut++) {
		copy = exact_copy(data, cut);
		memset(&reader, 0, sizeof(reader));
		reader.data = copy;
		reader.size = cut;
		CHECK(tpm2_signature_read(&reader, &signature) == EBADMSG);
		free(copy);
	}

	/* Another scheme, another hash. */
	memset(&reader, 0, sizeof(reader));
	reader.data = data;
	reader.size = size;
	data[1] = 0x14;
	CHECK(tpm2_signature_read(&reader, &signature) == EBADMSG);
	data[1] = 0x18;
	data[3] = 0x0c;
	memset(&reader, 0, sizeof(reader));
	reader.data = data;
	reader.size = size;
	CHECK(tpm2_signature_read(&reader, &signature) == EBADMSG);

	/* A number of 33 bytes, honestly counted. */
	size = from_hex("0018 000b 0021", data, sizeof(data));
	memset(data + size, 1, 33);
	size += 33;
	size += from_hex("0001 01", data + size, sizeof(data) - size);
	memset(&reader, 0, sizeof(reader));
	reader.data = data;
	reader.size = size;
	CHECK(tpm2_signature_read(&reader, &signature) == EBADMSG);
	size = from_hex("0018 000b 0001 01 0021", data, sizeof(data));
	memset(data + size, 1, 33);
	size += 33;
	memset(&reader, 0, sizeof(reader));
	reader.data = data;
	reader.size = size;
	CHECK(tpm2_signature_read(&reader, &signature) == EBADMSG);
}

/* Real signatures of the host's OpenSSL, with numbers that need each of DER's forms. */
static void
test_signature_check(void)
{
	static const uint8_t message[] = "tpm2 signature";
	struct tpm2_public key;
	struct tpm2_signature signature;
	struct pk_crypto_part part;
	EVP_PKEY *pair;
	EVP_PKEY_CTX *context;
	ECDSA_SIG *parsed;
	const BIGNUM *r;
	const BIGNUM *s;
	const unsigned char *der_at;
	unsigned char der[80];
	uint8_t point[65];
	uint8_t hash[32];
	size_t der_size;
	size_t length;
	unsigned round;
	int saw_high;
	int saw_short_r;
	int saw_short_s;
	int bad;

	pair = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
	CHECK(pair != NULL);
	length = 0;
	CHECK(EVP_PKEY_get_octet_string_param(pair, OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point), &length) == 1 && length == 65);
	memset(&key, 0, sizeof(key));
	memcpy(key.x, point + 1, 32);
	memcpy(key.y, point + 33, 32);
	part.data = message;
	part.size = sizeof(message);
	CHECK(pk_crypto_sha256(&part, 1, hash) == 0);

	context = EVP_PKEY_CTX_new(pair, NULL);
	CHECK(context != NULL && EVP_PKEY_sign_init(context) == 1);

	saw_high = 0;
	saw_short_r = 0;
	saw_short_s = 0;
	bad = 0;
	for (round = 0; round < 40000; round++) {
		der_size = sizeof(der);
		if (EVP_PKEY_sign(context, der, &der_size, hash, 32) != 1)
			abort();
		der_at = der;
		parsed = d2i_ECDSA_SIG(NULL, &der_at, (long)der_size);
		ECDSA_SIG_get0(parsed, &r, &s);
		BN_bn2binpad(r, signature.r, 32);
		BN_bn2binpad(s, signature.s, 32);
		ECDSA_SIG_free(parsed);

		if (signature.r[0] >= 0x80)
			saw_high = 1;
		if (signature.r[0] == 0)
			saw_short_r = 1;
		if (signature.s[0] == 0)
			saw_short_s = 1;

		if (tpm2_signature_check(&key, hash, &signature) != 0)
			bad++;
		if (round > 64 && saw_high && saw_short_r && saw_short_s)
			break;
	}
	CHECK(bad == 0);
	CHECK(saw_high && saw_short_r && saw_short_s);

	/* A changed hash, number or key does not hold. */
	hash[0] ^= 1;
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	hash[0] ^= 1;
	signature.r[31] ^= 1;
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	signature.r[31] ^= 1;
	signature.s[31] ^= 1;
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	signature.s[31] ^= 1;
	CHECK(tpm2_signature_check(&key, hash, &signature) == 0);
	memset(signature.r, 0, 32);
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	memset(signature.s, 0, 32);
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	memset(signature.r, 0xff, 32);
	memset(signature.s, 0xff, 32);
	CHECK(tpm2_signature_check(&key, hash, &signature) == EACCES);
	key.y[31] ^= 1;
	CHECK(tpm2_signature_check(&key, hash, &signature) != 0);

	EVP_PKEY_CTX_free(context);
	EVP_PKEY_free(pair);
}
