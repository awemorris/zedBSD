/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the compositor's encoder of a remote display
 * (userland/desktop/wayland/remote-encoder.c) with libmedia's own encoder
 * boundary and software H.264 encoder.  The only stand-in is the hardware
 * back end: it takes NV12 alone, runs the software encoder, counts what it is
 * asked, and fails where the test says.
 *
 *   remote-encoder-host-test OUTPUT.h264
 *
 * Writes to OUTPUT.h264 the ten packets of a stream whose hardware encoder
 * failed at the third picture; the script beside this file decodes it.
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/wayland/remote-encoder.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

/* The picture's size. */
#define WIDTH		160U
#define HEIGHT		96U

/* The pictures of the written stream. */
#define STREAM_PICTURES	10U

/* The sends and quantizer changes the stand-in keeps. */
#define FAKE_LOG	32U

/*
 * What the stand-in hardware back end is told to do and what it saw.
 *
 * open_error is what open answers instead of opening.  send_error_at is the
 * send (counted from 1) that answers send_error.  receive_error_count
 * receives from the send receive_error_at on answer receive_error, after the
 * software encoder's packet is taken and dropped.  empty_at is the send whose
 * packet is empty.
 */
struct fake_hardware {
	int open_error;
	unsigned send_error_at;
	int send_error;
	unsigned receive_error_at;
	unsigned receive_error_count;
	int receive_error;
	unsigned empty_at;
	unsigned opens;
	unsigned closes;
	unsigned sends;
	unsigned sets;
	unsigned quantizer;
	unsigned flags[FAKE_LOG];
	unsigned sent_quantizer[FAKE_LOG];
	unsigned set_quantizer[FAKE_LOG];
};

/* The stand-in's state, cleared before each case. */
static struct fake_hardware fake;

/* The last line written to the system log. */
static char log_line[256];

/* The checks that did not hold. */
static unsigned failures;

/* The picture the tests draw, BGRA. */
static uint8_t drawn[WIDTH * HEIGHT * 4U];

static int fake_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int fake_open(const struct media_encoder_config *config, void **state);
static int fake_send(void *state, const struct media_encoder_picture *picture, int64_t time_us, unsigned flags);
static int fake_receive(void *state, unsigned flags, struct media_encoded *packet);
static int fake_set_quantizer(void *state, unsigned qp);
static int fake_parameter_sets(const void *state, const uint8_t **data, size_t *size);
static void fake_stats(const void *state, struct media_encoder_stats *stats);
static void fake_close(void *state);
static void check(const char *what, int held);
static int encode_one(struct kwl_remote_encoder *remote, unsigned number, int64_t time_us, unsigned flags, struct media_encoded *packet);
static void test_open_hardware(void);
static void test_open_refused(void);
static void test_retry(void);
static void test_fallback(void);
static void test_quantizer(void);
static void test_time(void);
static void test_load(void);
static void test_open_nothing(void);
static void test_stream(const char *path);

/* The hardware back end libmedia's table names, replaced by the stand-in. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "fake-vkvideo",
	.kind = MEDIA_ENCODER_HARDWARE,
	.query = fake_query,
	.open = fake_open,
	.send = fake_send,
	.receive = fake_receive,
	.set_quantizer = fake_set_quantizer,
	.parameter_sets = fake_parameter_sets,
	.stats = fake_stats,
	.close = fake_close
};

/*
 * Takes the system log's opening, which the test does not need.
 */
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

/*
 * Keeps the line written to the system log.
 */
void
syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;
	va_start(arguments, format);
	(void)vsnprintf(log_line, sizeof(log_line), format, arguments);
	va_end(arguments);
}

/*
 * Runs every case and writes the stream the script decodes.
 */
int
main(
	int argc,
	char **argv)
{
	/* The one argument is the stream's file. */
	if (argc != 2)
		return 2;

	test_open_hardware();
	test_open_refused();
	test_retry();
	test_fallback();
	test_quantizer();
	test_time();
	test_load();
	test_open_nothing();
	test_stream(argv[1]);

	/* Reports whether every check held. */
	if (failures != 0U)
		return 1;
	return 0;
}

/* Lists no hardware encoder. */
static int
fake_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	(void)codec;
	(void)infos;
	(void)capacity;
	*count = 0U;
	return 0;
}

/* Opens the software encoder as the hardware one, for NV12 alone. */
static int
fake_open(
	const struct media_encoder_config *config,
	void **state)
{
	int status;

	fake.opens++;
	if (config->input != MEDIA_ENCODER_INPUT_NV12)
		return MEDIA_PROBLEM_CONFIG;
	if (fake.open_error != 0)
		return fake.open_error;

	fake.quantizer = config->qp;
	status = media_h264sw_encoder_ops.open(config, state);
	return status;
}

/* Records a send, and fails it when told to. */
static int
fake_send(
	void *state,
	const struct media_encoder_picture *picture,
	int64_t time_us,
	unsigned flags)
{
	int status;

	if (fake.sends < FAKE_LOG) {
		fake.flags[fake.sends] = flags;
		fake.sent_quantizer[fake.sends] = fake.quantizer;
	}
	fake.sends++;

	if (fake.send_error_at != 0U && fake.sends == fake.send_error_at)
		return fake.send_error;

	status = media_h264sw_encoder_ops.send(state, picture, time_us, flags);
	return status;
}

/* Gives the software encoder's packet, or fails or empties it when told to. */
static int
fake_receive(
	void *state,
	unsigned flags,
	struct media_encoded *packet)
{
	int status;

	status = media_h264sw_encoder_ops.receive(state, flags, packet);
	if (status != 0)
		return status;

	/* The picture the device failed: its packet is taken and dropped. */
	if (fake.receive_error_count != 0U && fake.sends >= fake.receive_error_at) {
		fake.receive_error_count--;
		return fake.receive_error;
	}

	if (fake.empty_at != 0U && fake.sends == fake.empty_at)
		packet->size = 0U;
	return 0;
}

/* Records a quantizer change. */
static int
fake_set_quantizer(
	void *state,
	unsigned qp)
{
	int status;

	if (fake.sets < FAKE_LOG)
		fake.set_quantizer[fake.sets] = qp;
	fake.sets++;
	fake.quantizer = qp;

	status = media_h264sw_encoder_ops.set_quantizer(state, qp);
	return status;
}

/* Gives the software encoder's parameter sets. */
static int
fake_parameter_sets(
	const void *state,
	const uint8_t **data,
	size_t *size)
{
	int status;

	status = media_h264sw_encoder_ops.parameter_sets(state, data, size);
	return status;
}

/* Gives the software encoder's counts. */
static void
fake_stats(
	const void *state,
	struct media_encoder_stats *stats)
{
	media_h264sw_encoder_ops.stats(state, stats);
}

/* Counts a close and closes the software encoder. */
static void
fake_close(
	void *state)
{
	fake.closes++;
	media_h264sw_encoder_ops.close(state);
}

/* Counts a check that did not hold. */
static void
check(
	const char *what,
	int held)
{
	if (held)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Draws picture number, loads it and encodes it. */
static int
encode_one(
	struct kwl_remote_encoder *remote,
	unsigned number,
	int64_t time_us,
	unsigned flags,
	struct media_encoded *packet)
{
	uint8_t *pixel;
	unsigned x;
	unsigned y;
	int status;

	/* A pattern that moves everywhere. */
	for (y = 0U; y < HEIGHT; y++) {
		for (x = 0U; x < WIDTH; x++) {
			pixel = drawn + (y * WIDTH + x) * 4U;
			pixel[0] = (uint8_t)(x * 7U + number * 11U);
			pixel[1] = (uint8_t)(y * 5U + number * 3U);
			pixel[2] = (uint8_t)((x + y + number) * 3U);
			pixel[3] = 255U;
		}
	}
	kwl_remote_encoder_load(remote, drawn, 0);

	memset(packet, 0, sizeof(*packet));
	status = kwl_remote_encoder_encode(remote, time_us, flags, packet);
	return status;
}

/* T1: the hardware encoder is used when it opens. */
static void
test_open_hardware(void)
{
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
	check("T1 open", status == 0);
	check("T1 hardware", remote.hardware == 1);
	check("T1 not refused", remote.hardware_refused == 0);
	check("T1 one hardware open", fake.opens == 1U);
	check("T1 picture size", remote.picture_bytes == WIDTH * HEIGHT * 3U / 2U);
	check("T1 log", strcmp(log_line, "RDP encoder backend=fake-vkvideo hardware=1 size=160x96") == 0);
	if (status == 0) {
		status = encode_one(&remote, 0U, 1000, 0U, &packet);
		check("T1 encode", status == 0);
		check("T1 first is a key frame", (packet.flags & MEDIA_ENCODED_KEY) != 0U);
	}
	kwl_remote_encoder_close(&remote);
	check("T1 closed", fake.closes == 1U && remote.encoder == NULL && remote.picture == NULL);

	/* A second close does nothing. */
	kwl_remote_encoder_close(&remote);
	check("T1 closed twice", fake.closes == 1U);
}

/* T2 and T3: a hardware open that is refused leaves the software encoder; only some refusals are remembered. */
static void
test_open_refused(void)
{
	static const struct {
		int error;
		int remembered;
	} cases[] = {
		{ MEDIA_PROBLEM_CONFIG, 0 },
		{ MEDIA_PROBLEM_BUSY, 0 },
		{ MEDIA_PROBLEM_DEVICE, 1 },
		{ EIO, 1 },
		{ ENOMEM, 1 }
	};
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	unsigned index;
	unsigned again;
	int status;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&fake, 0, sizeof(fake));
		memset(&remote, 0, sizeof(remote));
		fake.open_error = cases[index].error;
		status = kwl_remote_encoder_open(&remote, "NETDISP", WIDTH, HEIGHT);
		check("T2/T3 software opens", status == 0);
		check("T2/T3 not hardware", remote.hardware == 0);
		check("T2/T3 remembered", remote.hardware_refused == cases[index].remembered);
		check("T2/T3 log", strcmp(log_line, "NETDISP encoder backend=h264sw-enc hardware=0 size=160x96") == 0);
		if (status == 0) {
			status = encode_one(&remote, 0U, 1000, 0U, &packet);
			check("T2/T3 encode", status == 0);
		}
		kwl_remote_encoder_close(&remote);

		/* The next open, as after a resize. */
		status = kwl_remote_encoder_open(&remote, "NETDISP", WIDTH, HEIGHT);
		check("T2/T3 open again", status == 0);
		again = 2U;
		if (cases[index].remembered)
			again = 1U;
		if (fake.opens != again)
			printf("case %u: %u hardware opens\n", index, fake.opens);
		check("T2/T3 hardware opens", fake.opens == again);
		kwl_remote_encoder_close(&remote);
	}
}

/* T4: one failed picture is sent again as a key frame to the same hardware encoder. */
static void
test_retry(void)
{
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
	check("T4 open", status == 0);
	if (status != 0)
		return;
	status = encode_one(&remote, 0U, 1000, 0U, &packet);
	check("T4 picture 1", status == 0);
	status = encode_one(&remote, 1U, 2000, 0U, &packet);
	check("T4 picture 2", status == 0);

	fake.receive_error_at = 3U;
	fake.receive_error_count = 1U;
	fake.receive_error = EAGAIN;
	status = encode_one(&remote, 2U, 3000, MEDIA_ENCODE_HIGH_QUALITY, &packet);
	check("T4 picture 3", status == 0);
	check("T4 a key frame", (packet.flags & MEDIA_ENCODED_KEY) != 0U);
	check("T4 the same hardware", remote.hardware == 1 && fake.closes == 0U && fake.opens == 1U);
	check("T4 sent twice", fake.sends == 4U);
	check("T4 the retry is a plain key frame", fake.flags[3] == MEDIA_ENCODE_FORCE_KEY);
	kwl_remote_encoder_close(&remote);
}

/* T5: a hardware encoder that fails for good is replaced by the software one within the call. */
static void
test_fallback(void)
{
	static const struct {
		const char *what;
		unsigned send_error_at;
		int send_error;
		unsigned receive_error_count;
		int receive_error;
		unsigned empty_at;
	} cases[] = {
		{ "a: two failed pictures", 0U, 0, 2U, EAGAIN, 0U },
		{ "b: send EIO", 3U, EIO, 0U, 0, 0U },
		{ "c: send EAGAIN", 3U, EAGAIN, 0U, 0, 0U },
		{ "d: receive LOST", 0U, 0, 1U, MEDIA_PROBLEM_LOST, 0U },
		{ "e: an empty packet", 0U, 0, 0U, 0, 3U }
	};
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	unsigned index;
	unsigned sends;
	unsigned before;
	int status;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		before = failures;
		memset(&fake, 0, sizeof(fake));
		memset(&remote, 0, sizeof(remote));
		status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
		check("T5 open", status == 0);
		if (status != 0)
			continue;
		status = encode_one(&remote, 0U, 1000, 0U, &packet);
		check("T5 picture 1", status == 0);
		status = encode_one(&remote, 1U, 2000, 0U, &packet);
		check("T5 picture 2", status == 0);

		fake.send_error_at = cases[index].send_error_at;
		fake.send_error = cases[index].send_error;
		fake.receive_error_at = 3U;
		fake.receive_error_count = cases[index].receive_error_count;
		fake.receive_error = cases[index].receive_error;
		fake.empty_at = cases[index].empty_at;
		status = encode_one(&remote, 2U, 3000, 0U, &packet);
		check("T5 picture 3", status == 0);
		check("T5 a key frame", (packet.flags & MEDIA_ENCODED_KEY) != 0U);
		check("T5 a packet", packet.data != NULL && packet.size != 0U);
		check("T5 software", remote.hardware == 0 && remote.hardware_refused == 1);
		check("T5 hardware closed", fake.closes == 1U);
		check("T5 log", strcmp(log_line, "RDP encoder backend=h264sw-enc hardware=0 size=160x96") == 0);

		sends = fake.sends;
		status = encode_one(&remote, 3U, 4000, 0U, &packet);
		check("T5 picture 4", status == 0);
		check("T5 the hardware is left alone", fake.sends == sends);

		kwl_remote_encoder_close(&remote);
		status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
		check("T5 open again", status == 0);
		check("T5 hardware not tried again", fake.opens == 1U && remote.hardware == 0);
		kwl_remote_encoder_close(&remote);
		if (failures != before)
			printf("in T5 %s\n", cases[index].what);
	}
}

/* T6: a high quality picture is sent to the hardware at a finer quantizer, which lasts for it alone. */
static void
test_quantizer(void)
{
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
	check("T6 open", status == 0);
	if (status != 0)
		return;
	status = encode_one(&remote, 0U, 1000, 0U, &packet);
	check("T6 picture 1", status == 0);
	status = encode_one(&remote, 1U, 2000, MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY, &packet);
	check("T6 picture 2", status == 0);
	status = encode_one(&remote, 2U, 3000, 0U, &packet);
	check("T6 picture 3", status == 0);
	check("T6 two changes", fake.sets == 2U);
	check("T6 finer then back", fake.set_quantizer[0] == 11U && fake.set_quantizer[1] == 26U);
	check("T6 sent at 26, 11, 26",
	      fake.sent_quantizer[0] == 26U && fake.sent_quantizer[1] == 11U && fake.sent_quantizer[2] == 26U);
	check("T6 the flags reach the back end",
	      fake.flags[1] == (MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY));
	kwl_remote_encoder_close(&remote);
}

/* T7: pictures whose times do not advance are all encoded, one microsecond apart. */
static void
test_time(void)
{
	static const int64_t times[] = { 100, 100, 50 };
	static const int64_t wanted[] = { 100, 101, 102 };
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	unsigned index;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
	check("T7 open", status == 0);
	if (status != 0)
		return;
	for (index = 0U; index < sizeof(times) / sizeof(times[0]); index++) {
		status = encode_one(&remote, index, times[index], 0U, &packet);
		check("T7 encode", status == 0);
		check("T7 time", packet.time_us == wanted[index]);
	}
	check("T7 the hardware stays", remote.hardware == 1);
	kwl_remote_encoder_close(&remote);
}

/*
 * T8: the NV12 samples of one colour, and of a 2 by 2 mean.  The values are
 * those of BT.709 in full range:
 * Y = (13933 R + 46871 G + 4732 B + 32768) >> 16,
 * Cb = (-7509 R - 25259 G + 32768 B + (128 << 16) + 32768) >> 16,
 * Cr = (32768 R - 29763 G - 3005 B + (128 << 16) + 32768) >> 16,
 * each kept in 0 to 255, the chroma from the rounded mean of 2 by 2 pixels.
 */
static void
test_load(void)
{
	static const struct {
		const char *what;
		uint8_t red;
		uint8_t green;
		uint8_t blue;
		uint8_t luma;
		uint8_t cb;
		uint8_t cr;
	} colours[] = {
		{ "black", 0U, 0U, 0U, 0U, 128U, 128U },
		{ "white", 255U, 255U, 255U, 255U, 128U, 128U },
		{ "red", 255U, 0U, 0U, 54U, 99U, 255U },
		{ "green", 0U, 255U, 0U, 182U, 30U, 12U },
		{ "blue", 0U, 0U, 255U, 18U, 255U, 116U },
		{ "gray", 128U, 128U, 128U, 128U, 128U, 128U }
	};
	struct kwl_remote_encoder remote;
	uint8_t picture[4U * 2U * 3U / 2U];
	uint8_t pixels[4U * 2U * 4U];
	unsigned index;
	unsigned at;
	unsigned is_red;
	unsigned before;
	int is_rgba;

	/* A 4 by 2 picture, without an encoder. */
	memset(&remote, 0, sizeof(remote));
	remote.picture = picture;
	remote.picture_bytes = sizeof(picture);
	remote.width = 4U;
	remote.height = 2U;

	for (is_rgba = 0; is_rgba < 2; is_rgba++) {
		for (index = 0U; index < sizeof(colours) / sizeof(colours[0]); index++) {
			before = failures;
			for (at = 0U; at < 4U * 2U; at++) {
				if (is_rgba) {
					pixels[at * 4U + 0U] = colours[index].red;
					pixels[at * 4U + 2U] = colours[index].blue;
				} else {
					pixels[at * 4U + 0U] = colours[index].blue;
					pixels[at * 4U + 2U] = colours[index].red;
				}
				pixels[at * 4U + 1U] = colours[index].green;
				pixels[at * 4U + 3U] = 7U;
			}
			memset(picture, 0, sizeof(picture));
			kwl_remote_encoder_load(&remote, pixels, is_rgba);
			for (at = 0U; at < 4U * 2U; at++)
				check("T8 luma", picture[at] == colours[index].luma);
			for (at = 8U; at < sizeof(picture); at += 2U)
				check("T8 chroma", picture[at] == colours[index].cb && picture[at + 1U] == colours[index].cr);
			if (failures != before)
				printf("in T8 %s rgba=%d\n", colours[index].what, is_rgba);
		}
	}

	/*
	 * A checkerboard of red and blue: each 2 by 2 block has two of each, so
	 * its mean is R 128, G 0, B 128 (rounded), which is Cb 177 and Cr 186.
	 */
	for (at = 0U; at < 4U * 2U; at++) {
		is_red = ((at % 4U) + (at / 4U)) % 2U == 0U;
		pixels[at * 4U + 0U] = 255U;
		pixels[at * 4U + 1U] = 0U;
		pixels[at * 4U + 2U] = 0U;
		if (is_red) {
			pixels[at * 4U + 0U] = 0U;
			pixels[at * 4U + 2U] = 255U;
		}
	}
	memset(picture, 0, sizeof(picture));
	kwl_remote_encoder_load(&remote, pixels, 0);
	check("T8 checker luma", picture[0] == 54U && picture[1] == 18U && picture[4] == 18U && picture[5] == 54U);
	check("T8 checker chroma", picture[8] == 177U && picture[9] == 186U && picture[10] == 177U && picture[11] == 186U);
}

/* A size no encoder takes: the open fails and leaves nothing. */
static void
test_open_nothing(void)
{
	struct kwl_remote_encoder remote;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	status = kwl_remote_encoder_open(&remote, "RDP", 8U, 8U);
	check("no encoder is EIO", status == EIO);
	check("nothing left open", remote.encoder == NULL && remote.picture == NULL);
}

/* T9: the stream across the change of encoder is one stream. */
static void
test_stream(
	const char *path)
{
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	FILE *output;
	unsigned number;
	size_t written;
	int status;

	memset(&fake, 0, sizeof(fake));
	memset(&remote, 0, sizeof(remote));
	output = fopen(path, "wb");
	check("T9 open the output", output != NULL);
	if (output == NULL)
		return;
	status = kwl_remote_encoder_open(&remote, "RDP", WIDTH, HEIGHT);
	check("T9 open", status == 0);
	if (status != 0) {
		fclose(output);
		return;
	}

	fake.receive_error_at = 3U;
	fake.receive_error_count = 2U;
	fake.receive_error = EAGAIN;
	for (number = 0U; number < STREAM_PICTURES; number++) {
		status = encode_one(&remote, number, (int64_t)(number + 1U) * 16667, 0U, &packet);
		check("T9 encode", status == 0);
		if (status != 0)
			break;
		written = fwrite(packet.data, 1U, packet.size, output);
		check("T9 write", written == packet.size);
	}
	check("T9 changed to software", remote.hardware == 0 && fake.closes == 1U);
	kwl_remote_encoder_close(&remote);
	check("T9 close the output", fclose(output) == 0);
}
