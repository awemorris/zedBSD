/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * I/O-independent RDP client protocol state machine.
 */

#include "rdp-internal.h"
#include "cliprdr.h"
#include "rdpsnd.h"

#include "codec-clear.h"
#include "codec-planar.h"
#include "codec-rfx.h"
#include "gfx-surface.h"
#include "zgfx.h"

#include <crypto/crypto.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The base of the code a graphics pipeline's format failure reports, plus the command. */
#define GRAPHICS_FAILURE_BASE	0x20000U

/*
 * Per-connection RDP client state machine instance.
 */
struct rdp_client {
	struct rdp_callbacks cb;
	void *user;
	enum rdp_client_state state;
	struct rdp_client_config cfg;
	char domain_buf[128];
	char user_buf[128];
	char pass_buf[128];
	char cname_buf[128];
	char server_name_buf[256];
	uint32_t requested_protocols;
	uint32_t selected_protocol;
	struct rdp_failure failure;
	uint8_t *server_pubkey;
	size_t server_pubkey_len;
	uint8_t channel_binding[16];
	int has_channel_binding;
	struct rdp_nla_client *nla;
	struct rdp_buf rx;
	struct rdp_vc_reasm vc_reasm;
	struct rdp_dynvc_stream gfx_stream;
	struct rdp_dynvc_stream disp_stream;
	struct rdp_zgfx *zgfx;	/* The graphics state: NULL until the channel of a client with on_gfx_frame opens. */
	struct rdp_clear *clear;
	struct rdp_rfx *rfx;
	struct rdp_gfx *gfx;
	const struct rdp_gfx_rect *frame_damage;	/* The changed rectangle while on_gfx_frame runs; NULL otherwise. */
	int output_cleared;	/* A reset blacked the whole output since the last frame shown. */
	uint16_t user_id;
	uint16_t io_channel;
	uint16_t drdynvc_channel;
	int has_drdynvc;
	uint16_t clip_channel;		/* The clipboard's channel; 0 without one. */
	struct rdp_vc_reasm clip_reasm;
	struct rdp_clip clip;
	int has_snd_dynvc;	/* The server opened the sound output channel. */
	uint32_t snd_dynvc_id;
	struct rdp_dynvc_stream snd_stream;
	struct rdp_snd snd;
	uint32_t share_id;
	uint32_t gfx_dynvc_id;
	uint32_t disp_dynvc_id;
	int has_gfx_dynvc;
	int has_disp_dynvc;
	int disp_caps;		/* The server sent the Display Control capabilities. */
	uint32_t resize_w;	/* The last size asked for, while resize_pending. */
	uint32_t resize_h;
	int resize_pending;
	uint32_t sent_w;	/* The last size sent to the server. */
	uint32_t sent_h;
	uint32_t total_decoded;
	uint32_t cur_frame_id;
	uint16_t cur_codec_id;
	int has_pending_frame;
	struct rdp_avc_stream cur_avc;
	struct rdp_avc_rect luma_rects[RDP_MAX_AVC_RECTS];
	struct rdp_avc_quant luma_quants[RDP_MAX_AVC_RECTS];
	struct rdp_avc_rect chroma_rects[RDP_MAX_AVC_RECTS];
	struct rdp_avc_quant chroma_quants[RDP_MAX_AVC_RECTS];
	struct rdp_buf frame_copy;
	size_t chroma_off;
	int refused;
	uint32_t refusal_code;
	int credentials_sent;
	int activated;		/* The first Font Map came: the session is up. */
	int size_changed;	/* A reactivation changed the desktop's size. */
	unsigned reactivations;	/* Counted since reactivation_since. */
	time_t reactivation_since;
	struct rdp_client_statistics statistics;	/* Without the open graphics pipeline's part. */
};

static int send_raw(struct rdp_client *c, const struct rdp_buf *buf);
static int send_mcs_dt(struct rdp_client *c, const struct rdp_buf *mcs);
static int send_mcs_connect_initial(struct rdp_client *c);
static int send_io_data(struct rdp_client *c, const struct rdp_buf *sec_pdu);
static int send_info_packet(struct rdp_client *c);
static int handle_post_nla_ts_error(struct rdp_client *c);
static void record_failure(struct rdp_client *c, enum rdp_failure_kind kind, uint32_t code);
static int handle_error_info(struct rdp_client *c, const uint8_t *body, size_t body_len);
static int send_dynvc_chunk_cb(void *ctx, const uint8_t *chunk, size_t len);
static int send_channel_chunk(struct rdp_client *c, uint16_t channel, const uint8_t *chunk, size_t len);
static int send_channel_join(struct rdp_client *c, uint16_t channel, enum rdp_client_state next);
static int join_after_clipboard(struct rdp_client *c);
static int handle_clip_data(struct rdp_client *c, const uint8_t *data, size_t len);
static int send_clip_chunk_cb(void *ctx, const uint8_t *chunk, size_t len);
static int clip_send(void *ctx, const uint8_t *msg, size_t len);
static void clip_ready(void *ctx);
static void clip_offer(void *ctx, int has_text);
static void clip_text(void *ctx, const char *text, size_t len);
static void clip_request(void *ctx);
static int handle_snd_data(struct rdp_client *c, const struct rdp_dynvc_msg *msg);
static int snd_send(void *ctx, const uint8_t *msg, size_t len);
static void snd_format(void *ctx, uint32_t rate, uint32_t channels);
static void snd_data(void *ctx, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
static void snd_close(void *ctx);
static int send_dynvc_msg(struct rdp_client *c, uint32_t chan_id, const struct rdp_buf *payload);
static int copy_str(char *dst, size_t dst_sz, const char *src);
static int handle_x224_cc(struct rdp_client *c, const uint8_t *tpdu, size_t len, size_t consumed);
static int handle_tpkt_packet(struct rdp_client *c, const uint8_t *tpdu, size_t len);
static int handle_mcs_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_io_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_dynvc_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_gfx_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int graphics_open(struct rdp_client *c);
static void graphics_close(struct rdp_client *c);
static int graphics_feed(struct rdp_client *c, const uint8_t *message, size_t len);
static int graphics_send(void *user, const uint8_t *data, size_t len);
static int graphics_reset(void *user, uint32_t width, uint32_t height);
static int graphics_avc(void *user, uint16_t surface_id, const uint8_t *data, size_t len, uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static void graphics_avc_release(void *user, uint16_t surface_id);
static int graphics_frame(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height, const struct rdp_gfx_rect *damaged);
static int handle_disp_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_license_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_share_pdu(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_broken_share_pdu(struct rdp_client *c);
static int handle_demand_active(struct rdp_client *c, const uint8_t *data, size_t len);
static int handle_deactivate_all(struct rdp_client *c);
static int handle_font_map(struct rdp_client *c);
static int handle_dynvc_create(struct rdp_client *c, const struct rdp_dynvc_msg *msg);
static int handle_dynvc_close(struct rdp_client *c, uint32_t channel_id);
static int send_pending_resize(struct rdp_client *c);

/*
 * What the clipboard of a client asks of it: the channel and the caller's
 * callbacks.  Constant, shared by every client.
 */
static const struct rdp_clip_ops client_clip_ops = {
	clip_send,
	clip_ready,
	clip_offer,
	clip_text,
	clip_request
};

/*
 * What the sound of a client asks of it: the channel and the caller's
 * callbacks.  Constant, shared by every client.
 */
static const struct rdp_snd_ops client_snd_ops = {
	snd_send,
	snd_format,
	snd_data,
	snd_close
};

/*
 * Allocates and initializes a new RDP client state machine.
 */
struct rdp_client *
rdp_client_create(
	const struct rdp_callbacks *cb,
	void *user)
{
	struct rdp_client *c;

	/* Rejects callers without a valid send_bytes transport callback. */
	if (cb == NULL || cb->send_bytes == NULL)
		return NULL;

	/* Allocates and zeroes the client context. */
	c = (struct rdp_client *)calloc(1U, sizeof(*c));
	if (c == NULL)
		return NULL;

	/* Starts idle, with empty buffers and the two channels' handlers. */
	c->cb = *cb;
	c->user = user;
	c->state = RDP_CLI_INIT;
	rdp_buf_init(&c->rx);
	rdp_buf_init(&c->vc_reasm.buf);
	rdp_buf_init(&c->clip_reasm.buf);
	c->clip_reasm.limit = RDP_CLIP_MESSAGE_MAX;
	rdp_clip_init(&c->clip, &client_clip_ops, c);
	rdp_buf_init(&c->snd_stream.buf);
	rdp_snd_init(&c->snd, &client_snd_ops, c);
	rdp_buf_init(&c->gfx_stream.buf);
	rdp_buf_init(&c->disp_stream.buf);
	rdp_buf_init(&c->frame_copy);

	/* Succeeded: client state machine ready for rdp_client_connect(). */
	return c;
}

/*
 * Destroys an RDP client state machine and frees all buffers.
 */
void
rdp_client_destroy(
	struct rdp_client *client)
{
	/* Allows NULL pointers safely. */
	if (client == NULL)
		return;

	/* Drops the graphics state first: its surfaces release their decoders. */
	graphics_close(client);

	/* Ends the sound while the client is whole, so on_audio_close may come. */
	rdp_snd_close(&client->snd);
	rdp_dynvc_stream_reset(&client->snd_stream);
	rdp_nla_client_free(client->nla);
	client->nla = NULL;
	if (client->server_pubkey != NULL) {
		OPENSSL_cleanse(client->server_pubkey, client->server_pubkey_len);
		free(client->server_pubkey);
	}

	/* Erases what may hold secrets and frees the rest. */
	OPENSSL_cleanse(client->channel_binding, sizeof(client->channel_binding));
	rdp_buf_wipe(&client->rx);
	rdp_vc_reasm_reset(&client->vc_reasm);
	rdp_buf_wipe(&client->clip_reasm.buf);
	rdp_vc_reasm_reset(&client->clip_reasm);
	rdp_dynvc_stream_reset(&client->gfx_stream);
	rdp_dynvc_stream_reset(&client->disp_stream);
	rdp_buf_free(&client->frame_copy);
	OPENSSL_cleanse(client->domain_buf, sizeof(client->domain_buf));
	OPENSSL_cleanse(client->user_buf, sizeof(client->user_buf));
	OPENSSL_cleanse(client->pass_buf, sizeof(client->pass_buf));
	free(client);
}

/*
 * Begins an RDP client handshake by sending X.224 Connection Request.
 */
int
rdp_client_connect(
	struct rdp_client *client,
	const struct rdp_client_config *cfg)
{
	struct rdp_buf out;
	uint32_t requested;
	int error;

	/* Validates arguments and initial state. */
	if (client == NULL || cfg == NULL)
		return RDP_ERR_INVAL;

	/* A client connects only once. */
	if (client->state != RDP_CLI_INIT)
		return RDP_ERR_STATE;

	/* Refuses a desktop larger than the protocol carries. */
	if (cfg->width > RDP_MAX_DIMENSION || cfg->height > RDP_MAX_DIMENSION)
		return RDP_ERR_INVAL;

	/* Refuses a security policy that is not one of the three. */
	if (cfg->security != RDP_SECURITY_TLS &&
	    cfg->security != RDP_SECURITY_NLA_OR_TLS &&
	    cfg->security != RDP_SECURITY_NLA)
		return RDP_ERR_INVAL;

	/* Stores connection configuration strings locally. */
	copy_str(client->domain_buf, sizeof(client->domain_buf), cfg->domain);
	copy_str(client->user_buf, sizeof(client->user_buf), cfg->user_name);
	copy_str(client->pass_buf, sizeof(client->pass_buf), cfg->password);
	copy_str(client->cname_buf, sizeof(client->cname_buf), cfg->client_name);
	copy_str(client->server_name_buf, sizeof(client->server_name_buf), cfg->server_name);
	client->cfg.width = cfg->width > 0U ? cfg->width : 1280U;
	client->cfg.height = cfg->height > 0U ? cfg->height : 720U;
	client->cfg.domain = client->domain_buf;
	client->cfg.user_name = client->user_buf;
	client->cfg.password = client->pass_buf;
	client->cfg.client_name = client->cname_buf;
	client->cfg.security = cfg->security;
	client->cfg.server_name = client->server_name_buf;
	client->cfg.keyboard_layout = cfg->keyboard_layout;
	client->cfg.channels = cfg->channels & (RDP_CHANNEL_CLIPBOARD | RDP_CHANNEL_AUDIO);

	/* Selects the requestedProtocols mask from the configured security policy. */
	requested = RDP_NEG_PROTO_SSL;
	if (cfg->security != RDP_SECURITY_TLS) {
		requested = RDP_NEG_PROTO_SSL |
			    RDP_NEG_PROTO_HYBRID |
			    RDP_NEG_PROTO_HYBRID_EX;
	}

	/* Starts with no protocol selected and no failure. */
	client->requested_protocols = requested;
	client->selected_protocol = 0U;
	client->failure.kind = RDP_FAIL_NONE;
	client->failure.code = 0U;

	/* Encodes and sends X.224 Connection Request. */
	rdp_buf_init(&out);
	error = rdp_x224_encode_cr(&out, requested);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Waits for the confirm from before the request leaves. */
	client->state = RDP_CLI_WAIT_X224_CC;
	error = send_raw(client, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: waiting for X.224 Connection Confirm. */
	return RDP_OK;
}

/*
 * Records the server's certificate public key and channel binding before NLA starts.
 */
int
rdp_client_set_server_key(
	struct rdp_client *client,
	const uint8_t *certificate,
	size_t len)
{
	const uint8_t *pk;
	size_t pk_len;
	uint8_t *copy;
	int error;

	/* Validates arguments and state. */
	if (client == NULL || certificate == NULL || len == 0U)
		return RDP_ERR_INVAL;

	/* The key is only of use before NLA starts. */
	if (client->state > RDP_CLI_WAIT_TLS)
		return RDP_ERR_STATE;

	/* Extracts the SubjectPublicKey BIT STRING bytes from the DER certificate. */
	pk = NULL;
	pk_len = 0U;
	error = rdp_credssp_extract_pubkey(certificate, len, &pk, &pk_len);
	if (error != RDP_OK || pk_len == 0U) {
		record_failure(client, RDP_FAIL_PROTOCOL, 0U);
		return RDP_ERR_PROTO;
	}

	/* Copies the key out of the certificate. */
	copy = (uint8_t *)malloc(pk_len);
	if (copy == NULL)
		return RDP_ERR_NOMEM;

	/* Fills the copy. */
	memcpy(copy, pk, pk_len);

	/* Replaces any earlier stored key and computes the optional RFC 5929 channel binding. */
	if (client->server_pubkey != NULL) {
		OPENSSL_cleanse(client->server_pubkey, client->server_pubkey_len);
		free(client->server_pubkey);
	}

	/* Keeps the copy. */
	client->server_pubkey = copy;
	client->server_pubkey_len = pk_len;
	client->has_channel_binding = rdp_credssp_channel_binding(certificate, len, client->channel_binding);

	/* Succeeded: server public key ready for CredSSP NLA. */
	return RDP_OK;
}

/*
 * Notifies the client state machine that the TLS handshake completed.
 */
int
rdp_client_tls_established(
	struct rdp_client *client)
{
	struct rdp_buf out;
	const uint8_t *cb_ptr;
	int error;

	/* Validates that the client is waiting for TLS completion. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* Refuses the news unless a handshake was awaited. */
	if (client->state != RDP_CLI_WAIT_TLS)
		return RDP_ERR_STATE;

	/* Starts CredSSP NLA when HYBRID or HYBRID_EX was selected. */
	if (client->selected_protocol == RDP_NEG_PROTO_HYBRID ||
	    client->selected_protocol == RDP_NEG_PROTO_HYBRID_EX) {
		if (client->server_pubkey == NULL || client->server_pubkey_len == 0U)
			return RDP_ERR_STATE;

		/* The channel binding is offered when the certificate gave one. */
		cb_ptr = NULL;
		if (client->has_channel_binding != 0)
			cb_ptr = client->channel_binding;

		/* Makes the NLA exchange over the stored credentials and key. */
		client->nla = rdp_nla_client_new(client->cfg.domain,
						 client->cfg.user_name,
						 client->cfg.password,
						 client->cfg.server_name,
						 client->server_pubkey,
						 client->server_pubkey_len,
						 cb_ptr);
		if (client->nla == NULL)
			return RDP_ERR_NOMEM;

		/* Sends its first message, waiting for the answer from before it leaves. */
		rdp_buf_init(&out);
		error = rdp_nla_client_start(client->nla, &out);
		if (error == RDP_OK) {
			client->state = RDP_CLI_NLA;
			error = send_raw(client, &out);
		}

		/* Wipes the message; a failure ends the exchange. */
		rdp_buf_wipe(&out);
		if (error != RDP_OK) {
			rdp_nla_client_free(client->nla);
			client->nla = NULL;
			return error;
		}

		/* Succeeded: CredSSP NLA NEGOTIATE transmitted over TLS. */
		return RDP_OK;
	}

	/* Pure TLS path: sends MCS Connect-Initial immediately. */
	error = send_mcs_connect_initial(client);
	if (error != RDP_OK)
		return error;

	/* Succeeded: MCS Connect-Initial transmitted over TLS. */
	return RDP_OK;
}

/*
 * Feeds incoming bytes from the transport into the client state machine.
 */
int
rdp_client_feed(
	struct rdp_client *client,
	const uint8_t *data,
	size_t len)
{
	struct rdp_packet pkt;
	struct rdp_buf out;
	struct rdp_failure fail;
	enum rdp_nla_step step;
	size_t pdu_len;
	size_t consumed;
	uint32_t authz;
	int rc;
	int error;

	/* Validates inputs. */
	if (client == NULL || (data == NULL && len > 0U))
		return RDP_ERR_INVAL;

	/* Appends incoming bytes to the stream reassembly buffer. */
	error = rdp_buf_append(&client->rx, data, len);
	if (error != RDP_OK)
		return error;

	/* Drives CredSSP TSRequest framing, HYBRID_EX early result, and TPKT packets. */
	for (;;) {
		if (client->state == RDP_CLI_NLA) {
			pdu_len = 0U;
			rc = rdp_credssp_pdu_len(client->rx.data, client->rx.len, &pdu_len);
			if (rc == 0)
				break;

			/* A broken TSRequest ends the exchange. */
			if (rc < 0) {
				record_failure(client, RDP_FAIL_PROTOCOL, 0U);
				rdp_nla_client_free(client->nla);
				client->nla = NULL;
				return RDP_ERR_PROTO;
			}

			/* Lets NLA answer the message. */
			rdp_buf_init(&out);
			memset(&fail, 0, sizeof(fail));
			step = RDP_NLA_SEND;
			error = rdp_nla_client_feed(client->nla, client->rx.data, pdu_len,
						    &out, &step, &fail);
			client->statistics.credssp_version = rdp_nla_client_server_version(client->nla);
			rdp_buf_consume(&client->rx, pdu_len);
			if (error != RDP_OK) {
				if (fail.kind != RDP_FAIL_NONE)
					record_failure(client, fail.kind, fail.code);
				else if (error != RDP_ERR_NOMEM)
					record_failure(client, RDP_FAIL_PROTOCOL, 0U);

				/* Ends the exchange after a failure. */
				rdp_nla_client_free(client->nla);
				client->nla = NULL;
				rdp_buf_wipe(&out);
				return error;
			}

			/* The last message carries the credentials. */
			if (step == RDP_NLA_DONE) {
				client->credentials_sent = 1;
				rdp_nla_client_free(client->nla);
				client->nla = NULL;
				error = send_raw(client, &out);
				rdp_buf_wipe(&out);
				if (error != RDP_OK)
					return error;

				/* HYBRID_EX waits for the authorization result before MCS. */
				if (client->selected_protocol == RDP_NEG_PROTO_HYBRID_EX) {
					client->state = RDP_CLI_NLA_RESULT;
				} else {
					error = send_mcs_connect_initial(client);
					if (error != RDP_OK)
						return error;
				}

				continue;
			}

			/* Sends the reply and waits for the next message. */
			error = send_raw(client, &out);
			rdp_buf_wipe(&out);
			if (error != RDP_OK) {
				rdp_nla_client_free(client->nla);
				client->nla = NULL;
				return error;
			}

			continue;
		}

		/* After CredSSP, HYBRID_EX reads the authorization result. */
		if (client->state == RDP_CLI_NLA_RESULT) {
			if (client->rx.len == 0U)
				break;

			/* A TSRequest here reports why the logon failed. */
			if (client->rx.data[0] == 0x30U) {
				error = handle_post_nla_ts_error(client);
				if (error == RDP_ERR_SHORT)
					break;

				/* Ends with what the TSRequest said. */
				return error;
			}

			/* The result is four bytes. */
			if (client->rx.len < 4U)
				break;

			/* Reads it, little-endian. */
			authz = (uint32_t)client->rx.data[0] |
				((uint32_t)client->rx.data[1] << 8) |
				((uint32_t)client->rx.data[2] << 16) |
				((uint32_t)client->rx.data[3] << 24);
			rdp_buf_consume(&client->rx, 4U);
			if (authz != 0U) {
				record_failure(client, RDP_FAIL_ACCESS, authz);
				return RDP_ERR_AUTH;
			}

			/* Access is granted: goes on to MCS. */
			error = send_mcs_connect_initial(client);
			if (error != RDP_OK)
				return error;

			continue;
		}

		/* For HYBRID (2), a trailing CredSSP TSRequest errorCode (0x30) may precede MCS. */
		if (client->state == RDP_CLI_WAIT_MCS_CONNECT_RSP &&
		    client->selected_protocol == RDP_NEG_PROTO_HYBRID &&
		    client->rx.len > 0U &&
		    client->rx.data[0] == 0x30U) {
			error = handle_post_nla_ts_error(client);
			if (error == RDP_ERR_SHORT)
				break;

			/* Ends with what the TSRequest said. */
			return error;
		}

		/* Takes the next whole packet from the server. */
		consumed = 0U;
		error = rdp_stream_next_from_server(&client->rx, &pkt, &consumed);
		if (error == RDP_ERR_SHORT)
			break;

		/* The framing is broken. */
		if (error != RDP_OK) {
			record_failure(client, RDP_FAIL_PROTOCOL, 0U);
			return error;
		}

		/* The first packet must be the Connection Confirm, with nothing after it. */
		if (client->state == RDP_CLI_WAIT_X224_CC) {
			if (pkt.is_fastpath != 0 || consumed != client->rx.len) {
				record_failure(client, RDP_FAIL_PROTOCOL, 0U);
				rdp_buf_clear(&client->rx);
				return RDP_ERR_PROTO;
			}

			/* Handles the confirm; what follows arrives after TLS. */
			error = handle_x224_cc(client, pkt.payload, pkt.payload_len, consumed);
			if (error != RDP_OK)
				return error;

			break;
		}

		/* Fast-path output is not used. */
		if (pkt.is_fastpath != 0) {
			rdp_buf_consume(&client->rx, consumed);
			continue;
		}

		/* Handles a slow-path packet and erases it from the stream. */
		error = handle_tpkt_packet(client, pkt.payload, pkt.payload_len);
		rdp_buf_consume(&client->rx, consumed);
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: all available complete packets processed. */
	return RDP_OK;
}

/*
 * Returns nonzero when the client is waiting for TLS handshake completion.
 */
int
rdp_client_needs_tls(
	const struct rdp_client *client)
{
	if (client == NULL)
		return 0;

	/* The handshake is awaited. */
	if (client->state == RDP_CLI_WAIT_TLS)
		return 1;

	/* It is not. */
	return 0;
}

/*
 * Returns nonzero while the session is up, a reactivation included.
 */
int
rdp_client_is_connected(
	const struct rdp_client *client)
{
	if (client == NULL || client->activated == 0 ||
	    client->state == RDP_CLI_DISCONNECTED)
		return 0;
	return 1;
}

/*
 * Returns nonzero when the session takes input: up and not between a
 * deactivation and the end of the reactivation.
 */
int
rdp_client_is_ready(
	const struct rdp_client *client)
{
	if (client == NULL || client->state != RDP_CLI_CONNECTED)
		return 0;

	/* The session takes input. */
	return 1;
}

/*
 * Returns nonzero when the server turned the connection request down.
 *
 * *code takes the failure code of the server's negotiation answer, or 0 when
 * it answered without one or chose a protocol other than TLS.
 */
int
rdp_client_refusal(
	const struct rdp_client *client,
	uint32_t *code)
{
	/* Nothing was refused unless the answer said so. */
	if (client == NULL || client->refused == 0)
		return 0;

	/* Gives the code when asked. */
	if (code != NULL)
		*code = client->refusal_code;

	/* Succeeded: the server refused. */
	return 1;
}

/*
 * Returns the protocol chosen by the server in X.224 Connection Confirm.
 */
uint32_t
rdp_client_selected_protocol(
	const struct rdp_client *client)
{
	if (client == NULL)
		return 0U;

	/* Succeeded: selected protocol value. */
	return client->selected_protocol;
}

/*
 * Returns 1 once the server has agreed to the graphics that on_gfx_frame needs.
 *
 * It is 0 without a graphics channel of that kind, after the channel closes,
 * and before the server's confirmation.
 */
int
rdp_client_has_graphics(
	const struct rdp_client *client)
{
	uint32_t version;

	/* A missing client has no graphics. */
	if (client == NULL)
		return 0;

	/* Reads the version the server confirmed, 0 without a pipeline. */
	version = rdp_gfx_confirmed_version(client->gfx);
	if (version == 0U)
		return 0;

	/* Succeeded: the pipeline is agreed. */
	return 1;
}

/*
 * Fills in the numbers of the connection so far: the channels, the sign-in,
 * and the graphics of every channel that was open, the current one included.
 *
 * Without a client they are all 0.  A client without on_gfx_frame has no
 * graphics numbers.
 */
void
rdp_client_statistics(
	const struct rdp_client *client,
	struct rdp_client_statistics *statistics)
{
	/* Nowhere to write means nothing to do. */
	if (statistics == NULL)
		return;

	/* Starts from zeros. */
	memset(statistics, 0, sizeof(*statistics));
	if (client == NULL)
		return;

	/* The kept totals, then what the open pipeline has counted. */
	*statistics = client->statistics;
	rdp_gfx_statistics(client->gfx, statistics);
}

/*
 * Gives, while on_gfx_frame runs, the bounding rectangle of the pixels of the
 * output that changed, its right and bottom edges outside it.
 *
 * Returns 1 with the rectangle, or 0 when nothing changed and outside the
 * callback.
 */
int
rdp_client_frame_damage(
	const struct rdp_client *client,
	uint32_t *left,
	uint32_t *top,
	uint32_t *right,
	uint32_t *bottom)
{
	const struct rdp_gfx_rect *damage;

	/* The places the rectangle goes to. */
	if (client == NULL || left == NULL || top == NULL || right == NULL || bottom == NULL)
		return 0;

	/* Only during the callback is there a rectangle to give. */
	damage = client->frame_damage;
	if (damage == NULL)
		return 0;

	/* A frame that changed nothing has an empty one. */
	if (damage->left >= damage->right)
		return 0;

	/* An empty height is nothing either. */
	if (damage->top >= damage->bottom)
		return 0;

	/* Succeeded: the rectangle is given. */
	*left = damage->left;
	*top = damage->top;
	*right = damage->right;
	*bottom = damage->bottom;
	return 1;
}

/*
 * Writes the first failure recorded by the client into *failure.
 */
void
rdp_client_failure(
	const struct rdp_client *client,
	struct rdp_failure *failure)
{
	if (failure == NULL)
		return;

	/* Without a client there is no failure. */
	if (client == NULL) {
		failure->kind = RDP_FAIL_NONE;
		failure->code = 0U;
		return;
	}

	/* Gives the first failure recorded. */
	*failure = client->failure;
}

/*
 * Returns nonzero once the user's name and password were handed to
 * send_bytes.
 */
int
rdp_client_credentials_sent(
	const struct rdp_client *client)
{
	if (client == NULL)
		return 0;

	/* Succeeded. */
	return client->credentials_sent;
}

/*
 * Sends an MCS DisconnectProviderUltimatum and transitions to disconnected.
 */
int
rdp_client_disconnect(
	struct rdp_client *client)
{
	struct rdp_buf mcs;
	int error;
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* A session that ended stays ended. */
	if (client->state == RDP_CLI_DISCONNECTED)
		return RDP_OK;

	/* Releases any active NLA state immediately upon disconnect. */
	rdp_nla_client_free(client->nla);
	client->nla = NULL;

	/* Sends MCS Disconnect if TLS/MCS has started. */
	if (client->state >= RDP_CLI_WAIT_MCS_CONNECT_RSP) {
		rdp_buf_init(&mcs);
		error = rdp_mcs_encode_disconnect(&mcs, 3U);
		if (error == RDP_OK)
			send_mcs_dt(client, &mcs);

		/* Frees the request. */
		rdp_buf_free(&mcs);
	}

	/* Ends the session and tells the caller. */
	client->state = RDP_CLI_DISCONNECTED;
	if (client->cb.on_disconnect != NULL)
		client->cb.on_disconnect(client->user, 0U);

	/* Succeeded: client disconnected. */
	return RDP_OK;
}

/*
 * Sends a Fast-Path keyboard scancode event to the server.
 */
int
rdp_client_send_key(
	struct rdp_client *client,
	uint16_t scancode,
	uint16_t flags)
{
	struct rdp_buf out;
	int error;
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* Input is taken only by a session that is up. */
	if (client->state != RDP_CLI_CONNECTED)
		return RDP_ERR_STATE;

	/* Encodes the event. */
	rdp_buf_init(&out);
	error = rdp_input_encode_key(&out, scancode, flags);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it. */
	error = send_raw(client, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: keyboard event sent. */
	return RDP_OK;
}

/*
 * Sends a Fast-Path Unicode keyboard event to the server.
 */
int
rdp_client_send_unicode(
	struct rdp_client *client,
	uint16_t codepoint,
	uint16_t flags)
{
	struct rdp_buf out;
	int error;
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* Input is taken only by a session that is up. */
	if (client->state != RDP_CLI_CONNECTED)
		return RDP_ERR_STATE;

	/* Encodes the event. */
	rdp_buf_init(&out);
	error = rdp_input_encode_unicode(&out, codepoint, flags);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it. */
	error = send_raw(client, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: Unicode event sent. */
	return RDP_OK;
}

/*
 * Sends a Fast-Path mouse pointer event to the server.
 */
int
rdp_client_send_mouse(
	struct rdp_client *client,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	struct rdp_buf out;
	int error;
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* Input is taken only by a session that is up. */
	if (client->state != RDP_CLI_CONNECTED)
		return RDP_ERR_STATE;

	/* Encodes the event. */
	rdp_buf_init(&out);
	error = rdp_input_encode_mouse(&out, flags, x, y);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it. */
	error = send_raw(client, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: mouse event sent. */
	return RDP_OK;
}

/*
 * Sends a Fast-Path keyboard toggle synchronization event.
 */
int
rdp_client_send_sync(
	struct rdp_client *client,
	uint32_t toggle_flags)
{
	struct rdp_buf out;
	int error;
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* Input is taken only by a session that is up. */
	if (client->state != RDP_CLI_CONNECTED)
		return RDP_ERR_STATE;

	/* Encodes the event. */
	rdp_buf_init(&out);
	error = rdp_input_encode_sync(&out, toggle_flags);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it. */
	error = send_raw(client, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: sync event sent. */
	return RDP_OK;
}

/*
 * Sends an RDPGFX_FRAME_ACKNOWLEDGE_PDU for a decoded frame.
 */
int
rdp_client_send_frame_ack(
	struct rdp_client *client,
	uint32_t frame_id,
	uint32_t queue_depth)
{
	struct rdp_buf gfx;
	int connected;
	int error;

	/* Refuses a missing client. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* A frame can be acknowledged only on an open graphics channel. */
	connected = rdp_client_is_connected(client);
	if (connected == 0 || client->has_gfx_dynvc == 0)
		return RDP_ERR_STATE;

	/* Counts the frame and encodes its acknowledgement. */
	client->total_decoded++;
	rdp_buf_init(&gfx);
	error = rdp_gfx_encode_frame_ack(&gfx, queue_depth, frame_id,
					 client->total_decoded);
	if (error != RDP_OK) {
		rdp_buf_free(&gfx);
		return error;
	}

	/* Sends it on the graphics channel. */
	error = send_dynvc_msg(client, client->gfx_dynvc_id, &gfx);
	rdp_buf_free(&gfx);
	if (error != RDP_OK)
		return error;

	/* Succeeded: frame acknowledgement sent. */
	return RDP_OK;
}

/*
 * Asks the server to resize the desktop over Display Control.
 *
 * The width is made even and each side at least 200 pixels, as the protocol
 * asks.  A size is remembered until the server has sent the Display Control
 * capabilities, and only the last one is then sent; a server that sends none
 * is never asked.  The size last sent is not sent again.
 */
int
rdp_client_request_resize(
	struct rdp_client *client,
	uint32_t width,
	uint32_t height)
{
	int valid;
	int connected;
	int error;

	/* Refuses a missing client and a size the protocol does not carry. */
	valid = rdp_dimensions_valid(width, height);
	if (client == NULL || valid == 0)
		return RDP_ERR_INVAL;

	/* Only a session that is up can be resized. */
	connected = rdp_client_is_connected(client);
	if (connected == 0)
		return RDP_ERR_STATE;

	/* Rounds the size to one a monitor layout may name. */
	width &= ~(uint32_t)1U;
	if (width < RDP_DISP_MIN_SIDE)
		width = RDP_DISP_MIN_SIDE;

	/* The height has the same floor. */
	if (height < RDP_DISP_MIN_SIDE)
		height = RDP_DISP_MIN_SIDE;

	/* The size last sent stands: an earlier one still waiting is dropped. */
	if (width == client->sent_w && height == client->sent_h) {
		client->resize_pending = 0;
		return RDP_OK;
	}

	/* Remembers the size and sends it if the server allows it now. */
	client->resize_w = width;
	client->resize_h = height;
	client->resize_pending = 1;
	error = send_pending_resize(client);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the size is sent, or waits for the server. */
	return RDP_OK;
}

/*
 * Records whether the caller holds text for the clipboard and offers it.
 */
int
rdp_client_clip_offer(
	struct rdp_client *client,
	int has_text)
{
	int error;

	/* Refuses a missing client; a session that ended has no one to tell. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (client->state == RDP_CLI_DISCONNECTED)
		return RDP_OK;

	/* Records the offer and lists it once the clipboard is ready. */
	error = rdp_clip_offer(&client->clip, has_text);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the offer is recorded. */
	return RDP_OK;
}

/*
 * Asks the server for its clipboard text, answered through on_clip_text.
 */
int
rdp_client_clip_request(
	struct rdp_client *client)
{
	int error;

	/* Refuses a missing client; a session that ended has no one to ask. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (client->state == RDP_CLI_DISCONNECTED)
		return RDP_OK;

	/* Asks for the server's text. */
	error = rdp_clip_request(&client->clip);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the request is out or nothing can be asked. */
	return RDP_OK;
}

/*
 * Answers the server's request for the clipboard text.
 */
int
rdp_client_clip_send(
	struct rdp_client *client,
	const char *text,
	size_t len)
{
	int error;

	/* Refuses a missing client; a session that ended has no one to answer. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (client->state == RDP_CLI_DISCONNECTED)
		return RDP_OK;

	/* Answers the requests that wait. */
	error = rdp_clip_send(&client->clip, text, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: every waiting request has its answer. */
	return RDP_OK;
}

/*
 * Tells the server a block of on_audio_data was played.
 */
int
rdp_client_audio_confirm(
	struct rdp_client *client,
	uint16_t stamp,
	uint8_t block)
{
	int error;

	/* Refuses a missing client; without a sound channel there is no one to tell. */
	if (client == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (client->state == RDP_CLI_DISCONNECTED || client->has_snd_dynvc == 0)
		return RDP_OK;

	/* Sends the confirmation of the block. */
	error = rdp_snd_confirm(&client->snd, stamp, block);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the server is told. */
	return RDP_OK;
}

/* Sends the remembered size when the session and Display Control allow it. */
static int
send_pending_resize(
	struct rdp_client *c)
{
	struct rdp_buf disp;
	int error;

	/* Nothing to send, or not yet allowed. */
	if (c->resize_pending == 0 || c->state != RDP_CLI_CONNECTED ||
	    c->has_disp_dynvc == 0 || c->disp_caps == 0)
		return RDP_OK;

	/* Encodes the monitor layout and sends it. */
	rdp_buf_init(&disp);
	error = rdp_disp_encode_monitor_layout(&disp, c->resize_w, c->resize_h);
	if (error == RDP_OK)
		error = send_dynvc_msg(c, c->disp_dynvc_id, &disp);

	/* Frees the layout. */
	rdp_buf_free(&disp);
	if (error != RDP_OK)
		return error;

	/* Remembers what was sent. */
	c->sent_w = c->resize_w;
	c->sent_h = c->resize_h;
	c->resize_pending = 0;

	/* Succeeded: the layout is on its way. */
	return RDP_OK;
}

/* Sends raw bytes through the caller's transport callback. */
static int
send_raw(
	struct rdp_client *c,
	const struct rdp_buf *buf)
{
	int rc;
	rc = c->cb.send_bytes(c->user, buf->data, buf->len);
	if (rc < 0)
		return RDP_ERR_IO;

	/* Succeeded: the transport took the bytes. */
	return RDP_OK;
}

/* Wraps an MCS PDU in X.224 DT + TPKT and sends it. */
static int
send_mcs_dt(
	struct rdp_client *c,
	const struct rdp_buf *mcs)
{
	struct rdp_buf out;
	int error;

	/* Wraps the PDU. */
	rdp_buf_init(&out);
	error = rdp_x224_encode_dt(&out, mcs->data, mcs->len);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it and frees the wrapping. */
	error = send_raw(c, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the PDU is out. */
	return RDP_OK;
}

/* Encodes and transmits MCS Connect-Initial with the server's selected protocol. */
static int
send_mcs_connect_initial(
	struct rdp_client *c)
{
	struct rdp_buf mcs;
	uint32_t channels;
	int error;

	/* drdynvc always; the clipboard only for a caller that asked for it. */
	channels = RDP_VC_DRDYNVC;
	if ((c->cfg.channels & RDP_CHANNEL_CLIPBOARD) != 0U)
		channels |= RDP_VC_CLIPRDR;

	/* Encodes the request. */
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_connect_initial(&mcs, c->cfg.width, c->cfg.height,
					       channels, c->selected_protocol,
					       c->cfg.keyboard_layout);
	if (error != RDP_OK) {
		rdp_buf_free(&mcs);
		return error;
	}

	/* Waits for the response from before the request leaves. */
	c->state = RDP_CLI_WAIT_MCS_CONNECT_RSP;
	error = send_mcs_dt(c, &mcs);
	rdp_buf_free(&mcs);
	if (error != RDP_OK)
		return error;

	/* Succeeded: MCS Connect-Initial sent. */
	return RDP_OK;
}

/* Decodes a trailing CredSSP TSRequest errorCode PDU after authInfo has been sent. */
static int
handle_post_nla_ts_error(
	struct rdp_client *c)
{
	struct rdp_ts_request ts;
	size_t pdu_len;
	int rc;
	int error;

	/* Waits for a whole TSRequest. */
	pdu_len = 0U;
	rc = rdp_credssp_pdu_len(c->rx.data, c->rx.len, &pdu_len);
	if (rc == 0)
		return RDP_ERR_SHORT;

	/* A broken one ends the connection. */
	if (rc < 0) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		return RDP_ERR_PROTO;
	}

	/* Takes its error code. */
	error = rdp_ts_request_decode(c->rx.data, pdu_len, &ts);
	rdp_buf_consume(&c->rx, pdu_len);
	if (error == RDP_OK && ts.has_error_code != 0) {
		record_failure(c, RDP_FAIL_SIGN_IN, ts.error_code);
		return RDP_ERR_AUTH;
	}

	/* Anything else here breaks the protocol. */
	record_failure(c, RDP_FAIL_PROTOCOL, 0U);
	return RDP_ERR_PROTO;
}

/* Records the first failure encountered on this client connection. */
static void
record_failure(
	struct rdp_client *c,
	enum rdp_failure_kind kind,
	uint32_t code)
{
	if (c->failure.kind == RDP_FAIL_NONE) {
		c->failure.kind = kind;
		c->failure.code = code;
	}
}

/* Wraps a security or Share PDU in MCS SendDataRequest on io_channel. */
static int
send_io_data(
	struct rdp_client *c,
	const struct rdp_buf *sec_pdu)
{
	struct rdp_buf mcs;
	int error;

	/* Wraps the PDU. */
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_send_data_req(&mcs, c->user_id, c->io_channel,
					     sec_pdu->data, sec_pdu->len);
	if (error != RDP_OK) {
		rdp_buf_free(&mcs);
		return error;
	}

	/* Sends it and frees the wrapping. */
	error = send_mcs_dt(c, &mcs);
	rdp_buf_free(&mcs);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the PDU is out. */
	return RDP_OK;
}

/*
 * Sends the Client Info PDU, which carries the user's name and password.
 *
 * Every buffer the password passes through is sized at once and erased, and
 * the client's own copy is erased once the packet is out.
 */
static int
send_info_packet(
	struct rdp_client *c)
{
	struct rdp_buf info;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* Starts the three buffers empty. */
	rdp_buf_init(&info);
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);

	/* Takes all three buffers in full, so none grows with the password in it. */
	error = rdp_buf_reserve(&info, RDP_INFO_ROOM);
	if (error == RDP_OK)
		error = rdp_buf_reserve(&mcs, RDP_INFO_ROOM);

	/* The last of the three. */
	if (error == RDP_OK)
		error = rdp_buf_reserve(&tpkt, RDP_INFO_ROOM);

	/* Wraps the info packet in MCS and X.224 and hands it to the transport. */
	if (error == RDP_OK)
		error = rdp_sec_encode_info_pkt(&info, &c->cfg);

	/* The MCS layer. */
	if (error == RDP_OK)
		error = rdp_mcs_encode_send_data_req(&mcs, c->user_id, c->io_channel, info.data, info.len);

	/* The X.224 layer. */
	if (error == RDP_OK)
		error = rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len);

	/* Sends the packet, waiting for the license from before it leaves. */
	if (error == RDP_OK) {
		c->state = RDP_CLI_WAIT_LICENSE;
		c->credentials_sent = 1;
		error = send_raw(c, &tpkt);
		OPENSSL_cleanse(c->pass_buf, sizeof(c->pass_buf));
	}

	/* Erases every buffer the password passed through. */
	rdp_buf_wipe(&info);
	rdp_buf_wipe(&mcs);
	rdp_buf_wipe(&tpkt);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the logon is out. */
	return RDP_OK;
}

/*
 * Ends the session for a Set Error Info PDU that reports an error.
 */
static int
handle_error_info(
	struct rdp_client *c,
	const uint8_t *body,
	size_t body_len)
{
	struct rdp_reader r;
	uint32_t err_info;
	int error;

	/* The body is the 32-bit error number. */
	if (body_len < 4U)
		return RDP_ERR_PROTO;

	/* Reads it. */
	err_info = 0U;
	rdp_reader_init(&r, body, body_len);
	error = rdp_read_u32_le(&r, &err_info);
	if (error != RDP_OK)
		return error;

	/* Zero reports no error: the session goes on. */
	if (err_info == 0U)
		return RDP_OK;

	/* Ends the session and tells the caller why. */
	c->state = RDP_CLI_DISCONNECTED;
	if (c->cb.on_disconnect != NULL)
		c->cb.on_disconnect(c->user, err_info);

	/* Succeeded. */
	return RDP_OK;
}

/* Chunk callback sending one static virtual channel fragment on drdynvc. */
static int
send_dynvc_chunk_cb(
	void *ctx,
	const uint8_t *chunk,
	size_t len)
{
	struct rdp_client *c;
	int error;

	/* Sends it on drdynvc. */
	c = (struct rdp_client *)ctx;
	error = send_channel_chunk(c, c->drdynvc_channel, chunk, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the fragment is out. */
	return RDP_OK;
}

/* Sends one static virtual channel fragment on the given channel. */
static int
send_channel_chunk(
	struct rdp_client *c,
	uint16_t channel,
	const uint8_t *chunk,
	size_t len)
{
	struct rdp_buf mcs;
	int error;

	/* Wraps the fragment in a send data request and sends it. */
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_send_data_req(&mcs, c->user_id, channel, chunk, len);
	if (error == RDP_OK)
		error = send_mcs_dt(c, &mcs);

	/* Frees the request. */
	rdp_buf_free(&mcs);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the fragment is out. */
	return RDP_OK;
}

/* Asks to join a channel and waits in next for the confirm. */
static int
send_channel_join(
	struct rdp_client *c,
	uint16_t channel,
	enum rdp_client_state next)
{
	struct rdp_buf out;
	int error;

	/* Sends the request, waiting in next from before it leaves. */
	rdp_buf_init(&out);
	error = rdp_mcs_encode_channel_join_req(&out, c->user_id, channel);
	if (error == RDP_OK) {
		c->state = next;
		error = send_mcs_dt(c, &out);
	}

	/* Frees the request and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the join is asked. */
	return RDP_OK;
}

/*
 * Goes on once the clipboard's channel is settled: joins drdynvc, or sends the
 * logon when the server gave no such channel.  The server of this library
 * stops answering joins once drdynvc is in, so drdynvc is joined last.
 */
static int
join_after_clipboard(
	struct rdp_client *c)
{
	int error;

	/* Joins drdynvc when the server gave it a channel, else logs on. */
	if (c->has_drdynvc != 0 && c->drdynvc_channel != 0U) {
		error = send_channel_join(c, c->drdynvc_channel, RDP_CLI_WAIT_JOIN_DYNVC);
	} else {
		error = send_info_packet(c);
	}

	/* Reports a failure of either. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: the next step is asked. */
	return RDP_OK;
}

/*
 * Takes a fragment of the clipboard's channel.  A broken fragment only loses
 * its message: the clipboard never ends the connection.
 */
static int
handle_clip_data(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	const uint8_t *msg;
	size_t msg_len;
	int error;

	/* Gathers the message. */
	msg = NULL;
	msg_len = 0U;
	error = rdp_vc_reasm_feed(&c->clip_reasm, data, len, &msg, &msg_len);
	if (error != RDP_OK) {
		rdp_buf_wipe(&c->clip_reasm.buf);
		rdp_vc_reasm_reset(&c->clip_reasm);
		return RDP_OK;
	}

	/* Waits for the rest of a message. */
	if (msg == NULL)
		return RDP_OK;

	/* Takes it and erases it, as it may hold a password. */
	error = rdp_clip_feed(&c->clip, msg, msg_len, c->clip_reasm.cut);
	rdp_buf_wipe(&c->clip_reasm.buf);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is taken. */
	return RDP_OK;
}

/* Chunk callback sending one fragment on the clipboard's channel. */
static int
send_clip_chunk_cb(
	void *ctx,
	const uint8_t *chunk,
	size_t len)
{
	struct rdp_client *c;
	int error;

	/* Sends it on the clipboard's channel. */
	c = (struct rdp_client *)ctx;
	error = send_channel_chunk(c, c->clip_channel, chunk, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the fragment is out. */
	return RDP_OK;
}

/* Sends a clipboard message; every chunk asks for the protocol to be shown. */
static int
clip_send(
	void *ctx,
	const uint8_t *msg,
	size_t len)
{
	int error;

	/* Chunks the message on the channel. */
	error = rdp_vc_send_flagged(send_clip_chunk_cb, ctx, msg, len, RDP_CHANNEL_FLAG_SHOW_PROTOCOL);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/* Tells the caller that the clipboard is in use. */
static void
clip_ready(
	void *ctx)
{
	struct rdp_client *c;

	/* A caller that did not ask for the news is not told. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_clip_ready != NULL)
		c->cb.on_clip_ready(c->user);
}

/* Tells the caller whether the other side holds text. */
static void
clip_offer(
	void *ctx,
	int has_text)
{
	struct rdp_client *c;

	/* A caller that did not ask for the news is not told. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_clip_offer != NULL)
		c->cb.on_clip_offer(c->user, has_text);
}

/* Hands the caller the text it asked for. */
static void
clip_text(
	void *ctx,
	const char *text,
	size_t len)
{
	struct rdp_client *c;

	/* A caller that takes no text ignores it. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_clip_text != NULL)
		c->cb.on_clip_text(c->user, text, len);
}

/* Asks the caller for its text; a caller that cannot give one refuses it. */
static void
clip_request(
	void *ctx)
{
	struct rdp_client *c;
	int error;

	/* The caller answers with rdp_client_clip_send. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_clip_request != NULL) {
		c->cb.on_clip_request(c->user);
		return;
	}

	/* Without the callback no answer would ever come; a transport that failed fails its next send too. */
	error = rdp_clip_send(&c->clip, NULL, 0U);
	UNUSED_PARAMETER(error);
}

/*
 * Takes a piece of the sound channel.  A broken message only loses itself:
 * the sound never ends the connection.
 */
static int
handle_snd_data(
	struct rdp_client *c,
	const struct rdp_dynvc_msg *msg)
{
	const uint8_t *data;
	size_t len;
	int error;

	/* Gathers the message; one too long to keep is dropped. */
	data = NULL;
	len = 0U;
	error = rdp_dynvc_stream_feed(&c->snd_stream, msg, &data, &len);
	if (error != RDP_OK) {
		rdp_dynvc_stream_reset(&c->snd_stream);
		return RDP_OK;
	}

	/* Waits for the rest of a message. */
	if (data == NULL)
		return RDP_OK;

	/* Takes the whole message. */
	error = rdp_snd_feed(&c->snd, data, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is taken. */
	return RDP_OK;
}

/* Sends a message of the sound on its dynamic channel. */
static int
snd_send(
	void *ctx,
	const uint8_t *msg,
	size_t len)
{
	struct rdp_client *c;
	struct rdp_buf dyn;
	int error;

	/* Wraps the message for the channel and sends it in chunks. */
	c = (struct rdp_client *)ctx;
	rdp_buf_init(&dyn);
	error = rdp_dynvc_encode_data(&dyn, c->snd_dynvc_id, msg, len);
	if (error == RDP_OK)
		error = rdp_vc_send_chunked(send_dynvc_chunk_cb, c, dyn.data, dyn.len);

	/* Frees the wrapping. */
	rdp_buf_free(&dyn);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/* Tells the caller the format of the sound that starts. */
static void
snd_format(
	void *ctx,
	uint32_t rate,
	uint32_t channels)
{
	struct rdp_client *c;

	/* A caller that did not ask for the news is not told. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_audio_format != NULL)
		c->cb.on_audio_format(c->user, rate, channels);
}

/* Hands the caller a block of PCM. */
static void
snd_data(
	void *ctx,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block)
{
	struct rdp_client *c;
	int error;

	/* The caller confirms the block with rdp_client_audio_confirm. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_audio_data != NULL) {
		c->cb.on_audio_data(c->user, pcm, len, stamp, block);
		return;
	}

	/* Without the callback no one would confirm; a transport that failed fails its next send too. */
	error = rdp_snd_confirm(&c->snd, stamp, block);
	UNUSED_PARAMETER(error);
}

/* Tells the caller the sound is over. */
static void
snd_close(
	void *ctx)
{
	struct rdp_client *c;

	/* A caller that did not ask for the news is not told. */
	c = (struct rdp_client *)ctx;
	if (c->cb.on_audio_close != NULL)
		c->cb.on_audio_close(c->user);
}

/* Wraps payload in DYNVC_DATA and sends it chunked over drdynvc. */
static int
send_dynvc_msg(
	struct rdp_client *c,
	uint32_t chan_id,
	const struct rdp_buf *payload)
{
	struct rdp_buf dyn;
	int error;

	/* Wraps the payload for the dynamic channel. */
	rdp_buf_init(&dyn);
	error = rdp_dynvc_encode_data(&dyn, chan_id, payload->data,
				      payload->len);
	if (error != RDP_OK) {
		rdp_buf_free(&dyn);
		return error;
	}

	/* Sends it in chunks and frees the wrapping. */
	error = rdp_vc_send_chunked(send_dynvc_chunk_cb, c, dyn.data, dyn.len);
	rdp_buf_free(&dyn);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/* Copies an optional NUL-terminated string into a fixed buffer. */
static int
copy_str(
	char *dst,
	size_t dst_sz,
	const char *src)
{
	size_t n;
	if (src == NULL) {
		dst[0] = '\0';
		return RDP_OK;
	}

	/* Cuts a string that does not fit. */
	n = strlen(src);
	if (n >= dst_sz)
		n = dst_sz - 1U;

	/* Copies and terminates it. */
	memcpy(dst, src, n);
	dst[n] = '\0';
	return RDP_OK;
}

/* Decodes X.224 Connection Confirm, consumes rx before on_tls_required, and validates protocol selection. */
static int
handle_x224_cc(
	struct rdp_client *c,
	const uint8_t *tpdu,
	size_t len,
	size_t consumed)
{
	struct rdp_x224_neg neg;
	const uint8_t *dt_pay;
	size_t dt_len;
	uint32_t sel;
	int error;

	/* Reads the confirm and consumes it. */
	error = rdp_x224_decode(tpdu, len, &neg, &dt_pay, &dt_len);
	rdp_buf_consume(&c->rx, consumed);
	if (error != RDP_OK) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		return error;
	}

	/* It must be a Connection Confirm. */
	if (neg.tpdu_code != 0xD0U) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		return RDP_ERR_UNSUPPORTED;
	}

	/* The server answered with a negotiation failure. */
	if (neg.neg_type == 0x03U) {
		c->refused = 1;
		c->refusal_code = neg.protocols;
		record_failure(c, RDP_FAIL_NEGOTIATION, neg.protocols);
		return RDP_ERR_UNSUPPORTED;
	}

	/* An answer without a negotiation response means a protocol this client does not speak. */
	if (neg.neg_type != 0x02U) {
		c->refused = 1;
		c->refusal_code = 0U;
		record_failure(c, RDP_FAIL_NEGOTIATION, 0U);
		return RDP_ERR_UNSUPPORTED;
	}

	/* Requires exactly one of SSL, HYBRID, or HYBRID_EX that was offered. */
	sel = neg.protocols;
	if (sel != RDP_NEG_PROTO_SSL &&
	    sel != RDP_NEG_PROTO_HYBRID &&
	    sel != RDP_NEG_PROTO_HYBRID_EX) {
		c->refused = 1;
		c->refusal_code = 0U;
		record_failure(c, RDP_FAIL_NEGOTIATION, 0U);
		return RDP_ERR_UNSUPPORTED;
	}

	/* The server may not choose what was not offered. */
	if ((sel & c->requested_protocols) != sel) {
		c->refused = 1;
		c->refusal_code = 0U;
		record_failure(c, RDP_FAIL_NEGOTIATION, 0U);
		return RDP_ERR_UNSUPPORTED;
	}

	/* A caller that insists on NLA refuses plain TLS. */
	if (c->cfg.security == RDP_SECURITY_NLA && sel == RDP_NEG_PROTO_SSL) {
		c->refused = 1;
		c->refusal_code = 5U;
		record_failure(c, RDP_FAIL_NEGOTIATION, 5U);
		return RDP_ERR_UNSUPPORTED;
	}

	/* Advances to TLS wait before notifying the caller so TLS may complete synchronously. */
	c->selected_protocol = sel;
	c->state = RDP_CLI_WAIT_TLS;
	if (c->cb.on_tls_required != NULL)
		c->cb.on_tls_required(c->user);

	/* Succeeded: X.224 protocol negotiated. */
	return RDP_OK;
}

/* Dispatches a decoded TPKT payload to X.224 or MCS handlers. */
static int
handle_tpkt_packet(
	struct rdp_client *c,
	const uint8_t *tpdu,
	size_t len)
{
	struct rdp_x224_neg neg;
	const uint8_t *dt_pay;
	size_t dt_len;
	int error;

	/* A session that ended takes nothing more. */
	if (c->state == RDP_CLI_DISCONNECTED)
		return RDP_ERR_STATE;

	/* Reads the X.224 header. */
	error = rdp_x224_decode(tpdu, len, &neg, &dt_pay, &dt_len);
	if (error != RDP_OK) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		return error;
	}

	/* Every packet here is an X.224 data TPDU. */
	if (neg.tpdu_code != 0xF0U) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		return RDP_ERR_PROTO;
	}

	/* Handles the MCS PDU it carries. */
	error = handle_mcs_pdu(c, dt_pay, dt_len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the packet is handled. */
	return RDP_OK;
}

/* Processes an incoming MCS PDU on the client. */
static int
handle_mcs_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	struct rdp_mcs_connect_info ci;
	struct rdp_mcs_pdu pdu;
	struct rdp_buf out;
	const uint8_t *vc_msg;
	size_t vc_len;
	int error;

	/* Takes the Connect-Response: the channels the server gave. */
	if (c->state == RDP_CLI_WAIT_MCS_CONNECT_RSP) {
		error = rdp_mcs_decode_connect_response(data, len, &ci);
		if (error != RDP_OK) {
			record_failure(c, RDP_FAIL_PROTOCOL, 0U);
			return error;
		}

		/* The server must echo the protocols asked for, or the negotiation was altered. */
		if (ci.has_client_requested_protocols != 0 &&
		    ci.client_requested_protocols != c->requested_protocols) {
			record_failure(c, RDP_FAIL_SERVER_KEY, 1U);
			return RDP_ERR_AUTH;
		}

		/* Records the I/O and drdynvc channels. */
		c->io_channel = ci.io_channel != 0U ? ci.io_channel : RDP_MCS_IO_CHANNEL;
		c->drdynvc_channel = ci.drdynvc_channel;
		c->has_drdynvc = ci.has_drdynvc;

		/* The clipboard was named second: without an ID of its own there is none. */
		c->clip_channel = 0U;
		if ((c->cfg.channels & RDP_CHANNEL_CLIPBOARD) != 0U && ci.static_count >= 2U) {
			if (ci.static_ids[1] != c->io_channel && ci.static_ids[1] != c->drdynvc_channel)
				c->clip_channel = ci.static_ids[1];
		}

		/* Sends Erect Domain. */
		rdp_buf_init(&out);
		error = rdp_mcs_encode_erect_domain(&out);
		if (error == RDP_OK)
			error = send_mcs_dt(c, &out);

		/* Encodes Attach User. */
		rdp_buf_clear(&out);
		if (error == RDP_OK)
			error = rdp_mcs_encode_attach_user_req(&out);

		/* Sends it, waiting for the confirm from before it leaves. */
		if (error == RDP_OK) {
			c->state = RDP_CLI_WAIT_ATTACH_CONFIRM;
			error = send_mcs_dt(c, &out);
		}

		/* Frees the request and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: waiting for the Attach User Confirm. */
		return RDP_OK;
	}

	/* Every later PDU is a domain PDU. */
	error = rdp_mcs_decode_pdu(data, len, &pdu);
	if (error != RDP_OK)
		return error;

	/* A Disconnect Provider Ultimatum ends the session. */
	if (pdu.choice == 8U) {
		c->state = RDP_CLI_DISCONNECTED;
		if (c->cb.on_disconnect != NULL)
			c->cb.on_disconnect(c->user, 0U);

		/* Succeeded: the server left. */
		return RDP_OK;
	}

	/* Attach User Confirm: joins the I/O channel first. */
	if (c->state == RDP_CLI_WAIT_ATTACH_CONFIRM && pdu.choice == 11U) {
		c->user_id = pdu.user_id;
		rdp_buf_init(&out);
		error = rdp_mcs_encode_channel_join_req(&out, c->user_id,
							c->io_channel);
		if (error == RDP_OK) {
			c->state = RDP_CLI_WAIT_JOIN_IO;
			error = send_mcs_dt(c, &out);
		}

		/* Frees the request and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: waiting for the I/O channel's confirm. */
		return RDP_OK;
	}

	/* Channel Join Confirm of the I/O channel: joins the user's own channel. */
	if (c->state == RDP_CLI_WAIT_JOIN_IO && pdu.choice == 15U) {
		rdp_buf_init(&out);
		error = rdp_mcs_encode_channel_join_req(&out, c->user_id,
							c->user_id);
		if (error == RDP_OK) {
			c->state = RDP_CLI_WAIT_JOIN_USER;
			error = send_mcs_dt(c, &out);
		}

		/* Frees the request and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: waiting for the user channel's confirm. */
		return RDP_OK;
	}

	/* The user channel is joined: the clipboard's comes next, if there is one. */
	if (c->state == RDP_CLI_WAIT_JOIN_USER && pdu.choice == 15U) {
		if (c->clip_channel != 0U) {
			error = send_channel_join(c, c->clip_channel, RDP_CLI_WAIT_JOIN_CLIP);
			if (error != RDP_OK)
				return error;

			/* Succeeded: waiting for the clipboard channel's confirm. */
			return RDP_OK;
		}

		/* Without a clipboard the rest follows at once. */
		error = join_after_clipboard(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the next step is asked. */
		return RDP_OK;
	}

	/* The clipboard channel's join is answered. */
	if (c->state == RDP_CLI_WAIT_JOIN_CLIP && pdu.choice == 15U) {
		/* A refused join leaves the connection without a clipboard. */
		if (pdu.result != 0U)
			c->clip_channel = 0U;

		/* Goes on to drdynvc or the logon. */
		error = join_after_clipboard(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the next step is asked. */
		return RDP_OK;
	}

	/* The last join is confirmed: logs on. */
	if (c->state == RDP_CLI_WAIT_JOIN_DYNVC && pdu.choice == 15U) {
		error = send_info_packet(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the logon is out. */
		return RDP_OK;
	}

	/* Only Send Data Indications carry anything else of use. */
	if (pdu.choice != 26U)
		return RDP_OK;

	/* The I/O channel carries the session's own PDUs. */
	if (pdu.channel_id == c->io_channel) {
		error = handle_io_pdu(c, pdu.payload, pdu.payload_len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the PDU is handled. */
		return RDP_OK;
	}

	/* The clipboard's channel. */
	if (c->clip_channel != 0U && pdu.channel_id == c->clip_channel) {
		error = handle_clip_data(c, pdu.payload, pdu.payload_len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the fragment is taken. */
		return RDP_OK;
	}

	/* Reassembles drdynvc messages; other channels are ignored. */
	if (c->has_drdynvc != 0 && pdu.channel_id == c->drdynvc_channel) {
		vc_msg = NULL;
		vc_len = 0U;
		error = rdp_vc_reasm_feed(&c->vc_reasm, pdu.payload,
					  pdu.payload_len, &vc_msg, &vc_len);
		if (error != RDP_OK)
			return error;

		/* Handles a message once it is whole. */
		if (vc_msg != NULL) {
			error = handle_dynvc_pdu(c, vc_msg, vc_len);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: the PDU is handled. */
	return RDP_OK;
}

/* Processes a licensing or Share PDU on the I/O channel. */
static int
handle_io_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	int license;
	int error;

	/* A licensing PDU is told apart by its security header. */
	license = rdp_sec_license_packet(data, len);
	if (license != 0) {
		error = handle_license_pdu(c, data, len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the licensing PDU is handled. */
		return RDP_OK;
	}

	/* Everything else is a Share PDU. */
	error = handle_share_pdu(c, data, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the Share PDU is handled. */
	return RDP_OK;
}

/*
 * Processes a licensing PDU: a server that asks for no license goes on to the
 * Demand Active; one that asks for a license ends the connection.  A later
 * licensing PDU is ignored.
 */
static int
handle_license_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	uint32_t code;
	int error;

	/* Only the first one is looked at. */
	if (c->state != RDP_CLI_WAIT_LICENSE)
		return RDP_OK;

	/* A server that wants a license, or a broken PDU, ends the connection. */
	code = 0U;
	error = rdp_sec_decode_license(data, len, &code);
	if (error != RDP_OK) {
		if (error == RDP_ERR_UNSUPPORTED)
			record_failure(c, RDP_FAIL_LICENSE, code);
		else
			record_failure(c, RDP_FAIL_PROTOCOL, 0U);

		/* The connection is over. */
		c->state = RDP_CLI_DISCONNECTED;
		return error;
	}

	/* Succeeded: waiting for the Demand Active. */
	c->state = RDP_CLI_WAIT_DEMAND_ACTIVE;
	return RDP_OK;
}

/*
 * Processes a Share Control PDU by its type.  A type or a data type that this
 * client does not use is ignored, and so is compressed data, which it never
 * asks for.
 */
static int
handle_share_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	uint16_t total;
	uint16_t type;
	int error;

	/* The Share Control Header takes 6 bytes. */
	if (len < 6U) {
		error = handle_broken_share_pdu(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: ignored on a session that is up. */
		return RDP_OK;
	}

	/* A flow control PDU is ignored. */
	total = (uint16_t)(data[0] | (data[1] << 8));
	if (total == RDP_SHARE_FLOW_PDU)
		return RDP_OK;

	/* The total length must cover the header and fit the data. */
	if (total < 6U || total > len) {
		error = handle_broken_share_pdu(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: ignored on a session that is up. */
		return RDP_OK;
	}

	/* The PDU's type. */
	type = (uint16_t)(data[2] & RDP_PDUTYPE_MASK);

	/* A Demand Active counts only while one is waited for. */
	if (type == (RDP_PDUTYPE_DEMANDACTIVE & RDP_PDUTYPE_MASK)) {
		if (c->state == RDP_CLI_WAIT_LICENSE ||
		    c->state == RDP_CLI_WAIT_DEMAND_ACTIVE ||
		    c->state == RDP_CLI_WAIT_REACTIVATE) {
			error = handle_demand_active(c, data, total);
			if (error != RDP_OK)
				return error;
		}

		/* Succeeded: the Demand Active is handled. */
		return RDP_OK;
	}

	/* A Deactivate All starts a reactivation. */
	if (type == (RDP_PDUTYPE_DEACTIVATEALL & RDP_PDUTYPE_MASK)) {
		error = handle_deactivate_all(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the deactivation is taken. */
		return RDP_OK;
	}

	/* A redirection names another server, which is not followed. */
	if (type == RDP_PDUTYPE_REDIRECT) {
		record_failure(c, RDP_FAIL_PROTOCOL, RDP_PDUTYPE_REDIRECT);
		c->state = RDP_CLI_DISCONNECTED;
		return RDP_ERR_UNSUPPORTED;
	}

	/* Of the rest only data PDUs matter. */
	if (type != (RDP_PDUTYPE_DATAPDU & RDP_PDUTYPE_MASK))
		return RDP_OK;

	/* The Share Data Header: pduType2 at 14, compressedType at 15. */
	if (total < 18U) {
		error = handle_broken_share_pdu(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: ignored on a session that is up. */
		return RDP_OK;
	}

	/* Compressed data was never asked for. */
	if ((data[15] & 0x20U) != 0U)
		return RDP_OK;

	/* The Font Map ends the finalization. */
	if (data[14] == RDP_PDUTYPE2_FONTMAP) {
		error = handle_font_map(c);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the session is active. */
		return RDP_OK;
	}

	/* Set Error Info may end the session. */
	if (data[14] == RDP_PDUTYPE2_SET_ERROR_INFO) {
		error = handle_error_info(c, data + 18U, (size_t)total - 18U);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the error information is taken. */
		return RDP_OK;
	}

	/* Succeeded: other data PDUs are ignored. */
	return RDP_OK;
}

/* A Share PDU whose lengths do not hold ends a connection not yet up, and is ignored after. */
static int
handle_broken_share_pdu(
	struct rdp_client *c)
{
	/* Before the session is up it ends the connection. */
	if (c->activated == 0) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		c->state = RDP_CLI_DISCONNECTED;
		return RDP_ERR_PROTO;
	}

	/* Succeeded: ignored. */
	return RDP_OK;
}

/*
 * Answers a Demand Active, the first one or a reactivation's, with the Confirm
 * Active and the finalization PDUs.
 */
static int
handle_demand_active(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	struct rdp_active_pdu act;
	struct rdp_buf out;
	uint16_t target;
	int error;
	int valid;

	/* Reads the server's share and desktop size. */
	error = rdp_sec_decode_active_pdu(data, len, RDP_PDUTYPE_DEMANDACTIVE,
					  &act);
	if (error != RDP_OK) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		c->state = RDP_CLI_DISCONNECTED;
		return error;
	}

	/* Adopts the size the server gives. */
	c->share_id = act.share_id;
	if (act.width != 0U || act.height != 0U) {
		/* Rejects server desktop dimensions outside the permitted range. */
		valid = rdp_dimensions_valid(act.width, act.height);
		if (valid == 0) {
			record_failure(c, RDP_FAIL_PROTOCOL, 0U);
			c->state = RDP_CLI_DISCONNECTED;
			return RDP_ERR_PROTO;
		}

		/* A reactivation with another size is reported once it completes. */
		if (c->activated != 0 &&
		    (act.width != c->cfg.width || act.height != c->cfg.height))
			c->size_changed = 1;

		/* Takes the size. */
		c->cfg.width = act.width;
		c->cfg.height = act.height;
	}

	/* Sends the Confirm Active. */
	rdp_buf_init(&out);
	error = rdp_sec_encode_confirm_active(&out, c->share_id,
					      c->cfg.width, c->cfg.height,
					      c->user_id,
					      c->cfg.keyboard_layout);
	if (error == RDP_OK)
		error = send_io_data(c, &out);

	/* The synchronization is addressed to the server's channel. */
	rdp_buf_clear(&out);
	target = act.pdu_source != 0U ? act.pdu_source : RDP_SHARE_SERVER_CHANNEL;
	if (error == RDP_OK) {
		error = rdp_sec_encode_share_data_sync(&out, c->share_id,
						       c->user_id, target);
	}

	/* Sends Synchronize. */
	if (error == RDP_OK)
		error = send_io_data(c, &out);

	/* Encodes Control Cooperate. */
	rdp_buf_clear(&out);
	if (error == RDP_OK) {
		error = rdp_sec_encode_share_data_control(
			&out, c->share_id, c->user_id,
			RDP_CTRLACTION_COOPERATE, 0U, 0U);
	}

	/* Sends it. */
	if (error == RDP_OK)
		error = send_io_data(c, &out);

	/* Encodes Control Request Control. */
	rdp_buf_clear(&out);
	if (error == RDP_OK) {
		error = rdp_sec_encode_share_data_control(
			&out, c->share_id, c->user_id,
			RDP_CTRLACTION_REQUEST_CONTROL, 0U, 0U);
	}

	/* Sends it. */
	if (error == RDP_OK)
		error = send_io_data(c, &out);

	/* Encodes the Font List. */
	rdp_buf_clear(&out);
	if (error == RDP_OK) {
		error = rdp_sec_encode_share_data_fontlist(&out, c->share_id,
							   c->user_id);
	}

	/* Sends it, waiting for the Font Map from before it leaves. */
	if (error == RDP_OK) {
		c->state = RDP_CLI_WAIT_FINALIZE;
		error = send_io_data(c, &out);
	}

	/* Frees the PDU and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the activation is answered. */
	return RDP_OK;
}

/*
 * Takes a Deactivate All: a new Demand Active is waited for, with the channels
 * kept.  A server that keeps deactivating ends the connection.
 */
static int
handle_deactivate_all(
	struct rdp_client *c)
{
	time_t now;

	/* Only a session that is up, or reactivating, can be deactivated. */
	if (c->state != RDP_CLI_CONNECTED &&
	    !(c->state == RDP_CLI_WAIT_FINALIZE && c->activated != 0))
		return RDP_OK;

	/* Counts the reactivations of the last minute. */
	now = time(NULL);
	if (now < c->reactivation_since || now - c->reactivation_since >= 60) {
		c->reactivation_since = now;
		c->reactivations = 0U;
	}

	/* Refuses a server that keeps deactivating. */
	c->reactivations++;
	if (c->reactivations > RDP_MAX_REACTIVATIONS) {
		record_failure(c, RDP_FAIL_PROTOCOL, 0U);
		c->state = RDP_CLI_DISCONNECTED;
		return RDP_ERR_PROTO;
	}

	/* Waits for the new Demand Active. */
	c->state = RDP_CLI_WAIT_REACTIVATE;

	/* Succeeded: input waits for the new activation. */
	return RDP_OK;
}

/*
 * Takes the Font Map, which ends the finalization: the first one connects the
 * client, a later one reports a size the reactivation changed.
 */
static int
handle_font_map(
	struct rdp_client *c)
{
	int error;
	int valid;

	/* A Font Map counts only during finalization. */
	if (c->state != RDP_CLI_WAIT_FINALIZE)
		return RDP_OK;

	/* Verifies negotiated desktop dimensions before activating the session. */
	valid = rdp_dimensions_valid(c->cfg.width, c->cfg.height);
	if (valid == 0) {
		c->state = RDP_CLI_DISCONNECTED;
		return RDP_ERR_PROTO;
	}

	/* The session is up: the first time it connects, later a new size is told. */
	c->state = RDP_CLI_CONNECTED;
	if (c->activated == 0) {
		c->activated = 1;
		if (c->cb.on_connected != NULL)
			c->cb.on_connected(c->user, c->cfg.width, c->cfg.height);
	} else if (c->size_changed != 0) {
		if (c->cb.on_resize != NULL)
			c->cb.on_resize(c->user, c->cfg.width, c->cfg.height);
	}

	/* The change is reported once. */
	c->size_changed = 0;

	/* A size asked while the session was not ready goes now. */
	error = send_pending_resize(c);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the session is active. */
	return RDP_OK;
}

/*
 * Processes a reassembled DRDYNVC PDU on the client.  Commands this client
 * does not use (compressed data, Soft-Sync) are ignored.
 */
static int
handle_dynvc_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	struct rdp_dynvc_msg msg;
	struct rdp_buf out;
	const uint8_t *sdata;
	size_t slen;
	uint16_t version;
	int error;

	/* Decodes the message as the client's side of the channel. */
	error = rdp_dynvc_decode(data, len, RDP_DYNVC_AT_CLIENT, &msg);
	if (error != RDP_OK)
		return error;

	/* Capabilities Request: answers with the version used. */
	if (msg.cmd == 0x05U) {
		/* Takes versions 1 to 2 of what the server offers. */
		if (msg.version == 0U)
			return RDP_OK;

		/* Answers with the lower of the two. */
		version = msg.version < 2U ? msg.version : 2U;
		rdp_buf_init(&out);
		error = rdp_dynvc_encode_caps_response(&out, version);
		if (error == RDP_OK) {
			error = rdp_vc_send_chunked(send_dynvc_chunk_cb, c,
						    out.data, out.len);
		}

		/* Frees the response and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the version is agreed. */
		return RDP_OK;
	}

	/* Create Request. */
	if (msg.cmd == 0x01U) {
		error = handle_dynvc_create(c, &msg);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the request is answered. */
		return RDP_OK;
	}

	/* Close. */
	if (msg.cmd == 0x04U) {
		error = handle_dynvc_close(c, msg.channel_id);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the channel is closed. */
		return RDP_OK;
	}

	/* DATA_FIRST and DATA: each channel reassembles its own message. */
	if (msg.cmd == 0x02U || msg.cmd == 0x03U) {
		sdata = NULL;
		slen = 0U;
		if (c->has_gfx_dynvc != 0 && msg.channel_id == c->gfx_dynvc_id) {
			error = rdp_dynvc_stream_feed(&c->gfx_stream, &msg,
						      &sdata, &slen);
			if (error != RDP_OK)
				return error;

			/* Handles a graphics message once it is whole. */
			if (sdata != NULL) {
				/* The new pipeline takes the message when it is open. */
				if (c->gfx != NULL) {
					error = graphics_feed(c, sdata, slen);
					if (error != RDP_OK)
						return error;

					/* Succeeded: the pipeline took it. */
					return RDP_OK;
				}

				/* Without it the H.264 frames are handled here. */
				error = handle_gfx_pdu(c, sdata, slen);
				if (error != RDP_OK)
					return error;
			}
		} else if (c->has_disp_dynvc != 0 && msg.channel_id == c->disp_dynvc_id) {
			error = rdp_dynvc_stream_feed(&c->disp_stream, &msg,
						      &sdata, &slen);
			if (error != RDP_OK)
				return error;

			/* Handles a Display Control message once it is whole. */
			if (sdata != NULL) {
				error = handle_disp_pdu(c, sdata, slen);
				if (error != RDP_OK)
					return error;
			}
		} else if (c->has_snd_dynvc != 0 && msg.channel_id == c->snd_dynvc_id) {
			error = handle_snd_data(c, &msg);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: the message is handled. */
	return RDP_OK;
}

/*
 * Answers a server's request to open a channel: the graphics and Display
 * Control channels are taken, and the sound output one by a client that asked
 * for sound; a second request for one of them replaces its identifier; every
 * other name is turned down.
 */
static int
handle_dynvc_create(
	struct rdp_client *c,
	const struct rdp_dynvc_msg *msg)
{
	struct rdp_buf out;
	struct rdp_buf gfx;
	uint32_t status;
	int is_gfx;
	int is_disp;
	int is_snd;
	int differs;
	int error;

	/* Is it the graphics channel? */
	differs = strcmp(msg->channel_name, RDP_DYNVC_NAME_GFX);
	is_gfx = 0;
	if (differs == 0)
		is_gfx = 1;

	/* Is it Display Control? */
	differs = strcmp(msg->channel_name, RDP_DYNVC_NAME_DISP);
	is_disp = 0;
	if (differs == 0)
		is_disp = 1;

	/* Is it sound, and did the caller ask for sound? */
	differs = strcmp(msg->channel_name, RDP_DYNVC_NAME_AUDIO);
	is_snd = 0;
	if (differs == 0 && (c->cfg.channels & RDP_CHANNEL_AUDIO) != 0U)
		is_snd = 1;

	/* Takes over the channel, dropping what belonged to an earlier one. */
	status = 0U;
	if (is_gfx != 0) {
		rdp_dynvc_stream_reset(&c->gfx_stream);
		c->gfx_dynvc_id = msg->channel_id;
		c->has_gfx_dynvc = 1;
		c->total_decoded = 0U;
		c->has_pending_frame = 0;
	} else if (is_disp != 0) {
		rdp_dynvc_stream_reset(&c->disp_stream);
		c->disp_dynvc_id = msg->channel_id;
		c->has_disp_dynvc = 1;
		c->disp_caps = 0;
		c->sent_w = 0U;
		c->sent_h = 0U;
	} else if (is_snd != 0) {
		/* A second channel starts over: the sound of the first ends. */
		rdp_snd_close(&c->snd);
		rdp_dynvc_stream_reset(&c->snd_stream);
		c->snd_dynvc_id = msg->channel_id;
		c->has_snd_dynvc = 1;
	} else {
		status = RDP_DYNVC_CREATE_REFUSED;
	}

	/* Counts the request by what it is answered; its name is not kept. */
	if (status == 0U)
		c->statistics.channels_opened++;
	else
		c->statistics.channels_refused++;

	/* Answers the request. */
	rdp_buf_init(&out);
	error = rdp_dynvc_encode_create_rsp(&out, msg->channel_id, status);
	if (error == RDP_OK) {
		error = rdp_vc_send_chunked(send_dynvc_chunk_cb, c, out.data,
					    out.len);
	}

	/* Frees the response and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Only the graphics channel has more to start with. */
	if (is_gfx == 0)
		return RDP_OK;

	/* A client that takes the whole picture offers the pipeline's capabilities. */
	if (c->cb.on_gfx_frame != NULL) {
		error = graphics_open(c);
		if (error != RDP_OK)
			return error;

		/* Sends the offer the new pipeline makes. */
		error = rdp_gfx_advertise(c->gfx);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the pipeline's offer is out. */
		return RDP_OK;
	}

	/* The graphics channel starts with the capabilities offered. */
	rdp_buf_init(&gfx);
	error = rdp_gfx_encode_caps_advertise(&gfx);
	if (error == RDP_OK)
		error = send_dynvc_msg(c, c->gfx_dynvc_id, &gfx);

	/* Frees the offer and reports a failure. */
	rdp_buf_free(&gfx);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the capabilities are offered. */
	return RDP_OK;
}

/*
 * Closes one of the client's channels the server closed, answering with a
 * Close and dropping what belongs to it.  Another identifier is ignored.
 */
static int
handle_dynvc_close(
	struct rdp_client *c,
	uint32_t channel_id)
{
	struct rdp_buf out;
	int error;

	/* Drops what belongs to the channel. */
	if (c->has_gfx_dynvc != 0 && channel_id == c->gfx_dynvc_id) {
		/* The frame in progress belongs to the channel and ends with it. */
		c->has_gfx_dynvc = 0;
		c->total_decoded = 0U;
		c->has_pending_frame = 0;
		rdp_dynvc_stream_reset(&c->gfx_stream);
		graphics_close(c);
	} else if (c->has_disp_dynvc != 0 && channel_id == c->disp_dynvc_id) {
		c->has_disp_dynvc = 0;
		c->disp_caps = 0;
		rdp_dynvc_stream_reset(&c->disp_stream);
	} else if (c->has_snd_dynvc != 0 && channel_id == c->snd_dynvc_id) {
		c->has_snd_dynvc = 0;
		rdp_dynvc_stream_reset(&c->snd_stream);
		rdp_snd_close(&c->snd);
	} else {
		return RDP_OK;
	}

	/* Answers with a Close. */
	rdp_buf_init(&out);
	error = rdp_dynvc_encode_close_req(&out, channel_id);
	if (error == RDP_OK) {
		error = rdp_vc_send_chunked(send_dynvc_chunk_cb, c, out.data,
					    out.len);
	}

	/* Frees the answer and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the channel is closed. */
	return RDP_OK;
}

/*
 * Processes a PDU of the Display Control channel: its capabilities allow the
 * monitor layout to be sent, and a size asked for before them goes now.
 */
static int
handle_disp_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	struct rdp_reader r;
	uint32_t type;
	int error;

	/* Only the capabilities are taken. */
	rdp_reader_init(&r, data, len);
	error = rdp_read_u32_le(&r, &type);
	if (error != RDP_OK || type != RDP_DISP_PDU_CAPS)
		return RDP_OK;

	/* Sends a size that was waiting for them. */
	c->disp_caps = 1;
	error = send_pending_resize(c);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the capabilities are taken. */
	return RDP_OK;
}

/* Processes an MS-RDPEGFX PDU received on the Graphics dynamic channel. */
static int
handle_gfx_pdu(
	struct rdp_client *c,
	const uint8_t *data,
	size_t len)
{
	uint16_t cmd_id;
	const uint8_t *body;
	size_t body_len;
	struct rdp_reader r;
	uint32_t ver;
	uint32_t w;
	uint32_t h;
	uint16_t surf_id;
	uint16_t surf_w;
	uint16_t surf_h;
	uint8_t pix_fmt;
	uint32_t ts;
	uint32_t fid;
	struct rdp_avc_stream avc;
	struct rdp_buf zgfx_unwrapped;
	struct rdp_reader zr;
	uint16_t seg_count;
	uint32_t uncomp_size;
	uint16_t si;
	uint32_t seg_sz;
	uint8_t seg_flags;
	const uint8_t *seg_ptr;
	int valid;
	int error;

	/* Unwraps an uncompressed ZGFX envelope of one segment or of several. */
	rdp_buf_init(&zgfx_unwrapped);
	if (len >= 2U && data[0] == 0xE0U && (data[1] & 0x20U) == 0U) {
		data += 2U;
		len -= 2U;
	} else if (len >= 7U && data[0] == 0xE1U) {
		/* Reads the number of segments and the whole size. */
		rdp_reader_init(&zr, data + 1U, len - 1U);
		error = rdp_read_u16_le(&zr, &seg_count);
		if (error == RDP_OK)
			error = rdp_read_u32_le(&zr, &uncomp_size);

		/* A header that does not read leaves the message as it came. */
		if (error == RDP_OK) {
			for (si = 0U; si < seg_count; si++) {
				/* Takes a segment's size, which counts its flags byte. */
				error = rdp_read_u32_le(&zr, &seg_sz);
				if (error == RDP_OK && seg_sz < 1U)
					error = RDP_ERR_PROTO;

				/* Takes its flags: a compressed segment is not handled here. */
				if (error == RDP_OK)
					error = rdp_read_u8(&zr, &seg_flags);

				/* The compressed flag. */
				if (error == RDP_OK && (seg_flags & 0x20U) != 0U)
					error = RDP_ERR_PROTO;

				/* Takes its bytes. */
				if (error == RDP_OK)
					error = rdp_read_bytes(&zr, &seg_ptr, (size_t)(seg_sz - 1U));

				/* Appends them to the message. */
				if (error == RDP_OK)
					error = rdp_buf_append(&zgfx_unwrapped, seg_ptr, (size_t)(seg_sz - 1U));

				/* Any failure ends the message. */
				if (error != RDP_OK) {
					rdp_buf_free(&zgfx_unwrapped);
					return RDP_ERR_PROTO;
				}
			}

			/* Takes the joined segments as the message. */
			data = zgfx_unwrapped.data;
			len = zgfx_unwrapped.len;
		}
	}

	/* Reads the command header. */
	error = rdp_gfx_decode_header(data, len, &cmd_id, &body, &body_len);
	if (error != RDP_OK) {
		rdp_buf_free(&zgfx_unwrapped);
		return error;
	}

	/* Takes the command; every path meets at the cleanup below. */
	if (cmd_id == RDPGFX_CMD_CAPS_CONFIRM) {
		error = rdp_gfx_decode_caps_confirm(body, body_len, &ver);
		goto out;
	} else if (cmd_id == RDPGFX_CMD_RESET_GRAPHICS) {
		/* The output's new size. */
		rdp_reader_init(&r, body, body_len);
		error = rdp_read_u32_le(&r, &w);
		if (error != RDP_OK)
			goto out;

		/* Its height. */
		error = rdp_read_u32_le(&r, &h);
		if (error != RDP_OK)
			goto out;

		/* Rejects display sizes outside the permitted range. */
		valid = rdp_dimensions_valid(w, h);
		if (valid == 0) {
			c->state = RDP_CLI_DISCONNECTED;
			error = RDP_ERR_PROTO;
			goto out;
		}

		/* Tells the caller of a new size. */
		if (w != c->cfg.width || h != c->cfg.height) {
			c->cfg.width = w;
			c->cfg.height = h;
			if (c->cb.on_resize != NULL)
				c->cb.on_resize(c->user, w, h);
		}

		/* Nothing more to check. */
		error = RDP_OK;
		goto out;
	} else if (cmd_id == RDPGFX_CMD_CREATE_SURFACE) {
		/* Validates surface dimensions against the permitted range. */
		rdp_reader_init(&r, body, body_len);
		error = rdp_read_u16_le(&r, &surf_id);
		if (error == RDP_OK)
			error = rdp_read_u16_le(&r, &surf_w);

		/* The height. */
		if (error == RDP_OK)
			error = rdp_read_u16_le(&r, &surf_h);

		/* The pixel format. */
		if (error == RDP_OK)
			error = rdp_read_u8(&r, &pix_fmt);

		/* A surface that cannot be held ends the session. */
		valid = 0;
		if (error == RDP_OK)
			valid = rdp_dimensions_valid(surf_w, surf_h);

		/* Refuses a surface that did not read or does not fit. */
		if (error != RDP_OK || valid == 0) {
			c->state = RDP_CLI_DISCONNECTED;
			error = RDP_ERR_PROTO;
			goto out;
		}

		UNUSED_PARAMETER(surf_id);
		UNUSED_PARAMETER(pix_fmt);
		error = RDP_OK;
		goto out;
	} else if (cmd_id == RDPGFX_CMD_START_FRAME) {
		/* The frame's timestamp, which is not used. */
		rdp_reader_init(&r, body, body_len);
		error = rdp_read_u32_le(&r, &ts);
		if (error != RDP_OK)
			goto out;

		/* The frame's identifier. */
		UNUSED_PARAMETER(ts);
		error = rdp_read_u32_le(&r, &c->cur_frame_id);
		if (error != RDP_OK)
			goto out;

		/* No picture of this frame yet. */
		c->has_pending_frame = 0;
		error = RDP_OK;
		goto out;
	} else if (cmd_id == RDPGFX_CMD_WIRE_TO_SURFACE_1) {
		/* Reads the H.264 streams and their regions. */
		error = rdp_gfx_decode_avc_pdu(
			body, body_len, &c->cur_codec_id, &avc,
			c->luma_rects, c->luma_quants,
			c->chroma_rects, c->chroma_quants, RDP_MAX_AVC_RECTS);
		if (error != RDP_OK) {
			if (error == RDP_ERR_PROTO)
				c->state = RDP_CLI_DISCONNECTED;

			/* The error ends the handling of this PDU. */
			goto out;
		}

		/* Keeps a copy of the streams until the frame ends: the luma first. */
		rdp_buf_clear(&c->frame_copy);
		c->chroma_off = 0U;
		if (avc.luma.data != NULL && avc.luma.data_len > 0U) {
			error = rdp_buf_append(&c->frame_copy, avc.luma.data,
					       avc.luma.data_len);
			if (error != RDP_OK)
				goto out;
		}

		/* The chroma follows it. */
		c->chroma_off = c->frame_copy.len;
		if (avc.chroma.data != NULL && avc.chroma.data_len > 0U) {
			error = rdp_buf_append(&c->frame_copy, avc.chroma.data,
					       avc.chroma.data_len);
			if (error != RDP_OK)
				goto out;
		}

		/* Points the kept description at the copy. */
		c->cur_avc = avc;
		if (avc.luma.data_len > 0U)
			c->cur_avc.luma.data = c->frame_copy.data;

		/* The chroma's place in it. */
		if (avc.chroma.data_len > 0U)
			c->cur_avc.chroma.data = c->frame_copy.data + c->chroma_off;

		/* A picture waits for the end of the frame. */
		c->has_pending_frame = 1;
		error = RDP_OK;
		goto out;
	} else if (cmd_id == RDPGFX_CMD_END_FRAME) {
		rdp_reader_init(&r, body, body_len);
		error = rdp_read_u32_le(&r, &fid);
		if (error != RDP_OK)
			goto out;

		/* Hands the frame's picture to the caller. */
		if (c->has_pending_frame != 0 && c->cb.on_avc_frame != NULL) {
			c->cb.on_avc_frame(c->user, fid, c->cur_codec_id,
					   &c->cur_avc);
		}

		/* The frame is over. */
		c->has_pending_frame = 0;
		error = RDP_OK;
		goto out;
	}

	/* Other commands are ignored. */
	error = RDP_OK;

out:
	/* Frees the unwrapped message and reports a failure. */
	rdp_buf_free(&zgfx_unwrapped);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the command is handled. */
	return RDP_OK;
}

/*
 * Makes the graphics state for a new channel, dropping an earlier one.  On a
 * failure nothing of it is left.
 */
static int
graphics_open(
	struct rdp_client *c)
{
	struct rdp_gfx_ops ops;
	struct rdp_gfx_codecs codecs;

	/* Drops what an earlier channel left. */
	graphics_close(c);

	/* Allocates the decompressor and the two codecs that keep memory. */
	c->zgfx = rdp_zgfx_new();
	if (c->zgfx == NULL) {
		graphics_close(c);
		return RDP_ERR_NOMEM;
	}

	/* The ClearCodec storage of this channel. */
	c->clear = rdp_clear_new();
	if (c->clear == NULL) {
		graphics_close(c);
		return RDP_ERR_NOMEM;
	}

	/* The RemoteFX work memory of this channel. */
	c->rfx = rdp_rfx_new();
	if (c->rfx == NULL) {
		graphics_close(c);
		return RDP_ERR_NOMEM;
	}

	/* The pipeline's requests; H.264 is offered only with the app's decoder. */
	memset(&ops, 0, sizeof(ops));
	ops.send = graphics_send;
	ops.reset = graphics_reset;
	if (c->cb.on_gfx_avc != NULL)
		ops.avc = graphics_avc;

	/* The callbacks every pipeline has. */
	ops.avc_release = graphics_avc_release;
	ops.frame = graphics_frame;

	/* The bitmap codecs the pipeline may call. */
	memset(&codecs, 0, sizeof(codecs));
	codecs.planar = rdp_planar_decode;
	codecs.clear = rdp_clear_decode;
	codecs.rfx = rdp_rfx_decode;
	codecs.clear_state = c->clear;
	codecs.rfx_state = c->rfx;

	/* Makes the pipeline over them. */
	c->gfx = rdp_gfx_new(&ops, &codecs, c);
	if (c->gfx == NULL) {
		graphics_close(c);
		return RDP_ERR_NOMEM;
	}

	/* Succeeded: the graphics state is ready. */
	return RDP_OK;
}

/* Drops the graphics state; every surface releases its decoder first. */
static void
graphics_close(
	struct rdp_client *c)
{
	/* Its counts outlive it in the client's totals. */
	rdp_gfx_statistics(c->gfx, &c->statistics);

	/* The pipeline goes first, while the client still has it for its callbacks. */
	rdp_gfx_free(c->gfx);
	c->gfx = NULL;

	/* Then what the pipeline borrowed, and the decompressor. */
	rdp_rfx_free(c->rfx);
	c->rfx = NULL;
	rdp_clear_free(c->clear);
	c->clear = NULL;
	rdp_zgfx_free(c->zgfx);
	c->zgfx = NULL;
}

/*
 * Expands one message of the graphics channel and hands its PDUs to the
 * pipeline, recording why the pipeline ended the session.
 */
static int
graphics_feed(
	struct rdp_client *c,
	const uint8_t *message,
	size_t len)
{
	const uint8_t *data;
	size_t data_len;
	uint32_t codec;
	uint16_t command;
	int error;

	/* A message that does not expand has no command to name. */
	command = 0U;
	error = rdp_zgfx_expand(c->zgfx, message, len, &data, &data_len);
	if (error == RDP_OK) {
		/* Reads the PDUs; the command of the one refused is kept. */
		error = rdp_gfx_feed(c->gfx, data, data_len);
		if (error != RDP_OK)
			command = rdp_gfx_last_command(c->gfx);
	}

	/* A codec this client does not decode ends the session and is named. */
	if (error == RDP_ERR_UNSUPPORTED) {
		codec = rdp_gfx_unsupported_codec(c->gfx);
		record_failure(c, RDP_FAIL_GRAPHICS, codec);
		c->state = RDP_CLI_DISCONNECTED;
	}

	/* A message of a bad form ends the session and names the command. */
	if (error == RDP_ERR_PROTO) {
		record_failure(c, RDP_FAIL_PROTOCOL, GRAPHICS_FAILURE_BASE | (uint32_t)command);
		c->state = RDP_CLI_DISCONNECTED;
	}

	/* Reports a failure: a lack of memory or a callback's error stays unrecorded. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is taken. */
	return RDP_OK;
}

/* Sends one PDU of the pipeline on the graphics channel. */
static int
graphics_send(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct rdp_client *c;
	struct rdp_buf out;
	int error;

	/* Takes a copy of the PDU into a buffer and sends it. */
	c = (struct rdp_client *)user;
	rdp_buf_init(&out);
	error = rdp_buf_append(&out, data, len);
	if (error == RDP_OK)
		error = send_dynvc_msg(c, c->gfx_dynvc_id, &out);

	/* Frees the copy and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the PDU is out. */
	return RDP_OK;
}

/* Takes the output's new size and tells the app when it differs. */
static int
graphics_reset(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdp_client *c;

	/* The reset blacked the whole output, beyond the surfaces that will be drawn again. */
	c = (struct rdp_client *)user;
	c->output_cleared = 1;

	/* A reset to the size the session already has changes nothing else. */
	if (width == c->cfg.width && height == c->cfg.height)
		return RDP_OK;

	/* The size is kept before the app is told, which may read it. */
	c->cfg.width = width;
	c->cfg.height = height;
	if (c->cb.on_resize != NULL)
		c->cb.on_resize(c->user, width, height);

	/* Succeeded: the new size is in place. */
	return RDP_OK;
}

/* Hands one H.264 picture of a surface to the app's decoder. */
static int
graphics_avc(
	void *user,
	uint16_t surface_id,
	const uint8_t *data,
	size_t len,
	uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct rdp_client *c;
	int error;

	/* This is only installed when the app gave on_gfx_avc. */
	c = (struct rdp_client *)user;
	error = c->cb.on_gfx_avc(c->user, surface_id, data, len, pixels, stride, width, height);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the picture is decoded. */
	return RDP_OK;
}

/* Tells the app that a surface's decoder can be closed. */
static void
graphics_avc_release(
	void *user,
	uint16_t surface_id)
{
	struct rdp_client *c;

	/* An app without a release callback has nothing to close. */
	c = (struct rdp_client *)user;
	if (c->cb.on_gfx_avc_release != NULL)
		c->cb.on_gfx_avc_release(c->user, surface_id);
}

/* Hands the app the whole output at the end of a frame, with what changed of it. */
static int
graphics_frame(
	void *user,
	uint32_t frame_id,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height,
	const struct rdp_gfx_rect *damaged)
{
	struct rdp_client *c;
	struct rdp_gfx_rect whole;
	int error;

	/* A frame before the first reset has no output to show. */
	if (pixels == NULL)
		return RDP_OK;

	/* After a reset the whole output is new, whatever the surfaces drew of it. */
	c = (struct rdp_client *)user;
	if (c->output_cleared != 0) {
		whole.left = 0U;
		whole.top = 0U;
		whole.right = (uint16_t)width;
		whole.bottom = (uint16_t)height;
		damaged = &whole;
		c->output_cleared = 0;
	}

	/* The app copies what it needs out of the output, the changed rectangle readable meanwhile. */
	c->frame_damage = damaged;
	error = c->cb.on_gfx_frame(c->user, frame_id, pixels, stride, width, height);
	c->frame_damage = NULL;

	/* The app's result, which ends the connection when it is an error. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: the frame is shown. */
	return RDP_OK;
}
