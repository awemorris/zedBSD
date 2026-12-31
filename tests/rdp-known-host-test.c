/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the remembered RDP certificate text: which lines are used,
 * what a rewrite changes and keeps, the refused inputs, the length limit, and
 * random texts that must never be read or written past their end.
 */

#include "userland/desktop/librdp/rdp-known.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Two fingerprints, 64 digits each. */
#define FP_A	"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define FP_B	"ffffffffffffffffffffffffffffffff00000000000000000000000000000000"

/* The number of random texts, and the fixed seed they come from. */
#define RANDOM_TEXTS	100000U
#define RANDOM_SEED	0x5eed1234U

/* How many checks have failed. */
static unsigned failures;

/* The state of the random numbers. */
static uint32_t random_state = RANDOM_SEED;

static void expect_find(const char *text, const char *host, uint16_t port, const char *want, unsigned line);
static void expect_set(const char *text, const char *host, uint16_t port, const char *fingerprint, const char *want);
static void lines_used(void);
static void rewrites(void);
static void refusals(void);
static void limits(void);
static void random_texts(void);
static uint32_t random_below(uint32_t bound);

/*
 * Runs every check and reports the count of failures.
 */
int
main(
	void)
{
	/* Lines, rewrites, refusals, limits and random texts. */
	lines_used();
	rewrites();
	refusals();
	limits();
	random_texts();

	/* The last line names the result. */
	if (failures != 0U) {
		printf("rdp-known: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("rdp-known: PASS\n");
	return 0;
}

/* Checks the fingerprint and the line number a text gives for a server. */
static void
expect_find(
	const char *text,
	const char *host,
	uint16_t port,
	const char *want,
	unsigned line)
{
	char found[RDP_KNOWN_FINGERPRINT];
	size_t size;
	unsigned number;
	int error;
	int differs;

	/* Looks the server up both ways. */
	size = 0U;
	if (text != NULL)
		size = strlen(text);

	/* Looks it up, and the line it stands on. */
	error = rdp_known_find(text, size, host, port, found, sizeof(found));
	number = rdp_known_line(text, size, host, port);

	/* The error, the digits and the line must all be as wanted. */
	differs = strcmp(found, want);
	if (error != 0 || differs != 0 || number != line) {
		fprintf(stderr, "rdp-known: %s:%u in '%s': error %d '%s' line %u (want '%s' line %u)\n",
			host, (unsigned)port, text == NULL ? "(none)" : text, error, found, number, want, line);
		failures++;
	}
}

/* Checks the whole text a rewrite makes. */
static void
expect_set(
	const char *text,
	const char *host,
	uint16_t port,
	const char *fingerprint,
	const char *want)
{
	char *out;
	size_t out_size;
	size_t size;
	size_t want_length;
	int error;
	int differs;
	int wrong;

	/* Rewrites and compares byte for byte. */
	size = 0U;
	if (text != NULL)
		size = strlen(text);

	/* Rewrites it into a new text. */
	out = NULL;
	out_size = 0U;
	error = rdp_known_set(text, size, host, port, fingerprint, &out, &out_size);

	/* The bytes are compared only when a text of the wanted length came. */
	wrong = 1;
	if (error == 0 && out != NULL) {
		want_length = strlen(want);
		if (out_size == want_length) {
			differs = memcmp(out, want, out_size + 1U);
			if (differs == 0)
				wrong = 0;
		}
	}

	/* A wrong text is shown beside the wanted one. */
	if (wrong != 0) {
		fprintf(stderr, "rdp-known: set %s:%u in '%s' gave %d '%s' (want '%s')\n",
			host, (unsigned)port, text == NULL ? "(none)" : text, error,
			out == NULL ? "" : out, want);
		failures++;
	}

	/* The new text goes. */
	free(out);
}

/* Which lines are read. */
static void
lines_used(
	void)
{
	/* No text, the same server, another port and another host. */
	expect_find(NULL, "h", 3389U, "", 0U);
	expect_find("", "h", 3389U, "", 0U);
	expect_find("h:3389 sha256:" FP_A "\n", "h", 3389U, FP_A, 1U);
	expect_find("h:3389 sha256:" FP_A "\n", "h", 3390U, "", 0U);
	expect_find("h:3389 sha256:" FP_A "\n", "g", 3389U, "", 0U);
	expect_find("hh:3389 sha256:" FP_A "\n", "h", 3389U, "", 0U);

	/* Case of the host, on both sides. */
	expect_find("Host.Example:3389 sha256:" FP_A "\n", "host.example", 3389U, FP_A, 1U);
	expect_find("host.example:3389 sha256:" FP_A "\n", "HOST.EXAMPLE", 3389U, FP_A, 1U);

	/* IPv6 is in brackets; without them the line is not used. */
	expect_find("[::1]:3389 sha256:" FP_A "\n", "::1", 3389U, FP_A, 1U);
	expect_find("[fe80::1%2]:3390 sha256:" FP_B "\n", "FE80::1%2", 3390U, FP_B, 1U);
	expect_find("::1:3389 sha256:" FP_A "\n", "::1", 3389U, "", 0U);
	expect_find("[h]:3389 sha256:" FP_A "\n", "h", 3389U, "", 0U);
	expect_find("[::1] 3389 sha256:" FP_A "\n", "::1", 3389U, "", 0U);

	/* Blanks, tabs and a comment after the digits. */
	expect_find(" \th:3389\tsha256:" FP_A "  # mine\n", "h", 3389U, FP_A, 1U);
	expect_find("h:3389 sha256:" FP_A " \t\n", "h", 3389U, FP_A, 1U);
	expect_find("h:3389 sha256:" FP_A "#mine\n", "h", 3389U, "", 0U);
	expect_find("h:3389 sha256:" FP_A " mine\n", "h", 3389U, "", 0U);
	expect_find("#h:3389 sha256:" FP_A "\n", "h", 3389U, "", 0U);

	/* Digits that are not 64 small hexadecimal ones. */
	expect_find("h:3389 sha256:0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef\n", "h", 3389U, "", 0U);
	expect_find("h:3389 sha256:123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n", "h", 3389U, "", 0U);
	expect_find("h:3389 sha256:00123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n", "h", 3389U, "", 0U);
	expect_find("h:3389 sha1:" FP_A "\n", "h", 3389U, "", 0U);

	/* Ports written another way. */
	expect_find("h:03389 sha256:" FP_A "\n", "h", 3389U, "", 0U);
	expect_find("h:68925 sha256:" FP_A "\n", "h", 3389U, "", 0U);
	expect_find("h: sha256:" FP_A "\n", "h", 3389U, "", 0U);
	expect_find("h sha256:" FP_A "\n", "h", 3389U, "", 0U);

	/* Both line endings, and a last line without one. */
	expect_find("x\r\nh:3389 sha256:" FP_A "\r\n", "h", 3389U, FP_A, 2U);
	expect_find("\n\nh:3389 sha256:" FP_A, "h", 3389U, FP_A, 3U);

	/* Of two lines of one server, the first is taken. */
	expect_find("g:1 sha256:" FP_B "\nh:3389 sha256:" FP_A "\nh:3389 sha256:" FP_B "\n", "h", 3389U, FP_A, 2U);
}

/* What a rewrite changes and keeps. */
static void
rewrites(
	void)
{
	/* An empty text, and a host written in small letters, IPv6 in brackets. */
	expect_set(NULL, "h", 3389U, FP_A, "h:3389 sha256:" FP_A "\n");
	expect_set("", "Host.Example", 13389U, FP_A, "host.example:13389 sha256:" FP_A "\n");
	expect_set("", "FE80::1", 3389U, FP_B, "[fe80::1]:3389 sha256:" FP_B "\n");

	/* A new server goes at the end, after a newline. */
	expect_set("# mine\n", "h", 3389U, FP_A, "# mine\nh:3389 sha256:" FP_A "\n");
	expect_set("g:1 sha256:" FP_B, "h", 3389U, FP_A, "g:1 sha256:" FP_B "\nh:3389 sha256:" FP_A "\n");

	/* Two lines of the server become one, in the first one's place; all else is kept byte for byte. */
	expect_set("# top\n  broken line\nh:3389 sha256:" FP_A " # old\nh:3389 sha256:ABC\ng:1 sha256:" FP_B "\n"
		   "H:3389 sha256:" FP_A "\n\th:3389 sha256:" FP_A "#x\n# end",
		   "h", 3389U, FP_B,
		   "# top\n  broken line\nh:3389 sha256:" FP_B "\nh:3389 sha256:ABC\ng:1 sha256:" FP_B "\n"
		   "\th:3389 sha256:" FP_A "#x\n# end");

	/* The replaced line keeps its ending, and a dropped last line leaves the one before whole. */
	expect_set("h:3389 sha256:" FP_A "\r\ng:1 sha256:" FP_B "\r\n", "h", 3389U, FP_B,
		   "h:3389 sha256:" FP_B "\r\ng:1 sha256:" FP_B "\r\n");
	expect_set("h:3389 sha256:" FP_A, "h", 3389U, FP_B, "h:3389 sha256:" FP_B);
	expect_set("h:3389 sha256:" FP_A "\nh:3389 sha256:" FP_B, "h", 3389U, FP_B, "h:3389 sha256:" FP_B "\n");
}

/* The inputs that are refused. */
static void
refusals(
	void)
{
	static const char *const hosts[] = { "", "a b", "a\tb", "a\nb", "a\x7f", "a#b", "[::1]", "a]" };
	char long_host[257];
	char found[RDP_KNOWN_FINGERPRINT];
	char *out;
	size_t out_size;
	size_t i;
	unsigned line;
	int errors[8];
	int find_error;
	int set_error;
	int error;
	int wrong;

	/* Hosts no line can name. */
	for (i = 0U; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
		out = NULL;
		find_error = rdp_known_find("", 0U, hosts[i], 1U, found, sizeof(found));
		set_error = rdp_known_set("", 0U, hosts[i], 1U, FP_A, &out, &out_size);
		line = rdp_known_line("", 0U, hosts[i], 1U);

		/* Each of the three refuses it. */
		if (find_error != EINVAL || set_error != EINVAL || line != 0U || out != NULL) {
			fprintf(stderr, "rdp-known: host %u was taken\n", (unsigned)i);
			failures++;
		}
	}

	/* 255 bytes are a host, 256 are not. */
	memset(long_host, 'h', sizeof(long_host));
	long_host[255] = '\0';
	error = rdp_known_find("", 0U, long_host, 1U, found, sizeof(found));
	if (error != 0) {
		fprintf(stderr, "rdp-known: a host of 255 bytes was refused\n");
		failures++;
	}

	/* One byte more than the longest host. */
	long_host[255] = 'h';
	long_host[256] = '\0';
	error = rdp_known_find("", 0U, long_host, 1U, found, sizeof(found));
	if (error != EINVAL) {
		fprintf(stderr, "rdp-known: a host of 256 bytes was taken\n");
		failures++;
	}

	/* A missing host, port 0, a small room and bad digits. */
	out = NULL;
	errors[0] = rdp_known_find("", 0U, NULL, 1U, found, sizeof(found));
	errors[1] = rdp_known_find("", 0U, "h", 0U, found, sizeof(found));
	errors[2] = rdp_known_find("", 0U, "h", 1U, found, sizeof(found) - 1U);
	errors[3] = rdp_known_set("", 0U, "h", 0U, FP_A, &out, &out_size);
	errors[4] = rdp_known_set("", 0U, "h", 1U, NULL, &out, &out_size);
	errors[5] = rdp_known_set("", 0U, "h", 1U, "abc", &out, &out_size);
	errors[6] = rdp_known_set("", 0U, "h", 1U, FP_A "0", &out, &out_size);
	errors[7] = rdp_known_set("", 0U, "h", 1U, "0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef", &out, &out_size);

	/* All of them are refused, and no text is made. */
	wrong = 0;
	for (i = 0U; i < sizeof(errors) / sizeof(errors[0]); i++) {
		if (errors[i] != EINVAL)
			wrong = 1;
	}

	/* One accepted argument fails the group. */
	if (wrong != 0 || out != NULL) {
		fprintf(stderr, "rdp-known: a bad argument was taken\n");
		failures++;
	}
}

/* The longest text read and written. */
static void
limits(
	void)
{
	static const char first[] = "h:1 sha256:" FP_A "\n";
	char found[RDP_KNOWN_FINGERPRINT];
	char *text;
	char *out;
	size_t out_size;
	size_t size;
	unsigned line;
	int error;
	int differs;
	int longer_error;

	/* A text of exactly the limit, its first line the server's. */
	size = RDP_KNOWN_FILE_MAX;
	text = (char *)malloc(size + 1U);
	if (text == NULL) {
		failures++;
		return;
	}

	/* The server's line first, then a comment to the end. */
	memset(text, '#', size + 1U);
	memcpy(text, first, sizeof(first) - 1U);

	/* It is read; one byte more is not. */
	error = rdp_known_find(text, size, "h", 1U, found, sizeof(found));
	differs = strcmp(found, FP_A);
	longer_error = rdp_known_find(text, size + 1U, "h", 1U, found, sizeof(found));
	line = rdp_known_line(text, size + 1U, "h", 1U);
	if (error != 0 || differs != 0 || longer_error != EFBIG || line != 0U) {
		fprintf(stderr, "rdp-known: the read limit is wrong\n");
		failures++;
	}

	/* Replacing a line by one as long stays within the limit; adding one does not. */
	out = NULL;
	error = rdp_known_set(text, size, "h", 1U, FP_B, &out, &out_size);
	if (error != 0 || out_size != size) {
		fprintf(stderr, "rdp-known: the full text was not rewritten\n");
		failures++;
	}

	/* The full text's rewrite goes. */
	free(out);

	/* Adding a line, or rewriting a longer text, is refused without a text. */
	out = NULL;
	error = rdp_known_set(text, size, "g", 1U, FP_B, &out, &out_size);
	longer_error = rdp_known_set(text, size + 1U, "h", 1U, FP_B, &out, &out_size);
	if (error != EFBIG || longer_error != EFBIG || out != NULL) {
		fprintf(stderr, "rdp-known: the write limit is wrong\n");
		failures++;
	}

	/* The long text goes. */
	free(text);
}

/* Texts of random pieces: nothing crashes, a set server is then found, and setting it again changes nothing. */
static void
random_texts(
	void)
{
	static const char *const pieces[] = {
		"h:3389", "[::1]:3389", "h", ":", "3389", "[", "]", " ", "\t", "#", "\n", "\r\n", "\r",
		"sha256:", FP_A, FP_B, "0", "G", "x"
	};
	char text[1024];
	char found[RDP_KNOWN_FINGERPRINT];
	char *exact;
	char *once;
	char *twice;
	size_t once_size;
	size_t twice_size;
	size_t length;
	size_t piece_length;
	const char *piece;
	const char *host;
	uint32_t count;
	uint32_t n;
	uint32_t i;
	uint32_t choice;
	int error;
	int differs;
	int wrong;

	/* Builds each text from pieces and single random bytes. */
	for (n = 0U; n < RANDOM_TEXTS; n++) {
		length = 0U;
		count = random_below(12U);
		for (i = 0U; i < count; i++) {
			choice = random_below((uint32_t)(sizeof(pieces) / sizeof(pieces[0])) + 1U);
			if (choice == sizeof(pieces) / sizeof(pieces[0])) {
				text[length] = (char)random_below(256U);
				length++;
				continue;
			}

			/* A piece as it is. */
			piece = pieces[choice];
			piece_length = strlen(piece);
			memcpy(text + length, piece, piece_length);
			length += piece_length;
		}

		/* The text is held in exactly its own length, so that a read past it is caught. */
		exact = (char *)malloc(length == 0U ? 1U : length);
		if (exact == NULL) {
			failures++;
			return;
		}

		/* The bytes in their own buffer. */
		memcpy(exact, text, length);
		host = "h";
		choice = random_below(2U);
		if (choice != 0U)
			host = "::1";

		/* Finds, rewrites and finds again. */
		(void)rdp_known_find(exact, length, host, 3389U, found, sizeof(found));
		(void)rdp_known_line(exact, length, host, 3389U);
		once = NULL;
		twice = NULL;
		error = rdp_known_set(exact, length, host, 3389U, FP_B, &once, &once_size);
		if (error == 0)
			error = rdp_known_find(once, once_size, host, 3389U, found, sizeof(found));

		/* The server set is found again. */
		if (error == 0)
			error = rdp_known_set(once, once_size, host, 3389U, FP_B, &twice, &twice_size);

		/* The second rewrite changes nothing; the texts are compared only when both came. */
		wrong = 1;
		if (error == 0 && once_size == twice_size) {
			differs = strcmp(found, FP_B);
			if (differs == 0) {
				differs = memcmp(once, twice, once_size);
				if (differs == 0)
					wrong = 0;
			}
		}

		/* A text not rewritten well is told by its number. */
		if (wrong != 0) {
			fprintf(stderr, "rdp-known: random text %u was not rewritten well\n", n);
			failures++;
		}

		/* The texts of this round go. */
		free(once);
		free(twice);
		free(exact);
		if (failures > 10U)
			return;
	}
}

/* A random number under the bound, from the fixed seed. */
static uint32_t
random_below(
	uint32_t bound)
{
	/* A linear congruential step; the high bits are the better ones. */
	random_state = random_state * 1103515245U + 12345U;

	/* Succeeded: a number under the bound. */
	return (random_state >> 16) % bound;
}
