/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of which pictures an extended display sends: the real encoder
 * thread (netdisp.c) and the real conversion (remote-encoder.c), with
 * libmedia's encoder faked and the viewer's end of the stream read.
 *
 * A picture with a small change (a text caret, one pixel, a colour of the
 * same brightness) is sent, and a picture that has not changed is not.
 */

#include "userland/desktop/wayland/netdisp.c"

#include <stdarg.h>
#include <syslog.h>

/* The waits for the encoder thread to take a picture, a millisecond each. */
#define TEST_WAITS	5000U

/* A colour of the test, and the pixels of it in BGRA. */
struct test_colour {
	uint8_t red;
	uint8_t green;
	uint8_t blue;
};

/* A rectangle that changes from one colour to another in a picture of one size. */
struct test_change {
	const char *what;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t columns;
	uint32_t rows;
	struct test_colour from;
	struct test_colour to;
};

/*
 * The changes.  The gray 149 is a luma of 144, which differs from black's 16
 * in the top bit alone; the gray 77 has red's luma, 82.  The last picture's
 * size is no whole number of 8 byte words.
 */
static const struct test_change test_changes[] = {
	{ "a caret of 2 pixels", 320U, 240U, 37U, 100U, 2U, 16U, { 255U, 255U, 255U }, { 0U, 0U, 0U } },
	{ "a line of 1 pixel", 320U, 240U, 39U, 100U, 1U, 16U, { 0U, 0U, 0U }, { 149U, 149U, 149U } },
	{ "one pixel", 320U, 240U, 35U, 51U, 1U, 1U, { 0U, 0U, 0U }, { 9U, 9U, 9U } },
	{ "a colour of the same brightness", 320U, 240U, 32U, 32U, 40U, 20U, { 255U, 0U, 0U }, { 77U, 77U, 77U } },
	{ "the colour of the last pixels", 322U, 242U, 320U, 240U, 2U, 2U, { 255U, 0U, 0U }, { 77U, 77U, 77U } }
};

/* The faked encoder, whose address alone is used, and whether the picture it was sent is a key frame. */
static int test_encoder;
static int test_encoder_key;

/* The checks failed. */
static unsigned test_failures;

static void test_paint(uint8_t *pixels, const struct test_change *change, const struct test_colour *colour);
static void test_submit(struct kwl_rdp_ext *ext, const uint8_t *pixels, int key);
static unsigned test_sent(struct kwl_rdp_ext *ext, int viewer, const uint8_t *pixels);
static void test_read(int viewer, void *data, size_t size);
static void test_run(const struct test_change *change);
static void check(int passed, const char *what, const char *change);

/* Opens the faked encoder. */
int
media_encoder_create(
	const struct media_encoder_config *config,
	struct media_encoder **encoder)
{
	(void)config;
	*encoder = (struct media_encoder *)&test_encoder;
	return 0;
}

/* The faked encoder's name. */
const char *
media_encoder_backend(
	const struct media_encoder *encoder)
{
	(void)encoder;
	return "fake";
}

/* Takes a picture. */
int
media_encoder_send(
	struct media_encoder *encoder,
	const struct media_encoder_picture *picture,
	int64_t time_us,
	unsigned flags)
{
	(void)encoder;
	(void)picture;
	(void)time_us;
	test_encoder_key = (flags & MEDIA_ENCODE_FORCE_KEY) != 0U;
	return 0;
}

/* Gives the packet of the picture taken, a single byte. */
int
media_encoder_receive(
	struct media_encoder *encoder,
	unsigned flags,
	struct media_encoded *packet)
{
	static const uint8_t byte;

	(void)encoder;
	(void)flags;
	packet->data = &byte;
	packet->size = 1U;
	packet->flags = 0U;
	if (test_encoder_key)
		packet->flags = MEDIA_ENCODED_KEY;
	return 0;
}

/* The quantizer, which the faked encoder has none of. */
int
media_encoder_set_quantizer(
	struct media_encoder *encoder,
	unsigned qp)
{
	(void)encoder;
	(void)qp;
	return 0;
}

/* Closes the faked encoder. */
void
media_encoder_close(
	struct media_encoder *encoder)
{
	(void)encoder;
}

/* The compositor's clock. */
uint64_t
kwl_log_us(void)
{
	return 1000U;
}

/* The system log, which the test leaves alone. */
void
openlog(
	const char *identity,
	int option,
	int facility)
{
	(void)identity;
	(void)option;
	(void)facility;
}

/* A line of the system log, dropped. */
void
syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}

/*
 * Runs every change.
 */
int
main(void)
{
	size_t index;

	/* Each change has a display of its own. */
	for (index = 0U; index < sizeof(test_changes) / sizeof(test_changes[0]); index++)
		test_run(&test_changes[index]);

	/* The verdict. */
	if (test_failures != 0U)
		return 1;
	printf("wayland-netdisp-change: PASS\n");
	return 0;
}

/* Shows a change, and the picture before and after it, to the encoder thread of a display. */
static void
test_run(
	const struct test_change *change)
{
	struct kwl_rdp_ext ext;
	uint8_t *from;
	uint8_t *to;
	size_t size;
	int pair[2];

	/* The display, whose picture and encoder are the size's. */
	size = (size_t)change->width * (size_t)change->height * 4U;
	memset(&ext, 0, sizeof(ext));
	ext.width = change->width;
	ext.height = change->height;
	ext.cpu_bgra = malloc(size);
	from = malloc(size);
	to = malloc(size);
	if (ext.cpu_bgra == NULL || from == NULL || to == NULL)
		exit(1);
	if (kwl_remote_encoder_open(&ext.remote, "NETDISP", ext.width, ext.height) != 0)
		exit(1);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		exit(1);
	ext.fd = pair[0];
	(void)pthread_mutex_init(&ext.mu, NULL);
	(void)pthread_cond_init(&ext.cond, NULL);
	if (pthread_create(&ext.thread, NULL, netdisp_encode_thread, &ext) != 0)
		exit(1);

	/* The change there and back, and the same picture again after each. */
	test_paint(from, change, &change->from);
	test_paint(to, change, &change->to);
	(void)test_sent(&ext, pair[1], from);
	check(test_sent(&ext, pair[1], from) == 0U, "the same picture is not sent", change->what);
	check(test_sent(&ext, pair[1], to) == 1U, "the change is sent", change->what);
	check(test_sent(&ext, pair[1], to) == 0U, "the changed picture is sent once", change->what);
	check(test_sent(&ext, pair[1], from) == 1U, "the change back is sent", change->what);

	/* Stops the thread. */
	pthread_mutex_lock(&ext.mu);
	ext.stop = 1;
	pthread_cond_signal(&ext.cond);
	pthread_mutex_unlock(&ext.mu);
	(void)pthread_join(ext.thread, NULL);
	kwl_remote_encoder_close(&ext.remote);
	(void)close(pair[0]);
	(void)close(pair[1]);
	free(ext.cpu_bgra);
	free(from);
	free(to);
}

/* Paints the change's rectangle in a colour, on the colour it changes from. */
static void
test_paint(
	uint8_t *pixels,
	const struct test_change *change,
	const struct test_colour *colour)
{
	const struct test_colour *here;
	uint8_t *pixel;
	uint32_t x;
	uint32_t y;

	for (y = 0U; y < change->height; y++) {
		for (x = 0U; x < change->width; x++) {
			here = &change->from;
			if (x >= change->x && x < change->x + change->columns &&
			    y >= change->y && y < change->y + change->rows)
				here = colour;
			pixel = pixels + ((size_t)y * change->width + x) * 4U;
			pixel[0] = here->blue;
			pixel[1] = here->green;
			pixel[2] = here->red;
			pixel[3] = 255U;
		}
	}
}

/* Gives the thread a picture and waits until it was taken. */
static void
test_submit(
	struct kwl_rdp_ext *ext,
	const uint8_t *pixels,
	int key)
{
	unsigned waits;
	int waiting;

	/* The picture, as the compositor hands it over. */
	pthread_mutex_lock(&ext->mu);
	memcpy(ext->cpu_bgra, pixels, (size_t)ext->width * (size_t)ext->height * 4U);
	ext->force_key = key;
	ext->frame_ready = 1;
	pthread_cond_signal(&ext->cond);
	pthread_mutex_unlock(&ext->mu);

	/* The thread copies it and clears the mark. */
	for (waits = 0U; waits < TEST_WAITS; waits++) {
		pthread_mutex_lock(&ext->mu);
		waiting = ext->frame_ready;
		pthread_mutex_unlock(&ext->mu);
		if (!waiting)
			return;
		(void)usleep(1000U);
	}
	fprintf(stderr, "FAIL the picture was not taken\n");
	exit(1);
}

/*
 * Counts the packets the viewer gets of a picture.  The same picture follows
 * as a key frame, which is always sent, so what came before it is the count.
 */
static unsigned
test_sent(
	struct kwl_rdp_ext *ext,
	int viewer,
	const uint8_t *pixels)
{
	uint8_t header[KWL_RDP_FRAME_HDR_SIZE];
	uint8_t data;
	uint64_t time_us;
	uint32_t flags;
	uint32_t size;
	unsigned count;

	test_submit(ext, pixels, 0);
	test_submit(ext, pixels, 1);

	/* Reads up to the key frame. */
	for (count = 0U; ; count++) {
		test_read(viewer, header, sizeof(header));
		kwl_rdp_unpack_frame_hdr(header, &flags, &time_us, &size);
		if (size != sizeof(data))
			exit(1);
		test_read(viewer, &data, sizeof(data));
		if ((flags & KWL_RDP_FRAME_KEY) != 0U)
			break;
	}

	/* The packets before the key frame. */
	return count;
}

/* Reads a part of the viewer's stream whole. */
static void
test_read(
	int viewer,
	void *data,
	size_t size)
{
	ssize_t got;

	got = recv(viewer, data, size, MSG_WAITALL);
	if (got != (ssize_t)size)
		exit(1);
}

/* Says a check that failed. */
static void
check(
	int passed,
	const char *what,
	const char *change)
{
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL %s: %s\n", change, what);
}
