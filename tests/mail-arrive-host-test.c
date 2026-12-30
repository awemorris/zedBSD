/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what Mail's resident tells of: mailsync runs against
 * accountd-fake and the fake Microsoft Graph, and a stand-in compositor
 * writes one line for every notification and every arrival of mail it is
 * told, which the test reads.  A line is "N" with the app, the title and the
 * words of a notification, or "A" with the account, the sender, the subject
 * and the sign-in code of an arrival, parted by tabs.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/stage.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/waiting.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ID_A		"11111111111111111111111111111111"
#define ADDRESS		"secret93@example.com"
#define SENDER		"SECRET_SENDER_94"
#define SUBJECT		"SECRET_SUBJECT_91"

/* The codes of the bodies: one looked for, one in a body too large, one in an old message. */
#define CODE_NEW	"Q7ZK9X"
#define CODE_LARGE	"BIG7Q2"
#define CODE_OLD	"OLD4X9"

/* A body larger than one a code is looked for in. */
#define LARGE_BYTES	(1100U * 1024U)

/* The receiver the service refuses. */
#define NOBODY		"nobody@example.com"

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* The most lines of notes the test reads, and the room of one. */
#define NOTES_MOST	256U
#define NOTE_ROOM	1400U

/* A running daemon with its account daemon, its socket and its notes. */
struct world {
	char home[256];
	char acct_sock[300];
	char acct_file[300];
	char notes[300];
	pid_t acct;
	pid_t daemon;
	struct ol_watch *watch;
};

/* A buffer that grows while a request's JSON is written. */
struct text {
	char *bytes;
	size_t length;
	size_t room;
};

/* The notes read at one time. */
struct notes {
	char lines[NOTES_MOST][NOTE_ROOM];
	size_t count;
};

static const char *const account_a =
	ID_A "\t1\t1\t0\t" ADDRESS "\tMailUser\tMB_TOK_SECRET_A\t3600\n";

static int test_failures;
static const char *daemon_binary;
static const char *acct_binary;
static const char *homes_dir;
static unsigned service_port;
static unsigned control_port;
static const char *ca_file;
static const char *daemon_log;
static const char *run_dir;
static unsigned world_count;
static struct notes notes;

/* The plan that refuses every send for its receiver. */
static const char *const refuse_send =
	"{\"rules\":[{\"when\":{\"method\":\"POST\",\"path\":\".*/send$\",\"count\":null},"
	"\"do\":{\"status\":400,\"reason\":\"ErrorInvalidRecipients\"}}]}";


/* Where the next daemon started stops itself at a send's record; NULL: nowhere. */
static const char *daemon_stop;

static void do_check(int cond, int line, const char *expr);
static int64_t mono_ms(void);
static void sleep_ms(int ms);
static void mkdir_p(const char *path);
static void text_add(struct text *text, const char *format, ...);
static int ctrl_http(const char *method, const char *path, const char *body, char **out_body);
static void server_change(const char *json);
static void server_plan(const char *json);
static void server_reset(void);
static int64_t server_requests(const char *part);
static void server_message(const char *folder, const char *id, int age, const char *more);
static void server_new(const char *folder, const char *id);
static char *mailbox_data(unsigned inbox);
static void world_start(struct world *world, const char *data);
static void world_daemon(struct world *world);
static int world_stop_daemon(struct world *world, int signal_number);
static void world_end(struct world *world);
static void on_watch_notify(void *context);
static int status_of(struct world *world, const char *id, struct ol_status_account *account);
static int wait_phase(struct world *world, const char *phase, int timeout_ms);
static size_t db_count(const struct world *world, const char *prefix);
static int wait_count(const struct world *world, const char *folder_id, size_t count, int timeout_ms);
static void send_sync(struct world *world);
static void send_front(struct world *world, const char *folder_id);
static void notes_read(const struct world *world);
static size_t notes_of(const struct world *world, const char *kind);
static int wait_notes(const struct world *world, const char *kind, size_t count, int timeout_ms);
static int note_is(const struct world *world, const char *kind, const char *one, const char *two, const char *three, const char *four);
static void message_key(const char *folder_id, const char *id, char *key, size_t room);
static void world_stop(struct world *world);
static void run_and_count(struct world *world, size_t inbox, size_t told, size_t arrived);
static void put_change(const struct world *world, struct ol_change *change);
static void test_first_and_new(void);
static void test_numbers(void);
static void test_quiet_ones(void);
static void test_waiting_and_stopped(void);
static void test_codes(void);
static void test_unsent(void);
static void test_unsent_quiet(void);
static void test_unsent_stopped(void);
static void test_press(void);
static void server_raw(const char *id, int age, const char *code, size_t padding);
static size_t base64_text(const unsigned char *bytes, size_t length, char *text);
static void send_take(struct world *world);
static void put_letter(const struct world *world, unsigned number, char uuid[37]);
static void hold_blocked(const struct world *world, const char *word);
static void stage_sent(const struct world *world, const char *uuid);
static unsigned blocked_count(struct world *world);
static int wait_blocked(struct world *world, unsigned count, int timeout_ms);
static unsigned queue_how(void *context, const struct ol_change *change);
static void queue_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned queue_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_join(void *context, struct ol_change *earlier, const struct ol_change *later);

/* What the test's own handle of the queue is opened with: nothing is sent through it. */
static const struct ol_queue_ops test_ops = {
	queue_how,
	queue_send,
	queue_probe,
	queue_now,
	queue_same,
	queue_conflict,
	queue_join,
	NULL
};

int
main(
	int argc,
	char **argv)
{
	if (argc != 9) {
		fprintf(stderr, "usage: %s BIN ACCT HOMES PORT CTRL CA LOG RUN\n", argv[0]);
		return 2;
	}
	daemon_binary = argv[1];
	acct_binary = argv[2];
	homes_dir = argv[3];
	service_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	ca_file = argv[6];
	daemon_log = argv[7];
	run_dir = argv[8];

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_first_and_new();
	test_numbers();
	test_quiet_ones();
	test_waiting_and_stopped();
	test_codes();
	test_unsent();
	test_unsent_quiet();
	test_unsent_stopped();
	test_press();

	if (test_failures != 0) {
		printf("mail-arrive: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("mail-arrive: all tests passed\n");
	return 0;
}

/* The first reading tells nothing; a message that comes afterwards is told once. */
static void
test_first_and_new(void)
{
	struct world world;
	char *data;

	data = mailbox_data(5U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 5U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 0U);
	CHECK(notes_of(&world, "A") == 0U);

	server_new("F-INBOX", "IN-NEW");
	send_sync(&world);
	CHECK(wait_count(&world, "F-INBOX", 6U, 10000));
	CHECK(wait_notes(&world, "N", 1U, 5000));
	CHECK(wait_notes(&world, "A", 1U, 5000));
	CHECK(note_is(&world, "N", "mailer", "New mail from " SENDER, SUBJECT " IN-NEW", ""));
	CHECK(note_is(&world, "A", ADDRESS, SENDER, SUBJECT " IN-NEW", ""));
	send_sync(&world);
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 1U);

	world_end(&world);
	printf("A1 done\n");
}

/* Three new messages are told one by one; four or more in one line, with their number. */
static void
test_numbers(void)
{
	struct world world;
	char id[16];
	char *data;
	unsigned at;

	data = mailbox_data(2U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 2U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));

	/* Three, which came while the resident was stopped. */
	world_stop(&world);
	for (at = 0U; at < 3U; at++) {
		(void)snprintf(id, sizeof(id), "THREE%u", at);
		server_new("F-INBOX", id);
	}
	run_and_count(&world, 5U, 3U, 3U);
	CHECK(note_is(&world, "N", "mailer", "New mail from " SENDER, SUBJECT " THREE1", ""));

	/* Four: one line, and no arrival is told of them. */
	world_stop(&world);
	for (at = 0U; at < 4U; at++) {
		(void)snprintf(id, sizeof(id), "FOUR%u", at);
		server_new("F-INBOX", id);
	}
	run_and_count(&world, 9U, 4U, 3U);
	CHECK(note_is(&world, "N", "mailer", "4 new messages", ADDRESS, ""));

	/* Eighty: one line with the number, more than are kept. */
	world_stop(&world);
	for (at = 0U; at < 80U; at++) {
		(void)snprintf(id, sizeof(id), "MANY%02u", at);
		server_new("F-INBOX", id);
	}
	run_and_count(&world, 89U, 5U, 3U);
	CHECK(note_is(&world, "N", "mailer", "80 new messages", ADDRESS, ""));

	world_end(&world);
	printf("A2 done\n");
}

/*
 * Nothing is told of a message read already, an old one, one of another
 * folder, a draft, a change of one there, or a reading from the start.
 */
static void
test_quiet_ones(void)
{
	struct world world;
	char *data;

	data = mailbox_data(3U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 3U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));

	server_message("F-INBOX", "IN-READ", 0, ",\"read\":true");
	server_message("F-INBOX", "IN-OLD", 7200, "");
	server_message("F-INBOX", "IN-DRAFT", 0, ",\"draft\":true");
	server_new("F-SENT", "SENT-NEW");
	server_change("{\"op\":\"msg_patch\",\"id\":\"IN0001\",\"subject\":\"" SUBJECT " changed\"}");
	send_front(&world, "F-SENT");
	send_sync(&world);
	CHECK(wait_count(&world, "F-INBOX", 6U, 10000));
	CHECK(wait_count(&world, "F-SENT", 1U, 10000));
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 0U);
	CHECK(notes_of(&world, "A") == 0U);

	/* The mark is too old: everything is read again, and a new message in it is not told. */
	server_reset();
	server_change("{\"op\":\"expire_marks\"}");
	server_new("F-INBOX", "IN-WHOLE");
	send_sync(&world);
	CHECK(wait_count(&world, "F-INBOX", 7U, 10000));
	sleep_ms(700);
	CHECK(server_requests("/F-INBOX/messages/delta") >= 2);
	CHECK(notes_of(&world, "N") == 0U);

	/* The one after it is told, as before. */
	server_new("F-INBOX", "IN-AFTER");
	send_sync(&world);
	CHECK(wait_notes(&world, "N", 1U, 5000));
	CHECK(note_is(&world, "N", "mailer", "New mail from " SENDER, SUBJECT " IN-AFTER", ""));

	world_end(&world);
	printf("A3 done\n");
}

/*
 * A message the window has asked to take out of the inbox while the round
 * that brings it goes on is not told; after a stop, only what came within an
 * hour is.
 */
static void
test_waiting_and_stopped(void)
{
	struct world world;
	struct ol_change change;
	char key[MB_KEY_ROOM];
	char inbox[MB_STREAM_ROOM];
	char trash[MB_STREAM_ROOM];
	char *data;
	int64_t end;

	data = mailbox_data(2U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 2U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));

	/* The delta of the inbox comes late, and the writes are not taken. */
	world_stop(&world);
	server_new("F-INBOX", "IN-DEL");
	server_new("F-INBOX", "IN-OK");
	server_reset();
	server_plan("{\"rules\":["
		"{\"when\":{\"path\":\".*/F-INBOX/messages/delta\",\"count\":1},\"do\":{\"delay_ms\":1500}},"
		"{\"when\":{\"method\":\"POST|PATCH|DELETE\",\"path\":\".*/messages/.*\",\"count\":null},\"do\":{\"status\":503}}]}");
	world_daemon(&world);
	end = mono_ms() + 10000;
	while (server_requests("/F-INBOX/messages/delta") < 1 && mono_ms() < end)
		sleep_ms(10);
	CHECK(mb_stream("F-INBOX", inbox) == 0);
	CHECK(mb_stream("F-TRASH", trash) == 0);
	message_key("F-INBOX", "IN-DEL", key, sizeof(key));
	memset(&change, 0, sizeof(change));
	CHECK(mb_change_move(key, inbox, trash, &change) == 0);
	put_change(&world, &change);
	CHECK(wait_count(&world, "F-INBOX", 4U, 10000));
	CHECK(wait_notes(&world, "N", 1U, 5000));
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 1U);
	CHECK(note_is(&world, "N", "mailer", "New mail from " SENDER, SUBJECT " IN-OK", ""));
	CHECK(db_count(&world, "q/") == 1U);
	server_plan("{\"rules\":[]}");

	/* Stopped while two came, one five minutes ago and one two hours ago. */
	world_stop(&world);
	server_message("F-INBOX", "IN-FIVE", 300, "");
	server_message("F-INBOX", "IN-TWO", 7200, "");
	world_daemon(&world);
	CHECK(wait_notes(&world, "N", 2U, 10000));
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 2U);
	CHECK(note_is(&world, "N", "mailer", "New mail from " SENDER, SUBJECT " IN-FIVE", ""));

	world_end(&world);
	printf("A4 done\n");
}

/*
 * A sign-in code of a new message is told to the compositor; a body too
 * large, one that cannot be had, and an old message are told without one.
 */
static void
test_codes(void)
{
	struct world world;
	char *data;

	data = mailbox_data(1U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 1U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));

	server_reset();
	server_raw("IN-CODE", 0, CODE_NEW, 0U);
	send_sync(&world);
	CHECK(wait_notes(&world, "A", 1U, 10000));
	CHECK(note_is(&world, "A", ADDRESS, SENDER, SUBJECT " IN-CODE", CODE_NEW));
	CHECK(server_requests("/IN-CODE/$value") == 1);

	/* One too large, one the service has no body of, and one of twenty minutes ago. */
	world_stop(&world);
	server_raw("IN-LARGE", 0, CODE_LARGE, LARGE_BYTES);
	server_new("F-INBOX", "IN-GONE");
	server_raw("IN-OLD", 1200, CODE_OLD, 0U);
	server_reset();
	server_plan("{\"rules\":[{\"when\":{\"path\":\".*/IN-GONE/\\\\$value\",\"count\":null},"
		"\"do\":{\"status\":404,\"reason\":\"ErrorItemNotFound\"}}]}");
	run_and_count(&world, 5U, 4U, 4U);
	CHECK(note_is(&world, "A", ADDRESS, SENDER, SUBJECT " IN-LARGE", ""));
	CHECK(note_is(&world, "A", ADDRESS, SENDER, SUBJECT " IN-GONE", ""));
	CHECK(note_is(&world, "A", ADDRESS, SENDER, SUBJECT " IN-OLD", ""));
	CHECK(server_requests("/IN-LARGE/$value") == 1);
	CHECK(server_requests("/IN-OLD/$value") == 0);
	server_plan("{\"rules\":[]}");

	world_end(&world);
	printf("A5 done\n");
}

/*
 * A send the service refuses is told once: not again by a later round, a new
 * start or a second refusal; five at once are one line.
 */
static void
test_unsent(void)
{
	struct world world;
	char uuid[37];
	char *data;
	uint32_t request;
	unsigned at;
	int64_t end;

	data = mailbox_data(1U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 1U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));
	server_reset();
	server_plan(refuse_send);

	put_letter(&world, 0U, uuid);
	send_take(&world);
	CHECK(wait_blocked(&world, 1U, 20000));
	send_sync(&world);
	CHECK(wait_notes(&world, "N", 1U, 10000));
	CHECK(note_is(&world, "N", "mailer", "A message could not be sent", SUBJECT " refused 0", ""));

	/* A later round, and a new start. */
	send_sync(&world);
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 1U);
	world_stop(&world);
	world_daemon(&world);
	send_sync(&world);
	sleep_ms(1500);
	CHECK(notes_of(&world, "N") == 1U);

	/* The user sends it again, and it is refused again. */
	(void)ol_watch_send(world.watch, 0U, OL_OP_RETRY, "{\"account\":\"" ID_A "\"}", &request);
	end = mono_ms() + 20000;
	while (server_requests("/send") < 2 && mono_ms() < end)
		sleep_ms(50);
	CHECK(server_requests("/send") >= 2);
	CHECK(wait_blocked(&world, 1U, 20000));
	send_sync(&world);
	sleep_ms(1500);
	CHECK(notes_of(&world, "N") == 1U);

	/* Five more, refused before the next round: one line. */
	world_stop(&world);
	for (at = 1U; at <= 5U; at++)
		put_letter(&world, at, uuid);
	world_daemon(&world);
	CHECK(wait_blocked(&world, 6U, 20000));
	send_sync(&world);
	CHECK(wait_notes(&world, "N", 2U, 10000));
	sleep_ms(700);
	CHECK(notes_of(&world, "N") == 2U);
	CHECK(note_is(&world, "N", "mailer", "5 messages could not be sent", ADDRESS, ""));
	server_plan("{\"rules\":[]}");

	world_end(&world);
	printf("A6 done\n");
}

/* A send held for the account having come back, and one the service accepted, are not told. */
static void
test_unsent_quiet(void)
{
	struct world world;
	char returned[37];
	char sent[37];
	char *data;

	data = mailbox_data(1U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 1U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));
	world_stop(&world);

	put_letter(&world, 1U, returned);
	hold_blocked(&world, "returned");
	put_letter(&world, 2U, sent);
	hold_blocked(&world, "refused");
	stage_sent(&world, sent);

	world_daemon(&world);
	CHECK(wait_blocked(&world, 2U, 20000));
	send_sync(&world);
	sleep_ms(1500);
	CHECK(notes_of(&world, "N") == 0U);

	world_end(&world);
	printf("A6 quiet done\n");
}

/* Stopped just before or after the mark of having been told: told once at most. */
static void
test_unsent_stopped(void)
{
	struct world world;
	char uuid[37];
	char *data;

	data = mailbox_data(1U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 1U, 20000));
	CHECK(wait_phase(&world, "idle", 20000));
	world_stop(&world);

	/* Before the mark: nothing is told, and the next start tells it. */
	put_letter(&world, 1U, uuid);
	hold_blocked(&world, "refused");
	daemon_stop = "send_before_commit";
	world_daemon(&world);
	CHECK(world_stop_daemon(&world, 0) >= 0);
	CHECK(notes_of(&world, "N") == 0U);
	daemon_stop = NULL;
	world_daemon(&world);
	CHECK(wait_notes(&world, "N", 1U, 10000));
	world_stop(&world);

	/* After the mark: the notification is lost, never repeated. */
	put_letter(&world, 2U, uuid);
	hold_blocked(&world, "refused");
	daemon_stop = "send_after_commit";
	world_daemon(&world);
	CHECK(world_stop_daemon(&world, 0) >= 0);
	daemon_stop = NULL;
	world_daemon(&world);
	CHECK(wait_blocked(&world, 2U, 20000));
	send_sync(&world);
	sleep_ms(1500);
	CHECK(notes_of(&world, "N") == 1U);

	world_end(&world);
	printf("A6 stopped done\n");
}

/* A pressed notification starts Mail. */
static void
test_press(void)
{
	struct world world;
	struct stat status;
	char press[300];
	char started[300];
	char *data;
	FILE *file;
	int64_t end;

	data = mailbox_data(1U);
	world_start(&world, data);
	free(data);
	CHECK(wait_count(&world, "F-INBOX", 1U, 20000));

	(void)snprintf(press, sizeof(press), "%s/press", run_dir);
	(void)snprintf(started, sizeof(started), "%s/mailer.started", run_dir);
	CHECK(stat(started, &status) != 0);
	file = fopen(press, "w");
	if (file == NULL)
		abort();
	fclose(file);
	end = mono_ms() + 10000;
	while (stat(started, &status) != 0 && mono_ms() < end)
		sleep_ms(20);
	CHECK(stat(started, &status) == 0);

	world_end(&world);
	printf("A7 done\n");
}

static void
do_check(
	int cond,
	int line,
	const char *expr)
{
	if (cond != 0)
		return;
	test_failures++;
	printf("FAIL line %d: %s\n", line, expr);
}

static int64_t
mono_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void
sleep_ms(
	int ms)
{
	(void)poll(NULL, 0, ms);
}

/* Makes a directory and what leads to it. */
static void
mkdir_p(
	const char *path)
{
	char copy[512];
	char *slash;

	(void)snprintf(copy, sizeof(copy), "%s", path);
	for (slash = copy + 1; *slash != '\0'; slash++) {
		if (*slash != '/')
			continue;
		*slash = '\0';
		(void)mkdir(copy, 0700);
		*slash = '/';
	}
	(void)mkdir(copy, 0700);
}

/* Appends formatted text to a growing buffer. */
static void
text_add(
	struct text *text,
	const char *format,
	...)
{
	va_list arguments;
	char piece[1024];
	char *grown;
	int length;

	va_start(arguments, format);
	length = vsnprintf(piece, sizeof(piece), format, arguments);
	va_end(arguments);
	if (length < 0 || (size_t)length >= sizeof(piece))
		abort();
	while (text->length + (size_t)length + 1U > text->room) {
		text->room = text->room * 2U + 4096U;
		grown = realloc(text->bytes, text->room);
		if (grown == NULL)
			abort();
		text->bytes = grown;
	}
	memcpy(text->bytes + text->length, piece, (size_t)length + 1U);
	text->length += (size_t)length;
}

/* Asks the fake service's control port; the answer's body is the caller's. */
static int
ctrl_http(
	const char *method,
	const char *path,
	const char *body,
	char **out_body)
{
	struct sockaddr_in address;
	char head[512];
	struct text reply;
	char piece[4096];
	const char *start;
	size_t length;
	size_t done;
	ssize_t got;
	int fd;

	if (out_body != NULL)
		*out_body = NULL;
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)control_port);
	if (connect(fd, (const struct sockaddr *)&address, sizeof(address)) != 0) {
		(void)close(fd);
		return -1;
	}
	length = body != NULL ? strlen(body) : 0U;
	(void)snprintf(head, sizeof(head),
		"%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		method, path, length);
	if (write(fd, head, strlen(head)) != (ssize_t)strlen(head))
		abort();
	done = 0U;
	while (done < length) {
		got = write(fd, body + done, length - done);
		if (got <= 0)
			abort();
		done += (size_t)got;
	}
	memset(&reply, 0, sizeof(reply));
	for (;;) {
		got = read(fd, piece, sizeof(piece) - 1U);
		if (got <= 0)
			break;
		piece[got] = '\0';
		while (reply.length + (size_t)got + 1U > reply.room) {
			reply.room = reply.room * 2U + 8192U;
			reply.bytes = realloc(reply.bytes, reply.room);
			if (reply.bytes == NULL)
				abort();
		}
		memcpy(reply.bytes + reply.length, piece, (size_t)got + 1U);
		reply.length += (size_t)got;
	}
	(void)close(fd);
	if (out_body != NULL && reply.bytes != NULL) {
		start = strstr(reply.bytes, "\r\n\r\n");
		if (start != NULL)
			*out_body = strdup(start + 4);
	}
	free(reply.bytes);
	return 0;
}

static void
server_change(
	const char *json)
{
	CHECK(ctrl_http("POST", "/change", json, NULL) == 0);
}

static void
server_plan(
	const char *json)
{
	CHECK(ctrl_http("POST", "/plan", json, NULL) == 0);
}

static void
server_reset(void)
{
	CHECK(ctrl_http("POST", "/reset", "{}", NULL) == 0);
}

/* The requests the service has had whose "METHOD path" holds part. */
static int64_t
server_requests(
	const char *part)
{
	struct mj_value *root;
	struct mj_value *counts;
	struct mj_value *entry;
	char *body;
	int64_t total;

	body = NULL;
	root = NULL;
	total = 0;
	if (ctrl_http("GET", "/stats", NULL, &body) != 0 || body == NULL)
		return -1;
	if (ol_json_parse(body, strlen(body), &root) != 0) {
		free(body);
		return -1;
	}
	free(body);
	counts = ol_json_object(root, "counts");
	if (counts != NULL) {
		for (entry = counts->child; entry != NULL; entry = entry->next) {
			if (entry->key != NULL && strstr(entry->key, part) != NULL && entry->text != NULL)
				total += strtoll(entry->text, NULL, 10);
		}
	}
	mj_free(root);
	return total;
}

/* A new unread message of the fake, age seconds old; more: further members, each after a comma. */
static void
server_message(
	const char *folder,
	const char *id,
	int age,
	const char *more)
{
	struct text text;

	memset(&text, 0, sizeof(text));
	text_add(&text, "{\"op\":\"msg_put\",\"id\":\"%s\",\"folder\":\"%s\",\"subject\":\"" SUBJECT " %s\","
		"\"from\":[\"" SENDER "\",\"" ADDRESS "\"],\"date\":%lld,\"mid\":\"<%s@example.com>\"%s}",
		id, folder, id, (long long)time(NULL) - age, id, more);
	server_change(text.bytes);
	free(text.bytes);
}

/* A new unread message, received now. */
static void
server_new(
	const char *folder,
	const char *id)
{
	server_message(folder, id, 0, "");
}

/* The mailbox: the folders, and inbox unread messages received now; the caller's. */
static char *
mailbox_data(
	unsigned inbox)
{
	struct text text;
	long long now;
	unsigned at;

	memset(&text, 0, sizeof(text));
	now = (long long)time(NULL);
	text_add(&text, "{\"folders\":["
		"{\"id\":\"F-INBOX\",\"name\":\"Inbox\",\"well_known\":\"inbox\"},"
		"{\"id\":\"F-SENT\",\"name\":\"Sent Items\",\"well_known\":\"sentitems\"},"
		"{\"id\":\"F-DRAFT\",\"name\":\"Drafts\",\"well_known\":\"drafts\"},"
		"{\"id\":\"F-TRASH\",\"name\":\"Deleted Items\",\"well_known\":\"deleteditems\"},"
		"{\"id\":\"F-PROJ\",\"name\":\"Projects\"}],"
		"\"messages\":[");
	for (at = 0U; at < inbox; at++) {
		if (at != 0U)
			text_add(&text, ",");
		text_add(&text, "{\"id\":\"IN%04u\",\"folder\":\"F-INBOX\",\"subject\":\"" SUBJECT " IN%04u\","
			"\"from\":[\"" SENDER "\",\"" ADDRESS "\"],\"date\":%lld,\"mid\":\"<IN%04u@example.com>\"}",
			at, at, now, at);
	}
	text_add(&text, "]}");
	return text.bytes;
}

/* Loads the service's data, starts the account daemon and mailsync, and watches it. */
static void
world_start(
	struct world *world,
	const char *data)
{
	static const char *const kinds[1] = { "mail" };
	struct stat status;
	struct text load;
	FILE *file;
	pid_t pid;
	int at;

	memset(world, 0, sizeof(*world));
	world_count++;
	(void)snprintf(world->home, sizeof(world->home), "%s/%u", homes_dir, world_count);
	(void)snprintf(world->acct_sock, sizeof(world->acct_sock), "%s/a%u.sock", homes_dir, world_count);
	(void)snprintf(world->acct_file, sizeof(world->acct_file), "%s/a%u.txt", homes_dir, world_count);
	(void)snprintf(world->notes, sizeof(world->notes), "%s/notes%u.txt", run_dir, world_count);
	mkdir_p(world->home);
	file = fopen(world->acct_file, "w");
	if (file == NULL)
		abort();
	fputs(account_a, file);
	fclose(file);

	/* The service's data, with no plan. */
	memset(&load, 0, sizeof(load));
	load.room = strlen(data) + 64U;
	load.bytes = malloc(load.room);
	if (load.bytes == NULL)
		abort();
	load.length = (size_t)snprintf(load.bytes, load.room, "{\"op\":\"load\",\"data\":%s}", data);
	server_change(load.bytes);
	free(load.bytes);
	server_plan("{\"rules\":[]}");
	server_reset();

	pid = fork();
	if (pid == 0) {
		execl(acct_binary, acct_binary, "-s", world->acct_sock, "-f", world->acct_file, (char *)NULL);
		_exit(127);
	}
	world->acct = pid;
	for (at = 0; at < 100; at++) {
		if (stat(world->acct_sock, &status) == 0)
			break;
		sleep_ms(20);
	}
	world_daemon(world);
	(void)setenv("HOME", world->home, 1);
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &world->watch) == 0);
}

/* Starts mailsync with a stand-in compositor, its log going to the daemon's log file. */
static void
world_daemon(
	struct world *world)
{
	char base[64];
	char host[64];
	char press[300];
	pid_t pid;
	int fd;

	(void)snprintf(press, sizeof(press), "%s/press", run_dir);
	pid = fork();
	if (pid == 0) {
		(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", service_port);
		(void)snprintf(host, sizeof(host), "127.0.0.1:%u", service_port);
		(void)setenv("HOME", world->home, 1);
		(void)setenv("KL_ACCOUNTD_SOCKET", world->acct_sock, 1);
		(void)setenv("MAIL_TEST_BASE", base, 1);
		(void)setenv("MAIL_TEST_HOST", host, 1);
		(void)setenv("MAIL_TEST_CA", ca_file, 1);
		(void)setenv("MAIL_TEST_NOTES", world->notes, 1);
		(void)setenv("MAIL_TEST_PRESS", press, 1);
		if (daemon_stop != NULL)
			(void)setenv("MAIL_TEST_STOP", daemon_stop, 1);
		(void)setenv("WAYLAND_DISPLAY", "test", 1);
		(void)unsetenv("WAYLAND_SOCKET");
		fd = open(daemon_log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (fd >= 0) {
			(void)dup2(fd, 1);
			(void)dup2(fd, 2);
		}
		execl(daemon_binary, daemon_binary, (char *)NULL);
		_exit(127);
	}
	world->daemon = pid;
}

/* Stops mailsync (signal 0: waits for it to stop itself); the milliseconds it took, or -1 after 10 s. */
static int
world_stop_daemon(
	struct world *world,
	int signal_number)
{
	int64_t start;
	int status;
	pid_t done;

	if (world->daemon <= 0)
		return 0;
	start = mono_ms();
	if (signal_number != 0)
		(void)kill(world->daemon, signal_number);
	for (;;) {
		done = waitpid(world->daemon, &status, WNOHANG);
		if (done == world->daemon)
			break;
		if (mono_ms() - start >= 10000) {
			(void)kill(world->daemon, SIGKILL);
			(void)waitpid(world->daemon, &status, 0);
			world->daemon = 0;
			return -1;
		}
		sleep_ms(10);
	}
	world->daemon = 0;
	return (int)(mono_ms() - start);
}

static void
world_end(
	struct world *world)
{
	if (world->watch != NULL)
		ol_watch_close(world->watch);
	CHECK(world_stop_daemon(world, SIGTERM) >= 0);
	if (world->acct > 0) {
		(void)kill(world->acct, SIGTERM);
		(void)waitpid(world->acct, NULL, 0);
	}
}

static void
on_watch_notify(
	void *context)
{
	(void)context;
}

/* 1 and the account's status when the daemon tells it. */
static int
status_of(
	struct world *world,
	const char *id,
	struct ol_status_account *account)
{
	struct ol_status status;
	size_t at;

	(void)ol_watch_get(world->watch, 0U, &status);
	if (status.running == 0)
		return 0;
	for (at = 0U; at < status.count; at++) {
		if (strcmp(status.accounts[at].id, id) != 0)
			continue;
		*account = status.accounts[at];
		return 1;
	}
	return 0;
}

/* Waits until the account is in the phase, with a time of its last sync. */
static int
wait_phase(
	struct world *world,
	const char *phase,
	int timeout_ms)
{
	struct ol_status_account account;
	int64_t end;
	int found;

	end = mono_ms() + timeout_ms;
	for (;;) {
		found = status_of(world, ID_A, &account);
		if (found != 0 && strcmp(account.phase, phase) == 0 && account.last > 0)
			return 1;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
}

/* The records of the account's table under prefix. */
static size_t
db_count(
	const struct world *world,
	const char *prefix)
{
	char path[600];
	struct ol_db *db;
	size_t count;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A "/data.db", world->home);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return 0U;
	count = ol_db_count(db, prefix);
	ol_db_close(db);
	return count;
}

/* Waits until the folder has count messages in the table. */
static int
wait_count(
	const struct world *world,
	const char *folder_id,
	size_t count,
	int timeout_ms)
{
	char stream[MB_STREAM_ROOM];
	char prefix[MB_KEY_ROOM];
	int64_t end;
	size_t have;

	CHECK(mb_stream(folder_id, stream) == 0);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	end = mono_ms() + timeout_ms;
	for (;;) {
		have = db_count(world, prefix);
		if (have == count)
			return 1;
		if (mono_ms() >= end) {
			printf("%zu records, wanted %zu\n", have, count);
			return 0;
		}
		sleep_ms(50);
	}
}

static void
send_sync(
	struct world *world)
{
	uint32_t request;

	(void)ol_watch_send(world->watch, 0U, OL_OP_SYNC, "{\"account\":\"" ID_A "\"}", &request);
}

/* Tells the daemon a window looks at the folder. */
static void
send_front(
	struct world *world,
	const char *folder_id)
{
	char stream[MB_STREAM_ROOM];
	char json[96];
	uint32_t request;

	CHECK(mb_stream(folder_id, stream) == 0);
	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\",\"stream\":\"%s\"}", stream);
	(void)ol_watch_send(world->watch, 0U, OL_OP_FRONT, json, &request);
}

/* Reads the notes of the world as they are now. */
static void
notes_read(
	const struct world *world)
{
	FILE *file;

	notes.count = 0U;
	file = fopen(world->notes, "r");
	if (file == NULL)
		return;
	while (notes.count < NOTES_MOST && fgets(notes.lines[notes.count], NOTE_ROOM, file) != NULL) {
		notes.lines[notes.count][strcspn(notes.lines[notes.count], "\n")] = '\0';
		notes.count++;
	}
	fclose(file);
}

/* The lines of a kind, "N" or "A". */
static size_t
notes_of(
	const struct world *world,
	const char *kind)
{
	size_t count;
	size_t at;

	notes_read(world);
	count = 0U;
	for (at = 0U; at < notes.count; at++) {
		if (notes.lines[at][0] == kind[0] && notes.lines[at][1] == '\t')
			count++;
	}
	return count;
}

/* Waits until there are count lines of a kind. */
static int
wait_notes(
	const struct world *world,
	const char *kind,
	size_t count,
	int timeout_ms)
{
	int64_t end;
	size_t have;

	end = mono_ms() + timeout_ms;
	for (;;) {
		have = notes_of(world, kind);
		if (have >= count)
			break;
		if (mono_ms() >= end)
			break;
		sleep_ms(20);
	}
	if (have == count)
		return 1;
	printf("%zu lines of %s, wanted %zu\n", have, kind, count);
	return 0;
}

/* 1: a line of the notes is exactly these words. */
static int
note_is(
	const struct world *world,
	const char *kind,
	const char *one,
	const char *two,
	const char *three,
	const char *four)
{
	char line[NOTE_ROOM];
	size_t at;

	(void)snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\t%s", kind, one, two, three, four);
	notes_read(world);
	for (at = 0U; at < notes.count; at++) {
		if (strcmp(notes.lines[at], line) == 0)
			return 1;
	}
	return 0;
}

/* The key of a message of a folder. */
static void
message_key(
	const char *folder_id,
	const char *id,
	char *key,
	size_t room)
{
	char stream[MB_STREAM_ROOM];

	CHECK(mb_stream(folder_id, stream) == 0);
	CHECK(room >= MB_KEY_ROOM);
	CHECK(mb_key(stream, id, key) == 0);
}

/* Stops the resident, which ends by itself. */
static void
world_stop(
	struct world *world)
{
	CHECK(world_stop_daemon(world, SIGTERM) >= 0);
}

/* Starts the resident again and waits for the inbox and for so many notifications and arrivals in all. */
static void
run_and_count(
	struct world *world,
	size_t inbox,
	size_t told,
	size_t arrived)
{
	world_daemon(world);
	CHECK(wait_count(world, "F-INBOX", inbox, 20000));
	CHECK(wait_notes(world, "N", told, 10000));
	CHECK(wait_notes(world, "A", arrived, 5000));
	sleep_ms(700);
	CHECK(notes_of(world, "N") == told);
	CHECK(notes_of(world, "A") == arrived);
}

/* Puts a change into the account's incoming/, as the window does. */
static void
put_change(
	const struct world *world,
	struct ol_change *change)
{
	char directory[600];
	char uuid[37];

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world->home);
	uuid[0] = '\0';
	CHECK(ol_incoming_put(directory, change, -1, uuid) == 0);
	ol_change_clear(change);
}

/*
 * A new message with a body of its own: it speaks of a sign-in code, and is
 * padded to padding bytes more.
 */
static void
server_raw(
	const char *id,
	int age,
	const char *code,
	size_t padding)
{
	struct text text;
	char *raw;
	char *encoded;
	char *load;
	size_t length;
	size_t head;
	size_t at;
	size_t room;

	/* The message as it would be sent. */
	room = padding + 512U;
	raw = malloc(room);
	encoded = malloc((room + 2U) / 3U * 4U + 1U);
	if (raw == NULL || encoded == NULL)
		abort();
	head = (size_t)snprintf(raw, room, "From: " SENDER " <" ADDRESS ">\r\nTo: " ADDRESS "\r\n"
		"Subject: " SUBJECT " sign in\r\n\r\nYour verification code is %s\r\n", code);
	for (at = 0U; at < padding; at++) {
		raw[head + at] = 'x';
		if (at % 64U == 63U)
			raw[head + at] = '\n';
	}
	length = head + padding;
	(void)base64_text((const unsigned char *)raw, length, encoded);

	/* The message of the fake, its raw bytes given. */
	memset(&text, 0, sizeof(text));
	text_add(&text, "{\"op\":\"msg_put\",\"id\":\"%s\",\"folder\":\"F-INBOX\",\"subject\":\"" SUBJECT " %s\","
		"\"from\":[\"" SENDER "\",\"" ADDRESS "\"],\"date\":%lld,\"mid\":\"<%s@example.com>\",\"raw_b64\":\"",
		id, id, (long long)time(NULL) - age, id);
	room = text.length + strlen(encoded) + 8U;
	load = malloc(room);
	if (load == NULL)
		abort();
	(void)snprintf(load, room, "%s%s\"}", text.bytes, encoded);
	server_change(load);
	free(load);
	free(text.bytes);
	free(encoded);
	free(raw);
}

/* The base64 of the bytes, with its NUL; its length. */
static size_t
base64_text(
	const unsigned char *bytes,
	size_t length,
	char *text)
{
	static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned long group;
	size_t at;
	size_t out;
	size_t left;

	out = 0U;
	for (at = 0U; at < length; at += 3U) {
		left = length - at;
		group = (unsigned long)bytes[at] << 16;
		if (left > 1U)
			group |= (unsigned long)bytes[at + 1U] << 8;
		if (left > 2U)
			group |= (unsigned long)bytes[at + 2U];
		text[out++] = letters[(group >> 18) & 63U];
		text[out++] = letters[(group >> 12) & 63U];
		text[out++] = left > 1U ? letters[(group >> 6) & 63U] : '=';
		text[out++] = left > 2U ? letters[group & 63U] : '=';
	}
	text[out] = '\0';
	return out;
}

/* Asks the resident to take the changes from incoming/. */
static void
send_take(
	struct world *world)
{
	uint32_t request;

	(void)ol_watch_send(world->watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", &request);
}

/* Puts a message to send, numbered in its subject, into incoming/ as the window does. */
static void
put_letter(
	const struct world *world,
	unsigned number,
	char uuid[37])
{
	static const char *const receivers[] = { NOBODY };
	struct mb_letter letter;
	struct ol_change change;
	char directory[600];
	char path[300];
	char raw[512];
	char subject[64];
	char mid[64];
	size_t length;
	int descriptor;
	ssize_t written;

	(void)snprintf(subject, sizeof(subject), SUBJECT " refused %u", number);
	(void)snprintf(mid, sizeof(mid), "<s%u-%u@example.com>", number, world_count);
	length = (size_t)snprintf(raw, sizeof(raw), "From: " ADDRESS "\r\nTo: " NOBODY "\r\nSubject: %s\r\n"
		"Message-ID: %s\r\n\r\nbody\r\n", subject, mid);
	(void)snprintf(path, sizeof(path), "%s/letter", run_dir);
	descriptor = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0)
		abort();
	written = write(descriptor, raw, length);
	if (written != (ssize_t)length || lseek(descriptor, 0, SEEK_SET) != 0)
		abort();

	memset(&letter, 0, sizeof(letter));
	letter.message_id = mid;
	letter.from = ADDRESS;
	letter.to = receivers;
	letter.to_count = 1U;
	letter.subject = subject;
	memset(&change, 0, sizeof(change));
	CHECK(mb_change_send(&letter, &change) == 0);
	change.payload_size = length;
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world->home);
	uuid[0] = '\0';
	CHECK(ol_incoming_put(directory, &change, descriptor, uuid) == 0);
	ol_change_clear(&change);
	(void)close(descriptor);
}

/* With the resident stopped: takes incoming/ and holds what waits with the word. */
static void
hold_blocked(
	const struct world *world,
	const char *word)
{
	struct ol_queue *queue;
	struct ol_db *db;
	char directory[600];
	char path[700];

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world->home);
	(void)snprintf(path, sizeof(path), "%s/data.db", directory);
	db = NULL;
	CHECK(ol_db_open(path, OL_DB_WRITE, &db, NULL) == 0);
	queue = NULL;
	CHECK(ol_queue_open(db, directory, 0U, &test_ops, NULL, &queue) == 0);
	CHECK(ol_queue_hold(queue, word) == 0);
	ol_queue_close(queue);
	ol_db_close(db);
}

/* With the resident stopped: records that the service accepted the send. */
static void
stage_sent(
	const struct world *world,
	const char *uuid)
{
	static const char record[] = "{\"v\":1,\"stage\":\"sent\"}";
	struct ol_batch *batch;
	struct ol_db *db;
	char path[700];
	char key[MAIL_STAGE_KEY_ROOM];

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A "/data.db", world->home);
	(void)snprintf(key, sizeof(key), "k/send/%s", uuid);
	db = NULL;
	CHECK(ol_db_open(path, OL_DB_WRITE, &db, NULL) == 0);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, record, sizeof(record) - 1U) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	ol_db_close(db);
}

/* The account's blocked changes, as the daemon tells them. */
static unsigned
blocked_count(
	struct world *world)
{
	struct ol_status_account account;
	int found;

	found = status_of(world, ID_A, &account);
	if (found == 0)
		return 0U;
	return (unsigned)account.blocked;
}

static int
wait_blocked(
	struct world *world,
	unsigned count,
	int timeout_ms)
{
	int64_t end;
	unsigned have;

	end = mono_ms() + timeout_ms;
	for (;;) {
		have = blocked_count(world);
		if (have == count)
			return 1;
		if (mono_ms() >= end) {
			printf("%u blocked, wanted %u\n", have, count);
			return 0;
		}
		sleep_ms(50);
	}
}

static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_PROBE;
}

static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)item;
	(void)length;
	(void)settle;
	outcome->kind = OL_REFUSED;
}

static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_REFUSED;
	return OL_PROBE_LATER;
}

static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_REFUSED;
}

static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;
	return 0;
}

static unsigned
queue_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;
	return OL_CONFLICT_BLOCK;
}

static int
queue_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	(void)context;
	(void)earlier;
	(void)later;
	return 0;
}
