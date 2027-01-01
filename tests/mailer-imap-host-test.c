/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Mail's parts for a mail server (mailer/tls.c, conn.c, imap.c,
 * smtp.c and the reading of a message) against tests/mail-imap-fake.py.
 * Each scenario sets the server's mailboxes through its control port, calls
 * the parts, and compares what the server holds, what it counted and the
 * commands it saw.
 *
 *   mailer-imap CA IMAPS IMAP SMTPS SUBMISSION CONTROL TRANSCRIPT-LOG
 *
 * A failed check prints the line alone: no password, address or mail goes to
 * the output.
 */

#include "userland/desktop/mailer/mail.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "check failed at %s:%d\n", __FILE__, __LINE__); \
		exit(1); \
	} \
} while (0)

#define PASSWORD	"PASSWORD_SENTINEL_71"
#define USER		"kei@example.net"

/* The longest one scenario may take, in seconds. */
#define SCENARIO_SECONDS	20U

/* The settings a server starts a scenario with, before its folders. */
#define SETTINGS	"\"user\":\"" USER "\",\"password\":\"" PASSWORD "\""

/* The four folders beside the inbox, marked by their use. */
#define OTHER_FOLDERS \
	"{\"name\":\"Sent\",\"use\":\"\\\\Sent\"},{\"name\":\"Drafts\",\"use\":\"\\\\Drafts\"}," \
	"{\"name\":\"Archive\",\"use\":\"\\\\Archive\"},{\"name\":\"Trash\",\"use\":\"\\\\Trash\"}"

/* An inbox of three messages (UIDs 1 to 3) and the other folders. */
#define THREE_MAILS \
	"{\"name\":\"INBOX\",\"validity\":700,\"mail\":[" \
	"{\"subject\":\"one\",\"mid\":\"<m1@example.org>\",\"body\":\"words\"}," \
	"{\"subject\":\"two\",\"mid\":\"<m2@example.org>\",\"body\":\"words\"}," \
	"{\"subject\":\"three\",\"mid\":\"<m3@example.org>\",\"body\":\"words\"}]}," OTHER_FOLDERS

/* A message with lines that start with a dot. */
#define DOT_MESSAGE \
	"From: kei@example.net\r\nTo: b@example.org\r\nMessage-ID: <sent-1@example.net>\r\nSubject: dots\r\n\r\n" \
	".hidden\r\n..two\r\n.\r\nlast\r\n"

/* What a fetch's callback saw. */
struct fetched {
	unsigned count;
	uint32_t first;
	uint32_t last;
	size_t size;
	size_t length;
};

static const char *g_log_file;
static unsigned g_imaps_port;
static unsigned g_imap_port;
static unsigned g_smtps_port;
static unsigned g_submission_port;
static unsigned g_control_port;

static void control_call(const char *method, const char *path, const char *body, char **response);
static char *control_get(const char *path);
static void keep_transcript(void);
static void reset(const char *settings, const char *folders);
static void change(const char *request);
static void plan(const char *plans);
static unsigned long stat_count(const char *name);
static void folder_part(const char *name, char *part, size_t size);
static unsigned part_rows(const char *part);
static int part_has(const char *part, unsigned uid, const char *flags, const char *mid);
static int transcript_has(const char *text);
static int state_has(const char *text);
static double seconds(void);
static void make_account(struct ml_account_config *account, int imap_tls, int smtp_tls);
static void open_selected(struct ml_imap *imap, const char *folder);
static void note_fetched(void *data, uint32_t uid, unsigned flags, size_t size, const char *raw, size_t length);
static void test_login(void);
static void test_icloud_login(void);
static void test_folders(void);
static void test_refusals(void);
static void test_certificate(void);
static void test_fetch(void);
static void test_changes(void);
static void test_large(void);
static void test_append_idle(void);
static void test_broken(void);
static void test_plans(void);
static void test_send(void);
static void test_send_refused(void);
static void test_control(void);

/*
 * Runs every scenario; a failed check ends the run.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The CA, the five ports and the file the transcripts are kept in. */
	if (argc != 8) {
		fprintf(stderr, "usage: %s ca imaps imap smtps submission control log\n", argv[0]);
		return 2;
	}
	error = ml_tls_add_ca_file(argv[1]);
	CHECK(error == 0);
	g_imaps_port = (unsigned)strtoul(argv[2], NULL, 10);
	g_imap_port = (unsigned)strtoul(argv[3], NULL, 10);
	g_smtps_port = (unsigned)strtoul(argv[4], NULL, 10);
	g_submission_port = (unsigned)strtoul(argv[5], NULL, 10);
	g_control_port = (unsigned)strtoul(argv[6], NULL, 10);
	g_log_file = argv[7];

	/* A connection the server cut is an error of the write, as in the app's network thread. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* The scenarios. */
	test_login();
	test_icloud_login();
	test_folders();
	test_refusals();
	test_certificate();
	test_fetch();
	test_changes();
	test_large();
	test_append_idle();
	test_broken();
	test_plans();
	test_send();
	test_send_refused();
	test_control();
	keep_transcript();

	/* Succeeded: every check passed. */
	return 0;
}

/* Sends one request to the control port and gives the answer's body. */
static void
control_call(
	const char *method,
	const char *path,
	const char *body,
	char **response)
{
	struct sockaddr_in address;
	const char *after_head;
	const char *found;
	char head[1024];
	char *bytes;
	char *bigger;
	size_t body_length;
	size_t written;
	size_t capacity;
	size_t total;
	ssize_t got;
	ssize_t sent;
	int head_length;
	int status;
	int fd;

	/* Connects to the control port. */
	if (response != NULL)
		*response = NULL;
	fd = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(fd >= 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)g_control_port);
	status = connect(fd, (const struct sockaddr *)&address, sizeof(address));
	CHECK(status == 0);

	/* Sends the request. */
	body_length = 0;
	if (body != NULL)
		body_length = strlen(body);
	head_length = snprintf(head, sizeof(head),
	    "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",
	    method, path, body_length);
	CHECK(head_length > 0 && (size_t)head_length < sizeof(head));
	sent = write(fd, head, (size_t)head_length);
	CHECK(sent == (ssize_t)head_length);
	written = 0;
	while (written < body_length) {
		sent = write(fd, body + written, body_length - written);
		CHECK(sent > 0);
		written += (size_t)sent;
	}

	/* Reads the whole answer. */
	capacity = 4096;
	bytes = malloc(capacity);
	CHECK(bytes != NULL);
	total = 0;
	for (;;) {
		/* Room for the next read. */
		if (total + 1024U >= capacity) {
			capacity *= 2U;
			bigger = realloc(bytes, capacity);
			CHECK(bigger != NULL);
			bytes = bigger;
		}

		/* The next bytes, until the server closes. */
		got = read(fd, bytes + total, capacity - total - 1U);
		if (got <= 0)
			break;
		total += (size_t)got;
	}
	bytes[total] = '\0';
	(void)close(fd);

	/* Gives the body back when asked. */
	found = strstr(bytes, "HTTP/1.1 200 ");
	CHECK(found == bytes);
	if (response != NULL) {
		after_head = strstr(bytes, "\r\n\r\n");
		CHECK(after_head != NULL);
		*response = strdup(after_head + 4);
		CHECK(*response != NULL);
	}

	free(bytes);
}

/* Gets one of the control's answers (the caller frees it). */
static char *
control_get(
	const char *path)
{
	char *body;

	body = NULL;
	control_call("GET", path, NULL, &body);
	return body;
}

/* Adds the server's transcript to the log file, for the script's search of it. */
static void
keep_transcript(void)
{
	FILE *log;
	char *transcript;
	int written;
	int closed;

	transcript = control_get("/transcript");
	log = fopen(g_log_file, "a");
	CHECK(log != NULL);
	written = fprintf(log, "%s\n", transcript);
	CHECK(written > 0);
	closed = fclose(log);
	CHECK(closed == 0);
	free(transcript);
}

/* Starts a scenario: the server's mailboxes set anew, the time limit started. */
static void
reset(
	const char *settings,
	const char *folders)
{
	static char request[16384];
	int length;

	/* The commands of the scenario before. */
	keep_transcript();

	/* The data. */
	length = snprintf(request, sizeof(request), "{\"data\":{%s,\"folders\":[%s]}}", settings, folders);
	CHECK(length > 0 && (size_t)length < sizeof(request));
	control_call("POST", "/reset", request, NULL);
	(void)alarm(SCENARIO_SECONDS);
}

/* Changes the mailboxes or the settings. */
static void
change(
	const char *request)
{
	control_call("POST", "/change", request, NULL);
}

/* Sets the plans for the commands to come. */
static void
plan(
	const char *plans)
{
	control_call("POST", "/plan", plans, NULL);
}

/* How many times a command came since the reset. */
static unsigned long
stat_count(
	const char *name)
{
	char key[64];
	const char *found;
	char *stats;
	unsigned long count;

	/* The number after the command's name, none when it never came. */
	stats = control_get("/stats");
	(void)snprintf(key, sizeof(key), "\"%s\":", name);
	count = 0;
	found = strstr(stats, key);
	if (found != NULL)
		count = strtoul(found + strlen(key), NULL, 10);
	free(stats);
	return count;
}

/* The state of one folder (its rows and its validity). */
static void
folder_part(
	const char *name,
	char *part,
	size_t size)
{
	char key[128];
	const char *found;
	const char *end;
	char *state;
	size_t length;

	/* From the folder's name to the end of its validity. */
	state = control_get("/state");
	(void)snprintf(key, sizeof(key), "\"%s\":{\"mail\":", name);
	found = strstr(state, key);
	CHECK(found != NULL);
	end = strstr(found, "\"validity\":");
	CHECK(end != NULL);
	end = strchr(end, '}');
	CHECK(end != NULL);
	length = (size_t)(end - found);
	CHECK(length < size);
	memcpy(part, found, length);
	part[length] = '\0';
	free(state);
}

/* How many messages a folder's state holds (each has one Message-ID). */
static unsigned
part_rows(
	const char *part)
{
	const char *found;
	unsigned rows;

	rows = 0;
	found = strstr(part, "\"<");
	while (found != NULL) {
		rows++;
		found = strstr(found + 2, "\"<");
	}
	return rows;
}

/* Tells whether a folder holds a message with the UID, the flags (JSON) and the Message-ID. */
static int
part_has(
	const char *part,
	unsigned uid,
	const char *flags,
	const char *mid)
{
	char row[256];
	const char *found;

	(void)snprintf(row, sizeof(row), "[%u,%s,\"%s\",", uid, flags, mid);
	found = strstr(part, row);
	return found != NULL;
}

/* Tells whether the server's transcript holds a text. */
static int
transcript_has(
	const char *text)
{
	char *transcript;
	const char *found;

	transcript = control_get("/transcript");
	found = strstr(transcript, text);
	free(transcript);
	return found != NULL;
}

/* Tells whether the server's state holds a text. */
static int
state_has(
	const char *text)
{
	char *state;
	const char *found;

	state = control_get("/state");
	found = strstr(state, text);
	free(state);
	return found != NULL;
}

/* The monotonic time in seconds. */
static double
seconds(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* An account on the fake server, over TLS from the start or with STARTTLS. */
static void
make_account(
	struct ml_account_config *account,
	int imap_tls,
	int smtp_tls)
{
	char text[64];
	unsigned port;
	int error;

	memset(account, 0, sizeof(*account));
	(void)snprintf(account->address, sizeof(account->address), "%s", USER);
	(void)snprintf(account->user, sizeof(account->user), "%s", USER);
	(void)snprintf(account->password, sizeof(account->password), "%s", PASSWORD);

	/* The IMAP server. */
	port = g_imap_port;
	if (imap_tls)
		port = g_imaps_port;
	(void)snprintf(text, sizeof(text), "localhost:%u", port);
	error = ml_server_parse(text, port, &account->imap);
	CHECK(error == 0);
	account->imap.secure = imap_tls;

	/* The SMTP server. */
	port = g_submission_port;
	if (smtp_tls)
		port = g_smtps_port;
	(void)snprintf(text, sizeof(text), "localhost:%u", port);
	error = ml_server_parse(text, port, &account->smtp);
	CHECK(error == 0);
	account->smtp.secure = smtp_tls;
}

/* Logs in over TLS and selects a folder. */
static void
open_selected(
	struct ml_imap *imap,
	const char *folder)
{
	struct ml_account_config account;
	uint32_t exists;
	int error;

	make_account(&account, 1, 1);
	error = ml_imap_open(imap, &account);
	CHECK(error == 0);
	error = ml_imap_select(imap, folder, &exists);
	CHECK(error == 0);
}

/* Notes each message a fetch gives. */
static void
note_fetched(
	void *data,
	uint32_t uid,
	unsigned flags,
	size_t size,
	const char *raw,
	size_t length)
{
	struct fetched *seen;

	UNUSED_PARAMETER(raw);
	seen = data;
	CHECK((flags & ML_UNREAD) != 0U);
	if (seen->count == 0U)
		seen->first = uid;
	seen->count++;
	seen->last = uid;
	seen->size = size;
	seen->length = length;
}

/* Login over TLS and with STARTTLS, and what the server can do. */
static void
test_login(void)
{
	static struct ml_imap imap;
	struct ml_account_config account;
	unsigned long count;
	int error;

	reset(SETTINGS, THREE_MAILS);

	/* TLS from the start. */
	make_account(&account, 1, 1);
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	CHECK(imap.capabilities == (ML_IMAP_CAN_MOVE | ML_IMAP_CAN_UIDPLUS));
	ml_imap_close(&imap);

	/* STARTTLS on a plain port. */
	make_account(&account, 0, 0);
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	ml_imap_close(&imap);
	count = stat_count("STARTTLS");
	CHECK(count == 1UL);
	count = stat_count("LOGIN");
	CHECK(count == 2UL);
}

/* iCloud's server (IMAP_ICLOUD_HOST here) is given the name before the at sign, then the address; no other server is. */
static void
test_icloud_login(void)
{
	static struct ml_imap imap;
	struct ml_account_config account;
	const char *receivers[1];
	char words[256];
	unsigned long count;
	int error;

	receivers[0] = "b@example.org";

	/* A server that knows the name alone. */
	reset("\"user\":\"kei\",\"password\":\"" PASSWORD "\"", THREE_MAILS);
	make_account(&account, 1, 1);
	(void)snprintf(account.imap.host, sizeof(account.imap.host), "%s", IMAP_ICLOUD_HOST);
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	ml_imap_close(&imap);
	count = stat_count("LOGIN");
	CHECK(count == 1UL);

	/* Another server is given the address alone. */
	make_account(&account, 1, 1);
	error = ml_imap_open(&imap, &account);
	CHECK(error == EACCES);
	count = stat_count("LOGIN");
	CHECK(count == 2UL);

	/* One that knows the address, which the SMTP server takes too. */
	reset(SETTINGS, THREE_MAILS);
	(void)snprintf(account.imap.host, sizeof(account.imap.host), "%s", IMAP_ICLOUD_HOST);
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	CHECK(imap.capabilities == (ML_IMAP_CAN_MOVE | ML_IMAP_CAN_UIDPLUS));
	ml_imap_close(&imap);
	count = stat_count("LOGIN");
	CHECK(count == 2UL);
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error == 0);

	/* A wrong password is refused after both. */
	(void)snprintf(account.password, sizeof(account.password), "wrong");
	error = ml_imap_open(&imap, &account);
	CHECK(error == EACCES);
	CHECK(imap.error[0] != '\0');
}

/* The five folders, by their use and, without it, by their names. */
static void
test_folders(void)
{
	static struct ml_imap imap;
	struct ml_account_config account;
	char names[ML_FOLDERS][ML_MAILBOX_MAX];
	int same;
	int error;

	/* Marked by their use; a name that is only usual loses to the marked one. */
	reset(SETTINGS, "{\"name\":\"INBOX\"},{\"name\":\"Trash\"},{\"name\":\"Junkbin\",\"use\":\"\\\\Trash\"},"
	    "{\"name\":\"Sent\",\"use\":\"\\\\Sent\"},{\"name\":\"Drafts\",\"use\":\"\\\\Drafts\"},"
	    "{\"name\":\"Archive\",\"use\":\"\\\\Archive\"}");
	make_account(&account, 1, 1);
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	error = ml_imap_folders(&imap, names);
	CHECK(error == 0);
	same = strcmp(names[ML_INBOX], "INBOX");
	CHECK(same == 0);
	same = strcmp(names[ML_SENT], "Sent");
	CHECK(same == 0);
	same = strcmp(names[ML_DRAFTS], "Drafts");
	CHECK(same == 0);
	same = strcmp(names[ML_ARCHIVE], "Archive");
	CHECK(same == 0);
	same = strcmp(names[ML_TRASH], "Junkbin");
	CHECK(same == 0);
	ml_imap_close(&imap);

	/* Japanese names in modified UTF-7, the trash's as a literal; a \Noselect folder is not one. */
	reset(SETTINGS, "{\"name\":\"INBOX\"},{\"name\":\"Sent\",\"noselect\":true},{\"name\":\"&kAFP4W4IMH8-\"},"
	    "{\"name\":\"&Tgtm+DBN-\"},{\"name\":\"&MKIw,DCrMKQw1g-\"},{\"name\":\"&MFQwf3ux-\",\"literal\":true}");
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	error = ml_imap_folders(&imap, names);
	CHECK(error == 0);
	same = strcmp(names[ML_SENT], "&kAFP4W4IMH8-");
	CHECK(same == 0);
	same = strcmp(names[ML_DRAFTS], "&Tgtm+DBN-");
	CHECK(same == 0);
	same = strcmp(names[ML_ARCHIVE], "&MKIw,DCrMKQw1g-");
	CHECK(same == 0);
	same = strcmp(names[ML_TRASH], "&MFQwf3ux-");
	CHECK(same == 0);
	ml_imap_close(&imap);
}

/* A wrong password, and servers that do not take STARTTLS. */
static void
test_refusals(void)
{
	static struct ml_imap imap;
	struct ml_account_config account;
	const char *receivers[1];
	char words[256];
	unsigned long count;
	int found;
	int error;

	receivers[0] = "b@example.org";

	/* The wrong password, to both servers. */
	reset(SETTINGS, THREE_MAILS);
	make_account(&account, 1, 1);
	(void)snprintf(account.password, sizeof(account.password), "wrong");
	error = ml_imap_open(&imap, &account);
	CHECK(error == EACCES);
	CHECK(imap.error[0] != '\0');
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error == EACCES);

	/* STARTTLS refused: the password never goes. */
	reset(SETTINGS, THREE_MAILS);
	plan("[{\"on\":\"STARTTLS\",\"do\":\"no\"}]");
	make_account(&account, 0, 0);
	error = ml_imap_open(&imap, &account);
	CHECK(error == ML_ERROR_NO_TLS);
	found = transcript_has("LOGIN");
	CHECK(!found);

	/* STARTTLS not offered. */
	reset(SETTINGS ",\"caps\":\"IMAP4rev1\",\"smtp_starttls\":false", THREE_MAILS);
	error = ml_imap_open(&imap, &account);
	CHECK(error == ML_ERROR_NO_TLS);
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error == ML_ERROR_NO_TLS);
	found = transcript_has("LOGIN");
	CHECK(!found);
	count = stat_count("SMTP AUTH");
	CHECK(count == 0UL);

	/* STARTTLS offered by the SMTP server and then refused: an error, and no login. */
	reset(SETTINGS, THREE_MAILS);
	plan("[{\"on\":\"SMTP STARTTLS\",\"do\":\"no\",\"code\":454}]");
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error != 0);
	found = transcript_has("LOGIN");
	CHECK(!found);
}

/* A certificate that does not verify, and the pin that trusts it. */
static void
test_certificate(void)
{
	static struct ml_imap imap;
	struct ml_account_config account;
	const char *receivers[1];
	char words[256];
	const char *fingerprint;
	size_t length;
	int tls;
	int error;

	receivers[0] = "b@example.org";
	reset(SETTINGS ",\"cert\":\"bad\"", THREE_MAILS);

	/* TLS from the start and STARTTLS. */
	for (tls = 0; tls < 2; tls++) {
		make_account(&account, tls, tls);
		error = ml_imap_open(&imap, &account);
		CHECK(error == ML_ERROR_UNTRUSTED);
		fingerprint = ml_tls_fingerprint();
		length = strlen(fingerprint);
		CHECK(length == 64U);

		/* Pinned, it is taken. */
		(void)snprintf(account.imap.pin, sizeof(account.imap.pin), "%s", fingerprint);
		error = ml_imap_open(&imap, &account);
		CHECK(error == 0);
		ml_imap_close(&imap);
	}

	/* The SMTP server's too. */
	make_account(&account, 1, 1);
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error == ML_ERROR_UNTRUSTED);
}

/* The latest 50 of 60 messages, and those after a UID. */
static void
test_fetch(void)
{
	static struct ml_imap imap;
	struct fetched seen;
	uint32_t exists;
	int error;

	reset(SETTINGS, "{\"name\":\"INBOX\",\"count\":60}," OTHER_FOLDERS);
	open_selected(&imap, "INBOX");
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error == 0);
	CHECK(exists == 60U);

	/* The latest 50. */
	memset(&seen, 0, sizeof(seen));
	error = ml_imap_fetch(&imap, 0, 50, note_fetched, &seen);
	CHECK(error == 0);
	CHECK(seen.count == 50U);
	CHECK(seen.first == 11U);
	CHECK(seen.last == 60U);
	CHECK(seen.length == seen.size);

	/* From a UID on. */
	memset(&seen, 0, sizeof(seen));
	error = ml_imap_fetch(&imap, 58, 50, note_fetched, &seen);
	CHECK(error == 0);
	CHECK(seen.count == 3U);
	CHECK(seen.first == 58U);

	/* Nothing newer: the server's answer for "100:*" (the last message) is dropped. */
	memset(&seen, 0, sizeof(seen));
	error = ml_imap_fetch(&imap, 100, 50, note_fetched, &seen);
	CHECK(error == 0);
	CHECK(seen.count == 0U);
	ml_imap_close(&imap);
}

/* A flag, a move and a delete, with and without MOVE and UIDPLUS. */
static void
test_changes(void)
{
	static struct ml_imap imap;
	static char part[4096];
	unsigned long count;
	unsigned rows;
	int found;
	int error;

	/* With MOVE and UIDPLUS. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	error = ml_imap_flag(&imap, 1, "\\Seen", 1);
	CHECK(error == 0);
	folder_part("INBOX", part, sizeof(part));
	found = part_has(part, 1, "[\"\\\\Seen\"]", "<m1@example.org>");
	CHECK(found);
	error = ml_imap_flag(&imap, 1, "\\Seen", 0);
	CHECK(error == 0);
	folder_part("INBOX", part, sizeof(part));
	found = part_has(part, 1, "[]", "<m1@example.org>");
	CHECK(found);
	error = ml_imap_move(&imap, 2, "Trash");
	CHECK(error == 0);
	folder_part("Trash", part, sizeof(part));
	found = part_has(part, 1, "[]", "<m2@example.org>");
	CHECK(found);
	error = ml_imap_delete(&imap, 3);
	CHECK(error == 0);
	folder_part("INBOX", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 1U);
	count = stat_count("UID MOVE");
	CHECK(count == 1UL);
	count = stat_count("UID EXPUNGE");
	CHECK(count == 1UL);
	ml_imap_close(&imap);

	/* Without them: COPY, \Deleted and EXPUNGE. */
	reset(SETTINGS ",\"caps\":\"IMAP4rev1 IDLE STARTTLS\"", THREE_MAILS);
	open_selected(&imap, "INBOX");
	CHECK(imap.capabilities == 0U);
	error = ml_imap_move(&imap, 2, "Archive");
	CHECK(error == 0);
	folder_part("Archive", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 1U);
	folder_part("INBOX", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 2U);
	count = stat_count("UID MOVE");
	CHECK(count == 0UL);
	count = stat_count("UID COPY");
	CHECK(count == 1UL);
	count = stat_count("UID STORE");
	CHECK(count == 1UL);
	count = stat_count("EXPUNGE");
	CHECK(count == 1UL);
	count = stat_count("UID EXPUNGE");
	CHECK(count == 0UL);
	ml_imap_close(&imap);
}

/* A message larger than a fetch takes: its words and its file's name from its structure. */
static void
test_large(void)
{
	static struct ml_imap imap;
	static struct ml_parsed parsed;
	struct fetched seen;
	const char *words;
	int same;
	int error;

	reset(SETTINGS, "{\"name\":\"INBOX\",\"mail\":[{\"large\":true}]}," OTHER_FOLDERS);
	open_selected(&imap, "INBOX");

	/* The plain fetch gives its first ML_FETCH_BYTES. */
	memset(&seen, 0, sizeof(seen));
	error = ml_imap_fetch(&imap, 0, 50, note_fetched, &seen);
	CHECK(error == 0);
	CHECK(seen.count == 1U);
	CHECK(seen.size > ML_FETCH_BYTES);
	CHECK(seen.length == ML_FETCH_BYTES);

	/* By its structure: 256 times 6144 bytes of a file, then the words. */
	error = ml_imap_fetch_large(&imap, 1, &parsed);
	CHECK(error == 0);
	same = strcmp(parsed.file_name, "big.bin");
	CHECK(same == 0);
	CHECK(parsed.file_size == (size_t)256 * 6144);
	CHECK(parsed.body != NULL);
	words = strstr(parsed.body, "\xe5\xa4\xa7\xe3\x81\x8d\xe3\x81\xaa\xe6\xb7\xbb\xe4\xbb\x98");
	CHECK(words != NULL);
	ml_mime_release(&parsed);
	ml_imap_close(&imap);
}

/* A message appended to Sent, and a new one told by IDLE. */
static void
test_append_idle(void)
{
	static struct ml_imap imap;
	static char part[4096];
	const char *raw = "Message-ID: <append@example.net>\r\nSubject: s\r\n\r\nbody\r\n";
	double started;
	double elapsed;
	uint32_t exists;
	unsigned rows;
	int arrived;
	int found;
	int error;

	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");

	/* Appended, read. */
	error = ml_imap_append(&imap, "Sent", raw, strlen(raw));
	CHECK(error == 0);
	folder_part("Sent", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 1U);
	found = part_has(part, 1, "[\"\\\\Seen\"]", "<append@example.net>");
	CHECK(found);

	/* A message that comes while idling is known within a second. */
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error == 0);
	error = ml_imap_idle_start(&imap);
	CHECK(error == 0);
	started = seconds();
	change("{\"op\":\"put\",\"folder\":\"INBOX\",\"subject\":\"new\",\"mid\":\"<new@example.org>\"}");
	imap.conn.timeout_ms = 1000;
	arrived = 0;
	error = ml_imap_idle_take(&imap, &arrived);
	CHECK(error == 0);
	CHECK(arrived == 1);
	elapsed = seconds() - started;
	CHECK(elapsed < 1.0);
	CHECK(imap.exists == exists + 1U);
	error = ml_imap_idle_stop(&imap);
	CHECK(error == 0);
	ml_imap_close(&imap);
}

/* A reply cut in the middle, and a goodbye: errors, at once. */
static void
test_broken(void)
{
	static struct ml_imap imap;
	struct fetched seen;
	uint32_t exists;
	double started;
	double elapsed;
	int found;
	int error;

	/* Cut in the FETCH's answer. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"FETCH\",\"do\":\"cut\",\"bytes\":100}]");
	memset(&seen, 0, sizeof(seen));
	started = seconds();
	error = ml_imap_fetch(&imap, 0, 50, note_fetched, &seen);
	CHECK(error != 0);
	elapsed = seconds() - started;
	CHECK(elapsed < 3.0);
	ml_imap_close(&imap);

	/* A BYE instead of the answer. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"SELECT\",\"do\":\"bye\",\"text\":\"restarting\"}]");
	started = seconds();
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error != 0);
	elapsed = seconds() - started;
	CHECK(elapsed < 3.0);
	found = strstr(imap.error, "restarting") != NULL;
	CHECK(found);
	ml_imap_close(&imap);
}

/* The rest of the failures a plan can make. */
static void
test_plans(void)
{
	static struct ml_imap imap;
	static char part[4096];
	const char *raw = "Message-ID: <done@example.net>\r\n\r\nbody\r\n";
	uint32_t exists;
	double started;
	double elapsed;
	unsigned rows;
	int found;
	int error;

	/* NO and BAD. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"UID STORE\",\"do\":\"no\",\"text\":\"not now\"},{\"on\":\"UID STORE\",\"do\":\"bad\"}]");
	error = ml_imap_flag(&imap, 1, "\\Seen", 1);
	CHECK(error == EACCES);
	error = ml_imap_flag(&imap, 1, "\\Seen", 1);
	CHECK(error == EPROTO);

	/* Cut without doing: nothing changed. */
	plan("[{\"on\":\"UID STORE\",\"do\":\"drop\"}]");
	error = ml_imap_flag(&imap, 1, "\\Seen", 1);
	CHECK(error == EPIPE);
	ml_imap_close(&imap);
	folder_part("INBOX", part, sizeof(part));
	found = part_has(part, 1, "[]", "<m1@example.org>");
	CHECK(found);

	/* Done, then cut: the server has it. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"APPEND\",\"do\":\"done_drop\"}]");
	error = ml_imap_append(&imap, "Sent", raw, strlen(raw));
	CHECK(error == EPIPE);
	ml_imap_close(&imap);
	folder_part("Sent", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 1U);

	/* No answer at all. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"SELECT\",\"do\":\"silent\",\"seconds\":5}]");
	imap.conn.timeout_ms = 1000;
	started = seconds();
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error == ETIMEDOUT);
	elapsed = seconds() - started;
	CHECK(elapsed < 3.0);
	ml_imap_close(&imap);

	/* A late answer, and lines that were not asked for before it. */
	reset(SETTINGS, THREE_MAILS);
	open_selected(&imap, "INBOX");
	plan("[{\"on\":\"SELECT\",\"do\":\"slow\",\"seconds\":0.3},"
	    "{\"on\":\"SELECT\",\"do\":\"extra\",\"lines\":[\"* 7 RECENT\",\"* OK [ALERT] note\"]}]");
	started = seconds();
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error == 0);
	CHECK(exists == 3U);
	elapsed = seconds() - started;
	CHECK(elapsed >= 0.25);
	error = ml_imap_select(&imap, "INBOX", &exists);
	CHECK(error == 0);
	CHECK(exists == 3U);
	ml_imap_close(&imap);
}

/* Messages sent over TLS and with STARTTLS, with AUTH PLAIN and LOGIN. */
static void
test_send(void)
{
	struct ml_account_config account;
	const char *receivers[2];
	static char expected[512];
	char words[256];
	static const char *const methods[2] = { "PLAIN", "LOGIN" };
	char settings[256];
	char key[64];
	unsigned long count;
	int method;
	int tls;
	int found;
	int error;

	receivers[0] = "b@example.org";
	receivers[1] = "a@example.org";

	/* Each way in, with each login. */
	for (method = 0; method < 2; method++) {
		for (tls = 0; tls < 2; tls++) {
			(void)snprintf(settings, sizeof(settings), SETTINGS ",\"smtp_auth\":\"%s\"", methods[method]);
			reset(settings, THREE_MAILS);
			make_account(&account, 1, tls);
			error = ml_smtp_send(&account, receivers, 2, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
			CHECK(error == 0);
			count = stat_count("SMTP .");
			CHECK(count == 1UL);
			(void)snprintf(key, sizeof(key), "SMTP AUTH %s", methods[method]);
			count = stat_count(key);
			CHECK(count == 1UL);

			/* One message, its size as written (one dot for each leading one), its receivers in order. */
			(void)snprintf(expected, sizeof(expected),
			    "\"smtp\":[{\"from\":\"%s\",\"mid\":\"<sent-1@example.net>\",\"size\":%zu,"
			    "\"to\":[\"b@example.org\",\"a@example.org\"]}]", USER, strlen(DOT_MESSAGE));
			found = state_has(expected);
			CHECK(found);
		}
	}

	/* A server with Gmail's extensions keeps it in Sent by itself. */
	reset(SETTINGS ",\"caps\":\"IMAP4rev1 IDLE STARTTLS X-GM-EXT-1\"", THREE_MAILS);
	make_account(&account, 1, 1);
	error = ml_smtp_send(&account, receivers, 2, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error == 0);
	found = state_has("\"<sent-1@example.net>\",");
	CHECK(found);
}

/* A receiver refused, and a message taken whose answer is lost. */
static void
test_send_refused(void)
{
	struct ml_account_config account;
	const char *receivers[2];
	char words[256];
	unsigned long count;
	int found;
	int error;

	receivers[0] = "b@example.org";
	receivers[1] = "bad@example.org";
	make_account(&account, 1, 1);

	/* The second receiver refused: nothing is sent. */
	reset(SETTINGS, THREE_MAILS);
	plan("[{\"on\":\"SMTP RCPT\",\"match\":\"bad@\",\"do\":\"no\",\"code\":550}]");
	error = ml_smtp_send(&account, receivers, 2, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error != 0);
	found = state_has("\"smtp\":[]");
	CHECK(found);
	count = stat_count("SMTP DATA");
	CHECK(count == 0UL);

	/* Taken, then the connection cut before the answer: an error, yet the server has it. */
	reset(SETTINGS, THREE_MAILS);
	plan("[{\"on\":\"SMTP .\",\"do\":\"done_drop\"}]");
	error = ml_smtp_send(&account, receivers, 1, DOT_MESSAGE, strlen(DOT_MESSAGE), words, sizeof(words));
	CHECK(error != 0);
	found = state_has("\"mid\":\"<sent-1@example.net>\"");
	CHECK(found);
}

/* Changes made through the control, as the server's state shows them. */
static void
test_control(void)
{
	static struct ml_imap imap;
	static char part[4096];
	struct ml_account_config account;
	double started;
	double elapsed;
	unsigned rows;
	int found;
	int error;

	reset(SETTINGS, THREE_MAILS);

	/* Folders made, renamed and removed. */
	change("{\"op\":\"folder_put\",\"folder\":\"Work\"}");
	found = state_has("\"Work\":{");
	CHECK(found);
	change("{\"op\":\"folder_rename\",\"folder\":\"Work\",\"to\":\"Done\"}");
	found = state_has("\"Done\":{");
	CHECK(found);
	found = state_has("\"Work\":{");
	CHECK(!found);
	change("{\"op\":\"folder_remove\",\"folder\":\"Done\"}");
	found = state_has("\"Done\":{");
	CHECK(!found);

	/* Messages put, flagged, moved and removed. */
	change("{\"op\":\"put\",\"folder\":\"INBOX\",\"raw64\":"
	    "\"TWVzc2FnZS1JRDogPHJhd0BleGFtcGxlLm9yZz4NCg0KcmF3IHdvcmRzDQo=\"}");
	change("{\"op\":\"flag\",\"folder\":\"INBOX\",\"uid\":4,\"add\":[\"\\\\Flagged\",\"\\\\Seen\"]}");
	change("{\"op\":\"flag\",\"folder\":\"INBOX\",\"uid\":4,\"remove\":[\"\\\\Seen\"]}");
	folder_part("INBOX", part, sizeof(part));
	found = part_has(part, 4, "[\"\\\\Flagged\"]", "<raw@example.org>");
	CHECK(found);
	change("{\"op\":\"move\",\"folder\":\"INBOX\",\"uid\":4,\"to\":\"Archive\"}");
	folder_part("Archive", part, sizeof(part));
	found = part_has(part, 1, "[\"\\\\Flagged\"]", "<raw@example.org>");
	CHECK(found);
	change("{\"op\":\"remove\",\"folder\":\"INBOX\",\"uid\":1}");
	folder_part("INBOX", part, sizeof(part));
	rows = part_rows(part);
	CHECK(rows == 2U);
	found = part_has(part, 2, "[]", "<m2@example.org>");
	CHECK(found);

	/* New numbers: the same UID names another message. */
	change("{\"op\":\"validity\",\"folder\":\"INBOX\",\"value\":900}");
	folder_part("INBOX", part, sizeof(part));
	found = part_has(part, 2, "[]", "<m3@example.org>");
	CHECK(found);
	found = strstr(part, "\"validity\":900") != NULL;
	CHECK(found);

	/* A new password, and a greeting that takes its time. */
	make_account(&account, 1, 1);
	change("{\"op\":\"set\",\"password\":\"other\"}");
	error = ml_imap_open(&imap, &account);
	CHECK(error == EACCES);
	change("{\"op\":\"set\",\"password\":\"" PASSWORD "\",\"greeting_delay\":0.3}");
	started = seconds();
	error = ml_imap_open(&imap, &account);
	CHECK(error == 0);
	elapsed = seconds() - started;
	CHECK(elapsed >= 0.25);
	ml_imap_close(&imap);
}
