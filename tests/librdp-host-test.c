/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and client-server loopback tests for userland/desktop/librdp.
 */

#include "userland/desktop/librdp/cliprdr.h"
#include "userland/desktop/librdp/rdp-internal.h"
#include "userland/desktop/librdp/rdpsnd.h"

#include "librdp-codec-clear-data.h"
#include "librdp-codec-rfx-data.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * In-memory transport endpoint connecting a client and server in loopback.
 */
struct loopback_peer {
	struct rdp_buf tx;
	int connected;
	uint32_t width;
	uint32_t height;
	int tls_needed;
	int disconnected;
	uint32_t disconnect_err;
	int auth_called;
	char auth_domain[128];
	char auth_user[128];
	char auth_pass[128];
	int reject_auth;
	int hold_auth;
	struct rdp_server *srv_handle;
	uint32_t frame_count;
	uint32_t last_frame_id;
	uint16_t last_codec_id;
	uint8_t last_avc444_mode;
	size_t last_luma_len;
	size_t last_chroma_len;
	uint8_t last_luma_head[8];
	uint32_t ack_count;
	uint32_t last_ack_id;
	int resize_called;
	uint32_t resize_w;
	uint32_t resize_h;
	uint32_t key_count;
	uint16_t last_scancode;
	uint16_t last_key_flags;
	uint32_t unicode_count;
	uint16_t last_codepoint;
	uint32_t mouse_count;
	uint16_t last_mouse_flags;
	uint16_t last_mouse_x;
	uint16_t last_mouse_y;
	uint32_t sync_count;
	uint32_t last_sync_flags;
	struct rdp_client *resize_on_connect;	/* Asked for a size from on_connected. */
	struct gfx_record *gfx;	/* What the graphics callbacks saw. */
	struct snd_record *snd;	/* What the audio callbacks saw. */
};

/*
 * What the graphics callbacks of a client with on_gfx_frame received.
 */
struct gfx_record {
	uint32_t resizes;
	uint32_t frames;
	uint32_t frame_id;
	uint32_t width;
	uint32_t height;
	uint32_t *pixels;		/* the last frame's output, width by height */
	int frame_error;		/* what on_gfx_frame returns */
	struct rdp_client *client;	/* asked for the damage from on_gfx_frame */
	int damaged;			/* what rdp_client_frame_damage returned in the last frame */
	uint32_t left;			/* the rectangle it gave */
	uint32_t top;
	uint32_t right;
	uint32_t bottom;
	uint32_t avc_calls;
	uint16_t avc_surface[4];
	uint32_t avc_width[4];
	uint32_t avc_height[4];
	size_t avc_len[4];
	uint8_t avc_data[4][4];
	uint32_t releases;
	uint16_t released[8];
};

static int peer_send_bytes(void *user, const uint8_t *data, size_t len);
static void peer_on_tls(void *user);
static void peer_on_connected(void *user, uint32_t w, uint32_t h);
static void peer_on_avc_frame(void *user, uint32_t frame_id, uint16_t codec_id, const struct rdp_avc_stream *avc);
static void peer_on_frame_ack(void *user, uint32_t frame_id, uint32_t qdepth, uint32_t total);
static void peer_on_resize(void *user, uint32_t w, uint32_t h);
static void peer_on_input_key(void *user, uint16_t scancode, uint16_t flags);
static void peer_on_input_unicode(void *user, uint16_t codepoint, uint16_t flags);
static void peer_on_input_mouse(void *user, uint16_t flags, uint16_t x, uint16_t y);
static void peer_on_input_sync(void *user, uint32_t toggle_flags);
static void peer_on_auth(void *user, const char *dom, const char *usr, const char *pwd);
static void peer_on_disconnect(void *user, uint32_t err);
static void pump_loopback(struct rdp_client *c, struct loopback_peer *cp, struct rdp_server *s, struct loopback_peer *sp, int byte_by_byte);
static void test_wire_codecs(void);
static void test_loopback_session(int byte_by_byte, uint32_t channels);
static void unexpected_clip_ready(void *user);
static void test_auth_rejection(void);
static void test_frame_ack_flow(void);
static void test_refusals(void);
static void refuse_with(uint8_t neg_type, uint32_t value, uint32_t expected_code);
static void test_error_info(void);
static void test_error_info_before_connected(void);
static void test_unicode_logon(void);
static void test_unicode_info_packet(void);
static int pump_to_client_error(struct rdp_client *c, struct loopback_peer *cp, struct rdp_server *s, struct loopback_peer *sp);
static void feed_io(struct rdp_client *c, const struct rdp_buf *io);
static void feed_error_info(struct rdp_client *c, uint32_t value);
static int feed_gfx_pdu(struct rdp_client *c, const struct rdp_buf *gfx);
static void test_dimension_bounds(void);
static void test_gfx_rect_bounds(void);
static void test_server_dimension_bounds(void);
static void test_security0_exact_bytes(void);
static void test_client_description(void);
static void test_general_set(const uint8_t *set, uint16_t extra_flags);
static void test_demand_active_sets(void);
static void test_server_order_and_input(const uint8_t *order, const uint8_t *input);
static void test_core_protocol(uint32_t protocol);
static void test_resize_before_display_control(void);
static void test_license_refusals(void);
static void test_reactivation(void);
static void test_dynvc_commands(void);
static const uint8_t *next_dynvc(const struct rdp_buf *tx, size_t *at, size_t *length);
static void test_graphics_plain_client(void);
struct scripted;
struct gfx_session;
static void scripted_connect(struct scripted *x, const struct rdp_callbacks *ccb);
static void test_graphics_capabilities(void);
static void test_graphics_frames(void);
static void test_graphics_damage(void);
static void test_graphics_codecs(void);
static void test_graphics_fragments(void);
static void test_graphics_failures(void);
static void test_graphics_h264(void);
static void test_graphics_channel_reopen(void);
static void gfx_on_resize(void *user, uint32_t w, uint32_t h);
static int gfx_on_frame(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static int gfx_on_avc(void *user, uint16_t surface_id, const uint8_t *data, size_t len, uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static void gfx_on_avc_release(void *user, uint16_t surface_id);
static void gfx_create(struct gfx_session *g);
static void gfx_open(struct gfx_session *g, int with_avc);
static void gfx_close(struct gfx_session *g);
static void put_pdu(struct rdp_buf *out, uint16_t command, const struct rdp_buf *body);
static void pdu_caps_confirm(struct rdp_buf *out);
static void pdu_reset(struct rdp_buf *out, uint32_t width, uint32_t height);
static void pdu_create(struct rdp_buf *out, uint16_t id, uint16_t width, uint16_t height);
static void pdu_delete(struct rdp_buf *out, uint16_t id);
static void pdu_map(struct rdp_buf *out, uint16_t id, uint32_t x, uint32_t y);
static void pdu_start(struct rdp_buf *out, uint32_t frame_id);
static void pdu_end(struct rdp_buf *out, uint32_t frame_id);
static void pdu_fill(struct rdp_buf *out, uint16_t id, uint8_t blue, uint8_t green, uint8_t red, uint16_t width, uint16_t height);
static void pdu_bitmap(struct rdp_buf *out, uint16_t id, uint16_t codec, uint16_t width, uint16_t height, const uint8_t *data, size_t len);
static int gfx_feed_vc(struct gfx_session *g, const struct rdp_buf *dyn);
static int gfx_feed_message(struct gfx_session *g, const struct rdp_buf *message);
static int gfx_feed(struct gfx_session *g, const struct rdp_buf *pdus);
static int gfx_feed_compressed(struct gfx_session *g, const struct rdp_buf *pdus);
static void expect_ack(const struct gfx_session *g, uint32_t frame_id, uint32_t total);
static void expect_failure(const struct gfx_session *g, enum rdp_failure_kind kind, uint32_t code);
static void gfx_draw_scene(struct gfx_session *g, uint32_t frame_id, uint32_t total);
static void pdu_h264(struct rdp_buf *out, uint16_t id, uint16_t width, uint16_t height, const char *picture);
static void test_fastpath_output(void);
static void test_nla_negotiation_and_mcs(void);
static void test_no_clipboard_bytes(void);
static void pump_and_keep(struct rdp_client *c, struct loopback_peer *cp, struct rdp_server *s, struct loopback_peer *sp, struct rdp_buf *sent);
static void test_static_channel_lists(void);
struct clip_record;
static void clip_open(struct clip_record *r, struct rdp_clip *clip);
static void clip_close(struct clip_record *r);
static int clip_record_send(void *ctx, const uint8_t *msg, size_t len);
static void clip_record_ready(void *ctx);
static void clip_record_offer(void *ctx, int has_text);
static void clip_record_text(void *ctx, const char *text, size_t len);
static void clip_record_request(void *ctx);
static void clip_feed(struct rdp_clip *clip, const uint8_t *msg, size_t len);
static void clip_message(struct rdp_clip *clip, uint16_t type, uint16_t flags, const uint8_t *data, size_t len);
static void expect_sent(struct clip_record *r, size_t at, const uint8_t *msg, size_t len);
static void expect_response(struct clip_record *r, size_t at, uint16_t type, uint16_t flags);
static void test_clip_examples(void);
static void test_clip_short_names(void);
static void test_clip_receive_text(void);
static void test_clip_send_text(void);
static void test_clip_states(void);
static void test_clip_ready_again(void);
static void test_clip_long_message(void);
struct clip_client;
static void clip_client_open(struct clip_client *x, uint16_t ids, uint16_t clip_id, uint8_t join_result);
static void clip_client_close(struct clip_client *x);
static void clip_client_feed_mcs(struct clip_client *x, const struct rdp_buf *mcs);
static uint16_t clip_client_next(struct clip_client *x, uint8_t *choice);
static void clip_client_join(struct clip_client *x, uint16_t channel, uint8_t result);
static int clip_client_channel_cb(void *ctx, const uint8_t *chunk, size_t len);
static void clip_client_message(struct clip_client *x, uint16_t type, uint16_t flags, const uint8_t *data, size_t len);
static void clip_client_expect(struct clip_client *x, const uint8_t *msg, size_t len);
static void client_on_ready(void *user);
static void client_on_offer(void *user, int has_text);
static void client_on_text(void *user, const char *text, size_t len);
static void client_on_request(void *user);
static void test_clip_client(void);
static void test_clip_client_without(void);
struct clip_pair;
static void clip_pair_open(struct clip_pair *x, uint32_t server_channels, uint32_t client_channels, int offer_on_connected);
static void clip_pair_pump(struct clip_pair *x);
static void clip_pair_close(struct clip_pair *x);
static void pair_on_connected(void *user, uint32_t w, uint32_t h);
static void pair_on_server_ready(void *user);
static void pair_on_server_offer(void *user, int has_text);
static void pair_on_server_text(void *user, const char *text, size_t len);
static void pair_on_server_request(void *user);
static void pair_on_client_ready(void *user);
static void pair_on_client_offer(void *user, int has_text);
static void pair_on_client_text(void *user, const char *text, size_t len);
static void pair_on_client_request(void *user);
static void test_server_clip_both_ways(void);
static void test_server_clip_early_offer(void);
static void test_server_clip_bytes(void);
static void test_server_clip_names(void);
static void server_feed_mcs(struct rdp_server *s, const struct rdp_buf *mcs);
static void test_server_clip_join_order(void);
struct snd_record;
struct snd_offer;
static void scripted_connect_channels(struct scripted *x, const struct rdp_callbacks *ccb, uint32_t channels);
static void scripted_open(struct scripted *x);
static int snd_record_send(void *ctx, const uint8_t *msg, size_t len);
static void snd_record_format(void *ctx, uint32_t rate, uint32_t channels);
static void snd_record_data(void *ctx, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
static void snd_record_close(void *ctx);
static void snd_open(struct snd_record *r, struct rdp_snd *snd);
static void snd_feed(struct rdp_snd *snd, const uint8_t *msg, size_t len);
static void snd_build_formats(struct rdp_buf *out, uint16_t version, uint16_t count, const struct snd_offer *offers, size_t offered);
static void snd_expect_choice(const struct snd_offer *offers, size_t offered, uint16_t count, uint32_t rate, uint32_t channels);
static void snd_expect_confirm(const struct snd_record *r, size_t i, uint16_t stamp, uint8_t block);
static void test_snd_examples(void);
static void test_snd_formats(void);
static void test_snd_waves(void);
static void test_snd_states(void);
static void test_snd_client(void);
static void test_snd_info_packet(void);
static void expect_logon_flags(uint32_t channels, const uint8_t *flags);
static void client_on_audio_format(void *user, uint32_t rate, uint32_t channels);
static void client_on_audio_data(void *user, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
static void client_on_audio_close(void *user);
static void unexpected_audio_format(void *user, uint32_t rate, uint32_t channels);
static void expect_pictures(const struct rdp_client *c, enum rdp_codec_count codec, uint64_t pictures, uint64_t pixels);
static void expect_surfaces(const struct rdp_client *c, uint64_t frames, uint32_t created, uint32_t width, uint32_t height);
static void expect_channels(const struct rdp_client *c, uint32_t opened, uint32_t refused);
struct ack_ctx;
struct sec0_peer;
static void ack_open(struct ack_ctx *x);
static uint32_t ack_send(struct ack_ctx *x);
static void ack_reply(struct ack_ctx *x, uint32_t fid, uint32_t queue_depth);
static void ack_close(struct ack_ctx *x);
static void scripted_close(struct scripted *x);
static int feed_io_result(struct rdp_client *c, const uint8_t *data, size_t len);
static void feed_demand_active(struct rdp_client *c, uint32_t width, uint32_t height);
static void feed_font_map(struct rdp_client *c);
static const uint8_t *feed_dynvc(struct scripted *x, const uint8_t *data, size_t len, size_t *length);
static void expect_damage(const struct gfx_session *g, uint32_t left, uint32_t top, uint32_t right, uint32_t bottom);
static int demand_active_with_size(uint32_t width, uint32_t height, uint32_t *out_w, uint32_t *out_h);
static int sec0_send(void *u, const uint8_t *d, size_t n);
static void sec0_tls(void *u);
static void sec0_conn(void *u, uint32_t w, uint32_t h);
static void sec0_auth(void *u, const char *d, const char *us, const char *pw);
static void sec0_pump(struct rdp_client *c, struct sec0_peer *cp, struct rdp_server *s, struct sec0_peer *sp);
static uint16_t test_le16(const uint8_t *p);
static uint32_t test_le32(const uint8_t *p);
static void test_confirm_active_sets(uint32_t configured, uint32_t layout, uint32_t type, uint32_t subtype);
static void test_core_keyboard(uint32_t configured, uint32_t layout, uint32_t type, uint32_t subtype);
static int nla_lookup_cb(void *user, const char *domain, const char *user_name, uint8_t out_nt_hash[16]);

/*
 * Runs all librdp unit and loopback tests.
 */
int
main(
	void)
{
	/* Tests individual wire codecs first. */
	test_wire_codecs();

	/* Tests full client-server roundtrip in bulk and byte-by-byte modes. */
	test_loopback_session(0, 0U);
	test_loopback_session(1, 0U);

	/* A server without a clipboard takes a client that asks for one. */
	test_loopback_session(0, RDP_CHANNEL_CLIPBOARD);

	/* A server without a sound channel takes a client that asks for sound. */
	test_loopback_session(0, RDP_CHANNEL_AUDIO);
	test_loopback_session(1, RDP_CHANNEL_AUDIO);

	/* Tests server authentication rejection path. */
	test_auth_rejection();

	/* Tests frame acknowledgement counting including suspend and resume. */
	test_frame_ack_flow();

	/* Tests the reasons the client reports for a failed connection. */
	test_refusals();
	test_error_info();
	test_error_info_before_connected();

	/* Tests that names and passwords outside ASCII arrive as typed. */
	test_unicode_info_packet();
	test_unicode_logon();

	/* Tests display dimension and rectangle range validation. */
	test_dimension_bounds();
	test_gfx_rect_bounds();
	test_server_dimension_bounds();

	/* Tests byte-identical TLS-only (security=0) output and NLA negotiation/MCS checks. */
	test_security0_exact_bytes();
	test_client_description();
	test_demand_active_sets();
	test_resize_before_display_control();
	test_license_refusals();
	test_reactivation();
	test_dynvc_commands();
	test_graphics_plain_client();
	test_graphics_capabilities();
	test_graphics_frames();
	test_graphics_damage();
	test_graphics_codecs();
	test_graphics_fragments();
	test_graphics_failures();
	test_graphics_h264();
	test_graphics_channel_reopen();
	test_fastpath_output();
	test_nla_negotiation_and_mcs();

	/* Tests the static channels: none asked keeps the bytes, and the lists. */
	test_no_clipboard_bytes();
	test_static_channel_lists();

	/* Tests the clipboard's messages, texts and states. */
	test_clip_examples();
	test_clip_short_names();
	test_clip_receive_text();
	test_clip_send_text();
	test_clip_states();
	test_clip_ready_again();
	test_clip_long_message();

	/* Tests the clipboard's channel through the client, and doing without it. */
	test_clip_client();
	test_clip_client_without();

	/* Tests the server's side of the clipboard, against the library's client. */
	test_server_clip_both_ways();
	test_server_clip_early_offer();
	test_server_clip_bytes();
	test_server_clip_names();
	test_server_clip_join_order();

	/* Tests the sound's messages and states, and its channel through the client. */
	test_snd_examples();
	test_snd_formats();
	test_snd_waves();
	test_snd_states();
	test_snd_client();
	test_snd_info_packet();
	printf("librdp-host-test: all tests passed\n");

	/* Succeeded: all tests passed. */
	return 0;
}

/* Appends outgoing bytes to the loopback peer's tx buffer. */
static int
peer_send_bytes(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct loopback_peer *p;
	int err;

	/* Appends outgoing bytes into the peer's transmit buffer. */
	p = (struct loopback_peer *)user;
	err = rdp_buf_append(&p->tx, data, len);
	if (err != RDP_OK)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Records TLS requirement notification. */
static void
peer_on_tls(
	void *user)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->tls_needed = 1;
}

/* Records connection establishment. */
static void
peer_on_connected(
	void *user,
	uint32_t w,
	uint32_t h)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->connected = 1;
	p->width = w;
	p->height = h;
	if (p->resize_on_connect != NULL)
		assert(rdp_client_request_resize(p->resize_on_connect, 1001U, 600U) == RDP_OK);
}

/* Records received AVC420/AVC444 frame metadata. */
static void
peer_on_avc_frame(
	void *user,
	uint32_t frame_id,
	uint16_t codec_id,
	const struct rdp_avc_stream *avc)
{
	struct loopback_peer *p;
	size_t n;
	p = (struct loopback_peer *)user;
	p->frame_count++;
	p->last_frame_id = frame_id;
	p->last_codec_id = codec_id;
	p->last_avc444_mode = avc->avc444_mode;
	p->last_luma_len = avc->luma.data_len;
	p->last_chroma_len = avc->chroma.data_len;
	n = avc->luma.data_len;
	if (n > 8U)
		n = 8U;

	/* Keeps the start of the luma data for the test to compare. */
	if (n > 0U && avc->luma.data != NULL)
		memcpy(p->last_luma_head, avc->luma.data, n);
}

/* Records received frame acknowledgement. */
static void
peer_on_frame_ack(
	void *user,
	uint32_t frame_id,
	uint32_t qdepth,
	uint32_t total)
{
	struct loopback_peer *p;

	UNUSED_PARAMETER(qdepth);
	UNUSED_PARAMETER(total);
	p = (struct loopback_peer *)user;
	p->ack_count++;
	p->last_ack_id = frame_id;
}

/* Records desktop resize event. */
static void
peer_on_resize(
	void *user,
	uint32_t w,
	uint32_t h)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->resize_called = 1;
	p->resize_w = w;
	p->resize_h = h;
}

/* Records Fast-Path keyboard scancode event. */
static void
peer_on_input_key(
	void *user,
	uint16_t scancode,
	uint16_t flags)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->key_count++;
	p->last_scancode = scancode;
	p->last_key_flags = flags;
}

/* Records Fast-Path Unicode event. */
static void
peer_on_input_unicode(
	void *user,
	uint16_t codepoint,
	uint16_t flags)
{
	struct loopback_peer *p;

	UNUSED_PARAMETER(flags);
	p = (struct loopback_peer *)user;
	p->unicode_count++;
	p->last_codepoint = codepoint;
}

/* Records Fast-Path mouse event. */
static void
peer_on_input_mouse(
	void *user,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->mouse_count++;
	p->last_mouse_flags = flags;
	p->last_mouse_x = x;
	p->last_mouse_y = y;
}

/* Records Fast-Path sync event. */
static void
peer_on_input_sync(
	void *user,
	uint32_t toggle_flags)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->sync_count++;
	p->last_sync_flags = toggle_flags;
}

/* Records authentication request and accepts or rejects it. */
static void
peer_on_auth(
	void *user,
	const char *dom,
	const char *usr,
	const char *pwd)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->auth_called = 1;
	snprintf(p->auth_domain, sizeof(p->auth_domain), "%s", dom);
	snprintf(p->auth_user, sizeof(p->auth_user), "%s", usr);
	snprintf(p->auth_pass, sizeof(p->auth_pass), "%s", pwd);

	/* Leaves the client waiting for the answer. */
	if (p->hold_auth != 0)
		return;

	/* Answers the logon as the test asked. */
	if (p->reject_auth != 0)
		assert(rdp_server_reject_auth(p->srv_handle, 0x00000005U) == RDP_OK);
	else
		assert(rdp_server_accept_auth(p->srv_handle) == RDP_OK);
}

/* Records disconnect notification. */
static void
peer_on_disconnect(
	void *user,
	uint32_t err)
{
	struct loopback_peer *p;
	p = (struct loopback_peer *)user;
	p->disconnected = 1;
	p->disconnect_err = err;
}

/* Pumps queued bytes between client and server until both sides are idle. */
static void
pump_loopback(
	struct rdp_client *c,
	struct loopback_peer *cp,
	struct rdp_server *s,
	struct loopback_peer *sp,
	int byte_by_byte)
{
	int progress;
	struct rdp_buf tmp;
	size_t i;
	rdp_buf_init(&tmp);
	do {
		progress = 0;
		if (cp->tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, cp->tx.data, cp->tx.len) == RDP_OK);
			rdp_buf_clear(&cp->tx);
			if (byte_by_byte != 0) {
				for (i = 0U; i < tmp.len; i++)
					assert(rdp_server_feed(s, &tmp.data[i], 1U) == RDP_OK);
			} else {
				assert(rdp_server_feed(s, tmp.data, tmp.len) == RDP_OK);
			}

			/* Marks forward progress for this pump pass. */
			progress = 1;
		}

		/* Drains server-to-client bytes. */
		if (sp->tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, sp->tx.data, sp->tx.len) == RDP_OK);
			rdp_buf_clear(&sp->tx);
			if (byte_by_byte != 0) {
				for (i = 0U; i < tmp.len; i++)
					assert(rdp_client_feed(c, &tmp.data[i], 1U) == RDP_OK);
			} else {
				assert(rdp_client_feed(c, tmp.data, tmp.len) == RDP_OK);
			}

			/* Marks forward progress for this pump pass. */
			progress = 1;
		}
	} while (progress != 0);
	rdp_buf_free(&tmp);
}

/* Tests individual wire codecs for roundtrip accuracy. */
static void
test_wire_codecs(
	void)
{
	struct rdp_buf buf;
	struct rdp_packet pkt;
	struct rdp_x224_neg neg;
	const uint8_t *dt_pay;
	size_t dt_len;
	size_t consumed;
	struct rdp_mcs_connect_info mcs_ci;
	struct rdp_sec_info sec_in;
	struct rdp_client_config cfg;
	uint32_t gfx_ver;
	uint32_t gfx_flags;
	uint32_t disp_w;
	uint32_t disp_h;
	rdp_buf_init(&buf);

	/* Tests X.224 Connection Request roundtrip. */
	assert(rdp_x224_encode_cr(&buf, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_stream_next_packet(&buf, &pkt, &consumed) == RDP_OK);
	assert(pkt.is_fastpath == 0);
	assert(rdp_x224_decode(pkt.payload, pkt.payload_len, &neg,
			       &dt_pay, &dt_len) == RDP_OK);
	assert(neg.tpdu_code == 0xE0U);
	assert(neg.protocols == RDP_NEG_PROTO_SSL);

	/* Tests MCS Connect-Initial roundtrip. */
	rdp_buf_clear(&buf);
	assert(rdp_mcs_encode_connect_initial(&buf, 1920U, 1080U, RDP_VC_DRDYNVC, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	assert(rdp_mcs_decode_connect_initial(buf.data, buf.len, &mcs_ci) == RDP_OK);
	assert(mcs_ci.width == 1920U);
	assert(mcs_ci.height == 1080U);
	assert(mcs_ci.has_drdynvc == 1);

	/* Tests TS_INFO_PACKET UTF-16LE credential roundtrip. */
	rdp_buf_clear(&buf);
	memset(&cfg, 0, sizeof(cfg));
	cfg.domain = "WORKGROUP";
	cfg.user_name = "alice";
	cfg.password = "s3cr3t";
	assert(rdp_sec_encode_info_pkt(&buf, &cfg) == RDP_OK);
	assert(rdp_sec_decode_info_pkt(buf.data, buf.len, &sec_in) == RDP_OK);
	assert(strcmp(sec_in.domain, "WORKGROUP") == 0);
	assert(strcmp(sec_in.user_name, "alice") == 0);
	assert(strcmp(sec_in.password, "s3cr3t") == 0);

	/* Tests RDPEGFX capability advertise/confirm roundtrip. */
	rdp_buf_clear(&buf);
	assert(rdp_gfx_encode_caps_advertise(&buf) == RDP_OK);
	assert(rdp_gfx_decode_caps_advertise(buf.data + 8U, buf.len - 8U,
					     &gfx_ver, &gfx_flags) == RDP_OK);
	assert(gfx_ver == RDPGFX_CAPVERSION_106);

	/* Tests RDPEDISP monitor layout roundtrip. */
	rdp_buf_clear(&buf);
	assert(rdp_disp_encode_monitor_layout(&buf, 2560U, 1440U) == RDP_OK);
	assert(rdp_disp_decode_monitor_layout(buf.data, buf.len, &disp_w,
					      &disp_h) == RDP_OK);
	assert(disp_w == 2560U);
	assert(disp_h == 1440U);
	rdp_buf_free(&buf);
}

/* Tests full client-server session lifecycle, AVC420/444 frames, resize, and input. */
static void
test_loopback_session(
	int byte_by_byte,
	uint32_t channels)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	struct rdp_server_config scfg;
	uint8_t *big_luma;
	uint8_t chroma_nal[64];
	struct rdp_avc_rect rect;
	struct rdp_avc_quant quant;
	struct rdp_avc_stream avc;
	uint32_t fid;
	size_t i;
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_tls_required = peer_on_tls;
	ccb.on_connected = peer_on_connected;
	ccb.on_avc_frame = peer_on_avc_frame;
	ccb.on_resize = peer_on_resize;
	ccb.on_disconnect = peer_on_disconnect;
	ccb.on_clip_ready = unexpected_clip_ready;
	ccb.on_audio_format = unexpected_audio_format;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_tls_required = peer_on_tls;
	scb.on_connected = peer_on_connected;
	scb.on_frame_ack = peer_on_frame_ack;
	scb.on_resize = peer_on_resize;
	scb.on_input_key = peer_on_input_key;
	scb.on_input_unicode = peer_on_input_unicode;
	scb.on_input_mouse = peer_on_input_mouse;
	scb.on_input_sync = peer_on_input_sync;
	scb.on_auth_request = peer_on_auth;
	scb.on_disconnect = peer_on_disconnect;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 1280U;
	scfg.height = 720U;
	s = rdp_server_create(&scb, &sp, &scfg);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.domain = "ZED";
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.client_name = "hosttest";
	ccfg.channels = channels;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);

	/* Pumps X.224 CR/CC negotiation to TLS transition. */
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(cp.tls_needed == 1);
	assert(sp.tls_needed == 1);
	assert(rdp_client_needs_tls(c) == 1);
	assert(rdp_server_needs_tls(s) == 1);

	/* Simulates TLS handshake completion and pumps MCS/Security/DRDYNVC/GFX. */
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);

	assert(sp.auth_called == 1);
	assert(strcmp(sp.auth_domain, "ZED") == 0);
	assert(strcmp(sp.auth_user, "awe") == 0);
	assert(strcmp(sp.auth_pass, "pass123") == 0);
	assert(cp.connected == 1);
	assert(sp.connected == 1);
	assert(rdp_client_is_connected(c) == 1);
	assert(rdp_server_is_connected(s) == 1);

	/* Sends a large (>1600 B) AVC420 frame to verify VC chunking & ACK. */
	big_luma = (uint8_t *)malloc(4096U);
	assert(big_luma != NULL);
	for (i = 0U; i < 4096U; i++)
		big_luma[i] = (uint8_t)(i & 0xFFU);

	/* Sends one H.264 frame that covers the whole screen. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 1280U;
	rect.bottom = 720U;
	quant.qp = 24U;
	quant.quality = 90U;
	memset(&avc, 0, sizeof(avc));
	avc.luma.rect_count = 1U;
	avc.luma.rects = &rect;
	avc.luma.quants = &quant;
	avc.luma.data = big_luma;
	avc.luma.data_len = 4096U;

	assert(rdp_server_send_avc_frame(s, RDP_GFX_CODEC_AVC420, &avc,
					 100U, &fid) == RDP_OK);
	assert(rdp_server_unacked_frames(s) == 1U);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);

	assert(cp.frame_count == 1U);
	assert(cp.last_frame_id == fid);
	assert(cp.last_codec_id == RDP_GFX_CODEC_AVC420);
	assert(cp.last_luma_len == 4096U);
	assert(cp.last_luma_head[0] == 0U && cp.last_luma_head[7] == 7U);

	assert(rdp_client_send_frame_ack(c, fid, 0U) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(sp.ack_count == 1U);
	assert(sp.last_ack_id == fid);
	assert(rdp_server_unacked_frames(s) == 0U);

	/* Sends an AVC444 (luma + chroma) frame and verifies both layers. */
	memset(chroma_nal, 0x5AU, sizeof(chroma_nal));
	avc.avc444_mode = RDP_AVC444_MODE_LUMA_CHROMA;
	avc.chroma.rect_count = 1U;
	avc.chroma.rects = &rect;
	avc.chroma.quants = &quant;
	avc.chroma.data = chroma_nal;
	avc.chroma.data_len = sizeof(chroma_nal);
	assert(rdp_server_send_avc_frame(s, RDP_GFX_CODEC_AVC444, &avc,
					 116U, &fid) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(cp.frame_count == 2U);
	assert(cp.last_codec_id == RDP_GFX_CODEC_AVC444);
	assert(cp.last_avc444_mode == RDP_AVC444_MODE_LUMA_CHROMA);
	assert(cp.last_luma_len == 4096U);
	assert(cp.last_chroma_len == sizeof(chroma_nal));

	/* Tests client resize request -> server resize -> client notification. */
	assert(rdp_client_request_resize(c, 1920U, 1080U) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(sp.resize_called == 1);
	assert(sp.resize_w == 1920U && sp.resize_h == 1080U);

	assert(rdp_server_resize(s, 1920U, 1080U) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(cp.resize_called == 1);
	assert(cp.resize_w == 1920U && cp.resize_h == 1080U);

	/* A width is made even, a side at least 200, and the same size is not sent again. */
	sp.resize_called = 0;
	assert(rdp_client_request_resize(c, 1281U, 150U) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(sp.resize_called == 1);
	assert(sp.resize_w == 1280U && sp.resize_h == 200U);
	sp.resize_called = 0;
	assert(rdp_client_request_resize(c, 1280U, 200U) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);
	assert(sp.resize_called == 0);

	/* Tests Fast-Path keyboard, Unicode, mouse, and sync input PDUs. */
	assert(rdp_client_send_key(c, 0x1EU, RDP_KBD_FLAG_EXTENDED) == RDP_OK);
	assert(rdp_client_send_unicode(c, 0x3042U, 0U) == RDP_OK);
	assert(rdp_client_send_mouse(c, RDP_PTR_FLAG_MOVE | RDP_PTR_FLAG_BUTTON1 |
				     RDP_PTR_FLAG_DOWN, 640U, 360U) == RDP_OK);
	assert(rdp_client_send_sync(c, RDP_SYNC_CAPS_LOCK | RDP_SYNC_NUM_LOCK) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, byte_by_byte);

	assert(sp.key_count == 1U && sp.last_scancode == 0x1EU);
	assert((sp.last_key_flags & RDP_KBD_FLAG_EXTENDED) != 0U);
	assert(sp.unicode_count == 1U && sp.last_codepoint == 0x3042U);
	assert(sp.mouse_count == 1U && sp.last_mouse_x == 640U &&
	       sp.last_mouse_y == 360U);
	assert(sp.sync_count == 1U &&
	       sp.last_sync_flags == (RDP_SYNC_CAPS_LOCK | RDP_SYNC_NUM_LOCK));
	free(big_luma);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
}

/* Tests server auth rejection propagating SetErrorInfoPDU to client. */
static void
test_auth_rejection(
	void)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	sp.reject_auth = 1;
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_disconnect = peer_on_disconnect;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	scb.on_disconnect = peer_on_disconnect;
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.user_name = "baduser";
	ccfg.password = "wrong";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);

	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);

	assert(sp.disconnected == 1);
	assert(cp.disconnected == 1);
	assert(cp.disconnect_err == 0x00000005U);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
}

/*
 * A size asked when the desktop appears, before the server opened Display
 * Control, reaches the server once it has sent its capabilities.
 */
static void
test_resize_before_display_control(void)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;
	struct rdp_client *c;
	struct rdp_server *s;

	/* Starts both ends from nothing. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_tls_required = peer_on_tls;
	ccb.on_connected = peer_on_connected;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_tls_required = peer_on_tls;
	scb.on_auth_request = peer_on_auth;
	scb.on_resize = peer_on_resize;
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	cp.resize_on_connect = c;
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(cp.connected == 1);
	assert(sp.resize_called == 1);
	assert(sp.resize_w == 1000U && sp.resize_h == 600U);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
}

/* Holds one loopback client/server pair for the frame ack tests. */
struct ack_ctx {
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_client *c;
	struct rdp_server *s;
	uint8_t luma[64];
	struct rdp_avc_rect rect;
	struct rdp_avc_quant quant;
	struct rdp_avc_stream avc;
};

/* Connects a loopback pair until the server's graphics channel is ready. */
static void
ack_open(
	struct ack_ctx *x)
{
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;
	struct rdp_server_config scfg;

	/* Starts from nothing. */
	memset(x, 0, sizeof(*x));
	rdp_buf_init(&x->cp.tx);
	rdp_buf_init(&x->sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_tls_required = peer_on_tls;
	ccb.on_connected = peer_on_connected;
	ccb.on_avc_frame = peer_on_avc_frame;
	ccb.on_disconnect = peer_on_disconnect;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_tls_required = peer_on_tls;
	scb.on_connected = peer_on_connected;
	scb.on_frame_ack = peer_on_frame_ack;
	scb.on_auth_request = peer_on_auth;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 1280U;
	scfg.height = 720U;
	x->s = rdp_server_create(&scb, &x->sp, &scfg);
	assert(x->s != NULL);
	x->sp.srv_handle = x->s;
	x->c = rdp_client_create(&ccb, &x->cp);
	assert(x->c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.domain = "ZED";
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.client_name = "ackflow";
	assert(rdp_client_connect(x->c, &ccfg) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
	assert(rdp_server_tls_established(x->s) == RDP_OK);
	assert(rdp_client_tls_established(x->c) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
	assert(rdp_server_is_gfx_ready(x->s) == 1);
	memset(x->luma, 0x11, sizeof(x->luma));
	x->rect.right = 1280U;
	x->rect.bottom = 720U;
	x->quant.qp = 24U;
	x->quant.quality = 90U;
	x->avc.luma.rect_count = 1U;
	x->avc.luma.rects = &x->rect;
	x->avc.luma.quants = &x->quant;
	x->avc.luma.data = x->luma;
	x->avc.luma.data_len = sizeof(x->luma);
}

/* Sends one AVC420 frame to the client and returns its frame id. */
static uint32_t
ack_send(
	struct ack_ctx *x)
{
	uint32_t fid = 0U;

	assert(rdp_server_send_avc_frame(x->s, RDP_GFX_CODEC_AVC420, &x->avc,
					 0U, &fid) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
	return fid;
}

/* Sends a frame acknowledgement from the client to the server. */
static void
ack_reply(
	struct ack_ctx *x,
	uint32_t fid,
	uint32_t queue_depth)
{
	assert(rdp_client_send_frame_ack(x->c, fid, queue_depth) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
}

/* Releases a loopback pair made by ack_open. */
static void
ack_close(
	struct ack_ctx *x)
{
	rdp_client_destroy(x->c);
	rdp_server_destroy(x->s);
	rdp_buf_free(&x->cp.tx);
	rdp_buf_free(&x->sp.tx);
}

/*
 * Tests the server's unacknowledged frame count with suspend, resume,
 * cumulative, duplicate, out-of-order and unknown frame acknowledgements.
 */
static void
test_frame_ack_flow(void)
{
	struct ack_ctx x;
	uint32_t f[8];
	int k;

	/* Tests a client that suspends acks after its first frame. */
	ack_open(&x);
	f[0] = ack_send(&x);
	ack_reply(&x, f[0], 0xFFFFFFFFU);
	for (k = 0; k < 100; k++) {
		assert(rdp_server_unacked_frames(x.s) < 6U);
		(void)ack_send(&x);
	}

	/* Every frame reached the client and every ack came back. */
	assert(x.cp.frame_count == 101U);
	assert(rdp_server_unacked_frames(x.s) == 0U);

	/* Tests that a newer normal ack resumes counting. */
	f[1] = ack_send(&x);
	f[7] = ack_send(&x);
	ack_reply(&x, f[1], 0U);
	assert(rdp_server_unacked_frames(x.s) == 1U);
	ack_reply(&x, f[7], 0U);
	assert(rdp_server_unacked_frames(x.s) == 0U);
	f[2] = ack_send(&x);
	f[3] = ack_send(&x);
	f[4] = ack_send(&x);
	assert(rdp_server_unacked_frames(x.s) == 3U);
	ack_reply(&x, f[4], 0U);
	assert(rdp_server_unacked_frames(x.s) == 0U);

	/* Tests that a stale normal ack does not end a suspension. */
	f[5] = ack_send(&x);
	f[6] = ack_send(&x);
	ack_reply(&x, f[6], 0xFFFFFFFFU);
	ack_reply(&x, f[5], 0U);
	for (k = 0; k < 10; k++)
		(void)ack_send(&x);

	/* The later acks leave nothing waiting. */
	assert(rdp_server_unacked_frames(x.s) == 0U);
	ack_close(&x);

	/* Tests cumulative, skipped, duplicate and out-of-order acks. */
	ack_open(&x);
	for (k = 0; k < 6; k++)
		f[k] = ack_send(&x);

	/* One ack for the newest frame covers all six. */
	assert(rdp_server_unacked_frames(x.s) == 6U);
	ack_reply(&x, f[5], 0U);
	assert(rdp_server_unacked_frames(x.s) == 0U);
	ack_reply(&x, f[2], 0U);
	ack_reply(&x, f[5], 0U);
	assert(rdp_server_unacked_frames(x.s) == 0U);
	f[6] = ack_send(&x);
	assert(rdp_server_unacked_frames(x.s) == 1U);

	/* Tests that an ack for an unsent frame id does not underflow. */
	ack_reply(&x, f[6] + 1000U, 0U);
	assert(rdp_server_unacked_frames(x.s) == 0U);
	(void)ack_send(&x);
	assert(rdp_server_unacked_frames(x.s) == 1U);
	ack_close(&x);
}

/*
 * Answers a connection request with one X.224 Connection Confirm and checks
 * what the client reports: neg_type 0 stands for no negotiation data.
 */
static void
refuse_with(
	uint8_t neg_type,
	uint32_t value,
	uint32_t expected_code)
{
	struct loopback_peer cp;
	struct rdp_callbacks ccb;
	struct rdp_client *c;
	struct rdp_client_config ccfg;
	uint8_t packet[19];
	size_t length;
	uint32_t code;

	/* Makes a client that keeps what it sends. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	assert(rdp_client_refusal(c, &code) == 0);

	/* TPKT, the X.224 confirm and, when asked, RDP_NEG_RSP or _FAILURE. */
	length = neg_type == 0U ? 11U : 19U;
	memset(packet, 0, sizeof(packet));
	packet[0] = 3U;
	packet[3] = (uint8_t)length;
	packet[4] = (uint8_t)(length - 5U);
	packet[5] = 0xD0U;
	if (neg_type != 0U) {
		packet[11] = neg_type;
		packet[13] = 8U;
		packet[15] = (uint8_t)value;
	}

	assert(rdp_client_feed(c, packet, length) == RDP_ERR_UNSUPPORTED);
	code = 0xFFFFFFFFU;
	assert(rdp_client_refusal(c, &code) == 1);
	assert(code == expected_code);
	assert(rdp_client_credentials_sent(c) == 0);

	/* Releases the client. */
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);
}

/* Tests every kind of refusal of the connection request. */
static void
test_refusals(void)
{
	/* The failure codes of MS-RDPBCGR 2.2.1.2.2 that the client names. */
	refuse_with(0x03U, 1U, 1U);
	refuse_with(0x03U, 2U, 2U);
	refuse_with(0x03U, 3U, 3U);
	refuse_with(0x03U, 5U, 5U);

	/* Plain RDP security chosen, and no negotiation data at all. */
	refuse_with(0x02U, 0U, 0U);
	refuse_with(0U, 0U, 0U);
}

/* Hands the client one PDU on the I/O channel. */
static void
feed_io(
	struct rdp_client *c,
	const struct rdp_buf *io)
{
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

	/* Wraps the message as the server sends it on the I/O channel. */
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_USER_BASE, RDP_MCS_IO_CHANNEL,
					    io->data, io->len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	assert(rdp_client_feed(c, tpkt.data, tpkt.len) == RDP_OK);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
}

/* Hands the client a Set Error Info PDU. */
static void
feed_error_info(
	struct rdp_client *c,
	uint32_t value)
{
	struct rdp_buf io;

	/* Builds the Set Error Info and feeds it. */
	rdp_buf_init(&io);
	assert(rdp_sec_encode_share_data_error_info(&io, 0x000103eaU, RDP_MCS_IO_CHANNEL,
						    value) == RDP_OK);
	feed_io(c, &io);
	rdp_buf_free(&io);
}

/* A client that sent its logon to a server that holds the answer. */
struct scripted {
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_client *c;
	struct rdp_server *s;
};

/* Connects a scripted client up to the licensing stage. */
static void
scripted_open(
	struct scripted *x)
{
	struct rdp_callbacks ccb;

	/* Keeps what the client sends. */
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_connected = peer_on_connected;
	ccb.on_resize = peer_on_resize;
	ccb.on_disconnect = peer_on_disconnect;
	scripted_connect(x, &ccb);
}

/* The same, for a client with the given callbacks. */
static void
scripted_connect(
	struct scripted *x,
	const struct rdp_callbacks *ccb)
{
	scripted_connect_channels(x, ccb, 0U);
}

/* The same, for a client that asks for the given channels. */
static void
scripted_connect_channels(
	struct scripted *x,
	const struct rdp_callbacks *ccb,
	uint32_t channels)
{
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;

	/* Starts a session whose logon the test holds back. */
	memset(x, 0, sizeof(*x));
	x->sp.hold_auth = 1;
	rdp_buf_init(&x->cp.tx);
	rdp_buf_init(&x->sp.tx);
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	x->s = rdp_server_create(&scb, &x->sp, NULL);
	assert(x->s != NULL);
	x->sp.srv_handle = x->s;
	x->c = rdp_client_create(ccb, &x->cp);
	assert(x->c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.channels = channels;
	assert(rdp_client_connect(x->c, &ccfg) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
	assert(rdp_server_tls_established(x->s) == RDP_OK);
	assert(rdp_client_tls_established(x->c) == RDP_OK);
	pump_loopback(x->c, &x->cp, x->s, &x->sp, 0);
	assert(rdp_client_credentials_sent(x->c) == 1);
	rdp_buf_clear(&x->cp.tx);
}

/* Releases a scripted client. */
static void
scripted_close(
	struct scripted *x)
{
	rdp_client_destroy(x->c);
	rdp_server_destroy(x->s);
	rdp_buf_free(&x->cp.tx);
	rdp_buf_free(&x->sp.tx);
}

/* Hands the client bytes of the I/O channel and returns what the feed said. */
static int
feed_io_result(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* Wraps the message as the server sends it. */
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_USER_BASE, RDP_MCS_IO_CHANNEL,
					    data, len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	error = rdp_client_feed(c, tpkt.data, tpkt.len);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	return error;
}

/* Hands a scripted client a Demand Active of a size. */
static void
feed_demand_active(
	struct rdp_client *c,
	uint32_t width,
	uint32_t height)
{
	struct rdp_buf io;

	/* Builds the Demand Active and feeds it. */
	rdp_buf_init(&io);
	assert(rdp_sec_encode_demand_active(&io, 0x000103EAU, width, height, RDP_MCS_IO_CHANNEL) == RDP_OK);
	feed_io(c, &io);
	rdp_buf_free(&io);
}

/* Hands a scripted client a Font Map. */
static void
feed_font_map(
	struct rdp_client *c)
{
	struct rdp_buf io;

	/* Builds the Font Map and feeds it. */
	rdp_buf_init(&io);
	assert(rdp_sec_encode_share_data_fontmap(&io, 0x000103EAU, RDP_MCS_IO_CHANNEL) == RDP_OK);
	feed_io(c, &io);
	rdp_buf_free(&io);
}

/* The license PDUs that end the connection, and their reported codes. */
static void
test_license_refusals(void)
{
	/* An alert of ERR_NO_LICENSE (2), and a license request (0x01). */
	static const uint8_t no_license[] = {
		0x80, 0, 0, 0, 0xFF, 3, 16, 0, 2, 0, 0, 0, 2, 0, 0, 0, 4, 0, 0, 0
	};
	static const uint8_t request[] = { 0x80, 0, 0, 0, 0x01, 3, 8, 0, 0, 0, 0, 0 };
	struct rdp_failure failure;
	struct scripted x;

	/* The alert ends the connection, and its code is reported. */
	scripted_open(&x);
	assert(feed_io_result(x.c, no_license, sizeof(no_license)) == RDP_ERR_UNSUPPORTED);
	rdp_client_failure(x.c, &failure);
	assert(failure.kind == RDP_FAIL_LICENSE && failure.code == 2U);
	scripted_close(&x);

	/* So does the license request, reported as such. */
	scripted_open(&x);
	assert(feed_io_result(x.c, request, sizeof(request)) == RDP_ERR_UNSUPPORTED);
	rdp_client_failure(x.c, &failure);
	assert(failure.kind == RDP_FAIL_LICENSE && failure.code == 0x10001U);
	scripted_close(&x);
}

/*
 * A server without licensing, then a deactivation and a reactivation with a
 * new size, then PDUs that are ignored and a redirection that ends.
 */
static void
test_reactivation(void)
{
	/* Deactivate All; a data PDU of an unknown type; a broken one; a compressed Set Error Info; a redirection. */
	static const uint8_t deactivate[] = { 13, 0, 0x16, 0, 0xEA, 3, 0xEA, 3, 1, 0, 1, 0, 0 };
	static const uint8_t unknown[] = {
		18, 0, 0x17, 0, 0xEA, 3, 0xEA, 3, 1, 0, 0, 1, 4, 0, 0x7E, 0, 0, 0
	};
	static const uint8_t broken[] = { 99, 0, 0x17, 0, 0xEA, 3 };
	static const uint8_t compressed[] = {
		22, 0, 0x17, 0, 0xEA, 3, 0xEA, 3, 1, 0, 0, 1, 4, 0, 0x2F, 0x21, 0, 0, 5, 0, 0, 0
	};
	static const uint8_t redirect[] = { 8, 0, 0x1A, 0, 0xEA, 3, 0, 0 };
	struct rdp_failure failure;
	struct scripted x;
	size_t sent;

	/* Activates the session once. */
	scripted_open(&x);
	feed_demand_active(x.c, 1280U, 720U);
	assert(x.cp.tx.len > 0U);
	feed_font_map(x.c);
	assert(x.cp.connected == 1);
	assert(rdp_client_is_connected(x.c) == 1 && rdp_client_is_ready(x.c) == 1);

	assert(feed_io_result(x.c, deactivate, sizeof(deactivate)) == RDP_OK);
	assert(rdp_client_is_connected(x.c) == 1 && rdp_client_is_ready(x.c) == 0);
	sent = x.cp.tx.len;
	assert(rdp_client_send_key(x.c, 0x1EU, 0U) == RDP_ERR_STATE);
	assert(rdp_client_request_resize(x.c, 1600U, 900U) == RDP_OK);
	assert(x.cp.tx.len == sent);

	/* A second Demand Active with a new size resizes it. */
	x.cp.connected = 0;
	feed_demand_active(x.c, 1600U, 900U);
	assert(rdp_client_is_ready(x.c) == 0);
	assert(x.cp.resize_called == 0);
	feed_font_map(x.c);
	assert(rdp_client_is_ready(x.c) == 1);
	assert(x.cp.connected == 0);
	assert(x.cp.resize_called == 1);
	assert(x.cp.resize_w == 1600U && x.cp.resize_h == 900U);

	assert(feed_io_result(x.c, unknown, sizeof(unknown)) == RDP_OK);
	assert(feed_io_result(x.c, broken, sizeof(broken)) == RDP_OK);
	assert(feed_io_result(x.c, compressed, sizeof(compressed)) == RDP_OK);
	assert(x.cp.disconnected == 0);
	assert(rdp_client_is_ready(x.c) == 1);

	assert(feed_io_result(x.c, redirect, sizeof(redirect)) == RDP_ERR_UNSUPPORTED);
	rdp_client_failure(x.c, &failure);
	assert(failure.kind == RDP_FAIL_PROTOCOL && failure.code == 0xAU);
	assert(rdp_client_is_connected(x.c) == 0);
	scripted_close(&x);
}

/* Hands the client a DRDYNVC PDU and returns its answer, *length 0 for none. */
static const uint8_t *
feed_dynvc(
	struct scripted *x,
	const uint8_t *data,
	size_t len,
	size_t *length)
{
	struct rdp_buf vc;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

	/* Puts the data in one chunk of the channel. */
	rdp_buf_init(&vc);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_buf_append_u32_le(&vc, (uint32_t)len) == RDP_OK);
	assert(rdp_buf_append_u32_le(&vc, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
	assert(rdp_buf_append(&vc, data, len) == RDP_OK);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_USER_BASE, RDP_MCS_DRDYNVC_CHANNEL,
					    vc.data, vc.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	rdp_buf_clear(&x->cp.tx);
	assert(rdp_client_feed(x->c, tpkt.data, tpkt.len) == RDP_OK);
	rdp_buf_free(&vc);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);

	/* TPKT, X.224 DT, SendDataRequest with a one-byte length, the VC header. */
	*length = 0U;
	if (x->cp.tx.len == 0U)
		return NULL;

	/* The data follows the headers, whose length is in one byte. */
	assert(x->cp.tx.len >= 22U && x->cp.tx.data[13] < 0x80U);
	*length = x->cp.tx.len - 22U;
	return x->cp.tx.data + 22U;
}

/* The dynamic channel commands a Windows server sends. */
static void
test_dynvc_commands(void)
{
	static const uint8_t caps_one[] = { 0x50, 0, 1, 0 };
	static const uint8_t caps_two[] = { 0x50, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const uint8_t caps_three[] = { 0x50, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const uint8_t create_abc[] = { 0x10, 7, 'a', 'b', 'c', 0 };
	static const uint8_t refused[] = { 0x10, 7, 0x05, 0x40, 0x00, 0x80 };
	static const uint8_t create_disp[] = "\x10\x02" RDP_DYNVC_NAME_DISP;
	static const uint8_t accepted[] = { 0x10, 2, 0, 0, 0, 0 };
	static const uint8_t close_disp[] = { 0x40, 2 };
	static const uint8_t close_other[] = { 0x40, 9 };
	static const uint8_t compressed[] = { 0x70, 2, 0xAA };
	static const uint8_t soft_sync[] = { 0x80, 0, 4, 0, 0, 0 };
	const uint8_t *answer;
	struct scripted x;
	size_t length;

	/* Brings the session up. */
	scripted_open(&x);
	feed_demand_active(x.c, 1280U, 720U);
	feed_font_map(x.c);

	/* The capabilities answer is four bytes, of the server's version up to 2. */
	answer = feed_dynvc(&x, caps_one, sizeof(caps_one), &length);
	assert(length == 4U && memcmp(answer, "\x50\x00\x01\x00", 4U) == 0);
	answer = feed_dynvc(&x, caps_two, sizeof(caps_two), &length);
	assert(length == 4U && memcmp(answer, "\x50\x00\x02\x00", 4U) == 0);
	answer = feed_dynvc(&x, caps_three, sizeof(caps_three), &length);
	assert(length == 4U && memcmp(answer, "\x50\x00\x02\x00", 4U) == 0);

	/* A name of three characters is a request like any other, turned down. */
	answer = feed_dynvc(&x, create_abc, sizeof(create_abc), &length);
	assert(length == sizeof(refused) && memcmp(answer, refused, sizeof(refused)) == 0);

	/* Accepts the channel it knows. */
	answer = feed_dynvc(&x, create_disp, sizeof(create_disp), &length);
	assert(length == sizeof(accepted) && memcmp(answer, accepted, sizeof(accepted)) == 0);
	expect_channels(x.c, 1U, 1U);

	/* Leaves compressed data and a soft sync unanswered. */
	(void)feed_dynvc(&x, compressed, sizeof(compressed), &length);
	assert(length == 0U);
	(void)feed_dynvc(&x, soft_sync, sizeof(soft_sync), &length);
	assert(length == 0U);
	(void)feed_dynvc(&x, close_other, sizeof(close_other), &length);
	assert(length == 0U);
	answer = feed_dynvc(&x, close_disp, sizeof(close_disp), &length);
	assert(length == sizeof(close_disp) && memcmp(answer, close_disp, sizeof(close_disp)) == 0);
	(void)feed_dynvc(&x, close_disp, sizeof(close_disp), &length);
	assert(length == 0U);
	scripted_close(&x);
}

/*
 * Takes the next DRDYNVC PDU the client sent from offset *at of its bytes, or
 * returns NULL at their end.
 */
static const uint8_t *
next_dynvc(
	const struct rdp_buf *tx,
	size_t *at,
	size_t *length)
{
	const uint8_t *packet;
	size_t total;
	size_t head;

	/* Stops at the end of the bytes. */
	*length = 0U;
	if (*at >= tx->len)
		return NULL;

	/* Takes the TPKT packet and its length. */
	packet = tx->data + *at;
	assert(tx->len - *at >= 22U);
	total = ((size_t)packet[2] << 8) | (size_t)packet[3];
	assert(total >= 22U && total <= tx->len - *at);

	/* The SendDataRequest length takes one byte below 128 and two above. */
	head = 22U;
	if ((packet[13] & 0x80U) != 0U)
		head = 23U;

	/* Moves past the packet and hands back the DRDYNVC PDU inside it. */
	*at += total;
	*length = total - head;
	return packet + head;
}

/*
 * A client that does not take the graphics pipeline answers the graphics
 * channel as before: the acceptance, then the capabilities of the old path.
 */
static void
test_graphics_plain_client(void)
{
	static const uint8_t create_gfx[] = "\x10\x09" RDP_DYNVC_NAME_GFX;
	struct rdp_buf response;
	struct rdp_buf advertise;
	struct rdp_buf data;
	struct scripted x;
	const uint8_t *answer;
	size_t at;
	size_t length;

	/* Brings the graphics channel up. */
	scripted_open(&x);
	feed_demand_active(x.c, 1280U, 720U);
	feed_font_map(x.c);
	(void)feed_dynvc(&x, create_gfx, sizeof(create_gfx), &length);

	/* Builds what the server sends and what the client must answer. */
	rdp_buf_init(&response);
	rdp_buf_init(&advertise);
	rdp_buf_init(&data);
	assert(rdp_dynvc_encode_create_rsp(&response, 9U, 0U) == RDP_OK);
	assert(rdp_gfx_encode_caps_advertise(&advertise) == RDP_OK);
	assert(rdp_dynvc_encode_data(&data, 9U, advertise.data, advertise.len) == RDP_OK);

	/* Compares the first answer with the expected one. */
	at = 0U;
	answer = next_dynvc(&x.cp.tx, &at, &length);
	assert(answer != NULL && length == response.len);
	assert(memcmp(answer, response.data, response.len) == 0);
	answer = next_dynvc(&x.cp.tx, &at, &length);
	assert(answer != NULL && length == data.len);
	assert(memcmp(answer, data.data, data.len) == 0);
	assert(next_dynvc(&x.cp.tx, &at, &length) == NULL);
	assert(rdp_client_has_graphics(x.c) == 0);
	expect_channels(x.c, 1U, 0U);
	expect_surfaces(x.c, 0U, 0U, 0U, 0U);
	expect_pictures(x.c, RDP_COUNT_AVC420, 0U, 0U);

	/* Releases the buffers and the session. */
	rdp_buf_free(&response);
	rdp_buf_free(&advertise);
	rdp_buf_free(&data);
	scripted_close(&x);
}

/* A client that takes the graphics pipeline, with its records. */
struct gfx_session {
	struct scripted x;
	struct gfx_record record;
};

/* Counts a resize the pipeline reported and keeps the size. */
static void
gfx_on_resize(
	void *user,
	uint32_t w,
	uint32_t h)
{
	struct loopback_peer *p;

	/* Keeps the new size. */
	p = (struct loopback_peer *)user;
	p->gfx->resizes++;
	p->resize_w = w;
	p->resize_h = h;
}

/* Keeps a copy of the output of a finished frame. */
static int
gfx_on_frame(
	void *user,
	uint32_t frame_id,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct gfx_record *record;
	uint32_t y;

	/* Keeps where the frame changed the picture. */
	record = ((struct loopback_peer *)user)->gfx;
	record->frames++;
	record->frame_id = frame_id;
	record->damaged = rdp_client_frame_damage(record->client, &record->left, &record->top,
						  &record->right, &record->bottom);
	record->width = width;
	record->height = height;
	record->pixels = (uint32_t *)realloc(record->pixels,
					     (size_t)width * height * sizeof(uint32_t));
	assert(record->pixels != NULL);
	for (y = 0U; y < height; y++) {
		memcpy(record->pixels + (size_t)y * width, pixels + (size_t)y * stride,
		       width * sizeof(uint32_t));
	}

	/* Tells the client what the test asked for. */
	return record->frame_error;
}

/* Keeps what an H.264 picture's request carried. */
static int
gfx_on_avc(
	void *user,
	uint16_t surface_id,
	const uint8_t *data,
	size_t len,
	uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct gfx_record *record;
	uint32_t n;

	UNUSED_PARAMETER(pixels);
	assert(stride == width);
	record = ((struct loopback_peer *)user)->gfx;
	n = record->avc_calls;
	assert(n < 4U);
	record->avc_surface[n] = surface_id;
	record->avc_width[n] = width;
	record->avc_height[n] = height;
	record->avc_len[n] = len;
	assert(len >= 4U);
	memcpy(record->avc_data[n], data, 4U);
	record->avc_calls++;
	return RDP_OK;
}

/* Keeps which surface's decoder was released. */
static void
gfx_on_avc_release(
	void *user,
	uint16_t surface_id)
{
	struct gfx_record *record;

	/* Keeps which surface was released. */
	record = ((struct loopback_peer *)user)->gfx;
	assert(record->releases < 8U);
	record->released[record->releases] = surface_id;
	record->releases++;
}

/* Opens the graphics channel 9, and leaves the client's answers in x->cp.tx. */
static void
gfx_create(
	struct gfx_session *g)
{
	static const uint8_t create_gfx[] = "\x10\x09" RDP_DYNVC_NAME_GFX;
	size_t length;

	/* Opens the graphics channel; the answer is not looked at. */
	(void)feed_dynvc(&g->x, create_gfx, sizeof(create_gfx), &length);
}

/* Connects a client that takes the graphics pipeline, with or without H.264. */
static void
gfx_open(
	struct gfx_session *g,
	int with_avc)
{
	struct rdp_callbacks ccb;

	/* Starts from nothing and connects. */
	memset(g, 0, sizeof(*g));
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_connected = peer_on_connected;
	ccb.on_resize = gfx_on_resize;
	ccb.on_disconnect = peer_on_disconnect;
	ccb.on_avc_frame = peer_on_avc_frame;
	ccb.on_gfx_frame = gfx_on_frame;
	ccb.on_gfx_avc_release = gfx_on_avc_release;
	if (with_avc != 0)
		ccb.on_gfx_avc = gfx_on_avc;

	/* Connects with the graphics pipeline, up to the active session. */
	scripted_connect(&g->x, &ccb);
	g->x.cp.gfx = &g->record;
	g->record.client = g->x.c;
	feed_demand_active(g->x.c, 1280U, 720U);
	feed_font_map(g->x.c);
	gfx_create(g);
}

/* Releases a graphics session and its records. */
static void
gfx_close(
	struct gfx_session *g)
{
	scripted_close(&g->x);
	free(g->record.pixels);
}

/* Appends one graphics PDU: its header and its body. */
static void
put_pdu(
	struct rdp_buf *out,
	uint16_t command,
	const struct rdp_buf *body)
{
	assert(rdp_buf_append_u16_le(out, command) == RDP_OK);
	assert(rdp_buf_append_u16_le(out, 0U) == RDP_OK);
	assert(rdp_buf_append_u32_le(out, (uint32_t)(8U + body->len)) == RDP_OK);
	if (body->len > 0U)
		assert(rdp_buf_append(out, body->data, body->len) == RDP_OK);
}

/* A CAPS_CONFIRM of version 8.1. */
static void
pdu_caps_confirm(
	struct rdp_buf *out)
{
	struct rdp_buf body;

	/* Builds the confirmation of version 8.1. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u32_le(&body, 0x00080105U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, 4U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, 0U) == RDP_OK);
	put_pdu(out, 0x0013U, &body);
	rdp_buf_free(&body);
}

/* A RESET_GRAPHICS to the size, with no monitor definitions. */
static void
pdu_reset(
	struct rdp_buf *out,
	uint32_t width,
	uint32_t height)
{
	struct rdp_buf body;

	/* Builds the reset to the given size. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u32_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, height) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, 0U) == RDP_OK);
	put_pdu(out, 0x000EU, &body);
	rdp_buf_free(&body);
}

/* A CREATE_SURFACE of the size, XRGB. */
static void
pdu_create(
	struct rdp_buf *out,
	uint16_t id,
	uint16_t width,
	uint16_t height)
{
	struct rdp_buf body;

	/* Builds the new surface. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, height) == RDP_OK);
	assert(rdp_buf_append_u8(&body, 0x20U) == RDP_OK);
	put_pdu(out, 0x0009U, &body);
	rdp_buf_free(&body);
}

/* A DELETE_SURFACE. */
static void
pdu_delete(
	struct rdp_buf *out,
	uint16_t id)
{
	struct rdp_buf body;

	/* Names the surface that goes. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	put_pdu(out, 0x000AU, &body);
	rdp_buf_free(&body);
}

/* A MAP_SURFACE_TO_OUTPUT at the origin. */
static void
pdu_map(
	struct rdp_buf *out,
	uint16_t id,
	uint32_t x,
	uint32_t y)
{
	struct rdp_buf body;

	/* Puts the surface at the given place. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, x) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, y) == RDP_OK);
	put_pdu(out, 0x000FU, &body);
	rdp_buf_free(&body);
}

/* A START_FRAME. */
static void
pdu_start(
	struct rdp_buf *out,
	uint32_t frame_id)
{
	struct rdp_buf body;

	/* Opens the frame. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u32_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, frame_id) == RDP_OK);
	put_pdu(out, 0x000BU, &body);
	rdp_buf_free(&body);
}

/* An END_FRAME. */
static void
pdu_end(
	struct rdp_buf *out,
	uint32_t frame_id)
{
	struct rdp_buf body;

	/* Closes the frame. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u32_le(&body, frame_id) == RDP_OK);
	put_pdu(out, 0x000CU, &body);
	rdp_buf_free(&body);
}

/* A SOLIDFILL of one rectangle from the origin with one color. */
static void
pdu_fill(
	struct rdp_buf *out,
	uint16_t id,
	uint8_t blue,
	uint8_t green,
	uint8_t red,
	uint16_t width,
	uint16_t height)
{
	struct rdp_buf body;

	/* Fills one rectangle of the surface with one color. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u8(&body, blue) == RDP_OK);
	assert(rdp_buf_append_u8(&body, green) == RDP_OK);
	assert(rdp_buf_append_u8(&body, red) == RDP_OK);
	assert(rdp_buf_append_u8(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 1U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, height) == RDP_OK);
	put_pdu(out, 0x0004U, &body);
	rdp_buf_free(&body);
}

/* A WIRE_TO_SURFACE_1 of a codec, to the rectangle from the origin. */
static void
pdu_bitmap(
	struct rdp_buf *out,
	uint16_t id,
	uint16_t codec,
	uint16_t width,
	uint16_t height,
	const uint8_t *data,
	size_t len)
{
	struct rdp_buf body;

	/* Puts the codec's data into one rectangle of the surface. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, codec) == RDP_OK);
	assert(rdp_buf_append_u8(&body, 0x20U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, height) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, (uint32_t)len) == RDP_OK);
	assert(rdp_buf_append(&body, data, len) == RDP_OK);
	put_pdu(out, 0x0001U, &body);
	rdp_buf_free(&body);
}

/* One DRDYNVC PDU of the server over the dynamic channel. */
static int
gfx_feed_vc(
	struct gfx_session *g,
	const struct rdp_buf *dyn)
{
	struct rdp_buf vc;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* Carries the DYNVC data down to the I/O of the client. */
	rdp_buf_init(&vc);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_buf_append_u32_le(&vc, (uint32_t)dyn->len) == RDP_OK);
	assert(rdp_buf_append_u32_le(&vc, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
	assert(rdp_buf_append(&vc, dyn->data, dyn->len) == RDP_OK);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_USER_BASE, RDP_MCS_DRDYNVC_CHANNEL,
					    vc.data, vc.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	error = rdp_client_feed(g->x.c, tpkt.data, tpkt.len);
	rdp_buf_free(&vc);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	return error;
}

/*
 * Hands the client one message of the graphics channel, in DATA_FIRST and
 * DATA pieces when it is long.  Returns what the client's feed said.
 */
static int
gfx_feed_message(
	struct gfx_session *g,
	const struct rdp_buf *message)
{
	struct rdp_buf dyn;
	size_t at;
	size_t piece;
	int error;

	/* Cuts the message into pieces the channel carries. */
	rdp_buf_clear(&g->x.cp.tx);
	rdp_buf_init(&dyn);
	at = 0U;
	error = RDP_OK;
	while (error == RDP_OK && at < message->len) {
		piece = message->len - at;
		if (piece > 1590U)
			piece = 1590U;

		/* The first of several pieces also tells the whole length. */
		rdp_buf_clear(&dyn);
		if (at == 0U && piece < message->len) {
			assert(rdp_dynvc_encode_data_first(&dyn, 9U, (uint32_t)message->len,
							   message->data, piece) == RDP_OK);
		} else {
			assert(rdp_dynvc_encode_data(&dyn, 9U, message->data + at, piece) == RDP_OK);
		}

		/* Stops at the first piece that fails. */
		error = gfx_feed_vc(g, &dyn);
		at += piece;
	}

	/* Releases the pieces. */
	rdp_buf_free(&dyn);
	return error;
}

/* Hands the client the PDUs as one message whose ZGFX segment is not compressed. */
static int
gfx_feed(
	struct gfx_session *g,
	const struct rdp_buf *pdus)
{
	struct rdp_buf message;
	int error;

	/* Wraps the PDUs in one uncompressed segment. */
	rdp_buf_init(&message);
	assert(rdp_buf_append_u8(&message, 0xE0U) == RDP_OK);
	assert(rdp_buf_append_u8(&message, 0x04U) == RDP_OK);
	assert(rdp_buf_append(&message, pdus->data, pdus->len) == RDP_OK);
	error = gfx_feed_message(g, &message);
	rdp_buf_free(&message);
	return error;
}

/*
 * The same as a compressed segment: every byte a literal of the 9-bit form
 * (a 0 bit, then the byte), with the count of unused bits at the end.
 */
static int
gfx_feed_compressed(
	struct gfx_session *g,
	const struct rdp_buf *pdus)
{
	struct rdp_buf message;
	uint32_t held;
	unsigned int count;
	size_t i;
	int error;

	/* Wraps the PDUs in one compressed segment, each byte as a literal. */
	rdp_buf_init(&message);
	assert(rdp_buf_append_u8(&message, 0xE0U) == RDP_OK);
	assert(rdp_buf_append_u8(&message, 0x24U) == RDP_OK);
	held = 0U;
	count = 0U;
	for (i = 0U; i < pdus->len; i++) {
		held = (held << 9) | pdus->data[i];
		count += 9U;
		while (count >= 8U) {
			count -= 8U;
			assert(rdp_buf_append_u8(&message, (uint8_t)(held >> count)) == RDP_OK);
		}
	}

	/* Pads the last byte and tells how many bits are unused. */
	if (count > 0U) {
		assert(rdp_buf_append_u8(&message, (uint8_t)(held << (8U - count))) == RDP_OK);
		assert(rdp_buf_append_u8(&message, (uint8_t)(8U - count)) == RDP_OK);
	} else {
		assert(rdp_buf_append_u8(&message, 0U) == RDP_OK);
	}

	/* Feeds the message and releases it. */
	error = gfx_feed_message(g, &message);
	rdp_buf_free(&message);
	return error;
}

/* Requires the client to have sent exactly one frame acknowledgement. */
static void
expect_ack(
	const struct gfx_session *g,
	uint32_t frame_id,
	uint32_t total)
{
	struct rdp_buf ack;
	struct rdp_buf body;
	struct rdp_buf data;
	const uint8_t *answer;
	size_t at;
	size_t length;

	/* Builds the acknowledgement expected on the channel. */
	rdp_buf_init(&ack);
	rdp_buf_init(&body);
	rdp_buf_init(&data);
	assert(rdp_buf_append_u32_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, frame_id) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, total) == RDP_OK);
	put_pdu(&ack, 0x000DU, &body);
	assert(rdp_dynvc_encode_data(&data, 9U, ack.data, ack.len) == RDP_OK);

	/* It is the only thing the client sent. */
	at = 0U;
	answer = next_dynvc(&g->x.cp.tx, &at, &length);
	assert(answer != NULL && length == data.len);
	assert(memcmp(answer, data.data, data.len) == 0);
	assert(next_dynvc(&g->x.cp.tx, &at, &length) == NULL);

	/* Releases what was built. */
	rdp_buf_free(&ack);
	rdp_buf_free(&body);
	rdp_buf_free(&data);
}

/* Requires the first failure the client recorded. */
static void
expect_failure(
	const struct gfx_session *g,
	enum rdp_failure_kind kind,
	uint32_t code)
{
	struct rdp_failure failure;

	/* Reads what the client remembers of the failure. */
	rdp_client_failure(g->x.c, &failure);
	assert(failure.kind == kind);
	assert(failure.code == code);
}

/* Requires the count and pixels of one codec. */
static void
expect_pictures(
	const struct rdp_client *c,
	enum rdp_codec_count codec,
	uint64_t pictures,
	uint64_t pixels)
{
	struct rdp_client_statistics statistics;

	/* Reads the counts of this codec. */
	rdp_client_statistics(c, &statistics);
	assert(statistics.pictures[codec] == pictures);
	assert(statistics.pixels[codec] == pixels);
}

/* Requires the frames, the surfaces made and the size of the last one. */
static void
expect_surfaces(
	const struct rdp_client *c,
	uint64_t frames,
	uint32_t created,
	uint32_t width,
	uint32_t height)
{
	struct rdp_client_statistics statistics;

	/* Reads the counts of the frames and surfaces. */
	rdp_client_statistics(c, &statistics);
	assert(statistics.frames == frames);
	assert(statistics.surfaces_created == created);
	assert(statistics.surface_width == width);
	assert(statistics.surface_height == height);
}

/* Requires the channel requests answered each way. */
static void
expect_channels(
	const struct rdp_client *c,
	uint32_t opened,
	uint32_t refused)
{
	struct rdp_client_statistics statistics;

	/* Reads the counts of the channels. */
	rdp_client_statistics(c, &statistics);
	assert(statistics.channels_opened == opened);
	assert(statistics.channels_refused == refused);
}

/* The offer of the new pipeline, and when the client has graphics. */
static void
test_graphics_capabilities(void)
{
	static const uint8_t offer_h264[34] = {
		0x12, 0, 0, 0, 34, 0, 0, 0, 2, 0,
		0x05, 0x01, 0x08, 0, 4, 0, 0, 0, 0x13, 0, 0, 0,
		0x04, 0x00, 0x08, 0, 4, 0, 0, 0, 0x01, 0, 0, 0
	};
	static const uint8_t offer_plain[34] = {
		0x12, 0, 0, 0, 34, 0, 0, 0, 2, 0,
		0x05, 0x01, 0x08, 0, 4, 0, 0, 0, 0x01, 0, 0, 0,
		0x04, 0x00, 0x08, 0, 4, 0, 0, 0, 0x01, 0, 0, 0
	};
	struct gfx_session g;
	struct rdp_buf data;
	struct rdp_buf pdus;
	const uint8_t *answer;
	const uint8_t *offer;
	size_t at;
	size_t length;
	int with_avc;

	/* Runs without H.264 and with it. */
	for (with_avc = 0; with_avc <= 1; with_avc++) {
		gfx_open(&g, with_avc);
		offer = offer_plain;
		if (with_avc != 0)
			offer = offer_h264;

		/* Offers the capabilities and keeps the answer. */
		rdp_buf_init(&data);
		assert(rdp_dynvc_encode_data(&data, 9U, offer, sizeof(offer_h264)) == RDP_OK);
		at = 0U;
		answer = next_dynvc(&g.x.cp.tx, &at, &length);
		assert(answer != NULL);
		answer = next_dynvc(&g.x.cp.tx, &at, &length);
		assert(answer != NULL && length == data.len);
		assert(memcmp(answer, data.data, data.len) == 0);
		assert(next_dynvc(&g.x.cp.tx, &at, &length) == NULL);
		assert(rdp_client_has_graphics(g.x.c) == 0);

		/* The pipeline counts as taken once the server confirms. */
		rdp_buf_init(&pdus);
		pdu_caps_confirm(&pdus);
		assert(gfx_feed(&g, &pdus) == RDP_OK);
		assert(rdp_client_has_graphics(g.x.c) == 1);

		/* Releases this round. */
		rdp_buf_free(&data);
		rdp_buf_free(&pdus);
		gfx_close(&g);
	}
}

/* Draws two surfaces over a 320 by 240 output in one frame and checks it. */
static void
gfx_draw_scene(
	struct gfx_session *g,
	uint32_t frame_id,
	uint32_t total)
{
	struct rdp_buf pdus;
	uint32_t x;
	uint32_t y;
	uint32_t want;

	/* Draws the scene as one frame. */
	rdp_buf_init(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	pdu_create(&pdus, 1U, 320U, 240U);
	pdu_create(&pdus, 2U, 100U, 50U);
	pdu_map(&pdus, 1U, 0U, 0U);
	pdu_map(&pdus, 2U, 10U, 20U);
	pdu_start(&pdus, frame_id);
	pdu_fill(&pdus, 1U, 1U, 2U, 3U, 320U, 240U);
	pdu_fill(&pdus, 2U, 4U, 5U, 6U, 100U, 50U);
	pdu_end(&pdus, frame_id);
	assert(gfx_feed(g, &pdus) == RDP_OK);
	rdp_buf_free(&pdus);

	assert(g->record.frame_id == frame_id);
	assert(g->record.width == 320U && g->record.height == 240U);
	for (y = 0U; y < 240U; y++) {
		for (x = 0U; x < 320U; x++) {
			want = 0xFF030201U;
			if (x >= 10U && x < 110U && y >= 20U && y < 70U)
				want = 0xFF060504U;

			/* Every pixel of the screen is what was drawn there. */
			assert(g->record.pixels[y * 320U + x] == want);
		}
	}

	/* The frame is acknowledged. */
	expect_ack(g, frame_id, total);
}

/* A reset, two frames with their acknowledgements, and a reset to the same size. */
static void
test_graphics_frames(void)
{
	struct gfx_session g;
	struct rdp_buf pdus;

	/* Brings the pipeline up. */
	gfx_open(&g, 0);
	rdp_buf_init(&pdus);
	pdu_caps_confirm(&pdus);
	assert(gfx_feed(&g, &pdus) == RDP_OK);

	/* Draws the first frame. */
	gfx_draw_scene(&g, 7U, 1U);
	assert(g.record.resizes == 1U);
	assert(g.x.cp.resize_w == 320U && g.x.cp.resize_h == 240U);
	assert(g.record.frames == 1U);

	/* A second frame draws nothing and is acknowledged. */
	rdp_buf_clear(&pdus);
	pdu_start(&pdus, 8U);
	pdu_end(&pdus, 8U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(g.record.frames == 2U);
	expect_ack(&g, 8U, 2U);

	/* A reset to the same size does not resize the screen again. */
	rdp_buf_clear(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(g.record.resizes == 1U);
	assert(g.x.cp.frame_count == 0U);

	/* Releases the session. */
	rdp_buf_free(&pdus);
	gfx_close(&g);
}

/* Requires the last frame's damage to be the rectangle, right and bottom outside it. */
static void
expect_damage(
	const struct gfx_session *g,
	uint32_t left,
	uint32_t top,
	uint32_t right,
	uint32_t bottom)
{
	assert(g->record.damaged == 1);
	assert(g->record.left == left && g->record.top == top);
	assert(g->record.right == right && g->record.bottom == bottom);
}

/* What on_gfx_frame is told changed: a fill, two surfaces, nothing, and a reset. */
static void
test_graphics_damage(void)
{
	struct gfx_session g;
	struct rdp_buf pdus;
	uint32_t left;
	uint32_t top;
	uint32_t right;
	uint32_t bottom;

	/* Brings the pipeline up with a screen. */
	gfx_open(&g, 0);
	rdp_buf_init(&pdus);
	pdu_caps_confirm(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	pdu_create(&pdus, 1U, 320U, 240U);
	pdu_create(&pdus, 2U, 100U, 50U);
	pdu_map(&pdus, 1U, 0U, 0U);
	pdu_map(&pdus, 2U, 10U, 20U);
	pdu_start(&pdus, 1U);
	pdu_end(&pdus, 1U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	expect_damage(&g, 0U, 0U, 320U, 240U);

	/* One fill of 50 by 30 on the surface at 10,20. */
	rdp_buf_clear(&pdus);
	pdu_start(&pdus, 2U);
	pdu_fill(&pdus, 2U, 1U, 2U, 3U, 50U, 30U);
	pdu_end(&pdus, 2U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	expect_damage(&g, 10U, 20U, 60U, 50U);

	/* Two places: 0,0 to 8,16 and 10,20 to 110,70, given as the rectangle around both. */
	rdp_buf_clear(&pdus);
	pdu_start(&pdus, 3U);
	pdu_fill(&pdus, 1U, 4U, 5U, 6U, 8U, 16U);
	pdu_fill(&pdus, 2U, 7U, 8U, 9U, 100U, 50U);
	pdu_end(&pdus, 3U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	expect_damage(&g, 0U, 0U, 110U, 70U);

	/* A frame that changes nothing. */
	rdp_buf_clear(&pdus);
	pdu_start(&pdus, 4U);
	pdu_end(&pdus, 4U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(g.record.frames == 4U);
	assert(g.record.damaged == 0);

	/* A reset to the same size blacks the output, so the next frame changed all of it. */
	rdp_buf_clear(&pdus);
	pdu_delete(&pdus, 1U);
	pdu_reset(&pdus, 320U, 240U);
	pdu_start(&pdus, 5U);
	pdu_end(&pdus, 5U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	expect_damage(&g, 0U, 0U, 320U, 240U);

	/* Outside the callback there is nothing to give. */
	assert(rdp_client_frame_damage(g.x.c, &left, &top, &right, &bottom) == 0);
	assert(rdp_client_frame_damage(NULL, &left, &top, &right, &bottom) == 0);

	/* Releases the session. */
	rdp_buf_free(&pdus);
	gfx_close(&g);
}

/* A ClearCodec and a RemoteFX picture reach the output as their data headers say. */
static void
test_graphics_codecs(void)
{
	struct gfx_session g;
	struct rdp_buf pdus;
	uint8_t planar[385];
	uint32_t x;
	uint32_t y;
	uint32_t want;

	/* Draws one picture of each codec. */
	gfx_open(&g, 0);
	rdp_buf_init(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	pdu_create(&pdus, 1U, 40U, 30U);
	pdu_create(&pdus, 2U, 150U, 70U);
	pdu_map(&pdus, 1U, 0U, 0U);
	pdu_map(&pdus, 2U, 0U, 100U);
	pdu_start(&pdus, 1U);
	pdu_bitmap(&pdus, 1U, 0x0008U, 40U, 30U, clear_made_0, sizeof(clear_made_0));
	pdu_bitmap(&pdus, 2U, 0x0003U, 150U, 70U, rfx_made_rlgr3, sizeof(rfx_made_rlgr3));
	pdu_create(&pdus, 3U, 16U, 8U);
	memset(planar, 0x40, sizeof(planar));
	planar[0] = 0x20U;
	pdu_bitmap(&pdus, 3U, 0x000AU, 16U, 8U, planar, sizeof(planar));
	pdu_end(&pdus, 1U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);

	/* Each codec was counted once. */
	expect_pictures(g.x.c, RDP_COUNT_CLEAR, 1U, 1200U);
	expect_pictures(g.x.c, RDP_COUNT_RFX, 1U, 10500U);
	expect_pictures(g.x.c, RDP_COUNT_PLANAR, 1U, 128U);
	expect_pictures(g.x.c, RDP_COUNT_RAW, 0U, 0U);
	expect_pictures(g.x.c, RDP_COUNT_AVC420, 0U, 0U);
	expect_surfaces(g.x.c, 1U, 3U, 16U, 8U);
	expect_channels(g.x.c, 1U, 0U);

	/* The ClearCodec picture is on the screen. */
	for (y = 0U; y < 30U; y++) {
		for (x = 0U; x < 40U; x++)
			assert(g.record.pixels[y * 320U + x] == clear_made_0_pixels[y * 40U + x]);
	}

	/* A pixel no rectangle covers keeps the surface's black. */
	for (y = 0U; y < 70U; y++) {
		for (x = 0U; x < 150U; x++) {
			want = rfx_made_pixels[y * 150U + x];
			if (want == 0xFF000000U + y * 150U + x)
				want = 0xFF000000U;

			/* The second picture is on the screen. */
			assert(g.record.pixels[(y + 100U) * 320U + x] == want);
		}
	}

	/* Releases the session. */
	rdp_buf_free(&pdus);
	gfx_close(&g);
}

/* A compressed message of six PDUs that comes in DRDYNVC pieces. */
static void
test_graphics_fragments(void)
{
	static uint8_t bitmap[40U * 30U * 4U];
	struct gfx_session g;
	struct rdp_buf pdus;
	uint32_t x;
	uint32_t y;
	uint32_t i;
	uint32_t want;

	/* Makes a bitmap whose pixels all differ. */
	for (i = 0U; i < 40U * 30U; i++) {
		bitmap[i * 4U] = (uint8_t)(i & 0xFFU);
		bitmap[i * 4U + 1U] = (uint8_t)((i >> 8) & 0xFFU);
		bitmap[i * 4U + 2U] = (uint8_t)((i * 7U) & 0xFFU);
		bitmap[i * 4U + 3U] = 0x5AU;
	}

	/* Brings the pipeline up. */
	gfx_open(&g, 0);
	rdp_buf_init(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);

	/* Draws the bitmap and one fill over its corner. */
	rdp_buf_clear(&pdus);
	pdu_create(&pdus, 1U, 40U, 30U);
	pdu_map(&pdus, 1U, 5U, 5U);
	pdu_start(&pdus, 3U);
	pdu_bitmap(&pdus, 1U, 0x0000U, 40U, 30U, bitmap, sizeof(bitmap));
	pdu_fill(&pdus, 1U, 9U, 9U, 9U, 4U, 4U);
	pdu_end(&pdus, 3U);
	assert(pdus.len > 1600U);
	assert(gfx_feed_compressed(&g, &pdus) == RDP_OK);
	assert(g.record.frames == 1U && g.record.frame_id == 3U);
	expect_ack(&g, 3U, 1U);
	expect_pictures(g.x.c, RDP_COUNT_RAW, 1U, 1200U);
	expect_surfaces(g.x.c, 1U, 1U, 40U, 30U);

	/* The bitmap is on the screen, the fill over it. */
	for (y = 0U; y < 30U; y++) {
		for (x = 0U; x < 40U; x++) {
			i = y * 40U + x;
			want = 0xFF000000U | (((i * 7U) & 0xFFU) << 16) |
			       (((i >> 8) & 0xFFU) << 8) | (i & 0xFFU);
			if (x < 4U && y < 4U)
				want = 0xFF090909U;

			/* Each pixel is the bitmap's, or the fill's at the corner. */
			assert(g.record.pixels[(y + 5U) * 320U + x + 5U] == want);
		}
	}

	/* Releases the session. */
	rdp_buf_free(&pdus);
	gfx_close(&g);
}

/* Each way the graphics channel ends a session, and what is recorded. */
static void
test_graphics_failures(void)
{
	static const uint8_t bad_segment[] = { 0xE0, 0x07 };
	static const uint8_t cut[] = { 0x04, 0, 0, 0, 100, 0, 0, 0 };
	static const uint8_t data[4] = { 0, 0, 0, 0 };
	struct gfx_session g;
	struct rdp_buf pdus;
	struct rdp_buf message;

	/* Starts the two buffers. */
	rdp_buf_init(&pdus);
	rdp_buf_init(&message);

	/* A codec this client does not decode. */
	gfx_open(&g, 0);
	pdu_create(&pdus, 1U, 16U, 16U);
	pdu_bitmap(&pdus, 1U, 0x0009U, 16U, 16U, data, sizeof(data));
	assert(gfx_feed(&g, &pdus) == RDP_ERR_UNSUPPORTED);
	expect_failure(&g, RDP_FAIL_GRAPHICS, 0x0009U);
	assert(rdp_client_is_connected(g.x.c) == 0);
	gfx_close(&g);

	/* A PDU whose length passes the message's end names its command. */
	gfx_open(&g, 0);
	rdp_buf_clear(&pdus);
	assert(rdp_buf_append(&pdus, cut, sizeof(cut)) == RDP_OK);
	assert(gfx_feed(&g, &pdus) == RDP_ERR_PROTO);
	expect_failure(&g, RDP_FAIL_PROTOCOL, 0x20004U);
	assert(rdp_client_is_connected(g.x.c) == 0);
	gfx_close(&g);

	/* A message that does not expand names no command. */
	gfx_open(&g, 0);
	rdp_buf_clear(&pdus);
	pdu_caps_confirm(&pdus);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(rdp_buf_append(&message, bad_segment, sizeof(bad_segment)) == RDP_OK);
	assert(gfx_feed_message(&g, &message) == RDP_ERR_PROTO);
	expect_failure(&g, RDP_FAIL_PROTOCOL, 0x20000U);
	gfx_close(&g);

	/* An error of the app's callback is returned and not recorded. */
	gfx_open(&g, 0);
	g.record.frame_error = RDP_ERR_NOMEM;
	rdp_buf_clear(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	pdu_start(&pdus, 1U);
	pdu_end(&pdus, 1U);
	assert(gfx_feed(&g, &pdus) == RDP_ERR_NOMEM);
	expect_failure(&g, RDP_FAIL_NONE, 0U);
	gfx_close(&g);

	/* Releases the buffers. */
	rdp_buf_free(&pdus);
	rdp_buf_free(&message);
}

/* A WIRE_TO_SURFACE_1 of AVC420 with one region, the whole surface. */
static void
pdu_h264(
	struct rdp_buf *out,
	uint16_t id,
	uint16_t width,
	uint16_t height,
	const char *picture)
{
	struct rdp_buf stream;

	/* Builds the stream of one H.264 picture with its rectangle. */
	rdp_buf_init(&stream);
	assert(rdp_buf_append_u32_le(&stream, 1U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, height) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, 22U) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, 100U) == RDP_OK);
	assert(rdp_buf_append(&stream, picture, strlen(picture)) == RDP_OK);
	pdu_bitmap(out, id, 0x000BU, width, height, stream.data, stream.len);
	rdp_buf_free(&stream);
}

/* H.264 goes to the app's decoder, which is released with each surface. */
static void
test_graphics_h264(void)
{
	static const uint8_t close_gfx[] = { 0x40, 9 };
	struct gfx_session g;
	struct rdp_buf pdus;
	size_t length;

	/* Brings the pipeline up with H.264. */
	gfx_open(&g, 1);
	rdp_buf_init(&pdus);
	pdu_reset(&pdus, 320U, 240U);
	pdu_create(&pdus, 1U, 64U, 32U);
	pdu_create(&pdus, 2U, 32U, 16U);
	pdu_start(&pdus, 1U);
	pdu_h264(&pdus, 1U, 64U, 32U, "abcd1");
	pdu_h264(&pdus, 2U, 32U, 16U, "efgh22");
	pdu_end(&pdus, 1U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(g.record.avc_calls == 2U);
	assert(g.record.avc_surface[0] == 1U && g.record.avc_surface[1] == 2U);
	assert(g.record.avc_width[0] == 64U && g.record.avc_height[0] == 32U);
	assert(g.record.avc_width[1] == 32U && g.record.avc_height[1] == 16U);
	assert(g.record.avc_len[0] == 5U && g.record.avc_len[1] == 6U);
	assert(memcmp(g.record.avc_data[0], "abcd", 4U) == 0);
	assert(memcmp(g.record.avc_data[1], "efgh", 4U) == 0);
	assert(g.x.cp.frame_count == 0U);
	expect_pictures(g.x.c, RDP_COUNT_AVC420, 2U, 2560U);
	expect_surfaces(g.x.c, 1U, 2U, 32U, 16U);

	/* Deleting one surface and closing the channel release each decoder once. */
	rdp_buf_clear(&pdus);
	pdu_delete(&pdus, 1U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(g.record.releases == 1U && g.record.released[0] == 1U);
	(void)feed_dynvc(&g.x, close_gfx, sizeof(close_gfx), &length);
	assert(g.record.releases == 2U && g.record.released[1] == 2U);
	assert(rdp_client_has_graphics(g.x.c) == 0);
	expect_pictures(g.x.c, RDP_COUNT_AVC420, 2U, 2560U);
	expect_surfaces(g.x.c, 1U, 2U, 32U, 16U);
	gfx_close(&g);
	assert(g.record.releases == 2U);

	/* Destroying the client releases every surface's decoder. */
	gfx_open(&g, 1);
	rdp_buf_clear(&pdus);
	pdu_create(&pdus, 3U, 16U, 16U);
	pdu_create(&pdus, 4U, 16U, 16U);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	gfx_close(&g);
	assert(g.record.releases == 2U);
	assert(g.record.released[0] == 3U && g.record.released[1] == 4U);

	/* Without the app's decoder H.264 is a codec this client does not take. */
	gfx_open(&g, 0);
	rdp_buf_clear(&pdus);
	pdu_create(&pdus, 1U, 16U, 16U);
	pdu_h264(&pdus, 1U, 16U, 16U, "abcd");
	assert(gfx_feed(&g, &pdus) == RDP_ERR_UNSUPPORTED);
	expect_failure(&g, RDP_FAIL_GRAPHICS, 0x000BU);
	gfx_close(&g);

	/* Releases the PDUs. */
	rdp_buf_free(&pdus);
}

/* The channel closed and opened again, and opened twice, keeps working. */
static void
test_graphics_channel_reopen(void)
{
	static const uint8_t close_gfx[] = { 0x40, 9 };
	struct rdp_client_statistics statistics;
	struct gfx_session g;
	struct rdp_buf pdus;
	size_t length;

	/* Draws a frame, then closes the channel. */
	gfx_open(&g, 0);
	gfx_draw_scene(&g, 1U, 1U);
	expect_surfaces(g.x.c, 1U, 2U, 100U, 50U);
	(void)feed_dynvc(&g.x, close_gfx, sizeof(close_gfx), &length);
	assert(rdp_client_has_graphics(g.x.c) == 0);
	assert(g.record.releases == 2U);
	expect_surfaces(g.x.c, 1U, 2U, 100U, 50U);

	/* The channel opens again and draws as before. */
	gfx_create(&g);
	gfx_draw_scene(&g, 2U, 1U);
	assert(g.record.resizes == 1U);
	assert(g.record.frames == 2U);
	expect_surfaces(g.x.c, 2U, 4U, 100U, 50U);

	/* A second request drops the first state, its surfaces released. */
	gfx_create(&g);
	gfx_create(&g);
	assert(g.record.releases == 4U);
	expect_surfaces(g.x.c, 2U, 4U, 100U, 50U);
	gfx_draw_scene(&g, 3U, 1U);
	expect_surfaces(g.x.c, 3U, 6U, 100U, 50U);
	expect_channels(g.x.c, 4U, 0U);

	/* Fills are no codec. */
	expect_pictures(g.x.c, RDP_COUNT_RAW, 0U, 0U);

	/* A new confirmation is taken as well. */
	rdp_buf_init(&pdus);
	pdu_caps_confirm(&pdus);
	assert(gfx_feed(&g, &pdus) == RDP_OK);
	assert(rdp_client_has_graphics(g.x.c) == 1);
	rdp_buf_free(&pdus);
	rdp_client_statistics(g.x.c, &statistics);
	assert(statistics.caps_version == 0x00080105U);
	assert(statistics.output_width == 320U && statistics.output_height == 240U);

	/* The agreed version and the sizes stay once the channel closes. */
	(void)feed_dynvc(&g.x, close_gfx, sizeof(close_gfx), &length);
	rdp_client_statistics(g.x.c, &statistics);
	assert(statistics.caps_version == 0x00080105U);
	assert(statistics.output_width == 320U && statistics.output_height == 240U);
	assert(statistics.frames == 3U);

	/* Without a client every number is 0. */
	rdp_client_statistics(NULL, &statistics);
	assert(statistics.caps_version == 0U && statistics.frames == 0U);
	gfx_close(&g);
}

/*
 * Fast-Path output of a server has no event count: its header's other bits are
 * not read, and the length has one or two bytes, fed one byte at a time.
 */
static void
test_fastpath_output(void)
{
	static const uint8_t output[] = {
		0x00, 0x02,			/* Empty, one length byte. */
		0x80, 0x80, 0x03,		/* Empty, two length bytes. */
		0x80, 0x05, 1, 2, 3,
		0x40, 0x80, 0x05, 1, 2
	};
	struct scripted x;
	size_t at;

	/* Brings the session up and feeds the output updates. */
	scripted_open(&x);
	feed_demand_active(x.c, 1280U, 720U);
	feed_font_map(x.c);
	for (at = 0U; at < sizeof(output); at++)
		assert(rdp_client_feed(x.c, output + at, 1U) == RDP_OK);

	/* The stream is still in step. */
	feed_error_info(x.c, 5U);
	assert(x.cp.disconnected == 1 && x.cp.disconnect_err == 5U);
	scripted_close(&x);
}

/* Tests that error info 0 changes nothing and another number ends the session. */
static void
test_error_info(void)
{
	struct ack_ctx x;

	/* Brings a session up whose logon went out. */
	ack_open(&x);
	x.cp.disconnected = 0;
	assert(rdp_client_credentials_sent(x.c) == 1);

	/* A zero number is not an error. */
	feed_error_info(x.c, 0U);
	assert(x.cp.disconnected == 0);
	assert(rdp_client_is_connected(x.c) == 1);

	/* Releases it. */
	ack_close(&x);

	/* A nonzero number reaches on_disconnect. */
	ack_open(&x);
	x.cp.disconnected = 0;
	assert(rdp_client_is_connected(x.c) == 1);
	feed_error_info(x.c, 5U);
	assert(x.cp.disconnected == 1);
	assert(x.cp.disconnect_err == 5U);
	assert(rdp_client_is_connected(x.c) == 0);
	ack_close(&x);
}

/*
 * Tests error info 7 after the client sent the user's name and password:
 * straight away, and after the license when demand active was expected.
 */
static void
test_error_info_before_connected(void)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	struct rdp_buf io;
	int license;

	/* Runs once without a license message and once with one. */
	for (license = 0; license < 2; license++) {
		memset(&cp, 0, sizeof(cp));
		memset(&sp, 0, sizeof(sp));
		sp.hold_auth = 1;
		rdp_buf_init(&cp.tx);
		rdp_buf_init(&sp.tx);
		memset(&ccb, 0, sizeof(ccb));
		ccb.send_bytes = peer_send_bytes;
		ccb.on_disconnect = peer_on_disconnect;
		memset(&scb, 0, sizeof(scb));
		scb.send_bytes = peer_send_bytes;
		scb.on_auth_request = peer_on_auth;
		s = rdp_server_create(&scb, &sp, NULL);
		assert(s != NULL);
		sp.srv_handle = s;
		c = rdp_client_create(&ccb, &cp);
		assert(c != NULL);
		memset(&ccfg, 0, sizeof(ccfg));
		ccfg.user_name = "awe";
		ccfg.password = "pass123";
		assert(rdp_client_connect(c, &ccfg) == RDP_OK);
		pump_loopback(c, &cp, s, &sp, 0);
		assert(rdp_server_tls_established(s) == RDP_OK);
		assert(rdp_client_tls_established(c) == RDP_OK);
		assert(rdp_client_credentials_sent(c) == 0);
		pump_loopback(c, &cp, s, &sp, 0);
		assert(sp.auth_called == 1);
		assert(strcmp(sp.auth_pass, "pass123") == 0);
		assert(rdp_client_credentials_sent(c) == 1);

		/* The license message comes before the error. */
		if (license == 1) {
			rdp_buf_init(&io);
			assert(rdp_sec_encode_license_valid(&io) == RDP_OK);
			feed_io(c, &io);
			rdp_buf_free(&io);
		}

		/* The error after it reaches on_disconnect. */
		feed_error_info(c, 7U);
		assert(cp.disconnected == 1);
		assert(cp.disconnect_err == 7U);

		/* Releases this round. */
		rdp_client_destroy(c);
		rdp_server_destroy(s);
		rdp_buf_free(&cp.tx);
		rdp_buf_free(&sp.tx);
	}
}

/*
 * Tests the Client Info PDU's strings: UTF-16LE with a surrogate pair outside
 * the BMP, lengths counted after the conversion, and the NT hash of a
 * password outside ASCII.
 */
static void
test_unicode_info_packet(void)
{
	/* U+00E9 U+20BB7: the second is the surrogate pair D842 DFB7. */
	static const uint8_t expected[] = { 0xE9, 0x00, 0x42, 0xD8, 0xB7, 0xDF };

	/* The NT hash of U+30D1 U+30B9 U+30EF U+30FC U+30C9, from openssl md4. */
	static const uint8_t expected_hash[16] = {
		0x62, 0xd6, 0xa9, 0xaa, 0x1e, 0xa0, 0x10, 0x22,
		0x2c, 0x5e, 0x9f, 0xc4, 0x95, 0x63, 0xd6, 0xa8
	};
	struct rdp_client_config cfg;
	struct rdp_sec_info info;
	struct rdp_buf out;
	uint8_t hash[16];
	size_t cb_pass;
	size_t at;
	int found;
	int diff;

	/* Builds the logon of a user with a password outside ASCII. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.domain = "";
	cfg.user_name = "a";
	cfg.password = "\xc3\xa9\xf0\xa0\xae\xb7";
	rdp_buf_init(&out);
	assert(rdp_sec_encode_info_pkt(&out, &cfg) == RDP_OK);

	/* cbPassword follows the header, code page, flags, cbDomain and cbUserName. */
	cb_pass = (size_t)out.data[16] | ((size_t)out.data[17] << 8);
	assert(cb_pass == sizeof(expected));
	found = 0;
	for (at = 0U; at + sizeof(expected) <= out.len; at++) {
		/* Compares the bytes that start here. */
		diff = memcmp(out.data + at, expected, sizeof(expected));
		if (diff == 0)
			found = 1;
	}

	/* The password is in UTF-16 with its surrogate pair. */
	assert(found == 1);
	assert(rdp_sec_decode_info_pkt(out.data, out.len, &info) == RDP_OK);
	assert(strcmp(info.password, cfg.password) == 0);
	rdp_buf_free(&out);

	/* The NT hash is made from the same UTF-16. */
	rdp_ntlm_nt_hash("\xe3\x83\x91\xe3\x82\xb9\xe3\x83\xaf\xe3\x83\xbc\xe3\x83\x89", hash);
	assert(memcmp(hash, expected_hash, sizeof(hash)) == 0);
}

/*
 * Tests a logon with a Japanese user name, domain and password, one of them
 * holding a character outside the BMP, and text that is not UTF-8.
 */
static void
test_unicode_logon(void)
{
	static const char *const passwords[] = {
		"\xe3\x83\x91\xe3\x82\xb9\xf0\xa0\xae\xb7" "123",
		"bad\xff",		/* A byte no UTF-8 holds. */
		"\xc0\xaf",		/* An overlong slash. */
		"\xed\xa0\x80",		/* A surrogate. */
		"\xe3\x83"		/* A character cut short. */
	};
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	size_t which;

	/* Runs each password through the whole logon. */
	for (which = 0U; which < sizeof(passwords) / sizeof(passwords[0]); which++) {
		memset(&cp, 0, sizeof(cp));
		memset(&sp, 0, sizeof(sp));
		rdp_buf_init(&cp.tx);
		rdp_buf_init(&sp.tx);
		memset(&ccb, 0, sizeof(ccb));
		ccb.send_bytes = peer_send_bytes;
		ccb.on_disconnect = peer_on_disconnect;
		memset(&scb, 0, sizeof(scb));
		scb.send_bytes = peer_send_bytes;
		scb.on_auth_request = peer_on_auth;
		s = rdp_server_create(&scb, &sp, NULL);
		assert(s != NULL);
		sp.srv_handle = s;
		c = rdp_client_create(&ccb, &cp);
		assert(c != NULL);
		memset(&ccfg, 0, sizeof(ccfg));
		ccfg.domain = "\xe4\xbc\x9a\xe7\xa4\xbe";
		ccfg.user_name = "\xe5\xb1\xb1\xe7\x94\xb0";
		ccfg.password = passwords[which];
		assert(rdp_client_connect(c, &ccfg) == RDP_OK);
		pump_loopback(c, &cp, s, &sp, 0);
		assert(rdp_server_tls_established(s) == RDP_OK);
		assert(rdp_client_tls_established(c) == RDP_OK);
		/* A password that is not text makes the client fail instead of sending. */
		if (which == 0U)
			pump_loopback(c, &cp, s, &sp, 0);
		else
			assert(pump_to_client_error(c, &cp, s, &sp) == RDP_ERR_INVAL);

		/* The first password arrives as it was typed. */
		if (which == 0U) {
			assert(sp.auth_called == 1);
			assert(strcmp(sp.auth_domain, ccfg.domain) == 0);
			assert(strcmp(sp.auth_user, ccfg.user_name) == 0);
			assert(strcmp(sp.auth_pass, ccfg.password) == 0);
		} else {
			/* Nothing with the name or password leaves the client. */
			assert(sp.auth_called == 0);
			assert(rdp_client_credentials_sent(c) == 0);
		}

		/* Releases this round. */
		rdp_client_destroy(c);
		rdp_server_destroy(s);
		rdp_buf_free(&cp.tx);
		rdp_buf_free(&sp.tx);
	}
}

/* Pumps until the client refuses a packet; returns its error, or RDP_OK. */
static int
pump_to_client_error(
	struct rdp_client *c,
	struct loopback_peer *cp,
	struct rdp_server *s,
	struct loopback_peer *sp)
{
	struct rdp_buf tmp;
	int error;

	/* Carries bytes until the client fails or both sides are quiet. */
	rdp_buf_init(&tmp);
	error = RDP_OK;
	while (cp->tx.len > 0U || sp->tx.len > 0U) {
		rdp_buf_clear(&tmp);
		assert(rdp_buf_append(&tmp, cp->tx.data, cp->tx.len) == RDP_OK);
		rdp_buf_clear(&cp->tx);
		if (tmp.len > 0U)
			assert(rdp_server_feed(s, tmp.data, tmp.len) == RDP_OK);

		/* Then the other direction. */
		rdp_buf_clear(&tmp);
		assert(rdp_buf_append(&tmp, sp->tx.data, sp->tx.len) == RDP_OK);
		rdp_buf_clear(&sp->tx);
		if (tmp.len > 0U)
			error = rdp_client_feed(c, tmp.data, tmp.len);

		/* Stops at the client's first error. */
		if (error != RDP_OK)
			break;
	}

	/* Releases the copy. */
	rdp_buf_free(&tmp);
	return error;
}

/* Hands the client one RDPEGFX PDU over the graphics dynamic channel. */
static int
feed_gfx_pdu(
	struct rdp_client *c,
	const struct rdp_buf *gfx)
{
	struct rdp_buf dyn;
	struct rdp_buf vc;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* Carries the request down to the I/O of the server. */
	rdp_buf_init(&dyn);
	rdp_buf_init(&vc);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_dynvc_encode_data(&dyn, 1U, gfx->data, gfx->len) == RDP_OK);
	assert(rdp_buf_append_u32_le(&vc, (uint32_t)dyn.len) == RDP_OK);
	assert(rdp_buf_append_u32_le(&vc, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
	assert(rdp_buf_append(&vc, dyn.data, dyn.len) == RDP_OK);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, RDP_MCS_DRDYNVC_CHANNEL, vc.data, vc.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	error = rdp_client_feed(c, tpkt.data, tpkt.len);
	rdp_buf_free(&dyn);
	rdp_buf_free(&vc);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	return error;
}

/* Advances a client-server pair up to DemandActive and feeds a custom DemandActive size. */
static int
demand_active_with_size(
	uint32_t width,
	uint32_t height,
	uint32_t *out_w,
	uint32_t *out_h)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	struct rdp_buf io;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* Starts both ends from nothing. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	sp.hold_auth = 1;
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_connected = peer_on_connected;
	ccb.on_disconnect = peer_on_disconnect;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(sp.auth_called == 1);

	/* Sends license valid, then DemandActive with the requested width and height. */
	rdp_buf_init(&io);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_sec_encode_license_valid(&io) == RDP_OK);
	feed_io(c, &io);
	rdp_buf_clear(&io);
	assert(rdp_sec_encode_demand_active(&io, 0x000103EAU, width, height, RDP_MCS_IO_CHANNEL) == RDP_OK);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_USER_BASE, RDP_MCS_IO_CHANNEL, io.data, io.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	error = rdp_client_feed(c, tpkt.data, tpkt.len);
	if (error == RDP_OK) {
		rdp_buf_clear(&io);
		assert(rdp_sec_encode_share_data_fontmap(&io, 0x000103EAU, RDP_MCS_IO_CHANNEL) == RDP_OK);
		feed_io(c, &io);
		assert(cp.connected == 1);
		if (out_w != NULL)
			*out_w = cp.width;

		/* Returns the height too. */
		if (out_h != NULL)
			*out_h = cp.height;
	} else {
		assert(cp.connected == 0);
		assert(rdp_client_is_connected(c) == 0);
	}

	/* Releases everything. */
	rdp_buf_free(&io);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
	return error;
}

/* Tests dimension range checks on DemandActive, RESET_GRAPHICS, CREATE_SURFACE, and client APIs. */
static void
test_dimension_bounds(void)
{
	static const uint32_t bad_reset[][2] = {
		{ 0U, 0U },
		{ 0U, 720U },
		{ 1280U, 0U },
		{ 8193U, 720U },
		{ 1280U, 8193U },
		{ 65536U, 65536U },
		{ 0x80000000U, 0x80000000U }
	};
	static const uint32_t bad_active[][2] = {
		{ 0U, 720U },
		{ 1280U, 0U },
		{ 8193U, 720U },
		{ 1280U, 8193U },
		{ 65535U, 65535U }
	};
	static const uint16_t bad_surf[][2] = {
		{ 0U, 720U },
		{ 1280U, 0U },
		{ 8193U, 720U },
		{ 1280U, 8193U }
	};
	struct ack_ctx x;
	struct rdp_callbacks ccb;
	struct rdp_client *c;
	struct rdp_client_config ccfg;
	struct loopback_peer cp;
	struct rdp_buf gfx;
	uint32_t w;
	uint32_t h;
	size_t i;

	/* DemandActive 0x0 keeps the initial dimensions; 1x1 and 8192x8192 succeed. */
	w = 0U;
	h = 0U;
	assert(demand_active_with_size(0U, 0U, &w, &h) == RDP_OK);
	assert(w == 1280U && h == 720U);
	assert(demand_active_with_size(1U, 1U, &w, &h) == RDP_OK);
	assert(w == 1U && h == 1U);
	assert(demand_active_with_size(8192U, 8192U, &w, &h) == RDP_OK);
	assert(w == 8192U && h == 8192U);

	/* Out-of-range DemandActive dimensions fail with RDP_ERR_PROTO. */
	for (i = 0U; i < sizeof(bad_active) / sizeof(bad_active[0]); i++)
		assert(demand_active_with_size(bad_active[i][0], bad_active[i][1], NULL, NULL) == RDP_ERR_PROTO);

	/* Valid RESET_GRAPHICS boundaries succeed and notify on_resize. */
	rdp_buf_init(&gfx);
	ack_open(&x);
	x.cp.resize_called = 0;
	assert(rdp_gfx_encode_reset_graphics(&gfx, 1U, 1U) == RDP_OK);
	assert(feed_gfx_pdu(x.c, &gfx) == RDP_OK);
	assert(rdp_client_is_connected(x.c) == 1);
	rdp_buf_clear(&gfx);
	assert(rdp_gfx_encode_reset_graphics(&gfx, 8192U, 8192U) == RDP_OK);
	assert(feed_gfx_pdu(x.c, &gfx) == RDP_OK);
	assert(rdp_client_is_connected(x.c) == 1);
	ack_close(&x);

	/* Out-of-range RESET_GRAPHICS dimensions fail with RDP_ERR_PROTO and disconnect. */
	for (i = 0U; i < sizeof(bad_reset) / sizeof(bad_reset[0]); i++) {
		ack_open(&x);
		x.cp.resize_called = 0;
		rdp_buf_clear(&gfx);
		assert(rdp_gfx_encode_reset_graphics(&gfx, bad_reset[i][0], bad_reset[i][1]) == RDP_OK);
		assert(feed_gfx_pdu(x.c, &gfx) == RDP_ERR_PROTO);
		assert(x.cp.resize_called == 0);
		assert(rdp_client_is_connected(x.c) == 0);
		ack_close(&x);
	}

	/* Out-of-range CREATE_SURFACE dimensions fail with RDP_ERR_PROTO and disconnect. */
	for (i = 0U; i < sizeof(bad_surf) / sizeof(bad_surf[0]); i++) {
		ack_open(&x);
		rdp_buf_clear(&gfx);
		assert(rdp_gfx_encode_create_surface(&gfx, 0U, bad_surf[i][0], bad_surf[i][1]) == RDP_OK);
		assert(feed_gfx_pdu(x.c, &gfx) == RDP_ERR_PROTO);
		assert(rdp_client_is_connected(x.c) == 0);
		ack_close(&x);
	}

	/* Out-of-range client API arguments return RDP_ERR_INVAL. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 8193U;
	ccfg.height = 720U;
	assert(rdp_client_connect(c, &ccfg) == RDP_ERR_INVAL);
	ccfg.width = 1280U;
	ccfg.height = 8193U;
	assert(rdp_client_connect(c, &ccfg) == RDP_ERR_INVAL);
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);

	/* A size outside what the protocol allows is refused. */
	ack_open(&x);
	assert(rdp_client_request_resize(x.c, 8193U, 720U) == RDP_ERR_INVAL);
	assert(rdp_client_request_resize(x.c, 1280U, 8193U) == RDP_ERR_INVAL);
	ack_close(&x);
	rdp_buf_free(&gfx);
}

/* Tests rectangle validation on WIRE_TO_SURFACE_1 destRect and AVC region rectangles. */
static void
test_gfx_rect_bounds(void)
{
	static const struct rdp_avc_rect bad_rects[] = {
		{ 10U, 0U, 10U, 20U },
		{ 20U, 0U, 10U, 20U },
		{ 0U, 10U, 20U, 10U },
		{ 0U, 20U, 20U, 10U },
		{ 0U, 0U, 8193U, 20U },
		{ 0U, 0U, 20U, 8193U }
	};
	struct ack_ctx x;
	struct rdp_buf gfx;
	struct rdp_avc_stream avc;
	struct rdp_avc_quant quant;
	uint8_t data[16];
	size_t i;

	/* Makes a picture of one color. */
	rdp_buf_init(&gfx);
	memset(data, 0x22, sizeof(data));
	quant.qp = 22U;
	quant.quality = 100U;

	/* Invalid AVC420 regionRects fail with RDP_ERR_PROTO and disconnect. */
	for (i = 0U; i < sizeof(bad_rects) / sizeof(bad_rects[0]); i++) {
		ack_open(&x);
		memset(&avc, 0, sizeof(avc));
		avc.luma.rect_count = 1U;
		avc.luma.rects = &bad_rects[i];
		avc.luma.quants = &quant;
		avc.luma.data = data;
		avc.luma.data_len = sizeof(data);
		rdp_buf_clear(&gfx);
		assert(rdp_gfx_encode_wire_to_surface_avc(&gfx, 0U, RDP_GFX_CODEC_AVC420, 1280U, 720U, &avc) == RDP_OK);
		assert(feed_gfx_pdu(x.c, &gfx) == RDP_ERR_PROTO);
		assert(rdp_client_is_connected(x.c) == 0);
		ack_close(&x);
	}

	/* Invalid destRect (width > 8192) fails with RDP_ERR_PROTO and disconnect. */
	ack_open(&x);
	memset(&avc, 0, sizeof(avc));
	avc.luma.rect_count = 1U;
	avc.luma.rects = &x.rect;
	avc.luma.quants = &quant;
	avc.luma.data = data;
	avc.luma.data_len = sizeof(data);
	rdp_buf_clear(&gfx);
	assert(rdp_gfx_encode_wire_to_surface_avc(&gfx, 0U, RDP_GFX_CODEC_AVC420, 8193U, 720U, &avc) == RDP_OK);
	assert(feed_gfx_pdu(x.c, &gfx) == RDP_ERR_PROTO);
	assert(rdp_client_is_connected(x.c) == 0);
	ack_close(&x);

	/* Invalid destRect (0x0) fails with RDP_ERR_PROTO and disconnect. */
	ack_open(&x);
	rdp_buf_clear(&gfx);
	assert(rdp_gfx_encode_wire_to_surface_avc(&gfx, 0U, RDP_GFX_CODEC_AVC420, 0U, 0U, &avc) == RDP_OK);
	assert(feed_gfx_pdu(x.c, &gfx) == RDP_ERR_PROTO);
	assert(rdp_client_is_connected(x.c) == 0);
	ack_close(&x);
	rdp_buf_free(&gfx);
}

/* Tests dimension range validation on the server side (MCS Connect-Initial, RDPEDISP, and APIs). */
static void
test_server_dimension_bounds(void)
{
	struct loopback_peer sp;
	struct rdp_callbacks scb;
	struct rdp_server_config scfg;
	struct rdp_server *s;
	struct rdp_buf disp;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	struct rdp_buf cr;
	uint32_t w;
	uint32_t h;

	/* Server config outside 1..8192 is refused. */
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&sp.tx);
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 8193U;
	scfg.height = 720U;
	assert(rdp_server_create(&scb, &sp, &scfg) == NULL);

	/* RDPEDISP monitor layout decoder rejects 0 and > 8192. */
	rdp_buf_init(&disp);
	assert(rdp_disp_encode_monitor_layout(&disp, 0U, 720U) == RDP_OK);
	assert(rdp_disp_decode_monitor_layout(disp.data, disp.len, &w, &h) == RDP_ERR_PROTO);
	rdp_buf_clear(&disp);
	assert(rdp_disp_encode_monitor_layout(&disp, 8193U, 720U) == RDP_OK);
	assert(rdp_disp_decode_monitor_layout(disp.data, disp.len, &w, &h) == RDP_ERR_PROTO);
	rdp_buf_clear(&disp);
	assert(rdp_disp_encode_monitor_layout(&disp, 0x80000000U, 100U) == RDP_OK);
	assert(rdp_disp_decode_monitor_layout(disp.data, disp.len, &w, &h) == RDP_ERR_PROTO);
	rdp_buf_free(&disp);

	/* Server rejects MCS Connect-Initial with dimensions > 8192. */
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	assert(rdp_server_resize(s, 8193U, 720U) == RDP_ERR_INVAL);
	rdp_buf_init(&cr);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_x224_encode_cr(&cr, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_server_feed(s, cr.data, cr.len) == RDP_OK);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_mcs_encode_connect_initial(&mcs, 8193U, 720U, 1, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	assert(rdp_server_feed(s, tpkt.data, tpkt.len) == RDP_ERR_PROTO);
	rdp_buf_free(&cr);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	rdp_server_destroy(s);
	rdp_buf_free(&sp.tx);
}

/* One end of the TLS-only session, keeping every byte it sent. */
struct sec0_peer {
	struct rdp_buf tx;
	struct rdp_buf all_tx;
	int tls_needed;
	int connected;
	struct rdp_server *srv;
};

/* Queues outgoing bytes and keeps a copy of all of them. */
static int
sec0_send(
	void *u,
	const uint8_t *d,
	size_t n)
{
	struct sec0_peer *p;

	/* Keeps the bytes to send and a copy of all of them. */
	p = (struct sec0_peer *)u;
	assert(rdp_buf_append(&p->tx, d, n) == RDP_OK);
	assert(rdp_buf_append(&p->all_tx, d, n) == RDP_OK);
	return 0;
}

/* Records that TLS is wanted. */
static void
sec0_tls(
	void *u)
{
	((struct sec0_peer *)u)->tls_needed = 1;
}

/* Records that the session is up. */
static void
sec0_conn(
	void *u,
	uint32_t w,
	uint32_t h)
{
	UNUSED_PARAMETER(w);
	UNUSED_PARAMETER(h);
	((struct sec0_peer *)u)->connected = 1;
}

/* Accepts whoever logs on. */
static void
sec0_auth(
	void *u,
	const char *d,
	const char *us,
	const char *pw)
{
	struct sec0_peer *p;

	UNUSED_PARAMETER(d);
	UNUSED_PARAMETER(us);
	UNUSED_PARAMETER(pw);
	p = (struct sec0_peer *)u;
	assert(rdp_server_accept_auth(p->srv) == RDP_OK);
}

/* Carries the bytes both ways until neither side has more. */
static void
sec0_pump(
	struct rdp_client *c,
	struct sec0_peer *cp,
	struct rdp_server *s,
	struct sec0_peer *sp)
{
	int moved;
	uint8_t *tmp;
	size_t n;

	/* Repeats until neither side moved anything. */
	moved = 1;
	while (moved != 0) {
		moved = 0;
		if (cp->tx.len > 0U) {
			/* Takes the queued bytes before the peer queues more. */
			tmp = (uint8_t *)malloc(cp->tx.len);
			n = cp->tx.len;
			assert(tmp != NULL);
			memcpy(tmp, cp->tx.data, n);
			rdp_buf_clear(&cp->tx);
			assert(rdp_server_feed(s, tmp, n) == RDP_OK);
			free(tmp);
			moved = 1;
		}

		/* Then the server's bytes to the client. */
		if (sp->tx.len > 0U) {
			/* Takes the queued bytes before the peer queues more. */
			tmp = (uint8_t *)malloc(sp->tx.len);
			n = sp->tx.len;
			assert(tmp != NULL);
			memcpy(tmp, sp->tx.data, n);
			rdp_buf_clear(&sp->tx);
			assert(rdp_client_feed(c, tmp, n) == RDP_OK);
			free(tmp);
			moved = 1;
		}
	}
}

/* Reads a little-endian 16-bit value of a test buffer. */
static uint16_t
test_le16(
	const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* Reads a little-endian 32-bit value of a test buffer. */
static uint32_t
test_le32(
	const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
 * The Confirm Active of the client: the lengths agree, the sets are counted,
 * the order and input sets describe what is drawn and the keyboard, and the
 * surface command and frame acknowledge sets are not sent.
 */
static void
test_confirm_active_sets(
	uint32_t configured,
	uint32_t layout,
	uint32_t type,
	uint32_t subtype)
{
	struct rdp_buf out;
	const uint8_t *p;
	size_t at;
	size_t end;
	uint16_t count;
	uint16_t seen;
	uint16_t set_type;
	uint16_t set_len;
	int has_general;
	int has_bitmap;
	int has_order;
	int has_input;

	/* Builds the Confirm Active and reads its header. */
	rdp_buf_init(&out);
	assert(rdp_sec_encode_confirm_active(&out, 0x1000EAU, 1280U, 720U, 1002U, configured) == RDP_OK);
	p = out.data;
	assert(test_le16(p) == out.len);
	assert(test_le16(p + 2) == RDP_PDUTYPE_CONFIRMACTIVE);
	assert(test_le16(p + 10) == 0x03EAU);
	assert(test_le16(p + 12) == 4U);
	assert(memcmp(p + 16, "RDP", 4U) == 0);
	count = test_le16(p + 20);
	assert(count == 13U);
	end = out.len;
	assert(test_le16(p + 14) == end - 20U);

	/* Walks every set to the end of the PDU. */
	has_general = 0;
	has_bitmap = 0;
	has_order = 0;
	has_input = 0;
	seen = 0U;
	for (at = 24U; at < end; at += set_len) {
		set_type = test_le16(p + at);
		set_len = test_le16(p + at + 2U);
		assert(set_len >= 4U && set_len <= end - at);
		assert(set_type != 0x001CU && set_type != 0x001EU);

		/* The client takes Fast-Path output, which needs both flags, and no more. */
		if (set_type == 0x0001U) {
			assert(set_len == 24U);
			test_general_set(p + at, 0x0005U);
			has_general = 1;
		}

		/* The bitmap set takes several rectangles in an update. */
		if (set_type == 0x0002U) {
			assert(set_len == 28U);
			assert(test_le16(p + at + 22U) == 0U);
			assert(test_le16(p + at + 24U) == 1U);
			has_bitmap = 1;
		}

		/* The order set takes no drawing order. */
		if (set_type == 0x0003U) {
			assert(set_len == 88U);
			assert(test_le16(p + at + 24U) == 1U);
			assert(test_le16(p + at + 26U) == 20U);
			assert(test_le16(p + at + 30U) == 1U);
			assert(test_le16(p + at + 34U) == 0x000AU);
			has_order = 1;
		}

		/* The input set names the keyboard. */
		if (set_type == 0x000DU) {
			assert(set_len == 88U);
			assert(test_le32(p + at + 8U) == layout);
			assert(test_le32(p + at + 12U) == type);
			assert(test_le32(p + at + 16U) == subtype);
			assert(test_le32(p + at + 20U) == 12U);
			has_input = 1;
		}

		/* Counts this set. */
		seen++;
	}

	/* The sets fill the message exactly. */
	assert(at == end);
	assert(seen == count);
	assert(has_general == 1 && has_bitmap == 1);
	assert(has_order == 1 && has_input == 1);
	rdp_buf_free(&out);
}

/*
 * Every byte of a General Capability Set (MS-RDPBCGR 2.2.7.1.1): extraFlags is
 * at 14, between the zero compressionTypes and updateCapabilityFlag.
 */
static void
test_general_set(
	const uint8_t *set,
	uint16_t extra_flags)
{
	uint8_t want[24];

	/* The type, the length, Windows NT and the protocol version, then zeros. */
	memset(want, 0, sizeof(want));
	want[0] = 1U;
	want[2] = 24U;
	want[4] = 1U;
	want[6] = 3U;
	want[9] = 2U;

	/* The flags are the only other field that is not zero. */
	want[14] = (uint8_t)(extra_flags & 0xFFU);
	want[15] = (uint8_t)(extra_flags >> 8);
	assert(memcmp(set, want, sizeof(want)) == 0);
}

/*
 * The Demand Active of the server: the sets are counted, and they offer only
 * what the server does.
 */
static void
test_demand_active_sets(void)
{
	static const uint16_t lengths[][2] = {
		{ 0x0001U, 24U },
		{ 0x0002U, 28U },
		{ 0x0003U, 88U },
		{ 0x0008U, 10U },
		{ 0x0009U, 8U },
		{ 0x000DU, 88U },
		{ 0x0014U, 12U },
		{ 0x001CU, 12U },
		{ 0x001AU, 8U },
		{ 0x001EU, 8U }
	};
	const uint8_t *sets[10];
	struct rdp_buf out;
	size_t at;
	size_t i;

	/* Builds the Demand Active and reads its header. */
	rdp_buf_init(&out);
	assert(rdp_sec_encode_demand_active(&out, 0x000103EAU, 1280U, 720U, RDP_MCS_IO_CHANNEL) == RDP_OK);
	assert(test_le16(out.data) == out.len);
	assert(test_le16(out.data + 18) == 10U);

	/* Finds each set where the one before it ends. */
	at = 22U;
	for (i = 0U; i < 10U; i++) {
		sets[i] = out.data + at;
		assert(test_le16(sets[i]) == lengths[i][0]);
		assert(test_le16(sets[i] + 2) == lengths[i][1]);
		at += lengths[i][1];
	}

	/* The session ID is all that follows. */
	assert(at + 4U == out.len);

	/* The server sends no Fast-Path output, long logon information or cookie. */
	test_general_set(sets[0], 0U);

	/* The bitmap set takes several rectangles in an update. */
	assert(test_le16(sets[1] + 12) == 1280U);
	assert(test_le16(sets[1] + 14) == 720U);
	assert(test_le16(sets[1] + 24) == 1U);

	/* The orders and the input. */
	test_server_order_and_input(sets[2], sets[5]);
	rdp_buf_free(&out);
}

/* The server's order set negotiates and names no order; its input set offers only events it reads. */
static void
test_server_order_and_input(
	const uint8_t *order,
	const uint8_t *input)
{
	uint16_t flags;
	size_t i;

	/* No byte of orderSupport is set. */
	assert(test_le16(order + 34) == 0x000AU);
	for (i = 36U; i < 88U; i++)
		assert(order[i] == 0U);

	/* Scancodes, Unicode and Fast-Path input; the extended mouse event is not read. */
	flags = test_le16(input + 4);
	assert(flags == 0x0031U);
	for (i = 6U; i < 88U; i++)
		assert(input[i] == 0U);
}

/* The Client Core Data names the same keyboard as the input set. */
static void
test_core_keyboard(
	uint32_t configured,
	uint32_t layout,
	uint32_t type,
	uint32_t subtype)
{
	struct rdp_buf out;
	size_t at;
	uint16_t type_here;
	uint16_t length_here;

	/* Builds the Connect Initial with this keyboard. */
	rdp_buf_init(&out);
	assert(rdp_mcs_encode_connect_initial(&out, 1280U, 720U, 1, RDP_NEG_PROTO_SSL, configured) == RDP_OK);
	for (at = 0U; at + 68U < out.len; at++) {
		/* A block is named by its type and its length. */
		type_here = test_le16(out.data + at);
		length_here = test_le16(out.data + at + 2U);
		if (type_here == 0xC001U && length_here == 216U)
			break;
	}

	/* The block holds the keyboard. */
	assert(at + 68U < out.len);
	assert(test_le32(out.data + at + 16U) == layout);
	assert(test_le32(out.data + at + 56U) == type);
	assert(test_le32(out.data + at + 60U) == subtype);
	assert(test_le32(out.data + at + 64U) == 12U);
	rdp_buf_free(&out);
}

/* The Client Core Data names the protocol the server selected (MS-RDPBCGR 2.2.1.3.2). */
static void
test_core_protocol(
	uint32_t protocol)
{
	struct rdp_buf out;
	size_t at;
	uint16_t type_here;
	uint16_t length_here;

	/* Builds the Connect Initial with this protocol. */
	rdp_buf_init(&out);
	assert(rdp_mcs_encode_connect_initial(&out, 1280U, 720U, 1, protocol, 0U) == RDP_OK);

	/* Finds the Client Core Data block; serverSelectedProtocol is its last field. */
	for (at = 0U; at + 216U <= out.len; at++) {
		/* A block is named by its type and its length. */
		type_here = test_le16(out.data + at);
		length_here = test_le16(out.data + at + 2U);
		if (type_here == 0xC001U && length_here == 216U)
			break;
	}

	/* The last field is the selected protocol. */
	assert(at + 216U <= out.len);
	assert(test_le32(out.data + at + 212U) == protocol);
	rdp_buf_free(&out);
}

/* The capability sets and keyboard the client describes. */
static void
test_client_description(void)
{
	test_confirm_active_sets(0U, 0x409U, 4U, 0U);
	test_confirm_active_sets(0x411U, 0x411U, 7U, 2U);
	test_confirm_active_sets(0x40CU, 0x40CU, 4U, 0U);
	test_core_keyboard(0U, 0x409U, 4U, 0U);
	test_core_keyboard(0x411U, 0x411U, 7U, 2U);
	test_core_protocol(RDP_NEG_PROTO_SSL);
	test_core_protocol(RDP_NEG_PROTO_HYBRID);
	test_core_protocol(RDP_NEG_PROTO_HYBRID_EX);
}

/*
 * Verifies the bytes of a TLS-only session: the client's are the ones of the
 * connection sequence, and the server's are unchanged.
 */
static void
test_security0_exact_bytes(void)
{
	uint64_t server_hash;
	size_t at;
	static const uint8_t golden[1558] = {
		0x03U, 0x00U, 0x00U, 0x13U, 0x0EU, 0xE0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x08U, 0x00U, 0x01U,
		0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x01U, 0x81U, 0x02U, 0xF0U, 0x80U, 0x7FU, 0x65U, 0x82U, 0x01U, 0x75U, 0x04U,
		0x01U, 0x01U, 0x04U, 0x01U, 0x01U, 0x01U, 0x01U, 0xFFU, 0x30U, 0x1AU, 0x02U, 0x01U, 0x22U, 0x02U, 0x01U, 0x02U,
		0x02U, 0x01U, 0x00U, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x00U, 0x02U, 0x01U, 0x01U, 0x02U, 0x03U, 0x00U, 0xFFU,
		0xFFU, 0x02U, 0x01U, 0x02U, 0x30U, 0x19U, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x01U, 0x02U,
		0x01U, 0x01U, 0x02U, 0x01U, 0x00U, 0x02U, 0x01U, 0x01U, 0x02U, 0x02U, 0x04U, 0x20U, 0x02U, 0x01U, 0x02U, 0x30U,
		0x20U, 0x02U, 0x03U, 0x00U, 0xFFU, 0xFFU, 0x02U, 0x03U, 0x00U, 0xFCU, 0x17U, 0x02U, 0x03U, 0x00U, 0xFFU, 0xFFU,
		0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x00U, 0x02U, 0x01U, 0x01U, 0x02U, 0x03U, 0x00U, 0xFFU, 0xFFU, 0x02U, 0x01U,
		0x02U, 0x04U, 0x82U, 0x01U, 0x0FU, 0x00U, 0x05U, 0x00U, 0x14U, 0x7CU, 0x00U, 0x01U, 0x81U, 0x06U, 0x00U, 0x08U,
		0x00U, 0x10U, 0x00U, 0x01U, 0xC0U, 0x00U, 0x44U, 0x75U, 0x63U, 0x61U, 0x80U, 0xF8U, 0x01U, 0xC0U, 0xD8U, 0x00U,
		0x04U, 0x00U, 0x08U, 0x00U, 0x00U, 0x05U, 0xD0U, 0x02U, 0x01U, 0xCAU, 0x03U, 0xAAU, 0x09U, 0x04U, 0x00U, 0x00U,
		0x28U, 0x0AU, 0x00U, 0x00U, 0x7AU, 0x00U, 0x65U, 0x00U, 0x64U, 0x00U, 0x42U, 0x00U, 0x53U, 0x00U, 0x44U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x01U, 0xCAU, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x18U, 0x00U, 0x0FU, 0x00U, 0x03U, 0x04U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U, 0x02U, 0xC0U, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x03U, 0xC0U, 0x14U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x64U, 0x72U, 0x64U, 0x79U, 0x6EU, 0x76U, 0x63U, 0x00U,
		0x00U, 0x00U, 0x80U, 0xC0U, 0x03U, 0x00U, 0x00U, 0x0CU, 0x02U, 0xF0U, 0x80U, 0x04U, 0x01U, 0x00U, 0x01U, 0x00U,
		0x03U, 0x00U, 0x00U, 0x08U, 0x02U, 0xF0U, 0x80U, 0x28U, 0x03U, 0x00U, 0x00U, 0x0CU, 0x02U, 0xF0U, 0x80U, 0x38U,
		0x00U, 0x01U, 0x03U, 0xEBU, 0x03U, 0x00U, 0x00U, 0x0CU, 0x02U, 0xF0U, 0x80U, 0x38U, 0x00U, 0x01U, 0x03U, 0xEAU,
		0x03U, 0x00U, 0x00U, 0x0CU, 0x02U, 0xF0U, 0x80U, 0x38U, 0x00U, 0x01U, 0x03U, 0xECU, 0x03U, 0x00U, 0x01U, 0x07U,
		0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xEBU, 0x70U, 0x80U, 0xF8U, 0x40U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x5BU, 0x01U, 0x0AU, 0x00U, 0x06U, 0x00U, 0x06U, 0x00U, 0x0EU, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x5AU, 0x00U, 0x45U, 0x00U, 0x44U, 0x00U, 0x00U, 0x00U, 0x61U, 0x00U, 0x77U, 0x00U, 0x65U, 0x00U, 0x00U,
		0x00U, 0x70U, 0x00U, 0x61U, 0x00U, 0x73U, 0x00U, 0x73U, 0x00U, 0x31U, 0x00U, 0x32U, 0x00U, 0x33U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x01U, 0xA9U, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xEBU, 0x70U,
		0x81U, 0x9AU, 0x9AU, 0x01U, 0x13U, 0x00U, 0xEAU, 0x03U, 0xEAU, 0x03U, 0x01U, 0x00U, 0xEAU, 0x03U, 0x04U, 0x00U,
		0x86U, 0x01U, 0x52U, 0x44U, 0x50U, 0x00U, 0x0DU, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x18U, 0x00U, 0x01U, 0x00U,
		0x03U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x02U, 0x00U, 0x1CU, 0x00U, 0x20U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U, 0x05U,
		0xD0U, 0x02U, 0x00U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U,
		0x58U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x14U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U,
		0x0AU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x28U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x08U, 0x00U,
		0x0AU, 0x00U, 0x01U, 0x00U, 0x14U, 0x00U, 0x14U, 0x00U, 0x09U, 0x00U, 0x08U, 0x00U, 0xEAU, 0x03U, 0x00U, 0x00U,
		0x0DU, 0x00U, 0x58U, 0x00U, 0x35U, 0x00U, 0x00U, 0x00U, 0x09U, 0x04U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0FU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x10U, 0x00U, 0x34U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x11U, 0x00U, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x14U, 0x00U, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x40U, 0x06U, 0x00U, 0x00U, 0x0CU, 0x00U, 0x08U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x1AU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x03U, 0x00U, 0x00U, 0x24U,
		0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xEBU, 0x70U, 0x16U, 0x16U, 0x00U, 0x17U, 0x00U, 0xEAU, 0x03U,
		0xEAU, 0x03U, 0x01U, 0x00U, 0x00U, 0x01U, 0x08U, 0x00U, 0x1FU, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0xEBU, 0x03U,
		0x03U, 0x00U, 0x00U, 0x28U, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xEBU, 0x70U, 0x1AU, 0x1AU, 0x00U,
		0x17U, 0x00U, 0xEAU, 0x03U, 0xEAU, 0x03U, 0x01U, 0x00U, 0x00U, 0x01U, 0x0CU, 0x00U, 0x14U, 0x00U, 0x00U, 0x00U,
		0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x28U, 0x02U, 0xF0U, 0x80U, 0x64U,
		0x00U, 0x01U, 0x03U, 0xEBU, 0x70U, 0x1AU, 0x1AU, 0x00U, 0x17U, 0x00U, 0xEAU, 0x03U, 0xEAU, 0x03U, 0x01U, 0x00U,
		0x00U, 0x01U, 0x0CU, 0x00U, 0x14U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x03U, 0x00U, 0x00U, 0x28U, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xEBU, 0x70U, 0x1AU, 0x1AU, 0x00U,
		0x17U, 0x00U, 0xEAU, 0x03U, 0xEAU, 0x03U, 0x01U, 0x00U, 0x00U, 0x01U, 0x0CU, 0x00U, 0x27U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x32U, 0x00U, 0x03U, 0x00U, 0x00U, 0x1AU, 0x02U, 0xF0U, 0x80U, 0x64U,
		0x00U, 0x01U, 0x03U, 0xECU, 0x70U, 0x0CU, 0x04U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U, 0x50U, 0x00U,
		0x02U, 0x00U, 0x03U, 0x00U, 0x00U, 0x1CU, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xECU, 0x70U, 0x0EU,
		0x06U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U, 0x10U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U,
		0x00U, 0x46U, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xECU, 0x70U, 0x38U, 0x30U, 0x00U, 0x00U, 0x00U,
		0x03U, 0x00U, 0x00U, 0x00U, 0x30U, 0x01U, 0x12U, 0x00U, 0x00U, 0x00U, 0x2EU, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U,
		0x00U, 0x06U, 0x0AU, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x04U, 0x0AU, 0x00U,
		0x04U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x05U, 0x01U, 0x08U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x11U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x1CU, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xECU,
		0x70U, 0x0EU, 0x06U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U, 0x10U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x04U, 0x04U, 0x00U, 0x1EU, 0x04U, 0x09U, 0x20U, 0x00U, 0x08U, 0x64U, 0x00U, 0xC8U, 0x00U, 0x03U, 0x00U, 0x00U,
		0x50U, 0x02U, 0xF0U, 0x80U, 0x64U, 0x00U, 0x01U, 0x03U, 0xECU, 0x70U, 0x42U, 0x3AU, 0x00U, 0x00U, 0x00U, 0x03U,
		0x00U, 0x00U, 0x00U, 0x30U, 0x02U, 0x02U, 0x00U, 0x00U, 0x00U, 0x38U, 0x00U, 0x00U, 0x00U, 0x28U, 0x00U, 0x00U,
		0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x80U, 0x07U, 0x00U, 0x00U, 0x38U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x64U, 0x00U, 0x00U, 0x00U, 0x64U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U,
		0x09U, 0x02U, 0xF0U, 0x80U, 0x21U, 0x80U,
	};
	struct sec0_peer cp;
	struct sec0_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	struct rdp_server_config scfg;

	/* Starts both ends from nothing. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&cp.all_tx);
	rdp_buf_init(&sp.tx);
	rdp_buf_init(&sp.all_tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = sec0_send;
	ccb.on_tls_required = sec0_tls;
	ccb.on_connected = sec0_conn;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = sec0_send;
	scb.on_tls_required = sec0_tls;
	scb.on_connected = sec0_conn;
	scb.on_auth_request = sec0_auth;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 1280U;
	scfg.height = 720U;
	s = rdp_server_create(&scb, &sp, &scfg);
	assert(s != NULL);
	sp.srv = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.domain = "ZED";
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.client_name = "hosttest";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	sec0_pump(c, &cp, s, &sp);
	assert(cp.tls_needed == 1 && sp.tls_needed == 1);
	assert(rdp_client_selected_protocol(c) == RDP_NEG_PROTO_SSL);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	sec0_pump(c, &cp, s, &sp);
	assert(cp.connected == 1 && sp.connected == 1);
	assert(rdp_client_send_key(c, 0x1EU, 0U) == RDP_OK);
	assert(rdp_client_send_mouse(c, RDP_PTR_FLAG_MOVE, 100U, 200U) == RDP_OK);
	assert(rdp_client_request_resize(c, 1920U, 1080U) == RDP_OK);
	assert(rdp_client_disconnect(c) == RDP_OK);
	sec0_pump(c, &cp, s, &sp);
	assert(cp.all_tx.len == sizeof(golden));
	assert(memcmp(cp.all_tx.data, golden, sizeof(golden)) == 0);
	assert(sp.all_tx.len == 1396U);
	server_hash = 0xcbf29ce484222325ULL;
	for (at = 0U; at < sp.all_tx.len; at++) {
		server_hash ^= sp.all_tx.data[at];
		server_hash *= 0x100000001b3ULL;
	}

	/* The server still sends the recorded bytes. */
	assert(server_hash == 0x8849c3739c2644ccULL);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&cp.all_tx);
	rdp_buf_free(&sp.tx);
	rdp_buf_free(&sp.all_tx);
}

/* Knows the hash of the one account the NLA tests log on with. */
static int
nla_lookup_cb(
	void *user,
	const char *domain,
	const char *user_name,
	uint8_t out_nt_hash[16])
{
	int diff;

	/* Knows only the one account. */
	UNUSED_PARAMETER(user);
	UNUSED_PARAMETER(domain);
	diff = strcmp(user_name, "awe");
	if (diff != 0)
		return -1;

	/* Answers with the hash of its password. */
	rdp_ntlm_nt_hash("pass123", out_nt_hash);
	return 0;
}

/* Exercises NLA negotiation, server key check, X.224 trailing bytes, HYBRID_EX early result, and MCS tamper detection. */
static void
test_nla_negotiation_and_mcs(void)
{
	static const uint8_t mini_cert[] = {
		0x30U, 0x27U,
		0x30U, 0x25U,
		0x02U, 0x01U, 0x01U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x18U,
		0x30U, 0x00U,
		0x03U, 0x14U, 0x00U,
		0x30U, 0x11U, 0x02U, 0x03U, 0x01U, 0x00U, 0x01U,
		0x02U, 0x0AU, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU
	};
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_client_config ccfg;
	struct rdp_server_config scfg;
	struct rdp_client_statistics statistics;
	struct rdp_failure fail;
	struct rdp_buf cc;
	struct rdp_buf mcs_rsp;
	struct rdp_buf tpkt;
	uint32_t ref_code;
	static const uint8_t early_ok[4] = { 0x00U, 0x00U, 0x00U, 0x00U };
	static const uint8_t early_deny[4] = { 0x05U, 0x00U, 0x00U, 0x00U };
	struct rdp_ts_request err_ts;
	struct rdp_buf err_pdu;
	int mode;
	int sent_logon;

	/* 1. Full in-memory NLA loopback between rdp_client (NLA_OR_TLS) and rdp_server with NTLM lookup. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_tls_required = peer_on_tls;
	ccb.on_connected = peer_on_connected;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_tls_required = peer_on_tls;
	scb.on_connected = peer_on_connected;
	scb.on_auth_request = peer_on_auth;
	scb.on_ntlm_lookup = nla_lookup_cb;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 1280U;
	scfg.height = 720U;
	scfg.tls_cert_der = mini_cert;
	scfg.tls_cert_der_len = sizeof(mini_cert);
	s = rdp_server_create(&scb, &sp, &scfg);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.domain = "ZED";
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.client_name = "hosttest";
	ccfg.security = RDP_SECURITY_NLA_OR_TLS;
	ccfg.server_name = "desk.example";
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(cp.tls_needed == 1 && sp.tls_needed == 1);
	assert(rdp_client_selected_protocol(c) == RDP_NEG_PROTO_HYBRID);
	/* Calling tls_established before set_server_key must fail with RDP_ERR_STATE. */
	assert(rdp_client_tls_established(c) == RDP_ERR_STATE);
	assert(rdp_client_set_server_key(c, mini_cert, sizeof(mini_cert)) == RDP_OK);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(rdp_client_credentials_sent(c) == 1);
	assert(cp.connected == 1 && sp.connected == 1);
	rdp_client_statistics(c, &statistics);
	assert(statistics.credssp_version == 6U);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);

	/* 2. RDP_SECURITY_NLA against an SSL-selecting server fails with RDP_FAIL_NEGOTIATION code 5. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	ccfg.security = RDP_SECURITY_NLA;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	rdp_buf_init(&cc);
	assert(rdp_x224_encode_cc(&cc, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_client_feed(c, cc.data, cc.len) == RDP_ERR_UNSUPPORTED);
	assert(cp.tls_needed == 0);
	ref_code = 0U;
	assert(rdp_client_refusal(c, &ref_code) == 1 && ref_code == 5U);
	rdp_client_failure(c, &fail);
	assert(fail.kind == RDP_FAIL_NEGOTIATION && fail.code == 5U);
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);

	/* 3. Trailing bytes after X.224 CC must fail with RDP_FAIL_PROTOCOL BEFORE on_tls_required. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	ccfg.security = RDP_SECURITY_NLA_OR_TLS;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	assert(rdp_buf_append_u8(&cc, 0x03U) == RDP_OK);
	assert(rdp_client_feed(c, cc.data, cc.len) == RDP_ERR_PROTO);
	assert(cp.tls_needed == 0);
	rdp_client_failure(c, &fail);
	assert(fail.kind == RDP_FAIL_PROTOCOL);
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&cc);

	/* 4. Tampered clientRequestedProtocols in MCS Connect-Response yields RDP_FAIL_SERVER_KEY code 1. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	ccfg.security = RDP_SECURITY_NLA_OR_TLS;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	rdp_buf_init(&cc);
	assert(rdp_x224_encode_cc(&cc, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_client_feed(c, cc.data, cc.len) == RDP_OK);
	assert(cp.tls_needed == 1);
	assert(rdp_client_tls_established(c) == RDP_OK);
	rdp_buf_init(&mcs_rsp);
	rdp_buf_init(&tpkt);
	/* Client offered 0x0B; server echoes 0x01 (downgraded). */
	assert(rdp_mcs_encode_connect_response(&mcs_rsp, 1U, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs_rsp.data, mcs_rsp.len) == RDP_OK);
	assert(rdp_client_feed(c, tpkt.data, tpkt.len) == RDP_ERR_AUTH);
	rdp_client_failure(c, &fail);
	assert(fail.kind == RDP_FAIL_SERVER_KEY && fail.code == 1U);
	assert(rdp_client_credentials_sent(c) == 0);
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&cc);
	rdp_buf_free(&mcs_rsp);
	rdp_buf_free(&tpkt);

	/* 5. HYBRID_EX Early User Authorization Result: 0 succeeds, 5 fails ACCESS, 0x30 fails SIGN_IN. */
	for (mode = 0; mode < 4; mode++) {
		memset(&cp, 0, sizeof(cp));
		memset(&sp, 0, sizeof(sp));
		rdp_buf_init(&cp.tx);
		rdp_buf_init(&sp.tx);
		s = rdp_server_create(&scb, &sp, &scfg);
		assert(s != NULL);
		sp.srv_handle = s;
		c = rdp_client_create(&ccb, &cp);
		assert(c != NULL);
		ccfg.security = RDP_SECURITY_NLA_OR_TLS;
		assert(rdp_client_connect(c, &ccfg) == RDP_OK);
		assert(rdp_server_feed(s, cp.tx.data, cp.tx.len) == RDP_OK);
		rdp_buf_clear(&cp.tx);
		/* Modes 0..2 select HYBRID_EX; mode 3 keeps HYBRID for post-authInfo 0x30 TSRequest. */
		if (mode < 3) {
			rdp_buf_clear(&sp.tx);
			assert(rdp_x224_encode_cc(&sp.tx, RDP_NEG_PROTO_HYBRID_EX) == RDP_OK);
		}

		/* The client takes the choice and asks for TLS. */
		assert(rdp_client_feed(c, sp.tx.data, sp.tx.len) == RDP_OK);
		rdp_buf_clear(&sp.tx);
		assert(cp.tls_needed == 1 && sp.tls_needed == 1);
		assert(rdp_client_selected_protocol(c) ==
		       (mode < 3 ? RDP_NEG_PROTO_HYBRID_EX : RDP_NEG_PROTO_HYBRID));
		assert(rdp_client_set_server_key(c, mini_cert, sizeof(mini_cert)) == RDP_OK);
		assert(rdp_server_tls_established(s) == RDP_OK);
		assert(rdp_client_tls_established(c) == RDP_OK);
		/* Run NLA steps 1..4 until client sends authInfo. */
		sent_logon = rdp_client_credentials_sent(c);
		while (sent_logon == 0) {
			if (cp.tx.len > 0U) {
				assert(rdp_server_feed(s, cp.tx.data, cp.tx.len) == RDP_OK);
				rdp_buf_clear(&cp.tx);
			}

			/* Then the server's bytes to the client. */
			if (sp.tx.len > 0U) {
				assert(rdp_client_feed(c, sp.tx.data, sp.tx.len) == RDP_OK);
				rdp_buf_clear(&sp.tx);
			}

			/* Looks again after what crossed. */
			sent_logon = rdp_client_credentials_sent(c);
		}

		/* Each mode answers the early user authorization in its own way. */
		if (mode == 0) {
			/* HYBRID_EX Early Result 0 -> sends MCS and connects. */
			assert(rdp_server_feed(s, cp.tx.data, cp.tx.len) == RDP_OK);
			rdp_buf_clear(&cp.tx);
			assert(rdp_client_feed(c, early_ok, sizeof(early_ok)) == RDP_OK);
			pump_loopback(c, &cp, s, &sp, 0);
			assert(cp.connected == 1 && sp.connected == 1);
		} else if (mode == 1) {
			/* HYBRID_EX Early Result 5 -> RDP_FAIL_ACCESS, code 5. */
			assert(rdp_client_feed(c, early_deny, sizeof(early_deny)) == RDP_ERR_AUTH);
			rdp_client_failure(c, &fail);
			assert(fail.kind == RDP_FAIL_ACCESS && fail.code == 5U);
			assert(rdp_client_credentials_sent(c) == 1);
		} else if (mode == 2 || mode == 3) {
			/* 0x30 TSRequest errorCode after authInfo (HYBRID_EX and HYBRID). */
			memset(&err_ts, 0, sizeof(err_ts));
			err_ts.version = RDP_CREDSSP_VERSION;
			err_ts.has_error_code = 1;
			err_ts.error_code = (mode == 2) ? 0xC0000071U : 0xC000006DU;
			rdp_buf_init(&err_pdu);
			assert(rdp_ts_request_encode(&err_ts, &err_pdu) == RDP_OK);
			assert(err_pdu.len > 0U && err_pdu.data[0] == 0x30U);
			assert(rdp_client_feed(c, err_pdu.data, err_pdu.len) == RDP_ERR_AUTH);
			rdp_client_failure(c, &fail);
			assert(fail.kind == RDP_FAIL_SIGN_IN);
			assert(fail.code == err_ts.error_code);
			rdp_buf_free(&err_pdu);
		}

		/* Releases this round. */
		rdp_client_destroy(c);
		rdp_server_destroy(s);
		rdp_buf_free(&cp.tx);
		rdp_buf_free(&sp.tx);
	}

	/* 6. Disconnecting during RDP_CLI_NLA must NOT emit an MCS Disconnect PDU. */
	memset(&cp, 0, sizeof(cp));
	rdp_buf_init(&cp.tx);
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	ccfg.security = RDP_SECURITY_NLA_OR_TLS;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	rdp_buf_init(&cc);
	assert(rdp_x224_encode_cc(&cc, RDP_NEG_PROTO_HYBRID) == RDP_OK);
	assert(rdp_client_feed(c, cc.data, cc.len) == RDP_OK);
	assert(rdp_client_set_server_key(c, mini_cert, sizeof(mini_cert)) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	rdp_buf_clear(&cp.tx);
	assert(rdp_client_disconnect(c) == RDP_OK);
	assert(cp.tx.len == 0U);
	assert(rdp_client_credentials_sent(c) == 0);
	rdp_client_destroy(c);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&cc);

	/* 7. Tampered clientRequestedProtocols after NLA yields RDP_FAIL_SERVER_KEY with credentials_sent == 1. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	s = rdp_server_create(&scb, &sp, &scfg);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	ccfg.security = RDP_SECURITY_NLA_OR_TLS;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(rdp_client_set_server_key(c, mini_cert, sizeof(mini_cert)) == RDP_OK);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	sent_logon = rdp_client_credentials_sent(c);
	while (sent_logon == 0) {
		if (cp.tx.len > 0U) {
			assert(rdp_server_feed(s, cp.tx.data, cp.tx.len) == RDP_OK);
			rdp_buf_clear(&cp.tx);
		}

		/* Then the other direction. */
		if (sp.tx.len > 0U) {
			assert(rdp_client_feed(c, sp.tx.data, sp.tx.len) == RDP_OK);
			rdp_buf_clear(&sp.tx);
		}

		/* Looks again after what crossed. */
		sent_logon = rdp_client_credentials_sent(c);
	}

	/* Then the MCS answer arrives. */
	rdp_buf_init(&mcs_rsp);
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_connect_response(&mcs_rsp, 1U, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs_rsp.data, mcs_rsp.len) == RDP_OK);
	assert(rdp_client_feed(c, tpkt.data, tpkt.len) == RDP_ERR_AUTH);
	rdp_client_failure(c, &fail);
	assert(fail.kind == RDP_FAIL_SERVER_KEY && fail.code == 1U);
	assert(rdp_client_credentials_sent(c) == 1);
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
	rdp_buf_free(&mcs_rsp);
	rdp_buf_free(&tpkt);
}

/* A client that asks for no channel beyond the desktop's sends these very bytes. */
static void
test_no_clipboard_bytes(
	void)
{
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_buf sent;
	uint64_t hash;
	size_t i;

	/* Starts both ends from nothing. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	rdp_buf_init(&sent);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_connected = peer_on_connected;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.user_name = "awe";
	ccfg.password = "pass123";

	/* Runs the whole connection and keeps everything the client sent. */
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_and_keep(c, &cp, s, &sp, &sent);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_and_keep(c, &cp, s, &sp, &sent);
	assert(cp.connected == 1);

	/* The length and the FNV-1a hash of the bytes a client that asks for no channel sends. */
	hash = 0xcbf29ce484222325ULL;
	for (i = 0U; i < sent.len; i++)
		hash = (hash ^ sent.data[i]) * 0x100000001b3ULL;

	/* The client still sends them. */
	assert(sent.len == 1450U);
	assert(hash == 0x6e27626f38c21639ULL);

	/* Releases both ends. */
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
	rdp_buf_free(&sent);
}

/* The pump of pump_loopback, keeping the client's bytes. */
static void
pump_and_keep(
	struct rdp_client *c,
	struct loopback_peer *cp,
	struct rdp_server *s,
	struct loopback_peer *sp,
	struct rdp_buf *sent)
{
	struct rdp_buf tmp;
	int progress;

	/* Carries bytes until neither side sends more. */
	rdp_buf_init(&tmp);
	do {
		progress = 0;
		if (cp->tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, cp->tx.data, cp->tx.len) == RDP_OK);
			rdp_buf_clear(&cp->tx);
			assert(rdp_buf_append(sent, tmp.data, tmp.len) == RDP_OK);
			assert(rdp_server_feed(s, tmp.data, tmp.len) == RDP_OK);
			progress = 1;
		}

		/* Then the other direction. */
		if (sp->tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, sp->tx.data, sp->tx.len) == RDP_OK);
			rdp_buf_clear(&sp->tx);
			assert(rdp_client_feed(c, tmp.data, tmp.len) == RDP_OK);
			progress = 1;
		}
	} while (progress != 0);
	rdp_buf_free(&tmp);
}

/* The channel list a client names, and the IDs read from a server's answer. */
static void
test_static_channel_lists(
	void)
{
	static const uint8_t cs_net[32] = {
		0x03U, 0xC0U, 0x20U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U,
		'd', 'r', 'd', 'y', 'n', 'v', 'c', 0x00U, 0x00U, 0x00U, 0x80U, 0xC0U,
		'c', 'l', 'i', 'p', 'r', 'd', 'r', 0x00U, 0x00U, 0x00U, 0xA0U, 0xC0U
	};
	static const uint8_t ids[4] = { 0xECU, 0x03U, 0xEDU, 0x03U };
	struct rdp_mcs_connect_info info;
	struct rdp_buf out;
	size_t i;
	int found;
	int diff;

	/* Both channels are named, drdynvc first. */
	rdp_buf_init(&out);
	assert(rdp_mcs_encode_connect_initial(&out, 1280U, 720U, RDP_VC_DRDYNVC | RDP_VC_CLIPRDR, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	found = 0;
	for (i = 0U; i + sizeof(cs_net) <= out.len; i++) {
		/* Compares the bytes that start here. */
		diff = memcmp(out.data + i, cs_net, sizeof(cs_net));
		if (diff == 0)
			found = 1;
	}

	/* The two IDs are in the answer. */
	assert(found == 1);

	/* No channel, one channel and two channels in the answer. */
	rdp_buf_clear(&out);
	assert(rdp_mcs_encode_connect_response(&out, 0U, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_mcs_decode_connect_response(out.data, out.len, &info) == RDP_OK);
	assert(info.static_count == 0U);
	assert(info.has_drdynvc == 0);
	rdp_buf_clear(&out);
	assert(rdp_mcs_encode_connect_response(&out, 1U, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_mcs_decode_connect_response(out.data, out.len, &info) == RDP_OK);
	assert(info.static_count == 1U);
	assert(info.static_ids[0] == 1004U);
	assert(info.drdynvc_channel == 1004U);
	rdp_buf_clear(&out);
	assert(rdp_mcs_encode_connect_response(&out, 2U, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_mcs_decode_connect_response(out.data, out.len, &info) == RDP_OK);
	assert(info.static_count == 2U);
	assert(info.static_ids[0] == 1004U);
	assert(info.static_ids[1] == 1005U);

	/* The clipboard's ID given as 0, drdynvc's kept. */
	for (i = 0U; i + sizeof(ids) <= out.len; i++) {
		/* Looks for the two IDs as they were written. */
		diff = memcmp(out.data + i, ids, sizeof(ids));
		if (diff == 0) {
			out.data[i + 2U] = 0U;
			out.data[i + 3U] = 0U;
		}
	}

	/* The answer with two channels is read back. */
	assert(rdp_mcs_decode_connect_response(out.data, out.len, &info) == RDP_OK);
	assert(info.static_count == 2U);
	assert(info.static_ids[0] == 1004U);
	assert(info.static_ids[1] == 0U);
	rdp_buf_free(&out);
}

/* What a clipboard under test sent and told its owner. */
#define CLIP_SENT_MAX	32U

struct clip_record {
	struct rdp_buf sent[CLIP_SENT_MAX];
	size_t count;
	int ready;
	int offers;
	int has_text;
	int texts;
	int no_text;		/* The last text was NULL. */
	struct rdp_buf text;
	int requests;
};

/* Records a message the clipboard sends. */
static int
clip_record_send(
	void *ctx,
	const uint8_t *msg,
	size_t len)
{
	struct clip_record *r;

	/* Keeps a copy of the message. */
	r = (struct clip_record *)ctx;
	assert(r->count < CLIP_SENT_MAX);
	assert(rdp_buf_append(&r->sent[r->count], msg, len) == RDP_OK);
	r->count++;
	return RDP_OK;
}

/* Counts the times the clipboard became ready. */
static void
clip_record_ready(
	void *ctx)
{
	((struct clip_record *)ctx)->ready++;
}

/* Records an offer of the other side. */
static void
clip_record_offer(
	void *ctx,
	int has_text)
{
	struct clip_record *r;

	/* Records the offer. */
	r = (struct clip_record *)ctx;
	r->offers++;
	r->has_text = has_text;
}

/* Keeps the text received, or that there was none. */
static void
clip_record_text(
	void *ctx,
	const char *text,
	size_t len)
{
	struct clip_record *r;

	/* A new text replaces the last. */
	r = (struct clip_record *)ctx;
	r->texts++;
	rdp_buf_clear(&r->text);
	r->no_text = 0;
	if (text == NULL) {
		r->no_text = 1;
		assert(len == 0U);
		return;
	}

	/* The text is ended where its length says. */
	assert(text[len] == '\0');
	assert(rdp_buf_append(&r->text, text, len) == RDP_OK);
}

/* Counts a request for this side's text. */
static void
clip_record_request(
	void *ctx)
{
	((struct clip_record *)ctx)->requests++;
}

/* Sets up a clipboard that reports into r. */
static void
clip_open(
	struct clip_record *r,
	struct rdp_clip *clip)
{
	static const struct rdp_clip_ops ops = {
		clip_record_send, clip_record_ready, clip_record_offer,
		clip_record_text, clip_record_request
	};

	/* Starts the clipboard with an empty record. */
	memset(r, 0, sizeof(*r));
	rdp_clip_init(clip, &ops, r);
}

/* Releases what a record kept and forgets it. */
static void
clip_close(
	struct clip_record *r)
{
	size_t i;

	/* Releases every message. */
	for (i = 0U; i < CLIP_SENT_MAX; i++)
		rdp_buf_free(&r->sent[i]);

	/* Releases the text and forgets the record. */
	rdp_buf_free(&r->text);
	memset(r, 0, sizeof(*r));
}

/* Feeds one whole message, which must be taken. */
static void
clip_feed(
	struct rdp_clip *clip,
	const uint8_t *msg,
	size_t len)
{
	assert(rdp_clip_feed(clip, msg, len, 0) == RDP_OK);
}

/* Feeds a message built from its header's fields and its data. */
static void
clip_message(
	struct rdp_clip *clip,
	uint16_t type,
	uint16_t flags,
	const uint8_t *data,
	size_t len)
{
	struct rdp_buf msg;

	/* Builds the header and the data. */
	rdp_buf_init(&msg);
	assert(rdp_buf_append_u16_le(&msg, type) == RDP_OK);
	assert(rdp_buf_append_u16_le(&msg, flags) == RDP_OK);
	assert(rdp_buf_append_u32_le(&msg, (uint32_t)len) == RDP_OK);
	if (len > 0U)
		assert(rdp_buf_append(&msg, data, len) == RDP_OK);

	/* Feeds the whole message. */
	clip_feed(clip, msg.data, msg.len);
	rdp_buf_free(&msg);
}

/* Checks that message number at was exactly msg. */
static void
expect_sent(
	struct clip_record *r,
	size_t at,
	const uint8_t *msg,
	size_t len)
{
	assert(at < r->count);
	assert(r->sent[at].len == len);
	assert(memcmp(r->sent[at].data, msg, len) == 0);
}

/* Checks that message number at was a header with no data. */
static void
expect_response(
	struct clip_record *r,
	size_t at,
	uint16_t type,
	uint16_t flags)
{
	uint8_t msg[8];

	/* The message is a header with no data. */
	memset(msg, 0, sizeof(msg));
	msg[0] = (uint8_t)type;
	msg[2] = (uint8_t)flags;
	expect_sent(r, at, msg, sizeof(msg));
}

/* The byte examples of MS-RDPECLIP section 4, with the client's own flags. */
static void
test_clip_examples(
	void)
{
	static const uint8_t server_caps[24] = {
		0x07U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x0CU, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x0EU, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t client_caps[24] = {
		0x07U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x0CU, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t monitor_ready[8] = { 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	static const uint8_t text_list[14] = {
		0x02U, 0x00U, 0x00U, 0x00U, 0x06U, 0x00U, 0x00U, 0x00U, 0x0DU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t list_415[44] = {
		0x02U, 0x00U, 0x00U, 0x00U, 0x24U, 0x00U, 0x00U, 0x00U, 0x04U, 0xC0U, 0x00U, 0x00U,
		0x4EU, 0x00U, 0x61U, 0x00U, 0x74U, 0x00U, 0x69U, 0x00U, 0x76U, 0x00U, 0x65U, 0x00U,
		0x00U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x11U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t list_421[232] = {
		0x02U, 0x00U, 0x00U, 0x00U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x8AU, 0xC0U, 0x00U, 0x00U,
		0x52U, 0x00U, 0x69U, 0x00U, 0x63U, 0x00U, 0x68U, 0x00U, 0x20U, 0x00U, 0x54U, 0x00U,
		0x65U, 0x00U, 0x78U, 0x00U, 0x74U, 0x00U, 0x20U, 0x00U, 0x46U, 0x00U, 0x6FU, 0x00U,
		0x72U, 0x00U, 0x6DU, 0x00U, 0x61U, 0x00U, 0x74U, 0x00U, 0x00U, 0x00U, 0x45U, 0xC1U,
		0x00U, 0x00U, 0x52U, 0x00U, 0x69U, 0x00U, 0x63U, 0x00U, 0x68U, 0x00U, 0x20U, 0x00U,
		0x54U, 0x00U, 0x65U, 0x00U, 0x78U, 0x00U, 0x74U, 0x00U, 0x20U, 0x00U, 0x46U, 0x00U,
		0x6FU, 0x00U, 0x72U, 0x00U, 0x6DU, 0x00U, 0x61U, 0x00U, 0x74U, 0x00U, 0x20U, 0x00U,
		0x57U, 0x00U, 0x69U, 0x00U, 0x74U, 0x00U, 0x68U, 0x00U, 0x6FU, 0x00U, 0x75U, 0x00U,
		0x74U, 0x00U, 0x20U, 0x00U, 0x4FU, 0x00U, 0x62U, 0x00U, 0x6AU, 0x00U, 0x65U, 0x00U,
		0x63U, 0x00U, 0x74U, 0x00U, 0x73U, 0x00U, 0x00U, 0x00U, 0x43U, 0xC1U, 0x00U, 0x00U,
		0x52U, 0x00U, 0x54U, 0x00U, 0x46U, 0x00U, 0x20U, 0x00U, 0x41U, 0x00U, 0x73U, 0x00U,
		0x20U, 0x00U, 0x54U, 0x00U, 0x65U, 0x00U, 0x78U, 0x00U, 0x74U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0DU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x04U, 0xC0U, 0x00U, 0x00U, 0x4EU, 0x00U, 0x61U, 0x00U, 0x74U, 0x00U, 0x69U, 0x00U,
		0x76U, 0x00U, 0x65U, 0x00U, 0x00U, 0x00U, 0x0EU, 0xC0U, 0x00U, 0x00U, 0x4FU, 0x00U,
		0x62U, 0x00U, 0x6AU, 0x00U, 0x65U, 0x00U, 0x63U, 0x00U, 0x74U, 0x00U, 0x20U, 0x00U,
		0x44U, 0x00U, 0x65U, 0x00U, 0x73U, 0x00U, 0x63U, 0x00U, 0x72U, 0x00U, 0x69U, 0x00U,
		0x70U, 0x00U, 0x74U, 0x00U, 0x6FU, 0x00U, 0x72U, 0x00U, 0x00U, 0x00U, 0x03U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x07U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t data_request[12] = {
		0x04U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x0DU, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t hello_response[32] = {
		0x05U, 0x00U, 0x01U, 0x00U, 0x18U, 0x00U, 0x00U, 0x00U,
		'h', 0x00U, 'e', 0x00U, 'l', 0x00U, 'l', 0x00U, 'o', 0x00U, ' ', 0x00U,
		'w', 0x00U, 'o', 0x00U, 'r', 0x00U, 'l', 0x00U, 'd', 0x00U, 0x00U, 0x00U
	};
	static const uint8_t list_ok[8] = { 0x03U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	struct clip_record r;
	struct rdp_clip clip;

	/* Starts the channel. */
	clip_open(&r, &clip);

	/* The server's capabilities and Monitor Ready: capabilities, an empty list, ready. */
	clip_feed(&clip, server_caps, sizeof(server_caps));
	assert(r.count == 0U);
	clip_feed(&clip, monitor_ready, sizeof(monitor_ready));
	assert(r.count == 2U);
	expect_sent(&r, 0U, client_caps, sizeof(client_caps));
	expect_response(&r, 1U, 0x0002U, 0x0000U);
	assert(r.ready == 1);

	/* Offering text lists CF_UNICODETEXT with an empty long name. */
	assert(rdp_clip_offer(&clip, 1) == RDP_OK);
	expect_sent(&r, 2U, text_list, sizeof(text_list));

	/* A list without the text format is taken and holds none. */
	clip_feed(&clip, list_415, sizeof(list_415));
	expect_response(&r, 3U, 0x0003U, 0x0001U);
	assert(r.offers == 1 && r.has_text == 0);

	/* The copy sequence's list has it. */
	clip_feed(&clip, list_421, sizeof(list_421));
	expect_response(&r, 4U, 0x0003U, 0x0001U);
	assert(r.offers == 2 && r.has_text == 1);

	/* The server's request for the text, answered with the response of the paste example. */
	clip_feed(&clip, data_request, sizeof(data_request));
	assert(r.requests == 1 && r.count == 5U);
	assert(rdp_clip_send(&clip, "hello world", 11U) == RDP_OK);
	expect_sent(&r, 5U, hello_response, sizeof(hello_response));

	/* Our request is the example's, and its answer the text. */
	assert(rdp_clip_request(&clip) == RDP_OK);
	expect_sent(&r, 6U, data_request, sizeof(data_request));
	clip_feed(&clip, hello_response, sizeof(hello_response));
	assert(r.texts == 1 && r.no_text == 0);
	assert(r.text.len == 11U && memcmp(r.text.data, "hello world", 11U) == 0);

	/* A list response of the other side changes nothing here. */
	clip_feed(&clip, list_ok, sizeof(list_ok));
	assert(r.count == 7U);
	clip_close(&r);
}

/* Short format names, a server without capabilities, and a second Monitor Ready. */
static void
test_clip_short_names(
	void)
{
	uint8_t list[36];
	uint8_t short_list[44];
	struct clip_record r;
	struct rdp_clip clip;

	/* A list with the text format and one without. */
	memset(list, 0, sizeof(list));
	list[0] = 13U;
	memset(short_list, 0, sizeof(short_list));
	short_list[0] = 0x02U;
	short_list[4] = 36U;
	short_list[8] = 13U;

	/* Starts the channel. */
	clip_open(&r, &clip);

	/* What is offered before the channel is ready is only remembered. */
	assert(rdp_clip_offer(&clip, 1) == RDP_OK);
	assert(rdp_clip_request(&clip) == RDP_OK);
	assert(r.count == 0U);

	/* No capabilities came, so none are sent, and the list is short. */
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	assert(r.count == 1U && r.ready == 1);
	expect_sent(&r, 0U, short_list, sizeof(short_list));

	/* A short list of 36-byte entries. */
	clip_message(&clip, 0x0002U, 0U, list, sizeof(list));
	expect_response(&r, 1U, 0x0003U, 0x0001U);
	assert(r.has_text == 1);

	/* A list that is not a multiple of 36 bytes is refused. */
	clip_message(&clip, 0x0002U, 0U, list, sizeof(list) - 1U);
	expect_response(&r, 2U, 0x0003U, 0x0002U);
	assert(r.has_text == 0);

	/* The initialization again: the same again. */
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	expect_sent(&r, 3U, short_list, sizeof(short_list));
	assert(r.ready == 2);
	clip_close(&r);
}

/* Text received: line ends, surrogates, terminators and odd lengths. */
static void
test_clip_receive_text(
	void)
{
	static const struct {
		uint8_t data[24];
		size_t len;
		const char *text;
	} cases[] = {
		{ { 0 }, 0U, "" },
		{ { 'a', 0, '\r', 0, '\n', 0, 'b', 0, '\r', 0, 'c', 0, '\n', 0, 'd', 0, 0, 0 }, 18U, "a\nb\nc\nd" },
		{ { '\r', 0, '\r', 0, '\n', 0, '\r', 0 }, 8U, "\n\n\n" },
		{ { 0x3DU, 0xD8U, 0x00U, 0xDEU, 0, 0 }, 6U, "\xF0\x9F\x98\x80" },
		{ { 0x00U, 0xD8U, 'x', 0, 0x00U, 0xDCU, 0x01U, 0xD8U }, 8U, "\xEF\xBF\xBDx\xEF\xBF\xBD\xEF\xBF\xBD" },
		{ { 0xE5U, 0x65U, 'a', 0, 0, 0, 'c', 0, 'd', 0 }, 10U, "\xE6\x97\xA5" "a" },
		{ { 'a', 0, 'b' }, 3U, "a" }
	};
	struct clip_record r;
	struct rdp_clip clip;
	size_t i;

	/* Starts the channel and gets it ready. */
	clip_open(&r, &clip);
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		assert(rdp_clip_request(&clip) == RDP_OK);
		clip_message(&clip, 0x0005U, 0x0001U, cases[i].data, cases[i].len);
		assert(r.texts == (int)i + 1 && r.no_text == 0);
		assert(r.text.len == strlen(cases[i].text));
		if (r.text.len > 0U)
			assert(memcmp(r.text.data, cases[i].text, r.text.len) == 0);
	}

	/* Releases the channel. */
	clip_close(&r);
}

/* Text sent: line ends, a pair, bad UTF-8, and a round trip. */
static void
test_clip_send_text(
	void)
{
	static const struct {
		const char *text;
		uint8_t data[24];
		size_t len;
	} cases[] = {
		{ "", { 0, 0 }, 2U },
		{ "a\nb\r\nc\rd", { 'a', 0, '\r', 0, '\n', 0, 'b', 0, '\r', 0, '\n', 0, 'c', 0, '\r', 0, 'd', 0, 0, 0 }, 20U },
		{ "\xF0\x9F\x98\x80", { 0x3DU, 0xD8U, 0x00U, 0xDEU, 0, 0 }, 6U },
		{ "\xFF" "a", { 0xFDU, 0xFFU, 'a', 0, 0, 0 }, 6U },
		{ "\xE3\x81", { 0xFDU, 0xFFU, 0, 0 }, 4U },
		{ "\xC0\xAF", { 0xFDU, 0xFFU, 0xFDU, 0xFFU, 0, 0 }, 6U },
		{ "\xED\xA0\x80", { 0xFDU, 0xFFU, 0xFDU, 0xFFU, 0xFDU, 0xFFU, 0, 0 }, 8U }
	};
	static const uint8_t request[4] = { 13U, 0, 0, 0 };
	const char *round = "x\ny\n\n\xE6\x97\xA5\xE6\x9C\xAC\n\xF0\x9F\x98\x80";
	struct clip_record r;
	struct rdp_clip clip;
	size_t i;
	size_t at;

	/* Starts the channel and offers text. */
	clip_open(&r, &clip);
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	assert(rdp_clip_offer(&clip, 1) == RDP_OK);
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
		at = r.count;
		assert(rdp_clip_send(&clip, cases[i].text, strlen(cases[i].text)) == RDP_OK);
		assert(r.count == at + 1U);
		assert(r.sent[at].len == 8U + cases[i].len);
		assert(r.sent[at].data[0] == 0x05U && r.sent[at].data[2] == 0x01U);
		assert(r.sent[at].data[4] == cases[i].len);
		assert(memcmp(r.sent[at].data + 8U, cases[i].data, cases[i].len) == 0);
	}

	/* What is sent reads back as it was. */
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	at = r.count;
	assert(rdp_clip_send(&clip, round, strlen(round)) == RDP_OK);
	assert(rdp_clip_request(&clip) == RDP_OK);
	clip_feed(&clip, r.sent[at].data, r.sent[at].len);
	assert(r.text.len == strlen(round) && memcmp(r.text.data, round, r.text.len) == 0);
	clip_close(&r);
}

/* Old answers, several requests, refusals, and messages that do not add up. */
static void
test_clip_states(
	void)
{
	static const uint8_t request[4] = { 13U, 0, 0, 0 };
	static const uint8_t other_format[4] = { 1U, 0, 0, 0 };
	static const uint8_t old_text[8] = { 'o', 0, 'l', 0, 'd', 0, 0, 0 };
	static const uint8_t new_text[8] = { 'n', 0, 'e', 0, 'w', 0, 0, 0 };
	static const uint8_t zero_set[16] = {
		0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t short_message[7] = { 0x04U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U };
	uint8_t msg[16];
	struct clip_record r;
	struct rdp_clip clip;
	char *huge;
	size_t i;

	/* A capability set of length 0 ends the walk, and names stay short. */
	clip_open(&r, &clip);
	clip_message(&clip, 0x0007U, 0U, zero_set, sizeof(zero_set));
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	assert(rdp_clip_offer(&clip, 1) == RDP_OK);
	assert(r.count == 3U && r.sent[2].len == 44U);

	/* A second request drops the first answer and asks again. */
	assert(rdp_clip_request(&clip) == RDP_OK);
	assert(rdp_clip_request(&clip) == RDP_OK);
	assert(r.count == 4U);
	clip_message(&clip, 0x0005U, 0x0001U, old_text, sizeof(old_text));
	assert(r.texts == 0 && r.count == 5U);
	assert(memcmp(r.sent[4].data, r.sent[3].data, r.sent[3].len) == 0);
	clip_message(&clip, 0x0005U, 0x0001U, new_text, sizeof(new_text));
	assert(r.texts == 1 && r.text.len == 3U && memcmp(r.text.data, "new", 3U) == 0);

	/* An answer nothing asked for. */
	clip_message(&clip, 0x0005U, 0x0001U, new_text, sizeof(new_text));
	assert(r.texts == 1);

	/* A refused answer. */
	assert(rdp_clip_request(&clip) == RDP_OK);
	clip_message(&clip, 0x0005U, 0x0002U, NULL, 0U);
	assert(r.texts == 2 && r.no_text == 1);

	/* A data length past the message fails the answer; a shorter one ignores the rest. */
	assert(rdp_clip_request(&clip) == RDP_OK);
	memset(msg, 0, sizeof(msg));
	msg[0] = 0x05U;
	msg[2] = 0x01U;
	msg[4] = 9U;
	msg[8] = 'a';
	clip_feed(&clip, msg, 16U);
	assert(r.texts == 3 && r.no_text == 1);
	assert(rdp_clip_request(&clip) == RDP_OK);
	msg[4] = 2U;
	msg[10] = 'b';
	clip_feed(&clip, msg, 16U);
	assert(r.texts == 4 && r.text.len == 1U && r.text.data[0] == 'a');

	/* Three requests, three answers. */
	clip_close(&r);
	for (i = 0U; i < 3U; i++)
		clip_message(&clip, 0x0004U, 0U, request, sizeof(request));

	/* Each request is reported, and nothing is sent before the answer. */
	assert(r.requests == 3 && r.count == 0U);
	assert(rdp_clip_send(&clip, "x", 1U) == RDP_OK);
	assert(r.count == 3U);
	assert(r.sent[0].len == 12U && r.sent[2].len == 12U);

	/* Nine requests: eight wait, the ninth is refused at once. */
	clip_close(&r);
	for (i = 0U; i < 9U; i++)
		clip_message(&clip, 0x0004U, 0U, request, sizeof(request));

	/* The ninth was already answered with a failure. */
	assert(r.requests == 8 && r.count == 1U);
	expect_response(&r, 0U, 0x0005U, 0x0002U);
	assert(rdp_clip_send(&clip, NULL, 0U) == RDP_OK);
	assert(r.count == 9U);
	expect_response(&r, 8U, 0x0005U, 0x0002U);

	/* A send nothing asked for sends nothing. */
	assert(rdp_clip_send(&clip, "x", 1U) == RDP_OK);
	assert(r.count == 9U);

	/* Another format, a request too short, and messages without a header. */
	clip_close(&r);
	clip_message(&clip, 0x0004U, 0U, other_format, sizeof(other_format));
	expect_response(&r, 0U, 0x0005U, 0x0002U);
	clip_message(&clip, 0x0004U, 0U, request, 2U);
	clip_feed(&clip, short_message, sizeof(short_message));
	clip_feed(&clip, short_message, 0U);
	msg[0] = 0x04U;
	msg[2] = 0U;
	msg[4] = 200U;
	clip_feed(&clip, msg, 12U);
	assert(r.count == 1U && r.requests == 0);

	/* Types this clipboard has no use for. */
	clip_message(&clip, 0x0006U, 0U, request, sizeof(request));
	clip_message(&clip, 0x0008U, 0U, request, sizeof(request));
	clip_message(&clip, 0x000AU, 0U, request, sizeof(request));
	clip_message(&clip, 0x000BU, 0U, request, sizeof(request));
	clip_message(&clip, 0x0099U, 0U, request, sizeof(request));
	assert(r.count == 1U && r.requests == 0 && r.texts == 0 && r.offers == 0);

	/* A text past the longest is refused. */
	huge = (char *)malloc(RDP_CLIP_TEXT_MAX + 1U);
	assert(huge != NULL);
	memset(huge, 'a', RDP_CLIP_TEXT_MAX + 1U);
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	assert(rdp_clip_send(&clip, huge, RDP_CLIP_TEXT_MAX + 1U) == RDP_OK);
	expect_response(&r, 1U, 0x0005U, 0x0002U);

	/* One whose UTF-16 does not fit a message is refused too. */
	memset(huge, '\n', RDP_CLIP_TEXT_MAX);
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	assert(rdp_clip_send(&clip, huge, RDP_CLIP_TEXT_MAX) == RDP_OK);
	expect_response(&r, 2U, 0x0005U, 0x0002U);

	/* A large one goes whole. */
	memset(huge, 'a', RDP_CLIP_TEXT_MAX / 2U);
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	assert(rdp_clip_send(&clip, huge, RDP_CLIP_TEXT_MAX / 2U) == RDP_OK);
	assert(r.sent[3].len == 8U + RDP_CLIP_TEXT_MAX + 2U);
	free(huge);

	/* A refused list leaves nothing to give. */
	clip_message(&clip, 0x0003U, 0x0002U, NULL, 0U);
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	expect_response(&r, 4U, 0x0005U, 0x0002U);
	clip_close(&r);
}

/* A second Monitor Ready ends what both sides waited for, and the clipboard works on. */
static void
test_clip_ready_again(
	void)
{
	static const uint8_t request[4] = { 13U, 0, 0, 0 };
	static const uint8_t text[4] = { 'a', 0, 0, 0 };
	struct clip_record r;
	struct rdp_clip clip;
	size_t before;

	/* A request on each side has no answer yet. */
	clip_open(&r, &clip);
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	assert(rdp_clip_offer(&clip, 1) == RDP_OK);
	assert(rdp_clip_request(&clip) == RDP_OK);
	clip_message(&clip, 0x0004U, 0U, request, sizeof(request));
	assert(r.requests == 1);

	/* The server starts over: this side's wait ends without a text, and its own request is gone. */
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);
	assert(r.texts == 1 && r.no_text == 1);
	before = r.count;
	assert(rdp_clip_send(&clip, "x", 1U) == RDP_OK);
	assert(r.count == before);

	/* The next request goes out and is answered. */
	assert(rdp_clip_request(&clip) == RDP_OK);
	assert(r.count == before + 1U);
	clip_message(&clip, 0x0005U, 0x0001U, text, sizeof(text));
	assert(r.texts == 2 && r.no_text == 0 && r.text.len == 1U);
	clip_close(&r);
}

/* A message longer than 8 MiB is kept only up to the limit and then fails. */
static void
test_clip_long_message(
	void)
{
	struct rdp_vc_reasm reasm;
	struct rdp_buf chunk;
	const uint8_t *msg;
	uint8_t piece[1600];
	struct clip_record r;
	struct rdp_clip clip;
	size_t total;
	size_t sent;
	size_t size;
	size_t msg_len;
	uint32_t flags;
	uint16_t type;
	int i;

	/* Starts the reassembly with the clipboard's limit. */
	memset(&reasm, 0, sizeof(reasm));
	rdp_buf_init(&reasm.buf);
	rdp_buf_init(&chunk);
	reasm.limit = RDP_CLIP_MESSAGE_MAX;
	total = RDP_CLIP_MESSAGE_MAX + 5000U;
	clip_open(&r, &clip);
	clip_message(&clip, 0x0001U, 0U, NULL, 0U);

	/* First an awaited text, then a format list, both too long. */
	for (i = 0; i < 2; i++) {
		type = 0x0005U;
		if (i == 1)
			type = 0x0002U;

		/* Sends one message that is too long, chunk by chunk. */
		msg = NULL;
		msg_len = 0U;
		for (sent = 0U; sent < total; sent += size) {
			size = total - sent;
			if (size > sizeof(piece))
				size = sizeof(piece);

			/* The first chunk carries the header. */
			memset(piece, 0, sizeof(piece));
			flags = 0U;
			if (sent == 0U) {
				flags |= RDP_CHANNEL_FLAG_FIRST;
				piece[0] = (uint8_t)type;
				piece[2] = 0x01U;
				piece[4] = (uint8_t)(total - 8U);
				piece[5] = (uint8_t)((total - 8U) >> 8);
				piece[6] = (uint8_t)((total - 8U) >> 16);
				piece[7] = (uint8_t)((total - 8U) >> 24);
			}

			/* The last chunk ends the message. */
			if (sent + size == total)
				flags |= RDP_CHANNEL_FLAG_LAST;

			/* Puts the channel header before the piece. */
			rdp_buf_clear(&chunk);
			assert(rdp_buf_append_u32_le(&chunk, (uint32_t)total) == RDP_OK);
			assert(rdp_buf_append_u32_le(&chunk, flags) == RDP_OK);
			assert(rdp_buf_append(&chunk, piece, size) == RDP_OK);
			assert(rdp_vc_reasm_feed(&reasm, chunk.data, chunk.len, &msg, &msg_len) == RDP_OK);
			assert(reasm.buf.len <= RDP_CLIP_MESSAGE_MAX);
		}

		/* The message was cut to the limit. */
		assert(msg != NULL && msg_len == RDP_CLIP_MESSAGE_MAX && reasm.cut == 1);
		if (i == 0)
			assert(rdp_clip_request(&clip) == RDP_OK);

		/* The clipboard takes the cut message. */
		assert(rdp_clip_feed(&clip, msg, msg_len, reasm.cut) == RDP_OK);
	}

	/* Only the cut text was reported, as no text. */
	assert(r.texts == 1 && r.no_text == 1);
	assert(r.offers == 1 && r.has_text == 0);
	expect_response(&r, r.count - 1U, 0x0003U, 0x0002U);

	/* The next message starts whole again. */
	rdp_buf_clear(&chunk);
	assert(rdp_buf_append_u32_le(&chunk, 8U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&chunk, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
	assert(rdp_buf_append_zeros(&chunk, 8U) == RDP_OK);
	assert(rdp_vc_reasm_feed(&reasm, chunk.data, chunk.len, &msg, &msg_len) == RDP_OK);
	assert(msg_len == 8U && reasm.cut == 0);
	rdp_vc_reasm_reset(&reasm);
	rdp_buf_free(&chunk);
	clip_close(&r);
}

/* No clipboard is expected on a server that has none. */
static void
unexpected_clip_ready(
	void *user)
{
	UNUSED_PARAMETER(user);
	assert(0);
}

/*
 * A client with a clipboard, driven by the test in place of a server: what it
 * sends is read packet by packet from tx.
 */
struct clip_client {
	struct loopback_peer cp;
	struct rdp_client *c;
	struct rdp_vc_reasm reasm;
	const uint8_t *payload;		/* The last packet's channel data. */
	size_t payload_len;
	uint8_t packet[4096];
	int ready;
	int offers;
	int has_text;
	int texts;
	int no_text;
	char text[64];
	int requests;
};

#define CLIP_CLIENT_USER	1007U

/* The record the callbacks of the one client under test write. */
static struct clip_client *clip_client_now;

/* Counts the times the client's clipboard became ready. */
static void
client_on_ready(
	void *user)
{
	UNUSED_PARAMETER(user);
	clip_client_now->ready++;
}

/* Records an offer the client was told of. */
static void
client_on_offer(
	void *user,
	int has_text)
{
	UNUSED_PARAMETER(user);
	clip_client_now->offers++;
	clip_client_now->has_text = has_text;
}

/* Keeps the text the client received, or that there was none. */
static void
client_on_text(
	void *user,
	const char *text,
	size_t len)
{
	UNUSED_PARAMETER(user);
	clip_client_now->texts++;
	clip_client_now->no_text = 0;
	clip_client_now->text[0] = '\0';
	if (text == NULL) {
		clip_client_now->no_text = 1;
		return;
	}

	/* The text fits in what the test keeps. */
	assert(len < sizeof(clip_client_now->text));
	memcpy(clip_client_now->text, text, len + 1U);
}

/* Counts a request for the client's text. */
static void
client_on_request(
	void *user)
{
	UNUSED_PARAMETER(user);
	clip_client_now->requests++;
}

/* Hands the client one MCS PDU. */
static void
clip_client_feed_mcs(
	struct clip_client *x,
	const struct rdp_buf *mcs)
{
	struct rdp_buf tpkt;

	/* Wraps the message as the server sends it. */
	rdp_buf_init(&tpkt);
	assert(rdp_x224_encode_dt(&tpkt, mcs->data, mcs->len) == RDP_OK);
	assert(rdp_client_feed(x->c, tpkt.data, tpkt.len) == RDP_OK);
	rdp_buf_free(&tpkt);
}

/* Takes the next packet the client sent; returns its channel, and its MCS choice. */
static uint16_t
clip_client_next(
	struct clip_client *x,
	uint8_t *choice)
{
	struct rdp_packet pkt;
	struct rdp_x224_neg neg;
	struct rdp_mcs_pdu pdu;
	const uint8_t *dt;
	size_t dt_len;
	size_t consumed;

	assert(rdp_stream_next_packet(&x->cp.tx, &pkt, &consumed) == RDP_OK);
	assert(rdp_x224_decode(pkt.payload, pkt.payload_len, &neg, &dt, &dt_len) == RDP_OK);
	assert(rdp_mcs_decode_pdu(dt, dt_len, &pdu) == RDP_OK);
	*choice = pdu.choice;
	assert(pdu.payload_len <= sizeof(x->packet));
	if (pdu.payload_len > 0U)
		memcpy(x->packet, pdu.payload, pdu.payload_len);

	/* Keeps the payload for the caller. */
	x->payload = x->packet;
	x->payload_len = pdu.payload_len;
	rdp_buf_consume(&x->cp.tx, consumed);
	return pdu.channel_id;
}

/* Expects the client's join of a channel and confirms it with result. */
static void
clip_client_join(
	struct clip_client *x,
	uint16_t channel,
	uint8_t result)
{
	struct rdp_buf mcs;
	uint16_t asked;
	uint8_t choice;

	/* The client asks to join the channel. */
	asked = clip_client_next(x, &choice);
	assert(choice == 14U && asked == channel);
	rdp_buf_init(&mcs);
	assert(rdp_mcs_encode_channel_join_confirm(&mcs, CLIP_CLIENT_USER, channel) == RDP_OK);
	mcs.data[1] = result;
	clip_client_feed_mcs(x, &mcs);
	rdp_buf_free(&mcs);
}

/*
 * Connects a client that asks for the clipboard up to its logon, with a server
 * that names ids channels, gives the clipboard clip_id and answers its join
 * with join_result.
 */
static void
clip_client_open(
	struct clip_client *x,
	uint16_t ids,
	uint16_t clip_id,
	uint8_t join_result)
{
	static const uint8_t pair[4] = { 0xECU, 0x03U, 0xEDU, 0x03U };
	struct rdp_callbacks cb;
	struct rdp_client_config cfg;
	struct rdp_buf tpkt;
	struct rdp_buf mcs;
	struct rdp_packet pkt;
	size_t consumed;
	size_t i;
	uint8_t choice;
	int diff;

	/* Starts from nothing. */
	memset(x, 0, sizeof(*x));
	clip_client_now = x;
	rdp_buf_init(&x->cp.tx);
	rdp_buf_init(&x->reasm.buf);
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = peer_send_bytes;
	cb.on_clip_ready = client_on_ready;
	cb.on_clip_offer = client_on_offer;
	cb.on_clip_text = client_on_text;
	cb.on_clip_request = client_on_request;
	x->c = rdp_client_create(&cb, &x->cp);
	assert(x->c != NULL);
	memset(&cfg, 0, sizeof(cfg));
	cfg.user_name = "awe";
	cfg.password = "pass123";
	cfg.channels = RDP_CHANNEL_CLIPBOARD;
	assert(rdp_client_connect(x->c, &cfg) == RDP_OK);
	rdp_buf_clear(&x->cp.tx);

	/* The negotiation's answer and TLS bring the Connect-Initial out. */
	rdp_buf_init(&tpkt);
	assert(rdp_x224_encode_cc(&tpkt, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_client_feed(x->c, tpkt.data, tpkt.len) == RDP_OK);
	rdp_buf_free(&tpkt);
	assert(rdp_client_tls_established(x->c) == RDP_OK);
	rdp_buf_clear(&x->cp.tx);

	/* The Connect-Response, with the clipboard's ID as asked. */
	rdp_buf_init(&mcs);
	assert(rdp_mcs_encode_connect_response(&mcs, ids, RDP_NEG_PROTO_SSL) == RDP_OK);
	for (i = 0U; i + sizeof(pair) <= mcs.len; i++) {
		/* Looks for the two IDs as they were written. */
		diff = memcmp(mcs.data + i, pair, sizeof(pair));
		if (diff == 0) {
			mcs.data[i + 2U] = (uint8_t)clip_id;
			mcs.data[i + 3U] = (uint8_t)(clip_id >> 8);
		}
	}

	/* Feeds the Connect Response. */
	clip_client_feed_mcs(x, &mcs);

	/* Erect Domain and Attach User, then the confirm. */
	for (i = 0U; i < 2U; i++) {
		assert(rdp_stream_next_packet(&x->cp.tx, &pkt, &consumed) == RDP_OK);
		rdp_buf_consume(&x->cp.tx, consumed);
	}

	/* Gives the client its user ID. */
	rdp_buf_clear(&mcs);
	assert(rdp_mcs_encode_attach_user_confirm(&mcs, CLIP_CLIENT_USER) == RDP_OK);
	clip_client_feed_mcs(x, &mcs);
	rdp_buf_free(&mcs);

	/* The joins: the I/O channel, the user's, the clipboard's when it has one, drdynvc last. */
	clip_client_join(x, RDP_MCS_IO_CHANNEL, 0U);
	clip_client_join(x, CLIP_CLIENT_USER, 0U);
	if (ids >= 2U && clip_id != 0U)
		clip_client_join(x, clip_id, join_result);

	/* The I/O channel is joined last. */
	clip_client_join(x, 1004U, 0U);

	/* The logon follows on the I/O channel. */
	assert(clip_client_next(x, &choice) == RDP_MCS_IO_CHANNEL);
	assert(choice == 25U);
	assert(x->cp.tx.len == 0U);
}

/* Destroys the client and what the test kept for it. */
static void
clip_client_close(
	struct clip_client *x)
{
	rdp_client_destroy(x->c);
	rdp_vc_reasm_reset(&x->reasm);
	rdp_buf_free(&x->cp.tx);
	clip_client_now = NULL;
}

/* Sends one static channel chunk to the client on the clipboard's channel. */
static int
clip_client_channel_cb(
	void *ctx,
	const uint8_t *chunk,
	size_t len)
{
	struct clip_client *x;
	struct rdp_buf mcs;

	/* Carries the chunk to the client on the clipboard's channel. */
	x = (struct clip_client *)ctx;
	rdp_buf_init(&mcs);
	assert(rdp_mcs_encode_send_data_ind(&mcs, CLIP_CLIENT_USER, 1005U, chunk, len) == RDP_OK);
	clip_client_feed_mcs(x, &mcs);
	rdp_buf_free(&mcs);
	return RDP_OK;
}

/* Sends a clipboard message to the client in channel chunks. */
static void
clip_client_message(
	struct clip_client *x,
	uint16_t type,
	uint16_t flags,
	const uint8_t *data,
	size_t len)
{
	struct rdp_buf msg;

	/* Builds the header and the data. */
	rdp_buf_init(&msg);
	assert(rdp_buf_append_u16_le(&msg, type) == RDP_OK);
	assert(rdp_buf_append_u16_le(&msg, flags) == RDP_OK);
	assert(rdp_buf_append_u32_le(&msg, (uint32_t)len) == RDP_OK);
	if (len > 0U)
		assert(rdp_buf_append(&msg, data, len) == RDP_OK);

	/* Sends it in chunks. */
	assert(rdp_vc_send_chunked(clip_client_channel_cb, x, msg.data, msg.len) == RDP_OK);
	rdp_buf_free(&msg);
}

/* Reassembles the client's next message on the clipboard's channel and checks it. */
static void
clip_client_expect(
	struct clip_client *x,
	const uint8_t *msg,
	size_t len)
{
	const uint8_t *out;
	size_t out_len;
	uint16_t channel;
	uint8_t choice;

	/* Reads chunks until one whole message is there. */
	out = NULL;
	out_len = 0U;
	while (out == NULL) {
		channel = clip_client_next(x, &choice);
		assert(choice == 25U && channel == 1005U);

		/* Every chunk asks for the protocol to be shown. */
		assert(x->payload_len >= 8U);
		assert((x->payload[4] & 0x10U) != 0U);
		assert(rdp_vc_reasm_feed(&x->reasm, x->payload, x->payload_len, &out, &out_len) == RDP_OK);
	}

	/* It is the expected message. */
	assert(out_len == len);
	assert(memcmp(out, msg, len) == 0);
}

/* The clipboard's messages through the client's channel. */
static void
test_clip_client(
	void)
{
	static const uint8_t list_none[8] = { 0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
	static const uint8_t list_text[44] = {
		0x02U, 0x00U, 0x00U, 0x00U, 0x24U, 0x00U, 0x00U, 0x00U, 0x0DU
	};
	static const uint8_t request[12] = {
		0x04U, 0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x0DU, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t text[8] = { 'h', 0, 'i', 0, 0, 0, 0, 0 };
	static const uint8_t format[4] = { 0x0DU, 0x00U, 0x00U, 0x00U };
	struct clip_client x;
	struct rdp_buf big;
	uint8_t *huge;
	char many[4000];
	size_t i;
	uint8_t chunk[16];

	/* Opens a session with the clipboard. */
	clip_client_open(&x, 2U, 1005U, 0U);

	/* Before the server is ready nothing is sent; the offer is kept. */
	assert(rdp_client_clip_offer(x.c, 0) == RDP_OK);
	assert(rdp_client_clip_request(x.c) == RDP_OK);
	assert(rdp_client_clip_send(x.c, "x", 1U) == RDP_OK);
	assert(x.cp.tx.len == 0U);

	/* Monitor Ready: an empty list, and ready. */
	clip_client_message(&x, 0x0001U, 0U, NULL, 0U);
	clip_client_expect(&x, list_none, sizeof(list_none));
	assert(x.ready == 1);

	/* Offering and taking both ways. */
	assert(rdp_client_clip_offer(x.c, 1) == RDP_OK);
	clip_client_expect(&x, list_text, sizeof(list_text));
	assert(rdp_client_clip_request(x.c) == RDP_OK);
	clip_client_expect(&x, request, sizeof(request));
	clip_client_message(&x, 0x0005U, 0x0001U, text, 6U);
	assert(x.texts == 1 && strcmp(x.text, "hi") == 0);

	/* A request answered with a text longer than one chunk. */
	clip_client_message(&x, 0x0004U, 0U, format, sizeof(format));
	assert(x.requests == 1);
	memset(many, 'z', sizeof(many));
	assert(rdp_client_clip_send(x.c, many, sizeof(many)) == RDP_OK);
	rdp_buf_init(&big);
	assert(rdp_buf_append_u16_le(&big, 0x0005U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&big, 0x0001U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&big, 8002U) == RDP_OK);
	for (i = 0U; i < sizeof(many); i++)
		assert(rdp_buf_append_u16_le(&big, 'z') == RDP_OK);

	/* Ends the text. */
	assert(rdp_buf_append_u16_le(&big, 0U) == RDP_OK);
	clip_client_expect(&x, big.data, big.len);
	rdp_buf_free(&big);

	/* An answer too long is reported missing and the session stays. */
	assert(rdp_client_clip_request(x.c) == RDP_OK);
	clip_client_expect(&x, request, sizeof(request));
	huge = (uint8_t *)calloc(1U, RDP_CLIP_MESSAGE_MAX);
	assert(huge != NULL);
	clip_client_message(&x, 0x0005U, 0x0001U, huge, RDP_CLIP_MESSAGE_MAX);
	free(huge);
	assert(x.texts == 2 && x.no_text == 1);

	/* A chunk with no first chunk, and one too short for its header. */
	memset(chunk, 0, sizeof(chunk));
	chunk[4] = (uint8_t)RDP_CHANNEL_FLAG_LAST;
	assert(clip_client_channel_cb(&x, chunk, sizeof(chunk)) == RDP_OK);
	assert(clip_client_channel_cb(&x, chunk, 3U) == RDP_OK);
	assert(x.cp.tx.len == 0U);

	/* The clipboard goes on. */
	clip_client_message(&x, 0x0002U, 0U, NULL, 0U);
	assert(x.offers == 1 && x.has_text == 0);
	clip_client_close(&x);
}

/* A refused join, or no ID for the clipboard: the session goes on without one. */
static void
test_clip_client_without(
	void)
{
	static const struct {
		uint16_t ids;
		uint16_t clip_id;
		uint8_t join_result;
	} cases[] = {
		{ 2U, 1005U, 1U },
		{ 2U, 0U, 0U },
		{ 1U, 0U, 0U }
	};
	struct clip_client x;
	struct rdp_buf mcs;
	struct rdp_buf chunk;
	size_t i;

	/* Runs each way the server can answer the channel. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		clip_client_open(&x, cases[i].ids, cases[i].clip_id, cases[i].join_result);

		/* A message on the channel is not the clipboard's. */
		rdp_buf_init(&chunk);
		assert(rdp_buf_append_u32_le(&chunk, 8U) == RDP_OK);
		assert(rdp_buf_append_u32_le(&chunk, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
		assert(rdp_buf_append_u16_le(&chunk, 0x0001U) == RDP_OK);
		assert(rdp_buf_append_zeros(&chunk, 6U) == RDP_OK);
		rdp_buf_init(&mcs);
		assert(rdp_mcs_encode_send_data_ind(&mcs, CLIP_CLIENT_USER, 1005U, chunk.data, chunk.len) == RDP_OK);
		clip_client_feed_mcs(&x, &mcs);
		rdp_buf_free(&mcs);
		rdp_buf_free(&chunk);
		assert(rdp_client_clip_offer(x.c, 1) == RDP_OK);
		assert(rdp_client_clip_request(x.c) == RDP_OK);
		assert(x.cp.tx.len == 0U && x.ready == 0);
		clip_client_close(&x);
	}
}

/* What the sound's operations or the client's audio callbacks were given. */
struct snd_record {
	uint8_t sent[16][64];
	size_t sent_len[16];
	size_t count;
	uint32_t formats;
	uint32_t rate;
	uint32_t channels;
	uint32_t closes;
	uint32_t blocks;
	uint8_t pcm[64];
	size_t pcm_len;
	uint16_t stamp;
	uint8_t block;
	char order[32];		/* 'F' and 'C' in the order format and close came. */
	size_t order_len;
	struct rdp_snd *confirm_inside;	/* Confirm each block from inside data. */
	struct rdp_client *confirm_client;
};

/*
 * The server's formats of MS-RDPEA 4.1.1: PCM 22050 Hz stereo, A-law, mu-law,
 * and two ADPCM, at version 5.
 */
static const uint8_t snd_spec_formats[148] = {
	0x07, 0x2b, 0x90, 0x00, 0x08, 0xfb, 0x8b, 0x00, 0xe0, 0xf1, 0x09, 0x00, 0x70, 0x27, 0x1f, 0x77,
	0x00, 0x00, 0x05, 0x00, 0xff, 0x05, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x22, 0x56, 0x00, 0x00,
	0x88, 0x58, 0x01, 0x00, 0x04, 0x00, 0x10, 0x00, 0x00, 0x00, 0x06, 0x00, 0x02, 0x00, 0x22, 0x56,
	0x00, 0x00, 0x44, 0xac, 0x00, 0x00, 0x02, 0x00, 0x08, 0x00, 0x00, 0x00, 0x07, 0x00, 0x02, 0x00,
	0x22, 0x56, 0x00, 0x00, 0x44, 0xac, 0x00, 0x00, 0x02, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00,
	0x02, 0x00, 0x22, 0x56, 0x00, 0x00, 0x27, 0x57, 0x00, 0x00, 0x00, 0x04, 0x04, 0x00, 0x20, 0x00,
	0xf4, 0x03, 0x07, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00,
	0xc0, 0x00, 0x40, 0x00, 0xf0, 0x00, 0x00, 0x00, 0xcc, 0x01, 0x30, 0xff, 0x88, 0x01, 0x18, 0xff,
	0x11, 0x00, 0x02, 0x00, 0x22, 0x56, 0x00, 0x00, 0xb9, 0x56, 0x00, 0x00, 0x00, 0x04, 0x04, 0x00,
	0x02, 0x00, 0xf9, 0x03
};

/* The answer to them: the one PCM format, at the client's version 8. */
static const uint8_t snd_spec_answer[42] = {
	0x07, 0x00, 0x26, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x22, 0x56, 0x00, 0x00,
	0x88, 0x58, 0x01, 0x00, 0x04, 0x00, 0x10, 0x00, 0x00, 0x00
};

/* One format a server offers in a test. */
struct snd_offer {
	uint16_t tag;
	uint16_t channels;
	uint32_t rate;
	uint16_t bits;
	uint16_t align;
	uint16_t extra;		/* cbSize, with that many bytes of extra data. */
};

/* Records a message the sound sends. */
static int
snd_record_send(
	void *ctx,
	const uint8_t *msg,
	size_t len)
{
	struct snd_record *r;

	/* Keeps a copy of the message. */
	r = (struct snd_record *)ctx;
	assert(r->count < 16U && len <= sizeof(r->sent[0]));
	memcpy(r->sent[r->count], msg, len);
	r->sent_len[r->count] = len;
	r->count++;
	return RDP_OK;
}

/* Records a format. */
static void
snd_record_format(
	void *ctx,
	uint32_t rate,
	uint32_t channels)
{
	struct snd_record *r;

	/* Records the format. */
	r = (struct snd_record *)ctx;
	r->formats++;
	r->rate = rate;
	r->channels = channels;
	assert(r->order_len < sizeof(r->order) - 1U);
	r->order[r->order_len++] = 'F';
}

/* Records a block, and confirms it from inside when asked. */
static void
snd_record_data(
	void *ctx,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block)
{
	struct snd_record *r;

	/* Keeps the sound data. */
	r = (struct snd_record *)ctx;
	assert(len <= sizeof(r->pcm));
	memcpy(r->pcm, pcm, len);
	r->pcm_len = len;
	r->stamp = stamp;
	r->block = block;
	r->blocks++;
	if (r->confirm_inside != NULL)
		assert(rdp_snd_confirm(r->confirm_inside, (uint16_t)(stamp + 5U), block) == RDP_OK);
}

/* Records the end of the sound. */
static void
snd_record_close(
	void *ctx)
{
	struct snd_record *r;

	/* Records the close in order. */
	r = (struct snd_record *)ctx;
	r->closes++;
	assert(r->order_len < sizeof(r->order) - 1U);
	r->order[r->order_len++] = 'C';
}

/* The operations of a recording sound. */
static const struct rdp_snd_ops snd_record_ops = {
	snd_record_send,
	snd_record_format,
	snd_record_data,
	snd_record_close
};

/* Sets up a sound that records. */
static void
snd_open(
	struct snd_record *r,
	struct rdp_snd *snd)
{
	memset(r, 0, sizeof(*r));
	rdp_snd_init(snd, &snd_record_ops, r);
}

/* Feeds one whole message from a heap copy of its exact length. */
static void
snd_feed(
	struct rdp_snd *snd,
	const uint8_t *msg,
	size_t len)
{
	uint8_t *copy;

	/* Copies the message so that a read past its end is caught. */
	copy = (uint8_t *)malloc(len > 0U ? len : 1U);
	assert(copy != NULL);
	if (len > 0U)
		memcpy(copy, msg, len);

	/* Feeds the copy. */
	assert(rdp_snd_feed(snd, copy, len) == RDP_OK);
	free(copy);
}

/* Builds the server's formats message; count is what it claims to hold. */
static void
snd_build_formats(
	struct rdp_buf *out,
	uint16_t version,
	uint16_t count,
	const struct snd_offer *offers,
	size_t offered)
{
	struct rdp_buf body;
	size_t i;

	/* Builds the list of formats. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_zeros(&body, 14U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, count) == RDP_OK);
	assert(rdp_buf_append_u8(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, version) == RDP_OK);
	assert(rdp_buf_append_u8(&body, 0U) == RDP_OK);
	for (i = 0U; i < offered; i++) {
		assert(rdp_buf_append_u16_le(&body, offers[i].tag) == RDP_OK);
		assert(rdp_buf_append_u16_le(&body, offers[i].channels) == RDP_OK);
		assert(rdp_buf_append_u32_le(&body, offers[i].rate) == RDP_OK);
		assert(rdp_buf_append_u32_le(&body, offers[i].rate * offers[i].align) == RDP_OK);
		assert(rdp_buf_append_u16_le(&body, offers[i].align) == RDP_OK);
		assert(rdp_buf_append_u16_le(&body, offers[i].bits) == RDP_OK);
		assert(rdp_buf_append_u16_le(&body, offers[i].extra) == RDP_OK);
		assert(rdp_buf_append_zeros(&body, offers[i].extra) == RDP_OK);
	}

	/* Puts the header before it. */
	rdp_buf_clear(out);
	assert(rdp_buf_append_u8(out, 0x07U) == RDP_OK);
	assert(rdp_buf_append_u8(out, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(out, (uint16_t)body.len) == RDP_OK);
	assert(rdp_buf_append(out, body.data, body.len) == RDP_OK);
	rdp_buf_free(&body);
}

/* Feeds offers to a new sound and checks which rate and channels it takes (0: none). */
static void
snd_expect_choice(
	const struct snd_offer *offers,
	size_t offered,
	uint16_t count,
	uint32_t rate,
	uint32_t channels)
{
	struct snd_record r;
	struct rdp_snd snd;
	struct rdp_buf msg;

	/* Offers the formats to a new channel. */
	snd_open(&r, &snd);
	rdp_buf_init(&msg);
	snd_build_formats(&msg, 5U, count, offers, offered);
	snd_feed(&snd, msg.data, msg.len);
	assert(r.count == 1U);
	if (rate == 0U) {
		assert(r.sent_len[0] == 24U && r.sent[0][2] == 20U && r.sent[0][18] == 0U);
		assert(r.formats == 0U);
	} else {
		/* The one format as offered, with a cbSize of 0. */
		assert(r.sent_len[0] == 42U && r.sent[0][2] == 38U && r.sent[0][18] == 1U);
		assert(r.sent[0][40] == 0U && r.sent[0][41] == 0U);
		assert(r.formats == 1U && r.rate == rate && r.channels == channels);
		assert((uint32_t)r.sent[0][28] + ((uint32_t)r.sent[0][29] << 8) +
		       ((uint32_t)r.sent[0][30] << 16) == rate);
	}

	/* Releases the channel. */
	rdp_snd_close(&snd);
	rdp_buf_free(&msg);
}

/* The specification's example formats and training, byte for byte. */
static void
test_snd_examples(
	void)
{
	/* MS-RDPEA 4.1.3's training, its unused data zero, and 4.1.4's answer. */
	static const uint8_t training_head[8] = { 0x06, 0x23, 0xfc, 0x03, 0xda, 0x89, 0x00, 0x04 };
	static const uint8_t training_answer[8] = { 0x06, 0x00, 0x04, 0x00, 0xda, 0x89, 0x00, 0x04 };
	uint8_t training[1024];
	struct snd_record r;
	struct rdp_snd snd;

	/* Feeds the formats of the specification's example. */
	snd_open(&r, &snd);
	snd_feed(&snd, snd_spec_formats, sizeof(snd_spec_formats));
	assert(r.count == 1U && r.sent_len[0] == sizeof(snd_spec_answer));
	assert(memcmp(r.sent[0], snd_spec_answer, sizeof(snd_spec_answer)) == 0);
	assert(r.formats == 1U && r.rate == 22050U && r.channels == 2U);

	/* The training is answered with its time stamp. */
	memset(training, 0, sizeof(training));
	memcpy(training, training_head, sizeof(training_head));
	snd_feed(&snd, training, sizeof(training));
	assert(r.count == 2U && r.sent_len[1] == sizeof(training_answer));
	assert(memcmp(r.sent[1], training_answer, sizeof(training_answer)) == 0);
	rdp_snd_close(&snd);
	assert(r.closes == 1U);
}

/* The order of preference, and lists that do not add up. */
static void
test_snd_formats(
	void)
{
	static const struct snd_offer best[] = {
		{ 1, 2, 44100, 16, 4, 0 }, { 1, 1, 48000, 16, 2, 0 }, { 1, 2, 48000, 16, 4, 2 },
		{ 1, 2, 96000, 16, 4, 0 }
	};
	static const struct snd_offer second[] = {
		{ 1, 2, 96000, 16, 4, 0 }, { 1, 2, 44100, 16, 4, 0 }, { 1, 1, 48000, 16, 2, 0 }
	};
	static const struct snd_offer stereo[] = {
		{ 1, 2, 22050, 16, 4, 0 }, { 1, 2, 96000, 16, 4, 0 }, { 1, 1, 192000, 16, 2, 0 }
	};
	static const struct snd_offer mono[] = {
		{ 1, 1, 8000, 16, 2, 0 }, { 1, 1, 32000, 16, 2, 0 }
	};
	static const struct snd_offer unplayable[] = {
		{ 1, 2, 48000, 8, 2, 0 }, { 1, 2, 48000, 24, 6, 0 }, { 1, 2, 48000, 16, 2, 0 },
		{ 2, 2, 48000, 16, 4, 32 }, { 1, 2, 7999, 16, 4, 0 }, { 1, 2, 192001, 16, 4, 0 },
		{ 1, 3, 48000, 16, 6, 0 }
	};
	static const struct snd_offer two[] = {
		{ 1, 1, 8000, 16, 2, 0 }, { 1, 2, 48000, 16, 4, 0 }
	};
	static const struct snd_offer cut[] = {
		{ 1, 1, 22050, 16, 2, 0 }, { 1, 2, 48000, 16, 4, 10 }
	};
	static const uint8_t quality[8] = { 0x0C, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
	struct snd_record r;
	struct rdp_snd snd;
	struct rdp_buf msg;
	size_t at;

	/* The format chosen follows the order of preference. */
	snd_expect_choice(best, 4U, 4U, 48000U, 2U);
	snd_expect_choice(second, 3U, 3U, 44100U, 2U);
	snd_expect_choice(stereo, 3U, 3U, 96000U, 2U);
	snd_expect_choice(mono, 2U, 2U, 32000U, 1U);
	snd_expect_choice(unplayable, 7U, 7U, 0U, 0U);
	snd_expect_choice(two, 2U, 65535U, 48000U, 2U);

	/* The last entry's extra data is cut: the message's BodySize is shortened by 8. */
	snd_open(&r, &snd);
	rdp_buf_init(&msg);
	snd_build_formats(&msg, 5U, 2U, cut, 2U);
	at = msg.len - 4U - 8U;
	msg.data[2] = (uint8_t)at;
	msg.data[3] = (uint8_t)(at >> 8);
	snd_feed(&snd, msg.data, msg.len - 8U);
	assert(r.formats == 1U && r.rate == 22050U && r.channels == 1U);
	rdp_snd_close(&snd);

	/* From version 6 on a Quality Mode follows the formats, even with none taken. */
	snd_open(&r, &snd);
	snd_build_formats(&msg, 8U, 1U, mono, 1U);
	snd_feed(&snd, msg.data, msg.len);
	assert(r.count == 2U && r.sent_len[1] == sizeof(quality));
	assert(memcmp(r.sent[1], quality, sizeof(quality)) == 0);
	snd_build_formats(&msg, 6U, 1U, unplayable, 1U);
	r.count = 0U;
	snd_feed(&snd, msg.data, msg.len);
	assert(r.count == 2U && r.sent_len[0] == 24U && r.sent[1][0] == 0x0CU);
	rdp_snd_close(&snd);
	rdp_buf_free(&msg);
}

/* Checks the confirmation of a stamp and block at index i of the record. */
static void
snd_expect_confirm(
	const struct snd_record *r,
	size_t i,
	uint16_t stamp,
	uint8_t block)
{
	assert(r->count > i && r->sent_len[i] == 8U);
	assert(r->sent[i][0] == 0x05U && r->sent[i][1] == 0U && r->sent[i][2] == 4U && r->sent[i][3] == 0U);
	assert(r->sent[i][4] == (uint8_t)stamp && r->sent[i][5] == (uint8_t)(stamp >> 8));
	assert(r->sent[i][6] == block && r->sent[i][7] == 0U);
}

/* The data of Wave2, and of a WaveInfo with its Wave. */
static void
test_snd_waves(
	void)
{
	/* Stamp 0x1234, format 0, block 7, audio time 9, eight bytes of PCM. */
	static const uint8_t wave2[24] = {
		0x0D, 0, 20, 0, 0x34, 0x12, 0, 0, 7, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8
	};
	static const uint8_t wave2_odd[23] = {
		0x0D, 0, 19, 0, 0x35, 0x12, 0, 0, 8, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7
	};
	static const uint8_t wave2_small[19] = {
		0x0D, 0, 15, 0, 0x36, 0x12, 0, 0, 9, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3
	};
	static const uint8_t wave2_format[20] = {
		0x0D, 0, 16, 0, 0x37, 0x12, 1, 0, 10, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4
	};
	static const uint8_t wave2_long[20] = {
		0x0D, 0, 40, 0, 0x38, 0x12, 0, 0, 11, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4
	};
	static const uint8_t wave2_stub[8] = { 0x0D, 0, 4, 0, 1, 0, 0, 0 };
	/* WaveInfo: 12 bytes of data in all, 4 here, 8 in the Wave: BodySize 20. */
	static const uint8_t info[16] = {
		0x02, 0, 20, 0, 0x40, 0x12, 0, 0, 12, 0, 0, 0, 0x11, 0x12, 0x13, 0x14
	};
	static const uint8_t wave[12] = { 0, 0, 0, 0, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28 };
	/* The same length, its first byte like a Close: still the Wave. */
	static const uint8_t wave_like_close[12] = { 1, 0, 0, 0, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 };
	static const uint8_t info_format[16] = {
		0x02, 0, 20, 0, 0x41, 0x12, 1, 0, 13, 0, 0, 0, 0x11, 0x12, 0x13, 0x14
	};
	static const uint8_t info_short[16] = {
		0x02, 0, 8, 0, 0x42, 0x12, 0, 0, 14, 0, 0, 0, 0x11, 0x12, 0x13, 0x14
	};
	static const uint8_t expected[12] = {
		0x11, 0x12, 0x13, 0x14, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28
	};
	struct snd_record r;
	struct rdp_snd snd;

	/* Agrees on a format first. */
	snd_open(&r, &snd);
	snd_feed(&snd, snd_spec_formats, sizeof(snd_spec_formats));
	r.count = 0U;

	/* A whole wave in one message. */
	snd_feed(&snd, wave2, sizeof(wave2));
	assert(r.blocks == 1U && r.pcm_len == 8U && memcmp(r.pcm, wave2 + 16, 8U) == 0);
	assert(r.stamp == 0x1234U && r.block == 7U && r.count == 0U);

	/* A block may be confirmed from inside on_audio_data. */
	r.confirm_inside = &snd;
	snd_feed(&snd, wave2, sizeof(wave2));
	snd_expect_confirm(&r, 0U, 0x1239U, 7U);
	r.confirm_inside = NULL;
	r.count = 0U;

	/* Seven bytes are cut to four; three are none at all. */
	snd_feed(&snd, wave2_odd, sizeof(wave2_odd));
	assert(r.blocks == 3U && r.pcm_len == 4U && r.count == 0U);
	snd_feed(&snd, wave2_small, sizeof(wave2_small));
	assert(r.blocks == 3U);
	snd_expect_confirm(&r, 0U, 0x1236U, 9U);

	/* Another format number and a BodySize past the message are confirmed. */
	snd_feed(&snd, wave2_format, sizeof(wave2_format));
	snd_expect_confirm(&r, 1U, 0x1237U, 10U);
	snd_feed(&snd, wave2_long, sizeof(wave2_long));
	snd_expect_confirm(&r, 2U, 0x1238U, 11U);
	snd_feed(&snd, wave2_stub, sizeof(wave2_stub));
	assert(r.count == 3U && r.blocks == 3U);
	r.count = 0U;

	/* A WaveInfo and its Wave make one block. */
	snd_feed(&snd, info, sizeof(info));
	assert(r.blocks == 3U && r.count == 0U);
	snd_feed(&snd, wave, sizeof(wave));
	assert(r.blocks == 4U && r.pcm_len == 12U && memcmp(r.pcm, expected, 12U) == 0);
	assert(r.stamp == 0x1240U && r.block == 12U);
	snd_feed(&snd, info, sizeof(info));
	snd_feed(&snd, wave_like_close, sizeof(wave_like_close));
	assert(r.blocks == 5U && r.closes == 0U && r.pcm[4] == 0x31U);

	/* A Wave of the wrong length gives up its block; the next message is read again. */
	snd_feed(&snd, info, sizeof(info));
	snd_feed(&snd, wave, sizeof(wave) - 1U);
	assert(r.blocks == 5U);
	snd_expect_confirm(&r, 0U, 0x1240U, 12U);
	snd_feed(&snd, info_format, sizeof(info_format));
	snd_feed(&snd, wave, sizeof(wave));
	snd_expect_confirm(&r, 1U, 0x1241U, 13U);
	snd_feed(&snd, info_short, sizeof(info_short));
	snd_expect_confirm(&r, 2U, 0x1242U, 14U);
	snd_feed(&snd, wave2, sizeof(wave2));
	assert(r.blocks == 6U && r.count == 3U);
	rdp_snd_close(&snd);
}

/* Close once, formats again, and what comes before the formats. */
static void
test_snd_states(
	void)
{
	static const uint8_t wave2[20] = {
		0x0D, 0, 16, 0, 0x34, 0x12, 0, 0, 7, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4
	};
	static const uint8_t info[16] = {
		0x02, 0, 12, 0, 0x40, 0x12, 0, 0, 12, 0, 0, 0, 0x11, 0x12, 0x13, 0x14
	};
	static const uint8_t wave[4] = { 0, 0, 0, 0 };
	static const uint8_t training[8] = { 0x06, 0, 4, 0, 1, 0, 0, 0 };
	static const uint8_t close[4] = { 0x01, 0, 0, 0 };
	static const uint8_t unknown[4] = { 0x0E, 0, 0, 0 };
	static const uint8_t short_formats[8] = { 0x07, 0, 4, 0, 1, 2, 3, 4 };
	struct snd_record r;
	struct rdp_snd snd;

	/* Before the formats a training and waves are ignored. */
	snd_open(&r, &snd);
	snd_feed(&snd, training, sizeof(training));
	snd_feed(&snd, wave2, sizeof(wave2));
	snd_feed(&snd, info, sizeof(info));
	snd_feed(&snd, wave, sizeof(wave));
	snd_feed(&snd, unknown, sizeof(unknown));
	snd_feed(&snd, short_formats, sizeof(short_formats));
	snd_feed(&snd, wave2, 3U);
	snd_feed(&snd, NULL, 0U);
	assert(r.count == 0U && r.formats == 0U && r.blocks == 0U);

	/* Close is told once; a wave after it is confirmed, and a training answered. */
	snd_feed(&snd, snd_spec_formats, sizeof(snd_spec_formats));
	snd_feed(&snd, close, sizeof(close));
	snd_feed(&snd, close, sizeof(close));
	assert(r.closes == 1U);
	r.count = 0U;
	snd_feed(&snd, wave2, sizeof(wave2));
	assert(r.blocks == 0U);
	snd_expect_confirm(&r, 0U, 0x1234U, 7U);
	snd_feed(&snd, training, sizeof(training));
	assert(r.count == 2U && r.sent[1][0] == 0x06U);

	/* Formats a second time start over; a third one ends the sound first. */
	snd_feed(&snd, snd_spec_formats, sizeof(snd_spec_formats));
	snd_feed(&snd, snd_spec_formats, sizeof(snd_spec_formats));
	assert(strcmp(r.order, "FCFCF") == 0);

	/* The channel's end tells close once, and forgets the formats. */
	rdp_snd_close(&snd);
	rdp_snd_close(&snd);
	assert(strcmp(r.order, "FCFCFC") == 0);
	r.count = 0U;
	snd_feed(&snd, training, sizeof(training));
	assert(r.count == 0U);
}

/* A client's sound through its dynamic channel, and clients that do not take it. */
static void
test_snd_client(
	void)
{
	static const uint8_t create_snd[] = "\x10\x03" RDP_DYNVC_NAME_AUDIO;
	static const uint8_t create_lossy[] = "\x10\x04" "AUDIO_PLAYBACK_LOSSY_DVC";
	static const uint8_t accepted[] = { 0x10, 3, 0, 0, 0, 0 };
	static const uint8_t refused[] = { 0x10, 3, 0x05, 0x40, 0x00, 0x80 };
	static const uint8_t refused_lossy[] = { 0x10, 4, 0x05, 0x40, 0x00, 0x80 };
	static const uint8_t close_snd[] = { 0x40, 3 };
	static const uint8_t wave2[20] = {
		0x0D, 0, 16, 0, 0x34, 0x12, 0, 0, 7, 0, 0, 0, 9, 0, 0, 0, 1, 2, 3, 4
	};
	static const uint8_t confirm_inside[] = { 0x30, 3, 0x05, 0, 4, 0, 0x39, 0x12, 7, 0 };
	static const uint8_t confirm_after[] = { 0x30, 3, 0x05, 0, 4, 0, 0x00, 0x20, 7, 0 };
	struct scripted x;
	struct rdp_callbacks ccb;
	struct snd_record r;
	struct rdp_buf dyn;
	const uint8_t *answer;
	size_t length;
	size_t at;

	/* Makes a client that takes sound. */
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_audio_format = client_on_audio_format;
	ccb.on_audio_data = client_on_audio_data;
	ccb.on_audio_close = client_on_audio_close;
	memset(&r, 0, sizeof(r));
	rdp_buf_init(&dyn);

	/* Brings the session up with the sound channel. */
	scripted_connect_channels(&x, &ccb, RDP_CHANNEL_AUDIO);
	x.cp.snd = &r;
	feed_demand_active(x.c, 1280U, 720U);
	feed_font_map(x.c);

	/* Without the channel a confirmation sends nothing. */
	rdp_buf_clear(&x.cp.tx);
	assert(rdp_client_audio_confirm(x.c, 1U, 1U) == RDP_OK && x.cp.tx.len == 0U);

	/* Accepts the channel it knows and refuses the lossy one. */
	answer = feed_dynvc(&x, create_snd, sizeof(create_snd), &length);
	assert(length == sizeof(accepted) && memcmp(answer, accepted, sizeof(accepted)) == 0);
	answer = feed_dynvc(&x, create_lossy, sizeof(create_lossy), &length);
	assert(length == sizeof(refused_lossy) && memcmp(answer, refused_lossy, sizeof(refused_lossy)) == 0);

	/* The formats in a DATA PDU: the answer, byte for byte. */
	assert(rdp_dynvc_encode_data(&dyn, 3U, snd_spec_formats, sizeof(snd_spec_formats)) == RDP_OK);
	answer = feed_dynvc(&x, dyn.data, dyn.len, &length);
	assert(length == 2U + sizeof(snd_spec_answer) && answer[0] == 0x30U && answer[1] == 3U);
	assert(memcmp(answer + 2, snd_spec_answer, sizeof(snd_spec_answer)) == 0);
	assert(r.formats == 1U && r.rate == 22050U && r.channels == 2U);

	/* A Wave2 split over two PDUs, confirmed from inside the callback. */
	r.confirm_client = x.c;
	rdp_buf_clear(&dyn);
	assert(rdp_dynvc_encode_data_first(&dyn, 3U, sizeof(wave2), wave2, 10U) == RDP_OK);
	(void)feed_dynvc(&x, dyn.data, dyn.len, &length);
	assert(length == 0U && r.blocks == 0U);
	rdp_buf_clear(&dyn);
	assert(rdp_dynvc_encode_data(&dyn, 3U, wave2 + 10, sizeof(wave2) - 10U) == RDP_OK);
	answer = feed_dynvc(&x, dyn.data, dyn.len, &length);
	assert(r.blocks == 1U && r.pcm_len == 4U && r.stamp == 0x1234U && r.block == 7U);
	assert(length == sizeof(confirm_inside) && memcmp(answer, confirm_inside, sizeof(confirm_inside)) == 0);
	r.confirm_client = NULL;

	/* A confirmation after the callback. */
	rdp_buf_clear(&x.cp.tx);
	assert(rdp_client_audio_confirm(x.c, 0x2000U, 7U) == RDP_OK);
	at = 0U;
	answer = next_dynvc(&x.cp.tx, &at, &length);
	assert(length == sizeof(confirm_after) && memcmp(answer, confirm_after, sizeof(confirm_after)) == 0);

	/* A message too long to keep is dropped, not the connection. */
	rdp_buf_clear(&dyn);
	assert(rdp_dynvc_encode_data_first(&dyn, 3U, RDP_MAX_PDU_SIZE + 1U, wave2, 10U) == RDP_OK);
	(void)feed_dynvc(&x, dyn.data, dyn.len, &length);
	assert(length == 0U && r.closes == 0U);

	/* The channel's CLOSE ends the sound and is answered. */
	answer = feed_dynvc(&x, close_snd, sizeof(close_snd), &length);
	assert(length == sizeof(close_snd) && memcmp(answer, close_snd, sizeof(close_snd)) == 0);
	assert(r.closes == 1U);
	rdp_buf_clear(&x.cp.tx);
	assert(rdp_client_audio_confirm(x.c, 1U, 1U) == RDP_OK && x.cp.tx.len == 0U);

	/* A second CREATE ends the first one's sound; destroying the client ends the last. */
	(void)feed_dynvc(&x, create_snd, sizeof(create_snd), &length);
	rdp_buf_clear(&dyn);
	assert(rdp_dynvc_encode_data(&dyn, 3U, snd_spec_formats, sizeof(snd_spec_formats)) == RDP_OK);
	(void)feed_dynvc(&x, dyn.data, dyn.len, &length);
	(void)feed_dynvc(&x, create_snd, sizeof(create_snd), &length);
	assert(r.closes == 2U);
	(void)feed_dynvc(&x, dyn.data, dyn.len, &length);
	scripted_close(&x);
	assert(strcmp(r.order, "FCFCFC") == 0);
	rdp_buf_free(&dyn);

	/* A client that asked for no sound refuses the channel. */
	scripted_open(&x);
	feed_demand_active(x.c, 1280U, 720U);
	feed_font_map(x.c);
	answer = feed_dynvc(&x, create_snd, sizeof(create_snd), &length);
	assert(length == sizeof(refused) && memcmp(answer, refused, sizeof(refused)) == 0);
	rdp_buf_clear(&x.cp.tx);
	assert(rdp_client_audio_confirm(x.c, 1U, 1U) == RDP_OK && x.cp.tx.len == 0U);
	scripted_close(&x);
	assert(rdp_client_audio_confirm(NULL, 1U, 1U) == RDP_ERR_INVAL);
}

/* The logon tells the server to play no sound here unless the client asked for sound. */
static void
test_snd_info_packet(
	void)
{
	/* Flags of the logon with a password: with NOAUDIOPLAYBACK, and without. */
	static const uint8_t quiet[4] = { 0x5B, 0x01, 0x0A, 0x00 };
	static const uint8_t sound[4] = { 0x5B, 0x01, 0x02, 0x00 };
	struct rdp_client_config cfg;
	struct rdp_buf out;

	/* Builds a logon with flags to look for. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.domain = "";
	cfg.user_name = "a";
	cfg.password = "b";
	rdp_buf_init(&out);
	assert(rdp_sec_encode_info_pkt(&out, &cfg) == RDP_OK);
	assert(memcmp(out.data + 8, quiet, 4U) == 0);
	rdp_buf_clear(&out);
	cfg.channels = RDP_CHANNEL_CLIPBOARD;
	assert(rdp_sec_encode_info_pkt(&out, &cfg) == RDP_OK);
	assert(memcmp(out.data + 8, quiet, 4U) == 0);
	rdp_buf_clear(&out);
	cfg.channels = RDP_CHANNEL_AUDIO;
	assert(rdp_sec_encode_info_pkt(&out, &cfg) == RDP_OK);
	assert(memcmp(out.data + 8, sound, 4U) == 0);
	rdp_buf_free(&out);

	/* The same from a client: the channels it asked for reach its logon. */
	expect_logon_flags(0U, quiet);
	expect_logon_flags(RDP_CHANNEL_AUDIO, sound);
}

/* Logs a client with these channels on and finds the flags of its Client Info in its bytes. */
static void
expect_logon_flags(
	uint32_t channels,
	const uint8_t *flags)
{
	/* The security header of an info packet and a code page of 0. */
	static const uint8_t head[8] = { 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;
	struct rdp_client *c;
	struct rdp_server *s;
	struct rdp_buf sent;
	size_t at;
	int found;
	int diff;

	/* Starts both ends from nothing. */
	memset(&cp, 0, sizeof(cp));
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&cp.tx);
	rdp_buf_init(&sp.tx);
	rdp_buf_init(&sent);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	sp.hold_auth = 1;
	s = rdp_server_create(&scb, &sp, NULL);
	assert(s != NULL);
	sp.srv_handle = s;
	c = rdp_client_create(&ccb, &cp);
	assert(c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.channels = channels;
	assert(rdp_client_connect(c, &ccfg) == RDP_OK);
	pump_loopback(c, &cp, s, &sp, 0);
	assert(rdp_server_tls_established(s) == RDP_OK);
	assert(rdp_client_tls_established(c) == RDP_OK);
	pump_and_keep(c, &cp, s, &sp, &sent);

	/* Looks for the logon among the bytes the client sent. */
	found = 0;
	for (at = 0U; at + sizeof(head) + 4U <= sent.len; at++) {
		/* Finds the start of a Client Info. */
		diff = memcmp(sent.data + at, head, sizeof(head));
		if (diff != 0)
			continue;

		/* The flags follow its start. */
		assert(memcmp(sent.data + at + sizeof(head), flags, 4U) == 0);
		found++;
	}

	/* There is exactly one. */
	assert(found == 1);

	/* Releases both ends. */
	rdp_client_destroy(c);
	rdp_server_destroy(s);
	rdp_buf_free(&cp.tx);
	rdp_buf_free(&sp.tx);
	rdp_buf_free(&sent);
}

/* The client's audio callbacks of the loopback peer. */
static void
client_on_audio_format(
	void *user,
	uint32_t rate,
	uint32_t channels)
{
	struct loopback_peer *p;

	/* Records the format. */
	p = (struct loopback_peer *)user;
	assert(p->snd != NULL);
	snd_record_format(p->snd, rate, channels);
}

/* Records a block of the client, and confirms it from inside when asked. */
static void
client_on_audio_data(
	void *user,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block)
{
	struct loopback_peer *p;
	struct rdp_client *confirm;

	/* Records the data. */
	p = (struct loopback_peer *)user;
	assert(p->snd != NULL);
	confirm = p->snd->confirm_client;
	snd_record_data(p->snd, pcm, len, stamp, block);
	if (confirm != NULL)
		assert(rdp_client_audio_confirm(confirm, (uint16_t)(stamp + 5U), block) == RDP_OK);
}

/* Records the end of the client's sound. */
static void
client_on_audio_close(
	void *user)
{
	struct loopback_peer *p;

	/* Records the close. */
	p = (struct loopback_peer *)user;
	assert(p->snd != NULL);
	snd_record_close(p->snd);
}

/* A server without a sound channel must not call any of them. */
static void
unexpected_audio_format(
	void *user,
	uint32_t rate,
	uint32_t channels)
{
	UNUSED_PARAMETER(user);
	UNUSED_PARAMETER(rate);
	UNUSED_PARAMETER(channels);
	assert(0);
}

/*
 * One client and one server joined in memory, with what their clipboard
 * callbacks saw.  The loopback peers carry their user pointer to the callbacks.
 */
struct clip_side {
	int ready;
	int offers;
	int has_text;
	int texts;
	int no_text;
	int requests;
	char text[128];
};

struct clip_pair {
	struct loopback_peer cp;
	struct loopback_peer sp;
	struct rdp_client *c;
	struct rdp_server *s;
	struct clip_side client;
	struct clip_side server;
	struct rdp_buf server_sent;	/* Everything the server sent. */
	int offer_on_connected;		/* The server offers text as soon as it is connected. */
};

/* The pair under test, which the callbacks write; the peers' user pointers carry the transport. */
static struct clip_pair *pair_now;

/* Connects the pair and pumps it to the end. */
static void
clip_pair_open(
	struct clip_pair *x,
	uint32_t server_channels,
	uint32_t client_channels,
	int offer_on_connected)
{
	struct rdp_callbacks ccb;
	struct rdp_callbacks scb;
	struct rdp_server_config scfg;
	struct rdp_client_config ccfg;

	/* Starts from nothing. */
	memset(x, 0, sizeof(*x));
	pair_now = x;
	x->offer_on_connected = offer_on_connected;
	rdp_buf_init(&x->cp.tx);
	rdp_buf_init(&x->sp.tx);
	rdp_buf_init(&x->server_sent);
	memset(&ccb, 0, sizeof(ccb));
	ccb.send_bytes = peer_send_bytes;
	ccb.on_clip_ready = pair_on_client_ready;
	ccb.on_clip_offer = pair_on_client_offer;
	ccb.on_clip_text = pair_on_client_text;
	ccb.on_clip_request = pair_on_client_request;
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	scb.on_auth_request = peer_on_auth;
	scb.on_connected = pair_on_connected;
	scb.on_clip_ready = pair_on_server_ready;
	scb.on_clip_offer = pair_on_server_offer;
	scb.on_clip_text = pair_on_server_text;
	scb.on_clip_request = pair_on_server_request;
	memset(&scfg, 0, sizeof(scfg));
	scfg.channels = server_channels;
	x->s = rdp_server_create(&scb, &x->sp, &scfg);
	assert(x->s != NULL);
	x->sp.srv_handle = x->s;
	x->c = rdp_client_create(&ccb, &x->cp);
	assert(x->c != NULL);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 1280U;
	ccfg.height = 720U;
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	ccfg.channels = client_channels;
	assert(rdp_client_connect(x->c, &ccfg) == RDP_OK);
	clip_pair_pump(x);
	assert(rdp_server_tls_established(x->s) == RDP_OK);
	assert(rdp_client_tls_established(x->c) == RDP_OK);
	clip_pair_pump(x);
	assert(rdp_client_is_connected(x->c) == 1);
	assert(rdp_server_is_connected(x->s) == 1);
}

/* Carries the bytes both ways until neither side has more. */
static void
clip_pair_pump(
	struct clip_pair *x)
{
	struct rdp_buf tmp;
	int progress;

	/* Carries bytes until neither side sends more. */
	rdp_buf_init(&tmp);
	do {
		progress = 0;
		if (x->cp.tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, x->cp.tx.data, x->cp.tx.len) == RDP_OK);
			rdp_buf_clear(&x->cp.tx);
			assert(rdp_server_feed(x->s, tmp.data, tmp.len) == RDP_OK);
			progress = 1;
		}

		/* Then the server's bytes, kept for the test. */
		if (x->sp.tx.len > 0U) {
			rdp_buf_clear(&tmp);
			assert(rdp_buf_append(&tmp, x->sp.tx.data, x->sp.tx.len) == RDP_OK);
			assert(rdp_buf_append(&x->server_sent, x->sp.tx.data, x->sp.tx.len) == RDP_OK);
			rdp_buf_clear(&x->sp.tx);
			assert(rdp_client_feed(x->c, tmp.data, tmp.len) == RDP_OK);
			progress = 1;
		}
	} while (progress != 0);
	rdp_buf_free(&tmp);
}

/* Destroys the pair. */
static void
clip_pair_close(
	struct clip_pair *x)
{
	rdp_client_destroy(x->c);
	rdp_server_destroy(x->s);
	rdp_buf_free(&x->cp.tx);
	rdp_buf_free(&x->sp.tx);
	rdp_buf_free(&x->server_sent);
}

/* The server's session is up; some cases offer text at once, before the client listed anything. */
static void
pair_on_connected(
	void *user,
	uint32_t w,
	uint32_t h)
{
	UNUSED_PARAMETER(user);
	UNUSED_PARAMETER(w);
	UNUSED_PARAMETER(h);
	if (pair_now->offer_on_connected != 0)
		assert(rdp_server_clip_offer(pair_now->s, 1) == RDP_OK);
}

/* Counts the times the server's clipboard became ready. */
static void
pair_on_server_ready(
	void *user)
{
	UNUSED_PARAMETER(user);
	pair_now->server.ready++;
}

/* Records an offer the server was told of. */
static void
pair_on_server_offer(
	void *user,
	int has_text)
{
	UNUSED_PARAMETER(user);
	pair_now->server.offers++;
	pair_now->server.has_text = has_text;
}

/* Keeps the text the server received, or that there was none. */
static void
pair_on_server_text(
	void *user,
	const char *text,
	size_t len)
{
	UNUSED_PARAMETER(user);
	pair_now->server.texts++;
	pair_now->server.no_text = 0;
	pair_now->server.text[0] = '\0';
	if (text == NULL) {
		pair_now->server.no_text = 1;
		return;
	}

	/* The text fits in what the test keeps. */
	assert(len < sizeof(pair_now->server.text));
	memcpy(pair_now->server.text, text, len + 1U);
}

/* Counts a request for the server's text. */
static void
pair_on_server_request(
	void *user)
{
	UNUSED_PARAMETER(user);
	pair_now->server.requests++;
}

/* Counts the times the client's clipboard became ready. */
static void
pair_on_client_ready(
	void *user)
{
	UNUSED_PARAMETER(user);
	pair_now->client.ready++;
}

/* Records an offer the client was told of. */
static void
pair_on_client_offer(
	void *user,
	int has_text)
{
	UNUSED_PARAMETER(user);
	pair_now->client.offers++;
	pair_now->client.has_text = has_text;
}

/* Keeps the text the client received, or that there was none. */
static void
pair_on_client_text(
	void *user,
	const char *text,
	size_t len)
{
	UNUSED_PARAMETER(user);
	pair_now->client.texts++;
	pair_now->client.no_text = 0;
	pair_now->client.text[0] = '\0';
	if (text == NULL) {
		pair_now->client.no_text = 1;
		return;
	}

	/* The text fits in what the test keeps. */
	assert(len < sizeof(pair_now->client.text));
	memcpy(pair_now->client.text, text, len + 1U);
}

/* Counts a request for the client's text. */
static void
pair_on_client_request(
	void *user)
{
	UNUSED_PARAMETER(user);
	pair_now->client.requests++;
}

/* Text goes both ways with its line ends, and nothing placed comes back on its own. */
static void
test_server_clip_both_ways(
	void)
{
	static const char to_server[] = "\xe3\x81\x82\r\nb";
	static const char at_server[] = "\xe3\x81\x82\nb";
	static const char to_client[] = "\xe3\x81\x84\n\xe3\x81\x86";
	static const uint8_t wire[10] = { 0x44U, 0x30U, 0x0DU, 0x00U, 0x0AU, 0x00U, 0x46U, 0x30U, 0x00U, 0x00U };
	struct clip_pair x;
	size_t i;
	int found;
	int diff;

	/* Both sides are ready once the client listed its (empty) formats. */
	clip_pair_open(&x, RDP_CHANNEL_CLIPBOARD, RDP_CHANNEL_CLIPBOARD, 0);
	assert(x.client.ready == 1 && x.server.ready == 1);
	assert(x.server.offers == 1 && x.server.has_text == 0);
	assert(x.client.offers == 0);

	/* The client copies: the server asks, and gets the text with LF line ends. */
	assert(rdp_client_clip_offer(x.c, 1) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.server.offers == 2 && x.server.has_text == 1);
	assert(rdp_server_clip_request(x.s) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.client.requests == 1);
	assert(rdp_client_clip_send(x.c, to_server, sizeof(to_server) - 1U) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.server.texts == 1 && strcmp(x.server.text, at_server) == 0);

	/* What the server took is not announced back to the client. */
	assert(x.client.offers == 0);

	/* The server copies: the client asks, and the wire has CR LF. */
	assert(rdp_server_clip_offer(x.s, 1) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.client.offers == 1 && x.client.has_text == 1);
	assert(rdp_client_clip_request(x.c) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.server.requests == 1);
	rdp_buf_clear(&x.server_sent);
	assert(rdp_server_clip_send(x.s, to_client, sizeof(to_client) - 1U) == RDP_OK);
	clip_pair_pump(&x);
	found = 0;
	for (i = 0U; i + sizeof(wire) <= x.server_sent.len; i++) {
		/* Compares the bytes that start here. */
		diff = memcmp(x.server_sent.data + i, wire, sizeof(wire));
		if (diff == 0)
			found = 1;
	}

	/* The bytes on the wire were seen. */
	assert(found == 1);
	assert(x.client.texts == 1 && strcmp(x.client.text, to_client) == 0);

	/* A request the server cannot answer is refused, and the session stays. */
	assert(rdp_client_clip_request(x.c) == RDP_OK);
	clip_pair_pump(&x);
	assert(rdp_server_clip_send(x.s, NULL, 0U) == RDP_OK);
	clip_pair_pump(&x);
	assert(x.client.texts == 2 && x.client.no_text == 1);
	assert(rdp_server_is_connected(x.s) == 1);
	clip_pair_close(&x);
}

/* A server that holds text before the client listed lists it once it did. */
static void
test_server_clip_early_offer(
	void)
{
	struct clip_pair x;

	/* Starts a session whose client has text already. */
	clip_pair_open(&x, RDP_CHANNEL_CLIPBOARD, RDP_CHANNEL_CLIPBOARD, 1);
	assert(x.client.offers == 1 && x.client.has_text == 1);
	clip_pair_close(&x);
}

/* A client that asks for no clipboard gets the same bytes, and a server that serves none says nothing. */
static void
test_server_clip_bytes(
	void)
{
	struct clip_pair with;
	struct clip_pair without;

	/* Runs the same session with and without the channel on one side. */
	clip_pair_open(&without, 0U, 0U, 1);
	clip_pair_open(&with, RDP_CHANNEL_CLIPBOARD, 0U, 1);
	assert(with.server_sent.len == without.server_sent.len);
	assert(memcmp(with.server_sent.data, without.server_sent.data, with.server_sent.len) == 0);
	assert(with.server.ready == 0);

	/* The server's calls do nothing without a channel. */
	pair_now = &with;
	assert(rdp_server_clip_request(with.s) == RDP_OK);
	assert(rdp_server_clip_send(with.s, "x", 1U) == RDP_OK);
	assert(with.sp.tx.len == 0U);
	clip_pair_close(&with);
	clip_pair_close(&without);
}

/* The clipboard's channel name is found in capitals too. */
static void
test_server_clip_names(
	void)
{
	struct rdp_mcs_connect_info info;
	struct rdp_buf out;
	size_t i;
	int patched;
	int diff;

	/* As the client names it. */
	rdp_buf_init(&out);
	assert(rdp_mcs_encode_connect_initial(&out, 1280U, 720U, RDP_VC_DRDYNVC | RDP_VC_CLIPRDR, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	assert(rdp_mcs_decode_connect_initial(out.data, out.len, &info) == RDP_OK);
	assert(info.has_cliprdr == 1 && info.cliprdr_channel == 1005U);
	assert(info.has_drdynvc == 1 && info.drdynvc_channel == 1004U);

	/* In capitals. */
	patched = 0;
	for (i = 0U; i + 8U <= out.len; i++) {
		/* Finds the name as the client wrote it. */
		diff = memcmp(out.data + i, "cliprdr", 8U);
		if (diff == 0) {
			memcpy(out.data + i, "CLIPRDR", 8U);
			patched = 1;
		}
	}

	/* One name was found. */
	assert(patched == 1);
	assert(rdp_mcs_decode_connect_initial(out.data, out.len, &info) == RDP_OK);
	assert(info.has_cliprdr == 1 && info.cliprdr_channel == 1005U);

	/* Another name is not the clipboard's. */
	for (i = 0U; i + 8U <= out.len; i++) {
		/* Finds the name in capitals. */
		diff = memcmp(out.data + i, "CLIPRDR", 8U);
		if (diff == 0)
			memcpy(out.data + i, "cliprdx", 8U);
	}

	/* A name the server does not know is not the clipboard. */
	assert(rdp_mcs_decode_connect_initial(out.data, out.len, &info) == RDP_OK);
	assert(info.has_cliprdr == 0);
	rdp_buf_free(&out);
}

/* Feeds one MCS PDU to the server inside its X.224 framing. */
static void
server_feed_mcs(
	struct rdp_server *s,
	const struct rdp_buf *mcs)
{
	struct rdp_buf tpkt;

	/* Wraps the message as the client sends it. */
	rdp_buf_init(&tpkt);
	assert(rdp_x224_encode_dt(&tpkt, mcs->data, mcs->len) == RDP_OK);
	assert(rdp_server_feed(s, tpkt.data, tpkt.len) == RDP_OK);
	rdp_buf_free(&tpkt);
}

/* A client that joins drdynvc before the clipboard is answered for both, and its logon is taken. */
static void
test_server_clip_join_order(
	void)
{
	struct loopback_peer sp;
	struct rdp_callbacks scb;
	struct rdp_server_config scfg;
	struct rdp_client_config ccfg;
	struct rdp_server *s;
	struct rdp_buf buf;
	struct rdp_buf info;
	static const uint16_t joins[4] = { RDP_MCS_IO_CHANNEL, 1002U, 1004U, 1005U };
	size_t i;

	/* Starts from nothing. */
	memset(&sp, 0, sizeof(sp));
	rdp_buf_init(&sp.tx);
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = peer_send_bytes;
	memset(&scfg, 0, sizeof(scfg));
	scfg.channels = RDP_CHANNEL_CLIPBOARD;
	s = rdp_server_create(&scb, &sp, &scfg);
	assert(s != NULL);
	rdp_buf_init(&buf);
	assert(rdp_x224_encode_cr(&buf, RDP_NEG_PROTO_SSL) == RDP_OK);
	assert(rdp_server_feed(s, buf.data, buf.len) == RDP_OK);
	assert(rdp_server_tls_established(s) == RDP_OK);
	rdp_buf_clear(&buf);
	assert(rdp_mcs_encode_connect_initial(&buf, 1280U, 720U, RDP_VC_DRDYNVC | RDP_VC_CLIPRDR, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	server_feed_mcs(s, &buf);
	rdp_buf_clear(&buf);
	assert(rdp_mcs_encode_erect_domain(&buf) == RDP_OK);
	server_feed_mcs(s, &buf);
	rdp_buf_clear(&buf);
	assert(rdp_mcs_encode_attach_user_req(&buf) == RDP_OK);
	server_feed_mcs(s, &buf);

	/* Every join is confirmed, the clipboard's after drdynvc's. */
	for (i = 0U; i < 4U; i++) {
		rdp_buf_clear(&sp.tx);
		rdp_buf_clear(&buf);
		assert(rdp_mcs_encode_channel_join_req(&buf, 1002U, joins[i]) == RDP_OK);
		server_feed_mcs(s, &buf);
		assert(sp.tx.len > 0U);
	}

	/* The logon follows and the license goes out. */
	rdp_buf_clear(&sp.tx);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.user_name = "awe";
	ccfg.password = "pass123";
	rdp_buf_clear(&buf);
	rdp_buf_init(&info);
	assert(rdp_sec_encode_info_pkt(&info, &ccfg) == RDP_OK);
	assert(rdp_mcs_encode_send_data_req(&buf, 1002U, RDP_MCS_IO_CHANNEL, info.data, info.len) == RDP_OK);
	rdp_buf_free(&info);
	server_feed_mcs(s, &buf);
	assert(sp.tx.len > 0U);
	rdp_server_destroy(s);
	rdp_buf_free(&buf);
	rdp_buf_free(&sp.tx);
}
