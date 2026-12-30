/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writes file checksums and sizes (POSIX XCU cksum).
 *
 *	cksum [-a crc|sha256] [-c] [file...]
 *	sha256sum [-c] [file...]
 *
 * For each file (standard input for - or none) the CRC of POSIX XCU cksum
 * is written with the number of bytes and the name: the 32-bit CRC with
 * the polynomial 0x04C11DB7 of the bytes followed by their count in as
 * few bytes as it takes, least significant first, and complemented.
 * Standard input read without a file operand has no name.
 *
 * zedBSD also accepts -a sha256, which the installer uses: the SHA-256
 * digest in hexadecimal, two spaces and the name, with a backslash before
 * the digest and escapes in the name when the name holds a newline, a
 * carriage return or a backslash.  -a crc is the default.
 *
 * Started by the name sha256sum the program takes -a sha256 as its default
 * and no -a.  With -c (only for sha256) each file operand is a list of
 * such lines: the files they name are hashed again and the result of each
 * is written as "name: OK" or "name: FAILED", the same as the GNU
 * sha256sum writes.
 */

#include "userland/base/common/sha256.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* The size of the buffer the files are read through. */
#define CKSUM_BUFFER_SIZE 65536

/* The CRC polynomial of POSIX cksum. */
#define CKSUM_POLYNOMIAL 0x04c11db7UL

/* The length of a SHA-256 digest in bytes and in hexadecimal digits. */
#define CKSUM_DIGEST_BYTES 32
#define CKSUM_DIGEST_DIGITS 64

/* What one line of a list under -c came to. */
#define CHECK_SKIPPED 0
#define CHECK_BAD 1
#define CHECK_OK 2
#define CHECK_MISMATCH 3
#define CHECK_UNREADABLE 4

/*
 * The CRC of each byte value, for a byte at a time.
 *
 * It is filled once, before the first file, and only read after.
 */
static unsigned long cksum_table[256];

/*
 * The name the program was started by, for its messages.
 *
 * It is set at the start of main and only read after.
 */
static const char *program = "cksum";

/*
 * Whether the program was started by the name sha256sum.
 *
 * It is set at the start of main and only read after.
 */
static int program_is_sha256sum;

/*
 * Whether -a sha256 was given, or the program is sha256sum.
 *
 * It is set while the options are read and only read after.
 */
static int cksum_sha256;

/*
 * Whether -c was given.
 *
 * It is set while the options are read and only read after.
 */
static int cksum_check;

static int read_options(int argc, char **argv);
static void fill_table(void);
static int sum_operand(const char *path);
static int sum_crc(int input, const char *name);
static int sum_sha256(int input, const char *name);
static int digest_sha256(int input, const char *name, uint8_t digest[CKSUM_DIGEST_BYTES]);
static int name_needs_escape(const char *name);
static void write_name(const char *name);
static int check_list(const char *path);
static int check_line(char *line, int from_stdin);
static int unescape_name(char *name);
static int hex_value(int digit);
static void report_check_warnings(unsigned long bad, unsigned long unreadable, unsigned long mismatched);
static void write_warning(unsigned long count, const char *one, const char *many);
static int read_chunk(int input, unsigned char *buffer, size_t size, size_t *got);
static void usage(void);

/*
 * Runs cksum.
 */
int
main(
	int argc,
	char **argv)
{
	const char *slash;
	int first;
	int index;
	int failed;
	int status;

	/* The name the program was started by; sha256sum is cksum -a sha256. */
	if (argc > 0 && argv[0] != NULL) {
		slash = strrchr(argv[0], '/');
		if (slash != NULL)
			program = slash + 1;
		else
			program = argv[0];
	}
	status = strcmp(program, "sha256sum");
	if (status == 0)
		program_is_sha256sum = 1;

	/* Reads the options; the files follow. */
	first = read_options(argc, argv);
	fill_table();

	/* A list to check: each file is a list, standard input without files. */
	failed = 0;
	if (cksum_check) {
		if (first >= argc) {
			status = check_list("-");
			if (status != 0)
				failed = 1;
		}
		for (index = first; index < argc; index++) {
			status = check_list(argv[index]);
			if (status != 0)
				failed = 1;
		}
	} else if (first >= argc) {
		/* Standard input without files, with no name for a CRC. */
		if (cksum_sha256)
			status = sum_sha256(STDIN_FILENO, "-");
		else
			status = sum_crc(STDIN_FILENO, NULL);
		if (status != 0)
			failed = 1;
	} else {
		/* Each file; a failure is remembered and the rest go on. */
		for (index = first; index < argc; index++) {
			status = sum_operand(argv[index]);
			if (status != 0)
				failed = 1;
		}
	}

	/* A failed write is an error too. */
	fflush(stdout);
	status = ferror(stdout);
	if (status != 0) {
		fprintf(stderr, "%s: write error\n", program);
		return 1;
	}

	/* Reports whether any file could not be read or did not match. */
	if (failed)
		return 1;

	/* Succeeded: every file was summed or checked. */
	return 0;
}

/* Reads -a crc|sha256, -c and -- and returns the index of the first file. */
static int
read_options(
	int argc,
	char **argv)
{
	const char *optstring;
	int option;
	int compare;

	/* sha256sum takes only -c; cksum takes -a as well. */
	cksum_sha256 = 0;
	cksum_check = 0;
	optstring = "a:c";
	if (program_is_sha256sum) {
		optstring = "c";
		cksum_sha256 = 1;
	}

	/* -a names the algorithm, -c checks lists. */
	for (;;) {
		option = getopt(argc, argv, optstring);
		if (option == -1)
			break;
		if (option == 'c') {
			cksum_check = 1;
		} else if (option == 'a') {
			compare = strcmp(optarg, "sha256");
			if (compare == 0) {
				cksum_sha256 = 1;
			} else {
				compare = strcmp(optarg, "crc");
				if (compare != 0) {
					fprintf(stderr, "%s: unsupported algorithm: '%s'\n", program, optarg);
					exit(1);
				}
				cksum_sha256 = 0;
			}
		} else {
			usage();
		}
	}

	/* A list holds SHA-256 digests only. */
	if (cksum_check && !cksum_sha256) {
		fprintf(stderr, "%s: -c needs -a sha256\n", program);
		exit(1);
	}

	/* Reports where the files start. */
	return optind;
}

/* Fills the table of the CRC of each byte value. */
static void
fill_table(void)
{
	unsigned long crc;
	int value;
	int bit;

	/* Divides each byte, shifted to the top, by the polynomial. */
	for (value = 0; value < 256; value++) {
		crc = (unsigned long)value << 24;
		for (bit = 0; bit < 8; bit++) {
			if (crc & 0x80000000UL)
				crc = (crc << 1) ^ CKSUM_POLYNOMIAL;
			else
				crc <<= 1;
		}

		/* Keeps the remainder. */
		cksum_table[value] = crc & 0xffffffffUL;
	}
}

/* Opens one operand, - being standard input, and sums it. */
static int
sum_operand(
	const char *path)
{
	int descriptor;
	int status;
	int compare;

	/* - is standard input, named as given. */
	descriptor = STDIN_FILENO;
	compare = strcmp(path, "-");
	if (compare != 0) {
		descriptor = open(path, O_RDONLY);
		if (descriptor < 0) {
			fprintf(stderr, "%s: %s: %s\n", program, path, strerror(errno));
			return -1;
		}
	}

	/* Sums it by the chosen algorithm. */
	if (cksum_sha256)
		status = sum_sha256(descriptor, path);
	else
		status = sum_crc(descriptor, path);

	/* Closes a file that was opened. */
	if (descriptor != STDIN_FILENO)
		close(descriptor);
	if (status != 0)
		return -1;

	/* Succeeded: the file was summed. */
	return 0;
}

/* Writes the POSIX CRC, the size and the name of one input. */
static int
sum_crc(
	int input,
	const char *name)
{
	static unsigned char buffer[CKSUM_BUFFER_SIZE];
	unsigned long long length;
	unsigned long long remaining;
	unsigned long crc;
	const char *shown;
	size_t got;
	size_t index;
	int status;

	/* The CRC of the bytes. */
	shown = "standard input";
	if (name != NULL)
		shown = name;
	crc = 0;
	length = 0;
	for (;;) {
		status = read_chunk(input, buffer, sizeof(buffer), &got);
		if (status != 0) {
			fprintf(stderr, "%s: %s: %s\n", program, shown, strerror(errno));
			return -1;
		}

		/* The end of the input ends the sum. */
		if (got == 0)
			break;
		length += got;
		for (index = 0; index < got; index++)
			crc = ((crc << 8) ^ cksum_table[((crc >> 24) ^ buffer[index]) & 0xff]) & 0xffffffffUL;
	}

	/* Then the length, least significant byte first, as few as it takes. */
	for (remaining = length; remaining != 0; remaining >>= 8)
		crc = ((crc << 8) ^ cksum_table[((crc >> 24) ^ (remaining & 0xff)) & 0xff]) & 0xffffffffUL;
	crc = ~crc & 0xffffffffUL;

	/* The CRC, the size, and the name when there is one. */
	if (name != NULL)
		printf("%lu %llu %s\n", crc, length, name);
	else
		printf("%lu %llu\n", crc, length);
	return 0;
}

/* Writes the SHA-256 digest and the name of one input for -a sha256. */
static int
sum_sha256(
	int input,
	const char *name)
{
	uint8_t digest[CKSUM_DIGEST_BYTES];
	size_t index;
	int status;

	/* Hashes the bytes. */
	status = digest_sha256(input, name, digest);
	if (status != 0)
		return -1;

	/* A name with a byte to escape is marked by a backslash. */
	status = name_needs_escape(name);
	if (status)
		putchar('\\');

	/* The digest, two spaces and the name. */
	for (index = 0; index < sizeof(digest); index++)
		printf("%02x", (unsigned)digest[index]);
	fputs("  ", stdout);
	write_name(name);

	/* Ends the line. */
	putchar('\n');

	/* Succeeded: the digest was written. */
	return 0;
}

/* Hashes the bytes of one input and keeps the digest; reports a read error. */
static int
digest_sha256(
	int input,
	const char *name,
	uint8_t digest[CKSUM_DIGEST_BYTES])
{
	static unsigned char buffer[CKSUM_BUFFER_SIZE];
	struct command_sha256_context context;
	size_t got;
	int status;

	/* Hashes the bytes. */
	command_sha256_init(&context);
	for (;;) {
		status = read_chunk(input, buffer, sizeof(buffer), &got);
		if (status != 0) {
			fflush(stdout);
			fprintf(stderr, "%s: %s: %s\n", program, name, strerror(errno));
			return -1;
		}

		/* The end of the input ends the hash. */
		if (got == 0)
			break;
		status = command_sha256_update(&context, buffer, got);
		if (status != 0) {
			fflush(stdout);
			fprintf(stderr, "%s: %s: %s\n", program, name, strerror(status));
			return -1;
		}
	}

	/* Finishes the digest. */
	command_sha256_final(&context, digest);

	/* Succeeded: the digest is kept. */
	return 0;
}

/* Tells whether a name holds a newline, a carriage return or a backslash, which are escaped. */
static int
name_needs_escape(
	const char *name)
{
	const char *found;

	/* Any of the three marks the name. */
	found = strpbrk(name, "\n\r\\");
	if (found != NULL)
		return 1;

	/* None: the name is written as it is. */
	return 0;
}

/* Writes a name, a newline as \n, a carriage return as \r and a backslash as \\. */
static void
write_name(
	const char *name)
{
	const char *cursor;

	/* Escapes the bytes the digest line would be taken wrongly by. */
	for (cursor = name; *cursor != '\0'; cursor++) {
		if (*cursor == '\n')
			fputs("\\n", stdout);
		else if (*cursor == '\r')
			fputs("\\r", stdout);
		else if (*cursor == '\\')
			fputs("\\\\", stdout);
		else
			putchar(*cursor);
	}
}

/*
 * Checks the files a list names; - is standard input.
 *
 * Returns 0 when the list was read, held at least one proper line and every
 * file it names matched, and -1 otherwise.  Lines of no form alone do not
 * fail the list; they are told of after it.
 */
static int
check_list(
	const char *path)
{
	char *line;
	size_t capacity;
	ssize_t length;
	const char *shown;
	FILE *list;
	unsigned long proper;
	unsigned long bad;
	unsigned long unreadable;
	unsigned long mismatched;
	int outcome;
	int compare;
	int from_stdin;
	int failed;

	/* The list is the file, or standard input. */
	shown = path;
	list = stdin;
	from_stdin = 0;
	compare = strcmp(path, "-");
	if (compare == 0) {
		from_stdin = 1;
		shown = "standard input";
	} else {
		list = fopen(path, "r");
		if (list == NULL) {
			fflush(stdout);
			fprintf(stderr, "%s: %s: %s\n", program, path, strerror(errno));
			return -1;
		}
	}

	/* Each line of the list. */
	line = NULL;
	capacity = 0;
	proper = 0;
	bad = 0;
	unreadable = 0;
	mismatched = 0;
	for (;;) {
		length = getline(&line, &capacity, list);
		if (length < 0)
			break;

		/* The newline (and a carriage return before it) is not part of the line. */
		if (length > 0 && line[length - 1] == '\n')
			line[--length] = '\0';
		if (length > 0 && line[length - 1] == '\r')
			line[--length] = '\0';
		outcome = check_line(line, from_stdin);
		if (outcome == CHECK_BAD) {
			bad++;
		} else if (outcome != CHECK_SKIPPED) {
			proper++;
			if (outcome == CHECK_MISMATCH)
				mismatched++;
			else if (outcome == CHECK_UNREADABLE)
				unreadable++;
		}
	}
	free(line);

	/* A list that could not be read to its end checked only a part of it: it fails. */
	failed = ferror(list);
	if (list != stdin)
		fclose(list);
	if (failed) {
		fflush(stdout);
		fprintf(stderr, "%s: %s: read error\n", program, shown);
		return -1;
	}

	/* A list with no proper line checks nothing, and its bad lines are not counted. */
	if (proper == 0) {
		fflush(stdout);
		fprintf(stderr, "%s: %s: no properly formatted checksum lines found\n", program, shown);
		return -1;
	}

	/* What the list came to is told after it, before the next one. */
	report_check_warnings(bad, unreadable, mismatched);
	if (unreadable != 0 || mismatched != 0)
		return -1;

	/* Succeeded: every file the list names matched. */
	return 0;
}

/*
 * Checks the file one line of a list names and writes what it came to.
 *
 * A line is a digest of 64 hexadecimal digits, a space, a space or *, and the
 * name; a backslash before the digest means that the name is escaped.  Blanks
 * before all of it are passed over.  The name - is standard input, which a
 * list that is itself standard input cannot name.
 */
static int
check_line(
	char *line,
	int from_stdin)
{
	uint8_t expected[CKSUM_DIGEST_BYTES];
	uint8_t digest[CKSUM_DIGEST_BYTES];
	char *start;
	char *name;
	int input;
	int escaped;
	int high;
	int low;
	int index;
	int status;
	int compare;
	int opened;

	/* A blank line and a comment hold nothing to check. */
	if (line[0] == '\0' || line[0] == '#')
		return CHECK_SKIPPED;

	/* Blanks may come first. */
	start = line;
	while (*start == ' ' || *start == '\t')
		start++;

	/* A backslash first means that the name is escaped. */
	escaped = 0;
	if (*start == '\\') {
		escaped = 1;
		start++;
	}

	/* The digest: 64 hexadecimal digits, in either case. */
	for (index = 0; index < CKSUM_DIGEST_BYTES; index++) {
		high = hex_value((unsigned char)start[index * 2]);
		if (high < 0)
			return CHECK_BAD;
		low = hex_value((unsigned char)start[index * 2 + 1]);
		if (low < 0)
			return CHECK_BAD;
		expected[index] = (unsigned char)(high * 16 + low);
	}

	/* Then a space, a space or the * of binary mode, and a name. */
	if (start[CKSUM_DIGEST_DIGITS] != ' ')
		return CHECK_BAD;
	if (start[CKSUM_DIGEST_DIGITS + 1] != ' ' && start[CKSUM_DIGEST_DIGITS + 1] != '*')
		return CHECK_BAD;
	name = start + CKSUM_DIGEST_DIGITS + 2;
	if (name[0] == '\0')
		return CHECK_BAD;
	if (escaped) {
		status = unescape_name(name);
		if (status != 0)
			return CHECK_BAD;
	}

	/* The file the name gives; - is standard input. */
	opened = 0;
	input = STDIN_FILENO;
	compare = strcmp(name, "-");
	if (compare == 0 && from_stdin)
		return CHECK_BAD;
	if (compare != 0) {
		input = open(name, O_RDONLY);
		if (input < 0) {
			fflush(stdout);
			fprintf(stderr, "%s: %s: %s\n", program, name, strerror(errno));
			status = name_needs_escape(name);
			if (status)
				putchar('\\');
			write_name(name);
			fputs(": FAILED open or read\n", stdout);
			return CHECK_UNREADABLE;
		}
		opened = 1;
	}

	/* Hashes it; a read error was told of already. */
	status = digest_sha256(input, name, digest);
	if (opened)
		close(input);
	if (status != 0) {
		status = name_needs_escape(name);
		if (status)
			putchar('\\');
		write_name(name);
		fputs(": FAILED open or read\n", stdout);
		return CHECK_UNREADABLE;
	}

	/* The result is named as the list names the file, escaped as it is. */
	status = name_needs_escape(name);
	if (status)
		putchar('\\');
	write_name(name);
	compare = memcmp(digest, expected, sizeof(digest));
	if (compare != 0) {
		fputs(": FAILED\n", stdout);
		return CHECK_MISMATCH;
	}
	fputs(": OK\n", stdout);

	/* Succeeded: the digest matches. */
	return CHECK_OK;
}

/* Turns \n, \r and \\ in an escaped name back; any other backslash is an error. */
static int
unescape_name(
	char *name)
{
	char *from;
	char *to;

	/* Rewrites the name in place, which only gets shorter. */
	from = name;
	to = name;
	while (*from != '\0') {
		if (*from != '\\') {
			*to = *from;
			from++;
			to++;
			continue;
		}

		/* A backslash is followed by n, r or a backslash. */
		if (from[1] == 'n')
			*to = '\n';
		else if (from[1] == 'r')
			*to = '\r';
		else if (from[1] == '\\')
			*to = '\\';
		else
			return -1;
		from += 2;
		to++;
	}
	*to = '\0';

	/* Succeeded: the name is as it was before it was escaped. */
	return 0;
}

/* The value of a hexadecimal digit, or -1 when it is not one. */
static int
hex_value(
	int digit)
{
	/* Digits and letters in either case. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Writes what one list came to, as the GNU sha256sum does. */
static void
report_check_warnings(
	unsigned long bad,
	unsigned long unreadable,
	unsigned long mismatched)
{
	/* The results written so far come before what is told of them. */
	fflush(stdout);

	/* Lines of no form, files that could not be read, digests that differ. */
	if (bad != 0)
		write_warning(bad, "line is improperly formatted", "lines are improperly formatted");
	if (unreadable != 0)
		write_warning(unreadable, "listed file could not be read", "listed files could not be read");
	if (mismatched != 0)
		write_warning(mismatched, "computed checksum did NOT match", "computed checksums did NOT match");
}

/* Writes one warning, with the form for one or the form for many. */
static void
write_warning(
	unsigned long count,
	const char *one,
	const char *many)
{
	const char *text;

	/* One is told in the singular. */
	text = many;
	if (count == 1)
		text = one;
	fprintf(stderr, "%s: WARNING: %lu %s\n", program, count, text);
}

/* Reads one chunk, retrying after an interruption; got 0 is the end. */
static int
read_chunk(
	int input,
	unsigned char *buffer,
	size_t size,
	size_t *got)
{
	ssize_t count;

	/* Reads, retrying an interrupted read. */
	for (;;) {
		count = read(input, buffer, size);
		if (count >= 0)
			break;
		if (errno != EINTR)
			return -1;
	}

	/* Succeeded: the chunk, or the end. */
	*got = (size_t)count;
	return 0;
}

/* Writes the usage message and exits with an error status. */
static void
usage(void)
{
	/* Names the POSIX form and the extension. */
	if (program_is_sha256sum)
		fprintf(stderr, "usage: sha256sum [-c] [file...]\n");
	else
		fprintf(stderr, "usage: cksum [-a crc|sha256] [-c] [file...]\n");
	exit(1);
}
