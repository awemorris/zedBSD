/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the frame send buffer of the headless wayland to rdpd socket
 * (userland/desktop/wayland/rdp-headless-out.c).
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland tests/wayland-rdp-out-host-test.c -lpthread -o build/tmp/wayland-rdp-out-host-test && build/tmp/wayland-rdp-out-host-test
 */

#include "userland/desktop/wayland/rdp-headless-proto.c"
#include "userland/desktop/wayland/rdp-headless-out.c"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/* The number of checks that failed; the exit status is 1 when it is not zero. */
static int failures;

/* A reader's work: how many bytes of the stream to take, after how long, and what came of it. */
struct reader {
	int fd;
	size_t want;
	unsigned delay_ms;
	uint8_t *data;
	size_t got;
};

static void check(int ok, const char *test, const char *what);
static uint64_t now_ms(void);
static void fill(uint8_t *buf, size_t size, unsigned seed);
static int pair_make(int fds[2], int sndbuf);
static size_t read_stream(int fd, uint8_t *data, size_t want);
static void *reader_main(void *arg);
static void test_roundtrip(void);
static void test_busy_put(void);
static void test_slow_reader(void);
static void test_two_frames(void);
static void test_peer_closed(void);
static void test_size_limits(void);

/* Records one check, and says so when it failed. */
static void
check(
	int ok,
	const char *test,
	const char *what)
{
	if (ok)
		return;
	failures++;
	printf("FAIL %s: %s\n", test, what);
}

/* Milliseconds on the monotonic clock. */
static uint64_t
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Fills a buffer with a pattern that tells one frame from another. */
static void
fill(
	uint8_t *buf,
	size_t size,
	unsigned seed)
{
	size_t i;
	for (i = 0U; i < size; i++)
		buf[i] = (uint8_t)((i * 31U + seed * 17U + 7U) & 0xFFU);
}

/* Makes a connected pair, the writer's end non blocking, and a send buffer size when one is asked. */
static int
pair_make(
	int fds[2],
	int sndbuf)
{
	struct timeval tv;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
		return -1;
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	if (sndbuf > 0)
		setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
	tv.tv_sec = 5;
	tv.tv_usec = 0;
	setsockopt(fds[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return 0;
}

/* Reads up to want bytes from the stream (less at its end or after a long silence). */
static size_t
read_stream(
	int fd,
	uint8_t *data,
	size_t want)
{
	size_t got;
	ssize_t n;
	got = 0U;
	while (got < want) {
		n = read(fd, data + got, want - got);
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	return got;
}

/* The reader thread: waits, then reads the stream. */
static void *
reader_main(
	void *arg)
{
	struct reader *reader;
	reader = (struct reader *)arg;
	usleep(reader->delay_ms * 1000U);
	reader->got = read_stream(reader->fd, reader->data, reader->want);
	return NULL;
}

/* T1: a frame that fits is sent whole and arrives byte for byte. */
static void
test_roundtrip(void)
{
	struct kwl_rdp_out out;
	int fds[2];
	uint8_t payload[1000];
	uint8_t got[KWL_RDP_FRAME_HDR_SIZE + 1000];
	uint32_t flags;
	uint64_t pts;
	uint32_t size;
	fill(payload, sizeof(payload), 1U);
	check(pair_make(fds, 0) == 0, "T1", "socketpair");
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, KWL_RDP_FRAME_KEY, 123456789012ULL, payload, sizeof(payload)) == 0, "T1", "put");
	check(kwl_rdp_out_busy(&out) == 1, "T1", "busy after put");
	check(kwl_rdp_out_flush(&out, fds[0]) == 0, "T1", "flush");
	check(kwl_rdp_out_busy(&out) == 0, "T1", "not busy after flush");
	check(read_stream(fds[1], got, sizeof(got)) == sizeof(got), "T1", "read the whole frame");
	kwl_rdp_unpack_frame_hdr(got, &flags, &pts, &size);
	check(flags == KWL_RDP_FRAME_KEY, "T1", "flags");
	check(pts == 123456789012ULL, "T1", "pts");
	check(size == sizeof(payload), "T1", "size");
	check(memcmp(got + KWL_RDP_FRAME_HDR_SIZE, payload, sizeof(payload)) == 0, "T1", "payload");
	kwl_rdp_out_free(&out);
	close(fds[0]);
	close(fds[1]);
}

/* T2: a put while a frame is in flight is refused and changes nothing. */
static void
test_busy_put(void)
{
	struct kwl_rdp_out out;
	int fds[2];
	uint8_t *payload;
	uint8_t *other;
	uint8_t *copy;
	uint8_t *buf;
	size_t len;
	size_t off;
	size_t size;
	size = 300000U;
	payload = (uint8_t *)malloc(size);
	other = (uint8_t *)malloc(size);
	fill(payload, size, 2U);
	fill(other, size, 3U);
	check(pair_make(fds, 65536) == 0, "T2", "socketpair");
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, 0U, 1U, payload, size) == 0, "T2", "put");
	check(kwl_rdp_out_flush(&out, fds[0]) == EAGAIN, "T2", "flush stops on a full socket");
	check(kwl_rdp_out_busy(&out) == 1, "T2", "busy");
	copy = (uint8_t *)malloc(out.len);
	memcpy(copy, out.buf, out.len);
	buf = out.buf;
	len = out.len;
	off = out.off;
	check(kwl_rdp_out_put(&out, 0U, 2U, other, size) == EBUSY, "T2", "put while busy is EBUSY");
	check(out.buf == buf && out.len == len && out.off == off, "T2", "buf, len and off unchanged");
	check(memcmp(copy, out.buf, len) == 0, "T2", "bytes unchanged");
	kwl_rdp_out_free(&out);
	free(copy);
	free(other);
	free(payload);
	close(fds[0]);
	close(fds[1]);
}

/* T3: a slow reader does not lose the rest of a frame; nothing gives up after a wait. */
static void
test_slow_reader(void)
{
	struct kwl_rdp_out out;
	struct reader reader;
	pthread_t thread;
	int fds[2];
	uint8_t *payload;
	uint8_t *other;
	uint8_t *got;
	uint8_t hdr[KWL_RDP_FRAME_HDR_SIZE];
	struct pollfd pfd;
	uint64_t start;
	uint64_t first_ms;
	size_t size;
	size_t total;
	int err;
	int busy_ok;
	int first_off;
	size = 300000U;
	total = KWL_RDP_FRAME_HDR_SIZE + size;
	payload = (uint8_t *)malloc(size);
	other = (uint8_t *)malloc(size);
	got = (uint8_t *)malloc(total);
	fill(payload, size, 4U);
	fill(other, size, 5U);
	check(pair_make(fds, 65536) == 0, "T3", "socketpair");
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, KWL_RDP_FRAME_KEY, 99U, payload, size) == 0, "T3", "put");
	reader.fd = fds[1];
	reader.want = total;
	reader.delay_ms = 1500U;
	reader.data = got;
	reader.got = 0U;
	pthread_create(&thread, NULL, reader_main, &reader);

	/* The first flush returns at once with part of the frame sent. */
	start = now_ms();
	err = kwl_rdp_out_flush(&out, fds[0]);
	first_ms = now_ms() - start;
	first_off = (int)(out.off > 0U && out.off < out.len);
	check(err == EAGAIN, "T3", "first flush is EAGAIN");
	check(first_off == 1, "T3", "part of the frame was sent and the rest is kept");
	check(first_ms < 500U, "T3", "first flush did not wait");

	/* The rest goes as the reader makes room; a second frame is refused meanwhile. */
	busy_ok = 1;
	while (err == EAGAIN && now_ms() - start < 15000U) {
		if (kwl_rdp_out_put(&out, 0U, 100U, other, size) != EBUSY)
			busy_ok = 0;
		pfd.fd = fds[0];
		pfd.events = POLLOUT;
		pfd.revents = 0;
		poll(&pfd, 1, 100);
		err = kwl_rdp_out_flush(&out, fds[0]);
	}
	check(err == 0, "T3", "the frame was sent whole");
	check(busy_ok == 1, "T3", "put while busy is EBUSY");
	check(kwl_rdp_out_busy(&out) == 0, "T3", "not busy at the end");
	shutdown(fds[0], SHUT_WR);
	pthread_join(thread, NULL);
	check(reader.got == total, "T3", "the reader got every byte");
	kwl_rdp_pack_frame_hdr(hdr, KWL_RDP_FRAME_KEY, 99U, (uint32_t)size);
	check(memcmp(got, hdr, sizeof(hdr)) == 0, "T3", "header");
	check(reader.got == total && memcmp(got + KWL_RDP_FRAME_HDR_SIZE, payload, size) == 0, "T3", "payload byte for byte");
	kwl_rdp_out_free(&out);
	free(got);
	free(other);
	free(payload);
	close(fds[0]);
	close(fds[1]);
}

/* T4: two frames in a row arrive in order, the first whole before the second. */
static void
test_two_frames(void)
{
	struct kwl_rdp_out out;
	int fds[2];
	uint8_t first[1000];
	uint8_t second[2000];
	uint8_t got[2U * KWL_RDP_FRAME_HDR_SIZE + 3000U];
	uint8_t hdr[KWL_RDP_FRAME_HDR_SIZE];
	fill(first, sizeof(first), 6U);
	fill(second, sizeof(second), 7U);
	check(pair_make(fds, 0) == 0, "T4", "socketpair");
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, KWL_RDP_FRAME_KEY, 1U, first, sizeof(first)) == 0, "T4", "put 1");
	check(kwl_rdp_out_flush(&out, fds[0]) == 0, "T4", "flush 1");
	check(kwl_rdp_out_put(&out, 0U, 2U, second, sizeof(second)) == 0, "T4", "put 2");
	check(kwl_rdp_out_flush(&out, fds[0]) == 0, "T4", "flush 2");
	check(read_stream(fds[1], got, sizeof(got)) == sizeof(got), "T4", "read both frames");
	kwl_rdp_pack_frame_hdr(hdr, KWL_RDP_FRAME_KEY, 1U, (uint32_t)sizeof(first));
	check(memcmp(got, hdr, sizeof(hdr)) == 0, "T4", "header 1");
	check(memcmp(got + KWL_RDP_FRAME_HDR_SIZE, first, sizeof(first)) == 0, "T4", "payload 1");
	kwl_rdp_pack_frame_hdr(hdr, 0U, 2U, (uint32_t)sizeof(second));
	check(memcmp(got + KWL_RDP_FRAME_HDR_SIZE + sizeof(first), hdr, sizeof(hdr)) == 0, "T4", "header 2");
	check(memcmp(got + 2U * KWL_RDP_FRAME_HDR_SIZE + sizeof(first), second, sizeof(second)) == 0, "T4", "payload 2");
	kwl_rdp_out_free(&out);
	close(fds[0]);
	close(fds[1]);
}

/* T5: a closed peer is an error, not a signal that ends the process. */
static void
test_peer_closed(void)
{
	struct kwl_rdp_out out;
	int fds[2];
	uint8_t payload[1000];
	fill(payload, sizeof(payload), 8U);
	check(pair_make(fds, 0) == 0, "T5", "socketpair");
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, 0U, 1U, payload, sizeof(payload)) == 0, "T5", "put");
	close(fds[1]);
	check(kwl_rdp_out_flush(&out, fds[0]) == EPIPE, "T5", "flush to a closed peer is EPIPE");
	kwl_rdp_out_free(&out);
	close(fds[0]);
}

/* T6: an empty frame and one past the limit are refused. */
static void
test_size_limits(void)
{
	struct kwl_rdp_out out;
	uint8_t *big;
	uint8_t one[1];
	one[0] = 0U;
	big = (uint8_t *)malloc((size_t)KWL_RDP_OUT_MAX + 1U);
	memset(big, 0, (size_t)KWL_RDP_OUT_MAX + 1U);
	kwl_rdp_out_init(&out);
	check(kwl_rdp_out_put(&out, 0U, 1U, one, 0U) == EMSGSIZE, "T6", "size 0 is EMSGSIZE");
	check(kwl_rdp_out_put(&out, 0U, 1U, big, (size_t)KWL_RDP_OUT_MAX + 1U) == EMSGSIZE, "T6", "over the limit is EMSGSIZE");
	check(kwl_rdp_out_busy(&out) == 0, "T6", "nothing stored");
	check(kwl_rdp_out_put(&out, 0U, 1U, big, (size_t)KWL_RDP_OUT_MAX) == 0, "T6", "the limit itself is taken");
	kwl_rdp_out_free(&out);
	free(big);
}

int
main(void)
{
	test_roundtrip();
	test_busy_put();
	test_slow_reader();
	test_two_frames();
	test_peer_closed();
	test_size_limits();
	if (failures != 0) {
		printf("FAILED %d check(s)\n", failures);
		return 1;
	}
	printf("PASS wayland-rdp-out-host-test\n");
	return 0;
}
