/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests vsyslog() truncation and syslogd receive-buffer truncation over real
 * AF_UNIX datagram sockets.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "syslogd-trunc.inc"

void zed_openlog(const char *ident, int option, int selected_facility);
void zed_closelog(void);
int zed_setlogmask(int new_mask);
void zed_syslog(int priority, const char *format, ...);
void zed_vsyslog(int priority, const char *format, va_list arguments);
int test_connect(int fd, const struct sockaddr *address, socklen_t length);
struct tm *__libc_timezone_log_localtime(const time_t *timer, struct tm *result);

static int total_checks;
static int failed_checks;
static const char *client_socket_path = "log.sock";

/* Records one check outcome. */
static void
check(
	int condition,
	const char *what)
{
	total_checks++;
	if (condition)
		return;

	failed_checks++;
	printf("FAIL: %s\n", what);
}

/* Redirects /run/log connections to the test socket in the working directory. */
int
test_connect(
	int fd,
	const struct sockaddr *address,
	socklen_t length)
{
	struct sockaddr_un redirected;
	const struct sockaddr_un *un;

	if (address == NULL || length < (socklen_t)sizeof(un->sun_family))
		return -1;
	un = (const struct sockaddr_un *)address;
	if (un->sun_family != AF_UNIX || strcmp(un->sun_path, "/run/log") != 0)
		return connect(fd, address, length);

	memset(&redirected, 0, sizeof(redirected));
	redirected.sun_family = AF_UNIX;
	snprintf(redirected.sun_path, sizeof(redirected.sun_path), "%s",
		 client_socket_path);
	return connect(fd, (const struct sockaddr *)&redirected,
		       (socklen_t)sizeof(redirected));
}

/* Provides deterministic UTC broken-down time for syslog.c. */
struct tm *
__libc_timezone_log_localtime(
	const time_t *timer,
	struct tm *result)
{
	return gmtime_r(timer, result);
}

/* Validates that a byte slice contains only well-formed UTF-8 sequences. */
static int
valid_utf8(
	const char *text,
	size_t length)
{
	size_t i;
	unsigned char b0;
	unsigned char b1;
	unsigned char b2;
	unsigned char b3;

	i = 0U;
	while (i < length) {
		b0 = (unsigned char)text[i];
		if (b0 < 0x80U) {
			i++;
			continue;
		}
		if ((b0 & 0xe0U) == 0xc0U) {
			if (i + 1U >= length)
				return 0;
			b1 = (unsigned char)text[i + 1U];
			if ((b1 & 0xc0U) != 0x80U || b0 < 0xc2U)
				return 0;
			i += 2U;
			continue;
		}
		if ((b0 & 0xf0U) == 0xe0U) {
			if (i + 2U >= length)
				return 0;
			b1 = (unsigned char)text[i + 1U];
			b2 = (unsigned char)text[i + 2U];
			if ((b1 & 0xc0U) != 0x80U || (b2 & 0xc0U) != 0x80U)
				return 0;
			i += 3U;
			continue;
		}
		if ((b0 & 0xf8U) == 0xf0U) {
			if (i + 3U >= length)
				return 0;
			b1 = (unsigned char)text[i + 1U];
			b2 = (unsigned char)text[i + 2U];
			b3 = (unsigned char)text[i + 3U];
			if ((b1 & 0xc0U) != 0x80U ||
			    (b2 & 0xc0U) != 0x80U ||
			    (b3 & 0xc0U) != 0x80U)
				return 0;
			i += 4U;
			continue;
		}
		return 0;
	}

	return 1;
}

/* Creates a bound AF_UNIX SOCK_DGRAM socket at path. */
static int
bind_dgram_socket(
	const char *path)
{
	struct sockaddr_un addr;
	int fd;

	(void)unlink(path);
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	if (bind(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
		close(fd);
		return -1;
	}

	return fd;
}

/* Receives one datagram from server_fd into buffer. */
static ssize_t
recv_line(
	int server_fd,
	char *buffer,
	size_t capacity)
{
	ssize_t n;

	n = recv(server_fd, buffer, capacity - 1U, 0);
	if (n < 0)
		return -1;
	buffer[n] = '\0';
	return n;
}

/* Builds a string starting with pad_len 'a's followed by repeated 3-byte "漢". */
static void
fill_utf8_pattern(
	char *buffer,
	size_t total_len,
	size_t pad_len)
{
	static const char kanji[3] = { '\xe6', '\xbc', '\xa2' };
	size_t i;

	for (i = 0U; i < pad_len && i < total_len; i++)
		buffer[i] = 'a';
	while (i + 3U <= total_len) {
		memcpy(buffer + i, kanji, 3U);
		i += 3U;
	}
	while (i < total_len) {
		buffer[i] = 'z';
		i++;
	}
	buffer[total_len] = '\0';
}

/* Tests vsyslog() over a real AF_UNIX datagram socket. */
static void
test_vsyslog(
	int server_fd)
{
	static const size_t lengths[] = { 1791U, 1792U, 2047U, 2048U, 3000U };
	char payload[3200];
	char received[4096];
	char expected[128];
	const char *colon;
	const char *body_part;
	ssize_t got;
	size_t i;
	size_t pad;
	size_t body_len;

	zed_openlog("utest", 0x01 /* LOG_PID */, 1 << 3 /* LOG_USER */);

	/* Short message output matches the exact legacy format. */
	zed_syslog(6 /* LOG_INFO */, "hello %d", 42);
	got = recv_line(server_fd, received, sizeof(received));
	check(got > 0, "short message received");
	snprintf(expected, sizeof(expected), " utest[%ld]: hello 42", (long)getpid());
	check(got > 19 && strcmp(received + (size_t)got - strlen(expected), expected) == 0,
	      "short message matches exact format without ellipsis");
	check(strncmp(received, "<14>", 4) == 0, "short message priority prefix");

	/* Boundary lengths: 1791 fits completely; 1792, 2047, 2048, 3000 truncate with "...". */
	for (i = 0U; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		memset(payload, 'x', lengths[i]);
		payload[lengths[i]] = '\0';
		zed_syslog(6, "%s", payload);
		got = recv_line(server_fd, received, sizeof(received));
		check(got > 0, "length-test message received");
		check((size_t)got + 1U <= PACKET_BUF_STORAGE_SIZE_HEADER,
		      "sent datagram including NUL fits PACKET_BUF_STORAGE_SIZE (2048)");

		colon = strstr(received, "]: ");
		check(colon != NULL, "header delimiter present");
		if (colon == NULL)
			continue;
		body_part = colon + 3;
		body_len = strlen(body_part);
		if (lengths[i] <= 1791U) {
			check(body_len == lengths[i], "1791-byte body is not truncated");
			check(memcmp(body_part, payload, lengths[i]) == 0,
			      "1791-byte body matches byte-for-byte");
		} else {
			check(body_len == 1791U, "truncated ASCII body is 1791 bytes");
			check(strcmp(body_part + body_len - 3U, "...") == 0,
			      "truncated ASCII body ends with ellipsis");
			check(memcmp(body_part, payload, 1788U) == 0,
			      "truncated ASCII prefix is intact");
		}
	}

	/* UTF-8 3-byte boundary tests across all three offsets. */
	for (pad = 0U; pad < 3U; pad++) {
		fill_utf8_pattern(payload, 2100U, pad);
		zed_syslog(6, "%s", payload);
		got = recv_line(server_fd, received, sizeof(received));
		check(got > 0, "utf8 message received");
		check((size_t)got + 1U <= PACKET_BUF_STORAGE_SIZE_HEADER,
		      "utf8 datagram including NUL fits 2048");
		check(valid_utf8(received, (size_t)got),
		      "vsyslog utf8 truncation leaves valid UTF-8");
		check((size_t)got >= 3U && strcmp(received + (size_t)got - 3U, "...") == 0,
		      "vsyslog utf8 truncation ends with ellipsis");
	}

	/* %m expansion with a long message still truncates cleanly within 2048. */
	memset(payload, 'm', 2500U);
	payload[2500] = '\0';
	errno = ENOENT;
	zed_syslog(6, "%m: %s", payload);
	got = recv_line(server_fd, received, sizeof(received));
	check(got > 0 && (size_t)got + 1U <= PACKET_BUF_STORAGE_SIZE_HEADER,
	      "%m long message fits 2048 including NUL");
	check((size_t)got >= 3U && strcmp(received + (size_t)got - 3U, "...") == 0,
	      "%m long message ends with ellipsis");

	zed_closelog();
}

/* Tests syslogd's 4096-byte receive buffer and UTF-8 ellipsis truncation. */
static void
test_syslogd_recv(void)
{
	struct sockaddr_un target;
	char send_buf[4500];
	char recv_buf[SYSLOGD_MSG_BUF_SIZE];
	ssize_t n;
	size_t out_len;
	size_t pad;
	int srv;
	int cli;

	check(SYSLOGD_MSG_BUF_SIZE == 4096, "syslogd receive buffer is 4096 bytes");

	srv = bind_dgram_socket("daemon.sock");
	check(srv >= 0, "daemon test socket bound");
	if (srv < 0)
		return;

	cli = socket(AF_UNIX, SOCK_DGRAM, 0);
	check(cli >= 0, "daemon client socket created");
	if (cli < 0) {
		close(srv);
		return;
	}

	memset(&target, 0, sizeof(target));
	target.sun_family = AF_UNIX;
	snprintf(target.sun_path, sizeof(target.sun_path), "daemon.sock");

	/* Below 4095 bytes: not filled, no ellipsis added. */
	memset(send_buf, 'b', 4094U);
	check(sendto(cli, send_buf, 4094U, 0,
		     (const struct sockaddr *)&target,
		     (socklen_t)sizeof(target)) == 4094,
	      "send 4094-byte datagram");
	n = recv(srv, recv_buf, sizeof(recv_buf) - 1U, 0);
	check(n == 4094, "recv 4094 bytes without filling buffer");

	/* Over 4095 bytes: recv fills 4095 bytes, truncate_message adds "..." cleanly. */
	for (pad = 0U; pad < 3U; pad++) {
		fill_utf8_pattern(send_buf, 4300U, pad);
		check(sendto(cli, send_buf, 4300U, 0,
			     (const struct sockaddr *)&target,
			     (socklen_t)sizeof(target)) == 4300,
		      "send 4300-byte utf8 datagram");
		n = recv(srv, recv_buf, sizeof(recv_buf) - 1U, 0);
		check(n == (ssize_t)(sizeof(recv_buf) - 1U),
		      "syslogd recv fills buffer to 4095 bytes");
		recv_buf[n] = '\0';
		out_len = truncate_message(recv_buf, (size_t)n);
		check(out_len <= sizeof(recv_buf) - 1U, "syslogd output fits buffer");
		check(valid_utf8(recv_buf, out_len),
		      "syslogd truncation leaves valid UTF-8");
		check(out_len >= 3U && strcmp(recv_buf + out_len - 3U, "...") == 0,
		      "syslogd truncation ends with ellipsis");
	}

	close(cli);
	close(srv);
	(void)unlink("daemon.sock");
}

int
main(void)
{
	int server_fd;

	server_fd = bind_dgram_socket(client_socket_path);
	check(server_fd >= 0, "bind AF_UNIX SOCK_DGRAM test socket");
	if (server_fd >= 0) {
		test_vsyslog(server_fd);
		close(server_fd);
		(void)unlink(client_socket_path);
	}

	test_syslogd_recv();

	if (failed_checks != 0) {
		printf("libc-syslog-host-test: FAIL (%d of %d checks failed)\n",
		       failed_checks, total_checks);
		return 1;
	}
	printf("libc-syslog-host-test: PASS (%d checks)\n", total_checks);
	return 0;
}
