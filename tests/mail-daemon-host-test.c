/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Mail's resident: mailsync runs against accountd-fake and the
 * fake Microsoft Graph, and the test reads the account's table the way the
 * window does, and talks to the daemon on its control socket.  A second fake
 * serves Gmail for the Google account of two cases.  The bodies'
 * build of mailsync has a cap of 1 MiB, retries after 2 s, and stops itself
 * at the point MAIL_TEST_KILL names.  In the last case the feed of Mail's
 * window (mailer/feed.c) follows the resident beside the test.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/mailsync/fetch.h"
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
#define ID_B		"22222222222222222222222222222222"
#define ID_C		"33333333333333333333333333333333"

#define TOKEN_A		"MB_TOK_SECRET_A"
#define TOKEN_B		"MB_TOK_SECRET_B"

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* A running daemon with its account daemon and its socket. */
struct world {
	char home[256];
	char acct_sock[300];
	char acct_file[300];
	const char *binary;
	pid_t acct;
	pid_t daemon;
	struct ol_watch *watch;
};

/* What a window holds of the first account, as the feed hands it over. */
struct window {
	struct ml_shown *shown;		/* the latest of the account; NULL: none yet */
	unsigned body_state;		/* of the body last told (MB_BODY_*) */
	char body_key[MB_KEY_ROOM];
	int away;			/* the resident is told to be away */
	int sent;			/* SENT news taken */
	int sent_error;			/* of the last one */
};

/* A buffer that grows while a request's JSON is written. */
struct text {
	char *bytes;
	size_t length;
	size_t room;
};

static int test_failures;
static const char *binary_long;
static const char *binary_short;
static const char *binary_cut;
static const char *acct_binary;
static const char *homes_dir;
static unsigned service_port;
static unsigned control_port;
static const char *ca_file;
static const char *daemon_log;
static unsigned gmail_port;
static unsigned gmail_control;
static unsigned world_count;

/* What the next daemon started is told, beyond its service. */
static const char *daemon_kill;
static int daemon_mains;
static int daemon_offline;
static int daemon_gmail;

/* How many messages at the start of the inbox of mailbox_data carry a file. */
static unsigned inbox_files;

static void do_check(int cond, int line, const char *expr);
static int64_t mono_ms(void);
static void sleep_ms(int ms);
static void mkdir_p(const char *path);
static void text_add(struct text *text, const char *format, ...);
static int ctrl_http(const char *method, const char *path, const char *body, char **out_body);
static void server_change(const char *json);
static void server_plan(const char *json);
static void server_tokens(const char *json);
static void server_reset(void);
static int64_t server_requests(const char *part);
static void acct_write(const struct world *world, const char *accounts);
static void world_start(struct world *world, const char *binary, const char *accounts, const char *data, const char *plan);
static void world_daemon(struct world *world);
static int world_stop_daemon(struct world *world, int signal_number);
static void world_end(struct world *world);
static void on_watch_notify(void *context);
static int status_of(struct world *world, const char *id, struct ol_status_account *account);
static int wait_phase(struct world *world, const char *id, const char *phase, const char *error, int timeout_ms);
static size_t db_count(const struct world *world, const char *id, const char *prefix);
static int db_text(const struct world *world, const char *id, const char *key, char *value, size_t room);
static int wait_count(const struct world *world, const char *id, const char *prefix, size_t count, int timeout_ms);
static void item_prefix(const char *folder_id, char *prefix, size_t room);
static void add_message(struct text *text, int *first, const char *folder, const char *id, int age, int file);
static char *mailbox_data(unsigned inbox, unsigned sent, unsigned projects, unsigned drafts, unsigned page);
static void server_put(const char *folder, const char *id);
static void send_front(struct world *world, const char *folder_id);
static void send_sync(struct world *world, const char *id);
static int front_until(struct world *world, const char *folder_id, const char *prefix, size_t count, int timeout_ms);
static void test_first_fill(void);
static void test_front_folder(void);
static void test_quiet_round(void);
static void test_resume(void);
static void test_broken_folder(void);
static void test_gone_folder(void);
static void test_sign_in_and_wait(void);
static void test_other_service(void);
static void test_change_refused(void);
static void test_changes_sent(void);
static void test_changes_cut(void);
static char *changes_data(void);
static void put_waiting(struct world *world, struct ol_change *change);
static int item_state(const struct world *world, const char *folder_id, const char *id, int *read);
static int64_t folder_unread(const struct world *world, const char *folder_id);
static int server_message(const char *id, char *folder, size_t room, int *read);
static int log_lines(const char *part);
static void test_body_during_sync(void);
static void test_body_answers(void);
static void test_body_troubles(void);
static void test_body_order(void);
static void test_search(void);
static void test_search_twice(void);
static void test_killed_while_fetching(void);
static void test_read_ahead(void);
static void test_body_cap(void);
static void test_stop_while_fetching(void);
static void run_bodies(void);
static void test_window_feed(void);
static void test_window_send(void);
static struct ml_letter *window_letter(const char *to, const char *cc, const char *subject);
static int service_sent(const char *mid, char **raw, size_t *length);
static void test_google(void);
static void test_google_budget(void);
static void test_google_changes(void);
static void gmail_labels(const char *id, char *labels, size_t room);
static void put_waiting_google(struct world *world, const char *from_id, const char *to_id, const char *id);
static void google_settled(struct world *world, const char *id, const char *from_id, const char *to_id, const char *labels);
static void gmail_load(const char *data);
static void gmail_change(const char *json);
static int64_t gmail_units_window(void);
static int item_read_flag(const struct world *world, const char *id, const char *folder_id, const char *message);
static int window_ready(void *context);
static void window_take(struct ml_feed *feed, struct window *window);
static int window_messages(struct ml_feed *feed, struct window *window, const char *stream, size_t count, int timeout_ms);
static int window_body(struct ml_feed *feed, struct window *window, const char *key, int timeout_ms);
static int window_away(struct ml_feed *feed, struct window *window, int away, int timeout_ms);
static int ask(struct world *world, unsigned op, const char *json, int64_t *serial);
static int ask_body(struct world *world, const char *id, const char *key);
static int ask_body_begun(struct world *world, const char *id, const char *key);
static int ask_search(struct world *world, const char *text, int64_t *serial);
static void message_key(const char *folder_id, const char *id, char *key, size_t room);
static unsigned body_state(const struct world *world, const char *id, const char *key, char *word);
static int wait_body(const struct world *world, const char *key, unsigned state, const char *word, int timeout_ms);
static int body_matches(const struct world *world, const char *key, const char *expected, size_t length);
static int body_file_matches(const struct world *world, const char *message, const char *key);
static uint64_t bodies_bytes(const struct world *world, unsigned *unfinished);
static size_t value_order(char ids[][16], size_t room);
static void server_big(const char *id, unsigned long size, const char *field);
static int wait_requests(const char *part, int64_t count, int timeout_ms);
static int64_t search_requests(void);
static int wait_search_request(int timeout_ms);
static int wait_search(const struct world *world, int64_t serial, int done, char *word, size_t *results, int timeout_ms);

static const char *const account_a =
	ID_A "\t1\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n";

/* A second account of the same service, and one of a service mailsync does not serve. */
static const char *const account_a_b =
	ID_A "\t1\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n"
	ID_B "\t2\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_B "\t3600\n";
static const char *const account_a_b_signed_out =
	ID_A "\t1\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n"
	ID_B "\t2\t1\t2\tsecret93@example.com\tMailUser\t" TOKEN_B "\t3600\n";
static const char *const account_a_b_again =
	ID_A "\t1\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n"
	ID_B "\t2\t1\t0\tsecret93@example.com\tMailUser\tMB_TOK_SECRET_NEW_B\t3600\n";
static const char *const account_a_c =
	ID_A "\t1\t1\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n"
	ID_C "\t3\t1\t0\tsecret93@example.com\tMailUser\tMB_TOK_SECRET_C\t3600\n";

/* The pages of every delta come 50 ms late. */
static const char *const slow_delta =
	"{\"rules\":[{\"when\":{\"path\":\".*/messages/delta\",\"count\":null},\"do\":{\"delay_ms\":50}}]}";

int
main(
	int argc,
	char **argv)
{
	if (argc != 12) {
		fprintf(stderr, "usage: %s LONG SHORT CUT ACCT HOMES PORT CTRL CA LOG GPORT GCTRL\n", argv[0]);
		return 2;
	}
	binary_long = argv[1];
	binary_short = argv[2];
	binary_cut = argv[3];
	acct_binary = argv[4];
	homes_dir = argv[5];
	service_port = (unsigned)atoi(argv[6]);
	control_port = (unsigned)atoi(argv[7]);
	ca_file = argv[8];
	daemon_log = argv[9];
	gmail_port = (unsigned)atoi(argv[10]);
	gmail_control = (unsigned)atoi(argv[11]);

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_first_fill();
	test_front_folder();
	test_quiet_round();
	test_resume();
	test_broken_folder();
	test_gone_folder();
	test_sign_in_and_wait();
	test_other_service();
	test_change_refused();
	run_bodies();
	test_window_feed();
	test_window_send();
	test_google();
	test_google_budget();
	test_google_changes();
	test_changes_sent();
	test_changes_cut();

	if (test_failures != 0) {
		printf("mail-daemon: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("mail-daemon: all tests passed\n");
	return 0;
}

/* The inbox, the sent items and a folder of the user's are read; the latter only when it is in front. */
static void
test_first_fill(void)
{
	struct world world;
	struct ol_status_account account;
	char inbox[MB_KEY_ROOM];
	char sent[MB_KEY_ROOM];
	char projects[MB_KEY_ROOM];
	char *data;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	item_prefix("F-SENT", sent, sizeof(sent));
	item_prefix("F-PROJ", projects, sizeof(projects));
	data = mailbox_data(120U, 3U, 5U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);

	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_A, inbox, 120U, 10000));
	CHECK(wait_count(&world, ID_A, sent, 3U, 10000));
	CHECK(db_count(&world, ID_A, "k/folder/") == 3U);
	CHECK(db_count(&world, ID_A, projects) == 0U);
	CHECK(status_of(&world, ID_A, &account) == 1);
	CHECK(account.error[0] == '\0');

	world_end(&world);
	printf("D1 done\n");
}

/* A folder of the user's is read while a window looks at it, and for a week after. */
static void
test_front_folder(void)
{
	struct world world;
	char projects[MB_KEY_ROOM];
	char stream[MB_STREAM_ROOM];
	char key[64];
	char value[128];
	char *data;

	item_prefix("F-PROJ", projects, sizeof(projects));
	data = mailbox_data(10U, 3U, 5U, 0U, 100U);
	world_start(&world, binary_short, account_a, data, NULL);
	free(data);

	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(db_count(&world, ID_A, projects) == 0U);
	CHECK(front_until(&world, "F-PROJ", projects, 5U, 10000));
	CHECK(mb_stream("F-PROJ", stream) == 0);
	(void)snprintf(key, sizeof(key), "k/opened/%s", stream);
	CHECK(db_text(&world, ID_A, key, value, sizeof(value)));
	CHECK(strstr(value, "\"at\":") != NULL);

	/* The window looks away: it is read again when its time comes. */
	server_put("F-PROJ", "PR-LATE");
	CHECK(wait_count(&world, ID_A, projects, 6U, 15000));

	/* The same after a new start. */
	CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	server_put("F-PROJ", "PR-LATER");
	world_daemon(&world);
	CHECK(wait_count(&world, ID_A, projects, 7U, 20000));

	world_end(&world);
	printf("D2 done\n");
}

/* A new message is in the table at once; a round without changes asks for one delta. */
static void
test_quiet_round(void)
{
	struct world world;
	char inbox[MB_KEY_ROOM];
	char *data;
	int64_t end;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(10U, 3U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_A, inbox, 10U, 10000));

	server_put("F-INBOX", "IN-NEW");
	send_sync(&world, ID_A);
	CHECK(wait_count(&world, ID_A, inbox, 11U, 1000));

	/* After a round of the timer, nothing else is due: a SYNC asks for the inbox's changes alone. */
	sleep_ms(300);
	server_reset();
	end = mono_ms() + 10000;
	while (server_requests("delta") < 1 && mono_ms() < end)
		sleep_ms(20);
	sleep_ms(300);
	server_reset();
	send_sync(&world, ID_A);
	sleep_ms(1000);
	CHECK(server_requests("GET ") == 1);
	CHECK(server_requests("/F-INBOX/messages/delta") == 1);

	world_end(&world);
	printf("D3 done\n");
}

/* A first reading cut by SIGKILL goes on where it stopped; a round cut by its time also ends. */
static void
test_resume(void)
{
	struct world world;
	char inbox[MB_KEY_ROOM];
	char *data;
	int64_t end;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(1000U, 0U, 0U, 0U, 50U);
	world_start(&world, binary_long, account_a, data, slow_delta);
	end = mono_ms() + 20000;
	while (db_count(&world, ID_A, inbox) < 300U && mono_ms() < end)
		sleep_ms(20);
	CHECK(world_stop_daemon(&world, SIGKILL) >= 0);
	CHECK(db_count(&world, ID_A, inbox) < 1000U);
	world_daemon(&world);
	CHECK(wait_count(&world, ID_A, inbox, 1000U, 30000));
	CHECK(server_requests("/F-INBOX/messages/delta") <= 25);
	world_end(&world);

	world_start(&world, binary_cut, account_a, data, slow_delta);
	CHECK(wait_count(&world, ID_A, inbox, 1000U, 30000));
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 10000));
	world_end(&world);
	free(data);
	printf("D4 done\n");
}

/* One folder that cannot be read does not stop the others. */
static void
test_broken_folder(void)
{
	struct world world;
	char inbox[MB_KEY_ROOM];
	char sent[MB_KEY_ROOM];
	char drafts[MB_KEY_ROOM];
	char *data;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	item_prefix("F-SENT", sent, sizeof(sent));
	item_prefix("F-DRAFT", drafts, sizeof(drafts));
	data = mailbox_data(120U, 3U, 0U, 2U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/F-SENT/messages/delta\",\"count\":null},\"do\":{\"bad_json\":true}}]}");
	free(data);

	CHECK(wait_phase(&world, ID_A, "waiting", "service", 20000));
	CHECK(wait_count(&world, ID_A, inbox, 120U, 10000));
	CHECK(wait_count(&world, ID_A, drafts, 2U, 10000));
	server_put("F-INBOX", "IN-NEW");
	send_sync(&world, ID_A);
	CHECK(wait_count(&world, ID_A, inbox, 121U, 3000));
	CHECK(db_count(&world, ID_A, sent) == 0U);

	server_plan("{\"rules\":[]}");
	send_sync(&world, ID_A);
	CHECK(wait_phase(&world, ID_A, "idle", "", 10000));
	CHECK(wait_count(&world, ID_A, sent, 3U, 10000));

	world_end(&world);
	printf("D5 done\n");
}

/* A folder deleted at the service is gone from the table after the next round. */
static void
test_gone_folder(void)
{
	struct world world;
	char projects[MB_KEY_ROOM];
	char stream[MB_STREAM_ROOM];
	char key[64];
	char value[512];
	char *data;
	int64_t end;

	item_prefix("F-PROJ", projects, sizeof(projects));
	data = mailbox_data(10U, 3U, 5U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(front_until(&world, "F-PROJ", projects, 5U, 10000));
	CHECK(mb_stream("F-PROJ", stream) == 0);
	(void)snprintf(key, sizeof(key), "k/folder/%s", stream);

	server_plan("{\"rules\":[{\"when\":{\"path\":\".*/F-PROJ/messages/delta\",\"count\":null},"
		"\"do\":{\"status\":404,\"reason\":\"ErrorItemNotFound\"}}]}");
	server_change("{\"op\":\"folder_remove\",\"id\":\"F-PROJ\"}");
	end = mono_ms() + 15000;
	while (db_text(&world, ID_A, key, value, sizeof(value)) != 0 && mono_ms() < end) {
		send_front(&world, "F-PROJ");
		send_sync(&world, ID_A);
		sleep_ms(200);
	}
	CHECK(db_text(&world, ID_A, key, value, sizeof(value)) == 0);
	CHECK(wait_count(&world, ID_A, projects, 0U, 5000));
	CHECK(db_count(&world, ID_A, "k/folder/") == 2U);

	world_end(&world);
	printf("D6 done\n");
}

/*
 * A sign-in that has ended stops that account only; a service that asks to
 * wait gets no request meanwhile.
 */
static void
test_sign_in_and_wait(void)
{
	struct world world;
	char inbox[MB_KEY_ROOM];
	char *data;
	int64_t end;
	int64_t first;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a_b, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_phase(&world, ID_B, "idle", NULL, 20000));

	/* The service refuses B's token, and the account daemon says the user has to sign in. */
	acct_write(&world, account_a_b_signed_out);
	(void)kill(world.acct, SIGHUP);
	server_tokens("{\"valid\":[\"" TOKEN_A "\"]}");
	send_sync(&world, ID_B);
	CHECK(wait_phase(&world, ID_B, "sign_in", "sign_in", 20000));
	server_put("F-INBOX", "IN-NEW");
	send_sync(&world, ID_A);
	CHECK(wait_count(&world, ID_A, inbox, 11U, 5000));
	CHECK(db_count(&world, ID_B, inbox) == 10U);

	/* The user signs in again: a new token. */
	server_tokens("{\"valid\":null}");
	acct_write(&world, account_a_b_again);
	(void)kill(world.acct, SIGHUP);
	CHECK(wait_phase(&world, ID_B, "idle", NULL, 10000));
	CHECK(wait_count(&world, ID_B, inbox, 11U, 5000));
	world_end(&world);

	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	server_reset();
	server_plan("{\"rules\":[{\"when\":{\"path\":\".*\",\"count\":1},\"do\":{\"status\":429,\"retry_after\":2}}]}");
	send_sync(&world, ID_A);
	end = mono_ms() + 5000;
	while (server_requests("GET ") < 1 && mono_ms() < end)
		sleep_ms(10);
	first = mono_ms();
	sleep_ms(1500);
	CHECK(server_requests("GET ") == 1);
	end = first + 6000;
	while (server_requests("GET ") < 2 && mono_ms() < end)
		sleep_ms(50);
	CHECK(server_requests("GET ") >= 2);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 10000));
	world_end(&world);
	printf("D7 done\n");
}

/* An account of a service mailsync does not serve is broken; the others go on. */
static void
test_other_service(void)
{
	struct world world;
	char inbox[MB_KEY_ROOM];
	char *data;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a_c, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_C, "broken", NULL, 20000));
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_A, inbox, 10U, 10000));
	world_end(&world);
	printf("D8 done\n");
}

/*
 * A change that is refused, a move into a folder the table has not, is kept,
 * blocked, and nothing is written at the service.  SIGTERM ends soon, and the
 * account is ended once on the way.
 */
static void
test_change_refused(void)
{
	struct world world;
	struct ol_status_account account;
	struct ol_change change;
	char stream[MB_STREAM_ROOM];
	char nowhere[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char directory[600];
	char inbox[MB_KEY_ROOM];
	char json[96];
	char uuid[37];
	char *data;
	uint32_t request;
	int64_t end;
	int closed;
	int ms;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_A, inbox, 10U, 10000));

	CHECK(mb_stream("F-INBOX", stream) == 0);
	CHECK(mb_key(stream, "IN0000", key) == 0);
	memset(&change, 0, sizeof(change));
	CHECK(mb_stream("F-NOWHERE", nowhere) == 0);
	CHECK(mb_change_move(key, stream, nowhere, &change) == 0);
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world.home);
	CHECK(ol_incoming_put(directory, &change, -1, uuid) == 0);
	ol_change_clear(&change);
	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\"}");
	CHECK(ol_watch_send(world.watch, 0U, OL_OP_TAKE, json, &request) == 0);

	memset(&account, 0, sizeof(account));
	end = mono_ms() + 10000;
	while ((status_of(&world, ID_A, &account) == 0 || account.blocked != 1U) && mono_ms() < end)
		sleep_ms(50);
	CHECK(account.blocked == 1U);
	sleep_ms(500);
	CHECK(status_of(&world, ID_A, &account) == 1);
	CHECK(account.blocked == 1U);
	CHECK(server_requests("POST ") == 0);
	CHECK(server_requests("PATCH ") == 0);
	CHECK(server_requests("DELETE ") == 0);

	closed = log_lines("mail-test: closed");
	ms = world_stop_daemon(&world, SIGTERM);
	printf("SIGTERM: %d ms\n", ms);
	CHECK(ms >= 0 && ms < 1000);
	CHECK(log_lines("mail-test: closed") == closed + 1);
	world_end(&world);
	printf("D9 done\n");
}

/* The bodies and searches the window asks for. */
static void
run_bodies(void)
{
	test_body_during_sync();
	test_body_answers();
	test_body_troubles();
	test_body_order();
	test_search();
	test_search_twice();
	test_killed_while_fetching();
	test_read_ahead();
	test_body_cap();
	test_stop_while_fetching();
}

/* A body asked while the first reading crawls comes at once. */
static void
test_body_during_sync(void)
{
	struct world world;
	char key[MB_KEY_ROOM];
	char *data;

	message_key("F-INBOX", "IN0900", key, sizeof(key));
	data = mailbox_data(1000U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/messages/delta\",\"count\":null},\"do\":{\"delay_ms\":3000}}]}");
	free(data);

	CHECK(ask_body_begun(&world, ID_A, key) == 0);
	CHECK(wait_body(&world, key, MB_BODY_THERE, "", 2000));
	CHECK(body_file_matches(&world, "IN0900", key));
	world_end(&world);
	printf("B1f done\n");
}

/* Asked again the service is not asked; an unknown id is gone; a bad key is refused. */
static void
test_body_answers(void)
{
	struct world world;
	char key[MB_KEY_ROOM];
	char missing[MB_KEY_ROOM];
	char *data;

	message_key("F-INBOX", "IN0001", key, sizeof(key));
	message_key("F-INBOX", "NOPE", missing, sizeof(missing));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));

	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_body(&world, key, MB_BODY_THERE, "", 5000));
	CHECK(server_requests("/$value") == 1);
	CHECK(ask_body(&world, ID_A, key) == 0);
	sleep_ms(500);
	CHECK(server_requests("/$value") == 1);
	CHECK(ask_body(&world, ID_A, missing) == 0);
	CHECK(wait_body(&world, missing, MB_BODY_FAILED, "gone", 5000));
	CHECK(ask_body(&world, ID_A, "x/y") == EINVAL);
	CHECK(ask_body(&world, ID_A, "i/nostream") == EINVAL);
	world_end(&world);
	printf("B2f done\n");
}

/* A busy service and a cut answer keep the body asked; one too large is damaged. */
static void
test_body_troubles(void)
{
	struct world world;
	char busy[MB_KEY_ROOM];
	char cut[MB_KEY_ROOM];
	char large[MB_KEY_ROOM];
	char *data;

	message_key("F-INBOX", "IN0001", busy, sizeof(busy));
	message_key("F-INBOX", "IN0002", cut, sizeof(cut));
	message_key("F-INBOX", "IN0003", large, sizeof(large));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));

	server_plan("{\"rules\":[{\"when\":{\"path\":\".*/\\\\$value\",\"count\":null},\"do\":{\"status\":503}}]}");
	CHECK(ask_body(&world, ID_A, busy) == 0);
	sleep_ms(3000);
	CHECK(body_state(&world, ID_A, busy, NULL) == MB_BODY_ASKED);
	server_plan("{\"rules\":[]}");
	send_sync(&world, ID_A);
	CHECK(wait_body(&world, busy, MB_BODY_THERE, "", 30000));

	server_plan("{\"rules\":[{\"when\":{\"path\":\".*/IN0002/\\\\$value\",\"count\":1},\"do\":{\"cut_body\":true}}]}");
	CHECK(ask_body(&world, ID_A, cut) == 0);
	CHECK(wait_body(&world, cut, MB_BODY_THERE, "", 75000));
	CHECK(body_file_matches(&world, "IN0002", cut));

	server_plan("{\"rules\":[]}");
	server_big("IN0003", 300000000UL, "claim_size");
	CHECK(ask_body(&world, ID_A, large) == 0);
	CHECK(wait_body(&world, large, MB_BODY_FAILED, "damaged", 10000));
	world_end(&world);
	printf("B3f done\n");
}

/* The newest ask comes first; more asks than the queue holds drop the oldest. */
static void
test_body_order(void)
{
	struct world world;
	char order[128][16];
	char key[MB_KEY_ROOM];
	char id[32];
	char *data;
	unsigned at;
	unsigned there;
	unsigned none;
	size_t count;
	int64_t end;

	data = mailbox_data(100U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/IN0000/\\\\$value\",\"count\":1},\"do\":{\"delay_ms\":1500}}]}");
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));

	message_key("F-INBOX", "IN0000", key, sizeof(key));
	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_requests("/$value", 1, 5000));
	for (at = 1U; at <= 3U; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		message_key("F-INBOX", id, key, sizeof(key));
		CHECK(ask_body(&world, ID_A, key) == 0);
	}
	CHECK(wait_requests("/$value", 4, 10000));
	count = value_order(order, 128U);
	CHECK(count == 4U);
	CHECK(strcmp(order[0], "IN0000") == 0);
	CHECK(strcmp(order[1], "IN0003") == 0);
	CHECK(strcmp(order[2], "IN0002") == 0);
	CHECK(strcmp(order[3], "IN0001") == 0);

	/* Seventy while one is slow: the 64 newest come. */
	server_reset();
	server_plan("{\"rules\":[{\"when\":{\"path\":\".*/IN0005/\\\\$value\",\"count\":1},\"do\":{\"delay_ms\":3000}}]}");
	message_key("F-INBOX", "IN0005", key, sizeof(key));
	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_requests("/$value", 1, 5000));
	for (at = 10U; at < 80U; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		message_key("F-INBOX", id, key, sizeof(key));
		CHECK(ask_body(&world, ID_A, key) == 0);
	}
	message_key("F-INBOX", "IN0016", key, sizeof(key));
	CHECK(wait_body(&world, key, MB_BODY_THERE, "", 30000));
	end = mono_ms() + 5000;
	while (server_requests("/$value") < 65 && mono_ms() < end)
		sleep_ms(50);
	CHECK(server_requests("/$value") == 65);
	there = 0U;
	none = 0U;
	for (at = 10U; at < 80U; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		message_key("F-INBOX", id, key, sizeof(key));
		if (body_state(&world, ID_A, key, NULL) == MB_BODY_THERE)
			there++;
		else if (body_state(&world, ID_A, key, NULL) == MB_BODY_NOT_ASKED)
			none++;
	}
	CHECK(there == 64U);
	CHECK(none == 6U);
	world_end(&world);
	printf("B4f done\n");
}

/*
 * A search gives its results; a long text is refused; without a network it
 * fails at once; one that does not come does not stop the bodies or SIGTERM.
 */
static void
test_search(void)
{
	struct world world;
	char key[MB_KEY_ROOM];
	char word[33];
	char text[202];
	char *data;
	int64_t serial;
	size_t results;
	int ms;

	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	server_put("F-INBOX", "zebra1");
	server_put("F-INBOX", "zebra2");

	CHECK(ask_search(&world, "SECRET_SUBJECT_91 zebra", &serial) == 0);
	CHECK(wait_search(&world, serial, 1, word, &results, 5000));
	CHECK(word[0] == '\0');
	CHECK(results == 2U);
	CHECK(ask_search(&world, "IN0003", &serial) == 0);
	CHECK(wait_search(&world, serial, 1, word, &results, 5000));
	CHECK(results == 1U);
	CHECK(db_count(&world, ID_A, "k/found/") == 1U);

	memset(text, 'a', 201U);
	text[201] = '\0';
	CHECK(ask_search(&world, text, &serial) == EINVAL);
	world_end(&world);

	/* Without a network. */
	daemon_offline = 1;
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	message_key("F-INBOX", "IN0001", key, sizeof(key));
	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(ask_search(&world, "IN0001", &serial) == 0);
	CHECK(wait_search(&world, serial, 1, word, &results, 3000));
	CHECK(strcmp(word, "offline") == 0);
	CHECK(body_state(&world, ID_A, key, NULL) == MB_BODY_ASKED);
	CHECK(server_requests("/$value") == 0);
	CHECK(search_requests() == 0);
	world_end(&world);
	daemon_offline = 0;

	/* One whose answer does not come. */
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/me/messages$\",\"count\":null},\"do\":{\"delay_ms\":20000}}]}");
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(ask_search(&world, "IN0001", &serial) == 0);
	CHECK(wait_search_request(5000));
	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_body(&world, key, MB_BODY_THERE, "", 3000));
	sleep_ms(200);
	ms = world_stop_daemon(&world, SIGTERM);
	printf("SIGTERM in a search: %d ms\n", ms);
	CHECK(ms >= 0 && ms < 3000);
	world_end(&world);
	printf("B5f done\n");
}

/* A second search while the first waits: its results alone are left. */
static void
test_search_twice(void)
{
	struct world world;
	char word[33];
	char *data;
	int64_t first;
	int64_t second;
	size_t results;

	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/me/messages$\",\"count\":1},\"do\":{\"delay_ms\":1500}}]}");
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(ask_search(&world, "IN000", &first) == 0);
	CHECK(wait_search_request(5000));
	CHECK(ask_search(&world, "IN0003", &second) == 0);
	CHECK(second > first);
	CHECK(wait_search(&world, second, 1, word, &results, 5000));
	CHECK(results == 1U);
	sleep_ms(2000);
	CHECK(wait_search(&world, second, 1, word, &results, 100));
	CHECK(db_count(&world, ID_A, "k/found/") == 1U);
	world_end(&world);
	printf("B6f done\n");
}

/* Killed at each step of a body, the next start finishes it without being asked. */
static void
test_killed_while_fetching(void)
{
	static const char *const points[3] = { "asked", "written", "renamed" };
	struct world world;
	char key[MB_KEY_ROOM];
	char *data;
	unsigned unfinished;
	size_t at;
	int status;

	message_key("F-INBOX", "IN0002", key, sizeof(key));
	for (at = 0U; at < 3U; at++) {
		daemon_kill = points[at];
		data = mailbox_data(10U, 0U, 0U, 0U, 100U);
		world_start(&world, binary_long, account_a, data, NULL);
		free(data);
		CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
		CHECK(ask_body(&world, ID_A, key) == 0);
		CHECK(waitpid(world.daemon, &status, 0) == world.daemon);
		CHECK(WIFSIGNALED(status));
		world.daemon = 0;
		daemon_kill = NULL;
		world_daemon(&world);
		CHECK(wait_body(&world, key, MB_BODY_THERE, "", 10000));
		CHECK(body_file_matches(&world, "IN0002", key));
		(void)bodies_bytes(&world, &unfinished);
		CHECK(unfinished == 0U);
		world_end(&world);
	}
	printf("B7f done\n");
}

/* On mains the newest mail without files is read ahead; an ask comes before the rest. */
static void
test_read_ahead(void)
{
	struct world world;
	char order[32][16];
	char key[MB_KEY_ROOM];
	char id[32];
	char *data;
	unsigned at;
	size_t count;
	size_t found;
	size_t index;
	int64_t before;

	inbox_files = 2U;
	daemon_mains = 1;
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/\\\\$value\",\"count\":null},\"do\":{\"delay_ms\":300}}]}");
	free(data);
	CHECK(wait_requests("/$value", 2, 20000));
	before = server_requests("/$value");
	message_key("F-INBOX", "IN0000", key, sizeof(key));
	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_body(&world, key, MB_BODY_THERE, "", 3000));
	CHECK(wait_requests("/$value", 9, 20000));
	sleep_ms(1000);
	CHECK(server_requests("/$value") == 9);
	count = value_order(order, 32U);
	found = count;
	for (index = 0U; index < count; index++) {
		if (strcmp(order[index], "IN0000") == 0)
			found = index;
	}
	CHECK(found <= (size_t)before + 1U);
	for (at = 2U; at < 10U; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		message_key("F-INBOX", id, key, sizeof(key));
		CHECK(wait_body(&world, key, MB_BODY_THERE, "", 3000));
	}
	message_key("F-INBOX", "IN0001", key, sizeof(key));
	CHECK(body_state(&world, ID_A, key, NULL) == MB_BODY_NOT_ASKED);
	world_end(&world);
	daemon_mains = 0;

	/* On the battery nothing is read ahead. */
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	sleep_ms(2000);
	CHECK(server_requests("/$value") == 0);
	world_end(&world);
	inbox_files = 0U;
	printf("B8f done\n");
}

/* The bodies stay under the cap; the ones opened longest ago go, record and file. */
static void
test_body_cap(void)
{
	struct world world;
	char key[MB_KEY_ROOM];
	char id[16];
	char *data;
	unsigned unfinished;
	unsigned at;

	data = mailbox_data(1U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	for (at = 1U; at <= 5U; at++) {
		(void)snprintf(id, sizeof(id), "BIG%u", at);
		server_big(id, 307200UL, "raw_size");
		message_key("F-INBOX", id, key, sizeof(key));
		CHECK(ask_body(&world, ID_A, key) == 0);
		CHECK(wait_body(&world, key, MB_BODY_THERE, "", 10000));
		sleep_ms(1100);
	}
	CHECK(bodies_bytes(&world, &unfinished) <= 1048576U);
	message_key("F-INBOX", "BIG5", key, sizeof(key));
	CHECK(body_state(&world, ID_A, key, NULL) == MB_BODY_THERE);
	message_key("F-INBOX", "BIG1", key, sizeof(key));
	CHECK(body_state(&world, ID_A, key, NULL) == MB_BODY_NOT_ASKED);
	CHECK(db_count(&world, ID_A, "k/body/") == 3U);
	world_end(&world);
	printf("B9f done\n");
}

/* Removing the account and SIGTERM while a body crawls end soon. */
static void
test_stop_while_fetching(void)
{
	struct world world;
	struct ol_status_account account;
	char key[MB_KEY_ROOM];
	char *data;
	int64_t end;
	int closed;
	int ms;

	message_key("F-INBOX", "IN0001", key, sizeof(key));
	data = mailbox_data(10U, 0U, 0U, 0U, 100U);
	world_start(&world, binary_long, account_a_b, data,
		"{\"rules\":[{\"when\":{\"path\":\".*/\\\\$value\",\"count\":null},\"do\":{\"delay_ms\":20000}}]}");
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_phase(&world, ID_B, "idle", NULL, 20000));
	CHECK(ask_body(&world, ID_B, key) == 0);
	CHECK(wait_requests("/$value", 1, 5000));
	closed = log_lines("mail-test: closed");
	acct_write(&world, account_a);
	(void)kill(world.acct, SIGHUP);
	end = mono_ms() + 3000;
	memset(&account, 0, sizeof(account));
	while (status_of(&world, ID_B, &account) != 0 && strcmp(account.phase, "missing") != 0 && mono_ms() < end)
		sleep_ms(50);
	/* The daemon keeps a gone account a while, as missing; it is ended already. */
	CHECK(status_of(&world, ID_B, &account) == 0 || strcmp(account.phase, "missing") == 0);
	CHECK(log_lines("mail-test: closed") == closed + 1);

	CHECK(ask_body(&world, ID_A, key) == 0);
	CHECK(wait_requests("/$value", 2, 5000));
	ms = world_stop_daemon(&world, SIGTERM);
	printf("SIGTERM in a body: %d ms\n", ms);
	CHECK(ms >= 0 && ms < 3000);
	world_end(&world);
	printf("B10f done\n");
}

/* Sends an op of the window's and gives the error of its answer; -1: none came. */
static int
ask(
	struct world *world,
	unsigned op,
	const char *json,
	int64_t *serial)
{
	struct mj_value *root;
	char *answer;
	size_t kind;
	uint32_t request;
	uint32_t got;
	int64_t error;
	int64_t end;
	int taken;

	if (ol_watch_send(world->watch, 0U, op, json, &request) != 0)
		return -1;
	end = mono_ms() + 3000;
	while (mono_ms() < end) {
		answer = NULL;
		taken = ol_watch_answer(world->watch, &kind, &got, &answer);
		if (taken == 0) {
			sleep_ms(10);
			continue;
		}
		if (got != request) {
			free(answer);
			continue;
		}
		root = NULL;
		error = -1;
		if (ol_json_parse(answer, strlen(answer), &root) == 0) {
			(void)ol_json_integer(root, "error", &error);
			if (serial != NULL)
				(void)ol_json_integer(root, "serial", serial);
			mj_free(root);
		}
		free(answer);
		return (int)error;
	}
	return -1;
}

static int
ask_body(
	struct world *world,
	const char *id,
	const char *key)
{
	char json[1024];

	(void)snprintf(json, sizeof(json), "{\"account\":\"%s\",\"key\":\"%s\"}", id, key);
	return ask(world, MB_ASK_BODY, json, NULL);
}

/* The same, once the account has begun and the daemon runs. */
static int
ask_body_begun(
	struct world *world,
	const char *id,
	const char *key)
{
	int64_t end;
	int error;

	end = mono_ms() + 10000;
	for (;;) {
		error = ask_body(world, id, key);
		if (error == 0 || mono_ms() >= end)
			return error;
		sleep_ms(50);
	}
}

static int
ask_search(
	struct world *world,
	const char *text,
	int64_t *serial)
{
	char json[1024];

	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\",\"text\":\"%s\"}", text);
	*serial = 0;
	return ask(world, MB_ASK_SEARCH, json, serial);
}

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

/* How far the body of a key is, and its word when word is not NULL. */
static unsigned
body_state(
	const struct world *world,
	const char *id,
	const char *key,
	char *word)
{
	char path[600];
	char reason[33];
	struct ol_db *db;
	unsigned state;
	int64_t opened;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/%s/data.db", world->home, id);
	db = NULL;
	if (word != NULL)
		word[0] = '\0';
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return MB_BODY_NOT_ASKED;
	state = MB_BODY_NOT_ASKED;
	reason[0] = '\0';
	(void)mb_body_state_read(db, key, &state, reason, &opened);
	ol_db_close(db);
	if (word != NULL)
		(void)snprintf(word, 33U, "%s", reason);
	return state;
}

static int
wait_body(
	const struct world *world,
	const char *key,
	unsigned state,
	const char *word,
	int timeout_ms)
{
	char reason[33];
	unsigned have;
	int64_t end;

	end = mono_ms() + timeout_ms;
	for (;;) {
		have = body_state(world, ID_A, key, reason);
		if (have == state && strcmp(reason, word) == 0)
			return 1;
		if (mono_ms() >= end) {
			printf("body state %u %s, wanted %u %s\n", have, reason, state, word);
			return 0;
		}
		sleep_ms(50);
	}
}

/* 1: the body's file holds exactly expected. */
static int
body_matches(
	const struct world *world,
	const char *key,
	const char *expected,
	size_t length)
{
	char directory[600];
	char path[800];
	char bytes[4096];
	FILE *file;
	size_t got;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world->home);
	if (mb_body_path(directory, key, MB_BODY_WHOLE, path, sizeof(path)) != 0)
		return 0;
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	got = fread(bytes, 1U, sizeof(bytes), file);
	fclose(file);
	return got == length && memcmp(bytes, expected, length) == 0;
}

/* The text the fake gives for a message of mailbox_data. */
static int
body_file_matches(
	const struct world *world,
	const char *message,
	const char *key)
{
	char expected[512];
	int length;

	length = snprintf(expected, sizeof(expected),
		"From: secret93@example.com\r\nSubject: SECRET_SUBJECT_91 %s\r\n\r\nwords of %s\r\n", message, message);
	return body_matches(world, key, expected, (size_t)length);
}

/* What the files under body/ take, and how many .new ones are left. */
static uint64_t
bodies_bytes(
	const struct world *world,
	unsigned *unfinished)
{
	char command[800];
	char line[1024];
	struct stat information;
	uint64_t total;
	FILE *list;
	size_t length;

	*unfinished = 0U;
	total = 0U;
	(void)snprintf(command, sizeof(command), "find '%s/.local/share/keiland/mail/" ID_A "/body' -type f", world->home);
	list = popen(command, "r");
	if (list == NULL)
		return 0U;
	while (fgets(line, sizeof(line), list) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		length = strlen(line);
		if (length > 4U && strcmp(line + length - 4U, ".new") == 0)
			(*unfinished)++;
		if (stat(line, &information) == 0)
			total += (uint64_t)information.st_size;
	}
	(void)pclose(list);
	return total;
}

/* The ids of the bodies the service was asked for, in order. */
static size_t
value_order(
	char ids[][16],
	size_t room)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *entry;
	const char *path;
	const char *start;
	const char *end;
	char *body;
	size_t count;

	body = NULL;
	root = NULL;
	if (ctrl_http("GET", "/stats", NULL, &body) != 0 || body == NULL)
		return 0U;
	if (ol_json_parse(body, strlen(body), &root) != 0) {
		free(body);
		return 0U;
	}
	free(body);
	count = 0U;
	list = ol_json_array(root, "timestamps_ms");
	for (entry = list == NULL ? NULL : list->child; entry != NULL && count < room; entry = entry->next) {
		path = ol_json_text(entry, "path");
		if (path == NULL || strstr(path, "/$value") == NULL)
			continue;
		start = strstr(path, "/messages/");
		if (start == NULL)
			continue;
		start += strlen("/messages/");
		end = strchr(start, '/');
		if (end == NULL || end - start >= 16)
			continue;
		memcpy(ids[count], start, (size_t)(end - start));
		ids[count][end - start] = '\0';
		count++;
	}
	mj_free(root);
	return count;
}

/* A message of the inbox whose body is size bytes (raw_size) or claims to be (claim_size). */
static void
server_big(
	const char *id,
	unsigned long size,
	const char *field)
{
	char json[512];

	(void)snprintf(json, sizeof(json), "{\"op\":\"msg_put\",\"id\":\"%s\",\"folder\":\"F-INBOX\","
		"\"subject\":\"SECRET_SUBJECT_91 %s\",\"date\":%lld,\"mid\":\"<%s@example.com>\",\"%s\":%lu}",
		id, id, (long long)time(NULL), id, field, size);
	server_change(json);
}

static int
wait_requests(
	const char *part,
	int64_t count,
	int timeout_ms)
{
	int64_t end;
	int64_t have;

	end = mono_ms() + timeout_ms;
	for (;;) {
		have = server_requests(part);
		if (have >= count)
			return 1;
		if (mono_ms() >= end) {
			printf("%lld requests of %s, wanted %lld\n", (long long)have, part, (long long)count);
			return 0;
		}
		sleep_ms(20);
	}
}

/* The searches the service was asked for: the requests of its messages' list itself. */
static int64_t
search_requests(void)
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
			if (entry->key != NULL && strcmp(entry->key, "GET /v1.0/me/messages") == 0 && entry->text != NULL)
				total += strtoll(entry->text, NULL, 10);
		}
	}
	mj_free(root);
	return total;
}

static int
wait_search_request(
	int timeout_ms)
{
	int64_t end;

	end = mono_ms() + timeout_ms;
	while (search_requests() < 1) {
		if (mono_ms() >= end) {
			printf("no search reached the service\n");
			return 0;
		}
		sleep_ms(20);
	}
	return 1;
}

/* Waits for the search of serial to be done (or not), and gives its word and results. */
static int
wait_search(
	const struct world *world,
	int64_t serial,
	int done,
	char *word,
	size_t *results,
	int timeout_ms)
{
	char path[600];
	char prefix[64];
	struct mb_found found;
	struct ol_db *db;
	int64_t end;
	int matched;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A "/data.db", world->home);
	(void)snprintf(prefix, sizeof(prefix), "k/found/%lld/", (long long)serial);
	word[0] = '\0';
	*results = 0U;
	end = mono_ms() + timeout_ms;
	for (;;) {
		db = NULL;
		matched = 0;
		if (ol_db_open(path, 0U, &db, NULL) == 0) {
			memset(&found, 0, sizeof(found));
			if (mb_found_read(db, &found) == 0 && found.text != NULL && found.serial == serial &&
			    found.done == done) {
				matched = 1;
				*results = ol_db_count(db, prefix);
				if (found.word != NULL)
					(void)snprintf(word, 33U, "%s", found.word);
			}
			mb_found_clear(&found);
			ol_db_close(db);
		}
		if (matched)
			return 1;
		if (mono_ms() >= end) {
			printf("search not done\n");
			return 0;
		}
		sleep_ms(50);
	}
}

/* The lines of the daemons' log that hold part. */
static int
log_lines(
	const char *part)
{
	char line[1024];
	FILE *file;
	int count;

	file = fopen(daemon_log, "r");
	if (file == NULL)
		return 0;
	count = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, part) != NULL)
			count++;
	}
	fclose(file);
	return count;
}

/* A new message of the fake, received now. */
static void
server_put(
	const char *folder,
	const char *id)
{
	struct text text;

	memset(&text, 0, sizeof(text));
	text_add(&text, "{\"op\":\"msg_put\",\"id\":\"%s\",\"folder\":\"%s\",\"subject\":\"SECRET_SUBJECT_91 %s\","
		"\"from\":[\"Writer\",\"secret93@example.com\"],\"date\":%lld,\"mid\":\"<%s@example.com>\"}",
		id, folder, id, (long long)time(NULL), id);
	server_change(text.bytes);
	free(text.bytes);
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

static void
send_sync(
	struct world *world,
	const char *id)
{
	char json[96];
	uint32_t request;

	(void)snprintf(json, sizeof(json), "{\"account\":\"%s\"}", id);
	(void)ol_watch_send(world->watch, 0U, OL_OP_SYNC, json, &request);
}

/* Keeps the folder in front until the table has count items of it. */
static int
front_until(
	struct world *world,
	const char *folder_id,
	const char *prefix,
	size_t count,
	int timeout_ms)
{
	int64_t end;

	end = mono_ms() + timeout_ms;
	while (mono_ms() < end) {
		send_front(world, folder_id);
		if (db_count(world, ID_A, prefix) == count)
			return 1;
		sleep_ms(100);
	}
	return 0;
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
server_tokens(
	const char *json)
{
	CHECK(ctrl_http("POST", "/tokens", json, NULL) == 0);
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

static void
acct_write(
	const struct world *world,
	const char *accounts)
{
	FILE *file;

	file = fopen(world->acct_file, "w");
	if (file == NULL)
		abort();
	fputs(accounts, file);
	fclose(file);
}

/* Loads the service's data and plan (NULL: none), starts the account daemon and mailsync, and watches it. */
static void
world_start(
	struct world *world,
	const char *binary,
	const char *accounts,
	const char *data,
	const char *plan)
{
	static const char *const kinds[1] = { "mail" };
	struct stat status;
	size_t need;
	char *load;
	pid_t pid;
	int at;

	memset(world, 0, sizeof(*world));
	world->binary = binary;
	world_count++;
	(void)snprintf(world->home, sizeof(world->home), "%s/%u", homes_dir, world_count);
	(void)snprintf(world->acct_sock, sizeof(world->acct_sock), "%s/a%u.sock", homes_dir, world_count);
	(void)snprintf(world->acct_file, sizeof(world->acct_file), "%s/a%u.txt", homes_dir, world_count);
	mkdir_p(world->home);
	acct_write(world, accounts);

	/* The service's data, with no plan and every token good. */
	need = strlen(data) + 32U;
	load = malloc(need);
	if (load == NULL)
		abort();
	(void)snprintf(load, need, "{\"op\":\"load\",\"data\":%s}", data);
	server_change(load);
	free(load);
	server_plan(plan != NULL ? plan : "{\"rules\":[]}");
	server_tokens("{\"valid\":null,\"reject\":[]}");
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

/* Starts mailsync, its log going to the daemon's log file. */
static void
world_daemon(
	struct world *world)
{
	char base[64];
	char host[64];
	pid_t pid;
	int fd;

	pid = fork();
	if (pid == 0) {
		(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", service_port);
		(void)setenv("HOME", world->home, 1);
		(void)setenv("KL_ACCOUNTD_SOCKET", world->acct_sock, 1);
		(void)setenv("MAIL_TEST_BASE", base, 1);
		(void)snprintf(host, sizeof(host), "127.0.0.1:%u", service_port);
		(void)setenv("MAIL_TEST_HOST", host, 1);
		(void)setenv("MAIL_TEST_CA", ca_file, 1);
		if (daemon_kill != NULL)
			(void)setenv("MAIL_TEST_KILL", daemon_kill, 1);
		if (daemon_mains != 0)
			(void)setenv("MAIL_TEST_MAINS", "1", 1);
		if (daemon_offline != 0)
			(void)setenv("MAIL_TEST_OFFLINE", "1", 1);
		if (daemon_gmail != 0) {
			(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u", gmail_port);
			(void)setenv("MAIL_TEST_GMAIL_BASE", base, 1);
			(void)snprintf(host, sizeof(host), "127.0.0.1:%u", gmail_port);
			(void)setenv("MAIL_TEST_GMAIL_HOST", host, 1);
		}
		(void)unsetenv("WAYLAND_DISPLAY");
		(void)unsetenv("WAYLAND_SOCKET");
		fd = open(daemon_log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (fd >= 0) {
			(void)dup2(fd, 1);
			(void)dup2(fd, 2);
		}
		execl(world->binary, world->binary, (char *)NULL);
		_exit(127);
	}
	world->daemon = pid;
}

/* Stops mailsync; the milliseconds it took, or -1 when it did not end by itself in 5 s. */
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
	(void)kill(world->daemon, signal_number);
	for (;;) {
		done = waitpid(world->daemon, &status, WNOHANG);
		if (done == world->daemon)
			break;
		if (mono_ms() - start >= 5000) {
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

/* Waits until the account is in the phase (with a time of its last sync) and, when given, the error. */
static int
wait_phase(
	struct world *world,
	const char *id,
	const char *phase,
	const char *error,
	int timeout_ms)
{
	struct ol_status_account account;
	int64_t end;
	int found;

	end = mono_ms() + timeout_ms;
	for (;;) {
		found = status_of(world, id, &account);
		if (found != 0 && strcmp(account.phase, phase) == 0 &&
		    (strcmp(phase, "idle") != 0 || account.last > 0) &&
		    (error == NULL || strcmp(account.error, error) == 0))
			return 1;
		if (mono_ms() >= end) {
			if (found != 0)
				printf("phase %s error %s, wanted %s\n", account.phase, account.error, phase);
			return 0;
		}
		sleep_ms(20);
	}
}

/* The records of the account's table under prefix, read the way the window reads them. */
static size_t
db_count(
	const struct world *world,
	const char *id,
	const char *prefix)
{
	char path[600];
	struct ol_db *db;
	size_t count;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/%s/data.db", world->home, id);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return 0U;
	count = ol_db_count(db, prefix);
	ol_db_close(db);
	return count;
}

/* 1 and the record's value when the table has key. */
static int
db_text(
	const struct world *world,
	const char *id,
	const char *key,
	char *value,
	size_t room)
{
	char path[600];
	struct ol_db *db;
	void *bytes;
	size_t length;
	int error;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/%s/data.db", world->home, id);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return 0;
	bytes = NULL;
	length = 0U;
	error = ol_db_get(db, key, &bytes, &length);
	ol_db_close(db);
	if (error != 0)
		return 0;
	(void)snprintf(value, room, "%s", (const char *)bytes);
	free(bytes);
	return 1;
}

static int
wait_count(
	const struct world *world,
	const char *id,
	const char *prefix,
	size_t count,
	int timeout_ms)
{
	int64_t end;
	size_t have;

	end = mono_ms() + timeout_ms;
	for (;;) {
		have = db_count(world, id, prefix);
		if (have == count)
			return 1;
		if (mono_ms() >= end) {
			printf("%zu records, wanted %zu\n", have, count);
			return 0;
		}
		sleep_ms(50);
	}
}

/* The prefix of the items of a folder, "i/<stream>/". */
static void
item_prefix(
	const char *folder_id,
	char *prefix,
	size_t room)
{
	char stream[MB_STREAM_ROOM];

	CHECK(mb_stream(folder_id, stream) == 0);
	(void)snprintf(prefix, room, "i/%s/", stream);
}

/* One message of the fake, age seconds old. */
static void
add_message(
	struct text *text,
	int *first,
	const char *folder,
	const char *id,
	int age,
	int file)
{
	long long date;

	date = (long long)time(NULL) - age;
	text_add(text, "%s{\"id\":\"%s\",\"folder\":\"%s\",\"subject\":\"SECRET_SUBJECT_91 %s\","
		"\"from\":[\"Writer\",\"secret93@example.com\"],\"to\":[[\"Me\",\"secret93@example.com\"]],"
		"\"date\":%lld,\"read\":false,\"mid\":\"<%s@example.com>\",\"preview\":\"words of %s\"%s}",
		*first != 0 ? "" : ",", id, folder, id, date, id, id, file != 0 ? ",\"file\":true" : "");
	*first = 0;
}

/*
 * The inbox, the sent items, a folder of the user's and, when drafts is not
 * 0, the drafts, with the mail in them; the service gives page messages a
 * page.
 */
static char *
mailbox_data(
	unsigned inbox,
	unsigned sent,
	unsigned projects,
	unsigned drafts,
	unsigned page)
{
	struct text text;
	char id[32];
	unsigned at;
	int first;

	memset(&text, 0, sizeof(text));
	text_add(&text, "{\"mail_page\":%u,\"folders\":[", page);
	if (drafts > 0U)
		text_add(&text, "{\"id\":\"F-DRAFT\",\"name\":\"Drafts\",\"well_known\":\"drafts\",\"unread\":0},");
	text_add(&text, "{\"id\":\"F-INBOX\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"unread\":2},"
		"{\"id\":\"F-SENT\",\"name\":\"Sent\",\"well_known\":\"sentitems\",\"unread\":0},"
		"{\"id\":\"F-PROJ\",\"name\":\"SECRET_FOLDER_92\",\"unread\":5}"
		"],\"messages\":[");
	first = 1;
	for (at = 0U; at < inbox; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		add_message(&text, &first, "F-INBOX", id, (int)at + 60, at < inbox_files);
	}
	for (at = 0U; at < sent; at++) {
		(void)snprintf(id, sizeof(id), "OUT%04u", at);
		add_message(&text, &first, "F-SENT", id, (int)at + 60, 0);
	}
	for (at = 0U; at < projects; at++) {
		(void)snprintf(id, sizeof(id), "PR%04u", at);
		add_message(&text, &first, "F-PROJ", id, (int)at + 60, 0);
	}
	for (at = 0U; at < drafts; at++) {
		(void)snprintf(id, sizeof(id), "DR%04u", at);
		add_message(&text, &first, "F-DRAFT", id, (int)at + 60, 0);
	}
	text_add(&text, "]}");
	return text.bytes;
}

/*
 * The window's feed beside the resident itself: the mailbox appears, a new
 * message comes after "Get Mail", a folder shown is fetched, a message's body
 * arrives, and with the resident gone what was fetched is still shown.
 */
static void
test_window_feed(void)
{
	struct world world;
	struct window window;
	struct ml_feed *feed;
	char directory[512];
	char inbox[17];
	char projects[17];
	char key[MB_KEY_ROOM];
	char *data;
	size_t index;
	int differs;

	inbox_files = 1U;
	data = mailbox_data(120U, 0U, 5U, 0U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	inbox_files = 0U;
	memset(&window, 0, sizeof(window));

	/* The window starts and the inbox is there. */
	CHECK(ol_kind_directory("mail", directory, sizeof(directory)) == 0);
	CHECK(ml_feed_open(directory, window_ready, NULL, &feed) == 0);
	CHECK(window_messages(feed, &window, NULL, 120U, 20000));
	ml_feed_front(feed, 1);
	if (window.shown == NULL) {
		ml_feed_close(feed);
		world_end(&world);
		return;
	}
	(void)snprintf(inbox, sizeof(inbox), "%s", window.shown->stream);

	/* A message the service gets appears after "Get Mail". */
	server_put("F-INBOX", "NEW0001");
	ml_feed_sync(feed);
	CHECK(window_messages(feed, &window, inbox, 121U, 10000));

	/* The body of the newest message, which has a file, arrives. */
	message_key("F-INBOX", "IN0000", key, sizeof(key));
	ml_feed_body(feed, ID_A, key);
	CHECK(window_body(feed, &window, key, 10000));
	ml_feed_body(feed, "", "");

	/* A folder shown for the first time is fetched. */
	projects[0] = '\0';
	for (index = 0U; index < window.shown->place_count; index++) {
		differs = strcmp(window.shown->places[index].name, "SECRET_FOLDER_92");
		if (differs == 0)
			(void)snprintf(projects, sizeof(projects), "%s", window.shown->places[index].stream);
	}
	CHECK(projects[0] != '\0');
	ml_feed_show(feed, ID_A, projects);
	CHECK(window_messages(feed, &window, projects, 5U, 10000));
	CHECK(window_away(feed, &window, 0, 1000));

	/* The resident goes: the window is told. */
	CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	CHECK(window_away(feed, &window, 1, 5000));
	ml_feed_close(feed);

	/* A window that starts without it shows what was fetched. */
	ml_shown_free(window.shown);
	memset(&window, 0, sizeof(window));
	CHECK(ml_feed_open(directory, window_ready, NULL, &feed) == 0);
	CHECK(window_messages(feed, &window, inbox, 121U, 5000));
	CHECK(window_away(feed, &window, 1, 5000));
	ml_feed_close(feed);
	ml_shown_free(window.shown);

	world_end(&world);
	printf("E8 done\n");
}

/*
 * The window sends through the resident: a message pressed while it is away
 * goes once it runs, with the very bytes the window made; one the service
 * refuses is counted as not sent.
 */
static void
test_window_send(void)
{
	struct world world;
	struct window window;
	struct ml_feed *feed;
	struct ml_letter *letter;
	struct mb_draft *drafts;
	char directory[512];
	char account[700];
	char sent_stream[17];
	char mid[256];
	char *made;
	char *got;
	char *data;
	size_t made_length;
	size_t got_length;
	size_t count;
	size_t damaged;
	size_t index;
	int64_t end;
	int times;

	/* A mailbox with a Drafts folder, as Graph's sending makes its draft there. */
	data = mailbox_data(1U, 0U, 0U, 1U, 100U);
	world_start(&world, binary_long, account_a, data, NULL);
	free(data);
	memset(&window, 0, sizeof(window));
	CHECK(ol_kind_directory("mail", directory, sizeof(directory)) == 0);
	(void)snprintf(account, sizeof(account), "%s/%s", directory, ID_A);
	CHECK(ml_feed_open(directory, window_ready, NULL, &feed) == 0);
	CHECK(window_messages(feed, &window, NULL, 1U, 20000));
	CHECK(window.shown != NULL && (window.shown->allowed & ML_ALLOW_SEND) != 0U);

	/* The resident away: Send stores the change, and the window closes. */
	CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	letter = window_letter("to-secret93@example.com", "cc-secret93@example.com", "SECRET_SUBJECT_91 \xe4\xbb\xb6\xe5\x90\x8d");
	if (letter == NULL) {
		ml_feed_close(feed);
		world_end(&world);
		return;
	}
	made_length = letter->length;
	made = malloc(made_length + 1U);
	memcpy(made, letter->raw, made_length + 1U);
	(void)snprintf(mid, sizeof(mid), "%s", letter->message_id);
	CHECK(ml_feed_send(feed, letter) == 0);
	end = mono_ms() + 5000;
	while (window.sent == 0 && mono_ms() < end) {
		window_take(feed, &window);
		sleep_ms(20);
	}
	CHECK(window.sent == 1 && window.sent_error == 0);
	ml_feed_close(feed);
	ml_shown_free(window.shown);
	memset(&window, 0, sizeof(window));
	drafts = NULL;
	count = 0U;
	CHECK(mb_drafts_read(account, &drafts, &count, &damaged) == 0);
	CHECK(count == 0U);
	mb_drafts_free(drafts, count);
	CHECK(service_sent(mid, NULL, NULL) == 0);

	/* It runs again: sent once, as the window made it. */
	world_daemon(&world);
	end = mono_ms() + 20000;
	times = service_sent(mid, NULL, NULL);
	while (times == 0 && mono_ms() < end) {
		sleep_ms(100);
		times = service_sent(mid, NULL, NULL);
	}
	sleep_ms(1000);
	got = NULL;
	got_length = 0U;
	CHECK(service_sent(mid, &got, &got_length) == 1);
	CHECK(got != NULL && got_length == made_length && memcmp(got, made, made_length) == 0);
	free(got);
	free(made);

	/* It shows in Sent. */
	CHECK(ml_feed_open(directory, window_ready, NULL, &feed) == 0);
	CHECK(window_messages(feed, &window, NULL, 1U, 20000));
	sent_stream[0] = '\0';
	for (index = 0U; window.shown != NULL && index < window.shown->place_count; index++) {
		if (window.shown->places[index].role == MB_ROLE_SENT)
			(void)snprintf(sent_stream, sizeof(sent_stream), "%s", window.shown->places[index].stream);
	}
	CHECK(sent_stream[0] != '\0');
	ml_feed_front(feed, 1);
	ml_feed_show(feed, ID_A, sent_stream);
	CHECK(window_messages(feed, &window, sent_stream, 1U, 20000));

	/* A receiver the service refuses: the message is counted as not sent. */
	server_plan("{\"rules\":[{\"when\":{\"path\":\"/send$\",\"count\":null},"
		"\"do\":{\"status\":400,\"reason\":\"ErrorInvalidRecipients\"}}]}");
	letter = window_letter("no-secret93@example.com", "", "SECRET_SUBJECT_91 refused");
	if (letter != NULL) {
		(void)snprintf(mid, sizeof(mid), "%s", letter->message_id);
		window.sent = 0;
		CHECK(ml_feed_send(feed, letter) == 0);
	}
	end = mono_ms() + 20000;
	while ((window.shown == NULL || window.shown->unsent != 1U) && mono_ms() < end) {
		window_take(feed, &window);
		sleep_ms(20);
	}
	CHECK(window.sent == 1 && window.sent_error == 0);
	CHECK(window.shown != NULL && window.shown->unsent == 1U);
	CHECK(service_sent(mid, NULL, NULL) == 0);
	server_plan("{\"rules\":[]}");

	ml_feed_close(feed);
	ml_shown_free(window.shown);
	world_end(&world);
	printf("S7 S8 done\n");
}

/* The message the window makes of what is written for the first account. */
static struct ml_letter *
window_letter(
	const char *to,
	const char *cc,
	const char *subject)
{
	static struct ml_view view;
	struct ml_letter *letter;
	char notice[ML_TEXT_MAX];
	int error;

	memset(&view, 0, sizeof(view));
	view.composing = 1;
	(void)snprintf(view.online, sizeof(view.online), "%s", ID_A);
	ml_view_writing_start(&view, NULL);
	kl_field_set(&view.to, to);
	kl_field_set(&view.cc, cc);
	kl_field_set(&view.subject, subject);
	kl_text_area_set(&view.body, "SECRET_SUBJECT_91 body\n");
	letter = NULL;
	error = ml_view_letter(&view, "secret93@example.com", time(NULL), &letter, notice, sizeof(notice));
	CHECK(error == 0);
	mb_draft_clear(&view.writing.draft);
	return letter;
}

/* How often the service sent the message mid; with raw, the bytes it got (the caller's). */
static int
service_sent(
	const char *mid,
	char **raw,
	size_t *length)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	struct mj_value *map;
	struct mj_value *root;
	int64_t number;
	const char *text;
	const char *found;
	char *body;
	char *made;
	unsigned long group;
	size_t used;
	size_t at;
	unsigned bits;
	int times;

	body = NULL;
	root = NULL;
	if (ctrl_http("GET", "/data", NULL, &body) != 0 || body == NULL)
		return -1;
	if (ol_json_parse(body, strlen(body), &root) != 0) {
		free(body);
		return -1;
	}
	free(body);
	times = 0;
	number = 0;
	map = ol_json_object(root, "sent");
	if (map != NULL && ol_json_integer(map, mid, &number) == 0)
		times = (int)number;

	map = ol_json_object(root, "sent_raw");
	text = NULL;
	if (map != NULL)
		text = ol_json_text(map, mid);
	if (raw != NULL && text != NULL) {
		made = malloc(strlen(text) + 1U);
		used = 0U;
		group = 0UL;
		bits = 0U;
		for (at = 0U; made != NULL && text[at] != '\0' && text[at] != '='; at++) {
			found = strchr(digits, text[at]);
			if (found == NULL)
				continue;
			group = (group << 6) | (unsigned long)(found - digits);
			bits += 6U;
			if (bits >= 8U) {
				bits -= 8U;
				made[used++] = (char)((group >> bits) & 0xffUL);
			}
		}
		*raw = made;
		*length = used;
	}
	mj_free(root);
	return times;
}

/*
 * The fields the window writes into, without libkeiland's widgets and the
 * view's own drawing, which this test does not link.
 */
void
kl_field_set(
	struct kl_field *field,
	const char *text)
{
	(void)snprintf(field->text, sizeof(field->text), "%s", text);
	field->length = strlen(field->text);
}

void
kl_text_area_set(
	struct kl_text_area *area,
	const char *text)
{
	(void)snprintf(area->text, sizeof(area->text), "%s", text);
	area->length = strlen(area->text);
}

void
ml_view_attach_clear(
	struct ml_view *view)
{
	view->attachment_count = 0U;
	view->attachment_bytes = 0U;
}

/* The window's log goes to the test's error stream, where the log check reads it. */
void
ml_log(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	fputs("mail: ", stderr);
	(void)vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/* The feed's wake-up: the test looks by itself. */
static int
window_ready(
	void *context)
{
	(void)context;
	return 0;
}

/* Takes all the news there is and keeps the latest of each. */
static void
window_take(
	struct ml_feed *feed,
	struct window *window)
{
	struct ml_feed_news news;
	int differs;

	while (ml_feed_take(feed, &news) == 1) {
		switch (news.kind) {
		case ML_FEED_SHOWN:
			differs = strcmp(news.shown->id, ID_A);
			if (differs != 0) {
				ml_shown_free(news.shown);
				break;
			}
			ml_shown_free(window->shown);
			window->shown = news.shown;
			break;
		case ML_FEED_LIST:
			free(news.ids);
			break;
		case ML_FEED_BODY:
			window->body_state = news.body.state;
			(void)snprintf(window->body_key, sizeof(window->body_key), "%s", news.key);
			mr_body_clear(&news.body);
			break;
		case ML_FEED_STATUS:
			window->away = news.status.running == 0;
			break;
		case ML_FEED_SENT:
			window->sent++;
			window->sent_error = news.error;
			ml_kept_free(news.kept);
			break;
		default:
			break;
		}
	}
}

/* Waits until the folder shown (stream; NULL: any) has count messages; 1: it has. */
static int
window_messages(
	struct ml_feed *feed,
	struct window *window,
	const char *stream,
	size_t count,
	int timeout_ms)
{
	int64_t end;
	int differs;

	end = mono_ms() + timeout_ms;
	for (;;) {
		window_take(feed, window);
		differs = 1;
		if (window->shown != NULL && window->shown->message_count == count)
			differs = stream == NULL ? 0 : strcmp(window->shown->stream, stream);
		if (differs == 0)
			return 1;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
}

/* Waits until the body of key is told to be there; 1: it is. */
static int
window_body(
	struct ml_feed *feed,
	struct window *window,
	const char *key,
	int timeout_ms)
{
	int64_t end;
	int differs;

	end = mono_ms() + timeout_ms;
	for (;;) {
		window_take(feed, window);
		differs = strcmp(window->body_key, key);
		if (differs == 0 && window->body_state == MB_BODY_THERE)
			return 1;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
}

/* Waits until the window is told that the resident is away (1) or not (0). */
static int
window_away(
	struct ml_feed *feed,
	struct window *window,
	int away,
	int timeout_ms)
{
	int64_t end;

	end = mono_ms() + timeout_ms;
	for (;;) {
		window_take(feed, window);
		if (window->away == away)
			return 1;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
}

/* A read, a move and a removal from the trash reach the service. */
static void
test_changes_sent(void)
{
	struct world world;
	struct ol_change change;
	char inbox[MB_STREAM_ROOM];
	char trash[MB_STREAM_ROOM];
	char archive[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char folder[32];
	char *data;
	int64_t end;
	int read;
	int found;

	data = changes_data();
	world_start(&world, binary_short, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	end = mono_ms() + 10000;
	while (item_state(&world, "F-TRASH", "TR0001", &read) == 0 && mono_ms() < end)
		sleep_ms(50);
	CHECK(mb_stream("F-INBOX", inbox) == 0);
	CHECK(mb_stream("F-TRASH", trash) == 0);
	CHECK(mb_stream("F-ARCH", archive) == 0);

	/* The window puts the three changes and asks for them to be taken. */
	memset(&change, 0, sizeof(change));
	CHECK(mb_key(inbox, "IN0000", key) == 0);
	CHECK(mb_change_read(key, 1, &change) == 0);
	put_waiting(&world, &change);
	CHECK(mb_key(inbox, "IN0001", key) == 0);
	CHECK(mb_change_move(key, inbox, archive, &change) == 0);
	put_waiting(&world, &change);
	CHECK(mb_key(trash, "TR0000", key) == 0);
	CHECK(mb_change_remove(key, &change) == 0);
	put_waiting(&world, &change);

	/* The service changes, and the table comes to match it. */
	end = mono_ms() + 20000;
	for (;;) {
		found = server_message("IN0000", folder, sizeof(folder), &read) && read == 1;
		found = found && server_message("IN0001", folder, sizeof(folder), &read) && strcmp(folder, "F-ARCH") == 0;
		found = found && !server_message("TR0000", folder, sizeof(folder), &read);
		found = found && item_state(&world, "F-INBOX", "IN0000", &read) != 0 && read == 1;
		found = found && item_state(&world, "F-ARCH", "IN0001", &read) != 0;
		found = found && item_state(&world, "F-INBOX", "IN0001", &read) == 0;
		found = found && item_state(&world, "F-TRASH", "TR0000", &read) == 0;
		found = found && db_count(&world, ID_A, "q/") == 0U;
		found = found && folder_unread(&world, "F-INBOX") == 1 && folder_unread(&world, "F-ARCH") == 1;
		if (found || mono_ms() >= end)
			break;
		sleep_ms(200);
	}
	CHECK(found);
	CHECK(server_requests("PATCH ") == 1);
	CHECK(server_requests("/move") == 1);
	CHECK(server_requests("/permanentDelete") == 1);
	world_end(&world);
	printf("D10 done\n");
}

/*
 * A move whose answer is cut is made once; a removal of a message another
 * client took out of the trash does not remove it.
 */
static void
test_changes_cut(void)
{
	struct world world;
	struct ol_change change;
	char inbox[MB_STREAM_ROOM];
	char trash[MB_STREAM_ROOM];
	char archive[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char folder[32];
	char *data;
	int64_t end;
	int read;
	int done;

	data = changes_data();
	world_start(&world, binary_short, account_a, data,
		    "[{\"when\":{\"method\":\"POST\",\"path\":\"/move$\"},\"do\":{\"cut_after\":true}}]");
	free(data);
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	end = mono_ms() + 10000;
	while (item_state(&world, "F-TRASH", "TR0001", &read) == 0 && mono_ms() < end)
		sleep_ms(50);
	CHECK(mb_stream("F-INBOX", inbox) == 0);
	CHECK(mb_stream("F-TRASH", trash) == 0);
	CHECK(mb_stream("F-ARCH", archive) == 0);

	memset(&change, 0, sizeof(change));
	CHECK(mb_key(inbox, "IN0001", key) == 0);
	CHECK(mb_change_move(key, inbox, archive, &change) == 0);
	put_waiting(&world, &change);
	end = mono_ms() + 20000;
	for (;;) {
		done = item_state(&world, "F-ARCH", "IN0001", &read) != 0;
		done = done && item_state(&world, "F-INBOX", "IN0001", &read) == 0;
		done = done && db_count(&world, ID_A, "q/") == 0U;
		if (done || mono_ms() >= end)
			break;
		sleep_ms(200);
	}
	CHECK(done);
	CHECK(server_requests("/move") == 1);
	CHECK(server_message("IN0001", folder, sizeof(folder), &read) && strcmp(folder, "F-ARCH") == 0);

	/* Another client takes a message out of the trash before the removal. */
	server_change("{\"op\":\"msg_move\",\"id\":\"TR0000\",\"folder\":\"F-INBOX\"}");
	CHECK(mb_key(trash, "TR0000", key) == 0);
	CHECK(mb_change_remove(key, &change) == 0);
	put_waiting(&world, &change);
	end = mono_ms() + 20000;
	for (;;) {
		done = db_count(&world, ID_A, "q/") == 0U;
		done = done && item_state(&world, "F-INBOX", "TR0000", &read) != 0;
		done = done && item_state(&world, "F-TRASH", "TR0000", &read) == 0;
		if (done || mono_ms() >= end)
			break;
		sleep_ms(200);
	}
	CHECK(done);
	CHECK(server_message("TR0000", folder, sizeof(folder), &read) && strcmp(folder, "F-INBOX") == 0);
	CHECK(server_requests("/permanentDelete") == 0);
	CHECK(server_requests("DELETE ") == 0);
	world_end(&world);
	printf("D11 done\n");
}

/* An inbox, an archive and a trash with a few messages; unread counts are the mail's. */
static char *
changes_data(void)
{
	struct text text;
	char id[32];
	unsigned at;
	int first;

	memset(&text, 0, sizeof(text));
	text_add(&text, "{\"count_unread\":true,\"folders\":["
		"{\"id\":\"F-INBOX\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"unread\":0},"
		"{\"id\":\"F-ARCH\",\"name\":\"Archive\",\"well_known\":\"archive\",\"unread\":0},"
		"{\"id\":\"F-TRASH\",\"name\":\"Deleted\",\"well_known\":\"deleteditems\",\"unread\":0}"
		"],\"messages\":[");
	first = 1;
	for (at = 0U; at < 3U; at++) {
		(void)snprintf(id, sizeof(id), "IN%04u", at);
		add_message(&text, &first, "F-INBOX", id, (int)at + 60, 0);
	}
	for (at = 0U; at < 2U; at++) {
		(void)snprintf(id, sizeof(id), "TR%04u", at);
		add_message(&text, &first, "F-TRASH", id, (int)at + 60, 0);
	}
	text_add(&text, "]}");
	return text.bytes;
}

/* Puts a change the way the window does, and tells the daemon. */
static void
put_waiting(
	struct world *world,
	struct ol_change *change)
{
	char directory[600];
	char json[96];
	char uuid[37];
	uint32_t request;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_A, world->home);
	CHECK(ol_incoming_put(directory, change, -1, uuid) == 0);
	ol_change_clear(change);
	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\"}");
	CHECK(ol_watch_send(world->watch, 0U, OL_OP_TAKE, json, &request) == 0);
}

/* 1 and the read flag: the table has the message in the folder; 0: it has not. */
static int
item_state(
	const struct world *world,
	const char *folder_id,
	const char *id,
	int *read)
{
	struct mb_item item;
	struct ol_db *db;
	char path[600];
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	void *value;
	size_t length;
	int gone;
	int error;

	*read = 0;
	CHECK(mb_stream(folder_id, stream) == 0);
	CHECK(mb_key(stream, id, key) == 0);
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A "/data.db", world->home);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return 0;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	ol_db_close(db);
	if (error != 0 || gone != 0) {
		free(value);
		return 0;
	}
	mb_item_init(&item);
	if (mb_item_read(value, length, &item) == 0)
		*read = item.read;
	mb_item_clear(&item);
	free(value);
	return 1;
}

/* The unread count the table has for a folder; -1: none. */
static int64_t
folder_unread(
	const struct world *world,
	const char *folder_id)
{
	struct mb_folder *folders;
	struct ol_db *db;
	char path[600];
	size_t count;
	size_t at;
	int64_t unread;

	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A "/data.db", world->home);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return -1;
	folders = NULL;
	count = 0U;
	unread = -1;
	if (mb_folders_read(db, &folders, &count) == 0) {
		for (at = 0U; at < count; at++) {
			if (strcmp(folders[at].id, folder_id) == 0)
				unread = folders[at].unread;
		}
		mb_folders_free(folders, count);
	}
	ol_db_close(db);
	return unread;
}

/* 1, its folder and read flag: the service has the message; 0: it has not. */
static int
server_message(
	const char *id,
	char *folder,
	size_t room,
	int *read)
{
	struct mj_value *root;
	struct mj_value *element;
	const char *text;
	char *body;
	int found;

	folder[0] = '\0';
	*read = 0;
	body = NULL;
	root = NULL;
	if (ctrl_http("GET", "/data", NULL, &body) != 0 || body == NULL)
		return 0;
	if (ol_json_parse(body, strlen(body), &root) != 0) {
		free(body);
		return 0;
	}
	free(body);
	found = 0;
	for (element = ol_json_array(root, "messages")->child; element != NULL; element = element->next) {
		text = ol_json_text(element, "id");
		if (strcmp(text, id) != 0)
			continue;
		found = 1;
		(void)snprintf(folder, room, "%s", ol_json_text(element, "folder"));
		(void)ol_json_boolean(element, "read", read);
	}
	mj_free(root);
	return found;
}

/* Gives Gmail's fake its mailbox. */
static void
gmail_load(
	const char *data)
{
	char *load;
	size_t need;

	need = strlen(data) + 32U;
	load = malloc(need);
	if (load == NULL)
		abort();
	(void)snprintf(load, need, "{\"op\":\"load\",\"data\":%s}", data);
	gmail_change(load);
	free(load);
}

/* A change at Gmail's fake, whose control port is another one. */
static void
gmail_change(
	const char *json)
{
	unsigned graph;

	graph = control_port;
	control_port = gmail_control;
	CHECK(ctrl_http("POST", "/change", json, NULL) == 0);
	control_port = graph;
}

/* The most weight Gmail was asked for within any minute. */
static int64_t
gmail_units_window(void)
{
	struct mj_value *root;
	char *body;
	int64_t units;
	unsigned graph;

	graph = control_port;
	control_port = gmail_control;
	body = NULL;
	CHECK(ctrl_http("GET", "/data", NULL, &body) == 0);
	control_port = graph;
	units = -1;
	root = NULL;
	if (body != NULL && ol_json_parse(body, strlen(body), &root) == 0) {
		(void)ol_json_integer(root, "units_window", &units);
		mj_free(root);
	}
	free(body);
	return units;
}

/* The labels Gmail's fake has of a message, each followed by a space. */
static void
gmail_labels(
	const char *id,
	char *labels,
	size_t room)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	char *body;
	size_t used;
	unsigned graph;
	int written;

	labels[0] = '\0';
	graph = control_port;
	control_port = gmail_control;
	body = NULL;
	CHECK(ctrl_http("GET", "/data", NULL, &body) == 0);
	control_port = graph;
	root = NULL;
	if (body != NULL && ol_json_parse(body, strlen(body), &root) == 0) {
		list = ol_json_array(ol_json_object(root, "labels"), id);
		used = 0U;
		for (element = list != NULL ? list->child : NULL; element != NULL; element = element->next) {
			written = snprintf(labels + used, room - used, "%s ", element->text);
			CHECK(written > 0 && (size_t)written < room - used);
			used += (size_t)written;
		}
		mj_free(root);
	}
	free(body);
}

/* Puts a change of a Google message the way the window does; from_id NULL: it is marked read in to_id. */
static void
put_waiting_google(
	struct world *world,
	const char *from_id,
	const char *to_id,
	const char *id)
{
	struct ol_change change;
	char from[MB_STREAM_ROOM];
	char to[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char directory[600];
	char json[96];
	char uuid[37];
	uint32_t request;

	memset(&change, 0, sizeof(change));
	CHECK(mb_stream(to_id, to) == 0);
	if (from_id == NULL) {
		CHECK(mb_key(to, id, key) == 0);
		CHECK(mb_change_read(key, 1, &change) == 0);
	} else {
		CHECK(mb_stream(from_id, from) == 0);
		CHECK(mb_key(from, id, key) == 0);
		CHECK(mb_change_move(key, from, to, &change) == 0);
	}
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_C, world->home);
	CHECK(ol_incoming_put(directory, &change, -1, uuid) == 0);
	ol_change_clear(&change);
	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_C "\"}");
	CHECK(ol_watch_send(world->watch, 0U, OL_OP_TAKE, json, &request) == 0);
}

/*
 * Waits until the change is gone from the queue, the service has the labels and
 * the table has the message where it went, and not where it was; then another
 * round brings nothing back.
 */
static void
google_settled(
	struct world *world,
	const char *id,
	const char *from_id,
	const char *to_id,
	const char *labels)
{
	char now[256];
	char stream[MB_STREAM_ROOM];
	char front[128];
	uint32_t request;
	int64_t end;
	int settled;
	int turn;

	/* The window that made the change shows the folder it left, which is then read again. */
	CHECK(mb_stream(from_id != NULL ? from_id : to_id, stream) == 0);
	(void)snprintf(front, sizeof(front), "{\"account\":\"" ID_C "\",\"stream\":\"%s\"}", stream);

	end = mono_ms() + 20000;
	for (;;) {
		(void)ol_watch_send(world->watch, 0U, OL_OP_FRONT, front, &request);
		gmail_labels(id, now, sizeof(now));
		settled = strcmp(now, labels) == 0;
		settled = settled && db_count(world, ID_C, "q/") == 0U;
		settled = settled && item_read_flag(world, ID_C, to_id, id) >= 0;
		settled = settled && (from_id == NULL || item_read_flag(world, ID_C, from_id, id) == -1);
		if (settled || mono_ms() >= end)
			break;
		sleep_ms(100);
	}
	if (!settled)
		printf("google %s: labels [%s]\n", id, now);
	CHECK(settled);

	/* The next rounds read the history: the old folder stays without it. */
	for (turn = 0; turn < 3; turn++) {
		(void)ol_watch_send(world->watch, 0U, OL_OP_FRONT, front, &request);
		send_sync(world, ID_C);
		sleep_ms(400);
	}
	CHECK(item_read_flag(world, ID_C, to_id, id) >= 0);
	CHECK(from_id == NULL || item_read_flag(world, ID_C, from_id, id) == -1);
}

/* A read and moves of Google mail reach Gmail once, also when the answer is cut. */
static void
test_google_changes(void)
{
	static const char data[] =
		"{\"labels\":[{\"id\":\"Label_7\",\"name\":\"SECRET_FOLDER_92\"}],\"messages\":["
		"{\"id\":\"c1\",\"labels\":[\"INBOX\",\"UNREAD\"],\"date\":1800000000,\"snippet\":\"one\"},"
		"{\"id\":\"c2\",\"labels\":[\"INBOX\"],\"date\":1799999000,\"snippet\":\"two\"}]}";
	struct world world;
	char inbox[MB_KEY_ROOM];
	char *mail;
	unsigned graph;

	item_prefix("INBOX", inbox, sizeof(inbox));
	gmail_load(data);
	mail = mailbox_data(10U, 0U, 0U, 0U, 100U);
	daemon_gmail = 1;
	world_start(&world, binary_short, account_a_c, mail, NULL);
	daemon_gmail = 0;
	free(mail);
	CHECK(wait_phase(&world, ID_C, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_C, inbox, 2U, 10000));

	put_waiting_google(&world, NULL, "INBOX", "c1");
	google_settled(&world, "c1", NULL, "INBOX", "INBOX ");
	CHECK(item_read_flag(&world, ID_C, "INBOX", "c1") == 1);

	put_waiting_google(&world, "INBOX", "Label_7", "c2");
	google_settled(&world, "c2", "INBOX", "Label_7", "Label_7 ");
	put_waiting_google(&world, "Label_7", "TRASH", "c2");
	google_settled(&world, "c2", "Label_7", "TRASH", "Label_7 TRASH ");
	put_waiting_google(&world, "TRASH", "INBOX", "c2");
	google_settled(&world, "c2", "TRASH", "INBOX", "Label_7 INBOX ");

	/* The answer to the change is cut: it is asked where the message is, not made again. */
	graph = control_port;
	control_port = gmail_control;
	CHECK(ctrl_http("POST", "/reset", "{}", NULL) == 0);
	server_plan("[{\"when\":{\"method\":\"POST\",\"path\":\"/modify$\",\"count\":1},\"do\":{\"cut_after\":true}}]");
	control_port = graph;
	put_waiting_google(&world, "INBOX", "Label_7", "c1");
	google_settled(&world, "c1", "INBOX", "Label_7", "Label_7 ");
	control_port = gmail_control;
	CHECK(server_requests("/modify") == 1);
	server_plan("[]");
	control_port = graph;

	world_end(&world);
	printf("G3 done\n");
}

/* The read mark of a message the table has; -1 when it has none. */
static int
item_read_flag(
	const struct world *world,
	const char *id,
	const char *folder_id,
	const char *message)
{
	char path[600];
	char key[MB_KEY_ROOM];
	struct mb_item item;
	struct ol_db *db;
	void *value;
	size_t length;
	int gone;
	int read;

	message_key(folder_id, message, key, sizeof(key));
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/%s/data.db", world->home, id);
	db = NULL;
	if (ol_db_open(path, 0U, &db, NULL) != 0)
		return -1;
	value = NULL;
	length = 0U;
	gone = 0;
	read = -1;
	mb_item_init(&item);
	if (ol_item_get(db, key, &value, &length, &gone) == 0 && !gone && mb_item_read(value, length, &item) == 0)
		read = item.read;
	mb_item_clear(&item);
	free(value);
	ol_db_close(db);
	return read;
}

/* A Google account beside a Microsoft one: folders, mail, a body, a change at the service. */
static void
test_google(void)
{
	static const char data[] =
		"{\"labels\":[{\"id\":\"Label_1\",\"name\":\"SECRET_FOLDER_92\"}],\"messages\":["
		"{\"id\":\"g1\",\"labels\":[\"INBOX\",\"UNREAD\"],\"date\":1800000000,\"snippet\":\"one\","
		"\"headers\":[{\"name\":\"From\",\"value\":\"secret93@example.com\"},{\"name\":\"Subject\",\"value\":\"SECRET_SUBJECT_91 one\"}]},"
		"{\"id\":\"g2\",\"labels\":[\"INBOX\",\"Label_1\"],\"date\":1799999000,\"snippet\":\"two\","
		"\"headers\":[{\"name\":\"Subject\",\"value\":\"SECRET_SUBJECT_91 two\"}]}]}";
	static const char body[] =
		"From: secret93@example.com\r\nSubject: SECRET_SUBJECT_91 one\r\n\r\none\r\n";
	struct world world;
	char inbox[MB_KEY_ROOM];
	char label[MB_KEY_ROOM];
	char microsoft[MB_KEY_ROOM];
	char key[MB_KEY_ROOM];
	char directory[600];
	char path[800];
	char bytes[256];
	char reason[33];
	char stream[MB_STREAM_ROOM];
	char front[128];
	uint32_t request;
	char *mail;
	FILE *file;
	size_t got;
	int64_t end;

	item_prefix("INBOX", inbox, sizeof(inbox));
	item_prefix("Label_1", label, sizeof(label));
	item_prefix("F-INBOX", microsoft, sizeof(microsoft));
	gmail_load(data);
	mail = mailbox_data(10U, 0U, 0U, 0U, 100U);
	daemon_gmail = 1;
	world_start(&world, binary_long, account_a_c, mail, NULL);
	daemon_gmail = 0;
	free(mail);

	CHECK(wait_phase(&world, ID_C, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_C, inbox, 2U, 10000));
	CHECK(wait_count(&world, ID_A, microsoft, 10U, 10000));
	CHECK(db_count(&world, ID_C, "k/folder/") == 7U);
	CHECK(item_read_flag(&world, ID_C, "INBOX", "g1") == 0);

	/* A label's mail comes once its folder is shown. */
	CHECK(mb_stream("Label_1", stream) == 0);
	(void)snprintf(front, sizeof(front), "{\"account\":\"" ID_C "\",\"stream\":\"%s\"}", stream);
	end = mono_ms() + 10000;
	while (db_count(&world, ID_C, label) != 1U && mono_ms() < end) {
		(void)ol_watch_send(world.watch, 0U, OL_OP_FRONT, front, &request);
		sleep_ms(100);
	}
	CHECK(db_count(&world, ID_C, label) == 1U);

	/* The body of the first. */
	message_key("INBOX", "g1", key, sizeof(key));
	CHECK(ask_body(&world, ID_C, key) == 0);
	end = mono_ms() + 5000;
	while (body_state(&world, ID_C, key, reason) != MB_BODY_THERE && mono_ms() < end)
		sleep_ms(50);
	CHECK(body_state(&world, ID_C, key, reason) == MB_BODY_THERE);
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/mail/" ID_C, world.home);
	got = 0U;
	if (mb_body_path(directory, key, MB_BODY_WHOLE, path, sizeof(path)) == 0) {
		file = fopen(path, "rb");
		if (file != NULL) {
			got = fread(bytes, 1U, sizeof(bytes), file);
			fclose(file);
		}
	}
	CHECK(got == sizeof(body) - 1U && memcmp(bytes, body, got) == 0);

	/* Read at the service: the next round brings it. */
	gmail_change("{\"op\":\"msg_labels\",\"id\":\"g1\",\"remove\":[\"UNREAD\"]}");
	send_sync(&world, ID_C);
	end = mono_ms() + 10000;
	while (item_read_flag(&world, ID_C, "INBOX", "g1") != 1 && mono_ms() < end)
		sleep_ms(50);
	CHECK(item_read_flag(&world, ID_C, "INBOX", "g1") == 1);

	world_end(&world);
	printf("G1 done\n");
}

/* A first reading of 300 messages stays under the minute's weight. */
static void
test_google_budget(void)
{
	struct world world;
	struct text data;
	char inbox[MB_KEY_ROOM];
	char *mail;
	int64_t units;
	int64_t before;
	int64_t stopped;
	unsigned index;

	memset(&data, 0, sizeof(data));
	text_add(&data, "{\"messages\":[");
	for (index = 0U; index < 300U; index++)
		text_add(&data, "%s{\"id\":\"m%u\",\"labels\":[\"INBOX\"],\"date\":%lld}", index == 0U ? "" : ",", index,
			 (long long)time(NULL) - (long long)index);
	text_add(&data, "]}");
	gmail_load(data.bytes);
	free(data.bytes);
	mail = mailbox_data(1U, 0U, 0U, 0U, 100U);
	daemon_gmail = 1;
	world_start(&world, binary_long, account_a_c, mail, NULL);
	daemon_gmail = 0;
	free(mail);

	item_prefix("INBOX", inbox, sizeof(inbox));
	sleep_ms(65000);
	units = gmail_units_window();
	printf("units in a minute: %lld\n", (long long)units);
	CHECK(units <= 3500);
	CHECK(units >= 3000);
	CHECK(db_count(&world, ID_C, inbox) > 0U);

	/* A stop ends the wait for the budget at once. */
	before = mono_ms();
	CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	stopped = mono_ms() - before;
	CHECK(stopped < 5000);
	world_end(&world);
	printf("G2 done\n");
}
