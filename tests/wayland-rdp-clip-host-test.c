/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the clipboard between the headless compositor and rdpd
 * (userland/desktop/wayland/rdp-headless.c, with the real clipboard.c).
 *
 *   sh tests/wayland-rdp-clip-host-test.sh OUTDIR
 */

#include "userland/desktop/wayland/rdp-headless.c"

#include "userland/desktop/wayland/data.h"

#include <fcntl.h>
#include <sys/socket.h>

/* The longest text the test sends, and the largest frame it takes. */
#define TEST_TEXT_MAX	(KWL_RDP_CLIP_MAX + 1U)
#define TEST_BIG_FRAME	(256U * 1024U)

/* The number of checks and of those that failed. */
static unsigned checks;
static unsigned failures;

/* The compositor under test, its channel and the end rdpd would hold. */
static struct kwl_server server;
static struct kwl_rdp *rdp;
static int peer;

/* What the fake rest of the compositor saw. */
static unsigned selections;
static const char *source_text;
static size_t source_length;

static void check(int ok, const char *test, const char *what);
static void rdp_setup(int send_buffer);
static void rdp_teardown(void);
static void send_bytes(const void *bytes, size_t length);
static void send_message(uint32_t type, uint32_t arg1, const char *text, size_t length);
static int peer_has_data(void);
static int read_frame(uint32_t *flags, uint8_t *payload, size_t room, size_t *length);
static void copy_on_desktop(const char *text, size_t length, const char *extra_type);
static int history_is(const char *text, size_t length);
static int all_zero(const void *bytes, size_t length);
static void test_desktop_copy(void);
static void test_client_copy(void);
static void test_byte_by_byte(void);
static void test_sizes(void);
static void test_frame_in_flight(void);
static void test_newer_text_wins(void);
static void test_secret_copy(void);
static void test_broken_length(uint32_t length);

/* The fake rest of the compositor. */

uint64_t
kwl_milliseconds(void)
{
	static uint64_t now;

	now++;
	return now;
}

int
kwl_input_secret(
	struct kwl_server *s)
{
	(void)s;
	return 0;
}

void
kwl_thread_wake(
	int descriptor)
{
	(void)descriptor;
}

void
kwl_compose_headless_resize(
	struct kwl_server *s,
	uint32_t width,
	uint32_t height)
{
	(void)s;
	(void)width;
	(void)height;
}

void
kwl_watch(
	struct kwl_server *s,
	int descriptor,
	short events)
{
	(void)s;
	(void)descriptor;
	(void)events;
}

void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	void (*fire)(void *context, struct kwl_timer *timer))
{
	(void)timer;
	(void)name;
	(void)fire;
}

void
kwl_timer_set(
	struct kwl_server *s,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)s;
	(void)timer;
	(void)at_ms;
}

void
kwl_data_select_offered(
	struct kwl_server *s)
{
	(void)s;
	selections++;
}

int
kwl_data_send(
	struct kwl_object *source,
	const char *type,
	int descriptor)
{
	ssize_t written;

	(void)source;
	(void)type;

	/* The source writes its whole text and closes its end. */
	written = write(descriptor, source_text, source_length);
	check(written == (ssize_t)source_length, "setup", "the source's write");
	close(descriptor);
	return 0;
}

/* Records one check, and says so when it failed. */
static void
check(
	int ok,
	const char *test,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL %s: %s\n", test, what);
}

/* Makes a headless target with a channel; send_buffer (0 for the default) limits what the compositor's side holds. */
static void
rdp_setup(
	int send_buffer)
{
	int fds[2];
	int flags;
	int error;

	error = socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	check(error == 0, "setup", "socketpair");
	if (send_buffer != 0)
		(void)setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer));
	flags = fcntl(fds[0], F_GETFL);
	(void)fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
	flags = fcntl(fds[1], F_GETFL);
	(void)fcntl(fds[1], F_SETFL, flags | O_NONBLOCK);
	rdp = calloc(1U, sizeof(*rdp));
	check(rdp != NULL, "setup", "calloc");
	rdp->fd = fds[0];
	rdp->wake_fd = -1;
	kwl_rdp_out_init(&rdp->out);
	error = pthread_mutex_init(&rdp->out_lock, NULL);
	check(error == 0, "setup", "mutex");
	memset(&server, 0, sizeof(server));
	server.headless = 1U;
	server.rdp = rdp;
	peer = fds[1];
}

/* Releases the target, as kwl_rdp_close does without the pictures. */
static void
rdp_teardown(void)
{
	rdp_clip_drop(rdp);
	kwl_rdp_out_free(&rdp->out);
	pthread_mutex_destroy(&rdp->out_lock);
	close(rdp->fd);
	close(peer);
	free(rdp);
	server.rdp = NULL;
	kwl_clipboard_history_clear(&server, "test");
	kwl_clipboard_offer_clear(&server);
}

/* rdpd's bytes to the compositor, which reads them at once. */
static void
send_bytes(
	const void *bytes,
	size_t length)
{
	const uint8_t *at;
	ssize_t written;
	size_t done;

	at = bytes;
	done = 0U;
	while (done < length) {
		written = write(peer, at + done, length - done);
		if (written < 0) {
			kwl_rdp_poll(&server);
			continue;
		}
		done += (size_t)written;
	}
	kwl_rdp_poll(&server);
}

/* rdpd's control message, with the text that follows it. */
static void
send_message(
	uint32_t type,
	uint32_t arg1,
	const char *text,
	size_t length)
{
	uint8_t header[KWL_RDP_CTRL_HDR_SIZE];

	kwl_rdp_pack_ctrl(header, type, arg1, 0U);
	send_bytes(header, sizeof(header));
	if (length != 0U)
		send_bytes(text, length);
}

/* Tells whether rdpd's end has something to read. */
static int
peer_has_data(void)
{
	struct pollfd pfd;
	int ready;

	pfd.fd = peer;
	pfd.events = POLLIN;
	pfd.revents = 0;
	ready = poll(&pfd, 1, 0);
	return ready > 0;
}

/* Reads one frame as rdpd does, pumping the compositor while the rest is still to come. */
static int
read_frame(
	uint32_t *flags,
	uint8_t *payload,
	size_t room,
	size_t *length)
{
	uint8_t header[KWL_RDP_FRAME_HDR_SIZE];
	uint64_t pts_us;
	uint32_t size;
	size_t done;
	ssize_t got;
	unsigned turns;

	done = 0U;
	turns = 0U;
	while (done < sizeof(header)) {
		got = read(peer, header + done, sizeof(header) - done);
		if (got > 0) {
			done += (size_t)got;
			continue;
		}
		if (++turns > 100000U)
			return -1;
		kwl_rdp_poll(&server);
	}
	kwl_rdp_unpack_frame_hdr(header, flags, &pts_us, &size);
	if (size == 0U || size > room)
		return -1;
	done = 0U;
	while (done < size) {
		got = read(peer, payload + done, size - done);
		if (got > 0) {
			done += (size_t)got;
			continue;
		}
		if (++turns > 100000U)
			return -1;
		kwl_rdp_poll(&server);
	}
	*length = size;
	return 0;
}

/* A desktop program copies a text: the history reads it from the source. */
static void
copy_on_desktop(
	const char *text,
	size_t length,
	const char *extra_type)
{
	static struct kwl_client client;
	static struct kwl_object source;
	static char *types[2];
	static char plain[] = "text/plain;charset=utf-8";
	static char extra[64];
	unsigned turns;

	memset(&client, 0, sizeof(client));
	memset(&source, 0, sizeof(source));
	source.client = &client;
	source.kind = KWL_DATA_SOURCE;
	types[0] = plain;
	source.mime_types = types;
	source.mime_count = 1U;
	if (extra_type != NULL) {
		(void)snprintf(extra, sizeof(extra), "%s", extra_type);
		types[1] = extra;
		source.mime_count = 2U;
	}
	source_text = text;
	source_length = length;
	kwl_clipboard_selected(&server, &source);
	for (turns = 0U; turns < 200U; turns++)
		kwl_clipboard_poll(&server);
}

/* Tells whether the history's first item is this text. */
static int
history_is(
	const char *text,
	size_t length)
{
	const char *item;
	size_t item_length;

	item = kwl_clipboard_history_get(&server, 0U, &item_length);
	if (item == NULL || item_length != length)
		return 0;
	return memcmp(item, text, length) == 0;
}

/* Tells whether every byte is zero. */
static int
all_zero(
	const void *bytes,
	size_t length)
{
	const uint8_t *at;
	size_t i;

	at = bytes;
	for (i = 0U; i < length; i++) {
		if (at[i] != 0U)
			return 0;
	}
	return 1;
}

/* A desktop copy goes to rdpd as a clipboard frame. */
static void
test_desktop_copy(void)
{
	static const char text[] = "\xe3\x81\x82\nb";
	uint8_t payload[64];
	uint32_t flags;
	size_t length;
	int error;

	rdp_setup(0);
	copy_on_desktop(text, sizeof(text) - 1U, NULL);
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0, "desktop", "a frame comes");
	check(error == 0 && flags == KWL_RDP_FRAME_CLIP, "desktop", "its flags say clipboard");
	check(error == 0 && length == sizeof(text) - 1U && memcmp(payload, text, length) == 0, "desktop", "its text");
	check(rdp->clip_text == NULL, "desktop", "nothing waits");
	check(rdp->out.buf != NULL && all_zero(rdp->out.buf, rdp->out.len == 0U ? rdp->out.cap : rdp->out.len), "desktop", "the sent buffer is erased");
	check(!peer_has_data(), "desktop", "one frame only");

	/* The compositor's own copy (the title bar field's) goes too. */
	error = kwl_clipboard_offer_text(&server, "own", 3U);
	check(error == 0, "desktop", "offer_text");
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_CLIP && length == 3U && memcmp(payload, "own", 3U) == 0, "desktop", "own text sent");
	rdp_teardown();
}

/* A text from rdpd becomes the desktop's clipboard and is not sent back. */
static void
test_client_copy(void)
{
	static const char text[] = "from the client\nline";
	uint8_t payload[64];
	uint32_t flags;
	size_t length;
	unsigned before;
	int error;

	rdp_setup(0);
	before = selections;
	send_message(KWL_RDP_MSG_CLIP, sizeof(text) - 1U, text, sizeof(text) - 1U);
	check(selections == before + 1U, "client", "the desktop's selection is set");
	check(history_is(text, sizeof(text) - 1U), "client", "first in the history");
	check(!peer_has_data(), "client", "nothing goes back");
	check(all_zero(rdp->clip_in, sizeof(rdp->clip_in)), "client", "the received text is erased");
	check(rdp->clip_quiet == 0U, "client", "quiet is over");

	/* A desktop copy after it is sent again. */
	copy_on_desktop("next", 4U, NULL);
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_CLIP && length == 4U && memcmp(payload, "next", 4U) == 0, "client", "a later copy is sent");
	rdp_teardown();
}

/* A message cut into single bytes is one message. */
static void
test_byte_by_byte(void)
{
	static const char text[] = "byte by byte \xe3\x81\x82";
	uint8_t header[KWL_RDP_CTRL_HDR_SIZE];
	unsigned before;
	size_t i;

	rdp_setup(0);
	before = selections;
	kwl_rdp_pack_ctrl(header, KWL_RDP_MSG_CLIP, sizeof(text) - 1U, 0U);
	for (i = 0U; i < sizeof(header); i++)
		send_bytes(header + i, 1U);
	for (i = 0U; i < sizeof(text) - 1U; i++) {
		check(selections == before, "bytes", "not taken before the end");
		send_bytes(text + i, 1U);
	}
	check(selections == before + 1U, "bytes", "taken once");
	check(history_is(text, sizeof(text) - 1U), "bytes", "the whole text");

	/* The next message is read as one. */
	send_message(KWL_RDP_MSG_FORCE_KEY, 0U, NULL, 0U);
	check(rdp->force_key == 1U && server.failed == 0, "bytes", "the stream is in step");
	rdp_teardown();
}

/* 64 KiB is carried, one byte more and nothing are not. */
static void
test_sizes(void)
{
	static uint8_t payload[TEST_TEXT_MAX];
	static char text[TEST_TEXT_MAX];
	uint32_t flags;
	size_t length;
	int error;

	rdp_setup(0);
	memset(text, 'x', sizeof(text));
	kwl_rdp_clip_changed(&server, text, KWL_RDP_CLIP_MAX + 1U);
	kwl_rdp_clip_changed(&server, text, 0U);
	check(!peer_has_data() && rdp->clip_text == NULL, "sizes", "0 and too long are not sent");
	kwl_rdp_clip_changed(&server, text, KWL_RDP_CLIP_MAX);
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_CLIP && length == KWL_RDP_CLIP_MAX, "sizes", "64 KiB is sent");

	/* 64 KiB from rdpd is taken. */
	memset(text, 'y', sizeof(text));
	send_message(KWL_RDP_MSG_CLIP, KWL_RDP_CLIP_MAX, text, KWL_RDP_CLIP_MAX);
	check(history_is(text, KWL_RDP_CLIP_MAX), "sizes", "64 KiB is taken");
	check(server.failed == 0, "sizes", "the channel stays");
	rdp_teardown();
}

/* A clipboard text waits for the picture on its way and follows it. */
static void
test_frame_in_flight(void)
{
	static uint8_t picture[TEST_BIG_FRAME];
	static uint8_t payload[TEST_BIG_FRAME];
	uint32_t flags;
	size_t length;
	size_t i;
	int error;

	rdp_setup(4096);
	for (i = 0U; i < sizeof(picture); i++)
		picture[i] = (uint8_t)(i % 251U);
	error = kwl_rdp_out_put(&rdp->out, KWL_RDP_FRAME_KEY, 7U, picture, sizeof(picture));
	check(error == 0, "flight", "put");
	error = rdp_flush_locked(rdp, "test");
	check(error == EAGAIN, "flight", "the picture does not fit at once");
	rdp->pending_frame = 1U;
	kwl_rdp_clip_changed(&server, "after", 5U);
	check(rdp->clip_text != NULL, "flight", "the text waits");
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_KEY && length == sizeof(picture), "flight", "the picture comes first");
	check(error == 0 && memcmp(payload, picture, sizeof(picture)) == 0, "flight", "whole and unbroken");
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_CLIP && length == 5U && memcmp(payload, "after", 5U) == 0, "flight", "then the text");
	check(rdp->clip_text == NULL, "flight", "nothing waits");
	rdp_teardown();
}

/* A desktop text still waiting is dropped when a newer one comes from rdpd. */
static void
test_newer_text_wins(void)
{
	static uint8_t picture[TEST_BIG_FRAME];
	static uint8_t payload[TEST_BIG_FRAME];
	uint32_t flags;
	size_t length;
	int error;

	rdp_setup(4096);
	error = kwl_rdp_out_put(&rdp->out, KWL_RDP_FRAME_KEY, 7U, picture, sizeof(picture));
	check(error == 0, "newer", "put");
	(void)rdp_flush_locked(rdp, "test");
	rdp->pending_frame = 1U;
	kwl_rdp_clip_changed(&server, "old", 3U);
	check(rdp->clip_text != NULL, "newer", "old waits");
	rdp->clip_in_length = 3U;
	memcpy(rdp->clip_in, "new", 3U);
	rdp->clip_in_used = 3U;
	rdp_clip_take(&server, rdp);
	check(rdp->clip_text == NULL, "newer", "old is dropped");
	error = read_frame(&flags, payload, sizeof(payload), &length);
	check(error == 0 && flags == KWL_RDP_FRAME_KEY, "newer", "the picture still comes");
	kwl_rdp_poll(&server);
	check(!peer_has_data(), "newer", "no old text after it");
	rdp_teardown();
}

/* A copy marked secret goes to nobody. */
static void
test_secret_copy(void)
{
	rdp_setup(0);
	copy_on_desktop("secret", 6U, "x-kde-passwordManagerHint");
	check(!peer_has_data() && rdp->clip_text == NULL, "secret", "not sent");
	rdp_teardown();
}

/* A length no side sends means the stream is broken: the channel closes. */
static void
test_broken_length(
	uint32_t length)
{
	rdp_setup(0);
	send_message(KWL_RDP_MSG_CLIP, length, NULL, 0U);
	check(server.failed == 1, "broken", "the session fails");
	check(rdp->closed == 1, "broken", "the channel is closed");
	rdp_teardown();
}

int
main(void)
{
	test_desktop_copy();
	test_client_copy();
	test_byte_by_byte();
	test_sizes();
	test_frame_in_flight();
	test_newer_text_wins();
	test_secret_copy();
	test_broken_length(0U);
	test_broken_length(KWL_RDP_CLIP_MAX + 1U);
	printf("wayland-rdp-clip: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("wayland-rdp-clip: FAIL\n");
		return 1;
	}
	printf("wayland-rdp-clip: PASS\n");

	/* Succeeded: all checks held. */
	return 0;
}
