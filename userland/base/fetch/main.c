/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fetch program: retrieves one file over HTTP/1.1 (RFC 9112), plain or
 * over TLS (https, RFC 9110 section 4.2.2), and follows redirections.  With
 * -T it sends a file instead, with PUT (RFC 9110 section 9.3.4): the file's
 * bytes as they are, with a Content-Length, and a PUT is not redirected.
 *
 * With -A s3[:REGION] a request is signed with AWS Signature Version 4
 * (sigv4.c), for an S3 compatible store.  The credentials are read from the
 * environment (AWS_ACCESS_KEY_ID, AWS_SECRET_ACCESS_KEY and, if there is
 * one, AWS_SESSION_TOKEN) and never from the command line, where another
 * user's ps would show them.
 *
 * With -H 'Field: value' a request carries one more header field (at most
 * MAX_USER_HEADERS of them), after the built-in ones and outside the
 * signature; it is sent only to the host of the URL given on the command
 * line, not to another host a redirection leads to.  With -D file the status
 * line and the header fields of the last response read are written to the
 * file, with each line ended by a line feed and not CR LF, whatever the
 * status was.
 *
 * TLS is libssl-compat and libcrypto-compat, zedBSD's own TLS libraries
 * with OpenSSL 3.5's API, which the program links.  A connection is TLS
 * 1.2 or later.  The server's chain is verified against the system's roots
 * (/etc/ssl/cert.pem, from the ca-certificates package) and any CA file
 * given with -C, and the certificate's name against the host of the URL
 * (RFC 9110 section 4.3.4, RFC 6125); a server that does not verify is
 * refused before the request is sent.  The host name is sent with SNI
 * (RFC 6066 section 3) unless it is an address literal, which SNI does not
 * carry.
 *
 * A body read to the end of the connection must end with the server's
 * close_notify over TLS (RFC 8446 section 6.1), as an end without it may
 * be a body cut short; a body with a length or chunks does not wait for
 * the end.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <compat/ssl/ssl.h>

#include "include/kern/os-name.h"
#include "userland/base/fetch/sigv4.h"

/* The size of the buffer a response is read through. */
#define BUFFER_SIZE		16384U

/* The most redirections followed for one URL. */
#define MAX_REDIRECTS		5

/* The longest URL, with its terminator. */
#define URL_MAX			1536U

/* The well-known port of http (RFC 9110 section 4.2.1). */
#define HTTP_PORT		80U

/* The well-known port of https (RFC 9110 section 4.2.2). */
#define HTTPS_PORT		443U

/* The file of the system's roots, which the ca-certificates package installs. */
#define SYSTEM_ROOTS_FILE	"/etc/ssl/cert.pem"

/* The size of the header lines a signature adds to a request. */
#define EXTRA_HEADERS_MAX	4096U

/* The most header fields -H adds to a request. */
#define MAX_USER_HEADERS	8U

/* The longest header field -H takes, without its terminator. */
#define USER_HEADER_MAX		1024U

/* The most of the body of a refused PUT that is shown. */
#define FAILURE_BODY_MAX	4096U

/* The region a signature names when -A gives none: R2's. */
#define DEFAULT_REGION		"auto"

/* How the end of a response body is known (RFC 9112 section 6.3). */
enum body_framing {
	BODY_TO_EOF,
	BODY_LENGTH,
	BODY_CHUNKED
};

/*
 * One URL taken apart: whether it is https, the host, the port and the
 * path with its query.  It lives as long as the one request made to it.
 */
struct url {
	int secure;
	char host[256];
	char path[1024];
	unsigned port;
};

/*
 * One connection to a server: its socket and, for https, its TLS state.
 * It is opened for one request and closed when the response is read.
 */
struct connection {
	int fd;
	SSL *ssl;
	const char *host;
};

/*
 * The file a PUT sends: its descriptor, how many bytes of it are sent and,
 * when the request is signed, their SHA-256 in hexadecimal.  It is opened
 * once for the one request and closed after it.
 */
struct upload {
	int fd;
	unsigned long long size;
	char hash[SIGV4_HASH_SIZE];
};

/*
 * The buffer a response is read through, byte by byte for the head and
 * in runs for the body.  It belongs to the connection it reads.
 */
struct reader {
	struct connection *connection;
	unsigned char data[BUFFER_SIZE];
	size_t position;
	size_t length;
};

/*
 * What the head of a response says: the status, how the body ends and
 * its length.  Filled by read_head for one response.
 */
struct response_head {
	int status;
	enum body_framing framing;
	unsigned long long content_length;
};

/* Set by -q: the URLs being fetched are not shown. */
static int quiet;

/* Set by -v: the status line and the header fields are shown. */
static int verbose;

/* The CA file given with -C, trusted besides the system's roots, or NULL; set before the first connection. */
static const char *ca_file;

/* The file given with -T, which is sent with PUT, or NULL for a GET; set before the first connection. */
static const char *upload_name;

/* Set by -A: each request is signed with AWS Signature Version 4. */
static int sign_enabled;

/* The region of the credential scope, from -A s3:REGION; set when sign_enabled is. */
static const char *sign_region;

/*
 * The credentials of a signature, which point into the environment, so
 * that no copy of the secret key is made here.  They are read once before
 * the first request, and only when sign_enabled is set; the token is NULL
 * when there is none.
 */
static const char *sign_access_key;
static const char *sign_secret_key;
static const char *sign_token;

/* The header fields of -H, in the order given, which point into the argument vector; user_header_count is how many. */
static const char *user_headers[MAX_USER_HEADERS];
static unsigned user_header_count;

/* The file given with -D, which receives the head of each response, or NULL; set before the first connection. */
static const char *header_name;

/* The descriptor of header_name once it is opened, or -1 while there is none; set before the first connection. */
static int header_fd = -1;

/* Whether the file of -D is a regular file, which can be cut and rewound for each response; set when it is opened. */
static int header_regular;

/*
 * The TLS context every https connection is made from (the roots and the
 * settings), made at the first https URL and kept for the program's life;
 * NULL before then.
 */
static SSL_CTX *tls_context;

static void usage(void);
static int read_options(int argc, char **argv, const char **output_name, const char **url);
static int read_sign_option(const char *text);
static int check_header(const char *text);
static int is_token_character(int c);
static int is_forbidden_header(const char *name, size_t length);
static int same_file(const char *left, const char *right);
static int open_header_file(void);
static int close_header_file(void);
static int record_head_start(void);
static int record_head_line(const char *line);
static int format_user_headers(char *text, size_t capacity);
static int is_same_origin(const struct url *left, const struct url *right);
static int load_credentials(void);
static const char *default_output(const char *url);
static int run_upload(const char *url_text);
static int fetch_once(const char *url_text, const char *origin_text, int output, char redirect[URL_MAX], const struct upload *upload);
static int make_authority(const struct url *url, char *authority, size_t capacity);
static int sign_headers(const struct url *url, const char *method, const struct upload *upload, char *extra, size_t capacity);
static int send_request(struct connection *connection, const struct url *url, const char *method, const char *extra, const struct upload *upload, int with_user_headers);
static int send_body(struct connection *connection, const struct upload *upload);
static void report_put_failure(struct reader *reader, const struct response_head *head);
static size_t read_body_text(struct reader *reader, const struct response_head *head, char *text, size_t capacity);
static int read_head(struct reader *reader, const struct url *url, struct response_head *head, char redirect[URL_MAX]);
static int read_field(char *line, const struct url *url, struct response_head *head, char redirect[URL_MAX]);
static int parse_url(const char *text, struct url *url);
static int parse_port(const char *text, size_t length, unsigned *port);
static int connect_server(const struct url *url);
static int tls_make_context(void);
static int tls_start(struct connection *connection, const struct url *url);
static int is_address_literal(const char *host);
static void tls_report(const char *what, const struct connection *connection, int result);
static void connection_close(struct connection *connection);
static int connection_send(struct connection *connection, const void *buffer, size_t length);
static int connection_receive(struct connection *connection, void *buffer, size_t capacity, size_t *count);
static int reader_line(struct reader *reader, char *line, size_t capacity, int *truncated);
static int reader_byte(struct reader *reader);
static int reader_fill(struct reader *reader);
static int equal_case(const char *left, const char *right);
static int ascii_lower(int c);
static int is_redirection(int status);
static int make_redirect(const struct url *base, const char *location, char *result, size_t capacity);
static int write_origin(const struct url *base, char *result, size_t capacity);
static int copy_chunked(struct reader *reader, int output);
static int copy_count(struct reader *reader, int output, unsigned long long remaining);
static int write_all(int fd, const void *buffer, size_t length);
static int copy_to_eof(struct reader *reader, int output);

/*
 * Runs the fetch command:
 * fetch [-qv] [-C cafile] [-A s3[:region]] [-H field]... [-D file] [-o file|-] URL
 * or fetch [-qv] [-C cafile] [-A s3[:region]] [-H field]... [-D file] -T file URL.
 */
int
main(
	int argc,
	char **argv)
{
	const char *output_name;
	const char *url;
	const char *target;
	char current[URL_MAX];
	char redirect[URL_MAX];
	size_t length;
	int to_standard_output;
	int output;
	int result;
	int redirects;
	int closed;
	int error;
	int head_closed;
	int same;

	/* Starts with no output name, URL or descriptor, and no redirect followed yet. */
	output_name = NULL;
	url = NULL;
	output = -1;
	redirects = 0;

	/* Reads the options and the one URL. */
	error = read_options(argc, argv, &output_name, &url);
	if (error != 0) {
		usage();
		return 2;
	}

	/* A PUT writes no output file, which would be the very file sent when the URL ends with its name. */
	if (upload_name != NULL && output_name != NULL) {
		fprintf(stderr, "fetch: -T and -o cannot be used together\n");
		usage();
		return 2;
	}

	/* Refuses a URL longer than any this program keeps. */
	length = strlen(url);
	if (length >= sizeof(current)) {
		usage();
		return 2;
	}

	/* Names the output after the last part of the URL when -o is not given. */
	if (upload_name == NULL && output_name == NULL)
		output_name = default_output(url);

	/* Reads the credentials of a signature, so that a request is not begun without them. */
	if (sign_enabled) {
		error = load_credentials();
		if (error != 0)
			return 1;
	}

	/* The header file must not be the file that is sent or the one that is written, which it would cut or fill with heads. */
	if (header_name != NULL) {
		target = output_name;
		if (upload_name != NULL)
			target = upload_name;
		if (target[0] != '-' || target[1] != '\0') {
			same = same_file(header_name, target);
			if (same) {
				fprintf(stderr, "fetch: -D names the same file as the one sent or written\n");
				usage();
				return 2;
			}
		}
	}

	/*
	 * A server that closes first must not end the program with SIGPIPE on
	 * the close_notify written after the body: a write to a closed socket
	 * fails with EPIPE instead.
	 */
	(void)signal(SIGPIPE, SIG_IGN);

	/* Opens the file of -D, which is left empty if no response is read. */
	if (header_name != NULL) {
		error = open_header_file();
		if (error != 0)
			return 1;
	}

	/* Sends the file of -T, which is the whole of a PUT. */
	if (upload_name != NULL) {
		result = run_upload(url);

		/* Closes the header file; a failed close loses the heads. */
		head_closed = close_header_file();
		if (result != 0)
			return 1;
		if (head_closed != 0)
			return 1;

		/* Succeeded: the file is sent. */
		return 0;
	}

	/* Opens the output, - being the standard output. */
	to_standard_output = 0;
	if (output_name[0] == '-' && output_name[1] == '\0')
		to_standard_output = 1;
	if (to_standard_output) {
		output = STDOUT_FILENO;
	} else {
		output = open(output_name, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		if (output < 0) {
			fprintf(stderr, "fetch: cannot create %s: %s\n", output_name, strerror(errno));
			(void)close_header_file();
			return 1;
		}
	}

	/* Fetches the URL and each one it redirects to, up to MAX_REDIRECTS of them. */
	memcpy(current, url, length + 1U);
	for (;;) {
		/* Shows the URL being fetched. */
		if (!quiet)
			fprintf(stderr, "fetch: %s\n", current);

		/* Fetches it: 0 is the body written, 1 a redirection, -1 a failure. */
		result = fetch_once(current, url, output, redirect, NULL);
		if (result != 1)
			break;

		/* Refuses a chain of redirections longer than MAX_REDIRECTS. */
		redirects++;
		if (redirects > MAX_REDIRECTS) {
			fprintf(stderr, "fetch: too many redirects\n");
			result = -1;
			break;
		}

		/* The next URL is the one the server named. */
		memcpy(current, redirect, sizeof(current));
	}

	/* Closes the header file; a failed close loses the heads. */
	head_closed = close_header_file();
	if (head_closed != 0)
		result = -1;

	/* Closes the output; a failed close loses the file. */
	if (!to_standard_output) {
		closed = close(output);
		if (closed != 0)
			result = -1;
	}

	/* Leaves no partial file behind a failure. */
	if (result != 0 && !to_standard_output)
		(void)unlink(output_name);

	/* Reports a failure. */
	if (result != 0)
		return 1;

	/* Succeeded: the file is written. */
	return 0;
}

/* Shows how the command is used. */
static void
usage(void)
{
	/* The synopsis. */
	fprintf(stderr, "usage: fetch [-qv] [-C cafile] [-A s3[:region]] [-H field]... [-D file] [-o file|-] URL\n");
	fprintf(stderr, "       fetch [-qv] [-C cafile] [-A s3[:region]] [-H field]... [-D file] -T file URL\n");
}

/* Reads the options and the one URL; returns 0, or -1 for a usage error. */
static int
read_options(
	int argc,
	char **argv,
	const char **output_name,
	const char **url)
{
	const char *argument;
	int index;
	int error;

	/* Takes each argument in turn. */
	for (index = 1; index < argc; index++) {
		argument = argv[index];

		/* The URL: the one argument that is not an option. */
		if (argument[0] != '-') {
			if (*url != NULL)
				return -1;
			*url = argument;
			continue;
		}

		/* An option is one letter after the hyphen. */
		if (argument[1] == '\0' || argument[2] != '\0')
			return -1;

		/* Sets what the option says. */
		switch (argument[1]) {
		case 'q':
			/* The URLs are not shown. */
			quiet = 1;
			break;
		case 'v':
			/* The response heads are shown. */
			verbose = 1;
			break;
		case 'o':
			/* The output file, or - for the standard output. */
			index++;
			if (index >= argc)
				return -1;
			*output_name = argv[index];
			break;
		case 'C':
			/* A CA file trusted besides the system's roots. */
			index++;
			if (index >= argc)
				return -1;
			ca_file = argv[index];
			break;
		case 'T':
			/* The file to send with PUT. */
			index++;
			if (index >= argc)
				return -1;
			upload_name = argv[index];
			break;
		case 'A':
			/* Signs the requests: the service and region. */
			index++;
			if (index >= argc)
				return -1;
			error = read_sign_option(argv[index]);
			if (error != 0)
				return -1;
			break;
		case 'H':
			/* A header field added to each request. */
			index++;
			if (index >= argc)
				return -1;
			error = check_header(argv[index]);
			if (error != 0)
				return -1;
			if (user_header_count >= MAX_USER_HEADERS) {
				fprintf(stderr, "fetch: -H is given at most %u times\n", MAX_USER_HEADERS);
				return -1;
			}
			user_headers[user_header_count] = argv[index];
			user_header_count++;
			break;
		case 'D':
			/* The file the heads of the responses are written to. */
			index++;
			if (index >= argc)
				return -1;
			if (argv[index][0] == '-' && argv[index][1] == '\0') {
				fprintf(stderr, "fetch: -D needs a file name, not -\n");
				return -1;
			}
			header_name = argv[index];
			break;
		default:
			/* An option this program does not know. */
			return -1;
		}
	}

	/* Refuses a missing URL. */
	if (*url == NULL)
		return -1;

	/* Succeeded: the options are set. */
	return 0;
}

/*
 * Reads the argument of -A: "s3", or "s3:REGION" to name the region.
 * Only the S3 service is signed.  Returns 0, or -1 for one that is not
 * understood (reported).
 */
static int
read_sign_option(
	const char *text)
{
	int different;
	int valid;

	/* The service, which is s3. */
	different = strncmp(text, "s3", 2);
	if (different != 0) {
		fprintf(stderr, "fetch: -A takes s3 or s3:region\n");
		return -1;
	}

	/* No region: the default one. */
	if (text[2] == '\0') {
		sign_region = DEFAULT_REGION;
		sign_enabled = 1;
		return 0;
	}

	/* Anything but a colon after s3 names another service. */
	if (text[2] != ':') {
		fprintf(stderr, "fetch: -A takes s3 or s3:region\n");
		return -1;
	}

	/* The region, which becomes a part of the credential scope and so must be a plain name. */
	valid = sigv4_valid_region(text + 3);
	if (!valid) {
		fprintf(stderr, "fetch: -A has a bad region name\n");
		return -1;
	}

	/* Succeeded: the requests are signed for this region. */
	sign_region = text + 3;
	sign_enabled = 1;
	return 0;
}

/*
 * Tells whether a character may be in the name of a header field: a token
 * character (RFC 9110 section 5.6.2), a letter, a digit or one of
 * ! # $ % & ' * + - . ^ _ ` | ~
 */
static int
is_token_character(
	int c)
{
	/* A letter or a digit. */
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c >= '0' && c <= '9')
		return 1;

	/* Any of the punctuation marks that a token allows. */
	if (c != '\0' && strchr("!#$%&'*+-.^_`|~", c) != NULL)
		return 1;

	/* Anything else ends a token. */
	return 0;
}

/*
 * Tells whether a header name is one that -H may not set, because the
 * program sends it itself or because it frames the message or carries the
 * credentials: Host, Content-Length, Authorization, Transfer-Encoding and
 * Connection in any case, and every x-amz- field, which the signature of
 * -A owns.
 */
static int
is_forbidden_header(
	const char *name,
	size_t length)
{
	static const char *const reserved[] = {
		"host",
		"content-length",
		"authorization",
		"transfer-encoding",
		"connection"
	};
	char lower[32];
	size_t index;
	size_t position;
	int different;

	/* A name too long to be any of the reserved ones is compared by its start for x-amz-. */
	for (position = 0; position < length && position < sizeof(lower) - 1U; position++)
		lower[position] = (char)ascii_lower((unsigned char)name[position]);
	lower[position] = '\0';

	/* The fields of the signature. */
	different = strncmp(lower, "x-amz-", 6);
	if (different == 0)
		return 1;

	/* The reserved names, which must match in full. */
	for (index = 0; index < sizeof(reserved) / sizeof(reserved[0]); index++) {
		if (strlen(reserved[index]) != length)
			continue;
		different = strcmp(lower, reserved[index]);
		if (different == 0)
			return 1;
	}

	/* A name that may be set. */
	return 0;
}

/*
 * Checks a header field given with -H, "Name: value": the name must be a
 * token (RFC 9110 section 5.6.2) that is not one the program owns, and the
 * value must hold no control character but a tab, so that no line break
 * can start a second field.  Returns 0, or -1 for one that is refused
 * (reported).
 */
static int
check_header(
	const char *text)
{
	const char *colon;
	const char *cursor;
	size_t length;
	int forbidden;
	int token;
	int c;

	/* The field is a name, a colon and a value. */
	colon = strchr(text, ':');
	if (colon == NULL) {
		fprintf(stderr, "fetch: -H needs a field of the form 'Name: value'\n");
		return -1;
	}

	/* The name is not empty. */
	length = (size_t)(colon - text);
	if (length == 0) {
		fprintf(stderr, "fetch: -H has an empty field name\n");
		return -1;
	}

	/* The whole field fits in what is kept for it. */
	if (strlen(text) > USER_HEADER_MAX) {
		fprintf(stderr, "fetch: -H field is longer than %u bytes\n", USER_HEADER_MAX);
		return -1;
	}

	/* The name is made of token characters, which a space, a tab or a control character is not. */
	for (cursor = text; cursor < colon; cursor++) {
		token = is_token_character((unsigned char)*cursor);
		if (!token) {
			fprintf(stderr, "fetch: -H has a bad character in the field name\n");
			return -1;
		}
	}

	/* The program's own fields, and the signature's, are not to be set. */
	forbidden = is_forbidden_header(text, length);
	if (forbidden) {
		fprintf(stderr, "fetch: -H may not set %.*s\n", (int)length, text);
		return -1;
	}

	/* The value holds no line break or other control character, which could end the field and start another. */
	for (cursor = colon + 1; *cursor != '\0'; cursor++) {
		c = (unsigned char)*cursor;
		if ((c < 0x20 && c != '\t') || c == 0x7f) {
			fprintf(stderr, "fetch: -H has a control character in the value\n");
			return -1;
		}
	}

	/* Succeeded: the field can be sent as it is. */
	return 0;
}

/* Writes the fields of -H into text, each ended by CR LF; returns 0, or -1 when they do not fit. */
static int
format_user_headers(
	char *text,
	size_t capacity)
{
	size_t used;
	size_t length;
	unsigned index;

	/* Appends each field in the order given. */
	used = 0;
	for (index = 0; index < user_header_count; index++) {
		length = strlen(user_headers[index]);
		if (used + length + 3U > capacity)
			return -1;
		memcpy(text + used, user_headers[index], length);
		used += length;
		text[used] = '\r';
		text[used + 1U] = '\n';
		used += 2U;
	}

	/* Ends the text. */
	text[used] = '\0';

	/* Succeeded: the fields are in text. */
	return 0;
}

/* Tells whether two URLs name the same scheme, host and port, which is what a redirection that stays on its server keeps. */
static int
is_same_origin(
	const struct url *left,
	const struct url *right)
{
	int equal;

	/* The scheme. */
	if (left->secure != right->secure)
		return 0;

	/* The port. */
	if (left->port != right->port)
		return 0;

	/* The host, whose case does not matter. */
	equal = equal_case(left->host, right->host);
	if (!equal)
		return 0;

	/* The same server. */
	return 1;
}

/* Tells whether two path names are the same existing file, by the device and inode they resolve to. */
static int
same_file(
	const char *left,
	const char *right)
{
	struct stat left_info;
	struct stat right_info;
	int error;

	/* A name that does not exist is no file at all, so it cannot be the same. */
	error = stat(left, &left_info);
	if (error != 0)
		return 0;
	error = stat(right, &right_info);
	if (error != 0)
		return 0;

	/* The same device and the same inode are the same file. */
	if (left_info.st_dev != right_info.st_dev)
		return 0;
	if (left_info.st_ino != right_info.st_ino)
		return 0;

	/* One file under two names. */
	return 1;
}

/* Opens the file of -D and empties it, so that it is there even when no response is read; returns 0, or -1 (reported). */
static int
open_header_file(void)
{
	struct stat info;
	int error;

	/* Creates it without cutting it yet, as nothing has been checked about the file but its name. */
	header_fd = open(header_name, O_WRONLY | O_CREAT, 0666);
	if (header_fd < 0) {
		fprintf(stderr, "fetch: cannot create %s: %s\n", header_name, strerror(errno));
		return -1;
	}

	/* Only a regular file can be cut and rewound; a device or a pipe takes the heads as they come. */
	header_regular = 0;
	error = fstat(header_fd, &info);
	if (error == 0 && S_ISREG(info.st_mode))
		header_regular = 1;

	/* Empties it. */
	if (header_regular) {
		error = ftruncate(header_fd, 0);
		if (error != 0) {
			fprintf(stderr, "fetch: cannot empty %s: %s\n", header_name, strerror(errno));
			close(header_fd);
			header_fd = -1;
			return -1;
		}
	}

	/* Succeeded: the file is open and empty. */
	return 0;
}

/* Closes the file of -D when it is open; returns 0, or -1 when the close failed (reported). */
static int
close_header_file(void)
{
	int error;

	/* No -D, or already closed. */
	if (header_fd < 0)
		return 0;

	/* A failed close may lose the last bytes. */
	error = close(header_fd);
	header_fd = -1;
	if (error != 0) {
		fprintf(stderr, "fetch: cannot write %s: %s\n", header_name, strerror(errno));
		return -1;
	}

	/* Succeeded: the heads are in the file. */
	return 0;
}

/*
 * Starts the file of -D over for a new response, so that after a chain of
 * redirections it holds the head of the last response read.  A file that
 * is not a regular file (a device) is left as it is, and the heads follow
 * one another.  Returns 0, or -1 (reported).
 */
static int
record_head_start(void)
{
	off_t position;
	int error;

	/* No -D, or a file that cannot be cut: nothing to start. */
	if (header_fd < 0)
		return 0;
	if (!header_regular)
		return 0;

	/* Back to the start, and the earlier head cut off. */
	position = lseek(header_fd, 0, SEEK_SET);
	if (position < 0) {
		fprintf(stderr, "fetch: cannot rewind %s: %s\n", header_name, strerror(errno));
		return -1;
	}
	error = ftruncate(header_fd, 0);
	if (error != 0) {
		fprintf(stderr, "fetch: cannot empty %s: %s\n", header_name, strerror(errno));
		return -1;
	}

	/* Succeeded: the file is ready for a head. */
	return 0;
}

/* Writes one line of a response head to the file of -D, ended by a line feed; returns 0, or -1 (reported). */
static int
record_head_line(
	const char *line)
{
	int error;

	/* No -D: nothing to write. */
	if (header_fd < 0)
		return 0;

	/* The line, and its line feed. */
	error = write_all(header_fd, line, strlen(line));
	if (error == 0)
		error = write_all(header_fd, "\n", 1U);
	if (error != 0) {
		fprintf(stderr, "fetch: cannot write %s: %s\n", header_name, strerror(errno));
		return -1;
	}

	/* Succeeded: the line is written. */
	return 0;
}

/*
 * Reads the credentials of a signature from the environment: the access
 * key, the secret key and an optional session token.  They are not taken
 * from the command line, which other users can read with ps.  Returns 0, or
 * -1 for credentials that are missing or cannot be sent (reported).
 */
static int
load_credentials(void)
{
	const char *token;
	int valid;

	/* The access key and the secret key. */
	sign_access_key = getenv("AWS_ACCESS_KEY_ID");
	sign_secret_key = getenv("AWS_SECRET_ACCESS_KEY");
	if (sign_access_key == NULL || sign_secret_key == NULL) {
		fprintf(stderr, "fetch: -A needs AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY in the environment\n");
		return -1;
	}

	/* Refuses an empty value or a character that cannot be sent in a header. */
	valid = sigv4_valid_value(sign_access_key);
	if (!valid) {
		fprintf(stderr, "fetch: AWS_ACCESS_KEY_ID is empty or has a character that cannot be sent\n");
		return -1;
	}
	valid = sigv4_valid_value(sign_secret_key);
	if (!valid) {
		fprintf(stderr, "fetch: AWS_SECRET_ACCESS_KEY is empty or has a character that cannot be sent\n");
		return -1;
	}

	/* The session token, which an empty one leaves out. */
	sign_token = NULL;
	token = getenv("AWS_SESSION_TOKEN");
	if (token != NULL && token[0] != '\0') {
		valid = sigv4_valid_value(token);
		if (!valid) {
			fprintf(stderr, "fetch: AWS_SESSION_TOKEN has a character that cannot be sent\n");
			return -1;
		}
		sign_token = token;
	}

	/* Succeeded: the credentials are read. */
	return 0;
}

/* Finds the default output name: the last part of the URL, or index.html. */
static const char *
default_output(
	const char *url)
{
	const char *slash;

	/* The text after the last slash. */
	slash = strrchr(url, '/');

	/* A URL that ends with a slash (or has none) names no file. */
	if (slash == NULL)
		return "index.html";
	if (slash[1] == '\0')
		return "index.html";

	/* Succeeded: the last part of the URL. */
	return slash + 1;
}

/*
 * Sends the file of -T to the URL with PUT, which is not redirected.
 * Returns 0 when the server accepted it, or -1 (reported).
 */
static int
run_upload(
	const char *url_text)
{
	struct upload upload;
	struct stat info;
	char redirect[URL_MAX];
	unsigned long long hashed;
	int result;
	int error;

	/* Opens the file to send. */
	upload.fd = open(upload_name, O_RDONLY);
	if (upload.fd < 0) {
		fprintf(stderr, "fetch: cannot open %s: %s\n", upload_name, strerror(errno));
		return -1;
	}

	/* Takes the file's size, which is the Content-Length; only a regular file has one that stays. */
	error = fstat(upload.fd, &info);
	if (error != 0) {
		fprintf(stderr, "fetch: cannot examine %s: %s\n", upload_name, strerror(errno));
		close(upload.fd);
		return -1;
	}
	if (!S_ISREG(info.st_mode)) {
		fprintf(stderr, "fetch: %s is not a regular file\n", upload_name);
		close(upload.fd);
		return -1;
	}
	upload.size = (unsigned long long)info.st_size;
	upload.hash[0] = '\0';

	/* A signed request names the hash of its body, which takes one read of the file before it is sent. */
	if (sign_enabled) {
		error = sigv4_payload_hash(upload.fd, upload.hash, &hashed);
		if (error != 0) {
			fprintf(stderr, "fetch: cannot read %s: %s\n", upload_name, strerror(errno));
			close(upload.fd);
			return -1;
		}

		/* The bytes sent are the bytes hashed, so a file that grew meanwhile is cut at the hashed size. */
		upload.size = hashed;
	}

	/* Shows the URL being sent to. */
	if (!quiet)
		fprintf(stderr, "fetch: %s\n", url_text);

	/* Sends it: no output, and a redirection is a failure. */
	result = fetch_once(url_text, url_text, -1, redirect, &upload);
	close(upload.fd);
	if (result != 0)
		return -1;

	/* Succeeded: the server accepted the file. */
	return 0;
}

/*
 * Fetches one URL into the output, or sends the upload to it with PUT.
 * origin_text is the URL given on the command line, which the -H fields
 * are meant for.  Returns 0 when the body is written (or the upload accepted), 1 when the
 * server redirects a GET (the URL is in redirect), or -1 on a failure
 * (already reported).
 */
static int
fetch_once(
	const char *url_text,
	const char *origin_text,
	int output,
	char redirect[URL_MAX],
	const struct upload *upload)
{
	struct url url;
	struct url origin;
	struct connection connection;
	struct reader reader;
	struct response_head head;
	char extra[EXTRA_HEADERS_MAX];
	const char *method;
	int with_user_headers;
	int redirection;
	int error;
	int copied;

	/* Starts with no redirect target. */
	redirect[0] = '\0';

	/* The method: PUT for an upload, GET otherwise. */
	method = "GET";
	if (upload != NULL)
		method = "PUT";

	/* Takes the URL apart. */
	error = parse_url(url_text, &url);
	if (error != 0)
		return -1;

	/* The -H fields go to the host of the URL given on the command line, and not to one a redirection leads to. */
	error = parse_url(origin_text, &origin);
	if (error != 0)
		return -1;
	with_user_headers = is_same_origin(&url, &origin);

	/* Signs the request before connecting, so that a request that cannot be signed leaves nothing on the network. */
	error = sign_headers(&url, method, upload, extra, sizeof(extra));
	if (error != 0)
		return -1;

	/* Connects to the server. */
	memset(&connection, 0, sizeof(connection));
	connection.host = url.host;
	connection.ssl = NULL;
	connection.fd = connect_server(&url);
	if (connection.fd < 0)
		return -1;

	/* Starts TLS on an https connection; nothing is sent to a server that does not verify. */
	if (url.secure) {
		error = tls_start(&connection, &url);
		if (error != 0) {
			connection_close(&connection);
			return -1;
		}
	}

	/* Sends the request. */
	error = send_request(&connection, &url, method, extra, upload, with_user_headers);
	if (error != 0) {
		fprintf(stderr, "fetch: %s: cannot send the request\n", url.host);
		connection_close(&connection);
		return -1;
	}

	/* Sends the file, which follows the head of a PUT. */
	if (upload != NULL) {
		error = send_body(&connection, upload);
		if (error != 0) {
			fprintf(stderr, "fetch: %s: cannot send %s\n", url.host, upload_name);
			connection_close(&connection);
			return -1;
		}
	}

	/* Reads the status line and the header fields. */
	memset(&reader, 0, sizeof(reader));
	reader.connection = &connection;
	memset(&head, 0, sizeof(head));
	head.framing = BODY_TO_EOF;
	error = read_head(&reader, &url, &head, redirect);
	if (error != 0) {
		connection_close(&connection);
		return -1;
	}

	/* A PUT is judged by its status alone: 200, 201 and 204 mean the object is stored. */
	if (upload != NULL) {
		if (head.status == 200 || head.status == 201 || head.status == 204) {
			connection_close(&connection);

			/* Succeeded: the server stored the file. */
			return 0;
		}

		/* Anything else is a failure, which shows what the server said; a PUT is not redirected. */
		report_put_failure(&reader, &head);
		connection_close(&connection);
		return -1;
	}

	/* A redirection is followed when the server named where to. */
	redirection = is_redirection(head.status);
	if (redirection) {
		connection_close(&connection);
		if (redirect[0] == '\0') {
			fprintf(stderr, "fetch: HTTP status %d without a location\n", head.status);
			return -1;
		}

		/* Succeeded: a redirect target is waiting in redirect. */
		return 1;
	}

	/* Anything but a success is a failure. */
	if (head.status < 200 || head.status >= 300) {
		fprintf(stderr, "fetch: HTTP status %d\n", head.status);
		connection_close(&connection);
		return -1;
	}

	/* Copies the body, whose end is known from its framing. */
	if (head.framing == BODY_CHUNKED) {
		copied = copy_chunked(&reader, output);
	} else if (head.framing == BODY_LENGTH) {
		copied = copy_count(&reader, output, head.content_length);
	} else {
		copied = copy_to_eof(&reader, output);
	}

	/* Closes the connection, which the body has been taken from. */
	connection_close(&connection);
	if (copied != 0) {
		fprintf(stderr, "fetch: %s: the body could not be read or written in full\n", url.host);
		return -1;
	}

	/* Succeeded: the body is written. */
	return 0;
}

/*
 * Writes the value of the Host field: the host, with the port when it is
 * not the scheme's own (RFC 9110 section 7.2).  Returns 0, or -1 when it
 * does not fit.
 */
static int
make_authority(
	const struct url *url,
	char *authority,
	size_t capacity)
{
	unsigned default_port;
	int length;

	/* The port is named only when it is not the scheme's own. */
	default_port = HTTP_PORT;
	if (url->secure)
		default_port = HTTPS_PORT;
	if (url->port == default_port) {
		length = snprintf(authority, capacity, "%s", url->host);
	} else {
		length = snprintf(authority, capacity, "%s:%u", url->host, url->port);
	}

	/* Refuses an authority that did not fit. */
	if (length < 0 || length >= (int)capacity)
		return -1;

	/* Succeeded: the authority is written. */
	return 0;
}

/*
 * Writes the header lines a signature adds to a request into extra: the
 * date, the hash of the body, the session token if there is one and the
 * Authorization.  Writes nothing when -A is not given.  Returns 0, or -1
 * (reported).
 */
static int
sign_headers(
	const struct url *url,
	const char *method,
	const struct upload *upload,
	char *extra,
	size_t capacity)
{
	struct sigv4_request request;
	struct sigv4_signature signature;
	char authority[sizeof(url->host) + 8U];
	time_t now;
	int length;
	int error;

	/* A request that is not signed adds nothing. */
	extra[0] = '\0';
	if (!sign_enabled)
		return 0;

	/* The Host field the signature covers, which must be the one that is sent. */
	error = make_authority(url, authority, sizeof(authority));
	if (error != 0)
		return -1;

	/* The time of the signature, which the server refuses when its own clock is more than a few minutes away. */
	now = time(NULL);
	if (now == (time_t)-1) {
		fprintf(stderr, "fetch: cannot read the clock to sign the request\n");
		return -1;
	}

	/* What is signed: the method, the Host, the path with its query and the hash of the body. */
	memset(&request, 0, sizeof(request));
	request.method = method;
	request.host = authority;
	request.target = url->path;
	request.service = "s3";
	request.region = sign_region;
	request.access_key = sign_access_key;
	request.secret_key = sign_secret_key;
	request.session_token = sign_token;
	request.payload_hash = SIGV4_EMPTY_HASH;
	if (upload != NULL)
		request.payload_hash = upload->hash;
	request.now = now;

	/* Signs it. */
	error = sigv4_sign(&request, &signature);
	if (error != 0) {
		fprintf(stderr, "fetch: cannot sign the request for %s\n", url->host);
		return -1;
	}

	/* The header lines, with the token's between the hash and the Authorization when there is one. */
	if (sign_token != NULL) {
		length = snprintf(extra,
				  capacity,
				  "x-amz-date: %s\r\nx-amz-content-sha256: %s\r\nx-amz-security-token: %s\r\nAuthorization: %s\r\n",
				  signature.date,
				  request.payload_hash,
				  sign_token,
				  signature.authorization);
	} else {
		length = snprintf(extra,
				  capacity,
				  "x-amz-date: %s\r\nx-amz-content-sha256: %s\r\nAuthorization: %s\r\n",
				  signature.date,
				  request.payload_hash,
				  signature.authorization);
	}
	if (length < 0 || length >= (int)capacity)
		return -1;

	/* Succeeded: the headers of the signature are made. */
	return 0;
}

/*
 * Sends the head of a request for the URL's path with the method: the
 * header lines of a signature in extra, for an upload the Content-Length
 * and, when with_user_headers is set, the fields of -H after the built-in
 * ones.  Returns 0 or -1.
 */
static int
send_request(
	struct connection *connection,
	const struct url *url,
	const char *method,
	const char *extra,
	const struct upload *upload,
	int with_user_headers)
{
	char request[URL_MAX + 256U + EXTRA_HEADERS_MAX + MAX_USER_HEADERS * (USER_HEADER_MAX + 2U)];
	char user_text[MAX_USER_HEADERS * (USER_HEADER_MAX + 2U) + 1U];
	char authority[sizeof(url->host) + 8U];
	char content_length[48];
	int length;
	int error;

	/* The Host field names the port only when it is not the scheme's own. */
	error = make_authority(url, authority, sizeof(authority));
	if (error != 0)
		return -1;

	/* An upload says how long its body is; a GET has none. */
	content_length[0] = '\0';
	if (upload != NULL) {
		length = snprintf(content_length, sizeof(content_length), "Content-Length: %llu\r\n", upload->size);
		if (length < 0 || length >= (int)sizeof(content_length))
			return -1;
	}

	/* The fields of -H, which a host that was only redirected to does not get. */
	user_text[0] = '\0';
	if (with_user_headers) {
		error = format_user_headers(user_text, sizeof(user_text));
		if (error != 0)
			return -1;
	}

	/* The request: one method, the built-in fields, the connection closed after the response and then the fields of -H. */
	length = snprintf(request,
			  sizeof(request),
			  "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: " ZEDBSD_OS_NAME "-fetch/0.2\r\n"
			  "Accept: */*\r\n%s%sConnection: close\r\n%s\r\n",
			  method,
			  url->path,
			  authority,
			  extra,
			  content_length,
			  user_text);
	if (length < 0 || length >= (int)sizeof(request))
		return -1;

	/* Sends all of it. */
	error = connection_send(connection, request, (size_t)length);
	if (error != 0)
		return -1;

	/* Succeeded: the request is sent. */
	return 0;
}

/* Sends the upload's bytes, exactly as many as the Content-Length said; returns 0 or -1. */
static int
send_body(
	struct connection *connection,
	const struct upload *upload)
{
	unsigned char block[BUFFER_SIZE];
	unsigned long long remaining;
	size_t want;
	ssize_t count;
	int error;

	/* Reads the file a block at a time and sends each block. */
	remaining = upload->size;
	while (remaining != 0) {
		/* Up to the bytes still owed. */
		want = sizeof(block);
		if ((unsigned long long)want > remaining)
			want = (size_t)remaining;

		/* A file that ends early cannot make up the length that was promised. */
		count = read(upload->fd, block, want);
		if (count <= 0)
			return -1;

		/* Sends the block. */
		error = connection_send(connection, block, (size_t)count);
		if (error != 0)
			return -1;
		remaining -= (unsigned long long)count;
	}

	/* Succeeded: the whole file is sent. */
	return 0;
}

/*
 * Shows why a PUT was refused: the status and the start of the body the
 * server sent with it, which says what was wrong (S3 stores answer with
 * an XML error).
 */
static void
report_put_failure(
	struct reader *reader,
	const struct response_head *head)
{
	char text[FAILURE_BODY_MAX];
	size_t count;

	/* The status. */
	fprintf(stderr, "fetch: HTTP status %d\n", head->status);

	/* The first part of the body. */
	count = read_body_text(reader, head, text, sizeof(text));
	if (count != 0) {
		fwrite(text, 1, count, stderr);
		if (text[count - 1U] != '\n')
			fputc('\n', stderr);
	}

	/* A refused signature is most often a clock that is off, which the server's reason does not say. */
	if (head->status == 403)
		fprintf(stderr, "fetch: a signature is refused when this system's clock is more than a few minutes off\n");
}

/*
 * Reads the start of a response body, framing removed, into text: up to
 * capacity bytes, with a byte that is not printable (a terminal could take
 * it as a command) turned into '?'.  Stops at the end of the body, at a
 * failure or when text is full.  Returns how many bytes were read.
 */
static size_t
read_body_text(
	struct reader *reader,
	const struct response_head *head,
	char *text,
	size_t capacity)
{
	char line[64];
	char *end;
	unsigned long long remaining;
	unsigned long long amount;
	size_t used;
	int after_data;
	int byte;
	int error;

	/* Starts at the first byte of the body; a body with a length has that many bytes to give. */
	used = 0;
	after_data = 0;
	remaining = 0;
	if (head->framing == BODY_LENGTH)
		remaining = head->content_length;

	/* Takes bytes until the body ends or the text is full. */
	while (used < capacity) {
		/* The size of the next chunk, after the CR LF that ends the data of the one before. */
		if (head->framing == BODY_CHUNKED && remaining == 0) {
			if (after_data) {
				error = reader_line(reader, line, sizeof(line), NULL);
				if (error != 0)
					break;
			}
			error = reader_line(reader, line, sizeof(line), NULL);
			if (error != 0)
				break;
			amount = strtoull(line, &end, 16);
			if (end == line)
				break;

			/* The last chunk ends the body. */
			if (amount == 0)
				break;
			remaining = amount;
			after_data = 1;
		}

		/* A body with a length ends when it is used up. */
		if (head->framing == BODY_LENGTH && remaining == 0)
			break;

		/* The next byte; the end of the connection ends a body that has no length. */
		byte = reader_byte(reader);
		if (byte < 0)
			break;

		/* A control character is shown as a question mark, a line feed or a tab as itself. */
		if (byte < 0x20 && byte != '\n' && byte != '\t')
			byte = '?';
		if (byte >= 0x7f)
			byte = '?';
		text[used] = (char)byte;
		used++;

		/* Counts the byte against its chunk or the length. */
		if (head->framing != BODY_TO_EOF)
			remaining--;
	}

	/* The bytes that were read. */
	return used;
}

/*
 * Reads the status line and the header fields of a response into head,
 * and the URL a Location field names into redirect.  Returns 0, or -1 on
 * a failure (already reported).
 */
static int
read_head(
	struct reader *reader,
	const struct url *url,
	struct response_head *head,
	char redirect[URL_MAX])
{
	char line[16384];
	char *space;
	char *end;
	char *colon;
	int truncated;
	int is_length;
	int is_encoding;
	int is_location;
	int version;
	int error;

	/* The status line: HTTP/x.y, a space, and the status code. */
	error = reader_line(reader, line, sizeof(line), NULL);
	if (error != 0) {
		fprintf(stderr, "fetch: %s: no response\n", url->host);
		return -1;
	}

	/* Finds the status code in the line. */
	space = strchr(line, ' ');
	version = strncmp(line, "HTTP/", 5);
	if (space == NULL || version != 0) {
		fprintf(stderr, "fetch: %s: not an HTTP response\n", url->host);
		return -1;
	}

	/* Reads the status code. */
	head->status = (int)strtoul(space + 1, &end, 10);

	/* Starts the file of -D over with this response, so that it keeps the last one's head. */
	error = record_head_start();
	if (error != 0)
		return -1;
	error = record_head_line(line);
	if (error != 0)
		return -1;

	/* Shows the status line with -v. */
	if (verbose)
		fprintf(stderr, "%s\n", line);

	/* Reads the header fields up to the empty line. */
	for (;;) {
		/* One field. */
		error = reader_line(reader, line, sizeof(line), &truncated);
		if (error != 0) {
			fprintf(stderr, "fetch: %s: the response head is cut short or too long\n", url->host);
			return -1;
		}

		/* A field too long for the buffer is written to the file of -D as far as it was kept. */
		error = record_head_line(line);
		if (error != 0)
			return -1;

		/* A field too long for the buffer is refused if it is one this program uses, else passed over. */
		if (truncated) {
			colon = strchr(line, ':');
			if (colon == NULL) {
				fprintf(stderr, "fetch: %s: the response head is cut short or too long\n", url->host);
				return -1;
			}
			*colon = '\0';
			is_length = equal_case(line, "Content-Length");
			is_encoding = equal_case(line, "Transfer-Encoding");
			is_location = equal_case(line, "Location");
			if (is_length || is_encoding || is_location) {
				fprintf(stderr, "fetch: %s: the response head is cut short or too long\n", url->host);
				return -1;
			}
			continue;
		}

		/* The empty line ends the head. */
		if (line[0] == '\0')
			break;

		/* Shows the field with -v. */
		if (verbose)
			fprintf(stderr, "%s\n", line);

		/* Takes what the field says. */
		error = read_field(line, url, head, redirect);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the head is read. */
	return 0;
}

/*
 * Takes one header field: the ones that say how the body ends and where a
 * redirection goes.  Returns 0, or -1 for a field that cannot be used
 * (reported).
 */
static int
read_field(
	char *line,
	const struct url *url,
	struct response_head *head,
	char redirect[URL_MAX])
{
	char *value;
	char *end;
	int is_length;
	int is_encoding;
	int is_location;
	int chunked;
	int error;

	/* A line without a colon is not a field and is passed over. */
	value = strchr(line, ':');
	if (value == NULL)
		return 0;

	/* Splits the name from the value, whose leading white space goes. */
	*value = '\0';
	value++;
	while (*value == ' ' || *value == '\t')
		value++;

	/* Names the field. */
	is_length = equal_case(line, "Content-Length");
	is_encoding = equal_case(line, "Transfer-Encoding");
	is_location = equal_case(line, "Location");

	/* The body is this many bytes, unless it is chunked. */
	if (is_length) {
		head->content_length = strtoull(value, &end, 10);
		if (end == value || *end != '\0') {
			fprintf(stderr, "fetch: %s: a bad Content-Length\n", url->host);
			return -1;
		}

		/* A length is the framing unless chunks were already named. */
		if (head->framing != BODY_CHUNKED)
			head->framing = BODY_LENGTH;
		return 0;
	}

	/* Chunks take the place of a length (RFC 9112 section 6.3). */
	if (is_encoding) {
		chunked = equal_case(value, "chunked");
		if (chunked)
			head->framing = BODY_CHUNKED;
		return 0;
	}

	/* The URL of a redirection, relative to this one. */
	if (is_location) {
		error = make_redirect(url, value, redirect, URL_MAX);
		if (error != 0) {
			fprintf(stderr, "fetch: %s: a Location this program cannot follow: %s\n", url->host, value);
			return -1;
		}

		/* Succeeded: the Location is recorded. */
		return 0;
	}

	/* Succeeded: any other field says nothing this program uses. */
	return 0;
}

/* Takes an http or https URL apart; returns 0, or -1 when it cannot be fetched (reported). */
static int
parse_url(
	const char *text,
	struct url *url)
{
	const char *host;
	const char *path;
	const char *colon;
	const char *cursor;
	const char *at;
	size_t length;
	int https;
	int http;
	int error;

	/* The scheme decides TLS and the default port. */
	https = strncmp(text, "https://", 8);
	http = strncmp(text, "http://", 7);
	if (https == 0) {
		url->secure = 1;
		url->port = HTTPS_PORT;
		host = text + 8;
	} else if (http == 0) {
		url->secure = 0;
		url->port = HTTP_PORT;
		host = text + 7;
	} else {
		fprintf(stderr, "fetch: unsupported or missing URL scheme\n");
		return -1;
	}

	/* The authority ends at the path, the query or the fragment. */
	path = host + strcspn(host, "/?#");

	/* A colon in the authority starts the port. */
	colon = NULL;
	for (cursor = host; cursor < path; cursor++) {
		if (*cursor == ':')
			colon = cursor;
	}

	/* The host. */
	length = (size_t)(path - host);
	if (colon != NULL)
		length = (size_t)(colon - host);
	if (length == 0 || length >= sizeof(url->host)) {
		fprintf(stderr, "fetch: the URL has no host or too long a one\n");
		return -1;
	}

	/* Refuses a user name, which this program does not send. */
	at = memchr(host, '@', (size_t)(path - host));
	if (at != NULL) {
		fprintf(stderr, "fetch: user names in URLs are not supported\n");
		return -1;
	}

	/* Copies the host name out. */
	memcpy(url->host, host, length);
	url->host[length] = '\0';

	/* The port, when the URL gives one. */
	if (colon != NULL) {
		error = parse_port(colon + 1, (size_t)(path - colon - 1), &url->port);
		if (error != 0) {
			fprintf(stderr, "fetch: a bad port in the URL\n");
			return -1;
		}
	}

	/* The path with its query, without the fragment, which is not sent (RFC 9110 section 4.2.5). */
	length = strcspn(path, "#");
	if (length + 2U > sizeof(url->path)) {
		fprintf(stderr, "fetch: the URL's path is too long\n");
		return -1;
	}

	/* Lays the path out with a leading slash. */
	if (length == 0 || path[0] != '/') {
		/* An empty path, or a query straight after the authority, is the root's. */
		url->path[0] = '/';
		memcpy(url->path + 1, path, length);
		url->path[length + 1U] = '\0';
	} else {
		/* The path as written. */
		memcpy(url->path, path, length);
		url->path[length] = '\0';
	}

	/* Succeeded: the URL is taken apart. */
	return 0;
}

/* Reads a decimal port of length characters; returns 0, or -1 when it is not 1 to 65535. */
static int
parse_port(
	const char *text,
	size_t length,
	unsigned *port)
{
	char digits[8];
	char *end;
	unsigned long number;

	/* The digits on their own. */
	if (length == 0 || length >= sizeof(digits))
		return -1;
	memcpy(digits, text, length);
	digits[length] = '\0';

	/* Their value, which starts with a digit and has nothing after it. */
	if (digits[0] < '0' || digits[0] > '9')
		return -1;
	number = strtoul(digits, &end, 10);
	if (*end != '\0')
		return -1;
	if (number == 0 || number > 65535UL)
		return -1;

	/* Succeeded: the port is read. */
	*port = (unsigned)number;
	return 0;
}

/* Connects to the URL's host and port; returns the socket, or -1 (reported). */
static int
connect_server(
	const struct url *url)
{
	struct addrinfo hints;
	struct addrinfo *addresses;
	struct addrinfo *current;
	char service[8];
	int descriptor;
	int error;
	int connected;

	/* Starts with no socket. */
	descriptor = -1;

	/* Looks up the host's addresses. */
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	snprintf(service, sizeof(service), "%u", url->port);
	error = getaddrinfo(url->host, service, &hints, &addresses);
	if (error != 0) {
		fprintf(stderr, "fetch: %s: %s\n", url->host, gai_strerror(error));
		return -1;
	}

	/* Tries each address until one takes the connection. */
	for (current = addresses; current != NULL; current = current->ai_next) {
		/* A socket for this address. */
		descriptor = socket(current->ai_family, SOCK_STREAM, IPPROTO_TCP);
		if (descriptor < 0)
			continue;

		/* The connection, or the next address. */
		connected = connect(descriptor, current->ai_addr, current->ai_addrlen);
		if (connected == 0)
			break;
		close(descriptor);
		descriptor = -1;
	}

	/* Releases the address list. */
	freeaddrinfo(addresses);

	/* No address took the connection. */
	if (descriptor < 0) {
		fprintf(stderr, "fetch: cannot connect to %s:%u\n", url->host, url->port);
		return -1;
	}

	/* Succeeded: the socket is connected. */
	return descriptor;
}

/*
 * Makes the TLS context, once: TLS 1.2 or later, the peer verified against
 * the system's roots and the -C file.  Returns 0, or -1 (reported).
 */
static int
tls_make_context(void)
{
	const SSL_METHOD *method;
	long set;
	int loaded;

	/* Already made. */
	if (tls_context != NULL)
		return 0;

	/* The client context. */
	method = TLS_client_method();
	tls_context = SSL_CTX_new(method);
	if (tls_context == NULL) {
		fprintf(stderr, "fetch: cannot set up TLS\n");
		return -1;
	}

	/* TLS 1.2 or later. */
	set = SSL_CTX_set_min_proto_version(tls_context, TLS1_2_VERSION);
	if (set != 1) {
		fprintf(stderr, "fetch: the TLS library refuses TLS 1.2 as the least version\n");
		return -1;
	}

	/* The server must verify, or the handshake fails. */
	SSL_CTX_set_verify(tls_context, SSL_VERIFY_PEER, NULL);

	/* The system's roots; a missing file leaves none, which a verification failure then reports. */
	loaded = SSL_CTX_set_default_verify_paths(tls_context);
	if (loaded != 1) {
		fprintf(stderr, "fetch: cannot read the system's root certificates\n");
		return -1;
	}

	/* The CA file of -C. */
	if (ca_file != NULL) {
		loaded = SSL_CTX_load_verify_locations(tls_context, ca_file, NULL);
		if (loaded != 1) {
			fprintf(stderr, "fetch: cannot read the CA file %s\n", ca_file);
			return -1;
		}
	}

	/* Succeeded: https connections can be made. */
	return 0;
}

/*
 * Starts TLS on a connected socket: the handshake, the chain and the
 * host's name.  Returns 0, or -1 (reported).
 */
static int
tls_start(
	struct connection *connection,
	const struct url *url)
{
	long sent;
	int result;
	int literal;

	/* The shared context. */
	result = tls_make_context();
	if (result != 0)
		return -1;

	/* The connection's state, which reads and writes the socket itself. */
	ERR_clear_error();
	connection->ssl = SSL_new(tls_context);
	if (connection->ssl == NULL) {
		fprintf(stderr, "fetch: %s: cannot set up TLS\n", url->host);
		return -1;
	}

	/* Hands the connected socket to the TLS object. */
	result = SSL_set_fd(connection->ssl, connection->fd);
	if (result != 1) {
		tls_report("cannot set up TLS", connection, 0);
		return -1;
	}

	/* The name sent with SNI, which carries no address literal (RFC 6066 section 3). */
	literal = is_address_literal(url->host);
	if (!literal) {
		sent = SSL_set_tlsext_host_name(connection->ssl, url->host);
		if (sent != 1) {
			tls_report("cannot set the server name", connection, 0);
			return -1;
		}
	}

	/* The name or the address the certificate must match. */
	result = SSL_set1_host(connection->ssl, url->host);
	if (result != 1) {
		tls_report("cannot set the name to verify", connection, 0);
		return -1;
	}

	/* The handshake, which fails when the chain or the name does not verify. */
	result = SSL_connect(connection->ssl);
	if (result != 1) {
		tls_report("TLS handshake failed", connection, result);
		return -1;
	}

	/* Succeeded: the connection is secure. */
	return 0;
}

/* Tells whether a host is written as an IPv4 address rather than a name. */
static int
is_address_literal(
	const char *host)
{
	struct in_addr address;
	int converted;

	/* An IPv4 address in dotted form. */
	converted = inet_pton(AF_INET, host, &address);
	if (converted == 1)
		return 1;

	/* A name. */
	return 0;
}

/* Reports a TLS failure: the certificate's verification, or the library's first error. */
static void
tls_report(
	const char *what,
	const struct connection *connection,
	int result)
{
	const char *described;
	unsigned long queued;
	long verified;
	int reason;
	int readable;
	int saved_errno;
	char text[256];

	/* Keeps the errno the failing call left, which the work below may change. */
	saved_errno = errno;

	/* A certificate that did not verify says why. */
	verified = SSL_get_verify_result(connection->ssl);
	if (verified != X509_V_OK) {
		described = X509_verify_cert_error_string(verified);
		fprintf(stderr, "fetch: %s: %s: certificate verify failed: %s\n", connection->host, what, described);
		ERR_clear_error();

		/* Without the system's roots no server verifies: says where they come from. */
		readable = access(SYSTEM_ROOTS_FILE, R_OK);
		if (readable != 0 && ca_file == NULL)
			fprintf(stderr, "fetch: %s is missing: install the ca-certificates package or give -C cafile\n", SYSTEM_ROOTS_FILE);
		return;
	}

	/* Otherwise the first queued error. */
	queued = ERR_get_error();
	if (queued != 0) {
		ERR_error_string_n(queued, text, sizeof(text));
		fprintf(stderr, "fetch: %s: %s: %s\n", connection->host, what, text);
		ERR_clear_error();
		return;
	}

	/* No queued error: the socket failed underneath. */
	reason = SSL_get_error(connection->ssl, result);
	if (reason == SSL_ERROR_SYSCALL && saved_errno != 0) {
		fprintf(stderr, "fetch: %s: %s: %s\n", connection->host, what, strerror(saved_errno));
		return;
	}

	/* Nothing more is known. */
	fprintf(stderr, "fetch: %s: %s (SSL error %d)\n", connection->host, what, reason);
}

/* Ends a connection: close_notify over TLS, then the socket. */
static void
connection_close(
	struct connection *connection)
{
	/* Ends TLS without waiting for the server's close_notify, and frees its state. */
	if (connection->ssl != NULL) {
		(void)SSL_shutdown(connection->ssl);
		SSL_free(connection->ssl);
		connection->ssl = NULL;
	}

	/* Closes the socket. */
	if (connection->fd >= 0) {
		close(connection->fd);
		connection->fd = -1;
	}
}

/* Sends all of a buffer over the connection; returns 0 or -1. */
static int
connection_send(
	struct connection *connection,
	const void *buffer,
	size_t length)
{
	const unsigned char *cursor;
	ssize_t count;
	int chunk;
	int written;
	int reason;

	/* Sends until all of it is gone. */
	cursor = buffer;
	while (length != 0) {
		if (connection->ssl == NULL) {
			/* Plain: the socket itself. */
			count = send(connection->fd, cursor, length, 0);
			if (count <= 0)
				return -1;
		} else {
			/* TLS: one write (the library takes an int); a write that must wait is tried again. */
			chunk = INT_MAX;
			if (length < (size_t)INT_MAX)
				chunk = (int)length;
			written = SSL_write(connection->ssl, cursor, chunk);
			if (written <= 0) {
				reason = SSL_get_error(connection->ssl, written);
				if (reason == SSL_ERROR_WANT_READ || reason == SSL_ERROR_WANT_WRITE)
					continue;
				tls_report("TLS write failed", connection, written);
				return -1;
			}

			/* Takes the bytes the write took. */
			count = written;
		}

		/* Moves past what was sent. */
		cursor += count;
		length -= (size_t)count;
	}

	/* Succeeded: everything is sent. */
	return 0;
}

/*
 * Receives what the server sent, up to capacity bytes.  Returns 0 with
 * *count bytes (0 at the end of the connection), or -1 on a failure
 * (reported for TLS).  Over TLS the end is the server's close_notify; an
 * end without it is a failure.
 */
static int
connection_receive(
	struct connection *connection,
	void *buffer,
	size_t capacity,
	size_t *count)
{
	ssize_t received;
	int chunk;
	int result;
	int reason;

	/* Starts with nothing received. */
	*count = 0;

	/* Plain: the socket itself. */
	if (connection->ssl == NULL) {
		received = recv(connection->fd, buffer, capacity, 0);
		if (received < 0)
			return -1;
		*count = (size_t)received;
		return 0;
	}

	/* TLS: reads until a record gives bytes, the end, or a failure. */
	chunk = INT_MAX;
	if (capacity < (size_t)INT_MAX)
		chunk = (int)capacity;
	for (;;) {
		/* One read. */
		result = SSL_read(connection->ssl, buffer, chunk);
		if (result > 0) {
			*count = (size_t)result;
			return 0;
		}

		/* A record not complete yet is read again. */
		reason = SSL_get_error(connection->ssl, result);
		if (reason != SSL_ERROR_WANT_READ && reason != SSL_ERROR_WANT_WRITE)
			break;
	}

	/* Anything but the server's close_notify, an end without it among it, is a failure. */
	if (reason != SSL_ERROR_ZERO_RETURN) {
		tls_report("TLS read failed", connection, result);
		return -1;
	}

	/* Succeeded: the server's close_notify is the end. */
	return 0;
}

/*
 * Reads one line, without its CR LF; returns 0, or -1 at the end or for
 * too long a line (when truncated is NULL).  When truncated is given, a
 * line longer than capacity is read to its line feed, its start kept
 * and *truncated set to 1.
 */
static int
reader_line(
	struct reader *reader,
	char *line,
	size_t capacity,
	int *truncated)
{
	size_t used;
	int byte;
	int over;

	/* Reads bytes up to the line feed. */
	if (truncated != NULL)
		*truncated = 0;
	used = 0;
	over = 0;
	for (;;) {
		/* The next byte; the end of the connection cuts the line short. */
		byte = reader_byte(reader);
		if (byte < 0)
			return -1;

		/* The line feed ends the line, and a carriage return before it goes. */
		if (byte == '\n') {
			if (!over && used != 0 && line[used - 1] == '\r')
				used--;
			line[used] = '\0';
			if (over && truncated != NULL)
				*truncated = 1;
			return 0;
		}

		/* Keeps bytes while there is room; drops the rest when truncated is given. */
		if (over)
			continue;
		if (used + 1 >= capacity) {
			if (truncated == NULL)
				return -1;
			over = 1;
			continue;
		}
		line[used] = (char)byte;
		used++;
	}
}

/* Reads one byte; returns it, or -1 at the end or on a failure. */
static int
reader_byte(
	struct reader *reader)
{
	int filled;
	int byte;

	/* Fills the buffer when it is used up. */
	if (reader->position == reader->length) {
		filled = reader_fill(reader);
		if (filled <= 0)
			return -1;
	}

	/* Succeeded: the next byte. */
	byte = reader->data[reader->position];
	reader->position++;
	return byte;
}

/* Fills the buffer; returns 1 with bytes in it, 0 at the end, or -1 on a failure. */
static int
reader_fill(
	struct reader *reader)
{
	size_t count;
	int error;

	/* What the server sent next. */
	error = connection_receive(reader->connection, reader->data, sizeof(reader->data), &count);
	if (error != 0)
		return -1;

	/* The end of the connection. */
	if (count == 0)
		return 0;

	/* Succeeded: the buffer holds new bytes. */
	reader->position = 0;
	reader->length = count;
	return 1;
}

/* Tells whether two texts are equal regardless of ASCII case. */
static int
equal_case(
	const char *left,
	const char *right)
{
	int left_small;
	int right_small;

	/* Walks the two texts together until they differ or end. */
	for (;;) {
		left_small = ascii_lower((unsigned char)*left);
		right_small = ascii_lower((unsigned char)*right);
		if (left_small != right_small)
			return 0;
		if (*left == '\0')
			return 1;
		left++;
		right++;
	}
}

/* Turns an ASCII capital letter into its small letter. */
static int
ascii_lower(
	int c)
{
	/* A capital letter. */
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');

	/* Anything else stays. */
	return c;
}

/* Tells whether a status is a redirection this program follows (RFC 9110 section 15.4). */
static int
is_redirection(
	int status)
{
	/* Moved Permanently, Found, See Other, Temporary Redirect and Permanent Redirect. */
	switch (status) {
	case 301:
	case 302:
	case 303:
	case 307:
	case 308:
		return 1;
	default:
		return 0;
	}
}

/*
 * Resolves a Location against the URL it came with (RFC 9110 section
 * 10.2.2, RFC 3986 section 5.2): an absolute http or https URL, a
 * network-path reference (//host/path) in the same scheme, an absolute
 * path on the same origin, or a path relative to the current one's
 * directory.  Returns 0, or -1 for one that cannot be followed.
 */
static int
make_redirect(
	const struct url *base,
	const char *location,
	char *result,
	size_t capacity)
{
	const char *slash;
	const char *scheme;
	const char *colon;
	size_t directory;
	size_t used;
	size_t name_length;
	int https;
	int http;
	int length;
	int error;

	/* An absolute URL in either scheme, a change between http and https among them. */
	https = strncmp(location, "https://", 8);
	http = strncmp(location, "http://", 7);
	if (https == 0 || http == 0) {
		length = snprintf(result, capacity, "%s", location);
		if (length < 0 || length >= (int)capacity)
			return -1;
		return 0;
	}

	/* A network-path reference keeps the scheme. */
	if (location[0] == '/' && location[1] == '/') {
		scheme = "http:";
		if (base->secure)
			scheme = "https:";
		length = snprintf(result, capacity, "%s%s", scheme, location);
		if (length < 0 || length >= (int)capacity)
			return -1;
		return 0;
	}

	/* The origin of the current URL, which the other forms keep. */
	error = write_origin(base, result, capacity);
	if (error != 0)
		return -1;
	used = strlen(result);

	/* An absolute path on the same origin. */
	if (location[0] == '/') {
		length = snprintf(result + used, capacity - used, "%s", location);
		if (length < 0 || length >= (int)(capacity - used))
			return -1;
		return 0;
	}

	/* An empty reference, or one with another scheme (a colon before any slash), is not followed. */
	if (location[0] == '\0')
		return -1;
	name_length = strcspn(location, "/?#");
	colon = memchr(location, ':', name_length);
	if (colon != NULL)
		return -1;

	/* A relative path: the current path up to its last slash, then the reference. */
	slash = strrchr(base->path, '/');
	directory = 1;
	if (slash != NULL)
		directory = (size_t)(slash - base->path) + 1U;
	length = snprintf(result + used, capacity - used, "%.*s%s", (int)directory, base->path, location);
	if (length < 0 || length >= (int)(capacity - used))
		return -1;

	/* Succeeded: the URL to follow is written. */
	return 0;
}

/* Writes scheme://host[:port] of a URL; returns 0 or -1 when it does not fit. */
static int
write_origin(
	const struct url *base,
	char *result,
	size_t capacity)
{
	const char *scheme;
	unsigned default_port;
	int length;

	/* The scheme and its default port. */
	scheme = "http";
	default_port = HTTP_PORT;
	if (base->secure) {
		scheme = "https";
		default_port = HTTPS_PORT;
	}

	/* The port is written only when it is not the default. */
	if (base->port == default_port) {
		length = snprintf(result, capacity, "%s://%s", scheme, base->host);
	} else {
		length = snprintf(result, capacity, "%s://%s:%u", scheme, base->host, base->port);
	}

	/* Refuses an origin that did not fit. */
	if (length < 0 || length >= (int)capacity)
		return -1;

	/* Succeeded: the origin is written. */
	return 0;
}

/* Copies a chunked body (RFC 9112 section 7.1); returns 0 or -1. */
static int
copy_chunked(
	struct reader *reader,
	int output)
{
	char line[256];
	char *end;
	unsigned long long amount;
	int error;
	int byte;

	/* Copies chunks until the last, empty one. */
	for (;;) {
		/* The chunk's size in hex, with any extension after a semicolon. */
		error = reader_line(reader, line, sizeof(line), NULL);
		if (error != 0)
			return -1;
		amount = strtoull(line, &end, 16);
		if (end == line)
			return -1;
		if (*end != '\0' && *end != ';' && *end != ' ' && *end != '\t')
			return -1;

		/* The last chunk: the trailer fields up to the empty line end the body. */
		if (amount == 0) {
			do {
				error = reader_line(reader, line, sizeof(line), NULL);
				if (error != 0)
					return -1;
			} while (line[0] != '\0');
			return 0;
		}

		/* The chunk's data. */
		error = copy_count(reader, output, amount);
		if (error != 0)
			return -1;

		/* The CR LF after the data. */
		byte = reader_byte(reader);
		if (byte != '\r')
			return -1;
		byte = reader_byte(reader);
		if (byte != '\n')
			return -1;
	}
}

/* Copies exactly remaining bytes of the body; returns 0, or -1 when the connection ends first. */
static int
copy_count(
	struct reader *reader,
	int output,
	unsigned long long remaining)
{
	size_t available;
	int filled;
	int error;

	/* Copies what the buffer holds, filling it as it runs out. */
	while (remaining != 0) {
		/* More bytes when the buffer is used up. */
		if (reader->position == reader->length) {
			filled = reader_fill(reader);
			if (filled <= 0)
				return -1;
		}

		/* Up to the bytes still owed. */
		available = reader->length - reader->position;
		if ((unsigned long long)available > remaining)
			available = (size_t)remaining;

		/* Writes them out. */
		error = write_all(output, reader->data + reader->position, available);
		if (error != 0)
			return -1;
		reader->position += available;
		remaining -= available;
	}

	/* Succeeded: the body is copied. */
	return 0;
}

/* Writes all of a buffer to a file; returns 0 or -1. */
static int
write_all(
	int fd,
	const void *buffer,
	size_t length)
{
	const unsigned char *cursor;
	ssize_t count;

	/* Writes until all of it is out. */
	cursor = buffer;
	while (length != 0) {
		count = write(fd, cursor, length);
		if (count <= 0)
			return -1;
		cursor += count;
		length -= (size_t)count;
	}

	/* Succeeded: everything is written. */
	return 0;
}

/* Copies a body that ends with the connection; returns 0, or -1 on a failure. */
static int
copy_to_eof(
	struct reader *reader,
	int output)
{
	int filled;
	int error;

	/* Copies the buffer and refills it until the end. */
	for (;;) {
		/* What the buffer still holds. */
		if (reader->position != reader->length) {
			error = write_all(output, reader->data + reader->position, reader->length - reader->position);
			if (error != 0)
				return -1;
			reader->position = reader->length;
		}

		/* The next bytes, the end, or a failure. */
		filled = reader_fill(reader);
		if (filled == 0)
			return 0;
		if (filled < 0)
			return -1;
	}
}
