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
 * stand-in.
 *
 * Built by rdp-session-host-test.sh with short time limits and with free and
 * realloc wrapped, so that every block the client gives back is searched.
 *
 *   rdp-session-host-test CERTDIR FINGERPRINT [stress]
 */

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/librdp/rdp-internal.h"
#include "userland/desktop/rdp/rdp-client.h"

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

/* A fingerprint of no certificate. */
#define TEST_OTHER_PIN	"0000000000000000000000000000000000000000000000000000000000000000"

/* How the server answers. */
enum server_mode {
	SERVER_FAILURE,		/* The connection request is refused with code. */
	SERVER_NO_NEG,		/* The answer carries no negotiation data. */
	SERVER_GARBAGE,		/* TLS is chosen, then bytes that are not TLS follow. */
	SERVER_SILENT,		/* The request is never answered. */
	SERVER_TLS_SILENT,	/* TLS is chosen and no handshake follows. */
	SERVER_SESSION		/* A whole RDP server over TLS. */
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

enum server_after {
	AFTER_KEEP,		/* The session goes on. */
	AFTER_CLOSE,		/* The connection is closed. */
	AFTER_DISCONNECT,	/* Error info code, then closed. */
	AFTER_RESET_SIZE,	/* Sends RESET_GRAPHICS with custom width and height, then a frame. */
	AFTER_GROW_OOM		/* Sends a frame, caps realloc, resizes within range, then sends a frame. */
};

/* One server, and what it saw of the client. */
struct server {
	enum server_mode mode;
	enum server_logon logon;
	enum server_after after;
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
	struct rdp_server *rdp;
	int connected;
	int close_now;
	unsigned char seen[262144];	/* Plain bytes received, before and over TLS. */
	size_t seen_length;
	size_t tls_bytes;		/* Bytes received over TLS. */
};

/* The posts of the session threads. */
struct post_record {
	uint32_t code;
	void *data;
};

static pthread_mutex_t post_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t post_changed = PTHREAD_COND_INITIALIZER;
static struct post_record posts[4096];
static size_t post_count;

/* Set to make the stand-in decoder fail to open. */
static atomic_int decoder_fails;

/* Controls stand-in frame production and realloc failure threshold for size tests. */
static atomic_int decoder_produce;
static atomic_int decoder_pending;
static atomic_int scale_calls;
static atomic_size_t realloc_fail_above;
static int dummy_frame_storage;

/* Freed blocks that still held the password; the server's threads are not searched. */
static atomic_int password_left;
static _Thread_local int not_searched;

static const char *certificate_dir;
static const char *certificate_fingerprint;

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
static void server_on_connected(void *user, uint32_t width, uint32_t height);
static void server_on_frame_ack(void *user, uint32_t frame_id, uint32_t queue_depth, uint32_t total_decoded);
static void server_send_gfx_raw(struct server *server, const struct rdp_buf *gfx);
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
static void test_names_and_ports(void);
static void test_connect_hang(void);
static void test_refusals(void);
static void test_certificates(void);
static void test_logon(void);
static void test_connected(void);
static void test_display_sizes(void);
static void test_server_password_wipe(void);
static void test_cancel(void);
static void test_stress(void);

/* Runs the cases; with "stress" only the start and stop loop. */
int
main(
	int argc,
	char **argv)
{
	char probe[32];
	void *block;

	setvbuf(stdout, NULL, _IONBF, 0);
	assert(argc >= 3);
	certificate_dir = argv[1];
	certificate_fingerprint = argv[2];

	/* The search finds a password left in a freed block. */
	block = malloc(sizeof(probe));
	assert(block != NULL);
	memcpy(block, TEST_PASSWORD, sizeof(TEST_PASSWORD));
	__wrap_free(block);
	assert(atomic_load(&password_left) == 1);
	atomic_store(&password_left, 0);

	if (argc > 3 && strcmp(argv[3], "stress") == 0) {
		test_stress();
	} else {
		test_names_and_ports();
		test_connect_hang();
		test_refusals();
		test_certificates();
		test_logon();
		test_connected();
		test_display_sizes();
		test_server_password_wipe();
		test_cancel();
	}

	assert(atomic_load(&password_left) == 0);
	printf("rdp-session-host-test: all tests passed\n");
	return 0;
}

/* The client's frees pass here: a block still holding the password is counted. */
void
__wrap_free(
	void *pointer)
{
	if (pointer != NULL && not_searched == 0)
		search_block(pointer, malloc_usable_size(pointer));
	__real_free(pointer);
}

/* A realloc that always moves, so that the block it gives back is searched too. */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *made;
	size_t old;
	size_t limit;

	limit = atomic_load(&realloc_fail_above);
	if (limit != 0U && not_searched == 0 && size > limit)
		return NULL;
	if (pointer == NULL)
		return malloc(size);
	if (size == 0U) {
		__wrap_free(pointer);
		return NULL;
	}

	old = malloc_usable_size(pointer);
	made = malloc(size);
	if (made == NULL)
		return NULL;
	memcpy(made, pointer, old < size ? old : size);
	__wrap_free(pointer);
	return made;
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

	widen(TEST_PASSWORD, wide, &length);
	found = holds(block, size, TEST_PASSWORD, strlen(TEST_PASSWORD));
	found_wide = holds(block, size, wide, length);
	if (found != 0 || found_wide != 0)
		atomic_fetch_add(&password_left, 1);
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

	if (size < length)
		return 0;
	for (at = 0U; at <= size - length; at++) {
		if (memcmp(data + at, needle, length) == 0)
			return 1;
	}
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

	for (at = 0U; text[at] != '\0'; at++) {
		out[at * 2U] = (unsigned char)text[at];
		out[at * 2U + 1U] = 0U;
	}
	*length = at * 2U;
}

/* Stand-in decoder: opens unless told to fail, and decodes nothing. */
int
media_decoder_open(
	const struct media_track *track,
	struct media_decoder **decoder)
{
	(void)track;
	if (atomic_load(&decoder_fails) != 0)
		return ENOTSUP;
	*decoder = calloc(1U, 1U);
	assert(*decoder != NULL);
	return 0;
}

void
media_decoder_close(
	struct media_decoder *decoder)
{
	free(decoder);
}

int
media_decoder_send(
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	(void)decoder;
	(void)packet;
	if (atomic_load(&decoder_produce) != 0)
		atomic_store(&decoder_pending, 1);
	return 0;
}

int
media_decoder_receive(
	struct media_decoder *decoder,
	int64_t *time_us)
{
	(void)decoder;
	(void)time_us;
	if (atomic_load(&decoder_produce) != 0 &&
	    atomic_exchange(&decoder_pending, 0) != 0)
		return 1;
	return 0;
}

struct media_frame *
media_decoder_picture(
	struct media_decoder *decoder)
{
	(void)decoder;
	if (atomic_load(&decoder_produce) != 0)
		return (struct media_frame *)(void *)&dummy_frame_storage;
	return NULL;
}

void
media_frame_free(
	struct media_frame **frame)
{
	*frame = NULL;
}

int
media_frame_scale(
	const struct media_frame *frame,
	struct media_scaler **scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	int row;

	(void)frame;
	(void)scaler;
	if (atomic_load(&decoder_produce) == 0)
		return ENOTSUP;
	if (pixels == NULL || width <= 0 || height <= 0)
		return EINVAL;
	atomic_fetch_add(&scale_calls, 1);
	for (row = 0; row < height; row++)
		memset((uint8_t *)pixels + (size_t)row * stride, 0x5A, (size_t)width * sizeof(uint32_t));
	return 0;
}

void
media_scaler_free(
	struct media_scaler *scaler)
{
	(void)scaler;
}

/* Records a post of a session thread. */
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

/* Listens on a free port of 127.0.0.1. */
static int
listen_loopback(
	int backlog,
	uint16_t *port)
{
	struct sockaddr_in address;
	socklen_t length;
	int fd;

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

/* Starts a server thread that serves one connection. */
static void
server_start(
	struct server *server)
{
	char path[1024];

	server->listen_fd = listen_loopback(4, &server->port);
	server->fd = -1;
	atomic_store(&server->stop, 0);

	/* The test's self-signed certificate. */
	if (server->mode == SERVER_SESSION) {
		not_searched = 1;
		server->ctx = SSL_CTX_new(TLS_server_method());
		assert(server->ctx != NULL);
		snprintf(path, sizeof(path), "%s/self.pem", certificate_dir);
		assert(SSL_CTX_use_certificate_file(server->ctx, path, SSL_FILETYPE_PEM) == 1);
		snprintf(path, sizeof(path), "%s/self.key", certificate_dir);
		assert(SSL_CTX_use_PrivateKey_file(server->ctx, path, SSL_FILETYPE_PEM) == 1);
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
	if (server->ctx != NULL)
		SSL_CTX_free(server->ctx);
	not_searched = 0;
	if (server->rdp != NULL)
		rdp_server_destroy(server->rdp);
	if (server->fd >= 0)
		close(server->fd);
}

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
	int got;
	int ready;
	int error;

	/* The one client, unless the test ends first. */
	wait.fd = server->listen_fd;
	wait.events = POLLIN;
	for (;;) {
		ready = poll(&wait, 1, 20);
		if (ready > 0)
			break;
		if (atomic_load(&server->stop) != 0)
			return;
	}
	server->fd = accept(server->listen_fd, NULL, NULL);
	assert(server->fd >= 0);

	if (server->mode != SERVER_SESSION) {
		/* The connection request, then the answer the mode gives. */
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			return;
		if (server->mode == SERVER_FAILURE)
			server_confirm(server, 0x03U, server->code, 1);
		if (server->mode == SERVER_NO_NEG)
			server_confirm(server, 0U, 0U, 0);
		if (server->mode == SERVER_GARBAGE) {
			/* The garbage answers the client's first handshake bytes. */
			server_confirm(server, 0x02U, RDP_NEG_PROTO_SSL, 1);
			got = (int)recv(server->fd, buffer, sizeof(buffer), 0);
			if (got <= 0)
				return;
			(void)send(server->fd, "HTTP/1.1 400 Bad Request\r\n\r\n", 28U, MSG_NOSIGNAL);
		}
		if (server->mode == SERVER_TLS_SILENT)
			server_confirm(server, 0x02U, RDP_NEG_PROTO_SSL, 1);
		server_drain(server);
		return;
	}

	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = server_send;
	cb.on_auth_request = server_on_auth;
	cb.on_connected = server_on_connected;
	cb.on_frame_ack = server_on_frame_ack;
	not_searched = 0;
	server->rdp = rdp_server_create(&cb, server, NULL);
	not_searched = 1;
	assert(server->rdp != NULL);

	wait.fd = server->fd;
	while (atomic_load(&server->stop) == 0) {
		error = rdp_server_needs_tls(server->rdp);
		if (error != 0 && server->tls == 0) {
			server->ssl = SSL_new(server->ctx);
			assert(server->ssl != NULL);
			assert(SSL_set_fd(server->ssl, server->fd) == 1);
			if (SSL_accept(server->ssl) != 1)
				return;
			server->tls = 1;
			not_searched = 0;
			error = rdp_server_tls_established(server->rdp);
			not_searched = 1;
			assert(error == RDP_OK);
		}

		/* The server ends the session when its case asks for it. */
		if (server->close_now != 0)
			break;

		if (server->tls == 0 || SSL_pending(server->ssl) == 0) {
			ready = poll(&wait, 1, 20);
			if (ready <= 0)
				continue;
		}
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			return;
		not_searched = 0;
		error = rdp_server_feed(server->rdp, buffer, (size_t)got);
		not_searched = 1;
		if (error != RDP_OK)
			break;
		if (rdp_server_is_gfx_ready(server->rdp) != 0) {
			if (server->after == AFTER_RESET_SIZE && server->step == 0) {
				struct rdp_buf gfx;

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

	if (server->tls != 0) {
		got = SSL_read(server->ssl, buffer, (int)size);
		if (got > 0)
			server->tls_bytes += (size_t)got;
	} else {
		got = (int)recv(server->fd, buffer, size, 0);
	}
	if (got > 0)
		server_note(server, buffer, (size_t)got);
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

	room = sizeof(server->seen) - server->seen_length;
	if (length > room)
		length = room;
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
	int got;

	wait.fd = server->fd;
	wait.events = POLLIN;
	while (atomic_load(&server->stop) == 0) {
		if (server->tls == 0 || SSL_pending(server->ssl) == 0) {
			ready = poll(&wait, 1, 20);
			if (ready <= 0)
				continue;
		}
		got = server_receive(server, buffer, sizeof(buffer));
		if (got <= 0)
			break;
	}
}

static int
server_send(
	void *user,
	const uint8_t *data,
	size_t length)
{
	struct server *server;
	size_t done;
	ssize_t put;

	server = user;
	done = 0U;
	while (done < length) {
		if (server->tls != 0)
			put = SSL_write(server->ssl, data + done, (int)(length - done));
		else
			put = send(server->fd, data + done, length - done, MSG_NOSIGNAL);
		if (put <= 0)
			return -1;
		done += (size_t)put;
	}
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

static void
server_on_auth(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct server *server;

	(void)domain;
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
	case LOGON_DEMAND_SIZE: {
		struct rdp_buf io;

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
}

static void
server_on_frame_ack(
	void *user,
	uint32_t frame_id,
	uint32_t queue_depth,
	uint32_t total_decoded)
{
	struct server *server;

	(void)frame_id;
	(void)queue_depth;
	(void)total_decoded;
	server = user;
	server->acks++;
}

static void
server_send_io_raw(
	struct server *server,
	const struct rdp_buf *io)
{
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

	rdp_buf_init(&mcs);
	rdp_buf_init(&tpkt);
	assert(rdp_mcs_encode_send_data_ind(&mcs, RDP_MCS_IO_CHANNEL, RDP_MCS_IO_CHANNEL, io->data, io->len) == RDP_OK);
	assert(rdp_x224_encode_dt(&tpkt, mcs.data, mcs.len) == RDP_OK);
	(void)server_send(server, tpkt.data, tpkt.len);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
}

static void
server_send_gfx_raw(
	struct server *server,
	const struct rdp_buf *gfx)
{
	struct rdp_buf dyn;
	struct rdp_buf vc;
	struct rdp_buf mcs;
	struct rdp_buf tpkt;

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
	(void)server_send(server, tpkt.data, tpkt.len);
	rdp_buf_free(&dyn);
	rdp_buf_free(&vc);
	rdp_buf_free(&mcs);
	rdp_buf_free(&tpkt);
}

static void
server_send_dummy_frame(
	struct server *server)
{
	static const uint8_t payload[16] = { 0U, 0U, 0U, 1U, 0x67U, 0x42U, 0x00U, 0x1EU };
	struct rdp_avc_rect rect;
	struct rdp_avc_quant quant;
	struct rdp_avc_stream avc;

	rect.left = 0U;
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

static void
server_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct server *server;

	(void)width;
	(void)height;
	server = user;
	server->connected = 1;
	if (server->after == AFTER_CLOSE)
		server->close_now = 1;
	if (server->after == AFTER_DISCONNECT) {
		assert(rdp_server_disconnect(server->rdp, server->code) == RDP_OK);
		server->close_now = 1;
	}
}

static int64_t
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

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

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += milliseconds / 1000;
	until.tv_nsec += (long)(milliseconds % 1000) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}

	found = 0;
	pthread_mutex_lock(&post_lock);
	for (;;) {
		for (at = 0U; at < post_count; at++) {
			if (posts[at].code == RDP_APP_POST_END && posts[at].data == session)
				found = 1;
		}
		if (found != 0)
			break;
		if (pthread_cond_timedwait(&post_changed, &post_lock, &until) != 0)
			break;
	}
	pthread_mutex_unlock(&post_lock);
	if (found != 0)
		assert(rdp_app_session_end(session, end) == 1);
	return found;
}

static int
wait_connected(
	struct rdp_app_session *session,
	int milliseconds)
{
	int64_t until;

	until = now_ms() + milliseconds;
	while (now_ms() < until) {
		if (rdp_app_session_connected(session) != 0)
			return 1;
		usleep(5000);
	}
	return 0;
}

/* Forgets the posts of a finished session, so its address can be used again. */
static void
forget_posts(void)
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
run_case(
	const char *name,
	struct server *server,
	int verify,
	const char *pin,
	enum rdp_end_reason reason,
	uint32_t error_info)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int refused;
	int named;
	int found;

	server_start(server);
	make_target(&target, "127.0.0.1", server->port, verify, pin);
	session = start(&target);
	explicit_bzero(&target, sizeof(target));
	found = wait_end(session, 10000, &end);
	if (found == 0)
		printf("%s: no end\n", name);
	assert(found == 1);
	if (end.reason != reason || end.error_info != error_info)
		printf("%s: reason %d info %u, expected %d %u\n", name, (int)end.reason,
		       (unsigned)end.error_info, (int)reason, (unsigned)error_info);
	assert(end.reason == reason);
	assert(end.error_info == error_info);
	refused = reason == RDP_END_CERT_UNKNOWN || reason == RDP_END_CERT_CHANGED;
	if (refused != 0)
		assert(strcmp(end.fingerprint, certificate_fingerprint) == 0);
	rdp_app_session_stop(session);
	server_stop(server);
	forget_posts();

	/* A refused certificate: nothing over TLS, and no name or password anywhere. */
	named = holds(server->seen, server->seen_length, TEST_USER, strlen(TEST_USER));
	if (refused != 0 || server->mode != SERVER_SESSION) {
		assert(server->tls_bytes == 0U);
		assert(named == 0);
	}
	assert(atomic_load(&password_left) == 0);
	printf("%s: ok\n", name);
}

/* A name that gives no address, and a port nobody listens on. */
static void
test_names_and_ports(void)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	uint16_t port;
	int fd;

	make_target(&target, "name.invalid", 3389U, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	assert(wait_end(session, 20000, &end) == 1);
	assert(end.reason == RDP_END_RESOLVE);
	rdp_app_session_stop(session);
	forget_posts();
	printf("unresolvable name: ok\n");

	fd = listen_loopback(1, &port);
	close(fd);
	make_target(&target, "127.0.0.1", port, RDP_VERIFY_PIN, NULL);
	session = start(&target);
	assert(wait_end(session, 10000, &end) == 1);
	assert(end.reason == RDP_END_REFUSED);
	rdp_app_session_stop(session);
	forget_posts();
	printf("closed port: ok\n");

	/* A decoder that cannot be opened. */
	atomic_store(&decoder_fails, 1);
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
test_connect_hang(void)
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

	while (count > 0) {
		count--;
		close(fillers[count]);
	}
	close(fd);
	assert(atomic_load(&password_left) == 0);
}

/* Each refusal of the connection request, and answers that are not TLS. */
static void
test_refusals(void)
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

	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		memset(&server, 0, sizeof(server));
		server.mode = cases[at].mode;
		server.code = cases[at].code;
		run_case(cases[at].name, &server, RDP_VERIFY_PIN, NULL, cases[at].reason, 0U);
	}
}

/* A self-signed certificate: asked about, trusted by its pin, or changed. */
static void
test_certificates(void)
{
	static struct server server;

	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	run_case("certificate unknown", &server, RDP_VERIFY_PIN, NULL, RDP_END_CERT_UNKNOWN, 0U);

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
}

/* The ways a logon is turned down, or ended with a number. */
static void
test_logon(void)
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
		{ "number 0x100", LOGON_REJECT, 0x100U, RDP_END_CLOSED, 0x100U },
		{ "no answer to the logon", LOGON_HOLD, 0U, RDP_END_TIMEOUT, 0U },
	};
	static struct server server;
	size_t at;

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
test_connected(void)
{
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;

	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_DISCONNECT;
	server.code = 0x100U;
	run_case("disconnect with 0x100", &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_CLOSED, 0x100U);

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
test_display_sizes(void)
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
	atomic_store(&decoder_pending, 0);
	atomic_store(&scale_calls, 0);
	memset(&server, 0, sizeof(server));
	server.mode = SERVER_SESSION;
	server.after = AFTER_GROW_OOM;
	server.custom_w = 256U;
	server.custom_h = 256U;
	server_start(&server);
	make_target(&target, "127.0.0.1", server.port, RDP_VERIFY_PIN, certificate_fingerprint);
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
		atomic_store(&decoder_pending, 0);
		atomic_store(&scale_calls, 0);
		memset(&server, 0, sizeof(server));
		server.mode = SERVER_SESSION;
		server.after = AFTER_RESET_SIZE;
		server.custom_w = reset_cases[at].width;
		server.custom_h = reset_cases[at].height;
		run_case(reset_cases[at].name, &server, RDP_VERIFY_PIN, certificate_fingerprint, RDP_END_PROTOCOL, 0U);
		assert(atomic_load(&scale_calls) == 0);
	}
	atomic_store(&decoder_produce, 0);

	/* Rejects out-of-range target dimensions at session start. */
	make_target(&target, "127.0.0.1", 3389U, RDP_VERIFY_PIN, certificate_fingerprint);
	target.width = 8193U;
	target.height = 480U;
	session = NULL;
	assert(rdp_app_session_start((struct kl_app *)(void *)&dummy_frame_storage,
				     (struct kl_window *)(void *)&dummy_frame_storage,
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

static void
mem_srv_auth_cb(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct rdp_server **srv_ptr;

	(void)domain;
	(void)name;
	(void)password;
	srv_ptr = (struct rdp_server **)user;
	(void)rdp_server_accept_auth(*srv_ptr);
}

/* Exercises server rx/info password erasure across whole, chunked, truncated, malformed, and TLS-only flows. */
static void
test_server_password_wipe(void)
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
	{
		struct rdp_buf tmp;

		rdp_buf_init(&tmp);
		assert(rdp_mcs_encode_connect_initial(&tmp, 640U, 480U, 1, RDP_NEG_PROTO_SSL) == RDP_OK);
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
	}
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
		srv = rdp_server_create(&scb, &srv, NULL);
		assert(srv != NULL);
		assert(rdp_server_feed(srv, cr.data, cr.len) == RDP_OK);
		assert(rdp_server_tls_established(srv) == RDP_OK);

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
		not_searched = 0;

		if (mode == 1) {
			for (off = 0U; off < stream.len; off += step) {
				step = stream.len - off;
				if (step > 100U)
					step = 100U;
				(void)rdp_server_feed(srv, stream.data + off, step);
			}
		} else {
			(void)rdp_server_feed(srv, stream.data, stream.len);
		}
		rdp_server_destroy(srv);
		assert(atomic_load(&password_left) == 0);
	}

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
test_cancel(void)
{
	static struct server server;
	struct rdp_app_target target;
	struct rdp_app_session *session;
	struct rdp_app_end end;
	int64_t began;
	int64_t took;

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

/* A hundred sessions started and stopped at once, against a silent port. */
static void
test_stress(void)
{
	struct rdp_app_target target;
	struct rdp_app_session *session;
	uint16_t port;
	int fd;
	int round;

	fd = listen_loopback(128, &port);
	make_target(&target, "127.0.0.1", port, RDP_VERIFY_PIN, NULL);
	for (round = 0; round < 100; round++) {
		session = start(&target);
		if (round % 2 != 0)
			usleep(2000);
		rdp_app_session_cancel(session);
		rdp_app_session_stop(session);
		forget_posts();
	}
	close(fd);
	assert(atomic_load(&password_left) == 0);
	printf("100 starts and stops: ok\n");
}
