/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of rdpd's part of the clipboard (userland/desktop/rdpd/main.c and
 * session.c): the texts between the client's callbacks and the headless
 * compositor's channel.  The RDP library is faked.
 *
 *   sh tests/rdpd-clip-host-test.sh OUTDIR
 */

#define main rdpd_main
#include "userland/desktop/rdpd/main.c"
#undef main

/* The number of checks and of those that failed. */
static unsigned checks;
static unsigned failures;

/* What the fake RDP library was told. */
static unsigned offers;
static unsigned requests;
static unsigned answers;
static char answer_text[KWL_RDP_CLIP_MAX];
static size_t answer_length;
static int answer_none;

/* The client context under test and the end the compositor would hold. */
static struct rdpd_client_ctx client;
static int compositor;

static void check(int ok, const char *test, const char *what);
static void setup(void);
static void teardown(void);
static size_t compositor_read(uint8_t *out, size_t room);
static void test_from_desktop(void);
static void test_to_desktop(void);
static void test_left_alone(void);

/* The fake library and crypto. */

/*
 * Counts the offers of this side's text.
 */
int
rdp_server_clip_offer(
	struct rdp_server *server,
	int has_text)
{
	(void)server;
	if (has_text != 0)
		offers++;

	/* Succeeded: the server took it. */
	return RDP_OK;
}

/*
 * Counts the requests for the client's text.
 */
int
rdp_server_clip_request(
	struct rdp_server *server)
{
	(void)server;
	requests++;
	return RDP_OK;
}

/*
 * Keeps the answer to a paste.
 */
int
rdp_server_clip_send(
	struct rdp_server *server,
	const char *text,
	size_t len)
{
	(void)server;
	answers++;
	answer_none = 0;
	if (text == NULL)
		answer_none = 1;

	/* The text itself, when there is one. */
	answer_length = 0U;
	if (text != NULL && len <= sizeof(answer_text)) {
		memcpy(answer_text, text, len);
		answer_length = len;
	}

	/* Succeeded: the answer is kept for the checks. */
	return RDP_OK;
}

/*
 * Erases by writing zeros.
 */
void
OPENSSL_cleanse(
	void *ptr,
	size_t len)
{
	memset(ptr, 0, len);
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

	/* A failed check is counted and named. */
	failures++;
	printf("FAIL %s: %s\n", test, what);
}

/* Makes a started session with a channel to the compositor. */
static void
setup(void)
{
	int fds[2];
	int error;

	/* One end is rdpd's channel, the other the compositor's. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
	check(error == 0, "setup", "socketpair");
	memset(&client, 0, sizeof(client));
	client.sess.rdp_fd = fds[0];
	client.session_started = 1;
	compositor = fds[1];
	offers = 0U;
	requests = 0U;
	answers = 0U;
}

/* Forgets the clipboard and closes both ends. */
static void
teardown(void)
{
	forget_clip(&client);
	close(client.sess.rdp_fd);
	close(compositor);
}

/* Reads what rdpd has written to the compositor, without waiting. */
static size_t
compositor_read(
	uint8_t *out,
	size_t room)
{
	size_t done;
	ssize_t got;

	/* Reads until there is no more or no room. */
	done = 0U;
	while (done < room) {
		got = recv(compositor, out + done, room - done, MSG_DONTWAIT);
		if (got <= 0)
			break;

		/* What came. */
		done += (size_t)got;
	}

	/* Succeeded: how much was there. */
	return done;
}

/* A clipboard frame is offered to the client and answers its paste. */
static void
test_from_desktop(void)
{
	ssize_t written;
	int rc;

	/* A paste before the desktop gave a text is refused. */
	setup();
	cb_on_clip_request(&client);
	check(answers == 1U && answer_none, "desktop", "no text yet: refused");
	written = write(compositor, "first", 5U);
	check(written == 5, "desktop", "write");
	rc = take_clip_frame(&client, 5U);
	check(rc == 0 && offers == 1U, "desktop", "offered");
	cb_on_clip_request(&client);
	check(!answer_none && answer_length == 5U && memcmp(answer_text, "first", 5U) == 0, "desktop", "pasted");

	/* A newer text takes its place. */
	written = write(compositor, "second", 6U);
	check(written == 6, "desktop", "write");
	rc = take_clip_frame(&client, 6U);
	cb_on_clip_request(&client);
	check(rc == 0 && offers == 2U && answer_length == 6U && memcmp(answer_text, "second", 6U) == 0, "desktop", "the newer one");

	/* Lengths no compositor sends break the stream. */
	rc = take_clip_frame(&client, 0U);
	check(rc != 0, "desktop", "0 refused");
	rc = take_clip_frame(&client, KWL_RDP_CLIP_MAX + 1U);
	check(rc != 0, "desktop", "too long refused");
	teardown();
}

/* The client's text goes to the compositor as one message and its bytes. */
static void
test_to_desktop(void)
{
	uint8_t out[64];
	uint8_t header[KWL_RDP_CTRL_HDR_SIZE];
	size_t got;

	/* The client's offer asks for its text, and the text goes to the compositor. */
	setup();
	cb_on_clip_offer(&client, 1);
	check(requests == 1U, "client", "the text is asked for");
	cb_on_clip_text(&client, "a\nb", 3U);
	got = compositor_read(out, sizeof(out));
	kwl_rdp_pack_ctrl(header, KWL_RDP_MSG_CLIP, 3U, 0U);
	check(got == sizeof(header) + 3U, "client", "message length");
	check(memcmp(out, header, sizeof(header)) == 0, "client", "message header");
	check(memcmp(out + sizeof(header), "a\nb", 3U) == 0, "client", "message text");
	teardown();
}

/* No text, too long a text, an extended display and no session send nothing. */
static void
test_left_alone(void)
{
	static char big[KWL_RDP_CLIP_MAX + 1U];
	uint8_t out[64];
	size_t got;

	/* Each of these must send nothing. */
	setup();
	cb_on_clip_offer(&client, 0);
	check(requests == 0U, "alone", "no text: not asked");
	cb_on_clip_text(&client, NULL, 0U);
	cb_on_clip_text(&client, "x", 0U);
	memset(big, 'x', sizeof(big));
	cb_on_clip_text(&client, big, sizeof(big));
	client.is_extend = 1;
	cb_on_clip_offer(&client, 1);
	cb_on_clip_text(&client, "x", 1U);
	client.is_extend = 0;
	client.session_started = 0;
	cb_on_clip_offer(&client, 1);
	cb_on_clip_text(&client, "x", 1U);
	check(requests == 0U, "alone", "extend and no session: not asked");
	got = compositor_read(out, sizeof(out));
	check(got == 0U, "alone", "nothing reaches the compositor");
	teardown();
}

/*
 * Runs the three groups of checks and reports.
 */
int
main(void)
{
	test_from_desktop();
	test_to_desktop();
	test_left_alone();
	printf("rdpd-clip: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("rdpd-clip: FAIL\n");
		return 1;
	}

	/* Succeeded is told only when no check failed. */
	printf("rdpd-clip: PASS\n");

	/* Succeeded: all checks held. */
	return 0;
}
