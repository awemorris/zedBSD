/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the parts of the SMB client that keep no state: the wire,
 * the names and times, and the statuses.  The expected values come from the
 * recorded messages of tests/data/smb-vectors.txt and from the public tables
 * (MS-FSCC, MS-ERREF).
 *
 *   smb-parts-host-test VECTORS
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "smb-vectors.h"
#include "userland/base/libsmbclient/smb-client.h"
#include "userland/base/libsmbclient/smb-name.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The source itself, so that the order of its table can be looked at. */
#include "userland/base/libsmbclient/smb-status.c"

/* The room for one recorded value, and for one line of the vector file. */
#define VALUE_ROOM	2048U
#define LINE_ROOM	8192U

/* The number of random inputs of each kind. */
#define RANDOM_COUNT	100000U

/* How many checks ran and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The state of the generator of the random inputs; the seed is fixed so that a failure repeats. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

/* The path of the vector file. */
static const char *vector_file;

/* One name on the wire and the name it came from, kept to find two names that turn into the same units. */
struct wire_name {
	size_t size;
	uint8_t bytes[16];
	char name[16];
};

static void check(int condition, const char *what, unsigned long detail);
static uint32_t random_next(void);
static size_t utf8_put(uint8_t *out, uint32_t character);
static int compare_wire_name(const void *first, const void *second);
static void test_header_vector(const uint8_t *message, size_t size, const char *name);
static void test_header(void);
static void test_body_and_slice(void);
static void test_names_table(void);
static void test_names_long(void);
static void test_names_every_unit(void);
static void test_names_random(void);
static void test_time(void);
static void test_status(void);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	/* Takes the path of the recorded values. */
	if (argc != 2) {
		fprintf(stderr, "usage: smb-parts-host-test VECTORS\n");
		return 2;
	}
	vector_file = argv[1];

	/* Runs the groups. */
	test_header();
	test_body_and_slice();
	test_names_table();
	test_names_long();
	test_names_every_unit();
	test_names_random();
	test_time();
	test_status();

	/* Reports the counts. */
	printf("smb-parts: %lu checks, %lu failed\n", checks, failures);
	if (failures != 0)
		return 1;

	return 0;
}

/* Counts one check and prints the ones that fail, at most forty of them. */
static void
check(
	int condition,
	const char *what,
	unsigned long detail)
{
	checks++;
	if (condition)
		return;

	failures++;
	if (failures <= 40)
		printf("FAIL %s (%lu)\n", what, detail);
}

/* The next number of the fixed sequence. */
static uint32_t
random_next(void)
{
	random_state = random_state * 6364136223846793005ULL + 1442695040888963407ULL;

	return (uint32_t)(random_state >> 32);
}

/* Writes one character in UTF-8, a surrogate as the three bytes of WTF-8. */
static size_t
utf8_put(
	uint8_t *out,
	uint32_t character)
{
	if (character < 0x80U) {
		out[0] = (uint8_t)character;
		return 1;
	}
	if (character < 0x800U) {
		out[0] = (uint8_t)(0xc0U | (character >> 6));
		out[1] = (uint8_t)(0x80U | (character & 0x3fU));
		return 2;
	}
	if (character < 0x10000U) {
		out[0] = (uint8_t)(0xe0U | (character >> 12));
		out[1] = (uint8_t)(0x80U | ((character >> 6) & 0x3fU));
		out[2] = (uint8_t)(0x80U | (character & 0x3fU));
		return 3;
	}

	out[0] = (uint8_t)(0xf0U | (character >> 18));
	out[1] = (uint8_t)(0x80U | ((character >> 12) & 0x3fU));
	out[2] = (uint8_t)(0x80U | ((character >> 6) & 0x3fU));
	out[3] = (uint8_t)(0x80U | (character & 0x3fU));

	return 4;
}

/* The order of two wire names. */
static int
compare_wire_name(
	const void *first,
	const void *second)
{
	const struct wire_name *left;
	const struct wire_name *right;
	int order;

	left = first;
	right = second;
	if (left->size != right->size) {
		if (left->size < right->size)
			return -1;
		return 1;
	}
	order = memcmp(left->bytes, right->bytes, left->size);

	return order;
}

/* Reads a recorded header and writes it back to the same bytes. */
static void
test_header_vector(
	const uint8_t *message,
	size_t size,
	const char *name)
{
	struct smb_header header;
	uint8_t written[SMB_HEADER_SIZE];
	int error;

	error = smb_header_read(message, size, &header);
	check(error == 0, name, 1);
	if (error != 0)
		return;

	smb_header_write(written, &header);
	check(memcmp(written + 48, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) == 0, name, 2);

	/*
	 * The signature is the signer's.  The four reserved bytes before the tree
	 * id are written as zeros; the recorded Windows messages carry a process
	 * id there.
	 */
	memcpy(written + 48, message + 48, 16);
	if ((header.flags & SMB_HEADER_ASYNC) == 0)
		memcpy(written + 32, message + 32, 4);
	check(memcmp(written, message, SMB_HEADER_SIZE) == 0, name, 3);
}

/* The header of every recorded message, the asynchronous form and the refused ones. */
static void
test_header(void)
{
	static char line[LINE_ROOM];
	static uint8_t message[VALUE_ROOM * 2];
	struct smb_header header;
	struct smb_header read_back;
	uint8_t bytes[SMB_HEADER_SIZE];
	FILE *stream;
	char *mark;
	size_t size;
	unsigned long seen;
	int error;

	/* Finds every recorded value that begins with the mark of a message. */
	stream = fopen(vector_file, "r");
	check(stream != NULL, "vector file", 0);
	if (stream == NULL)
		return;
	seen = 0;
	while (fgets(line, sizeof(line), stream) != NULL) {
		mark = strstr(line, " = fe534d42");
		if (mark == NULL || line[0] == '#')
			continue;
		*mark = '\0';
		size = smb_vector(vector_file, line, message, sizeof(message));
		test_header_vector(message, size, line);
		seen++;
	}
	fclose(stream);
	check(seen >= 20, "recorded headers", seen);

	/* The asynchronous form keeps its id where the tree would be. */
	memset(&header, 0, sizeof(header));
	header.charge = 3;
	header.status = 0xc0000016U;
	header.command = SMB_COMMAND_ECHO;
	header.credit = 0x1234;
	header.flags = SMB_HEADER_RESPONSE | SMB_HEADER_ASYNC;
	header.next = 0x88;
	header.message_id = 0x1122334455667788ULL;
	header.async_id = 0x8877665544332211ULL;
	header.session = 0x0102030405060708ULL;
	smb_header_write(bytes, &header);
	check(smb_get64(bytes + 32) == 0x8877665544332211ULL, "async id place", 0);
	error = smb_header_read(bytes, sizeof(bytes), &read_back);
	check(error == 0, "async read", 0);
	check(read_back.async_id == header.async_id, "async id", 0);
	check(read_back.tree == 0, "async tree", 0);
	check(read_back.charge == 3 && read_back.status == 0xc0000016U, "async fields", 1);
	check(read_back.command == SMB_COMMAND_ECHO && read_back.credit == 0x1234, "async fields", 2);
	check(read_back.flags == header.flags && read_back.next == 0x88, "async fields", 3);
	check(read_back.message_id == header.message_id && read_back.session == header.session, "async fields", 4);

	/* The plain form keeps the tree and has no async id. */
	header.flags = SMB_HEADER_RESPONSE;
	header.tree = 0xcafef00dU;
	smb_header_write(bytes, &header);
	check(smb_get32(bytes + 32) == 0 && smb_get32(bytes + 36) == 0xcafef00dU, "tree place", 0);
	error = smb_header_read(bytes, sizeof(bytes), &read_back);
	check(error == 0 && read_back.tree == 0xcafef00dU && read_back.async_id == 0, "plain read", 0);

	/* The refused ones. */
	error = smb_header_read(bytes, SMB_HEADER_SIZE - 1U, &read_back);
	check(error == EPROTO, "63 bytes", 0);
	bytes[0] = 0xfd;
	error = smb_header_read(bytes, sizeof(bytes), &read_back);
	check(error == EPROTO, "mark", 0);
	bytes[0] = 0xfe;
	bytes[4] = 63;
	error = smb_header_read(bytes, sizeof(bytes), &read_back);
	check(error == EPROTO, "StructureSize", 0);
}

/* The body of a message and the places it names. */
static void
test_body_and_slice(void)
{
	static uint8_t message[VALUE_ROOM];
	static uint8_t small[200];
	static const uint64_t edges[] = {
		0, 1, 2, 63, 64, 65, 127, 128, 129, 198, 199, 200, 201, 0x7fffffffULL, 0xffffffffULL,
		0x7fffffffffffffffULL, 0xfffffffffffffffeULL, 0xffffffffffffffffULL
	};
	const uint8_t *body;
	const uint8_t *blob;
	const uint8_t *slice;
	size_t size;
	size_t length;
	size_t minimum;
	uint64_t offset;
	uint64_t count;
	size_t i;
	size_t j;
	size_t k;
	int error;
	int inside;

	/* The recorded NEGOTIATE answer: its body and the blob it names. */
	size = smb_vector(vector_file, "gcm311.negotiate_response", message, sizeof(message));
	error = smb_wire_body(message, size, 65, 64, &body);
	check(error == 0 && body == message + 64, "negotiate body", 0);
	check(smb_get16(body + 56) == 128 && smb_get16(body + 58) == 320, "blob place", 0);
	error = smb_wire_slice(message, size, smb_get16(body + 56), smb_get16(body + 58), 128, &blob);
	check(error == 0 && blob == message + 128, "blob", 0);
	error = smb_wire_body(message, size, 64, 64, &body);
	check(error == EPROTO, "other StructureSize", 0);
	error = smb_wire_body(message, 64 + 63, 65, 64, &body);
	check(error == EPROTO, "short body", 0);
	error = smb_wire_body(message, 63, 65, 0, &body);
	check(error == EPROTO, "no body", 0);
	error = smb_wire_body(message, 65, 65, 0, &body);
	check(error == EPROTO, "half a StructureSize", 0);
	error = smb_wire_body(message, size, 65, size, &body);
	check(error == EPROTO, "fixed beyond the message", 0);

	/* The rows of the table: the end exactly, one past, overflow, nothing, before the minimum. */
	error = smb_wire_slice(message, size, size - 10U, 10U, 64, &slice);
	check(error == 0 && slice == message + size - 10U, "to the end", 0);
	error = smb_wire_slice(message, size, size - 10U, 11U, 64, &slice);
	check(error == EPROTO && slice == NULL, "one past the end", 0);
	error = smb_wire_slice(message, size, 0xffffffffffffff00ULL, 0x200ULL, 64, &slice);
	check(error == EPROTO, "64 bit overflow", 1);
	error = smb_wire_slice(message, size, 100U, 0xffffffffffffffffULL, 64, &slice);
	check(error == EPROTO, "64 bit overflow", 2);
	error = smb_wire_slice(message, size, 0U, 0U, 64, &slice);
	check(error == 0 && slice == NULL, "nothing at 0", 0);
	error = smb_wire_slice(message, size, 0xdeadbeefdeadbeefULL, 0U, 64, &slice);
	check(error == 0 && slice == NULL, "nothing anywhere", 0);
	error = smb_wire_slice(message, size, 63U, 1U, 64, &slice);
	check(error == EPROTO, "before the minimum", 0);
	error = smb_wire_slice(message, size, 64U, 1U, 64, &slice);
	check(error == 0, "at the minimum", 0);

	/* Every size up to 200 against the edges: what is given out is always inside. */
	for (size = 0; size <= sizeof(small); size++) {
		for (i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
			for (j = 0; j < sizeof(edges) / sizeof(edges[0]); j++) {
				for (k = 0; k < sizeof(edges) / sizeof(edges[0]); k++) {
					offset = edges[i];
					count = edges[j];
					if (edges[k] > 200U)
						continue;
					minimum = (size_t)edges[k];
					error = smb_wire_slice(small, size, offset, count, minimum, &slice);
					inside = 0;
					if (count == 0)
						inside = 1;
					else if (offset >= minimum && offset <= size && count <= size - offset)
						inside = 1;
					check((error == 0) == inside, "slice sweep", (unsigned long)size);
					if (error != 0 || count == 0)
						continue;
					length = (size_t)(slice - small);
					check(length + count <= size && length >= minimum, "slice inside", (unsigned long)size);
				}
			}
		}
	}
}

/* The rows of the table of names. */
static void
test_names_table(void)
{
	static uint8_t out[SMB_NAME_PATH_SIZE];
	static const char *const refused[] = {
		".", "..", "/a", "a/", "a//b", "a/./b", "a/../b", "/", "./a", "a/..",
		"\xc0\xaf", "\xe0\x80\xaf", "\xf0\x80\x80\xaf", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\x80", "a\xc3", "\xe3\x81",
		"\xed\xa0\x80\xed\xb0\x80", "\xef\x80\x81", "\xef\x80\xa7", "x\xef\x80\xa8", "x\xef\x80\xa9", "a\xef\x80\x81" "b"
	};
	static const uint8_t expected_wire[] = {
		0x99, 0x51, 0x1f, 0x77, '\\', 0, 'a', 0, 0x22, 0xf0, 'b', 0, 0x25, 0xf0, 0x29, 0xf0
	};
	char name[256];
	size_t size;
	size_t i;
	int error;

	/* The example of the request: two parts, and the specials of the second. */
	error = smb_name_path("\xe5\x86\x99\xe7\x9c\x9f/a:b?.", out, sizeof(out), &size);
	check(error == 0 && size == sizeof(expected_wire), "example", size);
	check(memcmp(out, expected_wire, sizeof(expected_wire)) == 0, "example bytes", 0);
	error = smb_name_read(out + 6, size - 6, name);
	check(error == 0 && strcmp(name, "a:b?.") == 0, "example read back", 0);

	/* The top. */
	error = smb_name_path("", out, sizeof(out), &size);
	check(error == 0 && size == 0, "top", 0);

	/* What is refused. */
	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		error = smb_name_path(refused[i], out, sizeof(out), &size);
		check(error == EINVAL, "refused", i);
	}

	/* Three dots are a name, and the last dot alone is turned. */
	error = smb_name_path("...", out, sizeof(out), &size);
	check(error == 0 && size == 6 && smb_get16(out + 4) == 0xf029, "three dots", 0);
	error = smb_name_read(out, size, name);
	check(error == 0 && strcmp(name, "...") == 0, "three dots back", 0);
	error = smb_name_path("a .", out, sizeof(out), &size);
	check(error == 0 && smb_get16(out + 2) == ' ' && smb_get16(out + 4) == 0xf029, "space and dot", 0);
	error = smb_name_path("a b ", out, sizeof(out), &size);
	check(error == 0 && smb_get16(out + 2) == ' ' && smb_get16(out + 6) == 0xf028, "last space", 0);

	/* A part's "\" is not the separator, and "/" is. */
	error = smb_name_path("a/b\\c", out, sizeof(out), &size);
	check(error == 0 && smb_get16(out + 2) == '\\' && smb_get16(out + 6) == 0xf026, "separator", 0);

	/* The byte order mark stays. */
	error = smb_name_path("\xef\xbb\xbf" "a", out, sizeof(out), &size);
	check(error == 0 && size == 4 && smb_get16(out) == 0xfeff, "byte order mark", 0);

	/* A lone surrogate goes and comes back; a character outside the plane is a pair. */
	error = smb_name_path("\xed\xa0\x80", out, sizeof(out), &size);
	check(error == 0 && size == 2 && smb_get16(out) == 0xd800, "lone surrogate", 0);
	error = smb_name_read(out, size, name);
	check(error == 0 && strcmp(name, "\xed\xa0\x80") == 0, "lone surrogate back", 0);
	error = smb_name_path("\xf0\x9f\x98\x80", out, sizeof(out), &size);
	check(error == 0 && size == 4 && smb_get16(out) == 0xd83d && smb_get16(out + 2) == 0xde00, "pair", 0);
	error = smb_name_read(out, size, name);
	check(error == 0 && strcmp(name, "\xf0\x9f\x98\x80") == 0, "pair back", 0);
	error = smb_name_path("\xed\xb0\x80\xed\xa0\x80", out, sizeof(out), &size);
	check(error == 0 && size == 4, "surrogates the other way round", 0);

	/* Names a server cannot mean for a file here. */
	error = smb_name_read(out, 0, name);
	check(error == EINVAL, "read empty", 0);
	error = smb_name_read(out, 3, name);
	check(error == EINVAL, "read odd", 0);
	error = smb_name_read((const uint8_t *)"a\0/\0", 4, name);
	check(error == EINVAL, "read slash", 0);
	error = smb_name_read((const uint8_t *)"a\0\0\0", 4, name);
	check(error == EINVAL, "read NUL", 0);
	error = smb_name_read((const uint8_t *)".\0.\0", 4, name);
	check(error == 0 && strcmp(name, "..") == 0, "read dot dot", 0);
	error = smb_name_read((const uint8_t *)"\x2a\xf0", 2, name);
	check(error == 0 && strcmp(name, "\xef\x80\xaa") == 0, "read above the table", 0);
	error = smb_name_read((const uint8_t *)"\x28\xf0" "a\0", 4, name);
	check(error == 0 && strcmp(name, "\xef\x80\xa8" "a") == 0, "read a space mark inside", 0);

	/* Text that is no file name keeps what a name would turn. */
	error = smb_name_text("a:b.", out, sizeof(out), &size);
	check(error == 0 && size == 8 && smb_get16(out + 2) == ':', "text", 0);
	error = smb_name_text("", out, sizeof(out), &size);
	check(error == 0 && size == 0, "text empty", 0);
	error = smb_name_text("\xed\xa0\x80", out, sizeof(out), &size);
	check(error == EINVAL, "text surrogate", 0);
	error = smb_name_text("\xc0\xaf", out, sizeof(out), &size);
	check(error == EINVAL, "text broken", 0);
	error = smb_name_text("abc", out, 5, &size);
	check(error == ENAMETOOLONG, "text room", 0);
}

/* The limits of the lengths. */
static void
test_names_long(void)
{
	static uint8_t out[SMB_NAME_PATH_SIZE + 4];
	static char path[70000];
	char name[256];
	size_t size;
	size_t at;
	size_t i;
	size_t count;
	int error;

	/* A part of 255 bytes and one of 256. */
	memset(path, 'a', 256);
	path[255] = '\0';
	error = smb_name_path(path, out, sizeof(out), &size);
	check(error == 0 && size == 510, "255 bytes", 0);
	error = smb_name_read(out, size, name);
	check(error == 0 && strlen(name) == 255, "255 back", 0);
	path[255] = 'a';
	path[256] = '\0';
	error = smb_name_path(path, out, sizeof(out), &size);
	check(error == ENAMETOOLONG, "256 bytes", 0);

	/* 85 characters of three bytes are 255 bytes; one more is too long. */
	for (i = 0; i < 86; i++)
		memcpy(path + i * 3, "\xe3\x81\x82", 3);
	path[255] = '\0';
	error = smb_name_path(path, out, sizeof(out), &size);
	check(error == 0 && size == 170, "85 kana", 0);
	path[255] = (char)0xe3;
	path[258] = '\0';
	error = smb_name_path(path, out, sizeof(out), &size);
	check(error == ENAMETOOLONG, "86 kana", 0);

	/* A read name of 256 bytes is one a file here cannot have. */
	for (i = 0; i < 256; i++)
		smb_put16(out + i * 2, 'a');
	error = smb_name_read(out, 512, name);
	check(error == EINVAL, "read 256", 0);

	/* The whole path: 127 parts of 255, and one of 248 or 249. */
	for (count = 248; count <= 249; count++) {
		at = 0;
		for (i = 0; i < 127; i++) {
			memset(path + at, 'a', 255);
			at += 255;
			path[at++] = '/';
		}
		memset(path + at, 'b', count);
		at += count;
		path[at] = '\0';
		error = smb_name_path(path, out, sizeof(out), &size);
		if (count == 248)
			check(error == 0 && size == SMB_NAME_PATH_SIZE, "32760 units", size);
		else
			check(error == ENAMETOOLONG, "32761 units", 0);
		error = smb_name_path(path, out, SMB_NAME_PATH_SIZE - 2U, &size);
		check(error == ENAMETOOLONG, "room", 0);
	}
}

/* Every unit but "/" in the four places it can take in a name. */
static void
test_names_every_unit(void)
{
	static struct wire_name names[4 * 65536];
	uint8_t path[32];
	uint8_t out[64];
	char name[256];
	size_t total;
	size_t at;
	size_t size;
	size_t i;
	uint32_t unit;
	unsigned place;
	int error;
	int refused;
	int order;

	total = 0;
	for (unit = 1; unit <= 0xffffU; unit++) {
		if (unit == '/')
			continue;
		for (place = 0; place < 4; place++) {
			/* Builds alone, head, tail or middle. */
			at = 0;
			if (place >= 2)
				path[at++] = 'a';
			at += utf8_put(path + at, unit);
			if (place == 1 || place == 3)
				path[at++] = 'b';
			path[at] = '\0';

			/* What cannot be sent: the table's own characters, and "." alone. */
			refused = 0;
			if (unit >= 0xf001U && unit <= 0xf027U)
				refused = 1;
			if ((unit == 0xf028U || unit == 0xf029U) && (place == 0 || place == 2))
				refused = 1;
			if (unit == '.' && place == 0)
				refused = 1;

			error = smb_name_path((const char *)path, out, sizeof(out), &size);
			check((error == EINVAL) == refused, "unit refused", unit);
			check(error == 0 || error == EINVAL, "unit error", unit);
			if (error != 0)
				continue;

			error = smb_name_read(out, size, name);
			check(error == 0 && strcmp(name, (const char *)path) == 0, "unit round trip", unit);
			names[total].size = size;
			memset(names[total].bytes, 0, sizeof(names[total].bytes));
			memcpy(names[total].bytes, out, size);
			memset(names[total].name, 0, sizeof(names[total].name));
			memcpy(names[total].name, path, strlen((const char *)path));
			total++;
		}
	}

	/* Two places can build the same name; two different names never turn into the same units. */
	qsort(names, total, sizeof(names[0]), compare_wire_name);
	for (i = 1; i < total; i++) {
		order = compare_wire_name(&names[i - 1], &names[i]);
		if (order == 0)
			check(strcmp(names[i - 1].name, names[i].name) == 0, "two names, one wire name", (unsigned long)i);
	}
}

/* Random bytes through the two ways: nothing reaches outside its room. */
static void
test_names_random(void)
{
	static const uint8_t pool[] = {
		'a', ' ', '.', '/', ':', '\\', 0x80, 0xa0, 0xbf, 0xc3, 0xe3, 0xed, 0xef, 0xf0, 0xf4, 0x90
	};
	uint8_t bytes[64];
	uint8_t *path;
	uint8_t *out;
	uint8_t *wire;
	char name[256];
	size_t length;
	size_t size;
	size_t i;
	size_t j;
	int error;

	for (i = 0; i < RANDOM_COUNT; i++) {
		/* A path in a buffer of its own size, so that the sanitizer sees a step past it. */
		length = random_next() % 32U;
		for (j = 0; j < length; j++) {
			if ((random_next() & 1U) != 0)
				bytes[j] = pool[random_next() % sizeof(pool)];
			else
				bytes[j] = (uint8_t)(1U + random_next() % 255U);
		}
		path = malloc(length + 1);
		out = malloc(128);
		if (path == NULL || out == NULL) {
			check(0, "no memory", 0);
			free(path);
			free(out);
			return;
		}
		memcpy(path, bytes, length);
		path[length] = '\0';
		error = smb_name_path((const char *)path, out, 128, &size);
		check(error == 0 || error == EINVAL || error == ENAMETOOLONG, "random path", (unsigned long)i);
		if (error == 0)
			check(size <= 128, "random path size", size);

		/* The same bytes read as a name a server told. */
		wire = malloc(length == 0 ? 1 : length);
		if (wire != NULL) {
			memcpy(wire, bytes, length);
			error = smb_name_read(wire, length, name);
			check(error == 0 || error == EINVAL, "random read", (unsigned long)i);
		}
		free(wire);
		free(path);
		free(out);
	}
}

/* The times, both ways. */
static void
test_time(void)
{
	struct timespec time;
	struct timespec back;
	uint64_t filetime;
	uint64_t again;
	size_t i;

	/* The recorded values of the request. */
	smb_time_read(130796579012860632ULL, &time);
	check(time.tv_sec == 1435184301 && time.tv_nsec == 286063200, "a recorded time", 0);
	again = smb_time_write(&time);
	check(again == 130796579012860632ULL, "back", 0);
	smb_time_read(116444736000000000ULL, &time);
	check(time.tv_sec == 0 && time.tv_nsec == 0, "the epoch", 0);
	smb_time_read(116444735999999999ULL, &time);
	check(time.tv_sec == -1 && time.tv_nsec == 999999900, "before the epoch", 0);
	smb_time_read(0, &time);
	check(time.tv_sec == 0 && time.tv_nsec == 0, "none", 0);
	smb_time_read(0x8000000000000000ULL, &time);
	check(time.tv_sec == 0 && time.tv_nsec == 0, "too large", 0);
	smb_time_read(0xffffffffffffffffULL, &time);
	check(time.tv_sec == 0 && time.tv_nsec == 0, "all ones", 0);

	/* The ends of the range that can be written. */
	time.tv_sec = -11644473600LL;
	time.tv_nsec = 0;
	check(smb_time_write(&time) == 1, "1601 itself", 0);
	time.tv_sec = -11644473601LL;
	time.tv_nsec = 999999999;
	check(smb_time_write(&time) == 1, "before 1601", 0);
	time.tv_sec = (time_t)1 << 62;
	time.tv_nsec = 0;
	check(smb_time_write(&time) == 0x7fffffffffffffffULL, "too late", 0);
	time.tv_sec = -((time_t)1 << 62);
	check(smb_time_write(&time) == 1, "much too early", 0);
	time.tv_sec = 910692730085LL;
	time.tv_nsec = 477580700;
	check(smb_time_write(&time) == 0x7fffffffffffffffULL, "the last", 0);
	time.tv_nsec = 999999900;
	check(smb_time_write(&time) == 0x7fffffffffffffffULL, "past the last", 0);

	/* Round trips of random times. */
	for (i = 0; i < RANDOM_COUNT; i++) {
		filetime = ((uint64_t)random_next() << 32 | random_next()) & 0x7fffffffffffffffULL;
		if (filetime == 0)
			continue;
		smb_time_read(filetime, &back);
		check(back.tv_nsec >= 0 && back.tv_nsec < 1000000000, "random ns", (unsigned long)i);
		again = smb_time_write(&back);
		check(again == filetime, "random back", (unsigned long)i);
	}
}

/* One row of the table of statuses, written out here again. */
struct expected_status {
	uint32_t status;
	int error;
};

/* Every status of the table against its errno value. */
static void
test_status(void)
{
	static const struct expected_status expected[] = {
		{ 0x00000000U, 0 },
		{ 0xc000000fU, ENOENT }, { 0xc0000034U, ENOENT }, { 0xc000003aU, ENOENT }, { 0xc00000ccU, ENOENT },
		{ 0xc0000225U, ENOENT },
		{ 0xc0000103U, ENOTDIR }, { 0xc00000baU, EISDIR }, { 0xc0000035U, EEXIST }, { 0xc0000101U, ENOTEMPTY },
		{ 0xc000000dU, EINVAL }, { 0xc0000033U, EINVAL }, { 0xc0000039U, EINVAL }, { 0xc000003bU, EINVAL },
		{ 0xc00000d4U, EINVAL },
		{ 0xc0000106U, ENAMETOOLONG }, { 0xc0000904U, EFBIG }, { 0xc00000a2U, EROFS },
		{ 0xc0000022U, EACCES }, { 0xc0000061U, EACCES }, { 0xc00000caU, EACCES }, { 0xc0000121U, EACCES },
		{ 0xc000007fU, ENOSPC }, { 0xc0000044U, EDQUOT }, { 0xc0000802U, EDQUOT },
		{ 0xc0000043U, EBUSY }, { 0xc0000054U, EBUSY }, { 0xc0000055U, EBUSY }, { 0xc0000056U, EBUSY },
		{ 0xc0000002U, EOPNOTSUPP }, { 0xc0000003U, EOPNOTSUPP }, { 0xc0000010U, EOPNOTSUPP },
		{ 0xc000004fU, EOPNOTSUPP }, { 0xc00000bbU, EOPNOTSUPP }, { 0xc000019cU, EOPNOTSUPP },
		{ 0xc0000257U, EOPNOTSUPP }, { 0xc000026dU, EOPNOTSUPP }, { 0xc0000279U, EOPNOTSUPP },
		{ 0xc0000280U, EOPNOTSUPP }, { 0xc0000281U, EOPNOTSUPP }, { 0x8000002dU, EOPNOTSUPP },
		{ 0xc0000008U, ENOTCONN }, { 0xc0000128U, ENOTCONN }, { 0xc00000c9U, ENOTCONN }, { 0xc00000c4U, ENOTCONN },
		{ 0xc00000d6U, ENOTCONN }, { 0xc0000203U, ENOTCONN }, { 0xc0000236U, ENOTCONN }, { 0xc00002feU, ENOTCONN },
		{ 0xc000035cU, ENOTCONN }, { 0xc00000d0U, ENOTCONN },
		{ 0xc00000b5U, ETIMEDOUT }, { 0xc0000120U, ECANCELED },
		{ 0xc000006dU, EPERM }, { 0xc000005eU, EPERM }, { 0xc0000064U, EPERM }, { 0xc000006aU, EPERM },
		{ 0xc000006eU, EPERM }, { 0xc000006fU, EPERM }, { 0xc0000070U, EPERM }, { 0xc0000071U, EPERM },
		{ 0xc0000072U, EPERM }, { 0xc000015bU, EPERM }, { 0xc000018dU, EPERM }, { 0xc0000193U, EPERM },
		{ 0xc0000224U, EPERM }, { 0xc0000234U, EPERM }, { 0xc0000418U, EPERM },
		{ 0xc000003eU, EIO }, { 0xc00000a3U, EIO }, { 0xc00000c3U, EIO }, { 0xc000011fU, EIO },
		{ 0xc000009aU, EIO }, { 0xc0000205U, EIO }, { 0xc0000017U, EIO }, { 0xc0000265U, EIO },
		{ 0xc0000467U, EIO },
		{ 0xc0000011U, EIO }, { 0x80000006U, EIO }, { 0x80000005U, EIO }, { 0xc0000016U, EIO },
		{ 0x00000103U, EIO }
	};
	size_t count;
	size_t i;
	const char *name;
	int error;

	/* Every row, and a name that starts as it should. */
	count = sizeof(expected) / sizeof(expected[0]);
	for (i = 0; i < count; i++) {
		error = smb_status_errno(expected[i].status);
		check(error == expected[i].error, "status errno", (unsigned long)i);
		name = smb_status_name(expected[i].status);
		check(name != NULL && strncmp(name, "STATUS_", 7) == 0, "status name", (unsigned long)i);
	}
	name = smb_status_name(0xc0000022U);
	check(name != NULL && strcmp(name, "STATUS_ACCESS_DENIED") == 0, "a name", 0);

	/* What is not in the table. */
	check(smb_status_errno(0xc0001234U) == EIO, "unknown errno", 0);
	check(smb_status_name(0xc0001234U) == NULL, "unknown name", 0);
	check(smb_status_errno(0xffffffffU) == EIO, "last errno", 0);

	/* The table is as large as the one here and rises without a repeat. */
	check(sizeof(smb_status_table) / sizeof(smb_status_table[0]) == count, "table size",
	    (unsigned long)(sizeof(smb_status_table) / sizeof(smb_status_table[0])));
	for (i = 1; i < sizeof(smb_status_table) / sizeof(smb_status_table[0]); i++)
		check(smb_status_table[i - 1].status < smb_status_table[i].status, "table order", (unsigned long)i);
}
