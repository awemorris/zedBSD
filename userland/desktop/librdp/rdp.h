/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Public interface for the I/O-independent RDP protocol core.
 */

#ifndef LIBRDP_RDP_H
#define LIBRDP_RDP_H

#include <stddef.h>
#include <stdint.h>

/* Channels beyond the desktop's own that rdp_client_config.channels asks for. */
#define RDP_CHANNEL_CLIPBOARD		0x00000001U
#define RDP_CHANNEL_AUDIO		0x00000002U

/*
 * The longest text (UTF-8 bytes) rdp_client_clip_send and
 * rdp_server_clip_send take.  A text whose UTF-16 form, with CR LF line ends,
 * does not fit one 8 MiB message is refused too.
 */
#define RDP_CLIP_TEXT_MAX		(4U * 1024U * 1024U)

/* Default TCP port for RDP connections. */
#define RDP_DEFAULT_PORT		3389U

/* Permitted desktop width and height range in pixels. */
#define RDP_MIN_DIMENSION		1U
#define RDP_MAX_DIMENSION		8192U

/* Return codes shared by all librdp entry points. */
#define RDP_OK				0
#define RDP_ERR_INVAL			(-1)
#define RDP_ERR_NOMEM			(-2)
#define RDP_ERR_PROTO			(-3)
#define RDP_ERR_STATE			(-4)
#define RDP_ERR_SHORT			(-5)
#define RDP_ERR_UNSUPPORTED		(-6)
#define RDP_ERR_IO			(-7)
#define RDP_ERR_AUTH			(-8)

/* Negotiation protocol flags from MS-RDPBCGR. */
#define RDP_NEG_PROTO_RDP		0x00000000U
#define RDP_NEG_PROTO_SSL		0x00000001U
#define RDP_NEG_PROTO_HYBRID		0x00000002U
#define RDP_NEG_PROTO_HYBRID_EX		0x00000008U

/* Client security policy modes for rdp_client_config.security. */
#define RDP_SECURITY_TLS		0U	/* TLS alone, as before */
#define RDP_SECURITY_NLA_OR_TLS		1U	/* network level authentication when the server has it */
#define RDP_SECURITY_NLA		2U	/* network level authentication only */

/*
 * High-level protocol failure categories reported by rdp_client_failure().
 */
enum rdp_failure_kind {
	RDP_FAIL_NONE,
	RDP_FAIL_NEGOTIATION,
	RDP_FAIL_CREDSSP_VERSION,
	RDP_FAIL_SERVER_KEY,
	RDP_FAIL_SIGN_IN,
	RDP_FAIL_ACCESS,
	RDP_FAIL_LICENSE,
	RDP_FAIL_GRAPHICS,
	RDP_FAIL_PROTOCOL
};

/*
 * First protocol failure recorded by the client, together with its wire code.
 */
struct rdp_failure {
	enum rdp_failure_kind kind;
	uint32_t code;
};

/* Graphics pipeline codec identifiers from MS-RDPEGFX. */
#define RDP_GFX_CODEC_AVC420		0x000BU
#define RDP_GFX_CODEC_AVC444		0x000EU

/* AVC444 encoding mode values carried in the LC field. */
#define RDP_AVC444_MODE_LUMA_CHROMA	0U
#define RDP_AVC444_MODE_LUMA_ONLY	1U
#define RDP_AVC444_MODE_CHROMA_ONLY	2U

/* Fast-path keyboard event flags from MS-RDPBCGR. */
#define RDP_KBD_FLAG_RELEASE		0x01U
#define RDP_KBD_FLAG_EXTENDED		0x02U
#define RDP_KBD_FLAG_EXTENDED1		0x04U

/* Fast-path mouse pointer flags from MS-RDPBCGR. */
#define RDP_PTR_FLAG_WHEEL_ROTATION	0x01FFU
#define RDP_PTR_FLAG_WHEEL_NEGATIVE	0x0100U
#define RDP_PTR_FLAG_WHEEL		0x0200U
#define RDP_PTR_FLAG_HWHEEL		0x0400U
#define RDP_PTR_FLAG_MOVE		0x0800U
#define RDP_PTR_FLAG_BUTTON1		0x1000U
#define RDP_PTR_FLAG_BUTTON2		0x2000U
#define RDP_PTR_FLAG_BUTTON3		0x4000U
#define RDP_PTR_FLAG_DOWN		0x8000U

/* Fast-path keyboard indicator sync flags. */
#define RDP_SYNC_SCROLL_LOCK		0x01U
#define RDP_SYNC_NUM_LOCK		0x02U
#define RDP_SYNC_CAPS_LOCK		0x04U
#define RDP_SYNC_KANA_LOCK		0x08U

/*
 * One inclusive-exclusive dirty rectangle in a graphics frame.
 *
 * The graphics pipeline pairs each rectangle with a quantizer entry so
 * the decoder or encoder can track per-region quality.
 */
struct rdp_avc_rect {
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
};

/*
 * Quantization and quality metadata for one AVC420 region rectangle.
 */
struct rdp_avc_quant {
	uint8_t qp;
	uint8_t quality;
};

/*
 * One H.264 Annex-B layer inside an AVC420 or AVC444 graphics frame.
 *
 * For AVC420 only the luma layer is populated; for AVC444 both luma and
 * chroma layers may be present depending on avc444_mode.
 */
struct rdp_avc_layer {
	uint32_t rect_count;
	const struct rdp_avc_rect *rects;
	const struct rdp_avc_quant *quants;
	const uint8_t *data;
	size_t data_len;
};

/*
 * Decoded or outgoing H.264 graphics payload for one RDPEGFX frame.
 */
struct rdp_avc_stream {
	struct rdp_avc_layer luma;
	struct rdp_avc_layer chroma;
	uint8_t avc444_mode;
};

/*
 * Event and transport callbacks supplied by the caller.
 *
 * send_bytes is mandatory; all other callbacks are optional.
 */
struct rdp_callbacks {
	int (*send_bytes)(void *user, const uint8_t *data, size_t len);
	void (*on_tls_required)(void *user);
	void (*on_connected)(void *user, uint32_t width, uint32_t height);
	void (*on_avc_frame)(void *user, uint32_t frame_id, uint16_t codec_id,
			     const struct rdp_avc_stream *avc);
	void (*on_frame_ack)(void *user, uint32_t frame_id,
			     uint32_t queue_depth, uint32_t total_decoded);
	void (*on_resize)(void *user, uint32_t width, uint32_t height);
	void (*on_input_key)(void *user, uint16_t scancode, uint16_t flags);
	void (*on_input_unicode)(void *user, uint16_t codepoint,
				 uint16_t flags);
	void (*on_input_mouse)(void *user, uint16_t flags, uint16_t x,
			       uint16_t y);
	void (*on_input_sync)(void *user, uint32_t toggle_flags);
	void (*on_auth_request)(void *user, const char *domain,
				const char *user_name, const char *password);
	int (*on_ntlm_lookup)(void *user, const char *domain,
			      const char *user_name, uint8_t out_nt_hash[16]);
	void (*on_disconnect)(void *user, uint32_t error_info);
	/*
	 * Setting on_gfx_frame makes the client keep the whole picture itself:
	 * on_avc_frame is not called then, and the client acknowledges frames.
	 * Each int callback returns RDP_OK or an error that ends the connection.
	 */
	int (*on_gfx_avc)(void *user, uint16_t surface_id, const uint8_t *data, size_t len,
			  uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
	void (*on_gfx_avc_release)(void *user, uint16_t surface_id);
	int (*on_gfx_frame)(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride,
			    uint32_t width, uint32_t height);
	/*
	 * The clipboard, for both sides: a client that asked for
	 * RDP_CHANNEL_CLIPBOARD, and a server configured with it.
	 */
	/* The clipboard is in use. */
	void (*on_clip_ready)(void *user);
	/* The other side's clipboard changed; has_text tells whether it holds text. */
	void (*on_clip_offer)(void *user, int has_text);
	/* The answer to the clip request: UTF-8 with \n line ends, or NULL when there is none. */
	void (*on_clip_text)(void *user, const char *text, size_t len);
	/* The other side asks for the text offered; answer with the clip send function. */
	void (*on_clip_request)(void *user);
	/* The sound of a client that asked for RDP_CHANNEL_AUDIO: signed 16 bit little-endian frames, interleaved. */
	void (*on_audio_format)(void *user, uint32_t rate, uint32_t channels);
	/* A block to play; once played it is confirmed with rdp_client_audio_confirm. */
	void (*on_audio_data)(void *user, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
	/* The sound that on_audio_format started is over. */
	void (*on_audio_close)(void *user);
};

/*
 * Client connection parameters passed to rdp_client_connect().
 */
struct rdp_client_config {
	uint32_t width;
	uint32_t height;
	const char *domain;
	const char *user_name;
	const char *password;
	const char *client_name;
	uint32_t security;
	const char *server_name;	/* for the name of the service in the sign-in; NULL is empty */
	uint32_t keyboard_layout;	/* 0 is 0x409 */
	uint32_t channels;		/* RDP_CHANNEL_*; 0 asks for none */
};

/*
 * Server configuration passed to rdp_server_create().
 */
struct rdp_server_config {
	uint32_t width;
	uint32_t height;
	const uint8_t *tls_cert_der;
	size_t tls_cert_der_len;
	uint32_t channels;		/* RDP_CHANNEL_CLIPBOARD to serve the clipboard; 0 serves none */
};

struct rdp_client;
struct rdp_server;

/* The bitmap codecs that rdp_client_statistics counts. */
enum rdp_codec_count {
	RDP_COUNT_RAW,
	RDP_COUNT_RFX,
	RDP_COUNT_CLEAR,
	RDP_COUNT_PLANAR,
	RDP_COUNT_AVC420,
	RDP_COUNT_CODECS
};

/* Numbers that describe a client's connection; none of them comes from a name or a picture. */
struct rdp_client_statistics {
	uint32_t credssp_version;	/* the server's, or 0 without NLA */
	uint32_t caps_version;		/* of the graphics, or 0 */
	uint32_t output_width;
	uint32_t output_height;
	uint32_t surface_width;		/* of the surface created last */
	uint32_t surface_height;
	uint32_t surfaces_created;
	uint32_t channels_opened;
	uint32_t channels_refused;
	uint64_t frames;
	uint64_t pictures[RDP_COUNT_CODECS];
	uint64_t pixels[RDP_COUNT_CODECS];
};

/* Fills in the numbers of the connection so far. */
void rdp_client_statistics(const struct rdp_client *client,
			   struct rdp_client_statistics *statistics);

/* Client lifecycle and I/O entry points. */
struct rdp_client *rdp_client_create(const struct rdp_callbacks *cb,
				     void *user);
void rdp_client_destroy(struct rdp_client *client);
int rdp_client_connect(struct rdp_client *client,
		       const struct rdp_client_config *cfg);
/* The server's certificate's public key, given before rdp_client_tls_established when NLA may be chosen. */
int rdp_client_set_server_key(struct rdp_client *client,
			      const uint8_t *certificate, size_t len);
int rdp_client_tls_established(struct rdp_client *client);
int rdp_client_feed(struct rdp_client *client, const uint8_t *data,
		    size_t len);
int rdp_client_needs_tls(const struct rdp_client *client);
/* Nonzero while the session is up, a reactivation included. */
int rdp_client_is_connected(const struct rdp_client *client);
/* Nonzero while input is taken: connected and not reactivating. */
int rdp_client_is_ready(const struct rdp_client *client);
int rdp_client_refusal(const struct rdp_client *client, uint32_t *code);
/* The protocol the server chose, valid from on_tls_required on. */
uint32_t rdp_client_selected_protocol(const struct rdp_client *client);
/* The first failure that this side found. */
void rdp_client_failure(const struct rdp_client *client,
			struct rdp_failure *failure);
int rdp_client_credentials_sent(const struct rdp_client *client);
/* Returns 1 once the server has agreed to the graphics that on_gfx_frame needs. */
int rdp_client_has_graphics(const struct rdp_client *client);
/* During on_gfx_frame, the bounding rectangle of what changed (right and bottom outside it); 0 when nothing did. */
int rdp_client_frame_damage(const struct rdp_client *client, uint32_t *left, uint32_t *top,
			    uint32_t *right, uint32_t *bottom);
int rdp_client_disconnect(struct rdp_client *client);

/* Client input, acknowledgement, and resize requests. */
int rdp_client_send_key(struct rdp_client *client, uint16_t scancode,
			uint16_t flags);
int rdp_client_send_unicode(struct rdp_client *client, uint16_t codepoint,
			    uint16_t flags);
int rdp_client_send_mouse(struct rdp_client *client, uint16_t flags,
			  uint16_t x, uint16_t y);
int rdp_client_send_sync(struct rdp_client *client, uint32_t toggle_flags);
int rdp_client_send_frame_ack(struct rdp_client *client, uint32_t frame_id,
			      uint32_t queue_depth);
int rdp_client_request_resize(struct rdp_client *client, uint32_t width,
			      uint32_t height);

/*
 * The text clipboard.  Without one, or before it is ready, each returns RDP_OK
 * and does nothing but remember what is offered; only a failed send is an error.
 */
int rdp_client_clip_offer(struct rdp_client *client, int has_text);
int rdp_client_clip_request(struct rdp_client *client);
/* Answers on_clip_request with UTF-8 of len bytes; NULL, or too long a text, says there is none. */
int rdp_client_clip_send(struct rdp_client *client, const char *text, size_t len);

/* Tells the server a block of on_audio_data was played; stamp is the block's plus the milliseconds since it came. */
int rdp_client_audio_confirm(struct rdp_client *client, uint16_t stamp, uint8_t block);

/* Server lifecycle and I/O entry points. */
struct rdp_server *rdp_server_create(const struct rdp_callbacks *cb,
				     void *user,
				     const struct rdp_server_config *cfg);
void rdp_server_destroy(struct rdp_server *server);
int rdp_server_tls_established(struct rdp_server *server);
int rdp_server_feed(struct rdp_server *server, const uint8_t *data,
		    size_t len);
int rdp_server_needs_tls(const struct rdp_server *server);
int rdp_server_is_connected(const struct rdp_server *server);
int rdp_server_is_gfx_ready(const struct rdp_server *server);
int rdp_server_accept_auth(struct rdp_server *server);
int rdp_server_reject_auth(struct rdp_server *server, uint32_t error_info);
int rdp_server_disconnect(struct rdp_server *server, uint32_t error_info);

/* Server graphics output and flow-control queries. */
int rdp_server_send_avc_frame(struct rdp_server *server, uint16_t codec_id,
			      const struct rdp_avc_stream *avc,
			      uint32_t timestamp_ms, uint32_t *out_frame_id);
int rdp_server_resize(struct rdp_server *server, uint32_t width,
		      uint32_t height);
uint32_t rdp_server_unacked_frames(const struct rdp_server *server);

/* The server's text clipboard, as the client's (rdp_client_clip_*). */
int rdp_server_clip_offer(struct rdp_server *server, int has_text);
int rdp_server_clip_request(struct rdp_server *server);
/* Answers on_clip_request with UTF-8 of len bytes; NULL, or too long a text, says there is none. */
int rdp_server_clip_send(struct rdp_server *server, const char *text, size_t len);

/* Computes the 16-byte NTLM NT hash = MD4(UTF16LE(password)). */
void rdp_ntlm_nt_hash(const char *password, uint8_t out[16]);

#endif
