/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * I/O-independent RDP server protocol state machine.
 */

#include "cliprdr.h"
#include "rdp-internal.h"

#include <crypto/crypto.h>

#include <stdlib.h>
#include <string.h>

/* Share ID assigned by the server during DemandActive. */
#define RDP_SERVER_SHARE_ID		0x000103EAU

/* Dynamic channel IDs assigned by the server. */
#define RDP_DYNVC_ID_GFX		1U
#define RDP_DYNVC_ID_DISP		2U

/*
 * Per-connection RDP server state machine instance.
 */
struct rdp_server {
	struct rdp_callbacks cb;
	void *user;
	enum rdp_server_state state;
	uint32_t width;
	uint32_t height;
	struct rdp_buf rx;
	struct rdp_vc_reasm vc_reasm;
	struct rdp_dynvc_stream gfx_stream;
	struct rdp_dynvc_stream disp_stream;
	uint16_t user_id;
	uint16_t drdynvc_channel;
	int has_drdynvc;
	uint32_t channels;		/* RDP_CHANNEL_* the server was configured with. */
	uint16_t clip_channel;		/* The clipboard's channel; 0 without one. */
	int clip_joined;
	struct rdp_vc_reasm clip_reasm;
	struct rdp_clip clip;
	int use_credssp;
	int credssp_authed;
	uint32_t client_requested_protocols;
	struct rdp_credssp credssp;
	uint8_t *tls_pubkey;
	size_t tls_pubkey_len;
	int io_joined;
	int user_joined;
	int dynvc_joined;
	int gfx_open;
	int gfx_ready;
	int disp_open;
	uint32_t next_frame_id;
	uint32_t last_sent_fid;
	uint32_t last_acked_fid;
	uint32_t suspend_fid;
	int acks_suspended;
};

static int fid_newer(uint32_t a, uint32_t b);
static int credssp_send_raw_cb(void *ctx, const struct rdp_buf *buf);
static int send_raw(struct rdp_server *s, const struct rdp_buf *buf);
static int send_mcs_dt(struct rdp_server *s, const struct rdp_buf *mcs);
static int send_io_data(struct rdp_server *s, const struct rdp_buf *sec_pdu);
static int send_dynvc_chunk_cb(void *ctx, const uint8_t *chunk, size_t len);
static int wrap_zgfx_uncompressed(struct rdp_buf *out, const uint8_t *data, size_t len);
static int send_dynvc_msg(struct rdp_server *s, uint32_t chan_id, const struct rdp_buf *payload);
static int handle_tpkt_packet(struct rdp_server *s, const uint8_t *tpdu, size_t len);
static int handle_mcs_pdu(struct rdp_server *s, const uint8_t *data, size_t len);
static int handle_io_pdu(struct rdp_server *s, const uint8_t *data, size_t len);
static int handle_dynvc_pdu(struct rdp_server *s, const uint8_t *data, size_t len);
static int handle_gfx_pdu(struct rdp_server *s, const uint8_t *data, size_t len);
static int handle_clip_data(struct rdp_server *s, const uint8_t *data, size_t len);
static int send_clip_chunk_cb(void *ctx, const uint8_t *chunk, size_t len);
static int clip_send(void *ctx, const uint8_t *msg, size_t len);
static void clip_ready(void *ctx);
static void clip_offer(void *ctx, int has_text);
static void clip_text(void *ctx, const char *text, size_t len);
static void clip_request(void *ctx);

/*
 * What the clipboard of a server asks of it: the channel and the caller's
 * callbacks.
 */
static const struct rdp_clip_ops server_clip_ops = {
	clip_send,
	clip_ready,
	clip_offer,
	clip_text,
	clip_request
};

/* Returns nonzero when frame id a is newer than b (modulo 2^32). */
static int
fid_newer(
	uint32_t a,
	uint32_t b)
{
	/* Counts a as newer when it is ahead of b by less than half the range. */
	if (a != b && (uint32_t)(a - b) < 0x80000000U)
		return 1;

	/* It is the same frame or an older one. */
	return 0;
}

/*
 * Allocates and initializes a new RDP server state machine.
 */
struct rdp_server *
rdp_server_create(
	const struct rdp_callbacks *cb,
	void *user,
	const struct rdp_server_config *cfg)
{
	struct rdp_server *s;
	const uint8_t *pk;
	size_t pk_len;
	int error;

	/* Rejects callers without a valid send_bytes transport callback. */
	if (cb == NULL || cb->send_bytes == NULL)
		return NULL;

	/* Rejects a desktop larger than the protocol carries. */
	if (cfg != NULL &&
	    (cfg->width > RDP_MAX_DIMENSION || cfg->height > RDP_MAX_DIMENSION))
		return NULL;

	/* Allocates and zeroes the server state machine. */
	s = (struct rdp_server *)calloc(1U, sizeof(*s));
	if (s == NULL)
		return NULL;

	/* Starts at the connection request with the configured or default size. */
	s->cb = *cb;
	s->user = user;
	s->state = RDP_SRV_WAIT_X224_CR;
	s->width = (cfg != NULL && cfg->width > 0U) ? cfg->width : 1280U;
	s->height = (cfg != NULL && cfg->height > 0U) ? cfg->height : 720U;
	s->user_id = RDP_MCS_USER_BASE + 1U;
	s->next_frame_id = 1U;
	rdp_buf_init(&s->rx);
	rdp_buf_init(&s->vc_reasm.buf);
	rdp_buf_init(&s->gfx_stream.buf);
	rdp_buf_init(&s->disp_stream.buf);
	rdp_buf_init(&s->clip_reasm.buf);

	/* Bounds the clipboard's messages and sets up the clipboard. */
	s->clip_reasm.limit = RDP_CLIP_MESSAGE_MAX;
	rdp_clip_init(&s->clip, &server_clip_ops, s);
	if (cfg != NULL)
		s->channels = cfg->channels & RDP_CHANNEL_CLIPBOARD;

	/* Keeps a copy of the certificate's public key, which CredSSP binds to. */
	if (cfg != NULL && cfg->tls_cert_der != NULL &&
	    cfg->tls_cert_der_len > 0U) {
		pk = NULL;
		pk_len = 0U;
		error = rdp_credssp_extract_pubkey(cfg->tls_cert_der,
						   cfg->tls_cert_der_len,
						   &pk, &pk_len);
		if (error == RDP_OK && pk_len > 0U) {
			s->tls_pubkey = (uint8_t *)malloc(pk_len);
			if (s->tls_pubkey != NULL) {
				memcpy(s->tls_pubkey, pk, pk_len);
				s->tls_pubkey_len = pk_len;
			}
		}
	}

	/* Succeeded: server waiting for X.224 Connection Request. */
	return s;
}

/*
 * Destroys an RDP server state machine and frees all buffers.
 */
void
rdp_server_destroy(
	struct rdp_server *server)
{
	/* Allows NULL pointers safely. */
	if (server == NULL)
		return;

	/* Wipes what may hold secrets and frees the state machine. */
	rdp_buf_wipe(&server->rx);
	rdp_vc_reasm_reset(&server->vc_reasm);
	rdp_dynvc_stream_reset(&server->gfx_stream);
	rdp_dynvc_stream_reset(&server->disp_stream);
	rdp_buf_wipe(&server->clip_reasm.buf);
	rdp_vc_reasm_reset(&server->clip_reasm);
	rdp_credssp_wipe(&server->credssp);
	free(server->tls_pubkey);
	free(server);
}

/* Sends a CredSSP message straight through the caller's transport. */
static int
credssp_send_raw_cb(
	void *ctx,
	const struct rdp_buf *buf)
{
	int error;

	/* Sends the bytes as they are; TLS wraps them below. */
	error = send_raw((struct rdp_server *)ctx, buf);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/*
 * Notifies the server state machine that the TLS handshake completed.
 */
int
rdp_server_tls_established(
	struct rdp_server *server)
{
	int error;

	/* Refuses a missing server. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* Refuses the news unless a handshake was awaited. */
	if (server->state != RDP_SRV_WAIT_TLS)
		return RDP_ERR_STATE;

	/* Pre-reserves receive buffer room so later appends do not reallocate plaintext copies. */
	error = rdp_buf_reserve(&server->rx, 96U * 1024U);
	if (error != RDP_OK)
		return RDP_ERR_NOMEM;

	/* Continues with CredSSP when it was chosen, else with MCS. */
	server->state = server->use_credssp
		? RDP_SRV_WAIT_CREDSSP_NEG
		: RDP_SRV_WAIT_MCS_CONNECT_INIT;

	/* Succeeded: server ready for CredSSP or MCS Connect-Initial. */
	return RDP_OK;
}

/*
 * Feeds incoming bytes from the transport into the server state machine.
 */
int
rdp_server_feed(
	struct rdp_server *server,
	const uint8_t *data,
	size_t len)
{
	struct rdp_packet pkt;
	size_t consumed;
	size_t held;
	size_t pdu_len;
	int rc;
	int error = RDP_OK;

	/* Validates inputs. */
	if (server == NULL || (data == NULL && len > 0U))
		return RDP_ERR_INVAL;

	/* Appends incoming bytes to the stream reassembly buffer. */
	error = rdp_buf_append(&server->rx, data, len);
	if (error != RDP_OK)
		return error;

	/* Processes CredSSP TSRequest PDUs before MCS when NLA is active. */
	while (server->state >= RDP_SRV_WAIT_CREDSSP_NEG &&
	       server->state <= RDP_SRV_WAIT_CREDSSP_CREDS) {
		/* Waits for a whole TSRequest. */
		pdu_len = 0U;
		rc = rdp_credssp_pdu_len(server->rx.data, server->rx.len,
					 &pdu_len);
		if (rc < 0)
			return RDP_ERR_PROTO;

		/* The rest has not arrived. */
		if (rc == 0)
			return RDP_OK;

		/* Handles it, then erases the bytes it left behind. */
		error = rdp_credssp_handle_pdu(
			&server->credssp, &server->state,
			server->rx.data, pdu_len,
			server->tls_pubkey, server->tls_pubkey_len,
			server->cb.on_ntlm_lookup,
			server->cb.on_auth_request,
			server->user,
			credssp_send_raw_cb, server);
		held = server->rx.len;
		rdp_buf_consume(&server->rx, pdu_len);
		if (server->rx.data != NULL && held > server->rx.len)
			OPENSSL_cleanse(server->rx.data + server->rx.len, held - server->rx.len);

		/* Tells the client why a logon was refused and gives up. */
		if (error != RDP_OK) {
			if (error == RDP_ERR_AUTH) {
				(void)rdp_credssp_send_error(
					&server->credssp, 0xC000006DU,
					credssp_send_raw_cb, server);
			}

			/* Reports why the logon stopped. */
			return error;
		}
	}

	/* Holds the bytes while the caller decides about the logon. */
	if (server->state == RDP_SRV_WAIT_CREDSSP_DECISION)
		return RDP_OK;

	/* Processes every complete TPKT or Fast-Path packet in rx. */
	for (;;) {
		/* Takes the next whole packet, if there is one. */
		consumed = 0U;
		error = rdp_stream_next_packet(&server->rx, &pkt, &consumed);
		if (error == RDP_ERR_SHORT)
			break;

		/* The framing is broken. */
		if (error != RDP_OK)
			return error;

		/* Delivers fast-path input and erases the packet. */
		if (pkt.is_fastpath != 0) {
			error = rdp_input_decode_events(
				pkt.payload, pkt.payload_len,
				pkt.event_count, &server->cb, server->user);
			held = server->rx.len;
			rdp_buf_consume(&server->rx, consumed);
			if (server->rx.data != NULL && held > server->rx.len)
				OPENSSL_cleanse(server->rx.data + server->rx.len, held - server->rx.len);

			/* Gives up on input that did not decode. */
			if (error != RDP_OK)
				return error;

			continue;
		}

		/* Handles a slow-path packet and erases it. */
		error = handle_tpkt_packet(server, pkt.payload, pkt.payload_len);
		held = server->rx.len;
		rdp_buf_consume(&server->rx, consumed);
		if (server->rx.data != NULL && held > server->rx.len)
			OPENSSL_cleanse(server->rx.data + server->rx.len, held - server->rx.len);

		/* Gives up on a packet that could not be handled. */
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: all complete packets processed. */
	return RDP_OK;
}

/*
 * Returns nonzero when the server is waiting for TLS handshake completion.
 */
int
rdp_server_needs_tls(
	const struct rdp_server *server)
{
	/* A missing server waits for nothing. */
	if (server == NULL)
		return 0;

	/* The handshake is awaited. */
	if (server->state == RDP_SRV_WAIT_TLS)
		return 1;

	/* It is not. */
	return 0;
}

/*
 * Returns nonzero when the server session is active and connected.
 */
int
rdp_server_is_connected(
	const struct rdp_server *server)
{
	/* A missing server has no session. */
	if (server == NULL)
		return 0;

	/* The session is up. */
	if (server->state == RDP_SRV_CONNECTED)
		return 1;

	/* It is not. */
	return 0;
}

/*
 * Returns nonzero when RDPEGFX capability negotiation is complete.
 */
int
rdp_server_is_gfx_ready(
	const struct rdp_server *server)
{
	/* A missing server has no graphics channel. */
	if (server == NULL)
		return 0;

	/* The session is up and its graphics are negotiated. */
	if (server->state == RDP_SRV_CONNECTED && server->gfx_ready != 0)
		return 1;

	/* Frames cannot be sent yet. */
	return 0;
}

/*
 * Approves client authentication and starts capability exchange.
 */
int
rdp_server_accept_auth(
	struct rdp_server *server)
{
	struct rdp_buf out;
	int error = RDP_OK;

	/* Refuses a missing server. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* A logon approved during CredSSP goes on to MCS. */
	if (server->state == RDP_SRV_WAIT_CREDSSP_DECISION) {
		server->credssp_authed = 1;
		server->state = RDP_SRV_WAIT_MCS_CONNECT_INIT;

		/* Succeeded: the logon is approved. */
		return RDP_OK;
	}

	/* Refuses an approval nothing asked for. */
	if (server->state != RDP_SRV_WAIT_AUTH_DECISION)
		return RDP_ERR_STATE;

	/* Sends LICENSE_ERROR_ALERT (STATUS_VALID_CLIENT). */
	rdp_buf_init(&out);
	error = rdp_sec_encode_license_valid(&out);
	if (error == RDP_OK)
		error = send_io_data(server, &out);

	/* Sends DemandActivePDU with server capabilities. */
	rdp_buf_clear(&out);
	if (error == RDP_OK) {
		error = rdp_sec_encode_demand_active(
			&out, RDP_SERVER_SHARE_ID, server->width,
			server->height, RDP_MCS_IO_CHANNEL);
	}

	/* Waits for the client's answer from before the PDU leaves. */
	if (error == RDP_OK) {
		server->state = RDP_SRV_WAIT_CONFIRM_ACTIVE;
		error = send_io_data(server, &out);
	}

	/* Frees the PDU and reports a failure. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: DemandActivePDU sent to client. */
	return RDP_OK;
}

/*
 * Rejects client authentication with error_info and disconnects.
 */
int
rdp_server_reject_auth(
	struct rdp_server *server,
	uint32_t error_info)
{
	struct rdp_buf out;
	int error = RDP_OK;

	/* Refuses a missing server. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* A logon rejected during CredSSP is answered there. */
	if (server->state == RDP_SRV_WAIT_CREDSSP_DECISION) {
		(void)rdp_credssp_send_error(&server->credssp, 0xC000006DU,
					     credssp_send_raw_cb, server);
		server->state = RDP_SRV_DISCONNECTED;
		if (server->cb.on_disconnect != NULL)
			server->cb.on_disconnect(server->user, error_info);

		/* Succeeded: client rejected and disconnected. */
		return RDP_OK;
	}

	/* Refuses a rejection nothing asked for. */
	if (server->state != RDP_SRV_WAIT_AUTH_DECISION)
		return RDP_ERR_STATE;

	/* Tells the client why, as far as that can still be sent. */
	rdp_buf_init(&out);
	error = rdp_sec_encode_share_data_error_info(&out, RDP_SERVER_SHARE_ID,
						     RDP_MCS_IO_CHANNEL,
						     error_info);
	if (error == RDP_OK)
		send_io_data(server, &out);

	/* Ends the session and tells the caller. */
	rdp_buf_free(&out);
	server->state = RDP_SRV_DISCONNECTED;
	if (server->cb.on_disconnect != NULL)
		server->cb.on_disconnect(server->user, error_info);

	/* Succeeded: client rejected and disconnected. */
	return RDP_OK;
}

/*
 * Disconnects an active server session with an error_info reason code.
 */
int
rdp_server_disconnect(
	struct rdp_server *server,
	uint32_t error_info)
{
	struct rdp_buf out;
	int error = RDP_OK;

	/* Refuses a missing server. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* A session that ended stays ended. */
	if (server->state == RDP_SRV_DISCONNECTED)
		return RDP_OK;

	/* Tells the client why once its session is far enough to hear it. */
	if (server->state >= RDP_SRV_WAIT_CONFIRM_ACTIVE) {
		rdp_buf_init(&out);
		error = rdp_sec_encode_share_data_error_info(
			&out, RDP_SERVER_SHARE_ID, RDP_MCS_IO_CHANNEL,
			error_info);
		if (error == RDP_OK)
			send_io_data(server, &out);

		/* Frees the PDU. */
		rdp_buf_free(&out);
	}

	/* Ends the session and tells the caller. */
	server->state = RDP_SRV_DISCONNECTED;
	if (server->cb.on_disconnect != NULL)
		server->cb.on_disconnect(server->user, error_info);

	/* Succeeded: server disconnected. */
	return RDP_OK;
}

/*
 * Sends an H.264 AVC420 or AVC444 frame over MS-RDPEGFX.
 */
int
rdp_server_send_avc_frame(
	struct rdp_server *server,
	uint16_t codec_id,
	const struct rdp_avc_stream *avc,
	uint32_t timestamp_ms,
	uint32_t *out_frame_id)
{
	struct rdp_buf gfx;
	uint32_t fid;
	int error = RDP_OK;

	/* Validates inputs. */
	if (server == NULL || avc == NULL)
		return RDP_ERR_INVAL;

	/* Frames can be sent only once the graphics channel is negotiated. */
	if (server->state != RDP_SRV_CONNECTED || server->gfx_ready == 0)
		return RDP_ERR_STATE;

	/* Takes the next frame id. */
	fid = server->next_frame_id++;
	rdp_buf_init(&gfx);

	/* Sends START_FRAME, WIRE_TO_SURFACE_1, and END_FRAME. */
	error = rdp_gfx_encode_start_frame(&gfx, timestamp_ms, fid);
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* The picture goes to surface 0. */
	rdp_buf_clear(&gfx);
	if (error == RDP_OK) {
		error = rdp_gfx_encode_wire_to_surface_avc(
			&gfx, 0U, codec_id, (uint16_t)server->width,
			(uint16_t)server->height, avc);
	}

	/* Sends the picture. */
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Closes the frame. */
	rdp_buf_clear(&gfx);
	if (error == RDP_OK)
		error = rdp_gfx_encode_end_frame(&gfx, fid);

	/* Sends the end of the frame. */
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Frees the message and reports a failure. */
	rdp_buf_free(&gfx);
	if (error != RDP_OK)
		return error;

	/* Records the frame as sent and names it to the caller. */
	server->last_sent_fid = fid;
	if (out_frame_id != NULL)
		*out_frame_id = fid;

	/* Succeeded: H.264 frame transmitted to client. */
	return RDP_OK;
}

/*
 * Updates the server graphics surface dimensions via MS-RDPEGFX.
 */
int
rdp_server_resize(
	struct rdp_server *server,
	uint32_t width,
	uint32_t height)
{
	struct rdp_buf gfx;
	int valid;
	int error = RDP_OK;

	/* Refuses a missing server and a size the protocol does not carry. */
	valid = rdp_dimensions_valid(width, height);
	if (server == NULL || valid == 0)
		return RDP_ERR_INVAL;

	/* Records the size; without graphics there is no surface to remake. */
	server->width = width;
	server->height = height;
	if (server->state != RDP_SRV_CONNECTED || server->gfx_ready == 0)
		return RDP_OK;

	/* Resets the client's graphics output to the new size. */
	rdp_buf_init(&gfx);
	error = rdp_gfx_encode_reset_graphics(&gfx, width, height);
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Deletes the old surface. */
	rdp_buf_clear(&gfx);
	if (error == RDP_OK)
		error = rdp_gfx_encode_delete_surface(&gfx, 0U);

	/* Sends the deletion. */
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Creates the surface anew. */
	rdp_buf_clear(&gfx);
	if (error == RDP_OK) {
		error = rdp_gfx_encode_create_surface(&gfx, 0U,
						      (uint16_t)width,
						      (uint16_t)height);
	}

	/* Sends the creation. */
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Maps the surface to the output. */
	rdp_buf_clear(&gfx);
	if (error == RDP_OK)
		error = rdp_gfx_encode_map_surface(&gfx, 0U);

	/* Sends the mapping. */
	if (error == RDP_OK)
		error = send_dynvc_msg(server, RDP_DYNVC_ID_GFX, &gfx);

	/* Frees the message and reports a failure. */
	rdp_buf_free(&gfx);
	if (error != RDP_OK)
		return error;

	/* Succeeded: RDPEGFX output surface resized. */
	return RDP_OK;
}

/*
 * Returns the number of graphics frames sent but not yet acknowledged.
 */
uint32_t
rdp_server_unacked_frames(
	const struct rdp_server *server)
{
	/* A missing server has sent nothing. */
	if (server == NULL)
		return 0U;

	/* A client that suspended acknowledgements is not waited for. */
	if (server->acks_suspended != 0)
		return 0U;

	/* Succeeded: the frames between the last sent and the last acknowledged. */
	return server->last_sent_fid - server->last_acked_fid;
}

/*
 * Records whether the caller holds text for the clipboard and offers it.
 */
int
rdp_server_clip_offer(
	struct rdp_server *server,
	int has_text)
{
	int error;

	/* Refuses a missing server; a session that ended has no one to tell. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (server->state == RDP_SRV_DISCONNECTED)
		return RDP_OK;

	/* Records the offer and lists it once the clipboard is ready. */
	error = rdp_clip_offer(&server->clip, has_text);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the offer is recorded. */
	return RDP_OK;
}

/*
 * Asks the client for its clipboard text, answered through on_clip_text.
 */
int
rdp_server_clip_request(
	struct rdp_server *server)
{
	int error;

	/* Refuses a missing server; a session that ended has no one to ask. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (server->state == RDP_SRV_DISCONNECTED)
		return RDP_OK;

	/* Asks for the client's text. */
	error = rdp_clip_request(&server->clip);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the request is out or nothing can be asked. */
	return RDP_OK;
}

/*
 * Answers the client's request for the clipboard text.
 */
int
rdp_server_clip_send(
	struct rdp_server *server,
	const char *text,
	size_t len)
{
	int error;

	/* Refuses a missing server; a session that ended has no one to answer. */
	if (server == NULL)
		return RDP_ERR_INVAL;

	/* There is nothing to do then. */
	if (server->state == RDP_SRV_DISCONNECTED)
		return RDP_OK;

	/* Answers the requests that wait. */
	error = rdp_clip_send(&server->clip, text, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: every waiting request has its answer. */
	return RDP_OK;
}

/*
 * Takes a fragment of the clipboard's channel.  A broken fragment only loses
 * its message: the clipboard never ends the connection.
 */
static int
handle_clip_data(
	struct rdp_server *s,
	const uint8_t *data,
	size_t len)
{
	const uint8_t *msg;
	size_t msg_len;
	int error;

	/* Gathers the message. */
	msg = NULL;
	msg_len = 0U;
	error = rdp_vc_reasm_feed(&s->clip_reasm, data, len, &msg, &msg_len);
	if (error != RDP_OK) {
		rdp_buf_wipe(&s->clip_reasm.buf);
		rdp_vc_reasm_reset(&s->clip_reasm);
		return RDP_OK;
	}

	/* Waits for the rest of a message. */
	if (msg == NULL)
		return RDP_OK;

	/* Takes it and erases it, as it may hold a password. */
	error = rdp_clip_feed(&s->clip, msg, msg_len, s->clip_reasm.cut);
	rdp_buf_wipe(&s->clip_reasm.buf);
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
	struct rdp_server *s;
	struct rdp_buf mcs;
	int error;

	/* Wraps the fragment in MCS SendDataIndication on the clipboard's channel. */
	s = (struct rdp_server *)ctx;
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, s->clip_channel, chunk, len);
	if (error == RDP_OK)
		error = send_mcs_dt(s, &mcs);

	/* Erases the wrapping, which holds clipboard text. */
	rdp_buf_wipe(&mcs);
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
	struct rdp_server *s;

	/* A caller that did not ask for the news is not told. */
	s = (struct rdp_server *)ctx;
	if (s->cb.on_clip_ready != NULL)
		s->cb.on_clip_ready(s->user);
}

/* Tells the caller whether the client holds text. */
static void
clip_offer(
	void *ctx,
	int has_text)
{
	struct rdp_server *s;

	/* A caller that did not ask for the news is not told. */
	s = (struct rdp_server *)ctx;
	if (s->cb.on_clip_offer != NULL)
		s->cb.on_clip_offer(s->user, has_text);
}

/* Hands the caller the text it asked for. */
static void
clip_text(
	void *ctx,
	const char *text,
	size_t len)
{
	struct rdp_server *s;

	/* A caller that takes no text ignores it. */
	s = (struct rdp_server *)ctx;
	if (s->cb.on_clip_text != NULL)
		s->cb.on_clip_text(s->user, text, len);
}

/* Asks the caller for its text; a caller that cannot give one refuses it. */
static void
clip_request(
	void *ctx)
{
	struct rdp_server *s;
	int error;

	/* The caller answers with rdp_server_clip_send. */
	s = (struct rdp_server *)ctx;
	if (s->cb.on_clip_request != NULL) {
		s->cb.on_clip_request(s->user);
		return;
	}

	/* Without the callback no answer would ever come; a transport that failed fails its next send too. */
	error = rdp_clip_send(&s->clip, NULL, 0U);
	UNUSED_PARAMETER(error);
}

/* Sends raw bytes through the caller's transport callback. */
static int
send_raw(
	struct rdp_server *s,
	const struct rdp_buf *buf)
{
	int rc;

	/* A negative answer is a transport failure. */
	rc = s->cb.send_bytes(s->user, buf->data, buf->len);
	if (rc < 0)
		return RDP_ERR_IO;

	/* Succeeded: the transport took the bytes. */
	return RDP_OK;
}

/* Wraps an MCS PDU in X.224 DT + TPKT and sends it. */
static int
send_mcs_dt(
	struct rdp_server *s,
	const struct rdp_buf *mcs)
{
	struct rdp_buf out;
	int error = RDP_OK;

	/* Wraps the PDU. */
	rdp_buf_init(&out);
	error = rdp_x224_encode_dt(&out, mcs->data, mcs->len);
	if (error != RDP_OK) {
		rdp_buf_free(&out);
		return error;
	}

	/* Sends it and frees the wrapping. */
	error = send_raw(s, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the PDU is out. */
	return RDP_OK;
}

/* Wraps a Share/Security PDU in MCS SendDataIndication on io_channel. */
static int
send_io_data(
	struct rdp_server *s,
	const struct rdp_buf *sec_pdu)
{
	struct rdp_buf mcs;
	int error = RDP_OK;

	/* Wraps the PDU. */
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL,
					     RDP_MCS_IO_CHANNEL,
					     sec_pdu->data, sec_pdu->len);
	if (error != RDP_OK) {
		rdp_buf_free(&mcs);
		return error;
	}

	/* Sends it and frees the wrapping. */
	error = send_mcs_dt(s, &mcs);
	rdp_buf_free(&mcs);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the PDU is out. */
	return RDP_OK;
}

/* Chunk callback sending one static virtual channel fragment on drdynvc. */
static int
send_dynvc_chunk_cb(
	void *ctx,
	const uint8_t *chunk,
	size_t len)
{
	struct rdp_server *s;
	struct rdp_buf mcs;
	int error = RDP_OK;

	/* Wraps the fragment in MCS SendDataIndication on drdynvc. */
	s = (struct rdp_server *)ctx;
	rdp_buf_init(&mcs);
	error = rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL,
					     s->drdynvc_channel, chunk,
					     len);
	if (error != RDP_OK) {
		rdp_buf_free(&mcs);
		return error;
	}

	/* Sends it and frees the wrapping. */
	error = send_mcs_dt(s, &mcs);
	rdp_buf_free(&mcs);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the fragment is out. */
	return RDP_OK;
}

/* Wraps a buffer in an uncompressed MS-RDPEGFX ZGFX segmented envelope. */
static int
wrap_zgfx_uncompressed(
	struct rdp_buf *out,
	const uint8_t *data,
	size_t len)
{
	size_t seg_count;
	size_t off;
	size_t chunk;
	int error = RDP_OK;

	/* A message that fits one segment takes the single form. */
	if (len <= 65535U) {
		error = rdp_buf_append_u8(out, 0xE0U);
		if (error != RDP_OK)
			return error;

		/* Says that the segment is not compressed. */
		error = rdp_buf_append_u8(out, 0x04U);
		if (error != RDP_OK)
			return error;

		/* Carries the whole message. */
		error = rdp_buf_append(out, data, len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the single segment is written. */
		return RDP_OK;
	}

	/* Refuses a message that needs more segments than the header counts. */
	seg_count = (len + 65534U) / 65535U;
	off = 0U;
	if (seg_count > 65535U)
		return RDP_ERR_INVAL;

	/* Writes the multipart descriptor. */
	error = rdp_buf_append_u8(out, 0xE1U);
	if (error != RDP_OK)
		return error;

	/* Counts the segments. */
	error = rdp_buf_append_u16_le(out, (uint16_t)seg_count);
	if (error != RDP_OK)
		return error;

	/* Gives the size of the whole message. */
	error = rdp_buf_append_u32_le(out, (uint32_t)len);
	if (error != RDP_OK)
		return error;

	/* Writes one uncompressed segment after another. */
	while (off < len) {
		chunk = len - off;
		if (chunk > 65535U)
			chunk = 65535U;

		/* The segment's size counts its header byte. */
		error = rdp_buf_append_u32_le(out, (uint32_t)(1U + chunk));
		if (error != RDP_OK)
			return error;

		/* Says that the segment is not compressed. */
		error = rdp_buf_append_u8(out, 0x04U);
		if (error != RDP_OK)
			return error;

		/* Carries its part of the message. */
		error = rdp_buf_append(out, data + off, chunk);
		if (error != RDP_OK)
			return error;

		/* Moves past what was written. */
		off += chunk;
	}

	/* Succeeded: every segment is written. */
	return RDP_OK;
}

/* Wraps payload in DYNVC_DATA and sends it chunked over drdynvc. */
static int
send_dynvc_msg(
	struct rdp_server *s,
	uint32_t chan_id,
	const struct rdp_buf *payload)
{
	struct rdp_buf zgfx;
	struct rdp_buf dyn;
	const uint8_t *msg_data;
	size_t msg_len;
	size_t off;
	size_t piece;
	size_t max_piece;
	int error = RDP_OK;

	/* Starts from the payload as it is. */
	rdp_buf_init(&zgfx);
	rdp_buf_init(&dyn);
	msg_data = payload->data;
	msg_len = payload->len;

	/* Graphics messages travel in a ZGFX envelope. */
	if (chan_id == RDP_DYNVC_ID_GFX) {
		error = wrap_zgfx_uncompressed(&zgfx, payload->data,
					       payload->len);
		if (error != RDP_OK) {
			rdp_buf_free(&zgfx);
			return error;
		}

		/* Sends the envelope in place of the payload. */
		msg_data = zgfx.data;
		msg_len = zgfx.len;
	}

	/* Sends a short message in one DATA PDU, a long one in several. */
	if (msg_len <= 1590U) {
		error = rdp_dynvc_encode_data(&dyn, chan_id, msg_data, msg_len);
		if (error == RDP_OK) {
			error = rdp_vc_send_chunked(send_dynvc_chunk_cb, s,
						    dyn.data, dyn.len);
		}
	} else {
		off = 0U;
		while (off < msg_len && error == RDP_OK) {
			/* The first PDU also carries the total length, so it holds less. */
			piece = msg_len - off;
			max_piece = (off == 0U) ? 1584U : 1590U;
			if (piece > max_piece)
				piece = max_piece;

			/* Encodes this piece as DATA_FIRST or DATA. */
			rdp_buf_clear(&dyn);
			if (off == 0U) {
				error = rdp_dynvc_encode_data_first(
					&dyn, chan_id, (uint32_t)msg_len,
					msg_data, piece);
			} else {
				error = rdp_dynvc_encode_data(
					&dyn, chan_id, msg_data + off, piece);
			}

			/* Sends it over the static channel. */
			if (error == RDP_OK) {
				error = rdp_vc_send_chunked(
					send_dynvc_chunk_cb, s,
					dyn.data, dyn.len);
			}

			/* Moves past the piece. */
			off += piece;
		}
	}

	/* Frees the buffers and reports a failure. */
	rdp_buf_free(&zgfx);
	rdp_buf_free(&dyn);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/* Dispatches a decoded TPKT payload to X.224 or MCS handlers. */
static int
handle_tpkt_packet(
	struct rdp_server *s,
	const uint8_t *tpdu,
	size_t len)
{
	struct rdp_x224_neg neg;
	const uint8_t *dt_pay;
	size_t dt_len;
	struct rdp_buf out;
	uint32_t selected;
	int error = RDP_OK;

	/* A session that ended takes nothing more. */
	if (s->state == RDP_SRV_DISCONNECTED)
		return RDP_ERR_STATE;

	/* Reads the X.224 header. */
	error = rdp_x224_decode(tpdu, len, &neg, &dt_pay, &dt_len);
	if (error != RDP_OK)
		return error;

	/* The first packet must be the Connection Request. */
	if (s->state == RDP_SRV_WAIT_X224_CR) {
		selected = 0U;
		if (neg.tpdu_code != 0xE0U)
			return RDP_ERR_UNSUPPORTED;

		/* Chooses NLA when it can be served, else TLS. */
		s->client_requested_protocols = neg.protocols;
		if ((neg.protocols & RDP_NEG_PROTO_HYBRID) != 0U &&
		    s->tls_pubkey != NULL && s->cb.on_ntlm_lookup != NULL) {
			selected = RDP_NEG_PROTO_HYBRID;
			s->use_credssp = 1;
		} else if ((neg.protocols & RDP_NEG_PROTO_SSL) != 0U) {
			selected = RDP_NEG_PROTO_SSL;
			s->use_credssp = 0;
		} else {
			return RDP_ERR_UNSUPPORTED;
		}

		/* Confirms the choice, waiting for TLS from before the confirm leaves. */
		rdp_buf_init(&out);
		error = rdp_x224_encode_cc(&out, selected);
		if (error == RDP_OK) {
			s->state = RDP_SRV_WAIT_TLS;
			error = send_raw(s, &out);
		}

		/* Frees the confirm and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Asks the caller to start TLS. */
		if (s->cb.on_tls_required != NULL)
			s->cb.on_tls_required(s->user);

		/* Succeeded: waiting for TLS. */
		return RDP_OK;
	}

	/* Every later packet is an X.224 data TPDU. */
	if (neg.tpdu_code != 0xF0U)
		return RDP_ERR_PROTO;

	/* Handles the MCS PDU it carries. */
	error = handle_mcs_pdu(s, dt_pay, dt_len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the packet is handled. */
	return RDP_OK;
}

/* Processes an incoming MCS PDU on the server. */
static int
handle_mcs_pdu(
	struct rdp_server *s,
	const uint8_t *data,
	size_t len)
{
	struct rdp_mcs_connect_info ci;
	struct rdp_mcs_pdu pdu;
	struct rdp_buf out;
	const uint8_t *vc_msg;
	size_t vc_len;
	int valid;
	int error = RDP_OK;

	/* Takes the Connect-Initial: the client's channels and desktop size. */
	if (s->state == RDP_SRV_WAIT_MCS_CONNECT_INIT) {
		error = rdp_mcs_decode_connect_initial(data, len, &ci);
		if (error != RDP_OK)
			return error;

		/* Records whether drdynvc was asked for, and which channel it is. */
		s->has_drdynvc = ci.has_drdynvc;
		s->drdynvc_channel = ci.has_drdynvc ? ci.drdynvc_channel : 0U;

		/* The clipboard is served only when configured and asked for. */
		s->clip_channel = 0U;
		if ((s->channels & RDP_CHANNEL_CLIPBOARD) != 0U && ci.has_cliprdr != 0)
			s->clip_channel = ci.cliprdr_channel;

		/* Adopts the client's desktop size, refusing one out of range. */
		if (ci.width != 0U || ci.height != 0U) {
			valid = rdp_dimensions_valid(ci.width, ci.height);
			if (valid == 0) {
				s->state = RDP_SRV_DISCONNECTED;
				return RDP_ERR_PROTO;
			}

			/* Adopts it. */
			s->width = ci.width;
			s->height = ci.height;
		}

		/* Answers with the Connect-Response. */
		rdp_buf_init(&out);
		error = rdp_mcs_encode_connect_response(
			&out, (uint16_t)ci.channel_count,
			s->client_requested_protocols);
		if (error == RDP_OK) {
			s->state = RDP_SRV_WAIT_ERECT_DOMAIN;
			error = send_mcs_dt(s, &out);
		}

		/* Frees the response and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: waiting for the Erect Domain Request. */
		return RDP_OK;
	}

	/* Every later PDU is a domain PDU. */
	error = rdp_mcs_decode_pdu(data, len, &pdu);
	if (error != RDP_OK)
		return error;

	/* A Disconnect Provider Ultimatum ends the session. */
	if (pdu.choice == 8U) {
		s->state = RDP_SRV_DISCONNECTED;
		if (s->cb.on_disconnect != NULL)
			s->cb.on_disconnect(s->user, 0U);

		/* Succeeded: the client left. */
		return RDP_OK;
	}

	/* Erect Domain Request: the client attaches a user next. */
	if (s->state == RDP_SRV_WAIT_ERECT_DOMAIN && pdu.choice == 1U) {
		s->state = RDP_SRV_WAIT_ATTACH_USER;
		return RDP_OK;
	}

	/* Attach User Request: confirms the user id. */
	if (s->state == RDP_SRV_WAIT_ATTACH_USER && pdu.choice == 10U) {
		rdp_buf_init(&out);
		error = rdp_mcs_encode_attach_user_confirm(&out, s->user_id);
		if (error == RDP_OK) {
			s->state = RDP_SRV_WAIT_JOIN_CHANNELS;
			error = send_mcs_dt(s, &out);
		}

		/* Frees the confirm and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: waiting for the channel joins. */
		return RDP_OK;
	}

	/* Channel Join Request: notes which channel the client joined. */
	if (s->state == RDP_SRV_WAIT_JOIN_CHANNELS && pdu.choice == 14U) {
		if (pdu.channel_id == RDP_MCS_IO_CHANNEL)
			s->io_joined = 1;
		else if (pdu.channel_id == s->user_id)
			s->user_joined = 1;
		else if (s->has_drdynvc != 0 &&
			 pdu.channel_id == s->drdynvc_channel)
			s->dynvc_joined = 1;
		else if (s->clip_channel != 0U && pdu.channel_id == s->clip_channel)
			s->clip_joined = 1;

		/* Confirms the join. */
		rdp_buf_init(&out);
		error = rdp_mcs_encode_channel_join_confirm(&out, pdu.user_id,
							    pdu.channel_id);
		if (error == RDP_OK)
			error = send_mcs_dt(s, &out);

		/* Waits for the logon once every needed channel is joined. */
		rdp_buf_free(&out);
		if (s->io_joined != 0 && s->user_joined != 0 &&
		    (s->has_drdynvc == 0 || s->dynvc_joined != 0) &&
		    (s->clip_channel == 0U || s->clip_joined != 0)) {
			s->state = RDP_SRV_WAIT_INFO_PKT;
		}

		/* Reports a failed confirm. */
		if (error != RDP_OK)
			return error;

		/* Succeeded: the join is confirmed. */
		return RDP_OK;
	}

	/* Only Send Data Requests carry anything else of use. */
	if (pdu.choice != 25U)
		return RDP_OK;

	/* The I/O channel carries the session's own PDUs. */
	if (pdu.channel_id == RDP_MCS_IO_CHANNEL) {
		error = handle_io_pdu(s, pdu.payload, pdu.payload_len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the PDU is handled. */
		return RDP_OK;
	}

	/* The clipboard's messages are taken once the session is up. */
	if (s->clip_channel != 0U && pdu.channel_id == s->clip_channel) {
		if (s->state != RDP_SRV_CONNECTED)
			return RDP_OK;

		/* Takes the fragment. */
		error = handle_clip_data(s, pdu.payload, pdu.payload_len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the fragment is taken. */
		return RDP_OK;
	}

	/* Reassembles drdynvc messages; other channels are ignored. */
	if (s->has_drdynvc != 0 && pdu.channel_id == s->drdynvc_channel) {
		vc_msg = NULL;
		vc_len = 0U;
		error = rdp_vc_reasm_feed(&s->vc_reasm, pdu.payload,
					  pdu.payload_len, &vc_msg, &vc_len);
		if (error != RDP_OK)
			return error;

		/* Handles a message once it is whole. */
		if (vc_msg != NULL) {
			error = handle_dynvc_pdu(s, vc_msg, vc_len);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: the PDU is handled. */
	return RDP_OK;
}

/* Processes a TS_INFO_PACKET, ConfirmActivePDU, or Share Data PDU. */
static int
handle_io_pdu(
	struct rdp_server *s,
	const uint8_t *data,
	size_t len)
{
	struct rdp_sec_info info;
	struct rdp_active_pdu act;
	struct rdp_buf out;
	uint16_t pdu_type;
	uint8_t pdu_type2;
	uint32_t share_id;
	const uint8_t *body;
	size_t body_len;
	int valid;
	int error = RDP_OK;

	/* Takes the logon information and erases it after use. */
	if (s->state == RDP_SRV_WAIT_INFO_PKT) {
		memset(&info, 0, sizeof(info));
		error = rdp_sec_decode_info_pkt(data, len, &info);
		if (error != RDP_OK) {
			OPENSSL_cleanse(&info, sizeof(info));
			return error;
		}

		/* Lets the caller decide unless CredSSP already logged the user on. */
		s->state = RDP_SRV_WAIT_AUTH_DECISION;
		if (s->credssp_authed == 0 && s->cb.on_auth_request != NULL) {
			s->cb.on_auth_request(s->user, info.domain,
					      info.user_name, info.password);
			OPENSSL_cleanse(&info, sizeof(info));
			return RDP_OK;
		}

		/* Approves it here. */
		OPENSSL_cleanse(&info, sizeof(info));
		error = rdp_server_accept_auth(s);
		if (error != RDP_OK)
			return error;

		/* Succeeded: capability exchange started. */
		return RDP_OK;
	}

	/* Takes ConfirmActive, refusing a desktop size out of range. */
	if (s->state == RDP_SRV_WAIT_CONFIRM_ACTIVE) {
		error = rdp_sec_decode_active_pdu(data, len,
						  RDP_PDUTYPE_CONFIRMACTIVE,
						  &act);
		if (error != RDP_OK)
			return error;

		/* Checks the size the client confirmed, if it gave one. */
		if (act.width != 0U || act.height != 0U) {
			valid = rdp_dimensions_valid(act.width, act.height);
			if (valid == 0) {
				s->state = RDP_SRV_DISCONNECTED;
				return RDP_ERR_PROTO;
			}
		}

		/* Succeeded: waiting for the finalization PDUs. */
		s->state = RDP_SRV_WAIT_FINALIZE;
		return RDP_OK;
	}

	/* Everything else is a Share Data PDU. */
	error = rdp_sec_decode_share_hdr(data, len, &pdu_type, &pdu_type2,
					 &share_id, &body, &body_len);
	if (error != RDP_OK)
		return error;

	/* Only its types matter here. */
	UNUSED_PARAMETER(share_id);
	UNUSED_PARAMETER(body);
	UNUSED_PARAMETER(body_len);

	/* The Font List completes the client's finalization. */
	if (s->state == RDP_SRV_WAIT_FINALIZE &&
	    pdu_type == RDP_PDUTYPE_DATAPDU &&
	    pdu_type2 == RDP_PDUTYPE2_FONTLIST) {
		/* Sends Synchronize. */
		rdp_buf_init(&out);
		error = rdp_sec_encode_share_data_sync(&out, RDP_SERVER_SHARE_ID,
						       RDP_MCS_IO_CHANNEL,
						       s->user_id);
		if (error == RDP_OK)
			error = send_io_data(s, &out);

		/* Encodes Control Cooperate. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_sec_encode_share_data_control(
				&out, RDP_SERVER_SHARE_ID, RDP_MCS_IO_CHANNEL,
				RDP_CTRLACTION_COOPERATE, 0U, 0U);
		}

		/* Sends it. */
		if (error == RDP_OK)
			error = send_io_data(s, &out);

		/* Encodes Control Granted Control. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_sec_encode_share_data_control(
				&out, RDP_SERVER_SHARE_ID, RDP_MCS_IO_CHANNEL,
				RDP_CTRLACTION_GRANTED_CONTROL, s->user_id,
				0x03EAU);
		}

		/* Sends it. */
		if (error == RDP_OK)
			error = send_io_data(s, &out);

		/* Encodes the Font Map. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_sec_encode_share_data_fontmap(
				&out, RDP_SERVER_SHARE_ID, RDP_MCS_IO_CHANNEL);
		}

		/* Sends it. */
		if (error == RDP_OK)
			error = send_io_data(s, &out);

		/* Opens dynamic channels with a client that has drdynvc. */
		if (error == RDP_OK && s->has_drdynvc != 0) {
			rdp_buf_clear(&out);
			error = rdp_dynvc_encode_caps(&out, 2U);
			if (error == RDP_OK) {
				error = rdp_vc_send_chunked(send_dynvc_chunk_cb,
							    s, out.data,
							    out.len);
			}
		}

		/* Frees the last PDU. */
		rdp_buf_free(&out);

		/* The clipboard of a client that asked for it starts with the session. */
		if (error == RDP_OK && s->clip_channel != 0U)
			error = rdp_clip_start(&s->clip);

		/* Gives up when any of this failed. */
		if (error != RDP_OK)
			return error;

		/* The session is up; tells the caller. */
		s->state = RDP_SRV_CONNECTED;
		if (s->cb.on_connected != NULL)
			s->cb.on_connected(s->user, s->width, s->height);

		/* Succeeded: connected. */
		return RDP_OK;
	}

	/* Succeeded: other data PDUs are ignored. */
	return RDP_OK;
}

/* Processes a reassembled DRDYNVC PDU on the server. */
static int
handle_dynvc_pdu(
	struct rdp_server *s,
	const uint8_t *data,
	size_t len)
{
	struct rdp_dynvc_msg msg;
	struct rdp_buf out;
	const uint8_t *sdata;
	size_t slen;
	uint32_t rw;
	uint32_t rh;
	int valid;
	int error = RDP_OK;

	/* Decodes the message as the server's side of the channel. */
	error = rdp_dynvc_decode(data, len, RDP_DYNVC_AT_SERVER, &msg);
	if (error != RDP_OK)
		return error;

	/* Capabilities Response: asks to create the two channels. */
	if (msg.cmd == 0x05U) {
		rdp_buf_init(&out);
		error = rdp_dynvc_encode_create_req(&out, RDP_DYNVC_ID_GFX,
						    RDP_DYNVC_NAME_GFX);
		if (error == RDP_OK) {
			error = rdp_vc_send_chunked(send_dynvc_chunk_cb, s,
						    out.data, out.len);
		}

		/* Encodes the display control channel's request. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_dynvc_encode_create_req(
				&out, RDP_DYNVC_ID_DISP, RDP_DYNVC_NAME_DISP);
		}

		/* Sends it. */
		if (error == RDP_OK) {
			error = rdp_vc_send_chunked(send_dynvc_chunk_cb, s,
						    out.data, out.len);
		}

		/* Frees the requests and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: both channels are asked for. */
		return RDP_OK;
	}

	/* Create Response: notes the channel that opened. */
	if (msg.cmd == 0x01U) {
		if (msg.creation_status != 0U)
			return RDP_OK;

		/* The display control channel starts with the server's capabilities. */
		if (msg.channel_id == RDP_DYNVC_ID_GFX) {
			s->gfx_open = 1;
		} else if (msg.channel_id == RDP_DYNVC_ID_DISP) {
			s->disp_open = 1;
			rdp_buf_init(&out);
			error = rdp_disp_encode_caps(&out);
			if (error == RDP_OK)
				error = send_dynvc_msg(s, RDP_DYNVC_ID_DISP, &out);

			/* Frees the capabilities and reports a failure. */
			rdp_buf_free(&out);
			if (error != RDP_OK)
				return error;

			/* Succeeded: the capabilities are out. */
			return RDP_OK;
		}

		/* Succeeded: the channel is noted. */
		return RDP_OK;
	}

	/* DATA_FIRST and DATA: reassemble the channel's message. */
	if (msg.cmd == 0x02U || msg.cmd == 0x03U) {
		if (msg.channel_id == RDP_DYNVC_ID_GFX) {
			sdata = NULL;
			slen = 0U;
			error = rdp_dynvc_stream_feed(&s->gfx_stream, &msg,
						      &sdata, &slen);
			if (error != RDP_OK)
				return error;

			/* Handles a graphics message once it is whole. */
			if (sdata != NULL) {
				error = handle_gfx_pdu(s, sdata, slen);
				if (error != RDP_OK)
					return error;
			}
		} else if (msg.channel_id == RDP_DYNVC_ID_DISP) {
			sdata = NULL;
			slen = 0U;
			error = rdp_dynvc_stream_feed(&s->disp_stream, &msg,
						      &sdata, &slen);
			if (error != RDP_OK)
				return error;

			/* Takes a whole monitor layout as a request to resize. */
			if (sdata != NULL) {
				error = rdp_disp_decode_monitor_layout(
					sdata, slen, &rw, &rh);
				valid = 0;
				if (error == RDP_OK)
					valid = rdp_dimensions_valid(rw, rh);

				/* A layout that cannot be served ends the session. */
				if (error != RDP_OK || valid == 0) {
					s->state = RDP_SRV_DISCONNECTED;
					return RDP_ERR_PROTO;
				}

				/* Tells the caller the size asked for. */
				if (s->cb.on_resize != NULL)
					s->cb.on_resize(s->user, rw, rh);
			}
		}
	}

	/* Succeeded: the message is handled. */
	return RDP_OK;
}

/* Processes an MS-RDPEGFX PDU received from the client. */
static int
handle_gfx_pdu(
	struct rdp_server *s,
	const uint8_t *data,
	size_t len)
{
	uint16_t cmd_id;
	const uint8_t *body;
	size_t body_len;
	uint32_t ver;
	uint32_t cflags;
	uint32_t qdepth;
	uint32_t fid;
	uint32_t total;
	struct rdp_buf out;
	int past_suspend;
	int past_sent;
	int past_acked;
	int error = RDP_OK;

	/* Reads the command header. */
	error = rdp_gfx_decode_header(data, len, &cmd_id, &body, &body_len);
	if (error != RDP_OK)
		return error;

	/* Capabilities Advertise: confirms one and builds the surface. */
	if (cmd_id == RDPGFX_CMD_CAPS_ADVERTISE) {
		cflags = 0U;
		error = rdp_gfx_decode_caps_advertise(body, body_len, &ver,
						      &cflags);
		if (error != RDP_OK)
			return error;

		/* Confirms the capability set. */
		rdp_buf_init(&out);
		error = rdp_gfx_encode_caps_confirm(&out, ver, cflags);
		if (error == RDP_OK)
			error = send_dynvc_msg(s, RDP_DYNVC_ID_GFX, &out);

		/* Sets the graphics output to the desktop's size. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_gfx_encode_reset_graphics(&out, s->width,
							      s->height);
		}

		/* Sends it. */
		if (error == RDP_OK)
			error = send_dynvc_msg(s, RDP_DYNVC_ID_GFX, &out);

		/* Creates surface 0. */
		rdp_buf_clear(&out);
		if (error == RDP_OK) {
			error = rdp_gfx_encode_create_surface(
				&out, 0U, (uint16_t)s->width,
				(uint16_t)s->height);
		}

		/* Sends the creation. */
		if (error == RDP_OK)
			error = send_dynvc_msg(s, RDP_DYNVC_ID_GFX, &out);

		/* Maps it to the output. */
		rdp_buf_clear(&out);
		if (error == RDP_OK)
			error = rdp_gfx_encode_map_surface(&out, 0U);

		/* Sends the mapping. */
		if (error == RDP_OK)
			error = send_dynvc_msg(s, RDP_DYNVC_ID_GFX, &out);

		/* Frees the message and reports a failure. */
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Frames may flow, with none waiting to be acknowledged. */
		s->gfx_ready = 1;
		s->last_acked_fid = s->last_sent_fid;
		s->acks_suspended = 0;

		/* Succeeded: graphics negotiated. */
		return RDP_OK;
	}

	/* Frame Acknowledge: tracks which frames the client has shown. */
	if (cmd_id == RDPGFX_CMD_FRAME_ACKNOWLEDGE) {
		error = rdp_gfx_decode_frame_ack(body, body_len, &qdepth, &fid,
						 &total);
		if (error != RDP_OK)
			return error;

		/* A suspension holds until a later frame is acknowledged. */
		past_suspend = fid_newer(fid, s->suspend_fid);
		if (qdepth == RDPGFX_SUSPEND_FRAME_ACK) {
			s->acks_suspended = 1;
			s->suspend_fid = fid;
		} else if (s->acks_suspended == 0 || past_suspend != 0) {
			s->acks_suspended = 0;

			/* Never counts past what was sent, and never goes back. */
			past_sent = fid_newer(fid, s->last_sent_fid);
			past_acked = fid_newer(fid, s->last_acked_fid);
			if (past_sent != 0)
				s->last_acked_fid = s->last_sent_fid;
			else if (past_acked != 0)
				s->last_acked_fid = fid;
		}

		/* Passes the news to the caller. */
		if (s->cb.on_frame_ack != NULL)
			s->cb.on_frame_ack(s->user, fid, qdepth, total);

		/* Succeeded: the acknowledgement is recorded. */
		return RDP_OK;
	}

	/* Succeeded: other commands are ignored. */
	return RDP_OK;
}
