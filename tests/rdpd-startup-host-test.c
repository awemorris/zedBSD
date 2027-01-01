/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how rdpd treats connections that have not signed in
 * (userland/desktop/rdpd/main.c): how many it holds, how long one may take,
 * and when a wrong password is refused.  The server runs in a child process on
 * 127.0.0.1 with the tree's TLS and RDP libraries; the account check, the
 * input device and the session are faked.
 *
 *   sh tests/rdpd-startup-host-test.sh OUTDIR
 */

/* A short time to sign in, so that the test need not wait two minutes. */
#define RDPD_LOGIN_GRACE	4U

#include "userland/desktop/librdp/rdp-tls.h"
#include "userland/desktop/rdpd/rdpd.h"

#include <time.h>

/* The server's files are in the output directory of the test. */
#undef RDPD_STATE_PARENT
#undef RDPD_NTLM_USERS_PATH
#define RDPD_STATE_PARENT	TEST_DIR "/state"
#define RDPD_NTLM_USERS_PATH	TEST_DIR "/ntlm.users"

#define main rdpd_main
#include "userland/desktop/rdpd/main.c"
#undef main

/* The password the fake account check and the users file take. */
#define GOOD_PASSWORD		"right"

/* The certificate files, which the server makes. */
#define CERT_PATH		TEST_DIR "/cert.pem"
#define KEY_PATH		TEST_DIR "/key.pem"

/* The connections that may wait to sign in at once. */
#define PLACES			10U

/* One client's connection, from sign_in until finish. */
struct attempt {
	int sock;
	SSL *ssl;
	struct rdp_client *client;
};

/* The number of checks and of those that failed. */
static unsigned checks;
static unsigned failures;

/* The port the server listens on. */
static uint16_t port;

static void check(int ok, const char *test, const char *what);
static long long clock_ms(void);
static pid_t start_server(void);
static void stop_server(pid_t server);
static int dial(void);
static int closed_within(int sock, int milliseconds);
static int send_bytes(void *user, const uint8_t *data, size_t length);
static void nothing(void *user);
static void nothing_connected(void *user, uint32_t width, uint32_t height);
static void nothing_disconnect(void *user, uint32_t error_info);
static int sign_in(SSL_CTX *context, uint32_t security, const char *password, struct attempt *attempt, long long *closed_ms);
static void finish(struct attempt *attempt);
static void test_places(void);
static void test_time_limit(void);
static void test_refusal(SSL_CTX *context, uint32_t security, const char *name);
static void test_signed_in(SSL_CTX *context);

/* The fake account check, input device and session. */

/*
 * Takes one password for every user.
 */
int
rdpd_auth_user(
	const char *user,
	const char *password,
	uid_t *out_uid,
	gid_t *out_gid,
	char *out_home,
	size_t home_cap,
	char *out_shell,
	size_t shell_cap)
{
	int differs;

	(void)user;
	(void)out_home;
	(void)home_cap;
	(void)out_shell;
	(void)shell_cap;
	*out_uid = 1000U;
	*out_gid = 1000U;

	/* The one password. */
	differs = strcmp(password, GOOD_PASSWORD);
	if (differs != 0)
		return EACCES;

	/* Succeeded: the password is right. */
	return 0;
}

/*
 * Opens nothing.
 */
int
rdpd_hid_open(
	struct rdpd_hid *hid,
	uint32_t width,
	uint32_t height)
{
	(void)hid;
	(void)width;
	(void)height;
	return 0;
}

/*
 * Starts nothing.
 */
int
rdpd_session_start(
	struct rdpd_session *sess,
	uid_t uid,
	gid_t gid,
	const char *user,
	const char *home,
	const char *shell,
	uint32_t width,
	uint32_t height,
	uint32_t event_dev)
{
	(void)sess;
	(void)uid;
	(void)gid;
	(void)user;
	(void)home;
	(void)shell;
	(void)width;
	(void)height;
	(void)event_dev;
	return 0;
}

/*
 * Ends nothing.
 */
void
rdpd_session_stop(
	struct rdpd_session *sess)
{
	(void)sess;
}

/*
 * Closes nothing.
 */
void
rdpd_hid_close(
	struct rdpd_hid *hid)
{
	(void)hid;
}

/*
 * Runs every test.
 */
int
main(
	void)
{
	SSL_CTX *context;

	/* A client that gives up must not end the test. */
	signal(SIGPIPE, SIG_IGN);
	context = rdp_tls_context_new();
	check(context != NULL, "setup", "a client's TLS context");

	/* The connections that never sign in. */
	test_places();
	test_time_limit();

	/* The password, in the TLS connection and in the network level's sign-in. */
	test_refusal(context, RDP_SECURITY_TLS, "refusal-tls");
	test_refusal(context, RDP_SECURITY_NLA, "refusal-nla");
	test_signed_in(context);

	/* The result. */
	SSL_CTX_free(context);
	printf("rdpd-startup: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("rdpd-startup: FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("rdpd-startup: PASS\n");
	return 0;
}

/* Counts one check, and says which one failed. */
static void
check(
	int ok,
	const char *test,
	const char *what)
{
	checks++;
	if (ok)
		return;

	/* Names the failed check. */
	failures++;
	printf("rdpd-startup: %s: %s\n", test, what);
}

/* Returns the monotonic clock's time in milliseconds. */
static long long
clock_ms(
	void)
{
	struct timespec now;

	/* The seconds and the rest. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L);
}

/* Starts the server on a free port and waits until it listens; ends the test when it cannot. */
static pid_t
start_server(
	void)
{
	struct sockaddr_in address;
	socklen_t length;
	char number[16];
	char *arguments[8];
	pid_t server;
	int probe;
	int status;
	int tries;

	/* A port that is free now. */
	probe = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	status = bind(probe, (struct sockaddr *)&address, sizeof(address));
	if (status == 0)
		status = getsockname(probe, (struct sockaddr *)&address, &length);
	close(probe);
	if (status != 0)
		exit(2);
	port = ntohs(address.sin_port);

	/* The server, as its service starts it but for the files. */
	(void)snprintf(number, sizeof(number), "%u", (unsigned)port);
	arguments[0] = (char *)"rdpd";
	arguments[1] = (char *)"-p";
	arguments[2] = number;
	arguments[3] = (char *)"-c";
	arguments[4] = (char *)CERT_PATH;
	arguments[5] = (char *)"-k";
	arguments[6] = (char *)KEY_PATH;
	arguments[7] = NULL;
	fflush(stdout);
	server = fork();
	if (server == 0) {
		status = rdpd_main(7, arguments);
		_exit(status);
	}

	/* Until it takes a connection, which is then given back. */
	for (tries = 0; tries < 100; tries++) {
		(void)poll(NULL, 0, 50);
		probe = dial();
		if (probe >= 0) {
			close(probe);
			(void)poll(NULL, 0, 300);
			return server;
		}
	}

	/* It never listened. */
	exit(2);
}

/* Stops the server. */
static void
stop_server(
	pid_t server)
{
	/* Asks it to end, and waits. */
	(void)kill(server, SIGTERM);
	(void)waitpid(server, NULL, 0);
}

/* Connects to the server.  Returns the socket, or -1. */
static int
dial(
	void)
{
	struct sockaddr_in address;
	int sock;
	int status;

	/* The server's address. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons(port);

	/* A connection to it. */
	sock = socket(AF_INET, SOCK_STREAM, 0);
	status = connect(sock, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		close(sock);
		return -1;
	}

	/* Succeeded: the caller closes it. */
	return sock;
}

/* Tells whether the server closes a connection within a time. */
static int
closed_within(
	int sock,
	int milliseconds)
{
	struct pollfd waiting;
	char byte;
	ssize_t got;
	int ready;

	/* Waits for bytes or the end. */
	waiting.fd = sock;
	waiting.events = POLLIN;
	waiting.revents = 0;
	ready = poll(&waiting, 1, milliseconds);
	if (ready <= 0)
		return 0;

	/* The end gives no byte. */
	got = recv(sock, &byte, 1U, 0);
	if (got > 0)
		return 0;

	/* Succeeded: it is closed. */
	return 1;
}

/* Sends the client's bytes, through TLS once it is up. */
static int
send_bytes(
	void *user,
	const uint8_t *data,
	size_t length)
{
	struct attempt *attempt;
	ssize_t sent;

	/* One write is enough for the short messages of a sign-in. */
	attempt = (struct attempt *)user;
	if (attempt->ssl != NULL) {
		sent = SSL_write(attempt->ssl, data, (int)length);
	} else {
		sent = send(attempt->sock, data, length, 0);
	}

	/* A short write ends the attempt. */
	if (sent != (ssize_t)length)
		return -1;

	/* Succeeded: the bytes are on their way. */
	return 0;
}

/* Takes an event the test has no use for. */
static void
nothing(
	void *user)
{
	(void)user;
}

/* Takes the news that the session is up. */
static void
nothing_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	(void)user;
	(void)width;
	(void)height;
}

/* Takes the news that the session has ended. */
static void
nothing_disconnect(
	void *user,
	uint32_t error_info)
{
	(void)user;
	(void)error_info;
}

/*
 * Signs in with a password.  Returns 1 when the session came up, or 0 when
 * the server ended the connection, with the milliseconds that took from the
 * TLS handshake on.
 */
static int
sign_in(
	SSL_CTX *context,
	uint32_t security,
	const char *password,
	struct attempt *attempt,
	long long *closed_ms)
{
	struct rdp_callbacks callbacks;
	struct rdp_client_config config;
	uint8_t bytes[16384];
	uint8_t *certificate;
	size_t length;
	long long begun;
	long long now;
	int needs;
	int up;
	int status;
	int got;

	/* The client and its connection. */
	memset(attempt, 0, sizeof(*attempt));
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.send_bytes = send_bytes;
	callbacks.on_tls_required = nothing;
	callbacks.on_connected = nothing_connected;
	callbacks.on_disconnect = nothing_disconnect;
	attempt->client = rdp_client_create(&callbacks, attempt);
	attempt->sock = dial();

	/* Who signs in, and how. */
	memset(&config, 0, sizeof(config));
	config.width = 1280U;
	config.height = 720U;
	config.domain = "";
	config.user_name = "alice";
	config.password = password;
	config.client_name = "test";
	config.security = security;
	(void)rdp_client_connect(attempt->client, &config);

	/* Carries the messages until the session is up or the server has closed the connection. */
	begun = clock_ms();
	for (;;) {
		/* The handshake, when the protocol asks for it. */
		needs = rdp_client_needs_tls(attempt->client);
		if (needs != 0 && attempt->ssl == NULL) {
			attempt->ssl = rdp_tls_new(context, "127.0.0.1");
			(void)SSL_set_fd(attempt->ssl, attempt->sock);
			status = SSL_connect(attempt->ssl);
			check(status == 1, "sign-in", "the TLS handshake");

			/* The key that the network level's sign-in is bound to. */
			certificate = NULL;
			length = 0U;
			(void)rdp_tls_peer_certificate(attempt->ssl, &certificate, &length);
			(void)rdp_client_set_server_key(attempt->client, certificate, length);
			free(certificate);
			begun = clock_ms();
			(void)rdp_client_tls_established(attempt->client);
		}

		/* The session is up. */
		up = rdp_client_is_connected(attempt->client);
		if (up != 0)
			return 1;

		/* The server's next message. */
		if (attempt->ssl != NULL) {
			got = SSL_read(attempt->ssl, bytes, sizeof(bytes));
		} else {
			got = (int)recv(attempt->sock, bytes, sizeof(bytes), 0);
		}

		/* The end of the connection. */
		if (got <= 0) {
			now = clock_ms();
			*closed_ms = now - begun;
			return 0;
		}

		/* A refusal makes the client fail; the end of the connection is still waited for. */
		(void)rdp_client_feed(attempt->client, bytes, (size_t)got);
	}
}

/* Ends an attempt's connection. */
static void
finish(
	struct attempt *attempt)
{
	/* The client, its TLS and its socket. */
	rdp_client_destroy(attempt->client);
	if (attempt->ssl != NULL)
		SSL_free(attempt->ssl);
	close(attempt->sock);
}

/* Holds ten connections that say nothing; one more is closed, until one of them leaves. */
static void
test_places(
	void)
{
	int socks[PLACES];
	unsigned index;
	pid_t server;
	int ended;
	int extra;

	/* Every place. */
	server = start_server();
	for (index = 0U; index < PLACES; index++)
		socks[index] = dial();

	/* They stay. */
	ended = closed_within(socks[0], 300);
	check(!ended, "places", "the first of ten connections is kept");
	ended = closed_within(socks[PLACES - 1U], 300);
	check(!ended, "places", "the tenth connection is kept");

	/* One more does not. */
	extra = dial();
	ended = closed_within(extra, 300);
	check(ended, "places", "the eleventh connection is closed");
	close(extra);

	/* A client that leaves gives its place back. */
	close(socks[3]);
	(void)poll(NULL, 0, 300);
	socks[3] = dial();
	ended = closed_within(socks[3], 300);
	check(!ended, "places", "a connection is kept after another one left");

	/* Ends the connections and the server. */
	for (index = 0U; index < PLACES; index++)
		close(socks[index]);
	stop_server(server);
}

/* A connection that says nothing is closed when its time is over. */
static void
test_time_limit(
	void)
{
	pid_t server;
	int sock;
	int ended;

	/* Kept for most of the time, and closed after it. */
	server = start_server();
	sock = dial();
	ended = closed_within(sock, 3000);
	check(!ended, "time-limit", "the connection is kept before its time is over");
	ended = closed_within(sock, 2000);
	check(ended, "time-limit", "the connection is closed after its time");

	/* Ends the server. */
	close(sock);
	stop_server(server);
}

/* A wrong password costs a second of the connection's place. */
static void
test_refusal(
	SSL_CTX *context,
	uint32_t security,
	const char *name)
{
	struct attempt attempt;
	long long closed_ms;
	FILE *users;
	pid_t server;
	int up;

	/* The network level's sign-in needs the user in the file. */
	(void)unlink(RDPD_NTLM_USERS_PATH);
	if (security == RDP_SECURITY_NLA) {
		users = fopen(RDPD_NTLM_USERS_PATH, "w");
		if (users == NULL)
			exit(2);
		fprintf(users, "alice:%s\n", GOOD_PASSWORD);
		fclose(users);
	}

	/* The wrong password. */
	server = start_server();
	up = sign_in(context, security, "wrong", &attempt, &closed_ms);
	check(!up, name, "the wrong password is refused");
	check(closed_ms >= 950, name, "the connection keeps its place for a second");
	check(closed_ms < 3000, name, "the connection is closed after the refusal");
	printf("rdpd-startup: %s: closed after %lld ms\n", name, closed_ms);
	finish(&attempt);

	/* The right one is not held up. */
	up = sign_in(context, security, GOOD_PASSWORD, &attempt, &closed_ms);
	check(up, name, "the right password signs in");
	finish(&attempt);

	/* Ends the server. */
	stop_server(server);
	(void)unlink(RDPD_NTLM_USERS_PATH);
}

/* A session that is up has no time limit and takes none of the places. */
static void
test_signed_in(
	SSL_CTX *context)
{
	struct attempt attempt;
	long long closed_ms;
	int socks[PLACES];
	unsigned index;
	pid_t server;
	int up;
	int ended;
	int extra;

	/* A session. */
	server = start_server();
	up = sign_in(context, RDP_SECURITY_TLS, GOOD_PASSWORD, &attempt, &closed_ms);
	check(up, "signed-in", "the session is up");

	/* All the places are still free, and no more than those. */
	for (index = 0U; index < PLACES; index++)
		socks[index] = dial();
	ended = closed_within(socks[PLACES - 1U], 300);
	check(!ended, "signed-in", "ten more connections are kept beside the session");
	extra = dial();
	ended = closed_within(extra, 300);
	check(ended, "signed-in", "the eleventh is closed");

	/* The session outlives the time limit of a sign-in. */
	(void)poll(NULL, 0, 5000);
	ended = closed_within(attempt.sock, 0);
	check(!ended, "signed-in", "the session is kept after the time of a sign-in");

	/* Ends the connections and the server. */
	for (index = 0U; index < PLACES; index++)
		close(socks[index]);
	close(extra);
	finish(&attempt);
	stop_server(server);
}
