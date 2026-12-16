/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of kwl_netdisp_send_all (userland/desktop/wayland/netdisp-send.c),
 * the send that the network display's encode thread uses for each frame.
 *
 * It checks that a whole buffer reaches a peer that is ready, that a peer which
 * starts reading only after 1.5 seconds still gets the whole buffer (a poll
 * timeout is not a failure), that the stop flag ends the wait with ECANCELED,
 * that a closed peer is EPIPE and not SIGPIPE, that a shutdown of the sending
 * socket ends the wait with EPIPE and gives the peer an EOF, and that an empty
 * buffer is a success.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland \
 *    tests/wayland-netdisp-send-host-test.c -lpthread \
 *    -o build/tmp/wayland-netdisp-send-host-test && build/tmp/wayland-netdisp-send-host-test
 */

#include "netdisp-send.c"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FRAME_SIZE	300000U

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The two ends of the socket pair; the writer end is non-blocking. */
static int writer_fd;
static int reader_fd;

/* The stop flag the sender looks at. */
static int stop_flag;

static uint8_t frame[FRAME_SIZE];
static uint8_t received[FRAME_SIZE];

/* The result of a reader thread. */
static size_t reader_got;
static int reader_rc;

static void check(int condition, const char *name);
static uint64_t now_ms(void);
static void make_pair(void);
static void close_pair(void);
static int read_exact(int fd, uint8_t *buf, size_t len);
static void *reader_thread(void *arg);
static void *stop_thread(void *arg);
static void *shutdown_thread(void *arg);
static void case_ready_peer(void);
static void case_slow_peer(void);
static void case_stop(void);
static void case_closed_peer(void);
static void case_shutdown(void);
static void case_empty(void);

static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition) {
		return;
	}
	failures++;
	printf("FAIL %s\n", name);
}

static uint64_t
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static void
make_pair(void)
{
	int sv[2];
	int size = 65536;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		printf("FAIL socketpair\n");
		_exit(1);
	}
	writer_fd = sv[0];
	reader_fd = sv[1];
	setsockopt(writer_fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
	fcntl(writer_fd, F_SETFL, fcntl(writer_fd, F_GETFL) | O_NONBLOCK);
	stop_flag = 0;
}

static void
close_pair(void)
{
	if (writer_fd >= 0) {
		close(writer_fd);
	}
	if (reader_fd >= 0) {
		close(reader_fd);
	}
	writer_fd = -1;
	reader_fd = -1;
}

/* The receiver's blocking read of exactly len bytes: 0, or -1 at EOF. */
static int
read_exact(
	int fd,
	uint8_t *buf,
	size_t len)
{
	size_t off = 0U;

	while (off < len) {
		ssize_t n = read(fd, buf + off, len - off);

		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			reader_got = off;
			return -1;
		}
		if (n == 0) {
			reader_got = off;
			return -1;
		}
		off += (size_t)n;
	}
	reader_got = off;
	return 0;
}

/* Waits the number of milliseconds in *arg, then reads the whole frame. */
static void *
reader_thread(
	void *arg)
{
	unsigned delay_ms = *(const unsigned *)arg;

	if (delay_ms != 0U) {
		usleep(delay_ms * 1000U);
	}
	memset(received, 0, sizeof(received));
	reader_rc = read_exact(reader_fd, received, FRAME_SIZE);
	return NULL;
}

static void *
stop_thread(
	void *arg)
{
	(void)arg;
	usleep(300000U);
	__atomic_store_n(&stop_flag, 1, __ATOMIC_RELEASE);
	return NULL;
}

static void *
shutdown_thread(
	void *arg)
{
	(void)arg;
	usleep(300000U);
	shutdown(writer_fd, SHUT_RDWR);
	return NULL;
}

static void
case_ready_peer(void)
{
	pthread_t t;
	unsigned delay_ms = 0U;
	int rc;

	make_pair();
	pthread_create(&t, NULL, reader_thread, &delay_ms);
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, FRAME_SIZE);
	pthread_join(t, NULL);
	check(rc == 0, "S1 send to a ready peer returns 0");
	check(reader_rc == 0, "S1 the peer reads the whole frame");
	check(memcmp(frame, received, FRAME_SIZE) == 0, "S1 the bytes match");
	close_pair();
}

static void
case_slow_peer(void)
{
	pthread_t t;
	unsigned delay_ms = 1500U;
	uint64_t t0;
	uint64_t elapsed;
	int rc;

	make_pair();
	pthread_create(&t, NULL, reader_thread, &delay_ms);
	t0 = now_ms();
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, FRAME_SIZE);
	elapsed = now_ms() - t0;
	pthread_join(t, NULL);
	check(rc == 0, "S2 send to a slow peer returns 0");
	check(elapsed >= 1400U, "S2 the send waited for the slow peer");
	check(reader_rc == 0, "S2 the peer reads the whole frame");
	check(memcmp(frame, received, FRAME_SIZE) == 0, "S2 the bytes match");
	close_pair();
}

static void
case_stop(void)
{
	pthread_t t;
	uint64_t t0;
	uint64_t elapsed;
	int rc;

	make_pair();
	pthread_create(&t, NULL, stop_thread, NULL);
	t0 = now_ms();
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, FRAME_SIZE);
	elapsed = now_ms() - t0;
	pthread_join(t, NULL);
	check(rc == ECANCELED, "S3 the stop flag returns ECANCELED");
	check(elapsed < 700U, "S3 the stop is seen within 700 ms");
	close_pair();
}

static void
case_closed_peer(void)
{
	int rc;

	signal(SIGPIPE, SIG_DFL);
	make_pair();
	close(reader_fd);
	reader_fd = -1;
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, FRAME_SIZE);
	check(rc == EPIPE, "S4 a closed peer returns EPIPE and the process lives");
	close_pair();
}

static void
case_shutdown(void)
{
	pthread_t t;
	uint64_t t0;
	uint64_t elapsed;
	int rc;
	int rrc;

	make_pair();
	pthread_create(&t, NULL, shutdown_thread, NULL);
	t0 = now_ms();
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, FRAME_SIZE);
	elapsed = now_ms() - t0;
	pthread_join(t, NULL);
	check(rc == EPIPE, "S5 a shutdown of the writer returns EPIPE");
	check(elapsed < 700U, "S5 the shutdown is seen within 700 ms");

	/* The peer reads the partial frame and then EOF, and does not block. */
	reader_got = 0U;
	rrc = read_exact(reader_fd, received, FRAME_SIZE);
	check(rrc == -1, "S5 the peer sees EOF in the middle of the frame");
	check(reader_got > 0U && reader_got < FRAME_SIZE, "S5 the peer got part of the frame");
	close_pair();
}

static void
case_empty(void)
{
	int rc;

	make_pair();
	rc = kwl_netdisp_send_all(writer_fd, &stop_flag, frame, 0U);
	check(rc == 0, "S6 an empty buffer returns 0");
	close_pair();
}

int
main(void)
{
	size_t i;

	alarm(20);
	for (i = 0U; i < FRAME_SIZE; i++) {
		frame[i] = (uint8_t)((i * 7U + 3U) & 0xFFU);
	}

	case_ready_peer();
	case_slow_peer();
	case_stop();
	case_closed_peer();
	case_shutdown();
	case_empty();

	if (failures != 0U) {
		printf("FAIL wayland-netdisp-send-host-test (%u of %u checks failed)\n",
		       failures, checks);
		return 1;
	}
	printf("PASS wayland-netdisp-send-host-test\n");
	return 0;
}
