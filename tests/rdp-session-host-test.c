/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Remote Desktop session thread (rdp-client.c): each reason a
 * session ends with, the certificate check before the password is sent, stops
 * during a connect and a handshake, and no password left behind in freed
 * memory.  The server is in this program, on 127.0.0.1; the decoder is a
 * stand-in.  Also the screen of a connection with a PIN: the surfaces and
 * codecs of the graphics pipeline, its H.264 decoders, its resize, its time
 * limit, and the one stream of a connection without a PIN.  And the diagnostic
 * lines of KEILAND_RDP_LOG: their order, their silence without it, and that
 * they hold no name, address, password or certificate.  And the text
 * clipboard of a connection with a PIN: both ways, an offer made before the
 * connection, sessions stopped with texts on the way, and no text of it left
 * in freed memory.  And the sound of a connection with a PIN, against
 * stand-in playback streams: the blocks reach the stream and are confirmed,
 * a stop closes the stream, a connection without a PIN asks for none, and a
 * server without the sound channel opens no stream at all.
 *
 * Built by rdp-session-host-test.sh with short time limits and with free and
 * realloc wrapped, so that every block the client gives back is searched.
 *
 *   rdp-session-host-test CERTDIR FINGERPRINT [stress]
 */

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/librdp/cliprdr.h"
#include "userland/desktop/librdp/rdp-internal.h"
#include "userland/desktop/rdp/rdp-client.h"

#include "librdp-codec-clear-data.h"
#include "librdp-codec-rfx-data.h"

#include <crypto/crypto.h>
#include <ssl/ssl.h>

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* The user's name and password of the sessions; no output prints either. */
#define TEST_USER	"zed-user-name"
#define TEST_PASSWORD	"Pa55-Secret-Zq9"

/* The domain of the sessions whose diagnostic lines are read. */
#define TEST_DOMAIN	"zed-domain-name"

/* The mark in the clipboard's texts, which no freed block of the client may hold. */
#define CLIP_MARK	"Clip-Mark-Qz7"

/* The clipboard's texts of each side. */
#define CLIP_SERVER_TEXT	CLIP_MARK " from the server\nsecond line"
#define CLIP_LOCAL_TEXT		CLIP_MARK " from this side\nsecond line"

/* The clipboard's channel: the second one the client names. */
#define CLIP_CHANNEL	(RDP_MCS_DRDYNVC_CHANNEL + 1U)

/* The sound channel's id of the server, its blocks, and their bytes (5 ms of 48 kHz stereo). */
#define AUDIO_CHANNEL	7U
#define AUDIO_TEST_BLOCKS	20U
#define AUDIO_TEST_BYTES	960U

/* The most of one session's diagnostic lines that the test reads. */
#define TEST_LINES	16384U

/* A fingerprint of no certificate. */
#define TEST_OTHER_PIN	"0000000000000000000000000000000000000000000000000000000000000000"

/* How the server answers. */
enum server_mode {
	SERVER_FAILURE,		/* The connection request is refused with code. */
	SERVER_NO_NEG,		/* The answer carries no negotiation data. */
	SERVER_GARBAGE,		/* TLS is chosen, then bytes that are not TLS follow. */
	SERVER_SILENT,		/* The request is never answered. */
	SERVER_TLS_SILENT,	/* TLS is chosen and no handshake follows. */
	SERVER_TRAILING_CC,	/* X.224 CC followed by trailing bytes before TLS. */
	SERVER_NLA_CUSTOM,	/* Custom NLA / MCS wire fault scenario over TLS. */
	SERVER_SESSION		/* A whole RDP server over TLS or NLA. */
};

/* Custom NLA / MCS wire fault scenarios for SERVER_NLA_CUSTOM. */
enum nla_fault {
	NLA_FAULT_NONE,
	NLA_FAULT_AUTH_ERRCODE,		/* Replies TSRequest errorCode after AUTHENTICATE. */
	NLA_FAULT_OLD_VERSION,		/* Sends CredSSP version 4 in CHALLENGE. */
	NLA_FAULT_BAD_PUBKEYAUTH,	/* Flips a bit in server pubKeyAuth. */
	NLA_FAULT_CLOSE_BEFORE_AUTHINFO,/* Closes connection right after CHALLENGE. */
	NLA_FAULT_CLOSE_AFTER_AUTHINFO,	/* Closes connection silently after authInfo. */
	NLA_FAULT_HYBRID_EX_DENY,	/* HYBRID_EX: Early User Authz Result 5. */
	NLA_FAULT_HYBRID_EX_OK,		/* HYBRID_EX: Early User Authz Result 0 then connects. */
	NLA_FAULT_TAMPER_MCS_SSL,	/* SSL: MCS Connect-Response echoes wrong requestedProtocols. */
	NLA_FAULT_TAMPER_MCS_NLA	/* HYBRID: MCS Connect-Response echoes wrong requestedProtocols. */
};

/* What the whole server does with the logon, and once connected. */
enum server_logon {
	LOGON_ACCEPT,		/* Accepted; the desktop follows. */
	LOGON_REJECT,		/* Refused with code. */
	LOGON_ERROR_ZERO,	/* Error info 0, then the connection is closed. */
	LOGON_HOLD,		/* Never answered. */
	LOGON_CLOSE,		/* The connection is closed without a word. */
	LOGON_DEMAND_SIZE	/* Sends DemandActive with explicit width and height. */
};

/* What the whole server does once connected. */
enum server_after {
	AFTER_KEEP,		/* The session goes on. */
	AFTER_CLOSE,		/* The connection is closed. */
	AFTER_DISCONNECT,	/* Error info code, then closed. */
	AFTER_RESET_SIZE,	/* Sends RESET_GRAPHICS with custom width and height, then a frame. */
	AFTER_GROW_OOM,		/* Sends a frame, caps realloc, resizes within range, then sends a frame. */
	AFTER_DEACTIVATE,	/* Deactivate All, and no new activation. */
	AFTER_REACTIVATE,	/* A reactivation at a custom size, then a close past its time limit. */
	AFTER_DEACTIVATE_LATE	/* Deactivate All; the script activates again later. */
};

/* The most decoders the stand-in records. */
#define STAND_DECODERS	32

/* The DRDYNVC pieces of a long message fit one channel chunk. */
#define TEST_PIECE	1590U

/* One server, and what it saw of the client. */
struct server {
	enum server_mode mode;
	enum server_logon logon;
	enum server_after after;
	enum nla_fault nla_fault;
	int use_nla;
	uint32_t code;
	uint32_t custom_w;
	uint32_t custom_h;
	int step;
	uint32_t acks;
	int listen_fd;
	uint16_t port;
	pthread_t thread;
	atomic_int stop;
	int fd;
	SSL_CTX *ctx;
	SSL *ssl;
	int tls;
	uint8_t *cert_der;
	size_t cert_der_len;
	struct rdp_server *rdp;
	int connected;
	int close_now;
	int64_t step_time;	/* When the last step was taken. */
	void (*script)(struct server *server);	/* Sends what the case shows. */
	int mute;		/* Once connected, the client's bytes are dropped. */
	uint32_t asked_w;	/* The size the client's monitor layout asked. */
	uint32_t asked_h;
	unsigned closes_seen;	/* Decoders closed when a script looked. */
	unsigned char seen[262144];	/* Plain bytes received, before and over TLS. */
	size_t seen_length;
	size_t tls_bytes;		/* Bytes received over TLS. */
};

/* The NLA steps' own server: what it sends is kept, and its callbacks reach the test's server. */
struct custom_cap {
	struct rdp_buf tx;
	struct server *srv;
};

/* What the case asks of the server's clipboard; its thread does it. */
enum clip_command {
	CLIP_IDLE,
	CLIP_START,		/* Sends Monitor Ready. */
	CLIP_OFFER_TEXT,	/* Says the server holds text. */
	CLIP_OFFER_NONE,	/* Says the server holds none. */
	CLIP_ASK		/* Asks for the client's text. */
};

/* The server's side of the clipboard, and what it saw of the client's. */
struct clip_server {
	struct rdp_clip clip;
	struct rdp_vc_reasm reasm;
	int opened;
	size_t at;		/* How far of the server's bytes were read. */
	atomic_int command;
	atomic_int offers;	/* The client's format lists. */
	atomic_int offered;	/* The last one held text. */
	atomic_int answers;	/* The client's answers to CLIP_ASK. */
	int answer_none;	/* The last one refused. */
	char answer[256];	/* Else its text. */
};

/* The server's side of the sound, and what it saw of the client's. */
struct audio_server {
	size_t at;		/* How far of the client's bytes were read. */
	atomic_int answered;	/* The client's answer to the channel. */
	atomic_int refused;	/* It refused the channel. */
	atomic_int confirms;	/* The blocks confirmed. */
	uint8_t blocks[64];	/* Their numbers, in order. */
};

/* The stand-in playback stream: what was written, and whether it plays. */
struct kl_audio_stream {
	uint64_t written;
	uint64_t consumed;
	unsigned channels;
	int running;
};

/* The posts of the session threads. */
struct post_record {
	uint32_t code;
	void *data;
};

/* The posts the session threads made, and the wake of those waiting for one. */
static pthread_mutex_t post_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t post_changed = PTHREAD_COND_INITIALIZER;
static struct post_record posts[4096];
static size_t post_count;

/* The stand-in decoder: the pictures its last packet asked for. */
struct media_decoder {
	unsigned number;	/* The order of opening, from 1. */
	unsigned count;		/* Pictures of the last packet. */
	unsigned taken;		/* Pictures handed out. */
	uint32_t width;
	uint32_t height;
	uint32_t base;
	int flat;		/* One colour at any size, for the desktop-sized stream. */
};

/* A stand-in picture: its size and the colour its pixels count from. */
struct media_frame {
	uint32_t width;
	uint32_t height;
	uint32_t base;
	int flat;
};

/* A stand-in scaler, only so that its freeing is seen. */
struct media_scaler {
	int unused;
};

/* What the stand-in saw of each decoder it opened. */
struct decoder_record {
	uint32_t width;		/* Of the track. */
	uint32_t height;
	int colour_present;
	unsigned colour_matrix;
	int full_range;
	unsigned closed_at;	/* The order of closing, from 1; 0 while open. */
};

/* What the stand-in decoders and scaler were asked. */
static struct decoder_record decoder_records[STAND_DECODERS];
static atomic_uint decoder_opens;
static atomic_uint decoder_closes;
static atomic_int scale_width;
static atomic_int scale_height;

/* Set to make the stand-in decoder fail to open. */
static atomic_int decoder_fails;

/* Controls stand-in frame production and realloc failure threshold for size tests. */
static atomic_int decoder_produce;
static atomic_int scale_calls;
static atomic_size_t realloc_fail_above;
static int stand_in_storage;

/* What the stand-in playback streams saw. */
static struct audio_server audio_server;
static atomic_uint audio_opens;
static atomic_uint audio_closes;
static atomic_uint audio_starts;
static atomic_uint audio_drains;
static atomic_uint audio_rate;
static atomic_uint audio_channels;
static atomic_int audio_holds;		/* The device takes nothing. */
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t audio_bytes[AUDIO_TEST_BLOCKS * AUDIO_TEST_BYTES];
static size_t audio_length;

/* Freed blocks that still held the password; the server's threads are not searched. */
static atomic_int password_left;
/* Freed blocks that still held a text of the clipboard. */
static atomic_int clip_left;
static struct clip_server clip_server;
static _Thread_local int not_searched;

/* The certificates, the server certificate's fingerprint, and the outside server of the key-usage case. */
static const char *certificate_dir;
static const char *certificate_fingerprint;
static const char *rsa_ku_fingerprint;
static uint16_t rsa_ku_port;

void __real_free(void *pointer);
void __wrap_free(void *pointer);
void *__wrap_realloc(void *pointer, size_t size);

static void search_block(const void *block, size_t size);
static int holds(const unsigned char *data, size_t size, const void *needle, size_t length);
static void widen(const char *text, unsigned char *out, size_t *length);
static void server_start(struct server *server);
static void server_stop(struct server *server);
static void *server_main(void *argument);
static void server_run(struct server *server);
static int server_receive(struct server *server, unsigned char *buffer, size_t size);
static int server_send(void *user, const uint8_t *data, size_t length);
static void server_note(struct server *server, const unsigned char *data, size_t length);
static void server_on_auth(void *user, const char *domain, const char *name, const char *password);
static int server_on_ntlm_lookup(void *user, const char *domain, const char *name, uint8_t out_nt_hash[16]);
static void server_run_nla_custom(struct server *server);
static int server_read_ts(struct server *server, struct rdp_buf *buf, size_t *out_pdu_len);
static int server_capture_send(void *user, const uint8_t *data, size_t length);
static void server_deactivate(struct server *server);
static void server_on_connected(void *user, uint32_t width, uint32_t height);
static void server_on_frame_ack(void *user, uint32_t frame_id, uint32_t queue_depth, uint32_t total_decoded);
static void server_send_dynvc(struct server *server, const struct rdp_buf *dyn);
static void server_send_gfx_raw(struct server *server, const struct rdp_buf *gfx);
static void server_on_resize(void *user, uint32_t width, uint32_t height);
static void put_pdu(struct rdp_buf *out, uint16_t command, const struct rdp_buf *body);
static void pdu_reset(struct rdp_buf *out, uint32_t width, uint32_t height);
static void pdu_create(struct rdp_buf *out, uint16_t id, uint16_t width, uint16_t height);
static void pdu_delete(struct rdp_buf *out, uint16_t id);
static void pdu_map(struct rdp_buf *out, uint16_t id, uint32_t x, uint32_t y);
static void pdu_start(struct rdp_buf *out, uint32_t frame_id);
static void pdu_end(struct rdp_buf *out, uint32_t frame_id);
static void pdu_fill(struct rdp_buf *out, uint16_t id, uint32_t colour, uint16_t width, uint16_t height);
static void pdu_bitmap(struct rdp_buf *out, uint16_t id, uint16_t codec, uint16_t width, uint16_t height, const uint8_t *data, size_t len);
static void pdu_surface_copy(struct rdp_buf *out, uint16_t source, uint16_t destination, uint16_t width, uint16_t height, uint16_t x, uint16_t y);
static void pdu_to_cache(struct rdp_buf *out, uint16_t id, uint16_t slot, uint16_t width, uint16_t height);
static void pdu_from_cache(struct rdp_buf *out, uint16_t slot, uint16_t id, uint16_t x, uint16_t y);
static void pdu_h264(struct rdp_buf *out, uint16_t id, uint16_t width, uint16_t height, uint16_t picture_width, uint16_t picture_height, uint32_t base, uint8_t count);
static void server_send_io_raw(struct server *server, const struct rdp_buf *io);
static void server_send_dummy_frame(struct server *server);
static void server_confirm(struct server *server, uint8_t type, uint32_t value, int negotiation);
static void server_drain(struct server *server);
static int listen_loopback(int backlog, uint16_t *port);
static int64_t now_ms(void);
static void make_target(struct rdp_app_target *target, const char *host, uint16_t port, int verify, const char *pin);
static struct rdp_app_session *start(const struct rdp_app_target *target);
static int wait_end(struct rdp_app_session *session, int milliseconds, struct rdp_app_end *end);
static int wait_connected(struct rdp_app_session *session, int milliseconds);
static void run_case(const char *name, struct server *server, int verify, const char *pin, enum rdp_end_reason reason, uint32_t error_info);
static void run_case_detail(const char *name, struct server *server, int verify, const char *pin, enum rdp_end_reason reason, uint32_t error_info, int check_sent, int expected_sent);
static void test_names_and_ports(void);
static void test_connect_hang(void);
static void test_refusals(void);
static void test_certificates(void);
static void test_nla_sessions(void);
static void test_logon(void);
static void test_connected(void);
static void test_display_sizes(void);
static void test_server_password_wipe(void);
static void test_screen_codecs(void);
static void test_screen_h264(void);
static void test_screen_resize(void);
static void test_screen_refused_codec(void);
static void test_screen_one_stream(void);
static void test_screen_damage(void);
static void test_screen_memory(void);
static void test_screen_time_limit(void);
static void reset_decoder_records(void);
static struct rdp_app_session *start_script(struct server *server, int verify, const char *pin);
static uint32_t *copy_screen(struct rdp_app_session *session, uint32_t width, uint32_t height);
static void test_clipboard(void);
static void test_clipboard_cancel(void);
static void script_clip(struct server *server);
static void clip_server_read(struct server *server);
static int clip_server_send(void *ctx, const uint8_t *msg, size_t len);
static int clip_server_chunk(void *ctx, const uint8_t *chunk, size_t len);
static void clip_server_ready(void *ctx);
static void clip_server_offer(void *ctx, int has_text);
static void clip_server_text(void *ctx, const char *text, size_t len);
static void clip_server_request(void *ctx);
static void clip_reset(void);
static void clip_release(void);
static void clip_do(enum clip_command command);
static void clip_wait(atomic_int *count, int least);
static unsigned clip_take_wait(struct rdp_app_session *session, char **text, size_t *len);
static unsigned clip_posts(const struct rdp_app_session *session);
static int server_saw(const struct server *server, const char *word);
static void test_cancel(void);
static void test_stress(void);
static void script_lines(struct server *server);
static void capture_lines(struct server *server, const char *value, const char *host, const char *pin, char *lines, uint16_t *port);
static void expect_lines(const char *lines, const char *const *expected, size_t count);
static void expect_no_secrets(const char *lines, uint16_t port);
static void test_diagnostic_lines(void);
static void script_audio(struct server *server);
static void audio_server_read(struct server *server);
static void audio_server_send(struct server *server, const uint8_t *message, size_t length);
static void audio_reset(void);
static void audio_wait_for(atomic_uint *count, unsigned least);
static void test_audio(void);
static void load_file_bytes(const char *path, uint8_t **out_buf, size_t *out_len);
static int server_capture_lookup(void *user, const char *domain, const char *name, uint8_t out_nt_hash[16]);
static void server_capture_auth(void *user, const char *domain, const char *name, const char *password);
static void server_capture_connected(void *user, uint32_t width, uint32_t height);
static int server_nla_steps(struct server *server, struct custom_cap *cap, struct rdp_callbacks *cb, struct rdp_server_config *scfg, struct rdp_buf *rx, struct rdp_buf *out);
static void forget_posts(void);
static int mem_srv_send_cb(void *user, const uint8_t *data, size_t len);
static void mem_srv_auth_cb(void *user, const char *domain, const char *name, const char *password);
static void scene_emit(struct server *server, struct rdp_buf *pdus);
static size_t planar_picture(uint8_t *out);
static void script_codecs(struct server *server);
static uint32_t codec_pixel(uint32_t x, uint32_t y);
static void script_h264(struct server *server);
static uint32_t numbered(uint32_t base, uint32_t x, uint32_t y);
static void script_resize(struct server *server);
static void script_bad_codec(struct server *server);
static void script_one_stream(struct server *server);
static void send_fill(struct server *server, uint32_t frame_id, uint16_t id, uint32_t colour, uint16_t width, uint16_t height);
static void script_damage(struct server *server);
static unsigned frame_posts(const struct rdp_app_session *session);
static void damage_step(const struct rdp_app_session *session, int go, unsigned frames);
static void mark_pixels(uint32_t *pixels, size_t count);
static void expect_marks_outside(const uint32_t *pixels, uint32_t width, uint32_t height, const struct kl_rect *part);
static void script_grow(struct server *server);
static void script_late_activation(struct server *server);
static int64_t run_without_graphics(struct server *server, enum rdp_end_reason reason);

/*
 * Runs the cases; with "stress" only the start and stop loop.
 */
int
main(
	int argc,
	char **argv)
{
	char probe[32];
	void *block;
	int stress;
	int differs;

	/* Lines come out at once; the certificates and the outside server's port are given. */
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(argc >= 5);
	certificate_dir = argv[1];
	certificate_fingerprint = argv[2];
	rsa_ku_fingerprint = argv[3];
	rsa_ku_port = (uint16_t)atoi(argv[4]);

	/* The search finds a password left in a freed block. */
	block = malloc(sizeof(probe));
	assert(block != NULL);
	memcpy(block, TEST_PASSWORD, sizeof(TEST_PASSWORD));
	__wrap_free(block);
	assert(atomic_load(&password_left) == 1);
	atomic_store(&password_left, 0);

	/* "stress" asks for the start and stop loop alone. */
	stress = 0;
	if (argc > 5) {
		differs = strcmp(argv[5], "stress");
		if (differs == 0)
			stress = 1;
	}

	/* The cases asked for. */
	if (stress != 0) {
		test_stress();
	} else {
		test_names_and_ports();
		test_connect_hang();
		test_refusals();
		test_certificates();
		test_nla_sessions();
		test_logon();
		test_connected();
		test_display_sizes();
		test_screen_codecs();
		test_screen_h264();
		test_screen_resize();
		test_screen_refused_codec();
		test_screen_one_stream();
		test_screen_damage();
		test_screen_memory();
		test_screen_time_limit();
		test_diagnostic_lines();
		test_server_password_wipe();
		test_clipboard();
		test_clipboard_cancel();
		test_cancel();

		/* None of those servers had a sound channel: no stream was asked for. */
		assert(atomic_load(&audio_opens) == 0U);
		printf("no sound channel, no stream: ok\n");
		test_audio();
	}

	assert(atomic_load(&password_left) == 0);
	assert(atomic_load(&clip_left) == 0);
	printf("rdp-session-host-test: all tests passed\n");
	return 0;
}

/*
 * The client's frees pass here: a block still holding the password is counted.
 */
void
__wrap_free(
	void *pointer)
{
	if (pointer != NULL && not_searched == 0)
		search_block(pointer, malloc_usable_size(pointer));

	__real_free(pointer);
}

/*
 * A realloc that always moves, so that the block it gives back is searched too.
 */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *made;
	size_t old;
	size_t limit;

	/* A failure the case asked for. */
	limit = atomic_load(&realloc_fail_above);
	if (limit != 0U && not_searched == 0 && size > limit)
		return NULL;

	/* No block yet is a new one; no size is a free. */
	if (pointer == NULL)
		return malloc(size);

	/* A size of zero is a free. */
	if (size == 0U) {
		__wrap_free(pointer);
		return NULL;
	}

	/* A new block with the old bytes, then the old one is searched and freed. */
	old = malloc_usable_size(pointer);
	made = malloc(size);
	if (made == NULL)
		return NULL;

	/* The old bytes that fit in the new block. */
	memcpy(made, pointer, old < size ? old : size);
	__wrap_free(pointer);
	return made;
}

/*
 * Stand-in decoder: opens unless told to fail.  A packet that starts with 'S'
 * names pictures (width, height, colour, count); any other packet gives one
 * flat picture when decoder_produce is set.  An access unit delimiter gives
 * nothing.
 */
int
media_decoder_open(
	const struct media_track *track,
	struct media_decoder **decoder)
{
	struct decoder_record *record;
	struct media_decoder *made;
	unsigned number;
	int fails;

	/* Fail when the case asks. */
	fails = atomic_load(&decoder_fails);
	if (fails != 0)
		return ENOTSUP;

	/* A new decoder, its track recorded in the order of opening. */
	made = calloc(1U, sizeof(*made));
	assert(made != NULL);
	number = atomic_fetch_add(&decoder_opens, 1U) + 1U;
	assert(number <= STAND_DECODERS);
	record = &decoder_records[number - 1U];
	memset(record, 0, sizeof(*record));
	record->width = track->width;
	record->height = track->height;
	record->colour_present = track->colour_present;
	record->colour_matrix = track->colour_matrix;
	record->full_range = track->full_range;
	made->number = number;
	*decoder = made;
	return 0;
}

/*
 * Counts a close and notes its order.
 */
void
media_decoder_close(
	struct media_decoder *decoder)
{
	unsigned order;

	/* The order in which the decoders were closed. */
	order = atomic_fetch_add(&decoder_closes, 1U) + 1U;
	decoder_records[decoder->number - 1U].closed_at = order;
	free(decoder);
}

/*
 * Takes a packet: one of the test's names its pictures, any other may give a flat one.
 */
int
media_decoder_send(
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	const uint8_t *data;
	int produce;

	/* A packet of the test's own names the pictures. */
	data = packet->data;
	if (packet->size >= 9U && data[0] == 'S') {
		decoder->width = (uint32_t)data[1] | ((uint32_t)data[2] << 8);
		decoder->height = (uint32_t)data[3] | ((uint32_t)data[4] << 8);
		decoder->base = (uint32_t)data[5] | ((uint32_t)data[6] << 8) |
				((uint32_t)data[7] << 16);
		decoder->count = data[8];
		decoder->taken = 0U;
		decoder->flat = 0;
		return 0;
	}

	/* An access unit delimiter gives nothing. */
	if (packet->size == 6U && data[4] == 0x09U)
		return 0;

	/* Any other packet gives a flat picture when the case asks. */
	produce = atomic_load(&decoder_produce);
	if (produce != 0) {
		decoder->width = 64U;
		decoder->height = 64U;
		decoder->base = 0x5A5A5A5AU;
		decoder->count = 1U;
		decoder->taken = 0U;
		decoder->flat = 1;
	}

	/* The decoder took the access unit. */
	return 0;
}

/*
 * Answers whether a picture is waiting.
 */
int
media_decoder_receive(
	struct media_decoder *decoder,
	int64_t *time_us)
{
	(void)time_us;
	if (decoder->taken < decoder->count)
		return 1;

	/* No picture is waiting. */
	return 0;
}

/*
 * Hands out the next picture of the last packet.
 */
struct media_frame *
media_decoder_picture(
	struct media_decoder *decoder)
{
	struct media_frame *frame;

	/* The next of the last packet's pictures, its colour counting on. */
	if (decoder->taken >= decoder->count)
		return NULL;

	/* The picture is one the caller frees. */
	frame = calloc(1U, sizeof(*frame));
	assert(frame != NULL);
	frame->width = decoder->width;
	frame->height = decoder->height;
	frame->base = decoder->base + decoder->taken * 0x010000U;
	frame->flat = decoder->flat;
	decoder->taken++;
	return frame;
}

/*
 * Frees a stand-in picture.
 */
void
media_frame_free(
	struct media_frame **frame)
{
	free(*frame);
	*frame = NULL;
}

/*
 * Answers the picture's size.
 */
void
media_frame_size(
	const struct media_frame *frame,
	int *width,
	int *height)
{
	*width = (int)frame->width;
	*height = (int)frame->height;
}

/*
 * A flat picture fills any size; a numbered one is never scaled.
 */
int
media_frame_scale(
	const struct media_frame *frame,
	struct media_scaler **scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	uint32_t *row;
	int x;
	int y;

	/* A missing place or size is refused. */
	if (pixels == NULL || width <= 0 || height <= 0)
		return EINVAL;

	/* A scaler the first time. */
	if (*scaler == NULL) {
		*scaler = calloc(1U, sizeof(**scaler));
		assert(*scaler != NULL);
	}

	/* Note the call and its size; a numbered picture must not be scaled. */
	atomic_fetch_add(&scale_calls, 1);
	atomic_store(&scale_width, width);
	atomic_store(&scale_height, height);
	if (frame->flat == 0)
		assert((uint32_t)width == frame->width && (uint32_t)height == frame->height);

	/* Fill every pixel. */
	for (y = 0; y < height; y++) {
		row = (uint32_t *)(void *)((uint8_t *)pixels + (size_t)y * stride);
		for (x = 0; x < width; x++) {
			if (frame->flat != 0)
				row[x] = frame->base;
			else
				row[x] = (frame->base + (uint32_t)y * 256U + (uint32_t)x) & 0xFFFFFFU;
		}
	}

	/* The picture is scaled. */
	return 0;
}

/*
 * Frees the stand-in scaler.
 */
void
media_scaler_free(
	struct media_scaler *scaler)
{
	free(scaler);
}

/*
 * The display language of the session under test: the usual keyboard.
 */
const char *
kl_tr_language(
	void)
{
	return "en";
}

/*
 * Records a post of a session thread.
 */
int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	(void)app;
	pthread_mutex_lock(&post_lock);
	assert(post_count < sizeof(posts) / sizeof(posts[0]));
	posts[post_count].code = code;
	posts[post_count].data = data;
	post_count++;
	pthread_cond_broadcast(&post_changed);
	pthread_mutex_unlock(&post_lock);
	return 0;
}

/*
 * The stand-in streams: they keep the bytes and play them once running.
 */
int
kl_audio_stream_open(
	const struct kl_audio_format *format,
	struct kl_audio_stream **stream)
{
	struct kl_audio_stream *made;

	assert(format->format == KL_AUDIO_FORMAT_S16_LE);
	made = calloc(1U, sizeof(*made));
	assert(made != NULL);
	made->channels = format->channels;
	atomic_store(&audio_rate, format->rate);
	atomic_store(&audio_channels, format->channels);
	atomic_fetch_add(&audio_opens, 1U);
	*stream = made;
	return 0;
}

/*
 * Counts the streams closed.
 */
void
kl_audio_stream_close(
	struct kl_audio_stream *stream)
{
	atomic_fetch_add(&audio_closes, 1U);
	free(stream);
}

/*
 * Starts the stream playing and counts it.
 */
int
kl_audio_stream_start(
	struct kl_audio_stream *stream)
{
	stream->running = 1;
	atomic_fetch_add(&audio_starts, 1U);
	return 0;
}

/*
 * Stops the stream playing.
 */
int
kl_audio_stream_stop(
	struct kl_audio_stream *stream)
{
	stream->running = 0;
	return 0;
}

/*
 * Plays what is left and counts the drain.
 */
int
kl_audio_stream_drain(
	struct kl_audio_stream *stream)
{
	stream->running = 1;
	atomic_fetch_add(&audio_drains, 1U);
	return 0;
}

/*
 * Keeps the frames written.
 */
size_t
kl_audio_stream_write(
	struct kl_audio_stream *stream,
	const void *frames,
	size_t count)
{
	size_t bytes;

	/* The bytes kept and the frames counted. */
	bytes = count * 2U * stream->channels;
	pthread_mutex_lock(&audio_lock);
	assert(bytes <= sizeof(audio_bytes) - audio_length);
	memcpy(audio_bytes + audio_length, frames, bytes);
	audio_length += bytes;
	pthread_mutex_unlock(&audio_lock);
	stream->written += count;
	return count;
}

/*
 * Answers the frames written.
 */
uint64_t
kl_audio_stream_written(
	const struct kl_audio_stream *stream)
{
	return stream->written;
}

/*
 * Answers the frames played; a running stream that is not held has played all.
 */
uint64_t
kl_audio_stream_consumed(
	const struct kl_audio_stream *stream)
{
	struct kl_audio_stream *own;
	int held;

	/* A running stream that the case does not hold has played all. */
	own = (struct kl_audio_stream *)stream;
	held = 1;
	if (own->running != 0)
		held = atomic_load(&audio_holds);

	/* The device took what was written. */
	if (held == 0)
		own->consumed = own->written;

	/* What the device has played. */
	return own->consumed;
}

/*
 * Stands in: the stream has no events.
 */
int
kl_audio_stream_dispatch(
	struct kl_audio_stream *stream,
	unsigned *events)
{
	(void)stream;
	*events = 0U;
	return 0;
}

/* Looks for the password, as bytes and as UTF-16LE. */
static void
search_block(
	const void *block,
	size_t size)
{
	unsigned char wide[64];
	size_t length;
	int found;
	int found_wide;

	/* The password as bytes and as UTF-16LE. */
	widen(TEST_PASSWORD, wide, &length);
	found = holds(block, size, TEST_PASSWORD, strlen(TEST_PASSWORD));
	found_wide = holds(block, size, wide, length);
	if (found != 0 || found_wide != 0)
		atomic_fetch_add(&password_left, 1);

	/* A text of the clipboard is erased before it is freed, as the password is. */
	found = holds(block, size, CLIP_MARK, strlen(CLIP_MARK));
	if (found != 0)
		atomic_fetch_add(&clip_left, 1);
}

/* Tells whether needle is somewhere in data. */
static int
holds(
	const unsigned char *data,
	size_t size,
	const void *needle,
	size_t length)
{
	size_t at;
	int differs;

	/* Compare at every place the needle would fit. */
	if (size < length)
		return 0;

	/* Where the needle would start. */
	for (at = 0U; at <= size - length; at++) {
		differs = memcmp(data + at, needle, length);
		if (differs == 0)
			return 1;
	}

	/* Not found. */
	return 0;
}

/* Writes ASCII text as UTF-16LE, without the NUL. */
static void
widen(
	const char *text,
	unsigned char *out,
	size_t *length)
{
	size_t at;

	/* Each byte then a zero. */
	for (at = 0U; text[at] != '\0'; at++) {
		out[at * 2U] = (unsigned char)text[at];
		out[at * 2U + 1U] = 0U;
	}

	/* Two bytes for each character. */
	*length = at * 2U;
}

/* Listens on a free port of 127.0.0.1. */
static int
listen_loopback(
	int backlog,
	uint16_t *port)
{
	struct sockaddr_in address;
	socklen_t length;
	int fd;

	/* A TCP listener on the loopback, on a port the system picks. */
	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	assert(fd >= 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	assert(bind(fd, (const struct sockaddr *)&address, sizeof(address)) == 0);
	assert(listen(fd, backlog) == 0);
	length = sizeof(address);
	assert(getsockname(fd, (struct sockaddr *)&address, &length) == 0);
	*port = ntohs(address.sin_port);
	return fd;
}

/* Loads an entire file into a heap buffer (called with not_searched = 1). */
static void
load_file_bytes(
	const char *path,
	uint8_t **out_buf,
	size_t *out_len)
{
	FILE *fp;
	long sz;
	uint8_t *buf;

	/* The whole file into a buffer of its size. */
	fp = fopen(path, "rb");
	assert(fp != NULL);
	assert(fseek(fp, 0L, SEEK_END) == 0);
	sz = ftell(fp);
	assert(sz > 0L);
	assert(fseek(fp, 0L, SEEK_SET) == 0);
	buf = (uint8_t *)malloc((size_t)sz);
	assert(buf != NULL);
	assert(fread(buf, 1U, (size_t)sz, fp) == (size_t)sz);
	assert(fclose(fp) == 0);
	*out_buf = buf;
	*out_len = (size_t)sz;
}

/* Starts a server thread that serves one connection. */
static void
server_start(
	struct server *server)
{
	char path[1024];

	/* A listening socket and no client yet. */
	server->listen_fd = listen_loopback(4, &server->port);
	server->fd = -1;
	atomic_store(&server->stop, 0);

	/* The test's self-signed certificate. */
	if (server->mode == SERVER_SESSION || server->mode == SERVER_NLA_CUSTOM) {
		not_searched = 1;
		server->ctx = SSL_CTX_new(TLS_server_method());
		assert(server->ctx != NULL);
		snprintf(path, sizeof(path), "%s/self.pem", certificate_dir);
		assert(SSL_CTX_use_certificate_file(server->ctx, path, SSL_FILETYPE_PEM) == 1);
		snprintf(path, sizeof(path), "%s/self.key", certificate_dir);
		assert(SSL_CTX_use_PrivateKey_file(server->ctx, path, SSL_FILETYPE_PEM) == 1);
		snprintf(path, sizeof(path), "%s/self.der", certificate_dir);
		load_file_bytes(path, &server->cert_der, &server->cert_der_len);
		not_searched = 0;
	}

	assert(pthread_create(&server->thread, NULL, server_main, server) == 0);
}

/* Ends the server thread and frees what it made. */
static void
server_stop(
	struct server *server)
{
	atomic_store(&server->stop, 1);
	assert(pthread_join(server->thread, NULL) == 0);
	close(server->listen_fd);
	not_searched = 1;
	if (server->ssl != NULL)
		SSL_free(server->ssl);

	/* The TLS context. */
	if (server->ctx != NULL)
		SSL_CTX_free(server->ctx);

	/* The certificate copy. */
	free(server->cert_der);
	server->cert_der = NULL;
	server->cert_der_len = 0U;
	not_searched = 0;
	if (server->rdp != NULL)
		rdp_server_destroy(server->rdp);

	/* The connection. */
	if (server->fd >= 0)
		close(server->fd);
}

/* The server thread, whose frees are not searched. */
static void *
server_main(
	void *argument)
{
	not_searched = 1;
	server_run((struct server *)argument);
	return NULL;
}

/* Accepts one connection and answers it as the mode says. */
static void
server_run(
	struct server *server)
{
	struct pollfd wait;
	struct rdp_callbacks cb;
	unsigned char buffer[16384];
	struct rdp_server_config scfg;
	struct rdp_buf gfx;
	uint8_t packet[20];
	int64_t elapsed;
	int got;
	int ready;
	int stopped;
	int accepted;
	int pending;
	int graphics;
	int error;

	/* The one client, unless the test ends first. */
	wait.fd = server->listen_fd;
	wait.events = POLLIN;
	for (;;) {
		ready = poll(&wait, 1, 20);
		if (ready > 0)
			break;

		/* The test ended first. */
		stopped = atomic_load(&server->stop);
		if (stopped != 0)
			return;
	}

	/* Takes the connection. */
	server->fd = accept(server->listen_fd, NULL, NULL);
	assert(server->fd >= 0);

	/* A wire fault of NLA or MCS. */
	if (server->mode == SERVER_NLA_CUSTOM) {
		server_run_nla_custom(server);
		return;
	}

	/* A refusal or a broken answer, without a whole server. */
	if (server->mode != SERVER_SESSION) {
		/* The connection request, then the answer the mode gives. */
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			return;

		/* A refusal is answered in the confirm. */
		if (server->mode == SERVER_FAILURE)
			server_confirm(server, 0x03U, server->code, 1);

		/* A server without negotiation data. */
		if (server->mode == SERVER_NO_NEG)
			server_confirm(server, 0U, 0U, 0);

		/* Something other than TLS comes back. */
		if (server->mode == SERVER_GARBAGE) {
			/* The garbage answers the client's first handshake bytes. */
			server_confirm(server, 0x02U, RDP_NEG_PROTO_SSL, 1);
			got = (int)recv(server->fd, buffer, sizeof(buffer), 0);
			if (got <= 0)
				return;

			/* A plain HTTP answer. */
			(void)send(server->fd, "HTTP/1.1 400 Bad Request\r\n\r\n", 28U, MSG_NOSIGNAL);
		}

		/* TLS is agreed and nothing follows. */
		if (server->mode == SERVER_TLS_SILENT)
			server_confirm(server, 0x02U, RDP_NEG_PROTO_SSL, 1);

		/* Bytes follow the confirm in the same packet. */
		if (server->mode == SERVER_TRAILING_CC) {
			memset(packet, 0, sizeof(packet));
			packet[0] = 3U;
			packet[3] = 19U;
			packet[4] = 14U;
			packet[5] = 0xD0U;
			packet[11] = 0x02U;
			packet[13] = 8U;
			packet[15] = (uint8_t)RDP_NEG_PROTO_SSL;
			packet[19] = 0x03U;
			(void)send(server->fd, packet, sizeof(packet), MSG_NOSIGNAL);
		}

		/* Waits for the client to close. */
		server_drain(server);
		return;
	}

	/* The whole server's callbacks. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = server_send;
	cb.on_auth_request = server_on_auth;
	cb.on_connected = server_on_connected;
	cb.on_frame_ack = server_on_frame_ack;
	cb.on_resize = server_on_resize;
	if (server->use_nla != 0) {
		memset(&scfg, 0, sizeof(scfg));
		scfg.tls_cert_der = server->cert_der;
		scfg.tls_cert_der_len = server->cert_der_len;
		cb.on_ntlm_lookup = server_on_ntlm_lookup;
		not_searched = 0;
		server->rdp = rdp_server_create(&cb, server, &scfg);
		not_searched = 1;
	} else {
		not_searched = 0;
		server->rdp = rdp_server_create(&cb, server, NULL);
		not_searched = 1;
	}

	assert(server->rdp != NULL);

	/* Serves until the client closes, the case ends it or the test stops. */
	wait.fd = server->fd;
	for (;;) {
		/* Until the test stops the server. */
		stopped = atomic_load(&server->stop);
		if (stopped != 0)
			break;

		/* TLS starts when the protocol calls for it. */
		error = rdp_server_needs_tls(server->rdp);
		if (error != 0 && server->tls == 0) {
			server->ssl = SSL_new(server->ctx);
			assert(server->ssl != NULL);
			assert(SSL_set_fd(server->ssl, server->fd) == 1);
			accepted = SSL_accept(server->ssl);
			if (accepted != 1)
				return;

			/* TLS is up. */
			server->tls = 1;
			not_searched = 0;
			error = rdp_server_tls_established(server->rdp);
			not_searched = 1;
			assert(error == RDP_OK);
		}

		/* Longer than the client gives a reactivation, then the end. */
		if (server->after == AFTER_REACTIVATE && server->step == 1) {
			elapsed = now_ms() - server->step_time;
			if (elapsed > 2500)
				server->close_now = 1;
		}

		/* The case's own messages, sent as their conditions come. */
		if (server->script != NULL)
			server->script(server);

		/* The server ends the session when its case asks for it. */
		if (server->close_now != 0)
			break;

		/* What TLS has already decrypted is read without waiting. */
		pending = 0;
		if (server->tls != 0)
			pending = SSL_pending(server->ssl);

		/* Waits for bytes unless TLS holds some. */
		if (pending == 0) {
			ready = poll(&wait, 1, 20);
			if (ready <= 0)
				continue;
		}

		/* The client's bytes. */
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			return;

		/* A muted server drops what a connected client sends. */
		if (server->mute != 0 && server->connected != 0)
			continue;

		/* librdp takes the bytes. */
		not_searched = 0;
		error = rdp_server_feed(server->rdp, buffer, (size_t)got);
		not_searched = 1;
		if (error != RDP_OK)
			break;

		/* The messages that wait for the graphics. */
		graphics = rdp_server_is_gfx_ready(server->rdp);
		if (graphics != 0) {
			if (server->after == AFTER_RESET_SIZE && server->step == 0) {
				server->step = 1;
				rdp_buf_init(&gfx);
				assert(rdp_gfx_encode_reset_graphics(&gfx, server->custom_w, server->custom_h) == RDP_OK);
				server_send_gfx_raw(server, &gfx);
				rdp_buf_free(&gfx);
				server_send_dummy_frame(server);
			} else if (server->after == AFTER_GROW_OOM) {
				if (server->step == 0) {
					server->step = 1;
					server_send_dummy_frame(server);
				} else if (server->step == 1 && server->acks >= 1U) {
					server->step = 2;
					atomic_store(&realloc_fail_above, 65536U);
					assert(rdp_server_resize(server->rdp, server->custom_w, server->custom_h) == RDP_OK);
					server_send_dummy_frame(server);
				} else if (server->step == 2 && server->acks >= 2U) {
					atomic_store(&realloc_fail_above, 0U);
					server->close_now = 1;
				}
			}
		}
	}

	/* Closes the connection, so the client sees the server's end. */
	if (server->ssl != NULL)
		(void)SSL_shutdown(server->ssl);

	/* The client reads the end after what was sent. */
	(void)shutdown(server->fd, SHUT_WR);
	server_drain(server);
}

/* Reads from the client, over TLS once it is up, keeping what arrived. */
static int
server_receive(
	struct server *server,
	unsigned char *buffer,
	size_t size)
{
	int got;

	/* Over TLS once it is up. */
	if (server->tls != 0) {
		got = SSL_read(server->ssl, buffer, (int)size);
		if (got > 0)
			server->tls_bytes += (size_t)got;
	} else {
		got = (int)recv(server->fd, buffer, size, 0);
	}

	/* Keep what came. */
	if (got > 0)
		server_note(server, buffer, (size_t)got);

	/* The count the caller sees. */
	return got;
}

/* Keeps the bytes for the search of the user's name. */
static void
server_note(
	struct server *server,
	const unsigned char *data,
	size_t length)
{
	size_t room;

	/* As much as still fits. */
	room = sizeof(server->seen) - server->seen_length;
	if (length > room)
		length = room;

	/* Append what fits. */
	memcpy(server->seen + server->seen_length, data, length);
	server->seen_length += length;
}

/* Reads until the client closes or the test ends. */
static void
server_drain(
	struct server *server)
{
	struct pollfd wait;
	unsigned char buffer[4096];
	int ready;
	int stopped;
	int pending;
	int got;

	/* Reads until the client closes. */
	wait.fd = server->fd;
	wait.events = POLLIN;
	for (;;) {
		/* Until the test stops the server. */
		stopped = atomic_load(&server->stop);
		if (stopped != 0)
			break;

		/* Waits for bytes unless TLS holds some. */
		pending = 0;
		if (server->tls != 0)
			pending = SSL_pending(server->ssl);

		/* Nothing yet. */
		if (pending == 0) {
			ready = poll(&wait, 1, 20);
			if (ready <= 0)
				continue;
		}

		/* What the client sent. */
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			break;
	}
}

/* Sends librdp's bytes to the client, over TLS once it is up. */
static int
server_send(
	void *user,
	const uint8_t *data,
	size_t length)
{
	struct server *server;
	size_t done;
	ssize_t put;

	/* Writes all of the bytes. */
	server = user;
	done = 0U;
	while (done < length) {
		if (server->tls != 0)
			put = SSL_write(server->ssl, data + done, (int)(length - done));
		else
			put = send(server->fd, data + done, length - done, MSG_NOSIGNAL);

		/* The connection failed. */
		if (put <= 0)
			return -1;

		/* What is left to write. */
		done += (size_t)put;
	}

	/* Everything went out. */
	return 0;
}

/* A Connection Confirm with or without negotiation data. */
static void
server_confirm(
	struct server *server,
	uint8_t type,
	uint32_t value,
	int negotiation)
{
	uint8_t packet[19];
	size_t length;

	/* A confirm of 11 bytes, or 19 with the negotiation data. */
	length = negotiation != 0 ? 19U : 11U;
	memset(packet, 0, sizeof(packet));
	packet[0] = 3U;
	packet[3] = (uint8_t)length;
	packet[4] = (uint8_t)(length - 5U);
	packet[5] = 0xD0U;
	if (negotiation != 0) {
		packet[11] = type;
		packet[13] = 8U;
		packet[15] = (uint8_t)value;
	}

	assert(send(server->fd, packet, length, MSG_NOSIGNAL) == (ssize_t)length);
}

/* Gives the NT hash of the test's user, and of no other. */
static int
server_on_ntlm_lookup(
	void *user,
	const char *domain,
	const char *name,
	uint8_t out_nt_hash[16])
{
	int differs;

	/* Only the test's user is known. */
	(void)user;
	(void)domain;
	differs = strcmp(name, TEST_USER);
	if (differs != 0)
		return -1;

	/* The NT hash of the test's password. */
	rdp_ntlm_nt_hash(TEST_PASSWORD, out_nt_hash);

	/* The user is known. */
	return 0;
}

/* Keeps what the NLA steps' own server sends. */
static int
server_capture_send(
	void *user,
	const uint8_t *data,
	size_t length)
{
	struct custom_cap *cap;

	/* The case's server and buffers. */
	cap = (struct custom_cap *)user;

	assert(rdp_buf_append(&cap->tx, data, length) == RDP_OK);
	return 0;
}

/* Looks the user up for the NLA steps' own server. */
static int
server_capture_lookup(
	void *user,
	const char *domain,
	const char *name,
	uint8_t out_nt_hash[16])
{
	struct custom_cap *cap;

	/* The case's server. */
	cap = (struct custom_cap *)user;

	/* Answered like the other cases. */
	return server_on_ntlm_lookup(cap->srv, domain, name, out_nt_hash);
}

/* Accepts the logon on the NLA steps' own server. */
static void
server_capture_auth(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct custom_cap *cap;

	/* Only the server and the capture are needed. */
	(void)domain;

	/* The server accepts whoever logs on. */
	(void)name;
	(void)password;
	cap = (struct custom_cap *)user;
	assert(rdp_server_accept_auth(cap->srv->rdp) == RDP_OK);
}

/* Notes the connection and ends the case. */
static void
server_capture_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct custom_cap *cap;

	/* Only the server is needed. */
	(void)width;

	/* The height is not looked at. */
	(void)height;
	cap = (struct custom_cap *)user;
	cap->srv->connected = 1;
	cap->srv->close_now = 1;
}

/* Reads until buf holds a complete CredSSP TSRequest PDU. */
static int
server_read_ts(
	struct server *server,
	struct rdp_buf *buf,
	size_t *out_pdu_len)
{
	unsigned char chunk[4096];
	int got;
	int rc;

	/* Gathers one whole PDU. */
	for (;;) {
		/* Reads until the PDU's length is met. */
		rc = rdp_credssp_pdu_len(buf->data, buf->len, out_pdu_len);
		if (rc > 0)
			return 0;

		/* The length cannot be read. */
		if (rc < 0)
			return -1;

		/* More of the PDU. */
		got = server_receive(server, chunk, sizeof(chunk));
		if (got <= 0)
			return -1;

		assert(rdp_buf_append(buf, chunk, (size_t)got) == RDP_OK);
	}
}

/*
 * The steps of one NLA or MCS fault: returns 1 when the connection is then to
 * be closed as a server ends it, 0 when the client is already gone.
 */
static int
server_nla_steps(
	struct server *server,
	struct custom_cap *cap,
	struct rdp_callbacks *cb,
	struct rdp_server_config *scfg,
	struct rdp_buf *rx,
	struct rdp_buf *out)
{
	static const uint8_t deny[4] = { 0x05U, 0x00U, 0x00U, 0x00U };
	static const uint8_t allow[4] = { 0x00U, 0x00U, 0x00U, 0x00U };
	struct rdp_ts_request ts;
	struct rdp_buf mcs_rsp;
	unsigned char buffer[8192];
	uint8_t *mut_pka;
	uint32_t proto;
	size_t pdu_len;
	int accepted;
	int stopped;
	int read;
	int got;
	int error;

	/* Reads client X.224 Connection Request. */
	got = server_receive(server, buffer, sizeof(buffer));
	if (got <= 0)
		return 0;

	/* Picks the negotiated protocol for this fault scenario. */
	proto = RDP_NEG_PROTO_HYBRID;
	if (server->nla_fault == NLA_FAULT_HYBRID_EX_DENY ||
	    server->nla_fault == NLA_FAULT_HYBRID_EX_OK)
		proto = RDP_NEG_PROTO_HYBRID_EX;
	else if (server->nla_fault == NLA_FAULT_TAMPER_MCS_SSL)
		proto = RDP_NEG_PROTO_SSL;

	/* The confirm selects the protocol. */
	server_confirm(server, 0x02U, proto, 1);


	/* Completes the TLS handshake. */
	server->ssl = SSL_new(server->ctx);
	assert(server->ssl != NULL);
	assert(SSL_set_fd(server->ssl, server->fd) == 1);
	accepted = SSL_accept(server->ssl);
	if (accepted != 1)
		return 0;

	/* The handshake failed. */
	server->tls = 1;

/* TLS is up. */

	/* SSL MCS clientRequestedProtocols tamper test: replies with downgraded value. */
	if (server->nla_fault == NLA_FAULT_TAMPER_MCS_SSL) {
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			return 0;

		/* The answer to the MCS request. */
		rdp_buf_init(&mcs_rsp);
		assert(rdp_mcs_encode_connect_response(&mcs_rsp, 1U, RDP_NEG_PROTO_SSL) == RDP_OK);
		assert(rdp_x224_encode_dt(out, mcs_rsp.data, mcs_rsp.len) == RDP_OK);
		(void)server_send(server, out->data, out->len);
		rdp_buf_free(&mcs_rsp);
		return 1;
	}

	/* Creates an internal rdp_server to generate valid NLA steps up to the fault point. */
	memset(cb, 0, sizeof(*cb));
	cb->send_bytes = server_capture_send;
	cb->on_ntlm_lookup = server_capture_lookup;
	cb->on_auth_request = server_capture_auth;
	cb->on_connected = server_capture_connected;
	memset(scfg, 0, sizeof(*scfg));
	scfg->tls_cert_der = server->cert_der;
	scfg->tls_cert_der_len = server->cert_der_len;
	server->rdp = rdp_server_create(cb, cap, scfg);
	assert(server->rdp != NULL);
	assert(rdp_server_feed(server->rdp, buffer, (size_t)got) == RDP_OK);
	rdp_buf_clear(&cap->tx);
	assert(rdp_server_tls_established(server->rdp) == RDP_OK);

	/* Step 1: receives client NEGOTIATE TSRequest and obtains server CHALLENGE TSRequest. */
	read = server_read_ts(server, rx, &pdu_len);
	if (read != 0)
		return 0;

	assert(rdp_server_feed(server->rdp, rx->data, pdu_len) == RDP_OK);

	/* The bytes were fed. */
	rdp_buf_consume(rx, pdu_len);

	/* The faults of the CHALLENGE. */
	if (server->nla_fault == NLA_FAULT_OLD_VERSION) {
		/* The version is lowered to 4. */
		assert(rdp_ts_request_decode(cap->tx.data, cap->tx.len, &ts) == RDP_OK);
		ts.version = 4U;
		rdp_buf_clear(out);
		assert(rdp_ts_request_encode(&ts, out) == RDP_OK);
		(void)server_send(server, out->data, out->len);
		return 1;
	}

	/* The CHALLENGE as built. */
	(void)server_send(server, cap->tx.data, cap->tx.len);

	/* The CHALLENGE, unchanged. */
	rdp_buf_clear(&cap->tx);

	/* A close after the AUTHENTICATE. */
	if (server->nla_fault == NLA_FAULT_CLOSE_BEFORE_AUTHINFO) {
		/* Reads client AUTHENTICATE, then closes before client can ever send authInfo. */
		read = server_read_ts(server, rx, &pdu_len);
		if (read == 0)
			rdp_buf_consume(rx, pdu_len);

		/* The case ends here. */
		return 1;
	}

	/* Step 2: receives client AUTHENTICATE + pubKeyAuth TSRequest. */
	read = server_read_ts(server, rx, &pdu_len);
	if (read != 0)
		return 0;

	/* The faults of the AUTHENTICATE's answer. */
	if (server->nla_fault == NLA_FAULT_AUTH_ERRCODE) {
		/* The server refuses with the error code. */
		memset(&ts, 0, sizeof(ts));
		ts.version = RDP_CREDSSP_VERSION;
		ts.has_error_code = 1;
		ts.error_code = server->code;
		rdp_buf_clear(out);
		assert(rdp_ts_request_encode(&ts, out) == RDP_OK);
		(void)server_send(server, out->data, out->len);
		return 1;
	}

	assert(rdp_server_feed(server->rdp, rx->data, pdu_len) == RDP_OK);

	/* The server takes the AUTHENTICATE. */
	rdp_buf_consume(rx, pdu_len);

	/* A wrong pubKeyAuth. */
	if (server->nla_fault == NLA_FAULT_BAD_PUBKEYAUTH) {
		/* One bit of the server's pubKeyAuth is flipped. */
		assert(rdp_ts_request_decode(cap->tx.data, cap->tx.len, &ts) == RDP_OK);
		assert(ts.pub_key_auth != NULL && ts.pub_key_auth_len > 0U);
		mut_pka = (uint8_t *)malloc(ts.pub_key_auth_len);
		assert(mut_pka != NULL);
		memcpy(mut_pka, ts.pub_key_auth, ts.pub_key_auth_len);
		mut_pka[ts.pub_key_auth_len - 1U] ^= 0x01U;
		ts.pub_key_auth = mut_pka;
		rdp_buf_clear(out);
		assert(rdp_ts_request_encode(&ts, out) == RDP_OK);
		free(mut_pka);
		(void)server_send(server, out->data, out->len);
		return 1;
	}

	/* The answer as built. */
	(void)server_send(server, cap->tx.data, cap->tx.len);

	/* The server's pubKeyAuth, unchanged. */
	rdp_buf_clear(&cap->tx);

	/* Step 3: receives client authInfo TSRequest. */
	read = server_read_ts(server, rx, &pdu_len);
	if (read != 0)
		return 0;

	assert(rdp_server_feed(server->rdp, rx->data, pdu_len) == RDP_OK);

	/* The server takes the authInfo. */
	rdp_buf_consume(rx, pdu_len);

	/* A close after the authInfo. */
	if (server->nla_fault == NLA_FAULT_CLOSE_AFTER_AUTHINFO)
		/* Closes without a word. */
		return 1;

	/* A refusal by the early result. */
	if (server->nla_fault == NLA_FAULT_HYBRID_EX_DENY) {
		/* The early result refuses. */
		(void)server_send(server, deny, sizeof(deny));
		return 1;
	}

	/* A wrong MCS answer after the NLA exchange. */
	if (server->nla_fault == NLA_FAULT_TAMPER_MCS_NLA) {
		/* The MCS answer names another protocol. */
		if (rx->len == 0U) {
			got = server_receive(server, buffer, sizeof(buffer));
			if (got <= 0)
				return 0;
		}

		/* The answer to the MCS request. */
		rdp_buf_init(&mcs_rsp);
		assert(rdp_mcs_encode_connect_response(&mcs_rsp, 1U, RDP_NEG_PROTO_SSL) == RDP_OK);
		rdp_buf_clear(out);
		assert(rdp_x224_encode_dt(out, mcs_rsp.data, mcs_rsp.len) == RDP_OK);
		(void)server_send(server, out->data, out->len);
		rdp_buf_free(&mcs_rsp);
		return 1;
	}

	/* An early result that allows the logon. */
	if (server->nla_fault == NLA_FAULT_HYBRID_EX_OK) {
		/* The early result allows, and the connection goes on. */
		(void)server_send(server, allow, sizeof(allow));
		for (;;) {
			/* Until the test stops the server or the case ends it. */
			stopped = atomic_load(&server->stop);
			if (stopped != 0 || server->close_now != 0)
				break;

			/* What the client sent, fed in. */
			if (rx->len > 0U) {
				error = rdp_server_feed(server->rdp, rx->data, rx->len);
				rdp_buf_clear(rx);
				if (error != RDP_OK)
					break;
			}

			/* What the server answers. */
			if (cap->tx.len > 0U) {
				/* What the server has to send. */
				(void)server_send(server, cap->tx.data, cap->tx.len);
				rdp_buf_clear(&cap->tx);
			}

			/* The case closes the server. */
			if (server->close_now != 0)
				break;

			/* The client's next bytes. */
			got = server_receive(server, buffer, sizeof(buffer));
			if (got <= 0)
				break;

			assert(rdp_buf_append(rx, buffer, (size_t)got) == RDP_OK);
		}
	}

	/* The scenario ran to its end. */
	return 1;
}

/* Executes custom NLA / MCS wire fault scenarios over a live TLS loopback socket. */
static void
server_run_nla_custom(
	struct server *server)
{
	struct custom_cap cap;
	struct rdp_callbacks cb;
	struct rdp_server_config scfg;
	struct rdp_buf rx;
	struct rdp_buf out;
	int close_out;

	/* The buffers of the steps. */
	rdp_buf_init(&rx);
	rdp_buf_init(&out);
	memset(&cap, 0, sizeof(cap));
	rdp_buf_init(&cap.tx);
	cap.srv = server;

	/* The scenario; a client still there is closed as a server ends. */
	close_out = server_nla_steps(server, &cap, &cb, &scfg, &rx, &out);
	if (close_out != 0) {
		if (server->ssl != NULL)
			(void)SSL_shutdown(server->ssl);

		/* The client reads the end after what was sent. */
		(void)shutdown(server->fd, SHUT_WR);

		/* Waits for the client's close. */
		server_drain(server);
	}

	/* The buffers held the logon's messages. */
	rdp_buf_wipe(&rx);
	rdp_buf_wipe(&out);
	rdp_buf_wipe(&cap.tx);
}

/* Answers the logon as the case says. */
static void
server_on_auth(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct server *server;
	struct rdp_buf io;

	/* The request's domain is not used. */
	(void)domain;

	/* The logon is the test's user and password. */
	server = user;
	assert(strcmp(name, TEST_USER) == 0);
	assert(strcmp(password, TEST_PASSWORD) == 0);
	switch (server->logon) {
	case LOGON_ACCEPT:
		assert(rdp_server_accept_auth(server->rdp) == RDP_OK);
		break;
	case LOGON_REJECT:
		assert(rdp_server_reject_auth(server->rdp, server->code) == RDP_OK);
		server->close_now = 1;
		break;
	case LOGON_ERROR_ZERO:
		assert(rdp_server_reject_auth(server->rdp, 0U) == RDP_OK);
		server->close_now = 1;
		break;
	case LOGON_HOLD:
		break;
	case LOGON_CLOSE:
		server->close_now = 1;
		break;
	case LOGON_DEMAND_SIZE:
		rdp_buf_init(&io);
		assert(rdp_sec_encode_license_valid(&io) == RDP_OK);
		server_send_io_raw(server, &io);
		rdp_buf_clear(&io);
		assert(rdp_sec_encode_demand_active(&io, 0x000103EAU, server->custom_w, server->custom_h, RDP_MCS_IO_CHANNEL) == RDP_OK);
		server_send_io_raw(server, &io);
		rdp_buf_free(&io);
		break;
	}
}

/* Counts the client's frame acknowledgements. */
static void
server_on_frame_ack(
	void *user,
	uint32_t frame_id,
	uint32_t queue_depth,
	uint32_t total_decoded)
{
	struct server *server;

	/* The acknowledgement's numbers are not used. */
	(void)frame_id;

	/* Only the count of acknowledgements matters. */
	(void)queue_depth;
	(void)total_decoded;
	server = user;
	server->acks++;
}

/* Sends one share control message on the I/O channel. */
static void
server_send_io_raw(
	struct server *server,
	const struct rdp_buf *io)
{
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

	/* The disconnect request in an MCS PDU, in an X.224 data TPDU. */
	rdp_buf_init(&mcs);

	/* A SendDataIndication on the I/O channel, in an X.224 data TPDU. */
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, RDP_MCS_IO_CHANNEL, io->data, io->len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	(void)server_send(server, tpkt.data, tpkt.len);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
}

/* One DRDYNVC PDU to the client over the dynamic channel. */
static void
server_send_dynvc(
	struct server *server,
	const struct rdp_buf *dyn)
{
	struct rdp_buf vc;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

	/* The message, cut into the dynamic channel's PDUs. */
	rdp_buf_init(&vc);

	/* The chunk with its length and flags, on the dynamic channels' channel. */
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_buf_append_u32_le(&vc, (uint32_t)dyn->len) == RDP_OK);
	assert(rdp_buf_append_u32_le(&vc, RDP_CHANNEL_FLAG_FIRST | RDP_CHANNEL_FLAG_LAST) == RDP_OK);
	assert(rdp_buf_append(&vc, dyn->data, dyn->len) == RDP_OK);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, RDP_MCS_DRDYNVC_CHANNEL, vc.data, vc.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	(void)server_send(server, tpkt.data, tpkt.len);
	rdp_buf_free(&vc);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
}

/* Graphics PDUs as one message, its ZGFX segment not compressed, in pieces. */
static void
server_send_gfx_raw(
	struct server *server,
	const struct rdp_buf *gfx)
{
	struct rdp_buf message;
	struct rdp_buf dyn;
	size_t at;
	size_t piece;

	/* The message and each piece of it. */
	rdp_buf_init(&message);

	/* A single uncompressed ZGFX segment. */
	rdp_buf_init(&dyn);
	assert(rdp_buf_append_u8(&message, 0xE0U) == RDP_OK);
	assert(rdp_buf_append_u8(&message, 0x04U) == RDP_OK);
	assert(rdp_buf_append(&message, gfx->data, gfx->len) == RDP_OK);
	for (at = 0U; at < message.len; at += piece) {
		piece = message.len - at;
		if (piece > TEST_PIECE)
			piece = TEST_PIECE;

		/* The next piece. */
		rdp_buf_clear(&dyn);

		/* The first piece of a cut message says the whole length. */
		if (at == 0U && piece < message.len) {
			assert(rdp_dynvc_encode_data_first(&dyn, 1U, (uint32_t)message.len,
							   message.data, piece) == RDP_OK);
		} else {
			assert(rdp_dynvc_encode_data(&dyn, 1U, message.data + at, piece) == RDP_OK);
		}

		/* The piece on its way. */
		server_send_dynvc(server, &dyn);
	}

	/* The buffers are done. */
	rdp_buf_free(&message);

	/* The piece's buffer too. */
	rdp_buf_free(&dyn);
}

/* Sends a small H.264 frame. */
static void
server_send_dummy_frame(
	struct server *server)
{
	static const uint8_t payload[16] = { 0U, 0U, 0U, 1U, 0x67U, 0x42U, 0x00U, 0x1EU };
	struct rdp_avc_rect rect;
	struct rdp_avc_quant quant;
	struct rdp_avc_stream avc;

	/* The region and the AVC420 stream of one picture. */
	rect.left = 0U;

	/* A region of 64 by 64 and four bytes of payload. */
	rect.top = 0U;
	rect.right = 64U;
	rect.bottom = 64U;
	quant.qp = 22U;
	quant.quality = 100U;
	memset(&avc, 0, sizeof(avc));
	avc.luma.rect_count = 1U;
	avc.luma.rects = &rect;
	avc.luma.quants = &quant;
	avc.luma.data = payload;
	avc.luma.data_len = sizeof(payload);
	(void)rdp_server_send_avc_frame(server->rdp, RDP_GFX_CODEC_AVC420, &avc, 0U, NULL);
}

/* Sends Deactivate All and, when the case reactivates, the new activation. */
static void
server_deactivate(
	struct server *server)
{
	static const uint8_t deactivate[] = { 13, 0, 0x16, 0, 0xEA, 3, 0xEA, 3, 1, 0, 1, 0, 0 };
	struct rdp_buf io;

	/* The deactivation request. */
	rdp_buf_init(&io);

	/* Deactivate All first. */
	assert(rdp_buf_append(&io, deactivate, sizeof(deactivate)) == RDP_OK);
	server_send_io_raw(server, &io);
	rdp_buf_clear(&io);
	if (server->after == AFTER_REACTIVATE) {
		assert(rdp_sec_encode_demand_active(&io, 0x000103EAU, server->custom_w, server->custom_h, RDP_MCS_IO_CHANNEL) == RDP_OK);
		server_send_io_raw(server, &io);
		rdp_buf_clear(&io);
		assert(rdp_sec_encode_share_data_fontmap(&io, 0x000103EAU, RDP_MCS_IO_CHANNEL) == RDP_OK);
		server_send_io_raw(server, &io);
		server->step = 1;
		server->step_time = now_ms();
	}

	/* The buffer is done. */
	rdp_buf_free(&io);
}

/* Does what the case asks once the client is connected. */
static void
server_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct server *server;

	/* The size is not looked at. */
	(void)width;

	/* The server of this connection. */
	(void)height;
	server = user;
	server->connected = 1;
	if (server->after == AFTER_CLOSE)
		server->close_now = 1;

	/* What the case does once the client is connected. */
	if (server->after == AFTER_DISCONNECT) {
		assert(rdp_server_disconnect(server->rdp, server->code) == RDP_OK);
		server->close_now = 1;
	}

	/* A deactivation starts the case's script. */
	if (server->after == AFTER_DEACTIVATE || server->after == AFTER_REACTIVATE ||

	/* The deactivation cases. */
	    server->after == AFTER_DEACTIVATE_LATE)
		server_deactivate(server);
	if (server->after == AFTER_DEACTIVATE_LATE)
		server->step_time = now_ms();
}

/* The monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec now;

	/* The time now. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* The monotonic clock. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A target of the test's user and password. */
static void
make_target(
	struct rdp_app_target *target,
	const char *host,
	uint16_t port,
	int verify,
	const char *pin)
{
	memset(target, 0, sizeof(*target));
	snprintf(target->host, sizeof(target->host), "%s", host);
	target->port = port;
	snprintf(target->user, sizeof(target->user), "%s", TEST_USER);
	snprintf(target->password, sizeof(target->password), "%s", TEST_PASSWORD);
	target->width = 640U;
	target->height = 480U;
	target->verify = verify;
	if (pin != NULL)
		snprintf(target->pin, sizeof(target->pin), "%s", pin);
}

/* Starts a session; the app and window are only passed back to the posts. */
static struct rdp_app_session *
start(
	const struct rdp_app_target *target)
{
	static int stand_in;
	struct rdp_app_session *session;

	/* A session whose threads are never started. */
	session = NULL;
	assert(rdp_app_session_start((struct kl_app *)(void *)&stand_in,
				     (struct kl_window *)(void *)&stand_in,
				     target, &session) == 0);
	assert(session != NULL);
	return session;
}

/* Waits for the session's END post; returns 1 with the end once it came. */
static int
wait_end(
	struct rdp_app_session *session,
	int milliseconds,
	struct rdp_app_end *end)
{
	struct timespec until;
	size_t at;
	int found;
	int waited;

	/* The time to give up. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += milliseconds / 1000;
	until.tv_nsec += (long)(milliseconds % 1000) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}

	/* Look for the end among the posts. */
	found = 0;
	pthread_mutex_lock(&post_lock);
	for (;;) {
		for (at = 0U; at < post_count; at++) {
			if (posts[at].code == RDP_APP_POST_END && posts[at].data == session)
				found = 1;
		}

		/* The session ended. */
		if (found != 0)
			break;

		/* Waits for another post, or gives up. */
		waited = pthread_cond_timedwait(&post_changed, &post_lock, &until);
		if (waited != 0)
			break;
	}

	pthread_mutex_unlock(&post_lock);
	if (found != 0)
		assert(rdp_app_session_end(session, end) == 1);

	/* Whether it ended in time. */
	return found;
}

/* Waits for the session to be connected; returns 1 once it is. */
static int
wait_connected(
	struct rdp_app_session *session,
	int milliseconds)
{
	int64_t until;
	int64_t now;
	int connected;

	/* Asks every 5 ms until connected or the time is up. */
	until = now_ms() + milliseconds;
	for (;;) {
		now = now_ms();
		if (now >= until)
			break;

		/* Connected. */
		connected = rdp_app_session_connected(session);
		if (connected != 0)
			return 1;

		/* Not yet. */
		usleep(5000);
	}

	/* The time is up. */
	return 0;
}

/* Forgets the posts of a finished session, so its address can be used again. */
static void
forget_posts(
	void)
{
	pthread_mutex_lock(&post_lock);
	post_count = 0U;
	pthread_mutex_unlock(&post_lock);
}

/*
 * Runs one session against a server and checks its reason and number.  The
 * server must never see the user's name before a trusted certificate, and no
 * freed block may hold the password.
 */
static void
run_case_detail(
	const char *name,
	struct server *server,
	int verify,
	const char *pin,
	enum rdp_end_reason reason,
	uint32_t error_info,
	int check_sent,
	int expected_sent)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int refused;
	int named;
	int found;

	/* The server, the target and the session of one case. */
	server_start(server);
	make_target(&target, "127.0.0.1", server->port, verify, pin);
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	found = wait_end(session, 10000, &end);
	if (found == 0)
		printf("%s: no end\n", name);

	assert(found == 1);
	if (end.reason != reason || end.error_info != error_info) {
		printf("%s: reason %d info 0x%x, expected %d 0x%x\n", name, (int)end.reason,
		       (unsigned)end.error_info, (int)reason, (unsigned)error_info);
	}

	assert(end.reason == reason);
	assert(end.error_info == error_info);
	if (check_sent != 0)
		assert(end.credentials_sent == expected_sent);

	/* A certificate refusal reports the fingerprint. */
	refused = 0;
	if (reason == RDP_END_CERT_UNKNOWN || reason == RDP_END_CERT_CHANGED)
		refused = 1;

	/* The certificate refusals. */
	if (refused != 0)
		assert(strcmp(end.fingerprint, certificate_fingerprint) == 0);

	/* The case is over. */
	rdp_app_session_stop(session);
	server_stop(server);
	forget_posts();

	/* A refused certificate: nothing over TLS, and no name or password anywhere. */
	named = holds(server->seen, server->seen_length, TEST_USER, strlen(TEST_USER));
	if (refused != 0 || (server->mode != SERVER_SESSION && server->mode != SERVER_NLA_CUSTOM)) {
		assert(server->tls_bytes == 0U);
		assert(named == 0);
	}

	assert(atomic_load(&password_left) == 0);
	printf("%s: ok\n", name);
}

/* Runs one case without looking at whether the password was sent. */
static void
run_case(
	const char *name,
	struct server *server,
	int verify,
	const char *pin,
	enum rdp_end_reason reason,
	uint32_t error_info)
{
	run_case_detail(name, server, verify, pin, reason, error_info, 0, 0);
}

/* A name that gives no address, and a port nobody listens on. */
static void
test_names_and_ports(
	void)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint16_t port;
	int fd;

	/* A name that does not resolve. */
	make_target(&target, "name.invalid", 3389U, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	assert(wait_end(session, 20000, &end) == 1);
	assert(end.reason == RDP_END_RESOLVE);
	rdp_app_session_stop(session);
	forget_posts();
	printf("unresolvable name: ok\n");

	/* A port that nothing listens on. */
	fd = listen_loopback(1, &port);
	close(fd);
	make_target(&target, "127.0.0.1", port, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_REFUSED);
	rdp_app_session_stop(session);
	forget_posts();
	printf("closed port: ok\n");

	/* A decoder that cannot be opened ends a one-stream session at once. */
	atomic_store(&decoder_fails, 1);
	target.verify = RDP_VERIFY_NONE;
	session = start(&target);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_DECODER);
	rdp_app_session_stop(session);
	atomic_store(&decoder_fails, 0);
	forget_posts();
	printf("no decoder: ok\n");
}

/*
 * A port whose queue of connections is full: Linux drops further requests, so
 * a connect stays in progress until its limit.
 */
static void
test_connect_hang(
	void)
{
	struct sockaddr_in address;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	struct pollfd wait;
	int fillers[16];
	int count;
	int fd;
	int hung;
	uint16_t port;
	int64_t began;
	int64_t took;
	int ready;

	/* A listener whose queue is full does not answer a connect. */
	fd = listen_loopback(0, &port);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons(port);
	hung = 0;
	for (count = 0; count < 16 && hung == 0; count++) {
		fillers[count] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		assert(fillers[count] >= 0);
		(void)connect(fillers[count], (const struct sockaddr *)&address, sizeof(address));
		wait.fd = fillers[count];
		wait.events = POLLOUT;
		ready = poll(&wait, 1, 200);
		if (ready == 0)
			hung = 1;
	}

	assert(hung == 1);

	/* The stop cancels the connect. */
	make_target(&target, "127.0.0.1", port, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_TIMEOUT);
	rdp_app_session_stop(session);
	forget_posts();
	printf("connect time limit: ok\n");

	/* A stop during the connect returns at once, and the thread ends soon. */
	session = start(&target);
	usleep(100000);
	began = now_ms();
	rdp_app_session_cancel(session);
	took = now_ms() - began;
	assert(took < 100);
	assert(wait_end(session, 1000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	forget_posts();
	printf("cancel during connect: ok\n");

	/* The queue's fillers. */
	while (count > 0) {
		count--;
		close(fillers[count]);
	}

	/* The listener. */
	close(fd);
	assert(atomic_load(&password_left) == 0);
}

/* Each refusal of the connection request, and answers that are not TLS. */
static void
test_refusals(
	void)
{
	static const struct {
		const char *name;
		enum server_mode mode;
		uint32_t code;
		enum rdp_end_reason reason;
	} cases[] = {
		{ "failure 1", SERVER_FAILURE, 1U, RDP_END_PROTOCOL },
		{ "failure 2", SERVER_FAILURE, 2U, RDP_END_NO_TLS },
		{ "failure 3", SERVER_FAILURE, 3U, RDP_END_NO_TLS },
		{ "failure 5", SERVER_FAILURE, 5U, RDP_END_NEED_NLA },
		{ "no negotiation", SERVER_NO_NEG, 0U, RDP_END_NO_TLS },
		{ "not TLS", SERVER_GARBAGE, 0U, RDP_END_TLS },
		{ "no answer", SERVER_SILENT, 0U, RDP_END_TIMEOUT },
		{ "no handshake", SERVER_TLS_SILENT, 0U, RDP_END_TIMEOUT },
	};
	static struct server server;
	size_t at;

	/* Every case gets its own server. */
	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		memset(&server, 0, sizeof(server));
		server.mode = cases[at].mode;
		server.code = cases[at].code;
		run_case(cases[at].name, &server, RDP_VERIFY_PIN, NULL, cases[at].reason, 0U);
	}
}

/* A self-signed certificate: asked about, trusted by its pin, or changed. */
static void
test_certificates(
	void)
{
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;

	/* No pin: the certificate is unknown. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	run_case("certificate unknown", &server, RDP_VERIFY_PIN, NULL, RDP_END_CERT_UNKNOWN, 0U);

	/* Another pin: the certificate has changed. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	run_case("certificate changed", &server, RDP_VERIFY_PIN, TEST_OTHER_PIN, RDP_END_CERT_CHANGED, 0U);

	/* The same pin goes on, up to the server's close once connected. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_CLOSE;
	run_case("certificate pinned", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0U);
	assert(server.connected == 1);

	/* Not checked, as Display Sink connects. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_CLOSE;
	run_case("certificate not checked", &server, RDP_VERIFY_NONE, NULL, RDP_END_CLOSED, 0U);
	assert(server.connected == 1);

	/* RSA 2048 self-signed cert with only keyEncipherment + dataEncipherment keyUsage (host OpenSSL server). */
	if (rsa_ku_port != 0U) {
		make_target(&target, "127.0.0.1", rsa_ku_port, RDP_VERIFY_PIN, NULL);
		session = start(&target);
		explicit_bzero(&target, sizeof(target));
		assert(wait_end(session, 10000, &end) == 1);
		if (end.reason != RDP_END_CERT_UNKNOWN) {
			printf("rsa keyUsage-only: reason %d (expected %d)\n",
			       (int)end.reason, (int)RDP_END_CERT_UNKNOWN);
		}

		assert(end.reason == RDP_END_CERT_UNKNOWN);
		assert(strcmp(end.fingerprint, rsa_ku_fingerprint) == 0);
		assert(end.credentials_sent == 0);
		rdp_app_session_stop(session);
		forget_posts();
		assert(atomic_load(&password_left) == 0);
		printf("rsa keyUsage-only certificate unknown: ok\n");
	}
}

/* Exercises full NLA sessions, errors, downgrades, and certificate gating before NLA. */
static void
test_nla_sessions(
	void)
{
	static struct server server;

	/* 1. Unknown certificate against NLA server: 0 bytes received over TLS, no credentials sent. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.use_nla = 1;
	run_case_detail("nla certificate unknown (0 TLS bytes)", &server, RDP_VERIFY_PIN, NULL, RDP_END_CERT_UNKNOWN, 0U, 1, 0);
	assert(server.tls_bytes == 0U);

	/* 2. Changed certificate against NLA server: 0 bytes received over TLS, no credentials sent. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.use_nla = 1;
	run_case_detail("nla certificate changed (0 TLS bytes)", &server, RDP_VERIFY_PIN, TEST_OTHER_PIN, RDP_END_CERT_CHANGED, 0U, 1, 0);
	assert(server.tls_bytes == 0U);

	/* 3. NLA success with pinned certificate against real rdp_server. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.use_nla = 1;
	server.after = AFTER_CLOSE;
	run_case("nla pinned success", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0U);
	assert(server.connected == 1);

	/* 4. NLA wrong password (TSRequest errorCode 0xC000006D -> RDP_END_AUTH). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_AUTH_ERRCODE;
	server.code = 0xC000006DU;
	run_case("nla wrong password (0xC000006D)", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_AUTH, 0xC000006DU);

	/* 5. NLA expired password (TSRequest errorCode 0xC0000071 -> RDP_END_ACCOUNT). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_AUTH_ERRCODE;
	server.code = 0xC0000071U;
	run_case("nla expired password (0xC0000071)", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_ACCOUNT, 0xC0000071U);

	/* 6. NLA HYBRID_EX Early User Authorization Result 5 -> RDP_END_DENIED. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_HYBRID_EX_DENY;
	run_case_detail("nla HYBRID_EX early result 5", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_DENIED, 5U, 1, 1);

	/* 7. NLA HYBRID_EX Early User Authorization Result 0 -> connects cleanly. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_HYBRID_EX_OK;
	run_case("nla HYBRID_EX early result 0", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0U);
	assert(server.connected == 1);

	/* 8. NLA CredSSP version 4 -> RDP_END_OLD_SECURITY (credentials not sent). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_OLD_VERSION;
	run_case_detail("nla old CredSSP version 4", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_OLD_SECURITY, 4U, 1, 0);

	/* 9. NLA tampered server pubKeyAuth -> RDP_END_NOT_GENUINE (credentials not sent). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_BAD_PUBKEYAUTH;
	run_case_detail("nla tampered pubKeyAuth", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_NOT_GENUINE, 0U, 1, 0);

	/* 10. NLA server closes before authInfo -> RDP_END_CLOSED (NOT RDP_END_AUTH). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_CLOSE_BEFORE_AUTHINFO;
	run_case_detail("nla closed before authInfo", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0U, 1, 0);

	/* 10b. NLA server closes silently after authInfo -> RDP_END_AUTH. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_CLOSE_AFTER_AUTHINFO;
	run_case_detail("nla closed after authInfo", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_AUTH, 0U, 1, 1);

	/* 11. Tampered MCS clientRequestedProtocols over SSL -> RDP_END_NOT_GENUINE (credentials_sent == 0). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_TAMPER_MCS_SSL;
	run_case_detail("tampered MCS requestedProtocols (SSL)", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_NOT_GENUINE, 1U, 1, 0);

	/* 12. Tampered MCS clientRequestedProtocols after NLA -> RDP_END_NOT_GENUINE (credentials_sent == 1). */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_TAMPER_MCS_NLA;
	run_case_detail("tampered MCS requestedProtocols (NLA)", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_NOT_GENUINE, 1U, 1, 1);

	/* 13. Trailing bytes after X.224 CC -> RDP_END_PROTOCOL before TLS. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_TRAILING_CC;
	run_case("trailing bytes after X.224 CC", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_PROTOCOL, 0U);
	assert(server.tls_bytes == 0U);
}

/* The ways a logon is turned down, or ended with a number. */
static void
test_logon(
	void)
{
	static const struct {
		const char *name;
		enum server_logon logon;
		uint32_t code;
		enum rdp_end_reason reason;
		uint32_t error_info;
	} cases[] = {
		{ "denied (7)", LOGON_REJECT, 7U, RDP_END_AUTH, 7U },
		{ "error 0 then closed", LOGON_ERROR_ZERO, 0U, RDP_END_AUTH, 0U },
		{ "closed after logon", LOGON_CLOSE, 0U, RDP_END_AUTH, 0U },
		{ "other connection (5)", LOGON_REJECT, 5U, RDP_END_CLOSED, 5U },
		{ "license number 0x100", LOGON_REJECT, 0x100U, RDP_END_LICENSE, 0x100U },
		{ "fresh credentials (0xA)", LOGON_REJECT, 0xAU, RDP_END_AUTH, 0xAU },
		{ "no answer to the logon", LOGON_HOLD, 0U, RDP_END_TIMEOUT, 0U },
	};
	static struct server server;
	size_t at;

	/* Every case gets its own server. */
	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.logon = cases[at].logon;
		server.code = cases[at].code;
		run_case(cases[at].name, &server, RDP_VERIFY_PIN, certificate_fingerprint,
			 cases[at].reason, cases[at].error_info);
	}
}

/* What ends a session once the desktop is there. */
static void
test_connected(
	void)
{
	/* The number a connected server gives when it ends the session. */
	static const struct {
		const char *name;
		uint32_t code;
		enum rdp_end_reason reason;
	} disconnects[] = {
		{ "disconnect with 1", 0x1U, RDP_END_CLOSED },
		{ "disconnect with 5", 0x5U, RDP_END_CLOSED },
		{ "disconnect with 9", 0x9U, RDP_END_DENIED },
		{ "disconnect with 0xC", 0xCU, RDP_END_CLOSED },
		{ "disconnect with 0x19", 0x19U, RDP_END_CLOSED },
		{ "disconnect with 0x100", 0x100U, RDP_END_LICENSE },
	};
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	size_t at;

	/* Every case gets its own server. */
	for (at = 0U; at < sizeof(disconnects) / sizeof(disconnects[0]); at++) {
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.after = AFTER_DISCONNECT;
		server.code = disconnects[at].code;
		run_case(disconnects[at].name, &server, RDP_VERIFY_PIN, certificate_fingerprint,
			 disconnects[at].reason, disconnects[at].code);
	}

	/* A server that never activates again ends by the reactivation's limit. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_DEACTIVATE;
	run_case("deactivated and not reactivated", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_TIMEOUT, 0U);

	/* A reactivation at a new size keeps the session past that limit. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_REACTIVATE;
	server.custom_w = 800U;
	server.custom_h = 600U;
	run_case("reactivated", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0U);

	/* The program's own stop. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server_start(&server);
	make_target(&target, "127.0.0.1", server.port, RDP_VERIFY_PIN, certificate_fingerprint);
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	assert(wait_connected(session, 10000) == 1);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 1000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	printf("cancel when connected: ok\n");
}

/* Tests display dimension range limits and scratch allocation failure handling. */
static void
test_display_sizes(
	void)
{
	static const struct {
		const char *name;
		uint32_t width;
		uint32_t height;
	} reset_cases[] = {
		{ "reset size 0x480", 0U, 480U },
		{ "reset size 8193x480", 8193U, 480U },
		{ "reset size 65536x65536", 65536U, 65536U },
		{ "reset size 0x80000000", 0x80000000U, 0x80000000U }
	};
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	size_t at;

	/* Valid resize where scratch growth fails skips scaling into the smaller buffer. */
	atomic_store(&decoder_produce, 1);
	atomic_store(&scale_calls, 0);
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_GROW_OOM;
	server.custom_w = 256U;
	server.custom_h = 256U;
	server_start(&server);
	make_target(&target, "127.0.0.1", server.port, RDP_VERIFY_NONE, NULL);
	target.width = 64U;
	target.height = 64U;
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_CLOSED);
	assert(atomic_load(&scale_calls) == 1);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	atomic_store(&realloc_fail_above, 0U);
	assert(atomic_load(&password_left) == 0);
	printf("grow scratch failure: ok\n");

	/* Rejects out-of-range RESET_GRAPHICS dimensions before decoding. */
	for (at = 0U; at < sizeof(reset_cases) / sizeof(reset_cases[0]); at++) {
		atomic_store(&scale_calls, 0);
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.after = AFTER_RESET_SIZE;
		server.custom_w = reset_cases[at].width;
		server.custom_h = reset_cases[at].height;
		run_case(reset_cases[at].name, &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_PROTOCOL, 0U);
		assert(atomic_load(&scale_calls) == 0);
	}

	/* Decoders produce no picture again. */
	atomic_store(&decoder_produce, 0);

	/* Rejects out-of-range target dimensions at session start. */
	make_target(&target, "127.0.0.1", 3389U, RDP_VERIFY_PIN, certificate_fingerprint);
	target.width = 8193U;
	target.height = 480U;
	session = NULL;
	assert(rdp_app_session_start((struct kl_app *)(void *)&stand_in_storage,
				     (struct kl_window *)(void *)&stand_in_storage,
				     &target, &session) == EINVAL);
	assert(session == NULL);
	printf("start size 8193x480: ok\n");

	/* Rejects out-of-range DemandActive dimensions. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.logon = LOGON_DEMAND_SIZE;
	server.custom_w = 65535U;
	server.custom_h = 65535U;
	run_case("demand active 65535x65535", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_PROTOCOL, 0U);
}

/* Stands in: what the server sends is dropped. */
static int
mem_srv_send_cb(
	void *user,
	const uint8_t *data,
	size_t len)
{
	(void)user;
	(void)data;
	(void)len;
	return 0;
}

/* Accepts the logon of the server under test. */
static void
mem_srv_auth_cb(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct rdp_server **srv_ptr;

	/* The request's user and domain are not used. */
	(void)domain;
	(void)name;
	(void)password;
	srv_ptr = (struct rdp_server **)user;
	(void)rdp_server_accept_auth(*srv_ptr);
}

/* Exercises server rx/info password erasure across whole, chunked, truncated, malformed, and TLS-only flows. */
static void
test_server_password_wipe(
	void)
{
	struct rdp_callbacks scb;
	struct rdp_client_config ccfg;
	struct rdp_server *srv;
	struct rdp_buf cr;
	struct rdp_buf mcs_ci;
	struct rdp_buf ed;
	struct rdp_buf au;
	struct rdp_buf j1;
	struct rdp_buf j2;
	struct rdp_buf j3;
	struct rdp_buf info_sec;
	struct rdp_buf info_mcs;
	struct rdp_buf info_tpkt;
	struct rdp_buf bad_sec;
	struct rdp_buf bad_mcs;
	struct rdp_buf bad_tpkt;
	struct rdp_buf stream;
	struct rdp_buf tmp;
	size_t off;
	size_t step;
	int mode;

	/* Builds the client handshake packets carrying TEST_PASSWORD (with not_searched during construction). */
	not_searched = 1;
	rdp_buf_init(&cr);
	rdp_buf_init(&mcs_ci);
	rdp_buf_init(&ed);
	rdp_buf_init(&au);
	rdp_buf_init(&j1);
	rdp_buf_init(&j2);
	rdp_buf_init(&j3);
	rdp_buf_init(&info_sec);
	rdp_buf_init(&info_mcs);
	rdp_buf_init(&info_tpkt);
	rdp_buf_init(&bad_sec);
	rdp_buf_init(&bad_mcs);
	rdp_buf_init(&bad_tpkt);
	rdp_buf_init(&stream);

	assert(rdp_x224_encode_cr(&cr, RDP_NEG_PROTO_SSL) == RDP_OK);
	rdp_buf_init(&tmp);
	assert(rdp_mcs_encode_connect_initial(&tmp, 640U, 480U, 1, RDP_NEG_PROTO_SSL, 0U) == RDP_OK);
	assert(rdp_x224_encode_dt(&mcs_ci, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_clear(&tmp);
	assert(rdp_mcs_encode_erect_domain(&tmp) == RDP_OK);
	assert(rdp_x224_encode_dt(&ed, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_clear(&tmp);
	assert(rdp_mcs_encode_attach_user_req(&tmp) == RDP_OK);
	assert(rdp_x224_encode_dt(&au, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_clear(&tmp);
	assert(rdp_mcs_encode_channel_join_req(&tmp, 1002U, RDP_MCS_IO_CHANNEL) == RDP_OK);
	assert(rdp_x224_encode_dt(&j1, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_clear(&tmp);
	assert(rdp_mcs_encode_channel_join_req(&tmp, 1002U, 1002U) == RDP_OK);
	assert(rdp_x224_encode_dt(&j2, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_clear(&tmp);
	assert(rdp_mcs_encode_channel_join_req(&tmp, 1002U, RDP_MCS_DRDYNVC_CHANNEL) == RDP_OK);
	assert(rdp_x224_encode_dt(&j3, tmp.data, tmp.len) == RDP_OK);
	rdp_buf_free(&tmp);
	memset(&ccfg, 0, sizeof(ccfg));
	ccfg.width = 640U;
	ccfg.height = 480U;
	ccfg.domain = "ZED";
	ccfg.user_name = TEST_USER;
	ccfg.password = TEST_PASSWORD;
	ccfg.client_name = "test";
	assert(rdp_sec_encode_info_pkt(&info_sec, &ccfg) == RDP_OK);
	assert(rdp_mcs_encode_send_data_req(&info_mcs, 1002U, RDP_MCS_IO_CHANNEL, info_sec.data, info_sec.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&info_tpkt, info_mcs.data, info_mcs.len) == RDP_OK);

	/* Builds a malformed TS_INFO_PACKET whose password field is truncated mid-packet. */
	assert(rdp_buf_append(&bad_sec, info_sec.data, info_sec.len - 2U) == RDP_OK);
	assert(rdp_mcs_encode_send_data_req(&bad_mcs, 1002U, RDP_MCS_IO_CHANNEL, bad_sec.data, bad_sec.len) == RDP_OK);
	assert(rdp_x224_encode_dt(&bad_tpkt, bad_mcs.data, bad_mcs.len) == RDP_OK);
	not_searched = 0;

	/* Modes: 0=whole, 1=100-byte chunks, 2=truncated mid-info disconnect, 3=malformed info, 4=TLS-only without auth cb. */
	for (mode = 0; mode < 5; mode++) {
		memset(&scb, 0, sizeof(scb));
		scb.send_bytes = mem_srv_send_cb;
		if (mode != 4)
			scb.on_auth_request = mem_srv_auth_cb;

		/* A server that already has TLS. */
		srv = rdp_server_create(&scb, &srv, NULL);
		assert(srv != NULL);
		assert(rdp_server_feed(srv, cr.data, cr.len) == RDP_OK);
		assert(rdp_server_tls_established(srv) == RDP_OK);

		/* The password must not be left in what the server frees. */
		not_searched = 1;
		rdp_buf_clear(&stream);
		assert(rdp_buf_append(&stream, mcs_ci.data, mcs_ci.len) == RDP_OK);
		assert(rdp_buf_append(&stream, ed.data, ed.len) == RDP_OK);
		assert(rdp_buf_append(&stream, au.data, au.len) == RDP_OK);
		assert(rdp_buf_append(&stream, j1.data, j1.len) == RDP_OK);
		assert(rdp_buf_append(&stream, j2.data, j2.len) == RDP_OK);
		assert(rdp_buf_append(&stream, j3.data, j3.len) == RDP_OK);
		if (mode == 2)
			assert(rdp_buf_append(&stream, info_tpkt.data, info_tpkt.len - 4U) == RDP_OK);
		else if (mode == 3)
			assert(rdp_buf_append(&stream, bad_tpkt.data, bad_tpkt.len) == RDP_OK);
		else
			assert(rdp_buf_append(&stream, info_tpkt.data, info_tpkt.len) == RDP_OK);

		/* The stream is built. */
		not_searched = 0;

		/* The stream in pieces, or whole. */
		if (mode == 1) {
			for (off = 0U; off < stream.len; off += step) {
				step = stream.len - off;
				if (step > 100U)
					step = 100U;

				/* One piece. */
				(void)rdp_server_feed(srv, stream.data + off, step);
			}
		} else {
			(void)rdp_server_feed(srv, stream.data, stream.len);
		}

		/* The server frees what it holds. */
		rdp_server_destroy(srv);
		assert(atomic_load(&password_left) == 0);
	}

	/* Search again, and wipe the test's buffers. */
	not_searched = 1;
	rdp_buf_wipe(&cr);
	rdp_buf_wipe(&mcs_ci);
	rdp_buf_wipe(&ed);
	rdp_buf_wipe(&au);
	rdp_buf_wipe(&j1);
	rdp_buf_wipe(&j2);
	rdp_buf_wipe(&j3);
	rdp_buf_wipe(&info_sec);
	rdp_buf_wipe(&info_mcs);
	rdp_buf_wipe(&info_tpkt);
	rdp_buf_wipe(&bad_sec);
	rdp_buf_wipe(&bad_mcs);
	rdp_buf_wipe(&bad_tpkt);
	rdp_buf_wipe(&stream);
	not_searched = 0;
	printf("server password wipe (5 modes): ok\n");
}

/* A stop during a handshake that never comes. */
static void
test_cancel(
	void)
{
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int64_t began;
	int64_t took;

	/* A server that says nothing after TLS. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_TLS_SILENT;
	server_start(&server);
	make_target(&target, "127.0.0.1", server.port, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	usleep(200000);
	began = now_ms();
	rdp_app_session_cancel(session);
	took = now_ms() - began;
	assert(took < 100);
	assert(wait_end(session, 1000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	printf("cancel during handshake: ok\n");
}

/* Records the size the client's monitor layout asks for. */
static void
server_on_resize(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct server *server;

	/* The server of this connection. */
	server = user;
	server->asked_w = width;
	server->asked_h = height;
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

/* A RESET_GRAPHICS to the size, with no monitor definitions. */
static void
pdu_reset(
	struct rdp_buf *out,
	uint32_t width,
	uint32_t height)
{
	struct rdp_buf body;

	/* The body of the PDU. */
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

	/* The body of the PDU. */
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

	/* The body of the PDU. */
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

	/* The body of the PDU. */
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

	/* The body of the PDU. */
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

	/* The body of the PDU. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u32_le(&body, frame_id) == RDP_OK);
	put_pdu(out, 0x000CU, &body);
	rdp_buf_free(&body);
}

/* A SOLIDFILL of one rectangle from the origin with one 0x00RRGGBB colour. */
static void
pdu_fill(
	struct rdp_buf *out,
	uint16_t id,
	uint32_t colour,
	uint16_t width,
	uint16_t height)
{
	struct rdp_buf body;

	/* The body of the PDU. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u8(&body, (uint8_t)colour) == RDP_OK);
	assert(rdp_buf_append_u8(&body, (uint8_t)(colour >> 8)) == RDP_OK);
	assert(rdp_buf_append_u8(&body, (uint8_t)(colour >> 16)) == RDP_OK);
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

	/* The body of the PDU. */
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

/* A SURFACE_TO_SURFACE of the rectangle from the origin to one point. */
static void
pdu_surface_copy(
	struct rdp_buf *out,
	uint16_t source,
	uint16_t destination,
	uint16_t width,
	uint16_t height,
	uint16_t x,
	uint16_t y)
{
	struct rdp_buf body;

	/* The body of the PDU. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, source) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, destination) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, height) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 1U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, x) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, y) == RDP_OK);
	put_pdu(out, 0x0005U, &body);
	rdp_buf_free(&body);
}

/* A SURFACE_TO_CACHE of the rectangle from the origin into a slot. */
static void
pdu_to_cache(
	struct rdp_buf *out,
	uint16_t id,
	uint16_t slot,
	uint16_t width,
	uint16_t height)
{
	struct rdp_buf body;

	/* The body of the PDU. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, 5U) == RDP_OK);
	assert(rdp_buf_append_u32_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, slot) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, height) == RDP_OK);
	put_pdu(out, 0x0006U, &body);
	rdp_buf_free(&body);
}

/* A CACHE_TO_SURFACE of a slot to one point. */
static void
pdu_from_cache(
	struct rdp_buf *out,
	uint16_t slot,
	uint16_t id,
	uint16_t x,
	uint16_t y)
{
	struct rdp_buf body;

	/* The body of the PDU. */
	rdp_buf_init(&body);
	assert(rdp_buf_append_u16_le(&body, slot) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, id) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, 1U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, x) == RDP_OK);
	assert(rdp_buf_append_u16_le(&body, y) == RDP_OK);
	put_pdu(out, 0x0007U, &body);
	rdp_buf_free(&body);
}

/*
 * An AVC420 WIRE_TO_SURFACE_1 whose region is the whole surface and whose
 * stream names the stand-in's pictures.
 */
static void
pdu_h264(
	struct rdp_buf *out,
	uint16_t id,
	uint16_t width,
	uint16_t height,
	uint16_t picture_width,
	uint16_t picture_height,
	uint32_t base,
	uint8_t count)
{
	struct rdp_buf stream;

	/* The stream of the codec. */
	rdp_buf_init(&stream);
	assert(rdp_buf_append_u32_le(&stream, 1U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, 0U) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, height) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, 22U) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, 100U) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, 'S') == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, picture_width) == RDP_OK);
	assert(rdp_buf_append_u16_le(&stream, picture_height) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, (uint8_t)base) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, (uint8_t)(base >> 8)) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, (uint8_t)(base >> 16)) == RDP_OK);
	assert(rdp_buf_append_u8(&stream, count) == RDP_OK);
	pdu_bitmap(out, id, 0x000BU, width, height, stream.data, stream.len);
	rdp_buf_free(&stream);
}

/* Forgets the records of the decoders of earlier cases. */
static void
reset_decoder_records(
	void)
{
	memset(decoder_records, 0, sizeof(decoder_records));
	atomic_store(&decoder_opens, 0U);
	atomic_store(&decoder_closes, 0U);
	atomic_store(&scale_calls, 0);
}

/* Starts a server and a session against it. */
static struct rdp_app_session *
start_script(
	struct server *server,
	int verify,
	const char *pin)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;

	/* The server and the session of the scene. */
	server_start(server);
	make_target(&target, "127.0.0.1", server->port, verify, pin);
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	return session;
}

/* Takes the screen of the session, whose size must be width x height. */
static uint32_t *
copy_screen(
	struct rdp_app_session *session,
	uint32_t width,
	uint32_t height)
{
	uint32_t *pixels;
	uint32_t got_width;
	uint32_t got_height;

	assert(rdp_app_session_frame_size(session, &got_width, &got_height) == 1);
	assert(got_width == width && got_height == height);
	pixels = malloc((size_t)width * height * sizeof(*pixels));
	assert(pixels != NULL);
	assert(rdp_app_session_copy_frame(session, pixels, width, height) == 1);
	return pixels;
}

/* Set to send the scene of the codecs as one message. */
static int scene_together;

/* Sends the PDUs built so far as their own message, unless the scene is one. */
static void
scene_emit(
	struct server *server,
	struct rdp_buf *pdus)
{
	if (scene_together != 0)
		return;

	/* Sends the PDUs now. */
	server_send_gfx_raw(server, pdus);
	rdp_buf_clear(pdus);
}

/* Fills the 16 x 8 planar picture: red x*8, green y*16, blue 0x7F + x. */
static size_t
planar_picture(
	uint8_t *out)
{
	uint32_t x;
	uint32_t y;

	/* A planar picture without alpha. */
	out[0] = 0x20U;
	for (y = 0U; y < 8U; y++) {
		for (x = 0U; x < 16U; x++) {
			out[1U + y * 16U + x] = (uint8_t)(x * 8U);
			out[129U + y * 16U + x] = (uint8_t)(y * 16U);
			out[257U + y * 16U + x] = (uint8_t)(0x7FU + x);
		}
	}

	/* The bytes written. */
	return 385U;
}

/* Two surfaces and three more, every codec and copy, in frame 7; a fill in frame 8. */
static void
script_codecs(
	struct server *server)
{
	struct rdp_buf pdus;
	uint8_t planar[385];
	size_t planar_length;
	int graphics;

	/* Not before the graphics. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* The PDUs of this step. */
	rdp_buf_init(&pdus);
	if (server->step == 0) {
		server->step = 1;
		planar_length = planar_picture(planar);
		pdu_reset(&pdus, 320U, 240U);
		scene_emit(server, &pdus);
		pdu_delete(&pdus, 0U);
		pdu_create(&pdus, 1U, 64U, 48U);
		pdu_create(&pdus, 2U, 100U, 80U);
		pdu_create(&pdus, 3U, 150U, 70U);
		pdu_create(&pdus, 4U, 40U, 30U);
		scene_emit(server, &pdus);
		pdu_map(&pdus, 1U, 0U, 0U);
		pdu_map(&pdus, 2U, 150U, 100U);
		pdu_map(&pdus, 3U, 0U, 170U);
		pdu_map(&pdus, 4U, 250U, 0U);
		scene_emit(server, &pdus);
		pdu_start(&pdus, 7U);
		scene_emit(server, &pdus);
		pdu_fill(&pdus, 1U, 0x112233U, 64U, 48U);
		scene_emit(server, &pdus);
		pdu_fill(&pdus, 2U, 0x445566U, 100U, 80U);
		scene_emit(server, &pdus);
		pdu_bitmap(&pdus, 2U, 0x000AU, 16U, 8U, planar, planar_length);
		scene_emit(server, &pdus);
		pdu_surface_copy(&pdus, 1U, 2U, 20U, 10U, 40U, 40U);
		scene_emit(server, &pdus);
		pdu_to_cache(&pdus, 2U, 1U, 16U, 8U);
		scene_emit(server, &pdus);
		pdu_from_cache(&pdus, 1U, 1U, 30U, 30U);
		scene_emit(server, &pdus);
		pdu_bitmap(&pdus, 4U, 0x0008U, 40U, 30U, clear_made_0, sizeof(clear_made_0));
		scene_emit(server, &pdus);
		pdu_bitmap(&pdus, 3U, 0x0003U, 150U, 70U, rfx_made_rlgr3, sizeof(rfx_made_rlgr3));
		scene_emit(server, &pdus);
		pdu_end(&pdus, 7U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 1 && server->acks >= 1U) {
		server->step = 2;
		pdu_start(&pdus, 8U);
		pdu_fill(&pdus, 1U, 0x0A0B0CU, 8U, 8U);
		pdu_end(&pdus, 8U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 2 && server->acks >= 2U) {
		server->close_now = 1;
	}

	/* The buffer is done. */
	rdp_buf_free(&pdus);
}

/* The pixel of the codec scene after frame 8. */
static uint32_t
codec_pixel(
	uint32_t x,
	uint32_t y)
{
	uint32_t want;

	/* Surface 1 (64 x 48 at the origin): filled, pasted from the cache, then filled again. */
	if (x < 64U && y < 48U) {
		if (x < 8U && y < 8U)
			return 0xFF0A0B0CU;

		/* The patch pasted from the cache. */
		if (x >= 30U && x < 46U && y >= 30U && y < 38U) {
			return 0xFF000000U | (((x - 30U) * 8U) << 16) |
			       (((y - 30U) * 16U) << 8) | (0x7FU + (x - 30U));
		}

		/* The fill of surface 1. */
		return 0xFF112233U;
	}

	/* Surface 2 (100 x 80 at 150, 100): the planar picture and the copy of surface 1. */
	if (x >= 150U && x < 250U && y >= 100U && y < 180U) {
		if (x < 166U && y < 108U) {
			return 0xFF000000U | (((x - 150U) * 8U) << 16) |
			       (((y - 100U) * 16U) << 8) | (0x7FU + (x - 150U));
		}

		/* A patch copied into surface 2. */
		if (x >= 190U && x < 210U && y >= 140U && y < 150U)
			return 0xFF112233U;

		/* The fill of surface 2. */
		return 0xFF445566U;
	}

	/* Surface 3 (RemoteFX, 150 x 70 at 0, 170); a pixel no rectangle covers stays black. */
	if (x < 150U && y >= 170U) {
		want = rfx_made_pixels[(y - 170U) * 150U + x];
		if (want == 0xFF000000U + (y - 170U) * 150U + x)
			want = 0xFF000000U;

		/* The RemoteFX pixel. */
		return want;
	}

	/* Surface 4 (ClearCodec, 40 x 30 at 250, 0). */
	if (x >= 250U && x < 290U && y < 30U)
		return clear_made_0_pixels[y * 40U + (x - 250U)];

	/* Nothing is mapped here. */
	return 0xFF000000U;
}

/*
 * A: every codec and copy, each PDU its own message.  B: the same PDUs as one
 * message in DRDYNVC pieces.  Each must give the same screen and two acks.
 */
static void
test_screen_codecs(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	uint32_t want;

	/* Once PDU by PDU, once all together. */
	for (scene_together = 0; scene_together <= 1; scene_together++) {
		reset_decoder_records();
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.script = script_codecs;
		session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
		assert(wait_end(session, 10000, &end) == 1);
		assert(end.reason == RDP_END_CLOSED);
		pixels = copy_screen(session, 320U, 240U);
		for (y = 0U; y < 240U; y++) {
			for (x = 0U; x < 320U; x++) {
				want = codec_pixel(x, y);
				if (pixels[y * 320U + x] != want) {
					printf("codec scene %d: %u,%u is %08x, not %08x\n", scene_together,
					       x, y, pixels[y * 320U + x], want);
					assert(0);
				}
			}
		}

		/* The case is over. */
		free(pixels);
		rdp_app_session_stop(session);
		server_stop(&server);
		forget_posts();
		assert(server.acks == 2U);
		assert(atomic_load(&decoder_opens) == 0U);
		assert(atomic_load(&password_left) == 0);
		if (scene_together == 0)
			printf("screen of every codec: ok\n");
		else
			printf("screen of every codec in pieces: ok\n");
	}
}

/* Five 200 x 200 surfaces with H.264 pictures; four decoders are kept. */
static void
script_h264(
	struct server *server)
{
	static const uint16_t places[5][2] = {
		{ 0U, 0U }, { 200U, 0U }, { 400U, 0U }, { 0U, 200U }, { 200U, 200U }
	};
	struct rdp_buf pdus;
	uint16_t id;
	int graphics;

	/* Not before the graphics. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* The PDUs of this step. */
	rdp_buf_init(&pdus);
	if (server->step == 0) {
		server->step = 1;
		pdu_reset(&pdus, 640U, 480U);
		pdu_delete(&pdus, 0U);
		for (id = 1U; id <= 5U; id++) {
			pdu_create(&pdus, id, 200U, 200U);
			pdu_map(&pdus, id, places[id - 1U][0], places[id - 1U][1]);
		}

		/* A frame with a picture for each surface. */
		pdu_start(&pdus, 1U);
		for (id = 1U; id <= 5U; id++)
			pdu_fill(&pdus, id, 0x101010U, 200U, 200U);

		/* Larger, smaller, none, and two pictures. */
		pdu_h264(&pdus, 1U, 200U, 200U, 208U, 208U, 0x000100U, 1U);
		pdu_h264(&pdus, 2U, 200U, 200U, 100U, 100U, 0x200000U, 1U);
		pdu_h264(&pdus, 3U, 200U, 200U, 200U, 200U, 0x700000U, 0U);
		pdu_h264(&pdus, 4U, 200U, 200U, 200U, 200U, 0x300000U, 2U);
		pdu_end(&pdus, 1U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 1 && server->acks >= 1U) {
		/* Surface 1 again, then surface 5: surface 2's decoder is the oldest. */
		server->step = 2;
		pdu_start(&pdus, 2U);
		pdu_h264(&pdus, 1U, 200U, 200U, 208U, 208U, 0x400000U, 1U);
		pdu_h264(&pdus, 5U, 200U, 200U, 200U, 200U, 0x600000U, 1U);
		pdu_end(&pdus, 2U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 2 && server->acks >= 2U) {
		/* Surface 2 again: a new decoder, in place of surface 3's. */
		server->step = 3;
		pdu_start(&pdus, 3U);
		pdu_h264(&pdus, 2U, 200U, 200U, 100U, 100U, 0x500000U, 1U);
		pdu_end(&pdus, 3U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 3 && server->acks >= 3U) {
		server->step = 4;
		pdu_delete(&pdus, 1U);
		pdu_start(&pdus, 4U);
		pdu_end(&pdus, 4U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 4 && server->acks >= 4U) {
		server->step = 5;
		server->closes_seen = atomic_load(&decoder_closes);
		server->close_now = 1;
	}

	/* The buffer is done. */
	rdp_buf_free(&pdus);
}

/* The colour the stand-in gives at x, y of a picture that counts from base. */
static uint32_t
numbered(
	uint32_t base,
	uint32_t x,
	uint32_t y)
{
	return 0xFF000000U | ((base + y * 256U + x) & 0xFFFFFFU);
}

/* C: each surface has its own decoder, at most four, and no picture is scaled. */
static void
test_screen_h264(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	uint32_t want;
	uint32_t sx;
	uint32_t sy;
	size_t at;

	/* A new server and decoders. */
	reset_decoder_records();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_h264;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_CLOSED);
	pixels = copy_screen(session, 640U, 480U);
	for (y = 0U; y < 480U; y++) {
		for (x = 0U; x < 640U; x++) {
			sx = x % 200U;
			sy = y % 200U;
			want = 0xFF000000U;
			if (y < 200U && x < 600U)
				want = 0xFF101010U;

			/* The second row of surfaces. */
			if (y >= 200U && y < 400U && x < 400U)
				want = 0xFF101010U;

			/* The first surface's picture. */
			if (y < 200U && x < 200U)
				want = numbered(0x400000U, sx, sy);

			/* The second surface's picture. */
			if (y < 200U && x >= 200U && x < 400U && sx < 100U && sy < 100U)
				want = numbered(0x500000U, sx, sy);

			/* The third surface's picture. */
			if (y >= 200U && y < 400U && x < 200U)
				want = numbered(0x310000U, sx, sy);

			/* The fourth surface's picture. */
			if (y >= 200U && y < 400U && x >= 200U && x < 400U)
				want = numbered(0x600000U, sx, sy);

			/* The first wrong pixel fails the test. */
			if (pixels[y * 640U + x] != want) {
				printf("H.264 screen: %u,%u is %08x, not %08x\n", x, y,
				       pixels[y * 640U + x], want);
				assert(0);
			}
		}
	}

	/* The case is over. */
	free(pixels);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();

	/* Six decoders: surfaces 1 to 5, then surface 2 again. */
	assert(server.closes_seen == 3U);
	assert(atomic_load(&decoder_opens) == 6U);
	assert(atomic_load(&decoder_closes) == 6U);
	assert(decoder_records[1].closed_at == 1U);
	assert(decoder_records[2].closed_at == 2U);
	assert(decoder_records[0].closed_at == 3U);
	for (at = 0U; at < 6U; at++) {
		assert(decoder_records[at].width == 200U && decoder_records[at].height == 200U);
		assert(decoder_records[at].colour_present == 1);
		assert(decoder_records[at].colour_matrix == MEDIA_COLOUR_709);
		assert(decoder_records[at].full_range == 1);
		assert(decoder_records[at].closed_at != 0U);
	}

	/* The password was wiped. */
	assert(atomic_load(&password_left) == 0);
	printf("screen of H.264 surfaces: ok\n");
}

/* Sends a new output size once the client's monitor layout asks for it. */
static void
script_resize(
	struct server *server)
{
	if (server->step != 0 || server->asked_w == 0U)
		return;

	/* Asks for the new size once. */
	server->step = 1;
	assert(rdp_server_resize(server->rdp, server->asked_w, server->asked_h) == RDP_OK);
	server_send_dummy_frame(server);
}

/* D: the window's new size goes to the server, whose screen then has it. */
static void
test_screen_resize(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint32_t width;
	uint32_t height;
	int64_t until;
	int64_t now;

	/* A new server and decoders. */
	reset_decoder_records();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_resize;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	assert(wait_connected(session, 10000) == 1);
	rdp_app_session_request_resize(session, 800U, 600U);
	width = 0U;
	height = 0U;
	now = now_ms();
	until = now + 10000;
	while (now < until && (width != 800U || height != 600U)) {
		(void)rdp_app_session_frame_size(session, &width, &height);
		usleep(5000);
		now = now_ms();
	}

	/* The new size arrived. */
	assert(width == 800U && height == 600U);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 2000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	assert(atomic_load(&decoder_opens) == atomic_load(&decoder_closes));
	assert(atomic_load(&password_left) == 0);
	printf("screen resize: ok\n");
}

/* A surface filled with a codec this client does not decode. */
static void
script_bad_codec(
	struct server *server)
{
	static const uint8_t data[4] = { 0U, 0U, 0U, 0U };
	struct rdp_buf pdus;
	int graphics;

	/* Once, when the graphics are up. */
	if (server->step != 0)
		return;

	/* Not before them. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* The scene is sent once. */
	server->step = 1;
	rdp_buf_init(&pdus);
	pdu_create(&pdus, 1U, 16U, 16U);
	pdu_bitmap(&pdus, 1U, 0x0009U, 16U, 16U, data, sizeof(data));
	server_send_gfx_raw(server, &pdus);
	rdp_buf_free(&pdus);
}

/* F: an unsupported codec ends the session and is named. */
static void
test_screen_refused_codec(
	void)
{
	static struct server server;

	/* A new server. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_bad_codec;
	run_case("screen codec 9", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_GRAPHICS, 9U);
}

/* Three frames of the one stream of a Display Sink connection. */
static void
script_one_stream(
	struct server *server)
{
	int graphics;

	/* Once the graphics are up. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* A frame each time the last is acknowledged, three in all. */
	if (server->step < 3 && server->acks >= (uint32_t)server->step) {
		server->step++;
		server_send_dummy_frame(server);
	} else if (server->step == 3 && server->acks >= 3U) {
		server->close_now = 1;
	}
}

/*
 * G: without a PIN the one stream is decoded by one decoder opened at the
 * start and scaled to the desktop, and each frame is acknowledged once.
 */
static void
test_screen_one_stream(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint32_t *pixels;
	size_t at;

	/* A decoder that produces pictures. */
	reset_decoder_records();
	atomic_store(&decoder_produce, 1);
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_one_stream;
	session = start_script(&server, RDP_VERIFY_NONE, NULL);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_CLOSED);
	pixels = copy_screen(session, 640U, 480U);
	for (at = 0U; at < 640U * 480U; at++)
		assert(pixels[at] == 0x5A5A5A5AU);

	/* The case is over. */
	free(pixels);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	atomic_store(&decoder_produce, 0);
	assert(server.acks == 3U);
	assert(atomic_load(&scale_calls) == 3);
	assert(atomic_load(&scale_width) == 640 && atomic_load(&scale_height) == 480);
	assert(atomic_load(&decoder_opens) == 1U && atomic_load(&decoder_closes) == 1U);
	assert(decoder_records[0].colour_present == 0 && decoder_records[0].full_range == 0);
	assert(atomic_load(&password_left) == 0);
	printf("one stream without a PIN: ok\n");
}

/* How far the test has asked the damage script to go. */
static atomic_int damage_go;

/* A frame that fills one mapped surface with a colour. */
static void
send_fill(
	struct server *server,
	uint32_t frame_id,
	uint16_t id,
	uint32_t colour,
	uint16_t width,
	uint16_t height)
{
	struct rdp_buf pdus;

	/* One frame of one fill. */
	rdp_buf_init(&pdus);
	pdu_start(&pdus, frame_id);
	pdu_fill(&pdus, id, colour, width, height);
	pdu_end(&pdus, frame_id);
	server_send_gfx_raw(server, &pdus);
	rdp_buf_free(&pdus);
}

/* The screen of the damage test, one step each time the test asks. */
static void
script_damage(
	struct server *server)
{
	struct rdp_buf pdus;
	int go;
	int graphics;

	/* Not before the graphics. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* The step the test asks for. */
	go = atomic_load(&damage_go);
	rdp_buf_init(&pdus);
	if (server->step == 0) {
		/* 640 by 480: a surface over all of it, one of 8 by 16 and one of 32 by 8. */
		server->step = 1;
		pdu_reset(&pdus, 640U, 480U);
		pdu_delete(&pdus, 0U);
		pdu_create(&pdus, 1U, 640U, 480U);
		pdu_create(&pdus, 2U, 8U, 16U);
		pdu_create(&pdus, 3U, 32U, 8U);
		pdu_map(&pdus, 1U, 0U, 0U);
		pdu_map(&pdus, 2U, 100U, 200U);
		pdu_map(&pdus, 3U, 300U, 400U);
		pdu_start(&pdus, 1U);
		pdu_fill(&pdus, 1U, 0x101010U, 640U, 480U);
		pdu_fill(&pdus, 2U, 0x202020U, 8U, 16U);
		pdu_fill(&pdus, 3U, 0x303030U, 32U, 8U);
		pdu_end(&pdus, 1U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 1 && go >= 1) {
		server->step = 2;
		send_fill(server, 2U, 2U, 0x404040U, 8U, 16U);
	} else if (server->step == 2 && go >= 2) {
		server->step = 3;
		send_fill(server, 3U, 2U, 0x505050U, 8U, 16U);
		send_fill(server, 4U, 3U, 0x606060U, 32U, 8U);
	} else if (server->step == 3 && go >= 3) {
		/* A larger output. */
		server->step = 4;
		pdu_reset(&pdus, 800U, 600U);
		pdu_start(&pdus, 5U);
		pdu_end(&pdus, 5U);
		server_send_gfx_raw(server, &pdus);
	} else if (server->step == 4 && go >= 4) {
		/* A frame that changes nothing, then a change outside a 200 by 100 window. */
		server->step = 5;
		pdu_start(&pdus, 6U);
		pdu_end(&pdus, 6U);
		server_send_gfx_raw(server, &pdus);
		send_fill(server, 7U, 3U, 0x707070U, 32U, 8U);
	}

	/* The buffer is done. */
	rdp_buf_free(&pdus);
}

/* How many FRAME posts the session has sent. */
static unsigned
frame_posts(
	const struct rdp_app_session *session)
{
	unsigned count;
	size_t at;

	/* Count the session's frame posts. */
	count = 0U;
	pthread_mutex_lock(&post_lock);
	for (at = 0U; at < post_count; at++) {
		if (posts[at].code == RDP_APP_POST_FRAME && posts[at].data == (const void *)session)
			count++;
	}

	/* The posts seen. */
	pthread_mutex_unlock(&post_lock);
	return count;
}

/* Asks the script for a step and waits until the session has posted this many frames. */
static void
damage_step(
	const struct rdp_app_session *session,
	int go,
	unsigned frames)
{
	int64_t until;
	int64_t now;
	unsigned posted;

	/* The next step of the script, then its frames. */
	atomic_store(&damage_go, go);
	until = now_ms() + 10000;
	for (;;) {
		posted = frame_posts(session);
		if (posted >= frames)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* No more came. */
	assert(frame_posts(session) == frames);
}

/* A mark in every pixel, so that what a take did not write is seen. */
static void
mark_pixels(
	uint32_t *pixels,
	size_t count)
{
	size_t at;

	/* A value no frame writes. */
	for (at = 0U; at < count; at++)
		pixels[at] = 0xDEADBEEFU;
}

/* Every pixel outside the rectangle still holds the mark. */
static void
expect_marks_outside(
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	const struct kl_rect *part)
{
	uint32_t x;
	uint32_t y;

	/* Every pixel of the picture. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			if ((int)x >= part->x && (int)x < part->x + part->width &&
			    (int)y >= part->y && (int)y < part->y + part->height)
				continue;
			assert(pixels[y * width + x] == 0xDEADBEEFU);
		}
	}
}

/* The window takes only what changed of the screen since it last took it. */
static void
test_screen_damage(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	struct kl_rect part;
	uint32_t *pixels;
	uint32_t *copy;
	int kind;

	/* The server waits for the test's steps. */
	atomic_store(&damage_go, 0);
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_damage;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	pixels = malloc(800U * 600U * sizeof(*pixels));
	assert(pixels != NULL);

	/* The first picture is taken whole. */
	damage_step(session, 0, 1U);
	mark_pixels(pixels, 640U * 480U);
	kind = rdp_app_session_take_frame(session, pixels, 640U, 480U, 0, &part);
	assert(kind == RDP_APP_FRAME_WHOLE);
	assert(part.x == 0 && part.y == 0 && part.width == 640 && part.height == 480);
	assert(pixels[0] == 0xFF101010U && pixels[200U * 640U + 100U] == 0xFF202020U);
	assert(pixels[400U * 640U + 300U] == 0xFF303030U);

	/* One fill of 8 by 16: only that rectangle is written; a copy of the whole takes nothing away. */
	damage_step(session, 1, 2U);
	copy = copy_screen(session, 640U, 480U);
	free(copy);
	mark_pixels(pixels, 640U * 480U);
	kind = rdp_app_session_take_frame(session, pixels, 640U, 480U, 0, &part);
	assert(kind == RDP_APP_FRAME_PART);
	assert(part.x == 100 && part.y == 200 && part.width == 8 && part.height == 16);
	assert(pixels[200U * 640U + 100U] == 0xFF404040U && pixels[215U * 640U + 107U] == 0xFF404040U);
	expect_marks_outside(pixels, 640U, 480U, &part);

	/* Nothing new after it was taken. */
	kind = rdp_app_session_take_frame(session, pixels, 640U, 480U, 0, &part);
	assert(kind == RDP_APP_FRAME_NONE);

	/* Two frames before a take: the rectangle around both. */
	damage_step(session, 2, 4U);
	mark_pixels(pixels, 640U * 480U);
	kind = rdp_app_session_take_frame(session, pixels, 640U, 480U, 0, &part);
	assert(kind == RDP_APP_FRAME_PART);
	assert(part.x == 100 && part.y == 200 && part.width == 232 && part.height == 208);
	assert(pixels[200U * 640U + 100U] == 0xFF505050U && pixels[400U * 640U + 300U] == 0xFF606060U);
	assert(pixels[300U * 640U + 200U] == 0xFF101010U);
	expect_marks_outside(pixels, 640U, 480U, &part);

	/* The server's screen grows: whole again. */
	damage_step(session, 3, 5U);
	mark_pixels(pixels, 800U * 600U);
	kind = rdp_app_session_take_frame(session, pixels, 800U, 600U, 0, &part);
	assert(kind == RDP_APP_FRAME_WHOLE);
	assert(part.x == 0 && part.y == 0 && part.width == 800 && part.height == 600);
	assert(pixels[0] == 0xFF101010U && pixels[500U * 800U + 700U] == 0xFF000000U);

	/* A frame without a change posts nothing; a change outside the window is not copied. */
	damage_step(session, 4, 6U);
	mark_pixels(pixels, 200U * 100U);
	kind = rdp_app_session_take_frame(session, pixels, 200U, 100U, 0, &part);
	assert(kind == RDP_APP_FRAME_NONE);
	assert(pixels[0] == 0xDEADBEEFU && pixels[200U * 100U - 1U] == 0xDEADBEEFU);

	/* Asked for the whole, the window's part of the picture is copied. */
	kind = rdp_app_session_take_frame(session, pixels, 200U, 100U, 1, &part);
	assert(kind == RDP_APP_FRAME_WHOLE);
	assert(part.width == 200 && part.height == 100 && pixels[0] == 0xFF101010U);

	/* The session is over. */
	free(pixels);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 2000, &end) == 1);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	printf("screen damage: ok\n");
}

/* One frame at the desktop's size, then a larger one that cannot be held. */
static void
script_grow(
	struct server *server)
{
	int graphics;

	/* Once the graphics are up. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* A first frame, then a larger screen that cannot be held. */
	if (server->step == 0) {
		server->step = 1;
		server_send_dummy_frame(server);
	} else if (server->step == 1 && server->acks >= 1U) {
		server->step = 2;
		atomic_store(&realloc_fail_above, 640U * 480U * 4U);
		assert(rdp_server_resize(server->rdp, 800U, 600U) == RDP_OK);
		server_send_dummy_frame(server);
	}
}

/* A decoder that cannot open, and a screen that cannot grow, end the session. */
static void
test_screen_memory(
	void)
{
	static struct server server;

	/* A new server without a decoder. */
	reset_decoder_records();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_one_stream;
	atomic_store(&decoder_fails, 1);
	run_case("screen without a decoder", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_DECODER, 0U);
	atomic_store(&decoder_fails, 0);
	assert(atomic_load(&decoder_opens) == 0U);

	/* A server whose decoder is never opened. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_grow;
	run_case("screen that cannot grow", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_MEMORY, 0U);
	atomic_store(&realloc_fail_above, 0U);
	assert(atomic_load(&decoder_opens) == atomic_load(&decoder_closes));
}

/* Activates the session again a second after the deactivation. */
static void
script_late_activation(
	struct server *server)
{
	struct rdp_buf io;
	int64_t elapsed;

	/* Once, a second after the deactivation. */
	if (server->step != 0 || server->connected == 0)
		return;

	/* Too early. */
	elapsed = now_ms() - server->step_time;
	if (elapsed < 1000)
		return;

	/* The request is sent once. */
	server->step = 1;
	rdp_buf_init(&io);
	assert(rdp_sec_encode_demand_active(&io, 0x000103EAU, 640U, 480U, RDP_MCS_IO_CHANNEL) == RDP_OK);
	server_send_io_raw(server, &io);
	rdp_buf_clear(&io);
	assert(rdp_sec_encode_share_data_fontmap(&io, 0x000103EAU, RDP_MCS_IO_CHANNEL) == RDP_OK);
	server_send_io_raw(server, &io);
	rdp_buf_free(&io);
}

/* Runs a session against a server that never opens a graphics channel. */
static int64_t
run_without_graphics(
	struct server *server,
	enum rdp_end_reason reason)
{
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int64_t began;
	int64_t took;

	/* A server that never sends graphics. */
	server->mode = SERVER_SESSION;
	server->mute = 1;
	began = now_ms();
	session = start_script(server, RDP_VERIFY_PIN, certificate_fingerprint);
	assert(wait_end(session, 10000, &end) == 1);
	took = now_ms() - began;
	if (end.reason != reason)
		printf("no graphics: reason %d, expected %d\n", (int)end.reason, (int)reason);

	/* The case ends for the expected reason. */
	assert(end.reason == reason);
	assert(end.error_info == 0U);
	rdp_app_session_stop(session);
	server_stop(server);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	return took;
}

/*
 * E: a server that does not agree to the graphics within the time limit ends
 * the session; one that agrees keeps it, and a reactivation has its own limit.
 */
static void
test_screen_time_limit(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int64_t took;

	/* A server that says nothing about graphics. */
	memset(&server, 0, sizeof(server));
	took = run_without_graphics(&server, RDP_END_GRAPHICS);
	assert(took >= 1400 && took < 8000);
	printf("screen graphics time limit: ok\n");

	/* The reactivation's limit wins while it runs. */
	memset(&server, 0, sizeof(server));
	server.after = AFTER_DEACTIVATE;
	(void)run_without_graphics(&server, RDP_END_TIMEOUT);
	printf("screen reactivation limit first: ok\n");

	/* After it the graphics have their whole limit again: 1 s, then 1.5 s more. */
	memset(&server, 0, sizeof(server));
	server.after = AFTER_DEACTIVATE_LATE;
	server.script = script_late_activation;
	took = run_without_graphics(&server, RDP_END_GRAPHICS);
	assert(took >= 2300 && took < 8000);
	printf("screen graphics limit after reactivation: ok\n");

	/* A server that agrees keeps the session past the limit. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	assert(wait_connected(session, 10000) == 1);
	usleep(2500000);
	assert(rdp_app_session_end(session, &end) == 0);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 2000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	server_stop(&server);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	printf("screen agreed graphics keep the session: ok\n");
}

/* The codec scene, then two and a half seconds before the close, so that a window ends. */
static void
script_lines(
	struct server *server)
{
	int64_t elapsed;

	/* The codec scene comes first. */
	if (server->step < 2 || (server->step == 2 && server->acks < 2U)) {
		script_codecs(server);
		return;
	}

	/* A pause after the scene. */
	if (server->step == 2) {
		server->step = 3;
		server->step_time = now_ms();
		return;
	}

	/* Then the case's next step. */
	elapsed = now_ms() - server->step_time;
	if (elapsed >= 2500)
		server->close_now = 1;
}

/*
 * Runs one session with KEILAND_RDP_LOG set to value (unset for NULL) against
 * the server, and gives what it wrote to stderr, up to TEST_LINES - 1 bytes.
 */
static void
capture_lines(
	struct server *server,
	const char *value,
	const char *host,
	const char *pin,
	char *lines,
	uint16_t *port)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	char path[512];
	ssize_t got;
	size_t length;
	int saved;
	int file;

	/* The variable is set before the server's thread exists. */
	if (value != NULL)
		assert(setenv("KEILAND_RDP_LOG", value, 1) == 0);
	else
		assert(unsetenv("KEILAND_RDP_LOG") == 0);

	/* stderr goes into a file while the session runs. */
	snprintf(path, sizeof(path), "%s/lines.txt", certificate_dir);
	file = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	assert(file >= 0);
	fflush(stderr);
	saved = dup(2);
	assert(saved >= 0 && dup2(file, 2) == 2);

	/* The session under the capture. */
	server_start(server);
	*port = server->port;
	make_target(&target, host, server->port, RDP_VERIFY_PIN, pin);
	snprintf(target.domain, sizeof(target.domain), "%s", TEST_DOMAIN);
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	assert(wait_end(session, 15000, &end) == 1);
	rdp_app_session_stop(session);
	server_stop(server);
	forget_posts();

	/* The standard error is restored. */
	fflush(stderr);
	assert(dup2(saved, 2) == 2);
	close(saved);
	assert(lseek(file, 0, SEEK_SET) == 0);
	length = 0U;
	for (;;) {
		got = read(file, lines + length, TEST_LINES - 1U - length);
		if (got <= 0)
			break;

		/* Keep what was read. */
		length += (size_t)got;
	}

	/* The text ends here. */
	lines[length] = '\0';
	close(file);
	assert(unsetenv("KEILAND_RDP_LOG") == 0);
	assert(atomic_load(&password_left) == 0);
}

/* Requires each expected line to come, in this order. */
static void
expect_lines(
	const char *lines,
	const char *const *expected,
	size_t count)
{
	const char *at;
	const char *found;
	size_t i;

	/* Each expected line in order. */
	at = lines;
	for (i = 0U; i < count; i++) {
		found = strstr(at, expected[i]);
		if (found == NULL) {
			printf("diagnostic lines miss \"%s\" in:\n%s", expected[i], lines);
			assert(0);
		}

		/* Search on from here. */
		at = found + strlen(expected[i]);
	}
}

/* Requires none of the connection's names, addresses, secrets or certificate. */
static void
expect_no_secrets(
	const char *lines,
	uint16_t port)
{
	char number[16];
	char fingerprint[9];

	/* The port and the fingerprint's start, as the lines show them. */
	snprintf(number, sizeof(number), "%u", (unsigned)port);
	snprintf(fingerprint, sizeof(fingerprint), "%.8s", certificate_fingerprint);
	assert(strstr(lines, "127.0.0.1") == NULL);
	assert(strstr(lines, "localhost") == NULL);
	assert(strstr(lines, number) == NULL);
	assert(strstr(lines, TEST_USER) == NULL);
	assert(strstr(lines, TEST_DOMAIN) == NULL);
	assert(strstr(lines, TEST_PASSWORD) == NULL);
	assert(strstr(lines, fingerprint) == NULL);
	assert(strstr(lines, "Microsoft::") == NULL);
}

/*
 * H: with KEILAND_RDP_LOG exactly 1 the session writes its stages and numbers
 * in order, else nothing; no line names anyone or anything of the server.
 */
static void
test_diagnostic_lines(
	void)
{
	static const char *const silent[] = { NULL, "0", "yes" };
	static const char *const scene[] = {
		"rdp: stage resolve\n", "rdp: stage connect\n", "rdp: stage negotiate\n",
		"rdp: protocol 0x2\n", "rdp: stage tls\n", "rdp: stage logon\n",
		"rdp: credssp server version 6\n", "rdp: stage connected\n",
		"rdp: stage graphics\n", "rdp: graphics caps 0x80105\n", "rdp: output 320x240\n",
		"rdp: surface 40x30\n", "rdp: channels opened 2 refused 0\n",
		"rdp: frames 2 h264 0/0 clear 1/1200 rfx 1/10500 planar 1/128 raw 0/0\n",
		"rdp: end 20 info 0x0 frames 2\n"
	};
	static const char *const refused[] = {
		"rdp[2]: stage resolve\n", "rdp[2]: stage tls\n", "rdp[2]: end 11 info 0xc000006d frames 0\n"
	};
	static const char *const old_version[] = {
		"rdp[3]: credssp server version 4\n", "rdp[3]: end 14 info 0x4 frames 0\n"
	};
	static const char *const changed[] = {
		"rdp[4]: stage tls\n", "rdp[4]: end 8 info 0x0 frames 0\n"
	};
	static const char *const codec[] = {
		"rdp[5]: stage graphics\n", "rdp[5]: end 17 info 0x9 frames 0\n"
	};
	static const char *const reactivated[] = {
		"rdp[6]: stage connected\n", "rdp[6]: stage reactivating\n", "rdp[6]: stage active\n",
		"rdp[6]: end 17 info 0x0 frames 0\n"
	};
	static struct server server;
	static char lines[TEST_LINES];
	uint16_t port;
	size_t i;

	/* Anything but 1 writes nothing. */
	for (i = 0U; i < sizeof(silent) / sizeof(silent[0]); i++) {
		reset_decoder_records();
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.use_nla = 1;
		server.after = AFTER_CLOSE;
		capture_lines(&server, silent[i], "127.0.0.1", certificate_fingerprint, lines, &port);
		assert(lines[0] == '\0');
	}

	/* No line was written. */
	printf("diagnostic lines off: ok\n");

	/* A whole session with NLA and the screen of every codec. */
	reset_decoder_records();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.use_nla = 1;
	server.script = script_lines;
	scene_together = 0;
	capture_lines(&server, "1", "127.0.0.1", certificate_fingerprint, lines, &port);
	printf("%s", lines);
	expect_lines(lines, scene, sizeof(scene) / sizeof(scene[0]));
	expect_no_secrets(lines, port);
	printf("diagnostic lines of a session: ok\n");

	/* A password turned down. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_AUTH_ERRCODE;
	server.code = 0xC000006DU;
	capture_lines(&server, "1", "127.0.0.1", certificate_fingerprint, lines, &port);
	expect_lines(lines, refused, sizeof(refused) / sizeof(refused[0]));
	expect_no_secrets(lines, port);

	/* A server of an old CredSSP. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_NLA_CUSTOM;
	server.nla_fault = NLA_FAULT_OLD_VERSION;
	capture_lines(&server, "1", "127.0.0.1", certificate_fingerprint, lines, &port);
	expect_lines(lines, old_version, sizeof(old_version) / sizeof(old_version[0]));
	expect_no_secrets(lines, port);

	/* A certificate other than the remembered one. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	capture_lines(&server, "1", "127.0.0.1", TEST_OTHER_PIN, lines, &port);
	expect_lines(lines, changed, sizeof(changed) / sizeof(changed[0]));
	expect_no_secrets(lines, port);

	/* A codec that is not decoded, by the host's name. */
	reset_decoder_records();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_bad_codec;
	capture_lines(&server, "1", "localhost", certificate_fingerprint, lines, &port);
	expect_lines(lines, codec, sizeof(codec) / sizeof(codec[0]));
	expect_no_secrets(lines, port);
	printf("diagnostic lines of failures: ok\n");

	/* A reactivation, on a server that never agrees to the graphics. */
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.mute = 1;
	server.after = AFTER_DEACTIVATE_LATE;
	server.script = script_late_activation;
	capture_lines(&server, "1", "127.0.0.1", certificate_fingerprint, lines, &port);
	expect_lines(lines, reactivated, sizeof(reactivated) / sizeof(reactivated[0]));
	expect_no_secrets(lines, port);
	printf("diagnostic lines of a reactivation: ok\n");
}

/* A hundred sessions started and stopped at once, against a silent port. */
static void
test_stress(
	void)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	uint16_t port;
	int fd;
	int round;

	/* A listener that accepts into its queue. */
	fd = listen_loopback(128, &port);
	make_target(&target, "127.0.0.1", port, RDP_VERIFY_PIN, NULL);
	for (round = 0; round < 100; round++) {
		session = start(&target);
		if (round % 2 != 0)
			usleep(2000);

		/* Cancel early or late. */
		rdp_app_session_cancel(session);
		rdp_app_session_stop(session);
		forget_posts();
	}

	/* The listener is done. */
	close(fd);
	assert(atomic_load(&password_left) == 0);
	printf("100 starts and stops: ok\n");
}

/* The server's clipboard: it reads what the client sent on its channel and does what the case asks. */
static void
script_clip(
	struct server *server)
{
	static const struct rdp_clip_ops ops = {
		clip_server_send,
		clip_server_ready,
		clip_server_offer,
		clip_server_text,
		clip_server_request
	};
	static const uint8_t monitor_ready[8] = { 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U };
	int command;

	/* Not before the connection. */
	if (server->rdp == NULL || server->connected == 0)
		return;

	/* The clipboard channel opens once. */
	if (clip_server.opened == 0) {
		rdp_clip_init(&clip_server.clip, &ops, server);
		rdp_buf_init(&clip_server.reasm.buf);
		clip_server.reasm.limit = RDP_CLIP_MESSAGE_MAX;
		clip_server.opened = 1;
	}

	/* What the client sent on the channel. */
	clip_server_read(server);

	/* The command the test asked for. */
	command = atomic_load(&clip_server.command);
	if (command == CLIP_START) {
		/* A server without capabilities: both sides then use short names. */
		assert(clip_server_send(server, monitor_ready, sizeof(monitor_ready)) == RDP_OK);
		clip_server.clip.ready = 1;
	} else if (command == CLIP_OFFER_TEXT) {
		assert(rdp_clip_offer(&clip_server.clip, 1) == RDP_OK);
	} else if (command == CLIP_OFFER_NONE) {
		assert(rdp_clip_offer(&clip_server.clip, 0) == RDP_OK);
	} else if (command == CLIP_ASK) {
		assert(rdp_clip_request(&clip_server.clip) == RDP_OK);
	}

	/* The command is done. */
	if (command != CLIP_IDLE)
		atomic_store(&clip_server.command, CLIP_IDLE);
}

/* Takes the clipboard's messages out of the client's bytes: TPKT packets and fast-path input. */
static void
clip_server_read(
	struct server *server)
{
	struct rdp_mcs_pdu pdu;
	const unsigned char *packet;
	const uint8_t *message;
	size_t message_len;
	size_t length;
	int error;

	/* The TPKT packets not yet read. */
	while (server->seen_length - clip_server.at >= 4U) {
		packet = server->seen + clip_server.at;
		if (packet[0] == 3U)
			length = ((size_t)packet[2] << 8) | packet[3];
		else if ((packet[1] & 0x80U) != 0U)
			length = ((size_t)(packet[1] & 0x7FU) << 8) | packet[2];
		else
			length = packet[1];

		/* A whole packet is there. */
		assert(length >= 2U);
		if (length > server->seen_length - clip_server.at)
			return;

		/* Read past it. */
		clip_server.at += length;

		/* Only data on the clipboard's channel is its own. */
		if (packet[0] != 3U || length < 8U || packet[5] != 0xF0U)
			continue;

		/* The data in an MCS PDU. */
		error = rdp_mcs_decode_pdu(packet + 7, length - 7U, &pdu);
		if (error != RDP_OK || pdu.choice != 25U || pdu.channel_id != CLIP_CHANNEL)
			continue;

		/* The message gathered from its chunks. */
		message = NULL;
		message_len = 0U;
		error = rdp_vc_reasm_feed(&clip_server.reasm, pdu.payload, pdu.payload_len, &message, &message_len);
		assert(error == RDP_OK);
		if (message != NULL)
			assert(rdp_clip_feed(&clip_server.clip, message, message_len, clip_server.reasm.cut) == RDP_OK);
	}
}

/* Sends one clipboard message to the client on its channel. */
static int
clip_server_send(
	void *ctx,
	const uint8_t *msg,
	size_t len)
{
	return rdp_vc_send_chunked(clip_server_chunk, ctx, msg, len);
}

/* Sends one channel chunk. */
static int
clip_server_chunk(
	void *ctx,
	const uint8_t *chunk,
	size_t len)
{
	struct server *server;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;
	int error;

	/* The server that sends. */
	server = ctx;
	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, CLIP_CHANNEL, chunk, len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	error = server_send(server, tpkt.data, tpkt.len);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
	if (error != 0)
		return RDP_ERR_IO;

	/* The bytes are sent. */
	return RDP_OK;
}

/* The server never receives Monitor Ready. */
static void
clip_server_ready(
	void *ctx)
{
	(void)ctx;
	assert(0);
}

/* Records what the client's clipboard offers. */
static void
clip_server_offer(
	void *ctx,
	int has_text)
{
	(void)ctx;
	atomic_store(&clip_server.offered, has_text);
	atomic_fetch_add(&clip_server.offers, 1);
}

/* Records the client's answer to a request for its text. */
static void
clip_server_text(
	void *ctx,
	const char *text,
	size_t len)
{
	(void)ctx;
	clip_server.answer_none = 0;
	clip_server.answer[0] = '\0';
	if (text == NULL) {
		clip_server.answer_none = 1;
	} else {
		assert(len < sizeof(clip_server.answer));
		memcpy(clip_server.answer, text, len);
		clip_server.answer[len] = '\0';
	}

	/* One more answer. */
	atomic_fetch_add(&clip_server.answers, 1);
}

/* Sends the server's text when the client asks for it. */
static void
clip_server_request(
	void *ctx)
{
	(void)ctx;
	assert(rdp_clip_send(&clip_server.clip, CLIP_SERVER_TEXT, strlen(CLIP_SERVER_TEXT)) == RDP_OK);
}

/* A new case's server clipboard. */
static void
clip_reset(
	void)
{
	memset(&clip_server, 0, sizeof(clip_server));
}

/* Frees the server clipboard's buffer, after its server stopped. */
static void
clip_release(
	void)
{
	not_searched = 1;
	rdp_buf_free(&clip_server.reasm.buf);
	not_searched = 0;
}

/* Has the server's thread do one thing, and waits until it has. */
static void
clip_do(
	enum clip_command command)
{
	int64_t until;
	int64_t now;
	int pending;

	/* The command for the server thread. */
	atomic_store(&clip_server.command, command);
	until = now_ms() + 10000;
	for (;;) {
		pending = atomic_load(&clip_server.command);
		if (pending == CLIP_IDLE)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* The server took it. */
	assert(atomic_load(&clip_server.command) == CLIP_IDLE);
}

/* Waits until a count of the server's clipboard reaches least. */
static void
clip_wait(
	atomic_int *count,
	int least)
{
	int64_t until;
	int64_t now;
	int reached;

	/* Looks every 5 ms until it is reached or the time is up. */
	until = now_ms() + 10000;
	for (;;) {
		reached = atomic_load(count);
		if (reached >= least)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* It must have been reached. */
	assert(atomic_load(count) >= least);
}

/* Waits until the session has something for the window, and takes it. */
static unsigned
clip_take_wait(
	struct rdp_app_session *session,
	char **text,
	size_t *len)
{
	int64_t until;
	int64_t now;
	unsigned found;

	/* The deadline. */
	now = now_ms();
	until = now + 10000;
	found = 0U;
	while (found == 0U && now < until) {
		found = rdp_app_session_clip_take(session, text, len);
		if (found == 0U)
			usleep(5000);

		/* The time now. */
		now = now_ms();
	}

	/* The post came. */
	assert(found != 0U);
	return found;
}

/* How many CLIP posts the session has sent. */
static unsigned
clip_posts(
	const struct rdp_app_session *session)
{
	unsigned count;
	size_t at;

	/* Count the clipboard posts. */
	count = 0U;
	pthread_mutex_lock(&post_lock);
	for (at = 0U; at < post_count; at++) {
		if (posts[at].code == RDP_APP_POST_CLIP && posts[at].data == (const void *)session)
			count++;
	}

	/* The posts seen. */
	pthread_mutex_unlock(&post_lock);
	return count;
}

/* Whether the client's bytes hold word, read once the server has stopped. */
static int
server_saw(
	const struct server *server,
	const char *word)
{
	const void *found;

	/* Whether the server saw the word. */
	found = memmem(server->seen, server->seen_length, word, strlen(word));
	if (found == NULL)
		return 0;

	/* It was there. */
	return 1;
}

/* The text clipboard both ways, an offer made before the connection, and none without a PIN. */
static void
test_clipboard(
	void)
{
	static struct server server;
	static struct server sink;
	struct rdp_app_session *session;
	char *text;
	size_t len;
	unsigned found;

	/* Text offered before the connection is told once the clipboard starts. */
	clip_reset();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_clip;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	rdp_app_session_clip_offer(session, 1);
	assert(wait_connected(session, 10000) == 1);

	/* A server that never starts the clipboard: nothing is asked and the session goes on. */
	rdp_app_session_clip_give(session, CLIP_LOCAL_TEXT, strlen(CLIP_LOCAL_TEXT));
	assert(rdp_app_session_clip_take(session, &text, &len) == 0U && text == NULL);
	clip_do(CLIP_START);
	clip_wait(&clip_server.offers, 1);
	assert(atomic_load(&clip_server.offered) == 1);
	assert(atomic_load(&clip_server.answers) == 0);

	/* The server copies: its text is asked for at once and the window told. */
	clip_do(CLIP_OFFER_TEXT);
	found = clip_take_wait(session, &text, &len);
	assert(found == RDP_APP_CLIP_TEXT);
	assert(len == strlen(CLIP_SERVER_TEXT) && strcmp(text, CLIP_SERVER_TEXT) == 0);
	assert(clip_posts(session) >= 1U);
	OPENSSL_cleanse(text, len);
	free(text);
	assert(rdp_app_session_clip_take(session, &text, &len) == 0U && text == NULL && len == 0U);

	/* The server holds no text: nothing is asked. */
	clip_do(CLIP_OFFER_NONE);
	usleep(200000);
	assert(rdp_app_session_clip_take(session, &text, &len) == 0U);

	/* The server pastes: the window is asked, and its text arrives. */
	clip_do(CLIP_ASK);
	found = clip_take_wait(session, &text, &len);
	assert(found == RDP_APP_CLIP_WANTED && text == NULL);
	rdp_app_session_clip_give(session, CLIP_LOCAL_TEXT, strlen(CLIP_LOCAL_TEXT));
	clip_wait(&clip_server.answers, 1);
	assert(clip_server.answer_none == 0 && strcmp(clip_server.answer, CLIP_LOCAL_TEXT) == 0);

	/* No text to give is a refusal. */
	clip_do(CLIP_ASK);
	found = clip_take_wait(session, &text, &len);
	assert(found == RDP_APP_CLIP_WANTED);
	rdp_app_session_clip_give(session, NULL, 0U);
	clip_wait(&clip_server.answers, 2);
	assert(clip_server.answer_none == 1);

	/* This side's clipboard without text. */
	rdp_app_session_clip_offer(session, 0);
	clip_wait(&clip_server.offers, 2);
	assert(atomic_load(&clip_server.offered) == 0);

	/* The case is over. */
	rdp_app_session_stop(session);
	server_stop(&server);
	clip_release();
	assert(server_saw(&server, "cliprdr") == 1);
	forget_posts();

	/* A connection without a PIN asks for no clipboard, and offering one does nothing. */
	memset(&sink, 0, sizeof(sink));
	sink.mode = SERVER_SESSION;
	session = start_script(&sink, RDP_VERIFY_NONE, NULL);
	assert(wait_connected(session, 10000) == 1);
	rdp_app_session_clip_offer(session, 1);
	rdp_app_session_clip_give(session, CLIP_LOCAL_TEXT, strlen(CLIP_LOCAL_TEXT));
	usleep(200000);
	rdp_app_session_stop(session);
	server_stop(&sink);
	assert(server_saw(&sink, "cliprdr") == 0);
	forget_posts();

	assert(atomic_load(&clip_left) == 0);
	assert(atomic_load(&password_left) == 0);
	printf("clipboard: ok\n");
}

/* Sessions stopped with texts on the way: nothing is lost track of or left unerased. */
static void
test_clipboard_cancel(
	void)
{
	static struct server server;
	struct rdp_app_session *session;
	int64_t until;
	int64_t now;
	unsigned posted;

	/* The server's text not taken, and its wish for this side's not answered. */
	clip_reset();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_clip;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	rdp_app_session_clip_offer(session, 1);
	assert(wait_connected(session, 10000) == 1);
	clip_do(CLIP_START);
	clip_wait(&clip_server.offers, 1);
	clip_do(CLIP_OFFER_TEXT);
	clip_do(CLIP_ASK);
	until = now_ms() + 10000;
	for (;;) {
		posted = clip_posts(session);
		if (posted >= 2U)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* Both posts came. */
	assert(clip_posts(session) == 2U);

	/* An answer queued right before the stop is erased with the session. */
	rdp_app_session_clip_give(session, CLIP_LOCAL_TEXT, strlen(CLIP_LOCAL_TEXT));
	rdp_app_session_cancel(session);
	rdp_app_session_clip_give(session, CLIP_LOCAL_TEXT, strlen(CLIP_LOCAL_TEXT));
	rdp_app_session_stop(session);
	server_stop(&server);
	clip_release();
	forget_posts();

	assert(atomic_load(&clip_left) == 0);
	assert(atomic_load(&password_left) == 0);
	printf("clipboard stopped midway: ok\n");
}

/*
 * The server's sound: once the graphics are up it opens the sound channel,
 * offers one format, sends its blocks and closes the sound.
 */
static void
script_audio(
	struct server *server)
{
	static const uint8_t formats[42] = {
		0x07U, 0U, 38U, 0U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 6U, 0U, 0U,
		1U, 0U, 2U, 0U, 0x80U, 0xBBU, 0U, 0U, 0U, 0xEEU, 2U, 0U, 4U, 0U, 16U, 0U, 0U, 0U
	};
	static const uint8_t close_sound[4] = { 0x01U, 0U, 0U, 0U };
	uint8_t wave[4U + 12U + AUDIO_TEST_BYTES];
	struct rdp_buf dyn;
	unsigned block;
	unsigned at;
	int graphics;

	/* Not before the connection. */
	if (server->rdp == NULL || server->connected == 0)
		return;

	/* What the client sent on the channel. */
	audio_server_read(server);

	/* The sound starts once, when the graphics are up. */
	if (server->step != 0)
		return;

	/* Not before them. */
	graphics = rdp_server_is_gfx_ready(server->rdp);
	if (graphics == 0)
		return;

	/* The sound is sent once. */
	server->step = 1;

	/* The channel, then the server's format. */
	not_searched = 1;
	rdp_buf_init(&dyn);
	assert(rdp_dynvc_encode_create_req(&dyn, AUDIO_CHANNEL, RDP_DYNVC_NAME_AUDIO) == RDP_OK);
	server_send_dynvc(server, &dyn);
	rdp_buf_free(&dyn);
	audio_server_send(server, formats, sizeof(formats));

	/* Each block is a Wave2 of its own bytes, stamped by its number. */
	for (block = 0U; block < AUDIO_TEST_BLOCKS; block++) {
		memset(wave, 0, sizeof(wave));
		wave[0] = 0x0DU;
		wave[2] = (uint8_t)((12U + AUDIO_TEST_BYTES) & 0xFFU);
		wave[3] = (uint8_t)((12U + AUDIO_TEST_BYTES) >> 8);
		wave[4] = (uint8_t)(block * 5U);
		wave[8] = (uint8_t)(block + 1U);
		for (at = 0U; at < AUDIO_TEST_BYTES; at++)
			wave[16U + at] = (uint8_t)(block * 7U + at);

		/* One block on its way. */
		audio_server_send(server, wave, sizeof(wave));
	}

	/* The close ends the sound. */
	audio_server_send(server, close_sound, sizeof(close_sound));
}

/* Takes the sound channel's messages out of the client's bytes. */
static void
audio_server_read(
	struct server *server)
{
	struct rdp_mcs_pdu pdu;
	const unsigned char *packet;
	const uint8_t *data;
	size_t length;
	int confirms;
	int refused;
	int error;

	/* The TPKT packets not yet read. */
	while (server->seen_length - audio_server.at >= 4U) {
		packet = server->seen + audio_server.at;
		if (packet[0] == 3U)
			length = ((size_t)packet[2] << 8) | packet[3];
		else if ((packet[1] & 0x80U) != 0U)
			length = ((size_t)(packet[1] & 0x7FU) << 8) | packet[2];
		else
			length = packet[1];

		/* A whole packet is there. */
		assert(length >= 2U);
		if (length > server->seen_length - audio_server.at)
			return;

		/* Read past it. */
		audio_server.at += length;

		/* Only data on the dynamic channels' channel can be the sound's. */
		if (packet[0] != 3U || length < 8U || packet[5] != 0xF0U)
			continue;

		/* The data in an MCS PDU. */
		error = rdp_mcs_decode_pdu(packet + 7, length - 7U, &pdu);
		if (error != RDP_OK || pdu.choice != 25U || pdu.channel_id != RDP_MCS_DRDYNVC_CHANNEL)
			continue;

		/* A whole chunk: the channel header, then the dynamic channel's PDU. */
		if (pdu.payload_len < 10U)
			continue;

		/* The dynamic channel's PDU. */
		data = pdu.payload + 8;
		if (data[0] == 0x10U && data[1] == AUDIO_CHANNEL) {
			refused = 0;
			if (data[2] != 0U || data[3] != 0U)
				refused = 1;

			/* The client's answer to the channel. */
			atomic_store(&audio_server.refused, refused);
			atomic_store(&audio_server.answered, 1);
		}

		/* A wave confirm. */
		if (data[0] == 0x30U && data[1] == AUDIO_CHANNEL && data[2] == 0x05U) {
			assert(pdu.payload_len == 8U + 10U);
			confirms = atomic_load(&audio_server.confirms);
			assert(confirms < 64);
			audio_server.blocks[confirms] = data[8];
			atomic_store(&audio_server.confirms, confirms + 1);
		}
	}
}

/* Sends one message of the sound channel. */
static void
audio_server_send(
	struct server *server,
	const uint8_t *message,
	size_t length)
{
	struct rdp_buf dyn;

	/* A closed channel is not searched. */
	not_searched = 1;
	rdp_buf_init(&dyn);
	assert(rdp_dynvc_encode_data(&dyn, AUDIO_CHANNEL, message, length) == RDP_OK);
	server_send_dynvc(server, &dyn);
	rdp_buf_free(&dyn);
}

/* A new case's sound. */
static void
audio_reset(
	void)
{
	memset(&audio_server, 0, sizeof(audio_server));
	atomic_store(&audio_opens, 0U);
	atomic_store(&audio_closes, 0U);
	atomic_store(&audio_starts, 0U);
	atomic_store(&audio_drains, 0U);
	atomic_store(&audio_holds, 0);
	pthread_mutex_lock(&audio_lock);
	audio_length = 0U;
	pthread_mutex_unlock(&audio_lock);
}

/* Waits until a count of the sound reaches least. */
static void
audio_wait_for(
	atomic_uint *count,
	unsigned least)
{
	int64_t until;
	int64_t now;
	unsigned reached;

	/* Looks every 5 ms until it is reached or the time is up. */
	until = now_ms() + 10000;
	for (;;) {
		reached = atomic_load(count);
		if (reached >= least)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* It must have been reached. */
	assert(atomic_load(count) >= least);
}

/* The sound of a connection with a PIN, a stop while it plays, and none without a PIN. */
static void
test_audio(
	void)
{
	static struct server server;
	static struct server stopped;
	static struct server sink;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int64_t until;
	int64_t now;
	unsigned block;
	unsigned at;
	int seen;

	/* Every block reaches the stream as it came, and is confirmed in order. */
	audio_reset();
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.script = script_audio;
	session = start_script(&server, RDP_VERIFY_PIN, certificate_fingerprint);
	until = now_ms() + 10000;
	for (;;) {
		seen = atomic_load(&audio_server.confirms);
		if (seen >= (int)AUDIO_TEST_BLOCKS)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* Every block was confirmed. */
	assert(atomic_load(&audio_server.confirms) == (int)AUDIO_TEST_BLOCKS);
	assert(atomic_load(&audio_server.refused) == 0);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 2000, &end) == 1);
	rdp_app_session_stop(session);
	server_stop(&server);
	for (block = 0U; block < AUDIO_TEST_BLOCKS; block++)
		assert(audio_server.blocks[block] == block + 1U);

	/* The device was opened once and closed once. */
	assert(atomic_load(&audio_opens) == 1U && atomic_load(&audio_closes) == 1U);
	assert(atomic_load(&audio_rate) == 48000U && atomic_load(&audio_channels) == 2U);
	assert(atomic_load(&audio_starts) == 1U && atomic_load(&audio_drains) == 1U);
	assert(audio_length == sizeof(audio_bytes));
	for (block = 0U; block < AUDIO_TEST_BLOCKS; block++) {
		for (at = 0U; at < AUDIO_TEST_BYTES; at++)
			assert(audio_bytes[block * AUDIO_TEST_BYTES + at] == (uint8_t)(block * 7U + at));
	}

	/* The case is over. */
	forget_posts();
	printf("sound: ok\n");

	/* A stop while the sound plays closes the stream once, and confirms nothing. */
	audio_reset();
	atomic_store(&audio_holds, 1);
	memset(&stopped, 0, sizeof(stopped));
	stopped.mode = SERVER_SESSION;
	stopped.script = script_audio;
	session = start_script(&stopped, RDP_VERIFY_PIN, certificate_fingerprint);
	audio_wait_for(&audio_starts, 1U);
	usleep(100000);
	rdp_app_session_cancel(session);
	assert(wait_end(session, 2000, &end) == 1);
	assert(end.reason == RDP_END_CANCELLED);
	rdp_app_session_stop(session);
	server_stop(&stopped);
	assert(atomic_load(&audio_opens) == 1U && atomic_load(&audio_closes) == 1U);
	assert(atomic_load(&audio_server.confirms) == 0);
	forget_posts();
	printf("sound stopped while playing: ok\n");

	/* A connection without a PIN refuses the channel and opens no stream. */
	audio_reset();
	memset(&sink, 0, sizeof(sink));
	sink.mode = SERVER_SESSION;
	sink.script = script_audio;
	session = start_script(&sink, RDP_VERIFY_NONE, NULL);
	until = now_ms() + 10000;
	for (;;) {
		seen = atomic_load(&audio_server.answered);
		if (seen != 0)
			break;

		/* Gives up when the time is up. */
		now = now_ms();
		if (now >= until)
			break;

		/* Not yet. */
		usleep(5000);
	}

	/* The client refused the channel. */
	assert(atomic_load(&audio_server.answered) == 1);
	assert(atomic_load(&audio_server.refused) == 1);
	rdp_app_session_stop(session);
	server_stop(&sink);
	assert(atomic_load(&audio_opens) == 0U);
	forget_posts();
	assert(atomic_load(&password_left) == 0);
	printf("sound without a PIN: ok\n");
}
