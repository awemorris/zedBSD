/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for mikuterm's RDP configuration, terminal_view_ops tab,
 * and librdp + h264sw decoder integration, including the colour: the factors
 * of each matrix and range, and a picture encoded in BT.709 full range that
 * the software decoder gives back.
 */

#include "apps/terminal/common/launch.h"
#include "apps/terminal/common/mikuterm.h"
#include "apps/terminal/common/rdp-decoder.h"
#include "apps/terminal/common/rdp-hosts.h"
#include "apps/terminal/common/rdp-tab.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/librdp/rdp.h"
#include "userland/desktop/wayland/remote-encoder.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_rdp_hosts_and_conf(void);
static void test_rdp_tab_view(void);
static void test_rdp_h264sw_decoder(void);
static void test_rdp_colour_factors(void);
static void test_rdp_colour_stream(void);
static void test_rdp_colour_unmarked(void);
static int colour_near(uint32_t pixel, uint32_t wanted);
static int fake_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int fake_open(const struct media_encoder_config *config, void **state);
static int fake_send(void *state, const struct media_encoder_picture *picture, int64_t time_us, unsigned flags);
static int fake_receive(void *state, unsigned flags, struct media_encoded *packet);
static int fake_set_quantizer(void *state, unsigned qp);
static int fake_parameter_sets(const void *state, const uint8_t **data, size_t *size);
static void fake_stats(const void *state, struct media_encoder_stats *stats);
static void fake_close(void *state);

/* The hardware back end libmedia's table names, which this host has none of. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "no-vkvideo",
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
static void test_rdp_launch_screen(void);

/* Stand-in for monotonic microsecond clock in host unit test. */
uint64_t
kl_clock_us(void)
{
	return 0U;
}

/* Stand-in for cursor visibility referenced by rdp-tab's view ops. */
void
terminal_window_set_cursor_hidden(
	struct terminal_window *window,
	int hidden)
{
	(void)window;
	(void)hidden;
}

/* Stub for kl_app_post in host unit test without full display loop. */
int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	(void)app;
	(void)code;
	(void)data;
	return 0;
}

/*
 * Runs all mikuterm RDP host tests.
 */
int
main(
	void)
{
	test_rdp_hosts_and_conf();
	test_rdp_tab_view();
	test_rdp_h264sw_decoder();
	test_rdp_colour_factors();
	test_rdp_colour_stream();
	test_rdp_colour_unmarked();
	test_rdp_launch_screen();
	printf("mikuterm-rdp-host-test: all tests passed\n");
	return 0;
}

/* Tests rdp/hosts parsing/formatting and mikuterm.conf RdpPort/RdpResize. */
static void
test_rdp_hosts_and_conf(
	void)
{
	static const char hosts_txt[] =
		"# Sample rdp/hosts\n"
		"Host workstation\n"
		"    HostName 10.0.2.2\n"
		"    Port 13389\n"
		"    User awe\n"
		"    Domain ZED\n"
		"    Width 1920\n"
		"    Height 1080\n";
	static const char conf_txt[] =
		"RdpPort 3390\n"
		"RdpResize no\n";
	struct rdp_host_list list;
	struct rdp_host_entry target;
	struct mikuterm_conf conf;
	char *formatted;
	size_t formatted_sz;

	assert(rdp_hosts_parse(hosts_txt, sizeof(hosts_txt) - 1U, 3389U, &list) == 0);
	assert(list.count == 1U);
	assert(strcmp(list.entries[0].name, "workstation") == 0);
	assert(strcmp(list.entries[0].host_name, "10.0.2.2") == 0);
	assert(list.entries[0].port == 13389U);
	assert(strcmp(list.entries[0].user, "awe") == 0);
	assert(strcmp(list.entries[0].domain, "ZED") == 0);
	assert(list.entries[0].width == 1920U);
	assert(list.entries[0].height == 1080U);
	formatted = NULL;
	formatted_sz = 0U;
	assert(rdp_hosts_format(&list, &formatted, &formatted_sz) == 0);
	assert(formatted != NULL && formatted_sz > 0U);
	assert(rdp_hosts_parse(formatted, formatted_sz, 3389U, &list) == 0);
	assert(list.count == 1U);
	assert(list.entries[0].port == 13389U);
	free(formatted);

	assert(rdp_hosts_parse_target("rdp://ZED\\alice@192.168.1.10:3391",
				      3389U, &target) == 0);
	assert(strcmp(target.domain, "ZED") == 0);
	assert(strcmp(target.user, "alice") == 0);
	assert(strcmp(target.host_name, "192.168.1.10") == 0);
	assert(target.port == 3391U);
	mikuterm_conf_defaults(&conf);
	assert(conf.rdp_port == 3389U);
	assert(conf.rdp_resize == 1);
	assert(mikuterm_conf_read(&conf, conf_txt, sizeof(conf_txt) - 1U, 0) == 0);
	assert(conf.rdp_port == 3390U);
	assert(conf.rdp_resize == 0);
}

/* Tests terminal_view_ops draw, title, input, resize, and close on rdp_tab. */
static void
test_rdp_tab_view(
	void)
{
	struct rdp_tab *tab;
	uint32_t frame[4 * 4];
	uint32_t canvas[8 * 8];
	uint32_t wide_canvas[12 * 8];
	char title[64];
	struct terminal_view_state vst;
	struct terminal_picture_event ev;
	struct rdp_tab_input in;
	uint32_t rw;
	uint32_t rh;
	size_t i;

	assert(rdp_tab_create("10.0.2.2", 4U, 4U, 1, NULL, 1U, &tab) == 0);
	assert(tab->connection.ops->view != NULL);
	tab->connection.ops->view->title(&tab->connection, title, sizeof(title));
	assert(strcmp(title, "RDP: 10.0.2.2") == 0);

	/* Before any frame arrives, draw fills the view with the initial background. */
	memset(&vst, 0, sizeof(vst));
	assert(tab->connection.ops->view->draw(&tab->connection, &vst, canvas,
					       8U, 8U) == 0);
	assert(canvas[0] == 0xFF181C20U);
	assert(canvas[7 * 8 + 7] == 0xFF181C20U);

	/* Once a 4x4 frame arrives, a 1:1 canvas fills completely and a wider one letterboxes. */
	for (i = 0U; i < 16U; i++)
		frame[i] = 0xFF112233U;
	assert(rdp_tab_put_frame(tab, frame, 4U, 4U) == 0);
	assert(tab->connection.ops->view->draw(&tab->connection, &vst, wide_canvas,
					       12U, 8U) == 0);
	assert(wide_canvas[0] == 0xFF000000U);
	assert(wide_canvas[2] == 0xFF112233U);
	assert(wide_canvas[11] == 0xFF000000U);
	assert(tab->connection.ops->view->draw(&tab->connection, &vst, canvas,
					       8U, 8U) == 0);
	assert(canvas[0] == 0xFF112233U);
	assert(canvas[7 * 8 + 7] == 0xFF112233U);

	/* Tests keyboard and mapped mouse input translation. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = TERMINAL_PICTURE_KEY;
	ev.code = 30U;
	ev.pressed = 1;
	tab->connection.ops->view->input(&tab->connection, &ev);
	assert(rdp_tab_take_input(tab, &in) == 1);
	assert(in.kind == RDP_TAB_IN_KEY && in.code == 30U && in.flags == 0U);
	memset(&ev, 0, sizeof(ev));
	ev.kind = TERMINAL_PICTURE_BUTTON;
	ev.code = 0x110U;
	ev.pressed = 1;
	ev.x = 4;
	ev.y = 2;
	tab->connection.ops->view->input(&tab->connection, &ev);
	assert(rdp_tab_take_input(tab, &in) == 1);
	assert(in.kind == RDP_TAB_IN_MOUSE && in.flags == RDP_PTR_FLAG_MOVE &&
	       in.x == 2U && in.y == 1U);
	assert(rdp_tab_take_input(tab, &in) == 1);
	assert(in.kind == RDP_TAB_IN_MOUSE &&
	       in.flags == (RDP_PTR_FLAG_BUTTON1 | RDP_PTR_FLAG_DOWN) &&
	       in.x == 2U && in.y == 1U);

	/* Out-of-bounds pointer coordinates clamp to the remote framebuffer edge. */
	ev.x = 120;
	ev.y = 240;
	tab->connection.ops->view->input(&tab->connection, &ev);
	assert(rdp_tab_take_input(tab, &in) == 1);
	assert(in.kind == RDP_TAB_IN_MOUSE && in.x == 3U && in.y == 3U);
	assert(rdp_tab_take_input(tab, &in) == 1);
	assert(in.kind == RDP_TAB_IN_MOUSE && in.x == 3U && in.y == 3U);

	/* Tests resize queueing. */
	assert(tab->connection.ops->resize(&tab->connection, 80U, 24U, 800U,
					   600U) == 0);
	assert(rdp_tab_take_resize(tab, &rw, &rh) == 1);
	assert(rw == 800U && rh == 600U);
	tab->connection.ops->close(&tab->connection);
}

/* Tests h264sw decoder ops creation, invalid input handling, and destruction. */
static void
test_rdp_h264sw_decoder(
	void)
{
	static const uint8_t sps_pps[] = {
		0x00U, 0x00U, 0x00U, 0x01U, 0x67U, 0x42U, 0xC0U, 0x1EU,
		0xD9U, 0x00U, 0xA0U, 0x47U, 0xFEU, 0x88U,
		0x00U, 0x00U, 0x00U, 0x01U, 0x68U, 0xCEU, 0x38U, 0x80U
	};
	void *ctx;
	uint32_t pixels[64 * 64];
	uint32_t dw;
	uint32_t dh;
	int rc;
	ctx = NULL;
	assert(rdp_h264sw_decoder_ops.create(&ctx) == 0);
	assert(ctx != NULL);
	dw = 0U;
	dh = 0U;
	rc = rdp_h264sw_decoder_ops.decode(ctx, sps_pps, sizeof(sps_pps),
					   pixels, 64U, 64U, &dw, &dh);
	assert(rc == 0 || rc == 11);
	rdp_h264sw_decoder_ops.destroy(ctx);
}

/* The factors of each matrix and range, and the ends of the limited range. */
static void
test_rdp_colour_factors(
	void)
{
	struct rdp_colour colour;
	uint32_t pixel;

	/* BT.709 full range. */
	rdp_colour_choose(1U, 1, &colour);
	assert(colour.luma_offset == 0 && colour.luma == 65536);
	assert(colour.red_cr == 103206 && colour.green_cb == -12276);
	assert(colour.green_cr == -30679 && colour.blue_cb == 121609);

	/* BT.709 limited range. */
	rdp_colour_choose(1U, 0, &colour);
	assert(colour.luma_offset == 16 && colour.luma == 76309);
	assert(colour.red_cr == 117489 && colour.green_cb == -13975);
	assert(colour.green_cr == -34925 && colour.blue_cb == 138438);

	/* BT.601 full range, as matrix 5 or 6. */
	rdp_colour_choose(5U, 1, &colour);
	assert(colour.luma_offset == 0 && colour.luma == 65536);
	assert(colour.red_cr == 91881 && colour.green_cb == -22553);
	assert(colour.green_cr == -46802 && colour.blue_cb == 116130);

	/* BT.601 limited range, and its black and white. */
	rdp_colour_choose(6U, 0, &colour);
	assert(colour.luma_offset == 16 && colour.luma == 76309);
	assert(colour.red_cr == 104597 && colour.green_cb == -25675);
	assert(colour.green_cr == -53279 && colour.blue_cb == 132201);
	pixel = rdp_colour_pixel(&colour, 16U, 128U, 128U);
	assert(pixel == 0xFF000000U);
	pixel = rdp_colour_pixel(&colour, 235U, 128U, 128U);
	assert(pixel == 0xFFFFFFFFU);

	/* A matrix not known here is BT.709. */
	rdp_colour_choose(2U, 1, &colour);
	assert(colour.red_cr == 103206 && colour.blue_cb == 121609);
	rdp_colour_choose(9U, 1, &colour);
	assert(colour.red_cr == 103206 && colour.blue_cb == 121609);
}

/* A picture the compositor's encoder marks and sends comes back in its colours. */
static void
test_rdp_colour_stream(
	void)
{
	static const uint32_t wanted[4] = {
		0xFFFF0000U, 0xFF00FF00U, 0xFF0000FFU, 0xFF404040U
	};
	static uint8_t drawn[64U * 64U * 4U];
	static uint32_t pixels[64U * 64U];
	struct kwl_remote_encoder remote;
	struct media_encoded packet;
	uint32_t colour;
	void *ctx;
	uint32_t dw;
	uint32_t dh;
	unsigned x;
	unsigned y;
	unsigned quadrant;
	int rc;

	/* Four flat quadrants, BGRA. */
	for (y = 0U; y < 64U; y++) {
		for (x = 0U; x < 64U; x++) {
			quadrant = y / 32U * 2U + x / 32U;
			colour = wanted[quadrant];
			drawn[(y * 64U + x) * 4U + 0U] = (uint8_t)colour;
			drawn[(y * 64U + x) * 4U + 1U] = (uint8_t)(colour >> 8);
			drawn[(y * 64U + x) * 4U + 2U] = (uint8_t)(colour >> 16);
			drawn[(y * 64U + x) * 4U + 3U] = 255U;
		}
	}

	/*
	 * Encodes it as the compositor does, the hardware back end being absent,
	 * in high quality so that compression does not stand for the colour.
	 */
	memset(&remote, 0, sizeof(remote));
	assert(kwl_remote_encoder_open(&remote, "RDP", 64U, 64U) == 0);
	kwl_remote_encoder_load(&remote, drawn, 0);
	memset(&packet, 0, sizeof(packet));
	assert(kwl_remote_encoder_encode(&remote, 1000, MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY, &packet) == 0);

	/* The software decoder reads the stream's marks and gives the colours back. */
	ctx = NULL;
	assert(rdp_h264sw_decoder_ops.create(&ctx) == 0);
	dw = 0U;
	dh = 0U;
	rc = rdp_h264sw_decoder_ops.decode(ctx, packet.data, packet.size, pixels, 64U, 64U, &dw, &dh);
	assert(rc == 0 && dw == 64U && dh == 64U);
	for (quadrant = 0U; quadrant < 4U; quadrant++) {
		x = quadrant % 2U * 32U + 16U;
		y = quadrant / 2U * 32U + 16U;
		colour = pixels[y * 64U + x];
		if (!colour_near(colour, wanted[quadrant]))
			printf("quadrant %u: 0x%08x\n", quadrant, colour);
		assert(colour_near(colour, wanted[quadrant]));
	}
	rdp_h264sw_decoder_ops.destroy(ctx);
	kwl_remote_encoder_close(&remote);
}

/* A stream that marks no colour is read as BT.601 in limited range. */
static void
test_rdp_colour_unmarked(
	void)
{
	static uint8_t luma[64U * 64U];
	static uint8_t chroma[64U * 32U];
	static uint32_t pixels[64U * 64U];
	struct media_encoder_config config;
	struct media_encoder_picture picture;
	struct media_encoder *encoder;
	struct media_encoded packet;
	void *ctx;
	uint32_t dw;
	uint32_t dh;
	unsigned x;
	int near;
	int rc;

	/* Pure red in BT.601 limited range, as NV12. */
	memset(luma, 81, sizeof(luma));
	for (x = 0U; x < sizeof(chroma); x += 2U) {
		chroma[x] = 90U;
		chroma[x + 1U] = 240U;
	}
	memset(&picture, 0, sizeof(picture));
	picture.plane[0] = luma;
	picture.plane[1] = chroma;
	picture.stride[0] = 64U;
	picture.stride[1] = 64U;

	/* An encoder whose configuration has no colour description signals none. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.profile = MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE;
	config.width = 64U;
	config.height = 64U;
	config.rate_num = 60U;
	config.rate_den = 1U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.allow = MEDIA_ENCODER_SOFTWARE;
	config.purpose = MEDIA_ENCODER_LOW_LATENCY;
	config.output = MEDIA_ENCODER_ANNEX_B;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = 10U;
	encoder = NULL;
	rc = media_encoder_create(&config, &encoder);
	assert(rc == 0);
	rc = media_encoder_send(encoder, &picture, 1000, MEDIA_ENCODE_FORCE_KEY);
	assert(rc == 0);
	memset(&packet, 0, sizeof(packet));
	rc = media_encoder_receive(encoder, 0U, &packet);
	assert(rc == 0);

	/* The decoder gives the red back. */
	ctx = NULL;
	rc = rdp_h264sw_decoder_ops.create(&ctx);
	assert(rc == 0);
	dw = 0U;
	dh = 0U;
	rc = rdp_h264sw_decoder_ops.decode(ctx, packet.data, packet.size, pixels, 64U, 64U, &dw, &dh);
	assert(rc == 0 && dw == 64U && dh == 64U);
	near = colour_near(pixels[32U * 64U + 32U], 0xFFFF0000U);
	assert(near != 0);
	rdp_h264sw_decoder_ops.destroy(ctx);
	media_encoder_close(encoder);
}

/* Reports whether each channel of pixel is within 3 of the wanted one. */
static int
colour_near(
	uint32_t pixel,
	uint32_t wanted)
{
	unsigned shift;
	int difference;

	for (shift = 0U; shift < 24U; shift += 8U) {
		difference = (int)((pixel >> shift) & 0xFFU) - (int)((wanted >> shift) & 0xFFU);
		if (difference < -3 || difference > 3)
			return 0;
	}

	/* Succeeded: the pixel is the colour. */
	return 1;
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

/* Refuses to open: this host has no hardware encoder. */
static int
fake_open(
	const struct media_encoder_config *config,
	void **state)
{
	(void)config;
	(void)state;
	return MEDIA_PROBLEM_DEVICE;
}

/* Never reached, as nothing was opened. */
static int
fake_send(
	void *state,
	const struct media_encoder_picture *picture,
	int64_t time_us,
	unsigned flags)
{
	(void)state;
	(void)picture;
	(void)time_us;
	(void)flags;
	return EIO;
}

/* Never reached, as nothing was opened. */
static int
fake_receive(
	void *state,
	unsigned flags,
	struct media_encoded *packet)
{
	(void)state;
	(void)flags;
	(void)packet;
	return EIO;
}

/* Never reached, as nothing was opened. */
static int
fake_set_quantizer(
	void *state,
	unsigned qp)
{
	(void)state;
	(void)qp;
	return EIO;
}

/* Never reached, as nothing was opened. */
static int
fake_parameter_sets(
	const void *state,
	const uint8_t **data,
	size_t *size)
{
	(void)state;
	(void)data;
	(void)size;
	return EIO;
}

/* Never reached, as nothing was opened. */
static void
fake_stats(
	const void *state,
	struct media_encoder_stats *stats)
{
	(void)state;
	(void)stats;
}

/* Never reached, as nothing was opened. */
static void
fake_close(
	void *state)
{
	(void)state;
}

/* Tests RDP Hosts launch screen when rdp/hosts is empty: Connect row is default. */
static void
test_rdp_launch_screen(
	void)
{
	struct launch_screen screen;
	struct rdp_host_entry target;
	size_t used;
	unsigned event;
	int taken;

	launch_init(&screen, "RDP Hosts:");
	assert(launch_add(&screen, "c", LAUNCH_RDP_CONNECT,
			  "Connect to host (user@host:port)...", NULL) == 0);
	assert(launch_add(&screen, "b", LAUNCH_BACK, "Back", NULL) == 0);
	assert(screen.chosen == 0U);
	assert(strcmp(screen.line, "Connect to host (user@host:port)...") == 0);

	/* Pressing Enter immediately selects LAUNCH_RDP_CONNECT, not Back. */
	event = launch_keys(&screen, (const unsigned char *)"\r", 1U, &used);
	assert(event == LAUNCH_EVENT_ENTER && used == 1U);
	taken = launch_row_taken(&screen);
	assert(taken == 0 && screen.rows[taken].kind == LAUNCH_RDP_CONNECT);

	/* Pressing 'b' + Enter selects LAUNCH_BACK. */
	event = launch_keys(&screen, (const unsigned char *)"b\r", 2U, &used);
	assert(event == LAUNCH_EVENT_ENTER && used == 2U);
	taken = launch_row_taken(&screen);
	assert(taken == 1 && screen.rows[taken].kind == LAUNCH_BACK);

	/* Direct typing of user@host:port still parses as a typed target. */
	launch_choose(&screen, 0U);
	event = launch_keys(&screen,
			    (const unsigned char *)"alice@10.0.2.2:3390\r",
			    20U, &used);
	assert(event == LAUNCH_EVENT_ENTER && used == 20U);
	assert(launch_row_taken(&screen) == -1);
	assert(rdp_hosts_parse_target(screen.line, 3389U, &target) == 0);
	assert(strcmp(target.user, "alice") == 0);
	assert(strcmp(target.host_name, "10.0.2.2") == 0);
	assert(target.port == 3390U);
}
