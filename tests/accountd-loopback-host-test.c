/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the loopback listener a service's page sends the browser back
 * to (userland/desktop/accountd/loopback.h).
 *
 * The parent opens the listener and waits; a forked child is the browser.  The
 * requests and answers are written out here (RFC 8252 section 7.3, RFC 9112);
 * the code and state are fixed text.
 */

#include "userland/desktop/accountd/https.h"
#include "userland/desktop/accountd/loopback.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The state the waits expect. */
#define TEST_STATE	"S"

/* The longest answer read back. */
#define TEST_ANSWER	16384U

/* Failure count of this process; a child exits with its own. */
static unsigned failures;

/* Whether this host has an IPv6 loopback address. */
static int has_v6;

/* The form of the Host header the next browser of browser_hosts sends. */
static unsigned host_form;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static int connect_loopback(int family, unsigned port);
static size_t exchange(int family, unsigned port, const char *request, size_t length, char *answer, size_t size);
static size_t exchange_text(int family, unsigned port, const char *request, char *answer, size_t size);
static size_t get(int family, unsigned port, const char *target, char *answer, size_t size);
static int answer_is(const char *answer, const char *status);
static void send_text(int descriptor, const char *text, size_t length);
static size_t read_answer(int descriptor, char *answer, size_t size);
static void wait_for(const char *path, const char *page, void (*browser)(unsigned), int expected, struct ac_redirect *redirect);
static void test_open(void);
static void browser_example(unsigned port);
static void browser_hosts(unsigned port);
static void browser_hosts_advance(void);
static void browser_refused(unsigned port);
static void browser_unknown(unsigned port);
static void browser_bare(unsigned port);
static void browser_escaped(unsigned port);
static void browser_plain(unsigned port);
static void browser_bad(unsigned port);
static void browser_silent(unsigned port);
static void browser_slow(unsigned port);
static void browser_noise(unsigned port);
static void test_answers(void);
static void test_timeout(void);
static void test_cancel(void);

/*
 * Runs every case and reports the number of failures.
 */
int
main(void)
{
	struct sockaddr_in6 address;
	int probe;
	int bound;

	/* Tells whether this host can listen on the IPv6 loopback address. */
	probe = socket(AF_INET6, SOCK_STREAM, 0);
	has_v6 = 0;
	if (probe >= 0) {
		memset(&address, 0, sizeof(address));
		address.sin6_family = AF_INET6;
		address.sin6_addr = in6addr_loopback;
		bound = bind(probe, (struct sockaddr *)&address, sizeof(address));
		if (bound == 0)
			has_v6 = 1;
		(void)close(probe);
	}
	printf("loopback: ipv6 %s\n", has_v6 != 0 ? "present" : "absent");

	/* Opens, answers, times out and gives up. */
	test_open();
	test_answers();
	test_timeout();
	test_cancel();

	/* Reports failed checks in the exit status. */
	if (failures != 0U) {
		printf("loopback: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("loopback: 0 failures\n");
	return 0;
}

/* Records a failed condition. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Counts and prints a failed check. */
	if (condition == 0) {
		printf("line %d: %s\n", line, text);
		(void)fflush(stdout);
		failures++;
	}
}

/* Connects to the loopback address of family, or -1. */
static int
connect_loopback(
	int family,
	unsigned port)
{
	struct sockaddr_in four;
	struct sockaddr_in6 six;
	int descriptor;
	int status;

	/* Opens a socket and connects it. */
	descriptor = socket(family, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	if (family == AF_INET6) {
		memset(&six, 0, sizeof(six));
		six.sin6_family = AF_INET6;
		six.sin6_port = htons((uint16_t)port);
		six.sin6_addr = in6addr_loopback;
		status = connect(descriptor, (struct sockaddr *)&six, sizeof(six));
	} else {
		memset(&four, 0, sizeof(four));
		four.sin_family = AF_INET;
		four.sin_port = htons((uint16_t)port);
		four.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		status = connect(descriptor, (struct sockaddr *)&four, sizeof(four));
	}
	if (status != 0) {
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: connected. */
	return descriptor;
}

/* Sends as much of a request as the listener takes. */
static void
send_text(
	int descriptor,
	const char *text,
	size_t length)
{
	size_t done;
	ssize_t sent;

	/* A listener that refuses may close before the whole request. */
	done = 0U;
	while (done < length) {
		sent = send(descriptor, text + done, length - done, MSG_NOSIGNAL);
		if (sent <= 0)
			return;
		done += (size_t)sent;
	}
}

/* Reads until the listener closes, at most two seconds between bytes. */
static size_t
read_answer(
	int descriptor,
	char *answer,
	size_t size)
{
	struct pollfd entry;
	size_t done;
	ssize_t got;
	int ready;

	/* Reads until end, error, a full buffer or silence. */
	done = 0U;
	while (done + 1U < size) {
		entry.fd = descriptor;
		entry.events = POLLIN;
		entry.revents = 0;
		ready = poll(&entry, 1U, 2000);
		if (ready <= 0)
			break;
		got = read(descriptor, answer + done, size - 1U - done);
		if (got <= 0)
			break;
		done += (size_t)got;
	}
	answer[done] = '\0';

	/* Reports how much came. */
	return done;
}

/* Sends one request on its own connection and reads the whole answer. */
static size_t
exchange(
	int family,
	unsigned port,
	const char *request,
	size_t length,
	char *answer,
	size_t size)
{
	int descriptor;
	size_t got;

	/* Connects, sends and reads. */
	answer[0] = '\0';
	descriptor = connect_loopback(family, port);
	CHECK(descriptor >= 0);
	if (descriptor < 0)
		return 0U;
	send_text(descriptor, request, length);
	(void)shutdown(descriptor, SHUT_WR);
	got = read_answer(descriptor, answer, size);
	(void)close(descriptor);

	/* Reports how much came. */
	return got;
}

/* Sends one NUL-terminated request. */
static size_t
exchange_text(
	int family,
	unsigned port,
	const char *request,
	char *answer,
	size_t size)
{
	size_t got;

	/* The whole text is the request. */
	got = exchange(family, port, request, strlen(request), answer, size);
	return got;
}

/* Sends "GET target" with the right Host. */
static size_t
get(
	int family,
	unsigned port,
	const char *target,
	char *answer,
	size_t size)
{
	char request[2048];
	size_t got;

	/* Writes the request a browser sends. */
	(void)snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: localhost:%u\r\n\r\n", target, port);
	got = exchange_text(family, port, request, answer, size);
	return got;
}

/* Reports whether the answer starts with the status line. */
static int
answer_is(
	const char *answer,
	const char *status)
{
	int differs;

	/* Compares the start of the answer. */
	differs = strncmp(answer, status, strlen(status));
	if (differs != 0)
		return 0;

	/* Succeeded: the status matches. */
	return 1;
}

/* Opens a listener, forks the browser, waits and checks the outcome. */
static void
wait_for(
	const char *path,
	const char *page,
	void (*browser)(unsigned),
	int expected,
	struct ac_redirect *redirect)
{
	struct ac_loopback *loopback;
	pid_t child;
	unsigned port;
	int descriptors[2];
	int descriptor;
	int status;
	int error;
	int64_t began;
	int64_t until;

	/* Opens the listener. */
	loopback = NULL;
	error = ac_loopback_open(path, &loopback);
	CHECK(error == 0);
	if (error != 0)
		return;
	port = ac_loopback_port(loopback);
	CHECK(port > 0U && port <= 65535U);

	/* A descriptor that never becomes readable gives no reason to give up. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors);
	CHECK(status == 0);

	/* The child holds no copy of the listener. */
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		ac_loopback_close(loopback);
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
		failures = 0U;
		browser(port);
		(void)fflush(stdout);
		_exit(failures != 0U ? 1 : 0);
	}

	/* Waits as the worker does. */
	began = ac_clock_now_ms();
	until = began + 20000;
	error = ac_loopback_wait(loopback, TEST_STATE, page, descriptors[0], until, redirect);
	CHECK(error == expected);
	status = 0;
	(void)waitpid(child, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* After an accepted request the port is closed. */
	if (error == 0) {
		descriptor = connect_loopback(AF_INET, port);
		CHECK(descriptor < 0);
		if (descriptor >= 0)
			(void)close(descriptor);
	}
	ac_loopback_close(loopback);
	(void)close(descriptors[0]);
	(void)close(descriptors[1]);
}

/* Checks opening: the port, both addresses, two at once and a long path. */
static void
test_open(void)
{
	struct ac_loopback *first;
	struct ac_loopback *second;
	struct ac_loopback *third;
	char path[65];
	unsigned port;
	int descriptor;
	int error;

	/* Opens one and connects to both loopback addresses. */
	first = NULL;
	error = ac_loopback_open("/microsoft", &first);
	CHECK(error == 0);
	port = ac_loopback_port(first);
	CHECK(port >= 1U && port <= 65535U);
	descriptor = connect_loopback(AF_INET, port);
	CHECK(descriptor >= 0);
	(void)close(descriptor);
	if (has_v6 != 0) {
		descriptor = connect_loopback(AF_INET6, port);
		CHECK(descriptor >= 0);
		(void)close(descriptor);
	}

	/* A second one has its own port. */
	second = NULL;
	error = ac_loopback_open("", &second);
	CHECK(error == 0);
	CHECK(ac_loopback_port(second) != port);
	ac_loopback_close(first);
	ac_loopback_close(second);

	/* A path too long is refused. */
	memset(path, 'a', sizeof(path) - 1U);
	path[0] = '/';
	path[64] = '\0';
	third = NULL;
	error = ac_loopback_open(path, &third);
	CHECK(error == EINVAL);
	CHECK(third == NULL);
	ac_loopback_close(NULL);
}

/* The request of the example, whose code holds an encoded plus. */
static void
browser_example(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	static const char page[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body><p>Done now.</p></body></html>";
	char length[64];
	const char *found;

	/* Sends the request and checks the whole answer. */
	(void)get(AF_INET, port, "/microsoft?code=0.AXkA%2Bz&state=S", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
	found = strstr(answer, "\r\nContent-Type: text/html; charset=utf-8\r\n");
	CHECK(found != NULL);
	(void)snprintf(length, sizeof(length), "\r\nContent-Length: %zu\r\n", strlen(page));
	found = strstr(answer, length);
	CHECK(found != NULL);
	found = strstr(answer, "\r\nCache-Control: no-store\r\n");
	CHECK(found != NULL);
	found = strstr(answer, "\r\nContent-Security-Policy: default-src 'none'\r\n");
	CHECK(found != NULL);
	found = strstr(answer, "\r\nReferrer-Policy: no-referrer\r\n");
	CHECK(found != NULL);
	found = strstr(answer, "\r\nConnection: close\r\n");
	CHECK(found != NULL);
	found = strstr(answer, "\r\n\r\n");
	CHECK(found != NULL && strcmp(found + 4, page) == 0);
}

/* Every form of the Host header, from both loopback addresses. */
static void
browser_hosts(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	static const char *const hosts[] = { "localhost", "127.0.0.1", "[::1]", "LOCALHOST" };
	char request[512];
	int family;

	/* One form each run, chosen by the case the parent is on. */
	family = AF_INET;
	if (has_v6 != 0 && host_form == 2U)
		family = AF_INET6;
	(void)snprintf(request, sizeof(request), "GET /microsoft?code=c&state=S HTTP/1.1\r\nhOsT:\t %s:%u  \r\n\r\n", hosts[host_form], port);
	(void)exchange_text(family, port, request, answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
}

/* Moves browser_hosts to the next form. */
static void
browser_hosts_advance(void)
{
	/* The parent counts, since each browser is a new process. */
	host_form++;
}

/* The service refused. */
static void
browser_refused(
	unsigned port)
{
	static char answer[TEST_ANSWER];

	/* An error and its description, with '+' for spaces. */
	(void)get(AF_INET, port, "/microsoft?error=access_denied&error_description=the+user+canceled&state=S", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
}

/* Parameters the listener does not know are passed over. */
static void
browser_unknown(
	unsigned port)
{
	static char answer[TEST_ANSWER];

	/* The names a service adds of its own. */
	(void)get(AF_INET, port, "/microsoft?code=c&session_state=x%zz&scope=a+b&authuser=0&prompt=none&state=S&novalue", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
}

/* Google's path is the root. */
static void
browser_bare(
	unsigned port)
{
	static char answer[TEST_ANSWER];

	/* The empty redirect path is "/". */
	(void)get(AF_INET, port, "/?code=c&state=S", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
}

/* The page's text is escaped. */
static void
browser_escaped(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	const char *found;

	/* The five characters HTML would read as markup. */
	(void)get(AF_INET, port, "/microsoft?code=c&state=S", answer, sizeof(answer));
	found = strstr(answer, "<p>&lt;b&gt;&amp;&quot;&#39;</p>");
	CHECK(found != NULL);
}

/* No page given: the listener has its own words. */
static void
browser_plain(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	const char *found;

	/* The default sentence. */
	(void)get(AF_INET, port, "/microsoft?code=c&state=S", answer, sizeof(answer));
	found = strstr(answer, "<p>You are done in the browser. Close this page.</p>");
	CHECK(found != NULL);
}

/* Every request that is not the one, each answered 404 or closed, then the one. */
static void
browser_bad(
	unsigned port)
{
	static const char *const targets[] = {
		"/microsoft?code=c&state=T",
		"/microsoft?code=c",
		"/microsoft?code=c&state=SS",
		"/microsoft?code=c&state=",
		"/microsof?code=c&state=S",
		"/microsoft/?code=c&state=S",
		"/?code=c&state=S",
		"/%6dicrosoft?code=c&state=S",
		"/microsoft?code=c&state=S#x",
		"/microsoft?code=c&code=c&state=S",
		"/microsoft?code=c&state=S&state=S",
		"/microsoft?code=c&error=access_denied&state=S",
		"/microsoft?error=a&error=b&state=S",
		"/microsoft?error_description=a&error_description=a&code=c&state=S",
		"/microsoft?state=S",
		"/microsoft?code=&state=S",
		"/microsoft?error=&state=S",
		"/microsoft?code=%zz&state=S",
		"/microsoft?code=a%&state=S",
		"/microsoft?code=a%4&state=S",
		"/microsoft?code=a%00&state=S",
		"/favicon.ico"
	};
	static const char *const requests[] = {
		"GET /microsoft?code=c&state=S HTTP/1.1\r\nHost: evil.example:1\r\n\r\n",
		"GET /microsoft?code=c&state=S HTTP/1.1\r\nHost: localhost\r\n\r\n",
		"GET /microsoft?code=c&state=S HTTP/1.1\r\n\r\n",
		"rubbish\r\n\r\n"
	};
	static const char *const lines[] = {
		"POST /microsoft?code=c&state=S HTTP/1.1",
		"HEAD /microsoft?code=c&state=S HTTP/1.1",
		"GET /microsoft?code=c&state=S HTTP/2.0",
		"GET  /microsoft?code=c&state=S HTTP/1.1"
	};
	static char answer[TEST_ANSWER];
	static char long_request[20000];
	char two_hosts[256];
	char with_host[256];
	size_t index;
	size_t length;
	size_t used;
	int descriptor;

	/* Wrong targets under the right Host. */
	for (index = 0U; index < sizeof(targets) / sizeof(targets[0]); index++) {
		(void)get(AF_INET, port, targets[index], answer, sizeof(answer));
		CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));
	}

	/* Wrong hosts, methods and versions. */
	for (index = 0U; index < sizeof(requests) / sizeof(requests[0]); index++) {
		(void)exchange_text(AF_INET, port, requests[index], answer, sizeof(answer));
		CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));
	}
	for (index = 0U; index < sizeof(lines) / sizeof(lines[0]); index++) {
		(void)snprintf(with_host, sizeof(with_host), "%s\r\nHost: localhost:%u\r\n\r\n", lines[index], port);
		(void)exchange_text(AF_INET, port, with_host, answer, sizeof(answer));
		CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));
	}
	(void)snprintf(two_hosts, sizeof(two_hosts), "GET /microsoft?code=c&state=S HTTP/1.1\r\nHost: localhost:%u\r\nHost: localhost:%u\r\n\r\n", port, port);
	(void)exchange_text(AF_INET, port, two_hosts, answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));

	/* A code longer than is taken. */
	used = (size_t)snprintf(long_request, sizeof(long_request), "GET /microsoft?state=S&code=");
	memset(long_request + used, 'c', 4097U);
	used += 4097U;
	(void)snprintf(long_request + used, sizeof(long_request) - used, " HTTP/1.1\r\nHost: localhost:%u\r\n\r\n", port);
	(void)exchange_text(AF_INET, port, long_request, answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));

	/* A head one byte past the limit: closed with no answer. */
	used = (size_t)snprintf(long_request, sizeof(long_request), "GET /microsoft?state=S&code=c HTTP/1.1\r\nHost: localhost:%u\r\nX-Pad: ", port);
	length = 16385U;
	memset(long_request + used, 'a', length - used - 4U);
	memcpy(long_request + length - 4U, "\r\n\r\n", 4U);
	(void)exchange(AF_INET, port, long_request, length, answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200") == 0);

	/* A request cut before its end. */
	(void)exchange_text(AF_INET, port, "GET /microsoft?code=c&state=S HTTP/1.1\r\nHo", answer, sizeof(answer));
	CHECK(answer[0] == '\0');
	descriptor = connect_loopback(AF_INET, port);
	CHECK(descriptor >= 0);
	(void)close(descriptor);

	/* Many wrong states do not end the wait. */
	for (index = 0U; index < 200U; index++) {
		(void)get(AF_INET, port, "/microsoft?code=c&state=U", answer, sizeof(answer));
		CHECK(answer_is(answer, "HTTP/1.1 404 Not Found\r\n"));
	}

	/* Then the right request is taken. */
	(void)get(AF_INET, port, "/microsoft?code=c&state=S", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
}

/* Eight connections that send nothing do not keep the browser out. */
static void
browser_silent(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	int silent[8];
	int64_t began;
	size_t index;

	/* Connects eight times and says nothing. */
	for (index = 0U; index < 8U; index++) {
		silent[index] = connect_loopback(AF_INET, port);
		CHECK(silent[index] >= 0);
	}

	/* The ninth is answered at once. */
	began = ac_clock_now_ms();
	(void)get(AF_INET, port, "/microsoft?code=c&state=S", answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
	CHECK(ac_clock_now_ms() - began < 1000);
	for (index = 0U; index < 8U; index++)
		(void)close(silent[index]);
}

/* A request that comes one byte at a time. */
static void
browser_slow(
	unsigned port)
{
	static char answer[TEST_ANSWER];
	char request[256];
	struct timespec pause_for;
	int descriptor;
	size_t length;
	size_t index;

	/* Sends byte by byte with short pauses. */
	(void)snprintf(request, sizeof(request), "GET /microsoft?code=c&state=S HTTP/1.1\r\nHost: localhost:%u\r\n\r\n", port);
	length = strlen(request);
	descriptor = connect_loopback(AF_INET, port);
	CHECK(descriptor >= 0);
	pause_for.tv_sec = 0;
	pause_for.tv_nsec = 1000000L;
	for (index = 0U; index < length; index++) {
		send_text(descriptor, request + index, 1U);
		(void)nanosleep(&pause_for, NULL);
	}
	(void)read_answer(descriptor, answer, sizeof(answer));
	CHECK(answer_is(answer, "HTTP/1.1 200 OK\r\n"));
	(void)close(descriptor);
}

/* Wrong requests until the listener stops answering. */
static void
browser_noise(
	unsigned port)
{
	int64_t began;
	int descriptor;

	/* Connects and complains for as long as the port is open, at most five seconds. */
	began = ac_clock_now_ms();
	while (ac_clock_now_ms() - began < 5000) {
		descriptor = connect_loopback(AF_INET, port);
		if (descriptor < 0)
			break;
		send_text(descriptor, "GET /x HTTP/1.1\r\n\r\n", 19U);
		(void)close(descriptor);
	}
}

/* Checks the answers and what the wait reports. */
static void
test_answers(void)
{
	static struct ac_redirect redirect;
	unsigned index;

	/* The example. */
	memset(&redirect, 0, sizeof(redirect));
	wait_for("/microsoft", "Done now.", browser_example, 0, &redirect);
	CHECK(strcmp(redirect.code, "0.AXkA+z") == 0);
	CHECK(redirect.error[0] == '\0');

	/* Each form of the Host header; the child's counter follows the parent's. */
	for (index = 0U; index < 4U; index++) {
		memset(&redirect, 0, sizeof(redirect));
		wait_for("/microsoft", "Done.", browser_hosts, 0, &redirect);
		CHECK(strcmp(redirect.code, "c") == 0);
		browser_hosts_advance();
	}

	/* A refusal, unknown parameters and the root path. */
	memset(&redirect, 0, sizeof(redirect));
	wait_for("/microsoft", "Done.", browser_refused, 0, &redirect);
	CHECK(strcmp(redirect.error, "access_denied") == 0);
	CHECK(strcmp(redirect.description, "the user canceled") == 0);
	CHECK(redirect.code[0] == '\0');
	memset(&redirect, 0, sizeof(redirect));
	wait_for("/microsoft", "Done.", browser_unknown, 0, &redirect);
	CHECK(strcmp(redirect.code, "c") == 0);
	memset(&redirect, 0, sizeof(redirect));
	wait_for("", "Done.", browser_bare, 0, &redirect);
	CHECK(strcmp(redirect.code, "c") == 0);

	/* The page's text. */
	wait_for("/microsoft", "<b>&\"'", browser_escaped, 0, &redirect);
	wait_for("/microsoft", NULL, browser_plain, 0, &redirect);

	/* Everything that is not the one, then the one. */
	memset(&redirect, 0, sizeof(redirect));
	wait_for("/microsoft", "Done.", browser_bad, 0, &redirect);
	CHECK(strcmp(redirect.code, "c") == 0);
	wait_for("/microsoft", "Done.", browser_silent, 0, &redirect);
	wait_for("/microsoft", "Done.", browser_slow, 0, &redirect);
}

/* Checks the wait ends by its time, quiet or not. */
static void
test_timeout(void)
{
	static struct ac_redirect redirect;
	struct ac_loopback *loopback;
	int descriptors[2];
	int64_t began;
	int64_t took;
	pid_t child;
	unsigned port;
	int error;
	int noisy;

	/* Once with nothing arriving and once with wrong requests arriving. */
	for (noisy = 0; noisy < 2; noisy++) {
		loopback = NULL;
		error = ac_loopback_open("/microsoft", &loopback);
		CHECK(error == 0);
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors) == 0);
		(void)fflush(stdout);
		child = -1;
		if (noisy != 0) {
			child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				port = ac_loopback_port(loopback);
				ac_loopback_close(loopback);
				browser_noise(port);
				_exit(0);
			}
		}
		memset(&redirect, 'x', sizeof(redirect));
		began = ac_clock_now_ms();
		error = ac_loopback_wait(loopback, TEST_STATE, "Done.", descriptors[0], began + 300, &redirect);
		took = ac_clock_now_ms() - began;
		CHECK(error == ETIMEDOUT);
		CHECK(took >= 200 && took <= 2000);
		CHECK(redirect.code[0] == '\0');
		ac_loopback_close(loopback);
		if (child > 0)
			(void)waitpid(child, NULL, 0);
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
	}
}

/* Checks the wait is given up by the other end closing or speaking. */
static void
test_cancel(void)
{
	static struct ac_redirect redirect;
	static struct ac_redirect empty;
	struct ac_loopback *loopback;
	int descriptors[2];
	int64_t began;
	int how;
	int error;

	/* Once by closing and once by writing a byte. */
	for (how = 0; how < 2; how++) {
		loopback = NULL;
		error = ac_loopback_open("/microsoft", &loopback);
		CHECK(error == 0);
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors) == 0);
		if (how == 0)
			(void)close(descriptors[1]);
		else
			CHECK(write(descriptors[1], "x", 1U) == 1);
		memset(&redirect, 'x', sizeof(redirect));
		began = ac_clock_now_ms();
		error = ac_loopback_wait(loopback, TEST_STATE, "Done.", descriptors[0], began + 20000, &redirect);
		CHECK(error == ECANCELED);
		CHECK(ac_clock_now_ms() - began < 1000);
		CHECK(memcmp(&redirect, &empty, sizeof(redirect)) == 0);
		ac_loopback_close(loopback);
		(void)close(descriptors[0]);
		if (how != 0)
			(void)close(descriptors[1]);
	}
}
